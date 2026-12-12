#include "term.h"

#include <Arduino.h>
#include <stdio.h>
#include <string.h>

#include "../cfg.h"
#include "../ime/ime.h"
#include "../net/relay.h"
#include "../ui.h"

namespace term {

// 状态条 15px + 正文 6 行(15px/行=90px) + 输入行 22px = 127px，正好 135
static const int ROWS = 6;
static const int COLS = 40;

static char s_rows[ROWS][81];      // 每行最多 40 半角；UTF-8 冗余到 81 字节
static int  s_rowCount = 0;
static char s_input[128] = {0};
static size_t s_inputLen = 0;
static int  s_scroll = 0;          // >0 = 往上翻了几行
static bool s_dirty = true;

void enter() {
    memset(s_rows, 0, sizeof(s_rows));
    s_rowCount = 0;
    s_inputLen = 0;
    s_input[0] = 0;
    s_scroll = 0;
    s_dirty = true;
}

void onFrame(const char* text, int rows) {
    memset(s_rows, 0, sizeof(s_rows));
    s_rowCount = 0;
    int line = 0;
    const char* p = text;
    while (*p && line < ROWS) {
        const char* nl = strchr(p, '\n');
        size_t n = nl ? (size_t)(nl - p) : strlen(p);
        if (n >= sizeof(s_rows[0])) n = sizeof(s_rows[0]) - 1;
        memcpy(s_rows[line], p, n);
        s_rows[line][n] = 0;
        ++s_rowCount;
        if (!nl) break;
        p = nl + 1;
        ++line;
    }
    // 尾部空行服务端裁掉了，但要保留它们在屏幕上的位置感：不动 s_rowCount
    (void)rows;
    s_scroll = 0;              // 新帧到来自动回到最新
    s_dirty = true;
}

void feed(char c) {
    if (s_inputLen + 1 < sizeof(s_input)) {
        s_input[s_inputLen++] = c;
        s_input[s_inputLen] = 0;
    }
    s_dirty = true;
}

void feedStr(const char* s) {
    while (*s) feed(*s++);
}

void backspace() {
    if (s_inputLen) {
        --s_inputLen;
        s_input[s_inputLen] = 0;
        s_dirty = true;
    }
}

const char* input() { return s_input; }
void clearInput() { s_inputLen = 0; s_input[0] = 0; s_dirty = true; }
void scrollBy(int lines) { s_scroll += lines; if (s_scroll < 0) s_scroll = 0; s_dirty = true; }
bool busy() { return false; }

// UTF-8 下 efontCN_12 的实测宽度：ASCII 6px，CJK 12px
static int textWidth(const char* s) {
    int w = 0;
    const uint8_t* p = (const uint8_t*)s;
    while (*p) {
        if (*p < 0x80) { w += 6; ++p; }
        else if ((*p & 0xE0) == 0xC0) { w += 12; p += 2; }
        else if ((*p & 0xF0) == 0xE0) { w += 12; p += 3; }
        else if ((*p & 0xF8) == 0xF0) { w += 12; p += 4; }
        else { w += 6; ++p; }
    }
    return w;
}

void render() {
    ui::clear(cfg::BG);
    ui::fill(0, 0, cfg::W, 3, relay::connected() ? cfg::OK : cfg::ACCENT);

    char st[48];
    const char* mode = relay::connected() ? "ONLINE" : (relay::state() == 1 ? "LINK..." : "OFFLINE");
    snprintf(st, sizeof(st), "CT %s %s:%u", mode, relay::cfg().host, relay::cfg().port);
    ui::cn(6, 4, cfg::TEXT, st);
    char fr[24];
    snprintf(fr, sizeof(fr), "f%u", (unsigned)relay::frames());
    ui::cn(cfg::W - 6 - ui::cnWidth(fr), 4, cfg::MUTED, fr);

    // 正文：只画最后 6 行（s_scroll 用来回翻，目前帧本身只有 6 行，仅占位）
    const int first = s_rowCount > ROWS ? s_rowCount - ROWS : 0;
    for (int i = 0; i < ROWS; ++i) {
        const int idx = first + i - s_scroll;
        if (idx < 0 || idx >= s_rowCount) continue;
        ui::cn(6, cfg::BODY_Y + i * cfg::LINE_H, cfg::TEXT, s_rows[idx]);
    }
    if (s_scroll > 0) {
        ui::cnf(cfg::W - 30, cfg::BODY_Y, cfg::WARN, "+%d", s_scroll);
    }

    // 输入行
    ui::fill(0, cfg::HINT_Y, cfg::W, cfg::HINT_H, cfg::SURFACE);
    ui::canvas.drawFastHLine(0, cfg::HINT_Y, cfg::W, cfg::LINE);
    ui::cn(6, cfg::HINT_Y + 4, cfg::ACCENT, ">");
    const int maxW = (int)((cfg::W - 24) / 6) * 6;
    const char* shown = s_input;
    // 输入过长时从尾部截（保证光标可见）
    while (*shown && textWidth(shown) > maxW) ++shown;
    ui::cn(16, cfg::HINT_Y + 4, cfg::TEXT, shown);
    if ((millis() / 400) % 2 == 0) {
        ui::fill(16 + textWidth(shown) + 1, cfg::HINT_Y + 5, 6, 12, cfg::ACCENT);
    }
    // 有输入时别画快捷键提示，否则长命令会和它叠在一起
    if (!*shown) ui::cnf(cfg::W - 84, cfg::HINT_Y + 4, cfg::DIM, "fn+c=Ctrl");
    ui::commit();
    s_dirty = false;
}

}  // namespace term
