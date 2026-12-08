/* G.711 μ-law 编解码 —— CapTalk 语音条的唯一编码
 *
 * 为什么是 μ-law 而不是 ADPCM / Opus：
 *   1 B/样本，一行查表就能实现，任何语言任何平台都能跑出同样的字节。
 *   跨平台一致性比音质重要得多（规范 §6 写死了这一条）。
 *   8bit μ-law 主观音质接近 12bit 线性 PCM，电话就是这样，够用。
 *
 * 采样率 8000 Hz、单声道，与规范一致。
 */
#pragma once
#include <stdint.h>
#include <stddef.h>

namespace codec {

constexpr uint8_t CODEC_ULAW = 1;      // 规范 §3 的 codecs bit0
// 协议层采样率：8kHz μ-law，与 Cardputer 版互通，不能改。
// ⚠ 硬件采样率是另一件事（audio.cpp 的 kHwRate = 16000，官方 BSP 的默认值）：
//    codec 内部 DAC 在 16k 下过采样率才正常，8k 时重建滤波器工作点很差。
//    两者由播放/录音路径上的 2× 插值、2× 抽取衔接，协议字节流仍是 8k。
constexpr int     RATE       = 8000;

// 语音条的 body 布局：[durMs:2 LE][codec:1][reserved:1][payload...]
constexpr size_t HDR = 4;

uint8_t  ulawEncode(int16_t pcm);
int16_t  ulawDecode(uint8_t u);

// 原地压缩：dst 可以与 src 重叠，只要 dst <= src（1B/样本 vs 2B/样本）
size_t encode(const int16_t* src, size_t n, uint8_t* dst);
void   decode(const uint8_t* src, size_t n, int16_t* dst);

}  // namespace codec
