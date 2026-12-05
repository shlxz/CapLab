# CapChat —— Cardputer ADV AI 聊天固件计划

> 结论：**能做，而且这块板子最该有这么一个固件**。交付形态是**独立 `app.bin`，装进 M5Launcher 与 CapLab 并存**，不是往工具箱里加一页。三个硬约束必须先接受——无 PSRAM、240×135 屏、没有中文输入法。方案围绕这三条设计，其余都是体力活。

---

## 1. 硬件盘点：什么能用，什么得绕

| 能力 | 实际情况 | 对方案的直接影响 |
|---|---|---|
| SoC / Flash | ESP32-S3FN8，8MB Flash，**无 PSRAM** | SRAM 共 320KB，可用 heap 约 230–280KB。**音频不能进内存，只能写 SD** |
| WiFi | 2.4GHz，仅此一档 | 家里 2.4GHz 够用；5GHz 连不上是预期行为，不是 bug |
| 屏 | ST7789V2 240×135 | efontCN_12 下 **20 全角字 × 9 行 ≈ 180 字/屏**，必须滚动 |
| 键盘 | TCA8418 矩阵，56 键 4×14 | 打英文/拼音顺手，**中文没法直接打** |
| 麦克风 | ES8311 + MEMS，SNR 65dB | 语音输入可行，是中文输入的主路径 |
| 喇叭 | NS4150B + 1W | TTS 朗读可行（需 mp3 解码或要 wav 流） |
| SD 卡 | G12/G14/G40/G39 | 存配置、历史、录音。注意与 EXT 排针共用引脚 |
| 电量 | 1750mAh，WiFi 工作电流 132mA | 纯聊天约 10–12 小时；建议空闲 2 分钟自动关 WiFi |
| 现有代码 | `firmware2/` 的 ui/i18n/hal 可直接搬 | **中文字库、离屏画布、toast、串口截图全都现成**，省掉一半工作量 |

现在 `CapLab-2.0.1-app.bin` = 1.40MB，`huge_app` 分区给 app 3MB，还剩 1.6MB。WiFi + mbedTLS 约吃 600–800KB —— **空间够，不是瓶颈**。

---

## 2. 定位：独立固件 `firmware3/`（已定）

不复用 CapLab 的固件本体，只复用它的 UI 骨架。理由：

| 维度 | 独立固件 | 并进 CapLab 当第 10 格 |
|---|---|---|
| 体积 | ~1.7MB，只带 WiFi/TLS | ~2.3MB，还驮着 CC1101/NFC/ToF |
| 定位 | 干净：联网的 AI 终端 | 混杂：离线射频工具 + 联网聊天 |
| 发布 | 独立版本、封面、M5Burner 条目 | 改一句聊天逻辑就要重发整个工具箱 |
| 回归 | 只需跑聊天的 8 项用例 | 每次都得跑 52 项全路径 |

`firmware3/` 独立工程，复用 `firmware2/src/{ui,i18n,cfg}` 三个文件和视觉语言。CapLab 2.0.x 冻结不动，两者在 Launcher 里各放一个 `app.bin` 并存。

---

### 2.1 交付形态：三件产物，Launcher 那份是硬需求

「独立固件」的判定标准不是目录独立，而是**能自己进 M5Launcher、和 CapLab 并存**。

| 产物 | 用途 | 写入偏移 |
|---|---|---|
| `CapChat-<v>-app.bin` | **M5Launcher 从 SD 装**；esptool 单刷 app | `0x10000` |
| `CapChat-<v>-full.bin` | M5Burner 整片刷 | `0x0` |
| `CapChat-<v>-m5burner.zip` | Burner 桌面客户端「添加自定义固件」 | — |

`app.bin` 不用手工裁剪，它就是 `pio run` 出来的 `firmware.bin` 本体（= `full.bin` 砍掉 `0x0~0x10000` 的 bootloader + 分区表 + otadata）。`tools/release.py` 现在把 `CapLab-` 前缀写死在文件名里，M0 之后加个 `--name` 参数就能直接给 CapChat 出包。

四条硬指标，缺一条就装不进 Launcher：

1. **`app.bin` 要小于目标槽**。本机实测分区（2026-12-03）：

   | 偏移 | 尺寸 | 内容 |
   |---|---|---|
   | 0x10000 | 1344KB | Launcher 本体 |
   | 0x1E0000 | 960KB | 象棋 |
   | 0x2D0000 | 1408KB | CapLab |
   | 0x430000 | 2752KB | CapChat（原 xiaozhi 2.2.2） |

   CapChat 0.1.0 编出来 1435.8KB，**只有 2752KB 那个槽装得下**。装之前已把原
   xiaozhi 分区整段备份到 `backup/xiaozhi-2.2.2-0x430000.bin`（2,818,048 字节，可整段回刷）。
2. **app 里不许碰分区偏移**。Launcher 用它自己的分区表，只往 app 段写；NVS 一律走 `nvs_flash_init()` 的默认分区，别写死 offset。
3. **SD 卡必须 FAT32 且 ≤32GB**。你那张 256GB SDXC Launcher 读不到（之前实测过），装 CapChat 前先备一张 8/16/32GB 的卡。
4. **两个固件互不覆盖**。四槽共享同一个 20KB NVS 分区（0x9000），CapChat 只用 `capchat`
   命名空间，绝不写 CapLab 的 `app`，也不写 xiaozhi 的键。

安装路径：`FAT32 SD 卡 → M5Launcher → SD → 选 CapChat-<v>-app.bin → Install`。



## 3. 技术选型

### 3.1 云端 API：OpenAI 兼容协议 + 可换 base_url

只实现一套 `chat/completions` 客户端，`base_url` / `model` / `api_key` 全走配置，换服务商不改一行代码。

| 用途 | 首选 | 备选 | 说明 |
|---|---|---|---|
| 对话 | DeepSeek `deepseek-chat` | 硅基流动 `Qwen2.5-7B`（有免费额度）、智谱 `glm-4-flash` | 都支持 SSE 流式，中文好，国内直连不要梯子 |
| 语音转写 | 硅基流动 `SenseVoice-Small` | 阿里 DashScope `paraformer` | 单次 15 秒语音成本不到一分钱 |
| 语音合成 | 硅基流动 `CosyVoice`（返回 wav 最省事） | 先不做，只显示文字 | 返回 mp3 就得挂解码库，占 flash |

成本量级：一轮 500 token 输入 + 300 输出，**千分之一元级**。开发期免费额度基本够跑完。

### 3.2 中文输入：三条路，分阶段上

| 方案 | 体验 | 成本 | 排期 |
|---|---|---|---|
| A. 直接打英文/拼音给模型（`ni hao, ming tian shang hai xia yu ma`） | 能用，模型基本都懂 | 0 | **M1 就做** |
| B. 语音输入 → 云端 STT | 最好，躺着也能聊 | 需录音 + 上传链路 | M3 |
| C. 端上拼音输入法（拼音词典 + 候选字） | 中，按键多 | 词库 1.3MB，必须放 flash 尾部或 SD | **0.3.3 已做** |

A 当天就能聊起来，B 是体验的分水岭；C 在 0.3.3 落地（见 M3.5）。

### 3.3 配置怎么进设备（别用键盘打 WiFi 密码）

优先级：**SD 卡 `config.json`** > SoftAP 网页配网 > 串口下发（仅开发用）。

- SD 卡方案：最省事，二十行代码，改配置不用重新烧录。
- SoftAP 兜底：没卡或没配置时开热点 `CapChat-Setup`，手机连上开 `192.168.4.1` 填表。网页 3KB 塞 PROGMEM。
- 键盘屏上配网：**坚决不做**，56 键打 20 位密码是自虐。

---

## 4. 架构

```
firmware3/
├── platformio.ini          # 同 2.0，去掉所有 Unit 库；huge_app 分区
└── src/
    ├── main.cpp            # 主循环 + 串口命令（stat/aitest/snap/sel/key/ch）
    ├── cfg.h  ui.cpp/h  i18n.h   # 直接从 firmware2 拷，改配色和文案表
    ├── net/
    │   ├── wifi_mgr.cpp    # 连接状态机、SNTP 对时、断线重连、空闲断电
    │   ├── llm.cpp         # HTTPS POST + SSE 逐行解析 + UTF-8 边界切分
    │   └── stt.cpp         # 从 SD 读 wav → multipart 上传 → 取 text
    ├── app/
    │   ├── chat.cpp        # 会话状态机、6 轮历史环、流式增量渲染
    │   └── setup.cpp       # SoftAP 配网页 + SD 配置读写
    └── audio/
        ├── mic.cpp         # ES8311 录音 16k/16bit 直写 SD wav
        └── tts.cpp         # 可选：wav 流 → I2S 播放
```

数据流：

```
键盘/麦克风 → 输入缓冲 → 会话层(拼 JSON, 6 轮历史)
                              ↓ HTTPS POST stream:true
                        SSE 解析(按行) → UTF-8 边界缓冲
                              ↓ 增量文本
                        渲染(限帧 30fps) → 离屏画布 → 推屏
                              ↓
                     SD: ai_log.ndjson（开机可恢复上下文）
```

关键设计：**网络读流与渲染解耦**。网络在 core 0 的 task 里跑，往环形缓冲写；UI 在 core 1 每帧取，不阻塞按键。

---

## 5. 里程碑（每阶段都能用串口验收，不靠拍照）

### M0 · 连通性探针（不改任何 UI）
只做三件事：连 WiFi、SNTP 对时、POST 一次非流式请求。

- 验收一（通信）：串口敲 `aitest hello`，屏幕底部 toast 出中文回复；`stat` 多一行 `AI wifi=1 rtt=840ms heap=132KB bin=1.7MB`。
- **验收二（装机）**：`pio run` 出的 `firmware.bin` 拷到 FAT32 SD 卡 → M5Launcher → SD → Install → 重启进桌面 → 启动 CapChat 能起来，且切回 CapLab 2.0.1 一切正常。
- 这一版就是「能独立装进 Launcher 的最小固件」，功能先丑没关系，**装机链路要在第一周就钉死**，不能拖到发布前。
- 这是全项目风险最高的一步（TLS / 内存 / 时间），**必须在写 UI 之前跑通**。
- 证书策略：先用 `setInsecure()` 打通，同时 `openssl s_client -connect api.deepseek.com:443 -showcerts` 抓真实根证书，嵌进 `llm.cpp` 换成严格校验 + 一个 `insecure=1` 的配置开关兜底。

### M0 实测结果（2026-12-03 23:44，真机 COM7）

| 项 | 结果 |
|---|---|
| 编译 | `firmware.bin` 1,471,344 B（1435.8KB），Flash 46.7%、RAM 17.2% |
| 写入 | esptool `0x430000`，1,470,208 B（压缩后 987KB），9.6 秒，`Hash of data verified` |
| 启动 | 串口出 `AI fw=0.1.0`，屏幕正常，`heap=198800` |
| WiFi | `wifi=2 ssid=XLZ ip=192.168.31.79 rssi=-32`，重启后自动重连 |
| 请求 | mock 端到端 `ok=1 code=200 ms=362` |
| 解码 | 中文、`\uXXXX`、`\n`、制表符、`"`、`\` 全部正确还原 |
| 错误路径 | 401 正确取出服务端 message；无 key 时提示「还没配置 api key」 |
| 请求体 | mock 收到合法 JSON，system + user 两段中文完好 |

实测修掉的 bug：解析写死了 `"content":"` 紧贴引号，mock（`json.dumps` 默认格式）返回
`"content": "..."` 中间带空格 → 直接「响应里没有正文」。已改成跳过冒号后任意空白。

**还没验的**：真实 DeepSeek 的 TLS 握手（缺 key）、Launcher 里手动 Install 的实操。

### M1 · 聊天界面（键盘输入 + 流式渲染）— ✅ 0.2.0 完成

实际做出来的交互（和原计划不同的地方已标出）：

- 屏幕分区：15px 状态条 / 96px 对话区（6 行）/ 22px 输入行。
- 直接打字 → `ENTER` 发送；`DEL` 删字；`fn` + `;` `.` 翻历史（`fn` + `,` `/` 翻页）；
  `/new` 清空、`/wifi` 进配网。**原计划的 ESC 中断不成立**——Cardputer 键盘没有 ESC，
  改成「流式期间按任意键即中断」，反而更快。
- 流式限帧 150ms；折行结果带脏标记缓存，否则每敲一个字都要重算全文。
- 上下文 6 轮（12 条 × 320B），满了丢最老的一轮。

实测结果（2026-12-04，真机 COM7）：

| 项 | 结果 |
|---|---|
| 编译 | 1,514,592 B（1.44MB），Flash 48.1%、RAM 22.3% |
| 稳态 heap | 130KB（WiFi+TLS 建连后），连续三轮对话 Δ0 |
| 流式 | mock `ok=1 chunks=7`，真机公网 `api.deepseek.com` 假 key 拿到 401（TLS 链路通） |
| 中断 | 回调里每 150ms poll 一次键盘，按键即停 |

**实测修掉的三个 bug**（都是不跑真机发现不了的）：

1. 请求体少了收尾 `}` → 服务端整包判非法，退回非流式，表现成「流式解析不到内容」。
2. 同一句 user 消息发了两次（`send()` 已 push 历史，`buildBody()` 又补一遍）。
3. 失败时错误文本写进了历史却没标脏 → 折行缓存不重算，**屏幕上只留下用户那句问题**，
   看起来就是「按了回车没反应」。这条是靠验收脚本数红色像素才抓到的。

### M2 · 设备端配网（原计划的 SD 配置往后挪）— ✅ 0.2.0 完成

原来的 M2 是「SD config.json + SoftAP 网页配网」。实际改成了**在设备上直接配**：

- 扫描列表（去重、按信号降序）→ 选网络 → **按加密方式分流表单**。
- 三条路径：`OPEN` 直接连、`WPA2/WPA3` 要密码、`EAP` 要 **用户名 + 密码**
  （PEAP/MSCHAPv2，走 IDF 的 `esp_wifi_sta_wpa2_ent_*`）。
- 表单字段用 TAB 切、ENTER 提交、`fn`+`DEL` 返回；密码一律圆点掩码。
- 凭据存 NVS（`capchat`），断电不丢；不进任何源码文件。

为什么这么改：SoftAP 网页配网要设备先当热点、用户再用手机连它，步骤多一层；
而 802.1X 网络本来就要输用户名+密码，在键盘上配反而最直接。

SD 存历史和配置仍然值得做，挪到 M3 之后。

### M2.5 · API 配置（0.3.0）

原来只有串口 `key/url/model` 三条命令——意味着**离开电脑就没法换 key**。
去学校、换账号、key 泄漏都要插线，这不成立。0.3.0 把它做成设备上的第四页。

聊天页敲 `/api` 进（也可串口 `ui api`），四行：

| 行 | 按 ENTER 干什么 |
|---|---|
| 服务商 | 循环切预设：DeepSeek → 硅基流动 → 保持自定义（连带换 url + 默认模型） |
| API Key | 进输入框，**进来就是空的** |
| 模型 | 循环换该服务商的常用模型（自定义地址才落回手输） |
| 测试 | 用当前配置发一句 `hi`，结果直接写在这一行上 |

三个设计决定，都是被键盘逼出来的：

1. **Key 编辑框进来自动清空**。换 key 是常事，在 30 位字符串里改一个字母几乎不存在；
   填旧值只会逼用户按十几次 DEL。
2. **模型不给手输**。`deepseek-chat` → `deepseek-reasoner` 要删 7 个字再打 9 个，
   在 4 行 135px 的屏上是折磨。改成轮换，一次 ENTER 到位。
3. **测试结果复用那一行**，不弹新页。屏太小，多一层跳转就找不回上下文。

`llm::probe()` 是独立的探活通道：只发 `hi`、不带会话历史（省 token，
也不会因为上文太长把超时算到网速头上）。判据是 **HTTP 200 就算通**——
V4 系列默认开思考，`max_tokens=64` 可能全花在 reasoning 上、正文为空，
那是「通了但没说完」，不是「钥匙不对」。

0.3.0 实测（2026-12-04，真机 COM7）：

| 项 | 结果 |
|---|---|
| 编译 | 1,520,160 B（1.45MB），Flash 48.3%、RAM 22.3% |
| 服务商切换 | `http://192.168.31.208:80…` → `https://api.deepseek.com/v1/chat/completions` |
| 模型轮换 | `deepseek-reasoner` ⇄ `deepseek-chat` |
| Key 编辑 | 输入 9 字节 → 存下 9 字节（没叠加旧值） |
| 探活（假 key 打真服务） | `code=401` → 屏上红字「Key 被拒 (401)」 |
| 探活（mock） | `code=200 ms=788` → 绿字「通 · 788ms · 27 字」 |
| 回归 | **37/37 连跑两轮全过** |

顺带修了验收脚本的一个真缺陷：它原来假设设备开局就是对的配置，
手工调试改过 url/key 之后 A~C 组会集体报错，看起来像固件坏了。
现在脚本自己铺床（强制设 mock 地址 + 清历史 + 回聊天页），不依赖上一轮留下什么。

### M2.6 · 0.3.2：三个真机缺陷（用户报「/api 和 fn+a 都没用」）

**1）API 页画了但不推屏 —— 这是「点了没反应」的真正原因。**

`chat::render()` / `netcfg::render()` 末尾都有 `ui::commit()`，只有 `apicfg::render()`
漏了。后果极隐蔽：状态机完全正常（`stat` 里 `screen=api scr=2`、`apisel` 跟着按键走），
只有屏幕停在聊天页不动。用户看到的就是「按键没反应」，于是再按一次、再按一次。
现在把绘制拆成 `paint()`（只画 canvas）+ `render()`（= paint + commit），
从结构上防止再漏。

**2）`efontCN_10` 里没有汉字字模 —— 中文被画成「缺笔画」。**

拿 10px 字号画中文，「开头」显示成「开六」、「控制台复制」上半截没了。
`ui::small()` 改成按内容选字号：纯 ASCII 仍用 10px 保持紧凑，出现汉字自动换
`efontCN_12`。WiFi 页的「密码 / 用户名」、API 页的「服务商 / 模型 / 测试」
一起恢复可读（`netcfg.cpp` 的行距本来就是按 12px 留的，没被挤乱）。

**3）排查工具自身的两个陷阱（差点把结论带偏）。**

- `tools/dev.py` 一开串口就会把设备复位 → 抓出来的「截图」永远是重启后的聊天页，
  看起来像修复没生效。判据：`stat` 里 `heap` 变回 178KB 就是刚重启过。
- `read_line()` 把 `ser.timeout` 改成 30 秒且不还原 → 后面每条命令都要多等 30 秒，
  看起来像固件卡死。已在读完帧后还原成 1 秒。

新增 `kbdlog on`：每次按键打印 `KB fn= del= ent= tab= scr= word=`。
「按键没反应」这类问题必须能一次分清是没进来、进了没切页、还是切了没推屏。

0.3.2 实测（2026-12-04，真机 COM7）：

| 项 | 结果 |
|---|---|
| 打包 | 1,524,320 B，分区剩 47KB，sha256 `ca46fb54…` |
| `/api`、`fn+a` | 两种入口都进到 API 页并**真的推屏**（截图 `screen-api.png`） |
| 四行交互 | 选行 → 服务商确认页 / Key 编辑 / 模型轮换 / 探活全通 |
| 探活 | `ok=1 code=200 ms=646` → 屏上「通 · 646ms · 78 字」 |
| 中文小字 | WiFi 列表、PSK 表单、EAP 双字段表单文字完整 |
| 验收 | **42/42 通过**（含真实 DeepSeek 流式回复、两页 fn+DEL 退出） |

### M3.5 · 拼音输入法（0.3.3）

目标很明确：**在设备上直接打中文**，不靠手机、不靠转写。

#### 词库放哪儿：试过三条路，只有 flash 尾部走得通

| 方案 | 结果 |
|---|---|
| 塞进固件 | 不行。词库 1.3MB，app 槽 1536KB 已被固件吃到只剩 5KB |
| 串口灌 SD | 不可靠。USB CDC 没有流控，900KB 的文件必坏：`put` 盲发会在驱动里静默丢字节，加了「每 512B 回执」也只是把坏点往后推（实测 300KB 过、900KB 坏） |
| **写进 flash 尾部** | ✅ esptool 自带分帧+校验，1.3MB 7.7 秒，回读逐字节一致 |

flash 尾部这块是读分区表量出来的：`app0` 到 `0x160000`、`coredump` 到 `0x170000`、
`capcha` 到 `0x2F0000`，**`0x2F0000..0x800000` 共 5.06MB 没有任何分区**。
词库放 `0x300000`：`py.idx` 原文件 + 紧跟 `py.dat`，固件按
`datBase = base + 32 + nKeys*28` 算数据段起点，随机读走 `esp_flash_read`。

> 注意：整片刷写（M5Burner 的 full.bin）会覆盖这 5MB，刷完要重跑 `tools/flash_pydict.py`。
> Launcher 装 app 只写自己的分区，词库不受影响。

#### 词库怎么来

`tools/make_pinyin_dict.py`：pypinyin 出单字读音（多音字按前两个读音挂），
jieba 的词频表出词组，按词频排序，生成

- `py.idx`：32B 头 + N 条 28B 定长记录（16B key + 4 个偏移/长度），按 key 升序
- `py.dat`：字符块 + 词组块（UTF-8，换行分隔）

实测 33,384 个键 / 41,079 个词 / 1.30MB。拼音里的 `ü` 统一写成 `v`，
带调号的字符先 NFD 拆掉再过滤（`pinyin_dict` 里混着 `ê`、`à` 这类非 ASCII）。

#### 键盘怎么用

| 键 | 作用 |
|---|---|
| 字母 | 进拼音缓冲，输入框显示「拼 nihao」 |
| `1`–`4` | 直接选当前页第 N 个候选 |
| `;` `.` | 候选左右移 |
| `TAB` | 翻页（一屏 4 个，`ni` 有 10 页） |
| `空格` | 上屏当前候选 |
| `DEL` | 删拼音字母 |
| `空格` 无拼音 | 正常打空格 |
| `fn` + `空格` | 中英切换（切英文后字母原样进输入框） |
| `ENTER` | 有拼音先上屏，没拼音才发送 |

`/` 开头的输入强制走英文，否则 `/api`、`/new` 这些命令打不出来。

#### 检索策略（打一半也得有词）

1. 整串精确命中（`nihao` → 你好）
2. 否则前缀扫描（`nih` → 你好…）
3. 否则找「最长且本身是词的前缀」（`jintiantianqi` → 今天，剩下 `tianqi` 留在缓冲里接着打）
4. 否则取最长音节（`wo` → 我、握、窝…）

单键延迟实测 40–57ms（含整屏重绘），可以接受。

#### 验收

`python tools/test_capchat.py`：**52/52**，其中 H 组 10 条专测输入法
（词库来源与规模、打 nihao 出「你好」、数字键上屏、连续组字、DEL 删字母、
TAB 翻页、fn+空格来回切换）。全程走按键分发，不直接塞字符串。

### M3.6 · 中文/英文界面 + 帮助页（0.3.4）

**为什么要做**：中文输入法上了以后，屏上文案还是硬编码中文。给英文用户（或者只是想练英文的）一套纯英文界面，成本很低——真正贵的是字体，不是文案。

#### 语言表怎么放

`src/i18n.h` 用一张 X-macro 单表，中英两列写在一起：

```cpp
#define I18N_TABLE(X) \
    X(S_CHAT_TITLE,   "聊天",              "Chat") \
    X(S_HELP_TITLE,   "帮助",              "Help") \
    ...
```

`static_assert` 保证两列条数相等，加词条只改一行。绘制时一律 `ui::cn(x, y, col, i18n::T(i18n::S_CHAT_TITLE))` 现取，
**不许缓存 `const char*`**——缓存了切语言就还是老字符串。

语言存 NVS 命名空间 `capchat` 的 `lang` 键，重启保持（实测 `reboot` 后 `stat` 仍是 `lang=English`）。

#### 三个切换入口

| 入口 | 说明 |
|---|---|
| 帮助页 `ENTER` | 光标在「中文 / English」两格上点，改完立刻重绘整页 |
| `/lang` | 聊天页一步切，不用先 `fn+h` 再 `ENTER`（键盘上没有 ESC，两步很多人找不到） |
| `fn` + `h` | 从聊天页直接进帮助（也是发现功能的地方） |
| 串口 `lang [zh\|en]` | 验收脚本和排查用，切完立即重绘当前页 |

帮助页 3 页，`TAB` 翻页循环，`fn+DEL` 退回聊天：第 1 页基本操作、第 2 页快捷键与斜杠命令、
第 3 页输入法（字母是拼音、`1`–`4` 选字、`;` `.` 移动、`空格` 上屏、`DEL` 删拼音、装词库的办法）。

#### 省出来的 155KB 是这次的关键

改语言之前，固件只剩 5.4KB 空间，连一张多语言表都塞不下。查下去发现 `ui::small()` 一直用
`fonts::efontCN_10`——**10px 的 efont 里根本没有汉字字模**（汉字会画成「开六」这种残笔画），
所以中文一律走 12px。既然 10px 那份全 CJK 点阵实际用不上，整份删掉：

| 项 | 改前 | 改后 |
|---|---|---|
| 固件 | 1,567,089 B | 1,412,249 B |
| 分区余量（capcha 1536KB） | 5.4 KB | **160 KB** |

代价是所有小字统一成 12px，`smallWidth()` / 各行行距 / 候选条格宽都跟着重排了一遍。
`efontCN_10` 仍可作纯 ASCII 兜底，但**不要再拿它画中文**。

#### 顺手修的两处

- **词库基址 `0x300000` → `0x500000`**。`0x300000` 只在 Launcher 的分区表下是空的；
  换成 `huge_app` 布局（`app0` 3072KB + spiffs + coredump）后正好压在 `spiffs` 上，实测丢过词库。
  `0x500000` 是两种布局下都空着的唯一大块地址（8MB flash）。
- **词库里「硅基流动」这类值也要跟语言走**（英文界面显示 `SiliconFlow`）。只翻标签不翻值，
  英文界面上会冒出一块中文，看着像没翻完。
- **`stat` 的 `help=` 以前不管在哪一页都印 `1/3`**，排查时看着像人在帮助页，白绕过一次。
  现在不在帮助页报 `help=-`。
- **`cnFit` 超宽是「截断 + `..`」不是缩字号**，所以英文那列（往往比中文长一倍）必须按量宽写短。
  帮助页第 2 页那行斜杠命令为此改成 `/api /wifi /help /lang`，没塞 `/new`。

#### 验收

`python tools/test_capchat.py`：**63/63**。I 组 7 条：切英文后 `stat` 报 `lang=English`、
帮助页能进且停在第 1 页、`TAB` 翻到第 2 页、三页翻完循环回第 1 页、帮助页 `ENTER` 切回中文、
`fn+DEL` 退聊天、语言来回切且重启后不丢。J 组 4 条：`/lang` 在聊天页切英文且停在聊天页、
再打一次切回中文、帮助页第 2 页排版截图、不在帮助页时 `stat` 报 `help=-`。
六张屏（中/英 × 3 页）全部人工看过，无重叠、无出界、无省略号。

### M3.7 · 上架 M5Burner：整片镜像 + 自检（0.3.4 打包）

上架和本地烧录是两件不同的事，差别全在**烧录地址**和**词库**。

#### 三个文件，别传错

| 文件 | 谁用 | 写哪 |
|---|---|---|
| `CapChat-<v>-full.bin` | **M5Burner / WebBurner** | `0x0` 整片（6.24 MiB） |
| `CapChat-<v>-full-lite.bin` | 备用（无词库） | `0x0`（1.38 MiB） |
| `CapChat-<v>-app.bin` | M5Launcher / esptool | `0x10000` |

传 app-only 给 Burner 会直接报 `Invalid image block, can't boot` —— 它从 0x0 开始整片写，
前半截是空的。

#### 词库必须焊进镜像

中文输入靠 flash 尾部 `0x500000` 的 1.3MB 词库。Burner 用户没有 esptool、跑不了
`flash_pydict.py`，镜像里不带词库的话，装完的中文输入是死的。所以合并段是：

```
0x000000 bootloader.bin
0x008000 partitions.bin
0x00E000 boot_app0.bin
0x010000 firmware.bin
0x500000 pydict.bin        ← 1.30MB，py.idx + py.dat 首尾相接
```

空洞补 `0xFF`，和 `esptool merge_bin` 一致。整片 6.24 MiB，8MB flash 装得下，擦写约 27 秒。

#### 出包脚本自带 11 项静态自检

`python tools/capchat_release.py 0.3.4` 会验：bootloader/app 的 `0xE9` 头、分区表 `0xAA50` 魔数、
otadata 段长、app 段与 app.bin 字节一致、词库 `PYD1` 魔数与整段完整、app0 装得下固件、
词库不与任何分区重叠 —— 以及**NVS 区必须全是 `0xFF`**。

最后一条是防止把自己的 WiFi 密码和 API key 打进公开发布的文件里。开发机上这两样都在
NVS 里躺着，一次手滑就会随镜像发出去。

#### 上架前在真机上按 Burner 的方式验一遍

不是「烧 app 分区测过了」就行。整片烧会换掉 bootloader 和分区表，行为可能不同：

```bash
# 1) 先备份 NVS（里面有 WiFi 密码和 API key）
esptool --chip esp32s3 -p COM7 --before usb_reset read_flash 0x9000 0x5000 backup/nvs.bin
# 2) 按 Burner 的方式烧整片
esptool --chip esp32s3 -p COM7 --baud 921600 --before usb_reset \
        write_flash --compress 0x0 release/capchat-0.3.4/CapChat-0.3.4-full.bin
# 3) 把 NVS 还回去，WiFi 和 key 就都回来了
esptool --chip esp32s3 -p COM7 --baud 921600 --before usb_reset write_flash 0x9000 backup/nvs.bin
```

0.3.4 就是这么验的：烧完 63/63 全过，词库从镜像里读得到，`IME root=open-fail keys=33384`
（走 flash 不走 SD），中文输入、真实 DeepSeek 对话都正常。

#### 顺带修掉的三个「偶发」

- **折行每行只排得下 15 个汉字**（本该 18）。原因：折行先按「字节放不下」断行，
  行缓存 48 字节 ÷ 3 = 15。改 64 字节后宽度说了算，一屏多出 3 个字/行。
- **`esp_flash_read` 偶发失败会让查词答错**。一次失败 → `lowerBound()` 直接返回末尾 →
  精确匹配和前缀扫描同时失效 → 落到「最长词前缀」兜底，打 `zhongguo` 出「中古」。
  现在读三次重试，仍失败则退化成线性扫描，失败次数记在 `ime` 的 `rfail=`。
- **没有词库时输入框什么都不说**，用户按字母没反应以为坏了。现在直接写「没词库 · 只能打英文」。

### M3 · 语音输入（真正的体验分水岭）
- 按住 `SPACE` 录音 → 写 `/rec.wav`（16kHz/16bit/单声道）→ 松手上传 STT → 文字进输入框（可编辑再发）。
- **录音绝不放内存**：15 秒 = 480KB，直接撑爆 heap。边录边写 SD。
- 验收：`stat` 有 `REC sec=4.2 size=134KB`；说「今天上海天气」→ 输入框出现正确文本。

### M4 · TTS + 打磨（可选）
- 只接受 wav 返回的 TTS，I2S 直推喇叭；mp3 就放弃（解码库太占地方）。
- 长按 `ENTER` 重读上一条、左右键切对话、空闲 2 分钟关 WiFi、低电提示。

### M5 · 发布（照 2.0.1 的老流程）
递增版本号 → `release.py --name CapChat` → 封面 → 回归 → 产出 Launcher 用的 `app.bin` 与 Burner 的 `full.bin` → M5Burner **新条目**（不是给 CapLab 发版本，两者是不同固件）。

发布前必须做一次真机装机验收：Launcher 里 CapChat 与 CapLab 2.0.1 来回切换各一次，两边设置都不串。M0 之后每轮加功能都重跑这条，别等到最后。

---

## 6. 坑清单（每条都会真咬人）

1. **无 PSRAM 是全局约束**。`M5Canvas 240×135` 就吃 65KB SRAM，TLS 握手峰值 40KB，两个必须同时活着。任何"先读到内存再处理"的写法（整段音频、整段回复 JSON）都会 OOM。
2. **TLS 校验依赖系统时间**。SNTP 没对上时，证书 "not yet valid" 直接失败。顺序必须是 `WiFi.begin → configTime → 等时间 → 再发请求`。
3. **SSE 的 UTF-8 会跨包断**。一个汉字 3 字节，`data:` 行被 TCP 切成两段时直接渲染就是乱码。做法：按字节追加到行缓冲，渲染前扫尾部，把不完整的多字节序列留到下一次。
4. **HTTPClient 默认超时 5 秒**。流式生成轻松超，必须 `setTimeout(30000)` 或在循环里 `readBytes` 非阻塞轮询。
5. **中文换行不能按字节切**。复用 `ui::cnWidth()` 逐 code point 累加，超宽才换行。
6. **`String` 拼请求体会造成堆碎片**。6 轮历史拼 JSON 十几 KB，反复 alloc/free 几百次后 heap 就碎了。用预留容量的固定缓冲 + 手写转义（`"` `\` 换行 控制字符）。
7. **WiFi 中断会拖慢键盘响应**。网络任务钉在 core 0，UI 留 core 1；`xQueueSend` 传增量文本，别共享 String。
8. **每来一个 token 就 commit() 会闪**。限帧：100ms 或行尾才推屏。
9. **SD 与 EXT 排针共用 G40/G39/G14**。本固件不用 CC1101 所以没事，但**别把 `hal/units/*` 的任何初始化带过来**，否则 SPI 抢引脚。
10. **api_key 是明文**。NVS 和 SD 上都不加密，能做的只有轻量混淆（固定 key XOR）。别在 README 里假装它是安全的，设备丢了 key 就漏了，建议用限额 key。
11. **ES8311 麦克风在 M5Unified 0.3.0 上是否开箱可用需实测**。不行就走裸 I2S：SCLK=G41 / ASDOUT=G46 / LRCK=G43 / DSDIN=G42 + ES8311 的 I2C 寄存器配置（地址 0x18，和 CapLab 里的音频器件同一颗）。M3 第一件事就是验证这条。
12. **每个页面 render 的最后一行必须是 `ui::commit()`**。apicfg 漏了这一句，状态机全对、串口全对，屏幕就是不动（0.3.2 修的）。新加页面照抄 `paint()` + `render()` 两段式。
13. **`efontCN_10` 没有汉字字模**，中文只能用 `efontCN_12`（`ui::cn` / `ui::cnFit`）；`ui::small` 已按内容自动切字号，直接写中文也不用担心。
14. **「按键没反应」先看 `kbdlog on`**。它把 fn/del/ent/tab/当前页/word 全打出来，一眼分清是按键没进来、进了没切页、还是切了没推屏。
15. **dev.py 开串口会复位设备**。抓图前先 `stat`：`heap≈178KB` 说明刚重启，画面是聊天页而不是你要的页。
16. **USB CDC 没有流控，一次灌几百 KB 必丢字节**。症状极具欺骗性：长度对、CRC 不对，或者干脆卡在等字节（我为此绕了三轮）。1.3MB 的词库最后是 esptool 写进 flash 尾部的；抓屏也改成了「240B 一块 + 每块 CRC + 缺块点名单发（`chunk <i>`）」，否则 20KB 的 base64 一丢字符整帧报废。
17. **SD 卡上电要几百毫秒才肯应答**。开机时 `SD.begin()` 第一次几乎必挂，`sdinit` 再来一次就成功。所以 `ime::begin()` 是「外层重试 6 次 + 内层降速 20M/10M/4M」，别只试一次就断定没卡。
18. **别急着把挂不上的卡怪成 exFAT**。这块 30GB 卡是好的（Launcher 一直在用），我第一次误判成 exFAT 不兼容，实际只是时序。判卡好坏看 `sd` 输出的 `type=` 与根目录列表，不要凭容量猜格式。
19. **多语言必须走 X-macro 单表**。文案散落在各页面里，翻漏一两条没人看得出来，等用户截图过来才发现半句中文。`static_assert` 卡住两列等长，`T()` 现取不缓存指针。
20. **删字体比删代码省得多**。`efontCN_10` 那份全 CJK 点阵占 155KB，而它连汉字字模都没有——白白吃掉了整个分区余量。腾空间先看 `pio run` 的 Flash 数和字体引用，别急着砍功能。
21. **值也要跟着语言走**。服务商名（`硅基流动` / `SiliconFlow`）、预设模型名这些"看起来是数据"的字符串，英文界面下照样得换，否则一句中文夹在英文里格外扎眼。
22. **USB stub 会时好时坏，必须能自己退一级**。这台机器枚举的是 ESP32-S3 原生 USB-CDC：
    stub 起得来、但读 flash ID 没响应（`Unable to verify flash chip connection`），
    换 `--before usb_reset` 有时管用有时不灵，`--no-stub` 一直能通。
    所以 `flash_capchat.py` / `flash_pydict.py` 都是「先 stub 快烧，失败自动退回 ROM 模式」。
    ⚠️ ROM 模式**不支持 `--compress`**（`Failed to enter compressed flash mode / Flash download mode`），
    退回去时别带这个参数，否则照样失败。
23. **整片烧录前先备份 NVS**（`0x9000` 长 `0x5000`）。里面有 WiFi 密码和 API key，
    整片镜像里这两样是 `0xFF`，刷完就没了。备份完再烧、烧完再写回去，配置原样回来。
24. **验收脚本会污染自己的备份**。跑到一半被 Ctrl-C / 超时杀掉时，设备上留着的是测试用的
    假 url + 假 key；下一次开头的 `cfgsave` 就把「假配置」当成真配置存起来，
    之后 `cfgrestore` 还原出来的还是假的（真 key 就这么丢过一次，最后从刷机前的 NVS 备份里捞回来）。
    现在：`cfgsave` 前先看当前配置像不像假的（含 `test-key` 或 `192.168.`），像就跳过；
    整个 main 包 try/finally，异常退出也尝试 `cfgrestore`。
25. **验收脚本的重试会多按一次键**。`expect` 拿不到 token 时会重发命令，而 `type` / `pick`
    是改状态的 —— 重发等于多打一个字符（表现为 `INPUT 13 你好中国1`）。
    改状态的用例要么用 `cmd`（只补读不重发），要么整段重来（清状态再跑一遍）。
26. **命令之间要清接收缓冲**。不清的话 `expect` 可能匹配到上一条命令的旧行，
    失败项每次都不一样（`ime` 读成上一次的 `IME on=1`）。每个命令发送前 `reset_input_buffer()`。


---

## 7. 需要你拍板的两件事

| # | 问题 | 我的默认建议 |
|---|---|---|
| 1 | 语音输入（M3）现在就排进计划，还是先只做键盘版看手感？ | 排进去。中文没语音就没法用 |
| 2 | 主力 API 用 DeepSeek 还是硅基流动？ | DeepSeek 聊天 + 硅基流动语音。两套 key，都是 OpenAI 兼容协议 |

固件名暂定 `CapChat`（工程目录 `firmware3/`），要换名字随时说。

---

## 8. 启动方式

```bash
# 1. 复制骨架
cp -r firmware2/src/{ui.cpp,ui.h,cfg.h,i18n.h} firmware3/src/
# 2. 建平台配置（去掉 Unit 库、保留 huge_app 分区）
# 3. 先写 M0：net/wifi_mgr + net/llm 的最小版本
cd firmware3 && python -m platformio run -t upload --upload-port COM7
# 4. 串口验收
python ../tools/dev.py stat
python ../tools/dev.py aitest hello
# 5. Launcher 装机验收（M0 必做，不是发布时才做）
#    pio run 出的 firmware.bin → 改名 CapChat-0.1.0-app.bin → 拷到 FAT32 SD 卡
#    Launcher → SD → Install → 启动 → 再切回 CapLab 2.0.1 确认没串
```

M0 跑通之前不要写任何界面代码 —— 那一步会把「TLS 不通 / 内存不够 / 时间没对上」三种病一次暴露干净。
