// Passport Launcher —— AI Passport（ESP32-C3）上的独立启动器 / 刷机器
//
// 为什么单独做一个 app：原来的"接收固件"是嵌在 CapTalk 里的，要刷机必须先有
// 一份能跑起来的 CapTalk、再从它的设置页进接收态。一旦设备里装的是别的固件
// （官方 OEM、或者 CapTalk 被人刷坏了），就完全没法再无线刷 —— 只能插线。
//
// Launcher 常驻 app0（ota_0），用户固件放 ota_1：
//   · 上电先进 Launcher，倒计时结束自动切到 ota_1 启动用户固件
//   · 用户固件启动后立刻把 otadata 指回 Launcher（见 firmware5 的 slot 钩子），
//     所以**任何复位都会先经过 Launcher** —— 这就是"刷坏了还能自己救"的基础
//   · Launcher 切槽前记一次 try，用户固件跑起来后清掉；连续 3 次没清就停住不再自动启动
//
// 硬件与 captalk 相同（同一块板），所以 bsp/lcd/btn/ui 直接从 firmware5 搬。
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace cfg {

constexpr const char* FW_NAME = "Passport Launcher";
constexpr const char* FW_VERSION = "2.2.7";   // 预擦整片 + HELLO ACK 延后 30ms（半双工撞车）；发送端 HELLO 窗口 16s

constexpr int W = 240;
constexpr int H = 320;

// ui.cpp 沿用 captalk 的布局常量名
constexpr int STATUS_H = 22;
constexpr int BODY_Y = STATUS_H + 2;
constexpr int BAR_H = 44;
constexpr int BAR_Y = H - BAR_H;
constexpr int MARGIN = 8;

// ── RGB888 -> RGB565（与 CapTalk 同一套视觉语言）──────────────
constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) {
  return (uint16_t)(((uint16_t)(r & 0xF8) << 8) | ((uint16_t)(g & 0xFC) << 3) | (b >> 3));
}

constexpr uint16_t BG = rgb(10, 14, 19);
constexpr uint16_t SURFACE = rgb(19, 26, 34);
constexpr uint16_t SURFACE2 = rgb(30, 41, 52);
constexpr uint16_t LINE = rgb(41, 53, 67);
constexpr uint16_t TEXT = rgb(230, 237, 243);
constexpr uint16_t MUTED = rgb(139, 152, 165);
constexpr uint16_t DIM = rgb(84, 96, 110);
constexpr uint16_t ACCENT = rgb(53, 208, 186);
constexpr uint16_t BLUE = rgb(78, 168, 255);
constexpr uint16_t WARN = rgb(255, 180, 84);
constexpr uint16_t DANGER = rgb(255, 92, 92);
constexpr uint16_t OK = rgb(82, 210, 115);

// ── 槽约定（分区表不动，沿用现有的 app0 / ota_1）────────────────
constexpr uint32_t MAX_IMG = 0x180000u;   // 单个 app 槽 1.5MB
constexpr uint8_t  TARGET_CHIP = 5;       // ESP32-C3
constexpr uint8_t  DEF_CHANNEL = 1;       // ESP-NOW 信道

// 自动启动倒计时（无操作时）
constexpr uint32_t AUTO_LAUNCH_MS = 6000;
// 连续几次没等到"用户固件报到"就停止自动启动
constexpr uint8_t  MAX_BAD = 6;
// 接收窗口默认时长
constexpr uint32_t ARM_WINDOW_MS = 600000;   // 10 分钟，够人慢慢操作

}  // namespace cfg
