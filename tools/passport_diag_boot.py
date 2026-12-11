#!/usr/bin/env python3
"""只读取证：分区表 / otadata / app0 / ota_1，判断设备为什么起不来。

    python tools/passport_diag_boot.py [COM6]

**不写任何 flash。** 输出末尾会给出结论和该用什么修。

为什么需要它：2026-12-11 那次"重启只剩背光"，在官方分区表布局下清 0xE000
（那时是 nvs）、擦 0x1A0000（那时是 pool_0）全都无效，白白误判成"app0 也坏了"。
真相是分区表被上一个固件换掉了。这一条把"分区表是不是我认的这一套"变成
一眼能看的结论，而不是靠记偏移。

判据只信"设备里真实的字节"：esptool 的 image_info 对 C3 不可信（v4.5.1 会把
合法的 C3 app 判成 ESP8266 并报 segment 0xee / length 50528261）。
"""
import os
import struct
import sys
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from flash_passport import read_flash_chunks  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PORT = sys.argv[1] if len(sys.argv) > 1 else "COM6"
TMP = os.path.join(ROOT, "temp")
os.makedirs(TMP, exist_ok=True)

# Launcher 认的那一套（firmware7/partitions.csv）
HOME_LAYOUT = {"app0": 0x20000, "ota_1": 0x1A0000, "spiffs": 0x320000, "otadata": 0xE000}


def grab(name, off, size):
    p = os.path.join(TMP, f"_diag_{name}.bin")
    if os.path.exists(p):
        os.remove(p)
    read_flash_chunks(PORT, off, size, p)
    if not os.path.exists(p):
        print(f"  [{name}] 读取失败")
        return None
    return open(p, "rb").read()


def show_table(d):
    """解析 0x8000 的分区表，返回 {label: (type, sub, off, size)} 或 None。"""
    if not d or d[:2] != b"\xaa\x50":
        print("  !! 0x8000 处没有分区表 magic（AA 50）")
        return None
    rows = {}
    for i in range(16):
        e = d[i * 32:(i + 1) * 32]
        if e[:2] != b"\xaa\x50":
            break
        typ, sub = e[2], e[3]
        off, size = struct.unpack("<II", e[4:12])
        label = e[12:28].split(b"\0")[0].decode("utf8", "replace")
        rows[label] = (typ, sub, off, size)
        print(f"    {label:10s} type={typ} sub=0x{sub:02X} off=0x{off:06X} size=0x{size:06X}")
    return rows


def show_otadata(d):
    if not d:
        return
    for i in (0, 0x1000):
        s = d[i:i + 32]
        if all(b == 0xFF for b in s):
            print(f"    sector@{i:04X}: 空（全 FF）")
            continue
        seq, = struct.unpack("<I", s[0:4])
        state, = struct.unpack("<I", s[24:28])
        crc, = struct.unpack("<I", s[28:32])
        # ESP-IDF 的 esp_rom_crc32_le 等价于 zlib 这个组合（实测对得上）
        okc = zlib.crc32(struct.pack("<I", seq), 0xFFFFFFFF) == crc
        tgt = "app0(ota_0)" if seq % 2 == 0 else "ota_1"
        st = {0: "NEW", 1: "PENDING_VERIFY", 2: "VALID", 3: "INVALID",
              4: "ABORTED"}.get(state, hex(state))
        print(f"    sector@{i:04X}: seq={seq} -> {tgt}  state={st}  crc_ok={okc}")


def show_app_head(tag, d):
    if not d or len(d) < 24:
        print(f"    {tag}: 读不到")
        return False
    magic, seg = d[0], d[1]
    entry, = struct.unpack("<I", d[4:8])
    chip, = struct.unpack("<H", d[12:14])
    print(f"    {tag}: magic=0x{magic:02X} seg={seg} entry=0x{entry:08X} chip_id={chip}")
    if magic != 0xE9:
        print(f"    !! {tag} 没有合法 app 头")
        return False
    return True


print(f"== 设备取证 {PORT} ==")

print("\n[1] 分区表 0x8000")
tbl = show_table(grab("pt", 0x8000, 0xC00))

print("\n[2] otadata 0xE000")
show_otadata(grab("otadata", 0xE000, 0x2000))

print("\n[3] app0 0x20000")
a0_ok = show_app_head("app0", grab("app0", 0x20000, 0x200))

print("\n[4] ota_1 0x1A0000")
show_app_head("ota_1", grab("ota1", 0x1A0000, 0x200))

print("\n[5] factory 起点 0x10000（官方布局下 bootloader 从这里找 app）")
f0 = grab("f0", 0x10000, 0x40)
if f0:
    print(f"    {f0[:16].hex()}  allFF={all(b == 0xFF for b in f0)}")

# ── 结论 ──────────────────────────────────────────────
print("\n== 结论 ==")
if tbl is None:
    print("  分区表读不到 —— flash 根本没初始化好，或者 0x8000 被擦。先确认板子。")
    raise SystemExit(0)

home = all(k in tbl and tbl[k][2] == v for k, v in HOME_LAYOUT.items())
if home:
    print("  分区表 = Launcher 这一套（app0@0x20000 / ota_1@0x1A0000 / spiffs@0x320000）")
    if a0_ok:
        print("  app0 有合法 app 头 → 写回程票 0x0 应能起 Launcher")
    else:
        print("  !! app0 没有合法 app 头 —— 必须用回程票整片写 0x0")
    print("  修：esptool write_flash 0x0 passlauncher-<ver>-full.bin")
else:
    print("  ★ 分区表不是 Launcher 这一套 —— 被别的固件换掉了。")
    print("    Launcher 的数据可能还在 0x20000，但 bootloader 不看那个地址。")
    if f0 is not None and all(b == 0xFF for b in f0):
        print("    0x10000 全 FF = factory 里没 app，这正是无限复位的直接原因。")
    print("  ⚠ 此时清 0xE000 / 擦 0x1A0000 全部无效（各归其主，见兼容性文档第 10 节）")
    print("  修：esptool write_flash 0x0 passlauncher-<ver>-full.bin（4 秒）")
