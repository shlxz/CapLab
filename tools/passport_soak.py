#!/usr/bin/env python3
"""Passport ↔ Cardputer 长时间挂机（抓"时间维度"的病）

    python tools/passport_soak.py --minutes 12
    python tools/passport_soak.py --minutes 30 --interval 15

压测（passport_link_stress）回答的是"连着发 24 条会不会丢"，
这个脚本回答的是另外三件事 —— 它们只有**放置足够久**才会露出来：

  · 慢泄漏：每 20 秒一条文字 + 每 3 轮一次息屏/点亮（强制整屏重画），
    半小时后 free 掉多少？判据用"前半段均值 vs 后半段均值"，
    不用首尾两点（首点常被开机分配抬高，尾点常撞上 GC）。
  · 状态残留：发件箱 `pend` 是否越积越多、abort/drop 是否在涨。
  · 复位：`uptime` 必须严格单调。中途归零 = 固件崩了又自己起来了，
    而现场看起来"一直好好的"（这正是最容易被放过的一类）。

不判语音（那要按住 3 秒，30 分钟只能测十几次，压测已经覆盖），
这里只走"文字 + 息屏"，把时间尺度拉满。
"""
import argparse
import os
import re
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from passport_link2_test import (  # noqa: E402
    Passport, Cardputer, open_port, cmd, find_ports, check, _fails,
)


def num(text, pat, default=-1):
    m = re.search(pat, text)
    return int(m.group(1)) if m else default


def snap(p, s):
    """一次完整采样：所有判据都用这一份，别让同一时刻读两次。"""
    raw = p.stat(s)["raw"]
    return dict(raw=raw,
                free=num(raw, r"free=(\d+)KB"),
                up=num(raw, r"uptime=(\d+)s"),
                pend=num(raw, r"pend(?:ing)?=(\d+)"),
                abort=num(raw, r"abort=(\d+)"),
                drop=num(raw, r"(?:rxDrop|drop)=(\d+)"),
                plays=num(raw, r"plays=(\d+)"),
                loop=num(raw, r"loop=(\d+)"))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--a", default=os.environ.get("PASSPORT_PORT", ""))
    ap.add_argument("--b", default=os.environ.get("CAP_PORT", ""))
    ap.add_argument("--minutes", type=float, default=12.0)
    ap.add_argument("--interval", type=float, default=20.0, help="每 N 秒发一条文字")
    ap.add_argument("--group", type=int, default=427)
    ap.add_argument("--chan", type=int, default=1)
    a = ap.parse_args()

    pa, pb = a.a, a.b
    if not (pa and pb):
        found = find_ports()
        if len(found) != 2:
            sys.exit("需要正好两个 ESP32 串口，用 --a/--b 指定（探测到：%s）" % " ".join(found))
        pa, pb = found

    A, B = Passport(), Cardputer()
    sa, sb = open_port(pa), open_port(pb)
    print("Passport=%s  Cardputer=%s  挂机 %.1f 分钟  每 %.0fs 一条"
          % (pa, pb, a.minutes, a.interval))
    try:
        cmd(sa, "group %d" % a.group, 0.5)
        cmd(sa, "chan %d" % a.chan, 0.6)
        cmd(sb, "group %d" % a.group, 0.5)
        cmd(sb, "chan %d" % a.chan, 0.6)
        A.clear(sa)
        B.clear(sb)
        A.prepare(sa)
        B.prepare(sb)

        t0 = time.time()
        while time.time() - t0 < 20.0:
            xa, xb = A.stat(sa), B.stat(sb)
            if xa["peer_id"] not in ("", "0000") and xb["online"]:
                break
            time.sleep(1.0)
        check("两端互相发现", A.stat(sa)["peer_id"] not in ("", "0000") and B.stat(sb)["online"])

        first_a, first_b = snap(A, sa), snap(B, sb)
        print("基线：A free=%dKB up=%ds　B free=%dKB up=%ds"
              % (first_a["free"], first_a["up"], first_b["free"], first_b["up"]))

        samples_a, samples_b = [], []
        sent = delivered = 0
        pend_max = 0
        # abort/drop 是累计计数器，开机以来可能已经有值 —— 判据只能是
        # "挂机期间一点都没涨"，不能是"等于 0"（否则昨天的一次实验会让今天全红）。
        base_abort = (first_a["abort"], first_b["abort"])
        base_drop = (first_a["drop"], first_b["drop"])
        n = int(a.minutes * 60 / a.interval)
        for i in range(n):
            fwd = (i % 2 == 0)
            txt = "soak%d-%d" % (i, int(time.time()) % 10000)
            p, s = (A, sa) if fwd else (B, sb)
            peer_p, peer_s = (B, sb) if fwd else (A, sa)
            p.send_text(s, txt)
            sent += 1

            # 对端 mbox 第一条必须就是它（不等就只能靠"条数增加"，会漏掉错内容）
            got = False
            t1 = time.time()
            while time.time() - t1 < 8.0:
                box, _ = peer_p.box(peer_s)
                if box and box[0]["back"] == 0 and txt in box[0]["text"]:
                    got = True
                    break
                time.sleep(0.6)
            delivered += int(got)
            if not got:
                print("  [..] 第 %d 条没在 8 秒内到对端（%s）" % (i, txt))

            # 每 3 轮一次息屏→点亮：强制走"整屏重画"这条最贵的路径
            if i % 3 == 2:
                cmd(sa, "dim 1", 0.4)
                cmd(sa, "dim 0", 0.4)
                cmd(sb, "dim 1", 0.4)
                cmd(sb, "dim 0", 0.4)

            xa, xb = snap(A, sa), snap(B, sb)
            samples_a.append(xa)
            samples_b.append(xb)
            pend_max = max(pend_max, xa["pend"], xb["pend"])
            if i % 5 == 4 or i == n - 1:
                print("  %2d/%d  A free=%dKB pend=%d up=%ds | B free=%dKB pend=%d up=%ds  送达 %d/%d"
                      % (i + 1, n, xa["free"], xa["pend"], xa["up"],
                         xb["free"], xb["pend"], xb["up"], delivered, sent))
            time.sleep(max(0.5, a.interval - (time.time() - t1)))

        # ── 判据 ───────────────────────────────────────
        def half_means(vals):
            if len(vals) < 4:
                return (sum(vals) / max(1, len(vals)),) * 2
            h = len(vals) // 2
            return sum(vals[:h]) / h, sum(vals[h:]) / (len(vals) - h)

        for tag, ss, first, ba, bd in (
                ("A", samples_a, first_a, base_abort[0], base_drop[0]),
                ("B", samples_b, first_b, base_abort[1], base_drop[1])):
            f1, f2 = half_means([x["free"] for x in ss])
            check("%s 内存没慢漏（后半 vs 前半）" % tag, f1 - f2 <= 4.0,
                  "前半 %.1fKB → 后半 %.1fKB（掉 %.1fKB，阈值 4KB）" % (f1, f2, f1 - f2))
            ups = [x["up"] for x in ss]
            mono = all(b >= c for c, b in zip(ups, ups[1:]))
            check("%s 没有中途复位（uptime 单调）" % tag, mono,
                  "起 %ds → 终 %ds" % (first["up"], ups[-1] if ups else -1))
            # 两端的 stat 字段并不对齐（Cardputer 不报 abort），读不到就明说"不判"，
            # 不能让 -1 去比 -1 混成一个假 PASS。
            if ba < 0:
                print("[skip] %s 的 stat 不报 abort 字段 —— 本条不判（固件差异，不是通过）" % tag)
            else:
                check("%s 挂机期间没 abort" % tag, all(x["abort"] == ba for x in ss),
                      "基线 %d，最大 %d" % (ba, max(x["abort"] for x in ss)))
            if bd < 0:
                print("[skip] %s 的 stat 不报 drop 字段 —— 本条不判" % tag)
            else:
                check("%s 挂机期间没丢片" % tag, all(x["drop"] == bd for x in ss),
                      "基线 %d，最大 %d" % (bd, max(x["drop"] for x in ss)))

        check("每条文字都送到了对端（8 秒内）", delivered == sent, "%d/%d" % (delivered, sent))
        check("发件箱没堆积（pend ≤ 2）", pend_max <= 2, "峰值 pend=%d" % pend_max)

        # 收尾快照：再确认没有卡在播放/录音里（卡住的话 nextSeq 也不再前进）
        fa, fb = snap(A, sa), snap(B, sb)
        check("挂机结束两端都还能应答", fa["up"] > 0 and fb["up"] > 0,
              "A up=%ds B up=%ds" % (fa["up"], fb["up"]))
        stuck = []
        for tag, x in (("A", fa), ("B", fb)):
            if "play=1" in x["raw"] or "rec=1" in x["raw"]:
                stuck.append(tag)
        check("挂机结束没卡在播放/录音", not stuck, "卡住：%s" % (",".join(stuck) or "无"))
    finally:
        for s in (sa, sb):
            try:
                s.close()
            except Exception:
                pass

    print("\n%s" % ("全部 PASS" if not _fails else "FAIL: " + "、".join(_fails)))
    return 0 if not _fails else 1


if __name__ == "__main__":
    sys.exit(main())
