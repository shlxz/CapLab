# CloudTerm —— Cardputer ADV 口袋云终端

把 Cardputer 当成一台 40×6 字符的远程终端：云端跑真 shell（或 LLM 假终端），
设备只负责显示字符和发按键。**不是 VNC**（240×135 无 PSRAM 跑图形桌面是自虐），
是能真敲命令的串口终端 WiFi 版。

## 现状（2026-12-12）

| 项 | 状态 |
|---|---|
| 固件 | `firmware9/`，**v0.1.1**（当前基线），已编译通过（1.34MB app / 54KB RAM） |
| 出包 | `release/cloudterm-0.1.1/`（当前）/ `0.1.0/`（可回退）：app.bin（Launcher 装）+ full.bin（整片烧） |
| 中继服务 | `tools/cloudterm_server.py`，纯标准库；**Windows 双击 `tools/cloudterm_start.bat` 一键起**（打印本机 IP，token=testtoken） |
| 自测 | `tools/cloudterm_selftest.py`，16/16 PASS（ANSI 渲染 + 真 TCP 闭环） |
| 真机 | **已验**（2026-12-12，COM7，10/10 PASS + 截图眼见为实，见下） |

## 架构

```
Cardputer (S3)                 中继服务 (PC / 云服务器)           shell
┌──────────────┐   TCP 2323   ┌──────────────────────────┐
│ 40×6 字符屏  │ ← FRAME ─── │ Screen (VT100 → 字符网格) │ ← PTY/管道 → bash/cmd
│ 键盘 → KEY   │ ── KEY ───→ │ ShellProc / FakeShell     │
└──────────────┘              └──────────────────────────┘
```

关键取舍：**设备端不解析 ANSI**。服务端把 `\x1b[2J`、`\x1b[H`、`\x1b[K`、
CR/LF/TAB、全角宽度全吃掉，只发 UTF-8 纯文本帧（每行 ≤40 半角格，≤6 行）。
这样设备端零解析负担，2KB 接收缓冲足够，不需要 PSRAM。

协议（行头 + 长度前缀，二进制安全）：

| 方向 | 报文 |
|---|---|
| 设备→服务 | `HELLO <token>\n` / `KEY <len>\n<bytes>` / `PING\n` / `BYE\n` |
| 服务→设备 | `OK <cols> <rows>\n` / `FRAME <len>\n<text>` / `PONG\n` / `ERR <msg>\n` |

## 跑起来

**1. 起中继（在 PC 或云服务器上）**

```bash
# Windows（本机）
python tools/cloudterm_server.py --token mysecret

# Linux 云服务器
python3 tools/cloudterm_server.py --token mysecret --shell /bin/bash

# 带 LLM 假终端（/fake 切换）
python tools/cloudterm_server.py --token mysecret \
  --fake-url https://api.deepseek.com/v1/chat/completions --fake-key sk-xxx

# 远程操控 WorkBuddy：设备每行输入当 prompt 发给本机 codebuddy 无头 CLI
python tools/cloudterm_server.py --token mysecret --wb
```

Windows 双击 `tools/cloudterm_start.bat` 默认就是 `--wb` 模式。

Windows 上 `cmd.exe` 走管道模式，中文输出是 GBK，屏上会显示乱码/问号——
这是 Windows 控制台编码问题，不是协议 bug；Linux 服务器无此问题。

### --wb 模式：用 Cardputer 远程操控 WorkBuddy

设备端敲一行字（≤800 字符）当 prompt，中继转给本机 `codebuddy -p ... --output-format text -y`
无头 CLI 执行，结果回传到 40×6 屏滚动显示。`/real` 切回真 shell，`/fake` 切假终端，`/help` 看帮助。
单个任务最多跑 180 秒（`--wb-timeout` 可调），忙时再发会提示等待。

**首次配置（一次性）**：在自己开的 PowerShell 里跑 `codebuddy`，选信任目录 → `Log in via Chinese Site`
登录一次，凭据落在 `~/.codebuddy`。之后无头 CLI 复用它。

三个已踩过的坑（`tools/cloudterm_wb.py` 已修好）：
1. **PATH**：codebuddy 装在 WorkBuddy 内置 Node 目录（`~/.workbuddy/binaries/node/versions/*/`），
   不在系统 PATH。用户级 PATH 已加；脚本用 `shutil.which` 找。
2. **.cmd 不能直接 CreateProcess**：Windows 上 `codebuddy` 是批处理，Python `subprocess`
   直接调会 `WinError 2`。改为调同目录 `node.exe` + JS 入口 `bin/codebuddy`。
3. **环境变量污染**：WorkBuddy 会话注入 `CODEBUDDY_*`（如 `DISABLE_LOCAL_STORAGE=1`），
   子进程继承后读不到用户自己的登录态，报 `Authentication required`。
   `_clean_env()` 启动前剥掉这些变量。

验收：`python tools/cloudterm_wb.py "只回复四个字：桥接成功"`（本地）、
`python tools/cloudterm_accept_wb.py`（真机，需 PC 2.4G 热点已开）。

真机端到端已 10/10 通过（2026-12-12）：设备发 `reply exactly: CT_MARK_77`，
屏上依次出现 `[wb #1] 收到: …`、`CT_MARK_77`、`[wb #1] 完成 34.6s`。
注意抓屏要等回答帧（约 30 秒），"收到"回显帧会先到，别抓早了。

**2. 烧固件 / 配 WiFi**

```bash
python -m platformio run -d firmware9 -t upload --upload-port COM7
# 或用 M5Launcher 装 release/cloudterm-0.1.0/CloudTerm-0.1.0-app.bin
```

串口配网（键盘打 20 位密码是自虐，照 CapChat 的老规矩走串口）：

```
wifi scan
wifi psk <ssid> <password>
wifi connect
host 192.168.31.79 2323       # 中继服务地址
token mysecret
```

**3. 用**

普通键进本地输入行，回车发出。云端回显直接上屏。

| 按键 | 作用 |
|---|---|
| `fn + c` | Ctrl-C（中断远端命令） |
| `fn + d` | Ctrl-D（EOF） |
| `fn + z` | Ctrl-Z（暂停） |
| `fn + l` | Ctrl-L（清远端屏） |
| `fn + ; . , /` | 翻屏（上/下/一页） |
| `fn + 空格` | 中英切换（需 SD 拼音词库，没有就只能英文） |
| `fn + w` | 配网页 |

输入行本地命令：`/wifi` `/conn` `/dis` `/clear` `/help`。
其它 `/` 开头命令直接转发云端，包括 `/fake`（切 LLM 假终端）和 `/real`（切回真 shell）。

## 串口命令（验收用）

```
stat                          看版本/WiFi/中继状态/帧数/错误
key <text>                    注入一行命令（不必真按键）
ch <c> / fn <c> / ent / del   注入按键
host <ip> <port> / token <t>  配中继
conn / dis                    连 / 断
wifi ...                      同 CapChat（scan/psk/open/forget/connect）
ui term|wifi / snap / reboot / kbdlog
```

预期启动链：

```
[boot] CloudTerm 0.1.0 heap=...
READY
CT relay=1 connected=1 host=... frames=N err=-
RLY ok host=... port=2323
```

## 真机验收记录（2026-12-12，COM7）

装机走 M5Launcher：M5Burner 整片刷 M5Launcher → `CloudTerm-0.1.0-app.bin`
放 SD 卡根目录 → Launcher 里 Install。**不要直接 esptool 写 app0 / 整片擦除**，
会踩 otadata 指向旧槽 + NVS 分区大小不符的坑（详见当日工作日志）。

`tools/cloudterm_accept.py` 一把跑完 10 项，全 PASS：版本、写 WiFi、触发连接、
拿 IP、设中继、设 token、relay 连上、发命令、收帧、截图帧。
`tools/cloudterm_snap.py` 抓屏还原 PNG，屏幕上实打实显示：

```
CT ONLINE 192.168.137.1:2323
C:\...\Cardputer-adv插件>echo CT_MARK_42
CT_MARK_42
C:\...\Cardputer-adv插件>
```

**网络注意**：家里 XLZ（小米 BE6500）开了无线客户端隔离，PC 与设备都是
无线时二层互不可见（ping 不通、ARP 无条目、SYN 到不了 PC）。解法是用
**PC 移动热点**，且必须把热点频段固定成 **2.4GHz**——"任何可用频率"会选
5GHz，而 Cardputer 的 ESP32-S3 只认 2.4G，设备扫都扫不到。
配好热点后 PC=`192.168.137.1`、设备=`192.168.137.5`，中继监听 `0.0.0.0:2323`。

`wifi psk` 串口命令用空格切参数，**SSID 不能带空格**（hotspot 名改掉空格）。

### v0.1.1 断线假死修复（同日装机验证）

0.1.0 有个日常致命 bug：中继没起时，relay 每 5 秒退避会调阻塞式
`WiFiClient::connect()`，3 秒超时期间把整个主循环（键盘+串口）堵死——
设备断线后按一下 enter 就像死机。验收时中继一直开着所以没暴露。
修法：`setTimeout(3000)` → `250ms`，正常局域网连接几十毫秒内完成不受影响。
真机验证：0.1.1 断线状态连敲 8 次 `stat`，**8/8 全响应**（修复前必假死）。

装机通过 M5Launcher 的 **USB 大容量存储模式**（Launcher 里的 USB 选项）：
设备挂给 PC 当 U 盘 → 把 `CloudTerm-0.1.1-app.bin` 放进 `D:/downloads/` →
安全弹出 → Launcher 里 Install，不用拔卡。0.1.0 那份留着可回退。

## 已知边界

- 40×6 网格，长命令会折行；这是屏幕物理上限，不是 bug。
- `fn + a-z` 全映射成 Ctrl-A..Ctrl-Z，远端想输入大写字母得用 Shift（键盘 Fn 已被占用）。
- 中继是明文 TCP + token，适合内网；公网用请套 SSH 隧道 / VPN，别裸奔。
- 断线后 5 秒退避重连；握手 8 秒超时。
- Windows 中继 GBK 乱码见上文；真机验收建议连 Linux 中继。
- 版本号铁律：改源码先递增 `firmware9/src/cfg.h::FW_VERSION` 再出包。
