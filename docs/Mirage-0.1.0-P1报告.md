# Mirage 0.1.0 · P1 报告（云端真桌面 → 掌上像素）

日期 2026-12-13 · 目录 `firmware10/` · 出包 `release/mirage-0.1.0/` · 真机 COM7 已验

## 结论

**方案成立。** 云端 Windows 桌面的一块 240×96 像素，经过编码、TCP、端上解压，1:1 上了 Cardputer 的屏。
端上算出的整帧 CRC 与云端编码结果**逐字节一致**，回传还原成 PNG 后文字清晰可读。

7/7 验收全过，内存占用只有预估的 80%。

## 实测数据（2026-12-13，真机 COM7 + 本机 2880×1920 / 200% 缩放）

| 环节 | 数值 | 备注 |
|---|---|---|
| 云端抓屏 | **7.7 ms** | GDI BitBlt，DC/Bitmap 缓存复用 |
| PAL16 量化 + 打包 | **1.3 ms** | 32768 项 LUT 查表（非 PIL quantize） |
| 压缩比 | **5.8x**（11552B → 2007B） | raw deflate wbits=-11 |
| 每帧带宽 | **2.0 KB** | 静态画面不发（去重），5 秒兜底重推 |
| 端上解压 | **1.6 ms** | 20KB 栈临时任务 |
| 端上贴图 | **6.3 ms** | 6 条 16 行条带 pushImage |
| 端上内存 | viewbuf **19.2 KB** / free heap **240 KB** | 比预估 24KB 还省 |
| 端上静态占用 | 58.9 KB RAM / 1.09 MB Flash | 编译报告 |
| 帧率 | 10 fps（interval 限制，未压测上限） | 抓屏+编码仅 9ms，理论 100fps+ |
| 文字可读性 | z=1 原生锐利；**z=2 字高≈20px，清晰** | 抓 WorkBuddy 标题栏验证 |

**关键验证：`crc(调色板+索引)` 端上 = 云端 = `e9ef640a`**（另一帧 `5f2d328f` 也一致）。
CRC 覆盖调色板这一点很重要 —— 只算索引的话，调色板字节序错了颜色会全崩而 CRC 照样对。

## 与方案预估的对比

| 项 | 方案预估 | 实测 | 判断 |
|---|---|---|---|
| 视口缓冲 | 24 KB（含条带） | 19.2 KB | 省了 |
| 每帧 | 1–4 KB | 2.0 KB | 命中 |
| 端到端延迟 | 25–50 ms | 本地处理 7.9 ms（网络单程未单独测） | 优于预估 |
| 帧率 | 10–15 fps | 10 fps（人为限流） | 需压测 |
| 需不需要 Xvfb | 不需要 | 确认不需要，`mss`/GDI 直接抓 Windows | 成立 |

## 踩到的坑（都验证过，别再试）

1. **PIL median-cut + Floyd 抖动是压缩杀手。**
   P0 第一次测压缩比只有 2.3x（5127B/帧）。关掉 `dither=NONE` 后同一画面 **20.8x（579B）**。
   抖动把平滑区域搅成噪点，deflate 完全压不动。任何 4bit 量化都别开抖动。

2. **不缓存 GDI 的 DC/Bitmap，抓屏要 20.8 ms。**
   每次 `CreateCompatibleBitmap + GetDIBits` 都重建；改成按尺寸缓存后 **7.7 ms**。
   这是能不能跑 15fps 的分水岭。

3. **`wbits=-11` 打破 tinfl 的 32KB 铁律。**
   miniz 要求输出缓冲 ≥32KB，是因为默认 32KB 字典窗口。服务端把 deflate 窗口限到 2KB
   （`compressobj(1, DEFLATED, -11)`），端上 11.5KB 缓冲就有 6 倍余量。
   **而且压缩比没损失**（-11 是 587B，-15 是 618B —— 数据才 12KB，小窗口反而省了远距离编码）。
   12KB 输入下 -9（512B 窗口）甚至更好，579B。

4. **Windows 上 `SO_REUSEADDR` 会让第二个进程 bind 成功、却 accept 不到连接。**
   表现：验收脚本起的服务端日志全空、状态文件不生成，但设备明明"握手成功"——
   它连的是**另一个**还活着的服务端进程。验收前必须检查端口干净，
   而且**别用服务端的常驻端口**（脚本默认 2326，手动跑用 2324）。

5. **Windows 上打开串口不一定复位设备。**
   所以"等 `setup done` 横幅"会假失败。改判：先看横幅，没有就发 `stat` 探活，能答上就算在线。

6. **视口高必须是 16 的倍数。**
   原方案 100（135-12-23）不满足，改成 **96**（135-12-27，正好 6 条 16 行条带），
   静态断言 `VIEW_H % 16 == 0` 直接卡住编译 —— 这种账要在编译期算，别留到运行时。

7. **daemon 线程的 `print` 在进程被 terminate 时全丢。**
   Windows 上 `terminate()` 是硬杀，管道里没 flush 的日志读不到。
   跨进程传数据用**状态文件**（`temp/mirage_state.json`），不要靠日志。

## 现在的实际体验

- 屏：顶部 12px 状态条（连接点 / 本地耗时 / 缩放档 / 桌面小地图 / 电量）+ 中间 240×96 桌面像素 + 底部 27px 软键条
- 键盘：普通键直发云端（云端就是物理键盘）；`fn` + `;/ /. ,` 平移视口；`fn` + `- =` 切 1/2/4 档
- 串口：`stat` `snap` `view x y z` `crc` `conn` `dis` `host` `token` `wifi ...`

## 未做（P2 往后）

| 项 | 状态 |
|---|---|
| tile 级差分 | 未做，现在是整帧级（有变化就整帧重发 2KB） |
| 鼠标 / 触控板模式 | 服务端 `SendInput` 键注入已写好，鼠标未接 |
| 键盘实操验证 | 只验了 `sendKey` 不报错，没在云端见过字符落地 |
| 缩放档 1/4 的画面验证 | 只跑了 z=2 |
| 断线重连 | relay 有 3 秒退避，未做拔网测试 |
| 压测帧率上限 | 未做（需要动态画面） |

## 命令备忘

```bash
python tools/mirage_server.py --probe --z 2 --out temp/p.png   # 不联网测编码
python tools/mirage_server.py --token mirage                   # 起服务（2324）
python tools/mirage_selftest.py                                # 服务端自测 10 项
python tools/mirage_accept.py --port COM7                      # 真机验收 7 项
python tools/mirage_snap.py --port COM7 -o temp/f.png          # 回传设备画面
python tools/mirage_release.py                                 # 出包
```
