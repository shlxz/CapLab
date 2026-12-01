// 环境 App：ENV III（SHT30 温湿度 + QMP6988 气压）
//
// 排版：从「左标签 + 左对齐数值」改成一张右对齐的数据表 ——
// 四个读数的小数点、单位全部落在同一条竖线上，扫一眼就能比大小。
// 数值 16px、单位 12px 分两级，标签 12px（10px 中文在这个尺寸下笔画会糊）。
//
// 读数 1 s 采一次，不跟渲染帧率绑定 —— SHT30 单次转换要 20 ms。
#include <M5Cardputer.h>

#include "cfg.h"
#include "core/app.h"
#include "core/chrome.h"
#include "hal/units/env3.h"
#include "i18n.h"
#include "ui.h"

namespace app_env {

using core::AppId;

static hal::env3::Data s_d;
static uint32_t s_nextRead = 0;
static uint32_t s_samples  = 0;

static void readOnce() {
    if (hal::env3::read(s_d)) ++s_samples;
}

// 一行：标签 12px 靠左，数值 16px + 单位 12px 一起右对齐到 xRight
static void row(int y, i18n::Str label, const char* value, const char* unit, uint16_t col) {
    ui::cn(10, y + 5, cfg::MUTED, TV(label));

    ui::setFont(&fonts::efontCN_12);
    const int uw = unit ? ui::width(unit) : 0;
    ui::setFont(&fonts::efontCN_16);
    const int vw = ui::width(value);

    const int xr = 230;
    const int vx = xr - uw - (unit ? 3 : 0) - vw;
    ui::cnBig(vx, y + 2, col, value);
    if (unit) ui::cn(xr - uw, y + 7, cfg::MUTED, unit);
}

void enter() {
    s_nextRead = 0;
    s_samples  = 0;
    hal::env3::begin();
    readOnce();
    s_nextRead = millis() + 1000;
}

void leave() {}

void render(uint32_t now) {
    chrome::begin(AppId::ENV, "ENV III");

    if (now >= s_nextRead) {
        readOnce();
        s_nextRead = now + 1000;
    }

    if (!hal::env3::present()) {
        ui::cn(10, 40, cfg::MUTED, T(S_UNIT_MISSING));
        ui::small(10, 62, cfg::DIM, T(S_UNIT_PLUG_HINT));
        ui::small(10, 80, cfg::DIM, "SHT30 0x44  QMP6988 0x70");
        chrome::hint(i18n::S_HINT_APP);
        return;
    }

    char buf[24];

    // ── 温度 / 湿度 ─────────────────────
    if (s_d.shtOk) {
        snprintf(buf, sizeof(buf), "%.1f", s_d.tempC);
        row(19, i18n::S_ENV_TEMP, buf, "°C", cfg::TEXT);

        snprintf(buf, sizeof(buf), "%.1f", s_d.rh);
        row(41, i18n::S_ENV_HUM, buf, "%RH", cfg::BLUE);
    } else {
        ui::small(10, 22, cfg::DIM, "SHT30 --");
    }

    // ── 气压 / 海拔 ─────────────────────
    if (s_d.qmpOk) {
        snprintf(buf, sizeof(buf), "%.1f", s_d.pressHpa);
        row(63, i18n::S_ENV_PRESS, buf, "hPa", cfg::TEXT);

        // 海拔按标准大气 1013.25 换算：冬天上海常 1030+，会显示负值，
        // 这是物理正确的，单位后面挂个 * 免得被当成 bug。
        snprintf(buf, sizeof(buf), "%.0f", s_d.altM);
        row(85, i18n::S_ENV_ALT, buf, "m *", cfg::MUTED);
    } else {
        ui::small(10, 66, cfg::DIM, "QMP6988 --");
    }

    // 行分隔线：只在行与行之间，不画最下面那条，免得把表格框死
    for (int i = 1; i < 4; ++i) ui::canvas.drawFastHLine(10, 18 + i * 22, 220, cfg::LINE);

    chrome::hint(i18n::S_HINT_APP);
}

bool key(const core::KeyEvent& ev) {
    if (ev.isCharCI('r')) {
        // 手动重扫：拔插后不用回桌面
        hal::env3::invalidate();
        hal::env3::begin();
        s_nextRead = 0;
        return true;
    }
    return false;
}

}  // namespace app_env
