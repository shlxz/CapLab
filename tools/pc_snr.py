"""不靠耳朵的音频判据：局部谱线信噪比。

判据（为什么是它）
------------------
笔记本麦克风能收到设备的声音，但房间低频噪声很重。用「窄带能量 vs 相邻带中位数」
就与房间噪声的频谱染色无关：
  · 干净的纯音 → 窄带是高出邻带 20dB 以上的一根尖峰（局部 SNR 很大）
  · 失真/散开的音 → 窄带只比邻带略高，甚至更低（局部 SNR ≈ 0 或负）

用法
----
    python tools/pc_snr.py [hz] [amp...]
    python tools/pc_snr.py 1000 0 20000        # 静音基线 + 最大幅度

需要系统 Python（已装 sounddevice/numpy）：
    /c/Users/XLZ/AppData/Local/Programs/Python/Python312/python.exe tools/pc_snr.py
"""

import sys
import time

import numpy as np
import serial
import sounddevice as sd

FS = 48000
PORT = "COM6"


def measure(f0, amp, ms=2500):
    buf = sd.rec(int(4.5 * FS), samplerate=FS, channels=1, dtype="float32")
    time.sleep(0.75)
    s = serial.Serial(PORT, 115200, timeout=0.2)
    try:
        time.sleep(0.1)
        s.reset_input_buffer()
        s.write(("beep %.0f %d %d\n" % (f0, ms, amp)).encode())
        time.sleep(ms / 1000.0 + 0.5)
        s.read(2000)
    finally:
        s.close()
    sd.wait()

    x = buf[:, 0][int(1.30 * FS):int(1.30 * FS + ms * FS / 1000.0)]
    x = x - x.mean()
    w = np.hanning(len(x))
    spec = np.abs(np.fft.rfft(x * w)) ** 2
    f = np.fft.rfftfreq(len(x), 1.0 / FS)

    def band(a, b):
        m = (f >= a) & (f <= b)
        return spec[m].sum() if m.any() else 1e-30

    def db(v):
        return 10 * np.log10(max(v, 1e-30))

    sig = band(f0 - 12, f0 + 12)
    nb = []
    for k in (1, 2, 3):
        nb.append(band(f0 - 12 - 100 * k, f0 - 12 - 100 * (k - 1)))
        nb.append(band(f0 + 12 + 100 * (k - 1), f0 + 12 + 100 * k))
    ref = float(np.median(nb))
    rms = float(np.sqrt((x ** 2).mean()))

    # 谐波：2..5 次，各自与自己的邻带比
    hm = []
    for k in (2, 3, 4, 5):
        h = band(f0 * k - 12, f0 * k + 12)
        n = band(f0 * k - 112, f0 * k - 12)
        hm.append(db(h) - db(n))
    return dict(rms=rms, sig=db(sig), ref=db(ref), snr=db(sig) - db(ref), harms=hm)


def main():
    f0 = float(sys.argv[1]) if len(sys.argv) > 1 else 1000.0
    amps = [int(a) for a in sys.argv[2:]] or [0, 20000]
    print("f0=%.0fHz  （局部SNR 越大越干净；纯音应 >15dB）" % f0)
    for a in amps:
        r = measure(f0, a)
        print("  amp=%-6d RMS=%.5f  窄带=%6.1f dB  邻带=%6.1f dB  局部SNR=%+6.1f dB"
              "  | 谐波相对本底 2/3/4/5 次: %s"
              % (a, r["rms"], r["sig"], r["ref"], r["snr"],
                 " ".join("%+.0f" % v for v in r["harms"])))
        time.sleep(0.4)


if __name__ == "__main__":
    main()
