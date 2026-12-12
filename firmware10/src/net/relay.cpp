#include "relay.h"

#include <Arduino.h>
#include <WiFi.h>
#include <Preferences.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cfg.h"

namespace relay {

static const char* NVS_NS = "mirage";
static Config s_cfg = {{0}, {0}, 2324};

// 接收状态机
enum Rx : uint8_t { RX_LINE = 0, RX_PAYLOAD };
static WiFiClient s_client;
static Rx s_rx = RX_LINE;
static char   s_line[96];
static size_t s_lineLen = 0;
// 行头超长后不能只清长度接着收：尾部会被当成一条新命令（尾巴恰好是 OK/PING 形态就会误触发）。
// 所以置这个标志，一直丢到下一个 '\n' 为止。
static bool   s_skipLine = false;
static uint32_t s_payloadAt = 0;   // 进入 RX_PAYLOAD 的时刻，用于超时重同步

static size_t s_payloadNeed = 0;      // 本包声明的长度
static size_t s_payloadCap = 0;       // 缓冲容量
static size_t s_payloadLen = 0;
static size_t s_drop = 0;             // 超长包：丢弃字节计数（不等于 0 时payload 不收）
static uint8_t* s_payload = nullptr;

// 当前 DISP 的元信息（行头解析出来后暂存，收完 payload 再一次性回调）
static uint32_t s_dseq = 0;
static int s_dx = 0, s_dy = 0, s_dw = 0, s_dh = 0, s_dfmt = 1, s_denc = 1;

// 连接状态
static int    s_state = 0;
static bool   s_connecting = false;   // state=1 的子状态：true=已发 HELLO，等 OK
static char   s_err[80] = {0};
static TextCb s_textCb = nullptr;
static void*    s_textUser = nullptr;
static int s_rxKind = 0;
static int s_trows = 0;    // 0=DISP 像素帧  1=TEXT 文本页
static uint32_t s_frames = 0;
static uint32_t s_bytes = 0;
static uint32_t s_lastTry = 0;
static uint32_t s_lastPing = 0;
static uint32_t s_pongAt = 0;      // 最后一次收到 PONG 的时刻（判半开连接）

static DispCb s_dispCb = nullptr;
static void*  s_dispUser = nullptr;
static MetaCb s_metaCb = nullptr;
static void*  s_metaUser = nullptr;

Config& cfg() { return s_cfg; }

void maskToken(char* dst, size_t cap) {
    const size_t n = strlen(s_cfg.token);
    if (!n) { snprintf(dst, cap, "(empty)"); return; }
    if (n <= 8) snprintf(dst, cap, "****(%u)", (unsigned)n);
    else snprintf(dst, cap, "%.4s...%s(%u)", s_cfg.token, s_cfg.token + n - 4, (unsigned)n);
}

// NVS 读写以前全是静默的：p.begin 失败、putString 失败都不上报，
// token 超长被 strncpy 截断也不提示 —— 现象就是"token 明明设了却一直 ERR bad token"。
void load() {
    strncpy(s_cfg.host, "127.0.0.1", sizeof(s_cfg.host) - 1);
    strncpy(s_cfg.token, "mirage", sizeof(s_cfg.token) - 1);
    s_cfg.port = 2324;
    Preferences p;
    if (!p.begin(NVS_NS, true)) {
        Serial.println("nvs: open(ro) failed, using defaults");
    } else {
        String h = p.getString("host", s_cfg.host);
        strncpy(s_cfg.host, h.c_str(), sizeof(s_cfg.host) - 1);
        s_cfg.port = p.getUShort("port", 2324);
        String t = p.getString("token", s_cfg.token);
        if (t.length() >= sizeof(s_cfg.token))
            Serial.printf("nvs: token %u chars > cap %u, TRUNCATED\n",
                          (unsigned)t.length(), (unsigned)(sizeof(s_cfg.token) - 1));
        strncpy(s_cfg.token, t.c_str(), sizeof(s_cfg.token) - 1);
        p.end();
    }
    s_cfg.host[sizeof(s_cfg.host) - 1] = 0;
    s_cfg.token[sizeof(s_cfg.token) - 1] = 0;
    Serial.printf("nvs: host=%s port=%u token=%u chars\n",
                  s_cfg.host, (unsigned)s_cfg.port, (unsigned)strlen(s_cfg.token));
}

void save() {
    Preferences p;
    if (!p.begin(NVS_NS, false)) { Serial.println("nvs: open(rw) failed"); return; }
    const bool ok = p.putString("host", s_cfg.host) &&
                    p.putUShort("port", s_cfg.port) &&
                    p.putString("token", s_cfg.token);
    p.end();
    if (!ok) Serial.println("nvs: write failed");
}

void setHost(const char* host, uint16_t port) {
    strncpy(s_cfg.host, host, sizeof(s_cfg.host) - 1);
    s_cfg.host[sizeof(s_cfg.host) - 1] = 0;
    s_cfg.port = port;
    save();
}

void setToken(const char* token) {
    if (strlen(token) >= sizeof(s_cfg.token))
        Serial.printf("setToken: %u chars > cap %u, TRUNCATED\n",
                      (unsigned)strlen(token), (unsigned)(sizeof(s_cfg.token) - 1));
    strncpy(s_cfg.token, token, sizeof(s_cfg.token) - 1);
    s_cfg.token[sizeof(s_cfg.token) - 1] = 0;
    save();
}

int state() { return s_state; }
bool connected() { return s_state == 2 && s_client.connected(); }
const char* lastErr() { return s_err[0] ? s_err : "-"; }
uint32_t frames() { return s_frames; }
uint32_t bytes() { return s_bytes; }
void onText(TextCb cb, void* user) {
    s_textCb = cb;
    s_textUser = user;
}

void onDisp(DispCb cb, void* user) { s_dispCb = cb; s_dispUser = user; }
void onMeta(MetaCb cb, void* user) { s_metaCb = cb; s_metaUser = user; }

void disconnect() {
    s_client.stop();
    s_state = 0;
    s_connecting = false;
    s_rx = RX_LINE;
    s_lineLen = 0;
    s_skipLine = false;      // **必须清**：上一次残留的 skip 会把重连后的第一行
    s_payloadNeed = 0;       // （也就是 OK）整条吞掉，白等 HELLO 超时
    s_payloadLen = 0;
    s_drop = 0;
}

static void fail(const char* msg) {
    strncpy(s_err, msg, sizeof(s_err) - 1);
    s_err[sizeof(s_err) - 1] = 0;
    s_state = 3;
    s_connecting = false;
    s_lastTry = millis();
    s_client.stop();
    s_rx = RX_LINE;
    s_lineLen = 0;
    s_skipLine = false;
    s_payloadLen = 0;
    s_payloadNeed = 0;
    s_drop = 0;
    Serial.printf("RLY err=%s\n", s_err);
}

static void ensurePayload() {
    if (s_payload) return;
    // 单包上限：整帧 11552B raw 压到 600~3000B 是常态，RX_MAX 留了两倍以上余量。
    // 超了就整包丢弃（服务端降不了就分块），绝不越界写。
    s_payloadCap = cfg::RX_MAX;
    s_payload = (uint8_t*)malloc(s_payloadCap);
}

static void handleLine(const char* line) {
    // 必须 "OK" 后跟结尾或空格：`strncmp(line,"OK",2)` 会把 "OKLAHOMA" 也当握手成功。
    if (!strncmp(line, "OK", 2) && (line[2] == 0 || line[2] == ' ')) {
        s_state = 2;
        s_connecting = false;
        s_err[0] = 0;
        s_lastPing = millis();
        s_pongAt = millis();
        Serial.printf("RLY ok host=%s port=%u\n", s_cfg.host, s_cfg.port);
        return;
    }
    if (!strncmp(line, "DISP ", 5)) {
        unsigned seq = 0, len = 0;
        int x = 0, y = 0, w = 0, h = 0, fmt = 1, enc = 1;
        int got = sscanf(line + 5, "%u %d %d %d %d %d %d %u",
                         &seq, &x, &y, &w, &h, &fmt, &enc, &len);
        if (got != 8 || len == 0 || len > 65535) {
            Serial.printf("DISP bad header: %s\n", line);
            // 头坏了也不能就 return：len 字节的 payload 还留在流里，会被当行命令解析，
            // 之后**永久错位**（错一次就再对不上，直到 TCP 断开）。能解析出 len 就吞掉。
            if (len > 0 && len <= 65535) {
                s_payloadNeed = 0;
                s_payloadLen = 0;
                s_drop = len;
                s_payloadAt = millis();
                s_rx = RX_PAYLOAD;
            }
            return;
        }
        s_rxKind = 0;
        s_dseq = seq; s_dx = x; s_dy = y; s_dw = w; s_dh = h;
        s_dfmt = fmt; s_denc = enc;
        ensurePayload();
        if (!s_payload) return;
        s_payloadNeed = (size_t)len;
        s_payloadLen = 0;
        s_drop = (len > s_payloadCap) ? (size_t)len : 0;
        if (s_drop) {
            Serial.printf("DISP too big %u > %u, dropped\n", len, (unsigned)s_payloadCap);
            s_payloadNeed = 0;
        }
        s_payloadAt = millis();
        s_rx = RX_PAYLOAD;
        return;
    }
    if (!strncmp(line, "TEXT ", 5)) {
        int rows = 0; unsigned len = 0;
        // len == 0 时必须拒绝：放过去的话 s_payloadNeed=0，payload 第一个字节写进缓冲
        // 就立刻"满足"长度，于是被当成 1 字节正文回调 —— 下一行的命令首字节被吃掉。
        if (sscanf(line + 5, "%d %u", &rows, &len) != 2 || len == 0 || len > 65535) {
            Serial.printf("TEXT bad header: %s\n", line);
            // 和 DISP 一样：头坏了也得把 len 字节吞掉，否则正文会被当行命令解析，
            // 之后永久错位（以前只有 DISP 侧有这条恢复路径）。
            if (len > 0 && len <= 65535) {
                s_payloadNeed = 0;
                s_payloadLen = 0;
                s_drop = len;
                s_payloadAt = millis();
                s_rx = RX_PAYLOAD;
            }
            return;
        }
        ensurePayload();
        if (!s_payload) return;
        s_rxKind = 1;
        s_trows = rows;
        s_payloadNeed = len;
        s_payloadLen = 0;
        s_drop = (len > s_payloadCap) ? len : 0;
        if (s_drop) { Serial.printf("TEXT too big %u, dropped\n", len); s_payloadNeed = 0; }
        s_payloadAt = millis();
        s_rx = RX_PAYLOAD;
        return;
    }
    if (!strncmp(line, "META ", 5)) {
        int sw = 0, sh = 0, vx = 0, vy = 0, z = 1, fps = 0;
        if (sscanf(line + 5, "%d %d %d %d %d %d", &sw, &sh, &vx, &vy, &z, &fps) == 6) {
            if (s_metaCb) s_metaCb(sw, sh, vx, vy, z, fps, s_metaUser);
        }
        return;
    }
    if (!strncmp(line, "ERR ", 4)) { fail(line + 4); return; }
    if (!strcmp(line, "PONG")) { s_lastPing = millis(); s_pongAt = millis(); return; }
    // 其它行（保留给协议扩展）忽略，不要当错误——服务端可能加日志行
}

static void pumpRx() {
    // payload 收了 2 秒还没凑够 → 服务端那头肯定出了事，回到行模式重新同步。
    // 没有这条兜底的话，长度一旦对不上就永久卡在 RX_PAYLOAD，屏幕冻住但连接还在
    // （PING/PONG 照常通），非常难定位。
    if (s_rx == RX_PAYLOAD && (uint32_t)(millis() - s_payloadAt) > 2000) {
        Serial.printf("rx resync: payload stuck %u/%u\n",
                      (unsigned)s_payloadLen, (unsigned)s_payloadNeed);
        s_rx = RX_LINE;
        s_payloadNeed = 0;
        s_payloadLen = 0;
        s_drop = 0;
        s_skipLine = true;      // 剩余半截 payload 里若有 '\n'，按行模式会被误当命令
    }
    // 单次 loop 最多吃 16KB，一帧 2KB 时能一次吃完，不会把键盘卡住
    int budget = 16384;
    while (s_client.connected() && s_client.available() && budget-- > 0) {
        int c = s_client.read();
        if (c < 0) break;
        if (s_rx == RX_LINE) {
            if (c == '\n') {
                if (!s_skipLine) {
                    s_line[s_lineLen] = 0;
                    handleLine(s_line);
                }
                s_lineLen = 0;
                s_skipLine = false;
            } else if (s_skipLine) {
                // 丢弃到行尾，什么都不做
            } else if (s_lineLen + 1 < sizeof(s_line)) {
                s_line[s_lineLen++] = (char)c;
            } else {
                s_lineLen = 0;
                s_skipLine = true;   // 行头过长：丢到下一个 '\n'，别把尾巴当命令
            }
        } else {
            if (s_drop) {
                if (--s_drop == 0) { s_rx = RX_LINE; s_payloadNeed = 0; }
                continue;
            }
            if (s_payloadLen < s_payloadCap) s_payload[s_payloadLen++] = (uint8_t)c;
            if (s_payloadLen >= s_payloadNeed) {
                if (s_rxKind == 1) {
                    // 文本页：末尾补 0 方便上层当 C 字符串用（不算进 n）
                    if (s_payloadLen < s_payloadCap) s_payload[s_payloadLen] = 0;
                    if (s_textCb)
                        s_textCb(s_trows, (const char*)s_payload, s_payloadLen, s_textUser);
                } else {
                    s_frames++;
                    s_bytes += s_payloadLen;
                    if (s_dispCb)
                        s_dispCb(s_dseq, s_dx, s_dy, s_dw, s_dh, s_dfmt, s_denc,
                                 s_payload, s_payloadLen, s_dispUser);
                }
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
        // 3 秒退避重连。Mirage 是「电脑的窗口」，断了要尽快自己爬回来。
        if ((int32_t)(now - s_lastTry) > 3000) {
            s_lastTry = now;
            s_state = 1;
            s_connecting = false;
        }
        return;
    }
    if (s_state == 1 && !s_connecting) {
        s_client.stop();
        // connect() 是阻塞调用：中继没起/AP 隔离时会等满这个超时，把主循环
        // （键盘+串口）整个堵死。局域网正常连接 <50ms，250ms 足够。
        s_client.setTimeout(250);
        Serial.printf("RLY connect %s:%u\n", s_cfg.host, s_cfg.port);
        if (!s_client.connect(s_cfg.host, s_cfg.port)) { fail("connect failed"); return; }
        char hello[80];
        snprintf(hello, sizeof(hello), "HELLO %s", s_cfg.token);
        s_client.printf("%s\n", hello);
        s_connecting = true;
        s_lastTry = now;             // 8 秒握手续约超时
        s_pongAt = now;
        s_rx = RX_LINE;
        s_lineLen = 0;
        return;
    }
    if (s_state != 1 && s_state != 2) return;
    if (!s_client.connected()) { fail("disconnected"); return; }

    // 握手 8 秒没 OK 就判失败（token 错误会立刻 ERR，这是给网络假连用的）
    if (s_state == 1 && (int32_t)(now - s_lastTry) > 8000) { fail("hello timeout"); return; }

    pumpRx();
    if (s_state != 2) return;

    // 12 秒心跳：断了能及时发现，不用等下一次按键
    if ((int32_t)(now - s_lastPing) > 12000) {
        s_lastPing = now;
        s_client.print("PING\n");
    }
    // 30 秒没收到 PONG 就判半开：WiFi 漫游/离开覆盖区时 TCP 可能长时间不报错，
    // 只看 `s_client.connected()` 会一直显示"绿着但一帧不来"。
    if ((int32_t)(now - s_pongAt) > 30000) { fail("pong timeout"); return; }
    // TCP 写缓冲积压说明带宽不够，别让 ACK/按键排队把延迟堆起来
    s_client.setNoDelay(true);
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
    if (!connected() || !text) return false;
    // **不能走 sendKey**：KEY 帧是「把字节注入到云端键盘」，命令帧是裸文本行。
    // 走错了服务端只会把 "WIN" 当打字，永远不执行命令（app 一直卡在"读取中"）。
    s_client.printf("%s\n", text);
    return true;
}

bool sendView(int x, int y, int z, int w, int h) {
    if (!connected()) return false;
    s_client.printf("VIEW %d %d %d %d %d\n", x, y, z, w, h);
    return true;
}

bool sendAck(uint32_t seq) {
    if (!connected()) return false;
    s_client.printf("ACK %u\n", (unsigned)seq);
    return true;
}

}  // namespace relay
