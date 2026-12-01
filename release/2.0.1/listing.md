# CapLab v2.0.1 — WebBurner 上架表单（可直接复制）

填写地址：<https://burner.m5stack.com> → 登录 M5Stack 社区账号 → 头像菜单 **Developer Center**（`/developer`）

> **两个入口别搞混**（前端路由已核实）：
> - 已有 CapLab 条目、只是发新版本 → 进 `/developer` → 点 CapLab → Versions → **New version**
>   （`/developer/firmware/<id>/versions/new`）
> - 首次上架、还没有条目 → `/developer/firmware/upload`
>
> 已有条目时误点 Upload firmware 会建出第二个同名固件，列表里出现两条 CapLab。
>
> 本次是从 **1.5.1 直接跳到 2.0.1**，2.0.0 没上架过，所以版本说明要覆盖 1.5.1 以来的全部变化。

| 字段 | 填入内容 |
|---|---|
| **Name** | `CapLab: Cap CC1101 / Sub-GHz + NFC Lab for Cardputer ADV`（沿用既有条目，别改） |
| **Version** | `2.0.1` |
| **Device** | **Cardputer ADV**（不要选 `Cardputer`，两者是不同分类） |
| **Categories** | `Tools / Network & Communication`（与既有条目一致） |
| **Github** | `https://github.com/shlxz/CapLab` |
| **FirmWare** | `CapLab-2.0.1-full.bin`（**合并镜像**，烧录地址 `0x0`） |
| **Cover** | `CapLab-2.0.1-cover.png`（1600×900，16:9） |
| **Visibility** | `Public`（提交后为 `Pending`，人工审核通过才公开） |
| **Version notes** | 见下方「本次版本说明」 |

> 名称要不要跟着改：2.0 已经从「CC1101 + NFC 实验室」扩到九个页面（射频、NFC 之外还加了
> 环境 / 红外 / 测距 / 仪表盘 / 设置 / 诊断 / 关于），原名只提了射频和 NFC。想体现的话可换成
> `CapLab 2: CC1101 / Sub-GHz + NFC + Units for Cardputer ADV`；不改也不影响功能，
> 老用户按名字找得到反而更好。改不改都能过审，只是搜索关键词略有差别。

> **不要用 `CapLab-2.0.1-app.bin` 上传。** 那是 app-only 镜像（`0x10000`），
> 只用于 M5Launcher 从 SD 卡安装。M5Burner 从 `0x0` 写整片，传它会报
> `Invalid image block, can't boot`。`full.bin` 已含 bootloader + 分区表 + otadata + app 四段，
> 静态校验过 `0x0` 头 `0xE9`、`0x8000` 魔数 `0xAA50`、`0xE000` otadata、`0x10000` app 头 `0xE9`。

## 固件描述（Description，粘贴用）

```
CapLab - Sub-GHz and NFC lab firmware for M5Stack Cardputer ADV with the Cap CC1101 & NFC cap (U219).

Built for the U219 cap, which brings a CC1101 sub-GHz transceiver and an ST25R3916 NFC front end on one board. Bruce does not initialise this cap (POWER_EN and RF_SW are missing), so the driver and UI were written from scratch.

Version 2 keeps that core and turns it into a pocket toolkit: the six-item menu became a nine-cell grid, one screen per job, with climate, IR and laser ranging added alongside radio, NFC and diagnostics. Everything is offline, keyboard-driven and bilingual.
```

## 功能列表（Features，粘贴用）

```
HOME
Nine-cell grid: radio, NFC, climate, IR, laser ranging, dashboard, setup, diagnostics, about. Arrow keys move, ENTER opens, 1-9 jump straight in.

RADIO (Cap CC1101)
- 32-channel RSSI spectrum sweep on 315 / 433 / 868 / 915 MHz with peak hold.
- Sub-GHz capture with PWM and raw decoding, replayed through the RMT peripheral for accurate timing.
- 1-4 switch band; arrow keys switch between the spectrum and the capture page.

NFC (ST25R3916)
- NFC-A tag reading: UID, ATQA, SAK and NDEF.
- Full-dump cloning of Type 2 Tags (NTAG213/215/216, Ultralight) into an 8-slot card library saved to NVS.
- Card emulation: replay a cloned tag with its real UID, or use the built-in NDEF tag. Verified with a phone reading https://www.m5stack.com.
- Polling runs with no timeout and no false "no card" errors: hold a tag near the reader and it appears; press ENTER to keep it, DEL to walk away.
- MIFARE Classic is read but not clonable (no Crypto1), and the UI says so instead of failing quietly.

CLIMATE (ENV III)
SHT30 + QMP6988: temperature, humidity, pressure and altitude, refreshed once a second.

IR
Learn a remote with the IR Unit, decode NEC into address and command, send it back on a software 38 kHz carrier. Live edge counter and a progress bar while learning.

LASER RANGING (TOF)
VL53L1X range in large digits over a 0-4 m scale.

DASHBOARD
Climate and distance on one screen, with online indicators for each unit, so you can see both without switching.

SETUP
Brightness, volume, language, TX permit, auto screen-off (15/30/60/120 s) and factory reset. Brightness and volume are saved at most once every 1.5 s to spare flash wear. Any key wakes the screen and that keypress is swallowed, so it cannot trigger the screen underneath.

DIAGNOSTICS
Grove bus scan with unit identification, radio and NFC chip status, free heap and uptime. Hot-plug a Unit and watch its address appear.

ABOUT
Firmware version, flash layout and which optional units are present.

UI
- Bilingual (Simplified Chinese / English), toggled instantly with the G key from any screen; the choice persists across reboots (NVS).
- Single Help key (H) available from any screen, and it returns you to the same screen.
- Keys: G language toggle, H help, ENTER confirm / primary action, DEL back, ; , . / move selection, 1-9 menu shortcuts (1-4 switch band on the radio screen).
- Technical values (UID, ATQA, dBm, chip names) use standard notation.

HARDWARE
Required: Cardputer ADV + Cap CC1101 & NFC (U219).
Optional: ENV III, Laser ToF, IR Unit, Unit Hub.

For authorised testing and your own cards / remotes only. Replaying sub-GHz transmissions may be regulated in your region; fit an antenna and transmit only where permitted.
```

## 本次版本说明（Version notes，只贴这一段）

这次是从 1.5.1 直接跳过来，2.0.0 没单独上架，所以下面覆盖 1.5.1 以来的全部变化。

```
2.0.1 (upgrade from 1.5.1)

New
- Nine-cell home grid replacing the six-item menu, one screen per unit.
- IR screen: learn a remote, decode NEC address/command, resend on a 38 kHz
  carrier, with a live edge counter and progress bar while learning.
- Climate screen for ENV III: temperature, humidity, pressure and altitude.
- Laser ranging screen for the ToF unit, large digits over a 0-4 m scale.
- Dashboard showing climate and distance together, with online indicators.
- Separate setup screen: brightness, volume, language, TX permit and auto
  screen-off (15/30/60/120 s). Any key wakes the screen without also
  triggering the screen underneath.
- Diagnostics screen: Grove bus scan with unit identification, chip status,
  free heap and uptime.
- About screen with version, flash layout and hardware presence.
- Radio screen merges the spectrum sweep and capture/replay into one place,
  switched with the arrow keys; 1-4 changes band.

Changed
- NFC no longer saves the first tag it sees. Poll, preview, then press ENTER
  to keep it. The 8-slot library gains select and delete.
- Movement keys are now ; , . / (four-way) and 1-9 for home shortcuts, up
  from ; . and 1-6.
- Brightness and volume write to NVS at most once every 1.5 s instead of on
  every keypress, to spare flash wear.
- The old system-info page split into setup, diagnostics and about.

Fixed
- Factory reset confirmation now expires 3 seconds after it appears. Before, a
  single accidental ENTER left the prompt armed forever, so a much later ENTER
  could wipe brightness, volume and language without warning.
- The NFC screen finally reports what happened. Empty library, no tag in front,
  save failure and delete all used to write into a buffer that was never drawn,
  so keys looked dead. Messages now appear as a bottom toast.
- Toasts no longer cover the row you are working on. The settings confirm for
  "Factory reset" sat exactly on top of the sixth row; the diagnostic last row
  had the same problem.
- The radio listening screen printed the same counter twice under two labels;
  the lower line now shows buffer occupancy (segments used out of 1400).
- The NFC idle subtitle no longer says "place the tag" twice; it now points at
  the back antenna and mentions auto-save.
- Diagnostics no longer overlaps "Firmware" with the version string in English.
- Settings rows no longer run into the bottom hint bar.
- The serial "stat" command no longer steals the Grove bus while the IR screen
  holds it as GPIO, which used to kill the IR listener silently.

Hardware verified on a real Cardputer ADV: Cap CC1101 reports version 0x14, the
ST25R3916 front end reports type 5 / rev 2, ENV III reads 23.8 C / 52.9 %RH /
1022.6 hPa, ToF reads 1910 mm, and ENV III + ToF stay on the bus at the same time
through a Unit Hub.
```

## 备用：2.0.0 那次内部版本的完整说明

仅当你要在别处（GitHub Release、论坛帖）展开 2.0.0 的细节时用，**别贴进 M5Burner 的版本说明**。

```
2.0.0 - Unit toolkit
Nine-cell grid, radio spectrum + capture merged, IR / climate / ranging /
dashboard / setup / diagnostics / about, NFC preview-then-save, auto screen-off.
```
