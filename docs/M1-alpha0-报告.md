# M1 alpha0 交付报告 —— CapLab 2.0 内核

> 版本：`2.0.0-alpha0`
> 工程：`firmware2/`（与 `firmware/` 1.5.1 并存，互不影响）
> 设备：Cardputer ADV，COM7，USB VID:PID `303A:1001`
> 日期：2026-11-29
> 验收方式：串口协议 + `tools/dev.py snap` 直读屏幕帧缓冲（不靠拍照）

---

## 1. 交付内容

| 模块 | 文件 | 状态 |
|---|---|---|
| App 框架契约 | `core/app.h` | ✅ 函数指针表，无虚函数、无动态分配 |
| App 注册表 + 导航栈 | `core/registry.cpp` | ✅ 深度 4 的栈，`open/back/goHome` |
| 页面外壳（状态条/提示条） | `core/chrome.*` | ✅ 标题、电量、CC/NFC、语言徽标统一 |
| 设置持久化 | `core/settings.*` | ✅ NVS `app` 命名空间，与 1.5.1 同键 |
| Grove 端口 HAL | `hal/grove_port.*` | ✅ **I2C/GPIO 成对切换**，M0 的坑焊死在接口里 |
| 桌面 | `apps/a_home.cpp` | ✅ 3×3，8 App + 1 预留格 |
| 设置页 | `apps/a_settings.cpp` | ✅ 亮度/音量/语言/TX/息屏/恢复出厂 |
| 诊断页 | `apps/a_diag.cpp` | ✅ 实时 I2C 扫描 + Unit 识别 + 电量/内存/运行时间 |
| 占位页 | `apps/a_stub.cpp` | ✅ RF/NFC/ENV/IR/TOF/DASH 明确标"alpha1 接入" |
| 主循环 + 串口协议 | `main.cpp` | ✅ help/stat/snap/ui/open/sel/key/lang/bright/i2c/fonts/reboot |
| 1.5.1 驱动 | `legacy/{cc1101_cap,capture,nfc_reader}.*` | ✅ 原样拷贝，未改一行 |
| 双语文案 | `i18n.h`（X-macro 单表） | ✅ 扩到 190 条，`static_assert` 校验两表等长 |

---

## 2. 实测数据

### 2.1 编译产物

| 项 | 值 |
|---|---|
| Flash | 1,333,689 B / 3,145,728 B（42.4%） |
| RAM（静态） | 29,032 B / 327,680 B（8.9%） |
| 编译耗时 | 全量 ~74 s，增量 ~40 s（含烧录） |

### 2.2 运行状态

| 项 | 实测 |
|---|---|
| 启动 | `[boot] CapLab 2.0.0-alpha0 lang=zh` → `READY` |
| 空闲 heap | 285,020 B；抓过一次 `snap` 后 184,740 B（snap 复用 100 KB RLE 缓冲，非泄漏） |
| 50 次「进设置 → 返回」 | heap **184,740 → 184,740，零下降** |
| 语言切换 | `lang en/zh` 立即生效，状态条徽标 `中`/`EN` 同步 |
| 语言持久化 | 写 NVS `app/en`，重启后保持 |

### 2.3 导航行为（逐条打点）

| 操作 | 期望 | 实测 |
|---|---|---|
| 禁用格（NFC）按 ENTER | 停在桌面并提示 | `depth=1 app=0` ✅ |
| 设置格按 ENTER | 进设置 | `depth=2 app=7` ✅ |
| DEL | 回桌面 | `depth=1` ✅ |
| H | 开帮助浮层，**不改变栈** | `help=1 depth=1` ✅ |
| 帮助态按 DEL | 只关浮层，不返回上一屏 | `help=0 depth=1` ✅ |
| `; . , /` | 上下左右移动（0→1→2→5→4） | ✅ |

### 2.4 总线与 Unit（Grove，SDA=2/SCL=1）

```
I2C n=2 44 70        ← 插着 ENV III：0x44 SHT30 + 0x70 QMP6988
```

诊断页显示 `0x44 SHT30 温湿度` / `0x70 QMP6988 气压`，1.5 s 自动重扫，热插拔即刻反映。

### 2.5 字体度量（排版依据，串口 `fonts`）

`cn10 h=10 w=10 | cn12 h=12 w=12 | cn16 h=16 | Font0 h=8`

→ 格子 30 px 高、单行标题取 `y+9` 正好垂直居中。

---

## 3. 三个必须记住的坑

### 3.1 Grove 在 `Wire`，内部总线在 `Wire1`（**直接踩中**）

第一版 HAL 用 `Wire1.begin(2,1)`，扫描结果竟是 `0x18 / 0x34 / 0x69` —— 音频 codec、键盘、IMU 三个**机身内部器件**。
原因：M5Unified 已把 `Wire1`（I2C_NUM_1）绑到内部引脚 8/9，再 `Wire1.begin(2,1)` 不会重新分配，只是沿用旧引脚。
→ **外部 Grove 必须走 `Wire`（I2C_NUM_0）**，改完立刻扫到 `0x44/0x70`。
排查特征：明明插了 Unit，却扫出一堆机身地址。

### 3.2 `T()` 宏与 M5GFX 的模板参数同名

`#define T(id)` 撞上 `LGFXBase.hpp` 里 `template<typename T>` 的参数名。
**必须让 `<M5Cardputer.h>` 先于 `i18n.h` 被包含**，否则一堆
`macro "T" passed 3 arguments` 的诡异报错。已在 `chrome.cpp` / `settings.cpp` 修正并留注释。

### 3.3 30 px 格子放不下两行字

初版标题 + 副标题双行，实测副标题总被下边框切掉半行（`cn10` 行高 10，但 `drawString` 的 top 起点比字形略高）。
**改成单行标题、副标题移到状态条中间**：既没有截字风险，也让选中格的说明更醒目。
这条已固化在 `a_home.cpp` 的注释里。

---

## 4. 与 1.5.1 的关系（可随时回退）

- `firmware/` 完全没动，`release/CapLab-1.5.1-app.bin` 仍可原样烧回 0x10000。
- 烧录 alpha0：`cd firmware2 && python -m platformio run -t upload --upload-port COM7`
- 回刷 1.5.1：`cd firmware && python -m platformio run -t upload --upload-port COM7`
- 两者共用 NVS 命名空间 `app` 的 `band/tx/en`，来回刷不会丢语言与频段设置。

---

## 5. 遗留问题（非阻塞）

| 项 | 现象 | 判定 |
|---|---|---|
| **Cap CC1101 / NFC 未检测到** | alpha0 `cc=0 ver=0x00 nfc=0` | **回刷 1.5.1 同样是 `cc=0 ver=0x00`** → 不是新代码问题，是 Cap 板当前没有正常供电/接触（用户在换 Unit 时可能碰松了 EXT 排针）。需重新插紧 Cap 后复测。 |
| QMP6988 气压读数 | 未实现 | alpha1 用 `M5Unit-ENV`，M3 对拍手机天气 |
| 400 kHz | 未测 | alpha1 接 Hub 后单独回归 |

---

## 6. alpha1 计划（下一步）

1. **RF 迁移**：把 `main.cpp` 的 `drawCapture / drawScan / sweepStep / 采集自动收工` 搬进 `apps/a_rf.cpp`，`enabled=true`。
2. **NFC 迁移**：`drawNfc / drawLib / drawEmu / cloneStep / emuFeedback` → `apps/a_nfc.cpp`。
3. **ENV 接入**：`Wire` + SHT30 手写读数（已验证可行）+ `M5Unit-ENV` 跑 QMP6988。
4. 串口协议补 `capture/scan/nfc/emu` 子命令，保持与 1.5.1 脚本兼容。
5. 出 `2.0.0-alpha1`，跑 §11 前 6 条回归。
