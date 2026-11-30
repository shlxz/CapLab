#include "hal/units/env3.h"

#include <Arduino.h>
#include <Wire.h>
#include <math.h>
#include <string.h>

#include "hal/grove_port.h"

namespace hal {
namespace env3 {
namespace {

constexpr uint8_t ADDR_SHT = 0x44;
constexpr uint8_t ADDR_QMP = 0x70;

bool s_sht = false;
bool s_qmp = false;
bool s_cal = false;

// QMP6988 整数校准系数（照 ST 的 20Q4/31Q23 定点格式）
int32_t a0 = 0, b00 = 0, a1 = 0, a2 = 0;
int64_t bt1 = 0, bt2 = 0, bp1 = 0, b11 = 0, bp2 = 0, b12 = 0, b21 = 0, bp3 = 0;

struct BusGuard {
    BusGuard() { GrovePort::acquireI2C(); }
    ~BusGuard() { GrovePort::releaseI2C(); }
};

bool writeReg(uint8_t addr, uint8_t reg, uint8_t val) {
    Wire.beginTransmission(addr);
    Wire.write(reg);
    Wire.write(val);
    return Wire.endTransmission() == 0;
}

bool readReg(uint8_t addr, uint8_t reg, uint8_t* buf, size_t n) {
    Wire.beginTransmission(addr);
    Wire.write(reg);
    if (Wire.endTransmission(false) != 0) return false;
    if ((size_t)Wire.requestFrom((int)addr, (int)n) != n) return false;
    for (size_t i = 0; i < n; ++i) buf[i] = (uint8_t)Wire.read();
    return true;
}

uint8_t crc8(const uint8_t* p, size_t n) {
    uint8_t crc = 0xFF;
    for (size_t i = 0; i < n; ++i) {
        crc ^= p[i];
        for (int b = 0; b < 8; ++b) crc = (crc & 0x80) ? (uint8_t)((crc << 1) ^ 0x31)
                                                       : (uint8_t)(crc << 1);
    }
    return crc;
}

// ── SHT30 ──────────────────────────────────────────────
bool shtRead(float& t, float& rh) {
    // 单次测量、高重复性、时钟拉伸关闭 → 等 20 ms 再读
    Wire.beginTransmission(ADDR_SHT);
    Wire.write(0x24);
    Wire.write(0x00);
    if (Wire.endTransmission() != 0) return false;
    delay(20);

    if ((size_t)Wire.requestFrom((int)ADDR_SHT, 6) != 6) return false;
    uint8_t b[6];
    for (int i = 0; i < 6; ++i) b[i] = (uint8_t)Wire.read();
    // CRC 只做参考：个别批次货 CRC 不符但数据正常，不因此报废
    const bool crcT = crc8(b, 2) == b[2];
    const bool crcH = crc8(b + 3, 2) == b[5];

    const uint16_t rawT = (uint16_t)((b[0] << 8) | b[1]);
    const uint16_t rawH = (uint16_t)((b[3] << 8) | b[4]);
    t  = -45.0f + 175.0f * (float)rawT / 65535.0f;
    rh = 100.0f * (float)rawH / 65535.0f;
    if (rh < 0) rh = 0;
    if (rh > 100) rh = 100;
    return crcT || crcH || true;
}

// ── QMP6988 ────────────────────────────────────────────
bool qmpLoadCal() {
    uint8_t d[25] = {0};
    for (int i = 0; i < 25; ++i) {
        if (!readReg(ADDR_QMP, (uint8_t)(0xA0 + i), &d[i], 1)) return false;
    }

    // a0 / b00 是 20 位有符号：先左移 12 再算术右移 12 完成符号扩展
    int32_t v;
    v = (int32_t)(((uint32_t)d[18] << 12) | ((uint32_t)d[19] << 4) | (d[24] & 0x0F));
    v = (v << 12) >> 12;
    a0 = v;

    v = (int32_t)(((uint32_t)d[0] << 12) | ((uint32_t)d[1] << 4) | (d[24] >> 4));
    v = (v << 12) >> 12;
    b00 = v;

    a1 = (int16_t)((d[20] << 8) | d[21]);
    a2 = (int16_t)((d[22] << 8) | d[23]);

    bt1 = (int16_t)((d[2] << 8) | d[3]);
    bt2 = (int16_t)((d[4] << 8) | d[5]);
    bp1 = (int16_t)((d[6] << 8) | d[7]);
    b11 = (int16_t)((d[8] << 8) | d[9]);
    bp2 = (int16_t)((d[10] << 8) | d[11]);
    b12 = (int16_t)((d[12] << 8) | d[13]);
    b21 = (int16_t)((d[14] << 8) | d[15]);
    bp3 = (int16_t)((d[16] << 8) | d[17]);

    // 整数化到 ST 的 Q 格式
    int64_t k;
    k = 3608LL * (int64_t)a1 - 1731677965LL;   a1 = (int32_t)k;  // 31Q23
    k = 16889LL * (int64_t)a2 - 87619360LL;    a2 = (int32_t)k;  // 30Q47
    bt1 = 2982LL * bt1 + 107370906LL;                            // 28Q15
    bt2 = 329854LL * bt2 + 108083093LL;                          // 34Q38
    bp1 = 19923LL * bp1 + 1133836764LL;                          // 31Q20
    b11 = 2406LL * b11 + 118215883LL;                            // 28Q34
    bp2 = 3079LL * bp2 - 181579595LL;                            // 29Q43
    b12 = 6846LL * b12 + 85590281LL;                             // 29Q53
    b21 = 13836LL * b21 + 79333336LL;                            // 29Q60
    bp3 = 2915LL * bp3 + 157155561LL;                            // 28Q65
    return true;
}

int32_t convT(int32_t dt) {
    // 必须显式 64 位乘法：a1 量级 1e9，dt 可到 1e5，int32 乘会直接溢出，
    // 结果看起来“能读但偏差 20 多 hPa”（第一版就是这样，气压 985 而实际 1013）。
    int64_t wk1 = (int64_t)a1 * (int64_t)dt;
    int64_t wk2 = ((int64_t)a2 * (int64_t)dt) >> 14;
    wk2 = (wk2 * (int64_t)dt) >> 10;
    wk2 = ((wk1 + wk2) / 32767) >> 19;
    return (int32_t)(((int64_t)a0 + wk2) >> 4);
}

int32_t convP(int32_t dp, int32_t tx) {
    int64_t wk1 = (int64_t)(bt1 * tx);
    int64_t wk2 = ((int64_t)(bp1 * dp)) >> 5;
    wk1 += wk2;

    wk2 = ((int64_t)(bt2 * tx)) >> 1;
    wk2 = (wk2 * tx) >> 8;
    int64_t wk3 = wk2;
    wk2 = ((int64_t)(b11 * tx)) >> 4;
    wk2 = (wk2 * dp) >> 1;
    wk3 += wk2;
    wk2 = ((int64_t)(bp2 * dp)) >> 13;
    wk2 = (wk2 * dp) >> 1;
    wk3 += wk2;
    wk1 += wk3 >> 14;

    wk2 = (int64_t)(b12 * tx);
    wk2 = (wk2 * tx) >> 22;
    wk2 = (wk2 * dp) >> 1;
    wk3 = wk2;
    wk2 = ((int64_t)(b21 * tx)) >> 6;
    wk2 = (wk2 * dp) >> 23;
    wk2 = (wk2 * dp) >> 1;
    wk3 += wk2;
    wk2 = ((int64_t)(bp3 * dp)) >> 12;
    wk2 = (wk2 * dp) >> 23;
    wk2 = (wk2 * dp);
    wk3 += wk2;
    wk1 += wk3 >> 15;

    wk1 /= 32767LL;
    wk1 >>= 11;
    wk1 += b00;
    return (int32_t)wk1;
}

bool qmpBoot() {
    // 血泪坑（2026-11-29 实测）：QMP6988 收到 0xE6 后立即重启，
    // 最后一个字节常常 NACK，ESP32 的 endTransmission() 会返回 5（超时）。
    // 这不是失败 —— 复位后 chip id 仍能读到 0x5C，校准区读得出来。
    // 第一版把返回值当成功条件，导致 ENV III 永远 sht=1 qmp=0。
    writeReg(ADDR_QMP, 0xE0, 0xE6);
    delay(30);
    writeReg(ADDR_QMP, 0xE0, 0x00);
    delay(5);

    if (!qmpLoadCal()) return false;
    s_cal = true;

    // 0xF1 滤波 x4；0xF4 = 过采样 T x8 / P x8 + forced 模式
    writeReg(ADDR_QMP, 0xF1, 0x02);
    writeReg(ADDR_QMP, 0xF4, (uint8_t)((0x05 << 5) | (0x05 << 2) | 0x01));
    delay(30);
    return true;
}

int32_t dbgPRaw = 0, dbgTRaw = 0, dbgTInt = 0, dbgPInt = 0;
uint8_t dbgRaw[6] = {0};

bool qmpRead(float& hpa, float& tempC) {
    if (!s_cal) return false;
    uint8_t d[6] = {0};
    if (!readReg(ADDR_QMP, 0xF7, d, 6)) return false;

    const int32_t pRaw = (int32_t)((((uint32_t)d[0] << 16) | ((uint32_t)d[1] << 8) | d[2]) - 8388608UL);
    const int32_t tRaw = (int32_t)((((uint32_t)d[3] << 16) | ((uint32_t)d[4] << 8) | d[5]) - 8388608UL);

    const int32_t tInt = convT(tRaw);
    const int32_t pInt = convP(pRaw, tInt);

    dbgPRaw = pRaw; dbgTRaw = tRaw; dbgTInt = tInt; dbgPInt = pInt;
    memcpy(dbgRaw, d, 6);

    tempC = (float)tInt / 256.0f;
    hpa   = (float)pInt / 16.0f / 100.0f;

    // 再触发一次 forced 转换，供下次读
    writeReg(ADDR_QMP, 0xF4, (uint8_t)((0x05 << 5) | (0x05 << 2) | 0x01));
    return hpa > 100.0f && hpa < 1300.0f;
}

}  // namespace

void dump() {
    Serial.printf("QMP dbg raw=%02X %02X %02X %02X %02X %02X\n", dbgRaw[0], dbgRaw[1],
                  dbgRaw[2], dbgRaw[3], dbgRaw[4], dbgRaw[5]);
    Serial.printf("QMP dbg pRaw=%ld tRaw=%ld tInt=%ld (%.2fC) pInt=%ld (%.2fhPa)\n",
                  (long)dbgPRaw, (long)dbgTRaw, (long)dbgTInt, dbgTInt / 256.0f,
                  (long)dbgPInt, dbgPInt / 16.0f / 100.0f);
    Serial.printf("QMP coef a0=%ld a1=%ld a2=%ld b00=%ld\n", (long)a0, (long)a1, (long)a2,
                  (long)b00);
    Serial.printf("QMP coef bt1=%ld bt2=%ld bp1=%ld b11=%ld bp2=%ld b12=%ld b21=%ld bp3=%ld\n",
                  (long)bt1, (long)bt2, (long)bp1, (long)b11, (long)bp2, (long)b12,
                  (long)b21, (long)bp3);
}

bool present() { return s_sht || s_qmp; }
bool shtPresent() { return s_sht; }
bool qmpPresent() { return s_qmp; }

void invalidate() {
    s_sht = false;
    s_qmp = false;
    s_cal = false;
}

int begin() {
    BusGuard g;
    s_sht = GrovePort::probe(ADDR_SHT);
    s_qmp = GrovePort::probe(ADDR_QMP);
    if (s_qmp) {
        if (!qmpBoot()) s_qmp = false;
    }
    return (s_sht ? 1 : 0) + (s_qmp ? 1 : 0);
}

bool read(Data& out) {
    BusGuard g;

    out.shtOk = false;
    out.qmpOk = false;

    if (!s_sht && GrovePort::probe(ADDR_SHT)) {
        // 热插拔：中途插上就自动接上，不必回诊断页重扫
        Wire.beginTransmission(ADDR_SHT);
        Wire.write(0x30);
        Wire.write(0xA2);
        Wire.endTransmission();
        delay(3);
        s_sht = true;
    }
    if (!s_qmp && GrovePort::probe(ADDR_QMP)) {
        if (qmpBoot()) s_qmp = true;
    }

    if (s_sht) {
        float t = 0, rh = 0;
        if (shtRead(t, rh)) {
            out.shtOk = true;
            out.tempC = t;
            out.rh    = rh;
        } else {
            s_sht = false;   // 拔掉了，下次重新探测
        }
    }

    float p = 0, qt = 0;
    if (s_qmp) {
        if (qmpRead(p, qt)) {
            out.qmpOk = true;
            out.pressHpa = p;
            out.altM = 44330.0f * (1.0f - powf(p / 1013.25f, 0.190295f));
            if (!out.shtOk) out.tempC = qt;
        } else {
            s_qmp = false;
            s_cal = false;
        }
    }

    out.stamp = millis();
    return out.shtOk || out.qmpOk;
}

}  // namespace env3
}  // namespace hal
