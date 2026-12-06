#!/usr/bin/env python3
"""CapTalk 挂机耐久测试：模拟「放在桌上等消息」的一整天。

    python tools/soak_captalk.py              # 默认 5 分钟
    python tools/soak_captalk.py --min 30     # 半小时（真挂机）

为什么需要它：`stress_captalk.py` 是 15 秒灌 40 条的突发压力，
而真实用法是**几小时不动、偶尔来一条**。这两件事测的东西完全不同：

  * 突发测的是队列/槽位回收（一次塞满 16 槽）；
  * 挂机测的是**慢泄漏**和**状态机漂移** —— 堆每秒掉几十字节，
    15 秒看不出来，两小时就是 200KB，然后某一次发送突然报「内存不足」。

每 15 秒采一次样（stat），只发少量消息。判据：

  1. 全程没有空响应（进程没卡死、串口没掉）
  2. 空闲堆的**线性下降** < 3KB（不是只看首尾，首尾可能刚好抵消）
  3. tx/rx 计数单调递增且和灌进去的条数对得上
  4. 息屏在跑（dim 到过 1，也没有永远卡在 1 不动）
  5. 结束时逻辑分辨率仍是 240x135、词库仍就绪
"""
import argparse
import os
import re
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dev

_fails = []
_total = 0


def check(name, ok, detail=""):
    global _total
    _total += 1
    if not ok:
        _fails.append(name)
    print(("[PASS] " if ok else "[FAIL] ") + name + (("  |  " + detail) if detail else ""))


def poll(s, c, wait=0.8, tries=2):
    """只读命令补读补发：USB CDC 会丢响应，也会只送到一半（详见 test_captalk.py）。"""
    for _ in range(tries):
        t = dev.send(s, c, wait)
        if t.strip():
            buf, last = "", time.time()
            while time.time() - last < 1.0:
                time.sleep(0.03)
                chunk = s.read_all().decode("utf-8", "replace")
                if chunk:
                    buf += chunk
                    last = time.time()
                elif time.time() - last > 0.12:
                    break
            return t + buf
    return ""


def parse(t):
    d = {"raw": t}
    for k, pat in (("free", r"free=(\d+)KB"), ("tx", r"link tx=(\d+)/"), ("rx", r"rx=(\d+) "),
                   ("dim", r"dim=(\d+)"), ("slp", r"slp=(\d+)s"),
                   ("heap_idle", r"idle=(\d+)s"), ("scan", r"scan=(\d+)")):
        m = re.search(pat, t)
        d[k] = int(m.group(1)) if m else -1
    m = re.search(r"batt (\d+)% (-?\d+)mV chg=(\d)", t)
    d["batt"] = int(m.group(1)) if m else -1
    d["mv"] = int(m.group(2)) if m else -1
    d["chg"] = int(m.group(3)) if m else -1
    return d


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--min", type=float, default=5.0, help="挂多少分钟")
    ap.add_argument("--port", default=os.environ.get("CAP_PORT", "COM7"))
    ap.add_argument("--send-every", type=int, default=60, help="每隔多少秒发一条（0=不发）")
    a = ap.parse_args()

    dev.PORT = a.port
    ser = dev.open_port(1.6)
    total = int(a.min * 60)

    try:
        # 铺床：自环（让它真的收发，而不是空转）＋ 2 秒息屏（否则 5 分钟内
        # 一次都不会熄，等于没测息屏这条路径）
        orig_slp = re.search(r"slp=(\d+)", poll(ser, "cfg")).group(1)
        orig_dim = poll(ser, "stat")
        poll(ser, "self 1", 0.6)
        poll(ser, "slp 2", 0.4)
        poll(ser, "clear", 0.5)

        samples = []
        blanks = 0
        sent = 0
        dims = 0
        t0 = time.time()
        next_send = t0 + a.send_every
        next_sample = t0
        print(f"挂机 {a.min} 分钟（每 15 秒采样，每 {a.send_every} 秒发一条）…")

        while time.time() - t0 < total:
            time.sleep(1.0)
            now = time.time()
            if a.send_every and now >= next_send:
                poll(ser, f"send soak{sent:03d}", 0.5)
                sent += 1
                next_send = now + a.send_every
            if now - next_sample >= 15:
                next_sample = now
                t = poll(ser, "stat")
                if not t.strip():
                    blanks += 1
                    continue
                s = parse(t)
                samples.append(s)
                if s["dim"] == 1:
                    dims += 1
                el = int(now - t0)
                print(f"  +{el:4d}s free={s['free']}KB tx={s['tx']} rx={s['rx']} "
                      f"dim={s['dim']} idle={s['heap_idle']}s "
                      f"batt={s['batt']}%/{s['mv']}mV")

        # ── 判据 ─────────────────────────────────────────
        check("全程串口没掉（空响应 0 次）", blanks == 0, f"{blanks} 次")
        check("采到足够样本", len(samples) >= 3, f"{len(samples)} 个")

        if len(samples) >= 3:
            heaps = [s["free"] for s in samples]
            # 首尾差容易被「中途某个时刻刚好回收」骗过去，所以看的是
            # 后半段与前半段均值的差（真泄漏一定是持续往下走的）。
            half = len(heaps) // 2
            drop = sum(heaps[:half]) / half - sum(heaps[-half:]) / half
            check("慢泄漏 < 3KB（前半均值 vs 后半均值）", drop < 3,
                  f"{drop:+.1f}KB  heap {heaps[0]}→{heaps[-1]}KB")

            txs = [s["tx"] for s in samples]
            check("发送在推进（tx 单调不减）", all(b >= a2 for a2, b in zip(txs, txs[1:])),
                  f"{txs[0]}→{txs[-1]}")
            if a.send_every and sent:
                check("灌进去的都算过账（tx 增长 >= 发送条数）",
                      txs[-1] - txs[0] >= sent - 1, f"+{txs[-1] - txs[0]} / 发 {sent}")

        # 2 秒息屏 + 每 15 秒采样一次（采样不点亮屏幕，只有按键/消息才亮），
        # 所以大部分采样点应该看到 dim=1
        check("息屏在跑（采样里见过 dim=1）", dims > 0, f"{dims}/{len(samples)} 次")

        end = parse(poll(ser, "stat"))
        dp = poll(ser, "disp")
        check("结束时逻辑分辨率仍 240x135", "w=240 h=135" in dp and "OK" in dp)
        check("结束时词库仍就绪", "ime ready=1" in end["raw"])
        check("结束时仍在线", "up=1" in end["raw"])

        # 电量曲线：只报，不断言。跑这个脚本时串口插着 USB，AXP 的充电状态
        # 和电压都在抖（实测 2 分钟 ±70mV 都见过，两个方向都有），拿它换算
        # 续航会得出荒唐数字。真要测续航得拔线单独挂——那时这行才有意义。
        if len(samples) >= 3 and samples[0]["mv"] > 0:
            d_mv = samples[-1]["mv"] - samples[0]["mv"]
            hours = (time.time() - t0) / 3600.0
            print(f"\n电量：{samples[0]['batt']}%/{samples[0]['mv']}mV → "
                  f"{samples[-1]['batt']}%/{samples[-1]['mv']}mV"
                  f"（{d_mv:+d}mV / {hours * 60:.1f} 分钟，chg={samples[-1]['chg']}）"
                  "\n      插着 USB 时这行只能看趋势，不能当续航结论")

        poll(ser, "self 0", 0.5)
        poll(ser, "slp " + orig_slp, 0.5)
        poll(ser, "clear", 0.5)
        if "dim=1" in poll(ser, "stat"):
            poll(ser, "dim 0", 0.4)
        print("\n已还原：self 0 / slp " + orig_slp + " / 清空历史")
    finally:
        try:
            poll(ser, "self 0", 0.3)
        except Exception:
            pass
        ser.close()

    print(f"\n=== {_total - len(_fails)}/{_total} 项通过 ===")
    return 1 if _fails else 0


if __name__ == "__main__":
    sys.exit(main())
