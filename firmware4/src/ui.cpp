#include "ui.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

namespace ui {

M5Canvas canvas(&M5.Display);

static char     s_toast[80];
static uint16_t s_toastCol = cfg::ACCENT;
static uint32_t s_toastUntil = 0;

static int utf8Len(unsigned char c);   // 定义在后面，cn() 要先用到

// ── 绘制基础 ────────────────────────────────────────────
bool begin() {
    // Cardputer-Adv 是 ESP32-S3FN8：8MB flash / 无 PSRAM，
    // 240x135x16bpp = 64.8KB 直接走内部 RAM。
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

/* 逐字符绘制 —— 不要一条 drawString 画整串。
 *
 * efontCN_12 里 ASCII 和 CJK 的「声明宽度」与「字模实际宽度」不一致：
 * 整串交给 drawString 时，它按字体内部 advance 推进，而 "3秒" 这种
 * 「数字紧跟汉字」的组合会让 '秒' 压在 '3' 上，糊成一团（240x135 抓图实测，
 * 「abc中国」「中国abc」都不出问题，只有数字打头时出）。
 *
 * 这里自己按 textWidth() 累加 x —— 与 wrapInto/linesOf 折行用的是同一把尺子，
 * 所以排版和折行永远一致。代价是一屏几十次 drawString，可以忽略。 */
void cn(int x, int y, uint16_t col, const char* s) {
    if (!s) return;
    canvas.setFont(&fonts::efontCN_12);
    canvas.setTextColor(col);
    int cx = x;
    for (const char* p = s; *p;) {
        int n = utf8Len((unsigned char)*p);
        if (n < 1) n = 1;
        if (n > 4) n = 4;
        char one[8] = {0};
        memcpy(one, p, (size_t)n);
        canvas.drawString(one, cx, y);
        cx += canvas.textWidth(one);
        p += n;
    }
}

void cnf(int x, int y, uint16_t col, const char* fmt, ...) {
    char b[128];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    cn(x, y, col, b);
}

// **全项目只用 efontCN_12 一个字体**。
// efontCN_10 是 158KB 的全 CJK 点阵：一是它缺字（实测「开头」画成「开六」），
// 二是它和 12px 同时链接等于白占 158KB——分区只剩 5KB 时这 158KB 就是命。
// 中英混排用同一个字号，行距反而更统一。别再引 efontCN_10。
void small(int x, int y, uint16_t col, const char* s) {
    if (!s) return;
    cn(x, y, col, s);      // 同一个字体，同样要逐字符（见 cn 的注释）
}

int cnWidth(const char* s) {
    if (!s) return 0;
    canvas.setFont(&fonts::efontCN_12);
    return canvas.textWidth(s);
}

int smallWidth(const char* s) {
    if (!s) return 0;
    canvas.setFont(&fonts::efontCN_12);
    return canvas.textWidth(s);
}

void fill(int x, int y, int w, int h, uint16_t col) { canvas.fillRect(x, y, w, h, col); }

void panel(int x, int y, int w, int h, uint16_t fillCol, uint16_t border, int radius) {
    canvas.fillRoundRect(x, y, w, h, radius, fillCol);
    if (border != fillCol) canvas.drawRoundRect(x, y, w, h, radius, border);
}

void dot(int x, int y, int r, uint16_t col) { canvas.fillCircle(x, y, r, col); }

// ── UTF-8 ───────────────────────────────────────────────
// 一个汉字的 3 个字节必须在同一次落笔里，按字节截断就会画出半个字。
static int utf8Len(unsigned char c) {
    if (c < 0x80) return 1;
    if ((c & 0xE0) == 0xC0) return 2;
    if ((c & 0xF0) == 0xE0) return 3;
    if ((c & 0xF8) == 0xF0) return 4;
    return 1;   // 非法首字节：当单字节吞掉，绝不越界
}

// 取下一个完整字符并前移指针；序列被截断时按可用字节返回
static int takeChar(const char*& p, char* out) {
    const int n = utf8Len((unsigned char)*p);
    int avail = 0;
    for (int i = 0; i < n; ++i) {
        if (!p[i]) break;
        ++avail;
    }
    if (avail == 0) { out[0] = 0; return 0; }
    memcpy(out, p, avail);
    out[avail] = 0;
    p += avail;
    return avail;
}

void cnFit(int x, int y, int maxW, uint16_t col, const char* s) {
    if (!s || !*s) return;
    canvas.setFont(&fonts::efontCN_12);
    if (canvas.textWidth(s) <= maxW) {
        cn(x, y, col, s);
        return;
    }
    // 从尾部按「字符」回退（不是按字节），留两个点表示省略
    char buf[80];
    size_t n = strlen(s);
    if (n >= sizeof(buf) - 2) {
        n = sizeof(buf) - 3;
        while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80) --n;  // 别切在多字节中间
    }
    memcpy(buf, s, n);
    buf[n] = 0;
    while (n > 0) {
        --n;
        while (n > 0 && ((unsigned char)buf[n] & 0xC0) == 0x80) --n;
        buf[n] = 0;
        char probe[84];
        snprintf(probe, sizeof(probe), "%s..", buf);
        if (canvas.textWidth(probe) <= maxW) {
            cn(x, y, col, probe);
            return;
        }
    }
}

// ── 折行 ────────────────────────────────────────────────
// 行缓存 40 行 × 64 字节。一屏 6 行，留足余量给长回复，超出只保留最后 40 行。
//
// ROW_LEN 原来是 48：折行时先按「字节放不下」断行（li + n >= ROW_LEN - 1），
// 一个汉字 3 字节，48 字节只装得下 15 个字（180px），而 12px 字体在 224px 里
// 能排 18 个字 —— 每行白扔 3 个字，右侧永远空一条。改 64 后宽度说了算。
static const int ROW_CAP = 40;
static const int ROW_LEN = 64;
static char s_rows[ROW_CAP][ROW_LEN];

static int wrapInto(const char* s, int maxW) {
    canvas.setFont(&fonts::efontCN_12);
    int total = 0;
    char line[ROW_LEN];
    int li = 0;
    const char* p = s;
    char ch[8];

    while (*p) {
        if (*p == '\r') { ++p; continue; }
        if (*p == '\n') {
            ++p;
            line[li] = 0;
            strncpy(s_rows[total % ROW_CAP], line, ROW_LEN - 1);
            s_rows[total % ROW_CAP][ROW_LEN - 1] = 0;
            ++total;
            li = 0;
            continue;
        }
        const int n = takeChar(p, ch);
        if (n <= 0) break;

        // 行缓冲放不下：先收行
        if (li + n >= ROW_LEN - 1) {
            line[li] = 0;
            strncpy(s_rows[total % ROW_CAP], line, ROW_LEN - 1);
            s_rows[total % ROW_CAP][ROW_LEN - 1] = 0;
            ++total;
            li = 0;
        }
        memcpy(line + li, ch, n);
        li += n;
        line[li] = 0;

        if (canvas.textWidth(line) > maxW && li > n) {
            li -= n;
            line[li] = 0;
            strncpy(s_rows[total % ROW_CAP], line, ROW_LEN - 1);
            s_rows[total % ROW_CAP][ROW_LEN - 1] = 0;
            ++total;
            li = 0;
            memcpy(line, ch, n);
            li = n;
            line[li] = 0;
        }
    }
    if (li > 0) {
        line[li] = 0;
        strncpy(s_rows[total % ROW_CAP], line, ROW_LEN - 1);
        s_rows[total % ROW_CAP][ROW_LEN - 1] = 0;
        ++total;
    }
    return total;
}

int linesOf(const char* s, int maxW) {
    if (!s || !*s) return 0;
    return wrapInto(s, maxW);
}

int wrapRows(const char* s, int maxW, char (*out)[ROW_LEN], int maxRows) {
    if (!s || !*s || maxRows <= 0) return 0;
    const int total = wrapInto(s, maxW);
    if (!total) return 0;
    const int n = total < maxRows ? total : maxRows;
    const int first = total - n;      // 长文本只留最后几行
    for (int i = 0; i < n; ++i) {
        strncpy(out[i], s_rows[(first + i) % ROW_CAP], ROW_LEN - 1);
        out[i][ROW_LEN - 1] = 0;
    }
    return n;
}

int textBlock(int x, int y, int maxW, int maxLines, uint16_t col, const char* s) {
    if (!s || !*s || maxLines <= 0) return 0;
    const int total = wrapInto(s, maxW);
    if (!total) return 0;
    const int show = total < maxLines ? total : maxLines;
    const int first = total - show;

    canvas.setFont(&fonts::efontCN_12);
    canvas.setTextColor(col);
    for (int i = 0; i < show; ++i) {
        const char* r = s_rows[(first + i) % ROW_CAP];
        if (!*r) continue;
        cn(x, y + i * cfg::LINE_H, col, r);   // 正文混排最多，绝不能整串 drawString
    }
    return show;
}

// ── 状态条 ──────────────────────────────────────────────
void statusBar(const char* left, const char* mid, int wifi, int rssi, int bat) {
    canvas.fillRect(0, 0, cfg::W, cfg::STATUS_H, cfg::SURFACE);
    canvas.drawFastHLine(0, cfg::STATUS_H - 1, cfg::W, cfg::LINE);

    // 左：WiFi 状态点 + 名字。颜色就是状态，不用另写字。
    const uint16_t wc = wifi >= 2 ? cfg::OK : (wifi == 1 ? cfg::WARN : cfg::DANGER);
    dot(9, cfg::STATUS_H / 2, 2, wc);
    cn(15, 1, cfg::TEXT, left);
    int x = 15 + cnWidth(left) + 8;

    // 右：电量百分比 + 电池外壳
    char b[8];
    if (bat < 0) bat = 0;
    if (bat > 100) bat = 100;
    snprintf(b, sizeof(b), "%d%%", bat);
    canvas.setFont(&fonts::efontCN_12);
    const int bw = canvas.textWidth(b);
    int rx = cfg::W - 6;
    rx -= bw;
    {
        const uint16_t bc = bat > 50 ? cfg::OK : (bat > 20 ? cfg::WARN : cfg::DANGER);
        canvas.setTextColor(bc);
        canvas.drawString(b, rx, 1);
        rx -= 3 + 13;
        const int gy = 4;
        canvas.drawRoundRect(rx, gy, 13, 7, 2, cfg::DIM);
        canvas.fillRect(rx + 13, gy + 2, 2, 3, cfg::DIM);
        int fw = (11 * bat) / 100;
        if (fw < 1) fw = 1;
        if (fw > 11) fw = 11;
        canvas.fillRect(rx + 1, gy + 1, fw, 5, bc);
        rx -= 6;
    }

    // 信号强度：已连接才画，四格
    if (wifi >= 2 && rssi < 0) {
        int lvl = 0;
        if (rssi > -55) lvl = 4;
        else if (rssi > -65) lvl = 3;
        else if (rssi > -75) lvl = 2;
        else if (rssi > -85) lvl = 1;
        rx -= 16;
        for (int i = 0; i < 4; ++i) {
            const int h = 2 + i * 2;
            const uint16_t c = i < lvl ? cfg::ACCENT : cfg::DIM;
            canvas.fillRect(rx + i * 4, 11 - h, 2, h, c);
        }
        rx -= 4;
    }

    if (mid && *mid) {
        const int maxW = rx - x;
        if (maxW > 20) cnFit(x, 1, maxW, cfg::MUTED, mid);
    }
}

// ── 提示条 ──────────────────────────────────────────────
void hint(const char* s) {
    canvas.fillRect(0, cfg::HINT_Y, cfg::W, cfg::HINT_H, cfg::SURFACE);
    canvas.drawFastHLine(0, cfg::HINT_Y, cfg::W, cfg::LINE);
    if (!s || !*s) return;
    cnFit(6, cfg::HINT_Y + 2, cfg::W - 12, cfg::MUTED, s);
}

// ── toast ───────────────────────────────────────────────
void toast(const char* msg, uint16_t col) {
    strncpy(s_toast, msg ? msg : "", sizeof(s_toast) - 1);
    s_toast[sizeof(s_toast) - 1] = 0;
    s_toastCol = col;
    s_toastUntil = millis() + 1800;
}

void drawToast(uint32_t now) {
    if (!s_toast[0] || (int32_t)(now - s_toastUntil) > 0) return;
    canvas.setFont(&fonts::efontCN_12);
    // 压满宽度贴底：只画小圆角框的话，提示条左右两侧会从旁边露出来
    const int y = cfg::H - 24;
    canvas.fillRect(0, y, cfg::W, 24, cfg::SURFACE2);
    canvas.drawFastHLine(0, y, cfg::W, s_toastCol);
    const int tw = canvas.textWidth(s_toast);
    cn((cfg::W - tw) / 2, y + 6, s_toastCol, s_toast);
}

// ── 输入框 / 列表 ───────────────────────────────────────
void inputBox(int x, int y, int w, int h, const char* text, bool focused, bool mask, bool cursorOn) {
    canvas.fillRoundRect(x, y, w, h, 3, cfg::SURFACE);
    canvas.drawRoundRect(x, y, w, h, 3, focused ? cfg::ACCENT : cfg::LINE);
    if (!text) text = "";

    // 密码遮罩：按字节换成 *，长度和输入一致，不泄露内容
    char dbuf[96];
    const char* shown = text;
    if (mask) {
        size_t k = strlen(text);
        if (k > sizeof(dbuf) - 1) k = sizeof(dbuf) - 1;
        memset(dbuf, '*', k);
        dbuf[k] = 0;
        shown = dbuf;
    }

    canvas.setFont(&fonts::efontCN_12);
    const int pad  = 5;
    const int maxW = w - pad * 2 - 2;

    // 尾部截断：从前往后挪，直到剩下的能放下（光标永远在最右）
    const char* p = shown;
    while (*p && canvas.textWidth(p) > maxW) {
        int n = utf8Len((unsigned char)*p);
        if (n <= 0) n = 1;
        p += n;
    }

    cn(x + pad, y + (h - canvas.fontHeight()) / 2 - 1, cfg::TEXT, p);

    if (focused && cursorOn) {
        const int cx = x + pad + canvas.textWidth(p);
        if (cx < x + w - 3) canvas.fillRect(cx + 1, y + 4, 1, h - 9, cfg::ACCENT);
    }
}

void listItem(int x, int y, int w, int h, bool sel, const char* title, const char* tag, int rssi) {
    if (sel) {
        canvas.fillRoundRect(x, y, w, h, 3, cfg::SURFACE2);
        canvas.fillRect(x, y + 3, 2, h - 6, cfg::ACCENT);
    }

    // 右侧：标签宽度先算好，标题就不能压过去
    canvas.setFont(&fonts::efontCN_12);
    const int tagW = tag ? canvas.textWidth(tag) : 0;
    const int barW = (rssi < 0) ? 18 : 0;
    const int rightW = (tagW ? tagW + 6 : 0) + barW;

    cnFit(x + 8, y + (h - 12) / 2 - 1, w - rightW - 14, sel ? cfg::TEXT : cfg::MUTED,
          title ? title : "");

    int rx = x + w - 6;
    if (rssi < 0) {
        signalBars(rx - 14, y + h / 2 + 5, rssi, sel ? cfg::ACCENT : cfg::DIM, cfg::LINE);
        rx -= barW;
    }
    if (tag && *tag) {
        canvas.setFont(&fonts::efontCN_12);
        canvas.setTextColor(authColor(tag));
        canvas.drawString(tag, rx - tagW, y + (h - 12) / 2);
    }
}

void scrollbar(int x, int y, int h, int total, int view, int top) {
    if (total <= view || view <= 0) return;
    canvas.fillRect(x, y, 2, h, cfg::LINE);
    int barH = h * view / total;
    if (barH < 6) barH = 6;
    int barY = y + (h - barH) * top / (total - view ? total - view : 1);
    canvas.fillRect(x, barY, 2, barH, cfg::ACCENT);
}

uint16_t authColor(const char* tag) {
    if (!tag) return cfg::DIM;
    if (!strcmp(tag, "EAP")) return cfg::WARN;    // 企业网最容易出问题，给个显眼的颜色
    if (!strcmp(tag, "WPA3")) return cfg::BLUE;
    if (!strcmp(tag, "OPEN")) return cfg::DANGER;
    return cfg::MUTED;
}

void signalBars(int x, int baselineY, int rssi, uint16_t on, uint16_t off) {
    if (rssi >= 0) return;
    int lvl = 0;
    if (rssi > -55) lvl = 4;
    else if (rssi > -65) lvl = 3;
    else if (rssi > -75) lvl = 2;
    else if (rssi > -85) lvl = 1;
    for (int i = 0; i < 4; ++i) {
        const int bh = 2 + i * 2;
        canvas.fillRect(x + i * 4, baselineY - bh, 2, bh, i < lvl ? on : off);
    }
}

int battery() {
    static uint32_t at  = 0;
    static int      lv  = -1;
    const uint32_t  now = millis();
    // lv < 0 表示还没读到过，必须立刻读一次
    if (lv < 0 || (int32_t)(now - at) > 15000) {
        at = now;
        const int v = M5.Power.getBatteryLevel();
        if (v >= 0) lv = (v > 100) ? 100 : v;   // 读失败就保留旧值，别显示 0%
    }
    return lv < 0 ? 0 : lv;
}

const uint8_t* framebuffer(size_t& bytes) {
    bytes = (size_t)cfg::W * cfg::H * 2;
    return (const uint8_t*)canvas.getBuffer();
}

}  // namespace ui
