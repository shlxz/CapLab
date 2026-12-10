# Passport Launcher —— 独立于 CapTalk 的启动器 / 无线刷机器

> 目标：Passport 的"接收固件"能力**不再依赖 CapTalk**。
> 原来它长在 captalk 里，要刷机先得有一份能跑的 captalk、再从它的设置页进接收态；
> 一旦设备里装的是别的固件（官方 OEM、或者 captalk 被刷坏），就只能插线。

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
| 无按键验证 | Launcher 的三键菜单尚未用真人按键跑过（串口 `arm`/`launch` 已验） |

## 6. 部署

```
# 首次（USB 一次）：launcher → app0，目标固件 → ota_1
esptool.py --port COMx --chip esp32c3 -b 460800 write_flash \
  0x20000 release/pl-<ver>/passlauncher-<ver>-app.bin \
  0x1A0000  release/captalk-passport-<ver>/CapTalk-Passport-<ver>-app.bin
```

之后：Cardputer 上的 AP-Flasher 选 bin → 发 → Passport **自己**在 Launcher 里收、
校验、切槽、重启进新固件。全程不碰电脑、不需要 captalk 参与。
