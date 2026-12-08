#include "audio.h"
#include "bsp.h"
#include "cfg.h"
#include "codec.h"
#include <Arduino.h>
#include <Wire.h>
#include <driver/i2s.h>
#include <math.h>
#include <math.h>

namespace audio {

namespace {

// 录音缓冲：3 秒 × 8kHz = 24000 字节 μ-law。
// 静态分配 —— 上线后堆只剩几十 KB，24000 字节的 malloc 在碎片化之后会失败。
uint8_t  s_rec[cfg::VOICE_BUF];
size_t   s_recLen = 0;
bool     s_recOn = false;
uint32_t s_recAt = 0;
int      s_peak = 0;
// 录音时 i2s_read 空手而归的次数。录音时长对不上（按住 1.5 秒只录到 0.15 秒）
// 时，先看这个：涨得快 = I2S 供数断了 / 主循环没转；一直是 0 = 数据在但被别处吃掉。
uint32_t s_starve = 0;
// 抽取累加器：还没凑够 kUp 帧的左声道样本。必须跨 recTick 调用保留，
// 否则 i2s_read 回到零头帧数时这部分会被白白丢掉。
int16_t  s_acc[8];
int      s_accN = 0;
// 排错用：录音期间 recTick 被调了几次、实际读到多少帧。有这两个数才能分清
// "主循环没转"（tick 少）和 "I2S 供数慢"（tick 多但 frames 少）。
uint32_t s_tickN = 0;
uint32_t s_frames = 0;

bool     s_ok = false;
int      s_vol = 100;   // 播放端有归一化+软限幅兜底，DAC 可以开满（0.3.74 起）
bool     s_playing = false;

// beep 的写入统计（诊断用）：期望字节 / 实际被驱动接收的字节 / 出错次数
size_t   s_wrWant = 0;
size_t   s_wrGot = 0;
int      s_wrErr = 0;

// 硬件采样率与协议采样率是两件事：
//   协议（codec::RATE = 8000）—— μ-law 8k，和 Cardputer 版互通的字节流，不能改
//   硬件（kHwRate = 16000）    —— 官方 AI Passport BSP 的默认值
// 衔接靠播放时 2× 线性插值、录音时 2× 抽取（见 play / recTick）。
// 为什么硬件要 16k：ES8311 在 8×fs 下 DAC 重建滤波器的过采样比太低，工作点很差。
constexpr int kHwRate = 16000;
static_assert(kHwRate % codec::RATE == 0, "硬件采样率必须是协议采样率的整数倍");
constexpr int kUp = kHwRate / codec::RATE;      // 2

int16_t  s_mono[128];        // 协议域一块（8k 样本）
int16_t  s_pcm[512];         // 硬件域一块：128 × kUp × 2 声道 = 512 个 int16
int16_t  s_last = 0;         // 上采样跨块连续性

// ── 正弦查找表 ──────────────────────────────────────────
// ⚠ C3 是 RV32IMC，**没有硬件 FPU**，sinf() 走软件模拟，128 次就要几十毫秒。
// 播放循环里实时算三角函数 = DMA 断供 = 喇叭出碎片 = 听起来"破"。
// 512 点表 + 32 位相位累加器，每样本只有一次移位/查表/乘法。
constexpr int kSinN = 512;
static int16_t kSinTab[kSinN];
static bool    s_sinReady = false;

// 启动时填表。用 double 算一次，之后播放全部走整数。
void sinInit() {
  if (s_sinReady) return;
  for (int i = 0; i < kSinN; i++) {
    kSinTab[i] = (int16_t)(32767.0 * sin((double)i * 6.283185307179586 / (double)kSinN));
  }
  s_sinReady = true;
}

// 自测录音缓冲：放音的同时用 codec 的 ADC 把扬声器的声音录回来，
// 再把原始样本打回串口，由 PC 侧做 FFT 判断失真是在 DAC 之前还是之后。
// 4096 采样 @16k = 256ms，分析 1kHz 绰绰有余。
constexpr size_t kMicCap = 4096;
int16_t  s_mic[kMicCap];
size_t   s_micN = 0;

constexpr i2s_port_t kPort = I2S_NUM_0;

// 录音任务：专门阻塞读 RX。
// 为什么必须单独开任务：主循环里既要生成样本又要抽录音，只能非阻塞读，
// 抽不到就跳过 —— 结果数据有缺口，FFT 里出现一串 46.9Hz 间隔的梳状杂散，
// 完全盖住了真实信号（我就是靠这个错误数据误判过"RX 是坏的"）。
TaskHandle_t  s_recTask = nullptr;
volatile bool s_recStop = false;

void recTask(void*) {
  int16_t buf[256];
  while (!s_recStop && s_micN < kMicCap) {
    size_t got = 0;
    if (i2s_read(kPort, buf, sizeof buf, &got, pdMS_TO_TICKS(50)) != ESP_OK || !got) continue;
    const size_t frames = got / (2 * sizeof(int16_t));
    for (size_t k = 0; k < frames && s_micN < kMicCap; k++) s_mic[s_micN++] = buf[2 * k];
  }
  s_recTask = nullptr;
  vTaskDelete(nullptr);
}

// I2S 引脚配置的副本。RMT 测时钟时会把引脚改成输入，量完用它还原。
i2s_pin_config_t s_pins{};
// MCLK 由 LEDC 产生：旧 I2S 驱动在 C3 上不输出 MCLK，而这块板的 codec// 时钟是按「MCLK 引脚 + 256×fs」设计的。LEDC 用 80MHz APB 分频可以精确出
// 2.048MHz（80/2.048 = 39.0625 = 39 + 4/64），1 bit 分辨率只有 50% 占空比。
// ⚠ 通道不能选 0 或 1。Arduino 的映射是 timer = (chan/2) % 4，
//    通道 0 和 1 共用 timer 0 —— 而 timer 0 是屏幕背光的。选 1 号会去重配
//    背光的定时器（实测 ledcSetup 直接返回 0），MCLK 一个脉冲都没有。
//    通道 2 落在 timer 1，独立。
constexpr int kMclkCh  = 2;
constexpr int kMclkHz  = 256 * kHwRate;

// ledcSetup 返回的「实际频率」才是判据。⚠ 别用 ledcReadFreq：
// 它在 duty==0 时也返回 0，和「没配上」长得一模一样（这就是之前一直误判的原因）。
// 也别用 pinHz() 数边沿：digitalRead 一次 1~2µs，2MHz 跟不上。
uint32_t s_mclkFreq = 0;
uint8_t  s_mclkRes = 0;
bool     s_mclkOn = false;

void mclkBegin() {
  // 分辨率越小，占空比越接近 50%，频率也越准（div = 80M/(f·2^res)）。
  // 1 bit 最理想；个别芯片/时钟源下会被拒，所以逐档退让，并把结果记下来。
  double got = 0;
  const uint8_t tries[] = {1, 2, 4};
  for (size_t i = 0; i < sizeof tries; i++) {
    got = ledcSetup(kMclkCh, kMclkHz, tries[i]);
    if (got > 0) { s_mclkRes = tries[i]; break; }
  }
  ledcAttachPin(bsp::I2S_MCLK, kMclkCh);
  const uint8_t r = s_mclkRes ? s_mclkRes : 1;
  ledcWrite(kMclkCh, 1u << (r - 1));        // 50% 占空比
  s_mclkFreq = (uint32_t)(got + 0.5);
  s_mclkOn = got > 0;
}

void mclkStop() {
  if (!s_mclkOn) return;
  ledcWrite(kMclkCh, 0);
  ledcDetachPin(bsp::I2S_MCLK);
  pinMode(bsp::I2S_MCLK, INPUT);        // 交还高阻，别和 BCLK 路线抢
  s_mclkOn = false;
}

bool i2sBegin() {
  i2s_config_t c{};
  // 全双工：官方 BSP 就是一路 TX 一路 RX 共用 MCLK/BCLK/WS。
  // ⚠ 之前我判过「RX 坏了」，那个结论是错的，错在判据：
  //    我拿「峰值」比较（25800/25801/25792/25790 差不多）就认定是陈旧缓冲，
  //    但那些数里含着一个约 +25000 的**直流偏置**（ES8311 的 ADC 输出未去直流），
  //    有直流占满量程时峰值当然每次都一样。要去掉均值看交流成分才有意义。
  //    另一个判据也失效：我写 0x0E=0x00 以为是「关 ADC」，其实 REG0E 是
  //    「数字麦/模拟麦选择」（0=digital mic, 2=analog mic），关不掉 ADC。
  c.mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_TX | I2S_MODE_RX);
  c.sample_rate = kHwRate;             // 硬件域 16k（协议仍是 8k μ-law）
  c.bits_per_sample = I2S_BITS_PER_SAMPLE_16BIT;
  // 必须立体声双槽：官方 BSP 是 SLOT_MODE_STEREO / STD_SLOT_BOTH，
  // ES8311 从机按 32bit 帧解析；ONLY_LEFT 送出的帧结构不被认，结果完全没声音。
  c.channel_format = I2S_CHANNEL_FMT_RIGHT_LEFT;
  c.communication_format = I2S_COMM_FORMAT_STAND_I2S;
  c.intr_alloc_flags = ESP_INTR_FLAG_LEVEL1;
  // 官方 BSP 的数值：6 个描述符 × 240 帧 ≈ 90ms 缓冲（16k 立体声）。
  // 缓冲太小会在 CPU 忙的时候欠载，欠载处 tx_desc_auto_clear 补 0 →
  // 波形出现周期性缺口，听感就是"破"。宁可多给一点缓冲。
  c.dma_buf_count = 6;
  c.dma_buf_len = 240;
  c.use_apll = false;                  // C3 没有 APLL
  // ★ 关键：让 MCLK 由 I2S 外设自己产生，和 BCLK/LRCK 同源同相。
  //   之前用 LEDC 在 GPIO6 上硬凑 2.048MHz，和 I2S 的 BCLK 是两棵时钟树
  //   （LEDC 走 80MHz APB ÷19.53，还带小数分频抖动），两者互相滑移：
  //   codec 用 MCLK 敲内部 DAC 内插滤波器、用 BCLK 移位数据，滑移的结果就是
  //   「音调正确但波形周期性错乱」——听感上的"破"。这条路走不通，换回官方做法。
  c.mclk_multiple = I2S_MCLK_MULTIPLE_256;   // MCLK = 256 × fs
  c.tx_desc_auto_clear = true;         // 播完自动填 0，不炸响
  c.fixed_mclk = 0;                    // 需要 APLL，C3 没有
  if (i2s_driver_install(kPort, &c, 0, nullptr) != ESP_OK) return false;

  i2s_pin_config_t p{};
  // MCLK 也从 I2S 出，接 GPIO6（官方 bsp_pins.h 的 BSP_I2S_MCLK）。
  p.mck_io_num = bsp::I2S_MCLK;
  p.bck_io_num = bsp::I2S_BCLK;
  p.ws_io_num = bsp::I2S_WS;
  p.data_out_num = bsp::I2S_DOUT;
  p.data_in_num = bsp::I2S_DIN;      // 全双工（自测录音要用）
  s_pins = p;                        // 量时钟会把引脚改成输入，restorePins 要靠它还原
  if (i2s_set_pin(kPort, &p) != ESP_OK) return false;

  i2s_zero_dma_buffer(kPort);
  // ⚠ 必须显式启动：IDF 4.4 的旧 I2S 驱动在 install/set_clk 之后不会自己跑，
  // 不调这一句 BCLK/LRCK 全是 0Hz（用 GPIO 数边沿实测：bclk=20Hz lrck=0Hz）。
  // codec 作为从机收不到时钟，就只能自激出咕噜/沙沙/炸麦那种噪声。
  i2s_start(kPort);
  return true;
}

// ── ES8311 寄存器 ──────────────────────────────────────
// 表来自 esp-adf 的 es8311.c（8kHz/16bit/MCLK 引脚/2.048MHz 那一行）。
// 0x02/0x06/0x07 在官方实现里是读-改-写，这里是全新复位后的初值，直接写等价。
void i2cW(uint8_t reg, uint8_t val) {
  Wire.beginTransmission(bsp::ADDR_ES8311);
  Wire.write(reg);
  Wire.write(val);
  Wire.endTransmission();
}

// 时钟寄存器 REG01~REG08 —— 直接照官方表格换算，不再凭记忆写。
// 依据 esp-bsp es8311.c：coeff_div[] 里 {4096000, 16000} 那一行
//   {4096000, 16000, pre_div=0x01, pre_multi=0x00, adc_div=1, dac_div=1,
//    fs_mode=0, lrck_h=0x00, lrck_l=0xff, bclk_div=0x04, adc_osr=0x10, dac_osr=0x10}
// 换算公式（官方 es8311_sample_frequency_config）：
//   REG02 = (pre_div-1)<<5 | pre_multi<<3      → (1-1)<<5 | 0<<3 = 0x00
//   REG03 = fs_mode<<6 | adc_osr               → 0x10
//   REG04 = dac_osr                            → 0x10
//   REG05 = (adc_div-1)<<4 | (dac_div-1)       → 0x00
//   REG06 = 保留高 3 位 | (bclk_div-1)         → 0x03
//   REG07 = 保留高 2 位 | lrck_h               → 0x00
//   REG08 = lrck_l                             → 0xFF
void writeClockRegs(bool fromBclk) {
  // REG01：bit7=1 内部 MCLK 取 BCLK(SCK) 引脚；=0 取 MCLK 引脚。
  // 0x3F = 官方 mclk_from_mclk_pin=true 的写法；0xB5 取自 M5Unified 对
  // Cardputer ADV（同一颗 ES8311）的实测值。
  i2cW(0x01, fromBclk ? 0xB5 : 0x3F);
  // REG02：pre_multi 编码 0=1x 1=2x 2=4x 3=8x。
  // BCLK 路线 BCLK=32×fs，必须 ×8 才是 256×fs → 3<<3 = 0x18。
  i2cW(0x02, fromBclk ? 0x18 : 0x00);
  i2cW(0x03, 0x10);        // fs_mode=0, adc_osr=0x10
  i2cW(0x04, 0x10);        // dac_osr=0x10
  i2cW(0x05, 0x00);        // adc_div=1, dac_div=1
  i2cW(0x06, 0x03);        // bclk_div=4 → 写 4-1
  i2cW(0x07, 0x00);        // lrck_h=0
  i2cW(0x08, 0xFF);        // lrck_l=0xFF → LRCK = MCLK/256 = fs
}

bool es8311Init() {
  Wire.beginTransmission(bsp::ADDR_ES8311);
  if (Wire.endTransmission() != 0) return false;

  i2cW(0x00, 0x1F);        // 软复位到默认
  delay(20);
  i2cW(0x00, 0x00);
  i2cW(0x00, 0x80);        // 上电 + slave（bit6=0，BCLK/LRCK 由 ESP32 给）
  writeClockRegs(false);   // 默认走官方路线：MCLK 引脚 + LEDC 2.048MHz
  i2cW(0x09, 0x0C);        // SDPIN：16bit、I2S
  i2cW(0x0A, 0x0C);        // SDPOUT：16bit、I2S
  i2cW(0x0D, 0x01);        // 模拟电路上电
  i2cW(0x0E, 0x02);        // 模拟 PGA + ADC 调制器
  i2cW(0x12, 0x00);        // DAC 上电
  i2cW(0x13, 0x10);        // HP/喇叭驱动使能
  // ★ REG1C 是采集通路的开关，值必须是 0x62 而不是官方例程里的 0x6A。
  //   0x1C 的注释是「ADC equalizer + HPF s2」，0x6A 与 0x62 只差 bit3：
  //     · 0x6A（官方 esp-bsp / ESPHome 都写这个）→ ADC 输出满量程噪声，
  //       rms≈12000，对 PGA 增益(0x14)完全不敏感 → 模拟输入等于没接上；
  //     · 0x62（bit3=0）→ ADC 正常工作：静音 rms≈1800，放 1kHz 时 mag1k≈3000，
  //       而且噪声随 PGA 成比例变化（×1.9），对小喇叭的频响也敏感
  //       （300/600Hz 无响应、1k/2k 响应强）—— 是真实的声学路径。
  //   实测依据：把 0x1C 从 0x00 扫到 0xFF，逐个比较「PGA 最小 vs 最大」的
  //   噪声比，只有 0x60/0x62/0xE0/0xE2 四档有响应，其中 0x62 信噪比最好。
  //   ⚠ 0x44=0x48 是 DAC2ADC 测试回环（寄存器定义就叫 "dac2adc for test"），
  //     它能让 ADC 放出完美 1kHz，但那是自己的声音，不能当麦克风用。
  i2cW(0x1C, 0x62);
  i2cW(0x37, 0x08);        // DAC EQ 旁路
  i2cW(0x16, 0x04);        // ADC 默认值，实测动了就没响应，别改
  i2cW(0x1B, 0x0C);        // ADC HPF s1 + automute：关掉 0x1B 会只剩直流
  i2cW(0x17, 0xBF);        // ADC 增益（0 无噪声但也收不到声音，0xBF=0dB）
  i2cW(0x14, 0x1A);        // 模拟 MIC + 最大 PGA
  return true;
}

void applyVol() {
  // 0x32：0..255。0 是真静音（不是 -1dB），所以 vol=0 时直接写 0。
  const int v = (s_vol <= 0) ? 0 : (s_vol * 256 / 100 - 1);
  i2cW(0x32, (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v)));
}

// ── 闲置断电 ────────────────────────────────────────────
// 这块板的功放使能脚没接 MCU（BSP_I2S_PA_CTRL = -1，常通），所以只要 codec 的
// 模拟输出级还活着，扬声器就一直在响底噪。实测（2026-12-07，真机）：
//   · vol 0 不能消音 —— 噪声在 DAC 音量级之后
//   · 只关 0x13（扬声器驱动）不够，还是会嘶嘶
//   · 把 0x0D（模拟电路电源）也关掉才真的安静
// 于是做成"用之前上电、用完立刻断电"。代价是每次发声有个极短的建立时间，
// 换来闲置时一点声音都没有 —— 对戴在身上的设备这点更重要。
void codecOn() {
  i2cW(0x0D, 0x01);        // 模拟电路上电
  i2cW(0x13, 0x10);        // 扬声器/耳机驱动使能
  applyVol();              // 断电期间 0x32 可能回默认，重新写一遍
}

void codecOff() {
  i2cW(0x13, 0x00);        // 先断驱动
  i2cW(0x0D, 0x00);        // 再断模拟电源（顺序反了会有轻微噗声）
}

}  // namespace

bool begin() {
  Wire.begin(bsp::I2C_SDA, bsp::I2C_SCL, 100000);
  delay(10);
  sinInit();                // 正弦表必须在第一次播放之前填好
  // ⚠ 不再用 LEDC 造 MCLK：MCLK 现在由 I2S 外设出（见 i2sBegin 的 mclk_multiple）。
  //    mclkBegin() 留着，串口 `mclkledc 1` 可以在需要时把 LEDC 拉起来做对照。
  const bool i2sOk = i2sBegin();
  const bool codecOk = es8311Init();
  s_ok = i2sOk && codecOk;
  if (s_ok) codecOff();     // 上电即静音：没人说话的时候一点底噪都不许有
  return s_ok;
}

bool ok() { return s_ok; }
// 驱动按寄存器反算出来的真实采样率。我们配了 kHwRate，但实际分频可能
// 因为时钟源/槽数不同而差几倍 —— 播放耗时异常时先看这个，别猜。
float i2sRate() { return i2s_get_clk(kPort); }
void setVol(int v) { s_vol = v < 0 ? 0 : (v > 100 ? 100 : v); applyVol(); }
int  vol() { return s_vol; }

// ── 录音 ──────────────────────────────────────────────
// ── 上电建立期：必须整段丢弃 ──────────────────────────────
// 这是采集路上最容易被误判成"底噪很大"的东西，实测（2026-12-08）：
//   · codecOn() 之后立刻采 128ms：rms=2045、min=-12551、max=32643、过零只有 43 次
//   · 同一段 I2S 流上先让它稳 60ms 再采：rms=40（-58dBFS），全是正常底噪
// 也就是说那一大坨不是噪声，是**模拟工作点在建立**：0x0D 上电瞬间 ADC 的
// 偏置还没稳，HPF 输出一段大幅慢摆（低频、几乎不过零、正向偏移）。
// 后果有两个，都很实在：
//   1. 每条 PTT 语音开头都会"噗"一声（recStart 就是上电后立刻开录）；
//   2. 用 micstat 量底噪会量出 2000 多的假数字，然后一路去查不存在的噪声源。
// 所以凡是"上电后要立刻采"的地方，都先调这个：边读边扔，别让 DMA 积压。
static void drainFor(int ms) {
  int16_t tmp[256];
  size_t got = 0;
  const uint32_t t0 = millis();
  while ((int32_t)(millis() - t0) < ms) {
    if (i2s_read(kPort, tmp, sizeof tmp, &got, pdMS_TO_TICKS(20)) != ESP_OK || !got)
      delay(2);
  }
}

bool recStart() {
  if (!s_ok || s_recOn) return false;
  codecOn();                    // 录音要用 ADC，模拟电路必须上电
  drainFor(150);                // 等 ADC 工作点建立，这段整段扔掉（见 drainFor 注释）
  s_recLen = 0;
  s_peak = 0;
  s_starve = 0;
  s_accN = 0;
  s_tickN = 0;
  s_frames = 0;
  s_recOn = true;
  s_recAt = millis();
  // ⚠ 这里**故意不再调 i2s_zero_dma_buffer**：drainFor 已经把环里的旧数据抽干了，
  //   而清零之后硬件要 ~90ms 才填回新数据 —— 那 90ms 会被当成静音录进语音开头，
  //   表现出来就是"第一个字被吃掉"。现在最坏情况只是开头带 ~15ms 的按键前残音，
  //   比凭空少一截音节好得多。
  return true;
}

void recTick() {
  if (!s_recOn) return;
  // 硬件域 16k、立体声。一次读 512 个 int16 = 256 帧 = 16ms，
  // 再 2× 抽取（相邻两帧取平均）落到协议域 8k。
  int16_t buf[512];
  size_t got = 0;
  ++s_tickN;
  if (i2s_read(kPort, buf, sizeof buf, &got, 0) != ESP_OK || got == 0) { ++s_starve; return; }
  const size_t frames = got / (2 * sizeof(int16_t));   // 立体声帧数
  s_frames += frames;
  int16_t mono[128];
  size_t n = 0;
  // ★ 抽取必须带**跨调用的累加器**，不能要求每次读到的帧数正好是 kUp 的整数倍。
  //   i2s_read 有时只回到 1~3 帧（尤其设备跑了一阵、环里有零头的时候），
  //   旧写法 `n = frames / kUp` 把零头直接丢掉，而且 got!=0 所以 starve 也不涨：
  //   于是"按住 1.5 秒只录到 0.16 秒、starve 却一直是 0"—— 查了很久才明白
  //   问题不是没数据，是数据被自己丢掉了。
  for (size_t f = 0; f < frames; f++) {
    s_acc[s_accN++] = buf[2 * f];          // 左声道
    if (s_accN < kUp) continue;
    int sum = 0;
    for (int u = 0; u < kUp; u++) sum += s_acc[u];
    s_accN = 0;
    if (n < 128) mono[n++] = (int16_t)(sum / kUp);
  }
  // 去单点尖峰（3 点中值）：麦克风采集里混着孤立的全量程尖峰，
  // μ-law 会把它们编码成很响的咔哒声。中值只干掉单点异常，语音不受影响。
  if (n > 2) {
    int16_t prev = mono[0];
    for (size_t i = 1; i + 1 < n; i++) {
      const int16_t a = prev, b = mono[i], c = mono[i + 1];
      const int16_t lo = (a < b) ? a : b;
      const int16_t hi = (a < b) ? b : a;
      const int16_t med = (c < lo) ? lo : (c > hi ? hi : c);
      prev = mono[i];
      mono[i] = med;
    }
  }
  // 自适应限幅：这批样本的"平均幅度"是可靠基准，超出 8 倍的基本都是
  // 采集突发（实测宽度 1~17 个样本、直接顶到 32767），把它们夹回去。
  // 语音的峰值离平均幅度最多 4~5 倍，8 倍不会伤到正常音量。
  {
    int64_t acc = 0;
    for (size_t i = 0; i < n; i++) acc += (mono[i] < 0 ? -mono[i] : mono[i]);
    const int32_t meanAbs = n ? (int32_t)(acc / (int32_t)n) : 0;
    int32_t lim = meanAbs * 8 + 500;
    if (lim > 30000) lim = 30000;
    for (size_t i = 0; i < n; i++) {
      if (mono[i] > lim) mono[i] = (int16_t)lim;
      else if (mono[i] < -lim) mono[i] = (int16_t)-lim;
      const int v = mono[i] < 0 ? -mono[i] : mono[i];
      if (v > s_peak) s_peak = v;
    }
  }
  const size_t room = sizeof s_rec - s_recLen;
  const size_t take = n < room ? n : room;
  codec::encode(mono, take, s_rec + s_recLen);
  s_recLen += take;
  if (s_recLen >= sizeof s_rec) s_recOn = false;   // 到上限自动收工
}

int recStop() {
  if (!s_recOn) return (int)s_recLen;
  s_recOn = false;
  if (!s_playing) codecOff();
  return (int)s_recLen;
}

bool recording() { return s_recOn; }
int  recMs() { return (int)(s_recLen * 1000 / codec::RATE); }
int  peak() { return s_peak; }
uint32_t recStarve() { return s_starve; }
uint32_t recTicks() { return s_tickN; }
uint32_t recFrames() { return s_frames; }
const uint8_t* recBuf() { return s_rec; }

// ── 播放 ──────────────────────────────────────────────
// μ-law 是 8k 的，硬件跑 16k：每个输入样本插出 kUp 个输出样本（线性插值），
// 这样 codec 的 DAC 在 16×fs 以上的过采样比里工作，重建滤波器才正常。
//
// ★ 必须做成**非阻塞**的。原先整个 `play()` 是一个 while 循环，一条 3 秒的语音
//   就把主循环按住 3 秒：这期间按键不被采样、串口不响应、发件箱不推进。
//   对讲机最典型的动作恰恰是"听完对方一句马上按住回话"——那一按会被整段吞掉，
//   用户只会觉得"按键时好时坏"。所以拆成 playStart() + 主循环每圈一次 playStep()。
static const uint8_t* s_playSrc = nullptr;
static size_t s_playN = 0, s_playI = 0;
static uint32_t s_playEndAt = 0;      // 非 0 = 已经在收尾（等 DMA 排空）

/* 播放增益（Q12）。为什么需要它：DAC 开到 0 dB 之后总增益没有余量了，
 * 而 μ-law 解码本身接近满量程，直接播就是削波 —— 实测 amp=18000 时把
 * vol 从 70 拉到 100，三次谐波从 −12dB 涨到 0dB（对称削波的典型特征）。
 * 光加数字增益只会让削波更狠，所以做法是**先把峰值压到 −4dBFS，再把整体提上来**：
 * 这是限幅（limiter），不是加音量。
 *
 * ★ 上限从 16× 改成**按原始电平分档**（0.3.78）。16× 是上一轮为治"声音小"拍的板，
 *   方向对但过头：实测一条 2 秒**环境音**（peak=1884，−25dBFS）被乘 13.8× 顶到 26000，
 *   峰值一路进软膝、底噪一起抬 23dB —— 听起来就是"很响的炸麦，而且全是环境音"。
 *   关键在于**归一化的前提是"峰值代表内容"**，而低电平录音的峰值往往只是空调和敲击。
 *   所以分档：峰值越低，允许的放大越少。三档的边界来自实测——
 *   静音底噪 130~340 / 环境音 800~2000 / 正常语声 3000~12000。
 *   ⚠ 别再用抬上限治"小"：那治的是"录得小"，该去调录音侧（PGA / 录音端归一化）。 */
static constexpr int kTargetPeak = 20000;    // −4dBFS（原 −2dBFS，太贴顶，软膝没余量）

/* 峰值 → 允许的最大增益（Q12）。 */
static inline int32_t gainCeilQ12(int peak) {
  if (peak < 1200) return 4096;    // 1.0×：底噪 / 极弱。放大了也只是把噪声抬起来
  if (peak < 3000) return 8192;    // 2.0×：环境音 / 远处说话
  return 16384;                    // 4.0×：正常语声
}

static int32_t s_playGainQ12 = 4096;
static int32_t s_playPeak = 0;                   // 诊断用：这条语音的原始峰值

static int32_t calcGain(const uint8_t* ulaw, size_t n) {
  int peak = 0;
  for (size_t i = 0; i < n; i++) {
    int v = codec::ulawDecode(ulaw[i]);
    if (v < 0) v = -v;
    if (v > peak) peak = v;
  }
  s_playPeak = peak;
  if (peak <= 0) return 4096;
  int32_t g = (int32_t)((int64_t)kTargetPeak * 4096 / peak);
  const int32_t ceil = gainCeilQ12(peak);
  if (g > ceil) g = ceil;
  if (g < 1024) g = 1024;                        // 最多衰减到 0.25×，防爆音
  return g;
}

/* 软膝限幅：|v| ≤ 24000 完全线性（不动正常语音），超出部分按 x/(1+x)
 * 渐近到 32767，不会像硬 clip 那样突然折出满屏奇次谐波。 */
static inline int16_t softClip(int32_t v) {
  constexpr int32_t K = 24000, M = 32767;
  const int32_t a = v < 0 ? -v : v;
  if (a <= K) return (int16_t)v;
  const int32_t over = a - K, room = M - K;
  const int32_t y = K + (over * room) / (over + room);
  return (int16_t)(v < 0 ? -y : y);
}

uint32_t playGainX100() { return (uint32_t)((int64_t)s_playGainQ12 * 100 / 4096); }
int32_t  playPeak()     { return s_playPeak; }

static void playChunk() {
  size_t take = s_playN - s_playI;
  if (take > 128) take = 128;
  codec::decode(s_playSrc + s_playI, take, s_mono);
  // 2× 线性插值：mid 是 (prev+cur)/2，cur 原样输出。s_last 跨块保持，
  // 否则每块接缝处会有一个台阶 → 周期性的"咔"，听起来像破音。
  for (size_t k = 0; k < take; k++) {
    const int16_t cur = softClip(((int32_t)s_mono[k] * s_playGainQ12) >> 12);
    const int16_t mid = (int16_t)(((int)s_last + (int)cur) / 2);
    s_pcm[(2 * k) * 2 + 0] = mid;
    s_pcm[(2 * k) * 2 + 1] = mid;
    s_pcm[(2 * k + 1) * 2 + 0] = cur;
    s_pcm[(2 * k + 1) * 2 + 1] = cur;
    s_last = cur;
  }
  size_t written = 0;
  i2s_write(kPort, s_pcm, take * kUp * 2 * sizeof(int16_t), &written, portMAX_DELAY);
  s_playI += take;
}

/* 累计"开始播放"的次数。外部想断言"收到语音有没有真的去放"时，
 * 只看 `play=0/1` 是来不及的：一条 2 秒语音，脚本读一次 stat 就过去了，
 * 于是永远读到 play=0（假失败）。计数只增不减，什么时刻读都成立。 */
static uint32_t s_playCount = 0;
uint32_t playCount() { return s_playCount; }

bool playStart(const uint8_t* ulaw, size_t n) {
  if (!s_ok || !ulaw || !n) return false;
  codecOn();
  s_playSrc = ulaw;
  s_playN = n;
  s_playI = 0;
  s_playEndAt = 0;
  s_playGainQ12 = calcGain(ulaw, n);   // 24KB 扫一遍约 1~2ms，只在开播时做一次
  s_playing = true;
  ++s_playCount;
#ifdef ARDUINO
  Serial.printf("play n=%u peek=%d gain=%u%%\n", (unsigned)n, (int)s_playPeak,
                (unsigned)playGainX100());
#endif
  return true;
}

bool playStep() {
  if (!s_playing) return false;
  if (s_playI < s_playN) { playChunk(); return true; }
  // 收尾：DMA 环里还有最多 ~90ms 没放完。立刻 i2s_zero_dma_buffer 等于把尾巴
  // 硬切掉（最后半个字没了），等它排空再断电。
  if (!s_playEndAt) { s_playEndAt = millis() + 100; return true; }
  if ((int32_t)(millis() - s_playEndAt) < 0) return true;
  s_playEndAt = 0;
  i2s_zero_dma_buffer(kPort);
  s_playing = false;
  if (!s_recOn) codecOff();
  return false;
}

// 阻塞版：给调试命令（vfake/自检）用。主循环里一律用 playStart + playStep。
bool play(const uint8_t* ulaw, size_t n) {
  if (!playStart(ulaw, n)) return false;
  while (playStep()) delay(1);
  return true;
}

bool playing() { return s_playing; }
void stopPlay() {
  if (!s_playing) return;
  s_playSrc = nullptr;
  s_playN = s_playI = 0;
  s_playEndAt = 0;
  i2s_zero_dma_buffer(kPort);
  s_playing = false;
  if (!s_recOn) codecOff();
}

void beep(float hz, int ms, int amp) {
  if (!s_ok) return;
  if (amp < 0) amp = 0;
  if (amp > 20000) amp = 20000;
  const uint32_t tBeep0 = millis();   // 计时：实际耗时 vs 理论时长，用来查播放速率
  codecOn();
  const uint32_t tOn = millis() - tBeep0;
  if (amp == 0) hz = 0;      // 振幅 0 → 纯 0 样本，用来单独验 codec 自激
  // ⚠ 绝对不要在播放循环里调 sinf()：这颗 C3 是 RV32IMC，**没有硬件 FPU**，
  // 三角函数走软件模拟，128 个样本要几十毫秒。实测同一份数据量：
  //   alttone（只查表/交替）800ms 数据 → 写循环 731ms（正常）
  //   beep (sinf)          1200ms 数据 → 写循环 4562ms（3.8 倍）
  // 写慢了 DMA 就断供，喇叭出来的是碎片拼接 —— 这才是"音调对但破"的真因，
  // 跟寄存器、时钟、帧格式都无关。改成查表 + 相位累加器，每样本只剩
  // 一次移位、一次查表、一次乘法。
  const int n = (int)(kHwRate * ms / 1000);
  uint32_t phase = 0;
  const uint32_t step = (uint32_t)((double)hz / (double)kHwRate * (double)kSinN * 65536.0 + 0.5);
  for (int i = 0; i < n; i += 128) {
    const int take = (n - i) < 128 ? (n - i) : 128;
    for (int k = 0; k < take; k++) {
      // 查表：表值满量程 ±32767，乘 amp 再右移 15 位得到实际幅度。
      const int16_t v = kSinTab[(phase >> 16) & (kSinN - 1)];
      s_mono[k] = (int16_t)(((int32_t)v * amp) >> 15);
      phase += step;
    }
    for (int k = take - 1; k >= 0; --k) {
      s_pcm[2 * k] = s_mono[k];
      s_pcm[2 * k + 1] = s_mono[k];
    }
    size_t written = 0;
    const size_t want = (size_t)take * 2 * sizeof(int16_t);
    const esp_err_t e = i2s_write(kPort, s_pcm, want, &written, portMAX_DELAY);
    // 诊断：i2s_write 少收数据 = 样本被吞 → 波形有缺口 → 音调还对但听起来"破"。
    // 必须统计，不能假设"写进去了"。
    s_wrWant += want;
    s_wrGot += written;
    if (e != ESP_OK) ++s_wrErr;
  }
  i2s_zero_dma_buffer(kPort);
  const uint32_t tWr = millis() - tBeep0;
  if (!s_recOn && !s_playing) codecOff();
  // 实际耗时 vs 理论时长：比值 >1.1 说明写循环被 DMA 拖慢。
  // 三段分开打（codecOn / 写循环 / zero_dma+codecOff），才能定位卡在哪一步。
  Serial.printf("beep wr %u/%u err=%d t=%ums(理论%dms 比值%.2f) on=%u wr=%u tail=%u\n",
                (unsigned)s_wrGot, (unsigned)s_wrWant, s_wrErr,
                (unsigned)(millis() - tBeep0), ms,
                (double)(millis() - tBeep0) / (double)ms,
                (unsigned)tOn, (unsigned)(tWr - tOn), (unsigned)(millis() - tBeep0 - tWr));
  s_wrWant = s_wrGot = 0;
  s_wrErr = 0;
}

// ── 硬件采样率直读 ────────────────────────────────────
// 写交替 ±amp 的方波：它在码流里是「每 1 个样本翻转一次」，
// 所以喇叭出来的频率**正好等于采样率的一半**。
//   16kHz → 听到 8kHz     8kHz → 听到 4kHz
//    4kHz → 听到 2kHz     2kHz → 听到 1kHz
// 这一条不需要任何测量仪器，录一次音看谱峰在哪就得到真值。
// （旧驱动没有 i2s_get_clk：它在这颗 C3 上读不存在的寄存器会 Store access fault）
void altTone(int ms, int amp) {
  if (!s_ok) return;
  if (amp < 0) amp = 0;
  if (amp > 20000) amp = 20000;
  const uint32_t t0 = millis();
  codecOn();
  const int n = (int)(kHwRate * ms / 1000);
  for (int i = 0; i < n; i += 128) {
    const int take = (n - i) < 128 ? (n - i) : 128;
    for (int k = 0; k < take; k++) s_mono[k] = ((i + k) & 1) ? (int16_t)amp : (int16_t)-amp;
    for (int k = take - 1; k >= 0; --k) {
      s_pcm[2 * k] = s_mono[k];
      s_pcm[2 * k + 1] = s_mono[k];
    }
    size_t written = 0;
    i2s_write(kPort, s_pcm, (size_t)take * 2 * sizeof(int16_t), &written, portMAX_DELAY);
  }
  i2s_zero_dma_buffer(kPort);
  if (!s_recOn && !s_playing) codecOff();
  Serial.printf("altTone %dms t=%ums 理论@16k=%dms\n", ms,
                (unsigned)(millis() - t0), ms);
}

// ── 扫频 ──────────────────────────────────────────────
// 用途：一次听完就能分辨「失真在数字域还是喇叭」。
//   · 数字域的错（时钟/格式）对所有频率一视同仁 —— 全程都破
//   · 小喇叭是机械的 —— 低频段闷、1~2kHz 最响、高频干净
// 这两个特征完全不同，比单音好判得多。
void sweep(float f0, float f1, int ms, int amp) {
  if (!s_ok) return;
  if (f0 < 50) f0 = 50;
  if (f1 > 6000) f1 = 6000;
  if (f1 <= f0) f1 = f0 * 2;
  if (amp < 0) amp = 0;
  if (amp > 20000) amp = 20000;
  codecOn();
  const int n = (int)(kHwRate * ms / 1000);
  // 扫频也不用 sinf：每样本只把相位增量按当前频率重新算一次（一次 double 除法，
  // 比 sinf 便宜两个数量级），相位用 uint32 累加，索引时右移出表。
  uint32_t ph = 0;
  const uint32_t kOne = (uint32_t)kSinN << 16;      // 一个整周期 = 2^32 / kOne 次
  for (int i = 0; i < n; i += 128) {
    const int take = (n - i) < 128 ? (n - i) : 128;
    for (int k = 0; k < take; k++) {
      const float t = (float)(i + k) / (float)n;
      const float f = f0 + (f1 - f0) * t;
      ph += (uint32_t)((double)f / (double)kHwRate * (double)kOne);
      const int16_t v = kSinTab[(ph >> 16) & (kSinN - 1)];
      s_mono[k] = (int16_t)(((int32_t)v * amp) >> 15);
    }
    for (int k = take - 1; k >= 0; --k) {
      s_pcm[2 * k] = s_mono[k];
      s_pcm[2 * k + 1] = s_mono[k];
    }
    size_t written = 0;
    i2s_write(kPort, s_pcm, (size_t)take * 2 * sizeof(int16_t), &written, portMAX_DELAY);
  }
  i2s_zero_dma_buffer(kPort);
  if (!s_recOn && !s_playing) codecOff();
}

// ── 自测：边放边录 ─────────────────────────────────────
// 放一段纯音，同时把 codec 的 ADC 收到的样本录下来。PC 侧对这个录音做 FFT：
//   · 只有 1kHz 峰、谐波很低 → DAC 输出干净，问题在喇叭/功放（模拟端）
//   · 峰宽、底噪高、谐波一堆 → 失真在数字域（时钟/格式）
// 这一步的意义是把"我觉得破"换成"谐波失真多少 %"。
bool beepDump(float hz, int ms, int amp) {
  if (!s_ok) return false;
  if (amp < 0) amp = 0;
  if (amp > 20000) amp = 20000;
  codecOn();
  s_micN = 0;
  i2s_zero_dma_buffer(kPort);
  // 采集链增益取官方档位：最小 PGA（0x14=0x10）+ 0dB（0x17=0xBF）。
  // 之前用 0x14=0x1A（最大）+0x17=0xC8，录回来直接顶满 → 削波边带被当成 DAC 失真。
  i2cW(0x14, 0x10);
  i2cW(0x17, 0xBF);

  // ★ 录音放到独立任务里阻塞读，主循环只管灌 TX。
  //   上一版是"边生成边抽"（i2s_read 超时 0、抽不到就跳过），结果录音里出现
  //   一串 46.9Hz 间隔的梳状杂散 —— 那不是设备的声音，是采集本身的缺口。
  s_recStop = false;
  xTaskCreatePinnedToCore(recTask, "rec", 3072, nullptr, 3, &s_recTask, 0);
  delay(20);                             // 先让录音跑起来，别漏开头

  const int n = (int)(kHwRate * ms / 1000);
  uint32_t phase = 0;
  const uint32_t step = (uint32_t)((double)hz / (double)kHwRate * (double)kSinN * 65536.0 + 0.5);
  for (int i = 0; i < n; i += 128) {
    const int take = (n - i) < 128 ? (n - i) : 128;
    for (int k = 0; k < take; k++) {
      // 查表：表值满量程 ±32767，乘 amp 再右移 15 位得到实际幅度。
      const int16_t v = kSinTab[(phase >> 16) & (kSinN - 1)];
      s_mono[k] = (int16_t)(((int32_t)v * amp) >> 15);
      phase += step;
    }
    for (int k = take - 1; k >= 0; --k) {
      s_pcm[2 * k] = s_mono[k];
      s_pcm[2 * k + 1] = s_mono[k];
    }
    size_t written = 0;
    i2s_write(kPort, s_pcm, (size_t)take * 2 * sizeof(int16_t), &written, portMAX_DELAY);
  }
  delay(30);                             // 让录音把尾巴收完
  s_recStop = true;
  for (int t = 0; t < 60 && s_recTask; t++) delay(10);   // 等任务自己退出
  i2s_zero_dma_buffer(kPort);
  codecOff();
  return true;
}

const int16_t* micBuf() { return s_mic; }
int micLen() { return (int)s_micN; }
int hwRate() { return kHwRate; }

// 录放用的静态缓冲（12000 样本 @16k = 750ms）。放这里是因为下面几个函数
// （loopCheck / recPlay）都要用；这块板没有 PSRAM，堆只剩 ~90KB，不能走堆。
constexpr size_t kLoopCap = 12000;
int16_t  s_loop[kLoopCap];
volatile size_t s_loopN = 0;

// ── 原始 RX 字节流转储 ───────────────────────────────────
// 倒出**不经过任何解释**的 16 位字序列（左右声道交替），在 PC 上同时试几种解帧：
//   A. [L,R] 交替，取偶数位（当前实现）
//   B. 当作 32 位槽：word[n] 取高 16 位
//   C. 当作 24 位样本：取高 24 位再缩到 16
// 这样一次抓取就能判断到底是"解帧错"还是"ADC 输出本身是噪声"。
constexpr size_t kRawCap = 4096;      // 4096 字 = 2048 帧 = 128ms @16k（够 FFT，省 8KB 给堆）
int16_t  s_raw[kRawCap];
volatile size_t s_rawN = 0;

void rawTask(void*) {
  int16_t buf[256];
  while (!s_recStop && s_rawN < kRawCap) {
    size_t got = 0;
    if (i2s_read(kPort, buf, sizeof buf, &got, pdMS_TO_TICKS(50)) != ESP_OK || !got) continue;
    const size_t words = got / sizeof(int16_t);
    for (size_t k = 0; k < words && s_rawN < kRawCap; k++) s_raw[s_rawN++] = buf[k];
  }
  s_recTask = nullptr;
  vTaskDelete(nullptr);
}

bool rawDump(int ms, float hz, int amp) {
  if (!s_ok) return false;
  if (ms < 50) ms = 50;
  if (ms > (int)(kRawCap * 500 / kHwRate)) ms = (int)(kRawCap * 500 / kHwRate);
  codecOn();
  drainFor(150);            // 上电建立期整段丢弃，否则 micstat 会量出 2000 多的假底噪
  i2s_zero_dma_buffer(kPort);
  s_rawN = 0;
  s_recStop = false;
  if (xTaskCreatePinnedToCore(rawTask, "rdump", 3072, nullptr, 3, &s_recTask, 0) != pdPASS)
    return false;
  // 可选：同时用设备自己的喇叭放一个纯音。内部音源比电脑喇叭可靠得多，
  // 判"麦克风到底响不响应"必须用它。
  const int n = hz > 0 ? (int)(kHwRate * ms / 1000) : 0;
  uint32_t phase = 0;
  const uint32_t step = (uint32_t)((double)hz / (double)kHwRate * (double)kSinN * 65536.0 + 0.5);
  int done = 0;
  const uint32_t t0 = millis();
  while ((int32_t)(millis() - t0) < ms || done < n) {
    if (done < n) {
      const int take = (n - done) < 128 ? (n - done) : 128;
      for (int k = 0; k < take; k++) {
        const int16_t v = kSinTab[(phase >> 16) & (kSinN - 1)];
        s_mono[k] = (int16_t)(((int32_t)v * amp) >> 15);
        phase += step;
      }
      for (int k = take - 1; k >= 0; --k) { s_pcm[2*k] = s_mono[k]; s_pcm[2*k+1] = s_mono[k]; }
      size_t written = 0;
      i2s_write(kPort, s_pcm, (size_t)take * 2 * sizeof(int16_t), &written, portMAX_DELAY);
      done += take;
    } else {
      delay(5);
    }
  }
  s_recStop = true;
  for (int t = 0; t < 80 && s_recTask; t++) delay(10);
  codecOff();
  return true;
}

const int16_t* rawBuf() { return s_raw; }
int rawLen() { return (int)s_rawN; }

// ── 录放闭环自检（不需要耳朵）────────────────────────────
// 思路：先让麦克风听见一段 1kHz，把录到的波形放回去，同时用 REG44=0x48
// （DAC2ADC 测试回环）当"测量仪"把回放的波形再录一遍。
//   两边的 1kHz 幅度都高 → 录音、回放、I2S、codec 全通。
// 只用整数/一次性 double，绝不在 DMA 循环里做浮点（C3 没有 FPU）。
int16_t* s_capDst = nullptr;
size_t   s_capCap = 0;
volatile size_t s_capN = 0;

void capTask(void*) {
  int16_t buf[256];
  while (!s_recStop && s_capN < s_capCap) {
    size_t got = 0;
    if (i2s_read(kPort, buf, sizeof buf, &got, pdMS_TO_TICKS(50)) != ESP_OK || !got) continue;
    const size_t frames = got / (2 * sizeof(int16_t));
    for (size_t k = 0; k < frames && s_capN < s_capCap; k++) s_capDst[s_capN++] = buf[2 * k];
  }
  s_recTask = nullptr;
  vTaskDelete(nullptr);
}

static bool capStart(int16_t* dst, size_t cap) {
  s_capDst = dst;
  s_capCap = cap;
  s_capN = 0;
  s_recStop = false;
  // ⚠ 这里不能用 i2s_zero_dma_buffer：它把 RX 的 DMA 缓冲清零，而硬件要
  //   ~90ms（6 块 × 240 帧）才把新数据填回来，采到的前 128ms 全是 0 ——
  //   表现出来就是"回环 mag=0"这种时好时坏的假失败。
  //   正确做法是把积压的旧数据抽干，让采集从"新数据"开始。
  {
    int16_t tmp[256];
    size_t got = 0;
    for (int t = 0; t < 6; t++) {
      if (i2s_read(kPort, tmp, sizeof tmp, &got, 0) != ESP_OK || !got) break;
    }
  }
  // ⚠ 必须检查返回值：第一次采集刚结束时任务还没完全退出（它先把 s_recTask
  //   置空再自删），紧接着再建一次有几率失败，失败后 s_capN 一直是 0，
  //   上层看到的就是"回放回环 mag=0"这种假失败。
  for (int t = 0; t < 20 && s_recTask; t++) delay(5);
  return xTaskCreatePinnedToCore(capTask, "cap", 3072, nullptr, 3, &s_recTask, 0) == pdPASS;
}

static void capStop() {
  s_recStop = true;
  for (int t = 0; t < 80 && s_recTask; t++) delay(10);
}

// 放一段 int16 PCM（原地搬运 + 双声道展开），gainQ 为 Q8 增益。
static void playPcm(const int16_t* src, size_t n, int32_t gainQ) {
  s_playing = true;
  for (size_t i = 0; i < n; i += 128) {
    const size_t take = (n - i) < 128 ? (n - i) : 128;
    for (size_t k = 0; k < take; k++) {
      int32_t d = (int32_t)src[i + k] * gainQ >> 8;
      if (d > 32767) d = 32767;
      if (d < -32768) d = -32768;
      s_pcm[2 * k] = (int16_t)d;
      s_pcm[2 * k + 1] = (int16_t)d;
    }
    size_t written = 0;
    i2s_write(kPort, s_pcm, take * 2 * sizeof(int16_t), &written, portMAX_DELAY);
  }
  i2s_zero_dma_buffer(kPort);
  s_playing = false;
}

// 单频 DFT（去直流后），返回该频率的幅度。
static int toneMag(const int16_t* p, size_t n, float hz) {
  if (n < 256) return 0;
  int64_t sum = 0;
  for (size_t i = 0; i < n; i++) sum += p[i];
  const double mean = (double)sum / (double)n;
  double re = 0, im = 0;
  const double w = 2.0 * 3.14159265358979 * (double)hz / (double)kHwRate;
  for (size_t i = 0; i < n; i++) {
    const double s = (double)p[i] - mean;
    re += s * cos(w * (double)i);
    im -= s * sin(w * (double)i);
  }
  return (int)(sqrt(re * re + im * im) / (double)n);
}

static int rmsOf(const int16_t* p, size_t n) {
  if (!n) return 0;
  int64_t sum = 0;
  for (size_t i = 0; i < n; i++) sum += p[i];
  const double mean = (double)sum / (double)n;
  double sq = 0;
  for (size_t i = 0; i < n; i++) { const double d = (double)p[i] - mean; sq += d * d; }
  return (int)sqrt(sq / (double)n);
}

bool loopCheck(float hz, int ms, int amp,
               int* magA, int* magB, int* rmsA, int* rmsB) {
  if (!s_ok) return false;
  if (ms < 100) ms = 100;
  if (ms > 600) ms = 600;
  codecOn();
  drainFor(150);            // 上电建立期整段丢弃（否则回放开头带一声"噗"）

  // ① 麦克风通路：边放 hz 边录（44=0x08 关闭回环）
  regWrite(0x44, 0x08);
  delay(30);
  if (!capStart(s_loop, kLoopCap)) { codecOff(); return false; }
  delay(20);                         // 让采集任务先跑起来，别漏开头
  {
    const int n = (int)(kHwRate * ms / 1000);
    uint32_t phase = 0;
    const uint32_t step = (uint32_t)((double)hz / (double)kHwRate * (double)kSinN * 65536.0 + 0.5);
    for (int i = 0; i < n; i += 128) {
      const int take = (n - i) < 128 ? (n - i) : 128;
      for (int k = 0; k < take; k++) {
        const int16_t v = kSinTab[(phase >> 16) & (kSinN - 1)];
        s_mono[k] = (int16_t)(((int32_t)v * amp) >> 15);
        phase += step;
      }
      for (int k = take - 1; k >= 0; --k) { s_pcm[2*k] = s_mono[k]; s_pcm[2*k+1] = s_mono[k]; }
      size_t written = 0;
      i2s_write(kPort, s_pcm, (size_t)take * 2 * sizeof(int16_t), &written, portMAX_DELAY);
    }
  }
  capStop();
  const size_t nA = s_capN;
  *magA = toneMag(s_loop, nA, hz);
  *rmsA = rmsOf(s_loop, nA);

  // ② 回放通路：把刚才录到的原样放回去，同时用 DAC2ADC 回环再录一遍
  regWrite(0x44, 0x48);
  delay(30);
  if (!capStart(s_raw, kRawCap)) { codecOff(); return false; }
  delay(20);
  // 回放前归一化到 12000（最多放大 8 倍）：录到的原始幅度只有一千多，
  // 原样回放再去测，信噪比太低、判据会飘。归一化后回环幅度稳定在几千。
  int32_t pk = 0;
  for (size_t i = 0; i < nA; i++) {
    const int32_t d = s_loop[i] < 0 ? -s_loop[i] : s_loop[i];
    if (d > pk) pk = d;
  }
  int32_t g = 256;
  if (pk > 0) { g = (int32_t)(((int64_t)12000 * 256) / pk); if (g > 8 * 256) g = 8 * 256; }
  playPcm(s_loop, nA, g);
  delay(40);                         // 让回环把尾巴收完再取数
  const size_t nB = s_capN;
  capStop();
  *magB = toneMag(s_raw, nB, hz);
  *rmsB = rmsOf(s_raw, nB);

  regWrite(0x44, 0x08);              // 复原成麦克风通路
  codecOff();
  return true;
}

// ── 寄存器信噪比扫描 ──────────────────────────────────────
// 为什么要它：麦克风通路通了（loopchk PASS），但静音 rms≈1500（约 -27dBFS），
// 放 1kHz 时 mag≈1600 —— 信噪比只有 ~7dB，说话虽能用，底噪明显。
// 这点噪声到底该靠「降模拟 PGA（REG14）」还是「降数字音量（REG17）」来消除，
// 只能靠实测比值说话：寄存器语义（gain step 是 0.5dB 还是 3dB、范围多少）
// 各家文档不一致，猜一次错一次。
//
// 判据：每个取值都在**同一段 I2S 流**上测两次 —— 先静音 200ms 得 noise，
// 再边放 hz 边录 200ms 得 mag。SNR 用 mag 而不是 peak：peak 会被零星
// 采集突发（顶 32767 的 1~17 样本尖峰）污染。
//
// 注意：这里的绝对值跨启动不可比（每次上电 codec 初相不同），
// **只用来在同一次会话内横向比大小**。
static void playToneBlock(float hz, int ms, int amp) {
  const int n = (int)(kHwRate * ms / 1000);
  uint32_t phase = 0;
  const uint32_t stp = (uint32_t)((double)hz / (double)kHwRate * (double)kSinN * 65536.0 + 0.5);
  for (int i = 0; i < n; i += 128) {
    const int take = (n - i) < 128 ? (n - i) : 128;
    for (int k = 0; k < take; k++) {
      const int16_t v = kSinTab[(phase >> 16) & (kSinN - 1)];
      s_mono[k] = (int16_t)(((int32_t)v * amp) >> 15);
      phase += stp;
    }
    for (int k = take - 1; k >= 0; --k) { s_pcm[2*k] = s_mono[k]; s_pcm[2*k+1] = s_mono[k]; }
    size_t written = 0;
    i2s_write(kPort, s_pcm, (size_t)take * 2 * sizeof(int16_t), &written, portMAX_DELAY);
  }
}

int snrScan(uint8_t reg, uint8_t lo, uint8_t hi, int step,
            float hz, int ms, int amp, SnrRow* out, int cap) {
  if (!s_ok || !out || cap <= 0) return -1;
  if (step < 1) step = 1;
  if (ms < 100) ms = 100;
  { const int maxMs = (int)(kRawCap * 1000 / kHwRate); if (ms > maxMs) ms = maxMs; }
  codecOn();
  drainFor(150);           // 上电建立期整段丢弃，否则第一个取值的"静音 rms"会读出 2000 多
  // 必须是麦克风通路：0x44=0x48（DAC2ADC 回环）测出来的是自己的声音，
  // 频响全平、信噪比 107dB —— 能骗过一次验收，但骗不过第二次。
  regWrite(0x44, 0x08);
  delay(60);

  const int frames = (int)((int64_t)kHwRate * ms / 1000);
  int n = 0;
  for (int v = (int)lo; v <= (int)hi && n < cap; v += step) {
    regWrite(reg, (uint8_t)v);
    delay(60);                       // ADC 的 HPF 尾巴很长，60ms 才稳态

    // ① 静音：只测噪声底
    int noise = 0, mag = 0;
    if (!capStart(s_raw, kRawCap)) break;
    {
      const uint32_t t0 = millis();
      while ((int32_t)(millis() - t0) < ms + 30 && s_capN < (size_t)frames) delay(5);
    }
    capStop();
    {
      const size_t got = s_capN < (size_t)frames ? s_capN : (size_t)frames;
      noise = rmsOf(s_raw, got);
    }

    // ② 边放 hz 边录：测信号
    if (!capStart(s_raw, kRawCap)) break;
    delay(20);
    playToneBlock(hz, ms, amp);
    capStop();
    {
      const size_t got = s_capN < (size_t)frames ? s_capN : (size_t)frames;
      mag = toneMag(s_raw, got, hz);
    }
    out[n].val = (uint8_t)v;
    out[n].noise = noise;
    out[n].mag = mag;
    n++;
  }

  // 扫完必须恢复已知良好配置：软复位 + 全表重写比"记住原值再写回"可靠 ——
  // 被扫的寄存器如果带 bit 耦合（比如 0x14 的 DMIC 选择位），原值写回去
  // 也可能停在一个坏状态里。
  es8311Init();
  applyVol();
  codecOff();
  return n;
}

// ── 录放闭环：对着设备说一句，立刻放出来 ──────────────────
// 缓冲 12000 样本 @16k = 750ms，**静态分配**：这块板没有 PSRAM，堆只剩 ~90KB，
// 不能为了试录音再吃掉一大块。

// 录音任务：和 recTask 一样只做阻塞读，不干别的（别再让 CPU 忙到抽不出数据，
// 那正是之前录音频谱里那串 46.9Hz 梳状杂散的来源）。
void loopRecTask(void*) {
  int16_t buf[256];
  while (!s_recStop && s_loopN < kLoopCap) {
    size_t got = 0;
    if (i2s_read(kPort, buf, sizeof buf, &got, pdMS_TO_TICKS(50)) != ESP_OK || !got) continue;
    const size_t frames = got / (2 * sizeof(int16_t));
    for (size_t k = 0; k < frames && s_loopN < kLoopCap; k++) s_loop[s_loopN++] = buf[2 * k];
  }
  s_recTask = nullptr;
  vTaskDelete(nullptr);
}

bool recPlay(int ms, int target, int* peakOut, int* nOut, double* ratioOut) {
  if (!s_ok) return false;
  if (ms < 100) ms = 100;
  if (ms > (int)(kLoopCap * 1000 / kHwRate)) ms = (int)(kLoopCap * 1000 / kHwRate);
  if (target < 1000) target = 1000;
  if (target > 24000) target = 24000;

  codecOn();
  i2s_zero_dma_buffer(kPort);        // 倒掉上一轮残留，否则开头会带旧声音

  // 提示音：告诉人"现在开始说话"。80ms 的 1kHz，音量中等，不刺耳。
  // 放在录音开始之前播，所以不会被录进去。
  {
    const int nCue = (int)(kHwRate * 80 / 1000);
    uint32_t ph = 0;
    const uint32_t st = (uint32_t)(1000.0 / (double)kHwRate * (double)kSinN * 65536.0 + 0.5);
    for (int i = 0; i < nCue; i += 128) {
      const int take = (nCue - i) < 128 ? (nCue - i) : 128;
      for (int k = 0; k < take; k++) {
        const int16_t v = kSinTab[(ph >> 16) & (kSinN - 1)];
        s_mono[k] = (int16_t)(((int32_t)v * 5000) >> 15);
        ph += st;
      }
      for (int k = take - 1; k >= 0; --k) { s_pcm[2*k] = s_mono[k]; s_pcm[2*k+1] = s_mono[k]; }
      size_t written = 0;
      i2s_write(kPort, s_pcm, (size_t)take * 2 * sizeof(int16_t), &written, portMAX_DELAY);
    }
    i2s_zero_dma_buffer(kPort);
    delay(30);
    drainFor(60);          // 提示音把上电建立期盖过去了，再抽一次确保尾巴也扔干净
  }

  s_loopN = 0;
  s_recStop = false;
  if (xTaskCreatePinnedToCore(loopRecTask, "lrec", 3072, nullptr, 3, &s_recTask, 0) != pdPASS)
    return false;

  const uint32_t t0 = millis();
  while ((int32_t)(millis() - t0) < ms) delay(5);   // 只等，不抽数据（抽由任务做）
  s_recStop = true;
  for (int t = 0; t < 80 && s_recTask; t++) delay(10);

  const size_t n = s_loopN;
  *nOut = (int)n;
  if (n < 64) { codecOff(); return false; }

  // 去单点尖峰：3 点中值。实测录音里混着孤立的全量程尖峰（peak 32761，
  // 而语音本身只有几千），不处理的话归一化会被尖峰带偏，回放全是咔哒声。
  // 中值滤波只干掉单点异常，语音的包络基本不受影响。
  if (n > 3) {
    int16_t prev = s_loop[0];
    for (size_t i = 1; i + 1 < n; i++) {
      const int16_t a = prev, b = s_loop[i], c = s_loop[i + 1];
      const int16_t lo = (a < b) ? a : b;
      const int16_t hi = (a < b) ? b : a;
      const int16_t med = (c < lo) ? lo : (c > hi ? hi : c);
      prev = s_loop[i];
      s_loop[i] = med;
    }
  }

  // 去直流 + 估峰值。峰值用「幅度直方图的 95 分位」而不是最大值：
  // 最大值会被残余尖峰和偶发碰撞声带跑，取分位数更稳。
  // 自适应限幅（同 recTick）：突发尖峰会毁掉归一化，先夹住再算峰值
  {
    int64_t acc = 0;
    for (size_t i = 0; i < n; i++) acc += (s_loop[i] < 0 ? -s_loop[i] : s_loop[i]);
    const int32_t meanAbs = (int32_t)(acc / (int32_t)n);
    int32_t lim = meanAbs * 8 + 500;
    if (lim > 30000) lim = 30000;
    for (size_t i = 0; i < n; i++) {
      if (s_loop[i] > lim) s_loop[i] = (int16_t)lim;
      else if (s_loop[i] < -lim) s_loop[i] = (int16_t)-lim;
    }
  }
  int32_t sum = 0;
  for (size_t i = 0; i < n; i++) sum += s_loop[i];
  const int32_t mean = sum / (int32_t)n;
  constexpr int kBin = 256;               // 每档 256，共 128 档到 32768
  static uint16_t hist[128];
  memset(hist, 0, sizeof hist);
  int32_t peakMax = 0;
  for (size_t i = 0; i < n; i++) {
    int32_t d = s_loop[i] - mean;
    if (d < 0) d = -d;
    if (d > peakMax) peakMax = d;
    int b = (int)(d / kBin);
    if (b > 127) b = 127;
    hist[b]++;
  }
  int32_t peak = 0;
  {
    const int32_t want = (int32_t)((uint64_t)n * 95 / 100);
    int32_t acc = 0;
    for (int b = 0; b < 128; b++) {
      acc += hist[b];
      if (acc >= want) { peak = (int32_t)(b + 1) * kBin; break; }
    }
    if (peak <= 0) peak = peakMax;
  }
  *peakOut = (int)peak;
  // 归一化到 target，但**最多放大 4 倍**：这块板的麦克风底噪 rms≈1800（-24dBFS），
  // 若无上限归一化，安静时会被放大十几倍，回放出来全是嘶嘶声。
  int32_t gainQ = 256;                                  // Q8
  if (peak > 0) {
    gainQ = (int32_t)(((int64_t)target * 256) / peak);
    if (gainQ > 4 * 256) gainQ = 4 * 256;
  }
  // 太安静就别放（防把噪声当"录音成功"、也防半夜突然炸一声）
  if (peak < 200) { codecOff(); return false; }

  // 噪声门（向下扩展）：麦克风底噪 rms≈1500，不放音时听着是持续的嘶嘶声。
  // 按 128 样本一块算 rms，超过 1200 全开、低于 400 压到 15%，中间线性；
  // 增益每块向前平滑 1/4，避免块边界"咔"一声。语音段远高于 1200，不受影响。
  s_playing = true;
  const uint32_t tb = millis();
  {
    constexpr int kGateLo = 400, kGateHi = 1200;
    int32_t g = 256;
    for (size_t i = 0; i < n; i += 128) {
      const size_t take = (n - i) < 128 ? (n - i) : 128;
      int64_t acc2 = 0;
      for (size_t k = 0; k < take; k++) {
        const int32_t d = s_loop[i + k] - mean;
        acc2 += (int64_t)d * d;
      }
      const int32_t r = (int32_t)sqrt((double)acc2 / (double)take);
      int32_t tgt = 256;
      if (r <= kGateLo) tgt = 38;                       // 0.15
      else if (r < kGateHi) tgt = 38 + (256 - 38) * (r - kGateLo) / (kGateHi - kGateLo);
      g += (tgt - g) / 4;
      for (size_t k = 0; k < take; k++) {
        int32_t d = (int32_t)(s_loop[i + k] - mean) * gainQ >> 8;
        d = d * g >> 8;
        if (d > 32767) d = 32767;
        if (d < -32768) d = -32768;
        s_pcm[2 * k] = (int16_t)d;
        s_pcm[2 * k + 1] = (int16_t)d;
      }
      size_t written = 0;
      i2s_write(kPort, s_pcm, take * 2 * sizeof(int16_t), &written, portMAX_DELAY);
    }
  }
  i2s_zero_dma_buffer(kPort);
  const uint32_t el = millis() - tb;
  const uint32_t want = (uint32_t)((uint64_t)n * 1000 / kHwRate);
  *ratioOut = want ? (double)el / (double)want : 0;
  s_playing = false;
  codecOff();
  return true;
}

// ── 时钟路径切换（现场定根因用）──────────────────────────
// 量完时钟把引脚还原：rmt_config 把 GPIO 设成输入，I2S 的输出使能被撤掉，
// 不重配的话 clocks 会停、之后一点声音都没有。
bool restorePins() {
  const esp_err_t e = i2s_set_pin(kPort, &s_pins);
  i2s_zero_dma_buffer(kPort);
  i2s_start(kPort);          // set_pin 之后老驱动不会自己重新跑
  return e == ESP_OK;
}

bool clockFromPin() {
  if (!s_ok) return false;
  writeClockRegs(false);   // REG01=0x3F：内部 MCLK 取 MCLK 引脚（现在由 I2S 出）
  applyVol();
  return true;
}

bool clockFromBclk() {
  if (!s_ok) return false;
  writeClockRegs(true);    // REG01=0xB5 + REG02=0x18：MCLK 取 BCLK 再 ×8
  applyVol();
  return true;
}

// 调试用：把 LEDC 那条 MCLK 拉起来/关掉。⚠ I2S 已经占着 GPIO6，
// 两者同时开会抢同一个焊盘，只在对照实验时短暂使用。
void ledcMclk(bool on) { if (on) mclkBegin(); else mclkStop(); }

int mclkLedcHz() { return (int)s_mclkFreq; }
int mclkRes() { return (int)s_mclkRes; }

// ── 调试 ──────────────────────────────────────────────
bool regWrite(uint8_t reg, uint8_t val) {
  Wire.beginTransmission(bsp::ADDR_ES8311);
  Wire.write(reg);
  Wire.write(val);
  return Wire.endTransmission() == 0;
}

int regRead(uint8_t reg) {
  Wire.beginTransmission(bsp::ADDR_ES8311);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return -1;
  if (Wire.requestFrom((uint8_t)bsp::ADDR_ES8311, (uint8_t)1) != 1) return -1;
  return Wire.read();
}

}  // namespace audio
