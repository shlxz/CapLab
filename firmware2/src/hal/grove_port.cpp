#include "hal/grove_port.h"

#include <Arduino.h>
#include <Wire.h>

namespace hal {

// 实测：Cardputer ADV 的机身内部总线（0x18 音频 / 0x34 键盘 / 0x69 IMU）走 Wire1，
// 外部 Grove 口走 Wire（I2C_NUM_0）。用错总线会“扫到键盘扫不到 Unit”。
namespace {
PortMode s_mode  = PortMode::IDLE;
int      s_refs  = 0;
bool     s_busUp = false;

void busUp() {
    if (s_busUp) return;
    Wire.begin(GrovePort::PIN_SDA, GrovePort::PIN_SCL, 100000);
    Wire.setTimeOut(30);   // 器件不在时别让 probe 卡太久
    s_busUp = true;
}
}  // namespace

void GrovePort::begin() {
    busUp();
    s_mode = PortMode::I2C;
}

void GrovePort::end() {
    if (s_mode == PortMode::GPIO) releaseGpio();
    if (s_busUp) {
        Wire.end();
        s_busUp = false;
    }
    s_refs = 0;
    s_mode = PortMode::IDLE;
}

PortMode GrovePort::mode() { return s_mode; }

bool GrovePort::acquireI2C() {
    if (s_mode == PortMode::GPIO) {
        // 先拆中断、再重建总线 —— 顺序不能反
        pinMode(PIN_SDA, INPUT_PULLUP);
        pinMode(PIN_SCL, INPUT_PULLUP);
        s_busUp = false;
        busUp();
    } else {
        busUp();
    }
    s_mode = PortMode::I2C;
    ++s_refs;
    return true;
}

void GrovePort::releaseI2C() {
    if (s_refs > 0) --s_refs;
    // 故意不 end()：Grove 总线会让多个 App 反复开关，保持在线更稳
}

bool GrovePort::probe(uint8_t addr) {
    if (s_mode == PortMode::GPIO) acquireI2C();
    Wire.beginTransmission(addr);
    return Wire.endTransmission() == 0;
}

int GrovePort::scan(uint8_t* out, int max) {
    if (s_mode == PortMode::GPIO) acquireI2C();
    int n = 0;
    for (uint8_t a = 0x08; a <= 0x77; ++a) {
        Wire.beginTransmission(a);
        if (Wire.endTransmission() == 0) {
            if (n < max) out[n] = a;
            ++n;
        }
    }
    return n;
}

bool GrovePort::acquireGpio(uint8_t& rxPin, uint8_t& txPin) {
    // 必须按这个顺序：先放掉 I2C 外设，再改引脚功能
    if (s_busUp) {
        Wire.end();
        s_busUp = false;
    }
    s_refs = 0;
    pinMode(PIN_SDA, INPUT_PULLUP);
    pinMode(PIN_SCL, OUTPUT);
    digitalWrite(PIN_SCL, LOW);
    s_mode = PortMode::GPIO;
    rxPin = PIN_SDA;   // 实测：按遥控器时 G1(=GPIO2) 每帧 350 个边沿
    txPin = PIN_SCL;
    return true;
}

void GrovePort::releaseGpio() {
    if (s_mode != PortMode::GPIO) return;
    pinMode(PIN_SDA, INPUT_PULLUP);
    pinMode(PIN_SCL, INPUT_PULLUP);
    s_busUp = false;
    busUp();   // 显式重建，否则之后 probe 全是假阴性
    s_mode = PortMode::I2C;
}

}  // namespace hal
