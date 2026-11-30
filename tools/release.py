#!/usr/bin/env python3
"""CapLab 出包脚本：从 PlatformIO 构建目录产出两个 bin + M5Burner 分文件 + 校验。

用法: python release.py 2.0.0

产物（release/<版本>/）：
  CapLab-<版本>-app.bin     app-only，写 0x10000，给 M5Launcher 从 SD 卡装
  CapLab-<版本>-full.bin    整片镜像，写 0x0，给 WebBurner / M5Burner 上架
  m5burner/firmware/*.bin   官方仓库 PR 路线的四段分文件
  SHA256SUMS

为什么要两个：Launcher 只往 app 分区写、沿用 Launcher 自己的分区表；
M5Burner 从 0x0 写整片，传 app-only 会报 "Invalid image block, can't boot"。
"""
import hashlib
import os
import shutil
import struct
import sys

ROOT = os.path.dirname(os.path.abspath(__file__))
PROJ = os.path.dirname(ROOT)
BUILD = os.path.join(os.environ.get("TEMP", "/tmp"), "caplab2-pio-build", "cardputer-adv")
BOOT_APP0 = os.path.join(
    os.path.expanduser("~"), ".platformio", "packages",
    "framework-arduinoespressif32", "tools", "partitions", "boot_app0.bin")

SEGMENTS = [
    (0x0, "bootloader.bin"),
    (0x8000, "partitions.bin"),
    (0xE000, BOOT_APP0),
    (0x10000, "firmware.bin"),
]


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def main():
    ver = sys.argv[1] if len(sys.argv) > 1 else "2.0.0"
    out = os.path.join(PROJ, "release", ver)
    os.makedirs(os.path.join(out, "m5burner", "firmware"), exist_ok=True)

    for off, name in SEGMENTS:
        p = name if os.path.isabs(name) else os.path.join(BUILD, name)
        if not os.path.exists(p):
            print(f"缺文件: {p}")
            return 2

    # ── 合并镜像：按偏移铺平，空洞补 0xFF（flash 擦除态）────────
    blobs = []
    for off, name in SEGMENTS:
        p = name if os.path.isabs(name) else os.path.join(BUILD, name)
        with open(p, "rb") as f:
            blobs.append((off, f.read()))

    end = max(off + len(b) for off, b in blobs)
    img = bytearray(b"\xff" * end)
    for off, b in blobs:
        img[off:off + len(b)] = b

    full = os.path.join(out, f"CapLab-{ver}-full.bin")
    with open(full, "wb") as f:
        f.write(img)

    # ── app-only ──────────────────────────────────────────────
    app = os.path.join(out, f"CapLab-{ver}-app.bin")
    shutil.copyfile(os.path.join(BUILD, "firmware.bin"), app)

    # ── M5Burner 四段分文件 ───────────────────────────────────
    names = {0x0: "0x0", 0x8000: "0x8000", 0xE000: "0xe000", 0x10000: "0x10000"}
    for off, b in blobs:
        dst = os.path.join(out, "m5burner", "firmware", f"CapLab_{names[off]}.bin")
        with open(dst, "wb") as f:
            f.write(b)

    # ── 静态校验：四个偏移的头部魔数 ─────────────────────────
    print(f"full.bin  {len(img):,} B")
    with open(full, "rb") as f:
        data = f.read()
    checks = [
        (0x0, data[0x0], 0xE9, "bootloader 头"),
        (0x8000, struct.unpack(">H", data[0x8000:0x8002])[0], 0xAA50, "分区表魔数"),
        (0xE000, len(data[0xE000:0x10000]), 0x2000, "otadata 段长"),
        (0x10000, data[0x10000], 0xE9, "app 头"),
    ]
    okall = True
    for off, got, want, what in checks:
        good = (got == want)
        okall &= good
        print(f"  {what:<12} @0x{off:05X} = {got if isinstance(got,int) else got} "
              f"{'OK' if good else 'MISMATCH want ' + hex(want)}")

    # app 段必须和 app.bin 字节一致，否则 Launcher 装的和 Burner 装的是两个东西
    same = data[0x10000:0x10000 + os.path.getsize(app)] == open(app, "rb").read()
    print(f"  app 段与 app.bin 一致: {'OK' if same else 'MISMATCH'}")
    okall &= same

    with open(os.path.join(out, "SHA256SUMS"), "w", encoding="utf-8", newline="\n") as f:
        for name in (os.path.basename(app), os.path.basename(full)):
            f.write(f"{sha256(os.path.join(out, name))}  {name}\n")

    print("SHA256SUMS 已写")
    return 0 if okall else 1


if __name__ == "__main__":
    sys.exit(main())
