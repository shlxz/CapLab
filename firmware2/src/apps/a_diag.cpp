// 诊断：Grove 总线扫描 + Unit 识别 + 系统状态
//
// 复用 M0 的扫描结论：每 1.5 秒自动重扫，热插拔 Unit 立刻能看到地址进出。
// 注意：Grove 被红外页占成 GPIO 时不能抢总线，所以这里只在渲染时扫。
//
// 排版：扫到的地址做成芯片（一眼数个儿），下面 6 项系统指标两列对齐。
#include <M5Cardputer.h>

#include "cfg.h"
#include "core/app.h"
#include "core/chrome.h"
#include "core/settings.h"
#include "hal/grove_port.h"
#include "i18n.h"
#include "legacy/cc1101_cap.h"
#include "legacy/nfc_reader.h"
#include "ui.h"

extern CapCC1101 rf;

namespace app_diag {

using core::AppId;

static uint8_t  s_addr[12];
static int      s_n = 0;
static uint32_t s_scanAt = 0;

static i18n::Str unitName(uint8_t a) {
    switch (a) {
        case 0x44: return i18n::S_UNIT_SHT30;
        case 0x70: return i18n::S_UNIT_QMP;
        case 0x29: return i18n::S_UNIT_VL53;
        case 0x40: return i18n::S_UNIT_PBHUB;
        default:   return i18n::S_UNIT_UNKNOWN;
    }
}

static bool knownAddr(uint8_t a) {
    return a == 0x44 || a == 0x70 || a == 0x29 || a == 0x40;
}

static void doScan() {
    hal::GrovePort::acquireI2C();
    s_n = hal::GrovePort::scan(s_addr, (int)(sizeof(s_addr)));
    if (s_n > (int)(sizeof(s_addr))) s_n = (int)(sizeof(s_addr));
    hal::GrovePort::releaseI2C();
}

void enter() {
    doScan();
    s_scanAt = millis();
}

void leave() {}

static void fmtUptime(char* b, size_t n) {
    uint32_t sec = millis() / 1000;
    snprintf(b, n, "%lu:%02lu:%02lu", (unsigned long)(sec / 3600),
             (unsigned long)((sec / 60) % 60), (unsigned long)(sec % 60));
}

// 一行指标：标签 12px 靠左，数值 12px 右对齐 —— 两列并排时数值落在同一竖线。
// 10px 中文在这块屏上笔画会糊（"射频"认成"射"），前提是放得下：
// 最长的一组是 "可用内存"(48) + "152K"(24)，104 px 内还剩 32 px。
static void kv(int x, int y, const char* label, const char* value, uint16_t col) {
    ui::cn(x, y, cfg::MUTED, label);
    ui::canvas.setFont(&fonts::efontCN_12);
    ui::textRight(x + 104, y, col, value);
}

void render(uint32_t now) {
    if (now - s_scanAt > 1500) {
        s_scanAt = now;
        doScan();
    }

    chrome::begin(AppId::DIAG);

    // ── Grove 总线 ────────────────────────────────
    ui::cn(8, 19, cfg::ACCENT, T(S_DIAG_I2C));
    char buf[64];
    snprintf(buf, sizeof(buf), "%d", s_n);
    ui::canvas.setFont(&fonts::efontCN_10);
    ui::textRight(230, 21, cfg::MUTED, buf);

    if (s_n == 0) {
        ui::cn(8, 34, cfg::DIM, T(S_DIAG_NONE));
    } else {
        int x = 8;
        for (int i = 0; i < s_n && i < 5; ++i) {
            snprintf(buf, sizeof(buf), "0x%02X", s_addr[i]);
            const bool kn = knownAddr(s_addr[i]);
            const int w = ui::cnWidth(buf) + 10;
            ui::panel(x, 33, w, 15, ui::shade(kn ? cfg::ACCENT : cfg::MUTED, 20),
                      kn ? cfg::ACCENT : cfg::LINE, 7);
            ui::cn(x + 5, 34, kn ? cfg::ACCENT : cfg::MUTED, buf);
            x += w + 4;
        }
    }

    // Unit 名字一行带过：地址芯片只说明「有东西」，名字说明「是什么」
    char names[64] = {0};
    int o = 0;
    for (int i = 0; i < s_n && o < (int)sizeof(names) - 12; ++i) {
        o += snprintf(names + o, sizeof(names) - o, "%s%s", i ? " · " : "", TV(unitName(s_addr[i])));
    }
    if (names[0]) ui::smallFit(8, 51, 224, cfg::MUTED, names);

    ui::canvas.drawFastHLine(8, 64, 224, cfg::LINE);

    // ── 六项系统指标（两列 × 三行）──────────────
    char v[32];

    if (rf.present()) snprintf(v, sizeof(v), "0x%02X %s", rf.chipVersion(), T(S_OK));
    else snprintf(v, sizeof(v), "%s", T(S_NOT_FOUND));
    kv(8, 67, T(S_DIAG_RF), v, rf.present() ? cfg::OK : cfg::DANGER);

    snprintf(v, sizeof(v), "%s %u/%u", nfc::ready() ? T(S_OK) : T(S_NOT_FOUND),
             nfc::idType(), nfc::idRev());
    kv(122, 67, T(S_DIAG_NFC), v, nfc::ready() ? cfg::OK : cfg::DIM);

    snprintf(v, sizeof(v), "%uK", (unsigned)(ESP.getFreeHeap() / 1024));
    kv(8, 83, T(S_DIAG_HEAP), v, cfg::TEXT);

    fmtUptime(v, sizeof(v));
    kv(122, 83, T(S_DIAG_UP), v, cfg::TEXT);

    snprintf(v, sizeof(v), "%d%% %.1fV", chrome::bat(), M5.Power.getBatteryVoltage() / 1000.0f);
    kv(8, 99, T(S_DIAG_BAT), v, chrome::bat() > 20 ? cfg::OK : cfg::DANGER);

    kv(122, 99, T(S_DIAG_FW), cfg::FW_VERSION, cfg::ACCENT);

    chrome::hint(i18n::S_DIAG_RESCAN, i18n::S_HINT_APP);
}

bool key(const core::KeyEvent& ev) {
    if (ev.type == core::KeyEvent::ENTER || ev.isCharCI('r')) {
        doScan();
        s_scanAt = millis();
        return true;
    }
    return false;
}

}  // namespace app_diag
