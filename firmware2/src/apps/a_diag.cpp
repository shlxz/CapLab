// 诊断：Grove 总线扫描 + Unit 识别 + 系统状态
//
// 复用 M0 的扫描结论：每 1.5 秒自动重扫，热插拔 Unit 立刻能看到地址进出。
// 注意：Grove 被红外页占成 GPIO 时不能抢总线，所以这里只在渲染时扫。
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

static void smallRight(int xr, int y, uint16_t col, const char* s) {
    ui::setFont(&fonts::efontCN_10);
    ui::textRight(xr, y + 2, col, s);
}

void render(uint32_t now) {
    if (now - s_scanAt > 1500) {
        s_scanAt = now;
        doScan();
    }

    chrome::begin(AppId::DIAG);

    // ── Grove 总线 ────────────────────────────────
    ui::small(6, 21, cfg::ACCENT, T(S_DIAG_I2C));
    char buf[64];
    if (s_n == 0) {
        smallRight(232, 19, cfg::DIM, T(S_DIAG_NONE));
    } else {
        int o = 0;
        for (int i = 0; i < s_n && o < (int)sizeof(buf) - 5; ++i) {
            o += snprintf(buf + o, sizeof(buf) - o, "%s0x%02X", i ? " " : "", s_addr[i]);
        }
        smallRight(232, 19, cfg::TEXT, buf);
    }

    // ── 识别出的 Unit（两列，最多 4 个）────────────
    int shown = 0;
    for (int i = 0; i < s_n && shown < 4; ++i) {
        const i18n::Str nm = unitName(s_addr[i]);
        const int x = (shown % 2) ? 124 : 6;
        const int y = 33 + (shown / 2) * 12;
        char line[40];
        snprintf(line, sizeof(line), "0x%02X %s", s_addr[i], TV(nm));
        ui::smallFit(x, y, 108, knownAddr(s_addr[i]) ? cfg::TEXT : cfg::MUTED, line);
        ++shown;
    }
    if (s_n == 0) {
        ui::small(6, 33, cfg::DIM, T(S_DIAG_NONE));
    }

    // ── 分隔 ──────────────────────────────────────
    ui::canvas.drawFastHLine(6, 60, 228, cfg::LINE);

    // ── 射频 / NFC ────────────────────────────────
    ui::small(6, 66, cfg::MUTED, T(S_DIAG_RF));
    char rfBuf[24];
    if (rf.present()) snprintf(rfBuf, sizeof(rfBuf), "0x%02X %s", rf.chipVersion(), T(S_OK));
    else snprintf(rfBuf, sizeof(rfBuf), "%s", T(S_NOT_FOUND));
    smallRight(112, 64, rf.present() ? cfg::OK : cfg::DANGER, rfBuf);

    ui::small(124, 66, cfg::MUTED, T(S_DIAG_NFC));
    char nfcBuf[20];
    snprintf(nfcBuf, sizeof(nfcBuf), "%s %u/%u", nfc::ready() ? T(S_OK) : T(S_NOT_FOUND),
             nfc::idType(), nfc::idRev());
    smallRight(232, 64, nfc::ready() ? cfg::OK : cfg::DIM, nfcBuf);

    // ── 内存 / 运行时间 ───────────────────────────
    ui::small(6, 82, cfg::MUTED, T(S_DIAG_HEAP));
    snprintf(buf, sizeof(buf), "%uK", (unsigned)(ESP.getFreeHeap() / 1024));
    smallRight(112, 80, cfg::TEXT, buf);

    ui::small(124, 82, cfg::MUTED, T(S_DIAG_UP));
    char up[16];
    fmtUptime(up, sizeof(up));
    smallRight(232, 80, cfg::TEXT, up);

    // ── 电池 / 固件 ───────────────────────────────
    ui::small(6, 98, cfg::MUTED, T(S_DIAG_BAT));
    snprintf(buf, sizeof(buf), "%d%%  %.2fV", chrome::bat(), M5.Power.getBatteryVoltage() / 1000.0f);
    smallRight(112, 96, chrome::bat() > 20 ? cfg::OK : cfg::DANGER, buf);

    ui::small(124, 98, cfg::MUTED, T(S_DIAG_FW));
    smallRight(232, 96, cfg::ACCENT, cfg::FW_VERSION);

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
