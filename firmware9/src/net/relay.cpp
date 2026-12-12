#include "relay.h"

#include <Arduino.h>
#include <WiFi.h>
#include <Preferences.h>
#include <stdio.h>
#include <string.h>

namespace relay {

static const char* NVS_NS = "cloudterm";
static Config s_cfg = {{0}, {0}, 2323};

// 接收状态机
enum Rx : uint8_t { RX_LINE = 0, RX_PAYLOAD };
static WiFiClient s_client;
static Rx s_rx = RX_LINE;
static char   s_line[48];
static size_t s_lineLen = 0;
static size_t s_payloadNeed = 0;
static char*  s_payload = nullptr;
static size_t s_payloadLen = 0;

// 连接状态
static int    s_state = 0;
static bool   s_connecting = false;   // state=1 的子状态：true=已发 HELLO，等 OK
static char   s_err[80] = {0};
static uint32_t s_frames = 0;
static uint32_t s_lastTry = 0;
static uint32_t s_lastPing = 0;

static FrameCb s_cb = nullptr;
static void*  s_user = nullptr;

Config& cfg() { return s_cfg; }

void maskToken(char* dst, size_t cap) {
    const size_t n = strlen(s_cfg.token);
    if (!n) { snprintf(dst, cap, "(空)"); return; }
    if (n <= 8) snprintf(dst, cap, "****(%u)", (unsigned)n);
    else snprintf(dst, cap, "%.4s...%s(%u)", s_cfg.token, s_cfg.token + n - 4, (unsigned)n);
}

void load() {
    strncpy(s_cfg.host, "127.0.0.1", sizeof(s_cfg.host) - 1);
    strncpy(s_cfg.token, "cloudterm", sizeof(s_cfg.token) - 1);
    Preferences p;
    if (p.begin(NVS_NS, true)) {
        String h = p.getString("host", s_cfg.host);
        strncpy(s_cfg.host, h.c_str(), sizeof(s_cfg.host) - 1);
        s_cfg.port = p.getUShort("port", 2323);
        String t = p.getString("token", s_cfg.token);
        strncpy(s_cfg.token, t.c_str(), sizeof(s_cfg.token) - 1);
        p.end();
    }
    s_cfg.host[sizeof(s_cfg.host) - 1] = 0;
    s_cfg.token[sizeof(s_cfg.token) - 1] = 0;
}

void save() {
    Preferences p;
    if (p.begin(NVS_NS, false)) {
        p.putString("host", s_cfg.host);
        p.putUShort("port", s_cfg.port);
        p.putString("token", s_cfg.token);
        p.end();
    }
}

void setHost(const char* host, uint16_t port) {
    strncpy(s_cfg.host, host, sizeof(s_cfg.host) - 1);
    s_cfg.host[sizeof(s_cfg.host) - 1] = 0;
    s_cfg.port = port;
    save();
}

void setToken(const char* token) {
    strncpy(s_cfg.token, token, sizeof(s_cfg.token) - 1);
    s_cfg.token[sizeof(s_cfg.token) - 1] = 0;
    save();
}

int state() { return s_state; }
bool connected() { return s_state == 2 && s_client.connected(); }
const char* lastErr() { return s_err[0] ? s_err : "-"; }
uint32_t frames() { return s_frames; }
void onFrame(FrameCb cb, void* user) { s_cb = cb; s_user = user; }

void disconnect() {
    s_client.stop();
    s_state = 0;
    s_connecting = false;
    s_rx = RX_LINE;
    s_lineLen = 0;
    s_payloadNeed = 0;
}

static void fail(const char* msg) {
    strncpy(s_err, msg, sizeof(s_err) - 1);
    s_err[sizeof(s_err) - 1] = 0;
    s_state = 3;
    s_connecting = false;
    s_lastTry = millis();
    s_client.stop();
    Serial.printf("RLY err=%s\n", s_err);
}

static void ensurePayload() {
    if (s_payload) return;
    // 40 半角 * 6 行，按全角 3 字节算再留余量；2KB 足够，且在 130KB heap 里很轻。
    s_payload = (char*)malloc(2048);
}

static void handleLine(const char* line) {
    if (!strncmp(line, "OK ", 3)) {
        s_state = 2;
        s_connecting = false;
        s_err[0] = 0;
        s_lastPing = millis();
        Serial.printf("RLY ok host=%s port=%u\n", s_cfg.host, s_cfg.port);
        return;
    }
    if (!strncmp(line, "FRAME ", 6)) {
        s_payloadNeed = (size_t)atoi(line + 6);
        if (s_payloadNeed == 0 || s_payloadNeed > 2040) {
            s_payloadNeed = 0;
            return;
        }
        ensurePayload();
        if (!s_payload) { s_payloadNeed = 0; return; }
        s_rx = RX_PAYLOAD;
        s_payloadLen = 0;
        return;
    }
    if (!strncmp(line, "ERR ", 4)) { fail(line + 4); return; }
    if (!strcmp(line, "PONG")) { s_lastPing = millis(); return; }
    // 其它行（保留给协议扩展）忽略，不要当错误——服务端可能加日志行
}

static void pumpRx() {
    // 单次 loop 最多吃 8KB，避免一帧超大输出把 UI 卡住
    int budget = 8192;
    while (s_client.connected() && s_client.available() && budget-- > 0) {
        int c = s_client.read();
        if (c < 0) break;
        if (s_rx == RX_LINE) {
            if (c == '\n') {
                s_line[s_lineLen] = 0;
                handleLine(s_line);
                s_lineLen = 0;
            } else if (s_lineLen + 1 < sizeof(s_line)) {
                s_line[s_lineLen++] = (char)c;
            } else {
                s_lineLen = 0;    // 行头过长，丢弃重来
            }
        } else {
            if (s_payloadLen + 1 < 2048) s_payload[s_payloadLen++] = (char)c;
            if (s_payloadLen >= s_payloadNeed) {
                s_payload[s_payloadLen] = 0;
                s_frames++;
                const char* rows = s_payload;
                int n = 1;
                for (const char* p = rows; *p; ++p) if (*p == '\n') ++n;
                if (s_cb) s_cb(rows, n, s_user);
                s_rx = RX_LINE;
                s_payloadNeed = 0;
                s_payloadLen = 0;
            }
        }
    }
}

void begin() {
    load();
    ensurePayload();
    s_state = 0;
}

void kick() {
    if (s_state != 0) return;
    s_state = 1;
    s_connecting = false;
    s_lastTry = 0;           // loop 里立即发起
}

void loop(uint32_t now) {
    if (s_state == 3) {
        // 5 秒退避重连（别疯狂重试把 WiFi 打满）
        if ((int32_t)(now - s_lastTry) > 5000) {
            s_lastTry = now;
            s_state = 1;
            s_connecting = false;
        }
        return;
    }
    if (s_state == 1 && !s_connecting) {
        s_client.stop();
        // connect() 是阻塞调用：中继没起/AP 隔离时会等满这个超时，把主循环
        // （键盘+串口）整个堵死，按 enter 像死机。局域网正常连接 <50ms，
        // 250ms 足够；失败则 5 秒退避重试，用户完全无感。别调回 3000。
        s_client.setTimeout(250);
        Serial.printf("RLY connect %s:%u\n", s_cfg.host, s_cfg.port);
        if (!s_client.connect(s_cfg.host, s_cfg.port)) { fail("connect failed"); return; }
        char hello[80];
        snprintf(hello, sizeof(hello), "HELLO %s", s_cfg.token);
        s_client.printf("%s\n", hello);
        s_connecting = true;
        s_lastTry = now;             // 8 秒握手续约超时
        s_rx = RX_LINE;
        s_lineLen = 0;
        return;
    }
    if (s_state != 1 && s_state != 2) return;
    if (!s_client.connected()) { fail("disconnected"); return; }

    // 握手 8 秒没 OK 就判失败（服务端 token 错误会立刻 ERR，这是给网络假连用的）
    if (s_state == 1 && (int32_t)(now - s_lastTry) > 8000) { fail("hello timeout"); return; }

    pumpRx();
    if (s_state != 2) return;

    // 12 秒心跳：断了能及时发现，不用等下一次按键
    if ((int32_t)(now - s_lastPing) > 12000) {
        s_lastPing = now;
        s_client.print("PING\n");
    }
}

bool sendKey(const char* bytes, size_t n) {
    if (!connected() || n == 0 || n > 512) return false;
    s_client.printf("KEY %u\n", (unsigned)n);
    size_t off = 0;
    while (off < n) {
        size_t chunk = n - off;
        if (chunk > 128) chunk = 128;
        s_client.write((const uint8_t*)bytes + off, chunk);
        off += chunk;
        yield();
    }
    return true;
}

bool sendLine(const char* text) {
    if (!text) return false;
    char buf[513];
    size_t n = strlen(text);
    if (n > 510) n = 510;
    memcpy(buf, text, n);
    buf[n++] = '\r';
    return sendKey(buf, n);
}

}  // namespace relay
