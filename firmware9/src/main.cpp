// CloudTerm —— Cardputer ADV 口袋云终端
//
// 设备 = 40x6 字符屏 + 键盘；云端 = 真 shell（或 LLM 假终端）。
// ANSI 全在服务端解析，设备只画 UTF-8 纯文本帧。见 tools/cloudterm_server.py。
//
// 键盘：
//   普通键 → 本地输入行，回车发给云端
//   fn + a-z → Ctrl-A..Ctrl-Z（fn+c = Ctrl-C，fn+d = Ctrl-D）
//   fn + ; . , / → 翻屏；fn + 空格 → 中英切换；fn+w → 配网页
//
// 本地命令（输入行打，回车执行）：
//   /wifi /conn /dis /clear /help
//   其余 /xxx 直接转发云端（含 /fake、/real）
//
// 串口命令（配置与验收）：
//   stat | help | wifi [...] | host <ip> <port> | token <t>
//   conn | dis | key <text> | ch <c> | fn <c> | ent | del
//   ui term|wifi | snap | reboot | kbdlog
#include <M5Cardputer.h>
#include <esp_heap_caps.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app/term.h"
#include "cfg.h"
#include "ime/ime.h"
#include "net/relay.h"
#include "net/wifi_mgr.h"
#include "ui.h"

enum Screen { SCR_TERM = 0, SCR_WIFI = 1 };
static Screen s_scr = SCR_TERM;
static uint32_t s_lastPaint = 0;
static bool s_wantWifiSetup = false;
static bool s_kbdLog = false;

// ── 屏幕切换 ─────────────────────────────────────────────
static void gotoWifi() { s_scr = SCR_WIFI; ime::reset(); }
static void gotoTerm() { s_scr = SCR_TERM; term::enter(); }

static void onFrame(const char* text, int rows, void*) {
    if (s_scr == SCR_TERM) term::onFrame(text, rows);
}

// ── 配网页（极简：串口配，屏上只显示状态）────────────────
static void renderWifi() {
    ui::clear(cfg::BG);
    ui::fill(0, 0, cfg::W, 3, cfg::WARN);
    ui::cn(6, 4, cfg::TEXT, "WiFi setup (serial)");
    ui::cn(6, 24, cfg::MUTED, "wifi scan");
    ui::cn(6, 40, cfg::MUTED, "wifi psk <ssid> <pass>");
    ui::cn(6, 56, cfg::MUTED, "wifi connect");
    char b[80];
    snprintf(b, sizeof(b), "ssid=%s state=%d", net::ssid(), net::state());
    ui::cn(6, 80, cfg::ACCENT, b);
    snprintf(b, sizeof(b), "ip=%s rssi=%d", net::ip(), net::rssi());
    ui::cn(6, 96, cfg::MUTED, b);
    ui::cn(6, 116, cfg::DIM, "fn+DEL or DEL: back");
    ui::commit();
}

// ── 本地命令 ─────────────────────────────────────────────
static void toastAndRender(const char* msg, uint16_t col) {
    ui::toast(msg, col);
    if (s_scr == SCR_TERM) term::render();
    else renderWifi();
}

// 返回 true = 命令被本地吃掉，不转发
static bool localCommand(const char* t) {
    if (!strcmp(t, "/help")) {
        toastAndRender("/wifi /conn /dis /clear /help", cfg::ACCENT);
        return true;
    }
    if (!strcmp(t, "/wifi")) { gotoWifi(); return true; }
    if (!strcmp(t, "/conn")) { relay::kick(); toastAndRender("connecting...", cfg::ACCENT); return true; }
    if (!strcmp(t, "/dis")) { relay::disconnect(); toastAndRender("disconnected", cfg::WARN); return true; }
    if (!strcmp(t, "/clear")) { term::enter(); term::render(); return true; }
    return false;
}

// ── 键盘 ─────────────────────────────────────────────────
static char fnCtrl(char c) {
    if (c >= 'a' && c <= 'z') return (char)(c - 'a' + 1);
    if (c >= 'A' && c <= 'Z') return (char)(c - 'A' + 1);
    return 0;
}

static void dispatchKey(char c, bool fn, bool del, bool enter, bool tab) {
    if (s_scr == SCR_WIFI) {
        if (del || (fn && del)) gotoTerm();
        return;
    }

    if (fn) {
        const char ctrl = fnCtrl(c);
        if (ctrl) {
            if (relay::connected()) relay::sendKey(&ctrl, 1);
            else toastAndRender("offline", cfg::WARN);
            return;
        }
        if (c == ';') { term::scrollBy(1); term::render(); return; }
        if (c == '.') { term::scrollBy(-1); term::render(); return; }
        if (c == ',') { term::scrollBy(6); term::render(); return; }
        if (c == '/') { term::scrollBy(-6); term::render(); return; }
        if (c == ' ') {
            if (!ime::ready()) { toastAndRender("no pinyin dict", cfg::WARN); return; }
            ime::toggle();
            toastAndRender(ime::on() ? "IME CN" : "IME EN", cfg::ACCENT);
            return;
        }
        if (c == 'w') { gotoWifi(); return; }
        if (c == 'h') { toastAndRender("/help", cfg::ACCENT); return; }
        return;
    }

    if (enter) {
        if (ime::hasBuf()) {
            const char* s = ime::commit(ime::sel());
            if (s) term::feedStr(s);
            term::render();
            return;
        }
        const char* t = term::input();
        if (!t || !*t) return;
        if (!localCommand(t)) {
            if (!relay::connected()) { toastAndRender("offline - /conn first", cfg::WARN); return; }
            relay::sendLine(t);
        }
        term::clearInput();
        term::render();
        return;
    }
    if (del) {
        if (ime::hasBuf()) ime::backspace();
        else term::backspace();
        term::render();
        return;
    }
    if (tab) {
        if (ime::hasBuf()) ime::nextPage();
        return;
    }
    if (ime::hasBuf() && (c == ';' || c == '.')) { ime::moveSel(c == ';' ? 1 : -1); term::render(); return; }
    if (ime::hasBuf() && c >= '1' && c <= '4') {
        const char* s = ime::commit(ime::page() * 4 + (c - '1'));
        if (s) term::feedStr(s);
        term::render();
        return;
    }
    if (c) {
        const bool cmdLine = term::input()[0] == '/';
        if (!cmdLine && ime::on() && ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')))
            ime::feed(c);
        else term::feed(c);
        term::render();
    }
}

static void pollKeyboard() {
    auto& kb = M5Cardputer.Keyboard;
    if (!kb.isChange() || !kb.isPressed()) return;
    auto& st = kb.keysState();
    if (s_kbdLog) {
        char w[32] = {0};
        size_t k = 0;
        for (char c : st.word) if (k + 1 < sizeof(w)) w[k++] = c;
        Serial.printf("KB fn=%d del=%d ent=%d tab=%d scr=%d word=%s\n",
                      (int)st.fn, (int)st.del, (int)st.enter, (int)st.tab, (int)s_scr, w);
    }
    bool any = false;
    for (char c : st.word) { dispatchKey(c, st.fn, st.del, st.enter, st.tab); any = true; }
    if (!any && (st.enter || st.del || st.tab))
        dispatchKey(0, st.fn, st.del, st.enter, st.tab);
}

// ── 串口截图（CapLab 协议）───────────────────────────────
static const char* B64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
static uint8_t* s_rle = nullptr;
static size_t s_rleLen = 0;
static const size_t SNAP_CHUNK = 240;

static void snapEmitChunk(size_t idx) {
    const size_t off = idx * SNAP_CHUNK;
    if (!s_rle || off >= s_rleLen) return;
    size_t n = s_rleLen - off;
    if (n > SNAP_CHUNK) n = SNAP_CHUNK;
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; ++i) {
        crc ^= s_rle[off + i];
        for (int k = 0; k < 8; ++k) crc = (crc >> 1) ^ (0xEDB88320u & (-(int32_t)(crc & 1)));
    }
    Serial.printf("C%u %08x:", (unsigned)idx, (unsigned)(crc ^ 0xFFFFFFFFu));
    char out[4];
    size_t o = 0;
    for (size_t j = 0; j < n; j += 3) {
        uint32_t v = (uint32_t)s_rle[off + j] << 16;
        if (j + 1 < n) v |= (uint32_t)s_rle[off + j + 1] << 8;
        if (j + 2 < n) v |= (uint32_t)s_rle[off + j + 2];
        out[o++] = B64[(v >> 18) & 63];
        out[o++] = B64[(v >> 12) & 63];
        out[o++] = B64[(v >> 6) & 63];
        out[o++] = B64[v & 63];
        if (o == 4) { Serial.write((const uint8_t*)out, o); o = 0; }
    }
    if (o) Serial.write((const uint8_t*)out, o);
    Serial.println();
}

static void cmdSnap() {
    if (s_scr == SCR_TERM) term::render(); else renderWifi();
    const size_t cap = 48000;
    if (!s_rle) {
        s_rle = (uint8_t*)malloc(cap);
        if (!s_rle) { Serial.println("ERR snap nomem"); return; }
    }
    size_t n = 0;
    const uint8_t* raw = ui::framebuffer(n);
    const uint16_t* px = (const uint16_t*)raw;
    const size_t total = (size_t)cfg::W * cfg::H;
    size_t k = 0, i = 0;
    while (i < total && k + 3 <= cap) {
        const uint16_t c = px[i];
        size_t run = 1;
        while (i + run < total && px[i + run] == c && run < 255) ++run;
        s_rle[k++] = (uint8_t)run;
        s_rle[k++] = (uint8_t)(c & 0xFF);
        s_rle[k++] = (uint8_t)(c >> 8);
        i += run;
    }
    s_rleLen = k;
    const size_t chunks = (k + SNAP_CHUNK - 1) / SNAP_CHUNK;
    Serial.printf("SNAP %d %d RLE %u CHUNKS %u\n", cfg::W, cfg::H, (unsigned)(k / 3), (unsigned)chunks);
    for (size_t c = 0; c < chunks; ++c) snapEmitChunk(c);
    Serial.flush();
}

// ── 串口命令 ─────────────────────────────────────────────
static void cmdHelp() {
    Serial.println("CMD stat|help|wifi|host|token|conn|dis|key|ch|fn|ent|del|ui|snap|reboot|kbdlog");
}

static void cmdStat() {
    char mk[40];
    relay::maskToken(mk, sizeof(mk));
    Serial.printf("CT fw=%s wifi=%d ssid=%s ip=%s rssi=%d heap=%u\n",
                  cfg::FW_VERSION, net::state(), net::ssid(), net::ip(), net::rssi(),
                  (unsigned)ESP.getFreeHeap());
    Serial.printf("CT relay=%d connected=%d host=%s:%u token=%s frames=%u err=%s\n",
                  relay::state(), (int)relay::connected(), relay::cfg().host, relay::cfg().port,
                  mk, (unsigned)relay::frames(), relay::lastErr());
    Serial.printf("CT screen=%d input=%u ime=%d\n",
                  (int)s_scr, (unsigned)strlen(term::input()), (int)ime::on());
}

static int splitArgs(char* s, char** out, int n) {
    int k = 0;
    char* p = s;
    while (*p && k < n) {
        while (*p == ' ' || *p == '\t') ++p;
        if (!*p) break;
        out[k++] = p;
        while (*p && *p != ' ' && *p != '\t') ++p;
        if (*p) *p++ = 0;
    }
    return k;
}

static void cliExec(char* line) {
    char cmd[32] = {0};
    char* arg = nullptr;
    char* p = line;
    while (*p && *p != ' ') ++p;
    const size_t clen = (size_t)(p - line);
    if (clen >= sizeof(cmd)) return;
    memcpy(cmd, line, clen);
    if (*p) { *p = 0; arg = p + 1; }

    if (!strcmp(cmd, "stat")) { cmdStat(); return; }
    if (!strcmp(cmd, "help")) { cmdHelp(); return; }
    if (!strcmp(cmd, "snap")) { cmdSnap(); return; }
    if (!strcmp(cmd, "reboot")) { ESP.restart(); return; }
    if (!strcmp(cmd, "kbdlog")) { s_kbdLog = !s_kbdLog; Serial.printf("OK kbdlog=%d\n", (int)s_kbdLog); return; }

    if (!strcmp(cmd, "host")) {
        if (!arg) { Serial.printf("HOST %s:%u\n", relay::cfg().host, relay::cfg().port); return; }
        char* a[2] = {0};
        if (splitArgs(arg, a, 2) < 2) { Serial.println("ERR host <ip> <port>"); return; }
        relay::setHost(a[0], (uint16_t)atoi(a[1]));
        Serial.printf("OK host=%s:%u\n", relay::cfg().host, relay::cfg().port);
        return;
    }
    if (!strcmp(cmd, "token")) {
        if (!arg) { char mk[40]; relay::maskToken(mk, sizeof(mk)); Serial.printf("TOKEN %s\n", mk); return; }
        relay::setToken(arg);
        char mk[40]; relay::maskToken(mk, sizeof(mk));
        Serial.printf("OK token=%s\n", mk);
        return;
    }
    if (!strcmp(cmd, "conn")) { relay::kick(); Serial.println("OK conn"); return; }
    if (!strcmp(cmd, "dis")) { relay::disconnect(); Serial.println("OK dis"); return; }
    if (!strcmp(cmd, "key")) {
        if (!arg) { Serial.println("ERR key <text>"); return; }
        Serial.printf("KEY send=%d ok=%d\n", (int)strlen(arg), (int)relay::sendLine(arg));
        return;
    }
    if (!strcmp(cmd, "ui")) {
        if (!arg) { Serial.printf("UI %d\n", (int)s_scr); return; }
        if (!strcmp(arg, "wifi")) gotoWifi(); else gotoTerm();
        Serial.printf("OK ui=%d\n", (int)s_scr);
        return;
    }
    if (!strcmp(cmd, "ch")) {
        if (!arg) return;
        if (!strcmp(arg, "ent")) dispatchKey(0, false, false, true, false);
        else if (!strcmp(arg, "del")) dispatchKey(0, false, true, false, false);
        else if (!strcmp(arg, "tab")) dispatchKey(0, false, false, false, true);
        else dispatchKey(arg[0], false, false, false, false);
        return;
    }
    if (!strcmp(cmd, "fn")) { if (arg) dispatchKey(arg[0], true, false, false, false); return; }
    if (!strcmp(cmd, "ent")) { dispatchKey(0, false, false, true, false); return; }
    if (!strcmp(cmd, "del")) { dispatchKey(0, false, true, false, false); return; }

    if (!strcmp(cmd, "wifi")) {
        if (!arg) {
            Serial.printf("WIFI ssid=%s auth=%d state=%d ip=%s rssi=%d fails=%d err=%s\n",
                          net::ssid(), (int)net::auth(), net::state(), net::ip(), net::rssi(),
                          net::fails(), net::lastErr());
            return;
        }
        char* a[4] = {0};
        const int n = splitArgs(arg, a, 3);
        if (!n) return;
        if (!strcmp(a[0], "scan")) {
            static net::Ap aps[24];
            const int cnt = net::scan(aps, 24);
            Serial.printf("AP n=%d\n", cnt);
            for (int i = 0; i < cnt; ++i)
                Serial.printf("AP %d %s %s %d\n", i + 1, aps[i].ssid,
                              net::authName(aps[i].enc), aps[i].rssi);
            return;
        }
        if (!strcmp(a[0], "psk") && n == 3) { net::setPsk(a[1], a[2]); Serial.println("OK wifi psk"); return; }
        if (!strcmp(a[0], "open") && n == 2) { net::setOpen(a[1]); Serial.println("OK wifi open"); return; }
        if (!strcmp(a[0], "forget")) { net::forget(); Serial.println("OK wifi forget"); return; }
        if (!strcmp(a[0], "connect")) { net::reconnect(); Serial.println("OK wifi connect"); return; }
    }
    Serial.printf("ERR unknown %s\n", cmd);
}

static char   s_cli[512];
static size_t s_cliLen = 0;
static void cliPoll() {
    while (Serial.available()) {
        const int c = Serial.read();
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
static void drawSplash() {
    ui::clear(cfg::BG);
    ui::fill(0, 0, cfg::W, 3, cfg::ACCENT);
    ui::canvas.setFont(&fonts::Font4);
    ui::canvas.setTextColor(cfg::TEXT);
    ui::canvas.drawString("CloudTerm", 12, 26);
    ui::canvas.setFont(&fonts::Font2);
    ui::canvas.setTextColor(cfg::ACCENT);
    ui::canvas.drawString("pocket cloud desktop", 14, 58);
    ui::cn(14, 82, cfg::MUTED, "TCP shell on your palm");
    ui::cnFit(150, 100, 84, cfg::DIM, cfg::FW_VERSION);
    ui::commit();
}

void setup() {
    auto m5cfg = M5.config();
    M5Cardputer.begin(m5cfg, true);
    if (M5Cardputer.Display.height() > M5Cardputer.Display.width())
        M5Cardputer.Display.setRotation(1);
    M5Cardputer.Display.fillScreen(TFT_BLACK);

    Serial.setRxBufferSize(2048);
    Serial.begin(115200);
    delay(120);
    ui::begin();
    drawSplash();

    Serial.printf("[boot] %s %s heap=%u\n", cfg::FW_NAME, cfg::FW_VERSION,
                  (unsigned)ESP.getFreeHeap());

    relay::begin();
    relay::onFrame(onFrame, nullptr);
    net::begin();
    if (ime::begin()) ime::setOn(false);   // 默认英文；fn+空格切中文
    s_wantWifiSetup = !net::configured();

    term::enter();
    if (!s_wantWifiSetup) term::render();
    Serial.println("READY");
    cmdHelp();
}

void loop() {
    M5Cardputer.update();
    const uint32_t now = millis();
    cliPoll();
    net::loop(now);

    if (s_wantWifiSetup) {
        s_wantWifiSetup = false;
        gotoWifi();
        return;
    }

    pollKeyboard();

    if (net::connected()) {
        // WiFi 通了自动连中继；断线由 relay 自己退避重连
        if (relay::state() == 0) relay::kick();
        relay::loop(now);
    }

    if (s_scr == SCR_TERM && (int32_t)(now - s_lastPaint) > 250) {
        s_lastPaint = now;
        term::render();          // 光标闪烁
    } else if (s_scr == SCR_WIFI && (int32_t)(now - s_lastPaint) > 1000) {
        s_lastPaint = now;
        renderWifi();
    }
    delay(2);
}
