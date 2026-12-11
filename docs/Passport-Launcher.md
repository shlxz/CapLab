# Passport Launcher —— 独立于 CapTalk 的启动器 / 无线刷机器

> 目标：Passport 的"接收固件"能力**不再依赖 CapTalk**。
> 原来它长在 captalk 里，要刷机先得有一份能跑的 captalk、再从它的设置页进接收态；
> 一旦设备里装的是别的固件（官方 OEM、或者 captalk 被刷坏），就只能插线。
>
> **2.0 起它同时是这台设备的门面**：启动屏 → 菜单（启动 / 固件管理 / 无线接收 / 设置 /
> 分区 / 关于）。骨架对标 M5Launcher，只是把"没有 SD、没有 WiFi、只有三颗键"换成等价物。
> 当前版本 **2.0.1**。

## 0. 2.0 的界面骨架（先看这节）

五页 + 一个覆盖层，全部直接用 LovyanGFX 写屏（**没有 PSRAM，不许整屏 canvas**）：

| 页 | 内容 | 进法 |
|---|---|---|
| 启动屏（`P_MENU` + splash） | 字标 `PASSPORT` / 已装固件名与版本 / 倒计时进度条 / 按键提示 | 上电 |
| 首页 | 已装固件卡片 + 6 项列表 | 启动屏按任意键 |
| 固件管理 `page=3` | 名称/版本/大小/状态/槽位/失败次数 + 启动·卸载·返回 | 首页第 2 项 |
| 设置 `page=4` | 亮度 / 熄屏 / 自动启动 / 信道 / 主题 / 清计数 / 恢复默认 / 返回 | 首页第 4 项 |
| 分区 `page=5` | 全部分区（label / 地址 / 容量 / 运行·目标标记）+ 滚动条 | 首页第 5 项 |
| 关于 `page=6` | 固件、版本、**构建日期时间**、槽位、信道、内存、运行时长、电池 | 首页第 6 项 |
| 接收 `page=1` | 等待态 / 进度条 + 百分比 + KB/s + 剩余时间 / "正在校验 SHA-256" | 首页第 3 项或串口 `arm` |
| 确认框（覆盖层） | 卸载 / 恢复默认 / 重启 | 危险操作前 |

`page=` 编号刻意沿用 1.0：`0` 首页、`1` 接收、`2` 老"系统信息"（现在等价于关于）。
验收脚本与 e2e 里读的就是这些数字，**不要为了整齐重排**。

三颗键的语义（全项目统一）：

| 场景 | ▲ / ▼ | ● |
|---|---|---|
| 启动屏 | — | 进 Launcher（**任意键**都行，且这一下不参与列表导航）|
| 列表页 | 移动（长按连发，180ms） | 进入 / 执行 |
| 设置页 | 移动 | 进入编辑 |
| 设置·编辑态 | 改值（循环，长按连发） | 完成 |
| 确认框 | 取消 | 执行 |
| 接收页 | — | 取消接收 |
| 关于页 | — | 返回（长按 ● 清失败计数）|

**为什么能"看不见屏也验收"**：这块屏 SPI 只写不读，截不了图。所以固件留了一条
`key up|down|ok [long]` 的注入通道 + `ui` 状态行（`page/splash/sel/first/edit/confirm`），
`tools/launcher_ui_test.py` 靠它把 21 项界面断言跑完。改 UI 前后都该跑一遍。

## 1. 结构

| 槽 | 地址 | 内容 | 谁写 |
|---|---|---|---|
| `app0` / `ota_0` | `0x20000` | **Launcher**（`firmware7/`） | 只由 USB 写一次 |
| `ota_1` | `0x1A0000` | 用户固件（CapTalk 等） | Launcher 无线写 |

分区表**一字节未改**（`app0 0x20000/0x180000` + `ota_1 0x1A0000/0x180000` + `spiffs 0x320000`），
91~96 条语音存档不动。

## 2. 启动链与防砖

```
上电 → bootloader 按 otadata 选槽
      ├─ otadata = ota_0 → Passport Launcher
      │       ├─ 6 秒倒计时（按键取消）→ 切 ota_1 → 重启 → 用户固件
      │       └─ 菜单：启动固件 / 接收固件 / 系统信息
      └─ otadata = ota_1 → 用户固件
              └─ setup 最早期：把 otadata 指回 ota_0（launcherLink）
                  → 之后**任何复位都会先经过 Launcher**
```

三个 NVS 数（namespace `plch`）：

| 键 | 含义 |
|---|---|
| `try` | Launcher 刚切到 ota_1、还没等到用户固件报到 |
| `bad` | 连续多少次"切过去没报到" |
| `present` | Launcher 在（用户固件据此决定要不要回指 otadata）|
| `lcnt` | 上电自愈计数：上次 setup 没走完就 +1，≥1 时直接跳过 UI 启动 ota_1 |
| `name`/`size` | 最后一次刷入的文件名与字节数（界面显示用）|

**为什么 `bad` 计数有效**：Launcher 切槽前记 `try=1`；用户固件跑满 6 秒写 `try=0, bad=0`。
新固件 panic → 复位进 Launcher（因为 otadata 已被指回）→ `bad++`。
`bad ≥ 3` 时**不再自动启动**，停在菜单等你重刷。

⚠ 边界（必须诚实）：**这条链要求用户固件至少能跑到 setup 的第一行**（能执行回指）。
刷进来的是"别人的 app"、或它在启动前就崩，Launcher 数不到；那种情况只能 USB ——
但 Launcher 本身在 app0 完好，USB 只需重写 ota_1。

## 3. capTalk 侧（0.4.8 / 0.4.9）改了什么

| 改动 | 理由 |
|---|---|
| setup 最早期 `launcherLink()`：`plch/present==1` 时把 otadata 指回 ota_0 | 让任何复位都先进 Launcher |
| 6 秒后 `launcher: healthy`：清 `try`/`bad` | 向 Launcher 报到 |
| 没有 `present` 标记时**保留**旧的 `bootguard` | 裸烧 captalk（无 Launcher）时行为不变 |
| 设置页第 7 项在 `present==1` 时变成「进 Launcher」→ 切 otadata + 重启 | 把刷机入口交回 Launcher |
| `fwbsrv::arm()`：运行槽是 `ota_1` 时**一律拒绝** | `get_next_update_partition()` 此时返回 app0 —— 就是 Launcher 自己，写进去等于自杀 |
| 串口新增 `home`（回 Launcher）/ `slot`（槽与状态） | 调试与手动入口 |

## 4. 实测（2026-12-10）

### 4.1 启动链（串口原文）

```
Passport Launcher v1.0.0
boot note: bad=0
auto launch
launch -> ota_1 @0x1A0000
--- 重启 ---
CapTalk 0.4.9 (AI Passport / ESP32-C3)
otadata -> launcher          ← 启动早期交回启动权
[vstore] ok 槽=208 已存=96 next=0
ready
launcher: healthy            ← 6 秒报到，清 try/bad
```

`reboot` 后再看：先 Launcher、再自动回 captalk，`bad` 始终 0。

### 4.2 端到端：Cardputer → Launcher 写 ota_1

清掉 ota_1 镜像头（模拟"没装固件"）→ Launcher 停在菜单 `valid=0`：

```
[A] meta ok (flash) addr=0x3A0000 size=1179216
[A] go name=flash-0x3A0000.bin size=1179216 blob=F8 ch=1
[A] end st=4 done=288 retx=112 fail=-
--- Passport 2 秒后自动重启 ---
CapTalk 0.4.9 ... launcher: healthy
```

一次失败一次成功：第一次 `txst=5`（hello timeout，Passport 发射侧老毛病），
`reboot` 接收端后原样重跑即 `done=288`（288 块 = 1.18MB / 4KB）。

### 4.3 槽状态

```
slot run=ota_1 next=app0 pl=1 try=0 bad=0
part AB=OK（双槽就位，spiffs 起点未变）
```

### 4.4 1.0.2 真机验收（2026-12-10，断电重上电后）

写入 `app0` 用的是 stub `-b 460800`（`--no-stub` 在 1.18MB 时失败），写完立刻 I1 读回比对：

```
读回：1,033,952 B  sha256 b8f373bf88e555be…
[PASS] 设备内容 == 发布包，字节一致
```

`reboot` 一次，完整启动链（`tools/_bootcap2.py COM6 22` 抓的原文）：

```
Passport Launcher v1.0.2
boot note: bad=0
setup done               ← 屏与按键都初始化完了（没有 "LCD init fail"）
auto launch              ← 6 秒到点
launch -> ota_1 @0x1A0000
  CapTalk 0.4.9 ...
  otadata -> launcher
  launcher: healthy
```

端到端（Launcher 收 → 写 ota_1 → 切槽）：

```
[B] recv armed
[A] meta ok (flash) addr=0x3A0000 size=1179216
[A] end st=4 done=288 retx=112 fail=-
[B] fwb 重启进入新固件
  CapTalk 0.4.9 ... launcher: healthy
```

**`goflash` 的地址是 Cardputer 自己 flash 里的存放点（`0x3A0000`），不是 Passport 的槽地址。**
传 `0x1A0000` 会被判 `not app image`（那个位置在 Cardputer 上是自己的 app）。

`lcnt` 自愈这次没触发（`bad=0`、无"上电自愈"字样）——说明 setup 一次走完；
它的作用是下次真卡死时第二次上电跳过 UI 直接进 ota_1。


## 5. 已知问题

| 问题 | 状态 |
|---|---|
| Launcher 1.0.0 屏是黑的（`ui::begin` 没调 `screen.begin()`，串口有 `ledc is not initialized`） | 1.0.1 修，但**1.0.1 把 init 放进 `ui::begin` 后整机卡死**（连 USB-JTAG 都不响应，只能断电） |
| 1.0.2 | 回到 captalk 的调用顺序（main 里 `delay(200)` → `screen.begin()` → `ui::begin()`），并加 `lcnt` 上电自愈（连续两次没走完 setup 就跳过 UI 直接启动 ota_1）—— **2026-12-10 真机通过**，见 4.4 |
| 无按键验证 | 界面流程用串口 `key` 注入验过 21 项（`tools/launcher_ui_test.py`）；**真人手指按压仍未验**（ADC 三档窗口见 `bsp.h`） |
| 2.0.0 → 2.0.1 | 2.0.0 全页验收通过；2.0.1 只补三条（新装清 bad / 空槽不报容量 / app 数动态），启动链 + UI 回归 21/21 通过 |
| ⚠ 老固件会绕过 Launcher | 0.4.7 及更早**没有** `launcherLink`，切过去以后 otadata 停在 ota_1，之后任何复位都直接进它，Launcher 再也不露面。0.4.9+ 才正常。这种固件要换回来只能 USB，或者靠"刷一次就清 bad"别把自己锁死 |

## 6. 部署

```
# 首次（USB 一次）：launcher → app0，目标固件 → ota_1
esptool.py --port COMx --chip esp32c3 -b 460800 write_flash \
  0x20000 release/pl-<ver>/passlauncher-<ver>-app.bin \
  0x1A0000  release/captalk-passport-<ver>/CapTalk-Passport-<ver>-app.bin
```

之后：Cardputer 上的 AP-Flasher 选 bin → 发 → Passport **自己**在 Launcher 里收、
校验、切槽、重启进新固件。全程不碰电脑、不需要 captalk 参与。

## 7. 2.0 实现笔记（踩过的地方，别重犯）

### 7.1 元数据只能来自文件名
Arduino 预编译框架把 `esp_app_desc` 写死成 `arduino-lib-builder` / `esp-idf: v4.4.7`
（从设备上读回 app0 与 ota_1 的描述区，**两个槽一模一样**，实测两次确认）。
所以"版本号"只有一个来源：刷进来时那个文件名。

- `slot::noteInstalled()` 顺手把 `CapTalk-Passport-0.4.9-app.bin` → `0.4.9` 抠出来存 NVS `plch/ver`
- `apps::verOf()` 是同一套解析（兜底老记录）
- 名字里真没有版本（比如 `flash-0x3A0000.bin`）就显示 `v?` / 空，不编造

### 7.2 两个 NVS namespace 必须分开
| namespace | 装什么 | 写坏的后果 |
|---|---|---|
| `plch` | `present/try/bad/lcnt/name/size/ver` | 可能再也进不来（所以要极谨慎） |
| `plset` | `bri/dim/auto/ch/thm` | 只是观感不对 |

用户随手调的亮度不该和"防砖计数"躺在同一个 blob 里。

### 7.3 卸载只擦 4KB 镜像头
`apps::uninstall()` = `esp_partition_erase_range(ota_1, 0, 4096)`：
0xE9 没了，任何启动路径都不会再选它，耗时 <1 秒（整片擦要 20 秒以上，白花 flash 寿命）。
**绝不处理自己在跑的那个槽**（函数里 `p == self` 直接拒绝）。

### 7.4 新装一包就把 `bad` 清零
用户主动装的东西，不该背之前那些"没报到"的账。否则连刷三次老固件就把 `bad` 累到 3，
自动启动被永久关掉，看起来像"启动器坏了"。`slot::noteInstalled()` 里顺手 `saveBad(0)`。

### 7.5 启动屏那一下按键要吞掉
`s_splash` 为真时任何键只做一件事：退出启动屏 + `s_noAuto=true`，**不参与列表导航**。
否则用户想"按一下进菜单"，结果光标已经跳到第二项了（UI 回归里第一次就是这么假红的）。

### 7.6 打字机式的重绘纪律
- 启动屏：整屏画一次，之后每 100ms **只重画倒计时那一条**（`drawSplash(true)`）
- 接收页：250ms 一帧，速率每 500ms 算一次（`KB/s = Δbytes / Δt`）
- 其它页：脏标记驱动，不脏不画
- `fwbsrv::busy()` 期间**一律不画**（写 flash 时 cache 被禁，读常量会崩）

### 7.7 2.0.1 真机记录
```
Passport Launcher v2.0.1
boot note: bad=0
setup done                       ← 无 LCD init fail
auto launch → ota_1 @0x1A0000
CapTalk 0.4.9 … otadata -> launcher … launcher: healthy
```
I1 读回 1,058,704 B `sha256 aaef535696f6b9be…` **字节一致**；
`tools/launcher_ui_test.py` **21/21 PASS**；`apps` 行：
`app app0 self=1 valid=1 name=Passport Launcher ver=2.0.1` /
`app ota_1 self=0 valid=1 name=… ver=0.4.9`。

### 7.8 端到端（2.0 的接收页真收了一包）
```
recv armed → goflash 0x3A0000 1179216 → done=288 retx=112
→ fwb 重启进入新固件 → CapTalk 0.4.9 … launcher: healthy
```
顺手验了"卸载 → 空槽 → 重新刷回来"整圈：卸载后 `valid=0`、启动屏变成
"没有可启动的固件"，刷回去以后自动启动恢复。

## 9. 2.2.x：接收页从「能动」到「说得清」

### 9.-1 ★ 2.2.2：最后一帧 ACK 不再被"收尾"拖住（审计抓到的真问题）
`fwb` 的 ACK 是在 `onFrame()` **返回之后**才发的，而 `otaFinish()` 里干的是
`esp_ota_end` + 读回 1.2 MB 算 SHA-256 + 切槽 + 回执，实测 **0.5–0.7 秒**。
发送端每块的等待预算是 `140ms × 10 = 1.4s`，实测余量不到 0.5 秒 ——
最后一帧 ACK 晚到就会把一次**已经成功**的安装报成 `block timeout / transfer failed`。

修法：`otaFinish(ok=true)` 只置 `s_pending`（立刻返回，让 A_DONE 飞出去），
重活搬到主循环 `poll()` 里的 `doFinalize()`；`otaBegin` 若发现 `s_pending`
就地先收尾（避免把"正在校验"的句柄当成上半场残留去 abort）。

**证据**：同一张卡、同一个 1.15 MB 包，改前 `retx=112`（最后一块被反复重发），
改后 `retx=0`、`final=1`、`result=1`，耗时 24.0 s → 23.7 s。

同版还修了两处并发/UI：
- `arm()/disarm()`/窗口到期/`poll` 收尾 与 WiFi 任务里的 `onFrame` 会同时摸
  `s_rx`/`s_open`/`s_h`（单核也挡不住时间片抢占）→ 加**递归互斥锁**。
- 接收页的重绘直接调的是 `drawRecv()`，而「取消接收」确认框只在 `draw()` 里画 →
  传输中按 ● 屏上什么都没出现，再按一次就 abort 了半包。改成走 `draw()`。

### 9.0 ★ 2.2.1：进度条以前根本不会动
`busy()` 的语义是「整场传输进行中」，而重绘闸门写的是 `if (!busy())` ——
于是 HELLO 之后到终态之前（整整 20 多秒，用户最需要看进度的时候）接收页**冻在 0%**，
只在结束时跳到结果。文档里写的"250ms 一帧"在真机上从来没发生过。

真正危险的窗口只有**正在执行 `esp_ota_*` / `esp_partition_read` 的那几毫秒**
（cache 被禁，读字体表会 panic）。新增 `fwbsrv::inFlash()`：WiFi 任务里的 sink 用
`FlashGuard` 在**每一次 flash 调用**前后置位/清零，主循环只看这一个标志。
改完实测连传两包（1.18 MB 第三方 + 1.15 MB 我们自己的）都是 `final=1 result=1`，
期间主循环一直在画，未 panic —— 也顺带证明"整场传输不许画"是过度保守。

同一版还补了 `otaWrite` 的越界闸门（`off + len > imgSize` 直接拒），
`verifyReadback` 的 4 KB 缓冲从栈上挪成 `static`。


### 9.1 以前最误导的一件事：`hello timeout`
发送端 8 次 HELLO（1.6 秒）就放弃，而接收端此时**已经收下 HELLO 了** ——
它是卡在 `sink.begin()` 的 `esp_ota_begin()` 里擦 1.1 MB flash（8 MB QIO 实测 2–3 秒），
这期间 cache 被禁、WiFi 停摆，HELLO 与 ACK 全听不见。表现是
`fwb img=… state=2 rx=0` + 发送端 `hello timeout`，两边日志都"正常"。

修法：`MAX_HELLO_TRY` 8 → **30**（6 秒，三份 `fwb.h` 同步改）。端到端实测
`done=288`、`pipboy 954704 B` 与 `CapTalk 1179216 B` 都是 `state=3 result=1`。

### 9.2 接收页要报「收的是哪个文件、成没成」
`fwbsrv` 新增 `lastName() / lastResult() / rxDone() / rxTotal()`，结果枚举前缀带 `S`
（`RS_NONE/RS_VERIFIED/RS_BADSHA/RS_ABORTED`）—— 裸 `R_OK` 是 `<sys/stat.h>` 的权限宏，
预处理器会把它替成 `4`，报错指在枚举上，完全看不出真因。

接收页三态：
- `total == 0` → 等待发送端（显示信道 / 窗口剩余秒数）
- 传输中 → 进度条 + `KB / KB` + 百分比 + `KB/s` + 剩余秒
- 完成 → `写入完成，正在校验 SHA-256…` / `校验失败（未切换槽）` / `已取消`

### 9.3 取消要有二次确认
接收页按确定不再直接 `disarm()`，先弹 `C_CANCEL`：
「正在接收 / 取消后已写入的部分作废」。误触一次会把已经传了 80% 的镜像丢掉。

### 9.4 真机记录（2.2.0）
```
Passport Launcher v2.2.0 → boot note: bad=1 → setup done     （menu 后 bad=0）
无线刷 pipboy-clock 0.6.1：
  fwb done=1 sha=1/0 state=3 rx=954704 result=1
  → 重启进 FoloToy-AI-Passport 0.6.1，ES8311 放出 Fallout 开机音，堆 239684→243948
无线刷回 CapTalk 0.4.9：
  done=288 rx=1179216 → CapTalk 0.4.9 → otadata -> launcher → launcher: healthy
吞吐实测（1.18 MB / vibe-typeless）：23.6 s，≈49 KB/s，done=289 块、retx=29。
全自动复跑：`python tools/wireless_e2e.py --name <文件>`（23.4 s 一次跑完，含校验与重启判定）。
UI 回归：装了固件 21/21；`ota_1` 空时自动 `[SKIP] 固件管理页` 并报 17/17，不再假红。
块大小 4 KB、停等 ACK，速率基本被接收端 flash 写限制住，不是空口瓶颈。
```
第三方固件没有 `launcherLink`，切过去以后 `otadata` 留在 `ota_1`；
**不用整片重刷**，把 otadata 擦成空（写 `0xE000` 8 KiB `0xFF`）就回落 `app0`。

⚠ 这条只在**分区表还是 Launcher 这一套**时成立。如果装过会改分区表的固件
（MetaPass 2.4.0，见第 10 节），`0xE000` 已经不属于 otadata 了 —— 那时只能写回程票 `0x0`。

## 10. 2.2.3：连"能不能装"也要判

2.2.2 之前的口径是"校验通过就切槽"。2026-12-11 被一件事推翻：MetaPass 2.4.0
体积合格、镜像合法、读回 SHA 也对，装进去 20 秒后设备就只剩背光了 —— 因为它
**跑起来之后重写分区表**（`app0`/`ota_1` → 官方 `factory@0x10000` + `pool_*`），
bootloader 之后再找不到 app。事故全貌见 `docs/Passport-固件兼容性.md` 第 10 节。

所以 `doFinalize()` 在 `verifyReadback()` 之后、`esp_ota_set_boot_partition()` 之前
多了一道 `scanPartitionTakeover()`：分块读那只 4 KB 窗口滚动扫，认三组 needle
（`meta_carve` / `pool_0`+`pool_1` / `cardid`+`storeSha256`），命中就

1. `esp_partition_erase_range(s_part, 0, 4096)` —— 让 ota_1 回到"空槽"
2. `s_result = RS_UNSAFE`
3. `sendVerdict(false)` —— 发送端收到 `BYE(1)`
4. `return false` —— **不设 `s_rebootAt`**，设备停在结果页，旧固件照常跑

判据设计上只认"组合"不认单词：单看 `pool_0` 有误伤风险，`meta_carve` 这种造出来的
词才是强特征。18 个镜像（17 个社区 + 自家 CapTalk/Launcher）实测只有 metapass 命中。

串口：`fwb` 末尾多了 `unsafe=<n>`，终态 `result=4`。

真机验证（2026-12-11，COM6/COM7，Cardputer `sel 4` → `go`）：

```
verdict blob=C6 bad
fwb armed=1 img=metapass-2.4.0-app.bin size=1126796 blk=276 sha=1/0 rc=0
    done=0 state=3 rx=1126796 result=4 unsafe=1
stat pl bad=0 try=0 valid=0 page=1 arm=1 rx=1126796/1126796
Cardputer: bye blob=C6 reason=1 / end st=4 done=276 final=0
```

`blk=276` + `sha=1/0` = 整包收完且读回一致；`result=4` + `done=0` + `page=1` =
拒绝切槽且没重启。随后把 CapTalk 写回 `0x1A0000`、`stat` 复见 `valid=1`。

### 10.1 顺带修掉的一个真 bug（`tools/make_restore_bin.py`）

回程票直接拿 base 的前 `0x20000`，**把 base 里 0xE000 那条 `seq=1` 的 otadata
记录也带上了**。而 `ota_1` 里往往躺着上一个用户固件（CapTalk），于是写 `0x0` 之后
bootloader 会去起 `ota_1` 而不是刚拼进 `app0` 的 Launcher —— 实测刷 2.2.3 的 full
回来的是 CapTalk 0.4.10。现在拼包时把 `0xE000`~`0x10000` 抹成 `FF`，
"写 `0x0` 回来的一定是 Launcher"才成立。

## 11. 2.2.7：HELLO 的 ACK 不能"秒回"（半双工撞车）

2.2.6 及以前，**1.3 MB 的固件无线刷不进去**，而且两边的日志都看不出问题：

```
接收端  fwb img=BookReader-Passport-0.1.0-app.bin size=1314976
        blk=0 wrms=0/0 aborts=1 done=0 state=4 result=3
发送端  end st=5 done=0 retx=0 final=-1 fail=hello timeout
```

`img=` 有值说明 HELLO 收到了、`esp_ota_begin` 也成功了；`blk=0` 说明一块数据都
没开始。也就是"握手的第二步断了"。

### 11.1 表面原因：预擦吃掉了 HELLO 窗口

`esp_ota_begin(part, imgSize)` 传了 image_size，IDF 会把整个镜像区**先擦掉**：

| 镜像 | 扇区数 | 预擦耗时 |
|---|---|---|
| CapTalk 1.18 MB | 288 | ≈5~6 s |
| BookReader 1.31 MB | 322 | ≈8~10 s |

这期间 cache 被禁、WiFi 停摆，ACK 一个都发不出去。而发送端 `MAX_HELLO_TRY=30`
只等 6 秒 —— 1.18 MB 刚好卡在边缘（所以以前"能用"），1.31 MB 必挂。

→ 把 `MAX_HELLO_TRY` 提到 80（16 秒）、`T_RX_STALL` 提到 25 秒。

### 11.2 真正的原因：ACK 撞在发送窗口里

改完窗口还是 `hello timeout`。加打印才看见接收端**一直在回 ACK**：

```
dbg ack blob=AA len=16 st=0 sent=1 up=1     ×40（连发 40 轮，全部"发出去了"）
```

而发送端一次都没收到。

ESP-NOW 是**半双工**：发送端把 HELLO（79 B）推进射频，接收端收到后几毫秒就回
ACK —— 两个发送窗口直接撞在一起，ACK 在那次发送里被吞。发送端于是重发 HELLO，
接收端再秒回 ACK，再撞……形成 100% 丢包的死循环。

**以前能过纯属巧合**：那时 ACK 被 5~6 秒的预擦拖着，发出来的时候发送端早已
进入两次 HELLO 之间的空闲期，正好收得到。**预擦反而是它的保护伞。**

所以"把预擦去掉"是个陷阱。试过 `esp_ota_begin(..., OTA_SIZE_UNKNOWN)` +
在 `otaWrite` 里每块自己擦一个扇区：ACK 变成秒回、不撞了，HELLO 也过了，
但每块多 7~10 ms 盲区，停等协议的节奏被拖垮 —— 实测稳定卡在 ~49%
（`retx=180` = 18 帧 × 10 次重试）报 `block timeout`。

**正确的组合是三条一起**：

| 改动 | 位置 |
|---|---|
| HELLO 窗口 6 s → 16 s | `fwb.h::MAX_HELLO_TRY` 30→80 |
| 断链判定 10 s → 25 s | `fwb.h::T_RX_STALL` |
| **HELLO 的 ACK 延迟 30 ms 再发** | `fwbsrv.cpp::onFrame`，判据 `blockOff == ACK_HELLO_MARK` |

数据块的 ACK **不能**延迟 —— 那是停等协议的节奏，延迟直接砍吞吐。

### 11.3 真机验收

```
CapTalk 0.4.10    1,179,216 B   done=288 retx=18 final=1   34 s
BookReader 0.1.0  1,314,976 B   done=322 retx=21 final=1   37 s
```
两次都是 `verdict ok` → 切槽 → `fwb 重启进入新固件` → 新固件正常跑。

⚠ 发送端配套升到 **AP-Flasher 1.1.2**（同样只改了 `MAX_HELLO_TRY`）。
2.2.7 + 1.1.1 组合刷 ≤1.1 MB 仍可用，1.3 MB 会超时。
