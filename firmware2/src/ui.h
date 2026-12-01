// 绘图层：离屏画布 + 统一视觉语言
//
// 用一整张 240x135 的精灵做离屏渲染，再一次性推屏。
// 好处：不闪、可以先算好再画、还能把缓冲区导出成截图（串口 snap 命令）。
#pragma once
#include <M5Cardputer.h>
#include "cfg.h"

namespace ui {

extern M5Canvas canvas;

bool begin();
void commit();
void clear(uint16_t c = cfg::BG);

void setFont(const lgfx::IFont* f);
void text(int x, int y, uint16_t col, const char* s);
void textf(int x, int y, uint16_t col, const char* fmt, ...);
void textRight(int xRight, int y, uint16_t col, const char* s);
void textfRight(int xRight, int y, uint16_t col, const char* fmt, ...);
int  width(const char* s);

// 中文：M5GFX 自带的 efontCN 字库同时含 ASCII，中英混排不会断字。
// 12px 用于提示/说明，16px 用于主标题，24px 用于收录模式的大字。
void cn(int x, int y, uint16_t col, const char* s);
void cnf(int x, int y, uint16_t col, const char* fmt, ...);
void cnBig(int x, int y, uint16_t col, const char* s);
int  cnWidth(const char* s);

// 10px 中文字库：只用于「次要到可以牺牲」的角标，正文一律 12px
void small(int x, int y, uint16_t col, const char* s);
int  smallWidth(const char* s);

// 按可用宽度自动裁字（英文字符串容易超宽），最多 maxW 像素
void smallFit(int x, int y, int maxW, uint16_t col, const char* s);
void cnFit(int x, int y, int maxW, uint16_t col, const char* s);
const lgfx::IFont* cnFont();

void fill(int x, int y, int w, int h, uint16_t col);
void panel(int x, int y, int w, int h, uint16_t fillCol, uint16_t border, int radius = 3);
void chip(int x, int y, int w, int h, bool on, const char* label);

// ── 颜色工具 ────────────────────────────────────────────
// 半透明感靠缩放 RGB565 分量实现：面板底纹、柱体暗部都用它，
// 比再定义一堆中间色常量好维护。
uint16_t shade(uint16_t c, uint8_t pct);   // pct 0(黑)..100(原色)
uint16_t mix(uint16_t a, uint16_t b, uint8_t pct);   // pct 0 -> a, 100 -> b

// ── 小部件 ──────────────────────────────────────────────
void dot(int x, int y, int r, uint16_t col);

// 进度/电平条：track 底 + 圆角填充 + 可选刻度
void bar(int x, int y, int w, int h, int pct, uint16_t col);
void barTicks(int x, int y, int w, int h, int n, uint16_t col);

// 键帽：[ENTER]，用于底部提示条和帮助页
int  keyW(const char* key);
void keyCap(int x, int y, const char* key, uint16_t keyCol = cfg::ACCENT);

// 顶部状态条 / 底部提示条
void statusBar(const char* mode, const char* mid, bool ccOk, bool nfcOk, int bat);
void hint(const char* s);
void hintPair(const char* left, const char* right);

void toast(const char* msg, uint16_t col);
void drawToast(uint32_t now);

// 截图：返回画布缓冲区指针（RGB565，W*H*2 字节）
const uint8_t* framebuffer(size_t& bytes);

}  // namespace ui
