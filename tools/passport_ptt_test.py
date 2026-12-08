#!/usr/bin/env python3
"""Passport 对讲链路验收（不需要第二台设备、不需要耳朵）。

为什么要这条脚本：真正要验的是「按键 → 录音 → μ-law 编码 → 进发件箱 →
收 → 播放」这条链，而手上只有一台 Passport，另一台 Cardputer 跑的是 CapChat
（命令表里根本没有音频命令）。所以分两段验：

  发送段  key ok（按下）→ 等 1.5 秒（"说话"）→ key ok:release（松开）
          固件在 RELEASE 里做 recStop + queueVoice，成功就会在发件箱里出现
          一条 voice 消息。mbox 里能看到它 → 编码与入队都通。
          （没有 peer 时 ESP-NOW 发不出去，txfail 会涨，这不影响本段结论。）

  接收段  vfake —— 固件自己合成一条 440Hz 语音，走**真正的收到消息分支**
          （s_voiceMine=false → s_wantPlay）→ 播放。回 vfake=NNN 说明
          解码+播放被调起来了。

  录满段  --full：按住 5 秒不松手，3 秒处应当自己收工入队。

两段都过 = 除射频外整条对讲链通。射频那一段要靠第二台设备，另行验。

用法：
    python tools/passport_ptt_test.py --port COM6
    python tools/passport_ptt_test.py --port COM6 --hold 2.5
    python tools/passport_ptt_test.py --port COM6 --full --rounds 5
    python tools/passport_ptt_test.py --port COM6 --fill 10      # 先用 10 条文字灌满屏
"""

import argparse
import os
import sys
import time

import serial
import serial.tools.list_ports as list_ports

BAUD = 115200


def pick_port(explicit=""):
    if explicit:
        return explicit
    ports = [p.device for p in list_ports.comports()
             if "BTHENUM" not in (p.hwid or "").upper()]
    if len(ports) == 1:
        return ports[0]
    if not ports:
        sys.exit("没有 USB 串口")
    sys.exit("多个串口，用 --port 指定：" + " ".join(ports))


def open_port(port):
    ser = serial.Serial()
    ser.port = port
    ser.baudrate = BAUD
    ser.timeout = 0.2
    # 打开前压住 DTR/RTS：C3 的 USB-JTAG 会被自动复位电路拉起来
    try:
        ser._dtr_state = False
        ser._rts_state = False
    except Exception:
        pass
    ser.open()
    try:
        ser.dtr = False
        ser.rts = False
    except Exception:
        pass
    time.sleep(0.3)
    return ser


def read_quiet(ser, quiet=0.18, limit=3.0):
    buf, last, t0 = "", time.time(), time.time()
    while time.time() - t0 < limit:
        time.sleep(0.02)
        chunk = ser.read_all().decode("utf-8", "replace")
        if chunk:
            buf += chunk
            last = time.time()
        elif time.time() - last > quiet:
            break
    return buf


def cmd(ser, line, wait=0.25):
    ser.reset_input_buffer()
    ser.write((line + "\n").encode())
    time.sleep(wait)
    return read_quiet(ser)


def field(text, name):
    for ln in text.splitlines():
        ln = ln.strip()
        if ln.startswith(name):
            return ln
    return ""


def newest_is_voice(box):
    """mbox 最新一条（[0]）是不是 voice。

    ⚠ 不能用 "mbox n 变大了" 当判据：气泡环是 32 条循环覆盖的，灌满之后
      n 会一直停在 32，入队成功也不会涨 —— 那不叫失败，叫环满了。
    """
    for ln in box.splitlines():
        ln = ln.strip()
        if ln.startswith("[0]"):
            return "voice" in ln
    return False


def wait_idle(ser, limit=6.0):
    """等播放/录音都结束、屏幕亮着、并且站在聊天页再发按键命令。

    播放现在是非阻塞的（不挡主循环），但 vfake 那种 3 秒语音仍在占 DAC，
    这期间按确定会先被掐掉。先等干净再按键，判据才不掺别的原因。

    ★ 必须 `dim 0`（= wake）：息屏后的第一下按键**整组被吞掉**（连松开也吞），
      这是固件故意的（手机上也是这个手感）。但不先点亮就去按键，得到的
      正是"第 1 轮 FAIL 没入队、后面几轮全 PASS" —— 因为只有第一轮前面
      隔着一段 >30s 的闲置。这个坑真踩过，不是固件坏了。
    """
    t0 = time.time()
    ok = False
    while time.time() - t0 < limit:
        st = cmd(ser, "stat", 0.5)
        line = field(st, "audio play=")
        if line and "play=0" in line and "rec=0" in line:
            ok = True
            break
        time.sleep(0.25)
    # ⚠ 还要回聊天页：一次"不足 0.4s 的点击"会进快捷短句页（P_PICK），
    #   那一页上按确定是发短句、不是录音。不先回页，后面一律看到"按了不录"。
    st2 = cmd(ser, "stat", 0.5)
    if "page=0" not in field(st2, "ver="):
        cmd(ser, "page 0", 0.3)
    dimmed = "dim=1" in field(st2, "disp ")
    cmd(ser, "dim 0", 0.2)          # 亮屏 + 刷新 s_lastAct（幂等）
    return ok, dimmed


def stage_send(ser, hold=1.5, verbose=True):
    """发送段：按住 hold 秒再松开，期望 queued=1 且最新气泡是 voice。

    失败时把**原始串口行**全打出来。之前只打印 field(...) 的匹配结果，
    失败行是空的，等于没有证据 —— 排查时只能靠猜。
    """
    idle_ok, was_dim = wait_idle(ser)
    if verbose:
        print("\n[发送段] 按住确定 %.1fs 后松开（此时应当开始录音）" % hold)
        if was_dim:
            print("  （进段前屏幕是息屏状态，已 dim 0 点亮 —— 否则第一下按键会被整组吞掉）")
        if not idle_ok:
            print("  ⚠ 等了 6 秒播放/录音还没停，本轮结论可能被上一段的残留干扰")
    box0 = cmd(ser, "mbox", 0.6)
    n_before = field(box0, "mbox n=")
    out = cmd(ser, "key ok", 0.3)
    start_line = field(out, "ptt start")
    if verbose:
        print("  " + (start_line or "(没有 ptt start 行)") + " | " + field(out, "key "))
    time.sleep(hold)
    st_mid = cmd(ser, "stat", 0.6)
    rec_line = field(st_mid, "audio play=")
    if verbose:
        print("  录音中: " + (rec_line or "(无 stat)"))
    out = cmd(ser, "key ok:release", 0.8)
    pttline = field(out, "ptt ")
    box = cmd(ser, "mbox", 0.8)
    queued = "queued=1" in pttline
    newest = newest_is_voice(box)
    ok = queued and newest
    if verbose or not ok:
        print("  " + field(out, "key "))
        print("  " + (pttline or "(没有 ptt 诊断行 —— 固件版本太旧 / 主循环没收到释放)"))
        print("  发件箱:")
        for ln in box.splitlines():
            if ln.strip().startswith("[") or ln.strip().startswith("mbox"):
                print("    " + ln.strip())
    if not ok:
        # 失败必须有可复核的原始证据：三条线分别是"按下没开录"、"录了但没收工"、"收工了但没入队"
        print("  ✗ 原始证据：")
        print("    ptt start   : " + (start_line or "(空)"))
        print("    录音中 stat : " + (rec_line or "(空)"))
        print("    松开后 ptt  : " + (pttline or "(空)"))
        ev = [ln.strip() for ln in out.splitlines() if ln.strip().startswith("ev ")]
        print("    松开前后按键: " + (" / ".join(ev) if ev else "(没有 ev 行 —— 按键事件根本没到固件)"))
        print("    松开后 stat : " + (field(cmd(ser, "stat", 0.6), "ver=") or "(空)"))
        print("    气泡 n      : " + (n_before or "(空)") + " → " + (field(box, "mbox n=") or "(空)"))
        print("    判据        : queued=%s newest_voice=%s" % (queued, newest))
    else:
        print("  发送段: PASS 入队成功（最新气泡是 voice）")
    return ok


def stage_recv(ser):
    """接收段：走真正的"收到消息"分支播放一条自合成语音。"""
    print("\n[接收段] 让固件合成一条 440Hz 语音，按「收到消息」的分支播放")
    out = cmd(ser, "vfake", 2.0)
    print("  " + (field(out, "vfake=") or "(无 vfake 回显)"))
    played = "vfake=" in out
    print("  接收段: " + ("PASS" if played else "FAIL 没被播放分支接收"))
    return played


def stage_autofull(ser):
    """录满自动收工：按住不松手超过 VOICE_MAX_SEC，应当自己入队并"发出去"。

    为什么单独验：语音缓冲只有 3 秒（24KB μ-law）。满了以后 audio 层会静默停录，
    如果主循环不接这一手，用户会对着板子说十几秒、屏幕上一直显示"录音中"，
    实际只存了 3 秒 —— 最容易被当成"录音坏了"。
    判据是「不松手也出现 ptt full … queued=1」，以及松手后气泡不再 +1。
    """
    wait_idle(ser)
    print("\n[录满自动收工] 按住 5 秒不松手（上限 3 秒，应当自己收工）")
    n0 = field(cmd(ser, "mbox", 0.6), "mbox n=")
    cmd(ser, "key ok", 0.3)
    # 一边按一边收串口：录满那一刻的行是**异步**打出来的，
    # 之前用"sleep 5 再读一次"会漏 —— 按键事件可能压在别的操作后面，
    # 实际开录时刻比脚本以为的晚，3 秒门限就更晚。
    auto = ""
    t0 = time.time()
    while time.time() - t0 < 9.0:
        chunk = read_quiet(ser, 0.15, 0.5)
        if chunk:
            auto += chunk
            if "ptt full" in auto:
                break
    print("  " + (field(auto, "ptt full") or "(没等到 ptt full)"))
    box = cmd(ser, "mbox", 0.8)
    n1 = field(box, "mbox n=")
    new1 = newest_is_voice(box)
    rel = cmd(ser, "key ok:release", 0.6)        # 松手后的响应要在这里看，别另读
    n2 = field(cmd(ser, "mbox", 0.6), "mbox n=")
    ok = ("queued=1" in auto) and new1 and (n2 == n1) and ("ptt ms=" not in rel)
    print("  录满段: " + ("PASS 自己收工、松手不重复入队" if ok else "FAIL")
          + "   （%s → %s → %s，松手后%s多余 ptt 行）"
          % (n0, n1, n2, "有" if "ptt ms=" in rel else "没有"))
    if not ok and not field(auto, "ptt full"):
        print("    原始串口: " + (auto.strip().replace("\n", " / ")[:400] or "(空)"))
    return ok


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default=os.environ.get("PASSPORT_PORT", ""))
    ap.add_argument("--hold", type=float, default=1.5, help="按住说话的秒数")
    ap.add_argument("--full", action="store_true", help="加测「录满自动收工」")
    ap.add_argument("--rounds", type=int, default=1, help="连跑几轮（每轮发送+接收）")
    ap.add_argument("--fill", type=int, default=0, help="先用 N 条文字灌满气泡")
    a = ap.parse_args()

    port = pick_port(a.port)
    print("串口 " + port)
    ser = open_port(port)
    fails = []
    try:
        ser.reset_input_buffer()
        time.sleep(0.2)

        ver = cmd(ser, "ver", 0.4)
        print("  " + field(ver, "ver="))
        st = cmd(ser, "stat", 0.6)
        print("  " + field(st, "stat "))
        print("  " + field(st, "free="))
        if a.fill:
            # 灌气泡是为了复现「满屏时按键延迟」—— 空表跑得再顺也不算验过。
            print("  灌 %d 条文字…" % a.fill)
            for i in range(a.fill):
                cmd(ser, "send fill-%02d" % (i + 1), 0.12)
            print("  " + field(cmd(ser, "mbox", 0.6), "mbox n="))

        for r in range(a.rounds):
            if a.rounds > 1:
                print("\n##### 第 %d 轮" % (r + 1))
            if not stage_send(ser, a.hold):
                fails.append("第%d轮发送段" % (r + 1) if a.rounds > 1 else "发送段")
            if not stage_recv(ser):
                fails.append("第%d轮接收段" % (r + 1) if a.rounds > 1 else "接收段")
            if a.full and not stage_autofull(ser):
                fails.append("第%d录满段" % (r + 1) if a.rounds > 1 else "录满段")

        st2 = cmd(ser, "stat", 0.8)
        print("\n" + ("全部 PASS" if not fails else "FAIL: " + "、".join(fails)))
        # 播放/录音之后堆有没有掉下去，是"静态缓冲 vs 动态分配"的判据；
        # 这块板没有 PSRAM，泄漏 20KB 就够它跑不动。
        print("  " + field(st2, "free=") + "   （对比 start 时的 free，掉超过 20KB 要查泄漏）")
    finally:
        ser.close()


if __name__ == "__main__":
    main()
