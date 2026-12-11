# BookReader Passport 0.1.0

FoloToy AI Passport（ESP32-C3）上的**离线电子书阅读器**。
书直接编译进固件，插电就能读，不联网、不插卡、不需要电脑。

当前内嵌：《福尔摩斯在霍格沃茨》第 550–700 章，共 **152 章 / 约 148 万字**。

```
app 段   1,314,976 B   （占 ota_1 的 83.6%，能无线刷）
压缩块    739,536 B    （逐章 raw deflate，50.0%）
最长章     13,427 B    （解压缓冲 32 KB 够用）
```

## 装

**无线（推荐）**：把 `BookReader-Passport-0.1.0-app.bin` 放进 Cardputer SD 卡的
`/apfw`，在 AP-Flasher 里选中 → 确定。Launcher 2.2.3 的四道判据全过，装完自动切槽。

**USB**：

```
esptool.py --port COMx --chip esp32c3 -b 921600 write_flash 0x1A0000 \
  BookReader-Passport-0.1.0-app.bin
```

两个入口都要求设备上已经装了 **Passport Launcher**（占 `app0`）。没有 Launcher
也能跑，但那样每次开机都直接进这本书，"回启动器"就没地方回了。

## 用

| 按键 | 正文页 | 目录页 |
|---|---|---|
| ▲ | 上一页（在章首会翻到上一章末页） | 上滚 |
| ▼ | 下一页（在章末会翻到下一章首页） | 下滚 |
| ● 短按 | 打开目录 | 跳到选中章 |
| ● 长按 | 回到本章开头 | **回到启动器** |

进度（章 + 页）自动存 NVS，断电、切槽、刷机都还在。

## 串口命令（115200，USB CDC）

屏是 SPI 单向的（只写不读、没法截图），所以验收一律看串口：

```
stat      当前章/页/总页 + 行数 + 压缩块大小
dump      把当前页的 16 行正文原样打出来   ← "画对了"的唯一证据
toc       列出全部 152 章的标题
ch <n>    跳到第 n 章（1 基）
page <n>  跳到本章第 n 页（1 基）
reboot    存进度并重启
home      切回 Launcher 并重启
```

## 实现要点（改代码前先看这三条）

1. **解压必须跑在独立任务里**。ROM 的 `tinfl_decompress_mem_to_mem()` 内部在栈上
   放一个 `tinfl_decompressor`（约 8.8 KB），而 Arduino 的 loopTask 栈只有 8192 B。
   直接在 loop 里解压会把栈踩穿，症状是：`setup done` 正常、第一帧画得好好的、
   然后 `***ERROR*** A stack overflow in task loopTask`，MEPC 指向 ROM 里的 SPI 写，
   完全指不回解压那一行。这里用 20 KB 栈的临时任务解压，解完 `vTaskDelete`。
2. **输出缓冲不能小于 32 KB**。miniz 的 LZ 字典窗口是 32768；缓冲小于它又不带
   `TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF` 时，tinfl 会把它当环形窗口一圈圈踩出界。
   `cfg::CHAP_BUF` 就是这个 32 KB，别为了省 RAM 往下调。
3. **逐章压缩必然比整本压缩大 22%**（丢跨章上下文）。这是"能随机跳章"的代价，
   换成整本一个流就得整本解压，400 KB SRAM 装不下。要更小只能少装章数：
   `python tools/make_book_data.py --limit 76`（装前 76 章约 370 KB）。

## 数据从哪来

`src/book_data.cpp` 由 `tools/make_book_data.py` 从原始的 `merged_*.txt` 生成，
不要手改。**书源（微信 temp 里的 book.zip）会被清掉**，所以：

```
python tools/export_book_data.py     # 从 book_data.cpp 反解出 152 章明文到 temp/book_export/
```

这是数据唯一回来的路。改了书要重新生成数据再出包。

## 验收记录（2026-12-11，COM6 实机）

```
BookReader v0.1.0 章数=152 压缩块=739536 最长章=13427
layout rows=321 pages=21
setup done
first frame ok  stack_free=6520
```

- 第 1 章第 1 页：`第550章 守住男人的尊严` / `“夏洛克？”` / `当卢多·巴格曼先生用另类的方式宣布`…
- `ch 60` → `rows=309 pages=20`；`page 7` → 正文为"斯莱特林桌子旁站起来…"
- `reboot` 后 `stat` 仍是 `ch=60/152 page=7/20`（页码恢复，修过一个"只存章不存页"的 bug）
- `ch 0` / `ch 999` / `page 99` 一律拒绝，不崩
- `home` → `gotoLauncher: reboot` → Launcher 2.2.3 → `launcher: healthy`
