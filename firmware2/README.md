# CapLab 2.0 — 开发笔记

2.0 是「Unit 工具箱」主线：同一个固件里放九格桌面，每格一个用途。
1.5.1（`../firmware/`）只做 sub-GHz + NFC 两件事，保持原样不动。

## 目录

```
src/
  main.cpp            启动、主循环、串口协议、帮助浮层、自动息屏
  cfg.h               布局常量、配色、版本号（出包前改这里）
  i18n.h/.cpp         X-macro 双语字符串表（唯一文案来源）
  ui.h/.cpp           离屏画布 + 基础绘制原语
  core/
    app.h             App 契约（裸函数指针）、KeyEvent、nav 栈
    registry.cpp      App 表 + 3x3 网格排布
    chrome.h/.cpp     状态条 / 提示条 / 大数值，保证九页长得像一个产品
    settings.h/.cpp   NVS 持久化 + 脏标记节流落盘
  hal/
    grove_port.h/.cpp Grove 口仲裁（I2C ↔ GPIO 互斥，引用计数）
    units/env3.*      SHT30 + QMP6988
    units/tof.*       VL53L1X（按需单次测量）
    units/ir.*        红外：边沿采集 + NEC 解码 + 38 kHz 载波重发
  apps/
    a_home / a_rf / a_nfc / a_env / a_ir / a_tof / a_dash / a_settings / a_diag
  legacy/             1.5.1 的 CC1101 / NFC 驱动，原样搬过来
```

## 几条硬约定

**App 用裸函数指针，不用虚函数。** `App` 是静态常量表，不占 RAM、没有 vtable、
某个 App 少写一个函数时链接期直接报错，而不是运行时静默不响应。

**文案只改 `i18n.h` 的一张 X-macro 表。** 中英两列必须等长（`static_assert` 保证），
绘制时用 `T()` / `TV()` 现取，**禁止缓存 `const char*`** —— 缓存了切语言就得手动刷新。

**包含顺序：`<M5Cardputer.h>` 必须在 `i18n.h` 之前。** 否则 `T()` 宏会撞上 M5GFX 的
模板参数 `T`，报一堆看不懂的模板错误。

**引脚复用只走 `hal::GrovePort`。** 对已被 I2C 占用的引脚直接 `pinMode()`，在 ESP32 上会
覆盖引脚复用且**不会自己恢复**，之后插什么 I2C 器件都是「看不见」。
切换顺序固定：`Wire.end()` → `pinMode()` → 用完 `Wire.begin()`。

**Grove 口只有一套物理引脚。** I2C 器件和红外共用那两根线，所以进红外页要
`acquireGpio()` 把总线关掉，退出时必须 `releaseGpio()` 重建，否则环境页/测距页会全瞎。
串口的 `stat` / `i2c` 命令也要先看 `GrovePort::mode()`，不能无条件抢总线。

## 硬件事实（实测，别按文档改）

| 项 | 值 | 怎么确认的 |
|---|---|---|
| Grove SDA / SCL | GPIO**2** / GPIO**1** | 用 `Wire1` 扫会扫出内部器件，用 `Wire` 才对 |
| 机身内部总线 | `Wire1`（0x18 音频 / 0x34 键盘 / 0x69 IMU） | 同上 |
| ENV III | `0x44` SHT30 + `0x70` QMP6988 | `i2c n=3 29 44 70` |
| QMP6988 校准区 | 从 `0xA0` 起 25 字节 | 按 `0xD2` 读全是 0 |
| QMP6988 软复位 | 写 `0xE0=0xE6` 后末字节 NACK、返回 5 是正常的 | 别当失败重试 |
| Laser ToF | `0x29`，`0x010F=0xEACC` → VL53L1X（4 m） | 用 VL53L0X 库会读不出 |
| Unit IR RX | GPIO**2** | 按遥控器 3 秒记到 350 个边沿，静止 0 |
| Unit IR TX | GPIO1（推测） | 未接示波器确认 |
| Unit Hub U006 | 无源 1→3 直通板，没有 mux | ENV III + ToF 可同时在线；接不了 IR |

## 踩过的坑（都在代码注释里标了位置）

- **QMP6988 气压偏 46 hPa**：`convT` 里 `a1*dt` 必须 64 位乘法，32 位溢出。
- **VL53L1X 读到 `mm=0`**：连续模式下 GPIO 中断恒有效，`dataReady()` 和 RESULT 不同步。
  改成按需 `readRangeSingleMillimeters()`，并丢掉 init 后的第一帧。
- **`ui::width()` 会强制 `setFont(Font0)`**：所以大字后面接单位必须先量宽再切字体，
  反过来单位会叠在数字上。
- **英文标签比中文长一倍**：`Humidity` / `Pressure` / `Altitude` 在 10px 下近 46px，
  会压住数值。标签限宽 50px、数值列从 x=64 起。
- **诊断页英文叠字**：`Firmware` 与右对齐的版本号在 x≈170 相撞。标签降一号 + 值改 10px。
- **设置页 6 行 × 16px 顶到提示条**：改 15px 行距、从 y=17 起。
- **NVS 擦写**：亮度和音量连着按时不再每次 `saveSettings()`，改脏标记 + 主循环 1.5 s 节流。

## 串口协议（`tools/dev.py` 用）

```
help                    命令列表
stat                    版本 / 语言 / 当前 App / CC / NFC / 电量 / heap / I2C 地址
snap                    帧缓冲 RLE+base64 回传，dev.py 转 PNG
ui <home|rf|nfc|env|ir|tof|dash|settings|diag>
open <n>  back  home  sel <n>  key <e|d|s|u|n|l|r|c>
lang [zh|en]  bright <n>  i2c  demo
env  tof  tof1  tofdbg  qmp  qmp2      硬件诊断
```

`demo` 往采集缓冲里塞一帧合成 EV1527（`123456`），没有遥控器也能检查采集页排版。
`stat` 在 Grove 被红外占成 GPIO 时只回一行 `grove held as GPIO`，不会去抢总线。

## 验收

`python tools/regress.py` —— 一条串口连接跑 18 项：版本、九页可达、红外占用总线不被抢、
采集解码、80 次进出零泄漏、中英切换、回桌面。截图落在 `../shot2/regress/`。
