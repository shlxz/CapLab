#!/usr/bin/env python3
"""CapLab 2.0 无人值守回归测试

一条连接跑完：版本 / 九页可达 / 截图 / 进出页内存泄漏 / 语言切换 /
红外占用 Grove 时总线不被抢 / 采集页合成帧。

用法: python regress.py [--shots 目录] [--cycles 50]
"""
import os
import re
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dev  # noqa: E402

PAGES = ["home", "rf", "nfc", "env", "ir", "tof", "dash", "settings", "diag", "about"]


def expected_version():
    """从 cfg.h 读版本号，别在这里再写一份 —— 改版本时最容易漏的就是副本。"""
    cfg = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..",
                       "firmware2", "src", "cfg.h")
    try:
        m = re.search(r'FW_VERSION\s*=\s*"([^"]+)"', open(cfg, encoding="utf-8").read())
        return m.group(1) if m else None
    except OSError:
        return None

fails = []
oks = []


def ok(msg):
    oks.append(msg)
    print("  [ok]  " + msg)


def bad(msg):
    fails.append(msg)
    print("  [FAIL] " + msg)


def cmd(ser, c, wait=0.5):
    return dev.send(ser, c, wait)


def cmd_retry(ser, c, wait=1.2, tries=3):
    """有些页面的 enter 会阻塞（ENV 读传感器、ToF 单次测距、NFC 握手），
    1 秒内可能还没轮到处理串口命令。重试而不是直接判失败。"""
    for _ in range(tries):
        r = cmd(ser, c, wait)
        if r.strip():
            return r
    return ""


def stat(ser):
    out = cmd(ser, "stat", 0.5)
    d = {}
    for k in ("fw", "lang", "app", "depth", "cc", "nfc", "heap", "band", "tx"):
        m = re.search(k + r"=([^\s]+)", out)
        if m:
            d[k] = m.group(1)
    return d, out


def main():
    outdir = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "shot2", "regress")
    cycles = 50
    args = sys.argv[1:]
    for i, a in enumerate(args):
        if a == "--shots" and i + 1 < len(args):
            outdir = args[i + 1]
        if a == "--cycles" and i + 1 < len(args):
            cycles = int(args[i + 1])
    os.makedirs(outdir, exist_ok=True)

    ser = dev.open_port(1.2)
    if ser.is_open:
        ser.read_all()          # 丢开端口前积压的启动日志

    print("\n== 1. 版本与基础状态 ==")
    d, raw = stat(ser)
    print("  " + raw.strip().replace("\n", "\n  "))
    want = expected_version()
    if want and d.get("fw") == want:
        ok(f"fw={want}")
    else:
        bad(f"fw={d.get('fw')} 期望 {want}")
    if d.get("cc") == "1" and d.get("nfc") == "1":
        ok("Cap 在线 (cc=1 nfc=1)")
    else:
        bad(f"Cap 不在线 cc={d.get('cc')} nfc={d.get('nfc')}")

    print("\n== 2. 九页可达 + 截图 ==")
    for p in PAGES:
        r = cmd_retry(ser, f"ui {p}", 1.2)
        if "OK ui" in r:
            ok(f"ui {p}")
        else:
            bad(f"ui {p} -> {r.strip()[:60]}")
        if p == "rf":
            # 采集页单独抓一张
            dev.snap(ser, os.path.join(outdir, "rf_scan.png"))
            cmd(ser, "key r", 0.5)
            dev.snap(ser, os.path.join(outdir, "rf_cap.png"))
        elif p == "ir":
            dev.snap(ser, os.path.join(outdir, "ir.png"))
        else:
            dev.snap(ser, os.path.join(outdir, f"{p}.png"))

    print("\n== 3. 红外占用 Grove 时总线不被抢 ==")
    cmd(ser, "ui ir", 0.8)
    r = cmd(ser, "stat", 0.6)
    if "grove held as GPIO" in r:
        ok("stat 识别到 Grove 被红外占用，未强扫")
    else:
        bad("stat 仍去抢总线: " + r.strip()[:80])
    cmd(ser, "ui home", 0.6)
    r = cmd(ser, "i2c", 0.8)
    if re.search(r"I2C n=[1-9]", r):
        ok("离开红外页后 I2C 自动恢复: " + r.strip().splitlines()[0])
    else:
        bad("离开红外页 I2C 没恢复: " + r.strip()[:80])

    print("\n== 4. 采集页合成帧 ==")
    cmd(ser, "ui rf", 0.8)
    cmd(ser, "key r", 0.4)
    r = cmd(ser, "demo", 0.6)
    if "text=123456" in r and "ok=1" in r:
        ok("demo 解码 EV1527 = 123456")
        dev.snap(ser, os.path.join(outdir, "rf_cap_demo.png"))
    else:
        bad("demo 解码失败: " + r.strip()[:80])

    print(f"\n== 5. 进出页面 {cycles} 次（含红外 GPIO 切换）==")
    cmd(ser, "ui home", 0.5)
    order = ["env", "tof", "ir", "rf", "nfc", "dash", "settings", "diag", "about"]
    # 先预热一轮：首次进入各页会做一次性分配（NFC 卡库、snap 的 100 KB RLE 缓冲等），
    # 不预热就把基线取在"刚启动"那一刻，会凭空多出 150 KB 的假泄漏。
    for p in order:
        cmd(ser, f"ui {p}", 0.2)
        cmd(ser, "ui home", 0.2)
    cmd(ser, "ui home", 0.4)
    h0 = int(stat(ser)[0].get("heap", 0))
    t0 = time.time()
    for i in range(cycles):
        p = order[i % len(order)]
        cmd(ser, f"ui {p}", 0.16)
        cmd(ser, "ui home", 0.16)
        if i and i % 25 == 0:
            print(f"    {i} 轮 heap={stat(ser)[0].get('heap')}")
    # 收尾这一条 stat 必须重试：前面几十条命令可能把串口喂积压了，
    # 一次读空就把 heap 记成 0，会凭空报一个 156 KB 的假泄漏。
    h1 = h0
    for _ in range(4):
        d1, _ = stat(ser)
        if d1.get("heap"):
            h1 = int(d1["heap"])
            break
        time.sleep(0.3)
    dt = time.time() - t0
    delta = h1 - h0
    print(f"    heap {h0} -> {h1} (delta {delta:+d}), 用时 {dt:.0f}s")
    if delta >= -512:
        ok(f"无内存泄漏（{delta:+d} B / {cycles*2} 次进出）")
    else:
        bad(f"疑似泄漏 {delta} B")

    print("\n== 6. 语言切换 ==")
    cmd(ser, "lang en", 0.5)
    d, _ = stat(ser)
    if d.get("lang") == "en":
        ok("切英文")
        cmd(ser, "ui settings", 0.8)
        dev.snap(ser, os.path.join(outdir, "settings_en.png"))
        cmd(ser, "ui diag", 0.8)
        dev.snap(ser, os.path.join(outdir, "diag_en.png"))
    else:
        bad("lang en 无效")
    cmd(ser, "lang zh", 0.5)
    if stat(ser)[0].get("lang") == "zh":
        ok("切回中文")
    else:
        bad("lang zh 无效")

    print("\n== 7. 回到桌面 ==")
    cmd(ser, "ui home", 0.5)
    d, raw = stat(ser)
    if d.get("app") == "0" and d.get("depth") == "1":
        ok("回桌面 app=0 depth=1")
    else:
        bad(f"没回桌面 app={d.get('app')} depth={d.get('depth')}")
    dev.snap(ser, os.path.join(outdir, "home_final.png"))

    print("\n" + "=" * 46)
    print(f"通过 {len(oks)} 项，失败 {len(fails)} 项")
    for f in fails:
        print("  FAIL: " + f)
    print("=" * 46)
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
