#!/usr/bin/env python3
"""把文件写进 Cardputer 的 SD 卡（走 sdput 临时固件的 WiFi 软 AP + 裸 TCP）。

为什么不用 USB：Cardputer 的 USB 只有 CDC（Arduino-ESP32 2.0.17 不带 USBMSC，
TinyUSB 描述符静态，运行时加不了 MSC 接口）。而 CDC 传大文件实测被 HWCDC 的
256 字节 FIFO 卡死（1.18MB 要一个多小时）。软 AP + TCP 是唯一现实通道。

用法：
    # 1) 把 sdput 写进 Cardputer 的 ota 槽（0x170000），重启后它会开软 AP
    # 2) 笔记本连 SSID=PassportSD / pass=passport，拿到 192.168.4.x
    python tools/sdnet.py -m upload.txt            # 按清单上传
    python tools/sdnet.py --ls /apfw              # 看目录
    python tools/sdnet.py --bye                   # 让它重启回 AP-Flasher

清单格式（每行 `本地路径|设备路径`，# 开头是注释）：
    release/community/VibeTypeless-0.4.2-app.bin|/apfw/VibeTypeless-0.4.2-app.bin

流控：设备每收满 32KB 回一个 '.'，发送端收满一个窗口才继续 —— 双方最多差一个
窗口，谁都不用猜缓冲区有多深（不做流控时实测 245KB 就丢字节）。
"""
import argparse
import hashlib
import os
import socket
import sys
import time

WIN = 32768          # 必须与固件里的 WIN 一致


class Dev:
    def __init__(self, host, port, timeout=90):
        self.s = socket.create_connection((host, port), 10)
        self.s.settimeout(timeout)

    def close(self):
        try:
            self.s.close()
        except OSError:
            pass

    def _byte(self, timeout):
        """读一个字节（用于 '.' 窗口应答）。收到 'e' 说明设备报了错。"""
        t0 = time.time()
        self.s.settimeout(min(timeout, 5))
        while time.time() - t0 < timeout:
            try:
                c = self.s.recv(1)
            except socket.timeout:
                continue
            if not c:
                raise RuntimeError("设备断开了连接")
            if c == b'.':
                return
            if c == b'e':                      # err ...\n
                raise RuntimeError("设备报错: " + self._rest_of_line())
        raise RuntimeError("等窗口应答超时")

    def _rest_of_line(self):
        buf = b''
        self.s.settimeout(5)
        while not buf.endswith(b'\n'):
            c = self.s.recv(1)
            if not c:
                break
            buf += c
        return buf.decode('utf8', 'replace').strip()

    def line(self, timeout=60):
        """读一行。★ 别把 socket 超时设成 5 就不管了：`line(300)` 是调用方
        明确要的预算（传完最后一个字节后设备还要刷 SD 元数据，慢卡会等很久），
        5 秒静默就抛会把它误判成失败。"""
        buf = b''
        t0 = time.time()
        self.s.settimeout(max(1.0, min(timeout, 10)))
        while time.time() - t0 < timeout:
            try:
                c = self.s.recv(1)
            except socket.timeout:
                continue
            if not c:
                raise RuntimeError("设备断开了连接")
            buf += c
            if buf.endswith(b'\n'):
                return buf.decode('utf8', 'replace').strip()
        raise RuntimeError("等响应超时，已收到 %r" % buf[-120:])

    def cmd(self, text, timeout=60):
        self.s.sendall((text + "\n").encode())
        return self.line(timeout)

    def put(self, local, remote):
        size = os.path.getsize(local)
        h = hashlib.sha256()
        with open(local, 'rb') as f:
            for chunk in iter(lambda: f.read(1 << 20), b''):
                h.update(chunk)

        self.s.sendall(("put %s %d %s\n" % (remote, size, h.hexdigest())).encode())
        r = self.line(30)
        if not r.startswith('rdy'):
            raise RuntimeError("设备没准备好: " + r)

        t0 = time.time()
        win = 0
        with open(local, 'rb') as f:
            while True:
                chunk = f.read(8192)
                if not chunk:
                    break
                self.s.sendall(chunk)
                win += len(chunk)
                if win >= WIN:
                    self._byte(60)
                    win = 0
        msg = self.line(300)
        dt = max(time.time() - t0, 1e-6)
        if not msg.startswith('ok'):
            raise RuntimeError(msg)
        if h.hexdigest()[:8] not in msg:
            raise RuntimeError("sha 不一致: 期望 %s，设备回 %s" % (h.hexdigest()[:8], msg))
        print("  %-42s %6.2f MB  %5.1fs  %5.0f KB/s"
              % (remote.split('/')[-1], size / 1048576, dt, size / 1024 / dt))
        return size


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("-m", "--manifest", help="清单文件")
    ap.add_argument("--ls", metavar="DIR", help="列目录")
    ap.add_argument("--bye", action="store_true", help="让它重启回 AP-Flasher")
    ap.add_argument("--host", default="192.168.4.1")
    ap.add_argument("--port", type=int, default=8080)
    a = ap.parse_args()

    d = Dev(a.host, a.port)
    try:
        if a.ls:
            # 固件只支持 `ls`（固定列 /apfw）
            d.s.sendall(b"ls\n")
            while True:
                line = d.line(20)
                print(line)
                if line.startswith('ls done') or line.startswith('err'):
                    break
            return 0
        if a.bye:
            print(d.cmd("bye", 10))
            return 0
        if not a.manifest:
            print(d.cmd("info", 20))
            return 0

        items = []
        with open(a.manifest, encoding='utf-8') as f:
            for line in f:
                line = line.strip()
                if not line or line.startswith('#'):
                    continue
                local, remote = [x.strip() for x in line.split('|')]
                items.append((local, remote))

        print("info:", d.cmd("info", 20))
        print("上传 %d 个文件" % len(items))
        total, ok = 0, 0
        for local, remote in items:
            if not os.path.exists(local):
                print("  跳过（本地不存在）", local)
                continue
            try:
                total += d.put(local, remote)
                ok += 1
            except Exception as e:
                print("  失败 %s: %s" % (remote, e))
        print("完成 %d/%d，共 %.2f MB" % (ok, len(items), total / 1048576))
        return 0 if ok == len(items) else 1
    finally:
        d.close()


if __name__ == "__main__":
    sys.exit(main())
