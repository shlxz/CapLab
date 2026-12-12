#include "wifi_mgr.h"

#include <Preferences.h>
#include <WiFi.h>
#include <esp_wifi.h>
#include <esp_wpa2.h>
#include <string.h>

#include "../i18n.h"

namespace net {

static const char* NVS_NS = "capchat";

static char     s_ssid[33]  = {0};
static char     s_pass[65]  = {0};
static char     s_user[65]  = {0};
static char     s_ident[65] = {0};
static Auth     s_auth      = AUTH_NONE;
static bool     s_have      = false;

static bool     s_connecting = false;   // 已 begin，正在等结果
static uint32_t s_began      = 0;       // 本次 begin 的时刻
static uint32_t s_nextTry    = 0;
static int      s_fail       = 0;
static char     s_err[48]    = {0};
static int      s_reason     = 0;       // ESP-IDF 的断开原因码，比 wl_status 精确得多

// EAP 要跑完整 TLS 隧道，PSK 正常 5~10 秒就出结果。
// 一律 25 秒的话，密码错了用户得盯着转圈半分多钟。
static int connectTimeoutMs() { return (s_auth == AUTH_EAP) ? 25000 : 15000; }

static const int RETRY_GAP_MS = 8000;
static const int MAX_FAILS    = 20;     // 之后停手，别把电烧干

// ESP-IDF 的 wifi_err_reason_t。这几个是现场最常撞到的，
// 其余一律给码，方便对照查。
static const char* reasonText(int r) {
    switch (r) {
        case 2:   return i18n::T(i18n::S_W_AUTH_EXP);
        case 15:  return i18n::T(i18n::S_W_HANDSHAKE);
        case 200: return i18n::T(i18n::S_W_NO_BEACON);
        case 201: return i18n::T(i18n::S_W_NO_SSID);
        case 202: return i18n::T(i18n::S_W_AUTH_FAIL);
        case 203: return i18n::T(i18n::S_W_ASSOC_FAIL);
        case 204: return i18n::T(i18n::S_W_HS_TIMEOUT);
        case 205: return i18n::T(i18n::S_W_CONN_FAIL);
        default:  return i18n::T(i18n::S_W_UNKNOWN);
    }
}

// 只在回调里存值，重活留给主循环
static void onWifiEvent(WiFiEvent_t e, WiFiEventInfo_t info) {
    if (e == ARDUINO_EVENT_WIFI_STA_DISCONNECTED) {
        s_reason = (int)info.wifi_sta_disconnected.reason;
    }
}

// ── 持久化 ──────────────────────────────────────────────
static void loadPrefs() {
    Preferences p;
    if (!p.begin(NVS_NS, true)) return;
    String ssid = p.getString("ssid", "");
    String pass = p.getString("pass", "");
    String user = p.getString("user", "");
    String iden = p.getString("ident", "");
    s_auth = (Auth)p.getUChar("auth", ssid.length() ? (uint8_t)AUTH_PSK : (uint8_t)AUTH_NONE);
    p.end();

    strncpy(s_ssid, ssid.c_str(), sizeof(s_ssid) - 1);
    strncpy(s_pass, pass.c_str(), sizeof(s_pass) - 1);
    strncpy(s_user, user.c_str(), sizeof(s_user) - 1);
    strncpy(s_ident, iden.c_str(), sizeof(s_ident) - 1);
    s_have = s_ssid[0] != 0;
    if (!s_have) s_auth = AUTH_NONE;
}

static void savePrefs() {
    Preferences p;
    if (!p.begin(NVS_NS, false)) return;
    p.putString("ssid", s_ssid);
    p.putString("pass", s_pass);
    p.putString("user", s_user);
    p.putString("ident", s_ident);
    p.putUChar("auth", (uint8_t)s_auth);
    p.end();
}

// ── 连接 ────────────────────────────────────────────────
static const char* statusText(int st) {
    switch (st) {
        case WL_NO_SSID_AVAIL:   return i18n::T(i18n::S_W_NO_SSID);
        case WL_CONNECT_FAILED:  return i18n::T(i18n::S_W_AUTH_BAD);
        case WL_CONNECTION_LOST: return i18n::T(i18n::S_W_LOST);
        case WL_DISCONNECTED:    return i18n::T(i18n::S_W_DOWN);
        case WL_IDLE_STATUS:     return i18n::T(i18n::S_W_WEAK);
        default:                 return i18n::T(i18n::S_W_FAIL);
    }
}

// 灌凭据 + 发起连接。EAP 必须先把身份塞进 supplicant 再开企业模式，
// 顺序错了会退化成普通 PSK 握手，最后表现为「密码错误」。
static void kick() {
    WiFi.disconnect(false, false);
    delay(30);

    if (s_auth == AUTH_EAP) {
        // 外层身份：没填就用用户名。PEAP 要求 identity 非空。
        const char* id = s_ident[0] ? s_ident : s_user;
        esp_wifi_sta_wpa2_ent_set_identity((const unsigned char*)id, (int)strlen(id));
        esp_wifi_sta_wpa2_ent_set_username((const unsigned char*)s_user, (int)strlen(s_user));
        esp_wifi_sta_wpa2_ent_set_password((const unsigned char*)s_pass, (int)strlen(s_pass));
        const esp_err_t e = esp_wifi_sta_wpa2_ent_enable();
        if (e != ESP_OK) {
            Serial.printf("[wifi] ent enable err=%d\n", (int)e);
            snprintf(s_err, sizeof(s_err), i18n::T(i18n::S_W_EAP_INIT), (int)e);
        }
        WiFi.begin(s_ssid);            // 企业模式不传密码
    } else if (s_auth == AUTH_OPEN) {
        WiFi.begin(s_ssid);
    } else {
        WiFi.begin(s_ssid, s_pass);
    }

    s_reason     = 0;
    s_err[0]     = 0;
    s_began      = millis();
    s_connecting = true;
}

void begin() {
    loadPrefs();

    WiFi.persistent(false);   // 凭据自己管，别让 SDK 反复写 flash
    WiFi.mode(WIFI_STA);
    WiFi.onEvent(onWifiEvent, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
    // 自动重连不会重新 enable 企业模式，所以一律自己管
    WiFi.setAutoReconnect(false);

    if (s_have) kick();
}

bool connected() { return WiFi.status() == WL_CONNECTED; }

int state() {
    if (connected()) return 2;
    if (!s_have) return 0;
    if (!s_connecting && s_fail > 0) return 3;
    return 1;
}

int  rssi()     { return connected() ? (int)WiFi.RSSI() : 0; }
bool configured() { return s_have; }
Auth auth()     { return s_auth; }
const char* username() { return s_user[0] ? s_user : "-"; }
const char* identity() { return s_ident[0] ? s_ident : "-"; }
const char* lastErr()  { return s_err[0] ? s_err : "-"; }
int  fails()    { return s_fail; }

const char* ip() {
    static char buf[16];
    if (!connected()) return "-";
    snprintf(buf, sizeof(buf), "%s", WiFi.localIP().toString().c_str());
    return buf;
}

const char* ssid() { return s_ssid[0] ? s_ssid : "-"; }

void loop(uint32_t now) {
    if (!s_have) return;

    if (WiFi.status() == WL_CONNECTED) {
        if (s_connecting) {
            s_connecting = false;
            s_fail = 0;
            s_err[0] = 0;
        }
        return;
    }

    // 正在连：等结果
    if (s_connecting) {
        const wl_status_t st = WiFi.status();
        // 密码错、找不到网络时底层立刻就有结论，别傻等到超时
        const bool earlyFail = (st == WL_CONNECT_FAILED || st == WL_NO_SSID_AVAIL);
        const bool timeout   = (int32_t)(now - s_began) > connectTimeoutMs();
        if (earlyFail || timeout) {
            s_connecting = false;
            ++s_fail;
            // 有事件码就用事件码：statusText 只能说「连接失败」，
            // 而 15/202 能直接告诉用户是密码错了
            if (s_reason) {
                snprintf(s_err, sizeof(s_err), "%s", reasonText(s_reason));
            } else {
                snprintf(s_err, sizeof(s_err), "%s", statusText((int)st));
            }
            Serial.printf("[wifi] fail #%d st=%d reason=%d err=%s\n", s_fail, (int)st,
                          s_reason, s_err);
            s_nextTry = now + RETRY_GAP_MS;
        }
        return;
    }

    // 断了：退避重试
    if (s_fail >= MAX_FAILS) {
        // 别彻底停手：原来这里直接 return，等于连续失败 20 次（约 11 分钟）
        // 之后设备就再也不连了，回家/路由器恢复都得重启。改成 5 分钟敲一次。
        if ((int32_t)(now - s_nextTry) >= 0) {
            kick();
            s_nextTry = now + 300000UL;
        }
        return;
    }
    if ((int32_t)(now - s_nextTry) >= 0) {
        ++s_fail;
        kick();
    }
}

void reconnect() {
    s_fail = 0;
    s_err[0] = 0;
    s_connecting = false;
    s_nextTry = 0;
    if (s_have) kick();
}

void forget() {
    s_ssid[0] = 0;
    s_pass[0] = 0;
    s_user[0] = 0;
    s_ident[0] = 0;
    s_auth = AUTH_NONE;
    s_have = false;
    s_fail = 0;
    s_connecting = false;
    s_err[0] = 0;
    savePrefs();
    WiFi.disconnect(true, false);
}

// ── 设置凭据 ────────────────────────────────────────────
static void applyCommon(const char* ssid_, Auth a) {
    strncpy(s_ssid, ssid_, sizeof(s_ssid) - 1);
    s_ssid[sizeof(s_ssid) - 1] = 0;
    s_auth = a;
    s_have = s_ssid[0] != 0;
    s_fail = 0;
    s_err[0] = 0;
    s_connecting = false;
    s_nextTry = 0;
    savePrefs();
}

void setOpen(const char* ssid_) {
    if (!ssid_) return;
    applyCommon(ssid_, AUTH_OPEN);
    s_pass[0] = 0;
    s_user[0] = 0;
    s_ident[0] = 0;
    savePrefs();
    kick();
}

void setPsk(const char* ssid_, const char* pass) {
    if (!ssid_) return;
    applyCommon(ssid_, AUTH_PSK);   // 这里顺带重置失败计数
    strncpy(s_pass, pass ? pass : "", sizeof(s_pass) - 1);
    s_pass[sizeof(s_pass) - 1] = 0;
    s_user[0] = 0;
    s_ident[0] = 0;
    savePrefs();
    kick();
}

void setEap(const char* ssid_, const char* user, const char* pass, const char* ident) {
    if (!ssid_) return;
    applyCommon(ssid_, AUTH_EAP);
    strncpy(s_user, user ? user : "", sizeof(s_user) - 1);
    s_user[sizeof(s_user) - 1] = 0;
    strncpy(s_pass, pass ? pass : "", sizeof(s_pass) - 1);
    s_pass[sizeof(s_pass) - 1] = 0;
    strncpy(s_ident, ident ? ident : "", sizeof(s_ident) - 1);
    s_ident[sizeof(s_ident) - 1] = 0;
    savePrefs();
    kick();
}

// ── 扫描 ────────────────────────────────────────────────
int scan(Ap* out, int maxN) {
    if (!out || maxN <= 0) return -1;

    WiFi.scanDelete();
    const int n = WiFi.scanNetworks(false, false, false, 300);   // 同步、主动扫描、300ms/信道
    if (n < 0) return -1;

    int cnt = 0;
    for (int i = 0; i < n; ++i) {
        String name = WiFi.SSID(i);
        if (!name.length()) continue;         // 隐藏网络跳过
        const int8_t r = (int8_t)WiFi.RSSI(i);
        const uint8_t e = (uint8_t)WiFi.encryptionType(i);

        int hit = -1;
        for (int k = 0; k < cnt; ++k) {
            if (!strcmp(out[k].ssid, name.c_str())) { hit = k; break; }
        }
        if (hit >= 0) {
            // 同名多 AP：留信号强的，加密方式也以强的为准
            if (r > out[hit].rssi) { out[hit].rssi = r; out[hit].enc = e; }
            continue;
        }
        if (cnt >= maxN) continue;
        strncpy(out[cnt].ssid, name.c_str(), sizeof(out[cnt].ssid) - 1);
        out[cnt].ssid[sizeof(out[cnt].ssid) - 1] = 0;
        out[cnt].rssi = r;
        out[cnt].enc  = e;
        ++cnt;
    }
    WiFi.scanDelete();

    // 按信号降序（条数少，插入排序足够）
    for (int i = 1; i < cnt; ++i) {
        Ap t = out[i];
        int j = i - 1;
        while (j >= 0 && out[j].rssi < t.rssi) { out[j + 1] = out[j]; --j; }
        out[j + 1] = t;
    }
    return cnt;
}

// ── 加密方式 → 文案 / 输入框数 ───────────────────────────
const char* authName(uint8_t enc) {
    switch (enc) {
        case 0: return "OPEN";     // WIFI_AUTH_OPEN
        case 1: return "WEP";      // WIFI_AUTH_WEP
        case 2: return "WPA";      // WIFI_AUTH_WPA_PSK
        case 3: return "WPA2";     // WIFI_AUTH_WPA2_PSK
        case 4: return "WPA2";     // WIFI_AUTH_WPA_WPA2_PSK
        case 5: return "EAP";      // WIFI_AUTH_WPA2_ENTERPRISE
        case 6: return "WPA3";     // WIFI_AUTH_WPA3_PSK
        case 7: return "WPA3";     // WIFI_AUTH_WPA2_WPA3_PSK
        case 8: return "WAPI";
        default: return "?";
    }
}

int fieldsFor(uint8_t enc) {
    if (enc == 0) return 0;      // OPEN
    if (enc == 5) return 2;      // 企业版：用户名 + 密码
    return 1;                    // 其余都要密码
}

}  // namespace net
