# AP-Flasher 计划书

> Cardputer ADV 在 M5Launcher 里跑一个小 app，从 SD 卡读 Passport 的 `.bin`，用 ESP-NOW 分片发给 AI Passport，Passport 收完自己写进 flash、切槽、重启进新固件。
> 目标场景：学校，无 WiFi、Passport 无 SD 卡、无电脑。

---

## 0. 结论先行

**能做，但必须先在 Passport 上做一次"分区手术"（唯一一次需要插 USB）。**

三个硬事实决定了这个结论：

1. Passport 现在 **只有一个 app 分区**（`app0 = ota_0, 0x20000, 3MB`），没有 `ota_1`。OTA 的前提是"写到另一个槽"，只有一个槽就无处可写——写自己正在运行的分区，擦除瞬间就崩。
2. 因此必须先改分区表 + 全片重烧一次（bootloader 会跟着变，**不能 OTA 改分区表**）。这一次必须插线。
3. 手术之后，Passport 就永久获得 A/B 双槽，之后所有固件更新都能无线完成。

Launcher 这一侧反而不难：新版 Launcher（≥2.6.x，已支持 Cardputer ADV）本身就是"往 OTA 槽里装 app"的机制，我们的 app 只要是一个标准 PlatformIO 产出的 `firmware.bin`（app-only，首字节 `0xE9`），丢进 SD 卡就能被 Launcher 安装成一张启动卡片。

### 好消息：分区改造不需要动 spiffs

现有 `spiffs` 从 `0x320000` 起（`voice_store` 的语音存档就裸读写这块，200+ 个 24KB 槽）。把 `app0` 从 3MB 缩到 1.5MB，中间正好塞进 `ota_1`，结尾刚好落回 `0x320000`——

```
0x20000 + 0x180000 = 0x1A0000   (app0 结束)
0x1A0000 + 0x180000 = 0x320000  (ota_1 结束)  ← 与 spiffs 起点精确重合
```

**spiffs 起点一字节都没变，语音存档零丢失，不需要任何迁移。**

---

## 1. 现状盘点

### 1.1 两端硬事实

| | Cardputer ADV | AI Passport |
|---|---|---|
| 芯片 | ESP32-S3 | ESP32-C3 |
| Flash | 8MB | 8MB |
| PSRAM | 无 | 无（SRAM 400KB） |
| 存储输入 | SD 卡（FAT32，SDHC ≤32GB 最稳） | **无** |
| 网络 | 无（学校环境） | **无**（学校环境） |
| 键盘 | TCA8418 I2C 矩阵 | 无（三键 ADC） |
| 固件位置 | Launcher `app0@0x10000`，app 动态槽 | `app0(ota_0)@0x20000` |
| 当前固件体积 | CapTalk 0.1.29 = 1,276,816 B | CapTalk Passport 0.3.81 = 1,163,152 B |

### 1.2 为什么三条现成路都走不通

| 方案 | 为什么不行 |
|---|---|
| Passport 联网 OTA（HTTP 拉包） | 学校没网，Passport 也不会给你 WiFi 凭据 |
| Cardputer 起 SoftAP，Passport 连它 | 要改 Passport 的 WiFi 客户端代码，两者射频共存/切模式复杂，C3 400KB 内存紧；而且 Passport 连 AP 也算"联网"，用户明确不接受 |
| 电脑 USB 刷 | 学校里没有电脑，这正是要解决的问题 |

剩下的只有 **ESP-NOW**：免 AP、免 IP、免配网，两端现有代码里已经跑熟了（`firmware4/src/link/` 与 `firmware5/src/link/` 是同一份 `frag.cpp`）。

### 1.3 Launcher 侧的既有约定（已核实，来自 Launcher wiki）

- Launcher 自己是常驻固件，装在独立的 app 分区（8MB 方案里 `app0, app, test, 0x10000, 0x150000`，即 1.3125MB）；`0x170000 ~ 0x800000` 约 6.5MB 由 `PMan` 动态分给 app 槽和 FAT。
- 装 app 时它把镜像写进一个 OTA app 槽，并让启动选择指向该槽。开机时启动屏若无人按键就启动上次选中的 app。
- **标准 app-only `.bin`（Arduino/PlatformIO 产物）可以直接装**；merged bin 由 Launcher 自己裁出 app 段。我们只交付 app-only，最干净。

---

## 2. Passport 分区改造

### 2.1 改造前后

| 分区 | 改造前 | 改造后 | 说明 |
|---|---|---|---|
| `nvs` | 0x9000, 0x5000 | 不动 | |
| `otadata` | 0xE000, 0x2000 | 不动 | 双槽切换全靠它 |
| `phy_init` | 0x10000, 0x1000 | 不动 | |
| `app0` (`ota_0`) | 0x20000, **0x300000** | 0x20000, **0x180000** | 缩到 1.5MB |
| `ota_1` | — | **0x1A0000, 0x180000** | 新增，A/B 的另一半 |
| `spiffs` | 0x320000, 0x4E0000 | **不动** | 语音存档原地不动 |

槽容量核算：现有镜像 1.163MB，加 OTA 接收模块约 +40~60KB → 1.20MB 左右，占 1.5MB 的 80%，留 300KB 余量。**出包脚本要加一条硬断言：`bin_size <= 0x180000`，否则拒绝出包**——这是防止某天加功能把镜像撑爆、导致以后 OTA 永远失败的唯一可靠闸门。

### 2.2 为什么是 A/B 而不是"写自己"

- 写自己正在运行的分区 → 擦除时 CPU 取指失败 → 当场崩。无解。
- 双槽之后：跑在 `ota_0` 就写 `ota_1`，跑在 `ota_1` 就写 `ota_0`。`esp_ota_get_next_update_partition()` 天然返回"另一个"，两边对称，不会出现三槽那种轮转错位。
- 旧槽内容全程不被擦除 → 万一新固件起不来，旧固件还在（见 2.4 软件回滚）。

### 2.3 一次性手术步骤（唯一需要 USB 的一步）

1. **先备份**：`esptool read_flash 0x0 0x800000 backup/passport-preAB-<日期>.bin`（8MB 全片，含现有 spiffs 存档）。
2. 改 `firmware5/partitions.csv`（见上表），递增 `FW_VERSION` 到 0.4.0。
3. 全片重烧（分区表变化必须整片，不能只烧 app）：
   ```
   esptool.py --port COM6 --chip esp32c3 -b 460800 write_flash 0x0 <new-full.bin>
   ```
4. 校验：`ver` 报 0.4.0；`part` 命令打印分区表（需新增，见 6.5），确认 `ota_1` 在 0x1A0000、spiffs 在 0x320000；`vstore info` 仍报原有槽数（证明存档没丢）。
5. 若第 4 步 spiffs 内容为空 → 立即用备份把 `0x320000` 段回填（`write_flash 0x320000 <从备份裁出的 4.875MB>`）。

> ⚠ 手术不可逆地改变 flash 布局。做完之后，`backup/` 里所有**手术前**的 full.bin 都只能整片刷、不能再作为"OTA 包"使用。出包脚本要按新版分区表生成，不要复用旧包。

### 2.4 回滚（已实现：`firmware5/src/bootguard.*`，0.4.7 起）

Arduino-ESP32 预编译库的 sdkconfig 里 `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE` 是关的，改不动，
**所以没有 bootloader 级回滚**。用应用层兜底，落点是 `bootguard`：

| 项 | 值 |
|---|---|
| 已知可用槽 | NVS `capboot/lslot`（0=app0，1=ota_1，255=未知） |
| 失败累积 | NVS `capboot/bad`，每次开机"正在跑的槽 ≠ lslot"就 +1 |
| 回滚阈值 | `MAX_BAD = 3`（含首次）→ `esp_ota_set_boot_partition(lslot)` + 重启 |
| 认定可用 | 连续跑满 `COMMIT_MS = 10 s` → `lslot = 当前槽, bad = 0` |
| 调用点 | `setup()` **第一行**之后（`bootguard::early()`）、`loop()` 开头（`bootguard::poll()`） |
| 诊断 | 串口 `boot` → `boot cur=0 lslot=0 bad=0/3 pending=0 committed=1` |

真机黑盒验证（`-DPANIC_TEST=1` 编一个"一启动就重启"的固件推过去）：

```
CapTalk 0.9.9-panic → bootguard: cur=1 lslot=0 bad=1/3 → 重启
CapTalk 0.9.9-panic → bootguard: cur=1 lslot=0 bad=2/3 → 重启
CapTalk 0.9.9-panic → bootguard: cur=1 lslot=0 bad=3/3 → bootguard 回滚 -> 槽 0 @0x020000
CapTalk 0.4.7      → [vstore] ok 槽=208 已存=96 → ready
```

**边界（必须知道）**：
- 新固件至少得跑到 `setup()` 第一行 —— 这段代码在新固件里。所以"整个 app 都进不去"的情况它救不了；
- 刷进来的是**别人的 app**（不含 bootguard）时也不保护：那台设备从此跑别人的固件，要 USB 回来；
- 连续 3 次没跑满 10 s 会回滚，含"用户手快连按两次复位"这种误判（代价只是退回旧版，再传一次即可）。

---

## 3. 总体架构

```
[SD 卡 /apfw/*.bin]
      │  4KB 块读取
      ▼
[AP-Flasher app  (Launcher 装的 app)]
      │  FWB v1 帧，ESP-NOW 广播 250B/帧（见 4.1 说明）
      ▼
[CapTalk Passport 主固件 —— 接收态]
      │  esp_ota_write  → 另一个槽
      ▼
[otadata 指向新槽] → reboot → 新固件
```

三个组件：

| 组件 | 目录 | 形态 | 是否新增 |
|---|---|---|---|
| **AP-Flasher** | `firmware6/`（新建） | Launcher app，`firmware.bin` 放 SD 卡 | 全新工程，复用 `firmware4/` 的链路与 UI 基座 |
| **Passport 接收端** | `firmware5/` | 主固件内置的一个模式 | 在原固件里加模块，不新增 app |
| **打包/工具脚本** | `tools/` | `apflash_release.py` | 新增 |

关键设计决定：**接收端不单独做成 bootloader 或独立小固件**，而是嵌在聊天固件里。理由：聊天固件本来就在跑，写"另一个槽"完全合法；用户不用记"先刷个接收器再刷固件"这种两步操作；而且刷完立刻能聊天，体验是连续的。

---

## 4. 传输协议 FWB v1

现有 `frag.cpp` 是给"消息"用的（200B 载荷 → 8 片/圈 + 整圈 ACK），传 1.16MB 要 8000 条消息，光是消息头与 ACK 风暴就废了。固件传输要一条**专用旁路**，不碰消息分片逻辑。

### 4.1 帧格式（ESP-NOW **广播**，单帧上限 250B，实测按 250 用）

> 为什么是广播而不是单播：接收端的 ACK 不需要知道对端 MAC（省掉 peer 注册与清理），
> 而且两台设备之间只有这一种流量。代价是**同组同信道的第二台已武装的 Passport 也会收到**：
> 它会跟着收一份、写自己的槽 —— 所以**一次只武装一台**（这是操作约定，不是代码保证）。

**DATA**
| 偏移 | 长度 | 字段 | 值 |
|---|---|---|---|
| 0 | 1 | magic | `0xF7` |
| 1 | 1 | type | `0x01` |
| 2 | 1 | blobId | 本次传输随机 id，防串台 |
| 3 | 1 | flags | bit0 = 本块末帧 |
| 4 | 4 | off | 在镜像内的字节偏移 |
| 8 | 2 | len | 1~238 |
| 10 | 2 | crc16 | 仅覆盖 data，抓单帧位错 |
| 12 | ≤238 | data | |

**ACK**（接收端每块回一条）
| 偏移 | 长度 | 字段 |
|---|---|---|
| 0 | 1 | magic `0xF8`, type `0x02` |
| 2 | 1 | blobId |
| 3 | 1 | state：`0x00` 继续 / `0x01` 全收完 / `0x02` 写失败 / `0x03` 拒绝 |
| 4 | 4 | nextOff（接收端已连续写到的偏移） |
| 8 | 4 | bitmap（本块 18 帧的到位情况，只补缺帧） |

**HELLO**：`{magic, type 0x03, blobId, imgSize(4), chipId(2), sha256[32], nameLen, name}` —— 一次发 2~3 帧。
**BYE**：收完/中止。

### 4.2 为什么"4KB 块 + 停等"

- flash 擦除粒度就是 4KB，块大小对齐扇区 → 一块写一次，没有读-改-写。
- 4KB / 238B ≈ 18 帧/块。C3 写 flash 时 cache 被禁用、WiFi 中断会被推迟 → **写的那 30ms 一定丢帧**。所以发送端在这段时间必须闭嘴，正好用 ACK 当节拍器：发 18 帧 → 等 ACK → 收到才发下一块。不丢人就丢帧，靠 bitmap 只补那几帧。
- 不做滑动窗口：窗口要处理乱序与回压，收益在"写 flash 期间重叠发送"——但那段时间根本收不进来，收益接近零。

### 4.3 三层校验

| 层 | 手段 | 抓什么 |
|---|---|---|
| 帧 | crc16 @ data | 空口位错 |
| 块 | ACK 里的 `nextOff` + bitmap | 丢帧、乱序 |
| 镜像 | 整包 SHA-256 对拍 | 写坏、错槽、错文件 |

再加第 0 层防呆（发送前，Cardputer 侧）：读 bin 头 `byte[0]==0xE9`，`byte[12..13]` 是 chip_id，**必须 == 5（ESP32-C3）**。这条能挡住"把 captalk-0.1.29-app.bin（S3）刷进 Passport"这种灾难——两者都是 1.2MB、都叫 app.bin，UI 上看不出区别。

### 4.4 吞吐预算（待 M0 实测回填）

| 项 | 估算 |
|---|---|
| 单帧 238B，帧间隔 1.5~2ms | 18 帧 ≈ 36ms |
| 4KB 擦+写（C3 @80MHz） | 25~40ms |
| ACK 往返 | 3~6ms |
| 单块合计 | ≈ 70~80ms → **50~58 KB/s** |
| 1,163,152 B（284 块） | **20~25 秒**（悲观按一半算 40~50 秒） |

### 4.5 中断与续传（v1 明确不做续传）

传输中断 → 接收端 `esp_ota_abort()`，把目标槽标记为无效，重来一次。理由：`esp_ota_write` 只能顺序写、不支持 seek，要做续传就得放弃 `esp_ota` API 改用 `esp_partition_write` 手写擦写与校验。1 分钟能重来，不值得为它引入一类新 bug。**v2 若真需要，再换 `esp_partition` 路径。**

---

## 5. Cardputer 侧：AP-Flasher app

### 5.1 与 Launcher 的边界（三条铁律）

1. **绝不碰 `otadata`**。Launcher 靠它决定启动哪张卡；我们一写就可能把自己或 Launcher 顶掉。
2. **绝不改分区表**。那是 `PMan` 的活。
3. **"回 Launcher"靠重启**，不靠任何魔法：Cardputer ADV 复位后 Launcher 启动屏出现，不按键就回到菜单（或按 Enter 进菜单）。

### 5.2 复用清单

| 直接抄 `firmware4/` | 改动 |
|---|---|
| `link/espnow_tp.*`、`link/frag.*` 的信道/组号/peer 管理 | 传输层换成 FWB 旁路 |
| `ui.cpp` 的直写屏 + 脏标记 + 折行缓存 | 新页：文件列表 / 发送进度 / 日志 |
| `proto.cpp` 的按键映射 `applyKeys` | 新增 F 键退出 |
| `crypto` 的 SHA-256 | 用于整包校验 |

**不复用**：音频（I2S/ES8311）、语音存档、消息历史。这几个是 captalk 的内存大户（`s_buf` 48KB、`s_lastVoice` 24KB、`s_rle` 24KB），flasher 全不要 → 内存比 captalk 宽松得多，4KB 读缓冲 + 8KB 双缓冲随便开。

### 5.3 SD 卡（最大的环境风险）

- Launcher 与我们的 app 都要求 **FAT32 / MBR / SDHC ≤32GB**。手上的 256GB 卡属于 SDXC，按 Launcher 官方口径不保证（≥2.8.0 声称支持 exFAT 与大卡，但 ADV 的驱动与 SdFat exFAT 组合未验证）。
- **P0 必须先解决这件事**：找一张 8/16/32GB 卡格式化 FAT32（Rufus，MBR）。这是整个项目的前置硬件条件，不是代码问题。
- 目录约定：SD 根下 `/apfw/`，只列 `.bin`，UI 每行显示 `名字 / 大小 / chip=5✓|✗`。

### 5.4 交互流程

```
启动 → 扫描 /apfw → 列表(↑↓, Enter 选中, F 刷新, S 设置组号/信道)
  → 选中文件先做本地防呆（magic / chip_id / 大小 ≤ 0x180000）
  → "搜索 Passport…"（广播 ping，收到回 pong 的列出 MAC + 名字）
  → 选目标 → HELLO → Passport 屏上弹确认「接收固件? 1.11MB  [确定]」
  → 进度条：块 284/284 · 52KB/s · 剩余 12s
  → 校验 SHA256 → "完成，Passport 即将重启"
```

### 5.5 内存预算（目标 free heap ≥ 150KB）

| 项 | 估算 |
|---|---|
| WiFi + ESP-NOW | ~50KB |
| SD/FATFS + 驱动 | ~10KB |
| 4KB 块缓冲 ×2 + 帧缓冲 | ~12KB |
| 显示行缓存 | ~4KB |
| 合计 | ~76KB，余量充足 |

---

## 6. Passport 侧改动（0.4.0）

### 6.1 接收状态机

`IDLE → R_RECV(收块) → R_DONE(校验+切槽) → reboot`，任何失败 → `R_FAIL`

实际实现（`fwb.cpp` / `fwbsrv.cpp`）与本节早期设想的差别，逐条记下来免得以后再对不上：

| 早期设想 | 实际做法 | 原因 |
|---|---|---|
| 屏上三键确认才开收 | **取消**，改成设置页「固件接收」决定 120 s 窗口 | 三个键里没有"确认件"这一路；把决定提前到武装时更简单 |
| 只在 `IDLE` 才接受 HELLO | 已收过 HELLO 的**同一传输**重复 HELLO 只重发 ACK | 否则丢一个 ACK 就整包失败（实测踩过） |
| 电量 < 40% 拒绝 | **未实现**（`batt` 读数为 0 时无法判定） | 需要先解决 CW2017 在部分板子上不报数的问题 |
| 忙时回 `state=0x03` | 忙时回 `A_REJECT` | 同上，状态码简化成 5 个 |

### 6.2 写入与切槽

```cpp
part = esp_ota_get_next_update_partition(NULL);   // 自动避开当前运行槽
esp_ota_begin(part, imgSize, &h);
// 每块：esp_ota_write(h, buf, len)  ← 顺序写
esp_ota_end(h);                                    // 校验镜像头/长度
esp_ota_set_boot_partition(part);
esp_restart();
```

`esp_ota_end()` 成功 + SHA-256 对拍一致，两个都过才切槽。任一步失败 → `esp_ota_abort()` + 回 `IDLE` + 屏上红字报错码。

### 6.3 与聊天固件的共存

- 接收模块编译进主固件，空闲时零开销（不占缓冲，只有状态机变量）。
- 传给 `esp_ota_write` 的是接收缓冲指针，**不拷贝到 `s_voiceBuf`**，避免和语音发送抢那块内存。
- 接收期间不播放、不录音、不接受普通消息（链路层直接丢），保证 flash 写的时间片干净。

### 6.4 新增诊断命令（串口）

| 命令 | 用途 |
|---|---|
| `part` | 打印分区表（label/offset/size），验手术是否成功 |
| `ota` | 打印当前槽、另一槽、`ota_boot_cnt`、上次失败原因 |
| `fwb` | 传输统计：块数、重传帧数、CRC 失败、写耗时均值 |

判据口径沿用项目习惯：`fwb` 里 `retx` 涨=空口丢帧（正常，写 flash 期间必然丢），`crc` 涨=真位错（不正常，要查信道干扰），`werr` 涨=flash 写失败（要么分区越界，要么擦写寿命）。

### 6.5 出包自检（接 `tools/captalk_passport_release.py`）

- 断言 `bin_size <= 0x180000`
- 断言镜像头 `chip_id == 5`
- 断言分区表里 `ota_1` 存在且 offset 0x1A0000
- 发布包命名带 `-app.bin` 与 `-full.bin` 两种；**只有 `-app.bin` 能走 FWB 传输**，UI 里要明确拒绝 full.bin（或者 v2 再做自动提取）

---

## 7. 风险表

| # | 风险 | 概率 | 影响 | 对策 |
|---|---|---|---|---|
| R1 | SD 卡不兼容（256GB SDXC） | 高 | 阻塞 | P0 先解决，换 ≤32GB FAT32 卡 |
| R2 | Launcher 给 app 的槽不够 1.3MB | 中 | 装不上 | 用 PMan 调整/新增槽；先记下当前布局 |
| R3 | C3 写 flash 期间丢帧率高于预期 | 中 | 变慢 | 块 ACK + bitmap 补帧；实测后调块大小 |
| R4 | ESP-NOW 吞吐远低于 50KB/s | 中 | 传输 >2 分钟 | 降到 2KB 块、缩短 ACK 周期；最差可接受 3 分钟 |
| R5 | 新固件起不来、无 bootloader 回滚 | 低 | 黑屏 | 软件回滚计数（2.4）+ USB 兜底 |
| R6 | 误刷 S3 镜像进 C3 | 中 | 变砖需插线 | chip_id 防呆（4.3 第 0 层） |
| R7 | 分区手术后旧 full.bin 失效 | 确定 | 混淆 | 手术前全片备份；出包脚本按新表重生成 |
| R8 | 语音存档丢失 | 已规避 | — | spiffs 起点不动（第 0 节） |

---

## 8. 里程碑与验收

| 阶段 | 内容 | 完成判据 |
|---|---|---|
| **M0 预研** | 实测 Launcher 分区布局（PMan）、SD 卡挂载、ESP-NOW 峰值吞吐、C3 写 flash 期间的丢帧率 | A0-a~d 四项数字落表，吞吐 ≥30KB/s |
| **M1 手术** | 改分区表 + Passport 0.4.0 骨架（含 `part`/`ota` 命令） | A1 通过，`vstore info` 槽数不变 |
| **M2 协议单测** | PC 上双端模拟（主机单测，不烧机）跑 FWB v1：丢帧注入、乱序、CRC 错、超时、块重传 | 单测 ≥30 例全绿 |
| **M3 Flasher** | `firmware6/` 出可被 Launcher 安装的 `apflash-1.0.0.bin` | F1 通过 |
| **M4 端到端** | 真机传 1.163MB | F2~F5 通过 |
| **M5 回归出包** | CapTalk 原验收项回归 + 出包自检 | R1 通过 |

### 实际进度（2026-12-10）

| 阶段 | 状态 | 数字 / 说明 |
|---|---|---|
| M0 预研 | ✅ | PMan 布局、SD 挂载、空口吞吐实测见 `AP-Flasher-M0-实测.md` |
| M1 手术 | ✅ | `app0 0x20000/0x180000` + `ota_1 0x1A0000/0x180000`，spiffs 起点未动，语音存档 intact |
| M2 单测 | ✅ | H4 **182 项**（含丢帧/乱序/位错/丢 ACK/写失败注入 + 停摆作废 F14） |
| M3 Flasher | ✅ | `apflash-1.0.4-app.bin` 963,104 B（1.0.0~1.0.3 的历史包都在 `release/`） |
| **M4 端到端** | ✅ **flash 源** | **20 s / 1.15MB（59 KB/s）**，两轮对开，`otadata seq` 1→2→3 + 版本双向锁定；收完 2 s 自动重启进新固件 |
| M4 端到端 | ⏳ **SD 源** | 只差用户把 bin 拷进 SD `/apfw/` 并从 Launcher 装一次；半路断掉的恢复路径（F3）已实测 |
| M6 回滚 | ✅ | `bootguard`（0.4.7）：`bad=3/3` 自动退回旧槽，黑盒实测见 `AP-Flasher-M0-实测.md` |
| M5 回归出包 | ✅ | 全量验收 H1~R1 全 PASS（Passport 0.4.6 那一轮 12/12；0.4.7 见总表） |

验收项对照：**A0-a/b/c/d ✅ · A1 ✅ · A2 ✅**（R1/R2 两轮就是 ota_0↔ota_1 往返）·
**F1 ⏳（需 SD 卡）· F2 ✅ · F3 ✅（半路打断两轮，见 M4.1）· F4 ✅（三条防呆实测拒发）· F5 ✅（A→B→A）· R1 ✅**

### 验收项

| 编号 | 判据 |
|---|---|
| **A0-a** | PMan 显示：Launcher 自身 0x10000/0x150000，自由区起点，可给 app 的最大连续槽 |
| **A0-b** | SD 挂载成功，`/apfw/` 能列文件，读 4KB 块无错 |
| **A0-c** | 空闲空口吞吐（对着 Passport 灌 dummy 数据）KB/s |
| **A0-d** | 每块 flash 写耗时均值、写入期间丢帧数/块 |
| **A1** | 手术后半片诊断：`ver=0.4.0`、`part` 显示 `ota_1@0x1A0000`、`spiffs@0x320000`、`vstore` 原槽数 |
| **A2** | 用 USB 灌一次起点后，本地触发更新两次（ota_0→ota_1→ota_0），三次都能启动 |
| **F1** | Launcher 从 SD 安装 `apflash-1.0.0.bin`，启动屏出现卡片，进入后能跑；重启回 Launcher |
| **F2** | 1,163,152 B 完整传输，Passport 侧 SHA-256 与 SD 卡文件一致，重启进新版本 |
| **F3** | 传到 60% 时按 Passport 复位：Cardputer 15 秒内报"目标离线"，Passport 重启后仍是旧固件且能聊天 |
| **F4** | 选 captalk-0.1.29-app.bin（S3）→ 本地即拒绝，不发出任何帧；选截断的 bin → SHA 校验失败并报错 |
| **F5** | A→B→A 三次来回轮转，每次都记录耗时与 `fwb` 统计 |
| **R1** | Passport 原有验收（L1 双机 3 秒语音、C1 加密互通）在 0.4.0 上全 PASS |

---

## 9. 明确不做（v1 范围）

- ❌ 断点续传
- ❌ full.bin 自动拆分（v1 只吃 app.bin）
- ❌ 同时刷多台 Passport
- ❌ WiFi / HTTP / WebUI 传输
- ❌ 改 Launcher 本身

---

## 10. 下一步（按顺序，别跳）

1. 确认手上有 **≤32GB FAT32 SD 卡**（R1 是唯一的硬阻塞）。
2. 跑 A0-a/A0-b，把 Launcher 的实际布局与槽容量落到 `docs/验收总表.md`。
3. 备份 Passport 全片（`backup/passport-preAB-*.bin`），再做手术。
4. 之后才动代码。
