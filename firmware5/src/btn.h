// 三键输入 —— AI Passport 没有键盘，只有三颗键，而且**共用一根 ADC 引脚**
//
// 电路是外部 10k 上拉 + 每键串一个分压电阻：上 0Ω / 下 1k / 确定 2.2k，
// 所以三颗键对应三个电压平台（0 / ~300 / ~595 mV），松开是上拉满压 ~3300 mV。
// 一头接一个键的矩阵键盘在这里完全用不上，CapTalk 那套 KeyEv 字符流也就没有意义。
//
// 这一层只负责把电压变成「按下 / 长按 / 连发 / 抬起」四类事件，不猜语义：
// 短按是打开面板还是发送，由 main 决定。
#pragma once
#include <stdint.h>

namespace btn {

enum Id : uint8_t { UP = 0, DOWN = 1, OK = 2, NONE = 0xFF };
enum Kind : uint8_t { PRESS = 0, LONG = 1, REPEAT = 2, RELEASE = 3 };

struct Ev {
  uint8_t id = NONE;
  uint8_t kind = PRESS;
};

void begin();

/* 取一个事件，没有就返回 false。主循环每轮调，内部自己按 10ms 节流采样。 */
bool poll(Ev& out);

int      mv();                  // 最近一次 ADC 读数（mV），调试用
bool     down(uint8_t id);      // 当前是否锁在这个键上
uint32_t downMs(uint8_t id);    // 已经按住多久（ms）
const char* name(uint8_t id);

void setLongMs(uint16_t ms);    // 默认 500（官方也把组件默认 1500 收敛到了 500）

}  // namespace btn
