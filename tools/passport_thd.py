"""Passport 音频失真测量：把「听起来破」变成一个数字。

为什么需要这个工具
------------------
耳朵已经到极限了：换采样率、换格式、换增益，「破」一直存在，判断全靠主观。
设备本身有个 ES8311 的 ADC，可以一边放音一边把扬声器的声音录回来。
这个脚本负责把那 4096 个样本变成 THD / SNR，并且**带基线扣除**：

    同一台设备、同一条采集链，先放一段纯静音录一次基线，
    再放测试音录一次。两边都在 2f/3f/4f 这些位置上的能量**相减**，
    剩下的才是"播放引起谐波"。采集链自身的杂散（固定图案、工频、
    麦克风直流）在相减时自动消掉。

这一步是被上一次误判逼出来的：当时我直接比较「峰值」，
看到 25800 / 25801 / 25792 / 25790 差不多，就断定 RX 是坏的、
拿回的是陈旧缓冲。其实那些峰值里含着一个 +25000 左右的直流偏置，
有直流顶满量程时峰值当然每次都一样。**必须先减均值，只看交流。**

用法
----
    python tools/passport_thd.py [hz] [ms] [amp]
例：
    python tools/passport_thd.py 1000 400 12000

需要 numpy + pyserial，用系统 Python 3.12 跑：
    ~/AppData/Local/Programs/Python/Python312/python.exe tools/passport_thd.py
"""

import sys
import time

import numpy as np
import serial

PORT = "COM6"


def capture(hz, ms, amp, port=PORT, timeout=15.0):
    """发一条 beepdump，把返回的十六进制样本解析成 int16 数组。"""
    s = serial.Serial(port, 115200, timeout=0.2)
    try:
        time.sleep(0.35)
        s.reset_input_buffer()
        s.write(("beepdump %.0f %d %d\n" % (hz, ms, amp)).encode())
        buf = b""
        t0 = time.time()
        while time.time() - t0 < timeout:
            buf += s.read(4096)
            if b"mic end" in buf or b"beepdump FAIL" in buf:
                break
    finally:
        s.close()

    text = buf.decode("utf-8", "replace").replace("\r", "\n")
    rate, claimed = None, 0
    vals, started = [], False
    for line in text.split("\n"):
        line = line.strip()
        if line.startswith("mic n="):
            parts = dict(p.split("=", 1) for p in line.split()[1:] if "=" in p)
            rate = int(parts.get("rate", 0)) or None
            claimed = int(parts.get("n", 0))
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
    return pcm, rate, claimed


class Spec:
    """一次采集的频谱统计。全部以「减掉直流后的交流功率」为单位。"""

    def __init__(self, pcm, rate, f0):
        self.n = len(pcm)
        self.rate = rate
        self.dc = float(pcm.mean())
        x = (pcm - self.dc) / 32768.0
        self.ac_peak = float(np.abs(x).max()) if self.n else 0.0
        self.ac_rms = float(np.sqrt((x ** 2).mean())) if self.n else 0.0
        w = np.hanning(self.n)
        self.spec = np.abs(np.fft.rfft(x * w)) ** 2
        self.freqs = np.fft.rfftfreq(self.n, 1.0 / rate)
        self.f0 = f0

    def band(self, f, half=12.0):
        m = (self.freqs >= f - half) & (self.freqs <= f + half)
        return float(self.spec[m].sum()) if m.any() else 0.0

    def total(self):
        return float(self.spec[1:].sum())

    def sig(self):
        return self.band(self.f0)

    def harm(self, kmax=8):
        return [self.band(self.f0 * k) for k in range(2, kmax + 1)]

    @staticmethod
    def db(v):
        return 10 * np.log10(max(v, 1e-30))


def report(tag, sp, base=None):
    """打印一次采集的结果。给了 base 就做基线扣除，这才是真实失真。"""
    sig = sp.sig()
    harms = sp.harm()
    tot = sp.total()
    noise = max(tot - sig - sum(harms), 0.0)

    print("\n── %s ──" % tag)
    if sp.n < 512:
        print("  样本只有 %d 个，采集失败" % sp.n)
        return None
    print("  样本 %d @ %dHz (%.0fms)   直流偏置 %+.0f   交流峰值 %.0f  交流RMS %.0f"
          % (sp.n, sp.rate, 1000.0 * sp.n / sp.rate, sp.dc, sp.ac_peak * 32768, sp.ac_rms * 32768))
    print("  基波 %6.1f dB   谐波合计 %6.1f dB   其余(噪声) %6.1f dB"
          % (sp.db(sig), sp.db(sum(harms)), sp.db(noise)))

    if base is not None:
        # 基线扣除：同一频率位置上，放音比静音多出来的能量才算数
        bsig = base.sig()
        bh = base.harm()
        dsig = max(sig - bsig, 0.0)
        dh = [max(h - b, 0.0) for h, b in zip(harms, bh)]
        if dsig <= 0:
            print("  ⚠ 放音没有带来任何基波能量 —— 设备没出声，或麦克风没收到")
            return None
        thd = 100.0 * np.sqrt(sum(dh) / dsig)
        per = ", ".join("%.1f%%" % (100.0 * np.sqrt(h / dsig)) for h in dh[:5])
        print("  ★ 扣基线后 THD = %.2f%%   （各次谐波 %s）" % (thd, per))
        snr = sp.db(dsig) - sp.db(max(noise - max(base.total() - bsig - sum(bh), 0.0), 1e-30))
        print("  ★ 扣基线后 SNR ≈ %.1f dB" % snr)
        print("  基波提升 %+.1f dB（%+.1f → %+.1f）"
              % (sp.db(sig) - Spec.db(bsig), Spec.db(bsig), sp.db(sig)))
        return thd

    thd = 100.0 * np.sqrt(sum(harms) / sig) if sig > 0 else float("nan")
    print("  THD = %.1f%%   SNR = %.1f dB" % (thd, sp.db(sig) - sp.db(noise)))
    return thd


def peaks(sp, k=6):
    idx = np.argsort(sp.spec)[::-1]
    shown, seen = 0, []
    for i in idx:
        f = sp.freqs[i]
        if f < 50 or any(abs(f - p) < 40 for p in seen):
            continue
        seen.append(f)
        shown += 1
        r = f / sp.f0
        mark = "← 基波" if abs(r - 1) < 0.06 else (
            "← %dx 谐波" % round(r) if abs(r - round(r)) < 0.06 else "← 非谐波杂散")
        print("    %7.1f Hz  %6.1f dB  %s" % (f, Spec.db(sp.spec[i]), mark))
        if shown >= k:
            break


def main():
    hz = float(sys.argv[1]) if len(sys.argv) > 1 else 1000.0
    ms = int(sys.argv[2]) if len(sys.argv) > 2 else 400
    amp = int(sys.argv[3]) if len(sys.argv) > 3 else 12000

    print("=== Passport 音频失真测量：%.0fHz %dms ===" % (hz, ms))

    pcm0, rate0, _ = capture(hz, ms, 0)
    if rate0 is None or len(pcm0) < 512:
        print("采集失败：没收到 mic n=（固件太旧，或 beepdump 返回 FAIL）")
        return 1
    base = Spec(pcm0, rate0, hz)
    report("基线：放数字静音", base)

    results = []
    for a in (amp, amp // 4):
        pcma, ratea, _ = capture(hz, ms, a)
        if ratea is None or len(pcma) < 512:
            print("\namp=%d 采集失败" % a)
            continue
        sp = Spec(pcma, ratea, hz)
        thd = report("播放 amp=%d" % a, sp, base)
        peaks(sp)
        results.append((a, thd))

    print("\n=== 结论 ===")
    if not results:
        print("没有有效数据")
        return 1
    for a, thd in results:
        if thd is None:
            print("amp=%-6d 无有效基波（设备没出声）" % a)
        elif thd < 3:
            print("amp=%-6d THD %.2f%%  → 数字域干净，失真在喇叭/功放（模拟端）" % (a, thd))
        elif thd < 10:
            print("amp=%-6d THD %.2f%%  → 轻微失真，多半是喇叭本身" % (a, thd))
        else:
            print("amp=%-6d THD %.2f%%  → 数字域确实有问题，继续查时钟/格式" % (a, thd))
    return 0


if __name__ == "__main__":
    sys.exit(main())
