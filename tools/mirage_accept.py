#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Mirage 真机验收：起服务端 → 配设备 → 收帧 → 对 CRC。

一条命令跑完（Windows 上打开串口会复位设备，所以配置和读日志必须在同一个进程里）。

  python tools/mirage_accept.py --port COM7
  python tools/mirage_accept.py --port COM7 --host 192.168.31.208 --token mirage
  python tools/mirage_accept.py --port COM7 --wifi          # 顺带配 WiFi（需 --ssid --pass）

判据（任一不过就算失败）：
  A1 设备起来并打出 setup done
  A2 WiFi 连上（有 IP）
  A3 串口 conn 后 relay 进入 state=2
  A4 收到 >= 3 帧（frames 增长）
  A5 解压成功率 100%（baddec=0）
  A6 单帧解码 < 30ms，贴图 < 30ms
  A7 端上 CRC == 云端 CRC（像素真的对上了）
"""
from __future__ import annotations

import argparse
import os
import re
import socket
import subprocess
import sys
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)

try:
    import serial
except ImportError:
    print("需要 pyserial：pip install pyserial")
    raise SystemExit(2)


class Tail:
    """串口读取线程 + 模式等待。设备输出很密，必须异步累积。"""

    def __init__(self, port: str, baud: int = 115200):
        self.ser = serial.Serial(port, baud, timeout=0.05)
        self.buf = ""
        self.lock = threading.Lock()
        self.alive = True
        self.t = threading.Thread(target=self._run, daemon=True)
        self.t.start()

    def _run(self):
        while self.alive:
            try:
                data = self.ser.read(4096)
            except Exception:
                break
            if data:
                with self.lock:
                    self.buf += data.decode("utf-8", "replace")
                    if len(self.buf) > 200_000:
                        self.buf = self.buf[-100_000:]

    def text(self) -> str:
        with self.lock:
            return self.buf

    def wait(self, pattern: str, timeout: float = 15.0) -> str | None:
        """等到某行出现，返回匹配到的那一行。"""
        rx = re.compile(pattern)
        t0 = time.time()
        while time.time() - t0 < timeout:
            hits = [ln for ln in self.text().splitlines() if rx.search(ln)]
            if hits:
                return hits[-1]
            time.sleep(0.05)
        return None

    def send(self, cmd: str) -> None:
        self.ser.write((cmd + "\r\n").encode())

    def clear(self) -> None:
        with self.lock:
            self.buf = ""

    def mark(self) -> int:
        return len(self.text())

    def since(self, at: int) -> str:
        return self.text()[at:]

    def close(self):
        self.alive = False
        try:
            self.ser.close()
        except Exception:
            pass


def kv(line: str, key: str, default=None):
    m = re.search(rf"{key}=([^\s]+)", line)
    return m.group(1) if m else default


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="COM7")
    ap.add_argument("--host", default=None, help="云端 IP（默认取本机主 IP）")
    ap.add_argument("--token", default="mirage")
    ap.add_argument("--relay-port", type=int, default=2326,
                    help="验收用的独立端口，避开手动起的常驻服务端（2324）")
    ap.add_argument("--wifi", action="store_true")
    ap.add_argument("--ssid", default="")
    ap.add_argument("--pass", dest="passwd", default="")
    args = ap.parse_args()

    def local_ip() -> str:
        host = args.host
        if host:
            return host
        try:
            for info in socket.getaddrinfo(socket.gethostname(), None, socket.AF_INET):
                ip = info[4][0]
                if ip.startswith("192.168.31."):
                    return ip
        except OSError:
            pass
        return "127.0.0.1"

    ip = local_ip()
    results: list[tuple[bool, str, str]] = []

    def check(cond, name, detail=""):
        results.append((bool(cond), name, detail))
        print(f"  {'PASS' if cond else 'FAIL'}  {name}  {detail}")

    # 端口必须干净：SO_REUSEADDR 在 Windows 上会让第二个进程 bind 成功却 accept 不到，
    # 设备就会连到"另一个"服务端，而本脚本的状态文件和日志全是空的（踩过）。
    probe = socket.socket()
    try:
        probe.bind(("0.0.0.0", args.relay_port))
        probe.close()
    except OSError:
        probe.close()
        print(f"端口 {args.relay_port} 被占用 —— 先关掉那个服务端，或换 --relay-port")
        return 2

    # 服务端
    srv = subprocess.Popen(
        [sys.executable, "-u", os.path.join(HERE, "mirage_server.py"),
         "--token", args.token, "--port", str(args.relay_port), "--interval", "0.1"],
        cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        text=True, encoding="utf-8", errors="replace")

    tail = None
    try:
        print(f"Mirage 验收  device={args.port}  cloud={ip}:{args.relay_port}")
        tail = Tail(args.port)          # 打开串口 = 复位设备（DTR），日志从头来
        # 串口打开不一定复位设备（Windows USB-CDC 时序不定），所以：
        # 先看有没有启动横幅，没有就发个 stat 探活 —— 能答上就是 Mirage 在跑。
        bootline = tail.wait(r"setup done|=== MIRAGE", 8)
        if not bootline:
            tail.send("stat")
            bootline = tail.wait(r"^MIRAGE \d", 6)
        check(bootline is not None, "A1 设备在线", (bootline or "无输出").strip())

        boot = [l for l in tail.text().splitlines() if "boot heap" in l]
        if boot:
            print(f"      {boot[-1].strip()}")

        tail.clear()                     # 之后的判定只看本轮输出，不吃旧日志

        # WiFi
        if args.wifi and args.ssid:
            tail.send(f"wifi psk {args.ssid} {args.passwd}")
            time.sleep(0.5)
            tail.send("wifi connect")
        tail.send("wifi status")
        ws = tail.wait(r"wifi state=", 20) or ""
        st = kv(ws, "state", "?")
        wip = kv(ws, "ip", "?")
        check(st == "2" and wip not in ("?", "0.0.0.0"), "A2 WiFi 已连", ws.strip())

        # 配云端并连接
        tail.send(f"host {ip} {args.relay_port}")
        tail.send(f"token {args.token}")
        time.sleep(0.4)
        tail.send("dis")                 # 服务端是刚起的，旧连接可能是半开状态
        time.sleep(0.3)
        tail.send("conn")
        ok = tail.wait(r"RLY ok host=", 18)
        check(ok is not None, "A3 relay 握手", (ok or "8 秒内没等到 RLY ok").strip())

        time.sleep(2.0)                  # 首帧 + 一次强制重推
        # **必须先切到像素页**：端上 boot 后停在 HOME，onDispGuard 会丢弃所有
        # 像素帧（否则会把桌面壳的文本页盖掉）。不切就永远是 frames=0。
        tail.send("ui pix")
        time.sleep(0.5)
        # 先逼几帧：反复改视口，服务端每次都会重推
        for vx, vy in ((0, 0), (120, 60), (240, 120), (0, 0)):
            tail.send(f"view {vx} {vy} 2")
            time.sleep(0.45)
        time.sleep(1.0)

        def stat_block() -> str:
            m = tail.mark()
            tail.send("stat")
            time.sleep(0.8)
            return tail.since(m)

        blk = stat_block()
        for ln in blk.strip().splitlines():
            print(f"      {ln.strip()}")
        st_line = next((l for l in blk.splitlines() if "frames=" in l), "")

        frames = int(kv(st_line, "frames", 0) or 0)
        baddec = int(kv(blk, "baddec", -1) or -1)
        badhdr = int(kv(blk, "badhdr", -1) or -1)
        fps = kv(blk, "fps", "?")
        dec = int(re.sub(r"[^0-9]", "", kv(blk, "decode", "0us") or "0") or 0)
        blit = int(re.sub(r"[^0-9]", "", kv(blk, "blit", "0us") or "0") or 0)
        crc_dev = kv(blk, "crc", "?")

        check(frames >= 3, "A4 收到像素帧", f"frames={frames} fps={fps}")
        check(baddec == 0 and badhdr == 0, "A5 解压/几何无错",
              f"baddec={baddec} badhdr={badhdr}")
        check(dec < 30000 and blit < 30000, "A6 端上耗时",
              f"decode={dec/1000:.1f}ms blit={blit/1000:.1f}ms")

        # 云端 CRC：从状态文件读（Windows 上 terminate 硬杀进程，
        # daemon 线程留在 stdout 缓冲里的日志会丢，别指望日志）
        # **必须先对齐 seq**：设备 stat 里的 seq 是"最后解出来并贴出去的帧"，
        # 状态文件里的 seq 是"服务端最后发出去的帧"。只差一帧（最后一帧还在路上）
        # 时拿两边的 crc 相比毫无意义 —— 会把对的判成错，也会把错的判成对。
        crc_cloud = None
        seq_dev = seq_cloud = -1
        try:
            import json
            state_path = os.path.join(ROOT, "temp", f"mirage_state-{args.relay_port}.json")
            for _ in range(8):
                seq_dev = int(kv(blk, "seq", 0) or 0)
                crc_dev = kv(blk, "crc", "?")
                if os.path.exists(state_path):
                    with open(state_path, encoding="utf-8") as f:
                        stt = json.load(f)
                    seq_cloud = int(stt["seq"])
                    crc_cloud = f"{stt['crc']:08x}"
                    if seq_cloud == seq_dev:
                        print(f"      云端帧 seq={stt['seq']} {stt['comp']}B "
                              f"({stt['raw']/stt['comp']:.1f}x) x={stt['x']} y={stt['y']} "
                              f"z={stt['z']} pid={stt.get('pid')}")
                        break
                time.sleep(0.4)
                blk = stat_block()
        except Exception as e:
            print(f"      读状态文件失败：{e}")
        try:
            srv.terminate()
            out = srv.communicate(timeout=5)[0] or ""
        except Exception:
            out = ""
        check(crc_cloud is not None and crc_dev == crc_cloud,
              "A7 像素 CRC 对上",
              f"device={crc_dev} cloud={crc_cloud} seq dev/cloud={seq_dev}/{seq_cloud}")

        print("\n── 云端日志 ──")
        print("\n".join((out or "").strip().splitlines()[-12:]))

    finally:
        if tail:
            tail.close()
        if srv.poll() is None:
            try:
                srv.terminate(); srv.wait(timeout=3)
            except Exception:
                srv.kill()

    n = sum(1 for r in results if r[0])
    print(f"\n{'-'*52}\n  {n}/{len(results)} PASS")
    return 0 if n == len(results) else 1


if __name__ == "__main__":
    raise SystemExit(main())
