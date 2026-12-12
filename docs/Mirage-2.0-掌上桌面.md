# Mirage 2.0 — 掌上桌面（方向修正）

> 上一版（v1，已出包 `release/mirage-0.1.0/`）做的是**像素搬运**：把桌面上一块
> 240×96 的区域 1:1 搬进屏。链路完全通了（CRC 逐字节对上、7/7 验收通过），
> 但形态不对 —— 240×96 只占 2880×1920 桌面的 **1/86**，字虽然原生锐利，
> 却只能看见一个角，谈不上"内容完整"。

## 一句话说清改了什么

**不搬像素，改搬文字。** 云端把窗口里的文字取出来，端上按 240 宽重新排版。
一屏 **140 个汉字**（20 字 × 7 行），能滚动读完一整篇。

## 四种形态的实测对比

| 形态 | 字高 | 一屏能看到 | 结论 |
|---|---|---|---|
| 整屏缩放（2880→240） | 1.5 px | 整个桌面 | 全糊，不可读 |
| 整窗缩放（1453→240） | 2–3 px | 一个窗口 | 只能看轮廓 |
| 1:1 挖窗（v1 已实现） | 12–20 px 原生 | 桌面的 1/86 | 锐利，但看不全 |
| **文字重排（v2）** | **12 px 点阵** | **140 汉字，可滚动** | **完整且可读** |

## 四项地基验证（2026-12-13 全部实测过）

### 1. 窗口枚举 — 纯 Win32，可行
`EnumWindows` + `GetWindowTextW` 拿到 9 个可见窗口，中文标题正常：
`JJ象棋` / `WorkBuddy` / `tools - 文件资源管理器` / `C:\Windows\system32\cmd.exe` …

### 2. 文本提取 — 只有 UIA 能用，MSAA 全军覆没

这是本方案最要紧的一条，我按"逐项证伪"的方式试了三遍：

| 接口 | WorkBuddy(Electron) | 资源管理器 | Windows Terminal | 结论 |
|---|---|---|---|---|
| `WM_GETTEXT` 递归 | 0 行 | 0 行 | 0 行 | 全废（都是 DirectUI/自绘） |
| MSAA `IAccessible` | 0 行 | 0 行 | 0 行 | 全废（无障碍树是空的） |
| **UIA `AutomationElement`** | **197 段** | **342 段** | 15 段 | **可用** |

UIA 拿到的确实是正文，不是控件名：
```
发现应用 / 助理 BETA / 最近 / 制作jojo替身随机抽选器 / 9小时前 / 极客电脑价格事件盯梢
```

实现要点（`tools/mirage_uia.py`）：
- 纯 ctypes 直调 COM，**不装 comtypes/pywin32**（pip 源里也没有）
- `CoCreateInstance(CLSID_CUIAutomation)` → `ElementFromHandle(6)` → `FindAll(6)`
- **带自校准**：先用「元素 Name 必须等于窗口标题」验 vtable 索引，通过了才继续
- VARIANT 在 x64 下是 **24 字节**（不是 16），少算会偶发读到垃圾
- 取文本只用 `GetCurrentPropertyValue(UIA_NamePropertyId=30005)` +
  `ControlType∈{Text 50020, Document 50025}`，**不用 TextPattern**
  （`GetCurrentPattern` 传 IID 那一步实测拿不到指针，见"未解"）

### 3. 字库 — 12px GB2312，159 KB
- 12×12 点阵，每字 12 行 × 2 字节 = 24 B
- GB2312 汉字区 0xB0–0xF7 × 0xA1–0xFE，共 6768 槽 = **162,432 B**
- 索引：`(qu-0xB0)*94 + (wei-0xA1)`，端上查表 O(1)
- flash 现状 1.09 MB / 3 MB，加 159 KB 无压力
- 生成器 `tools/make_hzk.py`（PIL + simsun.ttc，阈值 108）

### 4. 排版效果 — 已出图
`temp/text_layout.png`：WorkBuddy 的 2770 字按 240 宽重排，
一行 20 个汉字、7 行一屏，**中文清晰可辨，无重叠无切边**。

## 架构

```
云端 Mirage Agent (Python, 无第三方依赖)
├─ windows()  EnumWindows + UIA → [{title, cls, pid, rect, lines[]}]
├─ files()    os.scandir / 文本读取 → 目录项、文件正文
├─ term()     本地 shell 执行 → 字符输出
└─ pixels()   GDI BitBlt → PAL16 + deflate（缩略图 / 取不到文本时兜底）
        │  TCP 2324，UTF-8 行协议 + 二进制载荷
        ▼
端上 Mirage Shell (ESP32-S3)
├─ HOME     磁贴：窗口 / 文件 / 终端 / 缩略
├─ 窗口页   清单 → 选中 → 阅读页（12px 字库渲染，可滚动）
├─ 文件页   目录列表 → 文本文件阅读页
├─ 终端页   字符网格（CloudTerm 底子）
└─ 缩略页   桌面小图（v1 的像素链路）
```

## 带宽账（为什么这次反而不需要费劲压缩）

一屏 140 汉字 = UTF-8 约 420 B；一个窗口 2770 字 ≈ 8 KB（**翻 19 屏才传一次**）。
v1 的 PAL16 + deflate 每帧 2 KB、10 fps 要 20 KB/s，而文本模式一次翻页 0.4 KB。
**文本比像素省一个数量级。**

## 端上内存账

| 项 | 字节 |
|---|---|
| 字库（在 flash 里，mmap 读，不占 RAM） | 0 |
| 当前页文本缓冲（140 字 × 3B 余量） | 512 |
| 行索引（7 行 × 偏移） | 56 |
| 像素兜底缓冲（v1 保留） | 19,200 |
| **合计新增** | **< 1 KB** |

v1 实测 heap free 240 KB，这套加进去毫无压力。

## 协议草案（v2 新增命令）

```
→ win                     列出窗口
← WIN <n>
← W <id> <pid> <w>x<h> <title...>
→ txt <id>                取该窗口文本
← TXT <id> <lines> <chars> <total_bytes>
← {UTF-8 正文，按 \n 分行}
→ cat <path>              取文件
→ ls <path>               列目录
→ sh <cmd>                执行命令
```

文本载荷**不做压缩**：一页 420 B，压了反而增加解码开销和 tinfl 栈风险。

## 实现分期

| 期 | 内容 | 判据 |
|---|---|---|
| P2 | 字库嵌入 + 文本渲染 + 阅读页（可滚动） | 屏上能显示云端发来的一段中文，翻页正常 |
| P3 | 窗口清单页 + 选中进入阅读 | 列出 9 个真窗口，点进去出正文 |
| P4 | 文件页 + 终端页 | 能浏览真目录、跑真命令 |
| P5 | 缩略页（接 v1 像素链路） | 小地图能定位 |

## 未解 / 已知限制

- **TextPattern 拿不到**：`GetCurrentPattern(10014, IID_IUIAutomationTextPattern)`
  返回 `hr=0` 但输出指针为空。可行方向：改用索引 14 的 `GetCurrentPatternAs`
  或核对 IID。目前用 ControlType 过滤已够用，暂不阻塞。
- **顺序不完美**：碎片节点会混入菜单项（「编辑()」「窗口()」），靠
  `reflow()` 合并短片段 + 丢弃单字母快捷键缓解，仍不如原生阅读器。
- **纯 ASCII 按全宽渲染**：字库没有半宽字形，`WorkBuddy` 会变成
  `W o r k B u d d y` 拉宽成 20 字。后续可补一张 6×12 ASCII 表。
- **取不到文本的窗口**（游戏、纯图片、画布类）只能退回像素视图（v1 链路）。
