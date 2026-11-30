#!/usr/bin/env python3
"""读取 Cardputer ADV 串口输出（USB-CDC），用于 I2C 扫描/自检结果采集。

用法：
    python tools/read_serial.py              # COM7, 20 秒
    python tools/read_serial.py COM7 30
"""

import sys
import time

import serial


def main() -> int:
    port = sys.argv[1] if len(sys.argv) > 1 else "COM7"
    seconds = float(sys.argv[2]) if len(sys.argv) > 2 else 20.0

    ser = serial.Serial(port, 115200, timeout=0.2)
    # USB-CDC 打开时 DTR 抖动可能触发复位，稍等设备重新枚举并输出 banner
    time.sleep(0.5)
    ser.reset_input_buffer()

    deadline = time.time() + seconds
    buf = b""
    while time.time() < deadline:
        chunk = ser.read(256)
        if not chunk:
            continue
        buf += chunk
        while b"\n" in buf:
            line, buf = buf.split(b"\n", 1)
            text = line.decode("utf-8", "replace").rstrip("\r")
            print(text, flush=True)
    ser.close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
