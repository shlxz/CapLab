# Passport Launcher 2.2.2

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
  0x20000 passlauncher-2.2.2-app.bin \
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

sha256 `2d5349f0e12c01ecabeb8f532726faf5195df7c71c52a44030188a15921fd3b1`
