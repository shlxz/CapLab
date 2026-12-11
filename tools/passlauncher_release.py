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
            "2.0 起它是一套「基底」：启动屏 + 列表骨架 + 设置/分区/固件管理，\n"
            "对标 M5Launcher 的操作手感（没有 SD、没有 WiFi、只有三颗键的等价物）。\n\n"
            "## 它和 CapTalk 的分工\n\n"
            "| 槽 | 内容 | 谁写 |\n|---|---|---|\n"
            "| `app0` / `ota_0` `0x20000` | **Launcher**（本包） | 只由 USB 写一次 |\n"
            "| `ota_1` `0x1A0000` | 用户固件（CapTalk 等） | Launcher 无线写 |\n\n"
            "上电流程：启动屏（品牌 + 已装固件 + 倒计时条）→ 无操作就切 `ota_1`；\n"
            "按任意键留在 Launcher。用户固件启动时把 otadata 指回 `ota_0`，\n"
            "所以**任何复位都会先经过 Launcher**。连续 6 次「切过去没报到」停止自动启动，\n"
            "启动屏按任意键或串口 `menu` 清零。\n\n"
            "## 首次部署（USB 一次）\n\n"
            "```\n"
            f"esptool.py --port COMx --chip esp32c3 -b 460800 write_flash \\\n"
            f"  0x20000 passlauncher-{ver}-app.bin \\\n"
            "  0x1A0000 <目标 Passport 固件>-app.bin\n"
            "```\n\n"
            "## 按键（三颗：上 / 下 / 确定）\n\n"
            "| 场景 | 上 / 下 | 确定 |\n|---|---|---|\n"
            "| 启动屏 | — | 进入 Launcher（任意键都行）|\n"
            "| 列表页 | 移动（长按连发）| 进入 / 执行 |\n"
            "| 设置页 | 移动 | 进入编辑 |\n"
            "| 设置·编辑态 | 改值 | 完成 |\n"
            "| 确认框 | 取消 | 执行 |\n"
            "| 接收页 | — | 取消接收（会先弹确认框）|\n"
            "| 关于页 | — | 返回（长按清失败计数）|\n\n"
            "## 无线接收（2.x 的核心功能）\n\n"
            "首页「无线接收」进去即武装（窗口 600 s），Cardputer 上的 AP-Flasher 发过来就行。\n"
            "接收页会显示：文件名 / 进度条 / `KB/s` / 剩余秒；写完先做 `esp_ota_end` 与读回 1.2 MB\n"
            "算 SHA-256 对拍，通过了才切槽，然后自己重启进新固件。\n\n"
            "## 设置项（存 NVS `plset`，断电不丢）\n\n"
            "亮度 6 档 / 自动熄屏 0·10·20·30·60·120 s / 自动启动 0·3·6·10·15 s /\n"
            "信道 1–13 / 主题色 青·蓝·橙·紫 / 清除失败计数 / 恢复默认。\n\n"
            "## 串口命令\n\n"
            "`ver` `stat` `cfg` `ui` `apps` `key up|down|ok [long]` `menu` `uninstall`\n"
            "`bright 0-5` `dim 0-5` `auto 0-4` `theme 0-3` `factory` `part` `fwb` `arm`\n"
            "`off` `launch` `boot` `reset` `ch 1-13` `reboot`\n\n"
            "`key` 是给无物理按键时验收 UI 用的注入通道：一整条界面流程都可以纯串口走完。\n\n"
            f"sha256 `{sha}`\n"
        )

    print(f"\n产出 {out}")
    print(f"  大小 {len(data):,} B")
    print(f"  sha256 {sha}")
    print(f"  README {readme}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
