#include "view.h"

#include <Arduino.h>
#include <M5Cardputer.h>
#include <esp_heap_caps.h>
#include <string.h>

#include "../net/relay.h"
#include "cfg.h"
#include "esp32s3/rom/miniz.h"

namespace view {

// ── 缓冲 ────────────────────────────────────────────────
static uint8_t* s_raw = nullptr;                       // 调色板(32B) + 索引(11520B) = 11552
// 本帧压缩数据的**私有副本**：relay 的 s_payload 在收到下一帧时会被就地覆盖，
// 而超时被"放弃"的解压任务仍在读它 → 脏输出 + 两个任务同时写 s_raw。
// 复制一份 3KB 的代价换来这个任务彻底自洽（12KB 缓冲，deflate 最坏也就 raw+几字节）。
static uint8_t* s_in = nullptr;
static size_t   s_inCap = 0;
static uint16_t s_strip[cfg::STRIP_PX];                // 条带：STRIP_ROWS 行 RGB565

// 调色板在内存里是**小端 uint16**（云端 struct.pack("<16H")），而 ST7789 收的是**大端字节流**。
// pushImage 默认按 _swapBytes=false 把内存字节原样发出 → 高低字节互换 → RGB565 的 R5 跑到
// B5 的位置，红蓝对调，整屏发粉。修法是推条带时显式 swap；不能动全局 setSwapBytes，
// 那会把 fillRect/drawString 的纯色也一起交换（红变蓝）。
static bool s_swap = true;

// ── 状态 ────────────────────────────────────────────────
static uint32_t s_frames = 0, s_badDec = 0, s_badHdr = 0;
static uint32_t s_lastSeq = 0, s_lastCrc = 0;
static uint32_t s_decodeUs = 0, s_blitUs = 0;
static uint32_t s_stamp[16] = {0};
static uint32_t s_stampN = 0;

// ── CRC32（验收用：端上算，云端对）──────────────────────
static uint32_t crc32(const uint8_t* p, size_t n) {
    uint32_t c = 0xFFFFFFFFu;
    while (n--) {
        c ^= *p++;
        for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xEDB88320u & (-(int32_t)(c & 1)));
    }
    return c ^ 0xFFFFFFFFu;
}

// ── 解压：独立 20KB 栈任务 ──────────────────────────────
// job 必须是**静态单例**：以前是 unpackInTask 的栈变量交给 xTaskCreate，
// 超时 return 后栈帧失效，任务还在往已复用的栈和 s_raw 里写 → 未定义行为
// （不是"只丢一帧"）。现在改成单例 + busy 标志，超时只置 abandon，等任务自己退。
struct UnpackJob {
    const uint8_t*    src;
    uint32_t          srcLen;
    uint32_t          outCap;
    volatile int32_t  state;   // -1 待办 / -2 解压失败 / -3 被放弃 / >=0 实际输出长度
};

static UnpackJob      s_job;
static volatile bool  s_jobBusy = false;

static void unpackTask(void* arg) {
    UnpackJob* j = (UnpackJob*)arg;
    const size_t r = tinfl_decompress_mem_to_mem(
        s_raw, j->outCap, j->src, j->srcLen,
        TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
    // 被放弃的帧不再写 state，上层已按失败处理；s_raw 反正不会被贴出去
    if (j->state == -1)
        j->state = ((int32_t)r == (int32_t)j->outCap) ? (int32_t)j->outCap : -2;
    s_jobBusy = false;
    vTaskDelete(nullptr);
}

static int32_t unpackInTask(const uint8_t* src, uint32_t srcLen, uint32_t expect) {
    if (s_jobBusy) return -2;      // 上一帧的解压任务还没退，直接丢这一帧（s_raw 正被写）
    s_job.src = src;
    s_job.srcLen = srcLen;
    s_job.outCap = expect;
    s_job.state = -1;
    s_jobBusy = true;
    if (xTaskCreate(unpackTask, "vunpack", 20480, &s_job, 5, nullptr) != pdPASS) {
        s_jobBusy = false;
        return -2;
    }
    // 正常 12KB / 240MHz 约 4~8ms，500ms 只是硬保险
    for (int i = 0; i < 500 && s_job.state == -1; ++i) delay(1);
    if (s_job.state == -1) {
        Serial.println("unpack timeout, frame abandoned");
        s_job.state = -3;          // 迟到不再改状态；s_jobBusy 由任务退出时清
        return -2;
    }
    return s_job.state;
}

// ── 贴图：16 行一条带 ───────────────────────────────────
static inline const uint8_t* idxBase() { return s_raw + cfg::PAL_BYTES; }
static inline const uint16_t* palBase() { return (const uint16_t*)s_raw; }

static void blitRibbon(int y0, int rows) {
    const int rowBytes = cfg::VIEW_W / 2;
    const uint8_t* src = idxBase() + (size_t)y0 * rowBytes;
    const uint16_t* pal = palBase();
    uint16_t* dst = s_strip;
    for (int r = 0; r < rows; ++r) {
        for (int c = 0; c < rowBytes; ++c) {
            const uint8_t b = src[c];
            *dst++ = pal[b >> 4];
            *dst++ = pal[b & 0x0F];
        }
        src += rowBytes;
    }
    auto& d = M5Cardputer.Display;
    // writePixels(const uint8_t*, len, swap) 的 len 是**像素数**不是字节数（我按字节传过，
    // 等于每带发两倍数据 → 整块错位成彩色雪花）。pushImage 内部就是
    // setAddrWindow + writePixels(uint16_t*, w*h, _swapBytes)，语义最明确，改回它；
    // setSwapBytes 是全局状态，只在 pushImage 前后切换，别影响 fillRect/drawString 的纯色。
    d.setSwapBytes(s_swap);
    d.pushImage(0, cfg::VIEW_Y + y0, cfg::VIEW_W, rows, s_strip);
    d.setSwapBytes(false);
}

void setSwap(bool on) { s_swap = on; blitAll(); }
bool swapOn() { return s_swap; }

// 自检图案：16 个纯色竖条，**走和真画面完全相同的路径**（s_strip + pushImage）。
// 纯色块用 fillRect 画测不出字序问题（那条路径内部按值处理永远对），必须过 pushImage。
// 屏上从左到右应是：黑 白 红 绿 蓝 黄 青 品红 灰…
// 如果第 3 条是蓝、第 5 条是红 → 就是字节序反了，swap 切一下即可。
void testPattern() {
    static const uint16_t T[16] = {
        0x0000, 0xFFFF, 0xF800, 0x07E0, 0x001F, 0xFFE0, 0x07FF, 0xF81F,
        0x8410, 0xC618, 0x7BEF, 0x39E7, 0xAD55, 0x632C, 0x2D7F, 0x5146};
    for (int r = 0; r < cfg::STRIP_ROWS; ++r)
        for (int c = 0; c < cfg::VIEW_W; ++c)
            s_strip[r * cfg::VIEW_W + c] = T[(c / 15) % 16];

    auto& d = M5Cardputer.Display;
    d.setSwapBytes(s_swap);
    for (int y = 0; y < cfg::VIEW_H; y += cfg::STRIP_ROWS)
        d.pushImage(0, cfg::VIEW_Y + y, cfg::VIEW_W, cfg::STRIP_ROWS, s_strip);
    d.setSwapBytes(false);
}

void blitAll() {
    if (!s_raw) return;
    for (int y = 0; y < cfg::VIEW_H; y += cfg::STRIP_ROWS) blitRibbon(y, cfg::STRIP_ROWS);
}

// ── 无帧占位 ────────────────────────────────────────────
void drawIdle(const char* msg, uint16_t col) {
    auto& d = M5Cardputer.Display;
    d.fillRect(0, cfg::VIEW_Y, cfg::VIEW_W, cfg::VIEW_H, cfg::BG);
    d.setTextColor(col, cfg::BG);
    d.setTextDatum(middle_center);
    d.setFont(&fonts::Font0);
    d.drawString(msg, cfg::VIEW_W / 2, cfg::VIEW_Y + cfg::VIEW_H / 2);
    d.setTextDatum(top_left);
}

// ── 收帧 ────────────────────────────────────────────────
void onDisp(uint32_t seq, int x, int y, int w, int h,
            int fmt, int enc, const uint8_t* data, size_t n, void*) {
    (void)x; (void)y;
    if (w != cfg::VIEW_W || h != cfg::VIEW_H || fmt != 1 || enc != 1) {
        if (s_badHdr < 20)
            Serial.printf("DISP bad geom %dx%d fmt=%d enc=%d (want %dx%d 1/1)\n",
                          w, h, fmt, enc, cfg::VIEW_W, cfg::VIEW_H);
        s_badHdr++;
        return;
    }
    if (!s_raw) return;

    if (s_in && n > s_inCap) {
        if (s_badDec < 20)
            Serial.printf("DISP payload %u > inCap %u, dropped\n",
                          (unsigned)n, (unsigned)s_inCap);
        s_badDec++;
        return;
    }
    const uint8_t* src = data;
    if (s_in) { memcpy(s_in, data, n); src = s_in; }   // 分配失败就退回直接指针（老行为）

    const uint32_t t0 = micros();
    const int32_t got = unpackInTask(src, (uint32_t)n, cfg::RAW_BYTES);
    const uint32_t t1 = micros();
    if (got != (int32_t)cfg::RAW_BYTES) {
        s_badDec++;
        Serial.printf("unpack fail n=%u got=%d expect=%u\n",
                      (unsigned)n, (int)got, (unsigned)cfg::RAW_BYTES);
        return;
    }

    blitAll();
    const uint32_t t2 = micros();

    s_decodeUs = t1 - t0;
    s_blitUs = t2 - t1;
    s_lastSeq = seq;
    // CRC 覆盖「调色板 + 索引」全部 11552B：只算索引的话，调色板字节序错了
    // 颜色会全崩而 CRC 依然对得上（都是灰阶时甚至肉眼看不出）。
    s_lastCrc = crc32(s_raw, cfg::RAW_BYTES);
    s_frames++;
    s_stamp[s_stampN++ & 15] = t2;

    relay::sendAck(seq);
}

// ── 统计 ────────────────────────────────────────────────
int fps() {
    if (s_stampN < 2) return 0;
    const uint32_t n = s_stampN < 16 ? s_stampN : 16;
    const uint32_t oldest = s_stamp[(s_stampN - n) & 15];
    const uint32_t span = s_stamp[(s_stampN - 1) & 15] - oldest;
    if (span == 0) return 0;
    return (int)((n - 1) * 1000000ull / span);
}

uint32_t lastSeq() { return s_lastSeq; }
uint32_t lastCrc() { return s_lastCrc; }
uint32_t decodeUs() { return s_decodeUs; }
uint32_t blitUs() { return s_blitUs; }
uint32_t frames() { return s_frames; }
uint32_t badDecode() { return s_badDec; }
uint32_t badHeader() { return s_badHdr; }
size_t bufBytes() { return cfg::RAW_BYTES + s_inCap + sizeof(s_strip); }
const uint8_t* data() { return s_raw; }

bool begin() {
    // 一次性分配，别在 loop 里 malloc（无 PSRAM，碎片拿不回来）
    s_raw = (uint8_t*)heap_caps_malloc(cfg::RAW_BYTES, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!s_raw) {
        Serial.printf("view: alloc %u failed, free=%u largest=%u\n",
                      (unsigned)cfg::RAW_BYTES,
                      (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                      (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
        return false;
    }
    memset(s_raw, 0, cfg::RAW_BYTES);
    s_inCap = 12288;               // 11552 的 deflate 输出上限（stored 块只多几字节）
    s_in = (uint8_t*)heap_caps_malloc(s_inCap, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!s_in) {
        Serial.printf("view: alloc in %u failed, free=%u\n", (unsigned)s_inCap,
                      (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    }
    // 调色板先给一套灰阶，首帧到达前不至于全黑
    uint16_t* pal = (uint16_t*)s_raw;
    for (int i = 0; i < 16; ++i) {
        const uint8_t v = (uint8_t)(i * 17);
        pal[i] = cfg::rgb(v, v, v);
    }
    return true;
}

}  // namespace view
