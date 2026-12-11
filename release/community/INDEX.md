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
| **MetaPass** | 2.4.0 | 1.14 MB | **自己带分区表**：只能整片刷 `*-full.bin`（无线必砖，见下） | alexwwang/meta-pass |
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

还有一类体积合格但同样只能 USB 的：**自己带分区表**的固件（目前只有 MetaPass）。

### MetaPass 怎么才能用

它不是"不能用"，是**必须整片刷**。它的发布包 `MetaPass-2.4.0.bin`（1,192,332 B）
本身就是 merged 包，自带 bootloader + 分区表 + app：

```
0x000000  bootloader
0x008000  分区表（M5Stack 官方布局）
0x010000  app（1,126,796 B，正好等于我们切出的 -app.bin）
```

它自带的分区表就是事故现场读到的那一份（逐项吻合）：

```
nvs      0x009000   24KB     factory  0x010000  1472KB
phy_init 0x00F000    4KB     pool_0   0x180000  1880KB
cardid   0x356000   16KB     store    0x35A000    24KB
pool_1   0x360000   4728KB   otadata  0x7FE000     8KB
```

所以正确的装法是连分区表一起写进去，它就在 `factory@0x10000` 里跑，不会再变砖：

```
esptool.py --port COMx --chip esp32c3 -b 921600 write_flash 0x0 metapass-2.4.0-full.bin
```

**两个代价**：

1. **Launcher 没了**（分区表都换了，它那套 `app0`/`ota_1` 不存在了）。回来必须
   USB 写回程票 `write_flash 0x0 release/pl-2.2.3/passlauncher-2.2.3-full.bin`。
2. **无线刷机通道也一起没了** —— 那个通道是 Launcher 提供的，MetaPass 里没有接收端。
   装上以后想换固件，只能插 USB。

反过来，走无线装它（写 `ota_1`）就是 2026-12-11 那次变砖：镜像合法、SHA 也对，
它一跑起来把分区表换成上面这套，而 `factory@0x10000` 是空的 → bootloader 无限复位、
只剩背光。Launcher 2.2.3 起在切槽前会扫 `meta_carve` / `pool_0`+`pool_1` /
`cardid`+`storeSha256` 并拒绝，所以现在选它会得到「拒绝安装」，不会砖。
