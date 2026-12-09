// AP-Flasher 极简绘图层：直写屏，不做离屏 canvas
//
// 为什么不用 captalk 那套 M5Canvas：那套要一块 240×135×2 = 64KB 的离屏缓冲，
// flasher 要把 RAM 全留给 SD 读缓冲与 ESP-NOW 队列。反正界面只有几行文字和一个
// 进度条，直写 + 局部擦除足够，也更不容易在写 flash 期间被卡住。
#pragma once

#include <M5Cardputer.h>

#include "cfg.h"

namespace ui {

bool begin();

// 整屏重画（每页切换时调用一次）
void clear();

// 文本：x,y 是左上角。size=1 是 6×8 的小字，size=2 是 12×16
void text(int x, int y, uint16_t col, const char* s, int size = 1);
void textf(int x, int y, uint16_t col, int size, const char* fmt, ...);

// 高亮条（选中行）
void bar(int x, int y, int w, int h, uint16_t col);

// 水平进度条
void progress(int x, int y, int w, int h, float pct, uint16_t col);

// 顶部标题带（画一条分隔线 + 版本号）
void header(const char* title);

// 底部提示行
void footer(const char* hint);

int  textWidth(const char* s, int size = 1);

}  // namespace ui
