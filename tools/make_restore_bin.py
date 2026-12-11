#!/usr/bin/env python3
"""拼「回程票」：`<产品>-<ver>-full.bin`（bootloader + 分区表 + app，写 0x0 一次回到基线）。

为什么需要它：无线通道只写 ota_1，**写不到 app0**。玩过社区固件、或者把 otadata
弄成指向一个空/坏槽以后，唯一的回程是按 0x0 整片重刷。而社区固件自己的 full.bin
里 app0 是**它自己的 app**，写下去正好把 Launcher 顶掉（2026-12-10 实测踩到：
用 0.4.9-full 写 0x0，回来的是 CapTalk，不是 Launcher）。

所以回程票必须自己拼：前 0x20000（bootloader 8K + 分区表 4K + phy_init + 空 otadata）
取自带分区表布局最接近的一份 full.bin，0x20000 起换成我们的 app。

    python tools/make_restore_bin.py \
        --base release/captalk-passport-0.4.9/CapTalk-Passport-0.4.9-full.bin \
        --app  release/pl-2.2.0/passlauncher-2.2.0-app.bin \
        --out  release/pl-2.2.0/passlauncher-2.2.0-full.bin

判据（一条不满足就是块砖）：
  * 0x8000 处是分区表 magic `AA 50`，且表里 app0 的偏移正好等于 0x20000
  * 0x20000 处首字节 0xE9、chip_id == 5
  * 末尾不齐的地方不补齐（esptool 按需写）
"""
import argparse
import hashlib
import os
import struct
import sys

APP0_OFF = 0x20000
OTA_OFF  = 0xE000      # otadata：拼出来的包里必须留空，否则会去起 ota_1
OTA_LEN  = 0x2000


def read_table(d):
    out = []
    for i in range(16):
        o = 0x8000 + i * 32
        if d[o:o + 2] != b"\xaa\x50":
            break
        typ, sub = d[o + 2], d[o + 3]
        off, size = struct.unpack("<II", d[o + 4:o + 12])
        label = d[o + 12:o + 28].split(b"\0")[0].decode("utf8", "replace")
        out.append((label, typ, sub, off, size))
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--base", required=True, help="提供前 0x20000 的 full.bin")
    ap.add_argument("--app", required=True, help="要放进 app0 的 app 镜像")
    ap.add_argument("--out", required=True)
    a = ap.parse_args()

    base = open(a.base, "rb").read()
    app = open(a.app, "rb").read()

    if len(base) < APP0_OFF:
        sys.exit("[FAIL] base 太短")
    tbl = read_table(base)
    if not tbl:
        sys.exit("[FAIL] base 的 0x8000 处没有分区表")
    app0 = [t for t in tbl if t[1] == 0 and t[3] == APP0_OFF]
    if not app0:
        sys.exit("[FAIL] 分区表的第一个 app 不在 0x20000 —— 布局不一致，不能混拼")
    size = app0[0][4]
    if len(app) > size:
        sys.exit("[FAIL] app %.2f MB 超出 app0 的 %.2f MB"
                 % (len(app) / 1048576, size / 1048576))
    if app[0] != 0xE9:
        sys.exit("[FAIL] app 首字节不是 0xE9")
    chip = struct.unpack("<H", app[12:14])[0]
    if chip != 5:
        sys.exit("[FAIL] app chip_id=%d，不是 ESP32-C3" % chip)

    out = bytearray(base[:APP0_OFF] + app)
    # otadata 必须抹平。base 里那条记录可能指向 ota_1，而 ota_1 里往往还躺着上一个
    # 用户固件（CapTalk / 某个社区固件）—— 不清的话，写 0x0 之后 bootloader 会去起
    # ota_1，而不是刚拼进 app0 的 Launcher。2026-12-11 实测：刷 2.2.3 的 full 回来的是
    # CapTalk 0.4.10，因为 base（2.2.2 的 full）在 0xE000 留了一条 seq=1 的记录。
    # 全 FF = 没有有效记录 → bootloader 走第一个 app 分区，也就是 app0。
    out[OTA_OFF:OTA_OFF + OTA_LEN] = b"\xff" * OTA_LEN
    out = bytes(out)
    os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)
    open(a.out, "wb").write(out)

    print("base  %s  (%d B, app0 off=%#x size=%#x)"
          % (os.path.basename(a.base), len(base), APP0_OFF, size))
    print("app   %s  (%d B, %s)" % (os.path.basename(a.app), len(app),
                                    hashlib.sha256(app).hexdigest()[:16]))
    print("out   %s" % a.out)
    print("      %d B (%.2f MB)   sha256 %s"
          % (len(out), len(out) / 1048576, hashlib.sha256(out).hexdigest()[:16]))
    print("      写 0x0 → 复位后进 app0（otadata 已抹成 FF，不会再被 ota_1 抢走）")
    return 0


if __name__ == "__main__":
    sys.exit(main())
