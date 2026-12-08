# CapTalk Passport 0.3.80（AI Passport / ESP32-C3 / 8MB）

> 本版：**修掉播放炸麦**、**录音优先（发不出去的语音不再挡住下一句）**、保留加密配对。

## 两个文件怎么选

| 文件 | 写到 | 什么时候用 |
|---|---|---|
| `CapTalk-Passport-0.3.80-full.bin` | **0x0 整片** | 别人第一次刷、或者用官方 web-flasher 类工具。含 bootloader + 分区表 + otadata + app。 |
| `CapTalk-Passport-0.3.80-app.bin`  | **0x20000** | 已经刷过本固件，只升级时用。沿用设备现有分区表，**不动 NVS**（组号/记录/配对码都还在）。 |

整片镜像里的 **NVS 是空的（全 0xFF）**：不会把你本机的组号、昵称、聊天记录、配对码带出去。
刷完全片是出厂状态：组号 427 / 信道 1 / 音量 100 / 30 秒自动息屏 / **配对码 off（明文直通）**。

## 烧录命令

```bash
# 整片（推荐）
python "C:/Users/XLZ/.platformio/packages/tool-esptoolpy/esptool.py" \
  --chip esp32c3 -p COM6 -b 460800 --before usb_reset --after hard_reset \
  write_flash 0x0 CapTalk-Passport-0.3.80-full.bin

# 只升 app
python .../esptool.py --chip esp32c3 -p COM6 -b 460800 --before usb_reset \
  write_flash 0x20000 CapTalk-Passport-0.3.80-app.bin

# 本项目自己的烧录脚本（会先读分区表核对 chip_id 和 app0 偏移）
python tools/flash_passport.py --port COM6 --no-backup
```

> 若报 `Failed to write compressed data ... Inflate error` 或
> `Failed to connect`：改走 ROM 模式 —— `--no-stub --no-compress`
> （ROM 不支持压缩写入，`--no-compress` 必须放在 `write_flash` 后面）。
> Windows 上 C3 重枚举后端口卡死时，先
> `pnputil /restart-device "USB\VID_303A&PID_1001&MI_00\<实例>"` 再立刻执行。

## 本版改了什么

### 1. 播放炸麦（0.3.78）

现象：放对方发来的**环境音**时会「很响地炸一下」，而且听起来全是背景噪声。

原因不是削波，是**把噪声当信号放大了**：`stat` 里 `pgain=1380% ppeak=1884`，
一条峰值 1884（约 −25dBFS）的环境音被乘 13.8 倍顶到满刻度，底噪一起抬高 23dB。

| 项 | 原来 | 现在 |
|---|---|---|
| 目标峰值 | 26000（−2dBFS） | **20000（−4dBFS）**，给软膝留 6dB |
| 增益上限 | 16× 一刀切 | **按原始电平分档**：`<1200`→1×、`<3000`→2×、否则 4× |

> **别再用「抬播放上限」治「声音小」**。`pgain` 撞上限而 `ppeak` 很低，
> 说明是**录得小**，该去调录音侧（ES8311 PGA），在播放端加增益只会连底噪一起放大。

### 2. 录音优先（0.3.80）

链路不回 ACK 时，上一条语音要在分片层把 5 轮重试耗完（十几秒）才判定失败，
期间**每一句新录的话都被"上一条语音还在发"顶回来** —— 用户按住说了话，最后什么都没发出去。

现在改成**录音优先**：新录的这一句必须进得去，前面发不出去的直接作废（不重试、不留存）。
代价是那条语音就此消失（气泡留着，不带送达标记），这是明确取舍：**发不出去就发不出去**。

> 实现上必须连分片层一起掐（`abortTx()`）：`g_link` 不拷贝载荷、直接引用录音缓冲，
> 只改状态的话它还会从已经被覆盖的缓冲里取数据发出去。

### 3. 配对码（加密，0.3.77 起）

默认**明文直通**，插上就能通；两端设同一个 6 位码才加密。

| 操作（设置页「配对码」行） | 效果 |
|---|---|
| 短按「确定」 | 现在 `off` → 生成 6 位码并立即生效；现在有码 → 关闭加密 |
| 长按「确定」 | 换一个新码 |

生成后在 **Cardputer 设置页第 6 项**输入同一个码（分工：Passport 只显示，Cardputer 负责输入）。
两端一致后每片语音都被 AES-128-CCM\* 加密，代价是 3 秒语音 121 → 126 片（+4.1% 空口）。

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

## 已知问题（本机这台测试单元）

**这块 Passport 的射频发射通路故障**：接收完全正常（灵敏度 −36dBm，比 Cardputer 还好），
但几乎发不出任何东西 —— `enow txok=2 / txfail=161`，Cardputer 侧 `rx=0`（P→C 收不到）。

已排除软件：回刷旧版同样失败；信道 1/5/11、功率 2→20dBm、11b-only、关省电、
擦 PHY 校准、整片 NVS 抹除、`deep` 真断电、单播，全部无效。
Cardputer 混杂模式抓空口 15 秒看到 573 帧 / 437 个 AP beacon，**来自 Passport MAC 的帧 = 0**；
让 Passport 起 SoftAP，Cardputer 连 SSID 都扫不到。

即 PHY 发射面（PA/FEM 或其供电）有问题，不是 ESP-NOW 这一层。**建议换一块板再验双向语音。**
Cardputer 侧（0.1.28）收发都正常，87 项回归全绿。

诊断命令：两端 `wifiscan`；Cardputer `sniff <秒> <MAC>`（唯一硬判据）；
Passport `chk` / `txp <n>` / `phyreset` / `deep <秒>`。细节见
[docs/对讲验收报告-0.3.73.md](../../docs/对讲验收报告-0.3.73.md) 第十节。
