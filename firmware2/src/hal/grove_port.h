// Grove 端口 HAL —— 把 M0 踩到的坑焊死在接口里
//
// 血的教训（2026-11-29，代价三轮采集作废）：
//   对已被 I2C 外设占用的引脚直接调 pinMode()，在 ESP32 上会覆盖引脚复用，
//   总线当场失效且**不会自己恢复**，之后插什么 I2C 器件都“看不见”。
//   → 因此所有引脚切换必须走本类，禁止 App 直接 pinMode / Wire.begin。
//
// 实测（硬件验证报告 §1.1）：Grove = SDA GPIO2 / SCL GPIO1，100kHz。
#pragma once
#include <stdint.h>

namespace hal {

enum class PortMode : uint8_t { IDLE, I2C, GPIO };

class GrovePort {
public:
    static constexpr uint8_t PIN_SDA = 2;   // 实测，别改
    static constexpr uint8_t PIN_SCL = 1;

    static void begin();              // 建总线（幂等）
    static void end();                // 彻底释放

    // ── I2C 模式 ────────────────────────────────
    static bool acquireI2C();         // 若当前是 GPIO 模式，先拆中断再重建总线
    static void releaseI2C();         // 引用计数归零时保留总线（省得反复 begin）
    static bool probe(uint8_t addr);  // 单地址 ACK 探测
    static int  scan(uint8_t* out, int max);  // 返回命中数

    // ── GPIO 模式（红外、单总线器件等）──────────
    static bool acquireGpio(uint8_t& rxPin, uint8_t& txPin);
    static void releaseGpio();

    static PortMode mode();
};

}  // namespace hal
