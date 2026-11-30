// ENV III 驱动（SHT30 + QMP6988），手写、零外部依赖
//
// 为什么不直接用 m5stack/M5Unit-ENV：
//   * 那个库自带 I2C_Class，会自己 Wire.begin(sda,scl)，和 GrovePort 抢总线；
//   * 它的 QMP6988 校准地址是 0xA0（25 字节），而 M0 探测时读的 0xD2 整天全 0，
//     正是因为地址错——这段踩坑记录留在 硬件验证报告 §2.2。
//
// 实测（2026-11-29，ENV III 直插 Grove）：
//   SHT30  0x44：21.60~21.63 ℃ / 49.2~50.1 %RH
//   QMP6988 0x70：chip-id 0x5C，校准区 0xA0..0xB8
#pragma once
#include <stdint.h>

namespace hal {
namespace env3 {

struct Data {
    bool  shtOk    = false;   // 本次读数有效
    bool  qmpOk    = false;
    float tempC    = 0;       // SHT30 优先，缺失时退回 QMP6988
    float rh       = 0;       // %
    float pressHpa = 0;       // hPa
    float altM     = 0;       // 相对 1013.25 hPa 的海拔
    uint32_t stamp = 0;       // millis()
};

// 探测 + 初始化（QMP6988 会做软复位并读 25 字节校准，约 30 ms）
// 返回：在线器件数（0 = 没插）
int begin();

// 采样一次。内部自带 acquireI2C/releaseI2C，可在渲染循环里直接调。
bool read(Data& out);

bool present();          // begin() 之后是否至少有一个器件
bool shtPresent();
bool qmpPresent();

// 拔插后调用：丢掉校准数据，下次 begin() 重新读
void invalidate();

// 临时诊断：把最近一次 QMP 读数的原始值与中间量打到串口
void dump();

}  // namespace env3
}  // namespace hal
