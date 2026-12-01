// 仪表盘 App：ENV III + Laser ToF 同屏
//
// 这个 App 是 M5 U006 无源 Hub 白捡的功能：0x44/0x70 与 0x29 地址不冲突，
// 三通直通板上两块 Unit 可以同时在线。任一块拔掉只降级那一半，不整屏报废。
//
// 排版：左栏三行「标签靠左 + 数值 16px 右对齐」，和 ENV 页同一套表格语言；
// 右栏一个 Font4 主读数加标尺。
// 之前是「标签在上、数值在下」上下堆叠，三组塞进 94 px 只剩 1 px 行距，
// 看着像六行挤在一起 —— 改成同行左右分置后每行有 28 px 的呼吸空间。
#include <M5Cardputer.h>

#include "cfg.h"
#include "core/app.h"
#include "core/chrome.h"
#include "hal/units/env3.h"
#include "hal/units/tof.h"
#include "i18n.h"
#include "ui.h"

namespace app_dash {

using core::AppId;

static hal::env3::Data   s_e;
static hal::tof::Reading s_t;
static uint32_t s_nextEnv = 0;
static uint32_t s_nextTofTry = 0;
static uint32_t s_nextTof    = 0;

void enter() {
    hal::env3::begin();
    hal::tof::begin();
    s_nextEnv = 0;
    s_nextTof = 0;
    s_nextTofTry = millis() + 3000;
}

void leave() {}

// 左栏一行：标签 12px 靠左，数值 16px 右对齐到 x=91，单位 12px 从 94 起。
// 单位和数值分开画是有原因的：气压 "1024.2 hPa" 用 16px 画满 80 px，
// 左栏总共才 104 px，会直接顶到"气压"两个字上（实测叠成 "气压1024.2hPa"）。
static void row(int y, i18n::Str label, const char* value, const char* unit, uint16_t col) {
    ui::cn(8, y + 2, cfg::MUTED, TV(label));
    ui::setFont(&fonts::efontCN_16);
    const int vw = ui::width(value);
    ui::cnBig(91 - vw, y, col, value);
    ui::cn(94, y + 3, cfg::MUTED, unit);
}

void render(uint32_t now) {
    chrome::begin(AppId::DASH, "ENV / ToF");

    if (now >= s_nextEnv) {
        hal::env3::read(s_e);
        s_nextEnv = now + 1000;
    }
    if (hal::tof::present()) {
        // 单次测量阻塞 100~200 ms，每帧读会把 UI 拖慢，仪表盘 400 ms 够用
        if (now >= s_nextTof) {
            s_nextTof = now + 400;
            hal::tof::read(s_t);
        }
    } else if (now >= s_nextTofTry) {
        hal::tof::begin();
        s_nextTofTry = now + 3000;
    }

    char buf[24];

    // ── 左栏：环境三行 ──────────────────
    if (s_e.shtOk) {
        snprintf(buf, sizeof(buf), "%.1f", s_e.tempC);
        row(24, i18n::S_ENV_TEMP, buf, "°C", cfg::TEXT);

        snprintf(buf, sizeof(buf), "%.1f", s_e.rh);
        row(52, i18n::S_DASH_H, buf, "%", cfg::BLUE);
    } else {
        ui::cn(8, 26, cfg::MUTED, T(S_ENV_TEMP));
        ui::cn(8, 54, cfg::MUTED, T(S_DASH_H));
    }

    if (s_e.qmpOk) {
        snprintf(buf, sizeof(buf), "%.1f", s_e.pressHpa);
        row(80, i18n::S_DASH_P, buf, "hPa", cfg::TEXT);
    } else {
        ui::cn(8, 82, cfg::MUTED, T(S_DASH_P));
    }

    // ── 分隔线 ──────────────────────────
    ui::canvas.drawFastVLine(117, 20, 92, cfg::LINE);

    // ── 右栏：测距 ──────────────────────
    ui::cn(126, 20, cfg::MUTED, T(S_TOF_RANGE));
    if (!hal::tof::present()) {
        ui::cn(126, 40, cfg::DIM, T(S_UNIT_MISSING));
        ui::cn(126, 56, cfg::DIM, "Laser ToF");
    } else if (s_t.ok) {
        snprintf(buf, sizeof(buf), "%u", (unsigned)s_t.mm);
        ui::setFont(&fonts::Font4);
        ui::text(126, 33, cfg::TEXT, buf);
        const int vw = ui::width(buf);
        ui::cn(126 + vw + 5, 48, cfg::MUTED, "mm");

        snprintf(buf, sizeof(buf), "%.1f cm", s_t.mm / 10.0f);
        ui::cn(126, 64, cfg::MUTED, buf);

        const uint16_t MAXMM = 4000;
        int pct = (int)((uint32_t)s_t.mm * 100 / MAXMM);
        ui::bar(126, 84, 104, 7, pct, s_t.mm < 300 ? cfg::DANGER : cfg::ACCENT);

        // 标尺刻度：只有一根条看不出量程，补 0/2/4 m
        ui::canvas.setFont(&fonts::efontCN_10);
        ui::text(126, 94, cfg::DIM, "0");
        ui::text(126 + 49, 94, cfg::DIM, "2");
        ui::textRight(230, 94, cfg::DIM, "4m");
    } else {
        const bool weak = (s_t.status == 1 || s_t.status == 2);
        ui::cn(126, 40, cfg::WARN, TV(weak ? i18n::S_TOF_WEAK : i18n::S_TOF_FAR));
    }

    chrome::hint(i18n::S_HINT_APP);
}

bool key(const core::KeyEvent& ev) {
    if (ev.isCharCI('r')) {
        hal::env3::invalidate();
        hal::tof::invalidate();
        hal::env3::begin();
        hal::tof::begin();
        s_nextEnv = 0;
        return true;
    }
    return false;
}

}  // namespace app_dash
