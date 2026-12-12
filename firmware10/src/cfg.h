// Mirage 布局与配色（240x135 横屏）
//
// 和 CapTalk/CloudTerm 同一套暗色语言，但少了中间那块——
// 中间 240x100 不属于固件，属于云端那台电脑。
#pragma once
#include <stdint.h>

namespace cfg {

constexpr const char* FW_NAME    = "Mirage";
constexpr const char* FW_VERSION = "0.1.2";

constexpr int W = 240;
constexpr int H = 135;

// ── 三段式竖切：状态条 / 云端视口 / 软键 ────────────────
constexpr int STATUS_H = 12;                     // 0..11
constexpr int VIEW_Y   = STATUS_H;               // 12
constexpr int VIEW_W   = 240;
constexpr int VIEW_H   = 96;                     // 12..107，6 条 16 行
constexpr int SOFT_Y   = VIEW_Y + VIEW_H;        // 108
constexpr int SOFT_H   = H - SOFT_Y;             // 27

static_assert(VIEW_W % 2 == 0, "4bpp 打包要求偶数宽");
static_assert(VIEW_H % 16 == 0, "16 行条带要求视口高是 16 的倍数");

// 端上视口缓冲（字节）
constexpr int IDX_BYTES  = VIEW_W * VIEW_H / 2;      // 11520（240*96/2）
constexpr int PAL_BYTES  = 32;                       // 16 色 * RGB565
constexpr int RAW_BYTES  = PAL_BYTES + IDX_BYTES;    // 11552，解压输出上限
// 单包上限。像素帧实测只有 0.6~2.2KB，但**文本页可能很大**：
// 一行 20 汉字 = 41B，6KB 只够 149 行 ≈ 3 千字，一篇 6000 字的文档会被整页丢弃。
// 24KB 对应约 580 行 / 1.1 万字，占用的是堆（free heap 230KB），不是静态 RAM。
constexpr int RX_MAX     = 24576;
constexpr int STRIP_ROWS = 16;
constexpr int STRIP_PX   = VIEW_W * STRIP_ROWS;      // 3840 像素

// RGB888 -> RGB565
constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) {
    return (uint16_t)(((uint16_t)(r & 0xF8) << 8) | ((uint16_t)(g & 0xFC) << 3) | (b >> 3));
}

constexpr uint16_t BG       = rgb(8, 10, 13);      // 深底（chrome 用）
constexpr uint16_t SURFACE  = rgb(22, 26, 32);
constexpr uint16_t LINE     = rgb(44, 50, 60);
constexpr uint16_t TEXT     = rgb(228, 234, 242);
constexpr uint16_t MUTED    = rgb(132, 144, 158);
constexpr uint16_t DIM      = rgb(76, 86, 98);
constexpr uint16_t ACCENT   = rgb(53, 208, 186);   // 青绿主色
constexpr uint16_t WARN     = rgb(255, 180, 84);
constexpr uint16_t DANGER   = rgb(255, 92, 92);
constexpr uint16_t OK       = rgb(82, 210, 115);
constexpr uint16_t INK      = rgb(4, 6, 9);        // toast 底（比 BG 更黑，压住画面）

}  // namespace cfg
