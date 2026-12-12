#!/usr/bin/env python3
"""CloudTerm 出包：M5Launcher 用 app.bin + M5Burner 用 full.bin。

用法：python tools/cloudterm_release.py
版本号只读 firmware9/src/cfg.h 的 FW_VERSION —— 改了功能必须先递增它。
"""
import hashlib
import os
import struct
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(os.environ.get("TEMP", "/tmp"), "cloudterm-pio-build", "cardputer-adv")
BOOT_APP0 = os.path.join(
    os.path.expanduser("~"), ".platformio", "packages",
    "framework-arduinoespressif32", "tools", "partitions", "boot_app0.bin")

SEGMENTS = [
    (0x000000, "bootloader.bin"),
    (0x008000, "partitions.bin"),
    (0x00E000, BOOT_APP0),
    (0x010000, "firmware.bin"),
]


def cfg_version():
    with open(os.path.join(ROOT, "firmware9", "src", "cfg.h"), encoding="utf-8") as f:
        for line in f:
            if "FW_VERSION" in line and '"' in line:
                return line.split('"')[1]
    raise SystemExit("cfg.h 里找不到 FW_VERSION")


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def main():
    ver = cfg_version()
    out = os.path.join(ROOT, "release", f"cloudterm-{ver}")
    os.makedirs(out, exist_ok=True)

    blobs = []
    for off, name in SEGMENTS:
        p = name if os.path.isabs(name) else os.path.join(BUILD, name)
        if not os.path.exists(p):
            sys.exit(f"缺文件 {p}\n先跑 python -m platformio run -d firmware9")
        blobs.append((off, open(p, "rb").read()))

    end = max(off + len(b) for off, b in blobs)
    img = bytearray(b"\xff" * end)
    for off, b in blobs:
        img[off:off + len(b)] = b

    full = os.path.join(out, f"CloudTerm-{ver}-full.bin")
    app = os.path.join(out, f"CloudTerm-{ver}-app.bin")
    open(full, "wb").write(img)
    open(app, "wb").write(open(os.path.join(BUILD, "firmware.bin"), "rb").read())

    data = bytes(img)
    checks = []

    def chk(what, ok, detail=""):
        checks.append((what, bool(ok), detail))

    chk("bootloader 头 0xE9 @0x0", data[0] == 0xE9, f"0x{data[0]:02X}")
    magic = struct.unpack("<H", data[0x8000:0x8002])[0]
    chk("分区表魔数 0xAA50 @0x8000", magic == 0x50AA, f"0x{magic:04X}")
    chk("app 头 0xE9 @0x10000", data[0x10000] == 0xE9)
    appbytes = open(app, "rb").read()
    chk("app 段与 app.bin 字节一致",
        data[0x10000:0x10000 + len(appbytes)] == appbytes)
    nvs = data[0x9000:0xE000]
    chk("NVS 为空（不带你的 WiFi/token）", nvs == b"\xff" * 0x5000,
        f"{sum(1 for b in nvs if b != 0xFF)} 字节非空")

    with open(os.path.join(out, "SHA256SUMS"), "w", encoding="utf-8", newline="\n") as f:
        for p in (app, full):
            f.write(f"{sha256(p)}  {os.path.basename(p)}\n")

    print(f"{os.path.basename(full)}  {len(img):,} B")
    print(f"{os.path.basename(app)}  {len(appbytes):,} B")
    for what, ok, detail in checks:
        print(f"  [{'OK' if ok else '!!'}] {what}" + (f"  {detail}" if detail else ""))
    bad = [w for w, ok, _ in checks if not ok]
    if bad:
        print(f"\n{len(bad)} 项没过，别上传")
        return 1
    print("\n全项通过，可以上传")
    return 0


if __name__ == "__main__":
    sys.exit(main())
