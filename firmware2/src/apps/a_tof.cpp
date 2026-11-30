// 测距 App：Laser ToF（实测 VL53L1X，4 m 量程）
//
// 数值用 Font7 大字号（48 px），配合一条 0–4 m 的水平条，
// 站远了也能看清。滤波只做 5 点滑动平均：VL53L1X 单次抖动 ±10 mm，
// 平均太少会跳，太多会迟钝。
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

static void drawBar(int x, int y, int w, int h, uint16_t mm) {
    const uint16_t MAXMM = 4000;
    ui::canvas.fillRoundRect(x, y, w, h, 3, cfg::SURFACE);
    ui::canvas.drawRoundRect(x, y, w, h, 3, cfg::LINE);

    int fill = (int)((uint32_t)mm * (w - 2) / MAXMM);
    if (fill < 1 && mm) fill = 1;
    if (fill > w - 2) fill = w - 2;
    if (fill > 0) {
        const uint16_t col = mm < 300 ? cfg::DANGER : (mm < 1200 ? cfg::OK : cfg::ACCENT);
        ui::canvas.fillRoundRect(x + 1, y + 1, fill, h - 2, 2, col);
    }
    // 1 / 2 / 3 m 刻度
    for (int m = 1; m <= 3; ++m) {
        const int tx = x + m * (w - 2) / 4 + 1;
        ui::canvas.drawFastVLine(tx, y + h - 4, 3, cfg::DIM);
    }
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
    chrome::begin(AppId::TOF);

    if (!hal::tof::present()) {
        if (now >= s_nextTry) {
            hal::tof::begin();
            s_nextTry = now + 2000;
        }
        ui::cn(10, 44, cfg::MUTED, T(S_UNIT_MISSING));
        ui::small(10, 62, cfg::DIM, T(S_UNIT_PLUG_HINT));
        ui::small(10, 80, cfg::DIM, "VL53L1X 0x29");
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
    snprintf(buf, sizeof(buf), "%u", (unsigned)s_shown);
    // Font6（约 35 px 高）是这屏能放下的最大字号，4 位数约占 105 px
    ui::setFont(&fonts::Font6);
    ui::text(10, 10, s_r.ok ? cfg::TEXT : cfg::DIM, buf);
    const int vw = ui::width(buf);
    ui::cn(10 + vw + 6, 20, cfg::MUTED, "mm");

    // 小号 cm 读数放数字下方，方便和卷尺直接对
    if (s_r.ok && s_shown) {
        snprintf(buf, sizeof(buf), "%.1f cm", s_shown / 10.0f);
        ui::cn(10, 50, cfg::MUTED, buf);
    }

    drawBar(10, 72, 220, 9, s_shown);

    i18n::Str st = i18n::S_NONE;
    if (!s_r.ok) {
        switch (s_r.status) {
            case 1:
            case 2: st = i18n::S_TOF_WEAK; break;
            case 3: st = i18n::S_TOF_FAR; break;
            default: st = (s_samples ? i18n::S_TOF_FAR : i18n::S_TOF_WAIT); break;
        }
    }
    if (st != i18n::S_NONE) {
        ui::small(10, 88, cfg::WARN, TV(st));
    } else {
        snprintf(buf, sizeof(buf), "%s %.1f cm", T(S_TOF_AVG), s_shown / 10.0f);
        ui::small(10, 88, cfg::MUTED, buf);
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
