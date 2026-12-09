# AP-Flasher 1.0.0

Cardputer ADV 上的“无线刷机器”：把 SD 卡里的 Passport app 镜像
经 ESP-NOW 发给 AI Passport，由它写到 A/B 槽的另一半并校验。

## 安装

1. SD 卡格式：**FAT32 / MBR / ≤32GB**（SDHC）。
2. 把 `apflash-1.0.0-app.bin` 复制到 SD 卡 **`/apfw/`** 目录（没有就新建）。
3. 插卡开机 → Launcher 菜单 → `SD` → 选中这个 bin → 安装。
4. 之后从 Launcher 卡片列表里选 AP-Flasher 启动。

## 用法

1. **先在 Passport 上进接收态**：设置页（长按上键）→ 第 7 项“固件接收” → 确定。
   聊天页状态栏会出现 `刷机就绪 120s` 倒计时。
2. Cardputer 进 AP-Flasher → 选 `/apfw/` 里的目标 bin → 确定。
3. 约 30~60 秒（1.15MB）。结束后 Passport 自己重启进新固件。
4. Cardputer 按 `R` 重启回 Launcher。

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

sha256: `ba23d55423cb890498f38cbd347fda73d424fc27c358c38be72b06232ab7deff`
