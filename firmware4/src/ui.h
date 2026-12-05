// CapChat 绘图层：离屏画布 + 统一视觉语言
//
// 和 CapLab 同一套做法（240x135 精灵离屏渲染再一次推屏），但只保留聊天页用得到的部分：
// 状态条、正文折行、hint、toast、截图。Unit 工具箱那些 chip/bar/刻度没搬过来。
#pragma once
#include <M5Cardputer.h>
#include "cfg.h"

namespace ui {

extern M5Canvas canvas;

bool begin();
void commit();
void clear(uint16_t c = cfg::BG);

// ── 基础绘制（全部按当前字体落笔，不缓存字体指针）────────
void cn(int x, int y, uint16_t col, const char* s);
void cnf(int x, int y, uint16_t col, const char* fmt, ...);
void small(int x, int y, uint16_t col, const char* s);
int  cnWidth(const char* s);
int  smallWidth(const char* s);
void cnFit(int x, int y, int maxW, uint16_t col, const char* s);

void fill(int x, int y, int w, int h, uint16_t col);
void panel(int x, int y, int w, int h, uint16_t fillCol, uint16_t border, int radius = 3);
void dot(int x, int y, int r, uint16_t col);

// ── 中文折行 ────────────────────────────────────────────
// 按 code point 累加宽度换行（绝不能按字节切，一个汉字 3 字节）。
// 超过 maxLines 时只画「最后 maxLines 行」—— 聊天的价值在最新那句。
// 返回实际画出的行数。
int textBlock(int x, int y, int maxW, int maxLines, uint16_t col, const char* s);

// 纯计算：这段文字在 maxW 宽下要占几行（M1 算滚动范围用）
int  linesOf(const char* s, int maxW);

// 把 s 按 maxW 折成最多 maxRows 行，只取「最后 maxRows 行」（最新的内容）。
// 每行最多 47 字节。返回写出的行数。聊天页自己管颜色时用这个。
int  wrapRows(const char* s, int maxW, char (*out)[64], int maxRows);

// ── 状态条 / 提示条 ────────────────────────────────────
// wifi: 0=未连接 1=正在连 2=已连接；rssi 用 dBm（0 表示未知）
void statusBar(const char* left, const char* mid, int wifi, int rssi, int bat);
void hint(const char* s);

void toast(const char* msg, uint16_t col);
void drawToast(uint32_t now);

// ── 输入框 / 列表（配网页与聊天输入行共用）───────────────
// text 按尾部对齐：长文本只留能看到光标的最后一段。
// mask=true 时每个字节画一个 *，别在屏幕上泄露密码。
void inputBox(int x, int y, int w, int h, const char* text, bool focused, bool mask, bool cursorOn);

// 一行列表项：左侧标题，右侧标签（加密方式），再有信号条。
void listItem(int x, int y, int w, int h, bool sel, const char* title, const char* tag, int rssi);

// 右侧细滚动条：total=总条数，view=可见条数，top=当前首条
void scrollbar(int x, int y, int h, int total, int view, int top);

// 加密方式标签：EAP 用警示色，WPA3 用蓝色，其余灰
uint16_t authColor(const char* tag);

// 信号 4 格（rssi 用 dBm，0 或正数表示未知 -> 不画）
void signalBars(int x, int baselineY, int rssi, uint16_t on, uint16_t off);

// 电池百分比。**必须走这个，不要直接调 M5.Power.getBatteryLevel()**：
// 它每次读 I2C（PMIC），而键盘 TCA8418 和 IMU 在同一条总线上。
// 聊天页 250ms 重绘一次，等于每秒读四次 I2C —— 偶发争用会把主循环卡死几秒。
// 这里缓存 15 秒：电量本来就是慢变量。
int battery();

// 截图：返回画布缓冲区指针（RGB565，W*H*2 字节）
const uint8_t* framebuffer(size_t& bytes);

}  // namespace ui
