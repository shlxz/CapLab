/* AI Passport 硬件事实 —— 单一事实来源
 *
 * 抄自官方 BSP `folotoy/ai-passport: components/bsp/include/bsp_pins.h`
 * （MIT），只搬我们固件用得到的那部分，并保留原注释里"为什么是这个值"的理由。
 * 换了板子/固件版本，先回那个文件核对，不要凭记忆改这里。
 *
 * 与 Cardputer ADV 的差别（这就是为什么 UI 和输入层必须重写）：
 *   · MCU 从 ESP32-S3 降到 ESP32-C3（RISC-V 单核 160MHz，400KB SRAM，**无 PSRAM**）
 *   · 屏幕 240x320 竖屏（ST7789P3），不是 240x135 横屏
 *   · 没有键盘矩阵，只有三个按键，而且**共用一根 ADC 引脚靠分压区分**
 *   · 音频 codec 同为 ES8311 / 0x18，但走自己的 I2S 引脚
 *   · 电量计是 CW2017(0x63)，不是 AXP192
 */
#pragma once

namespace bsp {

// ── 显示：ST7789P3 240x320，4 线 SPI ───────────────────────────────
constexpr int LCD_W = 240;
constexpr int LCD_H = 320;
constexpr int LCD_MOSI = 9;
constexpr int LCD_SCLK = 8;
constexpr int LCD_CS = 1;
constexpr int LCD_DC = 20;
constexpr int LCD_RST = -1;   // 未接 MCU（硬接 3.3V），只能发 SWRESET 软复位
constexpr int LCD_BL = 21;    // 背光，LEDC PWM 调光
constexpr int LCD_PCLK_HZ = 80 * 1000 * 1000;
// 本屏出厂即需反色（官方参考例程 TFT_init() 末尾无条件发 0x21 INVON）。
// 换屏后画面呈负片就把这里改 false。
constexpr bool LCD_INVERT = true;

// ── 按键：三键共用 GPIO0 / ADC1_CH0，外部 10k 上拉 + 分压 ──────────
//   上   : 0Ω    → 3.3 × 0/10k      ≈   0 mV
//   下   : 1k    → 3.3 × 1k/11k     ≈ 300 mV
//   确定 : 2.2k  → 3.3 × 2.2k/12.2k ≈ 595 mV
//   松开 : 无通路 → 上拉到 3300 mV
//
// ⚠ 不能用内部上拉（约 45kΩ 且精度差），三档会全挤进 0~154mV 并随温漂重叠。
constexpr int BTN_ADC_GPIO = 0;
constexpr int BTN_COUNT = 3;
// 每键电压窗口 {min, max}，边界取相邻档中点。确定键上界留宽到 1900，
// 好和松开态的 3300mV 拉开距离。
constexpr int BTN_MV[BTN_COUNT][2] = {{0, 150}, {150, 447}, {447, 1900}};
constexpr int BTN_MV_RELEASED_MIN = 1900;

// 按键锁时序：按住时触点会短暂断开，电压一路扫过上方各键窗口，而去抖只有 ~10ms，
// 扫过时在别的窗口停留稍久就会被误报成那个键。所以空闲时要连续稳定 CONFIRM 才认按下，
// 锁定后要连续稳定 HOLD 才改判。代价：按下晚 ~40ms、抬起晚 ~120ms 上报。
constexpr int BTN_CONFIRM_MS = 40;
constexpr int BTN_HOLD_MS = 120;
constexpr int BTN_LONG_PRESS_MS = 500;   // 官方把这个值从组件默认 1500ms 收敛到 500ms

// ── I2C：ES8311 与 CW2017 共用一条总线 ────────────────────────────
constexpr int I2C_SDA = 10;
constexpr int I2C_SCL = 7;
constexpr uint8_t ADDR_ES8311 = 0x18;
constexpr uint8_t ADDR_CW2017 = 0x63;

// ── 音频：ES8311，I2S 全双工（同端口一 tx 一 rx，共用 MCLK/BCLK/WS）──
constexpr int I2S_MCLK = 6;
constexpr int I2S_BCLK = 5;
constexpr int I2S_WS = 3;
constexpr int I2S_DOUT = 2;    // 播放：MCU → codec
constexpr int I2S_DIN = 4;     // 录音：codec → MCU
constexpr int I2S_PA_CTRL = -1;  // 功放使能未接 MCU（常通）

// ── 其它 ──────────────────────────────────────────────────────────
constexpr uint16_t NFC_ADDR = 0x24;   // NTAG213 被动标签（我们不用，留个记号）

}  // namespace bsp
