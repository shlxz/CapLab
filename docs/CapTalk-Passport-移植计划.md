# CapTalk Passport —— 把 CapTalk 搬到 AI Passport 上

目标：让 FoloToy **AI Passport**（ESP32-C3 工牌）也能用 CapTalk 那套 ESP-NOW
聊天/对讲协议，并且**在没有 Cardputer 的情况下**也能和它互通。

代码在 `firmware5/`，协议与链路层直接复用 `firmware4/`（一字未改）。

> ⚠ 现状：**手上没有实机**。这份代码保证的是「编译通过 + 主机单测全过」，
> 不保证「上机就能跑」。硬件相关的三处必须现场校准，见 §5。

---

## 1. 为什么不能直接把 firmware4 刷进去

| | Cardputer ADV | AI Passport |
|---|---|---|
| MCU | ESP32-S3 双核 240MHz | **ESP32-C3 单核 160MHz**（RISC-V） |
| 内存 | 512KB SRAM + 8MB PSRAM | **400KB SRAM，无 PSRAM** |
| Flash | 8MB | 8MB |
| 屏幕 | 240×135 IPS（横屏） | **240×320 ST7789P3（竖屏）** |
| 输入 | TCA8418 矩阵键盘 | **三颗键，共用一根 ADC 引脚**（上/下/确定） |
| 音频 | ES8311 @0x18（M5Unified 调好） | ES8311 @0x18，**自己的 I2S 引脚** |
| 电量 | AXP192 | CW2017 @0x63 |
| 分区 | app0 @0x10000 | **app0 @0x20000** |

两个后果：固件二进制完全不通用（连镜像头里的 chip_id 都不一样，C3 是 5），
界面代码、输入代码、音频初始化全部要重写。

---

## 2. 硬件事实的来源

`firmware5/src/bsp.h` 抄自官方 BSP
`folotoy/ai-passport → components/bsp/include/bsp_pins.h`（MIT）。
**换板子/固件升级时回去核对那个文件，不要凭这里的记忆。**

关键几条（原注释里写了「为什么是这个值」，这里只列结论）：

```
LCD   : MOSI 9 / SCLK 8 / CS 1 / DC 20 / RST -1（软复位）/ BL 21（LEDC）
        240×320，SPI mode 0，80MHz，**出厂需要 INVON（反色）**
按键  : 三键共用 GPIO0(ADC1_CH0)，外部 10k 上拉 + 分压
        上 0Ω→0mV / 下 1k→300mV / 确定 2.2k→595mV / 松开 3300mV
I2C   : SDA 10 / SCL 7；ES8311 0x18，CW2017 0x63
I2S   : MCLK 6 / BCLK 5 / WS 3 / DOUT 2 / DIN 4，PA_CTRL 未接
```

两个坑写在 `bsp.h` 里但值得再说一次：

- **不能用内部上拉**（约 45kΩ、精度差），三档会全挤进 0~154mV 并随温漂重叠。
- **LCD 的 RST 脚没接 MCU**，只能发 SWRESET 软复位。所以 `Lcd::begin()` 里
  `pin_rst = -1`，别改成某个 GPIO「试试看」。

---

## 3. 能力裁剪：没有键盘，就不可能「打字」聊天

这是移植里最需要说清的一件事。

CapTalk 在 Cardputer 上主线是**打字**：有 60 多键的矩阵键盘，还有拼音输入法
（词库 1.3MB 烧在 flash 尾部）。Passport 只有三颗键，一次只能选。

所以这一版把主线换成 **语音 + 12 条短句**：

| 操作 | 行为 |
|---|---|
| **按住「确定」** | 立刻开始录音（不等长按判定，否则前 500ms 白说），松开发送 |
| 按住不足 0.4 秒 | 当点击：打开短句面板 |
| 短句面板：上下选、确定发 | 12 条常用话（"在吗""收到""马上到"…） |
| 上/下短按 | 翻历史 |
| 长按「上」 | 设置页 |
| 长按「下」 | 上线 / 离线 |
| 收到语音 | **自动播放**（可穿戴设备看不见屏幕，声音才是通知） |

短句可以用串口改：`quick <0-11> <文本>`，存 NVS。

> 未来想真正「输入文字」的三条路（都不在 0.1.0）：
> ① BLE 从手机/小程序灌过来（Passport 有 BLE 5）；
> ② NFC 碰一碰触发预设（被动标签，只能被读，做触发够用）；
> ③ 三键 T9 九宫格（体验会很差，优先级最低）。

### 3.1 语音条大小与内存

- 3 秒 × 8kHz × 1B（μ-law）= **24000 字节**，加 4 字节 codec 头 = 24004
- 分片：24004 / 200 = **121 片**，位图上限 256 片，够
- 所以 `cfg::RX_CAP` **必须 ≥ 24004**。早先写 6144，等于每一条语音都会被
  分片层当「超容量」丢掉，而界面上一切正常——这种 bug 在真机上极难看出来。

---

## 4. 代码结构

```
firmware5/
  src/
    bsp.h         硬件事实（抄官方）
    cfg.h         布局/配色/容量上限
    lcd.{h,cpp}   ST7789P3 + 自建 bus/panel/light（LovyanGFX）
    btn.{h,cpp}   ADC 三键 → 按下/长按/连发/抬起
    ui.{h,cpp}    文字/折行/状态条/toast/电量（**直写屏，无 canvas**）
    audio.{h,cpp} ES8311 + I2S + μ-law
    codec.{h,cpp} μ-law 编解码（复用 firmware4）
    proto.{h,cpp} 帧编解码（复用 firmware4，**一个字没改**）
    link/frag.*   分片/位图ACK/重传（复用 firmware4）
    link/espnow_tp.*  ESP-NOW 传输（复用，只改注释）
    main.cpp      页面/消息/发件箱/串口
  test/           主机自检（不需要板子）
  partitions.csv  app0 @0x20000，3MB
```

### 4.1 为什么没有离屏 canvas

`firmware4` 用 `M5Canvas(240×135)` 离屏渲染再一次推屏，那是 S3 + PSRAM 的做法。
这里 240×320×16bpp = **150KB**，拿得出来也会把 WiFi 栈挤死。所以：

- 所有绘制**直接落屏**
- 整帧用 `startWrite()/endWrite()` 包住，减少 CS 翻转
- 重绘靠脏标记 + 250ms 兜底，不是每轮 loop 全刷
- 行数（折行结果）缓存在 `Msg::rows` 里——每帧把 30 条消息重新折一次，
  在 160MHz 单核上是几百次 `textWidth`，翻历史会明显掉帧

代价：快速滚动可能看到撕裂。要消掉得加一条 240×32 的条带 sprite（15KB），
`ui::frameBegin/End` 两个钩子就是留给这个方案的。

---

## 5. 三处必须上机校准

### 5.1 LCD（只能靠眼睛）

| 症状 | 改哪里 |
|---|---|
| 画面是负片（黑底变白底） | `bsp::LCD_INVERT = false` |
| 整体偏移几个像素 / 有一圈噪点 | `lcd.cpp` 里 `offset_x / offset_y` |
| 红蓝互换 | `rgb_order = true` |
| 上下或左右镜像 | `setRotation(2)` 或改 `offset_rotation` |

串口只能确认尺寸和方向：`disp` 应回
`disp w=240 h=320 rot=0 want=240x320 OK`。

### 5.2 按键（`stat` 能直接看）

`stat` 会打 `disp ... mv=<mV>`，那是最新一次 ADC 读数。逐个按住三个键看：

```
上   → 0~150 之间
下   → 150~447
确定 → 447~1900
松开 → ≈3300
```

不在窗口里就改 `bsp::BTN_MV[3][2]`。**取相邻两档的中点当边界**，
不要用「理论值 ±50」——分压电阻本身有 1% 误差，上拉也未必正好 10k。

同时看一眼 `key` 注入是否正常：
```
key ok          → page 打开短句面板（= 短按语义）
key ok:long     → 录音中
key ok:release  → 发送 / 取消
```

### 5.3 ES8311（最没有把握的一处）

寄存器表抄的是 esp-adf `es8311.c` 的 8kHz/16bit 那一行，**没有实机验证过**。
按这个顺序查：

```
ard 00      → 应回 0x80 左右（电源开）。回 -1 说明 I2C 就不通：
              查 SDA10/SCL7、地址 0x18、外部上拉
amic 1000   → 录 1 秒，应打 peak=几百~几千（对着麦克风说话）
               peak=0：麦克风没通 → 逐条查 areg 0d 01 / 0e 02 / 12 00 / 13 10
                       0x14 应为 0x1A（模拟 MIC + 最大 PGA；数字 MIC 才是 0x5A）
vfake       → 应听到 1 秒 440Hz
               没声音：0x32（DAC 音量）先设 200 试试：areg 32 c8
```

MCLK 必须是系数表里的频率。这里用 **2.048MHz = 256 × 8000**，
对应 `0x02 = 0x00`（pre_div=1, pre_multi=1x）。换别的频率要整行改寄存器。

---

## 6. 刷机

### 6.1 出包

```
cd firmware5 && python -m platformio run
python tools/captalk_passport_release.py 0.1.0
```

产物在 `release/captalk-passport-0.1.0/`：

| 文件 | 大小 | 写哪里 |
|---|---|---|
| `-app.bin` | 1.06 MiB | **0x20000**（沿用现有分区表） |
| `-full.bin` | 1.18 MiB | **0x0** 整片（官方 web-flasher / 别人的 Burner） |

脚本自带 10 项静态自检，其中两条最值钱：

- **镜像头 chip_id 必须是 5**（ESP32-C3）。把 S3 的固件错刷到 C3 上，
  esptool 报的是 image header 错，web-flasher 只报「失败」，用户根本不知道原因。
- **NVS 必须全 0xFF**。否则会把自己的组号、昵称、短句一起发给别人。

### 6.2 写进去

```
esptool.py --chip esp32c3 -b 460800 write_flash 0x0 CapTalk-Passport-0.1.0-full.bin
```

或者官方 `web-flasher`（浏览器 WebSerial，不用装驱动）选 `-full.bin`。

⚠ 整片写会覆盖出厂身份卡固件。要留着，先把原固件备份出来
（`read_flash 0x0 0x800000`），官方扫码也能重新刷回。

---

## 7. 验收

### 7.1 不需要硬件（已经跑过）

```
cd firmware5
g++ -std=gnu++17 -O1 -I src test/test_proto_host.cpp src/proto.cpp src/link/frag.cpp -o t1.exe && ./t1.exe
g++ -std=gnu++17 -O1 -I src test/test_passport_host.cpp src/proto.cpp src/link/frag.cpp -o t2.exe && ./t2.exe
```

- `test_proto_host`：**92 项**——协议测试向量、位图 ACK、重传、中继、组号过滤
- `test_passport_host`：**19 项**——语音条容量（24004B / 121 片）、无丢包往返、
  15% 丢包往返（内容逐字节一致）、文本短句、别组丢弃

### 7.2 上机 checklist（按顺序做，每步都有确定的判据）

| # | 做什么 | 判据 |
|---|---|---|
| 1 | 上电 | 串口有 `CapTalk Passport 0.1.0 (AI Passport / ESP32-C3)` + `ready` |
| 2 | `ver` | 回 `ver=0.1.0`（和源码一致，防「烧的是上一版」） |
| 3 | `disp` | `w=240 h=320 rot=0 … OK` |
| 4 | 看屏幕 | 开机画面正常、颜色不是负片 |
| 5 | `stat` 的 `mv=` | 三个键分别落在各自的窗口 |
| 6 | `ard 00` | 不是 -1 |
| 7 | `amic 1000` | `peak` 大于 0 |
| 8 | `vfake` | 听到 440Hz |
| 9 | `stat` 的 `batt` | 百分数与电压对得上（3.7~4.2V） |
| 10 | 按住确定说 2 秒再松 | `mbox` 里多一条 `me voice 2xxxms`，`stat` 的 `pend` 回 0 |
| 11 | 两台对讲 | 各自 `group 427` / `chan 1`，8 秒内 `stat` 出现 `peer <对方id>` |

第 10 步是最关键的一条：它同时验证了「录音 → μ-law → 分片 → ACK → 发件箱回收」
整条链。**单条收发测不出槽位和队列回收的 bug**，连发十几条再看 `pend` 是不是回 0。

---

## 8. 内存预算

| 项 | 大小 |
|---|---|
| 静态（编译报告） | 120,708 B / 327,680（36.8%） |
| 其中：语音三块（录音 / 待发 / 头） | 24000 + 24004 = 48KB |
| 其中：历史 32 条 + 重排缓冲 + 发件箱 | ~14KB |
| 运行时：分片重组缓冲 `RX_CAP` | 25KB（malloc） |
| 运行时：ESP-NOW 接收队列 64×250 | 16KB |
| 剩给 WiFi 栈 + 堆 | ~200KB |

C3 只有 400KB 且 **无 PSRAM**，WiFi 起来之后堆大概剩几十 KB。所以：

- 语音缓冲必须静态（运行时 malloc 24KB 会失败）
- 历史条数上限 32（不是 CapTalk 的 32 也一样，因为屏幕窄、文本更长）
- 抓图功能没做（CapTalk 那份 `s_rle[24576]` 在这里是奢侈）

---

## 9. 已知限制（0.1.0）

1. **只能发 12 条短句 + 语音**，没有自由文本输入（见 §3）。
2. **语音草稿不落 NVS**：文本草稿会存（重启后接着发），语音失败就丢，
   界面上是一个 `!`。24KB 的 μ-law 进 NVS 太重，而且隔天补发昨天的语音没意义。
3. **`audio::play()` 是阻塞的**（3 秒语音占主循环 3 秒）。播放期间按键不响应、
   BEACON 会停一拍。可穿戴设备上可以接受，要做成非阻塞得改成状态机分块喂 I2S。
4. **没有截图**：C3 内存不够，且 ST7789 配的是 `readable=false` 读不回。
   验收只能靠 `stat` 字段 + 眼睛。
5. **NFC 没用**：Passport 的 NTAG213 是被动标签（只能被手机读），
   做「碰一碰触发」要另写，不在这一版。
