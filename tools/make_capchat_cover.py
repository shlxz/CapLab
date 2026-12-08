#!/usr/bin/env python3
"""生成 CapChat 上架封面（1600x900，16:9）。

素材全部来自真机截图（tools/dev.py snap 抓的帧缓冲），不是渲染图 ——
审核和用户看到的都是实际界面，不会出现「图比固件好看」的落差。

用法: python tools/make_capchat_cover.py 0.3.4
素材: release/capchat-<版本>/shots/{chat,ime,help}.png
"""
import os
import sys

from PIL import Image, ImageDraw, ImageFilter, ImageFont

W, H = 1600, 900
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

BG = (10, 14, 19)
ACCENT = (53, 208, 186)
BLUE = (78, 168, 255)
AMBER = (255, 180, 84)
TEXT = (232, 240, 248)
MUTED = (132, 148, 164)
DIM = (58, 72, 88)

FONT_DIR = "C:/Windows/Fonts"


def font_cjk(size, bold=False):
    """中英混排要用带汉字的字体：Arial 里没有 CJK，`你好` 会画成两个方块。"""
    for cand in (("msyhbd.ttc", "msyh.ttc") if bold else ("msyh.ttc", "simhei.ttf")):
        p = os.path.join(FONT_DIR, cand)
        if os.path.exists(p):
            try:
                return ImageFont.truetype(p, size, index=0)
            except OSError:
                continue
    return font("arial.ttf", size)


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
    """深色径向底：中心偏右上，像背光打在设备上。"""
    img = Image.new("RGB", (W, H), BG)
    px = img.load()
    cx, cy, radius = W * 0.66, H * 0.42, W * 0.78
    for y in range(0, H, 2):
        for x in range(0, W, 2):
            d = ((x - cx) ** 2 + (y - cy) ** 2) ** 0.5 / radius
            k = max(0.0, 1.0 - d) ** 2
            c = (min(int(BG[0] + 24 * k), 46), min(int(BG[1] + 46 * k), 70),
                 min(int(BG[2] + 58 * k), 86))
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


def screen(path, size, radius=10):
    im = Image.open(path).convert("RGB").resize(size, Image.LANCZOS)
    pad = 2
    frame = Image.new("RGB", (size[0] + pad * 2, size[1] + pad * 2), (28, 36, 46))
    frame.paste(im, (pad, pad))
    mask = Image.new("L", frame.size, 0)
    ImageDraw.Draw(mask).rounded_rectangle(
        [0, 0, frame.size[0] - 1, frame.size[1] - 1], radius=radius, fill=255)
    return frame, mask


def paste_screen(img, path, xy, size, radius=12, glow=None):
    frame, mask = screen(path, size, radius)
    if glow:
        g = Image.new("RGBA", (W, H), (0, 0, 0, 0))
        ImageDraw.Draw(g).rounded_rectangle(
            [xy[0] - 18, xy[1] - 18, xy[0] + size[0] + 22, xy[1] + size[1] + 22],
            radius=26, fill=glow)
        g = g.filter(ImageFilter.GaussianBlur(22))
        img = Image.alpha_composite(img.convert("RGBA"), g).convert("RGB")
    img.paste(frame, xy, mask)
    d = ImageDraw.Draw(img)
    d.rounded_rectangle([xy[0], xy[1], xy[0] + frame.size[0] - 1,
                         xy[1] + frame.size[1] - 1],
                        radius=radius, outline=(72, 92, 110), width=2)
    return img


def main():
    ver = sys.argv[1] if len(sys.argv) > 1 else "0.3.4"
    rel = os.path.join(ROOT, "release", f"capchat-{ver}")
    shots = os.path.join(rel, "shots")
    out = os.path.join(rel, f"CapChat-{ver}-cover.png")

    img = grid(gradient())
    d = ImageDraw.Draw(img)

    # ── 左侧文字 ───────────────────────────────────────
    d.text((100, 74), "M5STACK  ·  CARDPUTER ADV  ·  ESP32-S3",
           font=font("arialbd.ttf", 22), fill=MUTED)

    # 字标：CAP 白 + CHAT 青，x 按实际字宽递推。
    # 以前把第二段写死在 x=300，而 118px 的 "CAP" 实测宽 249（到 x=345），
    # 于是 P 和 C 压在一起。改成量宽 + 单基线锚点，字号随便调都不会再撞。
    tsize = 106
    baseline_y = 243
    tmax = 660
    for _ in range(24):
        ftitle = font("arialbd.ttf", tsize)
        if (96 + ftitle.getlength("CAPCHAT")) <= tmax or tsize <= 60:
            break
        tsize -= 2
    x_cap = 96
    x_chat = x_cap + ftitle.getlength("CAP")
    d.text((x_cap, baseline_y), "CAP", font=ftitle, fill=TEXT, anchor="ls")
    d.text((x_chat, baseline_y), "CHAT", font=ftitle, fill=ACCENT, anchor="ls")
    d.text((100, 262), "v" + ver, font=font("arialbd.ttf", 64), fill=ACCENT)
    d.text((100, 336), "AI CHAT ON YOUR PALM",
           font=font("arialbd.ttf", 36), fill=TEXT)

    d.line([(100, 408), (560, 408)], fill=ACCENT, width=3)

    rows = [
        ("Pinyin", "type nihao → 你好, offline dict", ACCENT),
        ("Any API", "OpenAI-compatible, DeepSeek & more", BLUE),
        ("On device", "Wi-Fi + key setup, no PC needed", AMBER),
    ]
    for i, (k, v, c) in enumerate(rows):
        y = 432 + i * 58
        d.rounded_rectangle([100, y + 8, 108, y + 34], radius=3, fill=c)
        d.text((126, y + 4), k, font=font("arialbd.ttf", 32), fill=c)
        d.text((126 + d.textlength(k, font=font("arialbd.ttf", 32)) + 16, y + 9), v,
               font=font_cjk(24), fill=MUTED)

    d.text((100, 640), "Streaming replies · Bilingual UI (中文 / English)",
           font=font_cjk(24), fill=DIM)
    d.text((100, 678), "3-page help · Keyboard-only · no PC in the loop",
           font=font_cjk(24), fill=DIM)
    d.text((100, 724), "Screens are real device captures", font=font("arialbd.ttf", 26),
           fill=MUTED)

    # ── 右侧：主图聊天页 + 副图输入法 ────────────────────
    main_shot = os.path.join(shots, "chat.png")
    img = paste_screen(img, main_shot, (782, 196), (790, 444), radius=12,
                       glow=(53, 208, 186, 46))

    sub = os.path.join(shots, "ime.png")
    if os.path.exists(sub):
        ssize = (372, 209)
        sx, sy = 1146, 670
        shadow = Image.new("RGBA", (W, H), (0, 0, 0, 0))
        ImageDraw.Draw(shadow).rounded_rectangle(
            [sx + 6, sy + 10, sx + ssize[0] + 14, sy + ssize[1] + 18],
            radius=10, fill=(0, 0, 0, 150))
        shadow = shadow.filter(ImageFilter.GaussianBlur(12))
        img = Image.alpha_composite(img.convert("RGBA"), shadow).convert("RGB")
        img = paste_screen(img, sub, (sx, sy), ssize, radius=8)

    d = ImageDraw.Draw(img)
    d.rectangle([0, 0, W, 5], fill=ACCENT)

    img.save(out, "PNG", optimize=True)
    print(f"wrote {out}  {img.size[0]}x{img.size[1]}  {os.path.getsize(out) // 1024} KB")


if __name__ == "__main__":
    main()
