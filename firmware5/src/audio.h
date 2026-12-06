// 音频：ES8311 codec + I2S 全双工（8kHz / 16bit 单声道 / μ-law 8bit 上线）
//
// 这层是 Passport 移植里**唯一没法用现成代码验证**的部分：Cardputer ADV 上
// 音频是 M5Unified 调好的（同一个 0x18 器件），这里换了 I2S 引脚、换了上电时序，
// 只能照 esp-adf 的 es8311 驱动把寄存器表搬过来。
//
// 三个关键事实（踩错就不出声）：
//   1. 8kHz 必须走 **MCLK 引脚**。走 SCLK 内部推算会得到 256kHz，系数表里没有这行，
//      es8311 直接初始化失败。
//   2. MCLK 必须是系数表里的频率。2.048MHz = 256×8000，pre_div=1、pre_multi=0，
//      对应 0x02=0x00，是最干净的一行。
//   3. ES8311 作 **slave**（REG00 bit6=0），BCLK/LRCK 由 ESP32 输出。
//
// ⚠ 本文件的寄存器值未经实机验证（手上没有硬件）。为此留了 `areg`/`ard`/`amic`
//   三个串口命令，上机第一件事就是照 docs 里的步骤逐条校准。
#pragma once
#include <stdint.h>
#include <stddef.h>

namespace audio {

bool begin();                    // I2C + I2S + ES8311；失败也不致命（没声音还能用文本）
bool ok();                       // codec 是否应答过

void setVol(int v);              // 0..100
int  vol();

// ── 录音 ──────────────────────────────────────────────
bool recStart();
void recTick();                  // 主循环调：把 I2S 里的样本搬进缓冲（μ-law）
int  recStop();                  // 返回录到的 μ-law 字节数
bool recording();
int  recMs();                    // 已录时长
int  peak();                     // 本次录音的峰值（0..32767），用于判断麦克风是否工作
const uint8_t* recBuf();          // 录到的 μ-law（发送时 g_link 直接引用它）
const uint8_t* recBuf();          // 录到的 μ-law（发送时 g_link 直接引用它）

// ── 播放 ──────────────────────────────────────────────
bool play(const uint8_t* ulaw, size_t n);
bool playing();
void stopPlay();
void beep(float hz, int ms);

// ── 调试（没有硬件时的唯一手段）────────────────────────
bool regWrite(uint8_t reg, uint8_t val);
int  regRead(uint8_t reg);       // -1 = 没应答

}  // namespace audio
