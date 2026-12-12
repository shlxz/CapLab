# Mirage 代码审计报告

> **行号已失效，数字已订正**（2026-12-13 终审后补注）：本报告写于 0.1.1 之前，之后代码经过两轮修改，
> 所有 `文件:行号` 不再对得上；正文里的 "RAW=12032 / 索引 12000" 是算错了，
> 真实值是 **索引 11520、RAW 11552**（`240×96/2`，两端代码一直是对的，错的是本报告）。
> 最新结论以 `docs/Mirage-终审报告.md` 为准。

## 修复状态（2026-12-13 02:10 审计后立即修复并重烧）

| 编号 | 问题 | 状态 | 修法 |
|---|---|---|---|
| H1 | 字库只覆盖汉字区，标点全空白 | **已修** | 扩到 GB2312 全区间（0xA1–0xF7），8178 槽 / 196,272 B；`glyph()` 下界改 0xA1，索引 `(hi-0xA1)*94+(lo-0xA1)` |
| H2 | 文本超 6144B 整页丢 + 超时死锁 | **已修** | `RX_MAX` 6144→24576、`s_text` 8192→24576、`s_off` 600→1400、`app::loop` 接进主循环、`send_text` 超 23000B 按行截断并提示 |
| H3 | UIA 元素泄漏（break 不释放） | **已修** | 改成先取列表、循环里不释放、`finally` 全量 `_release` |
| H4 | 握手失败泄漏 GDI DC/socket | **已修（第二轮）** | `Capturer()`/`build_lut()` 从 `__init__` 挪到鉴权通过之后；`run()` 整体 `try/finally` 收 cap/conn/`Source.close()` |
| H5 | 双实例抢端口 + 共写状态文件 | **已修（第二轮）** | 保留独占 bind 探测；状态文件改 `temp/mirage_state-<port>.json` 并带 `pid`/`port` 字段 |
| H6 | HOME 磁贴用 s_rows 当边界 | **已修** | HOME 固定 4 个（上下 ±2、左右 ±1），列表才用 `s_rows-1` |

### 第二轮（0.1.1，中危/轻微全清）

| 编号 | 问题 | 状态 | 修法 |
|---|---|---|---|
| M1 | 缩放不居中（先改 zoom 再算中心） | 已修 | 中心用**旧** zoom 算完再赋 `s_zoom` |
| M2 | 列表 20/19 格折行擦掉下一项首字；`fit` 吃掉目录 `/` | 已修 | `drawList` 的 x/maxW 改成 0 / `cfg::W`（正好 20 格）；`fit` 带 `/` 时把标记钉在末格 |
| M3 | toast 时间戳 `uint16_t`，65 秒后全部不可见 | 已修 | `s_toastAt` 改 `uint32_t` |
| M4 | 窗口按位置下标 + 3 秒自动刷新 → 打开隔壁窗口 | 已修 | `windows()` 不再自动过期，只有 `WIN` 才重枚举；`TXT n` 用用户看到的那份快照 |
| M5 | 像素页退回桌面不停推 | 已修 | `goBack()` 的 PIXEL 分支补 `relay::sendLine("HOME")` |
| M6 | 串口 `dis` 无效（下一拍自动重连） | 已修 | 加 `s_userHold`，`dis` 置位、`conn` 清位 |
| M7 | `VIEW` 的 z/w/h 无上限 → 兆级分配 | 已修 | 服务端 z∈1..4、w≤1920、h≤1080；端上串口 `view` 也钳 1..4 并检查 `sscanf` 返回值 |
| M8 | 非阻塞 socket 上 `sendall` 抛 BlockingIOError 被当断链 | 已修 | 新增 `send_all()`：`select` 重试最多 5 秒，全部下行改走它 |
| M9 | RX 状态机无重同步 | 已修 | 坏 `DISP` 头也吞掉 `len` 字节；`TEXT len==0` 判非法；`RX_PAYLOAD` 2 秒超时回行模式；行头溢出丢到下一个 `\n` |
| M10 | 解压 500ms 超时后任务仍写栈上 `UnpackJob` | 已修 | `UnpackJob` 改静态单例 + `s_jobBusy`，超时置 `state=-3` 放弃，任务退出时清 busy |
| M11 | `RX_MAX` < 最坏 deflate | 已修（H2 一并） | `RX_MAX=24576`（raw 11552 的两倍余量）；服务端补 >24000 的保险判断 |
| M12 | `rows` 被忽略 + 正文裸换行 → 行号与 entries 错位 | 已修 | `_flat()` 把 `\r\n/\r/\n/\t` 压成空格（`fit`/`reflow` 都过一遍）；端上 `s_rows != rows` 打日志 |
| L1 | 行头溢出后把尾部当命令 | 已修 | `s_skipLine`：丢到下一个 `\n` |
| L2 | 脚注 23 格折行被屏底裁掉 | 已修 | 三条脚注文案压到 19 格（ASCII 也占 12px 一格） |
| L3 | `lineAt` 在 `cap<=0` 时仍写 `out[0]` | 已修 | 入口先挡 `cap<=0` |
| L4 | 双字节分支不校验 `s[1]` | 已修 | `if (!s[1]) break;` |
| L5 | `encode_frame` 用带 zlib 头的压缩 | 已修 | 改 `compressobj(level, DEFLATED, -11)` 裸 deflate |
| L6 | token 明文打印 | 已修 | 启动横幅只打 `******` |
| L7 | 串口 `view` 不校验 z / `sscanf` 返回值 | 已修 | 见 M7 |
| L8 | `drawIdle` 擦掉刚画的 HOME 磁贴 | 已修 | `idle()` 只在 `app::mode()==PIXEL` 时才画；setup 里那句删除 |
| L9 | NVS 读写全静默、token 截断不提示 | 已修 | `load()`/`save()`/`setToken()` 全部打印结果与截断告警 |
| L12 | A7 用可能差一帧的 crc 比对 | 已修 | 先按 `seq` 对齐（最多重试 8 次）再比 crc；状态文件按端口分文件 |

第二轮顺带补的（审计没点名、真机上会疼的）：

- **像素页没有端上退出口**：`onKey` 在 PIXEL 模式直接 `return false`，进去只能靠串口 `ui home` 回来。
  现在 `fn+del` = 回桌面（同时发 `HOME` 停推）。
- **验收脚本从不切像素页**：设备 boot 停在 HOME，`onDispGuard` 会丢掉所有像素帧，所以第一次跑
  `frames=0`。`mirage_accept.py` 现在先发 `ui pix` 再逼帧 → 7/7 PASS。

修复后实测（0.1.1）：`mirage_accept.py` 7/7（A7 `seq dev/cloud=8/8` crc 一致）、
`mirage_selftest.py` 10/10、文本冒烟 4/4（40 行目录 / 带标点正文 40 行 / 无 rows mismatch /
4 个窗口）。`heap free 195KB`、Flash 1.29MB / 3MB。

---

- 审计对象：`firmware10/`（Cardputer ADV 固件）+ `tools/`（云端服务与验收）
- 审计方式：只读源码 + 交叉核对两端常量/位序/协议；`hzk12.bin` 仅核对大小
- 说明：本次**未修改任何源码**，只新增本报告。所有结论均给出 `文件:行号`，未在代码里看到的问题不写。
- 已知问题（pushImage 字节序、writePixels len 语义、setRotation、sendLine、HOME 停推、UIA 对 Electron 不稳）不重复展开，末尾只做"描述是否准确"的核对。

---

## 1. 总评

这套拆法是成立的：端上只做"收 deflate → 解 11552B → 4bpp 索引查 16 色调色板 → 条带 pushImage"和"收 GB2312 行 → 12px 点阵排版"，两端在调色板字节序、nibble 顺序、GB2312 索引公式、CRC 算法这几处**确实对齐**（见第 5 节），内存账也守住了（raw 11552 + strip 7680 + 16KB 任务栈，无 PSRAM 也能跑）。真正的问题不在像素链路，而在 v2 文本链路和 PC 侧的生命周期管理：**字库只覆盖汉字区、标点全画不出来**；**超过 6144B 的文本整页被丢之后端上永远停在"读取中"**（`app::loop` 根本没接进主循环）；服务端 UIA 每次取窗口文本会漏掉约 3400 个 COM 元素引用，握手失败还会漏 GDI DC 和 socket；Windows 上 `SO_REUSEADDR` 让两个服务端进程能同时 bind 同一端口，而两者又共写同一个状态文件，连验收结论都可能被污染。

| 级别 | 条数 | 摘要 |
|---|---|---|
| 高危 | 6 | 标点无字模；长文本整页丢失+超时死锁；UIA 元素泄漏；失败握手泄漏 GDI/socket；Windows 双实例抢端口；HOME 磁贴导航越界 |
| 中危 | 12 | 缩放不居中；列表 20/19 格折行覆盖；toast 65s 后失效；窗口按位置索引错位；回桌面不停推；`dis` 无效；VIEW 无上限；非阻塞 sendall；RX 无重同步；解压超时悬空任务；RX_MAX < 最坏压缩；rows 字段失效 |
| 轻微/卫生 | 12 | 行头溢出、footer 折行被裁、cap=0、越界读边界、zlib 封装不一致、明文 token、死代码、注释失真等 |

一句话：**像素模式可以交付；文本模式目前只对"短、纯汉字、无标点"的内容可用**。

---

## 2. 高危问题

### H1　12x12 字库只覆盖汉字区，GB2312 标点/全角符号全部画成空白

- **位置**：`firmware10/src/text/hzk.cpp:31`（`if (hi < 0xB0 || hi > 0xF7 ...) return nullptr;`）、`firmware10/src/text/hzk.cpp:67`（`else d.fillRect(x, y, CELL, CELL, bg);`）、`tools/make_hzk.py:47-48`（只生成 `0xB0..0xF7` × `0xA1..0xFE`）
- **触发**：任何含全角标点的文本。服务端 `gb()`（`tools/mirage_source.py:30-32`）把 `，。、；：（）“”！？` 编成 GB2312 一区（`0xA1A1–0xA9FE`）字节，端上 `glyph()` 因 `hi < 0xB0` 直接返回 `nullptr`。
- **后果**：整篇中文的标点位置全部变成 12x12 空白格。阅读页"你好，世界。"显示成"你好　世界　"，断句信息全丢。`fit()` 加的省略号 `…`（U+2026 → GB2312 `A1AD`）同样不可见，所以**列表被截断时用户完全看不出来**（`tools/mirage_source.py:27`）。
- **建议**：字库追加 GB2312 一区（`0xA1–0xA9`，共 9×94=846 槽 ×24B ≈ 20KB，flash 只有 8MB、app 分区够），`glyph()` 的 `hi` 下限改到 `0xA1`，索引公式自然退化为 `(hi-0xA1)*94+(lo-0xA1)`，`slots()` 与 `make_hzk.py` 的循环范围同步改成 `0xA1..0xF7`。若不想扩字库，至少给 `，。、；：（）“”…` 十几个常用符号做一张 16 槽的小补表，在 `glyph()` 里先查它。

### H2　超过 `RX_MAX`(6144) 的文本整页被丢，而端上"请求超时"分支没有接进主循环 → 永久停在"读取中"

- **位置**：`firmware10/src/net/relay.cpp:187-188`（`s_drop = (len > s_payloadCap) ? len : 0; ... s_payloadNeed = 0;`）、`firmware10/src/app.cpp:288-294`（`app::loop()` 里才有 4s 超时恢复）、`firmware10/src/main.cpp:363-395`（`loop()` 只调 `net::loop/relay::loop/pollSerial/pollKeyboard`，**没有 `app::loop(now)`**；全仓 grep `app::loop` 无任何调用点）、`tools/mirage_server.py:482-487`（`send_text` 不做长度上限）、`tools/mirage_source.py:240`（`cat` 最多返回 2000 行）、`tools/mirage_source.py:22`（`MAX_TEXT=24000` 定义了却从未使用）
- **触发**：文本页超过 6144 字节。一行 20 个汉字 = 40B + `\n` = 41B，**约 149 行就是上限**。一个 200 行的 txt、一个 300 个文件的目录、一个 UIA 取到 600 段文本的编辑框，全都会超。
- **后果**：`relay` 按 `s_drop` 精确吃掉 `len` 字节后回 `RX_LINE`（这条路径本身是对的，见第 5 节第 6 条），但 `TEXT` 回调**从未发生**；`app::request()` 里 `s_wait=true`（`app.cpp:187`），而唯一会清它的超时逻辑在没人调用的 `app::loop()` 里 → 屏幕永远显示 "..." + "读取中"，只能按 del 退出。用户视角是"点开文件就卡死"。
- **建议**：三处一起改——(1) `send_text` 前按 `RX_MAX - 64` 截断/分页，并把 `MAX_TEXT` 改成 6000 或直接删掉这个误导常量；(2) `main.cpp` 的 `loop()` 里补 `app::loop(now)`；(3) 更彻底：协议加 `PAGE <n>`，端上只请求当前屏附近的行，`s_text` 只留 2~3 屏。第 (2) 条是必须的兜底，否则任何一次丢包都是死屏。

### H3　服务端每次取窗口文本泄漏约 3400 个 UIA 元素（`break` 时不释放剩余元素）

- **位置**：`tools/mirage_source.py:154-163`：
  ```python
  for e in u.descendants(el, limit=4000):
      ...
      if len(raw) >= 600:
          break
  ```
  `tools/mirage_uia.py:116-133`（`descendants()` 一次 `FindAll` 就把最多 4000 个 `IUIAutomationElement` 全部 `GetElement` 出来，每个都带着自己的引用）
- **触发**：任何一次 `TXT n`（进任意窗口正文）。只要窗口的 UIA 后代超过 600 个（Chrome/Electron/资源管理器轻松上千），循环在 600 处 `break`。
- **后果**：被 `break` 跳过的约 3400 个元素永远不会 `_release`，每次翻一页正文就漏一批；这些引用落在**目标进程**（Chrome/Explorer）的 UIA provider 里，长时间使用会让对方内存持续上涨，本进程也留一批 `c_void_p`。`window_lines()` 也没有 `try/finally`，中途异常同样全漏。
- **建议**：改成"边取边放"——`descendants()` 接受回调而不是返回列表（`FindAll` 拿到 array 后逐个 `GetElement` → 用 → `Release`，用完再 `Release(array)`）；或在 `break` 前把 `elems[i+1:]` 全部 release。最小改动：把 `for e in u.descendants(...)` 换成 `elems = u.descendants(...)`，`break` 后 `for x in elems[k+1:]: M._release(x)`，并用 `try/finally` 包住 `el` 的释放。

### H4　鉴权失败/握手超时路径不释放 GDI DC 与 socket；而且鉴权发生在资源分配之后

- **位置**：`tools/mirage_server.py:436`（`Session.__init__` 里就 `self.cap = Capturer()` → `GetDC(0)`，`tools/mirage_server.py:112-115`）、`tools/mirage_server.py:438`（每个会话还先 `build_lut`，32768×16 的临时数组）、`tools/mirage_server.py:609-617`（超时或 token 不对 → `return`）、`tools/mirage_server.py:668-672`（`cap.close()`/`c.close()` 只在正常退出路径上）
- **触发**：(a) token 配错（设备端 NVS 里还是旧 token）；(b) 端口扫描/误连；(c) 任何 `push_frame` 里抛非 `OSError` 异常（如 numpy `MemoryError`）。
- **后果**：每次失败握手泄漏 1 个屏幕 DC + 1 个 socket fd；设备 `relay` 是 3 秒退避重连（`firmware10/src/net/relay.cpp:261-267`），token 错时等于每 3 秒漏一个 DC，几小时后逼近 GDI 句柄上限（每进程 10000），此后 `GetDC` 失败 → `Capturer()` 构造抛异常 → 所有新会话都拒绝服务，进程还活着（`_run_session` 只打印一行）。这条对"跑一整天的常驻服务"是实打实的。
- **建议**：`run()` 整体 `try/finally: self.cap.close(); self.source.close(); c.close()`；把 `Capturer()`/`build_lut()` 挪到 token 校验通过之后（`tools/mirage_server.py:619` 之后）。顺带补上 `Source.close()`——现在**全仓没有任何地方调用它**（`tools/mirage_server.py:668-672` 只关了 cap 和 conn），UIA 的 COM 对象和线程 CoInitialize 都随线程退出而悬着。

### H5　Windows 上 `SO_REUSEADDR` 允许两个服务端同时 bind 同一个端口，且两者共写同一个状态文件

- **位置**：`tools/mirage_server.py:677-679`（`srv.setsockopt(SO_REUSEADDR, 1)` 后 `bind`）、`tools/mirage_server.py:582-588`（每帧写 `temp/mirage_state.json`，路径固定，不含端口/会话）、`tools/mirage_accept.py:137-146`（注释已明确记录"SO_REUSEADDR 在 Windows 上会让第二个进程 bind 成功却 accept 不到"）
- **触发**：忘了关旧服务端就再起一个（最常见的操作失误）；或验收脚本 `--relay-port` 与常驻 2324 之外又起一份。
- **后果**：两个进程都 bind 成功，设备连上哪一个不确定；更糟的是两边都往同一个 `temp/mirage_state.json` 写 `seq/comp/crc`，`mirage_accept.py:226-237` 读到的可能是**另一个进程**的帧 → A7 "像素 CRC 对上" 可能假通过，也可能明明正确却假失败。这直接动摇验收结论。
- **建议**：Windows 用 `SO_EXCLUSIVEADDRUSE`（`srv.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)`，Python 里该常量存在），或者干脆不设 `SO_REUSEADDR`——监听 socket 没有 TIME_WAIT 问题；状态文件改成 `temp/mirage_state-{port}.json` 并带上 pid。

### H6　HOME 磁贴的选中边界用的是 `s_rows`：冷启动无法选择，收过列表后可越界并在回车时误入 PIXEL

- **位置**：`firmware10/src/app.cpp:264`（`.`：`else if (s_sel + 1 < s_rows && s_sel + 1 < 600) ++s_sel;`）、`firmware10/src/app.cpp:100-108`（`drawHome` 只画 `i < 4`，高亮条件是 `i == s_sel`）、`firmware10/src/app.cpp:195-203`（`switch (s_sel)`，`default` 走 `request("PIX", PIXEL, T_ZOOM)`）
- **触发**：(a) 冷启动还没收到任何 TEXT，`s_rows=0`，按 `.` 条件 `1 < 0` 为假 → 光标动不了，HOME 四个磁贴只能进第一个；(b) 从窗口列表退回 HOME 后 `s_rows` 是列表行数（常见 8~10），`s_sel` 可以走到 9。
- **后果**：(a) 开机后必须先进一次"文件/窗口"再退回，磁贴才可选；(b) `s_sel` 超过 3 时 `drawHome` 没有任何磁贴高亮（看起来"选中丢了"），此时按 enter 落到 `default` 分支直接进像素页，用户以为误触。
- **建议**：磁贴选择单独用一个 `constexpr int HOME_N = 4`，`onKey` 的上下左右在 `HOME` 模式用 `HOME_N` 而不是 `s_rows` 做边界；`enterSelected` 的 `HOME` 分支显式处理 `0..3`，去掉 `default` 或让 `default` 也 clamp 到 3。

---

## 3. 中危问题

### M1　缩放不居中：`setZoom` 用**新** zoom 算中心，结果等价于"保持左上角"，与注释相反

- **位置**：`firmware10/src/main.cpp:60-71`——第 63 行 `if (z == s_zoom) return;`，第 64 行先 `s_zoom = z;`，第 66-67 行才用 `s_zoom` 算 `cx/cy`，第 68 行再减 `VIEW_W * z / 2`。
- **触发**：`fn` + `-`/`=`（`main.cpp:106-109`）。
- **后果**：`cx - VIEW_W*z/2 = s_vx + VIEW_W*z/2 - VIEW_W*z/2 = s_vx`，即位置完全不变；随后 `requestView` 按新的 `vw/vh` 做边界钳位（`main.cpp:49-52`），视口会被硬推到右/下边缘。注释说的"挪到原来看到的中心"从未发生。
- **建议**：在改 `s_zoom` 之前先记录 `const int oldVw = VIEW_W*s_zoom, oldVh = VIEW_H*s_zoom;`，算完 `cx/cy` 再赋新的 zoom。

### M2　服务端按 20 格折行，但列表页只放得下 19 格 → 每个被截断的项都折到下一行并擦掉下一项首字；`fit` 截断还会丢掉目录的 `/`

- **位置**：`tools/mirage_source.py:25-27`（`fit()` 返回 `s[:19] + "…"`，正好 20 个字符）、`tools/mirage_source.py:203`（`lines.append(fit(f"{e.name}{mark}{kb}"))`）、`firmware10/src/app.cpp:125`（`hzk::draw(2, y, b, ..., cfg::W - 4)` → maxW=236）、`firmware10/src/text/hzk.cpp:57`（`if (x + CELL > x0 + maxW) { x = x0; y += LINE; }`）
- **触发**：任何长度 ≥20 字符的文件名/窗口标题（`fit` 截断后必然正好 20 格）。
- **后果**：从 `x=2` 起算，第 19 个字符在 `x=230`，`230+12 > 238` → 第 20 个字符（`…`）折到 `y+13`，正好是**下一项的首格**；而 `…` 没有字模（H1），`hzk.cpp:67` 用 `fillRect` 铺底色 → 下一行首字被擦成空白。每有一个长文件名，列表就有一个格子消失，且没有任何"被截断"的视觉提示。另外 `fit` 把 `name + "/"` 一起截断，长目录名后面的 `/` 被吃掉 → `lineIsDir()`（`app.cpp:54-58`）判成文件 → 回车发 `CAT`，服务端回"这是目录"（`tools/mirage_source.py:223-224`），进目录失败。
- **建议**：`drawList` 的 maxW 传 `cfg::W`（与 `drawRead` 一致，这样 20 格正好 240px）；`fit` 改成 `s[:cols-2] + "/…"` 之类保证目录标记不丢，或把目录标记放行首。

### M3　toast 的时间戳是 `uint16_t`：开机 65 秒之后所有 toast 都不可见

- **位置**：`firmware10/src/ui.cpp:12`（`static uint16_t s_toastAt`）、`firmware10/src/ui.cpp:126`（`s_toastAt = (uint16_t)millis();`）、`firmware10/src/ui.cpp:131`（`if ((uint32_t)(now - s_toastAt) > 2200)`）
- **触发**：`millis() > 65535`（约 65.5 秒）之后的任意 `toast()`。
- **后果**：100 秒时 `s_toastAt = 34464`，`now - s_toastAt = 65536 > 2200`，下一次 `drawToast` 立刻清空。于是"cloud offline"、"send failed"、"cloud linked"这些提示在开机一分钟后**全部一帧都不显示**，只有串口能看到。
- **建议**：`s_toastAt` 改 `uint32_t`（`s_toastCol` 保持 uint16 没问题）。

### M4　窗口用"位置下标"寻址 + 3 秒缓存自动刷新 → `TXT n` 可能打开另一个窗口

- **位置**：`tools/mirage_source.py:132-136`（`windows()` 在 `time.time() - wins_at > 3.0` 时自动重新枚举）、`tools/mirage_source.py:138-143`（`window_lines(idx)` 用 `ws[idx]`）、`tools/mirage_server.py:495-500`（`WIN` 用 `refresh=True` 出列表，`TXT n` 用缓存）
- **触发**：在 WINLIST 停 3 秒以上再按回车；或期间有窗口打开/关闭/标题变化导致枚举顺序变化。
- **后果**：列表里显示的是 3 秒前那份，`TXT n` 取的是刷新后的第 n 个 → 打开隔壁窗口；标题相同的窗口更是无法区分。协议里没有任何稳定标识（hwnd 没上行）。
- **建议**：`WIN` 时把 `hwnd` 存进会话的 `self.win_ids`，`TXT` 只接受下标但服务端把它映射到**当时那份快照**（缓存不再自动过期，只有 `WIN` 才刷新），或协议改成 `TXT <hwnd>`。

### M5　从像素页退回桌面不停推：云端继续全速抓屏，端上每帧都丢

- **位置**：`firmware10/src/app.cpp:241-246`（`if (s_mode == PIXEL) { s_mode = HOME; ... draw(); }`，没有 `relay::sendLine("HOME")`）、`firmware10/src/main.cpp:319-323`（`onDispGuard` 在非 PIXEL 模式直接 `return`，不 ACK）
- **触发**：像素页按 del 回桌面；之后所有按键都被 `app::onKey` 吞掉（`app.cpp:274-275`）。
- **后果**：服务端 `pix_on` 仍是 True，每 `--interval` 抓一帧、量化、deflate、sendall；端上丢掉且不 ACK → 服务端每帧白等 0.5s（`mirage_server.py:639`），PC 侧 GDI/CPU 白烧，WiFi 也占着。只有再进一次文本页（`app.cpp:186` 才发 HOME）才会停。
- **建议**：`goBack()` 的 PIXEL 分支补 `relay::sendLine("HOME")`。

### M6　串口 `dis` 命令实际无效：主循环同一拍就把它重新连上

- **位置**：`firmware10/src/main.cpp:224-225`（`if (!strcmp(line, "dis")) { relay::disconnect(); ... }`）、`firmware10/src/main.cpp:367`（`if (net::connected() && relay::state() == 0) relay::kick();`）
- **触发**：任何 `dis`（`tools/mirage_accept.py:188-189` 也用了）。
- **后果**：`disconnect` 把 state 置 0，下一次 `loop()`（2ms 后）看到 WiFi 通就 `kick()`，等于"断 2 毫秒又连"。运维想主动断链（换 token 前、排查时）做不到。
- **建议**：加一个 `s_userHold` 标志，`dis` 置位，`kick()` 只在未置位时调用；收到 `conn` 清位。

### M7　服务端对 `VIEW` 的 `z/w/h` 不设上限，抓屏尺寸完全跟着客户端走

- **位置**：`tools/mirage_server.py:464-468`（`self.vp.z = max(1, int(p[3]))`，只有下限；`vp.w/h` 直接取 `int(p[4])/int(p[5])`）、`tools/mirage_server.py:548-555`（`grab_view` 按 `vp.w*z × vp.h*z` 抓）、`firmware10/src/main.cpp:264-269`（串口 `view x y z` 不校验 z，直接赋给 `s_zoom`）
- **触发**：串口 `view 0 0 100`（或任何畸形客户端发 `VIEW 0 0 64 5000 5000`）。
- **后果**：`_slot()` 里 `ctypes.create_string_buffer(w*h*4)` 和 `CreateCompatibleBitmap` 按这个尺寸分配，z=100 时是 24000×9600×4 ≈ 921MB → `MemoryError`/GDI 失败 → 会话被 `_run_session` 收掉；设备随后自动重连又发同样的 VIEW，形成"连上就崩"的循环。
- **建议**：服务端 `vp.z = min(8, max(1, ...))`、`vp.w/h` 只接受 240/96（或 `min(…, 1920)`）；端上串口 `view` 也按 `setZoom` 的 1..4 钳一下。

### M8　握手后 socket 被设成非阻塞，`sendall` 无重试：发送缓冲一满就断链

- **位置**：`tools/mirage_server.py:622`（`c.settimeout(0)`）、`tools/mirage_server.py:579`（`self.conn.sendall(head + comp)`）、`tools/mirage_server.py:487`（`send_text` 里同样 `sendall`）、`tools/mirage_server.py:633-645`（`except OSError: break`）
- **触发**：WiFi 抖动/带宽不足，或一帧 6KB 的 DISP 紧跟在几十 KB 的 TEXT 后面，内核发送缓冲被填满。
- **后果**：`sendall` 在非阻塞 socket 上抛 `BlockingIOError`（是 `OSError` 子类）→ 被当成"连接断开"直接 `break`，会话结束、设备重连。表现为"看大文件时随机掉线"。
- **建议**：握手后 `c.settimeout(5.0)`（阻塞 + 超时），或对 `sendall` 单独包一层 `try BlockingIOError → select` 重试；`send_text` 也要包。

### M9　RX 状态机没有重同步：坏头不消费 payload、payload 无超时，一旦长度对不上就永久错位

- **位置**：`firmware10/src/net/relay.cpp:156-159`（`DISP` 头非法 → `return`，`len` 字节的 payload 留在流里，会被当行头解析）、`firmware10/src/net/relay.cpp:175-190`（`TEXT` 允许 `len == 0`，此时 `s_payloadNeed = 0`，payload 第一个字节写进 buffer 后立刻满足 `payloadLen >= need`，被当成 1 字节正文回调，下一行命令的首字节被吃掉）、`firmware10/src/net/relay.cpp:204-245`（整段没有时间戳，`RX_PAYLOAD` 只能靠字节数退出）、`firmware10/src/net/relay.cpp:213-219`（行头超 96B 后 `s_lineLen = 0`，尾部会被当新命令）
- **触发**：任何一次头/体长度不一致（服务端 bug、代理截断、恶意端）。当前服务端不会发 `len=0`，所以是**潜在**问题；但它是"错一次就再也对不上，直到 TCP 断开"的结构。
- **后果**：后续 `DISP`/`TEXT` 全部被当成像素/文本吞掉，屏幕卡住但连接还在（心跳 PING 仍然通），非常难定位。
- **建议**：`DISP` 头非法时也要进入"丢弃 `len` 字节"的状态（复用 `s_drop`）；`TEXT` 增加 `len == 0` 的非法判定；`RX_PAYLOAD` 记录起始 `millis()`，超过 2 秒强制回 `RX_LINE`；行头溢出时置一个"丢弃到下一个 `\n`"的标志而不是清零后继续收。

### M10　解压 500ms 超时后直接返回，后台任务仍持有**栈上**的 `UnpackJob` 与 `s_payload` 指针

- **位置**：`firmware10/src/view/view.cpp:58-68`（`UnpackJob j` 是调用者栈变量，`xTaskCreate(..., &j, ...)`；第 62 行最多轮询 500 次 `delay(1)`，第 63-66 行超时 `return -2` 时不 `vTaskDelete` 也不等待）
- **触发**：tinfl 在 500ms 内没跑完（当前 6KB 输入实际 4~8ms，几乎不会；但输入是网络来的，一个高度退化的 deflate 流可以拖很久）。
- **后果**：`unpackInTask` 返回后栈帧失效，任务仍会写 `j->state`（写到已复用的栈），同时继续往 `s_raw` 写、继续读 `s_payload`——`pumpRx` 已经接着收下一包并覆盖 `s_payload`，于是解压输出是脏的、`s_raw` 可能被两个任务同时写。属于未定义行为，不是"只是丢一帧"。
- **建议**：超时分支不要返回，继续等到任务自己退出（或 `vTaskDelete` 该任务句柄后再返回）；更稳的是把 `UnpackJob` 改成 `static` 单例 + 一个 `Busy` 标志，超时就标记 `abandon` 并让任务自查后再写。

### M11　`RX_MAX=6144` 小于 11552B 的最坏 deflate 结果，且没有分块/降级 → 高熵画面永久冻屏

- **位置**：`firmware10/src/cfg.h:31`（`RX_MAX = 6144`，注释"实测 0.6~2.2KB"）、`tools/mirage_server.py:571-579`（`zlib.compressobj(1, DEFLATED, -11)` 压 11552B 后直接发）、`firmware10/src/net/relay.cpp:167-171`（超限整包丢）
- **触发**：画面接近随机（照片、视频、渐变壁纸、4bpp 抖动后的噪声）。deflate 在 2KB 窗口下对高熵数据几乎不压缩，最坏 ≈12KB。
- **后果**：超过 6144 就整帧丢，端上不 ACK、不更新；而 `push_frame` 在发送前已把 `self.last_idx = packed`（`mirage_server.py:574`），相同内容不会再发；只有 5 秒一次的强制重推（`mirage_server.py:649-651`）会再试一次，还是超限 → 屏幕停在那张图上，`META` 和 ACK 都正常，看不出是丢包。
- **建议**：要么把 `RX_MAX` 提到 12288（端上 `s_payload` 多 6KB，heap 够），要么服务端 `if len(comp) > 6000: zlib.compressobj(9)` 重压一次，仍超就按 3 条带分 3 包（协议已有 `x/y/w/h` 字段，端上 `view::onDisp` 目前硬性要求 240×96，需要放开成"条带"）。

### M12　`TEXT <rows>` 的 rows 被端上完全忽略，行数按 `\n` 重算；服务端又不剔除内嵌换行 → 列表行号与 `entries` 错位

- **位置**：`firmware10/src/app.cpp:66`（`(void)rows;`）、`firmware10/src/app.cpp:69-76`（`for (...) if (s_text[i] == '\n') s_off[++s_rows] = ...`，行数只由换行决定）、`tools/mirage_server.py:486`（`TEXT {len(lines)} {len(body)}`，rows 只是 `len(lines)`）、`tools/mirage_source.py:44-62`（`reflow` 只 `strip()`，不处理字符串内部换行）
- **触发**：UIA 取到的某段文本内部含 `\n`（多行编辑框、带换行的单元格），或 `cat` 之外的路径带进裸换行。
- **后果**：一条"行"在端上被拆成两行，`s_rows` 比服务端以为的多 1；WINLIST 里后续每一项的显示行号都 +1，而 `TXT n` 仍按服务端列表下标 → 用户选了第 k 行，打开的是第 k-1 个窗口。同样也会让 FILELIST 的 `CD/CAT idx` 偏移。
- **建议**：`reflow`（和 `fit`）里把 `\n`/`\r` 替换成空格；端上要么用 `rows` 校验（`s_rows != rows` 时打日志/拒绝），要么协议里明确 rows 只是提示并删掉这个字段。

---

## 4. 轻微问题 / 代码卫生

| # | 位置 | 问题 |
|---|---|---|
| L1 | `firmware10/src/net/relay.cpp:213-219` | 行头超过 96B 时把 `s_lineLen` 清零继续收，下一个 `\n` 会拿**尾部**当命令解析（例如尾巴恰好是 `OK`/`PING` 形态）。应改成"丢弃到下一个 `\n`"的独立状态。 |
| L2 | `firmware10/src/app.cpp:159-167` + `firmware10/src/text/i18n_gb.h:20-21` | `T_FOOT_HOME`/`T_FOOT_LIST` 是 23 格（276px），`hzk::draw` 按 240px 折行 → 第二行画在 `y+13`，脚注区底边只剩 27-12=15px，第二行下半截被屏幕底边裁掉（12px 字形画到 128..139，屏高 135）。文案裁到 ≤20 格，或脚注改成 10px 小字。 |
| L3 | `firmware10/src/app.cpp:45-52` | `lineAt` 的 `m < cap - 1` 在 `cap <= 0` 时等于 `m < -1`，循环不执行但 `out[m] = 0` 仍写 `out[0]`。当前所有调用都传 `sizeof(b)`，属潜在越界；加 `if (cap <= 0) return 0;`。 |
| L4 | `firmware10/src/text/hzk.cpp:65-69` | 双字节分支不检查 `s[1]`，若串以半个汉字结尾，`s += 2` 会跨过结尾的 `'\0'`，下一次 `while (*s)` 读数组外 1 字节。当前服务端每个 `TEXT` 都以 `\n` 结尾、`fit` 的 `…` 也是完整三字节，所以**不可达**，但注释里"最多多画一格"的说法不准确（实际是越界读）。加 `if (!s[1]) break;`。 |
| L5 | `tools/mirage_server.py:241-247` | `encode_frame()` 用 `zlib.compress()`（带 zlib 头 + adler32），而端上 `tinfl` 不带 `TINFL_FLAG_PARSE_ZLIB_HEADER`（`firmware10/src/view/view.cpp:51-53`）——只有 `push_frame` 用的 `compressobj(..., -11)` 是裸 deflate。`encode_frame`/`Encoded` 目前无人调用，但留着就是个陷阱；改成 `compressobj(1, DEFLATED, -11)` 或删掉。 |
| L6 | `tools/mirage_server.py:681-682` | 第一行把 token 打成 `******`，下一行又把 `args.token` 明文打印出来。要么都打码，要么明确这是本地控制台。 |
| L7 | `firmware10/src/main.cpp:264-269` | 串口 `view x y z` 不校验 z（与 M7 呼应）；`sscanf` 返回值也不检查，`view` 后跟垃圾会按 0 处理并发送 `VIEW 0 0 0`。 |
| L8 | `firmware10/src/main.cpp:353-355` | `app::begin()` 画完 HOME 磁贴后，紧接着 `view::drawIdle("waiting for cloud")` 用 `fillRect` 把整块视口擦了，磁贴要等用户随便按一个键才回来（`app::draw()` 才重画）。连上云端也不会自动重画。建议 `drawIdle` 只画在 PIXEL 模式，或连上后 `app::draw()` 一次。 |
| L9 | `firmware10/src/net/relay.cpp:61-99` | NVS 读写全静默：`p.begin()` 失败、`putString` 失败都不上报；`setToken` 超 39 字符被 `strncpy` 截断也不提示，表现为"token 明明设了却一直 `ERR bad token`"。至少回传 bool 并在串口打印。 |
| L10 | 死代码 | `main.cpp:33` `s_lastAckAt`、`main.cpp:86` `PAN`、`main.cpp:316` `s_wasUp`、`main.cpp:162/241` `s_kbdLog`（只翻转不打印）、`app.cpp:331-333` `setMode/modeName`、`app.cpp:83-86` 的 `s_rows==1 && "PIX"/"HOME"` 分支（服务端 HOME 不回 TEXT，PIX 也不回，永不触发）、`i18n_gb.h:10,13-19,23` 多个 `T_*` 常量未使用。 |
| L11 | `tools/mirage_source.py:157,163` + `tools/mirage_content.py:176-179` | 循环里 `__import__("mirage_uia")._release` 每条元素查一次 import；`mirage_content.py` 的 `name_of` 在 `oleaut32` 赋值（179 行）之前就引用它（靠闭包延迟求值才没炸）。`reflow()` 在 `make_hzk.py:60-90` 有一份完全相同的拷贝，两边已经出现注释不同步的风险。都建议清理/合并。 |
| L12 | `tools/mirage_accept.py:226-246` | A7 用 `stat` 里的 `crc`（设备最后解出的帧）去和状态文件里的 `crc`（服务端最后发出的帧）比，两者可能差一帧（最后一帧还在路上、或超 6144 被丢）；再叠加 H5 的固定路径，结论不稳。建议按 `seq` 对齐（设备 `stat` 里有 `seq=`）。 |

另外几处"注释与实现不符"，一并列出（不影响运行但会误导后来人）：
- `firmware10/src/net/relay.h:49` 写 `sendLine` "自动补 `\r`"，实际发 `\n`（`relay.cpp:322`）。
- `firmware10/src/view/view.cpp:164` 写 CRC 覆盖 "11552B"，实际是 `RAW_BYTES = 11552`（`view.cpp:166`）。
- `firmware10/src/main.cpp:34/391` 的 `s_latMs` 标成"ACK 往返"，实际是 `decodeUs + blitUs`，是端上处理耗时，不是 RTT。
- `firmware10/src/app.h:21` 写"最大 8KB（约 60 屏）"，实际被 `RX_MAX=6144` 卡在约 149 行（≈21 屏），`app.cpp:22` 的 8192 是从未用满的死容量。

---

## 5. 确认无误的关键点（我实际核对过，可以不再怀疑）

1. **调色板字节序与 swap**：服务端 `struct.pack("<16H")`（`tools/mirage_server.py:182-185`），端上把 `s_raw` 前 32B 当 `uint16_t` 直接索引（`firmware10/src/view/view.cpp:71-72`），条带推送前 `setSwapBytes(true)`、推完立刻 `false`（`view.cpp:92-94`）。两端一致，且没有污染 `fillRect/drawString`。已知问题描述准确。
2. **4bpp 高低 nibble**：`pack4` 是 `(idx[:,0::2] << 4) | idx[:,1::2]`，高 nibble 放偶数像素（`mirage_server.py:197-203`）；端上 `pal[b >> 4]` 先出、`pal[b & 0x0F]` 后出（`view.cpp:80-84`）。**顺序一致**。
3. **GB2312 索引公式**：两端都是 `(hi-0xB0)*94 + (lo-0xA1)`（`firmware10/src/text/hzk.cpp:32`、`tools/make_hzk.py:8-9,47-48`）。`hzk12.bin` 实测 162432 字节 = 6768 × 24，正好等于 `slots()`（`hzk.cpp:25`）与 `begin()` 的下限校验 6768×12×2（`hzk.cpp:22`），文件与代码一致。
4. **12x12 位序**：`make_hzk.py:33-39` 用 `v |= 1 << (11 - x)` 再先写高字节；`hzk.cpp:41-43` 用 `(g[2r] << 8 | g[2r+1])` 并测 `1 << (11 - c)`。**逐位一致**，字形不会左右/上下翻。
5. **`s_text` 与 `s_off` 不越界**：`s_rows` 循环条件是 `s_rows < 598`，每次 `s_off[++s_rows]`，最大写到 `s_off[598]`，数组 600 够（`app.cpp:74-75`）；偏移类型 `uint16_t` 对 8192B 文本足够。两者**互相一致**，且实际被 `RX_MAX=6144` 限得更死，不存在"600 条撑爆 8192"的组合。
6. **超长包丢弃路径状态正确**：`s_drop` 精确等于 `len`，逐字节 `--s_drop`，归零时 `s_rx = RX_LINE; s_payloadNeed = 0`（`relay.cpp:167-171,221-224`）；`DISP`/`TEXT` 分支都先 `s_payloadLen = 0` 再置状态，不会把上一包的残留长度带进来。只要服务端头里的 `len` 是真实的，>6144 的包会被**完整丢弃并正确回到行模式**（这正是 H2 里"丢得干净"的前提）。
7. **`lineAt` 在 `cap >= 1` 时安全**：读取同时受 `p[m] != 0` 和 `m < cap-1` 约束，`out[m] = 0` 落在 `out[cap-1]` 以内（`app.cpp:45-52`）；配合 `s_text[k] = 0`（`app.cpp:69`）不存在读越界。
8. **tinfl 用法与缓冲假设**：两端都是裸 deflate（`mirage_server.py:572` 的 `-11` ↔ `view.cpp:51-53` 不带 `PARSE_ZLIB_HEADER`），输出要求**精确 11552**（`view.cpp:54,149-156`），与 `cfg::RAW_BYTES`（32 + 12000）严格对齐；解压走独立 20KB 栈任务，`xTaskCreate` 用字节数，够放 tinfl 约 11KB 的状态，`loopTask` 8KB 不会被压爆。
9. **CRC 算法两端一致**：端上 `crc32()` 多项式 `0xEDB88320`、初值/终值异或全 1（`view.cpp:32-39`），与 `zlib.crc32` 相同；`mirage_snap.py:104-106` 与 `mirage_accept.py:245` 的比对逻辑因此成立，且 `snap` 覆盖调色板+索引全 11552B（`view.cpp:166`），能抓出色板错。
10. **`ls` 行号与 entries 偏移**：服务端 `lines[0]` 是 cwd 标题，`lines[1+i]` 才是 `entries[i]`（`mirage_source.py:195-203`）；端上 `lineIndex(i) = i-1`、标题行 `s_sel <= 0` 不可进入（`app.cpp:62,212-220`），`CD/CAT` 用的 `idx` 与服务端 `entries` 下标严格对齐。
11. **并发**：`mirage_server.py` 里推帧与命令处理在**同一个线程**（`run()` 的 recv + `push_frame` + `send_text` 全在主循环内，`601-662`），不存在两个线程往同一 socket 交错写；TEXT 体也不会插进 DISP 体中间。任务点名的"共用同一 socket"没有造成并发写问题——真正的风险在 H5（多进程）与 M8（非阻塞）。
12. **分配失败有诊断**：`view::begin` 失败打印 free/largest 并由 `main` 死循环提示（`view.cpp:195-202`、`main.cpp:342-346`）；`ensurePayload` 失败后 `handleLine` 会 `return` 不进入 payload 态（`relay.cpp:134-140,164`）。
13. **连接生命周期**：错误后退避 3s（`relay.cpp:261-267`）、HELLO 8s 超时（`290`）、12s PING（`296-299`）、`connect` 250ms 超时避免堵住键盘（`274`），这套是完整且合理的；WiFi 侧 20 次失败后降频到 5 分钟一次（`wifi_mgr.cpp:205-212`）也考虑过"别把电烧干"。

### 已知问题描述核对（逐条，均与代码一致，无需重复报告）

| 已知问题 | 核对结果 |
|---|---|
| pushImage 默认不换字节序 → 红蓝对调（已局部 `setSwapBytes(true)`） | 准确。`view.cpp:18-22` 注释 + `92-94` 局部开关，`testPattern` 走同一路径（`112-116`），确实能靠 `swap 0/1` 定位。 |
| `writePixels` 的 len 是像素数不是字节数（已改回 pushImage） | 准确。`view.cpp:88-93` 注释明确写了按字节传会"每带发两倍数据"，现用 `pushImage`。 |
| 无条件 `setRotation(1)` 会转 90°（已改条件写法） | 准确。`ui.cpp:18-21` 是 `if (d.height() > d.width())` 的条件写法，与注释一致。 |
| `sendLine` 曾走 `sendKey` / 只补 `\r`（已修） | 准确。`relay.cpp:318-324` 是裸文本行 + `\n`，且注释解释了走 `KEY` 会把 `WIN` 当打字。（唯一小瑕疵：`relay.h:49` 的头注释仍写"自动补 `\r`"。） |
| 进文本页要发 HOME 停推像素（已修） | 准确。`app.cpp:183-193` 的 `request()` 在 `m != PIXEL` 时先发 `HOME`，服务端 `mirage_server.py:511-513` 置 `pix_on=False` 且故意不回 TEXT。 |
| UIA 对 Electron 窗口不稳定（已知限制） | 与代码/注释一致：`mirage_source.py:1-13`、`mirage_uia.py:1-11` 都记录了 WM_GETTEXT/MSAA 在 Electron 全空、只能靠 UIA。补充：这条限制之外，`window_lines` 的泄漏（H3）与它无关，任何窗口都会漏。 |

---

### 建议修复顺序（按性价比）

1. `main.cpp` 补 `app::loop(now)` + `send_text` 截断（H2）——一行修复一个"卡死"类问题。
2. `app.cpp:264` 磁贴边界改常量（H6）、`ui.cpp:12` toast 改 `uint32_t`（M3）、`main.cpp:64-68` 缩放中心（M1）——都是几行。
3. 字库补一区（H1）——一次性 20KB flash，v2 可读性收益最大。
4. 服务端 `try/finally` + 鉴权前置（H4）、UIA 边取边放（H3）、`SO_EXCLUSIVEADDRUSE` + 状态文件带端口（H5）。
5. 协议层再谈分页与条带（H2 的彻底修法、M11）——这一条要改两端协议，放在最后。
