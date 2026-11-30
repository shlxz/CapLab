#include <M5Cardputer.h>

#include "core/settings.h"
#include <Preferences.h>

#include "cfg.h"
#include "i18n.h"
#include "ui.h"

namespace core {

namespace {
Settings s;
constexpr const char* NS = "app";
bool s_dirty = false;

void applyRuntime() {
    M5.Display.setBrightness(s.bright);
    M5.Speaker.setVolume(s.vol);
    i18n::setEn(s.en);
}
}  // namespace

Settings& settings() { return s; }

void loadSettings() {
    Preferences p;
    if (p.begin(NS, true)) {
        s.band     = p.getUChar("band", 1);
        s.tx       = p.getBool("tx", false);
        s.en       = p.getBool("en", false);
        s.bright   = p.getUChar("br", 110);
        s.vol      = p.getUChar("vol", 128);
        s.sleepSec = p.getUChar("slp", 0);
        p.end();
    }
    if (s.band > 3) s.band = 1;
    if (s.bright < 8) s.bright = 8;
    applyRuntime();
}

bool settingsDirty() { return s_dirty; }

void flushSettings() {
    if (!s_dirty) return;
    s_dirty = false;
    saveSettings();
}

void saveSettings() {
    s_dirty = false;
    Preferences p;
    if (!p.begin(NS, false)) return;
    p.putUChar("band", s.band);
    p.putBool("tx", s.tx);
    p.putBool("en", s.en);
    p.putUChar("br", s.bright);
    p.putUChar("vol", s.vol);
    p.putUChar("slp", s.sleepSec);
    p.end();
}

void setBright(uint8_t v) {
    if (v < 8) v = 8;
    s.bright = v;
    M5.Display.setBrightness(v);
    s_dirty = true;   // 由主循环节流落盘
}

void setVolume(uint8_t v) {
    s.vol = v;
    M5.Speaker.setVolume(v);
    s_dirty = true;
}

void toggleLang() {
    s.en = !s.en;
    i18n::setEn(s.en);
    saveSettings();
    ui::toast(T(S_LANG_TOAST), cfg::ACCENT);
}

}  // namespace core
