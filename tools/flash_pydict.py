#!/usr/bin/env python3
"""把拼音词库烧进 flash 尾部空闲区（比串口灌 SD 快也更可靠）。

为什么不用 SD 搬运：
    USB CDC 没有流控，一次塞几百 KB 就会在驱动里静默丢字节
    （实测 300KB 能过、900KB 必坏）。esptool 自带 SLIP 分帧 + 校验，
    1.3MB 二十秒搞定，还不会把卡写坏。

布局：默认烧到 0x500000 —— 这是两种分区表（Launcher 的 capcha 1536KB /
huge_app 的 app0 3072KB+spiffs+coredump）下都空着的唯一大块地址。
早先的 0x300000 在 huge_app 布局里会压到 app0 尾部和 spiffs，实测丢过词库。
    0x500000  py.idx 原文件
    +idxLen   py.dat 原文件
    固件侧 dat 起点 = base + 32 + nKeys*28（idx 就是 header+定长记录）

用法：
    python tools/flash_pydict.py
    python tools/flash_pydict.py --dir <目录> --port COM7 --addr 0x500000
"""

# 烧录前必看：这台 Cardputer ADV 枚举的是 ESP32-S3 原生 USB-CDC 口，不是 UART 桥。
# 用 esptool 默认的 --before default_reset 时，stub 能起来但读 flash ID 没响应，报
#   Unable to verify flash chip connection (No serial data received.)
# 所以本脚本一律 --before usb_reset。若换成带 CH340/CP210x 的板子，改回 default_reset。

import argparse
import os
import subprocess
import sys

BASE = 0x500000
ESPTOOL_DIR = os.path.expanduser("~/.platformio/packages/tool-esptoolpy")


def esptool(args):
    """先 stub（快），stub 罢工就退回 ROM 模式（慢但稳）。

    这台板子是 ESP32-S3 原生 USB-CDC：stub 有时读 flash ID 没响应
    （Unable to verify flash chip connection / No serial data received）。
    这种情况下 --no-stub 一直能通，所以自动退一级重试，不让用户猜。
    也**不要**指定 -b：stub 里改波特率会直接失联（921600/460800 都试过）。
    """
    env = dict(os.environ)
    env["PYTHONPATH"] = ESPTOOL_DIR + os.pathsep + env.get("PYTHONPATH", "")
    base = [sys.executable, "-m", "esptool", "--chip", "esp32s3", "-p", args["port"]]
    out = ""
    for extra in (["--before", "usb_reset"], ["--no-stub", "--before", "default_reset"]):
        cmd = base + extra + ["--after", "hard_reset"] + args["rest"]
        print("  $", " ".join(cmd[3:]))
        r = subprocess.run(cmd, env=env, capture_output=True, text=True)
        out = (r.stdout or "") + (r.stderr or "")
        for ln in out.splitlines():
            if any(k in ln for k in ("Wrote", "verified", "Hash", "Leaving", "FAILED", "error")):
                print("   ", ln.strip())
        if r.returncode == 0:
            return
        if "Unable to verify flash chip connection" not in out and \
           "No serial data received" not in out:
            break
    print(out[-800:])
    sys.exit("esptool 失败")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dir", default=os.path.join("release", "capchat-0.3.3", "pydict"))
    ap.add_argument("--port", default="COM7")
    ap.add_argument("--baud", type=int, default=0)
    ap.add_argument("--addr", default=hex(BASE))
    args = ap.parse_args()

    idx_p = os.path.join(args.dir, "py.idx")
    dat_p = os.path.join(args.dir, "py.dat")
    for p in (idx_p, dat_p):
        if not os.path.exists(p):
            sys.exit(f"缺文件 {p}（先跑 tools/make_pinyin_dict.py）")

    blob = os.path.join(args.dir, "pydict.bin")
    with open(blob, "wb") as out:
        for p in (idx_p, dat_p):
            with open(p, "rb") as f:
                out.write(f.read())
    size = os.path.getsize(blob)
    addr = int(args.addr, 16) if isinstance(args.addr, str) else args.addr

    if addr + size > 0x800000:
        sys.exit(f"放不下：{hex(addr)}+{size:,} 超过 8MB")

    print(f"词库 {size:,} B → flash {hex(addr)}（尾部空闲区）")
    esptool({"port": args.port, "baud": args.baud,
             "rest": ["write_flash", "--compress", hex(addr), blob]})

    # 回读校验：esptool 自己会报 hash，但设备上再对一次才安心
    back = os.path.join(args.dir, "pydict.readback.bin")
    esptool({"port": args.port, "baud": args.baud,
             "rest": ["read_flash", hex(addr), str(size), back]})
    a = open(blob, "rb").read()
    b = open(back, "rb").read()
    os.remove(back)
    print("回读一致" if a == b else "回读不一致！", f"({len(b):,} B)")


if __name__ == "__main__":
    main()
