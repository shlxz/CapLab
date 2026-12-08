#!/usr/bin/env python3
"""生成 WebBurner / M5Burner 上架封面（1600x900, 16:9）。

素材全部来自真机截图（tools/dev.py snap 抓的帧缓冲），不是渲染图 ——
审核和用户看到的都是实际界面，不会出现"图比固件好看"的落差。
"""
import os
import sys

from PIL import Image, ImageDraw, ImageFilter, ImageFont

W, H = 1600, 900
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SHOTS = os.path.join(ROOT, "shot2", "regress")

BG = (10, 14, 19)
ACCENT = (53, 208, 186)
BLUE = (78, 168, 255)
TEXT = (232, 240, 248)
MUTED = (132, 148, 164)
DIM = (58, 72, 88)

FONT_DIR = "C:/Windows/Fonts"


def font(name, size):
    for cand in (name, "arialbd.ttf", "arial.ttf"):
        p = os.path.join(FONT_DIR, cand)
        if os.path.exists(p):
            try:
                return ImageFont.truetype(p, size)
            except OSError:
                continue
    return ImageFont.load_default()


def gradient():
    """深色径向底：中心偏右上亮一点，四周压黑，像背光打在设备上。"""
    img = Image.new("RGB", (W, H), BG)
    px = img.load()
    cx, cy, radius = W * 0.66, H * 0.42, W * 0.78
    for y in range(0, H, 2):
        for x in range(0, W, 2):
            d = ((x - cx) ** 2 + (y - cy) ** 2) ** 0.5 / radius
            k = max(0.0, 1.0 - d) ** 2
            r = int(BG[0] + 18 * k + 6 * k)
            g = int(BG[1] + 34 * k + 12 * k)
            b = int(BG[2] + 40 * k + 18 * k)
            c = (min(r, 46), min(g, 70), min(b, 86))
            for dy in (0, 1):
                for dx in (0, 1):
                    if x + dx < W and y + dy < H:
                        px[x + dx, y + dy] = c
    return img


def grid(img):
    d = ImageDraw.Draw(img, "RGBA")
    for x in range(0, W, 40):
        d.line([(x, 0), (x, H)], fill=(255, 255, 255, 6), width=1)
    for y in range(0, H, 40):
        d.line([(0, y), (W, y)], fill=(255, 255, 255, 6), width=1)
    return img


def screen(path, size, radius=10, border=(58, 72, 88)):
    """把 240x135 的截图放大并加设备边框 + 外发光。"""
    im = Image.open(path).convert("RGB").resize(size, Image.LANCZOS)

    pad = 2
    frame = Image.new("RGB", (size[0] + pad * 2, size[1] + pad * 2), (28, 36, 46))
    frame.paste(im, (pad, pad))

    mask = Image.new("L", frame.size, 0)
    ImageDraw.Draw(mask).rounded_rectangle([0, 0, frame.size[0] - 1, frame.size[1] - 1],
                                           radius=radius, fill=255)
    return frame, mask


def main():
    arg = sys.argv[1] if len(sys.argv) > 1 else "2.0.1"
    if arg.endswith(".png"):
        out = arg
    else:
        out = os.path.join(ROOT, "release", arg, f"CapLab-{arg}-cover.png")

    img = grid(gradient())
    d = ImageDraw.Draw(img)

    # ── 左侧文字 ───────────────────────────────────────
    d.text((100, 78), "M5STACK  ·  CARDPUTER ADV  ·  ESP32-S3", font=font("arialbd.ttf", 22),
           fill=MUTED)

    d.text((96, 140), "CAP LAB", font=font("arialbd.ttf", 118), fill=TEXT)
    d.text((100, 268), "2.0", font=font("arialbd.ttf", 88), fill=ACCENT)
    d.text((240, 306), "UNIT TOOLKIT", font=font("arialbd.ttf", 40), fill=TEXT)

    d.line([(100, 420), (560, 420)], fill=ACCENT, width=3)

    rows = [
        ("Sub-GHz", "capture / replay / spectrum", ACCENT),
        ("NFC", "read / clone / emulate", BLUE),
        ("Units", "ENV III · Laser ToF · IR", (255, 180, 84)),
    ]
    for i, (k, v, c) in enumerate(rows):
        y = 452 + i * 62
        d.rounded_rectangle([100, y + 8, 108, y + 34], radius=3, fill=c)
        d.text((126, y + 4), k, font=font("arialbd.ttf", 34), fill=c)
        d.text((126 + d.textlength(k, font=font("arialbd.ttf", 34)) + 18, y + 10), v,
               font=font("arial.ttf", 27), fill=MUTED)

    d.text((100, 690), "Cardputer ADV + Cap CC1101 (U219)", font=font("arial.ttf", 25),
           fill=DIM)
    d.text((100, 730), "Bilingual  ·  Keyboard-first  ·  Live unit readout",
           font=font("arial.ttf", 25), fill=DIM)
    d.text((100, 806), "github.com/shlxz/CapLab", font=font("arialbd.ttf", 28), fill=MUTED)

    # ── 右侧设备截图 ────────────────────────────────────
    main_shot = os.path.join(SHOTS, "dash.png")
    if not os.path.exists(main_shot):
        main_shot = os.path.join(SHOTS, "home.png")

    size = (790, 444)
    frame, mask = screen(main_shot, size, radius=12)

    # 外发光：先画一层模糊的亮色块
    glow = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    gd = ImageDraw.Draw(glow)
    gx, gy = 782, 206
    gd.rounded_rectangle([gx - 18, gy - 18, gx + size[0] + 22, gy + size[1] + 22],
                         radius=26, fill=(53, 208, 186, 46))
    glow = glow.filter(ImageFilter.GaussianBlur(22))
    img = Image.alpha_composite(img.convert("RGBA"), glow).convert("RGB")

    img.paste(frame, (gx, gy), mask)
    d = ImageDraw.Draw(img)
    d.rounded_rectangle([gx, gy, gx + frame.size[0] - 1, gy + frame.size[1] - 1],
                        radius=12, outline=(72, 92, 110), width=2)

    # 右下角再叠一张小图。用九格桌面而不是频谱页：频谱在无信号时基本是空的，
    # 桌面一眼就能看出"这是九宫格工具箱"。
    sub_path = os.path.join(SHOTS, "home.png")
    if os.path.exists(sub_path):
        ssize = (372, 209)
        sframe, smask = screen(sub_path, ssize, radius=8)
        sx, sy = 1156, 668
        shadow = Image.new("RGBA", (W, H), (0, 0, 0, 0))
        ImageDraw.Draw(shadow).rounded_rectangle(
            [sx + 6, sy + 10, sx + ssize[0] + 14, sy + ssize[1] + 18],
            radius=10, fill=(0, 0, 0, 150))
        shadow = shadow.filter(ImageFilter.GaussianBlur(12))
        img = Image.alpha_composite(img.convert("RGBA"), shadow).convert("RGB")
        img.paste(sframe, (sx, sy), smask)
        d = ImageDraw.Draw(img)
        d.rounded_rectangle([sx, sy, sx + sframe.size[0] - 1, sy + sframe.size[1] - 1],
                            radius=8, outline=(72, 92, 110), width=2)

    # 顶部一条品牌色
    d.rectangle([0, 0, W, 5], fill=ACCENT)

    os.makedirs(os.path.dirname(out), exist_ok=True)
    img.save(out, "PNG", optimize=True)
    print(f"wrote {out}  {img.size[0]}x{img.size[1]}  {os.path.getsize(out)//1024} KB")


if __name__ == "__main__":
    main()
