# AP-Flasher 1.1.2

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
esptool.py --chip esp32s3 -p COM7 -b 921600 write_flash 0x170000 apflash-1.1.2-app.bin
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

sha256: `ac73b90d1ff2da7591e63e233ea541328d418c1bb8fa3c1fad74df16c3b4f154`

## 1.1.2：HELLO 从等 6 秒改成等 16 秒

只改了一个常量（`fwb.h::MAX_HELLO_TRY` 30 → 80），但它决定了"多大固件能刷"。

接收端 `esp_ota_begin(part, imgSize)` 会先把整个镜像区擦掉，1.18 MB 约 5~6 秒、
1.31 MB 约 8~10 秒。这期间接收端 cache 停、WiFi 停摆，一个 ACK 都发不出来，
发送端在这段时间里只能盲等。6 秒对 1.18 MB 刚好够（所以以前"能用"），
对 1.31 MB 必然超时：

```
end st=5 done=0 retx=0 final=-1 fail=hello timeout
```

改成 80 次 × 200 ms = 16 秒，覆盖 1.5 MB 槽满（约 11 秒预擦）+ 一轮重传。
代价只有失败时多等 10 秒，成功路径不受影响。

⚠ 配套：接收端（Passport Launcher）要 **2.2.7** 及以上。2.2.6 及以前
HELLO 的 ACK 会被自己的发送窗口撞掉（半双工），1.3 MB 怎么等都没用。

实测（Launcher 2.2.7 + 本包，COM6 / COM7）：

```
CapTalk 0.4.10    1,179,216 B   done=288 retx=18 final=1   34 s
BookReader 0.1.0  1,314,976 B   done=322 retx=21 final=1   37 s
```
