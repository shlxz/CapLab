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

bool     s_ok = false;
int      s_vol = 70;
bool     s_playing = false;

// 播放用的临时样本块（128 样本 = 16ms @8kHz）
int16_t  s_pcm[256];

constexpr i2s_port_t kPort = I2S_NUM_0;

bool i2sBegin() {
  i2s_config_t c{};
  c.mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_TX | I2S_MODE_RX);
  c.sample_rate = codec::RATE;                       // 8000
  c.bits_per_sample = I2S_BITS_PER_SAMPLE_16BIT;
  c.channel_format = I2S_CHANNEL_FMT_ONLY_LEFT;      // 单声道
  c.communication_format = I2S_COMM_FORMAT_STAND_I2S;
  c.intr_alloc_flags = ESP_INTR_FLAG_LEVEL1;
  c.dma_buf_count = 4;
  c.dma_buf_len = 256;
  c.use_apll = false;                                // APLL 在 C3 上更费电，8k 用不上
  c.tx_desc_auto_clear = true;                       // 播完自动填 0，不炸响
  c.fixed_mclk = 0;
  if (i2s_driver_install(kPort, &c, 0, nullptr) != ESP_OK) return false;

  i2s_pin_config_t p{};
  p.mck_io_num = bsp::I2S_MCLK;     // 2.048MHz = 256 × 8000
  p.bck_io_num = bsp::I2S_BCLK;
  p.ws_io_num = bsp::I2S_WS;
  p.data_out_num = bsp::I2S_DOUT;
  p.data_in_num = bsp::I2S_DIN;
  if (i2s_set_pin(kPort, &p) != ESP_OK) return false;

  i2s_set_clk(kPort, codec::RATE, I2S_BITS_PER_SAMPLE_16BIT, I2S_CHANNEL_MONO);
  i2s_zero_dma_buffer(kPort);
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

bool es8311Init() {
  // 探一下器件在不在：不在就别继续，免得后面每次读都超时拖慢开机
  Wire.beginTransmission(bsp::ADDR_ES8311);
  if (Wire.endTransmission() != 0) return false;

  i2cW(0x00, 0x1F);        // 软复位到默认
  delay(20);
  i2cW(0x00, 0x00);        // 释放复位
  i2cW(0x00, 0x80);        // 上电（CSM_ON），且 bit6=0 → slave，BCLK/LRCK 由 MCU 给
  i2cW(0x01, 0x3F);        // 时钟全开，MCLK 取自 MCLK 引脚、不反相
  i2cW(0x06, 0x03);        // SCLK 不反相
  i2cW(0x02, 0x00);        // pre_div=1, pre_multi=1x（MCLK 2.048M 直接用）
  i2cW(0x03, 0x10);        // fs_mode=0, adc_osr=0x10
  i2cW(0x04, 0x10);        // dac_osr=0x10
  i2cW(0x05, 0x00);        // adc_div=1, dac_div=1
  i2cW(0x06, 0x03);        // bclk_div=4
  i2cW(0x07, 0x00);        // lrck_h=0
  i2cW(0x08, 0xFF);        // lrck_l=0xFF → 256
  i2cW(0x09, 0x0C);        // SDPIN：16bit、I2S
  i2cW(0x0A, 0x0C);        // SDPOUT：16bit、I2S
  i2cW(0x0D, 0x01);        // 模拟电路上电
  i2cW(0x0E, 0x02);        // 模拟 PGA + ADC 调制器
  i2cW(0x12, 0x00);        // DAC 上电
  i2cW(0x13, 0x10);        // 耳机/喇叭驱动使能
  i2cW(0x1C, 0x6A);        // ADC EQ 旁路 + 数字 DC 消除
  i2cW(0x37, 0x08);        // DAC EQ 旁路
  i2cW(0x17, 0xC8);        // ADC 增益
  i2cW(0x14, 0x1A);        // 模拟 MIC 使能 + 最大 PGA（数字 MIC 才是 0x5A）
  return true;
}

void applyVol() {
  // 0x32：0..255。0 是真静音（不是 -1dB），所以 vol=0 时直接写 0。
  const int v = (s_vol <= 0) ? 0 : (s_vol * 256 / 100 - 1);
  i2cW(0x32, (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v)));
}

}  // namespace

bool begin() {
  Wire.begin(bsp::I2C_SDA, bsp::I2C_SCL, 100000);
  delay(10);
  const bool i2sOk = i2sBegin();
  const bool codecOk = es8311Init();
  s_ok = i2sOk && codecOk;
  if (s_ok) applyVol();
  return s_ok;
}

bool ok() { return s_ok; }
void setVol(int v) { s_vol = v < 0 ? 0 : (v > 100 ? 100 : v); applyVol(); }
int  vol() { return s_vol; }

// ── 录音 ──────────────────────────────────────────────
bool recStart() {
  if (!s_ok || s_recOn) return false;
  s_recLen = 0;
  s_peak = 0;
  s_recOn = true;
  s_recAt = millis();
  i2s_zero_dma_buffer(kPort);   // 把上一轮残留的样本倒掉，否则开头会带一段旧声音
  return true;
}

void recTick() {
  if (!s_recOn) return;
  int16_t buf[256];
  size_t got = 0;
  // 一次最多读 256 样本（32ms）。非阻塞（0 tick），没数据就返回 0。
  if (i2s_read(kPort, buf, sizeof buf, &got, 0) != ESP_OK || got == 0) return;
  const size_t n = got / sizeof(int16_t);
  for (size_t i = 0; i < n; i++) {
    const int v = buf[i] < 0 ? -buf[i] : buf[i];
    if (v > s_peak) s_peak = v;
  }
  const size_t room = sizeof s_rec - s_recLen;
  const size_t take = n < room ? n : room;
  codec::encode(buf, take, s_rec + s_recLen);
  s_recLen += take;
  if (s_recLen >= sizeof s_rec) s_recOn = false;   // 到上限自动收工
}

int recStop() {
  if (!s_recOn) return (int)s_recLen;
  s_recOn = false;
  return (int)s_recLen;
}

bool recording() { return s_recOn; }
int  recMs() { return (int)(s_recLen * 1000 / codec::RATE); }
int  peak() { return s_peak; }
const uint8_t* recBuf() { return s_rec; }

// ── 播放 ──────────────────────────────────────────────
bool play(const uint8_t* ulaw, size_t n) {
  if (!s_ok || !ulaw || !n) return false;
  s_playing = true;
  size_t i = 0;
  while (i < n) {
    size_t take = n - i;
    if (take > 128) take = 128;
    codec::decode(ulaw + i, take, s_pcm);
    size_t written = 0;
    i2s_write(kPort, s_pcm, take * sizeof(int16_t), &written, portMAX_DELAY);
    i += take;
    // 16ms 一块：中间让出 CPU，否则播放期间按键完全没响应
    delay(1);
  }
  i2s_zero_dma_buffer(kPort);
  s_playing = false;
  return true;
}

bool playing() { return s_playing; }
void stopPlay() { if (s_playing) { i2s_zero_dma_buffer(kPort); s_playing = false; } }

void beep(float hz, int ms) {
  if (!s_ok) return;
  const int n = (int)(codec::RATE * ms / 1000);
  for (int i = 0; i < n; i += 128) {
    const int take = (n - i) < 128 ? (n - i) : 128;
    for (int k = 0; k < take; k++) {
      // 8kHz 下 1320Hz 只有 6 个采样一个周期，听起来是"嘀"而不是音调，够用。
      const float ph = (float)(i + k) * hz / (float)codec::RATE;
      s_pcm[k] = (int16_t)(6000.0f * sinf(ph * 6.2831853f));
    }
    size_t written = 0;
    i2s_write(kPort, s_pcm, (size_t)take * sizeof(int16_t), &written, portMAX_DELAY);
  }
}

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
