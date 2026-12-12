// CapChat 全局布局与配色（240x135 横屏）
#pragma once
#include <stdint.h>

namespace cfg {

// 出包前改这里：splash、状态条、stat 命令共用
constexpr const char* FW_NAME    = "CloudTerm";
constexpr const char* FW_VERSION = "0.1.1";

constexpr int W = 240;
constexpr int H = 135;

// ── 通用布局 ────────────────────────────────────────────
constexpr int STATUS_H = 15;   // 顶部状态条 0..14
constexpr int BODY_Y   = 17;   // 内容区起点
constexpr int FOOT_H   = 22;   // 底部输入/提示区
constexpr int FOOT_Y   = H - FOOT_H;        // 113
constexpr int BODY_H   = FOOT_Y - BODY_Y;   // 96
constexpr int LINE_H   = 15;
constexpr int BODY_LINES = BODY_H / LINE_H; // 6

// 兼容旧名（状态提示条）
constexpr int HINT_Y = FOOT_Y;
constexpr int HINT_H = FOOT_H;

// RGB888 -> RGB565
constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) {
    return (uint16_t)(((uint16_t)(r & 0xF8) << 8) | ((uint16_t)(g & 0xFC) << 3) | (b >> 3));
}

constexpr uint16_t BG       = rgb(10, 14, 19);     // 深底
constexpr uint16_t SURFACE  = rgb(19, 26, 34);     // 卡片
constexpr uint16_t SURFACE2 = rgb(30, 41, 52);     // 选中/次级卡片
constexpr uint16_t LINE     = rgb(41, 53, 67);     // 分隔线
constexpr uint16_t TEXT     = rgb(230, 237, 243);
constexpr uint16_t MUTED    = rgb(139, 152, 165);
constexpr uint16_t DIM      = rgb(84, 96, 110);
constexpr uint16_t ACCENT   = rgb(53, 208, 186);   // 青绿主色（和 CapLab 同一套语言）
constexpr uint16_t BLUE     = rgb(78, 168, 255);
constexpr uint16_t WARN     = rgb(255, 180, 84);
constexpr uint16_t DANGER   = rgb(255, 92, 92);
constexpr uint16_t OK       = rgb(82, 210, 115);
constexpr uint16_t INK      = rgb(6, 10, 14);

}  // namespace cfg
