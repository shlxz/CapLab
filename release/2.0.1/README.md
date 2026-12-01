# CAP LAB v2.0.1 — Unit 工具箱

Cardputer-Adv 上的一台「外设小主机」：把 Grove 口和背面 Cap 上挂的 Unit 统一成一个
键盘可操作的九格桌面，每格一个用途，全部离线运行、不联网。

| 文件 | 用途 | 大小 |
|---|---|---|
| `CapLab-2.0.1-app.bin` | **给 M5Launcher 用**，只含应用程序，写 `0x10000` | 1.33 MB |
| `CapLab-2.0.1-full.bin` | 整片镜像（bootloader + 分区表 + otadata + app），写 `0x0`；**也是上架 M5Burner 要传的文件** | 1.39 MB |
| `CapLab-2.0.1-cover.png` | 上架封面，1600×900（16:9），素材是真机截图 | 259 KB |
| `listing.md` | WebBurner 上架表单逐字段内容 + 英文描述 / 更新日志 | — |
| `SHA256SUMS` | 两个 bin 的校验值 | — |
| `m5burner/` | 走 `m5stack/M5Stack-Firmware` 仓库 PR 路线时的分文件 + `m5burner.json` | — |

两个 bin 出自同一份源码 `firmware2/`，功能完全一致，区别只在烧录地址。

## 2.0.1 修了什么

2.0.0 之后按「用户可能做的每一个操作」做了一轮全路径回归（52 项，真机），
抓出 5 个问题，全部已在 2.0.1 修掉：

| 问题 | 表现 | 修法 |
|---|---|---|
| 恢复出厂的确认态不过期 | 误按一次 ENTER 后状态一直挂着，几分钟后再随手按一下就把亮度/音量/语言全抹掉 | 确认态 3 秒内有效，过期要重新确认 |
| NFC 页的操作反馈丢失 | 无卡按 ENTER、空卡库按 E、存卡失败、删卡全都「按了没反应」（消息写进了一个从不绘制的缓冲） | 反馈统一走底部 toast |
| toast 压住正在操作的那一行 | 设置页确认「恢复出厂」时，提示框正好盖住第 6 行；诊断页同样被挡 | toast 改到底部通栏 |
| 射频守候态同一个数说两遍 | 右上「边沿 N」和下面「段 N」是同一个计数，标签还不一样 | 下面改成缓冲占用「段 n/1400」 |
| NFC 等待态标题与副行重复 | 大字「把卡贴在读卡区」配小字「放到背面读卡区」 | 副行改成「背面感应 · 读到自动收录」 |

回归脚本 `tools/uitest.py` 也留在了仓库里：`python tools/uitest.py` 会把十页的
全部按键分支、边界值和 27 次进出压力跑一遍，失败项直接打印期望值与实际 `stat` 现场。

## 九格桌面

| 格 | 界面 | 干什么 |
|---|---|---|
| 1 | 射频 | 32 通道 RSSI 频谱（带峰值保持）+ sub-GHz 采集/解码/重放 |
| 2 | NFC | 读卡、收录到 8 格卡库、Type 2 Tag 克隆与模拟 |
| 3 | 环境 | ENV III：温度 / 湿度 / 气压 / 海拔，1 s 一采 |
| 4 | 红外 | Unit IR 学习遥控器（NEC 解码）+ 38 kHz 载波重发 |
| 5 | 测距 | Laser ToF（VL53L1X，4 m），大字读数 + 0–4 m 量程条 |
| 6 | 仪表盘 | ENV III 与 ToF 同屏双栏，底部两个在线指示灯 |
| 7 | 设置 | 亮度 / 音量 / 语言 / 发射许可 / 自动息屏 / 恢复出厂 |
| 8 | 诊断 | Grove 总线扫描、Unit 识别、射频与 NFC 芯片状态、内存与运行时间 |
| 9 | 关于 | 版本号、已接硬件是否在线、合规提示 |

## 键位

全局（任何界面都生效）：

| 键 | 作用 |
|---|---|
| `H` | 帮助浮层，再按 `H` 或 `DEL` 原路返回那一屏 |
| `G` | 中英切换，写 NVS 跨重启保留 |
| `DEL` | 返回上一层 / 回桌面 |
| `;` `.` `,` `/` | 上 下 左 右 |

各屏专用键写在该屏底部提示条上：`ENTER` 永远是「本屏主操作」，
`R` 重放/重扫、`C` 清空、`E` 开关模拟、`L` 卡库、`S` 发送、`1`-`9` 桌面直选、
`1`-`4` 在射频页切 315 / 433 / 868 / 915 MHz。

## 用 M5Launcher 安装（不动 Launcher 本体）

1. SD 卡格成 **FAT32**（exFAT 不认）
2. 把 `CapLab-2.0.1-app.bin` 拷进 SD 卡任意目录
3. 卡插回 Cardputer，开机进 M5Launcher → **SD** → 选中该文件 → **Install**
4. 装完自动重启进 CAP LAB；在文件菜单里还能 **Bind to key** 绑到字母键

> **为什么给的是 app-only 而不是合并镜像**
> Launcher 装 app 时只往 app 分区（`0x10000`）写，分区表沿用 Launcher 自己的。
> 合并镜像 Launcher 也认（它会自己拆出 app 段），但多绕一层没必要。
> 反过来不成立：M5Burner 从 `0x0` 写整片时**必须**用 `full.bin`。

## 用 esptool 整片烧（会盖掉 M5Launcher）

```bash
esptool.py --chip esp32s3 -p COM7 -b 921600 \
  write_flash --flash_mode dio --flash_freq 80m --flash_size 8MB \
  0x0 CapLab-2.0.1-full.bin
```

只写 app、保留现有引导区：

```bash
esptool.py --chip esp32s3 -p COM7 -b 921600 \
  write_flash --flash_size detect 0x10000 CapLab-2.0.1-app.bin
```

## 上架 WebBurner（公开发布）

上传入口 <https://burner.m5stack.com> → 登录 → **Developer ▸ Upload firmware**，
按 `listing.md` 逐字段填，**Firmware 传 `CapLab-2.0.1-full.bin`**，Cover 传
`CapLab-2.0.1-cover.png`，Device 选 **Cardputer ADV**（不是 `Cardputer`，
两者是不同分类）。审核通过后约一天会同步到 LauncherHub，Launcher 的 `OTA` 菜单才搜得到。

LauncherHub 没有直传入口，`api.launcherhub.net` 是只读目录，上传只能走账号手工操作。

## 从源码构建

```bash
cd firmware2
python -m platformio run                      # 产物在 %TEMP%/caplab2-pio-build/cardputer-adv/
python -m platformio run -t upload --upload-port COM7
```

`platformio.ini` 里 `build_dir` 指向纯 ASCII 临时目录 —— Windows 版 xtensa `ld.exe`
在含中文的路径下创建不了 `firmware.map`，链接会直接失败。

## 与 1.5.1 的关系

`firmware/` 是 1.5.1（只做 sub-GHz + NFC 两件事，已验证稳定），`firmware2/` 是 2.0 主线。
两者共用 NVS 命名空间 `app` 的 `band` / `tx` / `en` 三个键，来回刷不会丢频段、发射许可和语言。

## 分区与 NVS

| 项 | 值 |
|---|---|
| Flash | 8 MB（ESP32-S3**FN8**，无 PSRAM） |
| 本包分区表 | `huge_app.csv`：nvs `0x9000` / app `0x10000` 3 MB / coredump `0x3F0000` |
| Launcher 分区表 | nvs 同样是 `0x9000` |

两边的 nvs 都从 `0x9000` 起，所以设置、上次采集的波形、卡库在两种安装方式之间能互相带过去。

## 已知限制

- **红外发射未在实机示波器上确认。** 学习侧已实测（按遥控器 3 秒记到 350 个边沿，
  RX = GPIO2），发射侧按 38 kHz 软件载波实现，TX = GPIO1 是推测值。
  发不出去先看设置里「发射许可」是否打开。
- **MIFARE Classic 克隆不了**：缺 Crypto1，读不出扇区。界面会明确说「MIFARE Classic 克隆不了」。
- **Unit Hub（U006）是无源直通板**，没有 mux：只能并联地址不冲突的 I2C 器件
  （ENV III + ToF 可以同时在线），接不了红外，同地址两件会冲突。
- **Grove 口同时只能给一类东西用**：I2C 器件和红外共用那两根线，进红外页会临时
  关掉 I2C 总线，退出时自动恢复。
