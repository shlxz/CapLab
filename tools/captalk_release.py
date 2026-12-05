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
| `fn+s` | 设置页（组号 / 信道 / 昵称 / 语音时长 / 音量 / 清空历史） |

**两台设备必须同组（组号）同信道才能通。** 组号默认 427，
在设置页里改（十进制 1-9999）；信道默认 ch1。

昵称在设置页里设，对方收到你的消息时会显示这个名字而不是 `447F`。

## 说明

- 消息存在 NVS 里，重启不丢（脏数据静默 10 秒才落盘，省 NVS 寿命）。
- 发不出去的消息气泡左边有个 `!`；对方回来后会自己补发。
- 语音条 3 秒上限，G.711 μ-law 8kHz（24KB）。
- 尺寸：Flash {size} 字节 / RAM 约 100KB。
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
