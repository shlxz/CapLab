// Cardputer ADV · Grove 口 I2C 扫描器
//
// 目的：M0 阶段确认「哪个 GPIO 是 Grove 的 SDA/SCL」以及「每个 Unit 的真实 I2C 地址」。
// 做法：不猜引脚 —— 把 Cardputer 上可能的端口引脚组合逐个扫一遍（正反两种顺序都试），
//       这样既能找到 Grove 口，也能顺便确认 M5.getPin(port_a_*) 在 ADV 上的实际映射。
//
// 输出示例：
//   [G1/G2] 2 device(s):  0x44 SHT3x(温湿度)  0x70 QMP6988(气压)/PaHub(mux)
//
// 每 3 秒重扫，插拔 Unit 后自动刷新；只在结果变化时打印，避免刷屏。

#include <Arduino.h>
#include <Wire.h>
#include <cstring>

namespace {

struct Candidate {
    int sda;
    int scl;
    const char* label;
};

// 覆盖 Cardputer 可能出现的 PORT.A/B/C 引脚组合，正反顺序各一份。
// 注意：19/20 是 USB，43/44 是 UART0，绝不放进来自找麻烦。
constexpr Candidate kCandidates[] = {
    {1, 2, "G1/G2"},
    {2, 1, "G2/G1"},
    {8, 9, "G8/G9"},
    {9, 8, "G9/G8"},
    {17, 18, "G17/G18"},
    {18, 17, "G18/G17"},
};
constexpr size_t kCandidateCount = sizeof(kCandidates) / sizeof(kCandidates[0]);
constexpr size_t kMaxPerBus = 16;

constexpr uint8_t kAddrFirst = 0x08;
constexpr uint8_t kAddrLast = 0x77;

// 已知地址 → 器件名。0x70 同时是 QMP6988 和 PaHub 的默认地址，两个都提示。
const char* guess(uint8_t addr) {
    switch (addr) {
        case 0x24: return "PN532";
        case 0x29: return "VL53L0X/L1X(ToF)";
        case 0x38: return "AHT20/PCF8574";
        case 0x3C: return "SSD1306(OLED)";
        case 0x40: return "PbHub/INA219";
        case 0x44: return "SHT3x(温湿度)";
        case 0x51: return "PCF8563(RTC)";
        case 0x68: return "MPU6886(IMU)";
        case 0x69: return "MPU6886(IMU/AD0)";
        case 0x70: return "QMP6988(气压)/PaHub(mux)";
        case 0x76: return "BMP280(气压)";
        default:   return "unknown";
    }
}

struct ScanResult {
    size_t count;
    uint8_t addr[kMaxPerBus];
};

ScanResult scanBus(int sda, int scl) {
    ScanResult r{};
    Wire.end();
    // 100kHz：验证阶段求稳，400k 在排线/压降情况下容易误码
    Wire.begin(sda, scl, 100000);
    delay(5);

    for (uint8_t a = kAddrFirst; a <= kAddrLast; ++a) {
        Wire.beginTransmission(a);
        if (Wire.endTransmission() == 0 && r.count < kMaxPerBus) {
            r.addr[r.count++] = a;
        }
    }
    return r;
}

}  // namespace

void setup() {
    Serial.begin(115200);
    delay(400);
    Serial.println();
    Serial.println("=== Cardputer ADV I2C scan (Grove / EXT candidates) ===");
    Serial.println("hot-plug a Unit, result reprints within 3s");
    Serial.println();
}

void loop() {
    static char lastSig[256] = {0};
    static bool firstRun = true;
    static uint32_t lastBeat = 0;

    ScanResult results[kCandidateCount];
    char sig[256] = {0};
    size_t total = 0;

    for (size_t i = 0; i < kCandidateCount; ++i) {
        results[i] = scanBus(kCandidates[i].sda, kCandidates[i].scl);
        total += results[i].count;

        char part[32];
        snprintf(part, sizeof(part), "%s=%u;", kCandidates[i].label,
                 (unsigned)results[i].count);
        strncat(sig, part, sizeof(sig) - strlen(sig) - 1);
    }

    const bool changed = firstRun || strcmp(sig, lastSig) != 0;
    const uint32_t now = millis();
    const bool beat = now - lastBeat > 10000;

    if (changed || beat) {
        lastBeat = now;
        if (changed) {
            firstRun = false;
            strncpy(lastSig, sig, sizeof(lastSig) - 1);
        }

        if (total == 0) {
            Serial.printf("[hb %lus] bus empty - check wiring / 5V / Grove cable\n",
                          (unsigned long)(now / 1000));
        }
        for (size_t i = 0; i < kCandidateCount; ++i) {
            if (results[i].count == 0) continue;
            Serial.printf("[%s] %u device(s):", kCandidates[i].label,
                          (unsigned)results[i].count);
            for (size_t k = 0; k < results[i].count; ++k) {
                Serial.printf("  0x%02X %s", results[i].addr[k],
                              guess(results[i].addr[k]));
            }
            Serial.println();
        }
        if (total > 0 && beat && !changed) {
            Serial.printf("[hb %lus] %u device(s) total\n",
                          (unsigned long)(now / 1000), (unsigned)total);
        }
    }

    Wire.end();
    delay(3000);
}
