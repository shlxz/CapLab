// Mirage 中继链路：裸 TCP 连云端服务，收 DISP 像素帧，发键盘/视口事件。
//
// 设计铁律：设备端**不解析任何桌面语义**。云端把布局、字体、窗口、
// 菜单全算完，这里只收到「一块 240x100 的 PAL16 索引图」，贴到屏上。
// 无 PSRAM 下这是唯一稳的拆法（和 CloudTerm 不解析 ANSI 同一个道理）。
//
// 协议：
//   设备 -> 服务：HELLO <token>\n / VIEW <x> <y> <z> <w> <h>\n
//                 KEY <len>\n<bytes> / ACK <seq>\n / PING\n / BYE\n
//   服务 -> 设备：OK <w> <h>\n / META <sw> <sh> <vx> <vy> <z> <fps>\n
//                 DISP <seq> <x> <y> <w> <h> <fmt> <enc> <len>\n<data>\n//                 TEXT <rows> <bytes>\n<GB2312 正文，\n 分隔行>
//                 ERR <msg>\n / PONG\n
//   fmt: 1=PAL16  enc: 1=raw deflate
//   data = [32B 调色板 RGB565 LE] + [w*h/2 索引字节]（高 nibble 左）
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace relay {

// 中继配置（NVS: "mirage"，与 cloudterm/capchat 分开）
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
uint32_t frames();          // 累计收到 DISP 帧数
uint32_t bytes();           // 累计收到的像素载荷字节数

void begin();
void loop(uint32_t now);
void disconnect();
void kick();                // 从空闲态主动发起连接（WiFi 通了之后调）

// ── 上行 ────────────────────────────────────────────────
bool sendKey(const char* bytes, size_t n);   // UTF-8 / 控制字符均可，二进制安全
bool sendLine(const char* text);             // 发裸文本行 + 自动补 \n
bool sendView(int x, int y, int z, int w, int h);
bool sendAck(uint32_t seq);

// ── 下行回调 ────────────────────────────────────────────
// data 指向原始 deflate 载荷；回调里不要做阻塞操作，在 loop() 上下文调用。
typedef void (*DispCb)(uint32_t seq, int x, int y, int w, int h,
                       int fmt, int enc, const uint8_t* data, size_t n, void* user);
void onDisp(DispCb cb, void* user);

// v2：文本模式下一整页正文。text 指向 GB2312 字节，按 \n 分好行（rows 行）。
// 回调在 loop() 上下文，别阻塞；指针只在回调期间有效。
typedef void (*TextCb)(int rows, const char* text, size_t n, void* user);
void onText(TextCb cb, void* user);

// 桌面几何：sw/sh = 桌面物理尺寸，vx/vy = 视口左上角，z = 缩放档，fps = 云端自报帧率
typedef void (*MetaCb)(int sw, int sh, int vx, int vy, int z, int fps, void* user);
void onMeta(MetaCb cb, void* user);

}  // namespace relay
