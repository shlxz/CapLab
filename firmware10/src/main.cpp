// Mirage —— Cardputer ADV 掌上云桌面
//
// 设备 = 240x100 的窗口 + 键盘；云端 = 一台真 Windows 桌面。
// 中间那块像素是桌面上一扇窗的 1:1 拷贝（PAL16 索引），见 tools/mirage_server.py。
//
// 键盘：
//   普通字符 → 直发云端（云端就是物理键盘，中英文不归设备管）
//   fn + ; . , / → 视口平移（左 右 上 下）
//   fn + - = → 缩放档 1/2/4
//   fn + w → 打印 WiFi/链路状态到串口
//
// 串口命令（配置与验收）：
//   stat | help | wifi [...] | host <ip> <port> | token <t>
//   conn | dis | key <text> | view <x> <y> <z> | crc | reboot
#include <Arduino.h>
#include <M5Cardputer.h>
#include <esp_heap_caps.h>
#include <stdio.h>
#include <string.h>

#include "cfg.h"
#include "net/relay.h"
#include "app.h"
#include "text/hzk.h"
#include "net/wifi_mgr.h"
#include "ui.h"
#include "view/view.h"

// ── 视口状态（端上只维护"我在桌面的哪个位置"，其余全归云端）──
static int s_vx = 0, s_vy = 0, s_zoom = 2;
static int s_sw = 0, s_sh = 0;        // 桌面物理尺寸，来自 META
static int s_fps_cloud = 0;
static uint32_t s_lastBar = 0, s_lastKey = 0;
static int s_latMs = -1;              // ACK 往返（粗算：发 ACK 到下一帧的间隔不好测，先用帧间隔）
static int s_link = 0;
static bool s_userHold = false;   // 串口 `dis` 之后禁止自动重连，直到 `conn`

// ── META：云端告诉我们桌面多大、视口在哪 ────────────────
static void onMeta(int sw, int sh, int vx, int vy, int z, int fps, void*) {
    s_sw = sw; s_sh = sh;
    s_vx = vx; s_vy = vy;
    if (z >= 1 && z <= 8) s_zoom = z;
    s_fps_cloud = fps;
}

// ── 视口请求（clamp 到桌面范围内，云端也会再钳一次）───────
static void requestView(int vx, int vy) {
    const int vw = cfg::VIEW_W * s_zoom;
    const int vh = cfg::VIEW_H * s_zoom;
    if (s_sw > 0) {
        if (vx > s_sw - vw) vx = s_sw - vw;
        if (vy > s_sh - vh) vy = s_sh - vh;
    }
    if (vx < 0) vx = 0;
    if (vy < 0) vy = 0;
    s_vx = vx; s_vy = vy;
    relay::sendView(s_vx, s_vy, s_zoom, cfg::VIEW_W, cfg::VIEW_H);
    Serial.printf("VIEW %d %d z=%d\n", s_vx, s_vy, s_zoom);
}

static void setZoom(int z) {
    if (z < 1) z = 1;
    if (z > 4) z = 4;
    if (z == s_zoom) return;
    // 缩放档切换时把视口挪到「原来看到的中心」。
    // 顺序很关键：中心必须用**旧** zoom 算，改完 s_zoom 再算的话
    // cx - W*z/2 会退化成 s_vx（位置不变，等于"保持左上角"）——踩过。
    const int cx = s_vx + cfg::VIEW_W * s_zoom / 2;
    const int cy = s_vy + cfg::VIEW_H * s_zoom / 2;
    s_zoom = z;
    requestView(cx - cfg::VIEW_W * z / 2, cy - cfg::VIEW_H * z / 2);
    ui::toast(s_zoom == 1 ? "1:1 native" : (s_zoom == 2 ? "1:2 half" : "1:4 overview"),
              cfg::ACCENT);
}

// 空态图只在像素页画：桌面壳（HOME/列表/阅读）的页是本地绘制的，
// 云端一离线就把整块视口擦成 "cloud offline" 会把当前页吃掉。
static void idle(const char* msg, uint16_t col) {
    if (app::mode() != app::PIXEL) return;
    view::drawIdle(msg, col);
}

// ── 状态条 ─────────────────────────────────────────────
static void paintBar() {
    ui::Status st;
    st.link = s_link;
    st.latMs = s_latMs;
    st.fps = view::fps();
    st.zoom = s_zoom;
    st.vx = s_vx; st.vy = s_vy;
    st.sw = s_sw; st.sh = s_sh;
    ui::statusBar(st);
}

// ── 键盘 ───────────────────────────────────────────────
static void panBy(int dx, int dy) {
    requestView(s_vx + dx, s_vy + dy);
}

static void dispatchKey(char c, bool fn, bool del, bool enter, bool tab) {
    // 桌面壳（HOME/列表/阅读）优先吃键：这几页里的按键是本地导航，不能打到云端
    if (app::onKey(c, fn, del, enter, tab)) return;
    if (!relay::connected()) {
        ui::toast("cloud offline - /conn", cfg::WARN);
        return;
    }
    if (fn) {
        const int stepX = cfg::VIEW_W * s_zoom / 3;
        const int stepY = cfg::VIEW_H * s_zoom / 3;
        if (c == ';') { panBy(-stepX, 0); return; }
        if (c == '/') { panBy(stepX, 0); return; }
        if (c == '.') { panBy(0, -stepY); return; }
        if (c == ',') { panBy(0, stepY); return; }
        if (c == '-' || c == '=') {
            setZoom(c == '-' ? s_zoom * 2 : s_zoom / 2);
            return;
        }
        if (c == 'w') {
            Serial.printf("LINK state=%d host=%s:%u ip=%s rssi=%d\n",
                          relay::state(), relay::cfg().host, relay::cfg().port,
                          net::ip(), net::rssi());
            ui::toast("link info -> serial", cfg::ACCENT);
            return;
        }
        // fn + a..z → Ctrl-A..Ctrl-Z（0x01..0x1A）。服务端早就实现了这层映射
        // （mirage_server.py 的 type_text），以前端上在 fn 分支末尾无条件 return，
        // 这条能力在协议里存在、真机上却永远发不出去。
        if (c >= 'a' && c <= 'z') {
            char cc = (char)(c - 'a' + 1);
            if (!relay::sendKey(&cc, 1)) ui::toast("send failed", cfg::DANGER);
            return;
        }
        return;
    }
    char buf[8];
    size_t n = 0;
    if (enter) buf[n++] = '\r';
    else if (del) buf[n++] = 0x7F;
    else if (tab) buf[n++] = '\t';
    else if (c) buf[n++] = c;
    if (n && !relay::sendKey(buf, n)) ui::toast("send failed", cfg::DANGER);
}

static bool s_kbdLog = false;   // 串口 `kbdlog` 开关：真机调试时打印每个键

static void pollKeyboard() {
    // 桌面壳优先吃键：非像素模式下所有键都不该打到云端
    // （在 dispatchKey 里分流，见下）
    auto& kb = M5Cardputer.Keyboard;
    if (!kb.isChange() || !kb.isPressed()) return;
    auto& st = kb.keysState();
    if (s_kbdLog) {
        Serial.printf("KEY c=%02x fn=%d del=%d enter=%d tab=%d\n",
                      (unsigned)(unsigned char)(st.word.empty() ? 0 : st.word[0]),
                      (int)st.fn, (int)st.del, (int)st.enter, (int)st.tab);
    }
    bool any = false;
    for (char c : st.word) { dispatchKey(c, st.fn, st.del, st.enter, st.tab); any = true; }
    if (!any && (st.enter || st.del || st.tab))
        dispatchKey(0, st.fn, st.del, st.enter, st.tab);
}

// ── 串口命令 ───────────────────────────────────────────
static void printStat() {
    const uint32_t freeInt = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    const uint32_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    const uint32_t minInt  = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
    Serial.printf("MIRAGE %s  link=%d  host=%s:%u  wifi=%d ip=%s rssi=%d\n",
                  cfg::FW_VERSION, s_link, relay::cfg().host, relay::cfg().port,
                  net::state(), net::ip(), net::rssi());
    Serial.printf("heap free=%u largest=%u min=%u  viewbuf=%u  relaybuf=%d\n",
                  (unsigned)freeInt, (unsigned)largest, (unsigned)minInt,
                  (unsigned)view::bufBytes(), cfg::RX_MAX);
    Serial.printf("frames=%u seq=%u crc=%08x  fps=%d cloudfps=%d\n",
                  (unsigned)view::frames(), (unsigned)view::lastSeq(),
                  (unsigned)view::lastCrc(), view::fps(), s_fps_cloud);
    Serial.printf("decode=%uus blit=%uus  baddec=%u badhdr=%u  rx=%uB\n",
                  (unsigned)view::decodeUs(), (unsigned)view::blitUs(),
                  (unsigned)view::badDecode(), (unsigned)view::badHeader(),
                  (unsigned)relay::bytes());
    Serial.printf("view x=%d y=%d z=%d  desktop=%dx%d  lat=%dms\n",
                  s_vx, s_vy, s_zoom, s_sw, s_sh, s_latMs);
}

// ── snap：把设备里的整帧回传，PC 端还原成 PNG ─────────
// 屏是 SPI 只写不读，没法读回屏幕上真正显示的像素；但能回读"设备持有的那帧"。
// 调色板 + 索引的 CRC 已和云端对上，再回传一次就能人眼确认颜色/文字没歪。
// 注意：snapDump 一次要 printf 约 16KB（61 行 × 262 字符），115200 下 ≈ 1.4 秒
// **阻塞主循环**（pumpRx 停摆），期间服务端可能撞上 0.5 秒流控。纯粹是验收工具，
// 不要在正常使用中触发。
static void b64enc(const uint8_t* p, size_t n, char* out) {
    static const char* B =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t o = 0;
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)p[i] << 16;
        if (i + 1 < n) v |= (uint32_t)p[i + 1] << 8;
        if (i + 2 < n) v |= (uint32_t)p[i + 2];
        out[o++] = B[(v >> 18) & 63];
        out[o++] = B[(v >> 12) & 63];
        out[o++] = (i + 1 < n) ? B[(v >> 6) & 63] : '=';
        out[o++] = (i + 2 < n) ? B[v & 63] : '=';
    }
    out[o] = 0;
}

// 中文字库自检：整屏画一段 GB2312 文本。字形对了才说明 12px 点阵能用来自建阅读页。
// 串是预先转成 GB2312 字节的（端上不做 UTF-8 转换，协议里传的就是 GB2312）。
static void zhTest() {
    static const char kT[] =
        "\xce\xc4\xbc\xfe\xd7\xca\xd4\xb4\xb9\xdc\xc0\xed\xc6\xf7"
        "\x20\xd5\xc6\xc9\xcf\xd7\xc0\xc3\xe6\x20\xd6\xd0\xce\xc4"
        "\xe4\xd6\xc8\xbe\xd5\xfd\xb3\xa3";
    auto& d = M5Cardputer.Display;
    d.fillRect(0, cfg::VIEW_Y, cfg::W, cfg::VIEW_H, cfg::BG);
    d.setTextColor(cfg::TEXT, cfg::BG);
    const int y = hzk::draw(0, cfg::VIEW_Y + 2, kT, cfg::TEXT, cfg::BG, cfg::W);
    hzk::draw(0, y + hzk::LINE, "ASCII 6x8 mixed 123", cfg::DIM, cfg::BG, cfg::W);
    Serial.printf("zh drawn: hzk %d B (%d slots), %d cols/row\n",
                  hzk::bytes(), hzk::slots(), hzk::cols(cfg::W));
}

static void snapDump() {
    const uint8_t* d = view::data();
    char b64[264];
    Serial.printf("SNAPBEGIN %u %u %u\n", (unsigned)cfg::RAW_BYTES,
                  (unsigned)cfg::VIEW_W, (unsigned)cfg::VIEW_H);
    for (size_t off = 0; off < cfg::RAW_BYTES; off += 192) {
        size_t n = cfg::RAW_BYTES - off;
        if (n > 192) n = 192;
        b64enc(d + off, n, b64);
        Serial.printf("S%04u%s\n", (unsigned)(off / 192), b64);
    }
    Serial.printf("SNAPEND %08x\n", (unsigned)view::lastCrc());
}

static void handleSerialLine(char* line) {
    while (*line == ' ') ++line;
    if (!*line) return;

    if (!strcmp(line, "stat")) { printStat(); return; }
    if (!strcmp(line, "help")) {
        Serial.println("stat | help | wifi scan|psk <ssid> <pass>|connect|status|forget");
        Serial.println("host <ip> <port> | token <t> | conn | dis | key <text>");
        Serial.println("view <x> <y> <z> | crc | snap | kbdlog | reboot");
        return;
    }
    if (!strcmp(line, "conn")) { s_userHold = false; relay::kick(); Serial.println("connecting"); return; }
    // `dis` 必须置 hold，否则下一次 loop（2ms 后）看到 WiFi 通就立刻 kick()，
    // 等于"断 2 毫秒又连"——换 token / 排查时根本停不下来。
    if (!strcmp(line, "dis")) { s_userHold = true; relay::disconnect(); Serial.println("disconnected (hold, 用 conn 恢复)"); return; }
    if (!strcmp(line, "crc")) {
        Serial.printf("CRC seq=%u %08x frames=%u\n", (unsigned)view::lastSeq(),
                      (unsigned)view::lastCrc(), (unsigned)view::frames());
        return;
    }
    if (!strcmp(line, "snap")) { snapDump(); return; }
    if (!strcmp(line, "zh")) { zhTest(); return; }
    if (!strncmp(line, "ui ", 3)) { app::command(line + 3); return; }
    if (!strcmp(line, "testpat")) { view::testPattern(); Serial.println("testpat"); return; }
    if (!strncmp(line, "swap", 4)) {
        const int v = (line[4] == '0') ? 0 : 1;
        view::setSwap(v != 0);
        Serial.printf("swap=%d\n", (int)view::swapOn());
        return;
    }
    if (!strcmp(line, "kbdlog")) { s_kbdLog = !s_kbdLog; Serial.printf("kbdlog=%d\n", (int)s_kbdLog); return; }
    if (!strcmp(line, "reboot")) { Serial.println("reboot"); delay(50); ESP.restart(); return; }

    if (!strncmp(line, "host ", 5)) {
        char h[64]; int p = 0;
        if (sscanf(line + 5, "%63s %d", h, &p) >= 1) {
            relay::setHost(h, p > 0 ? (uint16_t)p : 2324);
            Serial.printf("host=%s port=%u\n", h, relay::cfg().port);
            relay::disconnect();
        }
        return;
    }
    if (!strncmp(line, "token ", 6)) {
        relay::setToken(line + 6);
        char m[48]; relay::maskToken(m, sizeof(m));
        Serial.printf("token=%s\n", m);
        relay::disconnect();
        return;
    }
    if (!strncmp(line, "key ", 4)) {
        Serial.printf("key %s %s\n", relay::sendKey(line + 4, strlen(line + 4)) ? "ok" : "fail", line + 4);
        return;
    }
    if (!strncmp(line, "view ", 5)) {
        int x = s_vx, y = s_vy, z = s_zoom;
        // 只认解析成功的字段，并把 z 钳在端上支持的 1..4 ——
        // 不钳的话 `view 0 0 100` 会让服务端按 24000x9600 去分配，会话直接崩。
        const int n = sscanf(line + 5, "%d %d %d", &x, &y, &z);
        if (n <= 0) { Serial.println("view: 用法 view <x> <y> <z>"); return; }
        if (z < 1) z = 1;
        if (z > 4) z = 4;
        s_zoom = z;
        requestView(x, y);
        return;
    }
    if (!strncmp(line, "wifi ", 5)) {
        const char* a = line + 5;
        if (!strcmp(a, "status")) {
            Serial.printf("wifi state=%d ip=%s ssid=%s rssi=%d err=%s fails=%d\n",
                          net::state(), net::ip(), net::ssid(), net::rssi(),
                          net::lastErr(), net::fails());
            return;
        }
        if (!strncmp(a, "psk ", 4)) {
            char ssid[40]; char pass[72];
            if (sscanf(a + 4, "%39s %71s", ssid, pass) == 2) {
                net::setPsk(ssid, pass);
                Serial.printf("wifi psk set, connecting\n");
            } else {
                Serial.println("usage: wifi psk <ssid> <pass>");
            }
            return;
        }
        if (!strcmp(a, "connect")) { net::reconnect(); Serial.println("wifi connecting"); return; }
        if (!strcmp(a, "forget")) { net::forget(); Serial.println("wifi cleared"); return; }
        Serial.println("usage: wifi scan|status|psk <ssid> <pass>|connect|forget");
        return;
    }
    Serial.printf("ERR unknown: %s\n", line);
}

static void pollSerial() {
    static char buf[128];
    static size_t n = 0;
    while (Serial.available()) {
        const int c = Serial.read();
        if (c < 0) break;
        if (c == '\r' || c == '\n') {
            buf[n] = 0;
            if (n) handleSerialLine(buf);
            n = 0;
        } else if (n + 1 < sizeof(buf)) {
            buf[n++] = (char)c;
        } else {
            n = 0;
        }
    }
}

// ── setup / loop ───────────────────────────────────────
// 像素帧只在 PIXEL 模式画到屏上；否则会把桌面壳的文本页整个盖掉
static void onDispGuard(uint32_t seq, int x, int y, int w, int h,
                        int fmt, int enc, const uint8_t* data, size_t n, void* u) {
    if (app::mode() != app::PIXEL) return;
    view::onDisp(seq, x, y, w, h, fmt, enc, data, n, u);
}

void setup() {
    Serial.begin(115200);
    delay(120);
    Serial.printf("\n=== MIRAGE %s (Cardputer ADV) ===\n", cfg::FW_VERSION);

    auto cfg_ = M5.config();
    M5Cardputer.begin(cfg_, true);
    ui::begin();

    const uint32_t freeAtBoot = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    Serial.printf("boot heap free=%u largest=%u\n",
                  (unsigned)freeAtBoot,
                  (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));

    ui::splash(cfg::FW_VERSION, freeAtBoot);
    if (!hzk::begin()) Serial.println("WARN hzk font missing/short");

    if (!view::begin()) {
        Serial.println("FATAL view::begin out of memory");
        view::drawIdle("no memory for view buf", cfg::DANGER);
        for (;;) delay(1000);
    }
    ui::softKeys("pan , . ; /", "zoom  - =", "wifi  fn+w");

    net::begin();
    relay::begin();
    relay::onDisp(onDispGuard, nullptr);
    relay::onMeta(onMeta, nullptr);
    app::begin();   // 掌上桌面壳：注册 TEXT 回调并画首页
    // 这里**不能**再 drawIdle("waiting for cloud")：它 fillRect 整块视口，
    // 正好把 app::begin() 刚画的四个磁贴擦掉（要随便按个键才回来）。
    // 空态提示统一走 idle()，只在像素模式下才画。

    Serial.printf("setup done  viewbuf=%u total heap=%u largest=%u\n",
                  (unsigned)view::bufBytes(),
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                  (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
}

void loop() {
    const uint32_t now = millis();
    net::loop(now);
    // WiFi 通了就主动连云端（relay 自己不会凭空发起，state=0 是空闲态）
    if (!s_userHold && net::connected() && relay::state() == 0) relay::kick();
    relay::loop(now);
    app::loop(now);   // 请求超时兜底：没有它页面会永久停在"读取中"
    pollSerial();
    pollKeyboard();

    // 链路状态变化 → 立刻重画状态条（不然要等 200ms 的下一个周期）
    const int link = relay::connected() ? 2 : (relay::state() == 1 ? 1 : 0);
    if (link != s_link) {
        s_link = link;
        paintBar();
        if (link == 2) {
            // 连上就报一次视口，服务端据此开始推帧
            requestView(s_vx, s_vy);
            ui::toast("cloud linked", cfg::OK);
        } else if (link == 0) {
            idle("cloud offline", cfg::DANGER);
            ui::toast(relay::lastErr(), cfg::DANGER);
        }
    }

    if ((int32_t)(now - s_lastBar) > 200) {
        s_lastBar = now;
        paintBar();
        const uint32_t f = view::frames();
        s_latMs = f ? (int)(view::decodeUs() + view::blitUs()) / 1000 : -1;
    }
    ui::drawToast(now);
    delay(2);
}
