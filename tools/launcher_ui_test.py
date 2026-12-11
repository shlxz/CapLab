#!/usr/bin/env python3
"""Launcher UI 回归测试（不需要手按屏幕，也不需要看到屏）

为什么要有它：Launcher 的三颗键 + 五个页面，真机验证时**没法截图**
（这块屏 SPI 只写不读）。所以固件开了一条 `key up|down|ok [long]` 注入通道，
这个脚本就用它把整条界面流程走一遍，逐项断言 page / sel / edit / 设置值。

跑法：
  python tools/launcher_ui_test.py            # 默认 COM6
  python tools/launcher_ui_test.py --port COM6

前置：设备上跑着 Passport Launcher（不是 CapTalk）。脚本会先问 `ver`；
      看到 CapTalk 就发 `reboot` 等它回 Launcher 再继续。
副作用：会把亮度/主题各改一格，最后用 `factory` 复原。
"""
import argparse
import re
import sys
import time

import serial

OK = "\033[32mPASS\033[0m"
NO = "\033[31mFAIL\033[0m"

results = []


def check(name, got, want):
    ok = (got == want)
    results.append(ok)
    print(f"  [{OK if ok else NO}] {name}: {got}" + ("" if ok else f"（期望 {want}）"))
    return ok


class Dev:
    def __init__(self, port):
        self.s = serial.Serial(port, 115200, timeout=0.05)
        self.s.dtr = False
        self.s.rts = False
        self.buf = ""

    def drain(self, sec=0.4):
        t0 = time.time()
        out = ""
        while time.time() - t0 < sec:
            d = self.s.read(4096)
            if d:
                out += d.decode("utf-8", "replace")
        self.buf += out
        return out

    def cmd(self, c, wait=0.4):
        self.s.write((c + "\n").encode())
        return self.drain(wait)

    def field(self, text, key):
        m = re.search(rf"{key}=(-?\d+)", text)
        return int(m.group(1)) if m else None

    def ui(self):
        return self.cmd("ui", 0.3)

    def close(self):
        self.s.close()


def to_launcher(dev):
    # 打开 CDC 时 DTR 会把 C3 复位一下，所以先等它把启动日志喷完再问
    v = ""
    for _ in range(8):
        v = dev.cmd("ver", 0.5)
        if "ver=" in v:
            break
        time.sleep(0.5)
    if "Passport Launcher" in v or re.search(r"ver=2\.", v):
        return True
    print("  当前不是 Launcher，发 reboot 等它回来…")
    dev.s.write(b"reboot\n")
    acc = ""
    t0 = time.time()
    while time.time() - t0 < 20:
        acc += dev.drain(0.3)
        if "setup done" in acc:
            break
    dev.cmd("menu", 0.4)          # 抢在自动启动之前停在菜单
    v = dev.cmd("ver", 0.4)
    return "Passport Launcher" in v or re.search(r"ver=2\.", v)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="COM6")
    a = ap.parse_args()

    dev = Dev(a.port)
    time.sleep(0.3)
    dev.drain(0.3)

    print("== 0. 进入 Launcher ==")
    if not to_launcher(dev):
        print("  [%s] 进不到 Launcher" % NO)
        dev.close()
        return 1
    ver = re.search(r"ver=([\d.]+)", dev.cmd("ver", 0.3)).group(1)
    print(f"  版本 {ver}")
    # 启动屏上"第一颗键"只负责退出启动屏，不参与列表导航 —— 先按一下把它用掉
    if dev.field(dev.ui(), "splash") == 1:
        dev.cmd("key ok", 0.3)
    st = dev.ui()
    check("启动屏已退出", dev.field(st, "splash"), 0)
    check("停在首页", dev.field(st, "page"), 0)

    print("== 1. 首页列表 ==")
    for _ in range(5):
        dev.cmd("key down", 0.18)
    check("下键到底 sel=5", dev.field(dev.ui(), "sel"), 5)
    for _ in range(5):
        dev.cmd("key up", 0.18)
    check("上键回顶 sel=0", dev.field(dev.ui(), "sel"), 0)

    print("== 2. 设置页：亮度 ==")
    for _ in range(3):
        dev.cmd("key down", 0.18)
    dev.cmd("key ok", 0.5)
    check("进设置页 page=4", dev.field(dev.ui(), "page"), 4)
    bri0 = int(re.search(r"bri=(\d+)", dev.cmd("cfg", 0.3)).group(1))
    dev.cmd("key ok", 0.3)                 # 进编辑
    check("编辑态", dev.field(dev.ui(), "edit"), 1)
    dev.cmd("key up", 0.3)
    bri1 = int(re.search(r"bri=(\d+)", dev.cmd("cfg", 0.3)).group(1))
    check("亮度递增", bri1, (bri0 + 1) % 6)
    dev.cmd("key ok", 0.3)                 # 完成
    check("退出编辑", dev.field(dev.ui(), "edit"), 0)

    print("== 3. 设置页：主题色 ==")
    for _ in range(4):
        dev.cmd("key down", 0.18)
    thm0 = int(re.search(r"thm=(\d+)", dev.cmd("cfg", 0.3)).group(1))
    dev.cmd("key ok", 0.3)
    dev.cmd("key up", 0.3)
    dev.cmd("key ok", 0.3)
    thm1 = int(re.search(r"thm=(\d+)", dev.cmd("cfg", 0.3)).group(1))
    check("主题切换", thm1, (thm0 + 1) % 4)

    print("== 4. 返回 + 分区页 ==")
    for _ in range(3):
        dev.cmd("key down", 0.18)          # sel -> 7 返回
    dev.cmd("key ok", 0.5)
    check("回首页", dev.field(dev.ui(), "page"), 0)
    for _ in range(4):
        dev.cmd("key down", 0.18)          # sel -> 4 分区
    dev.cmd("key ok", 0.5)
    check("进分区页 page=5", dev.field(dev.ui(), "page"), 5)
    dev.cmd("key ok", 0.6)
    check("分区页返回", dev.field(dev.ui(), "page"), 0)

    print("== 5. 关于页 ==")
    for _ in range(5):
        dev.cmd("key down", 0.18)          # sel -> 5 关于
    dev.cmd("key ok", 0.5)
    check("进关于页 page=6", dev.field(dev.ui(), "page"), 6)
    dev.cmd("key ok", 0.6)
    check("关于页返回", dev.field(dev.ui(), "page"), 0)

    print("== 6. 固件管理页 ==")
    # ota_1 空（刚擦过头/刚卸载）时「固件管理」是不可进的空页，导航会整体错位。
    # 别让它变成假红：先问 apps，没装固件就明确跳过。
    apps = dev.cmd("apps", 0.4)
    has_fw = any("ota_1" in l and "valid=1" in l for l in apps.splitlines())
    if not has_fw:
        print("  [SKIP] ota_1 里没有固件（%s）" % " / ".join(
            l for l in apps.splitlines() if "ota_1" in l))
    else:
        dev.cmd("key down", 0.18)              # sel -> 1 固件管理
        dev.cmd("key ok", 0.5)
        check("进固件页 page=3", dev.field(dev.ui(), "page"), 3)
        dev.cmd("key down", 0.18)              # sel -> 1 卸载
        dev.cmd("key ok", 0.4)
        check("卸载弹确认框", dev.field(dev.ui(), "confirm"), 1)
        dev.cmd("key up", 0.3)                 # 取消
        check("上键取消确认框", dev.field(dev.ui(), "confirm"), 0)
        dev.cmd("key down", 0.18)
        dev.cmd("key down", 0.18)              # sel -> 2 返回
        dev.cmd("key ok", 0.6)
        check("固件页返回", dev.field(dev.ui(), "page"), 0)

    print("== 7. 收尾：恢复默认 ==")
    dev.cmd("factory", 0.4)
    cfg = dev.cmd("cfg", 0.4)
    bri = int(re.search(r"bri=(\d+)", cfg).group(1))
    thm = int(re.search(r"thm=(\d+)", cfg).group(1))
    check("亮度回默认", bri, 4)
    check("主题回默认", thm, 0)
    st = dev.cmd("stat", 0.4)
    check("失败计数已清", dev.field(st, "bad"), 0)

    dev.close()
    print("\n%d/%d 项通过" % (sum(results), len(results)))
    return 0 if all(results) else 1


if __name__ == "__main__":
    sys.exit(main())
