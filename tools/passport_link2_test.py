#!/usr/bin/env python3
"""Passport ↔ Cardputer 双机验收（真的走 ESP-NOW，不是自环）。

    python tools/passport_link2_test.py                      # 自动找两个口
    python tools/passport_link2_test.py --a COM6 --b COM7
    python tools/passport_link2_test.py --skip-voice

验的是"一个人拿护照、一个人拿聊天盒"这条真实链路：
  发现 → 文字双向 → 语音双向 → 自己的话不会以"对方"的身份回显。

为什么必须两台：自环（`self 1`）走的是本机注入，**永远测不到**射频、
分片重传、ACK 位图、中继回环这四件事，而这四件正是现场"通不上"的全部来源。

两个固件的 mbox 格式完全不同，所以这里分开解析：
  Passport   `[0] me voice 2648ms` / `[1] peer t2-from-cardputer`
  Cardputer  `0 rx 60DC 语音 3.0s` / `1 me 447F txt`
"""

import argparse
import os
import re
import sys
import time

import serial
import serial.tools.list_ports as list_ports

BAUD = 115200
HERE = os.path.dirname(os.path.abspath(__file__))


# ── 串口 ────────────────────────────────────────────────────
def open_port(port, settle=0.5):
    s = serial.Serial()
    s.port = port
    s.baudrate = BAUD
    s.timeout = 0.2
    # 必须先压住 DTR/RTS 再 open()：C3/S3 的 USB-JTAG 会被自动复位电路拉起来，
    # 一复位刚才设的组号/信道就全丢了。
    try:
        s._dtr_state = False
        s._rts_state = False
    except Exception:
        pass
    s.open()
    try:
        s.dtr = False
        s.rts = False
    except Exception:
        pass
    time.sleep(settle)
    s.reset_input_buffer()
    return s


def read_quiet(s, quiet=0.18, limit=3.0):
    buf, last, t0 = "", time.time(), time.time()
    while time.time() - t0 < limit:
        time.sleep(0.02)
        chunk = s.read_all().decode("utf-8", "replace")
        if chunk:
            buf += chunk
            last = time.time()
        elif time.time() - last > quiet:
            break
    return buf


def cmd(s, line, wait=0.4):
    s.reset_input_buffer()
    s.write((line + "\n").encode())
    time.sleep(wait)
    return read_quiet(s)


def find_ports():
    hits = []
    for p in list_ports.comports():
        if "BTHENUM" in (p.hwid or "").upper():
            continue
        if (p.vid or 0) == 0x303A:
            hits.append(p.device)
    return sorted(hits)


# ── 断言 ────────────────────────────────────────────────────
_fails = []


def check(name, ok, detail=""):
    print("[%s] %s%s" % ("PASS" if ok else "FAIL", name, ("  |  " + detail) if detail else ""))
    if not ok:
        _fails.append(name)
    return ok


def fld(text, name):
    for ln in text.splitlines():
        if ln.strip().startswith(name):
            return ln.strip()
    return ""


# ── 两侧适配 ───────────────────────────────────────────────
class Passport:
    tag = "Passport"

    def ver(self, s):
        return fld(cmd(s, "ver", 0.4), "ver=")

    def stat(self, s):
        t = cmd(s, "stat", 0.6)
        return dict(raw=t,
                    up="up=1" in t, link="link=1" in t,
                    self_id=(re.search(r"self=(\w+)", t) or [None, ""])[1],
                    peer_id=(re.search(r"peer=(\w+)", t) or [None, ""])[1],
                    group=(re.search(r"g(\d+) ", t) or [None, ""])[1],
                    chan=(re.search(r"ch(\d+)", t) or [None, ""])[1],
                    playing="play=1" in t, recording="rec=1" in t)

    def prepare(self, s):
        # 息屏后第一下按键整组被吞，先点亮（`dim 0` 现在是幂等的"亮"）
        cmd(s, "dim 0", 0.2)
        cmd(s, "page 0", 0.2)

    def box(self, s):
        t = cmd(s, "mbox", 0.7)
        out = []
        for ln in t.splitlines():
            m = re.match(r"\[(\d+)\]\s+(me|peer)\s+(voice\s+(\d+)ms|.*)$", ln.strip())
            if m:
                out.append(dict(back=int(m.group(1)), mine=m.group(2) == "me",
                                is_voice=bool(m.group(4)),
                                dur=int(m.group(4)) if m.group(4) else 0,
                                text=ln.strip()))
        return out, t

    def clear(self, s):
        cmd(s, "clear", 0.8)

    def send_text(self, s, txt):
        return cmd(s, "send " + txt, 1.2)

    def send_voice(self, s, hold):
        """按住确定 hold 秒再松开 —— 和真人用对讲机完全同一条路径。"""
        cmd(s, "key ok", 0.3)
        time.sleep(hold)
        return cmd(s, "key ok:release", 0.9)

    def plays(self, s):
        """累计开始播放次数。断言"收到语音有没有真的去放"必须靠它：
        只看 play=1 的话，一条 2 秒语音在两条命令之间就播完了，
        脚本永远读到 0 —— 那是假失败，不是固件没播。"""
        m = re.search(r"plays=(\d+)", self.stat(s)["raw"])
        return int(m.group(1)) if m else -1

    def playing(self, s):
        return self.stat(s)["playing"]


class Cardputer:
    tag = "Cardputer"

    def ver(self, s):
        return fld(cmd(s, "ver", 0.4), "ver=")

    def stat(self, s):
        t = cmd(s, "stat", 0.7)
        return dict(raw=t,
                    up="up=1" in t, link="link=1" in t,
                    self_id=(re.search(r"id=(\w+)", t) or [None, ""])[1],
                    peer_id=(re.search(r"peer id=(\w+)", t) or [None, ""])[1],
                    group=(re.search(r" g(\d+) ", t) or [None, ""])[1],
                    chan=(re.search(r" ch(\d+)", t) or [None, ""])[1],
                    online=" online" in t,
                    playing="play=1" in t or bool(re.search(r"playing=1", t)))

    def prepare(self, s):
        cmd(s, "dim 0", 0.2)      # Cardputer 的 dim 是"设成"语义，幂等
        cmd(s, "page 0", 0.2)

    def box(self, s):
        t = cmd(s, "mbox", 0.7)
        out = []
        for ln in t.splitlines():
            m = re.match(r"(\d+)\s+(me|rx)\s+(\w+)\s+(.*)$", ln.strip())
            if m:
                body = m.group(4)
                dur = 0
                if "语音" in body:
                    d = re.search(r"([\d.]+)s", body)
                    dur = int(float(d.group(1)) * 1000) if d else 0
                out.append(dict(back=int(m.group(1)), mine=m.group(2) == "me",
                                is_voice="语音" in body, dur=dur, text=ln.strip()))
        return out, t

    def clear(self, s):
        cmd(s, "clear", 0.8)

    def send_text(self, s, txt):
        return cmd(s, "send " + txt, 1.4)

    def send_voice(self, s, sec):
        return cmd(s, "voice %d" % sec, 4.0)

    def playing(self, s):
        return self.stat(s)["playing"]


def wait_peer(a, b, sa, sb, limit=14.0):
    """等两边 BEACON 互相看见（5 秒一发 + 余量）。"""
    t0 = time.time()
    while time.time() - t0 < limit:
        xa, xb = a.stat(sa), b.stat(sb)
        if xa["peer_id"] and xa["peer_id"] != "0000" and xb["online"]:
            return xa, xb
        time.sleep(1.0)
    return a.stat(sa), b.stat(sb)


def wait_for(fn, pred, limit=25.0, step=1.0):
    """轮询到 pred 成立为止，返回 (值, 用时)。

    为什么不能"等 3.5 秒然后查一次"：一条 3 秒语音是 121 片，边发边等 ACK，
    实测要 2~8 秒才落地（取决于丢包重传轮数）。固定等待在快的机器上过、
    在慢的机器上判失败 —— 这类假失败最费时间，因为两边日志都正常。"""
    t0 = time.time()
    v = fn()
    while time.time() - t0 < limit:
        if pred(v):
            return v, time.time() - t0
        time.sleep(step)
        v = fn()
    return v, time.time() - t0


def newest(box, mine=False):
    for m in box:
        if m["back"] == 0:
            return m
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--a", default=os.environ.get("PASSPORT_PORT", ""), help="Passport 口")
    ap.add_argument("--b", default=os.environ.get("CAP_PORT", ""), help="Cardputer 口")
    ap.add_argument("--group", type=int, default=427)
    ap.add_argument("--chan", type=int, default=1)
    ap.add_argument("--hold", type=float, default=1.5, help="Passport 按住说话秒数")
    ap.add_argument("--hold-b", type=float, default=2.0, help="Cardputer 说话秒数")
    ap.add_argument("--skip-voice", action="store_true")
    ap.add_argument("--no-clear", action="store_true", help="不清空历史（保留现场）")
    a = ap.parse_args()

    pa, pb = a.a, a.b
    if not (pa and pb):
        found = find_ports()
        print("探测到串口：" + " ".join(found))
        if len(found) != 2:
            sys.exit("需要正好两个 ESP32 串口，用 --a/--b 指定")
        pa, pb = found

    A, B = Passport(), Cardputer()
    sa = open_port(pa)
    sb = open_port(pb)
    print("Passport=%s  Cardputer=%s" % (pa, pb))
    try:
        check("Passport 固件在线", "ver=" in A.ver(sa), A.ver(sa))
        check("Cardputer 固件在线", "ver=" in B.ver(sb), B.ver(sb))

        sa_, sb_ = A.stat(sa), B.stat(sb)
        check("Passport 已上线", sa_["up"], sa_["raw"].splitlines()[0] if sa_["raw"] else "")
        check("Cardputer 已上线", sb_["up"], sb_["raw"].splitlines()[0] if sb_["raw"] else "")
        cmd(sa, "group %d" % a.group, 0.5)
        cmd(sa, "chan %d" % a.chan, 0.6)
        cmd(sb, "group %d" % a.group, 0.5)
        cmd(sb, "chan %d" % a.chan, 0.6)
        sa_, sb_ = A.stat(sa), B.stat(sb)
        check("两台同组同信道", sa_["group"] == sb_["group"] == str(a.group)
              and sa_["chan"] == sb_["chan"] == str(a.chan),
              "g%s ch%s / g%s ch%s" % (sa_["group"], sa_["chan"], sb_["group"], sb_["chan"]))

        if not a.no_clear:
            A.clear(sa)
            B.clear(sb)
        A.prepare(sa)
        B.prepare(sb)

        sa_, sb_ = wait_peer(A, B, sa, sb)
        check("互相发现（BEACON 收到）",
              sa_["peer_id"] not in ("", "0000") and sb_["online"],
              "A 看到 peer=%s / B 看到 peer=%s" % (sa_["peer_id"], sb_["peer_id"]))
        check("两边报的 id 互相吻合",
              sa_["peer_id"].upper() == sb_["self_id"].upper()
              and sb_["peer_id"].upper() == sa_["self_id"].upper(),
              "A自%s 看%s / B自%s 看%s" % (sa_["self_id"], sa_["peer_id"],
                                          sb_["self_id"], sb_["peer_id"]))

        # ── 文字双向 ──
        t = time.strftime("%H%M%S")
        m_ab = "P2C-%s" % t
        m_ba = "C2P-%s" % t
        A.send_text(sa, m_ab)
        time.sleep(2.0)
        bx, raw = B.box(sb)
        check("B 收到 A 的文字", any(m_ab in m["text"] and not m["mine"] for m in bx),
              "mbox: " + (raw.strip().splitlines()[0] if raw.strip() else "空"))
        A.send_text(sa, "ECHO-CHECK-AB-%s" % t)
        time.sleep(2.0)
        ax, raw = A.box(sa)
        echo = [m for m in ax if not m["mine"]]
        check("A 不会把自己的话当对方收到（中继回环已封）", not echo,
              "peer 条目=" + str(len(echo)) + (" " + echo[0]["text"] if echo else ""))

        B.send_text(sb, m_ba)
        time.sleep(2.0)
        ax, raw = A.box(sa)
        check("A 收到 B 的文字", any(m_ba in m["text"] and not m["mine"] for m in ax),
              "mbox: " + (raw.strip().splitlines()[0] if raw.strip() else "空"))

        if not a.skip_voice:
            # ── 语音 A→B ──
            o = A.send_voice(sa, a.hold)
            # 按住到配置上限（3 秒）时固件会自己收工，打的是 `ptt full ms=…`，
            # 不再是松手分支的 `ptt ms=…`。只认前者的脚本会报"没有 ptt 行"，
            # 于是明明录上了却判失败 —— 这里两种都收。
            line = ""
            for ln in o.splitlines():
                if re.match(r"\s*ptt( full)? ms=", ln):
                    line = ln.strip()
            print("     " + (line or "(松手那次没抓到 ptt 行)"))
            queued = "queued=1" in line
            if not line:
                # 按住到配置上限时，固件在录音期间就自己收工（`ptt full`），
                # 那行打在 sleep 窗口里，松手这次 read 抓不到。判据改看状态：
                # 自己那条语音气泡在不在 —— 一样硬，而且与命令时序无关。
                ax0, _ = A.box(sa)
                queued = any(m["mine"] and m["is_voice"] for m in ax0)
                line = "上限自动收工，改判气泡：" + ("有" if queued else "没有")
            check("A 录音入队", queued, line)
            # 轮询而不是死等：121 片要 2~8 秒才落地（见 wait_for 注释）
            nv, spent = wait_for(lambda: newest(B.box(sb)[0]),
                                 lambda v: bool(v and v["is_voice"] and not v["mine"]))
            check("B 收到 A 的语音（气泡 + 时长）",
                  bool(nv and nv["is_voice"] and not nv["mine"] and nv["dur"] >= 800),
                  "%s（%.1fs 到）" % (nv["text"] if nv else "(空 mbox)", spent))
            # 时长必须与按住时长吻合。只判 ">=800ms" 的话，截断成一半也算过 ——
            # 而"语音只传出去半条"正是分片层最容易悄悄发生的事。
            want = int(a.hold * 1000)
            got = nv["dur"] if nv else 0
            check("A→B 语音时长没被截断", abs(got - want) <= 450,
                  "发 %dms 收 %dms" % (want, got))

            # 两个方向之间留一段真实对话的停顿。
            # 这不是"让测试变松"：紧贴着发的话，A 这边可能还在补发/回 ACK，
            # B 一开口就是半双工对撞（实测"上一条通、下一条必失败"）。
            # 真人按下说话之前本来就会停一下，这里复现的是真实用法。
            time.sleep(2.0)

            # ── 语音 B→A ──
            before = A.plays(sa)
            B.send_voice(sb, a.hold_b)
            nv, spent = wait_for(lambda: newest(A.box(sa)[0]),
                                 lambda v: bool(v and v["is_voice"] and not v["mine"]))
            ok_a = bool(nv and nv["is_voice"] and not nv["mine"] and nv["dur"] >= 1000)
            check("A 收到 B 的语音（气泡 + 时长）", ok_a,
                  "%s（%.1fs 到）" % (nv["text"] if nv else "(空 mbox)", spent))
            wantb = int(a.hold_b * 1000)
            gotb = nv["dur"] if (nv and not nv["mine"]) else 0
            check("B→A 语音时长没被截断", abs(gotb - wantb) <= 450,
                  "发 %dms 收 %dms" % (wantb, gotb))
            # 收到语音后应当真的去播（s_wantPlay → playStart）
            # 播放是"收到之后才起"的，轮询一下；直接读一次在慢路径上会读到 0
            after, spent = wait_for(lambda: A.plays(sa),
                                    lambda v: v > before >= 0, limit=15.0)
            played = after > before >= 0
            check("A 收到后自动播放", played,
                  "plays %s → %s（%.1fs）" % (before, after, spent))

        print("\n" + ("全部 PASS" if not _fails else "FAIL: " + "、".join(_fails)))
        if _fails:
            print("现场状态：")
            print("  A: " + A.stat(sa)["raw"].strip().replace("\n", " / ")[:300])
            print("  B: " + B.stat(sb)["raw"].strip().replace("\n", " / ")[:300])
        return 1 if _fails else 0
    finally:
        for s in (sa, sb):
            try:
                s.close()
            except Exception:
                pass


if __name__ == "__main__":
    sys.exit(main())
