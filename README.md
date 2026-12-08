# CAP LAB — firmware for the M5Stack Cardputer ADV

> **现役在研：CapTalk 0.1.29 / 0.3.81**（Cardputer ↔ AI Passport 双机对讲，见下文 CapTalk 一节）。
> CapLab 2.0.1 已封版，保留作 Unit 工具箱与实现参考；本 README 下半部分仍是它的文档。

[发布包（v2.0.1）](release/2.0.1/README.md) ｜ [2.0 发布说明](docs/2.0.0-发布说明.md) ｜ [1.5.1 开发笔记](firmware/README.md) ｜ [Cap CC1101 接入指南](docs/CC1101接入指南.md)

Custom firmware for the **M5Stack Cardputer ADV** that turns it into a pocket
toolkit for M5Stack Units: nine cells on the home grid, one job per cell,
offline and keyboard-driven.

| Home | Radio | Dash |
|---|---|---|
| ![home](shot2/regress/home.png) | ![radio](shot2/regress/rf_scan.png) | ![dash](shot2/regress/dash.png) |

## What it does

| Cell | Screen | Purpose |
|---|---|---|
| 1 | **Radio** | 32-channel RSSI spectrum with peak hold + sub-GHz capture / decode / replay (315 / 433 / 868 / 915 MHz) |
| 2 | **NFC** | Read NFC-A tags, 8-slot card library in flash, Type 2 Tag clone & emulate with the real UID |
| 3 | **Climate** | ENV III (SHT30 + QMP6988): temperature, humidity, pressure, altitude |
| 4 | **IR** | Learn a remote with the IR Unit, decode NEC, resend on a 38 kHz carrier |
| 5 | **ToF** | Laser ToF (VL53L1X, 4 m) large-digit range with a 0–4 m bar |
| 6 | **Dash** | ENV III and ToF side by side, with online indicators |
| 7 | **Setup** | Brightness, volume, language, TX permit, auto screen-off, factory reset |
| 8 | **Diag** | Grove bus scan with unit identification, chip status, heap, uptime |
| 9 | **About** | Version, which units are actually online, usage disclaimer |

Bilingual UI (Simplified Chinese / English, `G` toggles and persists), `H` opens
a help overlay from any screen and returns you where you were.
All strings live in one X-macro table (`firmware2/src/i18n.h`).

Sub-GHz and NFC talk to the **Cap CC1101 & NFC (U219)** on the rear EXT header;
the stock Bruce launcher never powers that cap (`POWER_EN` and `RF_SW` are left
floating), so both drivers are written from scratch.
MIFARE Classic cloning is **not** supported (no Crypto1 implementation).

## Install

| Method | File | Steps |
|---|---|---|
| M5Launcher / SD card | `release/2.0.1/CapLab-2.0.1-app.bin` | FAT32 SD card → M5Launcher → `SD` → select → `Install` |
| esptool (app only) | `CapLab-2.0.1-app.bin` | `write_flash 0x10000 CapLab-2.0.1-app.bin` |
| M5Burner / esptool (full) | `CapLab-2.0.1-full.bin` | Merged image: bootloader + partitions + otadata + app, flash at `0x0` |

Keys: `G` language ｜ `H` help ｜ `ENTER` primary action ｜ `DEL` back ｜
`;` `.` `,` `/` move ｜ `1-9` home cells ｜ `1-4` band on the radio screen.

## Build from source

```bash
cd firmware2
python -m platformio run                       # 2.0 mainline
python -m platformio run -t upload --upload-port COM7
```

`build_dir` points at a pure-ASCII temp directory on purpose: the Windows xtensa
`ld.exe` cannot create `firmware.map` under a non-ASCII path and fails to link.

Release packaging and the regression suite:

```bash
python tools/release.py 2.0.1     # two bins + m5burner split files + SHA256SUMS
python tools/make_cover.py        # 1600x900 store cover from real screenshots
python tools/regress.py           # regression suite over one serial connection
```

## CapTalk — the other two firmwares

`firmware4/` (Cardputer ADV, 0.1.29) and `firmware5/` (FoloToy AI Passport / ESP32-C3,
0.3.81) are a **pair**: same protocol + fragmentation layer (`src/link/frag.*` is one
file kept in sync), different hardware. They do ESP-NOW chat, quick phrases and
**push-to-talk voice over radio** (3 s / 24 KB μ-law per message).

**Two security modes, both available.** Out of the box they talk in cleartext —
plug in and it works, no pairing step. Set the same 6-digit code on both sides and
every fragment is encrypted with AES-128-CCM\* at the application layer (the 8-byte
header stays cleartext so receivers can still filter by group without decrypting).
Cost is 4% more airtime (121 → 126 fragments for a 3 s voice clip). Setting the code
to `0` goes back to cleartext — no reflash.

**Voice is not queued.** If a clip can't get through, it is dropped rather than retried
forever: a stuck clip must never block the next recording. Text drafts are the opposite —
they persist in NVS and are resent when the peer comes back.

| Read | Why |
|---|---|
| [docs/后续任务清单.md](docs/后续任务清单.md) | what is left, what is blocked on hardware, what needs a decision |
| [docs/CapTalk-协议规范-v0.md](docs/CapTalk-协议规范-v0.md) | byte-level frame layout and test vectors |
| [docs/CapTalk-加密配对.md](docs/CapTalk-加密配对.md) | pairing UX, why the crypto lives above ESP-NOW, what it does *not* protect against |
| [docs/对讲验收报告-0.3.73.md](docs/对讲验收报告-0.3.73.md) | what works, 8 real bugs found and fixed, speaker frequency response, known limits |
| [docs/验收总表.md](docs/验收总表.md) | last full acceptance run (generated) |
| [release/captalk-passport-0.3.81/README.md](release/captalk-passport-0.3.81/README.md) | how to flash, which of the two bins to pick |

| Text with retry mark | Voice + peer nickname |
|---|---|
| ![chat list](docs/screenshots/demo-03-sent-retry-mark.png) | ![duplex voice](docs/screenshots/demo-04-duplex-voice.png) |

*(Cardputer screenshots only — the Passport panel is write-only SPI, so it cannot be captured.
The `Passport` labels in the bubbles are the peer nickname, not the device being photographed.)*

One command reproduces every piece of evidence (13 stages, ~25 min, writes the table):

```bash
python tools/passport_accept_all.py                # boards auto-detected by asking `ver`
python tools/passport_accept_all.py --host-only    # no boards needed, ~3 s
python tools/passport_accept_all.py --with-soak --soak-minutes 20   # + long soak
```

> **One Passport unit had an intermittent transmit fault — it is currently working.**
> For a few hours it received fine (−36 dBm, better than the Cardputer) but transmitted
> almost nothing: `esp_now_send` returned `ESP_OK` while the send callback reported
> `ESP_NOW_SEND_FAIL`, a promiscuous sniffer saw zero frames from its MAC, and even a
> SoftAP beacon was invisible to a scan — i.e. below ESP-NOW, in the PHY transmit path.
> It survived old-firmware bisection, channel/power/calibration/NVS resets and a deep-sleep
> power cycle, then cleared after a full reflash. **Root cause not identified**, so treat it
> as intermittent rather than fixed: if `stat` shows `txok` stuck at 0 with `txfail` climbing,
> work through [docs/对讲验收报告-0.3.73.md](docs/对讲验收报告-0.3.73.md) §10 before blaming code.

## Repository layout

```
firmware/     CapLab 1.5.1 — sub-GHz + NFC only, released and field-verified
firmware2/    CapLab 2.0.1 — Unit toolkit, final release
   src/core/    app contract, registry, nav, chrome, settings
   src/hal/     grove port arbiter + drivers (env3, tof, ir)
   src/apps/    one file per home cell
   src/legacy/  CC1101 and NFC drivers ported from 1.5.1 unchanged
firmware3/    CapChat 0.3.4 — WiFi LLM chat client (never committed)
firmware4/    CapTalk 0.1.29 — Cardputer side of the intercom
firmware5/    CapTalk Passport 0.3.81 — ESP32-C3 intercom (no PSRAM)
captalk-py/   protocol reference implementation in Python (51 conformance checks)
tools/        CapTalk: dev.py, passport_dev.py, passport_accept_all.py,
                       passport_verify_image.py, flash_passport.py,
                       captalk_release.py, captalk_passport_release.py,
                       test_captalk.py, link2.py, stress_captalk.py, soak_captalk.py,
                       flash_pydict.py (pinyin dictionary)
              CapLab:  regress.py, release.py, make_cover.py, uitest.py
docs/         plans, acceptance reports, protocol spec, screenshots
docs/archive/ superseded plans (CapLab 2.0 to-do list, etc.)
backup/       factory dumps + serial logs (not in git)
release/      packaged binaries per version
```

`firmware/` (1.5.1) and `firmware2/` (2.0) build independently and share the NVS
namespace `app` keys `band` / `tx` / `en`, so flashing between them keeps band,
TX permit and language.

## License & disclaimer

MIT (see `LICENSE`).

For your own devices and authorised testing only. Replaying sub-GHz
transmissions and cloning NFC tags may be regulated where you live — fit an
antenna, stay on frequencies you are allowed to use, and never touch a tag or
remote that is not yours.
