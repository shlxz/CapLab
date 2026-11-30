// 最小 ToF 验证：只做 I2C + VL53L1X，不碰 App 框架。
// 目的：把「驱动写错」和「硬件读不到」彻底分开。
#include <Arduino.h>
#include <M5Cardputer.h>
#include <VL53L1X.h>
#include <Wire.h>

VL53L1X sensor;

static void dumpRaw(const char* tag) {
    auto rd8 = [](uint16_t reg) -> int {
        Wire.beginTransmission(0x29);
        Wire.write((uint8_t)(reg >> 8));
        Wire.write((uint8_t)(reg & 0xFF));
        if (Wire.endTransmission(false) != 0) return -1;
        if (Wire.requestFrom(0x29, 1) != 1) return -2;
        return Wire.read();
    };
    auto rd16 = [](uint16_t reg) -> int {
        Wire.beginTransmission(0x29);
        Wire.write((uint8_t)(reg >> 8));
        Wire.write((uint8_t)(reg & 0xFF));
        if (Wire.endTransmission(false) != 0) return -1;
        if (Wire.requestFrom(0x29, 2) != 2) return -2;
        int v = Wire.read() << 8;
        v |= Wire.read();
        return v;
    };
    Serial.printf("[%s] model=0x%04X gpio_tio=0x%02X int=0x%02X rstat=0x%02X mm=%d\n", tag,
                  rd16(0x010F), rd8(0x0031), rd8(0x0087), rd8(0x0089), rd16(0x0096));
}

void setup() {
    M5Cardputer.begin();
    Serial.begin(115200);
    delay(400);

    Wire.begin(2, 1, 100000);
    Wire.setTimeOut(50);

    Serial.println("\n=== toftest ===");
    Wire.beginTransmission(0x29);
    const bool ack = (Wire.endTransmission() == 0);
    Serial.printf("probe 0x29 ack=%d\n", (int)ack);

    dumpRaw("before-init");

    // 官方示例的标准顺序
    sensor.setTimeout(500);
    if (!sensor.init()) {
        Serial.println("init FAILED");
    } else {
        Serial.println("init OK");
    }
    sensor.setDistanceMode(VL53L1X::Long);
    Serial.printf("budget set=%d\n", (int)sensor.setMeasurementTimingBudget(100000));

    dumpRaw("after-init");
    Serial.println("--- 开始单次测量，每 700 ms 一次 ---");
}

void loop() {
    static uint32_t n = 0;
    const uint16_t mm = sensor.readRangeSingleMillimeters();
    const uint8_t st = (uint8_t)sensor.ranging_data.range_status;
    const bool to = sensor.timeoutOccurred();
    Serial.printf("#%lu mm=%u status=%u timeout=%d peak=%u ambient=%u\n", (unsigned long)n++, mm,
                  st, (int)to, (unsigned)sensor.ranging_data.peak_signal_count_rate_MCPS,
                  (unsigned)sensor.ranging_data.ambient_count_rate_MCPS);
    if (n % 5 == 0) dumpRaw("raw");
    delay(700);
}
