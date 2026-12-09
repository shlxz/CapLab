# AP-Flasher · M0 预研实测

实测时间：2026-12-09 22:15~22:20
环境：COM7 = Cardputer ADV（VID 303A:1001，USB CDC），**COM6（AI Passport）当前不在线**

---

## A0-a Cardputer flash 布局 —— 实测（已确认）

读取方式：`esptool read_flash 0x8000 0x1000` + 解析 32 字节分区项。

| label | type | subtype | offset | size | 备注 |
|---|---|---|---|---|---|
| nvs | data | nvs | 0x9000 | 0x5000 | |
| otadata | data | ota | 0xE000 | 0x2000 | |
| app0 | app | ota_0 | 0x10000 | 0x300000 | 3MB |
| spiffs | data | spiffs | 0x310000 | 0xE0000 | 896KB |
| coredump | data | coredump | 0x3F0000 | 0x10000 | 表到此结束于 **0x400000** |

其他实测：
- `0x10000` 镜像 magic = `0xE9`，`chip_id@12 = 9`（ESP32-S3），`idf_ver = v4.4.7`（Arduino 2.0.17）。
- `0x7FF000` 起 4KB **全 0xFF** → flash 物理可用 8MB，但**分区表只用了前 4MB**。
- 该表与 PlatformIO 内置 `huge_app.csv` 完全一致 → captalk 是用 `board_build.partitions = huge_app.csv` 出的 4MB 表。

## ⚠ 与计划书假设的重大偏差：Launcher 不在设备上

计划书假设"Launcher 已装、8MB 分区表、PMan 动态区"。实测不符：

| 项 | 计划书假设 | 实测 |
|---|---|---|
| 分区表 | Launcher `custom_8Mb.csv`（app0 `app,test` 0x10000/0x150000 + coredump） | **4MB `huge_app.csv`** |
| app0 槽 | 1.3125MB（Launcher 自身） | 3MB（captalk 直接占用） |
| 0x170000~0x800000 | PMan 自由区 | **未分配**（全 0xFF） |
| Launcher | 存在 | **不存在**（已被 `write_flash 0x10000` 覆盖） |

根因：captalk 出包用的是 4MB 分区表，且按 `0x10000` 直烧 app，覆盖了 Launcher 的代码；分区表也随之变成 4MB 表。这解释了"8MB flash 只能用 4MB"的既有现象。

### 影响与修正

1. **M3 之前必须先重刷 M5Launcher（一次 USB）**，它会写入 bootloader + 8MB 分区表（`custom_8Mb.csv`：`app0, app, test, 0x10000, 0x150000` + coredump @0x160000）。
2. 重刷后 Cardputer 会暂时**没有 captalk**（它在 0x10000 被覆盖），必须从 SD 卡由 Launcher 重新安装。
3. 4MB 表下 `spiffs@0x310000 (896KB)` 用来放 IME 拼音字典（`tools/flash_pydict.py` 往这里灌）。**重分区后该区位置变化 → 字典需重灌一次**（`python tools/flash_pydict.py`）。
4. 好消息：Launcher 装 app 后给 6.5MB 动态区，两个 app（captalk 1.217MB + apflash ≈1.3MB）可以共存，且能再给一个 FAT 分区放 bin 文件。
5. **M0 的其余实测不需要动分区表**：测试固件可以沿用现有 4MB 表烧到 0x10000（NVS 与 spiffs 不受影响），测完随时用 `captalk-0.1.29-app.bin` 刷回。

## A0-a 后续：Launcher 3.1.0 已刷入（22:47）

| 步骤 | 结果 |
|---|---|
| 下载 `Launcher-m5stack-cardputer.bin`（3.1.0，1,386,928 B，sha256 5f3f74c8db15e83a…） | OK |
| 结构校验：0x0 为 bootloader（0xE9）、0x8000 为分区表（0xAA50）→ **merged 包** | OK |
| `write_flash 0x0` | `Hash of data verified`，9.5 秒 |
| 刷后分区表实测 | `nvs 0x9000/20K`、`otadata 0xE000/8K`、`app0 0x10000/0x150000 (1344KB, subtype 0x20 test)`、`coredump 0x160000/64K`，其余 0x170000~0x800000 空闲 → **Launcher 8MB 布局 ✓** |
| `0x10000` 镜像头 | magic 0xE9、chip_id 9（S3）、idf `idf-release_v6.2` → Launcher 3.x 用 IDF 6.x |

槽容量确认：Launcher 的 app0 槽 **1344KB**，captalk 1,276,816 B = 1247KB → 能装（余量 97KB，偏紧但不影响）。

### 两个操作坑（已定案）

1. **刷完 Launcher 后 esptool 的 stub 必死**：`--before usb_reset` 与 `default_reset` 都在 "Changing baud rate" 处报 `No serial data received`。
   → 读 flash 必须 `--no-stub`（ROM 模式，115200）。写 flash 用 `--before usb_reset` 仍正常。
2. **Launcher 运行时串口静默**：COM7 可打开但 2 秒内零字节输出，发回车也无回应。所以"确认 Launcher 是否起来"只能**看屏幕**，不能靠串口。

### 不受影响的既有资产

- **IME 词库不在这块 flash 的分区里**：`tools/flash_pydict.py` 明确烧到 `0x500000`，注释写着"Launcher 的 1344KB 布局与 huge_app 布局下都空着的唯一大块地址"。刷 Launcher 不会碰它，**不需要重灌词库**。
- `spiffs@0x310000` 头部 32KB **全 0xFF** → captalk 根本不使用 spiffs 分区，无需备份/迁移。
- NVS 已备份：`backup/cardputer-nvs-20261209.bin`（0x9000，32KB）。
- captalk 固件本体：`release/captalk-0.1.29/captalk-0.1.29-app.bin` 已在库。

> 结论：刷 Launcher 的实际损失 = **captalk app 被覆盖**（从 SD 卡装回即可），NVS / 词库 / 设置全部保留。

## A0-b / A0-c / A0-d —— 未完成

| 项 | 阻塞原因 | 解除条件 |
|---|---|---|
| A0-b SD 挂载与 4KB 读速 | 需烧测试固件 + 需一张可用 SD 卡 | SD 卡到位 |
| A0-c ESP-NOW 峰值吞吐 | 需两端固件配合 | Passport 上线（COM6 或电池 + 无线命令） |
| A0-d C3 写 flash 耗时与丢帧 | 需在 Passport 上加 `fwbtest` 命令并烧录 | Passport 插 USB |

---

## 下一步（待用户确认后执行）

1. 确认 SD 卡（Launcher 要求 FAT32/MBR/SDHC ≤32GB）。
2. 确认 Passport 可插 USB（A0-d 与 M1 落地都要它）。
3. 决定 Launcher 重刷时机：现在就刷（先备份 captalk app + IME 字典），还是等 M3。

---

# M1 分区手术 —— 已完成（2026-12-09 23:40）

## 做了什么

只写了两个区段，其余一字节未动：

| 地址 | 内容 | 大小 |
|---|---|---|
| `0x8000` | 新分区表（`app0` 1.5MB + 新增 `ota_1`） | 3,072 B |
| `0x20000` | CapTalk-Passport **0.4.1** app 镜像 | 1,174,976 B |

```
python esptool.py --port COM6 --chip esp32c3 -b 115200 \
  --before default_reset --after hard_reset \
  write_flash 0x8000 partitions.bin 0x20000 firmware.bin
→ Wrote 1174976 bytes (737961 compressed) in 4.1s  · Hash of data verified
```

## 烧前备份（关键：这台板子的 ROM/stub 各有各的毛病）

**备份文件**：`backup/passport-preAB-head-20261209.bin`（1,310,720 B = 0x0~0x140000）
**sha256**：`9ef7be8e9a337f6519a9ed854477e72cb38b34ac732fd4890ae12e8e5672eca3`

为什么只备 1.25MB 就够：
- app 镜像 1,163,152 B，结束于 `0x13BF90`，`0x140000` 之后不是本次写操作的目标
- 手术只擦 `0x8000`（1 扇区）与 `0x20000~0x13C000`（约 278 扇区），**不会碰到 `0x140000` 之后**
- `spiffs@0x320000`（91 条语音存档）全程零接触

备份自检（全部通过）：
- `0x8000` magic `0x50AA`，6 条分区全解析（nvs / otadata / phy_init / app0 / spiffs）
- `0x20000` 首字节 `0xE9`，`chip_id==5`
- `0x20000` 处 1,163,152 字节与 `release/captalk-passport-0.3.81/...-app.bin` **sha256 完全一致**

## 这台板子读 flash 的真实脾气（写下来省下一轮）

| 方式 | 结果 |
|---|---|
| ROM (`--no-stub`) @115200 连续读 0x0~0x140000 | **成功，70 秒，149.5 kbit/s** |
| ROM 连续读跨过 `0x200000` | **失败**（CRC 错，2MB 像是一道墙） |
| stub @115200 读 >4KB | **挂死**（发完 4096 字节后再无输出，esptool 永久阻塞） |
| stub @460800 读 64KB | `Corrupt data, expected 0x1000 but received 0xf2d` |
| stub @921600 读 64KB | 有时成功（3.5s），有时 `Corrupt data` —— **不可靠** |

两个必须记住的操作坑：
1. **子进程一定要带 timeout**。USB-JTAG 掉线时 esptool 会一直阻塞在串口读上，进程活着但一个字节不吐（实测卡 6 分钟）。
2. **高波特率失败后芯片会留在那个波特率**，下一个 115200 尝试直接对不上 → 每次重试都白等满超时。所以要么一开始就用 ROM，要么失败后先硬复位。

`tools/passport_backup.py` 已按这些结论改成：64KB 分段 + 子进程超时 + 可续传（`.part`）+ 结构自检。

## 烧后验证（四项全过）

```
ver=0.4.1                                    ← 新固件在跑
part AB=OK（双槽就位，spiffs 起点未变）
  app0  off=0x020000 size=0x180000 end=0x1A0000
  ota_1 off=0x1A0000 size=0x180000 end=0x320000
  spiffs off=0x320000 size=0x4E0000（未变）
ota run=app0@0x020000 state=undef next=ota_1@0x1A0000   ← OTA 目标指向另一个槽 ✓
vstore ok slots=208 n=91 next=94              ← 91 条语音存档完好
fwb armed=0 ... state=0 rx=0                  ← 接收端就位但默认关闭
stat free=52KB
```

**A0-d 部分回填**：`esp_ota_write` 走的是同一段 flash 写路径，本次 `write_flash` 1.15MB 用 4.1 秒（压缩后 738KB），即 **≈280KB/s**（USB 串口，不是 OTA 路径，仅作参考量级）。真正的 OTA 写耗时等 M4 实测。

## 恢复路径（万一要回手术前）

```bash
python esptool.py --port COM6 --chip esp32c3 -b 115200 --no-stub \
  write_flash 0x0 backup/passport-preAB-head-20261209.bin
# 再单独刷 0.3.81 app 到 0x20000（备份里已含，整段写回即可）
```

---

# M2 协议单测 —— 已完成（169 项全绿）

`firmware5/src/link/fwb.{h,cpp}`（两端共用同一份）+ `firmware5/test/test_fwb_host.cpp`

```bash
cd firmware5
g++ -std=gnu++17 -O1 -I src test/test_fwb_host.cpp src/link/fwb.cpp -o t.exe && ./t.exe
→ 通过 169，失败 0
```

已在 `tools/passport_accept_all.py` 里注册为 **H4** 阶段（`--only H4` 可单独跑）。

覆盖范围（A~F 六组）：

| 组 | 内容 |
|---|---|
| A | CRC16/CCITT-FALSE 标准向量、DATA/ACK/HELLO 编解码往返、非法长度、位错识别、块帧算术、**流式 SHA-256 四个标准向量 + 55/56/63/64/65 字节 padding 边界** |
| B | 1B / 4095B / 4096B / 12345B / **1,163,152B（284 块真实尺寸）** 全部字节级一致 |
| C | 丢单帧、丢末帧、丢 5 帧、整块全丢、丢 1 个 ACK、连丢 3 个 ACK、丢帧+丢 ACK 复合 |
| D | 块内倒序、每帧重复、位错、位错与丢帧混合 |
| E | chipId 不符、超容量、sink 拒绝、写失败、100% 丢帧、HELLO 全丢、HELLO 丢 2 个后成功 |
| F | 未 HELLO 先 DATA、块号不连续、blobId 不符、过期 ACK、重复 HELLO、DONE 后重复 DATA、**停等上限（任何时刻 ≤18 帧）**、写偏移严格顺序、截断镜像 |

单测抓到的两个真 bug：

1. **HELLO 里的文件名没有 NUL 结尾**。接收端拿到的只是指针，`std::string(name)` 会越过 `nameLen` 继续读 —— 帧缓冲后面恰好是 0 时一切正常，换个内存布局就读到垃圾。修法：`buildHello` 在帧内补 NUL，`parseHello` 强制校验 `n == HDR_HELLO+nl+1` 且末字节为 0。
2. **`buildData` 允许 len==0**。零长 DATA 没有意义，放行只会在接收端变成"结构错"。已改成建不出来。

无重传时 284 块正好发 **5,111 帧**（283×18 + 17），0 次重发 —— 帧数与块对齐算对了。

# M3 AP-Flasher —— 已出包（`release/apflash-1.0.0/`）

`firmware6/` 是 Launcher app，产物 939KB（Flash 30.6%，RAM 23.8%）。

结构：
```
src/main.cpp          状态机：LIST → SEND → RESULT + 串口诊断
src/ui.cpp            直写屏（不用 canvas，把 RAM 留给 SD/队列）
src/link/espnow_tp.*  从 firmware4 复用（已实测过的链路层）
src/link/fwb.*        与 Passport 逐字节相同
src/sha256mini.h      流式 SHA-256（读回校验用）
```

发送前防呆（四条，任一不过就一帧都不发）：
1. 首字节 `0xE9`
2. 镜像头 `chip_id == 5`（C3）—— 挡住"把 captalk 的 S3 包发给 Passport"
3. `0x8000` 处不是分区表 magic `0xAA50` —— 挡住 merged/full.bin
4. `size ≤ 1.5MB`

`tools/apflasher_release.py` 出包时对**自己的**镜像再做四条断言（首字节、chip_id==9、非 merged、≤1.5MB）。

串口命令（排错用）：`ver` `ls` `sd` `sel <n>` `go` `stat` `ch <1..13>` `reboot`

---

# ⚠ 一个必须记住的现场事实：captalk 不在 0x10000

原来的认知（"刷 Launcher 会覆盖 app0 里的 captalk"）**只在 captalk 装在 app0 时成立**。
实际情况是：Launcher 装好之后，captalk 是由 **PMan 动态分配**的槽承载的：

```
nvs      0x009000 0x005000
otadata  0x00E000 0x002000
app0     0x010000 0x150000   ← Launcher 自己（subtype=test）
coredump 0x016000 0x010000
captal   0x017000 0x140000   ← captalk 0.1.29（ota_0，PMan 建的）
```

教训：**往 `0x10000` 写任何 app = 覆盖 Launcher 本体**，captalk 毫发无伤。
本次就是这么踩到的：以为在测 flasher，实际把 Launcher 换了，而设备照样跑 captalk
（otadata 指向 captal），串口 `ver=0.1.29` 一切正常 —— 如果不读分区表，会误判"写没生效"。

恢复方式（最小损伤，**不动分区表、不动 captalk 槽**）：
```python
merged = open("temp/m0/Launcher-cardputer-3.1.0.bin","rb").read()
open("Launcher-app-extract.bin","wb").write(merged[0x10000:])   # 1321392 B
```
```bash
esptool.py --port COM7 --chip esp32s3 -b 460800 --before usb_reset --after hard_reset \
  write_flash 0x10000 Launcher-app-extract.bin
```
读回 `0x10000` 前 4KB 与切出的 app 段 sha256 一致 → 已恢复，且 `ver=0.1.29` 仍在线。

## M4 端到端：真机跑通（不需要电脑、不经 SD，两轮对开验证）

### 起点与手法

Passport 已 A/B 双槽（`app0 0x20000 / ota_1 0x1A0000`，`part AB=OK`），
所以"发一包 → 写到另一个槽 → 切 boot → 重启"整条链路可以**在同一台设备上反复压**，
而且能用 `otadata` 的 `seq` 做铁证：

| 轮次 | 起始运行槽 | 起始 seq | 发送的镜像 | 结果 seq | 重启后 `ver` |
|---|---|---|---|---|---|
| R1 | app0（0.4.5） | 1 | 0.4.4 | **2**（→ota_1） | **0.4.4** |
| R2 | ota_1（0.4.4） | 2 | 0.4.5 | **3**（→app0） | **0.4.5** |

判据不是"版本变了"这一条：R1 里 app0 已经被 0.4.5 占着，`ver` 变成 0.4.4
只可能来自 `ota_1` —— 版本 + `seq` 两条一起看才排除了"其实没换槽"的可能。

### 数字

| 指标 | 值 |
|---|---|
| 镜像 | 1,175,984 B（0.4.4）／1,176,000 B（0.4.5） |
| 耗时 | **19.8 s** / **20.1 s** |
| 吞吐 | ≈59 KB/s（约 474 kbit/s） |
| 块 | 288 块 × 4 KB，`retx=15` / `retx=14`（≈5%，都在收尾块） |
| 接收端 | `done=1 sha=1/0 hdrbad=0 orderbad=0 werr=0 crc=0` |
| 存档 | `vstore ok slots=208 n=96`（两轮前后都一样，spiffs 起点未动） |
| 重启 | 收完 2 s 自动 `ESP.restart()`，起来就是新固件 |

### 这一轮抓到的真 bug：`fwb arm` / `fwb off` 根本不可达

0.4.4 上实测：`fwb` 有完整输出，`fwb arm 300` 只回一个 `?`。

```cpp
// 错：line+3 永远是空串，fwbCmd 只能看到 ""
if (!strcmp(line, "fwb")) { fwbCmd(line + 3); return; }

// 对：
if (!strncmp(line, "fwb", 3) && (line[3] == 0 || line[3] == ' ')) { ... }
```

**为什么值得记一笔**：命令解析写成精确匹配时，带参数的命令不是报错，而是
静默落到末尾的 `Serial.printf("?\n")`。看起来像"设备没这功能"，实际是路由器写错。
0.4.5 修掉，实测 `fwb arm 300` → `fwb arm=300s` → `armed=1`。

### 三个键进接收态也验证了（无键盘设备的唯一入口）

0.4.4 带着这个 bug，正好逼出正确用法：

```
dim 0 / bl 255 / slp 0 / page 0      # 防自动息屏吞键
key up:long    → page=2（设置页）
key down ×6    → sel=6（固件接收）
key ok         → PRESS（记 s_okAt）
key ok:release → 在 RELEASE 上生效 → arm(120 s) → 自动回聊天页
```
结果 `fwb armed=1`，聊天页状态栏显示「刷机就绪 120s」。

### 一次失败（R1.5）与它暴露的操作规矩

R2 的第一次尝试卡在 HELLO：Passport 收到 **8 次 HELLO**（正好 `MAX_HELLO_TRY`）、
`state=2 rx=0`，Cardputer 侧 `txst=5 off=0 blk=0 retx=0`。接收端每次 HELLO 都
`A_OK` 重发 ACK（代码里"同传输重复 HELLO 只重发 ACK"的分支是对的），
`enow txok` 也确实涨了 8 —— 但 Cardputer 一个都没收到。

**`reboot` 之后原样重跑，20.1 s 完成。** 与既往记录一致：本机 Passport 的发射侧
是**间歇性**故障（不是硬件坏，重烧或重启即恢复）。所以操作规矩是：

> FWB 传输卡在 HELLO（`txst=5` / Passport `rx=0`）→ **先让 Passport 重启**（或重烧），
> 再重新进接收态重试。不要反复按发送，也不要怀疑镜像或分区。

### 收尾（现场已复原）

| 动作 | 证据 |
|---|---|
| Passport 两槽都写 0.4.5 | `ver=0.4.5`、`part AB=OK`、`vstore n=96` |
| Cardputer Launcher 回 `0x10000` | 首 4KB 与 `Launcher-app-extract.bin` 逐字节一致（magic `e907023f`） |
| Cardputer captalk 回 `0x170000` | `ver=0.1.29`，`peer id=60DC online` |
| Cardputer otadata 复原 | 写回备份（seq=1），启动落回 `captal`（ota_0） |
| 临时镜像擦除 | `0x2B0000 ~ 0x4F0000` 已 `erase_region`（不留 2.3 MB 垃圾） |
| 分区表 | 与手术后逐字节一致（`app0 0x10000/0x150000` + `captal 0x170000/0x140000`） |

### M4.1 半路断掉的恢复路径（0.4.6 补的两个洞 + F3 实测）

跑完两轮顺利的端到端之后，回头审"对端死在半路"这条：**当时的实现会永久僵住**。

| 洞 | 现象 | 修法 |
|---|---|---|
| 接收端没有停摆判定 | 发送端断电后，Passport 永远停在 `R_RECV`：`busy()` 恒真 → 聊天页不画、录音进不去，还每 55 ms 空发一个部分 ACK | `T_RX_STALL = 10 s`；超时 → `failSession()` → 回调 `sink.finish(false)` 回滚 OTA + 置 `R_FAIL` |
| 窗口到期放过 `s_open` | 旧写法 `if (s_armed && !s_open && 到期)`：一旦断在半路，`s_open` 永远为真，窗口再也过不去 | 到期**无条件**收工：`esp_ota_abort` + `aborts++` + `s_rx.begin()` 清干净 |
| `arm()` 不管残留会话 | 重新武装时旧句柄还开着，只能靠 `otaBegin` 自己兜底 | `arm()` 先 `esp_ota_abort` 再重置 |

为什么 10 秒够长：正常节奏里最长的静默是"发送端正等整块 ACK"（`T_BLOCK_RETRY` 140 ms），
SD 读 4 KB 也就几毫秒；发送端自己 `MAX_BLOCK_TRY`×140 ms ≈ 1.4 s 就判失败。

**判据补进主机单测**：`F14 发送端半路消失 → T_RX_STALL 后作废会话`（182 项，较之前 +13）。

**真机 F3 实测（0.4.6 / Flasher 1.0.3）**，两次：

| 次 | 打断点 | 1.5 s 后 | +10 s | 窗口到期 | 重来（不重启设备） |
|---|---|---|---|---|---|
| 1 | HELLO 阶段（又是发射侧偶发丢 ACK，`rx=0`） | `state=2 armed=1` | `state=4 aborts=1`，`loop` 继续涨 | `armed=0` | ✅ 20 s 完成，`done=1 sha=1/0` |
| 2 | **写到 `blk=59/288`（rx=241664）时让 Cardputer 重启** | `state=2 armed=1 blk=59`（会话挂着，符合预期） | `state=4 aborts=1`，`blk` 冻在 59，`loop 16018→21824` | `armed=0` | ✅ 整包重发完成（Cardputer `txst=4 off==size`），`otadata seq` 3→4，Passport 打启动横幅 |

第 2 次最能说明问题：**半写过的 `ota_1`（240 KB 垃圾）被下一次传输完整覆盖并校验通过**
（`esp_ota_end` + 读回 SHA-256 都在切槽之前），旧固件全程可用。
所以"传一半断了"的正确处置就是**重新进接收态、再按一次发送**，不用断电、不用重烧。

### 这次的现场判据速查

| 屏上/串口 | 含义 |
|---|---|
| `txst=3 off=…` | 正在发 |
| `txst=4 off==size` | 发完（是否成功看接收端） |
| `txst=5 off=0 blk=0` | 卡在 HELLO：**重启接收端**再试（Flasher 1.0.2+ 直接把这句话写在失败页） |
| Passport `state=2` | 正在收 |
| Passport `state=3 done=1` | 收完并校验通过，2 s 后重启 |
| Passport `state=4` | 会话作废（停摆/写失败/被拒），`aborts` 会说明是哪一类 |
| `slow loop … worst=draw/enow` | 主循环被屏刷/射频阻塞的最长一次，正常量级 |

### M5 回滚黑盒测试：把"过得了校验但起不来"的固件推过去（0.4.7）

前面所有测试都证明"字节写对了"，但**没有一个测过"这版固件根本跑不起来"** ——
而那是唯一还剩下的变砖路径（SHA 只验字节，不验能不能跑）。`bootguard`（0.4.7）就是补这个。

做法：`-DPANIC_TEST=1` 编一个"进 `setup()` 就 `ESP.restart()`"的固件（版本串 `0.9.9-panic`，
正式包永不含这段），用 FWB 链路推过去，看它会不会自己退回旧槽。

串口时间线（原始片段）：

```
fwb 重启进入新固件
CapTalk 0.9.9-panic (AI Passport / ESP32-C3)
bootguard: cur=1 lslot=0 bad=1/3
PANIC_TEST: 立即重启（模拟新固件起不来）
CapTalk 0.9.9-panic → bootguard: cur=1 lslot=0 bad=2/3 → 重启
CapTalk 0.9.9-panic → bootguard: cur=1 lslot=0 bad=3/3
bootguard 回滚 -> 槽 0 @0x020000
CapTalk 0.4.7 (AI Passport / ESP32-C3)
[vstore] ok 槽=208 已存=96
ready
```

收尾 `boot` 报 `cur=0 lslot=0 bad=0/3 pending=0 committed=1`、`ver=0.4.7`，
存档 96 条完好。**结论：连续 3 次起不来 → 自动回到上一个可用版本，不再需要 USB。**

顺带撞出一条真实用例：第一次跑时我把 `size` 传错了（少 192 字节），
接收端 `esp_ota_end` 直接判失败、`aborts=1`、**没有切槽**，设备仍是 0.4.7 ——
即"截断镜像"这条在真机上也验证过了（对应 F4 的后半）。

---

## 独立审计（干净上下文 agent）发现的问题与处置

| # | 发现 | 严重度 | 处置 |
|---|---|---|---|
| 1 | 计划书 2.4 承诺"软件回滚"，但全工程没有 `ota_boot_cnt`/`esp_ota_mark_app_valid` —— 承诺是空的 | **会砖**（新固件过校验却跑不起来 = 只能 USB） | ✅ 实现 `bootguard`（0.4.7）+ 黑盒实测；计划书 2.4 改成实现说明与边界 |
| 2 | `stepSend()` 里源读不出来只 `return`，`S_NEED_BLOCK` 无超时 → SD 半坏时永远停在发送页、按键无响应 | 需断电 | ✅ 连续 3 次读失败 → `forceFail("source read failed")`（Flasher 1.0.4） |
| 3 | `A_DONE` 在"校验+切槽"**之前**就回给发送端 → 屏上"It will reboot into the new fw"可能为假；反过来丢了末 ACK 报 FAILED 时"旧固件完好"也可能为假 | 误导 | ✅ 结果页改成"字节全到了，正在校验，过了才重启"；失败页按"是否已发全"分两种说法 |
| 4 | ESP-NOW 是广播，同组第二台已武装的 Passport 会一起收 | 设计取舍 | ✅ 文档写清"一次只武装一台"（计划书 4.1） |
| 5 | 四条防呆挡不住"别的 C3 app / bootloader.bin"（`esp_ota_end` 会放行合法 app） | 软砖 | ✅ 文档写明边界；bootguard 也救不了（不含它的固件不会计数） |
| 6 | `esp_ota_get_next_update_partition` 自写自杀 | 无问题 | IDF 自己返回 `PARTITION_CONFLICT`，代码把它变成 `A_REJECT`（双保险） |
| 7 | 块索引/`validMask`/末块 4046+50 边界、`uint16_t` 块数 | 无问题 | 已核对，`idx*238+len ≤ 4096`、384 块 fits；仅 `fwb.h` 注释写"366 块"是算错，已改 |
| 8 | `T_PARTIAL_ACK=55ms` 比 `T_BLOCK_RETRY=140ms` 更早驱动重发，可能吃掉 `MAX_BLOCK_TRY` 预算 | 低 | 保留现状（实测 retx≈5%，没触发上限）；记录待观察 |
| 9 | `drawList` 里 `s_sel == s_sel` 恒真；`goflash` 在 `s_n>0` 时会覆盖 `s_e[0]` | 整洁 | ✅ 前者已改；后者只影响"开发模式"，保留 |

# 当前状态与唯一缺口

| 项 | 状态 |
|---|---|
| M1 分区手术 | ✅ 完成并验证（`part AB=OK`，96 条语音存档完好） |
| M2 协议单测 | ✅ 182 项全绿（H4） |
| M3 Flasher 出包 | ✅ `apflash-1.0.4-app.bin` 963,104 B（`goflash` 只在开发模式用） |
| Passport 无键盘进接收态 | ✅ 设置页第 7 项「固件接收」→ 确定（120s 窗口，状态栏倒计时） |
| Passport 接收进度屏 | ✅ 百分比 + 进度条 + “请勿断电” |
| 半路断掉的恢复 | ✅ 停摆 10 s 作废会话 + 窗口到期回滚句柄；重发能完整覆盖半写槽（F3） |
| 起不来自动回滚 | ✅ `bootguard`（0.4.7），`bad=3/3` 退回旧槽，黑盒实测通过 |
| **M4 端到端（flash 源）** | ✅ 两轮跑通，19.8 s / 20.1 s，sha 校验 + 切槽 + 自动重启全对 |
| **M4 端到端（SD 源）** | ❌ 未验证 —— 需要用户把 bin 拷进 SD 卡并自己从 Launcher 跑一次 |

**剩下的只有一步、而且只有用户能做的**：把 flasher 的 app bin 拷到 SD 卡**根目录**
（Launcher 的 `SD` 菜单一进去就能看到），从 Launcher 安装一次 flasher；
目标 Passport bin 放 `/apfw/`（1.0.5 起 flasher 第一次运行会自动建这个目录，
不建也能用——扫描会回退到根目录）。
装上之后，以后所有 Passport 固件更新都不再需要电脑。
