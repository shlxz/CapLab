// BookReader Passport —— 全局布局与配色（240x320 竖屏）
//
// 和 CapTalk 同一块板、同一套视觉语言，但用途完全不同：这里不联网、不录音，
// 只做一件事 —— 把内嵌的书按章读出来。少了 WiFi/ESP-NOW/音频三块，
// 省下的 flash 全部让给正文（见 book_data.h）。
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace cfg {

constexpr const char* FW_NAME = "BookReader";
constexpr const char* FW_VERSION = "0.1.0";

constexpr int W = 240;
constexpr int H = 320;

// ── 布局 ────────────────────────────────────────────────
constexpr int STATUS_H = 20;                  // 顶部状态条
constexpr int BODY_Y = STATUS_H + 2;          // 22
constexpr int FOOT_H = 18;                    // 底部进度条
constexpr int FOOT_Y = H - FOOT_H;            // 302
constexpr int BODY_H = FOOT_Y - BODY_Y;       // 280

constexpr int MARGIN = 6;                     // 正文左右留白
constexpr int TEXT_W = W - MARGIN * 2;        // 228 → 12px 字约 19 汉字/行
constexpr int LINE_H = 17;                    // 12px 字 + 5 行距
constexpr int LINES_PER_PAGE = BODY_H / LINE_H;   // 16 行/页

// ── RGB888 -> RGB565 ───────────────────────────────────
constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) {
  return (uint16_t)(((uint16_t)(r & 0xF8) << 8) | ((uint16_t)(g & 0xFC) << 3) | (b >> 3));
}

// 读长文的配色和聊天页不一样：底要更深、字要更亮，长时间看不刺眼
constexpr uint16_t BG      = rgb(8, 9, 12);
constexpr uint16_t SURFACE = rgb(17, 19, 24);
constexpr uint16_t SURFACE2 = rgb(28, 31, 38);
constexpr uint16_t LINE    = rgb(38, 42, 50);
constexpr uint16_t TEXT    = rgb(222, 226, 232);   // 正文：偏纸白，不是纯白
constexpr uint16_t MUTED   = rgb(136, 145, 158);
constexpr uint16_t DIM     = rgb(72, 80, 92);
constexpr uint16_t ACCENT  = rgb(212, 172, 108);   // 书签色（暖黄，替代 CapTalk 的青）
constexpr uint16_t WARN    = rgb(255, 180, 84);
constexpr uint16_t DANGER  = rgb(255, 92, 92);
constexpr uint16_t OK      = rgb(82, 210, 115);

// ── 阅读器上限（C3 只有 400KB SRAM 且无 PSRAM）──────────────
/* 解压缓冲必须是 32KB —— 不是"够长一章就行"。
 *
 * miniz 的 tinfl 有 32KB 的 LZ 字典窗口（TINFL_LZ_DICT_SIZE）。当输出缓冲
 * 不够 32KB 且没设 TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF 时，它把输出缓冲
 * 当**环形窗口**用，写到第 32768 字节就回绕 —— 24KB 的缓冲会被它一路踩出界，
 * 踩坏紧邻的全局变量，然后在一个毫不相干的地方 panic（实测：setup 打完
 * "setup done"、进 loop 第一帧就 core dump，backtrace 完全指不到这里）。
 * 所以这个数字只能往上不能往下。 */
constexpr int CHAP_BUF = 32 * 1024;
constexpr int PARA_LEN = 256;                 // 单段折行缓冲（一条原文行最多 ~200B）
constexpr int ROW_LEN = 96;                   // 一行最多 96 字节（≈30 汉字，远大于 19）

}  // namespace cfg
