// Launcher 的设置项 —— 全部落在 NVS（namespace `plset`），断电不丢
//
// 为什么单独一个 namespace：`plch` 存的是**启动安全**相关的数（try/bad/lcnt），
// 那些数写坏一次就可能让设备再也进不来；用户随手调的亮度/熄屏不该和它们混在一个
// blob 里。分开放，误写也只影响观感。
#pragma once
#include <stdint.h>

namespace settings {

// 亮度 6 档（20..255），下标 0..5
constexpr int BRIGHT_LEVELS = 6;
extern const uint8_t BRIGHT_STEPS[BRIGHT_LEVELS];   // 20,60,100,150,200,255

// 熄屏：0 = 不熄
constexpr int DIM_COUNT = 6;
extern const uint16_t DIM_STEPS[DIM_COUNT];         // 0,10,20,30,60,120

// 自动启动：0 = 关
constexpr int AUTO_COUNT = 5;
extern const uint16_t AUTO_STEPS[AUTO_COUNT];       // 0,3,6,10,15

// 主题色 4 种
constexpr int THEME_COUNT = 4;

struct Data {
    uint8_t  brightIdx = 4;    // 200
    uint8_t  dimIdx    = 3;    // 30 s
    uint8_t  autoIdx   = 2;    // 6 s
    uint8_t  ch        = 1;
    uint8_t  themeIdx  = 0;    // 0 青 / 1 蓝 / 2 橙 / 3 紫
};

Data&       d();
const Data& get();

void load();          // 首次访问自动调用
void save();
void factory();       // 恢复默认并落盘

uint8_t  bright();    // BRIGHT_STEPS[brightIdx]
int      dimMs();     // 0 = 不熄屏
uint32_t autoMs();    // 0 = 不自动启动

const char* themeName(int idx);

}  // namespace settings
