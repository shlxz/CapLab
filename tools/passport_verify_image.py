#!/usr/bin/env python3
"""把设备 flash 里的 app 读回来，和发布包里的 bin 逐字节比。

    python tools/passport_verify_image.py                 # 比 release/captalk-passport-<源码版本>/
    python tools/passport_verify_image.py --port COM6
    python tools/passport_verify_image.py --bin path/to/app.bin

为什么需要它：esptool 在**写错偏移**时也会报 `Hash of data verified`，
以前真的踩过一次 —— 设备跑的是上一版，而所有测试都绿得毫不相关。
写的时候校验过，不等于**现在**设备里还是那份；这一条把"发布包 == 设备内容"
变成可复现的 sha256，而不是"应该没错"。

读法沿用 `flash_passport.read_flash_chunks`：C3 的 USB-Serial-JTAG 单次连续读
3MB 会在 62% 报 CRC 失败，必须 256KB 分块 + 每段重试。
"""
import argparse
import hashlib
import os
import re
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from flash_passport import read_flash_chunks  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
APP_OFF = 0x20000


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default=os.environ.get("PASSPORT_PORT", "COM6"))
    ap.add_argument("--bin", default="", help="要比的 app.bin（默认找 release 里源码版本那个）")
    a = ap.parse_args()

    if a.bin:
        ref = a.bin
    else:
        m = re.search(r'FW_VERSION\s*=\s*"([^"]+)"',
                      open(os.path.join(ROOT, "firmware5", "src", "cfg.h"), encoding="utf-8").read())
        ver = m.group(1) if m else "?"
        ref = os.path.join(ROOT, "release", "captalk-passport-%s" % ver,
                           "CapTalk-Passport-%s-app.bin" % ver)
    if not os.path.exists(ref):
        sys.exit("找不到要比的 bin：%s" % ref)

    size = os.path.getsize(ref)
    print("参考：%s  %s B  sha256 %s" % (os.path.relpath(ref, ROOT), format(size, ","),
                                         sha256(ref)[:16]) + "…")
    tmp = os.path.join(tempfile.gettempdir(), "_passport_readback.bin")
    if os.path.exists(tmp):
        os.remove(tmp)
    print("从 %s 的 0x%X 读回 %s B（256KB 分块，ROM 模式）…" % (a.port, APP_OFF, format(size, ",")))
    ok, msg = read_flash_chunks(a.port, APP_OFF, size, tmp)
    if not ok:
        sys.exit("读回失败：%s" % msg)
    got = open(tmp, "rb").read()
    want = open(ref, "rb").read()
    sh = sha256(tmp)
    print("读回：%s B  sha256 %s…" % (format(len(got), ","), sh[:16]))
    if got == want:
        print("\n[PASS] 设备内容 == 发布包，字节一致 → 现在跑的就是这份 bin")
        return 0
    # 不一致就定位第一处差异，别只说"不一样"
    if len(got) != len(want):
        print("\n[FAIL] 长度不同：设备 %d / 包 %d" % (len(got), len(want)))
    diff = next((i for i in range(min(len(got), len(want))) if got[i] != want[i]), None)
    if diff is not None:
        print("[FAIL] 第一处差异在 0x%X：设备 0x%02X / 包 0x%02X"
              % (diff, got[diff], want[diff]))
        lo = max(0, diff - 16)
        print("       设备 %s" % got[lo:diff + 16].hex())
        print("       包   %s" % want[lo:diff + 16].hex())
    return 1


if __name__ == "__main__":
    sys.exit(main())
