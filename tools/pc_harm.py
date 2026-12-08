#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""用电脑麦克风（WDM-KS 直通，绕过 Windows 音频增强）测设备发声的谐波结构。

为什么用 WDM-KS：MME / DirectSound 会走 Windows 音频引擎，那里挂着
"噪声抑制 / AGC / 音频增强"，会把待测信号的谐波改掉，测出来的失真不是设备的。
WDM-KS 直接读内核流，基线 RMS 实测 0.0009（其他通道 0.0138 且乱跳）。

用法：
    python tools/pc_harm.py <hz> <amp>            # 单次
    python tools/pc_harm.py <hz> <amp1> <amp2>    # 连测多个幅度做 A/B
    可选 --reg R=V[,R=V...]  在每次发声前写寄存器（现场改配置对比）

判据：
    · 总电平（RMS）随 amp 线性变化 → 数字幅度真的到了 DAC
    · 2k/1k 差值随 amp 下降而变小 → 限幅（削波）导致失真，调小音量能救
    · 2k/1k 差值在任何幅度都相同 → 结构性失真（帧格式/模拟级偏置），与音量无关
"""
import sys, time, argparse
import numpy as np
import serial
import sounddevice as sd

PORT = "COM6"
FS = 48000
DEV = 17          # WDM-KS 麦克风阵列 1


def rec_with_tone(hz, amp, ms=2500, dev=DEV, regs=None, play=False):
    """录一段并在中途让设备发声，返回 (波形, 基线段, 发声段)。"""
    dur = 6.0
    buf = sd.rec(int(dur * FS), samplerate=FS, channels=1, dtype="float32", device=dev)
    time.sleep(1.0)
    s = serial.Serial(PORT, 115200, timeout=0.2)
    time.sleep(0.15)
    s.reset_input_buffer()
    if regs:
        for rv in regs:
            s.write(("areg %s\n" % rv.replace("=", " ")).encode())
            time.sleep(0.05)
    if play:
        s.write(("playtone %d %d %d\n" % (hz, ms, amp)).encode())
    else:
        s.write(("beep %d %d %d\n" % (hz, ms, amp)).encode())
    time.sleep(ms / 1000.0 + 0.8)
    s.read(600)
    s.close()
    sd.wait()
    x = buf[:, 0].astype(np.float64)

    # 用 50ms 窗口找最响的一段当"发声"，最开始的 0.8s 当基线
    step = int(0.05 * FS)
    env = np.array([np.sqrt((x[i:i + step] ** 2).mean()) for i in range(0, len(x) - step, step)])
    best = int(np.argmax(env))
    center = (best + 0.5) * 0.05
    half = min(ms / 2000.0, 0.6)
    tone = x[max(0, int((center - half) * FS)):int((center + half) * FS)]
    base = x[int(0.15 * FS):int(0.85 * FS)]
    return x, base, tone


def spectrum(seg):
    seg = seg - seg.mean()
    sp = np.abs(np.fft.rfft(seg * np.hanning(len(seg))))
    f = np.fft.rfftfreq(len(seg), 1 / FS)
    return f, sp


def band(f, sp, fc, half=12.0):
    m = (f >= fc - half) & (f <= fc + half)
    return sp[m].sum() if m.any() else 1e-30


def analyze(hz, amp, ms=2500, regs=None, play=False):
    _, base, tone = rec_with_tone(hz, amp, ms, regs=regs, play=play)
    if len(tone) < 1024:
        print("amp=%-6d 采集过短，跳过" % amp)
        return None
    fb, sb = spectrum(base)
    ft, st = spectrum(tone)
    rms = np.sqrt((tone ** 2).mean())
    d = lambda f_, s_, fc: 10 * np.log10(max(band(f_, s_, fc), 1e-30))
    base1 = d(fb, sb, hz)
    h = {}
    for k in range(2, 7):
        if hz * k > FS / 2 - 100:
            break
        # 同时扣掉基线在同一个频率上的固定成分（房间噪声/采集链杂散）
        h[k] = d(ft, st, hz * k) - d(fb, sb, hz * k)
    fund = d(ft, st, hz) - base1
    peak = ft[(ft > hz * 0.9) & (ft < hz * 1.1)]
    pk = peak[np.argmax(st[(ft > hz * 0.9) & (ft < hz * 1.1)])] if len(peak) else 0
    rel = "  ".join("%dk=%+.0f" % (k, h[k] - fund) for k in sorted(h))
    print("amp=%-6d RMS=%.5f  基波=%+5.1fdB  峰=%.1fHz  %s"
          % (amp, rms, fund, pk, rel))
    return dict(amp=amp, rms=rms, fund=fund, peak=pk, rel={k: h[k] - fund for k in h})


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("hz", type=float)
    ap.add_argument("amps", nargs="+", type=int)
    ap.add_argument("--ms", type=int, default=2500)
    ap.add_argument("--reg", default=None, help="每次发声前写寄存器，形如 32=80")
    ap.add_argument("--play", action="store_true",
                    help="走 playtone（完整真实播放链路：μ-law→归一化→软限幅→DAC）；"
                         "默认走 beep（直接写正弦表，绕过归一化）")
    a = ap.parse_args()
    regs = None
    if a.reg:
        regs = [r.replace("=", " ") for r in a.reg.split(",")]
    print("hz=%.0f  ms=%d  regs=%s  route=%s" % (a.hz, a.ms, regs,
          "playtone(完整链路)" if a.play else "beep(旁路)"))
    out = []
    for amp in a.amps:
        r = analyze(a.hz, amp, a.ms, regs, play=a.play)
        if r:
            out.append(r)
        time.sleep(0.8)
    if len(out) > 1:
        print("\n对照：")
        for r in out:
            print("  amp=%-6d RMS=%.5f  2k/1k=%+.1fdB  3k/1k=%+.1fdB"
                  % (r["amp"], r["rms"], r["rel"].get(2, float("nan")),
                     r["rel"].get(3, float("nan"))))


if __name__ == "__main__":
    main()
