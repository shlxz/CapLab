#!/usr/bin/env python3
"""Passport Launcher 出包：编译产物 → release/pl-<ver>/passlauncher-<ver>-app.bin

自检四件事（和 captalk 出包同一套判据，少一条就可能把设备写废）：
  1. 首字节 0xE9（镜像 magic）
  2. 0x0C 处 chip_id == 5（ESP32-C3）—— 防止把 S3 的包发给 C3
  3. 0x8000 处不是 0xAA50（否则是 merged/full.bin，不能当 app 单包烧）
  4. 大小 ≤ 1.5MB（app0 / ota_1 槽容量）

用法：
  python tools/passlauncher_release.py            # 用 cfg.h 里的版本号
  python tools/passlauncher_release.py 1.0.1      # 指定版本（同时校验与源码一致）
"""
import os
import re
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PROJ = os.path.join(ROOT, "firmware7")
TMP = os.environ.get("TEMP", "/tmp")
BIN = os.path.join(TMP, "passlauncher-build", "aipassport", "firmware.bin")


def cfg_version():
    txt = open(os.path.join(PROJ, "src", "cfg.h"), encoding="utf-8").read()
    m = re.search(r'FW_VERSION\s*=\s*"([^"]+)"', txt)
    return m.group(1) if m else "?"


def main():
    ver_src = cfg_version()
    ver = sys.argv[1] if len(sys.argv) > 1 else ver_src
    if ver != ver_src:
        print(f"[FAIL] 版本号不一致：cfg.h={ver_src}，命令行={ver}")
        print("       改了功能就必须递增 cfg.h 的 FW_VERSION，否则同一版本号对应两个二进制。")
        return 1

    print(f"=== 出包 Passport Launcher {ver} ===")
    r = subprocess.run([sys.executable, "-m", "platformio", "run", "-d", PROJ],
                       capture_output=True, text=True)
    tail = (r.stdout or "") + (r.stderr or "")
    if r.returncode != 0:
        print("[FAIL] 编译失败")
        print(tail[-1500:])
        return 1
    if not os.path.exists(BIN):
        print(f"[FAIL] 找不到编译产物 {BIN}")
        return 1

    data = open(BIN, "rb").read()
    ok = True

    if data[0] != 0xE9:
        print(f"[FAIL] 首字节 {data[0]:#04x}，不是 0xE9")
        ok = False
    else:
        print("  [PASS] 镜像 magic 0xE9")

    chip = data[12] | (data[13] << 8)
    if chip != 5:
        print(f"[FAIL] chip_id={chip}，不是 ESP32-C3(5)")
        ok = False
    else:
        print("  [PASS] chip_id == 5（ESP32-C3）")

    if len(data) >= 0x8002 and data[0x8000:0x8002] == b"\xaa\x50":
        print("[FAIL] 0x8000 处是分区表 magic —— 这是 merged 包，不能当 app 烧")
        ok = False
    else:
        print("  [PASS] 不是 merged")

    if len(data) > 0x180000:
        print(f"[FAIL] {len(data)} B 超过 1.5MB 槽容量")
        ok = False
    else:
        print(f"  [PASS] {len(data):,} B，装得进 1.5MB 槽（余 {0x180000 - len(data):,} B）")

    if not ok:
        return 1

    import hashlib
    sha = hashlib.sha256(data).hexdigest()
    outdir = os.path.join(ROOT, "release", f"pl-{ver}")
    os.makedirs(outdir, exist_ok=True)
    out = os.path.join(outdir, f"passlauncher-{ver}-app.bin")
    shutil.copyfile(BIN, out)

    readme = os.path.join(outdir, "README.md")
    with open(readme, "w", encoding="utf-8", newline="") as f:
        f.write(
            f"# Passport Launcher {ver}\n\n"
            "AI Passport（ESP32-C3）上的独立启动器 / 无线刷机器。\n"
            "**不依赖 CapTalk** —— 刷机时它自己在跑，不需要进任何聊天固件的菜单。\n\n"
            "## 它和 CapTalk 的分工\n\n"
            "| 槽 | 内容 | 谁写 |\n|---|---|---|\n"
            "| `app0` / `ota_0` `0x20000` | **Launcher**（本包） | 只由 USB 写一次 |\n"
            "| `ota_1` `0x1A0000` | 用户固件（CapTalk 等） | Launcher 无线写 |\n\n"
            "上电流程：Launcher 起 → 6 秒倒计时（可按键取消）→ 切 `ota_1` 启动用户固件；\n"
            "用户固件启动时把 otadata 指回 `ota_0`，所以**任何复位都会先经过 Launcher**。\n"
            "连续 3 次「切过去没报到」就停止自动启动，停在菜单等你重刷。\n\n"
            "## 首次部署（USB 一次）\n\n"
            "```\n"
            f"esptool.py --port COMx --chip esp32c3 -b 460800 write_flash \\\n"
            f"  0x20000 passlauncher-{ver}-app.bin \\\n"
            "  0x1A0000 <目标 Passport 固件>-app.bin\n"
            "```\n"
            "然后 `write_flash 0xE000` 不需要动：Launcher 起来会自己接管。\n\n"
            "## 按键\n\n"
            "| 键 | 菜单页 | 接收页 | 信息页 |\n|---|---|---|---|\n"
            "| 上 / 下 | 移动 | — | — |\n"
            "| 确定 | 执行 | 取消接收 | 返回（长按清失败计数）|\n\n"
            "## 串口命令\n\n"
            "`ver` `stat` `part` `fwb` `arm` `off` `launch` `boot` `reset` `ch <1-13>` `reboot`\n\n"
            f"sha256 `{sha}`\n"
        )

    print(f"\n产出 {out}")
    print(f"  大小 {len(data):,} B")
    print(f"  sha256 {sha}")
    print(f"  README {readme}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
