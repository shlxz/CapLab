# AP-Flasher 1.0.5

Cardputer ADV 上的“无线刷机器”：把 SD 卡里的 Passport app 镜像
经 ESP-NOW 发给 AI Passport，由它写到 A/B 槽的另一半并校验。

## 安装

1. SD 卡格式：**FAT32 / MBR / ≤32GB**（SDHC）。
2. 把 `apflash-1.0.5-app.bin` 复制到 SD 卡 **根目录**（Launcher 的 `SD` 菜单默认
   只显示 .bin，一进去就能看到；放子目录也能装，但要先点进那个目录）。
3. 插卡开机 → Launcher 菜单 → `SD` → 选中这个 bin → 安装。
4. 之后从 Launcher 卡片列表里选 AP-Flasher 启动。

> `/apfw/` 是**目标固件**的存放目录，不需要手动新建：flasher 第一次运行时会
> 自动在卡上创建。把要发的 Passport bin 放进去即可（放根目录也能扫到，
> 只是和其它 bin 混在一起容易选错）。

## 用法

1. **先在 Passport 上进接收态**：设置页（长按上键）→ 第 7 项“固件接收” → 确定。
   聊天页状态栏会出现 `刷机就绪 120s` 倒计时。
2. Cardputer 进 AP-Flasher → 选 `/apfw/` 里的目标 bin → 确定。
3. 约 20 秒（1.15MB，实测 59 KB/s）。结束后 Passport 自己重启进新固件。
4. Cardputer 按 `R` 重启回 Launcher。

## 失败怎么办

| 屏上写的 | 含义 / 动作 |
|---|---|
| `hello timeout` | 接收端没应答。**重启 Passport**（长按确定或断电）再重新进接收态，原样重跑。不要反复按发送 —— 实测这一条重启就好，与镜像/分区无关。 |
| `receiver rejected` | 接收端拒收：多半是镜像 chip_id 不对、超大，或它正在收另一包。 |
| `flash write fail` | 接收端写 flash 出错。旧固件仍可用（A/B 双槽没被擦）。 |
| `block retry limit` / `block timeout` | 空口太差或对方卡住：靠近些、重启接收端再试。 |

失败时**旧固件一定还在**：镜像只写进另一个槽，切槽发生在整包校验通过之后。

## 如果新固件起不来

Passport 0.4.7 起带 `bootguard`：新固件连续 3 次没能稳定跑满 10 秒，
它会**自动把 boot 切回上一个可用版本**并重启（串口能看到 `bootguard 回滚 -> 槽 0`）。
所以传完之后画面不对，先等 30 秒看它会不会自己退回旧版；
它救不了的情况只有一种：刷进来的是**别人的 app**（里面没有这段代码）。

⚠ **一次只武装一台 Passport**：帧是广播的，同一信道里第二台已武装的机器会跟着收一份。

## 只吃什么

- **app-only** 镜像（`*-app.bin`），不能是 `*-full.bin`
- `chip_id == 5`（ESP32-C3，即 Passport 自己）
- ≤ 1.5MB

三条任一不符，界面上直接标红并且**一帧都不发**。
其中“S3 的包发给 C3”是最危险的一种：两者体积相近、文件名相近，
只有镜像头里的 chip_id 能分辨。

## 按键

| 键 | 作用 |
|---|---|
| `;` / `.` | 上下选文件 |
| `ENTER` | 开始发送 |
| `R` | 重扫 SD；结果页里是“重启回 Launcher” |

## 串口（排错用，115200）

`ver` · `ls` · `sd` · `sel <n>` · `go` · `stat` · `ch <1..13>` · `reboot`

---

sha256: `e2b7e56bb34bb4be047cdf9fb00bc7149f7d6d19146a13841e2607a328ca1e50`
