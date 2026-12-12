// WiFi 连接管理：多种加密方式 + 异步状态机 + 扫描。
//
// 支持三类网络（覆盖用户能遇到的全部情况）：
//   OPEN    无密码
//   PSK     WPA/WPA2/WPA3 个人版（一个密码）
//   EAP     WPA2-Enterprise，PEAP/MSCHAPv2（用户名 + 密码）
//
// 不阻塞主循环：连接、扫描过程都在 loop() / 显式调用里轮询。
#pragma once
#include <stdint.h>

namespace net {

enum Auth : uint8_t {
    AUTH_NONE = 0,   // 还没配过
    AUTH_OPEN = 1,
    AUTH_PSK  = 2,
    AUTH_EAP  = 3,
};

// 扫描结果
struct Ap {
    char    ssid[33];
    int8_t  rssi;
    uint8_t enc;     // wifi_auth_mode_t 原值，用 authName() 转文案
};

void begin();
void loop(uint32_t now);

bool connected();
int  state();                 // 0=未配置 1=连接中 2=已连接 3=连接失败(会重试)
int  rssi();
const char* ip();
const char* ssid();
bool configured();
Auth auth();

// EAP 专用（PSK 时为 "-"）
const char* username();
const char* identity();

// 最近一次失败原因 / 连续失败次数（界面和 stat 都用）
const char* lastErr();
int  fails();

void setOpen(const char* ssid);
void setPsk(const char* ssid, const char* pass);
void setEap(const char* ssid, const char* user, const char* pass, const char* ident);
void forget();                // 清凭据
void reconnect();             // 清失败次数，立刻用当前凭据重连

// 阻塞扫描（约 2~4 秒）。调用方负责先画「扫描中」。
// 返回条数；<0 表示失败。结果按 RSSI 降序、同名去重。
int  scan(Ap* out, int maxN);

// "OPEN" / "WPA2" / "WPA3" / "EAP" / "WEP"
const char* authName(uint8_t enc);
// 该加密方式在界面上需要几个输入框：0=不用输入 1=密码 2=用户名+密码
int  fieldsFor(uint8_t enc);

}  // namespace net
