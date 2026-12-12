// 12x12 GB2312 点阵字库 + 文本绘制。
//
// 为什么端上必须有字库：v2 的形态是「云端发文字、端上排版」，不是搬像素。
// 一屏 240 宽 = 20 个汉字，96 高 = 7 行，约 140 字 —— 这个密度只有点阵字库能做到。
//
// 字库来源：firmware10/src/hzk12.bin（tools/make_hzk.py 生成，git 入库）
//   每字 12 行 x 2 字节 = 24 B，GB2312 **全区间** 0xA1-0xF7 x 0xA1-0xFE，共 8178 槽。
//   index = (hi-0xA1)*94 + (lo-0xA1)。含符号区，否则中文标点全是空白。
//
// **协议里传的是 GB2312，不是 UTF-8**：端上不需要 UTF-8→Unicode→GB2312 的转换表
// （那表几万行），服务端 push 之前转好即可。代价是 GB2312 覆盖不到的字符（生僻字、
// emoji）会变成 '?'，可接受。
#pragma once
#include <stdint.h>

namespace hzk {

constexpr int CELL = 12;    // 字宽 = 字高
constexpr int LINE = 13;    // 行距（12 + 1）

bool begin();                        // 校验嵌入的字库符号与长度
int  slots();                        // 总槽数（8178 = 87 区 x 94 位）
int  bytes();                        // 字库字节数

const uint8_t* glyph(uint16_t gb);   // 返回 24B 字形；码不在区间内返回 nullptr
int  draw(int x, int y, const char* gb, uint16_t fg, uint16_t bg, int maxW);
inline int cols(int px) { return px / CELL; }
inline int rows(int px) { return px / LINE; }

}  // namespace hzk
