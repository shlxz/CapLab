# Passport Launcher 2.2.7

AI Passport（ESP32-C3）上的独立启动器 / 无线刷机器。
**不依赖 CapTalk** —— 刷机时它自己在跑，不需要进任何聊天固件的菜单。

2.0 起它是一套「基底」：启动屏 + 列表骨架 + 设置/分区/固件管理，
对标 M5Launcher 的操作手感（没有 SD、没有 WiFi、只有三颗键的等价物）。

## 它和 CapTalk 的分工

| 槽 | 内容 | 谁写 |
|---|---|---|
| `app0` / `ota_0` `0x20000` | **Launcher**（本包） | 只由 USB 写一次 |
| `ota_1` `0x1A0000` | 用户固件（CapTalk 等） | Launcher 无线写 |

上电流程：启动屏（品牌 + 已装固件 + 倒计时条）→ 无操作就切 `ota_1`；
按任意键留在 Launcher。用户固件启动时把 otadata 指回 `ota_0`，
所以**任何复位都会先经过 Launcher**。连续 6 次「切过去没报到」停止自动启动，
启动屏按任意键或串口 `menu` 清零。

## 首次部署（USB 一次）

```
esptool.py --port COMx --chip esp32c3 -b 460800 write_flash \
  0x20000 passlauncher-2.2.7-app.bin \
  0x1A0000 <目标 Passport 固件>-app.bin
```

## 按键（三颗：上 / 下 / 确定）

| 场景 | 上 / 下 | 确定 |
|---|---|---|
| 启动屏 | — | 进入 Launcher（任意键都行）|
| 列表页 | 移动（长按连发）| 进入 / 执行 |
| 设置页 | 移动 | 进入编辑 |
| 设置·编辑态 | 改值 | 完成 |
| 确认框 | 取消 | 执行 |
| 接收页 | — | 取消接收（会先弹确认框）|
| 关于页 | — | 返回（长按清失败计数）|

## 无线接收（2.x 的核心功能）

首页「无线接收」进去即武装（窗口 600 s），Cardputer 上的 AP-Flasher 发过来就行。
接收页会显示：文件名 / 进度条 / `KB/s` / 剩余秒；写完先做 `esp_ota_end` 与读回 1.2 MB
算 SHA-256 对拍，通过了才切槽，然后自己重启进新固件。

## 设置项（存 NVS `plset`，断电不丢）

亮度 6 档 / 自动熄屏 0·10·20·30·60·120 s / 自动启动 0·3·6·10·15 s /
信道 1–13 / 主题色 青·蓝·橙·紫 / 清除失败计数 / 恢复默认。

## 串口命令

`ver` `stat` `cfg` `ui` `apps` `key up|down|ok [long]` `menu` `uninstall`
`bright 0-5` `dim 0-5` `auto 0-4` `theme 0-3` `factory` `part` `fwb` `arm`
`off` `launch` `boot` `reset` `ch 1-13` `reboot`

`key` 是给无物理按键时验收 UI 用的注入通道：一整条界面流程都可以纯串口走完。

sha256 `33c62248efa713645620993a1693efeea8b42e07e4bfa5e7469f77cb15f39147`

## 2.2.7：把"大一点的固件也能无线刷"这件事修好

2.2.6 及以前有个隐蔽的时序问题：`esp_ota_begin(part, imgSize)` 会先把整个镜像区
擦掉，1.18 MB 要 5~6 秒、1.31 MB 要 8~10 秒，这期间 cache 停、WiFi 停摆，
HELLO 的 ACK 根本发不出去。发送端那时只等 6 秒（`MAX_HELLO_TRY=30`）——
所以 1.18 MB 刚好卡在边缘"能过"，1.31 MB 必挂，而两边日志都"正常"：

```
接收端：fwb img=BookReader-... size=1314976 blk=0 aborts=1 result=3
发送端：end st=5 done=0 retx=0 final=-1 fail=hello timeout
```

2.2.7 一起改了三处：

| 改动 | 位置 | 说明 |
|---|---|---|
| HELLO 窗口 6 s → 16 s | `fwb.h::MAX_HELLO_TRY` 30→80 | 覆盖 1.5 MB 槽满时的预擦 |
| 断链判定 10 s → 25 s | `fwb.h::T_RX_STALL` | 别在预擦期间把传输判死 |
| **HELLO 的 ACK 延后 30 ms 再发** | `fwbsrv.cpp::onFrame` | 见下 |

第三条是真正的原因。ESP-NOW 是半双工：发送端刚把 HELLO 推进射频，我们收到后
几毫秒就回 ACK，两个发送窗口直接撞在一起，ACK 被吞。于是发送端重发 HELLO、
我们再立刻回 ACK、再撞——100% 丢包的死循环。实测连发 40 轮 ACK 全是
`sent=1 up=1`、对端一次都没收到。

以前"能过"纯属巧合：那时 ACK 被预擦拖了 5~6 秒才发，发送端早已进入两次
HELLO 之间的空闲期，正好收得到。**预擦本身反而是它的保护伞**，所以修的时候
不能只把预擦去掉（试过 `OTA_SIZE_UNKNOWN` + 每块自己擦扇区：ACK 秒回、
不撞了，但每块多 7~10 ms 盲区，稳定卡在 49% 报 `block timeout`）。
正确答案是"保留预擦 + ACK 延迟"。

真机实测（COM6 / COM7，Cardputer `sel` → `go`）：

```
CapTalk 0.4.10   1,179,216 B   done=288 retx=18 final=1   34 s
BookReader 0.1.0 1,314,976 B   done=322 retx=21 final=1   37 s
```

两次都是 `verdict ok` → 切槽 → 重启进新固件。

⚠ 配套：发送端（AP-Flasher）也必须升到 **1.1.2**，否则它 6 秒就放弃 HELLO。
2.2.7 与 1.1.1 组合刷 ≤1.1 MB 仍然可用，1.3 MB 会报 `hello timeout`。
