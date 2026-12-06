#!/usr/bin/env python3
"""CapTalk 双机连通自检

两台 CapTalk 插在同一个电脑上，跑这一条就知道「通没通、为什么不通」。

    python tools/link2.py                    # 自动找两个 ESP32-S3 串口
    python tools/link2.py COM7 COM8          # 手工指定
    python tools/link2.py --group 427 --chan 1 --nick-a LEZI --nick-b XIAO
    python tools/link2.py --no-fix           # 只检查，不自动对齐组号/信道

做的事：
  1. 打开两个口（不复位芯片 —— DTR/RTS 先置 False 再 open）
  2. 读 cfg / disp，确认两边都是 CapTalk、屏幕方向正确、都已上线
  3. 按 --group/--chan 对齐两台（默认 427 / ch1，即出厂值）
  4. 等 8 秒让 BEACON 互相看见（5 秒一发 + 余量）
  5. 断言两边 stat 的 peer 行都 online，且互相报的 id 对得上
  6. 双向各发一条带时间戳的文本，对方 mbox 里必须出现

为什么用 BEACON 判定而不是「发一条看对方收没收到」：
前者能区分「根本没收到对方」和「收到了但组号/信道不对」，后者只能报「不通」。
"""
import argparse
import os
import re
import sys
import time

import serial
from serial.tools import list_ports

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dev


# ── 串口 ────────────────────────────────────────────────────
def open_ser(port, settle=0.6):
    """不复位地打开。必须先设内部 dtr/rts 状态再 open()，
    否则 ESP32 的自动复位电路会在窗口一开就把芯片重启（现场的组号还没写回）。"""
    s = serial.Serial()
    s.port = port
    s.baudrate = 115200
    s.timeout = 1
    try:
        s._dtr_state = False
        s._rts_state = False
    except Exception:
        pass
    s.open()
    try:
        s.dtr = False
        s.rts = False
    except Exception:
        pass
    time.sleep(settle)
    s.reset_input_buffer()
    return s


def find_ports():
    """ESP32-S3 原生 USB CDC 的 VID 是 0x303a。CH340/CP210x 也认，
    万一板子是走 USB-UART 桥的。"""
    hits = []
    for p in list_ports.comports():
        vid = p.vid or 0
        desc = (p.description or "").lower()
        if vid == 0x303A or "esp32" in desc or "jtag" in desc:
            hits.append(p.device)
    return hits


# ── 断言 ────────────────────────────────────────────────────
_fails = []


def check(name, ok, detail=""):
    tag = "PASS" if ok else "FAIL"
    print(f"[{tag}] {name}" + (f"  |  {detail}" if detail else ""))
    if not ok:
        _fails.append(name)
    return ok


def field(text, key, pat=r"\S+"):
    # 必须加左边界：'up=1' 是 'group=1' 的子串，不加边界时
    # field(t,'up') 会把 group 的值当成功上线的 up（372 != 427 这种误判很难看出来）。
    m = re.search(r"(?<![A-Za-z0-9_])" + re.escape(key) + r"=" + pat, text)
    return m.group(0).split("=", 1)[1] if m else None


def cfg_of(s):
    t = dev.send(s, "cfg", 0.7)
    return dict(
        group=field(t, "group"),
        chan=field(t, "chan"),
        up=field(t, "up"),
        raw=t.strip(),
    )


def peer_of(s):
    t = dev.send(s, "stat", 0.9)
    m = re.search(r"peer id=(\w+)", t)
    if not m:
        return dict(online=False, id=None, nick="", raw="none")
    nick = re.search(r"nick=(\S+)", t)
    ago = re.search(r"ago=(\d+)", t)
    return dict(
        online="online" in t,
        id=m.group(1),
        nick=(nick.group(1) if nick else "-"),
        ago=int(ago.group(1)) if ago else -1,
        raw=t.strip(),
    )


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("ports", nargs="*", help="两个串口，省略则自动探测")
    ap.add_argument("--group", type=int, default=427)
    ap.add_argument("--chan", type=int, default=1)
    ap.add_argument("--nick-a", default=None)
    ap.add_argument("--nick-b", default=None)
    ap.add_argument("--no-fix", action="store_true", help="只诊断，不改配置")
    ap.add_argument("--wait", type=float, default=8.0, help="等 BEACON 的秒数")
    a = ap.parse_args()

    ports = a.ports
    if not ports:
        ports = find_ports()
        print("自动探测到：", ports)
    if len(ports) != 2:
        print(f"需要正好两个口，实际 {len(ports)}：{ports}")
        print("插好两台后重试，或用：python tools/link2.py COM7 COM8")
        return 2

    sa = sb = None
    try:
        print(f"打开 {ports[0]} …")
        sa = open_ser(ports[0])
        print(f"打开 {ports[1]} …")
        sb = open_ser(ports[1])

        # ── 1. 是不是 CapTalk ──
        for tag, s in (("A", sa), ("B", sb)):
            d = dev.send(s, "disp", 0.7)
            check(f"{tag} 是 CapTalk（有 disp 命令 + 屏幕方向对）",
                  "disp w=240 h=135" in d and "OK" in d, d.strip().splitlines()[0] if d.strip() else "无响应")
            c = cfg_of(s)
            check(f"{tag} 已上线", c["up"] == "1", c["raw"].splitlines()[0] if c["raw"] else "")

        # ── 2. 对齐组号 / 信道 ──
        for tag, s in (("A", sa), ("B", sb)):
            c = cfg_of(s)
            same = c["group"] == str(a.group) and c["chan"] == str(a.chan)
            if not same and not a.no_fix:
                dev.send(s, f"group {a.group}", 0.5)
                dev.send(s, f"chan {a.chan}", 0.6)
                c = cfg_of(s)
                print(f"     {tag} 已对齐 → g{c['group']} ch{c['chan']}")
            check(f"{tag} 组号/信道 = {a.group}/ch{a.chan}",
                  c["group"] == str(a.group) and c["chan"] == str(a.chan),
                  f"g{c['group']} ch{c['chan']}")

        if a.nick_a:
            dev.send(sa, "nick " + a.nick_a, 0.5)
        if a.nick_b:
            dev.send(sb, "nick " + a.nick_b, 0.5)

        # ── 3. 等 BEACON 互相看见 ──
        print(f"等 {a.wait:.0f} 秒让两台互相发现（BEACON 5 秒一发）…")
        time.sleep(a.wait)

        pa, pb = peer_of(sa), peer_of(sb)
        ida = field(cfg_of(sa)["raw"], "id")
        idb = field(cfg_of(sb)["raw"], "id")
        check("A 看得到 B", pa["online"], f"peer={pa['id']} nick={pa['nick']} ago={pa['ago']}ms")
        check("B 看得到 A", pb["online"], f"peer={pb['id']} nick={pb['nick']} ago={pb['ago']}ms")
        if pa["id"] and pb["id"]:
            check("两边报的 id 互相吻合（不是各看各的）",
                  pa["id"].upper() == str(idb).upper() and pb["id"].upper() == str(ida).upper(),
                  f"A的id={ida} 看到{pa['id']} / B的id={idb} 看到{pb['id']}")

        if not (pa["online"] and pb["online"]):
            print("\n对端不可见 → 先查这三条：")
            print("  1) 两台信道是不是真的同一条（信道不同物理上收不到）")
            print("  2) 有没有一台按过 fn+0 变离线")
            print("  3) 两台都上电了吗（stat up=1）")
            return 1

        # ── 4. 双向发一条 ──
        tag = time.strftime("%H%M%S")
        msg_ab = f"LINK-A2B-{tag}"
        msg_ba = f"LINK-B2A-{tag}"
        dev.send(sa, "send " + msg_ab, 1.6)
        time.sleep(2.0)                      # 分片 + ACK 走完
        ma = dev.send(sb, "mbox", 0.8)
        check("B 收到 A 的文字", msg_ab in ma, f"找 {msg_ab}")

        dev.send(sb, "send " + msg_ba, 1.6)
        time.sleep(2.0)
        mb = dev.send(sa, "mbox", 0.8)
        check("A 收到 B 的文字", msg_ba in mb, f"找 {msg_ba}")

        print("\n完成。两台已互相看见，测试消息留在各自历史里（要清就进设置页「清空历史」）。")
        return 1 if _fails else 0
    finally:
        for s in (sa, sb):
            if s is not None:
                try:
                    s.close()
                except Exception:
                    pass


if __name__ == "__main__":
    sys.exit(main())
