# CapTalk Passport 0.3.77（AI Passport / ESP32-C3 / 8MB）

## 两个文件怎么选

| 文件 | 写到 | 什么时候用 |
|---|---|---|
| `CapTalk-Passport-0.3.77-full.bin` | **0x0 整片** | 别人第一次刷、或者用官方 web-flasher 类工具。含 bootloader + 分区表 + otadata + app。 |
| `CapTalk-Passport-0.3.77-app.bin`  | **0x20000** | 已经刷过本固件，只升级时用。沿用设备现有分区表，**不动 NVS**（组号/记录/配对码都还在）。 |

整片镜像里的 **NVS 是空的（全 0xFF）**：不会把你本机的组号、昵称、聊天记录、配对码带出去。
刷完全片是出厂状态：组号 427 / 信道 1 / 音量 100 / 30 秒自动息屏 / **配对码 off（明文直通）**。

## 烧录命令

```bash
# 整片（推荐）
python "C:/Users/XLZ/.platformio/packages/tool-esptoolpy/esptool.py" \
  --chip esp32c3 -p COM6 -b 460800 --before usb_reset --after hard_reset \
  write_flash 0x0 CapTalk-Passport-0.3.77-full.bin

# 只升 app
python .../esptool.py --chip esp32c3 -p COM6 -b 460800 --before usb_reset \
  write_flash 0x20000 CapTalk-Passport-0.3.77-app.bin

# 本项目自己的烧录脚本（会先读分区表核对 chip_id 和 app0 偏移）
python tools/flash_passport.py --port COM6 --no-backup
```

> 若报 `Failed to write compressed data ... Inflate error` 或
> `Failed to connect`：改走 ROM 模式 —— `--no-stub --no-compress`
> （ROM 不支持压缩写入，`--no-compress` 必须放在 `write_flash` 后面）。
> Windows 上 C3 重枚举后端口卡死时，先
> `pnputil /restart-device "USB\VID_303A&PID_1001&MI_00\<实例>"` 再立刻执行。

## 用法（三颗键）

| 操作 | 作用 |
|---|---|
| 按住「确定」 | 说话（松开就发；黑屏时按住也直接开始说） |
| 短按「确定」 | 快捷短句面板 |
| 长按「上」 | 设置页（组号/信道/音量/息屏/**配对码**/清空/版本） |
| 长按「下」 | 上线 / 下线 |
| 「上」「下」 | 翻历史、设置页上下选 |

两台机器**组号与信道相同**才能互通。设置页里长按「确定」改数字，短按保存。

## 本版新增：配对码（加密）

默认**明文直通**，插上就能通。想私密就在设置页「配对码」这一行：

| 操作 | 效果 |
|---|---|
| 短按「确定」 | 现在 `off` → 生成 6 位码并立即生效；现在有码 → 关闭加密 |
| 长按「确定」 | 换一个新码 |

生成后屏幕显示 6 位数字，在 **Cardputer 的设置页第 6 项**输入同一个码（这是分工：
Passport 只显示，Cardputer 负责输入）。两端一致后每片语音都被 AES-128-CCM\* 加密，
代价是 3 秒语音从 121 片变 126 片（+4.1% 空口）。

**两端模式不一致时**（最容易被当成"固件坏了"）：屏幕都显示在线、却一条都收不到，
而且会自动弹「配对码与对端不一致」。`stat` 里 `rxmismatch` 涨就是它（码打错是 `rxbad` 涨）。

详见 [docs/CapTalk-加密配对.md](../../docs/CapTalk-加密配对.md)。

## 关键行为

* 语音上限 **3 秒**（录满自动收工并发出去）。
* 对方语音到达会**自动播放**；播放期间再按「确定」会掐掉播放直接开录。
* 离线也能写文字（存草稿，一见到对端自动补发）；语音不存草稿。
* 30 秒无操作自动息屏；任意键点亮，**点亮的那一下被吞掉**（不会误发）。
* 聊天记录、草稿、配对码跨重启保留。
* 播放端有峰值归一化 + 软限幅 —— 0.3.74 起默认音量满档且不削波（比旧版响约 8dB）。

## 自检

一条命令跑完所有阶段（自己认口、失败即停、落 `docs/验收总表.md`）：

```
python tools/passport_accept_all.py --a COM6 --b COM7 \
       --only H1,H2,H3,P1,A0,A1,I1,V1,L1,L2,C1,R1
python tools/passport_accept_all.py --only H3,C1 --a COM6 --b COM7   # 只验加密，约 45 秒
python tools/passport_accept_all.py --host-only                      # 不插板子
python tools/passport_verify_image.py                                # 读回 flash 比 sha256
```

单段：

```
python tools/passport_ptt_test.py --port COM6 --fill 6 --rounds 3 --full
python tools/passport_link2_test.py --hold 3.0 --hold-b 3      # 需要第二台
python tools/passport_soak.py --a COM6 --b COM7 --minutes 20   # 长时挂机
```
