#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
CloudTerm 中继服务 —— 把 shell 输出渲染成 40x6 字符网格，经裸 TCP 推给 Cardputer。

零第三方依赖（纯标准库），Windows / Linux 都能跑。设备端不解析 ANSI，
所有 VT100 转义序列在这里吃掉，设备只收到 UTF-8 纯文本帧。

协议（行头 + 长度前缀，二进制安全）：
  设备 -> 服务:  HELLO <token>\\n
                 KEY <len>\\n<raw bytes>      # 按键，可含 UTF-8 / 控制字符
                 PING\\n
                 BYE\\n
  服务 -> 设备:  OK <cols> <rows>\\n
                 ERR <msg>\\n
                 FRAME <len>\\n<UTF-8 text>   # rows 行，\\n 分隔，行尾空格已裁
                 PONG\\n

用法：
  python tools/cloudterm_server.py --token mysecret
  python tools/cloudterm_server.py --token mysecret --shell powershell --rows 6
  python tools/cloudterm_server.py --token mysecret --fake-url URL --fake-key sk-xxx
"""
from __future__ import annotations

import argparse
import codecs
import json
import os
import queue
import re
import select
import socket
import subprocess
import sys
import threading
import unicodedata
import urllib.request

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
try:
    from cloudterm_wb import WorkBuddyBridge
except ImportError:                      # 桥接模块可选，缺失不影响原功能
    WorkBuddyBridge = None

CSI_RE = re.compile(r"\x1b\[([0-9;?]*)([A-Za-z@])")
OSC_RE = re.compile(r"\x1b\][^\x07\x1b]*(?:\x07|\x1b\\)")


class Screen:
    """极简 VT100 屏幕：只实现 shell 真正会吐出来的那几条序列。"""

    def __init__(self, cols: int, rows: int):
        self.cols = cols
        self.rows = rows
        self.cells: list[list[str | None]] = [[None] * cols for _ in range(rows)]
        self.cx = 0
        self.cy = 0
        self.pending = ""       # 跨 chunk 的半截 UTF-8 / 转义序列
        self.version = 0

    @staticmethod
    def width(ch: str) -> int:
        return 2 if unicodedata.east_asian_width(ch) in ("W", "F") else 1

    def _bump(self) -> None:
        self.version += 1

    def clear(self) -> None:
        self.cells = [[None] * self.cols for _ in range(self.rows)]
        self.cx = self.cy = 0
        self._bump()

    def newline(self) -> None:
        self.cx = 0
        self.cy += 1
        if self.cy >= self.rows:
            self.cells.pop(0)
            self.cells.append([None] * self.cols)
            self.cy = self.rows - 1
        self._bump()

    def put(self, ch: str) -> None:
        w = self.width(ch)
        if self.cx + w > self.cols:
            self.newline()
        row = self.cells[self.cy]
        row[self.cx] = ch
        if w == 2 and self.cx + 1 < self.cols:
            row[self.cx + 1] = None
        self.cx += w
        self._bump()

    def _csi(self, params: str, final: str) -> None:
        nums = [int(x) if x.isdigit() else 1 for x in params.split(";") if x]
        n = nums[0] if nums else 0               # 缺省参数按 0（ED/EL 的「从光标起」）
        if final in ("m", "h", "l"):            # SGR / 模式开关：单色屏，忽略
            return
        if final == "J":
            if n in (2, 3):
                self.clear()
            elif n == 0:
                for x in range(self.cx, self.cols):
                    self.cells[self.cy][x] = None
                self._bump()
            elif n == 1:
                for x in range(0, self.cx + 1):
                    self.cells[self.cy][x] = None
                self._bump()
            return
        if final == "K":
            if n == 0:
                for x in range(self.cx, self.cols):
                    self.cells[self.cy][x] = None
            elif n == 1:
                for x in range(0, self.cx + 1):
                    self.cells[self.cy][x] = None
            else:
                for x in range(self.cols):
                    self.cells[self.cy][x] = None
            self._bump()
            return
        if final in ("H", "f"):
            r = nums[0] if len(nums) > 0 else 1
            c = nums[1] if len(nums) > 1 else 1
            self.cy = max(0, min(self.rows - 1, r - 1))
            self.cx = max(0, min(self.cols - 1, c - 1))
            self._bump()
            return
        if final == "A":
            self.cy = max(0, self.cy - n)
        elif final == "B":
            self.cy = min(self.rows - 1, self.cy + n)
        elif final == "C":
            self.cx = min(self.cols - 1, self.cx + n)
        elif final == "D":
            self.cx = max(0, self.cx - n)
        elif final == "G":
            self.cx = max(0, min(self.cols - 1, n - 1))
        else:
            return
        self._bump()

    def feed(self, text: str) -> None:
        s = self.pending + text
        self.pending = ""
        i = 0
        while i < len(s):
            ch = s[i]
            if ch == "\x1b":
                if i + 1 < len(s) and s[i + 1] == "[":
                    m = CSI_RE.match(s, i)
                    if not m:
                        self.pending = s[i:]
                        return
                    self._csi(m.group(1), m.group(2))
                    i = m.end()
                    continue
                if i + 1 < len(s) and s[i + 1] == "]":
                    m = OSC_RE.match(s, i)
                    if not m:
                        self.pending = s[i:]
                        return
                    i = m.end()
                    continue
                i += 2                          # ESC + 单字符序列
                continue
            if ch == "\r":
                self.cx = 0
            elif ch == "\n":
                self.newline()
            elif ch == "\b":
                self.cx = max(0, self.cx - 1)
                self._bump()
            elif ch == "\t":
                self.cx = min(self.cols - 1, (self.cx // 8 + 1) * 8)
                self._bump()
            elif ord(ch) < 32 or ord(ch) == 127:
                pass
            else:
                self.put(ch)
            i += 1

    def render(self) -> str:
        rows = ["".join(c or "" for c in row).rstrip() for row in self.cells]
        while rows and not rows[-1]:
            rows.pop()
        return "\n".join(rows)


class ShellProc:
    """PTY（POSIX）或管道（Windows）起一个持久 shell。"""

    def __init__(self, cmd: str, use_pty: bool):
        self.q: queue.Queue[str] = queue.Queue()
        self.dead = False
        self.use_pty = use_pty
        if use_pty and os.name != "nt":
            import pty
            master, slave = pty.openpty()
            self.proc = subprocess.Popen(cmd, stdin=slave, stdout=slave, stderr=slave, close_fds=True, shell=True)
            os.close(slave)
            self.fd = master
        else:
            self.proc = subprocess.Popen(
                cmd, shell=True, bufsize=0,
                stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
            )
            assert self.proc.stdin is not None and self.proc.stdout is not None
            self.fd = self.proc.stdout.fileno()
            self.stdin_obj = self.proc.stdin
        self.write_fd = self.fd
        threading.Thread(target=self._reader, daemon=True).start()

    def _reader(self) -> None:
        dec = codecs.getincrementaldecoder("utf-8")("replace")
        while True:
            try:
                data = os.read(self.fd, 4096)
            except OSError:
                break
            if not data:
                break
            self.q.put(dec.decode(data))
        self.dead = True

    def write(self, text: str) -> None:
        # PTY 会把 \r 自动转 \n；管道不会，cmd.exe / bash 管道模式都必须收到 \r\n
        if not self.use_pty:
            text = text.replace("\r\n", "\n").replace("\r", "\n")
        try:
            if self.use_pty:
                os.write(self.write_fd, text.encode("utf-8", "replace"))
            else:
                self.stdin_obj.write(text.encode("utf-8", "replace"))
                self.stdin_obj.flush()
        except OSError:
            self.dead = True

    def pump(self) -> str:
        out: list[str] = []
        while True:
            try:
                out.append(self.q.get_nowait())
            except queue.Empty:
                break
        return "".join(out)

    def close(self) -> None:
        try:
            self.proc.terminate()
        except OSError:
            pass


class FakeShell:
    """把命令交给 LLM 扮演的假 Linux 终端。"""

    def __init__(self, url: str, key: str, model: str):
        self.url, self.key, self.model = url, key, model
        self.q: queue.Queue[str] = queue.Queue()
        self.buf = ""

    def write(self, text: str) -> None:
        for ch in text:
            if ch in ("\r", "\n"):
                cmd = self.buf
                self.buf = ""
                if cmd.strip():
                    self.q.put(self._ask(cmd))
            elif ch == "\b":
                self.buf = self.buf[:-1]
            else:
                self.buf += ch

    def _ask(self, cmd: str) -> str:
        if not self.url or not self.key:
            return "[fake] 未配置 --fake-url / --fake-key，发 /real 切回真 shell\n"
        prompt = (
            "你模拟一台 Linux 服务器的 shell。对用户给的命令，只输出真实执行结果，"
            "不要解释、不要寒暄、不要 markdown、不要提示符，控制在 12 行以内。"
            "命令不存在就输出 bash 风格报错。\n命令：" + cmd
        )
        body = json.dumps({
            "model": self.model,
            "messages": [{"role": "user", "content": prompt}],
            "stream": False,
        }).encode("utf-8")
        req = urllib.request.Request(
            self.url, data=body,
            headers={"Content-Type": "application/json", "Authorization": "Bearer " + self.key},
        )
        try:
            with urllib.request.urlopen(req, timeout=30) as resp:
                data = json.loads(resp.read().decode("utf-8"))
            text = data["choices"][0]["message"]["content"]
        except Exception as exc:                        # noqa: BLE001 — 任何失败都要给终端可见反馈
            text = "[fake] API 失败: %s" % str(exc)[:60]
        return text.replace("\r", "") + "\n"

    def pump(self) -> str:
        out: list[str] = []
        while True:
            try:
                out.append(self.q.get_nowait())
            except queue.Empty:
                break
        return "".join(out)

    def close(self) -> None:
        pass


class Buf:
    """socket 上的行 + 定长读取，处理分包。"""

    def __init__(self, conn: socket.socket):
        self.conn = conn
        self.buf = b""

    def readline(self) -> bytes | None:
        while b"\n" not in self.buf:
            chunk = self.conn.recv(4096)
            if not chunk:
                return None
            self.buf += chunk
        line, self.buf = self.buf.split(b"\n", 1)
        return line

    def readn(self, n: int) -> bytes | None:
        while len(self.buf) < n:
            chunk = self.conn.recv(4096)
            if not chunk:
                return None
            self.buf += chunk
        out, self.buf = self.buf[:n], self.buf[n:]
        return out


def send_line(conn: socket.socket, text: str) -> None:
    conn.sendall(text.encode("utf-8") + b"\n")


def handle(conn: socket.socket, addr, args) -> None:
    buf = Buf(conn)
    line = buf.readline()
    if line is None or not line.startswith(b"HELLO "):
        send_line(conn, "ERR need HELLO")
        conn.close()
        return
    token = line[6:].decode("utf-8", "replace").strip()
    if token != args.token:
        send_line(conn, "ERR bad token")
        conn.close()
        print("[auth] reject %s" % (addr,), flush=True)
        return

    conn.settimeout(0.4)
    screen = Screen(args.cols, args.rows)
    shell = ShellProc(args.shell, not args.no_pty)
    fake = FakeShell(args.fake_url, args.fake_key, args.fake_model)
    wb = (WorkBuddyBridge(cwd=args.wb_cwd or None, model=args.wb_model,
                          timeout=args.wb_timeout)
          if getattr(args, "wb", False) and WorkBuddyBridge else None)
    live = wb or shell
    hint = ("CloudTerm ready | /wb = WorkBuddy | /fake = LLM | /real = shell\r\n"
            if wb else
            "CloudTerm ready | /fake = LLM 假终端 | /real = 真 shell\r\n")
    screen.feed(hint)
    send_line(conn, "OK %d %d" % (args.cols, args.rows))
    print("[conn] %s shell=%s" % (addr, args.shell), flush=True)

    last_version = -1
    try:
        while True:
            data = live.pump()
            if data:
                screen.feed(data)
            if screen.version != last_version:
                payload = screen.render().encode("utf-8")
                conn.sendall(b"FRAME " + str(len(payload)).encode() + b"\n" + payload)
                last_version = screen.version

            ready, _, _ = select.select([conn], [], [], 0.05)
            if not ready:
                continue
            raw = buf.readline()
            if raw is None:
                break
            if not raw:
                continue
            parts = raw.split(b" ", 1)
            cmd = parts[0].decode("ascii", "replace")
            rest = parts[1] if len(parts) > 1 else b""

            if cmd == "PING":
                send_line(conn, "PONG")
            elif cmd == "BYE":
                break
            elif cmd == "KEY":
                try:
                    n = int(rest)
                except ValueError:
                    continue
                payload = buf.readn(n)
                if payload is None:
                    break
                text = payload.decode("utf-8", "replace")
                stripped = text.strip("\r\n")
                if stripped == "/wb":
                    if wb is None:
                        screen.feed("\r\n[wb] 未启用：启动时加 --wb\r\n")
                    else:
                        live = wb
                        screen.feed("\r\n[WorkBuddy bridge: 每行任务交给本机 codebuddy]\r\n")
                    continue
                if stripped == "/fake":
                    live = fake
                    screen.feed("\r\n[fake terminal: LLM 扮演的 Linux]\r\n")
                    continue
                if stripped == "/real":
                    live = shell
                    screen.feed("\r\n[real shell restored]\r\n")
                    continue
                live.write(text)
            else:
                send_line(conn, "ERR unknown " + cmd)
    except (BrokenPipeError, ConnectionResetError, OSError) as exc:
        print("[conn] %s dropped: %s" % (addr, exc), flush=True)
    finally:
        shell.close()
        conn.close()
        print("[conn] %s closed" % (addr,), flush=True)


class Server:
    def __init__(self, args):
        self.args = args
        self.stop = threading.Event()
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind((args.host, args.port))
        self.sock.listen(5)
        self.sock.settimeout(0.3)

    def shutdown(self) -> None:
        self.stop.set()
        self.sock.close()

    def run(self) -> None:
        print("CloudTerm listening %s:%d cols=%d rows=%d token=%s" % (
            self.args.host, self.args.port, self.args.cols, self.args.rows,
            "*" * len(self.args.token)), flush=True)
        try:
            while not self.stop.is_set():
                try:
                    conn, addr = self.sock.accept()
                except socket.timeout:
                    continue
                except OSError:
                    break
                threading.Thread(target=handle, args=(conn, addr, self.args), daemon=True).start()
        except KeyboardInterrupt:
            pass
        finally:
            print("\n[server] bye", flush=True)


def main() -> int:
    ap = argparse.ArgumentParser(description="CloudTerm TCP relay for Cardputer")
    ap.add_argument("--host", default="0.0.0.0")
    ap.add_argument("--port", type=int, default=2323)
    ap.add_argument("--token", default="cloudterm")
    ap.add_argument("--cols", type=int, default=40)
    ap.add_argument("--rows", type=int, default=6)
    ap.add_argument("--shell", default=None, help="cmd / powershell / /bin/bash；默认按平台选")
    ap.add_argument("--no-pty", action="store_true", help="强制管道模式（Windows 自动）")
    ap.add_argument("--fake-url", default="")
    ap.add_argument("--fake-key", default="")
    ap.add_argument("--fake-model", default="deepseek-chat")
    ap.add_argument("--wb", action="store_true",
                    help="启用 WorkBuddy 桥接（每行任务交给 codebuddy CLI）")
    ap.add_argument("--wb-cwd", default="", help="WorkBuddy 工作目录，默认当前目录")
    ap.add_argument("--wb-model", default="", help="WorkBuddy 模型别名，默认 CLI 自选")
    ap.add_argument("--wb-timeout", type=int, default=180, help="单个任务超时秒数")
    args = ap.parse_args()
    if args.shell is None:
        args.shell = "cmd.exe" if os.name == "nt" else "/bin/bash"
    args.no_pty = args.no_pty or os.name == "nt"
    Server(args).run()
    return 0


if __name__ == "__main__":
    sys.exit(main())
