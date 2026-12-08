# CapTalk Passport 0.3.81（AI Passport / ESP32-C3 / 8MB）

> 本版：**只做死代码清理，行为零变化**。版本号递增的唯一目的是让发布包与源码对得上
> —— 0.3.80 的包是在清理前编译的，源码删了 373 行之后若还用同一个版本号，就会出现
> 「同一个 0.3.80 有两种二进制」。

功能面与 0.3.80 完全一致：修好的炸麦、录音优先、配对码都还在，下面保留它们的说明。

## 两个文件怎么选

| 文件 | 写到 | 什么时候用 |
|---|---|---|
| `CapTalk-Passport-0.3.81-full.bin` | **0x0 整片** | 别人第一次刷、或者用官方 web-flasher 类工具。含 bootloader + 分区表 + otadata + app。 |
| `CapTalk-Passport-0.3.81-app.bin`  | **0x20000** | 已经刷过本固件，只升级时用。沿用设备现有分区表，**不动 NVS**（组号/记录/配对码都还在）。 |

整片镜像里的 **NVS 是空的（全 0xFF）**：不会把你本机的组号、昵称、聊天记录、配对码带出去。
刷完全片是出厂状态：组号 427 / 信道 1 / 音量 100 / 30 秒自动息屏 / **配对码 off（明文直通）**。

## 烧录命令

```bash
# 整片（推荐）
python "C:/Users/XLZ/.platformio/packages/tool-esptoolpy/esptool.py" \
  --chip esp32c3 -p COM6 -b 460800 --before usb_reset --after hard_reset \
  write_flash 0x0 CapTalk-Passport-0.3.81-full.bin

# 只升 app
python .../esptool.py --chip esp32c3 -p COM6 -b 460800 --before usb_reset \
  write_flash 0x20000 CapTalk-Passport-0.3.81-app.bin

# 本项目自己的烧录脚本（会先读分区表核对 chip_id 和 app0 偏移）
python tools/flash_passport.py --port COM6 --no-backup
```

> 若报 `Failed to write compressed data ... Inflate error` 或
> `Failed to connect`：改走 ROM 模式 —— `--no-stub --no-compress`
> （ROM 不支持压缩写入，`--no-compress` 必须放在 `write_flash` 后面）。
> Windows 上 C3 重枚举后端口卡死时，先
> `pnputil /restart-device "USB\VID_303A&PID_1001&MI_00\<实例>"` 再立刻执行。

## 本版改了什么（0.3.81）

删掉全项目零调用的死代码，**没有一行运行时行为改变**：Flash −924B，RAM −24B。

| 位置 | 删掉的东西 |
|---|---|
| `ui.cpp` | `cnf` / `fill` / `dot` / `hline` / `toastClear` |
| `main.cpp` | `rmtHz()`（注释自己写着"不要调"）、`pinHz()`（已废弃）、`s_booted`、`s_otherGroup/s_otherAt`（只写不读）、空 `if`、算了就丢的 `cx`、`"%s%u"` 两个分支都是空串的写法 |
| `audio.cpp` | `vol()`、重复的 `<math.h>`、LEDC 造 MCLK 那条整段（`ledcMclk/mclkBegin/mclkStop`，零调用；MCLK 现由 I2S 外设出）、`restorePins()` 与它的引脚副本 |
| `btn.cpp` | `down()` / `downMs()` / `setLongMs()` |
| `voice_store.cpp` | `ready()` / `count()` / `capacity()` |
| `cfg.h` | `INK` |

同时修了两处**注释与实现相反**的地方（`ui.h` 里"一律逐字符绘制"其实实现是整串 `drawString`，
Passport 逐字符一帧要 400~470ms 会拖死音频），以及 `main.cpp` 里 BEACON 宣告
`maxBody=3072`（实际 `MAX_BODY=200`，该字段无人读取）的谎报。

### 历史（0.3.78~0.3.80）

* **炸麦**（0.3.78）：放对方发来的环境音会「很响地炸一下」，因为把噪声当信号放大了
  （`pgain=1380% ppeak=1884`，一条 −25dBFS 的环境音被乘 13.8×）。现在目标峰值 −4dBFS，
  增益上限按原始电平分档：`<1200`→1×、`<3000`→2×、否则 4×。
  **别再用「抬播放上限」治「声音小」** —— `pgain` 撞上限而 `ppeak` 很低说明是录得小。
* **录音优先**（0.3.80）：链路不回 ACK 时，上一条语音要耗完 5 轮重试（十几秒）才判失败，
  期间每句新录的话都被顶回来。现在新录音一定进得去，前面发不出去的直接作废
  （不重试、不留存 —— 明确取舍：发不出去就发不出去）。实现上必须连分片层一起掐
  （`abortTx()`），否则会从已被覆盖的缓冲里取数据发出去。
* **配对码**（0.3.77 起）：默认明文直通；两端设同一个 6 位码才走 AES-128-CCM\*。

## 配对码

| 操作（设置页「配对码」行） | 效果 |
|---|---|
| 短按「确定」 | 现在 `off` → 生成 6 位码并立即生效；现在有码 → 关闭加密 |
| 长按「确定」 | 换一个新码 |

生成后在 **Cardputer 设置页「配对码」项**输入同一个码（分工：Passport 只显示，Cardputer 负责输入）。
两端一致后每片语音都被加密，代价是 3 秒语音 121 → 126 片（+4.1% 空口）。

**两端模式不一致时**（最容易被当成"固件坏了"）：屏幕都显示在线、却一条都收不到，
并自动弹「配对码与对端不一致」。`stat` 里 `rxmismatch` 涨就是它（码打错是 `rxbad` 涨）。

详见 [docs/CapTalk-加密配对.md](../../docs/CapTalk-加密配对.md)。

## 用法（三颗键）

| 操作 | 作用 |
|---|---|
| 按住「确定」 | 说话（松开就发；黑屏时按住也直接开始说） |
| 短按「确定」 | 快捷短句面板 |
| 长按「上」 | 设置页（组号/信道/音量/息屏/配对码/清空/版本） |
| 长按「下」 | 上线 / 下线 |
| 「上」「下」 | 翻历史、设置页上下选 |

两台机器**组号与信道相同**才能互通。设置页里长按「确定」改数字，短按保存。

## 关键行为

* 语音上限 **3 秒**（录满自动收工并发出去）。
* 对方语音到达会**自动播放**；播放期间再按「确定」会掐掉播放直接开录。
* 离线也能写文字（存草稿，一见到对端自动补发）；语音不存草稿。
* 30 秒无操作自动息屏；任意键点亮，**点亮的那一下被吞掉**（不会误发）。
* 聊天记录、草稿、配对码跨重启保留。

## 自检

```
python tools/passport_accept_all.py --a COM6 --b COM7 \
       --only H1,H2,H3,P1,A0,A1,I1,V1,L1,L2,C1,R1
python tools/passport_accept_all.py --only H3,C1 --a COM6 --b COM7   # 只验加密，约 45 秒
python tools/passport_accept_all.py --host-only                      # 不插板子
python tools/passport_verify_image.py                                # 读回 flash 比 sha256
```

## 已知问题：间歇性发射故障（当前正常，未定根因）

这台测试单元的 Passport **曾经**发不出任何帧，持续了几个小时：

* 接收完全正常（−36dBm，比 Cardputer 的 −41dBm 还好）；
* `esp_now_send()` 恒返回 `ESP_OK`，但发送回调报 `ESP_NOW_SEND_FAIL`（`st=1`）；
* Cardputer 混杂模式抓空口 15 秒，573 帧里有 437 个 AP beacon，**来自它的 MAC 的帧 = 0**；
* 让它起 SoftAP，Cardputer 连 SSID 都扫不到 —— 说明问题在 PHY 发射面，不在 ESP-NOW 这一层。

排除过程（全部实跑无效）：回刷 0.3.73 旧固件、信道 1/5/11、发射功率 2→20dBm、
11b-only、`esp_wifi_set_ps(WIFI_PS_NONE)`、擦 PHY 校准、整片 NVS 抹除、
`deep` 深度睡眠（等效断电一次）、单播（带 MAC 层 ACK）连发 20 次。

**它后来自己好了**：0.3.81 重烧之后 `enow txok` 正常增长，L1 双机双向 3 秒语音 16 项全 PASS，
C1 加密互通全流程 PASS。因为根因没找到，所以按**间歇性故障**对待，不当作已修复。

若复现，按这个顺序查（都能在串口里做）：`stat` 的 `enow` 行看 `txok/txfail/st` →
Cardputer 上 `sniff <秒> <MAC>` 抓空口（唯一硬判据，ESP-NOW 的载体是 802.11 **Action 帧
fc=0xD0**，不是数据帧）→ Passport 上 `chk` 看驱动真实状态、`wifiscan` 看接收灵敏度。
细节见 [docs/对讲验收报告-0.3.73.md](../../docs/对讲验收报告-0.3.73.md) 第十节。
