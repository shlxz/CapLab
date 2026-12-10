#include "lcd.h"
#include "bsp.h"

Lcd screen;

Lcd::Lcd() {
  // ── SPI 总线 ────────────────────────────────────────
  // C3 的通用 SPI 是 SPI2（SPI0/1 归 flash）。80MHz 是官方给的 PCLK，
  // ST7789 实测能吃满；降下来只会让整屏重绘更慢。
  {
    auto c = _bus.config();
    c.spi_host = SPI2_HOST;
    c.spi_mode = 0;                 // ST7789：SCK 空闲低、上升沿采样
    c.freq_write = bsp::LCD_PCLK_HZ;
    c.freq_read = 16000000;
    c.spi_3wire = false;
    c.use_lock = true;
    c.dma_channel = SPI_DMA_CH_AUTO;
    c.pin_sclk = bsp::LCD_SCLK;
    c.pin_mosi = bsp::LCD_MOSI;
    c.pin_miso = -1;
    // ⚠ DC 属于 Bus_SPI，不属于 Panel —— 这一行漏掉就是「背光亮、全黑」：
    // 默认 pin_dc = -1 时 dc_control() 只写一个 dummy 寄存器，面板收到的
    // 每个字节都被当成命令，永远进不了 data 状态，一个像素都画不出来。
    c.pin_dc = bsp::LCD_DC;
    _bus.config(c);
  }

  // ── 面板 ────────────────────────────────────────────
  {
    auto c = _panel.config();
    c.pin_cs = bsp::LCD_CS;
    c.pin_rst = bsp::LCD_RST;       // -1：只能走 SWRESET 软复位
    c.pin_busy = -1;
    c.memory_width = bsp::LCD_W;
    c.memory_height = bsp::LCD_H;
    c.panel_width = bsp::LCD_W;
    c.panel_height = bsp::LCD_H;
    c.offset_x = 0;
    c.offset_y = 0;
    c.offset_rotation = 0;
    c.dummy_read_pixel = 8;
    c.dummy_read_bits = 1;
    c.readable = false;
    c.invert = bsp::LCD_INVERT;     // 这块屏出厂就要 INVON，否则是负片
    c.rgb_order = false;
    c.dlen_16bit = false;
    c.bus_shared = false;
    _panel.config(c);
  }

  // ── 背光 ────────────────────────────────────────────
  {
    auto c = _light.config();
    c.pin_bl = bsp::LCD_BL;
    c.invert = false;
    c.freq = 5000;
    // C3 只有 6 个 LEDC 通道（0..5）。默认的 7 在 C3 上不存在，
    // 必须显式指定，否则 setBrightness 静默失败、屏幕永远最亮。
    c.pwm_channel = 0;
    c.offset = 0;
    _light.config(c);
  }

  // LovyanGFX 的 bus/light 挂在 panel 上，再整体交给 device —— 没有 setBus/setLight
  _panel.setBus(&_bus);
  _panel.setLight(&_light);
  setPanel(&_panel);
}

bool Lcd::begin() {
  if (!init()) return false;
  setRotation(0);            // 原生竖屏 240x320
  setBrightness(s_bright);
  fillScreen(0x0000);
  return true;
}

void Lcd::setBright(uint8_t b) {
  s_bright = b;
  setBrightness(b);
}
