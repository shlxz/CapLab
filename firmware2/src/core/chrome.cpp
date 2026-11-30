#include <M5Cardputer.h>

#include "core/chrome.h"

#include "legacy/cc1101_cap.h"
#include "legacy/nfc_reader.h"
#include "ui.h"

extern CapCC1101 rf;   // 定义在 main.cpp

namespace chrome {

bool ccReady() { return rf.present(); }
bool nfcReady() { return nfc::ready(); }

int bat() {
    int b = (int)M5.Power.getBatteryLevel();
    if (b < 0) b = 0;
    if (b > 100) b = 100;
    return b;
}

void begin(core::AppId id, const char* mid) {
    const core::App& a = core::app(id);
    ui::clear(cfg::BG);
    // 状态条标题用当前语言现取：切语言后不需要任何缓存刷新逻辑
    ui::statusBar(TV(a.title), mid, ccReady(), nfcReady(), bat());
}

void hint(i18n::Str left, i18n::Str right) {
    if (right == i18n::S_NONE) {
        ui::hint(TV(left));
    } else {
        ui::hintPair(TV(left), TV(right));
    }
}

void bigValue(int x, int y, const char* value, const char* unit, uint16_t col) {
    ui::setFont(&fonts::Font7);
    ui::text(x, y, col, value);
    if (unit && *unit) {
        // 必须先按 Font7 量宽度再切字体：反过来会拿到 Font2 的宽度，
        // 单位会直接压在数字上（实测 2239 + 毫米 重叠就是这个原因）。
        const int w = ui::width(value);
        ui::setFont(&fonts::Font2);
        ui::text(x + w + 4, y + 22, cfg::MUTED, unit);
    }
}

}  // namespace chrome
