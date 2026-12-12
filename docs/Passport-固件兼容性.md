# Passport 固件兼容性 —— 哪些能走 Cardputer 无线刷

> 结论先行：**只有分区表与 Launcher 布局一致、且是 app 镜像的固件能无线刷。**
> FoloToy 官方原厂、Passport OS、Vibe Typeless 这类"自带整套分区表"的固件一律不行，
> 只能 USB 从 `0x0` 写整片。这不是没做，是结构上装不进。

## 1. 本机布局（`firmware7/partitions.csv`）

| 分区 | 偏移 | 容量 |
|---|---|---|
| nvs | `0x9000` | `0x5000` |
| **otadata** | `0xE000` | `0x2000` |
| phy_init | `0x10000` | `0x1000` |
| app0（Launcher） | `0x20000` | `0x180000`（1.5MB） |
| ota_1（用户固件） | `0x1A0000` | `0x180000`（1.5MB） |
| spiffs | `0x320000` | `0x4E0000` |

`otadata` 在 `0xE000` 是整套防砖链的地基：Launcher 切槽前写 `try`，用户固件 setup 最早期把
boot 分区指回 `ota_0`，才保证"任何复位都先经过 Launcher"。

## 2. 三类固件的真实布局

| 分区 | FoloToy 官方 | Passport OS | Vibe Typeless / MacVoiceRemote | 本机 Launcher |
|---|---|---|---|---|
| nvs | `0x9000` 长 `0x6000` | `0x9000` 长 `0x6000` | `0x9000` 长 `0x6000` | `0x9000` 长 `0x5000` |
| phy_init | `0xF000` | `0xF000` | `0xF000` | `0x10000` |
| otadata | — | — | `0x35A000` | **`0xE000`** |
| app | `0x10000` factory，`0x7F0000` | `0x10000` factory，`0x400000` | `0x10000` factory + `ota_0@0x360000` + `ota_1@0x500000` | app0 `0x20000` / ota_1 `0x1A0000` |
| 数据 | — | cardid `0x410000`、storage `0x420000` | cardid `0x356000`、recovery `0x700000` | spiffs `0x320000` |

镜像体积：官方 ≈1.2–2MB、Passport OS 3.10MB、Vibe 1.25MB、MacVoice 1.24MB，
CapTalk Passport 系列 1.10–1.18MB。

## 3. AP-Flasher 的四道防呆（`firmware6/src/main.cpp`）

| 判据 | 代码位置 | 作用 |
|---|---|---|
| 首字节 `0xE9` | `main.cpp:271/329` | 不是 app 镜像就拒 |
| `chip_id == 5` | `main.cpp:~275` | 挡住把 Cardputer 的 S3 包发给 C3 |
| `0x8000` 处逐字节 `AA 50` | `main.cpp:282/336` | merged/full.bin 的分区表 magic |
| 大小 ≤ 1.5MB | `main.cpp:261` | ota_1 槽容量 |

⚠ 注释里写作 `0xAA50`，实际比较是 `pt[0]==0xAA && pt[1]==0x50`（两个字节）。
用 dword 读会得到 `0x020150AA`，永远判不中——写离线校验脚本时别踩。

## 4. ★ 实测更正：切出 app 段真的能跑（2026-12-10 深夜）

这一节原来写的是“哪怕切出 app 段也不行，三条各自独立”。**三条全部被真机否掉**，
原文保留在下方作为反面记录 —— 错的原因值得记住：

| 原判断 | 实测结果 | 错在哪 |
|---|---|---|
| 它 nvs 长 `0x6000`，尾页压本机 otadata `0xE000` → 必砸 | Vibe 跑完 otadata 两页**完好** | 无线只写 `ota_1`，**分区表一个字节没变**。它运行时按设备上那张表查 nvs，拿到的是我们的 `0x5000`（到 `0xE000` 就停）。"砸 otadata"只在 **USB 整片刷入**（它的表生效）时才成立 |
| `cardid`/`recovery` 落在本机 spiffs → 恢复逻辑会改数据区 | 一次也没碰，日志里连报错都没有 | 同上：它的表不生效，`esp_partition_find_first()` 找不到就跳过，这类固件普遍做了容错 |
| 没有 `launcherLink` → 复位不经过 Launcher，防砖链断 | **每次复位都回 Launcher**，`boot note: bad+1` | bootloader 的 rollback 实测是**开**的：otadata `state=PENDING_VERIFY`，未确认的固件下次复位自动回滚到 `ota_0` |

真机证据（`VibeTypeless 0.4.2` app 段 1,180,528 B 写入 `0x1A0000`）：

```
app_init: App version: v0.4.2-vibe-typeless
bsp_disp: 显示就绪 240x320        LVGL 就绪
bsp_btn: 按键就绪 ADC1_CH0 三键分压   ES8311 就绪
phy_init: failed to load RF calibration (0xffffffff) → full calibration → Saved
NimBLE: GAP name FoloVibe-DC62    vibe_app: vibe app ready
--- 复位 ---
Passport Launcher v2.1.1 → boot note: bad=1 → auto launch → Vibe 又起来
```

两个副产品值得记：
- 它自己重做了 RF 校准（phy_init 校验失败 → full calibration），写在我们表的 `phy_init 0x10000`，不冲突。
- app 镜像与分区位置无关（MMU 换页表），所以给它 `factory@0x10000` 编的镜像放进 `ota_1@0x1A0000` 照跑。

## 4.1 现在能装什么

| 固件 | app 段 | 无线 | 备注 |
|---|---|---|---|
| CapTalk Passport 全系 | 1.11–1.18 MB | ✅ | 原生适配，会自己清 `try` |
| **VibeTypeless 0.4.2** | 1.13 MB | ✅ **实测跑通** | BLE 键盘，要配 Mac/手机才有意义 |
| MacVoiceRemote 0.1.1 | 1.12 MB | ✅ 判据通过 | 未真机跑 |
| Passport OS 0.1.0 | 2.90 MB | ❌ | 超 `ota_1` 的 1.5 MB，只能 USB 整片 |

切法（`tools/split_fw_app.py` 会顺手按 Flasher 的四道防呆判定）：

```bash
python tools/split_fw_app.py temp/pf/vibe-typeless-0.4.2-full.bin -o release/community
# [PASS] 可以直接无线刷进 ota_1  → 把 -app.bin 放进 SD 的 /apfw，apflash 里选它
```

要装 Passport OS 得扩槽：`ota_1` 从 `0x180000` 涨到 `0x300000`（3 MB），spiffs 让位 1.5 MB。
这是分区表改动，需要整片重刷，收益是「唯一一个装不进的变成能装」—— 暂不做。

## 4.2 2.1 的计数规则（为什么不再“3 次就锁死”）

不认 `launcherLink` 的固件每次复位都回 Launcher，`bad` 会一路加。旧阈值 `3` 意味着
**玩三次就得手动进菜单**，观感像"启动器坏了"。2.1 改成：

- `MAX_BAD` 3 → **6**
- 启动屏按任意键 / 串口 `menu` → **清账**（`bad=0`）。用户主动介入 = 他要操作，这笔账没有故障含义
- 启动屏文案 `启动失败 N/3` → **`上次启动未确认 N/6`**（对社区固件来说这是设计行为，不是失败）

实测序列（Vibe 装进 `ota_1`，连续复位）：`bad=0/1/2/3/4/5` 每次都 `auto launch`；
到 `bad=6` 停手；按一下键 → `boot bad=0 try=0`，再复位恢复自动启动。

## 5. 两条路（由固件大小决定）

**无线（SD + AP-Flasher → Launcher 接收）** —— ≤1.5MB 的 app 段都走这条，**含社区固件**（2.1 起）：
```bash
# Cardputer 上跑 apflash；文件放 SD 的 /apfw（只认 .bin，缺目录会回退根目录）
goflash 0x3A0000 <size>     # 地址是 Cardputer 自己 flash 里的存放点，不是 Passport 槽地址
```

**USB 整片** —— 超 1.5MB，或者你要它自己那张分区表（Passport OS 这类）：
```bash
python -m esptool --chip esp32c3 -p COM6 -b 460800 write_flash 0x0 <xxx-full.bin>
```

**回来：写 `release/pl-2.1.1/passlauncher-2.1.1-full.bin` 到 `0x0`**
```bash
python -m esptool --chip esp32c3 -p COM6 -b 460800 write_flash --force 0x0 release/pl-2.1.1/passlauncher-2.1.1-full.bin
```
它是「bootloader + 我们的分区表 + Launcher app」拼的（1,189,856 B），otadata 处是无效 CRC
→ bootloader 走默认槽 app0 = Launcher，实测一条命令就回到
`Passport Launcher v2.0.1 → setup done → auto launch → CapTalk 0.4.9 → launcher: healthy`。

⚠ **别用 `CapTalk-Passport-0.4.9-full.bin` 当回程票**（2026-12-10 实测踩过）：
它的 app 段是 **CapTalk 本身**，写 `0x0` 会把 app0 顶成 CapTalk，Launcher 就没了
（`ver=0.4.9`、`slot ... pl=0`）。那时还得再补写 `passlauncher-2.0.1-app.bin` 到 `0x20000`
和 `CapTalk-Passport-0.4.9-app.bin` 到 `0x1A0000` 才能重建双槽。
`0.4.9-full.bin` 的正确用途是「把分区表恢复成我们的布局 + 拿到一个能跑的 CapTalk」，
不是「恢复 Launcher」。

官网 `ai-passport.folotoy.cn` 每个玩法页的「安装」是浏览器 Web Serial 直刷，不需要 bin 文件。

## 6. SD 卡目录约定（2026-12-10 整理）

```
/apfw/                          ← AP-Flasher 唯一扫描目录，只放能无线刷的 app 镜像
  CapTalk-Passport-0.4.9-app.bin     1179216 B  现役（带 launcherLink）
  CapTalk-Passport-0.3.73-app.bin    1144848 B  加密配对前的老版，对照用
  FIRMWARE-NOTES.txt                           摆放说明（.txt 不会被扫出来）

/passport-restore/              ← USB 回程票，别放进 /apfw
  passlauncher-2.0.1-full.bin        1189776 B  ★ 一步回程票：写 0x0 直接回 Launcher（实测通过）
  CapTalk-Passport-0.4.9-full.bin    1310288 B  恢复我们的分区表 + 一个能跑的 CapTalk（不等于恢复 Launcher）
  CapTalk-Passport-0.4.7-app.bin     1177872 B  无 launcherLink，仅留档（挪出 /apfw 防误刷）

/passport-usb/                  ← 官方/社区热门固件，离线备份，只能 USB 刷
  PassportOS-0.1.0-full.bin          3104672 B  manchunx7-bit/passport-os（15 应用 / 5 主题）
  VibeTypeless-0.4.2-full.bin        1246064 B  xiabill/ai-passport（Mac 语音输入遥控）
  MacVoiceRemote-0.1.1-full.bin      1236464 B  ihonghong/ai-passport-macos-voice-remote
```

sha256（2026-12-10 下载）：
```
dd39f266396b33ed7ee0ff48161f801d1bff3999096922902fce973ecb0e81a6  PassportOS-0.1.0-full.bin
1c4649e0688119abf28a83367e2648c4e9212af821220aab5747468a0c1d0c90  VibeTypeless-0.4.2-full.bin
a88c62cc893c3de29a58df8b607f300df9a0082b95c1a6f7ff2aa5d2fbc06eaf  MacVoiceRemote-0.1.1-full.bin
```

这三个不入 git（第三方版权产物），只留在 SD。

## 7. 真机实测（2026-12-10，COM6）

Passport OS v0.1.0 写 `0x0` 后完整启动，音频链路也通：

```
app_home: Home app started; free heap: 138 KB
main: Passport OS Boot Complete. Initial Free Heap: 77 KB
bsp_audio: ES8311 就绪(定制扬声器增益曲线 0~+18dB)
boot_chime: boot chime done
```

它自带串口按键注入 —— `u`=Up / `d`=Down / `o`=OK / `l`=Long-OK / `k`=Long-Down / `1`-`8`=App。
实测切换：App6 首页 → App1 城市收音机 → App2 随身 AI 语音 → App8 俄罗斯方块，
堆 123K → 118K → 119K，干净回收。
Wi-Fi 未配置时打 `NVS namespace wifi doesn't exist` 属正常，配网后才联网。

回程实测（一条命令）：

```
write 0x0 passlauncher-2.0.1-full.bin
Passport Launcher v2.0.1 → boot note: bad=0 → setup done → auto launch
→ CapTalk 0.4.9 → otadata -> launcher → launcher: healthy
```

⚠ 第一次的错误尝试：拿 `0.4.9-full.bin` 当回程票，起来是 `ver=0.4.9 / slot run=app0 pl=0`，
Launcher 被顶掉，得再补写 `pl-app → 0x20000` + `0.4.9-app → 0x1A0000` 才恢复双槽。

## 8. 抓包记

- `api.github.com` / `raw.githubusercontent.com` 直连可用；
  `release-assets.githubusercontent.com` 直连会被 reset、代理也只下到几百 KB。
  走 `https://ghfast.top/https://github.com/...` 能跑满 200KB/s，3MB 十几秒下完。
- 官网 `ai-passport.folotoy.cn` 是 SPA（Next.js + vite-rsc），页面 HTML 里没有固件直链；
  `/api/plays/<id>` 等猜测端点全是 404。要拿第三方玩法只能走页面上的浏览器刷机。

## 9. 固件库（SD 卡 `/apfw` + `/apfw-usb`）2026-12-11

扫了 17 个社区/官方包，按**与 apflash / fwbsrv 相同的四道判据**分成两堆
（清单 `release/community/INDEX.md`，流程 `docs/Passport-SD卡.md`）：

| 类别 | 数量 | 说明 |
|---|---|---|
| 可无线 | 8 | app 段 ≤1.5 MB 且是合法 app 镜像：pipboy-clock 0.6.1 / codex-passport 1.0.0 / codex-buddy 1.0.1 / macos-voice-remote 0.1.1 / vibe-typeless 0.4.2 / niulai 0.2.0 / pocket-calendar 0.1.0 / passport-tv 1.3.0 |
| 只能 USB（体积） | 8 | cyberyao 1.3.0 / qoder-passport 0.1.0 / vibe-companion 1.0.3 / passport-os 0.1.0 / tokens-kanban v33 / all-in-one 0.5.52 / muse-passport 1.0.5 / codex-companion 0.2.6 |
| 只能 USB（会改分区表） | 1 | **metapass 2.4.0** —— 体积合格、镜像合法，但它跑起来会把分区表换掉，无线刷必砖 |

⚠ 判据不是"大小"一条：`codex-companion-0.2.6-full.bin` 只有 1.66 MB 也进不了无线 ——
它是整包（`0x8000` 是分区表），无线通道只认 app 镜像。

实测：`pipboy-clock-0.6.1-app.bin`（954704 B）从 Cardputer 无线装进 `ota_1`，
重启跑起 FoloToy-AI-Passport 0.6.1，ES8311 出声正常；再无线装回 CapTalk 0.4.9
（`done=288`）→ `launcher: healthy`。**整条链路（SD → Cardputer → ESP-NOW →
Launcher → 切槽 → 启动）闭环。**

## 10. ★ 第三类：体积合格但会重写分区表（2026-12-11 事故）

`metapass-2.4.0-app.bin`（1.07 MB）四道判据全过：`0xE9` / `chip_id==5` /
`0x8000` 处不是 `AA 50` / 不超 1.5 MB。无线写进 `ota_1` 也完全成功，
读回 SHA 与发送端一致（`sha=1/0 rx=1126796`）。**然后它就是一个砖。**

它启动后按自己的布局重写分区表：

| | Launcher | MetaPass |
|---|---|---|
| app | `app0 0x20000`、`ota_1 0x1A0000` | `factory 0x10000`（1472 KB） |
| 数据 | `spiffs 0x320000` | `pool_0 0x180000` / `pool_1 0x360000` / `cardid` / `store` |
| otadata | `0xE000` | `0x7FE000` |

换完一复位，bootloader 从 `0x10000` 找 app —— 空的，也没有第二个 app 槽可退，
于是无限 `bootloader_reset()`：**屏上只剩背光**，串口只有 ROM banner
（`rst:0x3 (RTC_SW_SYS_RESET)`、`boot:0xa`，`Saved PC` 每轮都是 `0x403cf94c`，
在 bootloader 的 IRAM 里；**没有任何 app 输出**）。

### 10.1 怎么 10 秒判断是不是这个

| 检查 | 结果 |
|---|---|
| 串口发 `stat` / `ui` / `ver` | 完全无回应（app 没跑） |
| 串口日志 | ROM banner 反复出现、无 `Passport Launcher` / 无 panic |
| 读 `0x8000` 4 KiB | magic 是 `AA 50`，但 label 出现 `factory` / `pool_0` / `pool_1` / `cardid` / `store`，`otadata` 在 `0x7FE000` |
| 读 `0x10000` 首 64 B | 全 `FF` —— factory 里根本没 app |

最后一条是铁证：Launcher 的镜像还完好地躺在 `0x20000`（官方布局里那只是 factory
内部的偏移），bootloader 不看那个地址。

### 10.2 修

```
esptool.py --port COMx --chip esp32c3 -b 921600 write_flash \
  0x0 release/pl-2.2.3/passlauncher-2.2.3-full.bin
```

4 秒。起来后 `stat` 应见 `bad=0 valid=1`，`gotoLauncher: reboot` → `setup done`。

⚠ **这个场景下"清 `0xE000` + 擦 `0x1A0000`"的老办法完全无效**：分区表被换之后，
`0xE000` 是 nvs、`0x1A0000` 是 `pool_0`、otadata 在 `0x7FE000`。清完照样循环，
极易误判成"app0 也坏了"。

### 10.3 2.2.3 的防线

Launcher 在**切槽之前**扫镜像里的分区迁移特征（`meta_carve` / `pool_0`+`pool_1` /
`cardid`+`storeSha256`），命中就不切槽、擦掉刚写的那份、回报 `BYE(1)`，
屏上显示「拒绝安装：它会重写分区表」。实测：传输跑完 276 块、SHA 对上，
然后 `result=4 unsafe=1 done=0 page=1` —— **设备停在接收页，旧固件照常跑**。
18 个镜像里只有 metapass 命中，零误报。

### 10.4 还有一条被误导的

那次 Cardputer 报的是 `final=-1 fail=receiver rejected`，但**传输其实成功了**——
前一行 `retx=1 final=1` 是块级统计。A_DONE 回执落在 Launcher「2 秒后自动重启」
的窗口里丢了。所以"报失败"和"真的刷进去了"能同时发生，别拿 `final=-1` 断定没写。

### 10.5 结论：MetaPass 能用，只是不能走无线

`MetaPass-2.4.0.bin`（发布包原件，1,192,332 B）是 merged 包：

| 偏移 | 内容 |
|---|---|
| `0x000000` | bootloader |
| `0x008000` | 分区表（官方布局） |
| `0x010000` | app（1,126,796 B = 我们切出的 `-app.bin`，逐字节一致） |

它自带的分区表与事故现场读到的那份逐项吻合（`factory@0x10000` 1472KB /
`pool_0@0x180000` / `cardid@0x356000` / `store@0x35A000` / `pool_1@0x360000` /
`otadata@0x7FE000`）。所以：

```bash
esptool.py --port COMx --chip esp32c3 -b 921600 write_flash 0x0 metapass-2.4.0-full.bin
```

连分区表一起写，它就在自己的 `factory` 里正常跑。**代价是 Launcher 和无线刷机通道
一起消失**（通道是 Launcher 提供的），想换固件只能再插 USB 写回程票 `0x0`。

反过来说，无线写 `ota_1` 永远不行：`ota_1` 是我们这套布局里的槽，MetaPass 一启动
就把布局换掉，而官方布局的 `factory@0x10000` 是空的。这不是"大小超限"能靠放宽
判据解决的，是**固件自带分区表**这个本质问题 —— 所以 2.2.3 直接拒绝，而不是放行后
赌它能跑。

### 10.6 ★ 2026-12-12 真机把去程回程都走了一遍

10.5 是推理，这节是实测。用 `temp/metapass_trial.py`（写完立刻在同一进程里开串口抓日志，
避开 C3 的 CDC 卡端点）。

**去程**（`write_flash 0x0 metapass-2.4.0-full.bin`，1,192,336 B → 6.3s，`Hash of data verified`）：

```
boot: Defaulting to factory image
boot: Loaded app from partition at offset 0x10000
app_init: Project name: FoloToy-AI-Passport   App version: v2.4.0   ESP-IDF: v5.5.3
meta-pass: meta-pass launcher 启动
meta_carve: flash region_protected wrapped (dangling ota cache bypassed)
meta_carve: fresh device (safe table); no carve yet        ← 安全的原因就在这一行
bsp_disp: 背光 LEDC 就绪 gpio=21 / 显示就绪 240x320 / LVGL 就绪
bsp_i2c: 0x18 ES8311 音频 codec、0x63 CW2017 电量计
bsp_btn: ADC1_CH0 三键分压（IoT Button 4.2.0）/ bsp_batt: 优特利 520mAh profile
meta-pass: 就绪:APP 槽=0 free=6766592B s0=0 s1=0 s2=0
```

**"会不会砖"的判据被钉死了**：只取决于 `meta_carve` 判定当时那张表是不是它自己的。
整片刷时表已经是它的 → `no carve yet` → 不重写 → 安全；无线刷时表是 Launcher 的
→ 判定要 carve → 换表 → 砖。**跟镜像字节无关**，所以同一份 bin 两种结果。

**一个实操坑**：MetaPass **不读串口输入**。开串口后 `ser.write()` 会一直阻塞到超时
（40s 都没返回一行），既没有 `key`/`stat` 这类命令，也没有任何回显。屏只写不读，
于是装上以后**没有任何自动化验收手段**，只能靠人眼。这是我们这套工作流最在意的一点。

**回程**（`write_flash 0x0 passlauncher-2.2.7-full.bin`，6.3s）一次成功，
`ota_1` 里的 BookReader 0.1.0 完好 —— `pool_0` 起点 0x180000 虽然盖住 0x1A0000，
但 `no carve` 时它根本没往那写：

```
Passport Launcher v2.2.7   boot note: bad=0
setup done → auto launch → launch -> ota_1 @0x1A0000
otadata -> launcher
BookReader v0.1.0 章数=152 压缩块=739536 最长章=13427
layout rows=321 pages=21 / first frame ok stack_free=6592 / launcher: healthy
```

回程后 `passport_diag_boot.py` 复核：分区表回到 `app0@0x20000`/`ota_1@0x1A0000`/
`spiffs@0x320000`，otadata `seq=3→ota_1 VALID`、`seq=2→app0 VALID`、CRC 全对，
`0x10000` 全 FF。

**结论**：能玩，但性价比低 —— 换一次两根 USB 命令、期间丢掉无线刷新能力、
装上后无法串口验收。日常值守 Launcher + `ota_1` 更划算。
