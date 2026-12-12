#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Mirage 无屏验收：把设备里那一帧（调色板 + 索引）从串口拉回来，还原成 PNG。

屏是 SPI 只写不读，读不到屏幕像素；但能回读「设备持有的那一帧」。
配合 mirage_accept 的 CRC 比对，等于间接证明了屏上画的就是云端那块。

  python tools/mirage_snap.py --port COM7 -o temp/dev_frame.png
  python tools/mirage_snap.py --port COM7 -o x.png --view 300 200   # 先移视口再抓
"""
from __future__ import annotations

import argparse
import base64
import re
import sys
import time
import zlib

import serial
from PIL import Image

VIEW_W, VIEW_H = 240, 96
PAL = 32


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="COM7")
    ap.add_argument("-o", "--out", default="temp/dev_frame.png")
    ap.add_argument("--view", nargs=2, type=int, default=None)
    ap.add_argument("--timeout", type=float, default=25.0)
    args = ap.parse_args()

    ser = serial.Serial(args.port, 115200, timeout=0.05)
    ser.reset_input_buffer()

    # 打开串口会拉 DTR → 设备可能复位。必须等它重新连上云端并出帧，
    # 否则 snap 到的是空缓冲（全 0 索引 = 一片调色板[0] 的颜色）。
    print("等设备出帧（打开串口可能触发复位）...")
    ready = False
    t_wait = time.time()
    while time.time() - t_wait < 30:
        ser.write(b"crc\r\n")
        time.sleep(0.4)
        txt = ser.read(8192).decode("utf-8", "replace")
        m = re.search(r"frames=(\d+)", txt)
        if m and int(m.group(1)) >= 1:
            print(f"  已出 {m.group(1)} 帧")
            ready = True
            break
    if not ready:
        print("  30 秒内没出帧 —— 先确认云端服务在跑、设备连上了")
        return 1
    ser.reset_input_buffer()

    if args.view:
        ser.write(f"view {args.view[0]} {args.view[1]} 2\r\n".encode())
        time.sleep(1.5)          # 等新视口的第一帧到达并上屏

    ser.write(b"snap\r\n")

    buf = bytearray()
    t0 = time.time()
    begin = None
    chunks: dict[int, str] = {}
    end_crc = None
    while time.time() - t0 < args.timeout:
        data = ser.read(8192)
        if not data:
            continue
        buf += data
        while True:
            i = buf.find(b"\n")
            if i < 0:
                break
            line = bytes(buf[:i]).decode("ascii", "replace").strip()
            del buf[:i + 1]
            if line.startswith("SNAPBEGIN"):
                p = line.split()
                begin = (int(p[1]), int(p[2]), int(p[3]))
            elif line.startswith("SNAPEND"):
                end_crc = line.split()[1] if len(line.split()) > 1 else None
            elif re.fullmatch(r"S\d{4}[A-Za-z0-9+/=]+", line):
                chunks[int(line[1:5])] = line[5:]
        if begin and end_crc and len(chunks) == (begin[0] + 191) // 192:
            break

    ser.close()

    if not begin:
        print("没收到 SNAPBEGIN（设备没连上/命令没到）。先跑 mirage_accept.py 确认链路。")
        return 1
    total, w, h = begin
    print(f"收到 {len(chunks)} 块 / {total}B  视口 {w}x{h}  crc={end_crc}")

    blob = "".join(chunks[k] for k in sorted(chunks))
    raw = base64.b64decode(blob)
    if len(raw) < total:
        print(f"数据不完整：{len(raw)}/{total}B")
        return 1
    raw = raw[:total]

    crc = zlib.crc32(raw) & 0xFFFFFFFF
    ok = end_crc is not None and f"{crc:08x}" == end_crc.lower()
    print(f"回传 CRC {crc:08x}  设备自报 {end_crc}  -> {'一致' if ok else '不一致'}")
    if not ok:
        return 1

    pal = raw[:PAL]
    idx = raw[PAL:]
    pal_rgb = []
    for i in range(16):
        v = pal[i * 2] | (pal[i * 2 + 1] << 8)       # RGB565 LE
        r = ((v >> 11) & 0x1F) * 255 // 31
        g = ((v >> 5) & 0x3F) * 255 // 63
        b = (v & 0x1F) * 255 // 31
        pal_rgb.append((r, g, b))

    img = Image.new("RGB", (w, h))
    px = img.load()
    for y in range(h):
        for c in range(w // 2):
            byte = idx[y * (w // 2) + c]
            px[c * 2, y] = pal_rgb[byte >> 4]
            px[c * 2 + 1, y] = pal_rgb[byte & 0x0F]

    img = img.resize((w * 2, h * 2), Image.Resampling.NEAREST)   # 放大 2 倍便于人眼
    img.save(args.out)
    print(f"已存 {args.out}（{w*2}x{h*2} 放大 2 倍）")
    print("调色板：" + " ".join(f"{r:02x}{g:02x}{b:02x}" for r, g, b in pal_rgb))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
