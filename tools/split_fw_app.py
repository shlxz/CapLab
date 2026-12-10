#!/usr/bin/env python3
"""从社区/官方的 `*-full.bin` 里切出 app 段，判定能否无线刷进 ota_1。

为什么需要它：社区固件只发布整片镜像（bootloader + 分区表 + app + cardid/storage），
而无线通道（Launcher 的 fwbsrv / Cardputer 的 apflash）只接受**单个 app 镜像**：
首字节 0xE9、chip_id==5、0x8000 不是 `AA 50`（那是分区表）、≤1.5MB。
切出 app 段以后，那条链路是通的 —— 实测 VibeTypeless 0.4.2 装进 ota_1 能完整运行。

    python tools/split_fw_app.py temp/pf/vibe-typeless-0.4.2-full.bin -o temp/community/

注意：切出来的 app 段是给 `factory`(0x10000) 编的，但 app 镜像与分区位置无关
（MMU 换页表），放到 ota_1(0x1A0000) 照跑。它运行时用的是**设备上那张分区表**，
所以 nvs 仍是我们的 0x5000，不会去碰 0xE000 的 otadata。
"""
import argparse
import hashlib
import os
import struct
import sys

APP_OFF_FALLBACK = 0x10000
MAX_SLOT = 1536 * 1024          # ota_1 = 0x180000


def parse_table(d):
    """返回 [(label, type, sub, off, size)]，遇到非常规 magic 就停。"""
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
    ap.add_argument("full_bin")
    ap.add_argument("-o", "--outdir", default="temp/community")
    ap.add_argument("--force", action="store_true", help="超 1.5MB 也切出来（只能 USB 刷）")
    a = ap.parse_args()

    d = open(a.full_bin, "rb").read()
    name = os.path.splitext(os.path.basename(a.full_bin))[0].replace("-full", "")
    tbl = parse_table(d)
    if not tbl:
        sys.exit("0x8000 处没有分区表 —— 这本身可能就是个 app 镜像，直接用就行")

    print("%s  %d B (%.2f MB)" % (name, len(d), len(d) / 1048576))
    for label, typ, sub, off, size in tbl:
        print("  %-10s type=%d sub=%-3d off=%#09x size=%#09x" % (label, typ, sub, off, size))

    apps = [(l, o, s) for l, t, s2, o, s in tbl if t == 0]
    if not apps:
        sys.exit("没有 app 分区")
    label, off, size = apps[0]

    # 实际长度 = 到下一个分区起点或文件尾（app 段不含尾部填充）
    nxt = len(d)
    for _, _, _, o, _ in tbl:
        if off < o < nxt:
            nxt = o
    seg = d[off:min(nxt, off + size)]

    hdr_ok = len(seg) > 0x20 and seg[0] == 0xE9
    chip = struct.unpack("<H", seg[0xC:0xE])[0] if len(seg) > 0xE else -1
    pt = seg[0x8000:0x8002] if len(seg) > 0x8002 else b""
    why = []
    if not hdr_ok:
        why.append("首字节不是 0xE9")
    if chip != 5:
        why.append("chip_id=%d≠5（不是 ESP32-C3）" % chip)
    if pt[:2] == b"\xaa\x50":
        why.append("0x8000 是分区表（这仍是整片镜像）")
    if len(seg) > MAX_SLOT and not a.force:
        why.append("%.2f MB 超 ota_1 的 1.5 MB 上限" % (len(seg) / 1048576))

    os.makedirs(a.outdir, exist_ok=True)
    dst = os.path.join(a.outdir, "%s-app.bin" % name)
    open(dst, "wb").write(seg)

    print("\n  app 分区 %s  off=%#x  切出 %d B (%.2f MB)" % (label, off, len(seg), len(seg) / 1048576))
    print("  头=%s chip=%d  余量 %d B" % ("E9" if hdr_ok else "✗", chip, MAX_SLOT - len(seg)))
    print("  sha256 %s" % hashlib.sha256(seg).hexdigest()[:16])
    print("  → %s" % dst)
    if why:
        print("\n  [拒] 无线刷不了：" + " / ".join(why))
        print("       只能 USB 写 0x0 整片（社区固件唯一方式）")
        return 2
    print("\n  [PASS] 可以直接无线刷进 ota_1")
    return 0


if __name__ == "__main__":
    sys.exit(main())
