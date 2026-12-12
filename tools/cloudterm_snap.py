"""抓 CloudTerm 真机屏幕截图，还原成 PNG。

用法: python tools/cloudterm_snap.py [--port COM7] [--out temp/ct-screen.png]
      [--cmd 'echo CT_MARK_42'] [--host 192.168.137.1] [--token testtoken]
"""
import argparse
import base64
import os
import struct
import sys
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import serial  # noqa: E402
from cloudterm_server import Server  # noqa: E402

B64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"

ap = argparse.ArgumentParser()
ap.add_argument("--port", default="COM7")
ap.add_argument("--out", default=os.path.join(HERE, "..", "temp", "ct-screen.png"))
ap.add_argument("--cmd", default="echo CT_MARK_42")
ap.add_argument("--host", default="192.168.137.1")
ap.add_argument("--port-tcp", type=int, default=2323)
ap.add_argument("--token", default="testtoken")
args = ap.parse_args()

# 起中继
srv_args = argparse.Namespace(
    host="0.0.0.0", port=args.port_tcp, token=args.token, cols=40, rows=6,
    shell="cmd.exe" if os.name == "nt" else "/bin/bash", no_pty=True,
    fake_url="", fake_key="", fake_model="deepseek-chat",
)
srv = Server(srv_args)
threading.Thread(target=srv.run, daemon=True).start()
time.sleep(0.4)

s = serial.Serial(args.port, 115200, timeout=0.2)
s.reset_input_buffer()
s.write(b"\n")
time.sleep(0.3)


def drain(sec=1.0):
    out = b""
    t = time.time() + sec
    while time.time() < t:
        out += s.read(512)
    return out.decode("utf-8", "replace")


def cmd(line, marker=None, timeout=4):
    s.write((line + "\n").encode())
    out = b""
    t = time.time() + timeout
    while time.time() < t:
        d = s.read(512)
        if d:
            out += d
        if marker and marker.encode() in out:
            break
    return out.decode("utf-8", "replace")


drain(0.5)
# 强制重连，然后轮询 stat 等 connected=1（不 sleep 猜）
cmd("conn", "OK conn")
linked = False
for _ in range(30):
    r = cmd("stat", "CT screen=", 3)
    if "connected=1" in r:
        linked = True
        break
    if "connected=0" in r:
        cmd("conn", "OK conn", 2)
    time.sleep(1)
print("LINKED", linked)

if args.cmd and linked:
    cmd("key " + args.cmd, "KEY send=")
    # 等服务端真的回了帧（frames 增长）
    for _ in range(15):
        r = cmd("stat", "CT screen=", 2)
        fl = [ln for ln in r.splitlines() if "frames=" in ln]
        if fl and "frames=0" not in fl[0]:
            print("FRAMES", fl[0].strip())
            break
        time.sleep(0.5)
    time.sleep(0.5)

# 抓 snap
s.write(b"snap\n")
header = b""
t = time.time() + 5
while time.time() < t and b"SNAP" not in header:
    header += s.read(256)
head = header.decode("utf-8", "replace")
si = head.index("SNAP")
head = head[si:]
print("HEAD:", head[:100].strip())
parts = head.split()
W, H = int(parts[1]), int(parts[2])
chunks = int(parts[parts.index("CHUNKS") + 1])

# 收集 chunk: C<idx> <crc>:<base64>
lines = head[head.index("SNAP"):]
t = time.time() + 15
while len([l for l in lines.splitlines() if l.startswith("C")]) < chunks and time.time() < t:
    lines += s.read(2048).decode("utf-8", "replace")

encoded = {}
for ln in lines.splitlines():
    if ln.startswith("C") and ":" in ln:
        idx = int(ln[1:ln.index(" ")])
        encoded[idx] = ln.split(":", 1)[1].strip()
print("CHUNKS got %d/%d" % (len(encoded), chunks))

rle = bytearray()
for i in range(chunks):
    raw = base64.b64decode(encoded.get(i, "") + "===")
    rle += raw[:240]  # 每 chunk 最多 240 字节 RLE

# 解码 RLE -> RGB565 -> RGB888
pixels = []
i = 0
while i + 2 < len(rle) and len(pixels) < W * H:
    run = rle[i]
    lo, hi = rle[i + 1], rle[i + 2]
    c = lo | (hi << 8)
    r = ((c >> 11) & 0x1F) * 255 // 31
    g = ((c >> 5) & 0x3F) * 255 // 63
    b = (c & 0x1F) * 255 // 31
    pixels.extend([(r, g, b)] * run)
    i += 3
print("PIXELS %d/%d" % (len(pixels), W * H))

# 写 PNG（纯标准库 zlib+struct）
import zlib

def png_chunk(tag, data):
    return (struct.pack(">I", len(data)) + tag + data +
            struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF))

raw_rows = bytearray()
for y in range(H):
    raw_rows.append(0)  # filter None
    for x in range(W):
        idx = y * W + x
        if idx < len(pixels):
            raw_rows.extend(pixels[idx])
        else:
            raw_rows.extend([0, 0, 0])

png = b"\x89PNG\r\n\x1a\n"
png += png_chunk(b"IHDR", struct.pack(">IIBBBBB", W, H, 8, 2, 0, 0, 0))
png += png_chunk(b"IDAT", zlib.compress(bytes(raw_rows), 6))
png += png_chunk(b"IEND", b"")

out = os.path.abspath(args.out)
with open(out, "wb") as f:
    f.write(png)
print("WROTE", out)

srv.shutdown()
s.close()
