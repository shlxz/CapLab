// 设置：亮度 / 音量 / 语言 / 发射许可 / 自动息屏 / 恢复出厂
//
// 全部改动立刻生效并写 NVS —— 不做「退出时保存」，断电也不会丢。
// （写盘由主循环节流，见 core/settings.cpp 的脏标记）
//
// 视觉：可调项右边给出「电平条」，开关给「滑块」，只有纯文本项才只写值。
// 一列数字看不出「这是能调的」，加个控件就一目了然。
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

// 滑块开关：轨道 + 圆钮，比「开/关」两个字直观
static void switchPill(int x, int y, bool on) {
    const int w = 24, h = 12;
    ui::canvas.fillRoundRect(x, y, w, h, h / 2, on ? cfg::ACCENT : cfg::TRACK);
    ui::canvas.drawRoundRect(x, y, w, h, h / 2, on ? cfg::ACCENT : cfg::LINE);
    const int kx = on ? (x + w - 5) : (x + 5);
    ui::canvas.fillCircle(kx, y + h / 2, 4, on ? cfg::INK : cfg::DIM);
}

void enter() {
    s_sel = 0;
    s_confirmReset = false;
}

void leave() { s_confirmReset = false; }

void render(uint32_t now) {
    (void)now;
    chrome::begin(AppId::SETTINGS);
    Settings& s = core::settings();

    // 6 行 × 15 px：末行落在 91..105，和提示条（118）之间留 13 px
    for (int i = 0; i < 6; ++i) {
        const int y = 17 + i * 15;
        const bool sel = ((int)s_sel == i);
        if (sel) {
            ui::panel(3, y - 2, 234, 15, cfg::SURFACE2, cfg::LINE, 3);
            ui::fill(4, y, 2, 10, cfg::ACCENT);
        }
        ui::cn(12, y, sel ? cfg::TEXT : cfg::MUTED, TV(kLabel[i]));

        char v[16];
        uint16_t col = cfg::TEXT;
        valueText(i, v, sizeof(v), col);

        switch (i) {
            case 0:
            case 1: {
                // 数值 + 电平条
                ui::canvas.setFont(&fonts::efontCN_12);
                ui::textRight(192, y, col, v);
                const int pct = (i == 0) ? (s.bright * 100 / 255) : (s.vol * 100 / 255);
                ui::bar(198, y + 3, 32, 6, pct, sel ? col : ui::shade(col, 70));
                break;
            }
            case 3:
                switchPill(206, y + 1, s.tx);
                ui::canvas.setFont(&fonts::efontCN_12);
                ui::textRight(200, y, col, v);
                break;
            case 5:
                ui::canvas.setFont(&fonts::efontCN_12);
                ui::textRight(228, y, col, ">");
                break;
            default:
                ui::canvas.setFont(&fonts::efontCN_12);
                ui::textRight(228, y, col, v);
                break;
        }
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
                // 确认态只在 3 秒内算数。原来只看 s_confirmReset 这个布尔量，
                // 误按一次 ENTER 之后状态一直挂在那里，过几分钟再随手按一下
                // ENTER 就会把亮度/音量/语言全抹掉 —— 这个时间戳本来是留给
                // 超时用的，补上。
                const bool fresh = s_confirmReset && (uint32_t)(millis() - s_confirmAt) < 3000;
                if (!fresh) {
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
