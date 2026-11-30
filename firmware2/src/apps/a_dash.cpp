// 仪表盘 App：ENV III + Laser ToF 同屏
//
// 这个 App 是 M5 U006 无源 Hub 白捡的功能：0x44/0x70 与 0x29 地址不冲突，
// 三通直通板上两块 Unit 可以同时在线。任一块拔掉只降级那一半，不整屏报废。
//
// 排版：左右两栏各 106 px，数值一律 16 px（Font6 一栏塞不下两列）。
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

static void dot(int x, int y, bool on) {
    ui::canvas.fillCircle(x, y, 2, on ? cfg::OK : cfg::DIM);
}

void enter() {
    hal::env3::begin();
    hal::tof::begin();
    s_nextEnv = 0;
    s_nextTof = 0;
    s_nextTofTry = millis() + 3000;
}

void leave() {}

void render(uint32_t now) {
    chrome::begin(AppId::DASH);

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

    // ── 左栏：环境 ──────────────────────
    if (s_e.shtOk) {
        ui::small(8, 22, cfg::MUTED, T(S_ENV_TEMP));
        snprintf(buf, sizeof(buf), "%.1f C", s_e.tempC);
        ui::cnBig(8, 32, cfg::TEXT, buf);

        snprintf(buf, sizeof(buf), "%.1f %%RH", s_e.rh);
        ui::cn(8, 54, cfg::BLUE, buf);
    } else if (s_e.qmpOk) {
        ui::cn(8, 32, cfg::TEXT, "ENV");
        ui::small(8, 54, cfg::DIM, "SHT30 --");
    } else {
        ui::small(8, 32, cfg::DIM, T(S_UNIT_MISSING));
        ui::small(8, 48, cfg::DIM, "ENV III");
    }
    if (s_e.qmpOk) {
        snprintf(buf, sizeof(buf), "%.1f hPa", s_e.pressHpa);
        ui::cn(8, 74, cfg::TEXT, buf);
        snprintf(buf, sizeof(buf), "%.0f m *", s_e.altM);
        ui::small(8, 92, cfg::MUTED, buf);
    }

    // ── 分隔线 ──────────────────────────
    ui::canvas.drawFastVLine(118, 20, 76, cfg::LINE);

    // ── 右栏：测距 ──────────────────────
    if (hal::tof::present()) {
        if (s_t.ok) {
            ui::small(126, 22, cfg::MUTED, T(S_TOF_RANGE));
            snprintf(buf, sizeof(buf), "%u mm", (unsigned)s_t.mm);
            ui::cnBig(126, 32, cfg::TEXT, buf);

            snprintf(buf, sizeof(buf), "%.1f cm", s_t.mm / 10.0f);
            ui::cn(126, 54, cfg::MUTED, buf);

            const uint16_t MAXMM = 4000;
            int fill = (int)((uint32_t)s_t.mm * 100 / MAXMM);
            if (fill > 100) fill = 100;
            ui::canvas.fillRoundRect(126, 74, 104, 7, 3, cfg::SURFACE);
            if (fill > 0) {
                ui::canvas.fillRoundRect(126, 74, fill, 7, 3,
                                         s_t.mm < 300 ? cfg::DANGER : cfg::ACCENT);
            }
        } else {
            const bool weak = (s_t.status == 1 || s_t.status == 2);
            ui::cn(126, 40, cfg::WARN, TV(weak ? i18n::S_TOF_WEAK : i18n::S_TOF_FAR));
        }
    } else {
        ui::small(126, 32, cfg::DIM, T(S_UNIT_MISSING));
        ui::small(126, 48, cfg::DIM, "Laser ToF");
    }

    // ── 底部：两块 Unit 的在线灯 ────────
    ui::canvas.drawFastHLine(8, 100, 224, cfg::LINE);
    ui::small(8, 106, cfg::MUTED, "ENV");
    dot(36, 111, s_e.shtOk || s_e.qmpOk);
    ui::small(48, 106, cfg::MUTED, "ToF");
    dot(76, 111, hal::tof::present());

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
