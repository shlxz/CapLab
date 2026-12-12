#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Mirage 自测：用 Python 模拟端上，验证服务端的协议与像素帧能不能被正确收下。

真机之前先跑这个 —— 端上 bug 和云端 bug 混在一起排查成本翻倍（CloudTerm 的经验）。

覆盖：
  T1  服务端起得来
  T2  错 token 被拒（ERR bad token）
  T3  对 token 收到 OK <w> <h>
  T4  VIEW 之后收到首帧 DISP，解压长度 = 32 + 240*96/2
  T5  4bpp 索引长度正确
  T6  ACK 之后能继续收帧（流控没卡死）
  T7  收到 META（桌面尺寸/视口）
  T8  PING 回 PONG
  T9  同一画面重复推的帧数 < 总轮数（差分/去重生效）

用法：python tools/mirage_selftest.py
"""
from __future__ import annotations

import os
import socket
import subprocess
import sys
import time
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
PORT = 2325
TOKEN = "selftest"

VIEW_W, VIEW_H = 240, 96
PAL = 32
IDX = VIEW_W * VIEW_H // 2
RAW = PAL + IDX


def die(msg: str) -> None:
    print(f"  FAIL: {msg}")
    raise SystemExit(1)


class Dev:
    """模拟 Cardputer 的协议行为。"""

    def __init__(self, port=PORT, token=TOKEN):
        self.s = socket.create_connection(("127.0.0.1", port), timeout=4)
        self.f = self.s.makefile("rb")

    def send_hello(self, token):
        self.s.sendall(f"HELLO {token}\n".encode())
        return self.f.readline().decode().strip()

    def view(self, x=0, y=0, z=2):
        self.s.sendall(f"VIEW {x} {y} {z} {VIEW_W} {VIEW_H}\n".encode())

    def ack(self, seq):
        self.s.sendall(f"ACK {seq}\n".encode())

    def read_packet(self, timeout=4.0):
        """读一个 DISP（含二进制载荷）或一行控制报文。"""
        self.s.settimeout(timeout)
        line = b""
        while not line.endswith(b"\n"):
            b = self.s.recv(1)
            if not b:
                die("连接被关闭")
            line += b
        head = line.decode().strip()
        if not head.startswith("DISP "):
            return ("line", head, b"")
        p = head.split()
        _tag, seq, x, y, w, h, fmt, enc, n = p[0], *map(int, p[1:9])
        data = b""
        while len(data) < n:
            chunk = self.s.recv(n - len(data))
            if not chunk:
                die("载荷被截断")
            data += chunk
        return ("disp", (seq, x, y, w, h, fmt, enc), data)

    def read_disp(self, timeout=4.0):
        """读到 DISP 为止，途中收到的 META/PONG 之类控制行直接跳过。"""
        t0 = time.time()
        while time.time() - t0 < timeout:
            left = max(0.2, timeout - (time.time() - t0))
            kind, meta, data = self.read_packet(timeout=left)
            if kind == "disp":
                return meta, data
        return None, None

    def close(self):
        try:
            self.s.close()
        except OSError:
            pass


def main() -> int:
    env = dict(os.environ)
    proc = subprocess.Popen(
        [sys.executable, os.path.join(HERE, "mirage_server.py"),
         "--token", TOKEN, "--port", str(PORT), "--interval", "0.05"],
        cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
        encoding="utf-8", errors="replace", env=env)

    results = []
    ok = lambda n, d="": results.append((True, n, d))
    bad = lambda n, d="": results.append((False, n, d))

    def check(cond, name, detail=""):
        (ok if cond else bad)(name, detail)
        print(f"  {'PASS' if cond else 'FAIL'}  {name}  {detail}")

    try:
        # T1 起服务
        t0 = time.time()
        up = False
        while time.time() - t0 < 8:
            if proc.poll() is not None:
                break
            try:
                s = socket.create_connection(("127.0.0.1", PORT), timeout=1)
                s.close()
                up = True
                break
            except OSError:
                time.sleep(0.2)
        check(up, "T1 服务启动")
        if not up:
            print(proc.stdout.read() if proc.stdout else "")
            return 1

        # T2 错 token
        d = Dev()
        r = d.send_hello("wrong")
        check(r.startswith("ERR"), "T2 错 token 被拒", r)
        d.close()

        # T3 对 token
        d = Dev()
        r = d.send_hello(TOKEN)
        check(r.startswith("OK"), "T3 正确 token", r)

        # T4/T5 首帧
        d.view(0, 0, 2)
        meta, data = d.read_disp()
        if meta is None:
            check(False, "T4 收到 DISP", "超时没等到像素帧")
            return 1
        seq, x, y, w, h, fmt, enc = meta
        check(w == VIEW_W and h == VIEW_H, "T4 视口尺寸", f"{w}x{h}")
        try:
            raw = zlib.decompress(data, -11)
            dlen_ok = len(raw) == RAW
        except zlib.error as e:
            raw, dlen_ok = b"", False
            print(f"    解压错误 {e}")
        check(dlen_ok, "T5 解压长度", f"{len(raw)}B / 期望 {RAW}B（19.5KB/s 预算内）")
        if dlen_ok:
            idx = raw[PAL:]
            check(len(idx) == IDX, "T5b 索引长度", f"{len(idx)}B / 期望 {IDX}B")
            crc = zlib.crc32(idx) & 0xFFFFFFFF
            print(f"    首帧 seq={seq} 压缩 {len(data)}B → raw {RAW}B "
                  f"({RAW/max(len(data),1):.1f}x)  idx_crc={crc:08x}")
        d.ack(seq)

        # T6 ACK 后继续收帧（先改变画面：直接发新 VIEW 逼重推）
        d.view(8, 8, 2)
        meta2, data2 = d.read_disp()
        cont = meta2 is not None and meta2[0] != seq
        check(cont, "T6 ACK 后继续推帧", f"seq={meta2[0] if meta2 else '超时'}")
        if cont:
            d.ack(meta2[0])

        # T7 META
        got_meta = None
        t_meta = time.time()
        d.s.settimeout(3.0)
        d.s.sendall(b"PING\n")
        while time.time() - t_meta < 3.5 and got_meta is None:
            kind3, meta3, _ = d.read_packet(timeout=2.0)
            if kind3 == "line" and meta3.startswith("META"):
                got_meta = meta3
            elif kind3 == "line" and meta3 == "PONG":
                check(True, "T8 PING 回 PONG", meta3)
        check(got_meta is not None, "T7 收到 META", got_meta or "超时")

        d.close()

        # T9 去重：画面不动时应该大量 skip
        d2 = Dev()
        d2.send_hello(TOKEN)
        d2.view(0, 0, 2)
        seen = 0
        t9 = time.time()
        while time.time() - t9 < 1.2:
            try:
                meta4, _ = d2.read_disp(timeout=max(0.2, 1.2 - (time.time() - t9)))
            except (socket.timeout, SystemExit):
                break
            if meta4 is not None:
                seen += 1
                d2.ack(meta4[0])
        check(seen <= 2, "T9 静态画面去重", f"1.2s 内只推了 {seen} 帧")
        d2.close()

        # T10 调色板/LUT 边界（回归 build_lut 的 int16 溢出）
        # 白底文档是"最坏调色板"：通道同时有 0 和 255，差值 >127 时 int16 平方会回绕，
        # 最近色全判错、画面反相。以前没有这一项，所以这个 bug 一直没被抓到。
        try:
            import numpy as np
            from PIL import Image
            from mirage_server import build_lut, quantize, pal_from_image, FALLBACK_PAL
            img = Image.new("RGB", (240, 96), (255, 255, 255))
            for yy in range(8, 80, 14):                       # 几行黑字块
                for xx in range(10, 220, 10):
                    img.paste((0, 0, 0), (xx, yy, xx + 6, yy + 8))
            rgb = np.asarray(img, dtype=np.uint8)
            pal = pal_from_image(rgb)
            lut = build_lut(pal)
            idx = quantize(rgb, lut)
            white = rgb[0, 0].tolist()          # (y=0,x=0) 必是白底
            i_white = int(idx[0, 0])
            py, px = 10, 60                     # 落在 y=8..16 / x=60..66 的黑块里
            black = rgb[py, px].tolist()
            i_black = int(idx[py, px])
            c_white = pal[i_white].tolist()
            c_black = pal[i_black].tolist()
            # 白底必须落到最亮的色、黑字必须落到最暗的色（按亮度判断，不依赖色板顺序）
            lum = lambda c: 0.299 * c[0] + 0.587 * c[1] + 0.114 * c[2]
            pal_lum = [lum(c) for c in pal.tolist()]
            white_is_bright = abs(lum(c_white) - max(pal_lum)) < 1e-6
            black_is_dark = abs(lum(c_black) - min(pal_lum)) < 1e-6
            check(white_is_bright and black_is_dark, "T10 白底/黑字量化正确",
                  f"白{white}->{c_white} 黑{black}->{c_black} "
                  f"色阶数={len(set(map(tuple, pal.tolist())))}")
        except Exception as e:
            check(False, "T10 白底/黑字量化正确", f"{type(e).__name__}: {e}")

    finally:
        try:
            proc.terminate()
            proc.wait(timeout=3)
        except Exception:
            proc.kill()
        out = proc.stdout.read() if proc.stdout else ""
        if out:
            print("\n── 服务端日志 ──")
            print("\n".join(out.strip().splitlines()[-14:]))

    n_pass = sum(1 for r in results if r[0])
    print(f"\n{'-'*46}\n  {n_pass}/{len(results)} PASS")
    return 0 if n_pass == len(results) else 1


if __name__ == "__main__":
    raise SystemExit(main())
