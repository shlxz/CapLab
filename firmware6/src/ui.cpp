#include "ui.h"

#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace ui {

static M5GFX* g_d = nullptr;

bool begin() {
    auto c = M5.config();
    M5Cardputer.begin(c, true);

    /* 只在库给的是竖屏时才转（M5GFX 0.3.0 的 ADV 分支出来就是 240×135，
     * 无条件 setRotation 会把它再转成 135×240 → 画面横躺只占一半）。 */
    if (M5Cardputer.Display.height() > M5Cardputer.Display.width())
        M5Cardputer.Display.setRotation(1);

    g_d = &M5Cardputer.Display;
    g_d->setBrightness(200);
    g_d->setTextDatum(top_left);
    g_d->fillScreen(cfg::BG);
    return true;
}

void clear() {
    if (!g_d) return;
    g_d->fillScreen(cfg::BG);
}

void text(int x, int y, uint16_t col, const char* s, int size) {
    if (!g_d || !s) return;
    g_d->setTextSize(size);
    g_d->setTextColor(col);
    g_d->setCursor(x, y);
    g_d->print(s);
}

void textf(int x, int y, uint16_t col, int size, const char* fmt, ...) {
    char b[96];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    text(x, y, col, b, size);
}

void bar(int x, int y, int w, int h, uint16_t col) {
    if (!g_d) return;
    g_d->fillRect(x, y, w, h, col);
}

void progress(int x, int y, int w, int h, float pct, uint16_t col) {
    if (!g_d) return;
    if (pct < 0) pct = 0;
    if (pct > 1) pct = 1;
    g_d->drawRect(x, y, w, h, cfg::DIMFG);
    g_d->fillRect(x + 1, y + 1, (int)((w - 2) * pct), h - 2, col);
}

void header(const char* title) {
    if (!g_d) return;
    g_d->fillRect(0, 0, cfg::W, 14, cfg::PANEL);
    text(3, 3, cfg::ACC, title);
    // 右上角版本号：出问题时第一句话就能报出是哪版
    char v[16];
    snprintf(v, sizeof v, "v%s", cfg::FW_VERSION);
    text(cfg::W - 3 - textWidth(v, 1), 3, cfg::DIMFG, v);
}

void footer(const char* hint) {
    if (!g_d) return;
    g_d->drawFastHLine(0, cfg::H - 13, cfg::W, cfg::PANEL);
    text(3, cfg::H - 11, cfg::DIMFG, hint);
}

int textWidth(const char* s, int size) {
    if (!s) return 0;
    return (int)strlen(s) * 6 * size;
}

}  // namespace ui
