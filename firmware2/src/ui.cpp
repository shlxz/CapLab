#include "ui.h"
#include "i18n.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

namespace ui {

M5Canvas canvas(&M5.Display);

static char s_toast[80];
static uint16_t s_toastCol = cfg::ACCENT;
static uint32_t s_toastUntil = 0;

// 所有中文走同一个字库，避免每处重复 setFont 后忘了切回来
const lgfx::IFont* cnFont() { return &fonts::efontCN_12; }

// ── 颜色工具 ────────────────────────────────────────────
// RGB565 分量各缩一下，就得到了「同色但更暗」的面板/柱体暗部。
// 比再塞十几个中间色常量好维护，也不会因为改主色而漏改。
uint16_t shade(uint16_t c, uint8_t pct) {
    if (pct >= 100) return c;
    int r = (c >> 11) & 0x1F;
    int g = (c >> 5) & 0x3F;
    int b = c & 0x1F;
    r = r * pct / 100;
    g = g * pct / 100;
    b = b * pct / 100;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

uint16_t mix(uint16_t a, uint16_t b, uint8_t pct) {
    if (pct >= 100) return b;
    int ar = (a >> 11) & 0x1F, ag = (a >> 5) & 0x3F, ab = a & 0x1F;
    int br = (b >> 11) & 0x1F, bg = (b >> 5) & 0x3F, bb = b & 0x1F;
    int r = ar + (br - ar) * pct / 100;
    int g = ag + (bg - ag) * pct / 100;
    int bl = ab + (bb - ab) * pct / 100;
    return (uint16_t)((r << 11) | (g << 5) | bl);
}

void cn(int x, int y, uint16_t col, const char* s) {
    canvas.setFont(&fonts::efontCN_12);
    canvas.setTextColor(col);
    canvas.drawString(s, x, y);
}

void cnf(int x, int y, uint16_t col, const char* fmt, ...) {
    char b[128];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    cn(x, y, col, b);
}

void cnBig(int x, int y, uint16_t col, const char* s) {
    canvas.setFont(&fonts::efontCN_16);
    canvas.setTextColor(col);
    canvas.drawString(s, x, y);
}

int cnWidth(const char* s) {
    canvas.setFont(&fonts::efontCN_12);
    return canvas.textWidth(s);
}

void small(int x, int y, uint16_t col, const char* s) {
    canvas.setFont(&fonts::efontCN_10);
    canvas.setTextColor(col);
    canvas.drawString(s, x, y);
}

int smallWidth(const char* s) {
    canvas.setFont(&fonts::efontCN_10);
    return canvas.textWidth(s);
}

static void fitDraw(const lgfx::IFont* f, int x, int y, int maxW, uint16_t col, const char* s) {
    if (!s || !*s) return;
    canvas.setFont(f);
    if (canvas.textWidth(s) <= maxW) {
        canvas.setTextColor(col);
        canvas.drawString(s, x, y);
        return;
    }
    char buf[64];
    size_t n = strlen(s);
    if (n >= sizeof(buf)) n = sizeof(buf) - 1;
    memcpy(buf, s, n);
    buf[n] = 0;
    while (n > 0) {
        buf[--n] = 0;
        char probe[70];
        snprintf(probe, sizeof(probe), "%s..", buf);
        if (canvas.textWidth(probe) <= maxW) {
            canvas.setTextColor(col);
            canvas.drawString(probe, x, y);
            return;
        }
    }
}

void smallFit(int x, int y, int maxW, uint16_t col, const char* s) {
    fitDraw(&fonts::efontCN_10, x, y, maxW, col, s);
}

void cnFit(int x, int y, int maxW, uint16_t col, const char* s) {
    fitDraw(&fonts::efontCN_12, x, y, maxW, col, s);
}

bool begin() {
    // Cardputer-Adv 是 ESP32-S3FN8：8MB flash / 无 PSRAM，
    // 240x135x16bpp = 64.8KB 直接走内部 RAM，够用且更快
    canvas.setPsram(false);
    canvas.setColorDepth(16);
    if (!canvas.createSprite(cfg::W, cfg::H)) return false;
    canvas.setTextDatum(textdatum_t::top_left);
    canvas.setTextWrap(false);
    canvas.fillScreen(cfg::BG);
    return true;
}

void commit() { canvas.pushSprite(0, 0); }

void clear(uint16_t c) { canvas.fillScreen(c); }

void setFont(const lgfx::IFont* f) { canvas.setFont(f); }

void text(int x, int y, uint16_t col, const char* s) {
    canvas.setTextColor(col);
    canvas.drawString(s, x, y);
}

void textf(int x, int y, uint16_t col, const char* fmt, ...) {
    char b[96];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    canvas.setTextColor(col);
    canvas.drawString(b, x, y);
}

void textRight(int xRight, int y, uint16_t col, const char* s) {
    canvas.setTextColor(col);
    canvas.drawString(s, xRight - canvas.textWidth(s), y);
}

void textfRight(int xRight, int y, uint16_t col, const char* fmt, ...) {
    char b[96];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    textRight(xRight, y, col, b);
}

int width(const char* s) {
    // 必须按“当前字体”量宽：之前这里强制切到 Font0，导致调用方拿到的是
    // 小字宽度，单位就被画到数字身上（测距页 2460 和 mm 重叠就是这个原因）。
    return canvas.textWidth(s);
}

void fill(int x, int y, int w, int h, uint16_t col) { canvas.fillRect(x, y, w, h, col); }

void panel(int x, int y, int w, int h, uint16_t fillCol, uint16_t border, int radius) {
    canvas.fillRoundRect(x, y, w, h, radius, fillCol);
    if (border != fillCol) canvas.drawRoundRect(x, y, w, h, radius, border);
}

void chip(int x, int y, int w, int h, bool on, const char* label) {
    if (on) {
        canvas.fillRoundRect(x, y, w, h, 3, cfg::ACCENT);
    } else {
        canvas.fillRoundRect(x, y, w, h, 3, cfg::SURFACE);
        canvas.drawRoundRect(x, y, w, h, 3, cfg::LINE);
    }
    canvas.setFont(&fonts::Font0);
    int tw = canvas.textWidth(label);
    canvas.setTextColor(on ? cfg::INK : cfg::MUTED);
    canvas.drawString(label, x + (w - tw) / 2, y + (h - 8) / 2);
}

void dot(int x, int y, int r, uint16_t col) { canvas.fillCircle(x, y, r, col); }

void bar(int x, int y, int w, int h, int pct, uint16_t col) {
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    const int r = h / 2;
    canvas.fillRoundRect(x, y, w, h, r, cfg::TRACK);
    if (!pct) return;
    int fw = (int)((long)w * pct / 100);
    if (fw < h) fw = h;          // 太短留个圆头，不然成一根细线
    if (fw > w) fw = w;
    canvas.fillRoundRect(x, y, fw, h, r, col);
}

void barTicks(int x, int y, int w, int h, int n, uint16_t col) {
    if (n < 2) return;
    for (int i = 1; i < n; ++i) {
        const int tx = x + (int)((long)w * i / n);
        canvas.drawFastVLine(tx, y + h - 3, 3, col);
    }
}

// ── 键帽 ────────────────────────────────────────────────
static constexpr int KC_H = 13;

int keyW(const char* key) {
    canvas.setFont(&fonts::efontCN_12);
    return canvas.textWidth(key) + 8;
}

void keyCap(int x, int y, const char* key, uint16_t keyCol) {
    const int w = keyW(key);
    canvas.fillRoundRect(x, y, w, KC_H, 3, cfg::SURFACE2);
    canvas.drawRoundRect(x, y, w, KC_H, 3, shade(keyCol, 55));
    canvas.setFont(&fonts::efontCN_12);
    canvas.setTextColor(keyCol);
    canvas.drawString(key, x + 4, y);
}

// ── 提示条：把 "ENTER 打开  1-9 直选" 自动排成键帽 + 说明 ──
//
// 文案表里一直是「键名 空格 说明，两两之间用两个以上空格分隔」这个格式，
// 所以这里直接解析，不用改 i18n 表，也不用每个 App 手写结构体。
namespace {

struct Seg {
    char key[12];
    char desc[52];
    bool hasKey;
};

// 长键名放前面：匹配采用「前缀 + 后面是空格或结尾」，
// 顺序其实不影响正确性，但先试长的少走几轮。
const char* const kKeys[] = {
    "ENTER", "SPACE", "空格", "DEL", "1-9", "1-6", "1-4", "1-3",
    "< >", "; .", ", /", "H", "G", "R", "C", "S", "L", "B", "D",
    "E", "T", "U", "N", "K",
};

// 按「两个以上空格」切段，返回段数
int splitSegs(const char* s, const char** beg, int* len, int maxN) {
    int n = 0;
    const char* p = s;
    while (*p && n < maxN) {
        while (*p == ' ') ++p;
        if (!*p) break;
        const char* st = p;
        while (*p && !(*p == ' ' && *(p + 1) == ' ')) ++p;
        const char* en = p;
        while (en > st && en[-1] == ' ') --en;
        beg[n] = st;
        len[n] = (int)(en - st);
        ++n;
        while (*p == ' ') ++p;
    }
    return n;
}

void parseSeg(const char* st, int len, Seg& out) {
    out.hasKey = false;
    out.key[0] = 0;
    out.desc[0] = 0;

    for (const char* k : kKeys) {
        const int kl = (int)strlen(k);
        if (kl > len) continue;
        if (memcmp(st, k, kl) != 0) continue;
        if (st[kl] != ' ' && st[kl] != 0) continue;
        memcpy(out.key, k, kl);
        out.key[kl] = 0;
        out.hasKey = true;
        int d = kl;
        while (d < len && st[d] == ' ') ++d;
        int dn = len - d;
        if (dn < 0) dn = 0;
        if (dn > (int)sizeof(out.desc) - 1) dn = (int)sizeof(out.desc) - 1;
        memcpy(out.desc, st + d, dn);
        out.desc[dn] = 0;
        return;
    }
    int dn = len;
    if (dn > (int)sizeof(out.desc) - 1) dn = (int)sizeof(out.desc) - 1;
    memcpy(out.desc, st, dn);
    out.desc[dn] = 0;
}

int prefWidth(const Seg& s) {
    int w = 0;
    if (s.hasKey) w += keyW(s.key) + 3;
    canvas.setFont(&fonts::efontCN_12);
    w += canvas.textWidth(s.desc);
    return w;
}

void drawSeg(int x, int y, const Seg& s) {
    int dx = x;
    if (s.hasKey) {
        keyCap(x, y - 1, s.key);
        dx += keyW(s.key) + 3;
    }
    canvas.setFont(&fonts::efontCN_12);
    canvas.setTextColor(cfg::MUTED);
    canvas.drawString(s.desc, dx, y);
}

}  // namespace

void hint(const char* s) {
    canvas.fillRect(0, cfg::HINT_Y, cfg::W, cfg::HINT_H, cfg::SURFACE);
    canvas.drawFastHLine(0, cfg::HINT_Y, cfg::W, cfg::LINE);
    if (!s || !*s) return;

    const char* beg[8];
    int len[8];
    const int n = splitSegs(s, beg, len, 8);
    Seg seg[8];
    int w[8];
    for (int i = 0; i < n; ++i) {
        parseSeg(beg[i], len[i], seg[i]);
        w[i] = prefWidth(seg[i]);
    }

    const int x0 = 5, gap = 8, xr = cfg::W - 5;
    const int y = cfg::HINT_Y + 3;

    // 放不下就丢尾项：宁可少显示一条，也不要糊成一团
    int total = 0;
    int keep = 0;
    for (int i = 0; i < n; ++i) {
        const int add = w[i] + (keep ? gap : 0);
        if (total + add > xr - x0) break;
        total += add;
        ++keep;
    }
    if (!keep) return;

    int x = x0;
    for (int i = 0; i < keep; ++i) {
        drawSeg(x, y, seg[i]);
        x += w[i] + gap;
    }
}

void hintPair(const char* left, const char* right) {
    // 两段用四个空格拼起来，交给 hint() 统一排版 ——
    // 这样右边那条也会变成键帽，不会像原来那样纯文本贴在角落。
    char buf[128];
    snprintf(buf, sizeof(buf), "%s    %s", left ? left : "", right ? right : "");
    hint(buf);
}

// ── 状态条 ──────────────────────────────────────────────
void statusBar(const char* mode, const char* mid, bool ccOk, bool nfcOk, int bat) {
    canvas.fillRect(0, 0, cfg::W, cfg::STATUS_H, cfg::SURFACE);
    canvas.drawFastHLine(0, cfg::STATUS_H - 1, cfg::W, cfg::LINE);

    // 语言徽标从状态条里撤了：界面本身是中文就是中文，是英文就是英文，
    // 「中」这个字纯属占地方。要确认按键就去看帮助页。
    canvas.fillRoundRect(4, 3, 2, 10, 1, cfg::ACCENT);
    cn(10, 2, cfg::TEXT, mode);
    int x = 10 + cnWidth(mode) + 8;

    // ── 右侧：从右边缘往回排，每段先量宽再落位 ──
    char b[8];
    if (bat < 0) bat = 0;
    snprintf(b, sizeof(b), "%d%%", bat);
    canvas.setFont(&fonts::efontCN_12);
    const int bw = canvas.textWidth(b);

    int rx = cfg::W - 6;
    rx -= bw;
    {
        const int gy = 4;
        const uint16_t bc = bat > 50 ? cfg::OK : (bat > 20 ? cfg::WARN : cfg::DANGER);
        canvas.setTextColor(bc);
        canvas.drawString(b, rx, 2);
        rx -= 3 + 13;                     // 电池外壳 13 宽
        canvas.drawRoundRect(rx, gy, 13, 7, 2, cfg::DIM);
        canvas.fillRect(rx + 13, gy + 2, 2, 3, cfg::DIM);
        int fw = (11 * bat) / 100;
        if (fw < 1) fw = 1;
        if (fw > 11) fw = 11;
        canvas.fillRect(rx + 1, gy + 1, fw, 5, bc);
        rx -= 9;
    }

    // CC / NFC：小圆点 + 10px 标签，比原来两颗同样的文字干净
    canvas.setFont(&fonts::efontCN_10);
    {
        const int w = canvas.textWidth("NFC");
        rx -= w + 6;
        canvas.setTextColor(cfg::MUTED);
        canvas.drawString("NFC", rx + 6, 4);
        dot(rx, 10, 2, nfcOk ? cfg::OK : cfg::DIM);
        rx -= 9;
    }
    {
        const int w = canvas.textWidth("CC");
        rx -= w + 6;
        canvas.setTextColor(cfg::MUTED);
        canvas.drawString("CC", rx + 6, 4);
        dot(rx, 10, 2, ccOk ? cfg::OK : cfg::DANGER);
        rx -= 8;
    }

    // 副标题：夹在标题和右侧状态之间，放不下就裁
    if (mid && *mid) {
        const int maxW = rx - x;
        if (maxW > 24) fitDraw(&fonts::efontCN_12, x, 2, maxW, cfg::MUTED, mid);
    }
}

void toast(const char* msg, uint16_t col) {
    strncpy(s_toast, msg, sizeof(s_toast) - 1);
    s_toast[sizeof(s_toast) - 1] = 0;
    s_toastCol = col;
    s_toastUntil = millis() + 1800;
}

void drawToast(uint32_t now) {
    if (!s_toast[0] || (int32_t)(now - s_toastUntil) > 0) return;
    canvas.setFont(&fonts::efontCN_12);
    // toast 压到底部提示条上，而不是往上挪 28 px：上面那条位置正好盖住
    // 最后一屏内容（设置页第 6 行「恢复出厂」、诊断末行），而确认类 toast
    // 恰恰是在这些行上触发的 —— 挡住正在操作的那一项最要命。
    // 整条压满宽度：只画一个小圆角框的话，提示条左右两侧的半个键帽会从旁边
    // 露出来，看着像没画完。
    const int y = cfg::H - 24;
    canvas.fillRect(0, y, cfg::W, 24, cfg::SURFACE2);
    canvas.drawFastHLine(0, y, cfg::W, s_toastCol);

    int tw = canvas.textWidth(s_toast);
    canvas.setTextColor(s_toastCol);
    canvas.drawString(s_toast, (cfg::W - tw) / 2, y + 6);
}

const uint8_t* framebuffer(size_t& bytes) {
    bytes = (size_t)cfg::W * cfg::H * 2;
    return (const uint8_t*)canvas.getBuffer();
}

}  // namespace ui
