#!/usr/bin/env python3
"""AI Passport（ESP32-C3）分块备份工具 —— 为 A/B 双槽分区手术保命用。

为什么不用 flash_passport.py 里的 read_flash_chunks：
  那个函数写死 `no_stub=True`，而**这台板子的 ROM 模式读不了 2MB 以上的 flash**
  （实测：0x0~0x200000 正常，0x200000/0x280000/0x320000/0x400000 全部读失败，
   连 4KB 都读不出来，而且读失败会把芯片卡在下载模式、串口彻底静默）。
  stub 模式读 0x200000 一次就成功。

所以这里：
  · 一律走 stub（不加 --no-stub）
  · 256KB 一段，每段独立重试 3 次
  · **可续传**：写 `目标.part`，重跑时从已有长度接着读
  · 读完做结构自检（0x8000 magic=0x50AA、0x20000 首字节=0xE9）
  · 每段之后 `--after hard_reset`，避免读失败把芯片留在下载模式

用法：
    python tools/passport_backup.py                     # 默认备份 0x0~0x320000
    python tools/passport_backup.py --size 0x800000     # 整片 8MB
    python tools/passport_backup.py --port COM6
"""

import argparse
import os
import struct
import subprocess
import sys
import time

ESPTOOL_CANDIDATES = [
    os.path.expanduser("~/.platformio/packages/tool-esptoolpy/esptool.py"),
    os.path.expanduser("~/.platformio/packages/tool-esptoolpy/esptool"),
]

CHUNK = 0x10000           # 64KB。256KB 段会在这块板子上中途掉线（esptool 等不到数据就永久阻塞）
BAUD_CHAIN = [921600, 115200]
SUB_TIMEOUT = 180         # 单段子进程超时；超时=掉线，重试时自动降速


def esptool():
    for p in ESPTOOL_CANDIDATES:
        if os.path.exists(p):
            return p
    sys.exit("找不到 esptool")


def read_block(port, off, n, path, baud=115200, stub=True):
    """读一段。

    ★ 判据只看「退出码 0 + 落盘长度正好」。
      **不能要求 `Hash of data verified`** —— 那是 write_flash 的输出，
      read_flash 只打 `Read N bytes at 0x... in X seconds`，按那个判会永远"失败"。
    ★ 必须带 timeout：USB-JTAG 中途掉线时 esptool 会阻塞在串口读上永不返回
      （实测 256KB 段卡了 6 分钟，进程一直活着但一个字节都不再吐）。
    """
    cmd = [sys.executable, esptool(), "--port", port, "--chip", "esp32c3",
           "-b", str(baud), "--before", "default_reset", "--after", "hard_reset"]
    if not stub:
        cmd.append("--no-stub")
    cmd += ["read_flash", hex(off), hex(n), path]
    if os.path.exists(path):
        os.remove(path)
    try:
        r = subprocess.run(cmd, capture_output=True, text=True, timeout=SUB_TIMEOUT)
    except subprocess.TimeoutExpired:
        return False, "TIMEOUT（链路掉线）"
    out = (r.stdout or "") + (r.stderr or "")
    ok = (r.returncode == 0 and os.path.exists(path)
          and os.path.getsize(path) == n
          and "A fatal error" not in out)
    return ok, out


def backup(port, off0, total, dst, baud=921600):
    part = dst + ".part"
    have = os.path.getsize(part) if os.path.exists(part) else 0
    if have > total:
        sys.exit(f"{part} 比目标还大（{have} > {total}），删掉重来")
    if have:
        have -= have % CHUNK
        with open(part, "r+b") as f:
            f.truncate(have)
        print(f"续传：已有 {have//1024}KB，从 0x{off0+have:06X} 继续", flush=True)
    else:
        open(part, "wb").close()

    for off in range(off0 + have, off0 + total, CHUNK):
        n = min(CHUNK, off0 + total - off)
        seg = "temp/m0/_seg.bin"
        os.makedirs("temp/m0", exist_ok=True)
        ok = False
        for attempt in range(4):
            # 第一次用高波特率，失败后降到 115200（这块板子 460800 反而会 Corrupt data）
            b = BAUD_CHAIN[0] if attempt == 0 else BAUD_CHAIN[-1]
            ok, out = read_block(port, off, n, seg, baud=b)
            if ok:
                break
            tail = (out.strip().splitlines() or [""])[-1][:100]
            print(f"  0x{off:06X} 第{attempt+1}次失败 @{b}: {tail}", flush=True)
            time.sleep(2)
        if not ok:
            return False, f"段 0x{off:06X} 四次失败，.part 已保留，可直接重跑续传"
        with open(part, "ab") as f:
            f.write(open(seg, "rb").read())
        got = os.path.getsize(part)
        print(f"  0x{off:06X} ok  +{n//1024}KB  累计 {got//1024}KB "
              f"/ {total//1024}KB  ({got*100//total}%)", flush=True)

    os.replace(part, dst)
    return True, f"{os.path.getsize(dst)}B"


def parse_pt(blob, base_off):
    DATA = {0x00: "ota", 0x01: "phy", 0x02: "nvs", 0x03: "coredump",
            0x04: "nvskeys", 0x81: "fat", 0x82: "spiffs", 0x83: "littlefs"}
    APPS = {0x00: "factory", 0x10: "ota_0", 0x11: "ota_1", 0x20: "test"}
    rows, i = [], base_off
    while i + 32 <= len(blob) and blob[i:i + 2] == b"\xaa\x50":
        m, t, s, o, sz = struct.unpack_from("<HBBII", blob, i)
        lab = blob[i + 12:i + 28].split(b"\x00")[0].decode("ascii", "replace")
        if not lab:
            break
        rows.append((lab, t, (APPS if t == 0 else DATA).get(s, hex(s)), o, sz))
        i += 32
    return rows, (blob[i:i + 2] == b"\xeb\xeb")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="COM6")
    ap.add_argument("--size", default="0x320000")
    ap.add_argument("--dst", default="backup/passport-preAB-20261209.bin")
    ap.add_argument("--baud", type=int, default=921600)
    a = ap.parse_args()

    total = int(a.size, 0)
    os.makedirs(os.path.dirname(a.dst) or ".", exist_ok=True)

    print(f"=== 备份 {a.port}  0x0~0x{total:06X} ({total/1048576:.2f}MB, "
          f"stub + {CHUNK//1024}KB/段) → {a.dst} ===", flush=True)
    t0 = time.time()
    ok, msg = backup(a.port, 0, total, a.dst, baud=a.baud)
    print(f"结果: {'OK' if ok else 'FAIL'}  {msg}  用时 {time.time()-t0:.0f}s", flush=True)
    if not ok:
        sys.exit(1)

    blob = open(a.dst, "rb").read()
    n_ff = len(blob) - blob.count(0xFF)
    print(f"落盘 {len(blob)}B  非FF字节 {n_ff}  "
          f"({n_ff*100//len(blob)}% 有内容)", flush=True)

    # ---- 结构自检 ----
    checks = []
    checks.append(("0x8000 magic == 0x50AA（是分区表）",
                   struct.unpack_from("<H", blob, 0x8000)[0] == 0x50AA))
    checks.append(("0x20000 首字节 == 0xE9（是 app 镜像）", blob[0x20000] == 0xE9))
    cid = struct.unpack_from("<H", blob, 0x20000 + 12)[0] if len(blob) > 0x20010 else -1
    checks.append((f"app 镜像 chip_id == 5（C3，实读 {cid}）", cid == 5))
    rows, has_md5 = parse_pt(blob, 0x8000)
    checks.append(("分区表能解析出 >= 4 条", len(rows) >= 4))
    checks.append(("分区表 md5 项存在", has_md5))

    print("\n=== 备份里的分区表 ===")
    for lab, t, sub, o, sz in rows:
        print(f"  {lab:<9} {'app' if t == 0 else 'data':<4} {str(sub):<7} "
              f"off=0x{o:06X} size=0x{sz:06X} ({sz//1024}KB)")

    print("\n=== 自检 ===")
    allok = True
    for n, v in checks:
        print(f"  [{'PASS' if v else 'FAIL'}] {n}")
        allok &= v

    import hashlib
    print("\nsha256 =", hashlib.sha256(blob).hexdigest())
    print("结论:", "备份可信，可以动设备" if allok else "备份不可信，不许动设备")
    sys.exit(0 if allok else 2)


if __name__ == "__main__":
    main()
