#!/usr/bin/env python3
"""把 firmware8 的编译产物整理成发布包。

产物：
  release/bookreader-<ver>/
    BookReader-Passport-<ver>-app.bin   写到 0x1A0000（ota_1），可无线刷
    SHA256SUMS.txt
    README.md

版本号从 src/cfg.h 的 FW_VERSION 读，且与命令行核对 —— 上次
captalk_passport_release.py 硬编码默认 0.1.0 把别人的包覆盖了，这里别重犯。
"""
import argparse
import hashlib
import os
import re
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, "firmware8")
CFG = os.path.join(SRC, "src", "cfg.h")


def cfg_version():
    t = open(CFG, encoding="utf-8").read()
    m = re.search(r'FW_VERSION\s*=\s*"([^"]+)"', t)
    if not m:
        raise SystemExit("cfg.h 里没找到 FW_VERSION")
    return m.group(1)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ver", default="", help="与 cfg.h 核对用的版本号")
    ap.add_argument("--bin", default="", help="指定 firmware.bin（默认为 platformio 的 build_dir）")
    a = ap.parse_args()

    ver = cfg_version()
    if a.ver and a.ver != ver:
        raise SystemExit(f"版本不一致：命令行 {a.ver} / cfg.h {ver}")

    src = a.bin
    if not src:
        build = os.environ.get("TEMP", "/tmp")
        src = os.path.join(build, "bookreader-passport-build", "aipassport", "firmware.bin")
    if not os.path.exists(src):
        raise SystemExit(f"找不到 {src}，先跑 platformio run -d firmware8")

    out = os.path.join(ROOT, "release", f"bookreader-{ver}")
    os.makedirs(out, exist_ok=True)
    name = f"BookReader-Passport-{ver}-app.bin"
    dst = os.path.join(out, name)
    shutil.copyfile(src, dst)

    data = open(dst, "rb").read()
    sha = hashlib.sha256(data).hexdigest()
    with open(os.path.join(out, "SHA256SUMS.txt"), "w", encoding="utf-8", newline="\n") as f:
        f.write(f"{sha}  {name}\n")

    print(f"app  : {dst}")
    print(f"size : {len(data):,} B  ({100*len(data)/1572864:.1f}% of ota_1 的 1.5MB)")
    print(f"sha256: {sha}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
