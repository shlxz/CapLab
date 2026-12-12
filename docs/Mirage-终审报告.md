# Mirage 终审报告（独立审计 · 代码/协议/一致性）

- 审计对象：`firmware10/`（0.1.1 固件）+ `tools/`（云端与验收）+ `docs/Mirage-审计报告.md`（对上一轮的复核）
- 方式：通读源码 + 交叉核对两端逐位约定 + 离线可执行断言 + 固件编译（`pio run`，未 upload）
- 环境限制：**未碰 COM7、未动 2324**；跑了 `mirage_selftest.py`（自建 2325）、UIA 自校准、`Source` 在线程内的真实调用、`build_lut/quantize/pack4/encode_frame/fit/reflow` 的离线断言、`hzk12.bin` 与 SimSun 的字模逐位比对
- 本文只说亲眼看到/实测到的东西；标「推断」的是无法在本机复现的判断

---

## 1. 结论摘要

| 级别 | 条数 | 摘要 |
|---|---|---|
| 高危 | 2 | `build_lut()` 用 int16 存平方距离 → 溢出 → 高对比画面量化全错（实测「白底文档」100% 像素错、颜色反相）；`CTP_TEXT` 的 ControlTypeId 写错（50025=Custom，本意 50007=ListItem）→ 桌面/资源管理器的文本全被丢弃 |
| 中危 | 5 | `Capturer()/build_lut()` 在 `try` 之外（上一轮 H4 只修一半）；`TEXT` 坏头不吞 payload（M9 只修了 `DISP` 一侧）；`relay` 只发 PING 不校验 PONG，半开连接不自愈；`disconnect()/fail()` 不清 `s_skipLine`，重连吞掉首个 `OK`（多花 11 秒）；`UnpackJob` 单例了但 `src` 缓冲仍被复用（M10 残留：脏帧/白跑，非内存破坏） |
| 轻微 | 8 | toast 每 2 ms 全量重绘；单行文本 "PIX"/"HOME" 可劫持模式；`fn+字母` 永远发不出去（云端 `^A..^Z` 是死代码）；`snap` 阻塞串口 1.4 s；`KEY n` 无上限；`handleLine` 用前缀匹配 `"OK"`；注释/文档里的尺寸与字节数系统性写错；死代码若干 |

一句话：**协议与位序这一层是干净的（第 5 节全部实测通过），坏的是 PC 侧两处数值/枚举错误和几处"修了一半"的生命周期问题。**

---

## 2. 高危

### H-1　`build_lut()` 的 int16 溢出：调色板一旦跨明暗，量化结果就是「反相/乱码」

- **位置**：`tools/mirage_server.py:171-179`（`v = np.arange(32, dtype=np.int16)*8`；`pal` 全程 int16：`:168`、`:216`、`:444`；`d = ((grid[:,None,:] - pal[None,:,:]) ** 2).sum(-1)`）
- **机理**：numpy 对 int16 求平方**保持 int16 并静默回绕**（实测 `np.int16(200)**2 == -25536`）。通道差 ≥ 182 时 `d ≥ 33124` 绕成负数，`argmin` 于是挑到"最不像"的颜色。因为 `grid` 覆盖 0/8/…/248，**只要调色板里有任意一个通道值 ≤ 66 或 ≥ 182，LUT 就有错**；`sum` 是 int64 累加，回绕后的值照旧参与比较，不会自愈。
- **可复现**（实测，未改代码，纯离线调真实函数）：
  ```python
  img = 白底(255) + 黑字行(0) 的 240x96 视口
  pal = pal_from_image(img)        # → 通道范围 0..255
  a = quantize(img, build_lut(pal))          # 服务端现状
  b = quantize(img, build_lut(pal.astype(np.int32)))  # 只改 dtype
  (a != b).mean() == 1.00
  白底(255,255,255) → 服务端 idx 6 → 实际颜色 [64,64,64]
  黑字(0,0,0)       → 服务端 idx 10 → 实际颜色 [191,191,191]
  ```
  即「白纸黑字」在屏上是**灰底浅字（反相）**，且只剩 2 个色阶。用 `FALLBACK_PAL`（0..255）时 85.3% 的键最近色判错；用 `view.cpp` 那套灰阶调色板时，白色键落到 idx 3（51,51,51）。暗底白字同理反相：白 → `[40,40,50]`，底 → `[200,205,215]`（实测）。
- **为什么此前没被发现**：`pal_from_image()` 先把画面 BOX 缩到 64×27（`mirage_server.py:212`），细笔画的白字被平均成中灰，**本机暗色桌面的调色板实测只在 105..160**（我抓了一帧真实数据：`[123,135,142] [110,126,135] …`，此时 int16 与 int32 的 LUT 完全一致）。所以"暗色主题 + 细字"这条路径侥幸正确；一旦视口里出现大面积浅色（白底文档/网页/浅色主题资源管理器）或纯黑区域，立刻崩。验收只比 CRC（`mirage_accept.py:262`，端上==云端），**永远抓不到这类"自己错但两边一致"的问题**。
- **最小修法**（一行）：`build_lut` 入口 `pal = pal.astype(np.int32)`（或 `grid` 用 int32/float32）。

### H-2　`CTP_TEXT` 用错 ControlTypeId：ListItem 的文本被整类丢掉

- **位置**：`tools/mirage_source.py:169` `CTP_TEXT = (50020, 50025)`，过滤点 `:180`；同样的元组还抄了一份在 `tools/make_hzk.py:171`
- **实测**：50007 的 `LocalizedControlType == '列表项目'`（ListItem），50008='列表'，50033='窗格'，50037='标题栏'——**50025 是 Custom，不是 ListItem**。本机实测 `Program Manager`（桌面）有 65 个元素、其中 **64 个 ct=50007 且都有名字**（'桌面'、'此电脑'、'回收站'、'XLZ'、'控制面板'…），全被这个过滤丢掉，`window_lines()` 返回 `[标题, "(该窗口没有可读文字，只能用像素视图)"]`（`mirage_source.py:190-192`）。
- **后果**：`ui win` → 选中资源管理器/桌面 → 回车，**永远只有一句"取不到文字"**，哪怕 UIA 明明读到了 64 条。要把"窗口正文"当主路径用（`docs/Mirage-2.0-实施报告.md:78-81` 已经把可靠主路径改成"文件阅读"），这条必须先修。
- **未验证的部分（推断）**：记事本/Word 的正文一般在 Edit(50004)/Document(50030) 且 Name 常为空（真文本要 TextPattern，`实施报告:86` 也记录取不到），所以仅改这个元组也未必能让所有应用可读；但**"ListItem 被整类丢弃"是已验证的事实**。
- **最小修法**：`CTP_TEXT = (50020, 50007)`；并可加"过滤后为空就退回不过滤的名字列表"（与 `mirage_uia.py:135-160` 的 `texts()` 同义），否则"取不到"与"没取到"无法区分。

---

## 3. 中危

### M-1　`Capturer()` / `build_lut()` 仍在 `try` 之外（上一轮 H4 只修了一半）
- **位置**：`tools/mirage_server.py:685-686`（鉴权通过后建 cap/LUT），`:691` 才 `try:`，`:731` `finally:`
- **触发**：`Capturer()` 内部 `GetDC(0)` 失败（**GDI 句柄耗尽正是它自己会抛的场景**）、`build_lut` 抛 `MemoryError`
- **后果**：异常逃出 `run()`，`finally` 不执行 → 该会话的 socket 与 `Source`（含 COM）不回收，只由 `_run_session` 打一行日志（`:788-792`）。设备 3 秒退避重连 → 每 3 秒再漏一个。上一轮报告写的"H4 已修"只覆盖了正常退出与循环内异常。
- **修法**：把 `try:` 提前到 `c.settimeout(1.0)` 之后（`:667`），或把 cap/LUT 的创建放进 `try` 开头。

### M-2　`TEXT` 头非法时不吞 payload（M9 只对 `DISP` 做了重同步）
- **位置**：`firmware10/src/net/relay.cpp:201-208`（解析失败或 `len > 65535` 直接 `return`）；对照组 `:167-183`（`DISP` 解析出 `len` 就进 `s_drop` 吞掉）
- **触发**：服务端/中间件发出畸形 `TEXT` 头（例如 `TEXT x 100`、`TEXT 6 300000`）
- **后果**：这 `len` 字节正文被当成行命令解析，`s_rx` 一直是 `RX_LINE`，**2 秒 payload 超时兜底（`:237`）永远不触发** → 永久错位到 TCP 断开，屏幕冻住但心跳照通。这正是 M9 描述的病，只是没修全。
- **修法**：`TEXT` 分支按 `DISP` 的写法，能解析出 `len` 就 `s_drop = len` 并进 `RX_PAYLOAD`。

### M-3　只发 PING 不校验 PONG：半开连接不自愈
- **位置**：`firmware10/src/net/relay.cpp:343-346`（12 秒发一次 PING，`s_lastPing = now`）；`:229` 收到 PONG 也只是重置同一个时间戳；全仓没有"多久没 PONG 就 fail"的判断
- **触发**：WiFi 掉线/AP 漫游后 TCP 没有立刻报错（手机/掌机离开覆盖区最常见）
- **后果**：`connected()`（`:118`）只反映本地 socket 状态，`relay::loop` 里唯一的存活判断是 `:337` 的握手超时（只在 state 1）。于是可以长时间"连着但一帧不来"，状态条还是绿的。**推断**：arduino-esp32 的 `WiFiClient::connected()` 能发现 FIN，但发现不了静默丢包。
- **修法**：`pongAt` 单独记，`now - pongAt > 30000` 就 `fail("pong timeout")`。

### M-4　`disconnect()` / `fail()` 不清 `s_skipLine`：重连后首个 `OK` 被吞
- **位置**：`firmware10/src/net/relay.cpp:130-138`（清 `s_rx/s_lineLen/s_payloadNeed/s_drop`，**没清 `s_skipLine`**）、`:140-148`（`fail()` 干脆一个都不清），而 `:244` 的重同步会把 `s_skipLine` 置 true
- **触发**：payload 卡住 2 秒（`：237-245`）之后连接又断 → `fail()` → 3 秒后重连 → 服务端发 `OK 240 96\n`，被 `:252-258` 的 `if (!s_skipLine)` 跳过 → 设备等 8 秒判 `hello timeout`（`:337`）→ 再退避 3 秒 → 第三次才连上。一次故障多花 11 秒，串口里只有一行 `RLY err=hello timeout`，很难归因。
- **修法**：`disconnect()`/`fail()` 里 `s_skipLine = false; s_payloadLen = 0; s_payloadAt = 0;`。

### M-5　`UnpackJob` 单例了，但解压任务读的 `src` 仍是被复用的 `s_payload`
- **位置**：`firmware10/src/view/view.cpp:45-53`（单例 + busy，这部分确实修好了）、`:67-86`（超时后 `state=-3` 返回，任务继续跑）、`firmware10/src/net/relay.cpp:272`（同一块 `s_payload` 继续被下一包写）
- **后果**：500 ms 超时后的那次解压会读到"半新半旧"的字节，写进 `s_raw` 的是垃圾帧（`state=-3` 所以不贴出去，`s_raw` 也不越界，`outCap=11552` 有界）；随后每一帧在 busy 期间被 `:68` 丢掉。**不是内存破坏，是"偶发脏帧 + 几百毫秒掉帧"**；上一轮 M10 报告说"已修，只丢一帧"不够准确——单例只解决了"写到已复用的栈"，没解决"读已复用的输入"。
- **修法**：`handleLine` 里给 `DISP` 载荷做双缓冲（两份 `s_payload` 轮换），或超时直接 `vTaskDelete(s_task)` 硬等。

---

## 4. 轻微

| # | 位置 | 问题 |
|---|---|---|
| L-1 | `firmware10/src/ui.cpp:131-136` + `main.cpp:412` | `drawToast` 每轮主循环都调（`delay(2)` → 500 次/秒），toast 存活的 2.2 秒里每次都 `fillRect(240x15)+drawString`，白烧 SPI/CPU，且像素视口下沿 15 行被反复重写（视觉上是闪烁）。加 `if (now - lastDraw < 40) return;` 即可。 |
| L-2 | `firmware10/src/app.cpp:88-92` | 单行文本 `"PIX"`/`"HOME"` 直接改模式。开一个内容恰好是 `PIX` 的 txt 会让设备切进像素页，而服务端 `pix_on` 仍是 False（`mirage_server.py:567` 只由命令改）→ 屏上是旧列表、按键却打到云端。建议删掉这条分支（服务端 `HOME` 本来就故意不回 TEXT，见 `:565-567`）。 |
| L-3 | `firmware10/src/main.cpp:109-127` | `fn` 分支末尾无条件 `return`，所以 `fn+字母` 永远到不了 `sendKey`；而服务端 `mirage_server.py:402-407` 认真实现了 `0x01..0x1A → Ctrl-A..Z`。**这条能力在协议里存在、端上不可达**。要么让 `fn+字母` 发 `^A..^Z`，要么删掉服务端那段。 |
| L-4 | `firmware10/src/main.cpp:209-221` | `snapDump` 用 `Serial.printf` 打 61 行 × 262 字符 ≈ 16 KB，115200 下 ≈ 1.4 秒阻塞主循环（`pumpRx` 停摆），期间服务端可能触发 0.5 s 流控、`send_all` 5 秒超时。验收专用可接受，但要写进注释。 |
| L-5 | `tools/mirage_server.py:581-590` | `KEY <n>` 的 `n` 没有上限，`while len(rest) < n: return` 会一直等、`self.buf` 一直涨。只有通过鉴权的设备能触发，属于加固项。 |
| L-6 | `firmware10/src/net/relay.cpp:159` | `strncmp(line,"OK",2)` 会把 `OKLAHOMA` 也当握手成功（服务端目前不发这种行）。同样 `:510` 的 `startswith("ACK")` 亦然。 |
| L-7 | 多处注释 | 尺寸/字节数**系统性写错**，见第 4.1 节；`hzk.h:22` 的"6768 槽"、`app.h:21` 的"最大 8KB"、`relay.h:49` 的"自动补 `\r`"、`relay.cpp:152` 的"6144 留了两倍余量"、`view.cpp:182` 的注释反而是对的。 |
| L-8 | 死代码 | `main.cpp:33` `s_lastAckAt`、`:96` `PAN`、`:333` `s_wasUp`、`:172` `s_kbdLog`（只翻转不打印）、`app.cpp:352-353` `setMode/modeName`、`mirage_source.py:155` `wins_at`（改完不再过期后只写不读）、`tools/mirage_content.py`（全仓无人 import）。 |

### 4.1 注释与文档里的数字，和代码对不上（"12032"是错的）

真实值是 **`IDX = 240×96/2 = 11520`，`RAW = 32+11520 = 11552`**（`cfg.h:28-30` 的表达式算出来就是 11552，`mirage_server.py:245` 也是 11552，协议两端**实际一致**）。但写着 12000/12032 的有：

- `firmware10/src/cfg.h:28-30`（注释 12000 / 12032）、`src/view/view.h:6-7`（"raw 12032 B / 合计 19.7 KB"，实际 11552 / 18.8 KB）
- `docs/Mirage-审计报告.md` 全篇（第 5 节第 8 条、M11 的"12032B"、第 3 节 M10 都写 12032），其中"第 5 节第 9 条"说 `view.cpp` 注释写 11552 而"实际是 RAW_BYTES=12032"——**这句本身是错的**：代码是 11552，注释才是对的。这说明上一轮报告没算过 `240×96/2`。
- 同类：`240x100` 出现在 `cfg.h:4`、`main.cpp:3`、`relay.h:4`、`ui.cpp:72`、`ui.h:4`、`view.h:6`、`platformio.ini:3`、`mirage_server.py:8-9`（P1 报告本身已说明视口高从 100 改 96，注释没跟着改）
- `docs/Mirage-2.0-实施报告.md:25` 写"字库占 159 KB"，实际 `hzk12.bin` 是 **196,272 B（191.7 KB）**
- `hzk.h:7-8` 写"共 8178 槽"✔，但 `:22` 的函数注释写"总槽数（6768）"

---

## 5. 与上一轮审计报告的出入（重点）

| 上一轮条目 | 报告声称 | 我在代码里看到的 | 判定 |
|---|---|---|---|
| H1 字库只覆盖汉字区 | 已修（扩到 0xA1–0xF7） | `hzk.cpp:33` 下界 0xA1、`make_hzk.py:50-51` 循环 `0xA1..0xF7 × 0xA1..0xFE`、`hzk12.bin` 196272 B = 8178×24 | **真修了**（我逐位比对了 '中/文/件/和/，' 5 个字形，与 SimSun 12px@108 完全一致） |
| H2 长文本整页丢 + 超时死锁 | 已修 | `RX_MAX=24576`、`s_text[24576]`、`s_off[1400]`、`main.cpp:387` 调 `app::loop`、`send_text` 23000 截断 | **真修了**（实测 1320 行/23877B 的正文被打断点截断，端上不会卡死） |
| H3 UIA 元素泄漏 | 已修 | `mirage_source.py:176-189` 先取列表、`finally` 全量 release | **真修了** |
| H4 鉴权前置 + try/finally | 已修（第二轮） | `Capturer/build_lut` 确实挪到鉴权后（`mirage_server.py:685-686`），但**在 `try` 之外**（`:691` 才 try） | **只修一半** → 见 M-1 |
| H5 双实例抢端口 + 共写状态文件 | 已修 | `:759-768` 独立 `SO_EXCLUSIVEADDRUSE` 探测、状态文件 `mirage_state-<port>.json` 带 pid | **真修了**（残留：探测 socket 关闭到 `bind` 之间仍有竞态窗口，概率极低） |
| H6 HOME 磁贴用 s_rows 当边界 | 已修 | `app.cpp:277-292` 改成 `±2 / ±1 / <4`，`listMax` 只给列表用 | **真修了** |
| M1 缩放不居中 | 已修 | `main.cpp:68-71` 先用旧 `s_zoom` 算 `cx/cy` 再赋值 | 真修了 |
| M2 列表 19/20 格 + `fit` 吃 `/` | 已修 | `app.cpp:133` `maxW=cfg::W`；`mirage_source.py:41-43` 带 `/` 时钉末格（实测 `.workbuddy-key-fal…/` 20 格、`isDir=True`） | 真修了 |
| M3 toast uint16 | 已修 | `ui.cpp:14` uint32 | 真修了 |
| M4 窗口 3 秒自动刷新 | 已修 | `mirage_source.py:153-156` 只在 `refresh`/首次枚举 | 真修了 |
| M5 回桌面不停推 | 已修 | `app.cpp:253` 补了 `sendLine("HOME")` | 真修了 |
| M6 `dis` 无效 | 已修 | `main.cpp:36/237/385` 的 `s_userHold` 三处齐全 | 真修了 |
| M7 VIEW 无上限 | 已修 | `mirage_server.py:500-503`（z 1..4、w≤1920、h≤1080）、`main.cpp:282-284` | 真修了 |
| M8 非阻塞 sendall | 已修 | `send_all` 全覆盖（`grep '\.sendall('` 只剩 selftest 里模拟端的用法），`mirage_server.py:466-488` select 重试 | 真修了 |
| M9 RX 无重同步 | 已修 | DISP 一侧修了（`:167-183`）；**TEXT 一侧没修**（`:201-208` 仍直接 return） | **只修一半** → 见 M-2 |
| M10 解压超时悬空任务 | 已修 | 单例 + busy 修了（`view.cpp:45-53`）；**输入缓冲复用没修** | **只修一半** → 见 M-5 |
| M11 RX_MAX < 最坏 deflate | 已修 | 24576 vs 最坏 ≈11600（我实测高熵随机图 11552→10593 B） | 真修了，但报告里的 12032 数字是错的 |
| M12 rows 失效 + 裸换行 | 已修 | `_flat()` 在 `fit`/`reflow` 都过一遍；端上 `s_rows != rows` 打日志（`app.cpp:80-81`） | 真修了（`cat()` 不走 `_flat`，但 `splitlines()` 已吃掉所有换行，实测 1320 行无内嵌 `\n`） |
| L1–L9、L12 | 已修 | 逐条核过，均在代码里（例如 `hzk.cpp:67` 的 `if (!s[1]) break;`、`app.cpp:46` 的 `cap<=0`、`mirage_server.py:248` 的 `-11`、`:774` 的 token 打码、`mirage_accept.py:240-253` 的 seq 对齐） | 真修了 |
| 报告第 5 节第 8/9 条 | "RAW=12032"、"注释里的 11552 是错的" | 代码两端都是 11552；注释是对的 | **报告结论错**，见 4.1 |

另外两点关于"报告本身"的观察：

1. **所有行号均已失效**。报告引用的 `relay.cpp:187-188`、`mirage_server.py:436/579/619`、`app.cpp:264` 等，在 0.1.1 的源码里都已不在原处（文件被重排过）。用这份报告做后续定位会浪费时间；本报告的引用才是当前的。
2. 报告说"6 高危/12 中危/12 轻微已逐条修完、`mirage_accept 7/7`、`selftest 10/10`"——`selftest` 我复跑确认 **10/10 PASS**；但 `selftest` **只校验长度/CRC/流控，完全没校验"量化结果与画面是否相符"**，所以 H-1 这类"两边一致地错"它测不出来，`accept` 的 A7 同理。

---

## 6. 确认无误的关键点（我实测/逐行核对过，不用再怀疑）

1. **4bpp nibble 顺序**：`pack4` `(idx[:,0::2]<<4)|idx[:,1::2]`（`mirage_server.py:197-203`）↔ `blitRibbon` `pal[b>>4]` 先出、`pal[b&0x0F]` 后出（`view.cpp:98-102`）。实测 `[[1,2,3,4]] → 0x1234`。
2. **调色板字节序**：`struct.pack("<16H")`（`:182-185`）↔ 端上 `(uint16_t*)s_raw` 直接索引 + `pushImage` 前后 `setSwapBytes(true/false)`（`view.cpp:89-90,110-112`）。语义自洽，且未污染 `fillRect/drawString`。
3. **裸 deflate**：`compressobj(1, DEFLATED, -11)`（`:248`、`:626`）。我实测：`zlib.decompressobj(-11)` 能解、`eof=True`、`unused_data` 为空；`zlib.decompress`（按带头解析）报 `Error -3`。端上 `tinfl` 不带 `PARSE_ZLIB_HEADER`（`view.cpp:57-59`）与之匹配。
4. **LUT 键序**：用"所有通道差 <182"的无溢出色板比对 32768 个键，**0 处不同**——键序（`r<<10|g<<5|b` ↔ `meshgrid(ij)` 展平）是对的；H-1 纯粹是 dtype 溢出，不是排序错。
5. **GB2312 索引 + 字模位序**：`hzk.cpp:28-37` `(hi-0xA1)*94+(lo-0xA1)` ↔ `make_hzk.py:50-58` 的 `qu` 外层/`wei` 内层，逐位 `1<<(11-x)` 写高字节在前 ↔ `hzk.cpp:41-47` 的 `(g[2r]<<8|g[2r+1]) & (1<<(11-c))`。我把 `hzk12.bin` 的 '中/文/件/和/，' 与 SimSun 12px 渲染逐像素比了一遍，**5/5 完全一致**；空槽 736 个（非法码位）。
6. **字库大小/槽数**：196,272 B = 8178×24 = 87×94×24，`hzk::begin()` 的下限校验（`hzk.cpp:22`）与 `slots()` 一致。
7. **raw 长度两端一致**：11552（32+11520）；`view::onDisp` 要求 `got == RAW_BYTES`（`view.cpp:169`），服务端 `raw_len` 也 11552（实测），CRC 覆盖范围相同（`view.cpp:184` ↔ `mirage_server.py:648`）。
8. **CRC32 算法**：多项式 `0xEDB88320`、初值/末值全 1（`view.cpp:32-39`）≡ `zlib.crc32`；`snap` 按同一覆盖范围校验（`mirage_snap.py:104-106`）。
9. **`ls()` 行号 ↔ `entries`**：`lines[0]` 是 cwd 标题、`lines[1+i]` 是 `entries[i]`（`mirage_source.py:221-230`）↔ 端上 `lineIndex(i)=i-1` 且 `s_sel<=0` 不进（`app.cpp:63,220`）。实测 133 行、maxlen 20、长目录名的 `/` 保留。
10. **`reflow`/`_flat` 的换行消毒**：实测 `reflow(["a\nb","c\rd","e\tf"])` 结果中无 `\n/\r`；`fit("name\r\nwith\ttab") → "name with tab"`。
11. **`hzk::draw` 的边界**：`if (x+CELL > x0+maxW)` 在绘制前判（`hzk.cpp:59`），20 格恰好铺满 240px（`x+12*20` 不再触发）；三条脚注实测 19 格，不会折到屏外（上一轮 L2 确实修好了）。
12. **长度上限链**：`send_text` 23000 < 端上 `RX_MAX` 24576 < 协议头 `len≤65535` 的检查（`relay.cpp:172,205`），三处自洽；`TEXT` 末尾补 `\0` 有 `s_payloadCap` 保护（`relay.cpp:276`）。
13. **内存账**：固件编译实测 **RAM 86,392 / 327,680（26.4%）、Flash 1,290,789 / 3,145,728（41%）**；`s_raw` 11552 + `s_strip` 7680 静态 + `s_payload` 24576 堆 + 20 KB 解压任务栈，无 PSRAM 下可行（`view.cpp:211-221` 失败有诊断并死循环提示）。
14. **并发**：单会话内"收包 / 推帧 / 回命令"全在同一线程（`mirage_server.py:692-730`），`TEXT` 与 `DISP` 不会交错写同一 socket；上一轮"11. 并发"的结论成立。
15. **验收/自检可跑**：`python tools/mirage_selftest.py` **10/10 PASS**（T5 raw 11552、T6 ACK 续推、T9 去重 1.2s 只推 2 帧）；`python -m platformio run -d firmware10 -e cardputer-adv` **SUCCESS**；全部 `tools/mirage_*.py` 通过 `py_compile`；UIA vtable 自校准 7/7 OK；`Source` 在 worker 线程里 `windows/ls/window_lines` 均正常返回（0.045 s），**STA 无消息泵在本机没出问题**（推断风险，不列为问题）。

---

## 7. 建议的修改顺序（都不改协议）

1. `build_lut` 改 int32（H-1，一行）→ 立刻重新看一遍 `--probe --out` 的 `-pal16.png`，比对原图。
2. `CTP_TEXT = (50020, 50007)` + 空结果回退到"不过滤的名字列表"（H-2）。
3. `run()` 的 `try` 提前到建 cap 之前（M-1）；`TEXT` 坏头照 `DISP` 吞包（M-2）。
4. `disconnect()/fail()` 清 `s_skipLine/s_payloadLen`（M-4）；加 PONG 超时（M-3）。
5. 把 4.1 节那批数字改正（12000/12032→11520/11552、240x100→240x96、159KB→192KB、6768→8178），并给 `docs/Mirage-审计报告.md` 加一条"行号已失效、以本报告为准"的头注。
6. 可选：`UnpackJob` 双缓冲（M-5）、toast 节流（L-1）、`fn+字母`→`^A..^Z`（L-3）。

---

## 8. 总评

**协议层可以交付，PC 侧的量化与文本过滤还不能。** 两端逐字节/逐位的约定（nibble、调色板、GB2312 索引、字模位序、裸 deflate、CRC、长度上限）我用可执行断言全部核对通过，固件也编译干净、内存账守得住——这部分"哑屏 + 云端算完"的拆法是成立的。

但两个硬伤决定了它现在只是"演示品"：**`build_lut()` 的 int16 溢出会让任何跨明暗的画面（白底文档、浅色资源管理器、纯黑终端）量化错误甚至反相**，而验收只比 CRC，两边一致地错永远测不出来；**`CTP_TEXT` 的枚举写错让桌面/资源管理器的窗口文本被整类丢弃**，"掌上桌面"的窗口正文这条主路径对最常见的几个窗口直接不可用。这两处都是几行代码的事，修完必须补两类新验收：**(a) 用 Python 侧"正确 LUT"当基线，比对 `quantize` 结果（而不是只比 CRC）；(b) `window_lines()` 必须断言"取到的行数 > 0 且不含兜底提示"**——否则下一轮还会是"报告全绿、屏上全错"。

---

## 9. 修复状态（0.1.2，终审后已全部落地并真机复验）

| 编号 | 问题 | 状态 | 修法 |
|---|---|---|---|
| H-1 | `build_lut` 用 int16 存平方距离 → 溢出 | **已修** | `grid`/`pal` 全程 int32；**新增回归 T10**：白底黑字图 → 白必须落到最亮色、黑必须落到最暗色 |
| H-2 | `CTP_TEXT` 漏 ListItem(50007) | **已修** | 改 `(50020, 50030, 50007, 50025)`；并把 ListItem 当**独立条目**（`reflow(atomic=...)`），否则四个短名字被连成"此电脑回收站XLZ控制面板" |
| M-1 | `Capturer()/build_lut()` 在 try 之外 | **已修** | 挪进 `try` 开头，GDI 耗尽也不会漏 socket / Source |
| M-2 | `TEXT` 坏头不吞 payload | **已修** | 与 `DISP` 同写法：能解析出 `len` 就进 `s_drop` |
| M-3 | 只发 PING 不校验 PONG | **已修** | 新增 `s_pongAt`，30 秒没 PONG → `fail("pong timeout")` |
| M-4 | 重连吞掉首个 `OK` | **已修** | `disconnect()`/`fail()` 清 `s_skipLine/s_payloadLen/s_payloadNeed/s_drop` |
| M-5 | 解压任务读被复用的 `s_payload` | **已修** | 新增 12KB 私有副本 `s_in`，每帧 `memcpy` 后再解压；分配失败退回直接指针 |
| L-1 | toast 每 2ms 全量重绘 | **已修** | 40ms 节流 |
| L-2 | 单行 `PIX`/`HOME` 劫持模式 | **已修** | 删除该捷径（打开内容为 PIX 的 txt 不会再自己切页） |
| L-3 | `fn+字母` 永不可达 | **已修** | `fn+a..z` → `^A..^Z`（服务端那层映射终于用得上） |
| L-4 | `snap` 阻塞 1.4s | **已注记** | 在 `b64enc` 上方写明"验收专用，正常使用别触发" |
| L-5 | `KEY n` 无上限 | **已修** | 服务端 `1..4096`，越界丢弃并打日志 |
| L-6 | `OK` 前缀匹配 | **已修** | 要求 `OK` 后是结尾或空格 |
| L-7 | 注释/文档数字系统性写错 | **已修** | 11520/11552、240×96、8178 槽、`s_text` 24576；`docs/Mirage-审计报告.md` 加"行号已失效、数字已订正"头注 |
| L-8 | 死代码 | **已修** | 删 `s_lastAckAt`/`PAN`/`s_wasUp`；`kbdlog` 以前只翻转标志，现在真打印 `KEY c=.. fn=.. del=..` |

**复验（0.1.2 真机）**：`mirage_accept.py` 7/7（crc 两端一致、`seq 8/8`）、
`mirage_selftest.py` **11/11**（含新 T10）、文本冒烟 4/4（40 行目录 / 带标点正文 / 无 rows mismatch / 4 窗口）。
桌面（Program Manager）从"取不到文字"变成 **70 行可读条目**（此电脑/回收站/XLZ/控制面板/各个文档名）。
Flash 1.29MB/3MB、`heap free 182KB`（新增 12KB 解压副本后）。

**报告本身的两点自我修正**：正文里"`mirage_accept.py:262` 只比 CRC"在 0.1.1 之后已改成
"先按 `seq` 对齐再比 crc"；第 4.1 节说的 12032 已在代码与文档里统一成 11552。
