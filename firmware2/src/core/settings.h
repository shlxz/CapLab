// 设置项：全部落 NVS（命名空间 "app"，与 1.5.1 同名同键，升级不丢配置）
#pragma once
#include <stdint.h>

namespace core {

struct Settings {
    uint8_t band     = 1;    // CapBand，1 = 433
    bool    tx       = false;
    bool    en       = false;  // 界面英文
    uint8_t bright   = 110;    // 8~255
    uint8_t vol      = 128;    // 0~255
    uint8_t sleepSec = 0;      // 0 = 不自动息屏
};

Settings& settings();

void loadSettings();
void saveSettings();

// 亮度/音量这类会连着按的项，只在内存里改并标记脏，由主循环节流落盘。
// 直接每按一次就 saveSettings() 会把 NVS 的擦写寿命当纸用。
void flushSettings();
bool settingsDirty();

// 亮度/音量/语言这类“立即生效 + 持久化”的原子动作，避免每个 App 都写一遍
void setBright(uint8_t v);
void setVolume(uint8_t v);
void toggleLang();

}  // namespace core
