# 发布包

按版本分目录。每个目录里有两个 bin（用途不同，**不能互换**）+ 上架材料。

| 版本 | 目录 | 内容 |
|---|---|---|
| **2.0.1**（最新） | [`2.0.1/`](2.0.1/README.md) | 2.0.0 + 全路径回归修出的 5 个问题（恢复出厂误触、NFC 无反馈、toast 遮挡等） |
| 2.0.0 | [`2.0.0/`](2.0.0/README.md) | Unit 工具箱：九格桌面（射频 / NFC / 环境 / 红外 / 测距 / 仪表盘 / 设置 / 诊断） |
| 1.5.1 | [`1.5.1/`](1.5.1/README.md) | 只做 sub-GHz + NFC 两件事，已验证稳定，保留 |

## 两个 bin 的区别（每个版本都一样）

| 文件 | 烧录地址 | 给谁 |
|---|---|---|
| `CapLab-<版本>-app.bin` | `0x10000` | **M5Launcher**：拷进 FAT32 SD 卡 → Launcher → `SD` → `Install` |
| `CapLab-<版本>-full.bin` | `0x0` | **M5Burner / WebBurner**：整片镜像（bootloader + 分区表 + otadata + app） |

别把 `app.bin` 传给 M5Burner —— 它从 `0x0` 写整片，收到 app-only 会报
`Invalid image block, can't boot`。反过来 Launcher 装 `full.bin` 也能认（它会自己拆
app 段），只是多绕一层。

## 重新出包

```bash
cd firmware2 && python -m platformio run             # 先确认能编过
cd .. && python tools/release.py 2.0.1               # 两个 bin + 分文件 + SHA256SUMS
python tools/make_cover.py 2.0.1                     # 1600x900 封面（真机截图合成）
```

出包前记得先递增 `firmware2/src/cfg.h` 的 `FW_VERSION`。

`release.py` 会自动做四段静态校验（bootloader 头 / 分区表魔数 / otadata 段长 / app 头）
并核对 app 段与 `app.bin` 字节一致，任何一项不对就返回非 0。
