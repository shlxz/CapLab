# AP-Flasher 1.1.0

Cardputer ADV 上的「无线刷机器」：把 SD 卡里的 Passport app 镜像经 ESP-NOW 发给
AI Passport，由它写进 `ota_1`、读回校验 SHA-256、再切槽重启。

## 它和 Passport Launcher 的分工

| 角色 | 在哪台机器上 | 干什么 |
|---|---|---|
| **AP-Flasher**（本包，装在 Cardputer 的 ota 槽 `0x170000`） | Cardputer | 选文件、发帧、显示进度与结果 |
| **Passport Launcher 2.2.0**（占 Passport 的 `app0`） | AI Passport | 武装接收、写 `ota_1`、校验、切槽 |

两者**都要在**：Launcher 让 Passport 不需要进聊天固件就能收；Flasher 让 Cardputer
不需要连电脑就能发。装 Launcher 见 `release/pl-2.2.0/`。

## 安装（Cardputer 侧，USB 一次）

```
esptool.py --chip esp32s3 -p COM7 -b 921600 write_flash \
    0x170000 apflash-1.1.0-app.bin
```

⚠ 这台 Cardputer 的 esptool stub **时好时坏**：`-b 460800` 会报
`Unable to verify flash chip connection`，换 `-b 921600`（或 `57600`）多半立刻成功；
`--no-stub` 只能读不能写。

## 准备固件库

SD 卡（FAT32/≤32GB）上：

```
/apfw/        ← 要发的 *-app.bin 放这里（Flasher 默认扫这个目录）
/apfw-usb/    ← 超 1.5MB 或整包的，只能电脑 USB 刷，放这里免得混进列表
```

怎么把文件写进 SD（Cardputer 没有 USB 大容量存储）：见 `docs/Passport-SD卡.md`
（`tools/sdfw` + `tools/sdnet.py`，WiFi 实测 400 KB/s）。卡上现成有 9 个可无线刷的社区固件。

## 用法

1. **Passport 先武装**：上电 → 启动屏按任意键 → 首页「无线接收」（进去即武装）。
   屏上显示「等待发送端 / 窗口剩余 600 s」。串口等价命令：`arm`。
2. **Cardputer**：进 AP-Flasher → `;` `.` 选文件 → `ENTER` 发送。
   - 选中即体检：`OK: C3 app, <=1.5MB` 或直接标红原因（`full.bin: use *-app.bin` 等）
   - 发送中显示 `done/total` 块与重传数
3. 传完 Passport 自己校验 SHA-256，通过才切槽重启进新固件。
4. Cardputer 结果页按 `R` 重启回原来的固件。

实测：**1.18 MB / 23.4 s ≈ 49 KB/s**（4 KB 块 + 停等 ACK，瓶颈是接收端 flash 写，
不是空口）。端到端全自动验收：`python tools/wireless_e2e.py --name <文件名>`。

## 失败怎么办

| 屏上写的 | 含义 / 动作 |
|---|---|
| `hello timeout` | 接收端没应答。**先看它是不是根本没武装**（`arm` 回 `?` = 已经在新固件里了）。真在接收页时重启 Passport 再 `arm` 一次即可；别反复按发送。 |
| `receiver rejected` | 接收端拒收：chip_id 不对、超大，或它正在收另一包。 |
| `flash write fail` | 接收端写 flash 出错。旧固件仍可用（镜像只写另一个槽）。 |
| `block retry limit` / `block timeout` | 空口太差或对方卡住：靠近些、重启接收端再试。 |

失败时**旧固件一定还在**：切槽发生在整包校验通过之后。

## 如果新固件起不来

- 装的是**我们自己的固件**（CapTalk 0.4.7+）：它启动早期把 otadata 指回 `app0`，
  复位即回 Launcher；`bootguard` 再兜一层（连续 3 次没跑满 10 秒自动回滚）。
- 装的是**别人的 app**：里面没有这段代码，`otadata` 会留在 `ota_1`，之后每次复位都绕过
  Launcher。**不用整片重刷**：

```
esptool.py --chip esp32c3 -p COM6 -b 460800 write_flash \
    0xE000 <8KB 全 0xFF>  0x1A0000 <4KB 全 0xFF>
```
  两页 otadata 无效 + `ota_1` 没有镜像头 → bootloader 回落 `app0` = Launcher。
  Launcher 自己也会数 `bad`（阈值 6，启动屏按任意键或 `menu` 清零）。

⚠ **一次只武装一台 Passport**：帧是广播的，同信道第二台已武装的机器会跟着收一份。

## 只吃什么

- **app-only** 镜像（`*-app.bin`），`*-full.bin` 一律拒（`0x8000` 处是 `AA 50`）
- `chip_id == 5`（ESP32-C3）
- ≤ 1.5 MB（`ota_1` 槽容量）

四条判据在**选中文件时**就判，不合格一帧都不发。其中「S3 的包发给 C3」最危险：
两者体积相近、文件名相近，只有镜像头里的 chip_id 能分辨。

## 按键 / 串口

| 键 | 作用 |
|---|---|
| `;` / `.` | 上下选文件 |
| `ENTER` | 开始发送 |
| `R` | 重扫 SD；结果页里是「重启」 |

串口（115200，排错与无屏验收）：`ver` · `ls` · `sd` · `sel <n>` · `go` · `stat` · `ch <1..13>` · `reboot`

---

sha256: `985077f010ebb7b2da46c3db5c773c9549e5aaebb53929c331d5f96e2b5a4416`
