# AP-Flasher 1.1.1

Cardputer ADV 上的“无线刷机器”：把 SD 卡里的 Passport app 镜像
经 ESP-NOW 发给 AI Passport，由它写到 A/B 槽的另一半并校验。

## 它和 Passport Launcher 的分工

| 角色 | 在哪台机器上 | 干什么 |
|---|---|---|
| **AP-Flasher**（本包，装在 Cardputer 的 ota 槽 `0x170000`）| Cardputer | 选文件、发帧、显示进度与结果 |
| **Passport Launcher**（占 Passport 的 `app0`）| AI Passport | 武装接收、写 `ota_1`、读回校验、切槽 |

两者都要在：Launcher 让 Passport 不必进聊天固件就能收，Flasher 让 Cardputer 不必连电脑就能发。

## 安装（Cardputer 侧，USB 一次）

```
esptool.py --chip esp32s3 -p COM7 -b 921600 write_flash 0x170000 apflash-1.1.1-app.bin
```

这道 stub 时好时坏：`-b 460800` 报 `Unable to verify flash chip connection` 时，
换 `-b 921600`（或 `57600`）多半立刻成功；`--no-stub` 只能读不能写。

## 固件放哪

```
/apfw/       ← 要发的 *-app.bin（Flasher 默认扫这个目录）
/apfw-usb/   ← 超 1.5MB 或整包，只能电脑 USB 刷，放这里免得混进列表
```

怎么把文件写进 SD（Cardputer 没有 USB 大容量存储）：见 `docs/Passport-SD卡.md`
（`tools/sdfw` + `tools/sdnet.py`，WiFi 实测 400 KB/s）。

## 用法

1. **Passport 先武装**：上电 → 启动屏按任意键 → 首页「无线接收」（进去即武装），
   屏上显示「等待发送端 / 窗口剩余 600 s」。串口等价命令：`arm`。
2. **Cardputer**：进 AP-Flasher → `;` `.` 选文件 → `ENTER`。
   选中即体检：`OK: C3 app, <=1.5MB` 或直接标红原因（`full.bin: use *-app.bin` 等）。
3. 传完 Passport 自己校验 SHA-256，通过才切槽重启进新固件。
4. 结果页按 `R` 重启回 Cardputer 原来的固件。

实测：**1.15 MB / 23.7 s ≈ 49 KB/s**（4 KB 块 + 停等 ACK，瓶颈是接收端 flash 写）。
全自动端到端验收：`python tools/wireless_e2e.py --name <文件名>`。

## 结果页怎么读（1.1.1 起只看设备回执）

| 屏上写的 | 判据 | 含义 |
|---|---|---|
| `INSTALLED` | 设备回了 `BYE` 且 `ok=1` | 它读回算过 SHA-256、切了槽、2 秒后重启 |
| `CHECK FAILED` | 设备回 `ok=0` | 写进去的内容对不上，**没切槽**，旧固件还在 |
| `SENT (unconfirmed)` | 字节发齐但没等到回执 | 可能已装好（屏上看一眼再决定）|
| `FAILED` | 没发完 | `hello timeout` = 接收端没武装；`receiver rejected` = 判据不过 |

失败时**旧固件一定还在**：切槽只发生在整包校验通过之后。

## 如果新固件起不来

- 我们自己的固件（CapTalk 0.4.7+）：启动早期把 otadata 指回 `app0`，复位即回 Launcher；
  `bootguard` 再兜一层（连续 3 次没跑满 10 秒自动回滚）。
- 别人的 app：里面没有这段代码，`otadata` 留在 `ota_1`，之后复位都绕过 Launcher。
  **不用整片重刷**：把 `0xE000`（8 KB）与 `0x1A0000` 头 4 KB 都写成 `0xFF` 即可回落 `app0`。

⚠ **一次只武装一台 Passport**：帧是广播的，同信道第二台已武装的机器会跟着收一份。

## 只吃什么

- **app-only** 镜像（`*-app.bin`），`*-full.bin` 一律拒（`0x8000` 处是 `AA 50`）
- `chip_id == 5`（ESP32-C3）
- ≤ 1.5 MB（`ota_1` 槽容量）

四条在**选中文件时**就判，不合格一帧都不发。其中「S3 的包发给 C3」最危险：
两者体积相近、文件名相近，只有镜像头里的 chip_id 能分辨。

## 按键 / 串口

| 键 | 作用 |
|---|---|
| `;` / `.` | 上下选文件 |
| `ENTER` | 开始发送 |
| `R` | 重扫 SD；结果页里是“重启回 Launcher” |

## 串口（排错用，115200）

`ver` · `ls` · `sd` · `sel <n>` · `go` · `stat` · `ch <1..13>` · `reboot`

---

sha256: `3fc735736f020bfc94885048a9413294491213b761a2ee4923cf73fbea07da1a`
