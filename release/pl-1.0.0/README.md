# Passport Launcher 1.0.0

AI Passport（ESP32-C3）上的独立启动器 / 无线刷机器。
**不依赖 CapTalk** —— 刷机时它自己在跑，不需要进任何聊天固件的菜单。

## 它和 CapTalk 的分工

| 槽 | 内容 | 谁写 |
|---|---|---|
| `app0` / `ota_0` `0x20000` | **Launcher**（本包） | 只由 USB 写一次 |
| `ota_1` `0x1A0000` | 用户固件（CapTalk 等） | Launcher 无线写 |

上电流程：Launcher 起 → 6 秒倒计时（可按键取消）→ 切 `ota_1` 启动用户固件；
用户固件启动时把 otadata 指回 `ota_0`，所以**任何复位都会先经过 Launcher**。
连续 3 次「切过去没报到」就停止自动启动，停在菜单等你重刷。

## 首次部署（USB 一次）

```
esptool.py --port COMx --chip esp32c3 -b 460800 write_flash \
  0x20000 passlauncher-1.0.0-app.bin \
  0x1A0000 <目标 Passport 固件>-app.bin
```
然后 `write_flash 0xE000` 不需要动：Launcher 起来会自己接管。

## 按键

| 键 | 菜单页 | 接收页 | 信息页 |
|---|---|---|---|
| 上 / 下 | 移动 | — | — |
| 确定 | 执行 | 取消接收 | 返回（长按清失败计数）|

## 串口命令

`ver` `stat` `part` `fwb` `arm` `off` `launch` `boot` `reset` `ch <1-13>` `reboot`

sha256 `371e8900542dc526363c01ae5e64507720081c99f00b1de11cbc84809e5d94ad`
