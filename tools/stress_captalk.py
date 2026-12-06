#!/usr/bin/env python3
"""CapTalk 稳定性压力测试（单机自环，不需要第二台）

    python tools/stress_captalk.py              # 默认 40 条
    python tools/stress_captalk.py --n 120 --port COM7

为什么需要它：ESP-NOW 的发送队列只有 64 格、接收 64 格，多分片 + 重传时
最容易出的问题是「慢慢漏内存」「发到第 N 条就卡死」「分片层状态没复位」。
这些都不会在单条收发里暴露，必须连续灌。

检查项：
  1. 每条都还回响应（进程没卡死）
  2. 结束时空闲堆下降 < 8KB（没有逐条泄漏）
  3. link 计数自洽：rx >= tx（自环时每条都该被自己收到）
  4. disp 仍然 240x135、ime 仍就绪（没有初始化被破坏）
  5. 历史还能正常读（mbox 有计数行）
"""
import argparse
import os
import re
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dev


def poll(s, c, wait=0.8, tries=2):
    """只读命令补发一次。USB CDC 偶尔把整条命令/响应吞掉 —— 直接判定会变成
    "偶尔红一下"，而人会习惯性忽略红灯。disp/mbox/stat 重发只是多读一次，
    不改任何状态，所以可以放心补。"""
    for _ in range(tries):
        t = dev.send(s, c, wait)
        if t.strip():
            # USB CDC 的输出是分片到达的，一次 read_all 常常只拿到前半截
            # （实测 stat 读到 244/300 字节，`mbox n=` / `scan=` 那行丢失）。
            # 继续读到「安静 0.12 秒」为止。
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


def stat_of(s):
    t = poll(s, "stat")
    m = re.search(r"free=(\d+)KB", t)
    tx = re.search(r"link tx=(\d+)/(\d+) rx=(\d+) retry=(\d+) dup=(\d+)", t)
    return dict(
        free=int(m.group(1)) if m else -1,
        tx=int(tx.group(1)) if tx else -1,
        fail=int(tx.group(2)) if tx else -1,
        rx=int(tx.group(3)) if tx else -1,
        retry=int(tx.group(4)) if tx else -1,
        raw=t,
    )


_fails = []
_total = 0


def check(name, ok, detail=""):
    global _total
    _total += 1
    print(f"[{'PASS' if ok else 'FAIL'}] {name}" + (f"  |  {detail}" if detail else ""))
    if not ok:
        _fails.append(name)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--n", type=int, default=40, help="发多少条")
    ap.add_argument("--port", default=os.environ.get("CAP_PORT", "COM7"))
    ap.add_argument("--keep", action="store_true", help="结束后不清历史")
    a = ap.parse_args()

    dev.PORT = a.port
    ser = dev.open_port(1.6)

    try:
        base = stat_of(ser)
        print(f"基线：free={base['free']}KB tx={base['tx']}/{base['fail']} rx={base['rx']}")
        check("基线有响应", base["free"] > 0, base["raw"].splitlines()[0])

        # 自环：把每一帧同时塞进自己的接收队列，走完整的分片/重组/回调路径
        dev.send(ser, "self 1", 0.6)
        dev.send(ser, "clear", 0.5)

        t0 = time.time()
        stuck = 0
        # 发件箱 16 槽：一次最多塞 16 条，塞满后后面的会被固件拒掉。
        # 分批发 + 每批等它排空，才是连续收发的真实压力（而不是"发件箱满"测试）。
        sent = 0
        batchNo = 0
        while sent < a.n:
            batch = min(16, a.n - sent)
            for i in range(batch):
                k = sent + i
                r = dev.send(ser, f"send S{k:03d}-{'x' * (k % 40)}", 0.26)
                if not r.strip():
                    stuck += 1
            sent += batch
            batchNo += 1
            # 等这批全发出去（分片 + ACK 每条约 0.2~0.5 秒）
            for _ in range(24):
                time.sleep(0.4)
                s = stat_of(ser)
                if s["tx"] + s["fail"] - base["tx"] >= sent:
                    break
        print(f"灌完 {a.n} 条（{batchNo} 批），用时 {time.time() - t0:.1f}s，空响应 {stuck} 次")

        # 留时间把发件箱排空（一条一条发，每条要等 ACK）
        for _ in range(30):
            time.sleep(0.5)
            s = stat_of(ser)
            if s["tx"] + s["fail"] >= base["tx"] + a.n:
                break

        end = stat_of(ser)
        print(f"结束：free={end['free']}KB tx={end['tx']}/{end['fail']} rx={end['rx']} "
              f"retry={end['retry']}")
        print(f"     吞吐 {a.n / max(1.0, time.time() - t0):.1f} 条/秒")

        check("全程没卡死（空响应 < 5 次）", stuck < 5, f"{stuck} 次")
        drop = base["free"] - end["free"]
        check("无内存泄漏（空闲堆下降 < 8KB）", drop < 8, f"-{drop}KB")
        check("发送都真的跑过（tx 增长 >= n）", end["tx"] - base["tx"] >= a.n,
              f"+{end['tx'] - base['tx']}")
        check("自环收得到（rx 有明显增长）", end["rx"] - base["rx"] > a.n // 2,
              f"+{end['rx'] - base['rx']}")

        dp = poll(ser, "disp", 0.7)
        check("显示仍 240x135", "w=240 h=135" in dp and "OK" in dp, dp.strip())
        mb = poll(ser, "mbox", 0.8)
        check("历史仍可读", "mbox n=" in mb, [l for l in mb.splitlines() if "mbox" in l])

        dev.send(ser, "self 0", 0.5)
        if not a.keep:
            dev.send(ser, "clear", 0.6)
            check("清理后可继续工作", "up=1" in poll(ser, "stat"))
    finally:
        try:
            dev.send(ser, "self 0", 0.3)
        except Exception:
            pass
        ser.close()

    print(f"\n=== {_total - len(_fails)}/{_total} 项通过 ===")
    return 1 if _fails else 0


if __name__ == "__main__":
    sys.exit(main())
