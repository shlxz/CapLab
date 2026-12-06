// 屏幕：ST7789P3 240x320，自建 bus/panel/light
//
// 为什么不复用 M5Cardputer 那一套：那块板子是 ESP32-S3 + 240x135 IPS，
// 这里换成 C3 + 240x320 ST7789P3，引脚、方向、反色全不一样。
// 用的是 M5GFX 里的 lgfx::LGFX_Device 底座 —— 也就是 LovyanGFX，
// 好处是 efontCN_12 那套字体跟 CapTalk 完全一致，ui 层能整段搬。
//
// ⚠ 没有 PSRAM。240x320x2 = 150KB 的整屏 canvas 拿不出来，所以这一层
//   刻意不提供 sprite：所有绘制直接落到屏上（见 ui.cpp 的说明）。
#pragma once
#include <LovyanGFX.hpp>

class Lcd : public lgfx::LGFX_Device {
 public:
  Lcd();
  bool begin();

  void setBright(uint8_t b);
  uint8_t bright() const { return s_bright; }

 private:
  lgfx::Panel_ST7789 _panel;
  lgfx::Bus_SPI      _bus;
  lgfx::Light_PWM    _light;
  uint8_t            s_bright = 200;
};

extern Lcd screen;
