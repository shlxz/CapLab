// M0 探测固件：一次烧录，三件事全测
//
//  1) ENV III  —— 读 SHT30 真实温湿度（0x44），并把 QMP6988（0x70）的 chip-id / OTP 原始值打出来
//  2) ToF      —— 读 model id 区分 VL53L0X（0xC0=0xEE）与 VL53L1X（0x010F=0xEACC）
//  3) Unit IR  —— Grove 上没有任何 I2C 器件时，把 G1/G2 当输入抓边沿，按遥控器就能看出哪根是 RX
//
// 为什么要"没有 I2C 器件才抓边沿"：IR 插在 Grove 上时，G1/G2 是普通 GPIO；
// 但插 ENV III / ToF 时这两根是 I2C 的 SCL/SDA，此时挂中断会把总线搞乱。
//
// 引脚（已实测）：Grove SDA=GPIO2，SCL=GPIO1。

#include <Arduino.h>
#include <Wire.h>

namespace {

constexpr int PIN_SDA = 2;
constexpr int PIN_SCL = 1;

constexpr uint8_t ADDR_SHT30 = 0x44;
constexpr uint8_t ADDR_QMP6988 = 0x70;
constexpr uint8_t ADDR_TOF = 0x29;

volatile uint32_t g_edges_g1 = 0;
volatile uint32_t g_edges_g2 = 0;
bool g_irIsrAttached = false;

void IRAM_ATTR onEdgeG1() { ++g_edges_g1; }
void IRAM_ATTR onEdgeG2() { ++g_edges_g2; }

bool i2cPresent(uint8_t addr) {
    Wire.beginTransmission(addr);
    return Wire.endTransmission() == 0;
}

bool i2cRead8(uint8_t addr, uint8_t reg, uint8_t* buf, size_t len) {
    Wire.beginTransmission(addr);
    Wire.write(reg);
    if (Wire.endTransmission(false) != 0) return false;
    if (Wire.requestFrom((int)addr, (int)len) != (int)len) return false;
    for (size_t i = 0; i < len; ++i) buf[i] = (uint8_t)Wire.read();
    return true;
}

// 16 位寄存器（VL53L1X 用）
bool i2cReadReg16(uint8_t addr, uint16_t reg, uint8_t* buf, size_t len) {
    Wire.beginTransmission(addr);
    Wire.write((uint8_t)(reg >> 8));
    Wire.write((uint8_t)(reg & 0xFF));
    if (Wire.endTransmission(false) != 0) return false;
    if (Wire.requestFrom((int)addr, (int)len) != (int)len) return false;
    for (size_t i = 0; i < len; ++i) buf[i] = (uint8_t)Wire.read();
    return true;
}

// ---------- SHT30 ----------
void probeSht30() {
    Wire.beginTransmission(ADDR_SHT30);
    Wire.write(0x24);  // 单次测量，高重复性，不拉伸时钟
    Wire.write(0x00);
    if (Wire.endTransmission() != 0) {
        Serial.println("  SHT30: command NAK");
        return;
    }
    delay(20);
    uint8_t b[6] = {0};
    if (Wire.requestFrom((int)ADDR_SHT30, 6) != 6) {
        Serial.println("  SHT30: read short");
        return;
    }
    for (int i = 0; i < 6; ++i) b[i] = (uint8_t)Wire.read();

    const uint16_t rawT = (uint16_t)((b[0] << 8) | b[1]);
    const uint16_t rawH = (uint16_t)((b[3] << 8) | b[4]);
    const float t = -45.0f + 175.0f * (float)rawT / 65535.0f;
    const float rh = 100.0f * (float)rawH / 65535.0f;

    // 合理性断言：室温 10~40℃、湿度 10~95% 才算"读到真数"
    const bool sane = (t > 5.0f && t < 45.0f) && (rh > 5.0f && rh < 99.0f);
    Serial.printf("  SHT30: T=%.2f C  RH=%.2f %%  raw=%u/%u  %s\n", t, rh, rawT, rawH,
                  sane ? "OK" : "SUSPECT");
}

// ---------- QMP6988 ----------
void probeQmp6988() {
    uint8_t id[2] = {0};
    if (i2cRead8(ADDR_QMP6988, 0xD1, id, 1)) {
        Serial.printf("  QMP6988 chip-id[0xD1]=0x%02X\n", id[0]);
    } else {
        Serial.println("  QMP6988 chip-id read NAK");
    }
    uint8_t otp[7] = {0};
    if (i2cRead8(ADDR_QMP6988, 0xD2, otp, 7)) {
        Serial.printf("  QMP6988 OTP[0xD2..0xD8]=%02X %02X %02X %02X %02X %02X %02X\n",
                      otp[0], otp[1], otp[2], otp[3], otp[4], otp[5], otp[6]);
    }
}

// ---------- ToF ----------
void probeTof() {
    uint8_t model = 0;
    if (i2cRead8(ADDR_TOF, 0xC0, &model, 1)) {
        Serial.printf("  ToF: reg0xC0=0x%02X %s\n", model,
                      model == 0xEE ? "(VL53L0X)" : "");
    } else {
        Serial.println("  ToF: reg0xC0 NAK");
    }

    uint8_t id16[2] = {0};
    if (i2cReadReg16(ADDR_TOF, 0x010F, id16, 2)) {
        const uint16_t dev = (uint16_t)((id16[0] << 8) | id16[1]);
        Serial.printf("  ToF: reg0x010F=0x%04X %s\n", dev,
                      dev == 0xEACC ? "(VL53L1X)" : "");
    } else {
        Serial.println("  ToF: reg0x010F NAK");
    }
}

// ---------- IR 边沿计数 ----------
void attachIrProbe() {
    if (g_irIsrAttached) return;
    pinMode(PIN_SDA, INPUT_PULLUP);
    pinMode(PIN_SCL, INPUT_PULLUP);
    attachInterrupt(digitalPinToInterrupt(PIN_SDA), onEdgeG1, CHANGE);
    attachInterrupt(digitalPinToInterrupt(PIN_SCL), onEdgeG2, CHANGE);
    g_irIsrAttached = true;
    Serial.println("  IR mode: G1/G2 已设为输入，按遥控器看哪根跳变");
}

void detachIrProbe() {
    if (!g_irIsrAttached) return;
    detachInterrupt(digitalPinToInterrupt(PIN_SDA));
    detachInterrupt(digitalPinToInterrupt(PIN_SCL));
    g_irIsrAttached = false;
}

}  // namespace

void setup() {
    Serial.begin(115200);
    delay(400);
    Wire.begin(PIN_SDA, PIN_SCL, 100000);
    Serial.println();
    Serial.println("=== M0 probe: ENV III / ToF / Unit IR ===");
    Serial.println();
}

void loop() {
    // 关键：上一轮可能进过 IR 模式（pinMode 覆盖了引脚复用），每轮开头必须重建 I2C
    // 否则后面插任何 I2C 器件都会"看不见" —— 这个坑实测踩过一次。
    if (g_irIsrAttached) detachIrProbe();
    Wire.end();
    Wire.begin(PIN_SDA, PIN_SCL, 100000);
    delay(5);

    const bool hasSht = i2cPresent(ADDR_SHT30);
    const bool hasQmp = i2cPresent(ADDR_QMP6988);
    const bool hasTof = i2cPresent(ADDR_TOF);

    static uint32_t lastReport = 0;
    const uint32_t now = millis();

    if (hasSht || hasQmp || hasTof) {
        if (now - lastReport > 2000) {
            lastReport = now;
            Serial.printf("[%lus] I2C: SHT30=%d QMP=%d ToF=%d\n",
                          (unsigned long)(now / 1000), hasSht, hasQmp, hasTof);
            if (hasSht) probeSht30();
            if (hasQmp) probeQmp6988();
            if (hasTof) probeTof();
            Serial.println();
        }
        delay(200);
        return;
    }

    // Grove 上没有 I2C 器件 → 当红外探针用。
    // 必须先 Wire.end() 放掉外设，再改引脚功能，否则 I2C 外设还占着引脚。
    Wire.end();
    attachIrProbe();
    g_edges_g1 = 0;
    g_edges_g2 = 0;
    delay(3000);

    const uint32_t e1 = g_edges_g1;
    const uint32_t e2 = g_edges_g2;
    if (e1 || e2) {
        Serial.printf("[IR] 3s 内 G1=%lu 边沿, G2=%lu 边沿  → RX 更可能是 %s\n",
                      (unsigned long)e1, (unsigned long)e2,
                      e1 > e2 ? "G1" : (e2 > e1 ? "G2" : "未知（两边同时跳）"));
    } else {
        Serial.println("[IR] 3s 内无边沿（未接 IR / 未按遥控 / 该 Unit 是 I2C 型）");
    }
    detachIrProbe();
}
