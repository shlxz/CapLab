#!/usr/bin/env python3
"""让 App 自己 reboot，然后在同一条串口上持续排空启动日志。

用法：python tools/_bootcap2.py COM6 20
  COM6 = 端口，20 = 抓多少秒
日志同时落 _bootcap2.log（后台任务输出会被截断，文件不会）。
"""
import sys
import time

import serial

port = sys.argv[1] if len(sys.argv) > 1 else "COM6"
secs = float(sys.argv[2]) if len(sys.argv) > 2 else 20.0
out = sys.argv[3] if len(sys.argv) > 3 else "_bootcap2.log"

ser = serial.Serial(port, 115200, timeout=0.2)
fh = open(out, "w", encoding="utf-8")


def emit(s):
    fh.write(s)
    fh.flush()
    sys.stdout.write(s)
    sys.stdout.flush()


try:
    ser.reset_input_buffer()
    time.sleep(0.2)
    ser.write(b"reboot\n")
    ser.flush()
    t0 = time.time()
    while time.time() - t0 < secs:
        data = ser.read(4096)
        if data:
            emit(data.decode("utf-8", "replace"))
finally:
    try:
        ser.close()
    except Exception:
        pass
    fh.close()
    print("\n--- end of capture ---")
