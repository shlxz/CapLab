"""Passport 音频环路诊断：边放边录 + FFT，把「破音」量化成 THD+N。

为什么要这么做
--------------
纯音「听起来破」这件事靠耳朵无法定位：可能是 codec 时钟、帧格式、DAC 增益，
也可能是喇叭本身。设备上有 ES8311 的 ADC，能一边放音一边把扬声器的声音录回来，
于是可以把问题拆成两半：
  · 录音频谱干净（谐波低、底噪低）→ DAC/数字域没问题，失真在喇叭/功放（模拟端）
  · 录音谐波一堆 / 底噪糊成一片 → 失真在数字域（时钟抖动、位对齐、格式）

用法
----
    python tools/passport_micdiag.py [hz] [ms]

输出：峰值频率、信号/谐波/噪声能量、THD+N、SNR，以及频谱前 8 个峰。
"""

import sys
import time

import numpy as np
import serial

PORT = "COM6"


def capture(hz, ms, amp, port=PORT, timeout=12.0):
    s = serial.Serial(port, 115200, timeout=0.2)
    try:
        time.sleep(0.4)
        s.reset_input_buffer()
        s.write(("beepdump %.0f %d %d\n" % (hz, ms, amp)).encode())
        buf = b""
        t0 = time.time()
        while time.time() - t0 < timeout:
            buf += s.read(4096)
            if b"mic end" in buf:
                break
    finally:
        s.close()

    text = buf.decode("utf-8", "replace").replace("\r", "\n")
    rate = None
    n_samples = 0
    for line in text.split("\n"):
        if line.startswith("mic n="):
            parts = dict(p.split("=") for p in line.split()[1:] if "=" in p)
            rate = int(parts.get("rate", 0)) or None
            n_samples = int(parts.get("n", 0))

    # 十六进制行：只认纯 hex（长度 4 的倍数）且出现在 mic n= 之后
    vals = []
    started = False
    for line in text.split("\n"):
        line = line.strip()
        if line.startswith("mic n="):
            started = True
            continue
        if line == "mic end":
            break
        if not started:
            continue
        if len(line) >= 4 and len(line) % 4 == 0 and all(c in "0123456789ABCDEF" for c in line):
            for i in range(0, len(line), 4):
                vals.append(int(line[i:i + 4], 16))
    pcm = np.array([v - 65536 if v >= 32768 else v for v in vals], dtype=np.float64)
    return pcm, rate, n_samples


def analyze(pcm, rate, f0):
    x = pcm / 32768.0
    x = x - x.mean()
    n = len(x)
    if n < 256:
        print("样本太少（%d），无法分析" % n)
        return

    w = np.hanning(n)
    spec = np.abs(np.fft.rfft(x * w)) ** 2
    freqs = np.fft.rfftfreq(n, 1.0 / rate)

    def band(f, half=12.0):
        m = (freqs >= f - half) & (freqs <= f + half)
        return spec[m].sum() if m.any() else 0.0

    total = spec[1:].sum()
    sig = band(f0)
    harms = sum(band(f0 * k) for k in range(2, 9))
    noise = max(total - sig - harms, 0.0)

    def db(v):
        return 10 * np.log10(max(v, 1e-30))

    thd = 100.0 * np.sqrt(harms / sig) if sig > 0 else float("nan")
    snr = db(sig / noise) if noise > 0 else float("inf")
    rms = np.sqrt((x ** 2).mean())
    peak = np.abs(x).max()
    crest = peak / rms if rms > 0 else 0

    print("样本 %d @ %dHz （%.1f ms）" % (n, rate, 1000.0 * n / rate))
    print("峰值 %.0f / RMS %.4f / 波峰因数 %.2f （纯正弦=1.41）" % (peak * 32768, rms, crest))
    print("信号 %6.1f dB   谐波 %6.1f dB   噪声 %6.1f dB" % (db(sig), db(harms), db(noise)))
    print("THD+N = %.1f%%   SNR = %.1f dB" % (thd, snr))

    # 频谱前 8 个峰，直接看有没有非谐波的杂散
    idx = np.argsort(spec)[::-1]
    shown, peaks = 0, []
    for i in idx:
        f = freqs[i]
        if f < 50:
            continue
        if any(abs(f - p) < 40 for p in peaks):
            continue
        peaks.append(f)
        shown += 1
        mark = ""
        if abs(f - round(f / f0) * f0) < 40:
            k = round(f / f0)
            mark = "  <= %dx 谐波" % k if k > 1 else "  <= 基波"
        else:
            mark = "  <= 非谐波杂散"
        print("  %7.1f Hz  %6.1f dB%s" % (f, db(spec[i]), mark))
        if shown >= 8:
            break


def main():
    hz = float(sys.argv[1]) if len(sys.argv) > 1 else 1000.0
    ms = int(sys.argv[2]) if len(sys.argv) > 2 else 400
    amp = int(sys.argv[3]) if len(sys.argv) > 3 else 9000
    pcm, rate, claimed = capture(hz, ms, amp)
    if rate is None:
        print("没收到 mic n=（固件太旧，或 beepdump 失败）")
        return
    if len(pcm) != claimed:
        print("⚠ 解析到 %d 个样本，固件说 %d 个" % (len(pcm), claimed))
    print("=== 播放 ampx%d @%.0fHz ===" % (amp, hz))
    analyze(pcm, rate, hz)


if __name__ == "__main__":
    main()
