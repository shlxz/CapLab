#include "btn.h"
#include "bsp.h"
#include <Arduino.h>

namespace btn {

namespace {
// 事件队列。按键产生事件的速度远低于 10ms 一次，8 格够用；
// 塞满就丢最老的（宁可丢连发，也不能让主循环因为滚动卡住而积一堆事件）。
constexpr int QN = 8;
Ev       s_q[QN];
uint8_t  s_head = 0, s_tail = 0;

uint16_t s_longMs = bsp::BTN_LONG_PRESS_MS;

int      s_lastMv = 0;
uint32_t s_nextSample = 0;

int      s_cand = -1;        // 当前候选键（还没到确认时间）
uint32_t s_candAt = 0;
int      s_lock = -1;        // 已锁定的键
uint32_t s_lockAt = 0;
bool     s_longSent = false;
uint32_t s_lastRep = 0;

void push(uint8_t id, uint8_t kind) {
  const uint8_t next = (uint8_t)((s_head + 1) % QN);
  if (next == s_tail) {                     // 满：丢最老的
    s_tail = (uint8_t)((s_tail + 1) % QN);
  }
  s_q[s_head].id = id;
  s_q[s_head].kind = kind;
  s_head = next;
}

int rawToKey(int mv) {
  // 注意这里是 `mv < 0`，不是 `mv <= 0`：官方 BSP 标的是「上键 = 0mV」，
  // 而窗口第一档就是 [0, 150)。写成 <= 0 等于把上键的合法值自己排除掉，
  // ADC 噪声一落到 0，上键就永远没反应（下面 rawToKey 也会静默返回 -1）。
  if (mv < 0 || mv >= bsp::BTN_MV_RELEASED_MIN) return -1;     // 松开 / 没接
  for (int i = 0; i < bsp::BTN_COUNT; i++) {
    if (mv >= bsp::BTN_MV[i][0] && mv < bsp::BTN_MV[i][1]) return i;
  }
  return -1;   // 落在窗口缝里：当作没按，别瞎猜
}

int sampleMv() {
  // 三次取中位数：ADC 单次读数会在平台附近抖 ±10mV，
  // 而「下」和「确定」只隔 147mV，单次采样偶尔会越界。
  int a = analogReadMilliVolts(bsp::BTN_ADC_GPIO);
  int b = analogReadMilliVolts(bsp::BTN_ADC_GPIO);
  int c = analogReadMilliVolts(bsp::BTN_ADC_GPIO);
  if (a > b) { int t = a; a = b; b = t; }
  if (b > c) { int t = b; b = c; c = t; }
  if (a > b) { int t = a; a = b; b = t; }
  return b;
}

void tick(uint32_t now) {
  const int idx = rawToKey(s_lastMv);

  if (idx != s_cand) { s_cand = idx; s_candAt = now; }
  const uint32_t stable = now - s_candAt;

  if (s_lock < 0) {
    // 空闲：新平台要连续稳定 CONFIRM_MS 才认。按住时触点会短暂断开，
    // 电压一路扫过上方各键的窗口 —— 40ms 就是用来跳过这些中间档的。
    if (idx >= 0 && stable >= (uint32_t)bsp::BTN_CONFIRM_MS) {
      s_lock = idx;
      s_lockAt = now;
      s_longSent = false;
      push((uint8_t)idx, PRESS);
    }
    return;
  }

  if (idx != s_lock && stable >= (uint32_t)bsp::BTN_HOLD_MS) {
    // 已经在别的平台上稳定 HOLD_MS = 真的松手了（短暂断触会被吃掉）。
    push((uint8_t)s_lock, RELEASE);
    s_lock = -1;
    s_longSent = false;
    s_cand = idx;          // 松手瞬间可能已经落在另一个键上，让它重新确认
    s_candAt = now;
    return;
  }

  if (!s_longSent && (now - s_lockAt) >= (uint32_t)s_longMs) {
    s_longSent = true;
    s_lastRep = now;
    push((uint8_t)s_lock, LONG);
    return;
  }

  // 长按后连发：只在上下键上做（确定键连发没有意义，而且会和 PTT 打架）
  if (s_longSent && (s_lock == UP || s_lock == DOWN) &&
      (now - s_lastRep) >= 180) {
    s_lastRep = now;
    push((uint8_t)s_lock, REPEAT);
  }
}

}  // namespace

void begin() {
  // 官方 BSP 特意不用内部上拉（约 45kΩ、精度差，三档会挤进 0~154mV 并随温漂重叠）。
  // 板上已有外部 10k 上拉，这里只把引脚设成模拟输入。
  pinMode(bsp::BTN_ADC_GPIO, INPUT);
  analogSetPinAttenuation(bsp::BTN_ADC_GPIO, ADC_11db);   // 量程到 ~3.1V
  s_nextSample = 0;
  s_cand = s_lock = -1;
  s_lastMv = sampleMv();
}

bool poll(Ev& out) {
  const uint32_t now = millis();
  if ((int32_t)(now - s_nextSample) >= 0) {
    s_nextSample = now + 10;
    s_lastMv = sampleMv();
    tick(now);
  }
  if (s_tail == s_head) return false;
  out = s_q[s_tail];
  s_tail = (uint8_t)((s_tail + 1) % QN);
  return true;
}

int      mv() { return s_lastMv; }
bool     down(uint8_t id) { return s_lock == (int)id; }
uint32_t downMs(uint8_t id) { return s_lock == (int)id ? millis() - s_lockAt : 0; }

const char* name(uint8_t id) {
  switch (id) {
    case UP: return "UP";
    case DOWN: return "DOWN";
    case OK: return "OK";
    default: return "-";
  }
}

void setLongMs(uint16_t ms) { s_longMs = ms; }

}  // namespace btn
