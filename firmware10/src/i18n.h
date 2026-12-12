// Mirage 的极简 i18n 桩：只为了让 wifi_mgr 复用原样代码。
//
// Mirage 不做中文界面 —— 中间那块像素归云端，chrome 只有 ASCII，
// 所以这里全部返回英文短句（只出现在串口日志和 toast 里，人眼一眼够读）。
#pragma once

namespace i18n {

enum Str : int {
    S_W_AUTH_EXP = 0,
    S_W_HANDSHAKE,
    S_W_NO_BEACON,
    S_W_NO_SSID,
    S_W_AUTH_FAIL,
    S_W_ASSOC_FAIL,
    S_W_HS_TIMEOUT,
    S_W_CONN_FAIL,
    S_W_UNKNOWN,
    S_W_AUTH_BAD,
    S_W_LOST,
    S_W_DOWN,
    S_W_WEAK,
    S_W_FAIL,
    S_W_EAP_INIT,
};

inline const char* T(int s) {
    static const char* tab[] = {
        "auth expired",   // S_W_AUTH_EXP
        "handshake",      // S_W_HANDSHAKE
        "no beacon",      // S_W_NO_BEACON
        "ssid not found", // S_W_NO_SSID
        "auth failed",    // S_W_AUTH_FAIL
        "assoc failed",   // S_W_ASSOC_FAIL
        "hs timeout",     // S_W_HS_TIMEOUT
        "connect failed", // S_W_CONN_FAIL
        "unknown",        // S_W_UNKNOWN
        "bad password",   // S_W_AUTH_BAD
        "lost",           // S_W_LOST
        "down",           // S_W_DOWN
        "weak signal",    // S_W_WEAK
        "failed",         // S_W_FAIL
        "eap err %d",     // S_W_EAP_INIT（带一个 int 参数）
    };
    const int n = (int)(sizeof(tab) / sizeof(tab[0]));
    return (s >= 0 && s < n) ? tab[s] : "?";
}

}  // namespace i18n
