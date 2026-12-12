"""生成 12x12 GB2312 点阵字库，并做「按 240 宽重排版」的效果预览。

为什么要有字库：Mirage 的新形态不是把桌面像素搬下来，而是把窗口里的**文字**
取出来，按 240 宽重新排版。这样一屏能读 200 个汉字，还能滚动读完一整篇——
像素窄窗（240x96 只占桌面 1/86）做不到这件事。

字库存放：每字 12 行 x 12 bit，按 2 字节/行对齐 = 24 字节，**GB2312 全区间**
（区 0xA1-0xF7，位 0xA1-0xFE）线性排列，index = (qu-0xA1)*94 + (wei-0xA1)。
共 87*94 = 8178 槽 x 24B ≈ 192 KB。

为什么必须含符号区：只做汉字区时「。，、？！：；（）《》」全部落空 ——
屏幕上标点位置是空白，整段中文读起来断句全错。
"""
from __future__ import annotations

import argparse
import os
import sys

from PIL import Image, ImageDraw, ImageFont

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)

CELL = 12
ROW_BYTES = 2          # 12 bit -> 2 字节
FONT = "C:/Windows/Fonts/simsun.ttc"
THRESHOLD = 108


def char_bitmap(ch: str, font) -> bytes:
    img = Image.new("L", (CELL, CELL), 0)
    ImageDraw.Draw(img).text((0, 0), ch, font=font, fill=255)
    px = img.load()
    out = bytearray()
    for y in range(CELL):
        v = 0
        for x in range(CELL):
            if px[x, y] >= THRESHOLD:
                v |= 1 << (CELL - 1 - x)
        out.append((v >> 8) & 0xFF)
        out.append(v & 0xFF)
    return bytes(out)


def build() -> bytes:
    font = ImageFont.truetype(FONT, CELL)
    buf = bytearray()
    missing = 0
    for qu in range(0xA1, 0xF8):   # 含符号区 1-9（全角标点、序号、全角 ASCII）
        for wei in range(0xA1, 0xFF):
            try:
                ch = bytes([qu, wei]).decode("gb2312")
            except UnicodeDecodeError:
                buf += b"\x00" * (CELL * ROW_BYTES)
                missing += 1
                continue
            buf += char_bitmap(ch, font)
    print(f"  生成 {len(buf)} B（{len(buf)//24} 槽，空槽 {missing}）")
    return bytes(buf)


def reflow(lines: list[str], cols: int = 20) -> list[str]:
    """把 UIA 切碎的片段重新拼成可读的行。

    UIA 会把「编辑(」/「E」/「)」切成三个节点，原样排版就变成三行一个字符。
    规则：短片段（<=7 字）当「流」连排，长片段（独立成句/段落）前后强制断行。
    单字符片段里凡是纯 ASCII 字母的（菜单快捷键 E/W/H），直接丢 —— 那是噪音。
    """
    out: list[str] = []
    cur = ""
    for s in lines:
        s = s.strip()
        if not s:
            continue
        if len(s) <= 2 and s.isascii() and s.isalpha():
            continue
        if len(s) <= 7:
            cur += s
            while len(cur) >= cols:
                out.append(cur[:cols])
                cur = cur[cols:]
        else:
            if cur:
                out.append(cur)
                cur = ""
            while len(s) > cols:
                out.append(s[:cols])
                s = s[cols:]
            out.append(s)
    if cur:
        out.append(cur)
    return out


def render(text_lines: list[str], w: int = 240, h: int = 96, scale: int = 3) -> Image.Image:
    """按 240 宽重排：端上就是这么做的 —— 每行 20 个 12px 汉字。"""
    font = ImageFont.truetype(FONT, CELL)
    img = Image.new("L", (w, h), 0)
    d = ImageDraw.Draw(img)
    y = 0
    for line in text_lines:
        if y + CELL > h:
            break
        for i, ch in enumerate(line):
            d.text((i * CELL, y), ch, font=font, fill=255)
        y += CELL + 1
    return img


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default="firmware10/src/hzk12.bin")
    ap.add_argument("--preview", default="")
    ap.add_argument("--text", default="")
    args = ap.parse_args()

    if args.text or args.preview:
        pass
    else:
        print("生成字库...")
        data = build()
        path = os.path.join(ROOT, args.out)
        with open(path, "wb") as f:
            f.write(data)
        print(f"  写入 {path}  ({os.path.getsize(path)/1024:.0f} KB)")
        return 0

    # 预览：--text "内容" 或 --uia 窗口标题片段
    sys.path.insert(0, HERE)
    lines: list[str] = []
    if args.text:
        lines = args.text.split("\\n")
    else:
        import ctypes
        import ctypes.wintypes as w
        from collections import Counter

        import mirage_uia as M

        M.ole32.CoInitializeEx(None, 0x2)
        u = M.UIA()
        EnumProc = ctypes.WINFUNCTYPE(ctypes.c_bool, w.HWND, w.LPARAM)
        cand: list[tuple[int, str]] = []

        def cb(h, _l):
            if M.user32.IsWindowVisible(h):
                n = M.user32.GetWindowTextLengthW(h)
                if n > 3:
                    b = ctypes.create_unicode_buffer(n + 1)
                    M.user32.GetWindowTextW(h, b, n + 1)
                    cand.append((int(h), b.value))
            return True

        M.user32.EnumWindows(EnumProc(cb), 0)
        tgt = [x for x in cand if args.preview in x[1]]
        if not tgt:
            print(f"没找到标题含 {args.preview!r} 的窗口")
            return 1
        hwnd, title = tgt[0]

        def prop_i4(el, pid):
            v = M.VARIANT()
            hr = M._mk(el, 10, ctypes.c_int, ctypes.POINTER(M.VARIANT))(el, pid, ctypes.byref(v))
            return v.i4() if hr == 0 and v.vt == 3 else -1

        el = u.from_handle(hwnd)
        for e in u.descendants(el, limit=3000):
            ct = prop_i4(e, 30003)
            nm = u.name_of(e).strip()
            if nm and ct in (50020, 50025):
                lines.append(nm)
            M._release(e)
        M._release(el)
        u.close()
        M.ole32.CoUninitialize()
        print(f"「{title}」取到 {len(lines)} 段文本")

    lines = reflow(lines)
    print(f"  重排后 {len(lines)} 行")
    img = render(lines)
    out = os.path.join(ROOT, args.preview_out if hasattr(args, "preview_out") else "temp/text_layout.png")
    big = img.resize((240 * 3, 96 * 3), Image.NEAREST).convert("RGB")
    big.save(out)
    print(f"  排版预览 {out}")
    # 统计一屏能放多少字
    n = sum(len(l) for l in lines)
    print(f"  文本共 {n} 字，一屏约 {20*7} 字（240/12 x 96/13），需 {max(1, n//140)} 屏")
    return 0


if __name__ == "__main__":
    sys.exit(main())
