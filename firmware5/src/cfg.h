// CapTalk Passport 全局布局与配色（240x320 竖屏）
//
// 竖屏不是把 240x135 横过来就完事：横屏是"一行能放 18 个汉字"，竖屏是"能放 15 行"。
// 所以聊天页从"宽而矮"变成"窄而高"，气泡宽度变窄、可容纳的消息条数翻倍。
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace cfg {

constexpr const char* FW_NAME = "CapTalk";
constexpr const char* FW_VERSION = "0.4.10";   // fwb.h 的 MAX_HELLO_TRY 跟到 30（与 6/7 三份一致），行为不变

constexpr int W = 240;
constexpr int H = 320;

// ── 布局 ────────────────────────────────────────────────
constexpr int STATUS_H = 22;                  // 顶部状态条 0..21
constexpr int BODY_Y = STATUS_H + 2;          // 24
constexpr int BAR_H = 52;                     // 底部操作条
constexpr int BAR_Y = H - BAR_H;              // 268
constexpr int BODY_H = BAR_Y - BODY_Y;        // 244

constexpr int MARGIN = 8;                     // 左右留白
constexpr int TEXT_W = W - MARGIN * 2;        // 224
constexpr int LINE_H = 16;                    // 12px 字 + 4 行距

// ── RGB888 -> RGB565 ───────────────────────────────────
constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) {
  return (uint16_t)(((uint16_t)(r & 0xF8) << 8) | ((uint16_t)(g & 0xFC) << 3) | (b >> 3));
}

// 和 CapLab / CapChat / CapTalk 同一套视觉语言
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

// ── 容量上限（C3 只有 400KB SRAM 且无 PSRAM，每个数字都要省）────────
constexpr int MSG_MAX = 32;        // 历史条数（循环覆盖）
constexpr int MSG_TEXT = 160;      // 单条文本上限（字节）
constexpr int OUT_MAX = 8;         // 发件箱槽位
constexpr int VOICE_MAX_SEC = 3;   // 语音上限（8kHz μ-law → 24KB）
constexpr int VOICE_BUF = 8000 * VOICE_MAX_SEC;
// 重组缓冲**必须 >= 最大消息**（语音条 = VOICE_BUF + 4 字节头）。
// 原来这里写 6144，而 3 秒语音是 24004 字节 —— 每一条语音都会被分片层
// 当"超容量"丢掉，而且日志上看不出是收不全还是根本没在收。
constexpr int RX_CAP = VOICE_BUF + 1024;

/* 一条语音条的**整条载荷**（4 字节头 + 音频）装不装得下。
 *
 * 判据必须「减去头再比 VOICE_BUF」。整条录满 3 秒 = 24000 音频 + 4 头 = 24004，
 * 拿 24004 直接比 VOICE_BUF(24000) 会差 4 个字节，**恰好录满的那条被整条丢掉**；
 * 而 1.5 秒、2 秒的一直好，所以这个 bug 只在按住满 3 秒时出现
 * （现场表现：对方 rxMsgs+1、rxfrag 一路涨，屏幕上什么都没有）。
 * 抽成 constexpr 让主机自检能直接断言，不再靠"记得减头"。 */
constexpr bool voicePayloadFits(size_t payload) {
  return payload > 4 && (payload - 4) <= (size_t)VOICE_BUF;
}

}  // namespace cfg
