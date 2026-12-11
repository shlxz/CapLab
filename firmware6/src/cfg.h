// AP-Flasher 配置
#pragma once

#include <stdint.h>

namespace cfg {

constexpr const char* FW_VERSION = "1.1.2";   // HELLO 等 16 秒（1.3MB 镜像的 esp_ota_begin 要擦 8~10 秒）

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

/* 等接收端「校验回执」的上限。
 *
 * A_DONE 是接收端**收到最后一个字节**就回的，此时它才刚开始 esp_ota_end
 * （整包结构校验）+ 读回 1.2MB 算 SHA-256，真机实测 0.3~0.9 秒。
 * 所以在拿到回执之前，界面只能说"字节到了"，不能说"装好了" —— 那正是旧版
 * 结果页那句免责声明的由来。1.1 起接收端校验完会补发一帧 BYE 报结论，
 * 这个窗口就是等它的。超过就按"没收到回执"处理（不谎报成功）。 */
constexpr uint32_t VERIFY_WAIT_MS = 4000;

// 应用层扩展的 BYE 帧（与 Launcher 的 fwbsrv 约定，见 docs/AP-Flasher-协议.md）
constexpr uint8_t BYE_MAGIC = 0xF9;   // fwb::MAGIC_CTRL
constexpr uint8_t BYE_TYPE  = 0x04;   // fwb::T_BYE
constexpr uint8_t BYE_OK    = 0;      // 校验通过、已切槽
constexpr uint8_t BYE_BAD   = 1;      // 校验失败、未切槽（旧固件仍在）

// SD 引脚（Cardputer ADV，与 ime.cpp 同一组）
constexpr int PIN_SCK  = 40;
constexpr int PIN_MISO = 39;
constexpr int PIN_MOSI = 14;
constexpr int PIN_CS   = 12;

}  // namespace cfg
