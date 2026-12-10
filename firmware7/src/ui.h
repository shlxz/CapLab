// 绘图层（竖屏 240x320，**直写屏，没有离屏画布**）
//
// 为什么不照搬 CapTalk 的 M5Canvas：那边是 ESP32-S3 + 8MB flash + 240x135，
// 整屏 canvas 才 64.8KB，随便拿。这里是 ESP32-C3、**没有 PSRAM**，
// 240x320x16bpp = 150KB —— 拿得出来也很可能让 WiFi 栈起不来。
// 所以：
//   · 所有绘制直接落屏（LovyanGFX 内部按窗口写，开销可接受）
//   · 整帧用 startWrite()/endWrite() 包住，减少 CS 翻转
//   · 重绘靠脏标记 + 节流，不是每轮 loop 全刷
//
// 代价是没有"先画完再一次性推屏"，快速滚动时可能看到撕裂。这在一台
// 240x320 的小设备上可以接受；真要消掉，得加一条 240x32 的条带 sprite（15KB），
// 留了 ui::flushBegin/End 两个钩子就是为以后换条带方案用的。
#pragma once
#include <stdint.h>
#include "cfg.h"

namespace ui {

bool begin();
void clear(uint16_t c = cfg::BG);

// 整帧包一层：减少 SPI CS 翻转，也方便以后换成条带 sprite 方案
void frameBegin();
void frameEnd();

// ── 文字：全项目只用 efontCN_12 ─────────────────────────
// ★ 实现是**整串一次 drawString**，不逐字符画。
//   逐字符版（每个字一次 drawString + textWidth）在满屏气泡时一帧要 400~470ms：
//   主循环被压到 2 圈/秒，按键延迟半秒、录音断供（实测"按住只录到 0.16 秒"）。
//   整串一次绘制后一帧降到几十毫秒。中英混排的字距由库自己排（比手工逐字紧 1px），
//   这个可以接受 —— 这台设备没有 PSRAM，靠逐字绘制的慢帧会直接拖死音频。
void cn(int x, int y, uint16_t col, const char* s);
int  cnWidth(const char* s);
void cnFit(int x, int y, int maxW, uint16_t col, const char* s);

// ── 形状 ──────────────────────────────────────────────
void panel(int x, int y, int w, int h, uint16_t fillCol, uint16_t border, int radius = 4);

// ── 折行 ──────────────────────────────────────────────
constexpr int ROW_LEN = 72;      // 72 字节 ≈ 24 汉字，远大于 224px 能排的 18 个
constexpr int ROW_MAX = 20;

// 按字符折行；最多写 maxRows 行到 out，返回**总行数**（可能 > maxRows）。
int wrap(const char* s, int maxW, char (*out)[ROW_LEN], int maxRows);
int linesOf(const char* s, int maxW);

// ── 状态条 / 提示 ─────────────────────────────────────
void statusBar(const char* idHex, const char* mid, bool online, int bat);
void toast(const char* msg, uint16_t col);
void drawToast();
bool toastActive();

// ── 主题色（设置里的"外观"）──────────────────────────
// 所有新界面都用 ui::accent()，不要直接写 cfg::ACCENT ——
// 否则换主题时总有一半控件不跟着变。
void     accent(uint16_t c);
uint16_t accent();

// ── 列表 / 框架（Launcher 2.0 起的统一骨架）──────────
// 顶条：标题 + 右对齐的小字（版本 / 电量 / 计数）
void hdr(const char* title, const char* right);
// 底条：两行操作提示（第二行可空）
void ftr(const char* l1, const char* l2 = nullptr);
// 列表行：sel = 高亮；right = 右对齐的值；dimTxt = 置灰（不可用项）
void listRow(int y, int h, bool sel, const char* text, const char* right, bool dimTxt = false);
// 进度条：pct 0..100
void bar(int x, int y, int w, int h, int pct, uint16_t fill);
// 细滚动条：total/vis/first 用"项"计
void scroll(int x, int y, int h, int total, int first, int vis);
// 确认框：盖在内容区中央（调用方负责背景已画好）
void modal(const char* title, const char* l1, const char* l2, const char* okTxt);
// 键位图标：dir 0=上 1=下
void tri(int x, int y, int dir, uint16_t col);
void dot(int cx, int cy, uint16_t col);
// 大号拉丁字（启动屏用；只有 ASCII，中文请用 cn）
void bigText(int x, int y, uint16_t col, const char* s);
int  bigWidth(const char* s);

// ── 电量（CW2017 @0x63）───────────────────────────────
// 缓存 15 秒：每次读 I2C，聊天页 200ms 重绘一次，等于每秒读五次总线，
// 而 ES8311 在同一条线上 —— 偶发争用会把主循环拖住。
int battery();        // -1 = 读不到
int batteryMv();      // -1 = 读不到

}  // namespace ui
