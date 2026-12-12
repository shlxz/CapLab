// Mirage 视口层：PAL16 索引图 → 屏。
//
// 内存账（这是整套方案的命门，别无脑加）：
//   raw  12032 B  解压输出 = 32B 调色板 + 12000B 4bpp 索引
//   strip 7680 B  16 行条带（240x16 RGB565），转好就推，推完复用
//   合计 19.7 KB —— 比"存一张 240x100 的 RGB565 framebuffer（48KB）"省一半多。
// 代价是只能按 16 行粒度刷新，正好和云端 16x16 的 tile 对齐。
//
// 解压必须走 20KB 栈的临时任务：ROM 的 tinfl_decompress_mem_to_mem 内部在栈上放
// 8.8KB 的 decompressor，loopTask 只有 8192 → 必炸，且 backtrace 指不回来。
// （BookReader 踩过，这里原样搬。）
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace view {

bool begin();          // 分配缓冲；返回 false = 内存不够（会让 main 打印具体数字）
void onDisp(uint32_t seq, int x, int y, int w, int h,
            int fmt, int enc, const uint8_t* data, size_t n, void* user);

void blitAll();                        // 重画全部条带（切回本页时用）
void setSwap(bool on);                 // 条带字节序开关（屏上发粉时切一下就知道）
bool swapOn();
void testPattern();                    // 16 色竖条自检（走 pushImage 同一条路径）
void drawIdle(const char* msg, uint16_t col);  // 无帧时在视口区画提示

// ── 统计（stat / 状态条用）───────────────────────────────
int      fps();         // 端上实测到达帧率（1 秒滑动窗口）
uint32_t lastSeq();
uint32_t lastCrc();     // 最近一帧索引的 CRC32（验收：和云端比）
uint32_t decodeUs();
uint32_t blitUs();
uint32_t frames();
uint32_t badDecode();
uint32_t badHeader();
size_t   bufBytes();    // 本模块占用的 RAM
const uint8_t* data();  // 调色板(32B)+索引，供串口回传做无屏验收

}  // namespace view
