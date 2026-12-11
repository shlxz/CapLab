# Passport Launcher 2.2.3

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

**推荐整片写 `0x0`（bootloader + 分区表 + app0 一次到位）**。包里 otadata 已抹成
全 FF，复位后必定进 app0：

```
esptool.py --port COMx --chip esp32c3 -b 921600 write_flash \
  0x0 passlauncher-2.2.3-full.bin
```

只写 `0x20000` 的前提是**分区表已经是 Launcher 这一套**（`app0` `0x20000` /
`ota_1` `0x1A0000` / `spiffs` `0x320000`）。装过官方 AI Passport 固件之后分区表会变成
`factory@0x10000` / `pool_*` 布局，这时写 `0x20000` 等于写进人家 factory 的中间，
bootloader 根本不看那个地址 —— 见下面 2.2.3 那节。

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

## 2.2.3：拒绝"会改分区表"的镜像

MetaPass 2.4.0 是第一个踩到的。它是完全合法的 C3 app —— 无线写得进、读回 SHA 也对
——**但它跑起来之后会按自己的布局重写分区表**：

| | Launcher 这一套 | MetaPass 换成的 |
|---|---|---|
| app 槽 | `app0 0x20000`、`ota_1 0x1A0000` | `factory 0x10000`（1472 KB） |
| 数据 | `spiffs 0x320000` | `pool_0 0x180000`、`pool_1 0x360000`、`cardid`、`store` |
| otadata | `0xE000` | `0x7FE000` |

换完一复位，bootloader 从 `0x10000` 找 app —— 那里是空的，也没有第二个 app 槽可退，
于是 `bootloader_reset()` 无限复位：**屏上只剩背光，串口只有 ROM banner 在刷**
（`rst:0x3` 每轮一样，`Saved PC` 固定在 `0x403cxxxx` 的 bootloader 段里）。
而 Launcher 的镜像明明还完好地躺在 `0x20000`，bootloader 根本不看那个地址。

2.2.3 在**切槽之前**扫一遍镜像里的分区迁移特征：

| 判据 | 为什么 |
|---|---|
| `meta_carve` | 切分存储池的入口，正常固件不会有这个词 |
| `pool_0` 且 `pool_1` | 官方布局的一对存储池 |
| `cardid` 且 `storeSha256` | 官方布局的设备标识 + 分区表校验 |

命中就**不切槽**：擦掉刚写的那份（让 ota_1 显示为空槽）、回报 `BYE(1)`、
停在结果页显示「拒绝安装：它会重写分区表」，**旧固件照常跑，不重启**。

18 个社区/自研镜像实测：只有 `metapass-2.4.0-app.bin` 命中，其余 17 个（含
pipboy / CapTalk / codex / vibe）全为 0，零误报。

串口判据：`fwb` 末尾多了 `unsafe=<次数>`；终态 `result=4` 就是这个拒绝
（`done=0` = 没切槽、`page=1` = 还停在接收页）。

**这类固件要装只能 USB 整片写 `0x0`**，并且接受它独占设备 —— 装完想回来，
按 `release/pl-2.2.3/passlauncher-2.2.3-full.bin` 重刷 `0x0`。

## 串口命令

`ver` `stat` `cfg` `ui` `apps` `key up|down|ok [long]` `menu` `uninstall`
`bright 0-5` `dim 0-5` `auto 0-4` `theme 0-3` `factory` `part` `fwb` `arm`
`off` `launch` `boot` `reset` `ch 1-13` `reboot`

`key` 是给无物理按键时验收 UI 用的注入通道：一整条界面流程都可以纯串口走完。

sha256 `76922fee477cac5d4c0947bf3ba07f73fe74aaad81740a6e6ef46944c69fe8fc`
