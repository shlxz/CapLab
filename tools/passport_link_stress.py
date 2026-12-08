#!/usr/bin/env python3
"""Passport ↔ Cardputer 连续语音压力测试（真射频）。

    python tools/passport_link_stress.py --rounds 6
    python tools/passport_link_stress.py --rounds 6 --hold 3.0

单条能通不等于连发能通：每一条 3 秒语音都是 121 片 + 5 轮补片 + 一次自动播放，
真正的泄漏和状态残留（发件箱没回收、重新拼缓冲没释放、recStart/stop 失步）
只会在第 4、5 条之后露出来。所以这里只做一件事：**连发、每条都要落地**。

判据（每条都必须是硬数字，不看 toast）：
  · 对端 mbox 出现新的 voice 气泡，时长与按住时长吻合
  · 两端 free 内存不塌（掉超过 8KB 视为泄漏）
  · 失败条数 = 0
"""

import argparse
import os
import re
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from passport_link2_test import (  # noqa: E402
    Passport, Cardputer, open_port, cmd, find_ports, wait_for, newest, check, _fails,
)


def free_kb(stat_raw):
    m = re.search(r"free=(\d+)KB", stat_raw)
    return int(m.group(1)) if m else -1


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--a", default=os.environ.get("PASSPORT_PORT", ""))
    ap.add_argument("--b", default=os.environ.get("CAP_PORT", ""))
    ap.add_argument("--rounds", type=int, default=6)
    ap.add_argument("--hold", type=float, default=3.0, help="每条语音按住秒数（上限 3）")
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
    print("Passport=%s  Cardputer=%s  轮数=%d  每条 %.1fs" % (pa, pb, a.rounds, a.hold))
    try:
        cmd(sa, "group %d" % a.group, 0.5)
        cmd(sa, "chan %d" % a.chan, 0.6)
        cmd(sb, "group %d" % a.group, 0.5)
        cmd(sb, "chan %d" % a.chan, 0.6)
        A.clear(sa)
        B.clear(sb)
        A.prepare(sa)
        B.prepare(sb)

        def peer_ok():
            x, y = A.stat(sa), B.stat(sb)
            return x["peer_id"] not in ("", "0000") and y["online"]
        _, spent = wait_for(peer_ok, bool, limit=20.0)
        check("互相发现", peer_ok(), "%.1fs" % spent)

        base_a = free_kb(A.stat(sa)["raw"])
        base_b = free_kb(B.stat(sb)["raw"])
        print("基线 free: A=%dKB B=%dKB" % (base_a, base_b))

        want = int(a.hold * 1000)
        ok_n = 0
        for i in range(a.rounds):
            # ── A → B ──
            A.send_voice(sa, a.hold)
            def got_b():
                return newest(B.box(sb)[0])
            v, spent = wait_for(got_b, lambda m: bool(m and m["is_voice"] and not m["mine"]),
                                limit=25.0)
            dur = v["dur"] if (v and not v["mine"]) else 0
            good = bool(v and v["is_voice"] and abs(dur - want) <= 450)
            check("第 %d 轮 A→B（%dms）" % (i + 1, want), good,
                  "%s（%.1fs 到）" % (v["text"] if v else "(空)", spent))
            ok_n += good

            # ── B → A ──
            B.send_voice(sb, a.hold)
            def got_a():
                return newest(A.box(sa)[0])
            v2, spent2 = wait_for(got_a, lambda m: bool(m and m["is_voice"] and not m["mine"]),
                                  limit=25.0)
            dur2 = v2["dur"] if (v2 and not v2["mine"]) else 0
            good2 = bool(v2 and v2["is_voice"] and abs(dur2 - want) <= 450)
            check("第 %d 轮 B→A（%dms）" % (i + 1, want), good2,
                  "%s（%.1fs 到）" % (v2["text"] if v2 else "(空)", spent2))
            ok_n += good2

            fa, fb = free_kb(A.stat(sa)["raw"]), free_kb(B.stat(sb)["raw"])
            print("        free A=%dKB B=%dKB  累计成功 %d/%d" % (fa, fb, ok_n, 2 * (i + 1)))

        end_a = free_kb(A.stat(sa)["raw"])
        end_b = free_kb(B.stat(sb)["raw"])
        check("连发后 A 内存没塌（≤8KB）", end_a >= base_a - 8,
              "%dKB → %dKB" % (base_a, end_a))
        check("连发后 B 内存没塌（≤8KB）", end_b >= base_b - 8,
              "%dKB → %dKB" % (base_b, end_b))
        check("全部 %d 条都落地" % (2 * a.rounds), ok_n == 2 * a.rounds,
              "%d/%d" % (ok_n, 2 * a.rounds))

        print("\n" + ("全部 PASS" if not _fails else "FAIL: " + "、".join(_fails)))
        if _fails:
            print("现场：\n  A: " + A.stat(sa)["raw"].strip().replace("\n", " / ")[:320])
            print("  B: " + B.stat(sb)["raw"].strip().replace("\n", " / ")[:320])
        return 1 if _fails else 0
    finally:
        for s in (sa, sb):
            try:
                s.close()
            except Exception:
                pass


if __name__ == "__main__":
    sys.exit(main())
