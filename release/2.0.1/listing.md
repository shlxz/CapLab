# CapLab v2.0.1 — WebBurner 上架表单（可直接复制）

填写地址：<https://burner.m5stack.com> → 登录 M5Stack 社区账号 → 头像菜单 **Developer Center**（`/developer`）

> **两个入口别搞混**（前端路由已核实）：
> - 已有 CapLab 条目、只是发新版本 → 进 `/developer` → 点 CapLab → Versions → **New version**
>   （`/developer/firmware/<id>/versions/new`）
> - 首次上架、还没有条目 → `/developer/firmware/upload`
>
> 已有条目时误点 Upload firmware 会建出第二个同名固件，列表里出现两条 CapLab。

| 字段 | 填入内容 |
|---|---|
| **Name** | `CapLab 2.0: Unit Toolkit for Cardputer ADV` |
| **Version** | `2.0.1` |
| **Device** | **Cardputer ADV**（不要选 `Cardputer`，两者是不同分类） |
| **Categories** | Tools / Utilities（以实际下拉项为准，选最接近的） |
| **Github** | `https://github.com/shlxz/CapLab` |
| **FirmWare** | `CapLab-2.0.1-full.bin`（**合并镜像**，烧录地址 `0x0`） |
| **Cover** | `CapLab-2.0.1-cover.png`（1600×900，16:9） |
| **Visibility** | `Public`（提交后为 `Pending`，人工审核通过才公开） |
| **Version notes** | 见下方 Changelog |

> **不要用 `CapLab-2.0.1-app.bin` 上传。** 那是 app-only 镜像（`0x10000`），
> 只用于 M5Launcher 从 SD 卡安装。M5Burner 从 `0x0` 写整片，传它会报
> `Invalid image block, can't boot`。`full.bin` 已含 bootloader + 分区表 + otadata + app 四段，
> 静态校验过 `0x0` 头 `0xE9`、`0x8000` 魔数 `0xAA50`、`0xE000` otadata、`0x10000` app 头 `0xE9`。

## Description（英文，粘贴用）

```
CapLab 2.0 turns a Cardputer ADV into a pocket toolkit for M5Stack Units.

Nine-key home grid, one screen per job, everything offline and keyboard-driven:
no touch, no menus hidden behind menus, no companion app.

WHAT'S INSIDE
- Radio: 32-channel RSSI spectrum around 315 / 433 / 868 / 915 MHz with peak
  hold, plus sub-GHz capture, PWM decoding and precise replay through the RMT
  peripheral. Works with the Cap CC1101 (U219) on the rear header.
- NFC: read NFC-A tags, keep an 8-slot card library in flash, and emulate
  Type 2 Tags (NTAG21x / Ultralight) with the real UID. MIFARE Classic is read
  but not clonable (no Crypto1), and the UI says so instead of failing quietly.
- Climate: ENV III (SHT30 + QMP6988) temperature, humidity, pressure and
  altitude, refreshed once a second.
- IR: learn a remote with the IR Unit, decode NEC into address and command,
  and send it back on a software 38 kHz carrier.
- ToF: Laser ToF (VL53L1X) range in large digits with a 0-4 m bar.
- Dash: climate and distance side by side, so you can see both units at once.
- Setup: brightness, volume, language, TX permit, auto screen-off, factory reset.
- Diag: Grove bus scan with unit identification, radio and NFC chip status,
  free heap and uptime. Hot-plug a Unit and watch the address appear.

DETAILS THAT MATTER
- Bilingual UI (Simplified Chinese / English). Press G anywhere; the choice
  survives a reboot.
- Press H anywhere for a help overlay, and it returns you to the same screen.
- Settings, the last captured waveform and the card library live in NVS, so
  they survive a reflash and are shared with CapLab 1.5.x.
- Two install paths from one binary: M5Launcher (SD card, app partition) and
  M5Burner / esptool (full image). Settings carry over between them.

KEYS
H help, G language, ENTER primary action, DEL back, ; . , / move,
1-9 jump to a home cell, 1-4 switch band on the radio screen.

HARDWARE
Cardputer ADV (ESP32-S3, 8 MB flash, no PSRAM).
Optional: Cap CC1101 & NFC (U219), ENV III, Laser ToF, IR Unit, Unit Hub.

Notes: MIFARE Classic cloning is not supported. Sub-GHz replaying may be
regulated in your region; transmit only on frequencies you are allowed to use,
and only with your own devices or with explicit permission.
```

## Version notes / Changelog（粘贴用）

```
2.0.1 - feedback and layout fixes

Fixed
- Factory reset now asks for confirmation within 3 seconds. Before, a single
  accidental ENTER left the prompt armed forever, so a much later ENTER could
  wipe brightness, volume and language without warning.
- The NFC screen finally reports what happened. Empty library, no tag in front,
  save failure and delete all used to write into a buffer that was never drawn,
  so keys looked dead. Messages now appear as a bottom toast.
- Toasts no longer cover the row you are working on. The settings confirm for
  "Factory reset" used to sit exactly on top of the sixth row; toasts are now a
  full-width bar over the hint strip.
- The radio listening screen no longer prints the same counter twice. The lower
  line now shows buffer occupancy (segments used out of 1400) instead.
- The NFC idle screen no longer says "place the tag" twice; the subtitle now
  points at the back antenna and mentions auto-save.

2.0.0 - Unit toolkit

New
- Nine-cell home grid replacing the old six-item menu; every unit has its own
  screen and its own keys.
- Radio screen merges the spectrum sweep and the capture/replay page into one
  place, switched with the arrow keys. Bands are changed with 1-4.
- IR screen: learn a remote, decode NEC address/command, resend on a 38 kHz
  carrier. Live pulse counter and an 8-cell progress bar while learning.
- NFC screen: poll, preview a tag, then press ENTER to save it - no more
  auto-saving on first read. 8-slot library with select and delete.
- Dashboard shows ENV III and ToF together with online indicators.
- Settings gained auto screen-off (15/30/60/120 s). Any key wakes the screen and
  the wake-up keypress is swallowed, so it cannot trigger the screen underneath.
- Brightness and volume now write to NVS at most once every 1.5 s instead of on
  every keypress, to spare flash wear.

Fixed
- Diagnostics no longer overlaps "Firmware" with the version string in English.
- Settings rows no longer run into the bottom hint bar.
- The serial "stat" command no longer steals the Grove bus while the IR screen
  holds it as GPIO, which used to kill the IR listener silently.

Hardware support verified on a real Cardputer ADV: Cap CC1101 reports
version 0x14, the ST25R3916 NFC front end reports type 5 / rev 2, ENV III reads
23.8 C / 52.9 %RH / 1022.6 hPa, ToF reads 1910 mm, and ENV III + ToF stay on the
bus at the same time through a Unit Hub.
```
