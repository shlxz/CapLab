# SD 卡放固件：`/apfw`、`/apfw-usb`、`/passport-restore`

Cardputer 的 SD 卡是这套东西唯一的「仓库」。这份文档回答三件事：
**卡上该长什么样、文件怎么进去、为什么不能用 USB 大容量存储直接拖。**

## 1. 卡上的三个目录

| 目录 | 内容 | 怎么用 |
|---|---|---|
| `/apfw` | **app 段，≤1.5 MB**（9 个社区固件 + 我们自己的 CapTalk 0.4.10） | Cardputer 上 AP-Flasher 选文件 → 确定，无线写进 Passport 的 `ota_1` |
| `/apfw-usb` | 只能 USB 的 8 个包（app 段 1.9–3.0 MB，或整包换了分区表） | 电脑 `esptool write_flash 0x0 <file>` |
| `/passport-restore` | `passlauncher-2.2.2-full.bin` 回程票 / `CapTalk-Passport-0.4.10-app.bin` / `FIRMWARE-NOTES.txt` | 写 `0x0` 一条命令回到「app0 = Launcher」 |

**为什么分两堆**：无线通道（`fwb` v1）只往 `ota_1` 写，那个槽就是 `0x180000` = 1.5 MB；
而且接收端 `esp_ota_begin` 只认**单个 app 镜像**（首字节 `0xE9`、`chip_id==5`、
`0x8000` 处不是 `AA 50`）。超了或整包，只能在电脑上整片写。

`FIRMWARE-NOTES.txt` 在 `/apfw` 和 `/passport-restore` 各放一份，内容相同 ——
将来卡片内容被改乱时，卡自己就带着说明书。

## 2. 文件怎么进去（`tools/sdfw` + `tools/sdnet.py`）

Cardputer **没有 USB 大容量存储**：Arduino-ESP32 2.0.17 不带 `USBMSC`，TinyUSB 的
描述符是编译期静态的，运行时加不了 MSC 接口。USB 只剩 `HWCDC`，而实测 CDC 一次只
吐出 256 字节，1.18 MB 要跑一个多小时（真机跑过）。

所以走 WiFi。临时固件 `tools/sdfw`（就是原来那个 `sdput`）：

```bash
# 1) 凭据从环境变量注入（不落仓库）
export WIFI_SSID='你家 SSID'; export WIFI_PASS='口令'
python -m platformio run -d tools/sdfw

# 2) 写进 Cardputer 的 ota 槽（0x170000），复位后它自己连 WiFi
esptool.py --chip esp32s3 -p COM7 -b 921600 write_flash 0x170000 \
    "$TEMP/sdfw-build/cardputer-adv/firmware.bin"

# 3) 读串口拿 IP（`SDNETREADY ip=192.168.31.80 port=8080`）
#    清单格式：本地路径|设备路径
python tools/sdnet.py -m temp/up_all.txt
python tools/sdnet.py --ls /apfw          # ls 只支持 /apfw；带参数版在 sdfw 源码里
python tools/sdnet.py --bye               # 让它重启（回到槽里那个固件）

# 4) 用完把 AP-Flasher 烧回 0x170000
esptool.py --chip esp32s3 -p COM7 -b 921600 write_flash 0x170000 \
    release/apflash-1.1.0/apflash-1.1.0-app.bin
```

实测速率 **约 400 KB/s**（SD 单块写是瓶颈），35 MB / 20 个文件 ≈ 90 秒，
每个文件都回 `sha=` 前 8 位，`tools/sdnet.py` 逐个比对，不一致就报错。

### 2.1 走 STA，不要走软 AP

一开始做的是软 AP（`SSID=PassportSD`），实测**不可用**，两条原因叠在一起：

1. Windows 会抢着连回**首选的家用 WiFi**（`netsh wlan connect` 回「成功」，
   两秒后一看还在原来的 SSID 上）；把家用配置改成 `connectionmode=manual` 能压住，
   但那是**把笔记本自己的网掐了** —— 边传文件边查资料就没了。
2. **打开 COM7 本身会复位设备**（pyserial 打开时 DTR 拉低 → S3 的 USB 串口复位）。
   AP 刚起来就被自己的串口搞断，DHCP 拿到 `192.168.4.2` 也 ping 不通。

改成「让 Cardputer 连家里 WiFi，笔记本不动」以后，两个问题一起消失：
笔记本保持 `192.168.31.208` 上网，Cardputer 拿 `192.168.31.x`，走局域网 TCP。

### 2.2 协议（`sdfw` 与 `tools/sdnet.py` 必须成对）

```
PC → "put <路径> <字节数> <sha256hex>\n"
dev → "rdy\n"
PC → 原始字节，每 32 KiB 等一个 '.'
dev → "ok <路径> <字节> <毫秒> sha=<前16位>\n"   或  "err <原因>\n"
PC → "bye\n" → dev 回 "bye\n" 并 ESP.restart()
```

**必须有窗口流控**。纯「PC 全速灌、设备边收边写 SD」实测只走到 **245 KB 就 `err io`**：
SD 单块写要十几毫秒，这段时间 CDC 的 RX 环填满就丢字节，而 Windows 串口侧 `write`
不会报错。

### 2.3 `FILE_WRITE` 是追加，不是覆盖

`SD.open(path, FILE_WRITE)` 在 Arduino SD 库里是 **append**。覆盖同名文件 =
**旧内容 + 新内容**拼在一起，而且 sha 校验还是"对"的（它算的是刚写进去的那段）。
表现极具欺骗性：上传成功、大小不对、旧内容还在。

`sdfw` 里现在先 `SD.exists() → SD.remove()` 再开文件。**改任何写 SD 的工具都要记住这条。**

### 2.4 别的坑

- 清单里路径只支持**一级目录**（`mkParents` 只建直接父目录）。
- `ls` 默认列 `/apfw`；`sdfw` 源码支持 `ls <dir>`。
- 打开串口就复位 → **串口读取和上传必须放在同一个进程**（`temp/upload_all.py` 就是这么写的），
  中途另开一次串口会把传到一半的 TCP 掐断。
- `esptool` 在这台 Cardputer 上 **stub 时好时坏**：`-b 460800` 报
  `Unable to verify flash chip connection`，换 `-b 921600` 或 `57600` 立刻成功；
  `--no-stub` 只能读、不能写（S3 ROM 回 `Operation or feature not supported`）。

## 3. 固件库怎么来的（`tools/build_sd_library.py`）

1. 扫仓库 release（GitHub API，直连会被 reset，走 `ghfast.top` 镜像）。
2. `tools/split_fw_app.py` 从 `*-full.bin` 里按分区表切出 app 段。
3. `tools/build_sd_library.py` 按**与 apflash / fwbsrv 完全相同的四道判据**分类，
   拷到 `release/community/`（该目录 `.gitignore`，不入库），并生成 `INDEX.md`
   （名称 / 版本 / 大小 / 来源仓库 / sha256 / 能不能无线刷）。

当前 17 个：**9 可无线**、**8 只能 USB**。判据不是"大小"一条，比如
`codex-companion-0.2.6-full.bin` 只有 1.66 MB 也进不了无线 —— 它是整包（`0x8000` 是分区表），
无线通道只认 app 镜像。

## 4. 回程票（`release/pl-2.2.2/passlauncher-2.2.2-full.bin`）

`tools/make_restore_bin.py` 拼的：前 `0x20000`（bootloader + 分区表 + phy_init + 空 otadata）
取自带同款布局的 `CapTalk-Passport-0.4.10-full.bin`，`0x20000` 起换成 Launcher app。

```
esptool.py --chip esp32c3 -p COM6 -b 460800 write_flash 0x0 passlauncher-2.2.2-full.bin
```

⚠ **任何 `CapTalk-Passport-*-full.bin` 自己都不是回程票**：它的 app 段就是 CapTalk，
写 `0x0` 会把 Launcher 顶掉（2026-12-10 实测踩过，回来是 `pl=0`）。

## 4.1 端到端验收脚本（`tools/wireless_e2e.py`）

```bash
python tools/wireless_e2e.py --list                                  # SD 上有什么
python tools/wireless_e2e.py --name pipboy-clock-0.6.1-app.bin       # 装一个
python tools/wireless_e2e.py --name CapTalk-Passport-0.4.10-app.bin  # 装回基线
```

它做的事就是本文第 5 节那套确定性时序（清 otadata + 擦 `ota_1` 头 → 等 `setup done`
→ `menu` → `arm` → `sel/go` → 比对 `final=1` 与 `result=1` → 等重启日志），
全部断言都落在**设备自己打印的字段**上，不靠 sleep 猜。
实测一次跑完 23.4 s。

## 5. 让设备"回到 Launcher"而不重刷（2026-12-11 新增，已实测）

第三方固件没有 `launcherLink`，切过去以后 `otadata` 留在 `ota_1`，之后每次复位都
绕过 Launcher（要 USB 才能回来）。**不用整片重刷**，只需要把 otadata 擦成空：

```python
open("temp/otadata_blank.bin","wb").write(b"\xff"*0x2000)
```
```
esptool.py --chip esp32c3 -p COM6 -b 460800 write_flash 0xE000 temp/otadata_blank.bin
```

两页都无效 → bootloader 回落到 `app0` = Launcher。实测：刷完 pipboy 时钟（第三方）后
一条命令就回到 `Passport Launcher v2.2.0 / boot note: bad=1 / setup done`，
`menu` 顺手把 `bad` 清零。

### 5.1 自动化时别跟启动屏抢时间（踩过两次）

`ota_1` 里只要有能启动的固件，Launcher 数完启动屏就切过去。想「停在菜单收一包」，
靠"打开串口后猛发 `menu`"是不稳的：命令挤在队列里会排队执行，而且 `bad` 到 6 以后
启动路径会变，时序完全不同。表现是 `arm` 回 `?`（已经在新固件里了）、
或者 `arm` / `fwb` 干脆没响应 —— 然后发送端白等 6 秒报 `hello timeout`。

**确定性的做法：先把 `ota_1` 的镜像头擦掉，让 Launcher 没东西可启动。**

```
esptool.py --chip esp32c3 -p COM6 -b 460800 write_flash \
    0xE000 temp/otadata_blank.bin \
    0x1A0000 temp/ff4k.bin          # 4 KiB 全 0xFF
```

之后 Launcher 一定停在启动屏/菜单，串口 `menu` → `arm` 必回 `recv armed`。
验收脚本因此不需要任何 sleep 猜测，只等 `setup done` 再发命令就行。
