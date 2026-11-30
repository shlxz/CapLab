// 设置：亮度 / 音量 / 语言 / 发射许可 / 自动息屏 / 恢复出厂
//
// 全部改动立刻生效并写 NVS —— 不做「退出时保存」，断电也不会丢。
#include <M5Cardputer.h>

#include "cfg.h"
#include "core/app.h"
#include "core/chrome.h"
#include "core/settings.h"
#include "i18n.h"
#include "ui.h"

namespace app_settings {

using core::AppId;
using core::Settings;

static uint8_t s_sel = 0;
static bool    s_confirmReset = false;
static uint32_t s_confirmAt = 0;

static const i18n::Str kLabel[6] = {
    i18n::S_SET_BRIGHT, i18n::S_SET_VOLUME, i18n::S_SET_LANG,
    i18n::S_SET_TX,     i18n::S_SET_SLEEP,  i18n::S_SET_RESET,
};

static void valueText(int i, char* buf, size_t n, uint16_t& col) {
    Settings& s = core::settings();
    col = cfg::TEXT;
    switch (i) {
        case 0:
            snprintf(buf, n, "%u", (unsigned)(s.bright * 100 / 255));
            col = cfg::ACCENT;
            break;
        case 1:
            snprintf(buf, n, "%u", (unsigned)(s.vol * 100 / 255));
            col = cfg::ACCENT;
            break;
        case 2:
            snprintf(buf, n, "%s", i18n::isEn() ? T(S_SET_EN) : T(S_SET_ZH));
            col = cfg::BLUE;
            break;
        case 3:
            snprintf(buf, n, "%s", s.tx ? T(S_SET_ON) : T(S_SET_OFF));
            col = s.tx ? cfg::WARN : cfg::MUTED;
            break;
        case 4:
            if (s.sleepSec == 0) snprintf(buf, n, "%s", T(S_SET_NEVER));
            else snprintf(buf, n, "%us", (unsigned)s.sleepSec);
            col = cfg::MUTED;
            break;
        default:
            snprintf(buf, n, "%s", ">");
            col = cfg::DANGER;
            break;
    }
}

void enter() {
    s_sel = 0;
    s_confirmReset = false;
}

void leave() { s_confirmReset = false; }

void render(uint32_t now) {
    (void)now;
    chrome::begin(AppId::SETTINGS);

    // 6 行 × 16 px 会顶到 y=115，压住底部提示条。改成 15 px 行距、从 17 起，
    // 末行落在 92..104，和提示条之间留出 14 px 空隙。
    for (int i = 0; i < 6; ++i) {
        const int y = 17 + i * 15;
        const bool sel = ((int)s_sel == i);
        if (sel) {
            ui::panel(3, y - 2, 234, 14, cfg::SURFACE2, cfg::LINE, 3);
            ui::fill(5, y + 1, 3, 9, cfg::ACCENT);
        }
        ui::cn(12, y, sel ? cfg::TEXT : cfg::MUTED, TV(kLabel[i]));

        char v[16];
        uint16_t col = cfg::TEXT;
        valueText(i, v, sizeof(v), col);
        ui::setFont(&fonts::efontCN_12);
        ui::textRight(228, y, col, v);
    }

    chrome::hint(i18n::S_HINT_APP);
}

static void resetDefaults() {
    Settings& s = core::settings();
    core::setBright(110);
    core::setVolume(128);
    s.band = 1;
    s.tx = false;
    s.sleepSec = 0;
    if (i18n::isEn()) core::toggleLang();
    core::saveSettings();
    ui::toast(T(S_RESET_DONE), cfg::OK);
}

static void nudge(int dir) {
    Settings& s = core::settings();
    if ((int)s_sel == 0) {
        int v = (int)s.bright + dir * 16;
        if (v < 8) v = 8;
        if (v > 255) v = 255;
        core::setBright((uint8_t)v);
    } else if ((int)s_sel == 1) {
        int v = (int)s.vol + dir * 16;
        if (v < 0) v = 0;
        if (v > 255) v = 255;
        core::setVolume((uint8_t)v);
    } else if ((int)s_sel == 2) {
        core::toggleLang();
    } else if ((int)s_sel == 4) {
        static const uint8_t kSteps[] = {0, 15, 30, 60, 120};
        int idx = 0;
        for (int i = 0; i < 5; ++i) {
            if (kSteps[i] == s.sleepSec) { idx = i; break; }
        }
        idx = (idx + dir + 5) % 5;
        s.sleepSec = kSteps[idx];
        core::saveSettings();
    }
}

bool key(const core::KeyEvent& ev) {
    Settings& s = core::settings();

    switch (ev.type) {
        case core::KeyEvent::UP:
            s_sel = (uint8_t)((s_sel + 5) % 6);
            s_confirmReset = false;
            return true;
        case core::KeyEvent::DOWN:
            s_sel = (uint8_t)((s_sel + 1) % 6);
            s_confirmReset = false;
            return true;
        case core::KeyEvent::LEFT:
            nudge(-1);
            return true;
        case core::KeyEvent::RIGHT:
            nudge(+1);
            return true;
        case core::KeyEvent::ENTER:
            if ((int)s_sel == 3) {
                s.tx = !s.tx;
                core::saveSettings();
                ui::toast(s.tx ? T(S_TX_ARM_ANT) : T(S_TX_LOCKED), s.tx ? cfg::WARN : cfg::OK);
            } else if ((int)s_sel == 5) {
                if (!s_confirmReset) {
                    s_confirmReset = true;
                    s_confirmAt = millis();
                    ui::toast(T(S_RESET_CONFIRM), cfg::WARN);
                } else {
                    s_confirmReset = false;
                    resetDefaults();
                }
            } else {
                nudge(+1);
            }
            return true;
        default:
            return false;
    }
}

}  // namespace app_settings
