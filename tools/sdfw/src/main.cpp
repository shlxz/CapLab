// sdput —— 往 Cardputer 的 SD 卡里塞文件的临时工具
//
// 为什么不用 USB 大容量存储：Arduino-ESP32 2.0.17 不带 USBMSC，TinyUSB 的
// 描述符是静态的，运行时加不了 MSC 接口。为什么不用 USB CDC 传：实测
// HWCDC 一次只吐出 256 字节，1.18MB 要跑一个多小时（真机测过）。
// 所以走 WiFi 软 AP + 裸 TCP —— ESP32-S3 的软 AP 有 2~5MB/s，也不需要
// 知道家里 WiFi 的密码。
//
// 协议（PC 端 tools/sdput.py）：
//   PC → "put <path> <size> <sha16>"\n
//   dev → "rdy\n"
//   PC → <size> 个字节
//   dev → "ok <path> <bytes> <ms> sha=<16>\n"  或 "err <原因>\n"
//   PC → "bye"\n  → dev 回 "bye\n" 并重启（回到 apflas 槽里的 AP-Flasher）
//
// 它不碰分区表、不碰 otadata、不碰 captalk：只跑在 apflas 槽里，用完烧回去。

#include <Arduino.h>
#include <M5Cardputer.h>
#include <SD.h>
#include <SPI.h>
#include <WiFi.h>
#include <esp_system.h>

#include "sha256mini.h"

static const int PIN_SCK = 40, PIN_MISO = 39, PIN_MOSI = 14, PIN_CS = 12;
static const uint16_t TCP_PORT = 8080;

static WiFiServer s_srv(TCP_PORT);
static WiFiClient s_cli;
static bool s_sdOk = false;

/* 凭据由构建时注入（tools/sdnet 的用法说明里有），不落仓库：
 *   export WIFI_SSID=...   export WIFI_PASS=...
 *   python -m platformio run          # ${sysenv.*} 读的就是它 */
#ifndef WIFI_SSID
#define WIFI_SSID "PassportSD"
#endif
#ifndef WIFI_PASS
#define WIFI_PASS "passport"
#endif

// 加入既有 WiFi（STA）：笔记本不用切网，可以一边传文件一边上网。
// 软 AP 那条路实测不可用 —— Windows 会抢着连回家用 WiFi，且每次开串口
// 都会复位设备（DTR 拉低），AP 刚起来就断，TCP 永远连不上。
static bool staJoin(uint32_t timeoutMs) {
    WiFi.mode(WIFI_STA);
    WiFi.setSleep(false);                 // 关省电：否则发送端会等几十毫秒的唤醒
    WiFi.begin(WIFI_SSID, WIFI_PASS);
    const uint32_t t0 = millis();
    while (millis() - t0 < timeoutMs) {
        if (WiFi.status() == WL_CONNECTED) return true;
        Serial.print('.');
        delay(250);
    }
    return WiFi.status() == WL_CONNECTED;
}

static bool sdMount() {
    SPI.begin(PIN_SCK, PIN_MISO, PIN_MOSI, PIN_CS);
    for (int a = 0; a < 4; a++) {
        for (int hz : {20000000, 10000000, 4000000}) {
            if (SD.begin(PIN_CS, SPI, (uint32_t)hz)) {
                Serial.printf("sd=1 clk=%d\n", hz);
                return true;
            }
            SD.end();
            delay(40);
        }
        delay(200);
    }
    Serial.println("sd=0");
    return false;
}

static void mkParents(const char* path) {
    char buf[96];
    snprintf(buf, sizeof buf, "%s", path);
    char* slash = strrchr(buf, '/');
    if (!slash || slash == buf) return;
    *slash = 0;
    if (!SD.exists(buf)) { SD.mkdir(buf); Serial.printf("mkdir %s\n", buf); }
}

// 从当前连接读一行（\n 结束），最多 max-1 字节
static int readLine(WiFiClient& c, char* out, int max, uint32_t timeoutMs) {
    int n = 0;
    uint32_t t0 = millis();
    while (n < max - 1) {
        while (c.available()) {
            int ch = c.read();
            if (ch < 0) break;
            if (ch == '\r') continue;
            if (ch == '\n') { out[n] = 0; return n; }
            out[n++] = (char)ch;
            t0 = millis();
        }
        if (!c.connected()) break;
        if (millis() - t0 > timeoutMs) break;
        delay(1);
    }
    out[n] = 0;
    return n;
}

static void handlePut(char* args) {
    char path[96] = {0};
    unsigned long size = 0;
    char shaExp[65] = {0};
    if (sscanf(args, "%95s %lu %64s", path, &size, shaExp) != 3) {
        s_cli.print("err args\n"); return;
    }
    Serial.printf("put %s %lu\n", path, size);
    mkParents(path);
    /* ★ 必须先删再建：Arduino SD 的 FILE_WRITE 是**追加**（"a"），
     * 覆盖同名文件会变成 旧+新 两段拼接。表现为"上传成功、sha 也对"，
     * 但文件比预期大，且旧内容还在 —— 固件 bin 被这样一拼就废了。 */
    if (SD.exists(path)) SD.remove(path);
    File f = SD.open(path, FILE_WRITE);
    if (!f) { s_cli.print("err open\n"); return; }
    s_cli.print("rdy\n");

    const unsigned long WIN = 32768;
    sha::Sha256 c; c.init();
    static uint8_t buf[8192];
    unsigned long left = size, bad = 0, win = 0;
    uint32_t t0 = millis();
    while (left) {
        const uint32_t want = left > sizeof buf ? sizeof buf : (uint32_t)left;
        int got = 0;
        uint32_t waitAt = millis();
        while ((uint32_t)got < want) {
            const int avail = s_cli.available();
            if (avail > 0) {
                const int need = (int)(want - (uint32_t)got);
                const int n = s_cli.read(buf + got, avail < need ? avail : need);
                if (n > 0) { got += n; waitAt = millis(); }
            } else {
                if (!s_cli.connected()) { bad = 3; break; }
                if (millis() - waitAt > 10000) { bad = 1; break; }
                delay(1);
            }
        }
        if (bad) break;
        if (f.write(buf, got) != (size_t)got) { bad = 2; break; }
        c.update(buf, got);
        left -= got;
        win += got;
        if (win >= WIN) { s_cli.write('.'); win = 0; }
    }
    uint8_t d[32]; c.final(d);
    f.close();
    if (bad) {
        char m[64];
        snprintf(m, sizeof m, "err io%d left=%lu\n", (int)bad, (unsigned long)left);
        s_cli.print(m);
        Serial.print(m);
        return;
    }
    char hex[17];
    for (int i = 0; i < 8; i++) snprintf(hex + i * 2, 3, "%02x", d[i]);
    char m[128];
    snprintf(m, sizeof m, "ok %s %luB %lums sha=%s\n", path, size,
             (unsigned long)(millis() - t0), hex);
    s_cli.print(m);
    Serial.print(m);
}

static void cmdLaptop(WiFiClient& c) {
    static char line[128];
    int n = readLine(c, line, sizeof line, 30000);
    if (n <= 0) return;
    if (!strncmp(line, "put ", 4)) { handlePut(line + 4); return; }
    if (!strcmp(line, "info")) {
        c.printf("sd=%d free=%lu\n", s_sdOk ? 1 : 0,
                 (unsigned long)(SD.totalBytes() - SD.usedBytes()));
        return;
    }
    if (!strncmp(line, "ls", 2)) {
        const char* dir = (line[2] == ' ') ? line + 3 : "/apfw";
        File d = SD.open(dir);
        if (d) {
            while (true) {
                File f = d.openNextFile();
                if (!f) break;
                c.printf("  %s %lu\n", f.name(), (unsigned long)f.size());
                f.close();
            }
            d.close();
        }
        c.printf("ls done %s\n", dir);
        return;
    }
    if (!strncmp(line, "rm ", 3)) {
        const bool ok = SD.remove(line + 3);
        c.printf(ok ? "rm ok %s\n" : "rm fail %s\n", line + 3);
        Serial.printf("rm %s -> %d\n", line + 3, ok ? 1 : 0);
        return;
    }
    if (!strcmp(line, "bye")) {
        c.print("bye\n");
        Serial.println("bye");
        delay(500);
        ESP.restart();
        return;
    }
    c.print("?\n");
}

void setup() {
    Serial.begin(115200);
    auto c = M5.config();
    M5Cardputer.begin(c, true);
    if (M5Cardputer.Display.height() > M5Cardputer.Display.width())
        M5Cardputer.Display.setRotation(1);
    M5Cardputer.Display.setBrightness(120);
    M5Cardputer.Display.fillScreen(0x0000);
    M5Cardputer.Display.setTextColor(0x05FF);
    M5Cardputer.Display.setCursor(4, 4);
    delay(200);
    Serial.println();
    Serial.println("sdput v2 (wifi)");

    s_sdOk = sdMount();

    // 没注入凭据（或注入成空串）时退化成软 AP，至少还能连上去看一眼
    const bool joined = (strlen(WIFI_SSID) > 0) ? staJoin(25000) : false;
    IPAddress ip;
    if (joined) {
        ip = WiFi.localIP();
        Serial.printf("\nsta ok ssid=%s ip=%s rssi=%d port=%u\n", WIFI_SSID,
                      ip.toString().c_str(), (int)WiFi.RSSI(), (unsigned)TCP_PORT);
    } else {
        WiFi.mode(WIFI_AP);
        WiFi.softAP(WIFI_SSID, WIFI_PASS, 1, 0, 2);
        ip = WiFi.softAPIP();
        Serial.printf("\nsta fail -> ap ssid=%s ip=%s port=%u\n", WIFI_SSID,
                      ip.toString().c_str(), (unsigned)TCP_PORT);
    }

    s_srv.begin();
    s_srv.setNoDelay(true);
    Serial.printf("SDNETREADY ip=%s port=%u\n", ip.toString().c_str(), (unsigned)TCP_PORT);

    M5Cardputer.Display.print(joined ? "SDPUT STA" : "SDPUT AP");
    M5Cardputer.Display.setCursor(4, 20);
    M5Cardputer.Display.print(ip.toString().c_str());
    M5Cardputer.Display.setCursor(4, 36);
    M5Cardputer.Display.print("port 8080");
}

void loop() {
    if (!s_cli || !s_cli.connected()) {
        WiFiClient nc = s_srv.available();
        if (nc) {
            s_cli = nc;
            s_cli.setNoDelay(true);
            Serial.println("client in");
            cmdLaptop(s_cli);
        }
    } else {
        cmdLaptop(s_cli);
    }
    delay(1);
}
