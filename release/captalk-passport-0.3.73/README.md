# CapTalk Passport 0.3.73（AI Passport / ESP32-C3 / 8MB）

## 两个文件怎么选

| 文件 | 写到 | 什么时候用 |
|---|---|---|
| `CapTalk-Passport-0.3.73-full.bin` | **0x0 整片** | 别人第一次刷、或者用官方 web-flasher 类工具。含 bootloader + 分区表 + otadata + app。 |
| `CapTalk-Passport-0.3.73-app.bin`  | **0x20000** | 已经刷过本固件，只升级时用。沿用设备现有分区表。 |

整片镜像里的 **NVS 是空的（全 0xFF）**：不会把你本机的组号、昵称、聊天记录带出去。
刷完全片是出厂状态：组号 427 / 信道 1 / 音量 70 / 30 秒自动息屏。

## 烧录命令

```bash
# 整片（推荐）
python "C:/Users/XLZ/.platformio/packages/tool-esptoolpy/esptool.py" \
  --chip esp32c3 -p COM6 -b 460800 --before usb_reset --after hard_reset \
  write_flash 0x0 CapTalk-Passport-0.3.73-full.bin

# 只升 app
python .../esptool.py --chip esp32c3 -p COM6 -b 460800 --before usb_reset \
  write_flash 0x20000 CapTalk-Passport-0.3.73-app.bin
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
| 长按「上」 | 设置页（组号/信道/音量/息屏/版本） |
| 长按「下」 | 上线 / 下线 |
| 「上」「下」 | 翻历史、设置页上下选 |

两台机器**组号与信道相同**才能互通。设置页里长按「确定」改数字，短按保存。

## 关键行为

* 语音上限 **3 秒**（录满自动收工并发出去）。
* 对方语音到达会**自动播放**；播放期间再按「确定」会掐掉播放直接开录。
* 离线也能写文字（存草稿，一见到对端自动补发）；语音不存草稿。
* 30 秒无操作自动息屏；任意键点亮，**点亮的那一下被吞掉**（不会误发）。
* 聊天记录与草稿跨重启保留。

## 自检

一条命令跑完 9 个阶段（自己认口、失败即停、落 `docs/验收总表.md`）：

```
python tools/passport_accept_all.py              # 双机全跑（9 阶段，约 10 分钟）
python tools/passport_accept_all.py --host-only  # 只跑不需要板子的 3 段
python tools/passport_verify_image.py            # 读回 flash 比 sha256，证明设备里就是这份 bin
```

单段：

```
python tools/passport_ptt_test.py --port COM6 --fill 6 --rounds 3 --full
python tools/passport_link2_test.py --hold 3.0 --hold-b 3      # 需要第二台
```
