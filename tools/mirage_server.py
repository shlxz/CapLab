#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Mirage 云端服务 —— 把 Windows 桌面的一小块视口编码后推给 Cardputer。

零第三方抓屏依赖：GDI BitBlt（ctypes）；编码用 PIL + numpy + zlib。
和 cloudterm_server.py 同一风格：纯标准库优先，双击可跑。

视口模型（不是缩整屏）：端上 240x100 是桌面上的一扇窗，1:1 搬物理像素。
  z=1  抓 240x100   原大，字最大最锐，一屏约 8 个汉字
  z=2  抓 480x200 再降采样 2x，一屏约 17 个汉字（默认，日常用）
  z=4  抓 960x400 降 4x，只当总览

协议：
  设备 -> 服务:  HELLO <token>\n
                 VIEW <x> <y> <z> <w> <h>\n
                 HOME|WIN|LS|UP|CD <i>|CAT <i>|TXT <i>|PIX\n
                 PING\n  /  BYE\n
  服务 -> 设备:  OK <w> <h>\n
                 DISP <seq> <x> <y> <w> <h> <fmt> <enc> <len>\n<data>
                 META <sw> <sh> <vx> <vy> <z> <fps>\n
                 ERR <msg>\n  /  PONG\n                 TEXT <rows> <bytes>\n<GB2312 分行正文，\n 分隔>\n
  fmt: 1 = PAL16；enc: 1 = raw deflate
  payload = [32B 调色板 RGB565 LE] + [w*h/2 索引字节]（每字节 2 像素，高 nibble 在左）
  x/y 是视口左上角在**物理像素**坐标系里的位置。

用法：
  python tools/mirage_server.py --probe                 # 抓一帧存 PNG + 报数据
  python tools/mirage_server.py --probe --z 2 --x 0 --y 0
  python tools/mirage_server.py --token mysecret        # 起服务
"""
from __future__ import annotations

import argparse
import ctypes
import os
import selectors
import socket
import struct
import sys
import threading
import time
import zlib
from ctypes import wintypes
from dataclasses import dataclass, field

import numpy as np
from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

# ── 视口与屏 ────────────────────────────────────────────
VIEW_W = 240
VIEW_H = 96           # 云端视口 = 屏 240x135 减去状态条 12 + 软键 27（6 条 16 行）

# ── GDI 抓屏（ctypes，零依赖，DC/Bitmap 缓存复用）───────
_user32 = ctypes.windll.user32
_gdi32 = ctypes.windll.gdi32

SRCCOPY = 0x00CC0020
DIB_RGB_COLORS = 0
BI_RGB = 0


class BITMAPINFOHEADER(ctypes.Structure):
    _fields_ = [
        ("biSize", wintypes.DWORD),
        ("biWidth", wintypes.LONG),
        ("biHeight", wintypes.LONG),
        ("biPlanes", wintypes.WORD),
        ("biBitCount", wintypes.WORD),
        ("biCompression", wintypes.DWORD),
        ("biSizeImage", wintypes.DWORD),
        ("biXPelsPerMeter", wintypes.LONG),
        ("biYPelsPerMeter", wintypes.LONG),
        ("biClrUsed", wintypes.DWORD),
        ("biClrImportant", wintypes.DWORD),
    ]


class BITMAPINFO(ctypes.Structure):
    _fields_ = [("bmiHeader", BITMAPINFOHEADER), ("bmiColors", wintypes.DWORD * 3)]


def dpi_aware() -> tuple[int, int, int]:
    """声明 DPI 感知并返回 (物理宽, 物理高, 缩放百分比)。

    不调用的话 Win 会给一个缩放过的假分辨率，抓到的像素和 SendInput 坐标全错位。
    """
    try:
        _user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))   # PER_MONITOR_AWARE_V2
    except Exception:
        try:
            _user32.SetProcessDPIAware()
        except Exception:
            pass
    w = _user32.GetSystemMetrics(0)
    h = _user32.GetSystemMetrics(1)
    try:
        dpi = _user32.GetDpiForSystem()
    except Exception:
        dpi = 96
    return w, h, int(round(dpi * 100 / 96))


class Capturer:
    """缓存 screen DC / mem DC / bitmap，按尺寸复用。

    P0 实测：不缓存时每次 CreateCompatibleBitmap + GetDIBits 要约 20ms，
    缓存后同一块区域只要 2-5ms。这是能不能跑 15fps 的分水岭。
    """

    def __init__(self):
        self._hdc_screen = _user32.GetDC(0)
        if not self._hdc_screen:
            raise OSError("GetDC(0) failed")
        self._cache: dict[tuple[int, int], tuple] = {}

    def _slot(self, w: int, h: int):
        s = self._cache.get((w, h))
        if s:
            return s
        hdc_mem = _gdi32.CreateCompatibleDC(self._hdc_screen)
        hbmp = _gdi32.CreateCompatibleBitmap(self._hdc_screen, w, h)
        old = _gdi32.SelectObject(hdc_mem, hbmp)
        bi = BITMAPINFO()
        bi.bmiHeader.biSize = ctypes.sizeof(BITMAPINFOHEADER)
        bi.bmiHeader.biWidth = w
        bi.bmiHeader.biHeight = -h          # 负数 = top-down
        bi.bmiHeader.biPlanes = 1
        bi.bmiHeader.biBitCount = 32
        bi.bmiHeader.biCompression = BI_RGB
        buf = ctypes.create_string_buffer(w * h * 4)
        s = (hdc_mem, hbmp, old, ctypes.byref(bi), buf)
        self._cache[(w, h)] = s
        return s

    def grab(self, x: int, y: int, w: int, h: int) -> np.ndarray:
        """返回 (h, w, 3) uint8 RGB。"""
        hdc_mem, hbmp, _old, bi, buf = self._slot(w, h)
        if not _gdi32.BitBlt(hdc_mem, 0, 0, w, h, self._hdc_screen, x, y, SRCCOPY):
            raise OSError("BitBlt failed")
        got = _gdi32.GetDIBits(hdc_mem, hbmp, 0, h, buf, bi, DIB_RGB_COLORS)
        if got != h:
            raise OSError(f"GetDIBits returned {got}/{h}")
        bgra = np.frombuffer(buf.raw, dtype=np.uint8).reshape(h, w, 4)
        return bgra[:, :, 2::-1].copy()      # BGRX -> RGB

    def close(self):
        for hdc_mem, hbmp, old, _bi, _buf in self._cache.values():
            _gdi32.SelectObject(hdc_mem, old)
            _gdi32.DeleteObject(hbmp)
            _gdi32.DeleteDC(hdc_mem)
        self._cache.clear()
        if self._hdc_screen:
            _user32.ReleaseDC(0, self._hdc_screen)
            self._hdc_screen = 0


# ── 调色板 + LUT ────────────────────────────────────────
PAL_N = 16

# 通用兜底 16 色（桌面 UI 常见色；首次调色板未算出前用它）
FALLBACK_PAL = np.array([
    [0, 0, 0], [255, 255, 255], [128, 128, 128], [64, 64, 64],
    [192, 192, 192], [32, 32, 32], [96, 96, 96], [160, 160, 160],
    [220, 60, 60], [60, 140, 240], [60, 190, 110], [240, 190, 60],
    [150, 90, 220], [240, 130, 60], [40, 200, 200], [230, 120, 180],
], dtype=np.int16)


def build_lut(pal: np.ndarray) -> np.ndarray:
    """(16,3) -> LUT[32768] uint8，键 = RGB555（各通道取高 5 位）。

    只做一次（调色板变化时），32768x16 距离约 10-15ms；之后每帧纯查表 <1ms。
    """
    v = np.arange(32, dtype=np.int32) * 8
    grid = np.stack(np.meshgrid(v, v, v, indexing="ij"), -1).reshape(-1, 3)   # (32768,3)
    # **必须是 int32**：调色板通道只要有一侧 <=66 或 >=182，差值就 >127，
    # 而 int16 的平方会静默回绕（实测 int16(200)**2 = -25536）—— 距离算负数后
    # argmin 选出来的"最近色"完全是错的。白底文档（pal 里有 0 和 255）会 100% 判错、
    # 画面反相；暗色桌面的 palette 只在 105..160 时 int16/int32 结果**恰好相同**，
    # 所以这个 bug 一直没被 CRC 验收抓到（两端一致地错）。
    d = ((grid[:, None, :] - pal.astype(np.int32)[None, :, :]) ** 2).sum(-1)  # (32768,16)
    return d.argmin(1).astype(np.uint8)


def pal_rgb565(pal: np.ndarray) -> bytes:
    p = pal.astype(np.uint16)
    v = ((p[:, 0] & 0xF8) << 8) | ((p[:, 1] & 0xFC) << 3) | (p[:, 2] >> 3)
    return struct.pack("<16H", *v.tolist())


def quantize(rgb: np.ndarray, lut: np.ndarray) -> np.ndarray:
    """(h,w,3) uint8 -> (h,w) uint8 索引。纯查表。"""
    r = (rgb[:, :, 0] >> 3).astype(np.uint16)
    g = (rgb[:, :, 1] >> 3).astype(np.uint16)
    b = (rgb[:, :, 2] >> 3).astype(np.uint16)
    key = (r << 10) | (g << 5) | b
    return lut[key]


def pack4(idx: np.ndarray) -> bytes:
    """(h,w) 索引 -> 4bpp 紧凑字节（高 nibble 在左）。"""
    h, w = idx.shape
    if w & 1:
        idx = np.pad(idx, ((0, 0), (0, 1)))
    packed = (idx[:, 0::2] << 4) | idx[:, 1::2]
    return packed.astype(np.uint8).tobytes()


def pal_from_image(rgb: np.ndarray) -> np.ndarray:
    """取一张小采样图的 16 色（MEDIANCUT + 关抖动），返回 (16,3) int16。

    关抖动是压缩率的命门：开 Floyd-Steinberg 会把索引图搅成噪点，
    deflate 压缩比从 10x+ 掉到 2.3x（P0 实测）。
    """
    small = Image.fromarray(rgb).resize((64, 27), Image.Resampling.BOX)
    q = small.quantize(colors=PAL_N, method=Image.Quantize.MEDIANCUT,
                       dither=Image.Dither.NONE)
    raw = q.getpalette() or []
    pal = np.zeros((PAL_N, 3), dtype=np.int16)
    used = q.getcolors() or []
    # getpalette 可能返回多个调色板块，只取前 16 色
    for i in range(PAL_N):
        if (i + 1) * 3 <= len(raw):
            pal[i] = raw[i * 3:i * 3 + 3]
    return pal


def pal_close(a: np.ndarray, b: np.ndarray, tol: int = 24) -> bool:
    """两个调色板是否近似相同（避免每帧重建 LUT）。"""
    if a.shape != b.shape:
        return False
    return bool(np.abs(a - b).max() <= tol)


# ── 一帧的完整编码 ─────────────────────────────────────
@dataclass
class Encoded:
    payload: bytes
    pal: bytes
    raw_len: int
    comp_len: int


def encode_frame(rgb: np.ndarray, pal: np.ndarray, lut: np.ndarray,
                 level: int = 1) -> Encoded:
    idx = quantize(rgb, lut)
    packed = pack4(idx)
    raw = pal_rgb565(pal) + packed
    # 端上 tinfl **不带 TINFL_FLAG_PARSE_ZLIB_HEADER**，只能吃裸 deflate。
    # 原来这里用 zlib.compress()（带 2 字节头 + adler32），谁调用谁踩坑。
    co = zlib.compressobj(level, zlib.DEFLATED, -11)
    comp = co.compress(raw) + co.flush()
    return Encoded(comp, raw[:32], len(raw), len(comp))


# ── probe 模式：不联网，直接出数据 ──────────────────────
def probe(args) -> int:
    dw, dh, scale = dpi_aware()
    z = max(1, args.z)
    src_w, src_h = args.w * z, args.h * z
    print(f"桌面 {dw}x{dh}  缩放 {scale}%  视口 {args.w}x{args.h}  z={z}（抓 {src_w}x{src_h}）")
    x = args.x if args.x is not None else max(0, (dw - src_w) // 2)
    y = args.y if args.y is not None else max(0, (dh - src_h) // 2)
    print(f"抓取区域 ({x},{y}) {src_w}x{src_h}")

    cap = Capturer()
    try:
        # 预热一次（第一次会分配 DC/bitmap，不计入稳态）
        cap.grab(x, y, src_w, src_h)
        frames = args.frames
        t_grab = t_conv = t_enc = 0.0
        last = None
        pal = FALLBACK_PAL.astype(np.int16)
        lut = build_lut(pal)
        lut_ms = 0.0
        for i in range(frames):
            t0 = time.perf_counter()
            rgb = cap.grab(x, y, src_w, src_h)
            t1 = time.perf_counter()
            if z != 1:
                im = Image.fromarray(rgb).resize((args.w, args.h), Image.Resampling.BOX)
                rgb_s = np.asarray(im)
            else:
                rgb_s = rgb
            t2 = time.perf_counter()

            new_pal = pal_from_image(rgb_s)
            if not pal_close(new_pal, pal):
                pal = new_pal
                ta = time.perf_counter()
                lut = build_lut(pal)
                lut_ms += (time.perf_counter() - ta) * 1000
            enc = encode_frame(rgb_s, pal, lut)
            t3 = time.perf_counter()

            t_grab += (t1 - t0) * 1000
            t_conv += (t2 - t1) * 1000
            t_enc += (t3 - t2) * 1000
            last = (rgb_s, enc, rgb)
    finally:
        cap.close()

    n = max(frames, 1)
    total = (t_grab + t_conv + t_enc) / n
    rgb_s, enc, rgb_full = last
    print(f"抓屏   {t_grab/n:6.2f} ms")
    print(f"缩放   {t_conv/n:6.2f} ms")
    print(f"编码   {t_enc/n:6.2f} ms  (含 LUT 重建累计 {lut_ms:.0f} ms)")
    print(f"合计   {total:6.2f} ms  -> 上限 {1000/max(total,0.01):.0f} fps")
    print(f"raw {enc.raw_len} B -> deflate {enc.comp_len} B  "
          f"压缩比 {enc.raw_len/enc.comp_len:.1f}x")
    print(f"200KB/s 预算下 {200*1024/max(enc.comp_len,1):.0f} fps 可达")

    if args.out:
        Image.fromarray(rgb_s).save(args.out)
        # 端上实际会看到的样子（PAL16 还原成 RGB）
        idx = quantize(rgb_s, lut)
        pal_arr = np.frombuffer(enc.pal, dtype=np.uint16)
        r = ((pal_arr >> 11) & 0x1F) * 255 // 31
        g = ((pal_arr >> 5) & 0x3F) * 255 // 63
        b = (pal_arr & 0x1F) * 255 // 31
        lut_rgb = np.stack([r, g, b], -1).astype(np.uint8)
        view = lut_rgb[idx]
        Image.fromarray(view).save(args.out.replace(".png", "-pal16.png"))
        print(f"已存 {args.out} 与 -pal16.png（端上观感）")
        if z != 1:
            Image.fromarray(rgb_full).save(args.out.replace(".png", "-src.png"))
            print(f"已存 -src.png（云端原始 {src_w}x{src_h}）")
    return 0


# ══════════════════════════════════════════════════════════
#  输入注入：ctypes SendInput（零依赖）
#  KEYEVENTF_UNICODE 能直接灌任意 Unicode，所以中文也能从端上"打"进来
#  （端上只发字母，中文靠云端输入法/直接粘贴，见 docs 里路线 α）。
# ══════════════════════════════════════════════════════════
KEYEVENTF_KEYUP = 0x0002
KEYEVENTF_UNICODE = 0x0004
INPUT_KEYBOARD = 1
ULONG_PTR = ctypes.c_size_t


class MOUSEINPUT(ctypes.Structure):
    _fields_ = [("dx", wintypes.LONG), ("dy", wintypes.LONG),
                ("mouseData", wintypes.DWORD), ("dwFlags", wintypes.DWORD),
                ("time", wintypes.DWORD), ("dwExtraInfo", ULONG_PTR)]


class KEYBDINPUT(ctypes.Structure):
    _fields_ = [("wVk", wintypes.WORD), ("wScan", wintypes.WORD),
                ("dwFlags", wintypes.DWORD), ("time", wintypes.DWORD),
                ("dwExtraInfo", ULONG_PTR)]


class HARDWAREINPUT(ctypes.Structure):
    _fields_ = [("uMsg", wintypes.DWORD), ("wParamL", wintypes.WORD),
                ("wParamH", wintypes.WORD)]


class _INPUTUNION(ctypes.Union):
    _fields_ = [("mi", MOUSEINPUT), ("ki", KEYBDINPUT), ("hi", HARDWAREINPUT)]


class INPUT(ctypes.Structure):
    _fields_ = [("type", wintypes.DWORD), ("u", _INPUTUNION)]


def _mk_ki(vk: int, scan: int, flags: int) -> INPUT:
    return INPUT(type=INPUT_KEYBOARD,
                 u=_INPUTUNION(ki=KEYBDINPUT(vk, scan, flags, 0, 0)))


def _send_inputs(*inps) -> None:
    arr = (INPUT * len(inps))(*inps)
    _user32.SendInput(len(inps), ctypes.byref(arr), ctypes.sizeof(INPUT))


VK_RETURN, VK_TAB, VK_BACK, VK_CONTROL = 0x0D, 0x09, 0x08, 0x11


def type_unicode(ch: str) -> None:
    """按 UTF-16 码元发（BMP 之外拆成代理对）。"""
    u = ch.encode("utf-16-le")
    for i in range(0, len(u), 2):
        code = int.from_bytes(u[i:i + 2], "little")
        _send_inputs(_mk_ki(0, code, KEYEVENTF_UNICODE),
                     _mk_ki(0, code, KEYEVENTF_UNICODE | KEYEVENTF_KEYUP))


def type_vk(vk: int) -> None:
    _send_inputs(_mk_ki(vk, 0, 0), _mk_ki(vk, 0, KEYEVENTF_KEYUP))


def type_text(s: str) -> str:
    """端上发来的原始按键流 -> 云端真实输入。返回人类可读摘要。"""
    shown = []
    for ch in s:
        o = ord(ch)
        if ch == "\r" or ch == "\n":
            type_vk(VK_RETURN); shown.append("⏎")
        elif ch == "\t":
            type_vk(VK_TAB); shown.append("⇥")
        elif o in (0x08, 0x7F):
            type_vk(VK_BACK); shown.append("⌫")
        elif 0x01 <= o <= 0x1A:          # fn+a..z = Ctrl-A..Z
            letter = chr(ord("A") + o - 1)
            vk = 0x41 + (o - 1)
            _send_inputs(_mk_ki(VK_CONTROL, 0, 0), _mk_ki(vk, 0, 0),
                         _mk_ki(vk, 0, KEYEVENTF_KEYUP), _mk_ki(VK_CONTROL, 0, KEYEVENTF_KEYUP))
            shown.append("^" + letter)
        elif o >= 0x20:
            type_unicode(ch); shown.append(ch)
    return "".join(shown)


# ══════════════════════════════════════════════════════════
#  服务：一连接一线程，帧循环 + 上行状态机
# ══════════════════════════════════════════════════════════
class Viewport:
    __slots__ = ("x", "y", "z", "w", "h")

    def __init__(self, x=0, y=0, z=2, w=VIEW_W, h=VIEW_H):
        self.x, self.y, self.z, self.w, self.h = x, y, z, w, h


def clamp_view(vp: Viewport, sw: int, sh: int) -> None:
    vw, vh = vp.w * vp.z, vp.h * vp.z
    if sw > 0:
        vp.x = max(0, min(vp.x, sw - vw))
        vp.y = max(0, min(vp.y, sh - vh))
    else:
        vp.x = max(0, vp.x)
        vp.y = max(0, vp.y)


class Session:
    def __init__(self, conn: socket.socket, addr, args):
        self.conn = conn
        self.addr = addr
        self.args = args
        self.vp = Viewport()
        # **不在这里建 Capturer**：GetDC(0) + build_lut 是实打实的资源（屏幕 DC、
        # 32768x16 的 LUT）。以前放在 __init__ 里，token 配错/端口扫描每次失败握手
        # 都漏一个 DC，设备 3 秒退避重连 → 几小时后 GDI 句柄耗尽、服务整体拒绝。
        # 现在改成鉴权通过之后再建（见 run()）。
        self.cap: Capturer | None = None
        self.pal = FALLBACK_PAL.astype(np.int16)
        self.lut: np.ndarray | None = None
        self.last_idx: np.ndarray | None = None
        self.seq = 0
        self.dw, self.dh, self.scale = dpi_aware()
        self.pending_since: float | None = None
        self.buf = b""
        self.nkey = 0
        self.nframe = 0
        self.last_meta = 0.0
        self.last_push = 0.0
        self.stats = {"sent": 0, "skip": 0, "bytes": 0}
        # v2：文本模式的内容源（窗口/目录/文件）。首次用到才 CoInitialize + 建 UIA。
        try:
            from mirage_source import Source
            self.source = Source()
        except Exception as e:                       # 内容源挂了也不该断像素链路
            print(f"  内容源初始化失败: {e}")
            self.source = None
        self.pix_on = True                            # 像素帧是否继续推

    # ── 下行发送：非阻塞 socket 的安全 sendall ─────────
    def send_all(self, data: bytes) -> None:
        """裸 sendall 在非阻塞 socket 上会抛 BlockingIOError（OSError 子类），
        旧代码把它当成"连接断开"直接结束会话 —— 内核发送缓冲一满就随机掉线
        （典型场景：几十 KB 的 TEXT 紧跟一帧 DISP）。这里自己 select 重试。"""
        if not data:
            return
        import select
        mv = memoryview(data)
        t0 = time.perf_counter()
        while mv:
            try:
                n = self.conn.send(mv)
                if n <= 0:
                    raise ConnectionResetError("send returned 0")
                mv = mv[n:]
            except BlockingIOError:
                left = 5.0 - (time.perf_counter() - t0)
                if left <= 0:
                    raise ConnectionAbortedError("send timeout")
                try:
                    select.select([], [self.conn], [], left)
                except OSError as e:
                    raise ConnectionAbortedError(str(e)) from e

    # ── 上行 ──────────────────────────────────────────
    def on_line(self, line: str) -> None:
        if line.startswith("VIEW "):
            p = line.split()
            if len(p) >= 5:
                try:
                    # z 只允许 1..4（端上 setZoom 就是这个范围），w/h 也必须有上限：
                    # 旧代码只卡了下界，串口一条 `view 0 0 100` 就会让服务端按
                    # 24000x9600x4 ≈ 900MB 去分配，会话直接被打死、设备重连又发同样的
                    # VIEW → 变成"连上就崩"的死循环。
                    self.vp.x, self.vp.y = int(p[1]), int(p[2])
                    self.vp.z = min(4, max(1, int(p[3])))
                    self.vp.w = min(1920, max(16, int(p[4])))
                    self.vp.h = min(1080, max(16, int(p[5]) if len(p) > 5 else VIEW_H))
                except ValueError:
                    return
                clamp_view(self.vp, self.dw, self.dh)
                self.last_idx = None                     # 视口变了，强制重推
                print(f"[{self.addr[0]}] VIEW x={self.vp.x} y={self.vp.y} z={self.vp.z} "
                      f"({self.vp.w}x{self.vp.h})")
        elif line.startswith("ACK"):
            self.pending_since = None
        elif line.startswith(("WIN", "LS", "UP", "CD", "CAT", "TXT", "HOME", "PIX")):
            self.on_cmd_v2(line)
        elif line == "PING":
            self.send_all(b"PONG\n")
        elif line == "BYE":
            raise ConnectionAbortedError("bye")

    # ── v2：文本模式命令 ──────────────────────────────
    def send_text(self, lines: list[str]) -> None:
        """一次发一整页文本：行是服务端排好的，端上只负责显示第 N..N+6 行。"""
        from mirage_source import gb
        # 端上单包上限 24KB（cfg::RX_MAX）。超了就按行截断并加提示 ——
        # 不截的话整包会被端上丢弃，用户看到的是永久"读取中"。
        LIMIT = 23000
        out: list[bytes] = []
        n = 0
        cut = False
        for l in lines:
            b = gb(l) + b"\n"
            if n + len(b) > LIMIT:
                cut = True
                break
            out.append(b)
            n += len(b)
        if cut:
            out.append(gb("…（内容过长，已截断）") + b"\n")
        lines = [b.decode("gb2312", "replace").rstrip("\n") for b in out]
        body = b"".join(gb(l) + b"\n" for l in lines)
        head = f"TEXT {len(lines)} {len(body)}\n".encode()
        self.send_all(head + body)

    def on_cmd_v2(self, line: str) -> None:
        print(f"[{self.addr[0]}] CMD {line!r}")
        if self.source is None:
            self.send_text(["内容源不可用"])
            return
        try:
            if line == "WIN":
                ws = self.source.windows(refresh=True)
                from mirage_source import fit
                self.send_text([fit(w.title) for w in ws] or ["(没有窗口)"])
            elif line.startswith("TXT "):
                self.send_text(self.source.window_lines(int(line[4:])))
            elif line == "LS":
                self.send_text(self.source.ls())
            elif line == "UP":
                self.source.up()
                self.send_text(self.source.ls())
            elif line.startswith("CD "):
                self.source.cd(int(line[3:]))
                self.send_text(self.source.ls())
            elif line.startswith("CAT "):
                self.send_text(self.source.cat(int(line[4:])))
            elif line == "HOME":
                # 进桌面壳：停推像素。**不回 TEXT** —— 回了会被端上当成分页指令。
                self.pix_on = False
            elif line == "PIX":
                self.pix_on = True
                self.last_idx = None
        except Exception as e:
            self.send_text([f"出错: {e}"])

    def pump(self) -> None:
        while True:
            i = self.buf.find(b"\n")
            if i < 0:
                return
            head = self.buf[:i].decode("utf-8", "replace")
            rest = self.buf[i + 1:]
            if head.startswith("KEY "):
                try:
                    n = int(head[4:])
                except ValueError:
                    self.buf = rest
                    continue
                # 上限必须卡死：没有它 `KEY 99999999` 会让 self.buf 无限涨、
                # 而且 `while len(rest) < n: return` 永远等下去（只有通过鉴权的
                # 设备能触发，属于加固项）。键盘一次最多也就几十字节。
                if n <= 0 or n > 4096:
                    print(f"[{self.addr[0]}] KEY len {n} 非法，丢弃")
                    self.buf = rest
                    continue
                if len(rest) < n:
                    return                              # 等剩下的字节
                raw = rest[:n]
                self.buf = rest[n:]
                self.nkey += 1
                try:
                    shown = type_text(raw.decode("utf-8", "replace"))
                except Exception as e:                  # 注入失败不该断链
                    shown = f"<inject fail: {e}>"
                print(f"[{self.addr[0]}] KEY #{self.nkey} ({n}B) {shown!r}")
                continue
            self.buf = rest
            self.on_line(head)

    # ── 下行：推一帧 ───────────────────────────────────
    def grab_view(self):
        z = self.vp.z
        sw, sh = self.vp.w * z, self.vp.h * z
        rgb = self.cap.grab(self.vp.x, self.vp.y, sw, sh)
        if z != 1:
            rgb = np.asarray(Image.fromarray(rgb).resize((self.vp.w, self.vp.h),
                                                         Image.Resampling.BOX))
        return rgb

    def push_frame(self) -> bool:
        rgb = self.grab_view()
        new_pal = pal_from_image(rgb)
        if not pal_close(new_pal, self.pal):
            self.pal = new_pal
            self.lut = build_lut(self.pal)
        idx = quantize(rgb, self.lut)
        packed = pack4(idx)

        if self.last_idx is not None and len(self.last_idx) == len(packed) \
                and self.last_idx == packed:
            self.stats["skip"] += 1
            return False                                   # 没变化，不发

        raw = pal_rgb565(self.pal) + packed
        co = zlib.compressobj(1, zlib.DEFLATED, -11)       # 2KB 窗口，端上 11.5KB 缓冲绰绰有余
        comp = co.compress(raw) + co.flush()
        # 端上单包上限是 cfg::RX_MAX。裸 deflate 在 2KB 窗口下对高熵数据几乎不压缩
        # （最坏 ≈ raw + 几字节 = 12040B），现在 RX_MAX=24576 有两倍余量，这一条只是保险。
        if len(comp) > 24000:
            print(f"  !! 压缩后 {len(comp)}B 超过端上 RX_MAX，本帧不下发")
            self.last_idx = None
            return False
        self.last_idx = packed
        self.seq += 1

        head = (f"DISP {self.seq} {self.vp.x} {self.vp.y} {self.vp.w} {self.vp.h} "
                f"1 1 {len(comp)}\n").encode()
        self.send_all(head + comp)
        try:
            import json as _json
            # 状态文件按端口分开 + 带 pid：两个服务端（常驻 2324 / 验收 2326）
            # 共写同一个文件时，验收脚本可能读到**另一个进程**的帧，CRC 比对假通过/假失败。
            with open(os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                   "..", "temp", f"mirage_state-{self.args.port}.json"), "w",
                      encoding="utf-8") as f:
                _json.dump({"seq": self.seq, "comp": len(comp), "raw": len(raw),
                            "crc": zlib.crc32(raw) & 0xFFFFFFFF,
                            "x": self.vp.x, "y": self.vp.y, "z": self.vp.z,
                            "port": self.args.port, "pid": os.getpid()}, f)
        except OSError:
            pass
        self.pending_since = time.perf_counter()
        self.stats["sent"] += 1
        self.stats["bytes"] += len(comp)
        self.nframe += 1

        if self.nframe <= 3 or self.nframe % 30 == 0:
            print(f"  frame #{self.nframe} seq={self.seq} {len(comp)}B "
                  f"crc={zlib.crc32(raw) & 0xFFFFFFFF:08x} "
                  f"(raw {len(raw)}B, {len(raw)/len(comp):.1f}x)")
        return True

    def run(self) -> None:
        c = self.conn
        c.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        c.settimeout(1.0)
        print(f"\n== 连接来自 {self.addr[0]}:{self.addr[1]}  桌面 {self.dw}x{self.dh} "
              f"(缩放 {self.scale}%)  视口 {VIEW_W}x{VIEW_H}")

        # 鉴权：第一行必须是 HELLO <token>
        try:
            first = c.recv(256).decode("utf-8", "replace")
        except socket.timeout:
            print("  握手超时"); return
        line = first.split("\n", 1)[0].strip()
        if not line.startswith("HELLO "):
            self.send_all(b"ERR expected HELLO\n"); print(f"  拒绝：{line!r}"); return
        if line[6:].strip() != self.args.token:
            self.send_all(b"ERR bad token\n"); print("  拒绝：token 不对"); return
        self.buf = first.split("\n", 1)[1].encode() if "\n" in first else b""
        self.send_all(f"OK {VIEW_W} {VIEW_H}\n".encode())
        # 鉴权过了才建 Capturer / LUT。失败握手路径（token 错、端口扫描、超时）
        # 一行资源都不占，不会慢慢把 GDI 句柄烧穿。
        c.settimeout(0)
        t_start = time.perf_counter()
        try:
            # 放在 try 里面：GDI 句柄耗尽时 Capturer() 会抛，若在 try 外
            # 就漏掉 socket 和 Source（正是这次要修的那类泄漏）。
            self.cap = Capturer()
            self.lut = build_lut(self.pal)
            print(f"  鉴权通过，开始推帧（{1/self.args.interval:.0f} fps 上限）")
            while True:
                now = time.perf_counter()
                # 上行
                try:
                    chunk = c.recv(8192)
                    if not chunk:
                        print("  对端关闭"); break
                    self.buf += chunk
                    self.pump()
                except BlockingIOError:
                    pass
                except (ConnectionResetError, ConnectionAbortedError, OSError):
                    print("  连接断开"); break

                # 帧：上一帧未 ACK 且未超时 0.5s 就等（流控，不让 TCP 积压）
                waiting = self.pending_since is not None and (now - self.pending_since) < 0.5
                if self.pix_on and not waiting and (now - self.last_push) >= self.args.interval:
                    self.last_push = now
                    try:
                        self.push_frame()
                    except OSError as e:
                        print(f"  发送失败：{e}"); break

                # 兜底全量重推：静态画面完全不去重的话，一旦丢过一帧，
                # 屏幕上那一块就永远错了（device 只认自己收到的最后一帧）。
                if now - getattr(self, "_last_force", 0.0) > 5.0:
                    self._last_force = now
                    self.last_idx = None

                # META：2 秒一次
                if now - self.last_meta > 2.0:
                    self.last_meta = now
                    try:
                        self.send_all((f"META {self.dw} {self.dh} {self.vp.x} {self.vp.y} "
                                       f"{self.vp.z} {int(1/self.args.interval)}\n").encode())
                    except OSError:
                        break

                time.sleep(0.005)
        finally:
            # **所有退出路径**都要回收：以前只有正常 break 才 close，
            # 抛异常就漏 DC + socket；Source 的 COM 对象从来没人关过。
            dt = time.perf_counter() - t_start
            print(f"  结束：{dt:.1f}s  帧 {self.stats['sent']} 发 / {self.stats['skip']} 跳过  "
                  f"共 {self.stats['bytes']/1024:.1f}KB  "
                  f"({self.stats['bytes']/max(dt,0.01)/1024:.1f}KB/s)  按键 {self.nkey}")
            if self.cap is not None:
                try:
                    self.cap.close()
                except Exception:
                    pass
                self.cap = None
            if self.source is not None:
                try:
                    self.source.close()
                except Exception:
                    pass
            try:
                c.close()
            except OSError:
                pass


def serve(args) -> int:
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    # 先做一次独占 bind 探测：Windows 的 SO_REUSEADDR 允许第二个进程 bind 同一个端口，
    # 结果是两个服务端同时 LISTEN，设备连到哪个不确定，而你看的那个日志永远空白。
    probe = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    probe.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)
    try:
        probe.bind(("0.0.0.0", args.port))
    except OSError:
        probe.close()
        print(f"端口 {args.port} 已被占用 —— 先关掉那个服务端，或换 --port。")
        return 2
    finally:
        probe.close()

    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("0.0.0.0", args.port))
    srv.listen(4)
    dw, dh, scale = dpi_aware()
    print(f"Mirage 服务 端口 {args.port}  token ******  桌面 {dw}x{dh} 缩放 {scale}%")
    print(f"设备端：host <本机IP> {args.port} / token <见设备 NVS> / conn"
          f"  （token 明文见启动参数，这里不打印）")
    for host in _local_ips():
        print(f"  本机 IP: {host}")
    while True:
        try:
            conn, addr = srv.accept()
        except KeyboardInterrupt:
            print("\n退出")
            return 0
        threading.Thread(target=_run_session, args=(conn, addr, args), daemon=True).start()


def _run_session(conn, addr, args):
    try:
        Session(conn, addr, args).run()
    except Exception as e:                              # 单连接崩了别带走服务
        print(f"  会话异常：{type(e).__name__}: {e}")


def _local_ips() -> list[str]:
    out = []
    try:
        for info in socket.getaddrinfo(socket.gethostname(), None, socket.AF_INET):
            ip = info[4][0]
            if not ip.startswith("127.") and ip not in out:
                out.append(ip)
    except OSError:
        pass
    return out


def main() -> int:
    ap = argparse.ArgumentParser(description="Mirage cloud desktop relay for Cardputer")
    ap.add_argument("--probe", action="store_true", help="只抓几帧测数据，不联网")
    ap.add_argument("--x", type=int, default=None)
    ap.add_argument("--y", type=int, default=None)
    ap.add_argument("--z", type=int, default=2, help="缩放档 1/2/4")
    ap.add_argument("--w", type=int, default=VIEW_W)
    ap.add_argument("--h", type=int, default=VIEW_H)
    ap.add_argument("--frames", type=int, default=30)
    ap.add_argument("--out", default="")
    ap.add_argument("--token", default="mirage")
    ap.add_argument("--port", type=int, default=2324)
    ap.add_argument("--interval", type=float, default=0.1, help="帧间隔秒，0.1 = 10fps 上限")
    args = ap.parse_args()

    if args.probe:
        return probe(args)
    return serve(args)


if __name__ == "__main__":
    raise SystemExit(main())
