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
            "## 安装\n\n"
            "1. SD 卡格式：**FAT32 / MBR / ≤32GB**（SDHC）。\n"
            "2. 把 `apflash-%s-app.bin` 复制到 SD 卡 **根目录**（Launcher 的 `SD` 菜单默认\n"
            "   只显示 .bin，一进去就能看到；放子目录也能装，但要先点进那个目录）。\n"
            "3. 插卡开机 → Launcher 菜单 → `SD` → 选中这个 bin → 安装。\n"
            "4. 之后从 Launcher 卡片列表里选 AP-Flasher 启动。\n\n"
            "> `/apfw/` 是**目标固件**的存放目录，不需要手动新建：flasher 第一次运行时会\n"
            "> 自动在卡上创建。把要发的 Passport bin 放进去即可（放根目录也能扫到，\n"
            "> 只是和其它 bin 混在一起容易选错）。\n\n"
            "## 用法\n\n"
            "1. **先在 Passport 上进接收态**：设置页（长按上键）→ 第 7 项“固件接收” → 确定。\n"
            "   聊天页状态栏会出现 `刷机就绪 120s` 倒计时。\n"
            "2. Cardputer 进 AP-Flasher → 选 `/apfw/` 里的目标 bin → 确定。\n"
            "3. 约 20 秒（1.15MB，实测 59 KB/s）。结束后 Passport 自己重启进新固件。\n"
            "4. Cardputer 按 `R` 重启回 Launcher。\n\n"
            "## 失败怎么办\n\n"
            "| 屏上写的 | 含义 / 动作 |\n|---|---|\n"
            "| `hello timeout` | 接收端没应答。**重启 Passport**（长按确定或断电）再重新进接收态，原样重跑。"
            "不要反复按发送 —— 实测这一条重启就好，与镜像/分区无关。 |\n"
            "| `receiver rejected` | 接收端拒收：多半是镜像 chip_id 不对、超大，或它正在收另一包。 |\n"
            "| `flash write fail` | 接收端写 flash 出错。旧固件仍可用（A/B 双槽没被擦）。 |\n"
            "| `block retry limit` / `block timeout` | 空口太差或对方卡住：靠近些、重启接收端再试。 |\n\n"
            "失败时**旧固件一定还在**：镜像只写进另一个槽，切槽发生在整包校验通过之后。\n\n"
            "## 如果新固件起不来\n\n"
            "Passport 0.4.7 起带 `bootguard`：新固件连续 3 次没能稳定跑满 10 秒，\n"
            "它会**自动把 boot 切回上一个可用版本**并重启（串口能看到 `bootguard 回滚 -> 槽 0`）。\n"
            "所以传完之后画面不对，先等 30 秒看它会不会自己退回旧版；\n"
            "它救不了的情况只有一种：刷进来的是**别人的 app**（里面没有这段代码）。\n\n"
            "⚠ **一次只武装一台 Passport**：帧是广播的，同一信道里第二台已武装的机器会跟着收一份。\n\n"
            "## 只吃什么\n\n"
            "- **app-only** 镜像（`*-app.bin`），不能是 `*-full.bin`\n"
            "- `chip_id == 5`（ESP32-C3，即 Passport 自己）\n"
            "- ≤ 1.5MB\n\n"
            "三条任一不符，界面上直接标红并且**一帧都不发**。\n"
            "其中“S3 的包发给 C3”是最危险的一种：两者体积相近、文件名相近，\n"
            "只有镜像头里的 chip_id 能分辨。\n\n"
            "## 按键\n\n"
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
