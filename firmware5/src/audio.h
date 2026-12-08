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
uint32_t recStarve();            // 本次录音里 i2s_read 空手而归的次数（供数断了的判据）
uint32_t recTicks();             // 本次录音 recTick 被调了几次（主循环有没有在转）
uint32_t recFrames();            // 本次录音累计读到的帧数（16k 下应≈时长×16000）
const uint8_t* recBuf();          // 录到的 μ-law（发送时 g_link 直接引用它）

// ── 播放 ──────────────────────────────────────────────
// play() 是阻塞版，只给调试命令用。主循环必须用 playStart + playStep：
// 一条 3 秒的语音若阻塞主循环，这 3 秒里按键不被采样、串口不响应、发件箱不推进，
// 对讲机最常见的"听完马上按住回话"会被整段吞掉。
bool playStart(const uint8_t* ulaw, size_t n);  // 只登记，立刻返回
bool playStep();                                // 主循环每圈调一次；true = 还在播
bool play(const uint8_t* ulaw, size_t n);       // 阻塞版（调试用）
bool playing();
uint32_t playCount();            // 累计开始播放次数（"收到语音有没有去放"的判据，只增不减）
uint32_t playGainX100();         // 最近一次播放的归一化增益（百分比，100 = 不动）
int32_t  playPeak();             // 最近一次播放的原始峰值（0..32767）
void stopPlay();
void beep(float hz, int ms, int amp = 6000);   // amp=峰值，最小 0（数字静音）
void sweep(float f0, float f1, int ms, int amp = 8000);  // 扫频，用来分辨数字失真/喇叭失真
void altTone(int ms, int amp = 16000);   // 交替 ±amp：听感频率 = 采样率/2，直接读出真实采样率

// ── 自测：边放边录（把"破音"变成可量化的谐波失真）────────
bool beepDump(float hz, int ms, int amp = 9000);  // 放音的同时录回麦克风
const int16_t* micBuf();          // 录到的单声道样本
int  micLen();
int  hwRate();                    // 硬件采样率（≠ 协议的 codec::RATE，别混用）
float i2sRate();                  // 驱动自己反算的实际采样率（i2s_get_clk 读回）

// ── 录放闭环：说一句 → 立刻放出来（验证麦克风唯一可靠的办法）──
// 去直流 + 归一化后回放，所以麦克风增益偏大偏小都听得见。
bool recPlay(int ms, int target = 18000,
             int* peakOut = nullptr, int* nOut = nullptr, double* ratioOut = nullptr);

// ── 原始 RX 转储：不经解释的 16 位字序列，PC 侧可同时试多种解帧 ──
bool rawDump(int ms, float hz = 0, int amp = 16000);
const int16_t* rawBuf();
int  rawLen();

// ── 录放闭环自检（不需要耳朵）──────────────────────────────
// 麦克风听一段 hz → 原样回放 → 用 DAC2ADC 回环把回放再录一遍。
// magA/magB 是两次录音里 hz 的幅度；两者都不为零说明"录音+回放"整条链通了。
bool loopCheck(float hz, int ms, int amp,
               int* magA, int* magB, int* rmsA, int* rmsB);

// ── 寄存器信噪比扫描（找采集底噪的最优点，不靠猜寄存器语义）──
// 对 reg 从 lo 到 hi 每 step 取一个值，各测一次「静音 rms」与「放 hz 时的
// DFT 幅度」，结果写进 out（最多 cap 条），返回条数（-1 = 音频没就绪）。
// 扫完会自动恢复已知良好配置，调用方不用善后。
struct SnrRow { uint8_t val; int noise; int mag; };
int snrScan(uint8_t reg, uint8_t lo, uint8_t hi, int step,
            float hz, int ms, int amp, SnrRow* out, int cap);

// ── 时钟路径（现场可切换，用来二选一定根因）──────────────
// 两条路的差别只在「内部 MCLK 从哪来」，目标都是 256×fs = 2.048MHz：
//   pin  —— 官方 AI Passport 路线：LEDC 在 GPIO6 上产生 2.048MHz，
//            REG01=0x3F（MCLK 取引脚），REG02=0x00（pre_multi=1x）
//   bclk —— 社区路线（M5Unified/Cardputer ADV 同款 ES8311）：
//            不用 MCLK 引脚，REG01=0xB5（MCLK 取 BCLK），
//            REG02=0x18（pre_multi=8x）。BCLK=32×fs，×8 正好 256×fs。
// ⚠ 0x01 与 0x02 必须成对改。只改 0x01 不改 0x02，等于把 32×fs 当 256×fs 用，
//    DAC 时钟慢 8 倍 —— 出来就是「咕噜咕噜 / 沙沙」。
bool clockFromPin();
bool clockFromBclk();
void ledcMclk(bool on);          // 调试用：强制启用/关闭 LEDC 那条 MCLK
int  mclkLedcHz();               // LEDC 通道实测频率，0 = 没配出来（判据，别靠猜）
int  mclkRes();                  // 实际用了几 bit 分辨率，0 = 全部失败

// ── 调试（没有硬件时的唯一手段）────────────────────────
bool regWrite(uint8_t reg, uint8_t val);
int  regRead(uint8_t reg);       // -1 = 没应答
// 时钟测量会把 I2S 的 DOUT/BCLK/WS/MCLK 引脚改成输入（RMT 要采），
// 量完必须调用这个把引脚还原，否则之后不出声。
bool restorePins();

}  // namespace audio
