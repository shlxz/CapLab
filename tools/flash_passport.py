#!/usr/bin/env python3
"""把 CapTalk-Passport 固件烧到 FoloToy AI Passport（ESP32-C3）。

和 Cardputer 那台根本不是一套东西，所以这个脚本单独一份：

  Cardputer ADV   ESP32-S3 / app0 @0x10000 / 320KB RAM + PSRAM
  AI Passport     ESP32-C3 / app0 @0x20000 / 400KB RAM 无 PSRAM

偏移不一样，**刷错板子的固件 esptool 不会拦**（它只管把字节写进去），
所以这里烧之前先读 chip_id：C3 是 5、S3 是 9。对不上直接退出。

用法：
    python tools/flash_passport.py                  # 自动找口，烧 app 分区
    python tools/flash_passport.py --full           # 整片烧（含分区表/bootloader，0x0）
    python tools/flash_passport.py --port COM5 --list
    python tools/flash_passport.py --bin x.bin
"""

import argparse
import os
import re
import struct
import subprocess
import sys
import tempfile
import time

import serial.tools.list_ports as list_ports

ESPTOOL_CANDIDATES = [
    os.path.expanduser("~/.platformio/packages/tool-esptoolpy/esptool.py"),
    os.path.expanduser("~/.platformio/packages/tool-esptoolpy/esptool"),
]

CHIP_C3 = 5
CHIP_NAMES = {5: "esp32c3", 9: "esp32s3", 0: "esp32", 2: "esp32s2",
              12: "esp32c2", 13: "esp32c6", 16: "esp32h2",
              18: "esp32p4", 20: "esp32c61"}

TYPE_APP = 0
SUB_OTA = {0x00, 0x10, 0x11, 0x20}


def esptool() -> str:
    for p in ESPTOOL_CANDIDATES:
        if os.path.exists(p):
            return p
    sys.exit("找不到 esptool，先跑一次 `cd firmware5 && python -m platformio run` 装依赖")


def real_ports():
    """排除蓝牙虚拟串口 —— 它们也在 list_ports 里，但连上去没人应答。"""
    out = []
    for p in list_ports.comports():
        if "BTHENUM" in (p.hwid or "").upper():
            continue
        out.append(p.device)
    return out


def pick_port(explicit=None):
    if explicit:
        return explicit
    ports = real_ports()
    if len(ports) == 1:
        return ports[0]
    if not ports:
        sys.exit("没有可用的 USB 串口。\n"
                 "  · 确认用的是**数据线**（很多 C 口线只有电源）\n"
                 "  · 确认插的是板子上的 USB 口，不是另一块板子的\n"
                 "  · 按住 BOOT 再按一下 RESET 进下载模式试试")
    sys.exit("有多个串口，用 --port 指定：" + " ".join(ports))


def run_esptool(args, port, chip="esp32c3", baud=None, no_stub=False):
    """先按默认方式跑，失败就退到 --no-stub 重试一次。

    C3 的原生 USB-Serial-JTAG 也能跑 stub，但不同批次板子的复位电路差别很大
    （有的把 EN 接到了 CH343 的 DTR 上，有的是纯 EN 按键）。退一级比让用户猜好。

    no_stub=True 用于**读 flash**：这台板子（官方 BSP，USB-JTAG）在 stub 模式下
    读 flash 会稳定掉字节 —— 报 `Corrupt data, expected 0x1000 but received 0xf08`，
    115200 也一样。ROM 模式慢一半但一次都没错。
    """
    base = [sys.executable, esptool(), "--chip", chip, "--port", port]
    last = ""
    if no_stub:
        attempts = [["--no-stub", "--before", "default_reset"]]
    else:
        attempts = [["--before", "default_reset"],
                    ["--before", "usb_reset"],
                    ["--no-stub", "--before", "default_reset"]]
    for extra in attempts:
        cmd = base + (["--baud", str(baud)] if baud else []) + extra
        argv = list(args)
        # ★ ROM（--no-stub）不支持压缩写入：带压缩会报
        #   `Failed to write compressed data to flash after seq N (result was C700: Inflate error)`
        #   注意 `--no-compress` 不是全局开关，它属于 write_flash 子命令（esptool 4.x），
        #   放在子命令后面；放前面会被 argparse 判成 unrecognized。
        if "--no-stub" in extra and argv and argv[0] in ("write_flash", "verify_flash"):
            argv = [argv[0], "--no-compress"] + argv[1:]
        cmd += ["--after", "hard_reset"] + argv
        r = subprocess.run(cmd, capture_output=True, text=True)
        out = r.stdout + r.stderr
        last = out
        if r.returncode == 0:
            return True, out
        if not any(k in out for k in ("No serial data received", "Failed to connect",
                                      "Unable to verify flash chip connection",
                                      "Invalid head of packet", "Corrupt data",
                                      "Inflate error", "Failed to write",
                                      "Failed to read flash block",
                                      "CRC or checksum was invalid")):
            break            # 真错了（比如偏移越界），换模式没用
    return False, last


def chip_id(port):
    """读芯片型号。注意不能用「名字包含匹配」—— 'esp32' 是 'esp32-c3' 的子串，
    按字典顺序遍历会先命中 esp32，把 C3 报成初代 ESP32（这个 bug 真踩过）。"""
    ok, out = run_esptool(["chip_id"], port, baud=115200)
    if not ok:
        return None, out
    low = out.lower()
    m = re.search(r"esp32-([a-z0-9]+)", low)
    if m:
        name = "esp32" + m.group(1)          # esp32c3 / esp32s3 / esp32c6 ...
        for cid, n in CHIP_NAMES.items():
            if n == name:
                return cid, out
    if re.search(r"chip is esp32 \(|chip type:\s*esp32\b", low):
        return 0, out
    return None, out


def read_flash_chunks(port, offset, size, path, chunk=0x40000):
    """分块读 flash 并自带重试。

    为什么不能一次读完：这块板子（C3 原生 USB-Serial-JTAG）读 3MB 会在中途
    报 `Failed to read flash block (result was 01090000: CRC or checksum was invalid)`，
    62% 处准时翻车。不是 stub 的问题（no_stub 也一样），是**单次长时间连续读**
    本身不稳。切成 256KB 一段、每段独立重试 3 次，实测能一次读到底。
    """
    total = 0
    tmpdir = tempfile.mkdtemp(prefix="psbk_")
    try:
        for off in range(offset, offset + size, chunk):
            n = min(chunk, offset + size - off)
            for attempt in range(3):
                seg = os.path.join(tmpdir, "seg.bin")
                if os.path.exists(seg):
                    os.remove(seg)
                ok, out = run_esptool(
                    ["read_flash", f"0x{off:X}", f"0x{n:X}", seg],
                    port, baud=115200, no_stub=True)
                if ok and os.path.exists(seg) and os.path.getsize(seg) == n:
                    with open(path, "ab") as f:
                        f.write(open(seg, "rb").read())
                    total += n
                    break
                print(f"  段 0x{off:X} 第 {attempt + 1} 次失败：{out.strip().splitlines()[-1][:90]}")
            else:
                return False, f"段 0x{off:X}（{n}B）三次都失败"
    finally:
        import shutil
        shutil.rmtree(tmpdir, ignore_errors=True)
    return True, f"{total}B"


def read_partition_table(port):
    tmp = os.path.join(tempfile.gettempdir(), "_passport_pt.bin")
    ok, out = run_esptool(["read_flash", "0x8000", "0xC00", tmp], port,
                          baud=115200, no_stub=True)
    if not ok:
        sys.exit("读分区表失败：\n" + out[-800:])
    data = open(tmp, "rb").read()
    if len(data) < 2 or struct.unpack("<H", data[0:2])[0] != 0x50AA:
        sys.exit("分区表 magic 不对（0x8000 读到的不是分区表）")
    parts, i = [], 0
    while i + 32 <= len(data):
        magic, ptype, sub, off, size = struct.unpack("<HBBII", data[i:i + 12])
        if magic != 0x50AA:
            break
        label = data[i + 12:i + 28].split(b"\x00")[0].decode("utf8", "replace")
        if not label:
            break
        parts.append(dict(label=label, type=ptype, sub=sub, offset=off, size=size))
        i += 32
    return parts


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default=os.environ.get("PASSPORT_PORT", ""))
    ap.add_argument("--bin", default="")
    ap.add_argument("--full", action="store_true", help="整片烧（0x0，含分区表与 bootloader）")
    ap.add_argument("--no-backup", action="store_true",
                    help="跳过备份。只在 app 分区里**本来就是本项目的固件**时用："
                         "那种东西 git 里能重建，读 3MB 反而是每次烧录最慢也最容易翻车的一步")
    ap.add_argument("--list", action="store_true")
    a = ap.parse_args()

    here = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    port = pick_port(a.port)
    print(f"串口 {port}")

    # 1) 先确认这是不是 C3 —— 烧错板子 esptool 不拦，只有芯片会告诉你
    cid, out = chip_id(port)
    if cid is None:
        print(out[-600:])
        sys.exit("识别不出芯片型号，先确认端口/驱动")
    print(f"芯片 {CHIP_NAMES.get(cid, cid)}（chip_id={cid}）")
    if cid != CHIP_C3:
        sys.exit(f"这不是 AI Passport！期望 ESP32-C3(chip_id=5)，实际 {CHIP_NAMES.get(cid, cid)}。"
                 "\n换成别的板子会把固件写到莫名其妙的地址上。")

    fw = a.bin
    if not fw:
        rel = os.path.join(here, "release", "captalk-passport-0.1.0")
        cand = [os.path.join(rel, "CapTalk-Passport-0.1.0-full.bin")] if a.full else \
               [os.path.join(rel, "CapTalk-Passport-0.1.0-app.bin")]
        cand += [os.path.join(os.environ.get("TEMP", tempfile.gettempdir()),
                              "captalk-passport-build", "aipassport", "firmware.bin")]
        # ⚠ 必须按修改时间取最新：release/ 里那个包可能是一小时前的，
        # 而刚 `pio run` 出来的是新的。按列表顺序取会把旧固件刷上去，
        # 现象是「刚加的命令固件不认」——真踩过。
        cand = [c for c in cand if os.path.exists(c)]
        if cand:
            fw = max(cand, key=os.path.getmtime)
            if len(cand) > 1:
                print("候选固件：")
                for c in cand:
                    print("  %s  %s" % (time.strftime("%H:%M:%S",
                          time.localtime(os.path.getmtime(c))), c))
                print("取最新 → %s" % os.path.basename(fw))
    if not fw or not os.path.exists(fw):
        sys.exit("找不到固件。先 `cd firmware5 && python -m platformio run`，"
                 "或 `python tools/captalk_passport_release.py 0.1.0`")
    size = os.path.getsize(fw)
    print(f"固件 {os.path.basename(fw)}  {size} 字节 ({size/1024:.0f}KB)")

    # ★ 陈旧固件守卫：编译失败时 platformio 不动 firmware.bin，
    #   于是"改了代码 → 编译报错 → 照样烧"会安静地把**上一次的旧固件**写进去，
    #   然后所有验证都在测旧代码（现象是"新加的命令固件不认"，曾经白查一轮）。
    #   ⚠ 但这条守卫只能管**编译产物**。显式 `--bin release/...` 指定的是已经出好的
    #   发布包，它的 mtime 天然早于刚改过的源码 —— 这时拦下来就是错的，
    #   而且它 sys.exit，看起来"烧完了"，实际设备还在跑上一个（临时/诊断）构建，
    #   后面所有验证都在测错的东西。踩过一次：I1 读回比 sha256 不一致。
    srcroot = os.path.join(here, "firmware5", "src")
    is_release = (os.sep + "release" + os.sep) in os.path.abspath(fw)
    if is_release:
        print("  （显式指定的发布包，跳过陈旧守卫）")
    if os.path.isdir(srcroot) and not is_release:
        newest = 0.0
        for root, _dirs, files in os.walk(srcroot):
            for fn in files:
                if fn.endswith((".cpp", ".h", ".c")):
                    newest = max(newest, os.path.getmtime(os.path.join(root, fn)))
        if newest and newest > os.path.getmtime(fw) + 1.0:
            sys.exit("固件比源码旧（源码 %s，固件 %s）——编译大概率失败了，"
                     "先 `cd firmware5 && python -m platformio run` 看错误"
                     % (time.strftime("%H:%M:%S", time.localtime(newest)),
                        time.strftime("%H:%M:%S", time.localtime(os.path.getmtime(fw)))))

    parts = read_partition_table(port)
    print(f"\n{'label':12} {'type':6} {'sub':>4}  {'offset':>10} {'size':>10}")
    for p in parts:
        print(f"{p['label']:12} {'app' if p['type']==TYPE_APP else 'data':6} "
              f"0x{p['sub']:02X}  0x{p['offset']:08X} {p['size']//1024:8}KB")
    if a.list:
        return

    if a.full:
        # 整片刷会把官方固件覆盖掉（官方分区表是单个 factory app，
        # 我的固件自带 ota_0 布局，布局都不一样）。先原样备份 8MB，
        # 想回官方功能时刷回去就行 —— 比"再去找官方包"可靠。
        bak = os.path.join(here, "release", "passport-oem-backup.bin")
        if not os.path.exists(bak):
            print(f"\n先备份设备现有固件（8MB，约 30~60 秒）→ {bak}")
            os.makedirs(os.path.dirname(bak), exist_ok=True)
            print("  （ROM 模式约 13KB/s，8MB 要 10 分钟；只想留后路的话"
                  "用非 --full 模式，只备份 app 分区就够）")
            okb, outb = run_esptool(["read_flash", "0x0", "0x800000", bak],
                                    port, baud=115200, no_stub=True)
            if not okb or not os.path.exists(bak) or os.path.getsize(bak) < 0x400000:
                print(outb[-500:])
                sys.exit("备份失败，不敢往下刷。确认之后用 --full 重试，"
                         "或手动删掉半成品备份文件")
            print(f"备份好了：{os.path.getsize(bak)/1024/1024:.1f}MB")
        else:
            print(f"\n已有备份 {bak}（{os.path.getsize(bak)/1048576:.1f}MB），跳过")

        print(f"\n整片烧 → 0x0（{size/1024:.0f}KB，含分区表/bootloader）")
        ok, out = run_esptool(["write_flash", f"0x0", fw], port, baud=115200)
        target = 0x0
    else:
        apps = [p for p in parts if p["type"] == TYPE_APP]
        # 优先 app0（我自己的分区表），其次 factory（官方原厂分区表就是这么排的），
        # 最后才按容量挑 —— 写错分区的后果是"刷完毫无变化"，很难看出来。
        slot = next((p for p in apps if "app0" in p["label"].lower() and p["size"] >= size),
                    None)
        if slot is None:
            slot = next((p for p in apps
                         if "factory" in p["label"].lower() and p["size"] >= size), None)
        if slot is None:
            slot = next((p for p in sorted(apps, key=lambda x: -x["size"])
                         if p["size"] >= size), None)
        if slot is None:
            sys.exit("分区表里没有装得下这个固件的 app 分区")
        target = slot["offset"]
        print(f"\n目标 {slot['label']} @ 0x{target:08X}"
              f"（{slot['size']//1024}KB，剩 {(slot['size']-size)//1024}KB）")

        # 覆盖之前先把这块原样存下来。官方是单个 factory app、没有 otadata，
        # 也就是说"整台设备的固件"就躺在这一个分区里 —— 存下来就等于存了整个系统，
        # 比整片读 8MB 又快又够用。分区表和资源池不动，所以不用备份它们。
        bak = os.path.join(here, "release", f"passport-oem-{slot['label']}.bin")
        if a.no_backup:
            print("跳过备份（--no-backup：分区里是本项目自己的固件）")
        elif not os.path.exists(bak):
            print(f"备份将被覆盖的分区 → {bak}")
            # 单次 3MB 连续读会中途 CRC 失败，必须分块（见 read_flash_chunks）
            if os.path.exists(bak):
                os.remove(bak)
            okb, outb = read_flash_chunks(port, slot["offset"], slot["size"], bak)
            if not okb or not os.path.exists(bak) or \
                    os.path.getsize(bak) != slot["size"]:
                print(outb[-400:])
                if os.path.exists(bak):
                    os.remove(bak)   # 半截备份比没有备份更危险
                sys.exit("备份失败，不敢往下刷")
            blob = open(bak, "rb").read()
            # 全 0xFF = 读了个空（地址错/读失败），这种备份等于没有
            if blob.count(0xFF) == len(blob):
                os.remove(bak)
                sys.exit("备份出来全是 0xFF —— 地址读错了，停手")
            print(f"备份好了 {len(blob)/1024:.0f}KB（回官方："
                  f"write_flash 0x{slot['offset']:X} {os.path.basename(bak)}）")
        else:
            print(f"已有备份 {os.path.basename(bak)}，跳过")

        ok, out = run_esptool(["write_flash", f"0x{target:X}", fw],
                              port, baud=115200)

    print("\n".join(out.strip().splitlines()[-5:]))
    if not ok or "Hash of data verified" not in out:
        sys.exit("烧录没通过校验，看上面的输出")

    # 2) 烧完必须复验：卡在 bootloader 或者跑的是旧版时，
    #    "Hash verified" 只能证明字节写进去了，证明不了它在跑
    print(f"\n写入完成 @0x{target:04X}。复位后请确认串口里出现 ver=0.1.0")


if __name__ == "__main__":
    main()
