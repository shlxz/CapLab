// 拼音输入法（词库放 SD，固件里只有引擎）
//
// 为什么不在 flash 里带词库：CapChat 在 Launcher 的分区 1536KB，固件已占 1.49MB，
// 只剩 48KB；一个能正常打字的词库要 300KB+。SD 卡上两个文件，按需 fseek。
//
// 文件（由 tools/make_pinyin_dict.py 生成，放 SD 根目录 /capchat/）
//   py.idx  32B header + N 条 28B 定长记录，按 key 升序
//   py.dat  字符块 + 词组块（UTF-8）
//
// 查找只在 SD 上二分，一次取 28 字节，不进 RAM。
#pragma once
#include <stdint.h>

namespace ime {

// 词库在 flash 里的地址（5MB 空闲区起点，见 tools/flash_pydict.py）
// 0x500000：8MB flash 里唯一在两种分区表下都空着的地方。
//   Launcher 布局 capcha@0x170000(1536KB) -> 0x2F0000 之后全空
//   huge_app 布局 app0@0x10000(3072KB)+spiffs+coredump -> 0x400000 之后全空
// 早先用 0x300000，结果 huge_app 布局下正好压在 app0 尾巴和 spiffs 上
// （0x310000 起是 spiffs），跟着就出过「词库读不到」。
constexpr unsigned long IME_FLASH_BASE = 0x500000UL;

bool begin();          // 挂 SD、读 header；没卡就返回 false（不影响聊天）
bool ready();
bool on();             // 中文模式（没词库时恒 false）
void toggle();
void setOn(bool v);

// 拼音缓冲
bool hasBuf();
const char* buf();
void feed(char c);     // 只收 a-z
bool backspace();      // 删一个字母；没字母可删返回 false
void reset();

// 候选
int  count();
const char* cand(int i);
int  sel();
void setSel(int i);
void moveSel(int d);   // ±1，跨页
int  page();
int  pages();
void nextPage();

// 上屏第 i 个候选：返回追加的文本；剩余字母留在 buf 里继续组词
const char* commit(int i);

// 画候选条（覆盖 y..y+19 整行）。没有缓冲区时什么都不画。
void drawBar(int y);

void dump();           // 串口调试
void diag();           // SD 挂载诊断

}  // namespace ime
