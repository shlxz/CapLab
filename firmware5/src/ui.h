// 绘图层（竖屏 240x320，**直写屏，没有离屏画布**）
//
// 为什么不照搬 CapTalk 的 M5Canvas：那边是 ESP32-S3 + 8MB flash + 240x135，
// 整屏 canvas 才 64.8KB，随便拿。这里是 ESP32-C3、**没有 PSRAM**，
// 240x320x16bpp = 150KB —— 拿得出来也很可能让 WiFi 栈起不来。
// 所以：
//   · 所有绘制直接落屏（LovyanGFX 内部按窗口写，开销可接受）
//   · 整帧用 startWrite()/endWrite() 包住，减少 CS 翻转
//   · 重绘靠脏标记 + 节流，不是每轮 loop 全刷
//
// 代价是没有"先画完再一次性推屏"，快速滚动时可能看到撕裂。这在一台
// 240x320 的小设备上可以接受；真要消掉，得加一条 240x32 的条带 sprite（15KB），
// 留了 ui::flushBegin/End 两个钩子就是为以后换条带方案用的。
#pragma once
#include <stdint.h>
#include "cfg.h"

namespace ui {

bool begin();
void clear(uint16_t c = cfg::BG);

// 整帧包一层：减少 SPI CS 翻转，也方便以后换成条带 sprite 方案
void frameBegin();
void frameEnd();

// ── 文字：全项目只用 efontCN_12 ─────────────────────────
// 一律逐字符累加 textWidth 绘制，不要一条 drawString 画整串 ——
// efontCN_12 里 ASCII 与 CJK 的 advance 不一致，数字紧跟汉字时会互相压。
void cn(int x, int y, uint16_t col, const char* s);
void cnf(int x, int y, uint16_t col, const char* fmt, ...);
int  cnWidth(const char* s);
void cnFit(int x, int y, int maxW, uint16_t col, const char* s);

// ── 形状 ──────────────────────────────────────────────
void fill(int x, int y, int w, int h, uint16_t col);
void panel(int x, int y, int w, int h, uint16_t fillCol, uint16_t border, int radius = 4);
void dot(int x, int y, int r, uint16_t col);
void hline(int x, int y, int w, uint16_t col);

// ── 折行 ──────────────────────────────────────────────
constexpr int ROW_LEN = 72;      // 72 字节 ≈ 24 汉字，远大于 224px 能排的 18 个
constexpr int ROW_MAX = 20;

// 按字符折行；最多写 maxRows 行到 out，返回**总行数**（可能 > maxRows）。
int wrap(const char* s, int maxW, char (*out)[ROW_LEN], int maxRows);
int linesOf(const char* s, int maxW);

// ── 状态条 / 提示 ─────────────────────────────────────
void statusBar(const char* idHex, const char* mid, bool online, int bat);
void toast(const char* msg, uint16_t col);
void drawToast();
bool toastActive();
void toastClear();

// ── 电量（CW2017 @0x63）───────────────────────────────
// 缓存 15 秒：每次读 I2C，聊天页 200ms 重绘一次，等于每秒读五次总线，
// 而 ES8311 在同一条线上 —— 偶发争用会把主循环拖住。
int battery();        // -1 = 读不到
int batteryMv();      // -1 = 读不到

}  // namespace ui
