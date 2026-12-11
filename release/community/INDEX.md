# AI Passport 社区固件库

SD 卡上的摆放（`/apfw` 是 Cardputer 的 AP-Flasher 默认扫描目录）：

| 目录 | 内容 | 怎么装 |
|---|---|---|
| `/apfw` | 上表里「无线可刷」的那 8 个 | Cardputer 上 AP-Flasher 选文件 → 确定 |
| `/apfw-usb` | 只能 USB 的 9 个 | 电脑 esptool 写 `0x0` 整片（app 段写 `0x20000`）|
| `/passport-restore` | Launcher 回程票 + CapTalk | 一次写 `0x0` 回到基线 |

## 无线可刷（app 段 ≤1.5MB，Cardputer → Passport）

| 名称 | 版本 | 大小 | 来源 | sha256 |
|---|---|---|---|---|
| Pipboy Living Clock | 0.6.1 | 0.91 MB | ricroad/folotoy-pipboy-living-clock | `1cfd951f3632491d` |
| Codex Passport | 1.0.0 | 0.98 MB | PHalfStudio/Codex-Passport | `34810ff5817e1b8f` |
| FoloToy Codex Buddy | 1.0.1 | 1.05 MB | bingkina/FoloToy-Codex-Buddy | `3917c7de1cc5e992` |
| macOS Voice Remote | 0.1.1 | 1.12 MB | （社区整理） | `00247e285abce8e9` |
| Vibe Typeless | 0.4.2 | 1.13 MB | （社区整理） | `c4e37b244d2fce45` |
| Niulai 语音助手 | 0.2.0 | 1.33 MB | JollySun/folo-ai-passport-niulai | `fc106330eb58945c` |
| Pocket Calendar | 0.1.0 | 1.45 MB | fanquanpp/FoloToy-calendar | `07c718a30cb5e539` |
| Passport TV | 1.3.0 | 1.47 MB | zpdeng1020-coder/ai-passport-tv | `42c681d2279e0cfe` |

## 只能 USB（9 个）

| 名称 | 版本 | 大小 | 原因 | 来源 |
|---|---|---|---|---|
| **MetaPass** | 2.4.0 | 1.07 MB | **会重写分区表**：跑起来后把 app0/ota_1 换成官方 `factory@0x10000` + `pool_*`，重启后 bootloader 找不到 app，只剩背光（2026-12-11 实测）。2.2.3 的 Launcher 会拒绝它 | alexwwang/meta-pass |
| CyberYAO | 1.3.0 | 1.90 MB | 1.90 MB 超 ota_1 的 1.5 MB | XadillaX/CyberYAO |
| Qoder Passport | 0.1.0 | 2.48 MB | 2.48 MB 超 ota_1 的 1.5 MB | kunlun322/Qoder-Passport |
| FoloToy Vibe Companion | 1.0.3 | 2.81 MB | 2.81 MB 超 ota_1 的 1.5 MB | lialun/folotoy-vibe-companion |
| Passport OS | 0.1.0 | 2.90 MB | 2.90 MB 超 ota_1 的 1.5 MB | manchunx7-bit/passport-os |
| Tokens Kanban | v33 | 2.97 MB | 2.97 MB 超 ota_1 的 1.5 MB | GreentailTohru-arch/Tokens-Kanban |
| AI Passport All-in-One | 0.5.52 | 3.74 MB | 3.74 MB 超 ota_1 的 1.5 MB | KevinCJM/ai-passport-all-in-one |
| Muse Passport | 1.0.5 | 3.82 MB | 3.82 MB 超 ota_1 的 1.5 MB | FalkoWing/muse-passport |
| Codex Passport Companion | 0.2.6 | 1.66 MB | 1.66 MB 超 ota_1 的 1.5 MB | gycodex/codex-passport-companion |

为什么要分两堆：无线通道（`fwb` v1）只写 `ota_1`，那个槽就是 1.5MB；
而且 `esp_ota_begin` 只认单个 app 镜像，整包（含分区表）会被判据挡掉。
超了就只能 USB 整片写 —— 那会**换掉整张分区表**，玩完要用回程票写回 `0x0`。

还有一类体积合格但同样只能 USB 的：**自己会重写分区表**的固件（目前只有 MetaPass）。
它不是大小问题，是它跑起来之后会按自己的布局把 `app0`/`ota_1` 重新切一遍，
导致下次启动 bootloader 找不到任何 app。Launcher 2.2.3 起在切槽前会扫这类特征并拒绝。
