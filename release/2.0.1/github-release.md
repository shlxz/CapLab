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

## Changes in 2.0.1

Fixed
- Factory reset now asks for confirmation within 3 seconds. Before, a single accidental ENTER left the prompt armed forever, so a much later ENTER could wipe brightness, volume and language without warning.
- The NFC screen finally reports what happened. Empty library, no tag in front, save failure and delete all used to write into a buffer that was never drawn, so keys looked dead. Messages now appear as a bottom toast.
- Toasts no longer cover the row you are working on. The settings confirm for "Factory reset" used to sit exactly on top of the sixth row; toasts are now a full-width bar over the hint strip.
- The radio listening screen no longer prints the same counter twice. The lower line now shows buffer occupancy (segments used out of 1400).
- The NFC idle screen no longer says "place the tag" twice; the subtitle now points at the back antenna and mentions auto-save.

## Changes in 2.0.0

New
- Nine-cell home grid replacing the old six-item menu; every unit has its own screen and its own keys.
- The radio screen merges the spectrum sweep and the capture/replay page into one place, switched with the arrow keys. Bands change with 1–4.
- IR screen: learn a remote, decode NEC address/command, resend on a 38 kHz carrier. Live pulse counter and an 8-cell progress bar while learning.
- NFC screen: poll, preview a tag, then press ENTER to save it — no more auto-saving on first read. 8-slot library with select and delete.
- Dashboard shows ENV III and ToF together with online indicators.
- Settings gained auto screen-off (15/30/60/120 s). Any key wakes the screen and the wake-up keypress is swallowed, so it cannot trigger the screen underneath.
- Brightness and volume now write to NVS at most once every 1.5 s instead of on every keypress, to spare flash wear.

Fixed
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

**装哪个**：`full.bin` 给 M5Burner / esptool（写 `0x0`）；`app.bin` 给 M5Launcher（写 `0x10000`，或拷 SD 卡 `apps/` 目录）。别把 `app.bin` 传进 M5Burner，会报 `Invalid image block, can't boot`。

2.0.1 修了五个问题：恢复出厂确认态不再永久挂着、NFC 页的操作反馈不再丢失、toast 不再压住正在操作的那一行、射频守候态不再把同一个计数印两遍、NFC 等待态不再重复「贴卡」。
