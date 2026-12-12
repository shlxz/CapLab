// 终端页：40x6 字符网格 + 本地输入行 + 命令拦截。
#pragma once
#include <stddef.h>

namespace term {

void enter();
void render();
void onFrame(const char* text, int rows);

// 本地输入
void feed(char c);
void feedStr(const char* s);
void backspace();
const char* input();
void clearInput();

// 输入 / 滚动
void scrollBy(int lines);
bool busy();

}  // namespace term
