// 测距 App：Laser ToF（实测 VL53L1X，4 m 量程）
//
// 数值用 Font6 大字号（约 40 px），配一条 0–4 m 的带刻度标尺，站远了也能看清。
// 滤波只做 5 点滑动平均：VL53L1X 单次抖动 ±10 mm，平均太少会跳，太多会迟钝。
//
// 排版注意：大字号从 y=20 起 —— 之前放在 y=10，数字直接盖住了状态条上的
// 「测距」标题，一进页面就像花屏。
#include <M5Cardputer.h>

#include "cfg.h"
#include "core/app.h"
#include "core/chrome.h"
#include "hal/units/tof.h"
#include "i18n.h"
#include "ui.h"

namespace app_tof {

using core::AppId;

static hal::tof::Reading s_r;
static uint32_t s_nextTry = 0;
static uint32_t s_nextRead = 0;
static uint32_t s_samples = 0;

static constexpr int AVG_N = 5;
static uint16_t s_avg[AVG_N];
static int      s_avgN   = 0;
static int      s_avgIdx = 0;

static uint16_t s_shown = 0;   // 平滑后的显示值（mm）

static void pushAvg(uint16_t mm) {
    s_avg[s_avgIdx] = mm;
    s_avgIdx = (s_avgIdx + 1) % AVG_N;
    if (s_avgN < AVG_N) ++s_avgN;
}

static uint16_t avgValue() {
    if (!s_avgN) return 0;
    uint32_t sum = 0;
    for (int i = 0; i < s_avgN; ++i) sum += s_avg[i];
    return (uint16_t)(sum / s_avgN);
}

// 标尺：底槽 + 圆角填充 + 每米一道刻度 + 刻度下的 1/2/3 m 标签
static void drawRuler(int x, int y, int w, int h, uint16_t mm) {
    const uint16_t MAXMM = 4000;
    const uint16_t col = mm < 300 ? cfg::DANGER : (mm < 1200 ? cfg::OK : cfg::ACCENT);
    int pct = (int)((uint32_t)mm * 100 / MAXMM);
    ui::bar(x, y, w, h, pct, col);

    for (int m = 1; m <= 3; ++m) {
        const int tx = x + m * (w - 2) / 4 + 1;
        ui::canvas.drawFastVLine(tx, y, h, ui::shade(cfg::BG, 55));
    }

    ui::canvas.setFont(&fonts::efontCN_10);
    for (int m = 1; m <= 3; ++m) {
        const int tx = x + m * (w - 2) / 4 + 1;
        char b[8];
        snprintf(b, sizeof(b), "%d", m);
        ui::textf(tx - 3, y + h + 2, cfg::DIM, "%s", b);
    }
    ui::text(10, y + h + 2, cfg::DIM, "0");
    ui::textRight(x + w, y + h + 2, cfg::DIM, "4m");
}

void enter() {
    s_avgN = 0;
    s_avgIdx = 0;
    s_shown = 0;
    s_samples = 0;
    hal::tof::begin();
    s_nextTry  = millis() + 2000;
    s_nextRead = 0;              // 进页面立刻取一帧
}

void leave() {}

void render(uint32_t now) {
    chrome::begin(AppId::TOF, "VL53L1X");

    if (!hal::tof::present()) {
        if (now >= s_nextTry) {
            hal::tof::begin();
            s_nextTry = now + 2000;
        }
        ui::cn(10, 44, cfg::MUTED, T(S_UNIT_MISSING));
        ui::small(10, 64, cfg::DIM, T(S_UNIT_PLUG_HINT));
        ui::small(10, 82, cfg::DIM, "VL53L1X 0x29");
        chrome::hint(i18n::S_HINT_APP);
        return;
    }

    // 单次测量本身要阻塞约 100~200 ms，每帧都读会把整个 UI 拖到 5 Hz 以下，
    // 按键会明显发滞。改成 300 ms 取一次，中间帧用缓存值重绘。
    if (now >= s_nextRead) {
        s_nextRead = now + 300;
        hal::tof::read(s_r);
        if (s_r.ok) {
            ++s_samples;
            pushAvg(s_r.mm);
            // 前 2 帧不平均：否则刚进页面要等 5 帧才有数，看着像坏了
            s_shown = (s_samples < 3) ? s_r.mm : avgValue();
        }
    }

    char buf[24];
    if (s_shown) {
        snprintf(buf, sizeof(buf), "%u", (unsigned)s_shown);
        ui::setFont(&fonts::Font6);
        ui::text(10, 20, s_r.ok ? cfg::TEXT : cfg::DIM, buf);
        const int vw = ui::width(buf);
        ui::cn(10 + vw + 5, 44, cfg::MUTED, "mm");
    } else {
        ui::setFont(&fonts::Font6);
        ui::text(10, 20, cfg::DIM, "--");
        ui::cn(60, 44, cfg::MUTED, "mm");
    }

    // 小号 cm 读数放数字下方，方便和卷尺直接对
    if (s_r.ok && s_shown) {
        snprintf(buf, sizeof(buf), "%.1f cm", s_shown / 10.0f);
        ui::cn(10, 60, cfg::MUTED, buf);
    }

    drawRuler(10, 76, 220, 9, s_shown);

    i18n::Str st = i18n::S_NONE;
    if (!s_r.ok) {
        switch (s_r.status) {
            case 1:
            case 2: st = i18n::S_TOF_WEAK; break;
            case 3: st = i18n::S_TOF_FAR; break;
            default: st = (s_samples ? i18n::S_TOF_FAR : i18n::S_TOF_WAIT); break;
        }
    }

    // 状态行：底部一条浅色分隔，让「读数区 / 状态区」分开
    ui::canvas.drawFastHLine(10, 98, 220, cfg::LINE);
    if (st != i18n::S_NONE) {
        ui::cn(10, 101, cfg::WARN, TV(st));
    } else {
        snprintf(buf, sizeof(buf), "%s %.1f cm", T(S_TOF_AVG), s_shown / 10.0f);
        ui::cn(10, 101, cfg::MUTED, buf);
        ui::cn(150, 101, cfg::DIM, T(S_TOF_5AVG));
    }

    chrome::hint(i18n::S_HINT_APP);
}

bool key(const core::KeyEvent& ev) {
    if (ev.isCharCI('r')) {
        hal::tof::invalidate();
        hal::tof::begin();
        s_avgN = 0;
        s_avgIdx = 0;
        return true;
    }
    return false;
}

}  // namespace app_tof
