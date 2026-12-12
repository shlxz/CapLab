#include "hzk.h"

#include <Arduino.h>
#include <M5Cardputer.h>

namespace hzk {

// PlatformIO 把 board_build.embed_files 里的 src/hzk12.bin 编成这三个符号：
//   路径中的 / 变成 _，前后各加 _binary_ / _start|_end
extern const uint8_t hzk_start[] asm("_binary_src_hzk12_bin_start");
extern const uint8_t hzk_end[]   asm("_binary_src_hzk12_bin_end");

static const uint8_t* s_base = nullptr;
static const uint8_t* s_last = nullptr;

bool begin() {
    s_base = hzk_start;
    s_last = hzk_end;
    const int n = (int)(s_last - s_base);
    Serial.printf("hzk: %d B (%d 槽) @ %p\n", n, n / (CELL * 2), (const void*)s_base);
    // 全区间 = 87 区 x 94 位 x 24B = 196272
    return n >= 8178 * CELL * 2;
}

int slots() { return s_base ? (int)(s_last - s_base) / (CELL * 2) : 0; }
int bytes() { return s_base ? (int)(s_last - s_base) : 0; }

const uint8_t* glyph(uint16_t gb) {
    if (!s_base) return nullptr;
    const uint8_t hi = (uint8_t)(gb >> 8), lo = (uint8_t)(gb & 0xFF);
    // GB2312 全区间：区 0xA1-0xF7（1-87 区）× 位 0xA1-0xFE（1-94 位）。
    // 含符号区，所以下界是 0xA1 而不是 0xB0 —— 只取汉字区会让标点全空白。
    if (hi < 0xA1 || hi > 0xF7 || lo < 0xA1 || lo > 0xFE) return nullptr;
    const int i = (hi - 0xA1) * 94 + (lo - 0xA1);
    if (i < 0 || i >= slots()) return nullptr;
    return s_base + (size_t)i * CELL * 2;
}

// 12 行 x 12 bit，每行 2 字节（高位在左）。
static void drawGlyph(int x, int y, const uint8_t* g, uint16_t fg, uint16_t bg) {
    auto& d = M5Cardputer.Display;
    for (int r = 0; r < CELL; ++r) {
        const uint16_t bits = (uint16_t)(((uint16_t)g[r * 2] << 8) | g[r * 2 + 1]);
        for (int c = 0; c < CELL; ++c) {
            d.drawPixel(x + c, y + r, (bits & (1u << (CELL - 1 - c))) ? fg : bg);
        }
    }
}

// 返回绘制结束的 y。逐字折行，'\n' 强制换行。
int draw(int x, int y, const char* s, uint16_t fg, uint16_t bg, int maxW) {
    auto& d = M5Cardputer.Display;
    const int x0 = x;
    d.startWrite();
    while (*s) {
        const uint8_t c = (uint8_t)*s;
        if (c == '\n') { x = x0; y += LINE; ++s; continue; }
        if (c < 0x20) { ++s; continue; }
        if (x + CELL > x0 + maxW) { x = x0; y += LINE; }

        if (c < 0x80) {
            // ASCII 走内置 6x8，塞进 12 宽格子里居中；先铺底色保证格子干净
            d.fillRect(x, y, CELL, CELL, bg);
            d.drawChar(x + 3, y + 2, (char)c, fg, bg, 1);
            ++s;
        } else {
            if (!s[1]) break;      // 半个汉字在结尾：再 s += 2 会跨过 '\0' 读数组外
            const uint8_t* g = glyph((uint16_t)(((uint16_t)c << 8) | (uint8_t)s[1]));
            if (g) drawGlyph(x, y, g, fg, bg);
            else   d.fillRect(x, y, CELL, CELL, bg);
            s += 2;   // 双字节码（s[1] 已确认存在）；上层保证不发半个汉字
        }             // （服务端按整字切页）
        x += CELL;
    }
    d.endWrite();
    return y;
}

}  // namespace hzk
