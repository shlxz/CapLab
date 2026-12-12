#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""CloudTerm 自测：Screen ANSI 渲染 + 真 TCP 闭环（起服务、发 HELLO/KEY、收 FRAME）。"""
import argparse
import os
import socket
import sys
import threading
import time
import unicodedata

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)

from cloudterm_server import Screen, Server  # noqa: E402

fails = []


def check(name, cond, detail=""):
    status = "PASS" if cond else "FAIL"
    print("[%s] %s%s" % (status, name, (" — " + detail) if detail else ""))
    if not cond:
        fails.append(name)


# ── 1. Screen 单测 ────────────────────────────────────────
s = Screen(40, 6)
s.feed("hello")
check("S1 光标行", s.render() == "hello")
s.feed("\r\nworld")
check("S2 CRLF", s.render() == "hello\nworld")
s.feed("\x1b[2Jabc")
check("S3 清屏 ESC[2J", s.render() == "abc")
s.feed("\x1b[3;1HX")
check("S4 定位 ESC[H", s.render().split("\n")[2] == "X")
s.feed("\x1b[1;5HY")
check("S5 定位改列", s.render().split("\n")[0] == "abcY", repr(s.render().split("\n")[0]))
s.feed("\x1b[1;2H\x1b[K")
check("S6 清行尾 ESC[K", s.render().split("\n")[0] == "a", repr(s.render().split("\n")[0]))
s2 = Screen(8, 2)
s2.feed("123456789")
check("S7 自动换行", s2.render() == "12345678\n9")
s3 = Screen(10, 2)
s3.feed("中文abc")
check("S8 全角宽度", s3.cx == 7, "cx=%d" % s3.cx)
s4 = Screen(40, 6)
s4.feed("line0\r\nline1\r\nline2\r\nline3\r\nline4\r\nline5\r\nOVER")
check("S9 滚屏", "line1" in s4.render() and "OVER" in s4.render())
s5 = Screen(40, 6)
s5.feed("\x1b[2")
s5.feed("Jok")
check("S10 跨 chunk 转义", s5.render() == "ok")


# ── 2. 真 TCP 闭环 ────────────────────────────────────────
port = 24837
args = argparse.Namespace(
    host="127.0.0.1", port=port, token="testtoken", cols=40, rows=6,
    shell="cmd.exe" if os.name == "nt" else "/bin/bash", no_pty=True,
    fake_url="", fake_key="", fake_model="deepseek-chat",
)
server = Server(args)
server_thread = threading.Thread(target=server.run, daemon=True)
server_thread.start()

try:
    # 等端口起来（最多 5 秒，按实际连接判断，不 sleep 猜）
    deadline = time.time() + 5
    while time.time() < deadline:
        try:
            probe = socket.create_connection(("127.0.0.1", port), timeout=0.3)
            probe.close()
            break
        except OSError:
            time.sleep(0.1)
    else:
        check("S11 服务启动", False, "端口未监听")
        raise RuntimeError("server did not start")

    def read_line(sock):
        buf = b""
        while not buf.endswith(b"\n"):
            chunk = sock.recv(1)
            if not chunk:
                raise EOFError(buf)
            buf += chunk
        return buf[:-1]

    sock = socket.create_connection(("127.0.0.1", port), timeout=3)
    sock.sendall(b"HELLO badtoken\n")
    check("S11 token 拒绝", read_line(sock).startswith(b"ERR"))
    sock.close()

    sock = socket.create_connection(("127.0.0.1", port), timeout=3)
    sock.sendall(b"HELLO testtoken\n")
    hello = read_line(sock)
    check("S12 HELLO 握手", hello.startswith(b"OK "), hello.decode())

    frames = []
    sock.settimeout(1.5)
    deadline = time.time() + 3
    while time.time() < deadline and len(frames) < 2:
        try:
            head = read_line(sock)
            if head.startswith(b"FRAME "):
                n = int(head.split()[1])
                payload = b""
                while len(payload) < n:
                    payload += sock.recv(n - len(payload))
                frames.append(payload.decode("utf-8", "replace"))
        except socket.timeout:
            break
    check("S13 首帧 banner", any("CloudTerm" in f for f in frames), repr(frames[:1]))

    # 帧宽约束：行数 <= 6、每行 <= 40 半角宽（CJK 按 2 格算）—— 设备端不拆长行
    def grid_ok(frame):
        lines = frame.split("\n")
        if len(lines) > 6:
            return False
        for line in lines:
            w = sum(2 if unicodedata.east_asian_width(c) in ("W", "F") else 1 for c in line)
            if w > 40:
                return False
        return True

    check("S13b 帧网格 <= 40x6", all(grid_ok(f) for f in frames))

    cmd = b"echo CT_MARK_42\r"
    sock.sendall(b"KEY %d\n" % len(cmd) + cmd)
    frames.clear()
    deadline = time.time() + 3
    while time.time() < deadline:
        try:
            head = read_line(sock)
            if head.startswith(b"FRAME "):
                n = int(head.split()[1])
                payload = b""
                while len(payload) < n:
                    payload += sock.recv(n - len(payload))
                frames.append(payload.decode("utf-8", "replace"))
                if any("CT_MARK_42" in f for f in frames):
                    break
        except socket.timeout:
            break
    check("S14 echo 回显", any("CT_MARK_42" in f for f in frames), repr(frames[-1:] ))

    def read_reply(sock):
        """跳过非预期行（FRAME 可能插在 PONG 前面）。"""
        for _ in range(12):
            line = read_line(sock)
            if line == b"PONG":
                return line
            if line.startswith(b"FRAME "):
                n = int(line.split()[1])
                got = b""
                while len(got) < n:
                    got += sock.recv(n - len(got))
                continue
            return line
        return b""

    sock.sendall(b"PING\n")
    check("S15 PING/PONG", read_reply(sock) == b"PONG")
    sock.sendall(b"BYE\n")
    sock.close()
finally:
    server.shutdown()
    server_thread.join(timeout=2)

print("\n%s  %d failed" % ("ALL PASS" if not fails else "FAILED: " + ", ".join(fails), len(fails)))
sys.exit(1 if fails else 0)
