#!/usr/bin/env python3
"""CapTalk 出包：编译 → 产物 → README → 自检。

    python tools/captalk_release.py 0.1.0

产物（release/captalk-<ver>/）：
    captalk-<ver>-app.bin      写 0x10000，M5Launcher / SD 卡直接用

为什么不在这里出整片 -full.bin：
    整片要从 0x0 写，会覆盖 M5Launcher 和分区表，只适合 M5Burner 刷。
    那套镜像还得把词库（flash 0x500000）焊进去，跟 CapChat 上架时一样，
    等真的上架时再单独做（tools/capchat_release.py 就是那个模板）。

⚠️ 词库是前置条件：中文输入依赖 flash 0x500000 处的拼音词库。
   没刷过词库的设备刷完本固件只能打英文（聊天本身完全正常）。
   刷词库：python tools/flash_pydict.py
"""
import hashlib
import os
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
FW = os.path.join(ROOT, "firmware4")
BUILD = os.path.join(os.environ.get("TEMP", "/tmp"), "captalk-pio-build",
                     "cardputer-adv", "firmware.bin")


def read_version():
    with open(os.path.join(FW, "src", "cfg.h"), encoding="utf-8") as f:
        for line in f:
            if "FW_VERSION" in line and '"' in line:
                return line.split('"')[1]
    raise SystemExit("cfg.h 里找不到 FW_VERSION")


def build():
    print("[1/4] 编译 …")
    r = subprocess.run([sys.executable, "-m", "platformio", "run"], cwd=FW,
                       capture_output=True, text=True)
    if r.returncode != 0:
        print(r.stdout[-3000:])
        print(r.stderr[-2000:])
        raise SystemExit("编译失败")
    for line in r.stdout.splitlines():
        if "RAM:" in line or "Flash:" in line:
            print("      " + line.strip())


def main():
    ver = sys.argv[1] if len(sys.argv) > 1 else read_version()
    cfgver = read_version()
    if ver != cfgver:
        raise SystemExit(f"版本不一致：参数 {ver} vs cfg.h {cfgver}\n"
                         "出包前先递增 cfg.h::FW_VERSION")
    if not os.path.isfile(BUILD):
        raise SystemExit(f"找不到 {BUILD}")
    build()
    if not os.path.isfile(BUILD):
        raise SystemExit("编译产物不见了")

    out_dir = os.path.join(ROOT, "release", f"captalk-{ver}")
    os.makedirs(out_dir, exist_ok=True)
    dst = os.path.join(out_dir, f"captalk-{ver}-app.bin")
    shutil.copyfile(BUILD, dst)

    data = open(dst, "rb").read()
    md5 = hashlib.md5(data).hexdigest()
    ok_magic = data[0] == 0xE9                       # ESP32 app image magic
    size = len(data)
    # app0 是 0x10000..0x310000 = 3MB，留点余量
    ok_size = size < 0x300000

    print(f"[2/4] 产物 {os.path.basename(dst)}  {size} 字节")
    print(f"[3/4] 自检 magic=0x{data[0]:02X} {'OK' if ok_magic else 'FAIL'}，"
          f"大小 {'OK' if ok_size else '超出 3MB'}，md5={md5}")

    readme = f"""# CapTalk {ver}

Cardputer ADV 的 ESP-NOW 掌上聊天盒。不需要 WiFi、不需要路由器、不需要服务器，
两台设备同组就能互发文字和语音条。

## 刷写

### 用 M5Launcher（推荐，不动分区表）
把 `captalk-{ver}-app.bin` 放到 SD 卡任意目录，或用 Launcher 的 OTA 直链。
写偏移 **0x10000**。

### 用 esptool
```
esptool.py --chip esp32s3 -p COM7 -b 1500000 write_flash 0x10000 captalk-{ver}-app.bin
```

## 中文输入的前置条件

中文拼音词库烧在 flash **0x500000**（和 CapChat 共用一份，不在固件里）。
**刷过 CapChat 的设备已经有了，不用重复刷。**
没有词库时：聊天、语音、英文输入完全正常，只是切不到中文。

单独刷词库：`python tools/flash_pydict.py`

## 怎么用

| 键 | 作用 |
|---|---|
| 字母 | 直接输入；中文模式下组拼音 |
| `1-4` | 选候选（无拼音时是普通数字） |
| `TAB` | 候选翻页 |
| 空格 | 拼音上屏 / 英文空格 |
| `DEL` | 删拼音 / 退格 |
| `ENTER` | 发文字；输入框空着时**播放最后一条语音** |
| `fn+ENTER` | 录一条语音发出去 |
| `fn+空格` | 切中英 |
| `fn+1..8` | 快捷短语（在吗 / 马上到 / 听不清 / 等一下 / 收到 / 在哪 / 回去了 / 好） |
| `fn+u` / `fn+d` | 翻聊天历史 |
| `fn+0` | 上线 / 离线 |
| `fn+r` | **扫信道**（两台信道不一致时唯一的自救手段；再按一次取消） |
| `fn+s` | 设置页（组号 / 信道 / 昵称 / 语音时长 / 音量 / 清空历史） |

**两台设备必须同组（组号）同信道才能通。** 组号默认 427，
在设置页里改（十进制 1-9999）；信道默认 ch1。两台都是新刷的即可直接通。

### 连两台，四步

1. **两台都刷这个固件**（第二台同样写 0x10000）。
2. **对齐组号和信道**。都是新刷的就不用手动设——出厂默认 `g427 ch1`。
   改过的：`fn+s` → 组号 ENTER → 输入 → ENTER；信道按 ENTER 循环。
   也可以串口 `group 427` / `chan 1`。
3. **看状态栏**：左边圆点变绿、右边出现对方 ID 或昵称，就是看见了对方
   （BEACON 5 秒一发，最多等 5 秒）。
4. **发一条**：打字 → ENTER。

两台都插电脑时，一条命令就能验到底通没通：

```
python tools/link2.py                  # 自动找两个口
python tools/link2.py COM7 COM8
```

它会对齐组号/信道、等 BEACON、断言两边互相看见且 ID 吻合，再双向各发一条。
不通时会指出是「根本没看见对方」（信道/离线）还是「看见了发不过去」。

### 不通的四个原因

| 现象 | 原因 |
|---|---|
| 两边都 `peer none` | 信道不同（物理上收不到，`enow rx=0` 不动，最难查） |
| 一边有一边没有 | 有一台按过 `fn+0` 离线 |
| 看得到对方但消息不到 | 组号不同（收到就被过滤） |
| 偶尔丢一条 | 距离/遮挡，ESP-NOW 室内约 30 米 |

**实在对不上就按 `fn+r`**：设备会依次停在 ch1..13，每站主动喊一声 BEACON，
对方听到会立刻回应（限流 1 秒）。找到就自动切到那个信道；
如果发现的是**别组**的设备，会明确告诉你「ch5 有设备在 g555 · 组号不同」——
这比「发不出去」有信息量得多。

## 说明

- **离线也能写，且不怕关机**：没上线时按 ENTER 不算失败，消息存进发件箱（最多 16 条）
  当草稿，上线看到对方就自动补发。**草稿会存进 NVS**，关机/没电重启后照样在原地；
  想清干净就用设置页的「清空历史」（会把草稿一起清）。气泡左边的点表示状态：`.` 待发 / `o` 发送中 / `!` 失败。
- **屏幕上会教你怎么用**：历史为空时直接列出三个入口（打字 → ENTER / fn+ENTER 语音 / fn+r 扫信道），离线时最后一行变成「fn+0 上线就能发」。不用翻 README。
- **自动息屏**：30 秒没动就关背光（电池和烧屏都要顾），**任意键点亮**——
  不过那一下只负责点亮，不会顺手打出字来。收到消息会自己亮起来。
  `slp 0` 关掉、`slp 120` 放长、`bl 80` 调暗。
- **提示音**：收到消息会响一声（语音低一点、文字高一点）。串口 `snd 0` 关掉，
  NVS 记住，重启仍然关着。
- **语音只留最后一条**（24KB/条，这块板子没有 PSRAM）。气泡里 `>` 表示这条还能放，
  `-` 表示已被后来的语音顶掉。语音条 3 秒上限，G.711 μ-law 8kHz。
- 消息存在 NVS 里，重启不丢（脏数据静默 10 秒才落盘，省 NVS 寿命）。
- 尺寸：Flash {size} 字节 / RAM 约 100KB，空闲堆约 47KB。

## 调试命令（串口 115200）

| 命令 | 作用 |
|---|---|
| `stat` | 状态一览（含 `peer id/nick/ago`、`toast=`、`scan=`） |
| `ver` | 固件版本（验收脚本靠它确认烧的是不是这一版） |
| `slp <秒>` | 自动息屏秒数，0 = 永不熄屏（默认 30） |
| `bl <20-255>` | 背光亮度（默认 200） |
| `dim [0\|1]` | 立刻熄屏 / 点亮 |
| `reboot` | 真重启（持久化验收用，DTR 复位在 USB-CDC 上靠不住） |
| `outretry` | 把失败的草稿立刻重试（不用等 5/20 秒退避） |
| `disp` | 真实逻辑分辨率，必须 `w=240 h=135 ... OK` |
| `mbox` | 历史消息（从最新往回） |
| `send <文本>` / `big <n>` | 发一条 / 发 n 字节大消息 |
| `key <键>` / `keys <串>` / `in` / `iclr` | 注入按键 / 读清输入框 |
| `voice <秒>` / `vplay` | 录一条 / 放最后一条收到的语音 |
| `vfake` | 造一条"收到语音"，没第二台也能验语音条 |
| `bfake [组号]` | 注入假 BEACON，验「发现对端 / 识别别组」 |
| `self 1` | 自环（自己的帧塞回接收队列），单机测收发 |
| `snap` | 抓帧缓冲（配合 `tools/dev.py snap`） |

验收：`tools/test_captalk.py`（**87 项**）、`tools/stress_captalk.py`（灌 40~120 条）。
回归脚本每一项都是确定性的：只读命令在 USB CDC 丢响应/截断响应时会补读补发，
状态判断走 `stat` 字段而不是抓图里会过期的提示条。
"""
    with open(os.path.join(out_dir, "README.md"), "w", encoding="utf-8",
              newline="\n") as f:
        f.write(readme)

    print(f"[4/4] 输出目录 release/captalk-{ver}/")
    for fn in sorted(os.listdir(out_dir)):
        p = os.path.join(out_dir, fn)
        print(f"      {fn}  {os.path.getsize(p)} 字节")

    if not (ok_magic and ok_size):
        raise SystemExit("自检没过，别发布")
    print("\nOK")


if __name__ == "__main__":
    main()
