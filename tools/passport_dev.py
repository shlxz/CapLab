#!/usr/bin/env python3
"""AI Passport（ESP32-C3）串口调试工具。

Passport 只有三颗键、没有键盘，所以调试几乎全靠串口命令。用法：

  python tools/passport_dev.py cmd stat
  python tools/passport_dev.py cmd "areg 32 c8"
  python tools/passport_dev.py seq ver stat disp batt
  python tools/passport_dev.py cal            # 校准向导：按键电压 + ES8311 + 录音 + 播放
  python tools/passport_dev.py mic 2000       # 录 2 秒看 peak

串口自动找（跳过蓝牙虚拟口），也可 --port COM5。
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
        sys.exit("没有 USB 串口。数据线？插的口对不对？")
    sys.exit("多个串口，用 --port 指定：" + " ".join(ports))


def open_port(port, settle=0.25):
    ser = serial.Serial()
    ser.port = port
    ser.baudrate = BAUD
    ser.timeout = 1
    # 必须在 open() 之前压住 DTR/RTS：ES32 的自动复位电路会在窗口一打开时
    # 重启芯片，现场全丢（S3 上是老坑，C3 的 USB-JTAG 也可能被拉）。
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
    time.sleep(settle)
    return ser


def settle_read(ser, quiet=0.15, limit=1.5):
    """读到"安静"为止。USB-CDC 的输出是分片到达的，一次 read_all 常常只拿到
    前半截（stat 300B 只读回 244B，末尾几行没来，且正好停在换行处）。"""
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


def send(ser, cmd, wait=0.5, tries=2, safe=True):
    """safe=True 时整条没回就重发一次（只读命令才安全）。"""
    out = ""
    for _ in range(tries if safe else 1):
        ser.reset_input_buffer()
        ser.write((cmd + "\n").encode())
        time.sleep(wait)
        out = settle_read(ser)
        if out.strip():
            break
    return out


def cmd_cal(ser):
    print("=" * 62)
    print("1) 身份")
    print(send(ser, "ver").strip())
    print(send(ser, "disp").strip())
    print(send(ser, "cfg").strip())
    print()
    print("=" * 62)
    print("2) 按键电压 —— 请依次按住：上 / 下 / 确定，每个按住 2 秒")
    print("   期望：上 0~150mV，下 150~447，确定 447~1900，松开 ≈3300")
    for i in range(6):
        time.sleep(2.0)
        st = send(ser, "stat", 0.6)
        mv = [l for l in st.splitlines() if "mv=" in l]
        print(f"   [{i+1}/6] {mv[-1] if mv else '(没有 mv 字段)'}")
    print()
    print("=" * 62)
    print("3) ES8311")
    print("   " + send(ser, "ard 00", 0.5).strip(), " ← 应≈0x80；-1 = I2C 不通")
    print("   " + send(ser, "ard 32", 0.5).strip(), " ← DAC 音量")
    print("   " + send(ser, "ard 14", 0.5).strip(), " ← 0x1A=模拟MIC / 0x5A=数字MIC")
    print()
    print("=" * 62)
    print("4) 麦克风：请对着板子说话 2 秒")
    print("   " + send(ser, "amic 2000", 0.5).strip(), " ← peak 应为几百~几千")
    print()
    print("=" * 62)
    print("5) 喇叭：应听到 1 秒 440Hz")
    print("   " + send(ser, "vfake", 1.6).strip())
    print()
    print("=" * 62)
    print("6) 电量")
    print("   " + send(ser, "batt", 0.5).strip())
    print("   " + "\n   ".join(l for l in send(ser, "stat", 0.8).splitlines()
                               if l.startswith("batt") or l.startswith("batt")))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("op", nargs="?", default="")
    ap.add_argument("args", nargs="*")
    ap.add_argument("--port", default=os.environ.get("PASSPORT_PORT", ""))
    ap.add_argument("--wait", type=float, default=0.5)
    a = ap.parse_args()

    if not a.op:
        print(__doc__)
        return

    port = pick_port(a.port)
    ser = open_port(port)
    try:
        # 刚开机时先吸掉启动日志，否则第一条命令的响应里混着横幅
        ser.reset_input_buffer()
        time.sleep(0.2)

        if a.op == "cmd":
            print(send(ser, " ".join(a.args), a.wait).rstrip())
        elif a.op == "seq":
            for c in a.args:
                print(f"$ {c}")
                print(send(ser, c, a.wait).rstrip())
                print()
        elif a.op == "cal":
            cmd_cal(ser)
        elif a.op == "mic":
            ms = a.args[0] if a.args else "1000"
            print(send(ser, f"amic {ms}", float(ms) / 1000.0 + 0.8).strip())
        elif a.op == "key":
            print(send(ser, "key " + " ".join(a.args), 0.5).strip())
        elif a.op == "boot":
            time.sleep(1.5)
            print(ser.read_all().decode("utf-8", "replace"))
            print(send(ser, "stat", 0.8))
        else:
            print(send(ser, a.op + (" " + " ".join(a.args) if a.args else ""), a.wait).rstrip())
    finally:
        ser.close()


if __name__ == "__main__":
    main()
