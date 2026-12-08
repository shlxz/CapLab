#!/usr/bin/env python3
"""把 CapChat 固件烧到设备上「当前实际存在」的那个 app 分区。

为什么需要这个工具：这个偏移会变。

2026-12-03 时分区表是 launcher@0x10000 / chessf / capla1 / xiaozh@0x430000，
CapChat 装在 0x430000。后来 Launcher 重装过一次，分区表被改写成
app0@0x10000 + coredump + capcha@0x170000 —— 此时再往 0x430000 写，
esptool 照样报「Hash of data verified」，因为那块地址空着，
但设备跑的还是旧固件。排查了半天才发现是烧错了地方。

所以：每次都先读分区表，按 label 找分区，找不到就报错，绝不猜偏移。

用法：
    python tools/flash_capchat.py                # 自动找分区并烧
    python tools/flash_capchat.py --list         # 只打印分区表
    python tools/flash_capchat.py --port COM7
"""

# 烧录前必看：这台 Cardputer ADV 枚举的是 ESP32-S3 原生 USB-CDC 口，不是 UART 桥。
# 用 esptool 默认的 --before default_reset 时，stub 能起来但读 flash ID 没响应，报
#   Unable to verify flash chip connection (No serial data received.)
# 所以本脚本一律 --before usb_reset。若换成带 CH340/CP210x 的板子，改回 default_reset。

import argparse
import os
import struct
import subprocess
import sys
import tempfile

ESPTOOL_CANDIDATES = [
    os.path.expanduser("~/.platformio/packages/tool-esptoolpy/esptool.py"),
    os.path.expanduser("~/.platformio/packages/tool-esptoolpy/esptool"),
]

# 认这些 label（小写包含匹配），按优先级排
LABEL_HINTS = ["capcha", "capchat", "cap"]

TYPE_APP = 0
SUB_OTA = {0x00, 0x10, 0x11, 0x20}   # factory / ota_0 / ota_1 / test


def esptool() -> str:
    for p in ESPTOOL_CANDIDATES:
        if os.path.exists(p):
            return p
    sys.exit("找不到 esptool，先跑一次 platformio run 让依赖装好")


def run_esptool(args, port, baud=None):
    """先走 stub（快），stub 罢工就退回 ROM 模式（慢但稳）。

    这台机器上是 ESP32-S3 原生 USB-CDC：stub 起得来但读 flash ID 没响应是常态，
    表现 `Unable to verify flash chip connection (No serial data received.)`。
    换 --before usb_reset 有时管用，有时又不灵；`--no-stub` 一直能通。
    与其让用户猜，不如自己退一级重试。
    """
    base = [sys.executable, esptool(), "--chip", "esp32s3", "--port", port]
    last = ""
    for extra in (["--before", "usb_reset"], ["--no-stub", "--before", "default_reset"]):
        cmd = base + (["--baud", str(baud)] if baud else []) + extra + \
              ["--after", "hard_reset"] + args
        r = subprocess.run(cmd, capture_output=True, text=True)
        out = r.stdout + r.stderr
        last = out
        if r.returncode == 0:
            return True, out
        if "Unable to verify flash chip connection" not in out and \
           "No serial data received" not in out:
            break          # 换了模式也没用（真错了），别再来一次
    return False, last


def read_partition_table(port: str):
    tmp = os.path.join(tempfile.gettempdir(), "_capchat_pt.bin")
    ok, out = run_esptool(["read_flash", "0x8000", "0xC00", tmp], port)
    if not ok:
        sys.exit("读分区表失败：\n" + out[-800:])

    data = open(tmp, "rb").read()
    if struct.unpack("<H", data[0:2])[0] != 0x50AA:
        sys.exit("分区表 magic 不对，读到的不是分区表")

    parts = []
    i = 0
    while i + 32 <= len(data):
        magic, ptype, subtype, offset, size = struct.unpack("<HBBII", data[i:i + 12])
        if magic != 0x50AA:
            break
        label = data[i + 12:i + 28].split(b"\x00")[0].decode("utf8", "replace")
        if not label:
            break
        parts.append({
            "label": label, "type": ptype, "subtype": subtype,
            "offset": offset, "size": size,
        })
        i += 32
    return parts


def pick_slot(parts, fw_size: int):
    """挑一个装得下的 app 分区。名字命中优先，其次挑够大的。"""
    apps = [p for p in parts if p["type"] == TYPE_APP]
    if not apps:
        sys.exit("分区表里没有 app 分区")

    named = []
    for hint in LABEL_HINTS:
        for p in apps:
            if hint in p["label"].lower() and p not in named:
                named.append(p)

    for p in named:
        if p["size"] >= fw_size:
            return p, "label 命中"

    # 名字没命中：挑能装下的 app 分区，从大到小试
    for p in sorted(apps, key=lambda x: -x["size"]):
        if p["size"] >= fw_size:
            return p, "按容量挑"
    return None, ""


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default=os.environ.get("CAPCHAT_PORT", "COM7"))
    ap.add_argument("--bin", default="")
    ap.add_argument("--list", action="store_true")
    a = ap.parse_args()

    here = os.path.dirname(os.path.abspath(__file__))
    fw = a.bin or os.path.join(os.environ.get("TEMP", tempfile.gettempdir()),
                               "capchat-pio-build", "cardputer-adv", "firmware.bin")

    parts = read_partition_table(a.port)

    print(f"{'label':10} {'type':6} {'sub':>4}  {'offset':>10} {'size':>10}")
    for p in parts:
        t = "app" if p["type"] == TYPE_APP else "data"
        print(f"{p['label']:10} {t:6} 0x{p['subtype']:02X}  0x{p['offset']:08X} "
              f"{p['size'] // 1024:8}KB")
    if a.list:
        return

    if not os.path.exists(fw):
        sys.exit(f"找不到固件：{fw}\n先跑 cd firmware3 && python -m platformio run")
    size = os.path.getsize(fw)
    print(f"\n固件 {fw}\n     {size} 字节 ({size / 1024:.0f}KB)")

    slot, why = pick_slot(parts, size)
    if not slot:
        sys.exit("没有能装下这个固件的 app 分区！先把固件裁小，或者重做分区表")

    print(f"目标：{slot['label']} @ 0x{slot['offset']:08X}"
          f"（{slot['size'] // 1024}KB，{why}），剩 "
          f"{(slot['size'] - size) // 1024}KB")

    ok, out = run_esptool(
        ["write_flash", "--compress", f"0x{slot['offset']:X}", fw], a.port)
    print("\n".join(out.strip().splitlines()[-4:]))
    if not ok or "Hash of data verified" not in out:
        sys.exit("烧录没通过校验，看上面的输出")


if __name__ == "__main__":
    main()
