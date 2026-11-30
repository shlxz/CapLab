// 环境 App：ENV III（SHT30 温湿度 + QMP6988 气压）
//
// 排版取舍：Cardputer 只有 240x135，Font6（约 35 px 高）只能放一个数值——
// 第一版把温度、湿度都用 Font6 并排，结果标签被数字压住、单位挤在一起。
// 改成「标签 10 px + 数值 16 px」的规整四行，信息全、不重叠；
// 大字留给只有单个读数的测距页。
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

// 一行：左边 10 px 标签，右边 16 px 数值
static void row(int y, i18n::Str label, const char* value, uint16_t col) {
    // 数值列不能用 46：中文标签「温度」只有 24 px，但英文 Humidity/Pressure/Altitude
    // 在 10 px 字体下接近 46 px，会直接压在数值上。标签限宽 50 px，数值从 64 起。
    ui::smallFit(10, y + 3, 50, cfg::MUTED, TV(label));
    ui::cnBig(64, y, col, value);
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
    chrome::begin(AppId::ENV);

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

    // ── 温度 ────────────────────────────
    if (s_d.shtOk) {
        snprintf(buf, sizeof(buf), "%.1f C", s_d.tempC);
        row(20, i18n::S_ENV_TEMP, buf, cfg::TEXT);

        snprintf(buf, sizeof(buf), "%.1f %%RH", s_d.rh);
        row(42, i18n::S_ENV_HUM, buf, cfg::BLUE);
    } else {
        ui::small(10, 22, cfg::DIM, "SHT30 --");
    }

    // ── 气压 / 海拔 ─────────────────────
    if (s_d.qmpOk) {
        snprintf(buf, sizeof(buf), "%.1f hPa", s_d.pressHpa);
        row(64, i18n::S_ENV_PRESS, buf, cfg::TEXT);

        // 海拔按标准大气 1013.25 换算：冬天上海常 1030+，会显示负值，
        // 这是物理正确的，加个 * 提示免得被当成 bug。
        snprintf(buf, sizeof(buf), "%.0f m *", s_d.altM);
        row(86, i18n::S_ENV_ALT, buf, cfg::MUTED);
    } else {
        ui::small(10, 66, cfg::DIM, "QMP6988 --");
    }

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
