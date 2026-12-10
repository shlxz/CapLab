#include "settings.h"

#include <Preferences.h>

#include "cfg.h"

namespace settings {

const uint8_t BRIGHT_STEPS[BRIGHT_LEVELS] = {20, 60, 100, 150, 200, 255};
const uint16_t DIM_STEPS[DIM_COUNT]       = {0, 10, 20, 30, 60, 120};
const uint16_t AUTO_STEPS[AUTO_COUNT]     = {0, 3, 6, 10, 15};

namespace {

constexpr const char* NS = "plset";

Data     s_d;
bool     s_loaded = false;
Preferences s_p;

void open() { s_p.begin(NS, false); }

uint8_t clampIdx(uint8_t v, int n) { return v < (uint8_t)n ? v : (uint8_t)(n - 1); }

}  // namespace

Data&       d() { load(); return s_d; }
const Data& get() { load(); return s_d; }

void load() {
    if (s_loaded) return;
    open();
    s_d.brightIdx = clampIdx(s_p.getUChar("bri", s_d.brightIdx), BRIGHT_LEVELS);
    s_d.dimIdx    = clampIdx(s_p.getUChar("dim", s_d.dimIdx), DIM_COUNT);
    s_d.autoIdx   = clampIdx(s_p.getUChar("auto", s_d.autoIdx), AUTO_COUNT);
    s_d.themeIdx  = clampIdx(s_p.getUChar("thm", s_d.themeIdx), THEME_COUNT);
    const uint8_t ch = s_p.getUChar("ch", cfg::DEF_CHANNEL);
    s_d.ch = (ch >= 1 && ch <= 13) ? ch : cfg::DEF_CHANNEL;
    s_loaded = true;
}

void save() {
    load();
    open();
    s_p.putUChar("bri", s_d.brightIdx);
    s_p.putUChar("dim", s_d.dimIdx);
    s_p.putUChar("auto", s_d.autoIdx);
    s_p.putUChar("thm", s_d.themeIdx);
    s_p.putUChar("ch", s_d.ch);
}

void factory() {
    load();
    s_d = Data{};
    save();
}

uint8_t  bright() { load(); return BRIGHT_STEPS[s_d.brightIdx]; }
int      dimMs()  { load(); return (int)DIM_STEPS[s_d.dimIdx] * 1000; }
uint32_t autoMs() { load(); return (uint32_t)AUTO_STEPS[s_d.autoIdx] * 1000u; }

const char* themeName(int idx) {
    switch (idx) {
        case 1:  return "蓝";
        case 2:  return "橙";
        case 3:  return "紫";
        default: return "青";
    }
}

}  // namespace settings
