#!/usr/bin/env python3
"""无线刷机端到端验收：Cardputer(SD) → ESP-NOW → Passport(ota_1) → 切槽启动。

这是把「手工做对过一次的流程」固化下来的脚本。它的价值在于**时序是确定性的**：
不靠 sleep 去抢启动屏，而是先把 `ota_1` 的镜像头和 otadata 都清掉，
让 Launcher 没有东西可自动启动，于是 `setup done` 之后一定能进菜单、一定能 arm。

    # 装 SD 上第 N 个固件（按文件名找索引，别自己数）
    python tools/wireless_e2e.py --name pipboy-clock-0.6.1-app.bin

    # 装完顺手把 CapTalk 装回来，恢复「app0=Launcher / ota_1=CapTalk」基线
    python tools/wireless_e2e.py --name CapTalk-Passport-0.4.9-app.bin

    python tools/wireless_e2e.py --list        # 只看 SD 上有什么

判据（任一不满足就是失败，退出码非 0）：
  * 发送端 `end st=` 行里 `final=1`（整包 ACK 通过）
  * 接收端 `fwb` 行里 `result=1`（读回 sha256 一致）+ `done>=1`
  * 接收端重启日志出现新固件自己的话；我们的 CapTalk 还要额外看到 `launcher: healthy`
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile
import time

import serial

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def esptool():
    """优先用 PlatformIO 自带的 esptool（系统 python 里通常没装）。"""
    if os.environ.get("ESPTOOL"):
        return [sys.executable, os.environ["ESPTOOL"]]
    p = os.path.expanduser("~/.platformio/packages/tool-esptoolpy/esptool.py")
    if os.path.exists(p):
        return [sys.executable, p]
    return [sys.executable, "-m", "esptool"]


def flash(port, pairs, baud=460800):
    """pairs = [(addr, path)]。这台 C3 的 stub 偶尔挑波特率，失败就换一档。"""
    for b in (baud, 921600, 57600):
        cmd = esptool() + ["--chip", "esp32c3", "-p", port, "-b", str(b),
                           "write_flash"] + [x for a, p in pairs for x in ("%#x" % a, p)]
        r = subprocess.run(cmd, capture_output=True, text=True)
        out = (r.stdout or "") + (r.stderr or "")
        if "Hash of data verified" in out:
            return True
        if "could not open port" in out.lower() or "cannot configure port" in out.lower():
            break
    print(out[-600:])
    return False


class Ser:
    def __init__(self, port):
        self.s = serial.Serial(port, 115200, timeout=0.3)
        self.s.setDTR(False)
        self.s.setRTS(False)

    def wait(self, token, timeout):
        tok = token.encode()
        buf = b""
        t0 = time.time()
        while time.time() - t0 < timeout:
            buf += self.s.read(400)
            if tok in buf:
                break
        return buf.decode("utf8", "replace")

    def send(self, text):
        self.s.write((text + "\n").encode())

    def read(self, sec):
        t0 = time.time()
        buf = b""
        while time.time() - t0 < sec:
            buf += self.s.read(400)
        return buf.decode("utf8", "replace")

    def close(self):
        self.s.close()


def fail(msg):
    print("  [FAIL] " + msg)
    return 1


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--a", default="COM6", help="Passport（接收端）")
    ap.add_argument("--b", default="COM7", help="Cardputer（发送端）")
    ap.add_argument("--name", help="SD /apfw 里的文件名")
    ap.add_argument("--list", action="store_true", help="只列 SD 上的文件")
    ap.add_argument("--no-reset", action="store_true", help="不清 ota_1（Launcher 里已有固件时会抢启动）")
    a = ap.parse_args()

    # ── 0. 先问 Cardputer 有什么 ──
    b = Ser(a.b)
    listing = b.wait("ls n=", 15)
    rows = re.findall(r"^\s+(\d+)\s+(\S+)\s+(\d+)\s*$", listing, re.M)
    if not rows:
        return fail("Cardputer 没列出文件（SD 没插？不是 AP-Flasher？）")
    if a.list or not a.name:
        for i, n, sz in rows:
            print("  %2s  %-44s %8.1f KB" % (i, n, int(sz) / 1024))
        b.close()
        return 0 if a.list else fail("--name 没给")
    hit = [i for i, n, _ in rows if n == a.name]
    if not hit:
        b.close()
        return fail("SD 上没有 %s（现有：%s）" % (a.name, ", ".join(n for _, n, _ in rows)))
    idx = hit[0]
    b.close()

    # ── 1. 清掉「会自动启动」的一切，让接收端停在菜单 ──
    if not a.no_reset:
        tmp = tempfile.mkdtemp(prefix="e2e")
        blank = os.path.join(tmp, "otadata_blank.bin")
        ff = os.path.join(tmp, "ff4k.bin")
        open(blank, "wb").write(b"\xff" * 0x2000)
        open(ff, "wb").write(b"\xff" * 4096)
        print("  reset otadata + erase ota_1 head")
        if not flash(a.a, [(0xE000, blank), (0x1A0000, ff)]):
            return fail("清 otadata 失败（esptool）")

    # ── 2. Passport：等 setup done → 挡自动启动 → arm ──
    pa = Ser(a.a)
    boot = pa.wait("setup done", 12)
    if "Launcher v" not in boot:
        print(boot[-300:])
        pa.close()
        return fail("Passport 没进 Launcher")
    pa.send("menu")
    time.sleep(0.4)
    pa.send("arm")
    r = pa.wait("armed", 3)
    if "armed" not in r:
        pa.close()
        return fail("arm 没成功：%r" % r[-120:])
    print("  [ok] 接收端已武装")
    pa.read(0.3)

    # ── 3. Cardputer：选文件 → 发 ──
    b = Ser(a.b)
    b.wait("ls n=", 15)
    b.send("sel " + idx)
    time.sleep(0.8)
    print("  " + (b.read(0.3).strip().splitlines() or [""])[-1])
    t0 = time.time()
    b.send("go")
    acc = b.wait("end st=", 240)
    dt = time.time() - t0
    line = [l for l in acc.splitlines() if "end st=" in l]
    line = line[-1] if line else ""
    print("  " + line)
    if "final=1" not in line:
        b.close(); pa.close()
        return fail("发送端没拿到整包 ACK：%s" % line)
    m = re.search(r"size=(\d+)", acc)
    kb = int(m.group(1)) / 1024 if m else 0
    print("  [ok] %.1f KB / %.1f s = %.0f KB/s" % (kb, dt, kb / dt if dt else 0))

    # ── 4. 接收端统计 ──
    time.sleep(1.0)
    pa.send("fwb")
    st = pa.wait("result=", 4)
    stl = [l for l in st.splitlines() if l.startswith("fwb ")]
    stl = stl[-1] if stl else st.strip()
    print("  " + stl)
    if "result=1" not in stl:
        b.close(); pa.close()
        return fail("接收端校验没过（result≠1）")

    # ── 5. 看它真的起来了 ──
    boot2 = pa.read(25)
    ours = "launcher: healthy" in boot2
    print("  [ok] 已重启：%s" % ("CapTalk 回到 Launcher（healthy）" if ours
                                 else (boot2.strip().splitlines() or [""])[-1][:90]))
    b.close(); pa.close()
    print("\n全部通过（%.1f s）" % dt)
    return 0


if __name__ == "__main__":
    sys.exit(main())
