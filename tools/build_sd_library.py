#!/usr/bin/env python3
"""把扫到的社区固件整理成一张 SD 卡上能直接用的「固件库」。

输入：`temp/community/*-app.bin`（tools/split_fw_app.py 切出来的 app 段）
      `temp/fwscan/raw/*.bin`（原始发布包）
输出：`release/community/`（**已 .gitignore，不入库**）：
      * 9 个 ≤1.5MB 的 app 段 —— 直接进 SD `/apfw`，Cardputer 无线刷
      * 5 个 >1.5MB 的 app 段 —— 进 `/apfw-usb`，只能 USB 刷
      * 3 个没有常规分区表的整包 —— 进 `/apfw-usb`，只能 USB 刷
      * INDEX.md —— 每个包的来源、大小、能不能无线刷

判据与 apflash / fwbsrv 完全一致（首字节 0xE9、chip_id==5、0x8000 不是分区表、
≤1536KB），不另立一套。

    python tools/build_sd_library.py
"""
import hashlib
import os
import re
import shutil
import struct
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
COMM = os.path.join(ROOT, "temp", "community")
RAW = os.path.join(ROOT, "temp", "fwscan", "raw")
OUT = os.path.join(ROOT, "release", "community")
MAX_SLOT = 1536 * 1024

# (slug, 名称, 版本, 来源仓库, 切片来源; None 表示整包)
CATALOG = [
    ("pipboy-clock",        "Pipboy Living Clock", "0.6.1",  "ricroad/folotoy-pipboy-living-clock", "PipboyClock-0.6.1-app.bin"),
    ("codex-passport",      "Codex Passport",      "1.0.0",  "PHalfStudio/Codex-Passport",          "CodexPassport-1.0.0-app.bin"),
    ("codex-buddy",         "FoloToy Codex Buddy", "1.0.1",  "bingkina/FoloToy-Codex-Buddy",        "CodexBuddy-1.0.1-app.bin"),
    ("metapass",            "MetaPass",            "2.4.0",  "alexwwang/meta-pass",                 "MetaPass-2.4.0-app.bin"),
    ("macos-voice-remote",  "macOS Voice Remote",  "0.1.1",  "（社区整理）",                          "MacVoiceRemote-0.1.1-app.bin"),
    ("vibe-typeless",       "Vibe Typeless",       "0.4.2",  "（社区整理）",                          "VibeTypeless-0.4.2-app.bin"),
    ("niulai",              "Niulai 语音助手",      "0.2.0",  "JollySun/folo-ai-passport-niulai",    "Niulai-0.2.0-app.bin"),
    ("pocket-calendar",     "Pocket Calendar",     "0.1.0",  "fanquanpp/FoloToy-calendar",          "PocketCalendar-0.1.0-app.bin"),
    ("passport-tv",         "Passport TV",         "1.3.0",  "zpdeng1020-coder/ai-passport-tv",     "PassportTV-1.3.0-app.bin"),
    ("cyberyao",            "CyberYAO",            "1.3.0",  "XadillaX/CyberYAO",                   "CyberYAO-1.3.0-app.bin"),
    ("qoder-passport",      "Qoder Passport",      "0.1.0",  "kunlun322/Qoder-Passport",            "QoderPassport-0.1.0-app.bin"),
    ("vibe-companion",      "FoloToy Vibe Companion", "1.0.3", "lialun/folotoy-vibe-companion",     "VibeCompanion-1.0.3-app.bin"),
    ("passport-os",         "Passport OS",         "0.1.0",  "manchunx7-bit/passport-os",           "PassportOS-0.1.0-app.bin"),
    ("tokens-kanban",       "Tokens Kanban",       "v33",    "GreentailTohru-arch/Tokens-Kanban",   "TokensKanban-33-app.bin"),
    ("all-in-one",          "AI Passport All-in-One", "0.5.52", "KevinCJM/ai-passport-all-in-one",
     "KevinCJM__ai-passport-all-in-one__passport_device.bin"),
    ("muse-passport",       "Muse Passport",       "1.0.5",  "FalkoWing/muse-passport",
     "FalkoWing__muse-passport__Muse-Passport-1.0.5-full.bin"),
    ("codex-companion",     "Codex Passport Companion", "0.2.6", "gycodex/codex-passport-companion",
     "gycodex__codex-passport-companion__FoloToy-AI-Passport-v0.2.6.bin"),
]


def judge(path):
    """返回 (ok_wireless, 原因)。与 apflash/fwbsrv 的判据逐条对应。"""
    n = os.path.getsize(path)
    with open(path, "rb") as f:
        head = f.read(0x8002)
    if len(head) < 0x8002:
        return False, "文件太小"
    if head[0] != 0xE9:
        return False, "首字节 0x%02X（不是 app 镜像）" % head[0]
    chip = struct.unpack("<H", head[12:14])[0]
    if chip != 5:
        return False, "chip=%d（不是 ESP32-C3）" % chip
    if head[0x8000:0x8002] == b"\xaa\x50":
        return False, "0x8000 是分区表（整包镜像）"
    if n > MAX_SLOT:
        return False, "%.2f MB 超 ota_1 的 1.5 MB" % (n / 1048576)
    return True, "ok"


def main():
    if not os.path.isdir(COMM):
        sys.exit("先跑 tools/split_fw_app.py 切出 temp/community/")
    os.makedirs(OUT, exist_ok=True)

    rows = []
    for slug, name, ver, repo, src in CATALOG:
        p = os.path.join(COMM, src)
        if not os.path.exists(p):
            p = os.path.join(RAW, src)
        if not os.path.exists(p):
            print("  [MISS] %s -> %s" % (slug, src))
            continue
        wifi, why = judge(p)
        dst_name = "%s-%s%s" % (slug, ver, "-app.bin" if wifi or "app" in src else "-full.bin")
        dst = os.path.join(OUT, dst_name)
        # 内容相同的直接复制（判据已过，不重打包）
        shutil.copyfile(p, dst)
        sha = hashlib.sha256(open(dst, "rb").read()).hexdigest()
        rows.append({
            "slug": slug, "name": name, "ver": ver, "repo": repo,
            "file": dst_name, "size": os.path.getsize(dst),
            "wifi": wifi, "why": why, "sha": sha,
        })
        print("  %-22s %-24s %6.2f MB  %s%s"
              % (slug, dst_name, os.path.getsize(dst) / 1048576,
                 "无线可刷" if wifi else "只能 USB", "" if wifi else "（" + why + "）"))

    wifi_rows = [r for r in rows if r["wifi"]]
    usb_rows = [r for r in rows if not r["wifi"]]

    lines = []
    lines.append("# AI Passport 社区固件库")
    lines.append("")
    lines.append("SD 卡上的摆放（`/apfw` 是 Cardputer 的 AP-Flasher 默认扫描目录）：")
    lines.append("")
    lines.append("| 目录 | 内容 | 怎么装 |")
    lines.append("|---|---|---|")
    lines.append("| `/apfw` | 上表里「无线可刷」的那 %d 个 | Cardputer 上 AP-Flasher 选文件 → 确定 |" % len(wifi_rows))
    lines.append("| `/apfw-usb` | 只能 USB 的 %d 个 | 电脑 esptool 写 `0x0` 整片（app 段写 `0x20000`）|" % len(usb_rows))
    lines.append("| `/passport-restore` | Launcher 回程票 + CapTalk | 一次写 `0x0` 回到基线 |")
    lines.append("")
    lines.append("## 无线可刷（app 段 ≤1.5MB，Cardputer → Passport）")
    lines.append("")
    lines.append("| 名称 | 版本 | 大小 | 来源 | sha256 |")
    lines.append("|---|---|---|---|---|")
    for r in wifi_rows:
        lines.append("| %s | %s | %.2f MB | %s | `%s` |"
                     % (r["name"], r["ver"], r["size"] / 1048576, r["repo"], r["sha"][:16]))
    lines.append("")
    lines.append("## 只能 USB（%d 个）" % len(usb_rows))
    lines.append("")
    lines.append("| 名称 | 版本 | 大小 | 原因 | 来源 |")
    lines.append("|---|---|---|---|---|")
    for r in usb_rows:
        lines.append("| %s | %s | %.2f MB | %s | %s |"
                     % (r["name"], r["ver"], r["size"] / 1048576, r["why"], r["repo"]))
    lines.append("")
    lines.append("为什么要分两堆：无线通道（`fwb` v1）只写 `ota_1`，那个槽就是 1.5MB；")
    lines.append("而且 `esp_ota_begin` 只认单个 app 镜像，整包（含分区表）会被判据挡掉。")
    lines.append("超了就只能 USB 整片写 —— 那会**换掉整张分区表**，玩完要用回程票写回 `0x0`。")
    open(os.path.join(OUT, "INDEX.md"), "w", encoding="utf-8", newline="\n").write("\n".join(lines) + "\n")
    print("\n  %d 可无线 / %d 只能 USB  → %s" % (len(wifi_rows), len(usb_rows), OUT))
    print("  清单 %s" % os.path.join(OUT, "INDEX.md"))
    return 0


if __name__ == "__main__":
    sys.exit(main())
