# CapLab 2.0.1

A pocket toolkit for M5Stack Units, built for the Cardputer ADV. Nine-cell home grid, one screen per job, everything offline and keyboard-driven — no touch, no nested menus, no companion app.

## What's inside

- **Radio** — 32-channel RSSI spectrum around 315 / 433 / 868 / 915 MHz with peak hold, plus sub-GHz capture, PWM decoding and precise replay through the RMT peripheral. Needs the Cap CC1101 (U219) on the rear header.
- **NFC** — reads NFC-A tags, keeps an 8-slot card library in flash, and emulates Type 2 Tags (NTAG21x / Ultralight) with the real UID. Needs the Cap NFC.
- **Climate** — ENV III (SHT30 + QMP6988): temperature, humidity, pressure and altitude, refreshed once a second.
- **IR** — learn a remote with the IR Unit, decode NEC into address and command, send it back on a software 38 kHz carrier. Live edge counter and an 8-cell progress bar while learning.
- **ToF** — Laser ToF (VL53L1X) range in large digits over a 0–4 m bar.
- **Dash** — climate and distance on one screen, with online indicators for both.
- **Setup** — brightness, volume, language, TX permit, auto screen-off, factory reset.
- **Diag** — Grove bus scan with unit identification, radio and NFC chip status, free heap and uptime. Hot-plug a Unit and watch the address appear.

## Keys

`H` help · `G` switch language · `ENTER` primary action · `DEL` back · `;` `,` `.` `/` move · `1`–`9` jump to a home cell · `1`–`4` switch band on the radio screen.

The UI is bilingual (Simplified Chinese / English). Press `G` anywhere; the choice survives a reboot.

## Which file do I want

| File | Use | Flash at |
|---|---|---|
| `CapLab-2.0.1-full.bin` | **M5Burner / esptool / WebBurner** — merged image with bootloader, partition table, otadata and app | `0x0` |
| `CapLab-2.0.1-app.bin` | **M5Launcher** — app segment only, uses Launcher's own partition scheme | `0x10000` |
| `CapLab-2.0.1-m5burner.zip` | M5Burner desktop client, "add custom firmware" (json + four segments + cover) | client decides |
| `CapLab-2.0.1-cover.png` | Store cover, 1600×900 | — |

Both bins come from the same source; the only difference is the flash address. **Do not feed `app.bin` to M5Burner** — writing an app-only image at `0x0` fails with `Invalid image block, can't boot`.

## Flashing

M5Launcher: copy `CapLab-2.0.1-app.bin` to the SD card, then SD → select → Install. Or add the direct URL below under Favorites and install over OTA:

```
https://github.com/shlxz/CapLab/releases/download/v2.0.1/CapLab-2.0.1-app.bin
```

esptool:

```
esptool.py --chip esp32s3 -p COMx -b 115200 write_flash \
  --flash_mode dio --flash_freq 80m --flash_size 8MB \
  0x0 CapLab-2.0.1-full.bin
```

No need to hold G0; the command resets the board itself. Settings, the last captured waveform and the card library live in NVS, so they survive a reflash and are shared with CapLab 1.5.x.

## Checksums

```
f579eb14ef33834f9ab7b6be919ba920a2752d2b3a59e69952a61dcd8123d352  CapLab-2.0.1-app.bin
d25eb430b2f68ebf6457386b22cdc487350d5295207111eb49c87a2587b4450d  CapLab-2.0.1-full.bin
6d961c76141c6a2f7f87989f7b2758d59ea47c5af5ace2c87290305632087ea5  CapLab-2.0.1-m5burner.zip
```

## Changes since 1.5.1

This release jumps straight from 1.5.1 to 2.0.1; 2.0.0 was never published separately, so everything below is new since 1.5.1.

New
- Nine-cell home grid replacing the six-item menu, one screen per unit.
- IR screen: learn a remote, decode NEC address/command, resend on a 38 kHz carrier, with a live edge counter and progress bar while learning.
- Climate screen for ENV III: temperature, humidity, pressure and altitude.
- Laser ranging screen for the ToF unit, large digits over a 0–4 m scale.
- Dashboard showing climate and distance together, with online indicators.
- Separate setup screen: brightness, volume, language, TX permit and auto screen-off (15/30/60/120 s). Any key wakes the screen without also triggering the screen underneath.
- Diagnostics screen: Grove bus scan with unit identification, chip status, free heap and uptime.
- About screen with version, flash layout and hardware presence.
- Radio screen merges the spectrum sweep and capture/replay into one place, switched with the arrow keys; 1–4 changes band.

Changed
- NFC no longer saves the first tag it sees. Poll, preview, then press ENTER to keep it. The 8-slot library gains select and delete.
- Movement keys are now `;` `,` `.` `/` (four-way) and `1`–`9` for home shortcuts, up from `;` `.` and `1`–`6`.
- Brightness and volume write to NVS at most once every 1.5 s instead of on every keypress, to spare flash wear.
- The old system-info page split into setup, diagnostics and about.

Fixed
- Factory reset confirmation now expires 3 seconds after it appears. Before, a single accidental ENTER left the prompt armed forever, so a much later ENTER could wipe brightness, volume and language without warning.
- The NFC screen finally reports what happened. Empty library, no tag in front, save failure and delete all used to write into a buffer that was never drawn, so keys looked dead. Messages now appear as a bottom toast.
- Toasts no longer cover the row you are working on. The settings confirm for "Factory reset" sat exactly on top of the sixth row; the diagnostic last row had the same problem.
- The radio listening screen printed the same counter twice under two labels; the lower line now shows buffer occupancy (segments used out of 1400).
- The NFC idle subtitle no longer says "place the tag" twice; it now points at the back antenna and mentions auto-save.
- Diagnostics no longer overlaps "Firmware" with the version string in English.
- Settings rows no longer run into the bottom hint bar.
- The serial `stat` command no longer steals the Grove bus while the IR screen holds it as GPIO, which used to kill the IR listener silently.

## Hardware

Cardputer ADV (ESP32-S3, 8 MB flash, no PSRAM).

Optional: Cap CC1101 & NFC (U219), ENV III, Laser ToF, IR Unit, Unit Hub.

Verified on a real device: Cap CC1101 reports version `0x14`, the ST25R3916 front end reports type 5 / rev 2, ENV III reads 23.8 °C / 52.9 %RH / 1022.6 hPa, ToF reads 1910 mm, and ENV III + ToF stay on the bus at the same time through a Unit Hub.

## Notes

- MIFARE Classic cloning is not supported (no Crypto1). The UI says so instead of failing quietly.
- Sub-GHz replaying may be regulated where you live. Transmit only on frequencies you are allowed to use, and only with your own devices or with explicit permission.
- This is a personal project, not an official M5Stack product.

---

## 中文说明

CapLab 2.0 把 Cardputer ADV 变成 M5Stack Unit 随身工具箱：九格桌面、一屏一件事、全离线全键盘操作。射频（频谱 / sub-GHz 采集与重放）、NFC（读卡 / 卡库 / 模拟）、环境、红外、测距、仪表盘、设置、诊断，共九页。

**这是从 1.5.1 直接跳到 2.0.1**，2.0.0 没单独发布，所以变更说明里的内容都是相对 1.5.1 的。

装哪个：`full.bin` 给 M5Burner / esptool（写 `0x0`）；`app.bin` 给 M5Launcher（写 `0x10000`，或拷 SD 卡 `apps/` 目录）。别把 `app.bin` 传进 M5Burner，会报 `Invalid image block, can't boot`。

从 1.5.1 到 2.0.1 的主要变化：六项菜单换成九格桌面，新增红外、环境、测距、仪表盘四页（射频与 NFC 各自合成一页），原来的系统信息拆成设置、诊断、关于；NFC 改成先预览、按 ENTER 才存卡；顺带修了恢复出厂确认态不过期、NFC 反馈丢失、toast 遮挡正在操作的行等八个问题。
