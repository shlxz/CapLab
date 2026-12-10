// AP-Flasher 配置
#pragma once

#include <stdint.h>

namespace cfg {

constexpr const char* FW_VERSION = "1.0.6";   // 补 M5Cardputer.update()：键盘之前完全没刷新（全键无响应）

// 屏幕（Cardputer ADV 是 240×135 横屏）
constexpr int W = 240;
constexpr int H = 135;

// 配色（RGB565）—— 与 captalk 保持同一套视觉语气
constexpr uint16_t BG     = 0x0000;
constexpr uint16_t FG     = 0xEF5D;
constexpr uint16_t DIMFG  = 0x8410;
constexpr uint16_t ACC    = 0x05FF;   // 青
constexpr uint16_t OK     = 0x07E0;
constexpr uint16_t WARN   = 0xFE60;
constexpr uint16_t ERR    = 0xF800;
constexpr uint16_t PANEL  = 0x2104;

// 固件放置目录（SD 卡根）
constexpr const char* DIR = "/apfw";

// Passport 的 app 槽容量：手术后的 app0/ota_1 各 1.5MB
constexpr uint32_t MAX_IMG = 0x180000u;

// 目标芯片：ESP32-C3
constexpr uint16_t TARGET_CHIP = 5;

// 默认信道（必须与 Passport 一致；Passport 默认 ch1 + 组 427）
constexpr uint8_t DEF_CHANNEL = 1;

// SD 引脚（Cardputer ADV，与 ime.cpp 同一组）
constexpr int PIN_SCK  = 40;
constexpr int PIN_MISO = 39;
constexpr int PIN_MOSI = 14;
constexpr int PIN_CS   = 12;

}  // namespace cfg
