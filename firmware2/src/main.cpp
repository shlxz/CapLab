// CapLab 2.0 —— Cardputer-Adv Unit 工具箱
// 九格桌面 + 每格一个 App；1.5.1 的 RF / NFC 驱动原样留在 legacy/，
// 界面在 apps/a_rf.cpp、apps/a_nfc.cpp 里按 2.0 的 App 契约重写。
//
// 串口：help 看命令；snap 把当前屏幕回传成 PNG（无需拍照即可验收界面）
#include <M5Cardputer.h>
#include <Preferences.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <stdio.h>
#include <Wire.h>
#include <stdlib.h>
#include <string.h>

#include "cfg.h"
#include "core/app.h"
#include "core/chrome.h"
#include "core/settings.h"
#include "hal/grove_port.h"
#include "hal/units/env3.h"
#include "hal/units/tof.h"
#include "i18n.h"
#include "legacy/capture.h"
#include "legacy/cc1101_cap.h"
#include "legacy/nfc_reader.h"
#include "ui.h"

CapCC1101 rf;

// 射频页的 tab/扫频状态（a_rf.cpp 里定义，统计行要打出来）
namespace app_rf {
bool onCapTab();
bool scanning();
}  // namespace app_rf

static uint32_t s_lastFrame = 0;
static char     s_lastKey[24] = "-";
static bool     s_helpOpen = false;
static core::AppId s_helpFrom = core::AppId::HOME;

// 最后活动时间 / 是否已息屏：定义放前面，onEvent 里要刷新它
static uint32_t s_lastAct = 0;
static bool     s_dimmed  = false;

// ── 帮助浮层 ─────────────────────────────────────────────
// 2.0 的键位只有一套：方向键 + ENTER + DEL + 少量全局键。
// 帮助内容按“全局 / 本屏”两列排，和 1.x 的排版一致，用户不用重新学。
static void drawHelp() {
    const core::App& a = core::app(s_helpFrom);
    ui::clear(cfg::BG);
    ui::statusBar(T(S_MENU_HELP), TV(a.title), chrome::ccReady(), chrome::nfcReady(), chrome::bat());

    // 两列：左列全局键（哪一屏都生效），右列各屏专用键（底部提示条上也有）。
    // 1.x 的帮助是一列到底，2.0 多了 R/C/E/L/S 这些字母键，一列放不下。
    struct Row { const char* k; const char* v; };
    const Row left[5] = {
        {"H", T(S_H_HELP)},   {"G", T(S_H_LANG)},     {"ENTER", T(S_H_CONFIRM)},
        {"DEL", T(S_H_BACK)}, {"; .", T(S_H_UPDOWN)},
    };
    const Row right[5] = {
        {"1-9", T(S_H_NUM)},   {"1-4", T(S_H_DIRECT)}, {"R", T(S_H_RESEND)},
        {"C", T(S_H_CLEAR)},   {"L", T(S_H_LIB)},
    };

    // 键名一律画成键帽，和底部提示条同一套语言 ——
    // 1.x/2.0 早期这里是一列纯文本，键和说明长得一样，扫读时要逐个看。
    ui::cn(8, 20, cfg::ACCENT, T(S_COL_GLOBAL));
    ui::cn(124, 20, cfg::ACCENT, T(S_COL_APP));
    ui::canvas.drawFastHLine(8, 34, 224, cfg::LINE);

    for (int i = 0; i < 5; ++i) {
        const int y = 37 + i * 16;
        ui::keyCap(8, y, left[i].k);
        ui::cnFit(52, y, 68, cfg::MUTED, left[i].v);
        ui::keyCap(124, y, right[i].k);
        ui::cnFit(168, y, 66, cfg::MUTED, right[i].v);
    }

    ui::hintPair(T(S_HINT_HELP_L), T(S_HINT_HELP_R));
}

// ── 主渲染 ───────────────────────────────────────────────
static void render(uint32_t now) {
    if (s_helpOpen) {
        drawHelp();
    } else {
        const core::App& a = core::app(core::nav::current());
        if (a.render) a.render(now);
    }
    ui::drawToast(now);
    ui::commit();
}

// ── 按键 ─────────────────────────────────────────────────
static void onEvent(const core::KeyEvent& ev) {
    s_lastAct = millis();   // 任何按键都算“有人在用”

    // 帮助浮层优先吃掉按键：H / DEL 都原路返回
    if (s_helpOpen) {
        if (ev.isCharCI('h') || ev.type == core::KeyEvent::DEL || ev.type == core::KeyEvent::ENTER) {
            s_helpOpen = false;
        }
        return;
    }

    if (ev.isCharCI('g')) {
        core::toggleLang();
        return;
    }
    if (ev.isCharCI('h')) {
        s_helpFrom = core::nav::current();
        s_helpOpen = true;
        return;
    }

    if (ev.type == core::KeyEvent::DEL) {
        if (!core::nav::atHome()) core::nav::back();
        return;
    }

    const core::App& a = core::app(core::nav::current());
    if (a.key && a.key(ev)) return;

    // 方向键没人消费就当桌面导航，避免“按了没反应”
    if (core::nav::atHome()) {
        uint8_t& sel = core::homeSel();
        int col = sel % cfg::GRID_COLS;
        int row = sel / cfg::GRID_COLS;
        switch (ev.type) {
            case core::KeyEvent::UP:    row = (row + cfg::GRID_ROWS - 1) % cfg::GRID_ROWS; break;
            case core::KeyEvent::DOWN:  row = (row + 1) % cfg::GRID_ROWS; break;
            case core::KeyEvent::LEFT:  col = (col + cfg::GRID_COLS - 1) % cfg::GRID_COLS; break;
            case core::KeyEvent::RIGHT: col = (col + 1) % cfg::GRID_COLS; break;
            default: return;
        }
        sel = (uint8_t)(row * cfg::GRID_COLS + col);
    }
}

static void handleKeys() {
    if (!M5Cardputer.Keyboard.isChange()) return;
    if (!M5Cardputer.Keyboard.isPressed()) return;

    auto st = M5Cardputer.Keyboard.keysState();
    snprintf(s_lastKey, sizeof(s_lastKey), "d%d s%d e%d w%d", (int)st.del, (int)st.space,
             (int)st.enter, (int)st.word.size());

    core::KeyEvent ev;
    if (st.del) {
        ev.type = core::KeyEvent::DEL;
    } else if (st.enter) {
        ev.type = core::KeyEvent::ENTER;
    } else if (st.space) {
        ev.type = core::KeyEvent::SPACE;
    } else if (!st.word.empty()) {
        const char c = (char)st.word.front();
        switch (c) {
            case ';': ev.type = core::KeyEvent::UP; break;
            case '.': ev.type = core::KeyEvent::DOWN; break;
            case ',': ev.type = core::KeyEvent::LEFT; break;
            case '/': ev.type = core::KeyEvent::RIGHT; break;
            default:  ev.type = core::KeyEvent::CHAR; ev.ch = c; break;
        }
    }
    onEvent(ev);

    // 一次按下可能带多个字符，逐个补发
    if (st.word.size() > 1 && !st.del && !st.enter && !st.space) {
        for (size_t i = 1; i < st.word.size(); ++i) {
            core::KeyEvent more;
            more.type = core::KeyEvent::CHAR;
            more.ch = (char)st.word[i];
            onEvent(more);
        }
    }
}

// ── 串口协议（与 1.5.1 同名同义，方便沿用已有脚本）───────
static const char* B64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
static uint8_t* s_rle = nullptr;

static void cmdSnap() {
    render(millis());
    size_t n = 0;
    const uint8_t* raw = ui::framebuffer(n);
    const uint16_t* px = (const uint16_t*)raw;
    const size_t total = (size_t)cfg::W * cfg::H;

    const size_t cap = 100000;
    if (!s_rle) {
        s_rle = (uint8_t*)malloc(cap);
        if (!s_rle) {
            Serial.println("ERR snap nomem");
            return;
        }
    }

    size_t k = 0, i = 0;
    while (i < total && k + 3 <= cap) {
        uint16_t c = px[i];
        size_t run = 1;
        while (i + run < total && px[i + run] == c && run < 255) run++;
        s_rle[k++] = (uint8_t)run;
        s_rle[k++] = (uint8_t)(c & 0xFF);
        s_rle[k++] = (uint8_t)(c >> 8);
        i += run;
    }

    Serial.printf("SNAP %d %d RLE %u\n", cfg::W, cfg::H, (unsigned)(k / 3));
    char out[180];
    size_t o = 0;
    for (size_t j = 0; j < k; j += 3) {
        uint32_t v = (uint32_t)s_rle[j] << 16;
        if (j + 1 < k) v |= (uint32_t)s_rle[j + 1] << 8;
        if (j + 2 < k) v |= (uint32_t)s_rle[j + 2];
        out[o++] = B64[(v >> 18) & 63];
        out[o++] = B64[(v >> 12) & 63];
        out[o++] = B64[(v >> 6) & 63];
        out[o++] = B64[v & 63];
        if (o >= 176) {
            Serial.write((const uint8_t*)out, o);
            o = 0;
        }
    }
    if (o) Serial.write((const uint8_t*)out, o);
    Serial.flush();
    Serial.println();
}

static void cmdStat() {
    Serial.printf("STAT fw=%s lang=%s app=%d depth=%d help=%d band=%d tx=%d cc=%d ver=0x%02X nfc=%d bat=%d%% %.2fV heap=%u\n",
                  cfg::FW_VERSION, i18n::isEn() ? "en" : "zh", (int)core::nav::current(),
                  core::nav::depth(), (int)s_helpOpen, (int)core::settings().band,
                  (int)core::settings().tx, (int)rf.present(), rf.chipVersion(), (int)nfc::ready(),
                  chrome::bat(), M5.Power.getBatteryVoltage() / 1000.0f,
                  (unsigned)ESP.getFreeHeap());
    Serial.printf("NAV app=%d sel=%u key=[%s]\n", (int)core::nav::current(),
                  (unsigned)core::homeSel(), s_lastKey);
    // tab 是 static、进出页面都保留，光看屏幕推不出来，回归脚本要靠这行
    Serial.printf("RF tab=%d run=%d\n", (int)app_rf::onCapTab(), (int)app_rf::scanning());

    // 采集侧现场：按 ENTER 到底有没有真的进入守候、有没有边沿进来，看一眼就知道
    Serial.printf("CAP armed=%d edges=%u raw=%u segs=%u has=%d ok=%d disarm=%u\n",
                  (int)capture::armed(), (unsigned)capture::liveEdges(),
                  (unsigned)capture::rawEdges(), (unsigned)capture::data().n,
                  (int)capture::hasData(), (int)capture::decoded().ok,
                  (unsigned)capture::disarmCount());

    // 总线现状：和诊断页同源，串口也能直接看到。
    // 注意不能硬扫 —— Grove 被红外页占成 GPIO 时，acquireI2C() 会把引脚从
    // 中断采集手里抢走，正在等的遥控器就再也不会响应了。
    if (hal::GrovePort::mode() == hal::PortMode::GPIO) {
        Serial.println("I2C busy (grove held as GPIO by IR app)");
        return;
    }
    uint8_t addr[12];
    hal::GrovePort::acquireI2C();
    int n = hal::GrovePort::scan(addr, 12);
    hal::GrovePort::releaseI2C();
    Serial.printf("I2C n=%d", n);
    for (int i = 0; i < n && i < 12; ++i) Serial.printf(" %02X", addr[i]);
    Serial.println();
}

static void cmdHelp() {
    Serial.println("CMDS: help stat snap ui <home|rf|nfc|env|ir|tof|dash|settings|diag|about>");
    Serial.println("      open <n> back home sel <n> key <c> ch <c> lang [zh|en] i2c bright <n>");
    Serial.println("      demo (synthetic EV1527 into capture buffer)");
}

static void cliExec(char* line) {
    char* cmd = line;
    while (*cmd == ' ' || *cmd == '\t') ++cmd;
    char* arg = cmd;
    while (*arg && *arg != ' ' && *arg != '\t') ++arg;
    if (*arg) {
        *arg++ = '\0';
        while (*arg == ' ' || *arg == '\t') ++arg;
        if (!*arg) arg = nullptr;
    } else {
        arg = nullptr;
    }
    if (!*cmd) return;

    if (!strcmp(cmd, "help")) { cmdHelp(); return; }
    if (!strcmp(cmd, "stat")) { cmdStat(); return; }
    if (!strcmp(cmd, "snap")) { cmdSnap(); return; }
    if (!strcmp(cmd, "reboot")) { Serial.println("OK reboot"); Serial.flush(); delay(60); ESP.restart(); return; }

    if (!strcmp(cmd, "fonts")) {
        ui::canvas.setFont(&fonts::efontCN_10);
        int h10 = ui::canvas.fontHeight(), w10 = ui::canvas.textWidth("中");
        ui::canvas.setFont(&fonts::efontCN_12);
        int h12 = ui::canvas.fontHeight(), w12 = ui::canvas.textWidth("中");
        ui::canvas.setFont(&fonts::efontCN_16);
        int h16 = ui::canvas.fontHeight();
        ui::canvas.setFont(&fonts::Font0);
        int h0 = ui::canvas.fontHeight();
        Serial.printf("FONTS cn10 h=%d w=%d | cn12 h=%d w=%d | cn16 h=%d | font0 h=%d\n", h10, w10,
                      h12, w12, h16, h0);
        return;
    }

    if (!strcmp(cmd, "tw")) {
        // 量宽：textWidth 与实际落笔宽度对不上时，右对齐元素会贴边被裁。
        // 用法：tw 100%   → 三档字体各报一次 textWidth
        if (!arg) { Serial.println("ERR tw"); return; }
        ui::canvas.setFont(&fonts::efontCN_10);
        int w10 = ui::canvas.textWidth(arg);
        ui::canvas.setFont(&fonts::efontCN_12);
        int w12 = ui::canvas.textWidth(arg);
        ui::canvas.setFont(&fonts::efontCN_16);
        int w16 = ui::canvas.textWidth(arg);
        ui::canvas.setFont(&fonts::Font0);
        int w0 = ui::canvas.textWidth(arg);
        Serial.printf("TW \"%s\" cn10=%d cn12=%d cn16=%d font0=%d\n", arg, w10, w12, w16, w0);
        return;
    }

    if (!strcmp(cmd, "ui")) {
        if (!arg) { Serial.println("ERR ui"); return; }
        static const struct { const char* n; core::AppId id; } M[] = {
            {"home", core::AppId::HOME},   {"rf", core::AppId::RF},     {"nfc", core::AppId::NFC},
            {"env", core::AppId::ENV},     {"ir", core::AppId::IR},     {"tof", core::AppId::TOF},
            {"dash", core::AppId::DASH},   {"settings", core::AppId::SETTINGS},
            {"diag", core::AppId::DIAG},   {"about", core::AppId::ABOUT},
        };
        for (auto& m : M) {
            if (!strcmp(arg, m.n)) {
                core::nav::goHome();
                if (m.id != core::AppId::HOME) core::nav::open(m.id);
                s_helpOpen = false;
                Serial.printf("OK ui %s\n", arg);
                return;
            }
        }
        Serial.println("ERR ui");
        return;
    }

    if (!strcmp(cmd, "open")) {
        int n = arg ? atoi(arg) : 1;
        if (n >= 1 && n <= 9) {
            core::homeSel() = (uint8_t)(n - 1);
            core::AppId id = core::gridAt(n - 1);
            if (id != core::AppId::COUNT && core::app(id).enabled) {
                core::nav::open(id);
                Serial.printf("OK open %d\n", n);
                return;
            }
            Serial.println("ERR open disabled");
            return;
        }
        Serial.println("ERR open");
        return;
    }

    if (!strcmp(cmd, "back")) { core::nav::back(); Serial.println("OK back"); return; }
    if (!strcmp(cmd, "home")) { core::nav::goHome(); s_helpOpen = false; Serial.println("OK home"); return; }
    if (!strcmp(cmd, "help_on")) { s_helpFrom = core::nav::current(); s_helpOpen = true; Serial.println("OK"); return; }

    if (!strcmp(cmd, "sel")) {
        int n = arg ? atoi(arg) : 0;
        if (n >= 1 && n <= 9) { core::homeSel() = (uint8_t)(n - 1); Serial.printf("OK sel %d\n", n); }
        else Serial.println("ERR sel");
        return;
    }

    if (!strcmp(cmd, "key")) {
        if (!arg || !arg[0]) { Serial.println("ERR key"); return; }
        core::KeyEvent ev;
        const char c = arg[0];
        if (c == 'e' || c == 'E') ev.type = core::KeyEvent::ENTER;
        else if (c == 'd' || c == 'D') ev.type = core::KeyEvent::DEL;
        else if (c == 's') ev.type = core::KeyEvent::SPACE;
        else if (c == 'u') ev.type = core::KeyEvent::UP;
        else if (c == 'n') ev.type = core::KeyEvent::DOWN;
        else if (c == 'l') ev.type = core::KeyEvent::LEFT;
        else if (c == 'r') ev.type = core::KeyEvent::RIGHT;
        else { ev.type = core::KeyEvent::CHAR; ev.ch = c; }
        onEvent(ev);
        Serial.println("OK key");
        return;
    }

    // key 里 e/d/s/u/n/l/r 被方向键占用，NFC 的 E(模拟)/D(删卡)、IR 的 S(发送)
    // 这类字母键就没法注入。测这些分支用 ch —— 永远是字面字符。
    if (!strcmp(cmd, "ch")) {
        if (!arg || !arg[0]) { Serial.println("ERR ch"); return; }
        core::KeyEvent ev;
        ev.type = core::KeyEvent::CHAR;
        ev.ch = arg[0];
        onEvent(ev);
        Serial.printf("OK ch %c\n", arg[0]);
        return;
    }

    if (!strcmp(cmd, "lang")) {
        if (arg && !strcmp(arg, "en")) { if (!i18n::isEn()) core::toggleLang(); }
        else if (arg && !strcmp(arg, "zh")) { if (i18n::isEn()) core::toggleLang(); }
        Serial.printf("OK lang=%s\n", i18n::isEn() ? "en" : "zh");
        return;
    }

    if (!strcmp(cmd, "bright")) {
        int v = arg ? atoi(arg) : 110;
        if (v < 8) v = 8;
        if (v > 255) v = 255;
        core::setBright((uint8_t)v);
        Serial.printf("OK bright=%d\n", v);
        return;
    }

    if (!strcmp(cmd, "i2c")) {
        if (hal::GrovePort::mode() == hal::PortMode::GPIO) {
            Serial.println("ERR i2c busy (grove held by IR)");
            return;
        }
        uint8_t addr[12];
        hal::GrovePort::acquireI2C();
        int n = hal::GrovePort::scan(addr, 12);
        hal::GrovePort::releaseI2C();
        Serial.printf("I2C n=%d", n);
        for (int i = 0; i < n && i < 12; ++i) Serial.printf(" %02X", addr[i]);
        Serial.println();
        return;
    }

    // 造一帧合成 EV1527 波形塞进采集缓冲，用于在没有遥控器时检查界面排版
    if (!strcmp(cmd, "demo")) {
        capture::demoFill();
        Serial.printf("OK demo n=%u text=%s ok=%d\n", capture::data().n, capture::decoded().text,
                      (int)capture::decoded().ok);
        return;
    }

    if (!strcmp(cmd, "qmp")) {
        // 临时诊断：确认 QMP6988 的复位时序与校准区读法
        hal::GrovePort::acquireI2C();
        auto rd = [](uint8_t reg, uint8_t* b, size_t n) -> bool {
            Wire.beginTransmission(0x70);
            Wire.write(reg);
            if (Wire.endTransmission(false) != 0) return false;
            if ((size_t)Wire.requestFrom(0x70, (int)n) != n) return false;
            for (size_t i = 0; i < n; ++i) b[i] = (uint8_t)Wire.read();
            return true;
        };
        uint8_t id = 0;
        bool o = rd(0xD1, &id, 1);
        Serial.printf("QMP id ok=%d id=0x%02X\n", (int)o, id);
        Wire.beginTransmission(0x70); Wire.write(0xE0); Wire.write(0xE6);
        int e = Wire.endTransmission();
        Serial.printf("QMP reset wr=%d\n", e);
        delay(30);
        o = rd(0xD1, &id, 1);
        Serial.printf("QMP after reset ok=%d id=0x%02X\n", (int)o, id);
        uint8_t d[25] = {0};
        bool bulk = rd(0xA0, d, 25);
        Serial.printf("QMP cal bulk=%d:", (int)bulk);
        if (bulk) for (int i = 0; i < 25; ++i) Serial.printf(" %02X", d[i]);
        Serial.println();
        uint8_t one = 0;
        o = rd(0xA0, &one, 1);
        Serial.printf("QMP cal single ok=%d v=0x%02X\n", (int)o, one);
        hal::GrovePort::releaseI2C();
        return;
    }

    if (!strcmp(cmd, "qmp2")) {
        hal::env3::Data d;
        hal::env3::begin();
        hal::env3::read(d);
        hal::env3::dump();
        Serial.printf("QMP read sht=%d qmp=%d t=%.2f p=%.2f\n", (int)d.shtOk, (int)d.qmpOk,
                      d.tempC, d.pressHpa);
        return;
    }

    if (!strcmp(cmd, "env")) {
        hal::env3::Data d;
        const int n = hal::env3::begin();
        hal::env3::read(d);
        Serial.printf("ENV n=%d sht=%d qmp=%d t=%.2fC rh=%.2f%% p=%.2fhPa alt=%.1fm\n", n,
                      (int)d.shtOk, (int)d.qmpOk, d.tempC, d.rh, d.pressHpa, d.altM);
        return;
    }

    if (!strcmp(cmd, "tof1")) {
        hal::tof::Reading r;
        const int ok = hal::tof::begin();
        for (int i = 0; i < 3; ++i) {
            hal::tof::singleShot(r);
            Serial.printf("TOF1 init=%d ok=%d mm=%u status=%u timeout=%d\n", ok, (int)r.ok,
                          (unsigned)r.mm, (unsigned)r.status, (int)r.timeout);
            delay(200);
        }
        return;
    }

    if (!strcmp(cmd, "tofdbg")) {
        const int ok = hal::tof::begin();
        delay(200);
        hal::GrovePort::acquireI2C();
        auto rd8 = [](uint16_t reg) -> int {
            Wire.beginTransmission(0x29);
            Wire.write((uint8_t)(reg >> 8));
            Wire.write((uint8_t)(reg & 0xFF));
            if (Wire.endTransmission(false) != 0) return -1;
            if (Wire.requestFrom(0x29, 1) != 1) return -2;
            return Wire.read();
        };
        auto rd16 = [](uint16_t reg) -> int {
            Wire.beginTransmission(0x29);
            Wire.write((uint8_t)(reg >> 8));
            Wire.write((uint8_t)(reg & 0xFF));
            if (Wire.endTransmission(false) != 0) return -1;
            if (Wire.requestFrom(0x29, 2) != 2) return -2;
            int v = Wire.read() << 8;
            v |= Wire.read();
            return v;
        };
        Serial.printf("TOFDBG init=%d\n", ok);
        Serial.printf("  model=0x%04X (expect 0xEACC)\n", rd16(0x010F));
        Serial.printf("  gpio_tio=0x%02X  <- bit0=1 表示有中断\n", rd8(0x0031));
        Serial.printf("  int_status=0x%02X\n", rd8(0x0087));
        Serial.printf("  range_status=0x%02X\n", rd8(0x0089));
        Serial.printf("  range_mm=%d\n", rd16(0x0096));
        Serial.printf("  phase=0x%04X\n", rd16(0x008C));
        Serial.printf("  sigma=%d\n", rd16(0x0094));
        hal::GrovePort::releaseI2C();
        return;
    }

    if (!strcmp(cmd, "tof")) {
        hal::tof::Reading r;
        const int ok = hal::tof::begin();
        for (int i = 0; i < 3; ++i) {
            hal::tof::read(r);
            Serial.printf("TOF init=%d ok=%d mm=%u status=%u timeout=%d\n", ok, (int)r.ok,
                          (unsigned)r.mm, (unsigned)r.status, (int)r.timeout);
            delay(60);
        }
        return;
    }

    Serial.printf("ERR unknown %s\n", cmd);
}

static char s_cli[96];
static size_t s_cliLen = 0;

// ── 自动息屏 ─────────────────────────────────────────────
// 设置里那一项不能是死选项：到点关背光，任意按键点亮，这次按键被吞掉
// （否则"唤醒用的那一下"会顺手触发界面上的动作，很吓人）。
static void wake() {
    if (!s_dimmed) return;
    s_dimmed = false;
    M5Cardputer.Display.setBrightness(core::settings().bright);
}

static void checkSleep(uint32_t now) {
    const uint8_t sec = core::settings().sleepSec;
    if (!sec) {
        wake();
        return;
    }
    if (s_dimmed) {
        if (M5Cardputer.Keyboard.isChange()) {
            s_lastAct = now;
            wake();
        }
        return;
    }
    if (now - s_lastAct >= (uint32_t)sec * 1000) {
        s_dimmed = true;
        M5Cardputer.Display.setBrightness(0);
    }
}

static void cliPoll() {
    while (Serial.available()) {
        int c = Serial.read();
        if (c < 0) break;
        if (c == '\r') continue;
        if (c == '\n') {
            s_cli[s_cliLen] = 0;
            if (s_cliLen) cliExec(s_cli);
            s_cliLen = 0;
            continue;
        }
        if (s_cliLen < sizeof(s_cli) - 1) s_cli[s_cliLen++] = (char)c;
    }
}

// ── 启动 ─────────────────────────────────────────────────
static void drawSplash(const char* status) {
    ui::clear(cfg::BG);
    ui::fill(0, 0, cfg::W, 3, cfg::ACCENT);
    ui::setFont(&fonts::Font4);
    ui::text(12, 30, cfg::TEXT, "CAP LAB");
    ui::setFont(&fonts::Font2);
    ui::text(14, 62, cfg::ACCENT, "2.0  Unit Suite");
    ui::small(14, 82, cfg::MUTED, "sub-GHz / NFC / ENV / IR / ToF");
    ui::cn(14, 100, cfg::DIM, status);
    ui::smallFit(150, 100, 84, cfg::DIM, cfg::FW_VERSION);
    ui::commit();
}

void setup() {
    esp_log_level_set("gpio", ESP_LOG_NONE);

    auto m5cfg = M5.config();
    M5Cardputer.begin(m5cfg, true);
    if (M5Cardputer.Display.height() > M5Cardputer.Display.width()) {
        M5Cardputer.Display.setRotation(1);
    }
    M5Cardputer.Display.fillScreen(TFT_BLACK);

    Serial.begin(115200);
    delay(120);

    core::loadSettings();   // 先读回语言/亮度，启动画面也跟着走
    ui::begin();
    drawSplash(T(S_BOOT_POWER));

    Serial.printf("[boot] CapLab %s lang=%s\n", cfg::FW_VERSION, i18n::isEn() ? "en" : "zh");

    // 字体度量只打一次：格子排版全靠这些数字，肉眼调像素容易反复返工
    {
        ui::canvas.setFont(&fonts::efontCN_10);
        const int h10 = ui::canvas.fontHeight(), w10 = ui::canvas.textWidth("中");
        ui::canvas.setFont(&fonts::efontCN_12);
        const int h12 = ui::canvas.fontHeight(), w12 = ui::canvas.textWidth("中");
        ui::canvas.setFont(&fonts::efontCN_16);
        const int h16 = ui::canvas.fontHeight();
        Serial.printf("[boot] font cn10 h=%d w=%d | cn12 h=%d w=%d | cn16 h=%d\n", h10, w10, h12, w12, h16);
    }

    hal::GrovePort::begin();

    rf.begin();
    Serial.printf("[boot] cc1101 ver=0x%02X ok=%d\n", rf.chipVersion(), (int)rf.present());

    bool nfcOk = nfc::begin();
    Serial.printf("[boot] nfc ready=%d id=%u/%u\n", (int)nfcOk, nfc::idType(), nfc::idRev());

    rf.setBand((CapBand)core::settings().band);
    capture::begin(&rf);

    drawSplash(nfcOk ? T(S_BOOT_READY) : T(S_BOOT_NFC_OFF));
    delay(320);

    core::nav::goHome();
    Serial.println("READY");
    cmdHelp();
}

void loop() {
    M5Cardputer.update();

    const uint32_t now = millis();
    checkSleep(now);

    if (s_dimmed) {          // 息屏期间不渲染、不派发按键，只等唤醒
        delay(40);
        return;
    }

    handleKeys();
    cliPoll();

    // 亮度/音量连着按的时候，攒 1.5 秒再落盘一次
    static uint32_t s_lastFlush = 0;
    if (now - s_lastFlush > 1500) {
        s_lastFlush = now;
        core::flushSettings();
    }

    const core::App& a = core::app(core::nav::current());
    if (a.tick) a.tick(now);

    if (now - s_lastFrame >= 33) {
        s_lastFrame = now;
        render(now);
    }

    delay(2);
}
