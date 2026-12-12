// CloudTerm 中继链路：裸 TCP 连中继服务，收 40x6 字符帧，发按键。
//
// 设计铁律：设备端**不解析 ANSI**。服务端把 VT100 全吃掉，这里只收到 UTF-8
// 纯文本帧（每行 \n 分隔），直接交给 UI 逐行画。无 PSRAM 下这是唯一稳的拆法。
//
// 协议：
//   设备 -> 服务：HELLO <token>\n / KEY <len>\n<bytes> / PING\n / BYE\n
//   服务 -> 设备：OK <cols> <rows>\n / FRAME <len>\n<text> / PONG\n / ERR <msg>\n
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace relay {

// 中继配置（NVS: "cloudterm"，与 CapChat 的 "capchat" 分开）
struct Config {
    char host[64];
    char token[40];
    uint16_t port;
};

Config& cfg();
void load();
void save();
void setHost(const char* host, uint16_t port);
void setToken(const char* token);
void maskToken(char* dst, size_t cap);

// 连接状态：0=空闲 1=连中 2=已连 3=错误
int  state();
bool connected();
const char* lastErr();
uint32_t frames();          // 累计收到帧数（stat 用）

void begin();
void loop(uint32_t now);
void disconnect();
void kick();                // 从空闲态主动发起连接（WiFi 通了之后调）

// 发按键（UTF-8 / 控制字符均可，二进制安全）
bool sendKey(const char* bytes, size_t n);
// 发一行命令（自动补 \r）
bool sendLine(const char* text);

// 屏幕帧回调：text 为 UTF-8，行数 <= rows，每行不得超过 40 个半角宽
// 回调里不要做阻塞操作；在 loop() 上下文调用。
typedef void (*FrameCb)(const char* text, int rows, void* user);
void onFrame(FrameCb cb, void* user);

}  // namespace relay
