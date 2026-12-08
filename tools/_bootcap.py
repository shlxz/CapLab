#!/usr/bin/env python3
"""抓住一次真正的「关机 → 开机」：等串口消失，再等它回来，一出现就打开并持续排空。

为什么要排空：ESP32-C3 的 USB-Serial-JTAG 在 CDC 发送缓冲没人读的时候会卡住控制端点，
之后 Windows 再打开就报 error 31。所以必须在设备重新枚举的瞬间就咬住端口。

日志同时写文件，避免后台任务输出被截断。
用法：先跑本脚本 → 看到 waiting 后把设备关机 → 再按开机。
"""
import sys
import time

import serial
import serial.tools.list_ports as lp

OUT = sys.argv[1] if len(sys.argv) > 1 else "_bootcap.log"
WAIT = float(sys.argv[2]) if len(sys.argv) > 2 else 240.0


def port():
    for p in lp.comports():
        if "BTHENUM" not in (p.hwid or "").upper():
            return p.device
    return None


def log(fh, s):
    fh.write(s)
    fh.flush()
    sys.stdout.write(s)
    sys.stdout.flush()


def main():
    fh = open(OUT, "w", encoding="utf8")
    t0 = time.time()

    while time.time() - t0 < WAIT:
        if port() is None:
            log(fh, "[gone] 已检测到断电/拔线  t=%.1fs\n" % (time.time() - t0))
            break
        time.sleep(0.15)
    else:
        log(fh, "[timeout] 没检测到断开\n")
        return

    ser = None
    while time.time() - t0 < WAIT:
        d = port()
        if d:
            s = serial.Serial()
            s.port = d
            s.baudrate = 115200
            s.timeout = 0.1
            try:
                s._dtr_state = False
                s._rts_state = False
            except Exception:
                pass
            try:
                s.open()
            except Exception as e:
                log(fh, "[open retry] %s\n" % e)
                time.sleep(0.2)
                continue
            ser = s
            log(fh, "[open] %s  t=+%.2fs  === 上电开始 ===\n" % (d, time.time() - t0))
            break
        time.sleep(0.1)
    if ser is None:
        log(fh, "[timeout] 串口没回来\n")
        return

    start = time.time()
    last = start
    total = 0
    while time.time() - last < 20.0:
        try:
            b = ser.read(2048)
        except Exception as e:
            log(fh, "\n[read err] %s  t=%.1fs\n" % (e, time.time() - start))
            break
        if b:
            total += len(b)
            last = time.time()
            log(fh, b.decode("utf8", "replace"))
    log(fh, "\n[共 %d 字节；最后数据在 t=%.1fs；之后静默 20s]\n"
        % (total, last - start))
    fh.close()


main()
