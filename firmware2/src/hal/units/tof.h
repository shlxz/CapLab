// Laser ToF 驱动（实测为 VL53L1X，不是 L0X）
//
// 为什么用 pololu/VL53L1X 而不是自己写寄存器序列：
//   VL53L1X 的初始化包含固件补丁、SPAD 标定、几十个私有寄存器，
//   自己写相当于把 ST 的 API 抄一遍（近千行）。这个库只持有一个 TwoWire*
//   指针，不调用 Wire.begin()，因此与 GrovePort 完全兼容。
//
// 实测（2026-11-29）：0x29 应答，reg 0x010F = 0xEACC → VL53L1X（4 m 量程）。
// 若换成 VL53L0X，这里会 init 失败（L0X 没有 0x010F），不会误判成好数据。
#pragma once
#include <stdint.h>

namespace hal {
namespace tof {

struct Reading {
    bool     ok   = false;
    uint16_t mm   = 0;
    uint8_t  status = 255;   // 0 = RangeValid
    bool     timeout = false;
};

int  begin();            // 1 = 就绪，0 = 不在线
bool present();
bool read(Reading& out); // 非阻塞：取最近一次连续测量的结果
bool singleShot(Reading& out);  // 诊断用：停连续、做一次阻塞测量（最可靠）
void invalidate();       // 拔掉后复位状态，允许热插拔重新初始化
void setTimingBudget(uint16_t ms);   // 20~1000，默认 100

}  // namespace tof
}  // namespace hal
