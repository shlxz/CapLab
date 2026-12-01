# CapLab 2.0.1 安装包

Cardputer ADV 的 Unit 工具箱固件。九格桌面，一屏一件事，全离线、全键盘操作。

- **射频**：315 / 433 / 868 / 915 MHz 32 通道 RSSI 频谱 + 峰值保持；sub-GHz 采集、PWM 解码、RMT 精确重放（需 Cap CC1101，U219）
- **NFC**：读 NFC-A，8 槽卡库存 flash，用真实 UID 模拟 Type 2 Tag（NTAG21x / Ultralight）（需 Cap NFC）
- **环境**：ENV III（SHT30 + QMP6988）温湿度、气压、海拔，每秒刷新
- **红外**：IR Unit 学遥控器，解 NEC 地址/命令，软件 38 kHz 载波回发
- **测距**：Laser ToF（VL53L1X）大字读数 + 0–4 m 刻度
- **仪表盘**：环境 + 测距同屏，带在线指示
- **设置**：亮度 / 音量 / 中英切换 / 发射许可 / 自动息屏 / 恢复出厂
- **诊断**：Grove 总线扫描与器件识别、射频与 NFC 芯片状态、heap、运行时长

按键：`H` 帮助、`G` 切中英、`ENTER` 主操作、`DEL` 返回、`;` `,` `.` `/` 移动、`1`–`9` 直选格子（射频页 `1`–`4` 切频段）。

## 下载哪个

| 文件 | 用途 | 烧录地址 |
|---|---|---|
| `CapLab-2.0.1-full.bin` | **M5Burner / esptool / WebBurner** —— 整片镜像，含 bootloader + 分区表 + otadata + app | `0x0` |
| `CapLab-2.0.1-app.bin` | **M5Launcher**（SD 卡安装）—— 只有 app 段，沿用 Launcher 的分区表 | `0x10000` |
| `CapLab-2.0.1-m5burner.zip` | M5Burner 桌面客户端「添加自定义固件」（json + 四段分文件 + 封面） | 客户端自动 |
| `CapLab-2.0.1-cover.png` | 上架封面 1600×900 | — |

两个 bin 出自同一份源码，功能完全一致。**不要用 app.bin 走 M5Burner**，从 `0x0` 写只有 app 段的镜像会报 `Invalid image block, can't boot`。

## 烧录

M5Launcher：把 `CapLab-2.0.1-app.bin` 拷到 SD 卡 `apps/` 目录 → 进 Launcher → SD Card → 选中安装。

esptool：

```
esptool.py --chip esp32s3 -p COMx -b 115200 write_flash \
  --flash_mode dio --flash_freq 80m --flash_size 8MB \
  0x0 CapLab-2.0.1-full.bin
```

不需要按 G0，命令会自动复位。设置、最后一段采集波形、卡库存 NVS，刷写不丢，且与 CapLab 1.5.x 共用。

## 校验

```
f579eb14ef33834f9ab7b6be919ba920a2752d2b3a59e69952a61dcd8123d352  CapLab-2.0.1-app.bin
d25eb430b2f68ebf6457386b22cdc487350d5295207111eb49c87a2587b4450d  CapLab-2.0.1-full.bin
6d961c76141c6a2f7f87989f7b2758d59ea47c5af5ace2c87290305632087ea5  CapLab-2.0.1-m5burner.zip
```

## 2.0.1 变更

Fixed
- 恢复出厂的确认态现在 3 秒内有效。之前一次误按 ENTER 会让确认态一直挂着，几分钟后再随手按一下就把亮度、音量、语言全抹掉。
- NFC 页终于会报告结果了。空卡库、没读到卡、存卡失败、删卡原先都写进一个从不绘制的缓冲，按键看起来是坏的。现在统一走底部 toast。
- toast 不再压住正在操作的那一行。「恢复出厂」的确认框原先正好盖住设置第 6 行，现在改成底部通栏。
- 射频守候态不再把同一个计数印两遍，下面一行改成缓冲占用（段 n / 1400）。
- NFC 等待态不再把「贴卡」说两遍，副行改成指向背面天线并说明自动收录。

## 2.0.0 变更

New
- 九格桌面取代旧的六项菜单，每个 Unit 一屏、一套按键。
- 射频页把频谱扫描与采集/重放合成一页，方向键切换，`1`–`4` 切频段。
- 红外页：学遥控器、解 NEC 地址/命令、38 kHz 回发，学习时有实时边沿计数和 8 格进度条。
- NFC 页：轮询 → 预览 → ENTER 存卡（不再首次读到就自动存），8 槽卡库可选中、删除。
- 仪表盘同屏显示 ENV III 与 ToF，带在线指示。
- 设置新增自动息屏（15/30/60/120 秒），任意键唤醒且这次按键被吞掉，不会误触下层界面。
- 亮度与音量改为最多每 1.5 秒写一次 NVS（原先是每次按键都写），减少 flash 磨损。

Fixed
- 诊断页英文版「Firmware」与版本号重叠。
- 设置行不再顶到下方提示条。
- 串口 `stat` 不再在红外页持有 Grove 总线为 GPIO 时抢占总线（原先会静默杀掉红外监听）。

## 硬件

Cardputer ADV（ESP32-S3，8 MB flash，无 PSRAM）。可选：Cap CC1101 & NFC（U219）、ENV III、Laser ToF、IR Unit、Unit Hub。

## 注意

- 不支持 MIFARE Classic 克隆（无 Crypto1），界面上会直说而不是静默失败。
- sub-GHz 重放在部分地区受管制。只在你被允许的频率上发射，且仅限自有设备或已获授权。

## 声明

本项目是个人作品，与 M5Stack 官方无关。Unit 产品的兼容性基于实机测试：Cap CC1101 报 version `0x14`，ST25R3916 报 type 5 / rev 2，ENV III 读 23.8 ℃ / 52.9 %RH / 1022.6 hPa，ToF 读 1910 mm，ENV III 与 ToF 经 Unit Hub 可同时在线。
