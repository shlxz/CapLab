#!/usr/bin/env python3
"""CapTalk Passport 出包脚本（AI Passport / ESP32-C3 / 8MB flash）

用法: python tools/captalk_passport_release.py 0.1.0

为什么要两个 bin：
  · `-app.bin` 写 0x20000（沿用设备现有分区表，给 esptool / 自己重刷）
  · `-full.bin` 从 0x0 整片写（bootloader + 分区表 + otadata + app），
    给官方 web-flasher / 别人的 Burner 用。只给 app.bin 是起不来的
    —— 分区表都不一样（Passport 的 app0 在 0x20000，Cardputer 在 0x10000）。

⚠ 整片镜像里 NVS 必须是擦除态 0xFF：不能把本机的组号、昵称、短句发出去。
"""
import hashlib
import os
import struct
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(os.environ.get("TEMP", "/tmp"), "captalk-passport-build", "aipassport")
BOOT_APP0 = os.path.join(
    os.path.expanduser("~"), ".platformio", "packages",
    "framework-arduinoespressif32", "tools", "partitions", "boot_app0.bin")

APP_OFF = 0x20000        # 必须和 firmware5/partitions.csv 的 app0 一致
NVS_OFF, NVS_LEN = 0x9000, 0x5000   # nvs 到 0xE000 为止；0xE000 起是 otadata
                                    # （boot_app0.bin 就写在那里，不是 0xFF）
FLASH_TOTAL = 8 * 1024 * 1024

SEGMENTS = [
    (0x000000, "bootloader.bin"),
    (0x008000, "partitions.bin"),
    (0x00E000, BOOT_APP0),
    (APP_OFF,  "firmware.bin"),
]

CHIP_ESP32C3 = 5         # 镜像 header 0x0C 字节


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def cfg_version(proj):
    """从 <proj>/src/cfg.h 读 FW_VERSION —— 版本号只有一个来源，别在脚本里另抄一份。"""
    p = os.path.join(ROOT, proj, "src", "cfg.h")
    with open(p, encoding="utf-8") as f:
        for line in f:
            if "FW_VERSION" in line and '"' in line:
                return line.split('"')[1]
    raise SystemExit("cfg.h 里找不到 FW_VERSION")


def main():
    src = cfg_version("firmware5")
    ver = sys.argv[1] if len(sys.argv) > 1 else src
    if ver != src:
        sys.exit(f"版本号不一致：cfg.h={src}，命令行={ver}\n"
                 f"       改了功能就必须递增 cfg.h 的 FW_VERSION，否则同一版本号对应两个二进制。")
    out = os.path.join(ROOT, "release", f"captalk-passport-{ver}")
    os.makedirs(out, exist_ok=True)

    blobs = []
    for off, name in SEGMENTS:
        p = name if os.path.isabs(name) else os.path.join(BUILD, name)
        if not os.path.exists(p):
            sys.exit(f"缺文件 {p}\n先跑 cd firmware5 && python -m platformio run")
        blobs.append((off, open(p, "rb").read()))

    # 按偏移铺平，空洞补 0xFF（flash 擦除态）—— 和 esptool merge_bin 一致
    end = max(off + len(b) for off, b in blobs)
    img = bytearray(b"\xff" * end)
    for off, b in blobs:
        img[off:off + len(b)] = b

    appbytes = open(os.path.join(BUILD, "firmware.bin"), "rb").read()
    full = os.path.join(out, f"CapTalk-Passport-{ver}-full.bin")
    open(full, "wb").write(img)
    app = os.path.join(out, f"CapTalk-Passport-{ver}-app.bin")
    open(app, "wb").write(appbytes)

    # ── 静态自检：只看字节，不信"应该没问题" ──────────────
    data = bytes(img)
    checks = []

    def chk(what, ok, detail=""):
        checks.append((what, bool(ok), detail))

    chk("bootloader 头 0xE9 @0x0", data[0] == 0xE9, f"0x{data[0]:02X}")
    chk("分区表魔数 0xAA55 @0x8000(LE 0xAA50)",
        struct.unpack("<H", data[0x8000:0x8002])[0] == 0x50AA,
        f"0x{struct.unpack('<H', data[0x8000:0x8002])[0]:04X}")
    chk("app 头 0xE9 @0x20000", data[APP_OFF] == 0xE9, f"0x{data[APP_OFF]:02X}")
    # 这条最值钱：把 S3 的固件错刷到 C3 上，esptool 会报 image header 错，
    # 而 web-flasher 只会说"失败"，用户根本不知道是刷错了板子。
    chk("镜像是 ESP32-C3（header chip_id=5）",
        data[APP_OFF + 0x0C] == CHIP_ESP32C3, f"chip_id={data[APP_OFF + 0x0C]}")
    chk("app 段与 app.bin 字节一致", data[APP_OFF:APP_OFF + len(appbytes)] == appbytes)

    nvs = data[NVS_OFF:NVS_OFF + NVS_LEN]
    chk("NVS 为空（不会把你的组号/昵称发出去）", nvs == b"\xff" * NVS_LEN,
        f"{sum(1 for b in nvs if b != 0xFF)} 字节非空")

    parts, i = {}, 0
    while i + 32 <= 0xC00:
        magic, ptype, subtype, off, size = struct.unpack("<HBBII", data[0x8000 + i:0x8000 + i + 12])
        if magic != 0x50AA:
            break
        label = data[0x8000 + i + 12:0x8000 + i + 28].split(b"\x00")[0].decode()
        if not label:
            break
        parts[label] = (ptype, off, size)
        i += 32

    chk("分区表里有 app0", "app0" in parts, ",".join(parts))
    if "app0" in parts:
        _, aoff, asize = parts["app0"]
        chk(f"分区表 app0 偏移 = 0x{APP_OFF:X}", aoff == APP_OFF, f"0x{aoff:X}")
        chk(f"app0 装得下固件（{len(appbytes):,} / {asize:,} B）",
            len(appbytes) <= asize, f"余 {asize - len(appbytes):,} B")
    chk("整片不超过 8MB", len(data) <= FLASH_TOTAL, f"{len(data)/1048576:.2f} MiB")

    print(f"\nCapTalk Passport {ver}")
    print(f"  {os.path.relpath(full, ROOT)}  {len(img):,} B  sha256 {sha256(full)[:16]}…")
    print(f"  {os.path.relpath(app, ROOT)}   {len(appbytes):,} B  sha256 {sha256(app)[:16]}…")
    print()
    ok = True
    for what, good, detail in checks:
        print(f"  [{'ok' if good else 'FAIL'}] {what}" + (f"   -> {detail}" if detail else ""))
        ok = ok and good
    print(f"\n{'全部通过' if ok else '自检失败'}（{sum(1 for _, g, _ in checks if g)}/{len(checks)}）")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
