#!/usr/bin/env python3
"""CapChat 出包脚本：产 M5Launcher 用的 app.bin + M5Burner 用的整片镜像。

用法: python tools/capchat_release.py 0.3.4

为什么必须有两个 bin：
  M5Launcher 只往 app 分区写、沿用设备现有分区表 → 用 app.bin（写 0x10000）。
  M5Burner / WebBurner 从 0x0 开始整片写 → 必须给合并镜像，传 app-only 会报
  "Invalid image block, can't boot"。

为什么整片镜像里要塞拼音词库：
  CapChat 的中文输入靠 flash 尾部 0x500000 的 1.3MB 词库。Burner 用户没有
  esptool、也跑不了 flash_pydict.py，镜像里不带词库的话，装完的中文输入直接是废的。
  合并后约 6.3MB（8MB flash 装得下），擦写一次多花十几秒，换开箱可用。

  ⚠️ 反过来：用 Launcher 装 app.bin 的人**必须**另外跑 flash_pydict.py，
     否则输入框会提示「没词库 · 只能打英文」。
"""
import hashlib
import os
import struct
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(os.environ.get("TEMP", "/tmp"), "capchat-pio-build", "cardputer-adv")
BOOT_APP0 = os.path.join(
    os.path.expanduser("~"), ".platformio", "packages",
    "framework-arduinoespressif32", "tools", "partitions", "boot_app0.bin")

DICT_OFF = 0x500000          # 必须和 ime.h 的 IME_FLASH_BASE 一致
DICT_MAGIC = b"PYD1"

SEGMENTS = [
    (0x000000, "bootloader.bin"),
    (0x008000, "partitions.bin"),
    (0x00E000, BOOT_APP0),
    (0x010000, "firmware.bin"),
]


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def dict_blob():
    """词库 = py.idx 原文件 + py.dat 原文件首尾相接（固件按 datBase 自己算偏移）。"""
    for ver in sorted(os.listdir(os.path.join(ROOT, "release")), reverse=True):
        d = os.path.join(ROOT, "release", ver, "pydict")
        single = os.path.join(d, "pydict.bin")
        if os.path.exists(single):
            return single, open(single, "rb").read()
        idx, dat = os.path.join(d, "py.idx"), os.path.join(d, "py.dat")
        if os.path.exists(idx) and os.path.exists(dat):
            blob = open(idx, "rb").read() + open(dat, "rb").read()
            return f"{idx}+{dat}", blob
    sys.exit("找不到词库（release/*/pydict 下要有 pydict.bin 或 py.idx+py.dat）")


def cfg_version(proj):
    """从 <proj>/src/cfg.h 读 FW_VERSION —— 版本号只有一个来源，别在脚本里另抄一份。"""
    p = os.path.join(ROOT, proj, "src", "cfg.h")
    with open(p, encoding="utf-8") as f:
        for line in f:
            if "FW_VERSION" in line and '"' in line:
                return line.split('"')[1]
    raise SystemExit("cfg.h 里找不到 FW_VERSION")


def main():
    src = cfg_version("firmware3")
    ver = sys.argv[1] if len(sys.argv) > 1 else src
    if ver != src:
        sys.exit(f"版本号不一致：cfg.h={src}，命令行={ver}\n"
                 f"       改了功能就必须递增 cfg.h 的 FW_VERSION，否则同一版本号对应两个二进制。")
    with_dict = "--no-dict" not in sys.argv
    out = os.path.join(ROOT, "release", f"capchat-{ver}")
    os.makedirs(out, exist_ok=True)

    blobs = []
    for off, name in SEGMENTS:
        p = name if os.path.isabs(name) else os.path.join(BUILD, name)
        if not os.path.exists(p):
            sys.exit(f"缺文件 {p}\n先跑 cd firmware3 && python -m platformio run")
        blobs.append((off, open(p, "rb").read()))

    if with_dict:
        src, dblob = dict_blob()
        if dblob[:4] != DICT_MAGIC:
            sys.exit(f"词库头不对：{src} 开头是 {dblob[:4]!r}，应为 {DICT_MAGIC!r}")
        blobs.append((DICT_OFF, dblob))

    # 按偏移铺平，空洞补 0xFF（flash 擦除态）—— 和 esptool merge_bin 行为一致
    end = max(off + len(b) for off, b in blobs)
    img = bytearray(b"\xff" * end)
    for off, b in blobs:
        img[off:off + len(b)] = b

    suffix = "" if with_dict else "-lite"
    full = os.path.join(out, f"CapChat-{ver}-full{suffix}.bin")
    open(full, "wb").write(img)

    app = os.path.join(out, f"CapChat-{ver}-app.bin")
    open(app, "wb").write(open(os.path.join(BUILD, "firmware.bin"), "rb").read())

    # ── 静态自检：只看字节，不信"应该没问题" ─────────────────
    data = bytes(img)
    checks = []

    def chk(what, ok, detail=""):
        checks.append((what, bool(ok), detail))

    chk("bootloader 头 0xE9 @0x0", data[0] == 0xE9, f"0x{data[0]:02X}")
    chk("分区表魔数 0xAA50 @0x8000",
        struct.unpack("<H", data[0x8000:0x8002])[0] == 0x50AA,
        f"0x{struct.unpack('<H', data[0x8000:0x8002])[0]:04X}")
    chk("otadata 段长 8KB", len(data[0xE000:0x10000]) == 0x2000)
    chk("app 头 0xE9 @0x10000", data[0x10000] == 0xE9, f"0x{data[0x10000]:02X}")

    appbytes = open(app, "rb").read()
    chk("app 段与 app.bin 字节一致",
        data[0x10000:0x10000 + len(appbytes)] == appbytes)

    if with_dict:
        chk("词库 magic PYD1 @0x500000", data[DICT_OFF:DICT_OFF + 4] == DICT_MAGIC,
            repr(data[DICT_OFF:DICT_OFF + 4]))
        chk("词库整段落盘完整",
            data[DICT_OFF:DICT_OFF + len(dblob)] == dblob,
            f"{len(dblob):,} B")

    # 镜像里不能夹带本机的 WiFi 密码 / API key（NVS 必须是擦除态 0xFF）
    nvs = data[0x9000:0xE000]
    chk("NVS 为空（不会把你的密码和 key 发给别人）", nvs == b"\xff" * 0x5000,
        f"{sum(1 for b in nvs if b != 0xFF)} 字节非空")

    # 分区表要和固件自己的地址假设对得上：app0 必须装得下 app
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
        chk(f"app0 装得下固件（{len(appbytes):,} / {asize:,} B）",
            len(appbytes) <= asize, f"余 {asize - len(appbytes):,} B")
        chk(f"词库不与任何分区重叠（0x{DICT_OFF:06X}..0x{DICT_OFF + len(dblob):06X}）"
            if with_dict else "词库不参与", all(
                not (DICT_OFF < off + size and off < DICT_OFF + (len(dblob) if with_dict else 0))
                for _, off, size in parts.values()))

    # 校验值覆盖目录里所有 bin（含 --no-dict 生成的 -full-lite.bin，存在才算）
    sums = [app, full]
    lite = os.path.join(out, f"CapChat-{ver}-full-lite.bin")
    if os.path.exists(lite) and lite not in sums:
        sums.append(lite)
    with open(os.path.join(out, "SHA256SUMS"), "w", encoding="utf-8", newline="\n") as f:
        for p in sums:
            f.write(f"{sha256(p)}  {os.path.basename(p)}\n")

    print(f"{os.path.basename(full)}  {len(img):,} B  "
          f"({len(img) / 1048576:.2f} MiB)")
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
