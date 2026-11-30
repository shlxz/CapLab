#include "hal/units/tof.h"

#include <Arduino.h>
#include <VL53L1X.h>

#include "hal/grove_port.h"

namespace hal {
namespace tof {
namespace {

VL53L1X s_sensor;
bool    s_ready = false;
uint16_t s_budget = 100;     // ms，Long 模式最小 33 ms

bool bringUp() {
    GrovePort::acquireI2C();
    const bool ok = s_sensor.init();
    if (!ok) { GrovePort::releaseI2C(); return false; }

    // Long 模式量程 4 m，最小 timing budget 33 ms。
    // 关键：不能开连续模式。这块 VL53L1X 在连续模式下 GPIO 中断恒为有效电平，
    // dataReady() 一直返回 true，但 RESULT 寄存器并未更新 → 读出来恒为 0
    // （表现为 status=0 / mm=0 / timeout=0，极易误判成“正常但距离为 0”）。
    // 改为每次按需触发单次测量（阻塞约 budget ms），实测稳定出数。
    s_sensor.setDistanceMode(VL53L1X::Long);
    const bool budgetOk = s_sensor.setMeasurementTimingBudget(s_budget * 1000);
    s_sensor.stopContinuous();

    // 上电/init 后的第一帧必然无效（ST 的 VHV 校准还没落地），
    // 不丢弃的话会稳定读到 mm=0，看起来像器件坏了。
    s_sensor.readRangeSingleMillimeters();
    s_sensor.timeoutOccurred();

    GrovePort::releaseI2C();

    Serial.printf("[tof] init ok budget=%ums set=%d\n", (unsigned)s_budget, (int)budgetOk);
    return true;
}

}  // namespace

int begin() {
    GrovePort::acquireI2C();
    const bool onBus = GrovePort::probe(0x29);
    GrovePort::releaseI2C();
    if (!onBus) {
        s_ready = false;
        return 0;
    }
    s_ready = bringUp();
    return s_ready ? 1 : 0;
}

bool present() { return s_ready; }

void invalidate() {
    s_ready = false;
    GrovePort::acquireI2C();
    s_sensor.stopContinuous();
    GrovePort::releaseI2C();
}

void setTimingBudget(uint16_t ms) {
    if (ms < 33) ms = 33;
    if (ms > 1000) ms = 1000;
    s_budget = ms;
    if (s_ready) {
        GrovePort::acquireI2C();
        s_sensor.setMeasurementTimingBudget(s_budget * 1000);
        GrovePort::releaseI2C();
    }
}

bool read(Reading& out) {
    out = Reading{};
    if (!s_ready) return false;

    uint16_t mm = 0;
    uint8_t  st = 255;

    // 最多两跳：偶发 0 结果多为弱回波残帧，重测一次即可，不必让上层等三帧
    for (int attempt = 0; attempt < 2; ++attempt) {
        GrovePort::acquireI2C();
        // readRangeSingleMillimeters 内部：清中断 → 触发单次 → 轮询 dataReady → 取结果
        mm = s_sensor.readRangeSingleMillimeters();
        out.timeout = s_sensor.timeoutOccurred();
        st = (uint8_t)s_sensor.ranging_data.range_status;
        GrovePort::releaseI2C();

        if (mm > 0 || out.timeout) break;
        delay(5);
    }

    out.status = st;
    out.mm     = mm;

    // 不能只认 status==0：暗光/远距时 VL53L1X 频繁报 SignalFail(2) 或 7，
    // 但 range_mm 依然准确（实测 2643 mm 就在 status=0/2 之间跳）。
    // 真正不可用的是超时、超出 4 m 量程、以及低于约 30 mm 的饱和读数。
    out.ok = (!out.timeout && mm >= 30 && mm <= 4200);
    if (out.timeout) s_ready = false;    // 真掉线才复位；单帧失败不复位
    return out.ok;
}

// 兼容旧接口：连续模式已移除，singleShot 与 read 等价
bool singleShot(Reading& out) { return read(out); }

}  // namespace tof
}  // namespace hal
