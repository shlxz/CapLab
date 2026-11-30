#include "hal/units/ir.h"

#include <Arduino.h>
#include <driver/rmt.h>
#include <string.h>

#include "hal/grove_port.h"
#include "i18n.h"

namespace hal {
namespace ir {

// 实测值，别改：Grove 口只有这两根信号线
static constexpr uint8_t PIN_RX = 2;   // SDA
static constexpr uint8_t PIN_TX = 1;   // SCL

// 帧结束判定：NEC 帧内的最大间隔是 1.69 ms（逻辑 1 的 space），
// 帧与帧之间至少 20 ms。取 45 ms 既不会把一帧劈成两半，也不用等太久。
static constexpr uint32_t FRAME_GAP_MS = 45;

// 毛刺门限：接收头 AGC 抖动会有几微秒的假边沿，真实脉冲最短 560 us
static constexpr uint16_t GLITCH_US = 40;

// ── 中断采集缓冲（放 DRAM，ISR 里只做整数赋值）──────────
static volatile uint16_t s_cnt   = 0;
static volatile uint16_t s_dur[MAX_PULSES];
static volatile uint8_t  s_lvl[MAX_PULSES];
static volatile uint32_t s_lastUs = 0;
static volatile uint8_t  s_cur    = 1;   // 空闲电平（接收头输出高）
static volatile uint32_t s_edges  = 0;

static uint32_t s_lastEdgeMs = 0;
static bool     s_armed = false;
static bool     s_held  = false;

static Frame s_last;

static void IRAM_ATTR edgeISR() {
    const uint32_t now = micros();
    const uint32_t d   = now - s_lastUs;
    s_lastUs = now;
    s_edges++;

    // 抖动：丢弃但不改动 s_cur —— 电平没真的翻过去
    if (d < GLITCH_US) return;

    const uint16_t i = s_cnt;
    if (i < MAX_PULSES) {
        s_dur[i] = (d > 60000u) ? 60000u : (uint16_t)d;
        s_lvl[i] = s_cur;
        s_cur    = (uint8_t)gpio_get_level((gpio_num_t)PIN_RX);
        s_cnt    = (uint16_t)(i + 1);
    }
}

// ── NEC 解码 ─────────────────────────────────────────────
// 帧结构：9 ms 载波 + 4.5 ms 空闲，然后 32 位，每位「560 us 载波 +
// 560 us（0）/ 1.69 ms（1）空闲」。最后还有 560 us 收尾载波。
// 接收头把载波段输出成低电平，所以第 0 段就应该是 8500~9500。
static void decode(Frame& f) {
    f.nec = false;
    f.data = 0;
    f.addr = f.cmd = 0;
    f.addrExt = false;

    const int n = f.n;
    if (n < 4) return;

    // 允许前面混进几段噪声：从第一个像帧头的段开始解
    int base = -1;
    for (int i = 0; i + 3 < n; ++i) {
        if (f.dur[i] >= 7500 && f.dur[i] <= 10500) { base = i; break; }
    }
    if (base < 0) return;

    const uint16_t hdrSpace = f.dur[base + 1];
    if (hdrSpace < 3800 || hdrSpace > 5400) return;   // 不是标准 NEC 帧头

    uint32_t v = 0;
    int bits = 0;
    for (int b = 0; b < 32; ++b) {
        const int i = base + 3 + b * 2;
        if (i >= n) break;
        if (f.dur[i] > 1000) v |= (1u << b);   // space 长的就是 1
        ++bits;
    }
    if (bits < 32) return;

    f.nec  = true;
    f.data = v;
    f.addr = (uint8_t)(v & 0xFF);
    f.cmd  = (uint8_t)((v >> 16) & 0xFF);
    // 标准 NEC 的地址高字节是地址反码；不等就是扩展地址的 NEC
    f.addrExt = ((uint8_t)((v >> 8) & 0xFF) != (uint8_t)~f.addr);
}

// ── 收帧 ─────────────────────────────────────────────────
static void harvest() {
    const uint16_t n = s_cnt > MAX_PULSES ? MAX_PULSES : s_cnt;
    s_last.n = (uint8_t)n;
    s_last.edges = (uint16_t)(s_edges > 65535 ? 65535 : s_edges);
    for (uint16_t i = 0; i < n; ++i) {
        s_last.dur[i] = s_dur[i];
        s_last.lvl[i] = s_lvl[i];
    }
    decode(s_last);
}

bool poll() {
    if (!s_armed) return false;
    if (s_cnt < 4) return false;
    if (millis() - s_lastEdgeMs < FRAME_GAP_MS) return false;
    disarm();
    harvest();
    return true;
}

// ── 生命周期 ─────────────────────────────────────────────
bool begin() {
    if (s_held) return true;
    uint8_t rx = 0, tx = 0;
    GrovePort::acquireGpio(rx, tx);
    // acquireGpio 会把 TX 拉低。Unit IR 的发射端是「GPIO → 限流电阻 → IR LED」，
    // 低电平是熄灭，安全；但为防某些批次是低有效，这里直接改成高阻，
    // 只有真发送时才交给 RMT 驱动。
    pinMode(PIN_TX, INPUT);
    pinMode(PIN_RX, INPUT_PULLUP);
    s_held = true;
    return true;
}

void end() {
    if (!s_held) return;
    if (s_armed) disarm();
    GrovePort::releaseGpio();
    s_held = false;
}

bool held() { return s_held; }

void arm() {
    if (!s_held) begin();
    if (s_armed) return;
    s_cnt = 0;
    s_edges = 0;
    s_cur = (uint8_t)gpio_get_level((gpio_num_t)PIN_RX);
    s_lastUs = micros();
    s_lastEdgeMs = millis();
    attachInterrupt(digitalPinToInterrupt(PIN_RX), edgeISR, CHANGE);
    s_armed = true;
}

void disarm() {
    if (!s_armed) return;
    detachInterrupt(digitalPinToInterrupt(PIN_RX));
    s_armed = false;
}

bool armed() { return s_armed; }
uint16_t pulses() { return s_cnt > MAX_PULSES ? MAX_PULSES : s_cnt; }
uint32_t edges() { return s_edges; }

const Frame& last() { return s_last; }
bool has() { return s_last.n >= 4; }

// ── 38 kHz 载波重发 ──────────────────────────────────────
// Unit IR 的发射端没有内置振荡器（Grove 只给两根线，也没有使能脚），
// 所以载波必须由 MCU 自己产生：13 us 高 / 13 us 低 ≈ 38.5 kHz。
// RMT 用 1 MHz tick，13 us 正好是 13 个 tick，误差 < 1%。
static constexpr rmt_channel_t RMT_CH = RMT_CHANNEL_1;   // 0 号被 sub-GHz 重放占了
static constexpr uint16_t CARRIER_HALF_US = 13;

static bool          s_rmtUp = false;
static rmt_item32_t  s_sym[900];
static char          s_hint[48] = "";

static bool rmtEnsure() {
    if (s_rmtUp) return true;
    rmt_config_t cfg = RMT_DEFAULT_CONFIG_TX((gpio_num_t)PIN_TX, RMT_CH);
    cfg.clk_div = 80;   // 80 MHz / 80 = 1 MHz
    if (rmt_config(&cfg) != ESP_OK) return false;
    if (rmt_driver_install(RMT_CH, 0, 0) != ESP_OK) return false;
    s_rmtUp = true;
    return true;
}

static void rmtRelease() {
    if (s_rmtUp) {
        rmt_driver_uninstall(RMT_CH);
        s_rmtUp = false;
    }
    pinMode(PIN_TX, INPUT);   // 高阻，避免 LED 长期通电
}

// 把「载波段 / 空闲段」展开成 RMT 项
static size_t build(const Frame& f, rmt_item32_t* out, size_t cap) {
    size_t k = 0;

    // NEC 能解出来就按解码结果重建：原始采集常带帧尾和重复码，
    // 直接灌回去会把一串重复帧也发出去，接收端反而容易丢。
    uint16_t segs[70];
    uint8_t  marks[70];
    int      np = 0;
    if (f.nec) {
        segs[np] = 9000; marks[np++] = 1;
        segs[np] = 4500; marks[np++] = 0;
        for (int b = 0; b < 32; ++b) {
            segs[np] = 560;  marks[np++] = 1;
            segs[np] = ((f.data >> b) & 1) ? 1690 : 560;
            marks[np++] = 0;
        }
        segs[np] = 560; marks[np++] = 1;
    } else {
        for (int i = 0; i < f.n && np < 70; ++i) {
            segs[np]  = f.dur[i];
            marks[np] = (f.lvl[i] == 0) ? 1 : 0;
            ++np;
        }
    }

    for (int i = 0; i < np && k + 32 < cap; ++i) {
        const uint16_t d = segs[i] ? segs[i] : 1;
        if (marks[i]) {
            // 载波段：整周期对半翻转
            int pairs = d / (CARRIER_HALF_US * 2);
            if (pairs < 1) pairs = 1;
            const int rest = (int)d - pairs * CARRIER_HALF_US * 2;
            for (int p = 0; p < pairs && k < cap; ++p) {
                out[k].level0 = 1;
                out[k].duration0 = CARRIER_HALF_US;
                out[k].level1 = 0;
                out[k].duration1 = CARRIER_HALF_US;
                ++k;
            }
            if (rest > 0 && k < cap) {
                out[k].level0 = 1;
                out[k].duration0 = (uint16_t)rest;
                out[k].level1 = 0;
                out[k].duration1 = 0;   // 由下一个空闲项接上（下面的写法会补 1 us）
                ++k;
            }
        } else {
            // 空闲段：拉低 d us。duration1 必须非 0，否则 RMT 认为序列提前结束
            out[k].level0 = 0;
            out[k].duration0 = d;
            out[k].level1 = 0;
            out[k].duration1 = 1;
            ++k;
        }
    }
    if (k < cap) {   // 收尾
        out[k].level0 = 0;
        out[k].duration0 = 1;
        out[k].level1 = 0;
        out[k].duration1 = 0;
        ++k;
    }
    return k;
}

bool send(const Frame& f, bool allowTx) {
    s_hint[0] = 0;
    if (!allowTx) {
        strcpy(s_hint, T(S_IR_TX_LOCKED));
        return false;
    }
    if (f.n < 4 && !f.nec) {
        strcpy(s_hint, T(S_IR_NO_CODE));
        return false;
    }
    if (s_armed) disarm();
    if (!s_held) begin();

    if (!rmtEnsure()) {
        strcpy(s_hint, T(S_IR_TX_FAIL));
        return false;
    }
    const size_t cnt = build(f, s_sym, sizeof(s_sym) / sizeof(s_sym[0]));
    const esp_err_t e = rmt_write_items(RMT_CH, s_sym, cnt, true);
    rmtRelease();

    if (e != ESP_OK) {
        strcpy(s_hint, T(S_IR_TX_FAIL));
        return false;
    }
    return true;
}

const char* sendHint() { return s_hint; }

}  // namespace ir
}  // namespace hal
