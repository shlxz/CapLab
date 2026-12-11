#!/usr/bin/env python3
"""AP-Flasher 出包 —— 产出可以直接丢进 SD 卡的 Launcher app。

    python tools/apflasher_release.py            # 版本号取 firmware6/src/cfg.h
    python tools/apflasher_release.py 1.0.1      # 显式指定

产物：release/apflash-<ver>/apflash-<ver>-app.bin
      （**只有 app 镜像**。Launcher 只认这个；merged/full.bin 会被它裁，
       而且我们的发送端也会主动拒绝 full.bin）

为什么这个脚本必须带一堆断言：
  · 这是唯一会被送进 SD 卡、再被无线写进另一台设备的二进制
  · 两台设备的镜像都是 1MB 上下、都叫 app.bin，看文件名分不出谁是谁
  · 写错芯片 = 变砖，而变砖需要拆机接线
"""

import hashlib
import os
import re
import struct
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.path.join(os.environ.get("TEMP", "/tmp"),
                   "apflasher-pio-build", "cardputer-adv", "firmware.bin")
CFG = os.path.join(ROOT, "firmware6", "src", "cfg.h")


def main():
    ver = sys.argv[1] if len(sys.argv) > 1 else None
    if not ver:
        s = open(CFG, encoding="utf-8").read()
        m = re.search(r'FW_VERSION\s*=\s*"([^"]+)"', s)
        if not m:
            sys.exit("读不到 firmware6/src/cfg.h 里的 FW_VERSION")
        ver = m.group(1)

    if not os.path.exists(BIN):
        sys.exit("找不到 %s —— 先跑 `python -m platformio run -d firmware6`" % BIN)

    blob = open(BIN, "rb").read()
    size = len(blob)

    checks = []
    checks.append(("首字节 0xE9（app 镜像）", blob[:1] == b"\xE9"))
    cid = struct.unpack_from("<H", blob, 12)[0] if size > 14 else -1
    checks.append(("chip_id == 9（ESP32-S3，这是 Cardputer 自己）", cid == 9))
    checks.append(("不是 merged（0x8000 处不是分区表 magic）",
                   not (size > 0x8002 and blob[0x8000:0x8002] == b"\xaa\x50")))
    checks.append(("装得进 1.5MB（Launcher 动态槽远超这个数，留个上限防意外）",
                   size <= 0x180000))

    ok = True
    for n, v in checks:
        print("  [%s] %s" % ("PASS" if v else "FAIL", n))
        ok &= v
    if not ok:
        sys.exit("出包前自检失败，停手")

    outdir = os.path.join(ROOT, "release", "apflash-%s" % ver)
    os.makedirs(outdir, exist_ok=True)
    out = os.path.join(outdir, "apflash-%s-app.bin" % ver)
    open(out, "wb").write(blob)

    sha = hashlib.sha256(blob).hexdigest()
    print("\n产出 %s" % out)
    print("  大小 %d B（%.0fKB）" % (size, size / 1024))
    print("  sha256 %s" % sha)

    readme = os.path.join(outdir, "README.md")
    with open(readme, "w", encoding="utf-8", newline="") as f:
        f.write(
            "# AP-Flasher %s\n\n"
            "Cardputer ADV 上的“无线刷机器”：把 SD 卡里的 Passport app 镜像\n"
            "经 ESP-NOW 发给 AI Passport，由它写到 A/B 槽的另一半并校验。\n\n"
            "## 它和 Passport Launcher 的分工\n\n"
            "| 角色 | 在哪台机器上 | 干什么 |\n|---|---|---|\n"
            "| **AP-Flasher**（本包，装在 Cardputer 的 ota 槽 `0x170000`）| Cardputer | 选文件、发帧、显示进度与结果 |\n"
            "| **Passport Launcher**（占 Passport 的 `app0`）| AI Passport | 武装接收、写 `ota_1`、读回校验、切槽 |\n\n"
            "两者都要在：Launcher 让 Passport 不必进聊天固件就能收，Flasher 让 Cardputer 不必连电脑就能发。\n\n"
            "## 安装（Cardputer 侧，USB 一次）\n\n"
            "```\n"
            "esptool.py --chip esp32s3 -p COM7 -b 921600 write_flash 0x170000 apflash-%s-app.bin\n"
            "```\n\n"
            "这道 stub 时好时坏：`-b 460800` 报 `Unable to verify flash chip connection` 时，\n"
            "换 `-b 921600`（或 `57600`）多半立刻成功；`--no-stub` 只能读不能写。\n\n"
            "## 固件放哪\n\n"
            "```\n"
            "/apfw/       ← 要发的 *-app.bin（Flasher 默认扫这个目录）\n"
            "/apfw-usb/   ← 超 1.5MB 或整包，只能电脑 USB 刷，放这里免得混进列表\n"
            "```\n\n"
            "怎么把文件写进 SD（Cardputer 没有 USB 大容量存储）：见 `docs/Passport-SD卡.md`\n"
            "（`tools/sdfw` + `tools/sdnet.py`，WiFi 实测 400 KB/s）。\n\n"
            "## 用法\n\n"
            "1. **Passport 先武装**：上电 → 启动屏按任意键 → 首页「无线接收」（进去即武装），\n"
            "   屏上显示「等待发送端 / 窗口剩余 600 s」。串口等价命令：`arm`。\n"
            "2. **Cardputer**：进 AP-Flasher → `;` `.` 选文件 → `ENTER`。\n"
            "   选中即体检：`OK: C3 app, <=1.5MB` 或直接标红原因（`full.bin: use *-app.bin` 等）。\n"
            "3. 传完 Passport 自己校验 SHA-256，通过才切槽重启进新固件。\n"
            "4. 结果页按 `R` 重启回 Cardputer 原来的固件。\n\n"
            "实测：**1.15 MB / 23.7 s ≈ 49 KB/s**（4 KB 块 + 停等 ACK，瓶颈是接收端 flash 写）。\n"
            "全自动端到端验收：`python tools/wireless_e2e.py --name <文件名>`。\n\n"
            "## 结果页怎么读（1.1.1 起只看设备回执）\n\n"
            "| 屏上写的 | 判据 | 含义 |\n|---|---|---|\n"
            "| `INSTALLED` | 设备回了 `BYE` 且 `ok=1` | 它读回算过 SHA-256、切了槽、2 秒后重启 |\n"
            "| `CHECK FAILED` | 设备回 `ok=0` | 写进去的内容对不上，**没切槽**，旧固件还在 |\n"
            "| `SENT (unconfirmed)` | 字节发齐但没等到回执 | 可能已装好（屏上看一眼再决定）|\n"
            "| `FAILED` | 没发完 | `hello timeout` = 接收端没武装；`receiver rejected` = 判据不过 |\n\n"
            "失败时**旧固件一定还在**：切槽只发生在整包校验通过之后。\n\n"
            "## 如果新固件起不来\n\n"
            "- 我们自己的固件（CapTalk 0.4.7+）：启动早期把 otadata 指回 `app0`，复位即回 Launcher；\n"
            "  `bootguard` 再兜一层（连续 3 次没跑满 10 秒自动回滚）。\n"
            "- 别人的 app：里面没有这段代码，`otadata` 留在 `ota_1`，之后复位都绕过 Launcher。\n"
            "  **不用整片重刷**：把 `0xE000`（8 KB）与 `0x1A0000` 头 4 KB 都写成 `0xFF` 即可回落 `app0`。\n\n"
            "⚠ **一次只武装一台 Passport**：帧是广播的，同信道第二台已武装的机器会跟着收一份。\n\n"
            "## 只吃什么\n\n"
            "- **app-only** 镜像（`*-app.bin`），`*-full.bin` 一律拒（`0x8000` 处是 `AA 50`）\n"
            "- `chip_id == 5`（ESP32-C3）\n"
            "- ≤ 1.5 MB（`ota_1` 槽容量）\n\n"
            "四条在**选中文件时**就判，不合格一帧都不发。其中「S3 的包发给 C3」最危险：\n"
            "两者体积相近、文件名相近，只有镜像头里的 chip_id 能分辨。\n\n"
            "## 按键 / 串口\n\n"
            "| 键 | 作用 |\n|---|---|\n"
            "| `;` / `.` | 上下选文件 |\n"
            "| `ENTER` | 开始发送 |\n"
            "| `R` | 重扫 SD；结果页里是“重启回 Launcher” |\n\n"
            "## 串口（排错用，115200）\n\n"
            "`ver` · `ls` · `sd` · `sel <n>` · `go` · `stat` · `ch <1..13>` · `reboot`\n\n"
            "---\n\n"
            "sha256: `%s`\n" % (ver, ver, sha))
    print("  README %s" % readme)


if __name__ == "__main__":
    main()
