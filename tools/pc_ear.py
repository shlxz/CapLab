"""用电脑麦克风"听" Passport —— 把耳听换成可重复的频谱数字。

为什么需要它
------------
Passport 自己的 ES8311 ADC 在这块板上读出来是固定图案（关掉 ADC 后数据一字不变），
不能用来自测。而"听起来破"这个判断无法定位到底是 codec、功放还是喇叭。
这台电脑的麦克风就在设备旁边，于是：一边让设备发声、一边用 PC 录音，
再做 FFT —— THD、谐波分布、有没有非谐波杂散，全都有数。

用法
----
    python tools/pc_ear.py <hz> <ms> <amp> [--port COM6]
    python tools/pc_ear.py 1000 1500 0        # 基线：放静音，量环境噪声
    python tools/pc_ear.py 1000 1500 8000     # 放 1000Hz

注意：笔记本麦克风通常带 AGC / 降噪，绝对值不可信，但同一台机器上的
相对比较（不同固件、不同振幅）是可靠的。
"""

import sys
import time

import numpy as np
import serial
import sounddevice as sd

FS = 48000


def record(port, hz, ms, amp, lead=0.25, tail=0.35):
    dur = lead + ms / 1000.0 + tail
    buf = sd.rec(int(dur * FS), samplerate=FS, channels=1, dtype="float32")
    time.sleep(lead)                      # 先让录音稳定下来
    t0 = time.time()
    s = serial.Serial(port, 115200, timeout=0.2)
    try:
        time.sleep(0.15)
        s.reset_input_buffer()
        s.write(("beep %.0f %d %d\n" % (hz, ms, amp)).encode())
        time.sleep(ms / 1000.0 + 0.5)
        s.read(2000)
    finally:
        s.close()
    sd.wait()
    return buf[:, 0], t0


def analyze(x, f0, label):
    x = x - x.mean()
    # 找能量最大的 0.2 秒窗口（避开静音段，也避开麦克风 AGC 的爬升）
    win = int(0.2 * FS)
    if len(x) < win:
        print("录音太短")
        return
    energy = np.array([np.sum(x[i:i + win] ** 2) for i in range(0, len(x) - win, win // 2)])
    i0 = int(np.argmax(energy)) * (win // 2)
    seg = x[i0:i0 + win]
    rms = np.sqrt((seg ** 2).mean())
    peak = np.abs(seg).max()

    w = np.hanning(len(seg))
    spec = np.abs(np.fft.rfft(seg * w)) ** 2
    freqs = np.fft.rfftfreq(len(seg), 1.0 / FS)

    def band(f, half=15.0):
        m = (freqs >= f - half) & (freqs <= f + half)
        return spec[m].sum() if m.any() else 0.0

    def db(v):
        return 10 * np.log10(max(v, 1e-30))

    # 只在 20Hz~12kHz 内统计，避开直流与超声
    valid = (freqs >= 20) & (freqs <= min(12000, FS / 2 - 100))
    total = spec[valid].sum()
    sig = band(f0) if f0 > 0 else 0.0
    harms = sum(band(f0 * k) for k in range(2, 11)) if f0 > 0 else 0.0
    noise = max(total - sig - harms, 0.0)

    print("── %s ──" % label)
    print("RMS %.5f  峰值 %.5f  波峰因数 %.2f（纯正弦 1.41）" % (rms, peak, peak / rms if rms else 0))
    print("总能量 %.1f dB  基波 %.1f dB  谐波 %.1f dB  其余 %.1f dB" % (db(total), db(sig), db(harms), db(noise)))
    if sig > 0:
        print("THD = %.1f%%   谐波/基波 = %.1f dB   其余/基波 = %.1f dB"
              % (100 * np.sqrt(harms / sig), db(harms) - db(sig), db(noise) - db(sig)))
    # 前 10 个峰，标注是谐波还是杂散
    idx = np.argsort(spec)[::-1]
    peaks, shown = [], 0
    for i in idx:
        f = freqs[i]
        if f < 40 or not (20 <= f <= 12000):
            continue
        if any(abs(f - p) < 45 for p in peaks):
            continue
        peaks.append(f)
        shown += 1
        if f0 > 0 and abs(f - round(f / f0) * f0) < 45:
            k = round(f / f0)
            m = "基波" if k == 1 else "%d 次谐波" % k
        else:
            m = "非谐波杂散"
        print("  %7.1f Hz  %6.1f dB  %s" % (f, db(spec[i]), m))
        if shown >= 10:
            break
    print()


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    port = "COM6"
    for a in sys.argv[1:]:
        if a.startswith("--port="):
            port = a.split("=", 1)[1]
    hz = float(args[0]) if len(args) > 0 else 1000.0
    ms = int(args[1]) if len(args) > 1 else 1500
    amp = int(args[2]) if len(args) > 2 else 8000
    x, t0 = record(port, hz, ms, amp)
    analyze(x, hz if amp else 0.0, "%.0fHz %dms amp=%d" % (hz, ms, amp))


if __name__ == "__main__":
    main()
