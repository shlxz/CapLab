// AP-Flasher —— 把 SD 卡里的 Passport app 镜像通过 ESP-NOW 发给 AI Passport
//
// 它是 Launcher 的一个 app：开机由 Launcher 拉起，按 R 重启回 Launcher 菜单。
//
// 三条铁律（写在最前面，改代码前先看）：
//   1. 绝不碰 otadata —— Launcher 靠它决定启动哪张卡。这里一次都不写 flash（除 NVS）。
//   2. 绝不改分区表 —— 那是 Launcher/PMan 的活。
//   3. 回菜单靠重启 —— 不做退出逻辑，ESP.restart() 之后启动屏不按键就回菜单。
//
// 发送前防呆（这是唯一能挡住灾难的一层）：
//   · 首字节必须是 0xE9
//   · 镜像头 chip_id 必须 == 5（ESP32-C3）。captalk-0.1.29-app.bin 是 S3（chip_id 9），
//     两者都是 1.2MB、都叫 app.bin，界面上看不出区别
//   · 0x8000 处不能是分区表 magic 0xAA50（那说明是 merged/full.bin，不能走 FWB）
//   · 大小必须 ≤ 1.5MB（app 槽容量）

#include <Arduino.h>
#include <FS.h>
#include <M5Cardputer.h>
#include <Preferences.h>
#include <SD.h>
#include <SPI.h>
#include <esp_flash.h>
#include <esp_random.h>

#include "cfg.h"
#include "link/espnow_tp.h"
#include "link/fwb.h"
#include "sha256mini.h"
#include "ui.h"

// ── 状态 ───────────────────────────────────────────────
enum Page : uint8_t { P_LIST = 0, P_SEND, P_RESULT };

struct Ent {
    char     name[40];
    uint32_t size;
};
static Ent s_e[24];
static int s_n = 0, s_sel = 0, s_top = 0;

static Page     s_page = P_LIST;
static uint8_t  s_chan = cfg::DEF_CHANNEL;
static bool     s_sdOk = false;
/* 实际扫到文件的目录。界面上必须显示这个而不是固定的 /apfw ——
 * 否则卡上没有 /apfw（回退到根目录）时，标题还在骗人。 */
static const char* s_dirUsed = cfg::DIR;

// 选中文件的元数据
static char     s_path[48] = {0};
static char     s_why[64] = {0};   // 不合法时的原因
static bool     s_metaOk = false;
static uint32_t s_size = 0;
static uint8_t  s_sha[32] = {0};

// 发送
static fwb::Sender s_tx;
static File         s_f;
static uint8_t      s_blk[fwb::BLOCK];

/* 源可以是 SD 文件，也可以是一段裸 flash 地址。
 *
 * 为什么需要第二条路：真机验证"SMB→Passport"整条链路时，手上不一定有已装好
 * 本 app 的 SD 卡（装 app 本身就要 SD，是个鸡生蛋）。把镜像用 esptool 写进
 * Cardputer 的空闲 flash（captal 之后的 0x2B0000），就能在不碰 Launcher、
 * 不经 SD 的情况下把 ESP-NOW + OTA + 切槽 + 读回校验全跑一遍。
 * 只由串口 `goflash <addr> <size>` 触发，正常使用时永远走 SD。 */
static bool     s_fromFlash = false;
static uint32_t s_flashAddr = 0;
static uint32_t     s_t0 = 0, s_lastUi = 0, s_txBytes = 0;
static uint8_t      s_blob = 0;
static uint8_t      s_srcFail = 0;      // 连续读源失败次数（≥3 判失败，见 stepSend）

static Preferences s_prefs;

// ── 屏幕 ───────────────────────────────────────────────
static void drawList() {
    ui::clear();
    char hdr[40];
    snprintf(hdr, sizeof hdr, "AP-Flasher  SD %s", s_dirUsed);
    ui::header(hdr);

    if (!s_sdOk) {
        ui::text(6, 30, cfg::ERR, "SD mount failed", 1);
        ui::text(6, 46, cfg::DIMFG, "FAT32 / MBR / <=32GB", 1);
        ui::text(6, 60, cfg::DIMFG, "R = rescan   . = retry", 1);
        ui::footer("no card");
        return;
    }
    if (s_n == 0) {
        ui::text(6, 30, cfg::WARN, "no .bin found", 1);
        ui::text(6, 46, cfg::DIMFG, "put *-app.bin in /apfw", 1);
        ui::text(6, 60, cfg::DIMFG, "(folder is auto-created)", 1);
        ui::footer("R = rescan");
        return;
    }

    const int rows = 5;
    if (s_sel < s_top) s_top = s_sel;
    if (s_sel >= s_top + rows) s_top = s_sel - rows + 1;

    for (int i = 0; i < rows && s_top + i < s_n; i++) {
        const int k = s_top + i;
        const int y = 20 + i * 15;
        const bool on = (k == s_sel);
        if (on) ui::bar(0, y - 2, cfg::W, 14, cfg::PANEL);
        char nm[26];
        snprintf(nm, sizeof nm, "%s", s_e[k].name);
        ui::text(4, y, on ? cfg::ACC : cfg::FG, nm, 1);
        char sz[12];
        snprintf(sz, sizeof sz, "%luK", (unsigned long)(s_e[k].size / 1024));
        ui::text(cfg::W - 4 - ui::textWidth(sz, 1), y, on ? cfg::ACC : cfg::DIMFG, sz, 1);
    }

    // 选中项的体检结果（不点进去也知道能不能发）
    const int yb = 20 + rows * 15 + 2;
    if (s_metaOk && strcmp(s_path, "") != 0) {
        ui::text(4, yb, cfg::OK, "OK: C3 app, <=1.5MB", 1);
    } else if (s_why[0]) {
        ui::text(4, yb, cfg::ERR, s_why, 1);
    }
    ui::footer("ENTER = send   R = rescan   ;/. = move");
}

static void drawSend() {
    ui::clear();
    ui::header("AP-Flasher  SENDING");
    ui::text(4, 18, cfg::FG, s_e[s_sel].name, 1);

    const uint32_t done = s_tx.nextOff();
    const float pct = s_size ? (float)done / (float)s_size : 0;
    ui::progress(6, 38, cfg::W - 12, 12, pct, pct >= 1.0f ? cfg::OK : cfg::ACC);

    const uint32_t now = millis();
    const uint32_t ms = now - s_t0;
    const float kbps = ms ? ((float)done / 1024.0f) * 1000.0f / (float)ms : 0;

    ui::textf(6, 56, cfg::FG, 1, "%lu / %lu KB   %d%%",
              (unsigned long)(done / 1024), (unsigned long)(s_size / 1024),
              (int)(pct * 100));
    ui::textf(6, 70, cfg::DIMFG, 1, "%.1f KB/s   %lus",
              (double)kbps, (unsigned long)(ms / 1000));
    ui::textf(6, 84, cfg::DIMFG, 1, "retx %lu   blk %lu",
              (unsigned long)s_tx.frameRetx, (unsigned long)s_tx.blocksDone);

    if (s_tx.state() == fwb::S_HELLO)
        ui::text(6, 104, cfg::WARN, "waiting for Passport (FWB arm)...", 1);
    else
        ui::text(6, 104, cfg::DIMFG, "keep both devices close", 1);
    ui::footer("do not touch  ·  no progress = 0");
}

static void drawResult() {
    ui::clear();
    const bool ok = (s_tx.state() == fwb::S_DONE);
    ui::header(ok ? "AP-Flasher  SENT" : "AP-Flasher  FAILED");
    ui::text(6, 30, ok ? cfg::OK : cfg::ERR, ok ? "transfer complete" : "transfer failed", 2);
    if (ok) {
        /* 说实话：A_DONE 是在接收端"整包校验 + 切槽"**之前**就回给发送端的，
         * 所以这里只能保证"字节全到了"，不能保证"已经换好了"。 */
        ui::text(6, 60, cfg::FG, "Passport got all bytes. Verifying.", 1);
        ui::text(6, 74, cfg::FG, "It reboots only if the check passes.", 1);
        ui::textf(6, 92, cfg::DIMFG, 1, "%lu KB in %lus",
                  (unsigned long)(s_size / 1024),
                  (unsigned long)((millis() - s_t0) / 1000));
    } else {
        ui::text(6, 60, cfg::WARN, s_tx.failReason(), 1);
        /* hello timeout 是本机实测里唯一真出现过的失败：接收端**发得出去但发不到**
         * （发射侧间歇性故障），重启就好。现场最可能做错的动作是反复按发送、
         * 或者去怀疑镜像和分区 —— 所以直接把正确动作写在屏上。 */
        const bool helloTo = (strcmp(s_tx.failReason(), "hello timeout") == 0);
        const bool allBytes = (s_tx.nextOff() >= s_size);
        ui::text(6, 78, cfg::DIMFG,
                 helloTo ? "reboot Passport, then arm again"
                 : allBytes ? "all bytes sent: it may have switched"   // 末 ACK 丢了，接收端可能已经成功
                            : "old firmware on Passport is intact", 1);
        ui::text(6, 92, cfg::DIMFG, "(A/B slots: nothing was erased)", 1);
    }
    ui::footer("R = reboot to Launcher");
}

// ── SD ─────────────────────────────────────────────────
static bool sdMount() {
    SPI.begin(cfg::PIN_SCK, cfg::PIN_MISO, cfg::PIN_MOSI, cfg::PIN_CS);
    for (int attempt = 0; attempt < 4; attempt++) {
        for (int hz : {20000000, 10000000, 4000000}) {
            if (SD.begin(cfg::PIN_CS, SPI, (uint32_t)hz)) {
                Serial.printf("sd=1 clk=%d try=%d\n", hz, attempt);
                /* 第一次用这张卡时 /apfw 不存在（是全新的卡，用户也没必要为了
                 * 一个文件夹把卡插到电脑上）。这里自己建一个；已存在时返回 false，
                 * 属正常情况，不报错也不影响后面的扫描。 */
                if (!SD.exists(cfg::DIR) && SD.mkdir(cfg::DIR))
                    Serial.printf("mkdir %s ok\n", cfg::DIR);
                return true;
            }
            SD.end();
            delay(40);
        }
        delay(250);
    }
    Serial.println("sd=0");
    return false;
}

static bool endsWithBin(const char* n) {
    const size_t l = strlen(n);
    return l > 4 && (n[l - 4] == '.' &&
                     (n[l - 3] | 0x20) == 'b' && (n[l - 2] | 0x20) == 'i' && (n[l - 1] | 0x20) == 'n');
}

static void scanFiles() {
    s_n = 0; s_sel = 0; s_top = 0;
    if (!s_sdOk) return;

    const char* dirs[2] = {cfg::DIR, "/"};
    for (int d = 0; d < 2 && s_n == 0; d++) {
        File dir = SD.open(dirs[d]);
        if (!dir || !dir.isDirectory()) { if (dir) dir.close(); continue; }
        while (s_n < (int)(sizeof s_e / sizeof s_e[0])) {
            File f = dir.openNextFile();
            if (!f) break;
            /* SdFat 的 name() 在部分版本里带前导 '/'（返回的是相对 root 的路径而不是
             * 单纯文件名）。不剥掉的话拼出来就是 "//apfw//x.bin"，open 失败而界面
             * 只显示"open failed"—— 看起来像卡坏了，其实只是多了一个斜杠。 */
            const char* nn = f.name();
            while (*nn == '/') nn++;
            if (!f.isDirectory() && endsWithBin(nn)) {
                snprintf(s_e[s_n].name, sizeof s_e[s_n].name, "%s", nn);
                s_e[s_n].size = (uint32_t)f.size();
                s_n++;
            }
            f.close();
        }
        dir.close();
        if (s_n > 0) s_dirUsed = dirs[d];
    }
    Serial.printf("ls n=%d\n", s_n);
    for (int i = 0; i < s_n; i++)
        Serial.printf("  %d %s %lu\n", i, s_e[i].name, (unsigned long)s_e[i].size);
}

// ── 镜像检查（发送前防呆，唯一能挡住"把 S3 的包发给 C3"的一层）──
static bool checkImage() {
    s_metaOk = false;
    s_fromFlash = false;
    s_why[0] = 0;
    s_path[0] = 0;
    if (s_n == 0) { snprintf(s_why, sizeof s_why, "no file"); return false; }

    snprintf(s_path, sizeof s_path, "%s/%s", cfg::DIR, s_e[s_sel].name);
    File f = SD.open(s_path, FILE_READ);
    if (!f) {
        // 目录可能是根目录扫来的
        snprintf(s_path, sizeof s_path, "/%s", s_e[s_sel].name);
        f = SD.open(s_path, FILE_READ);
    }
    if (!f) { snprintf(s_why, sizeof s_why, "open failed"); return false; }

    s_size = (uint32_t)f.size();
    if (s_size < 4096) { snprintf(s_why, sizeof s_why, "too small (%luB)", (unsigned long)s_size); f.close(); return false; }
    if (s_size > cfg::MAX_IMG) {
        snprintf(s_why, sizeof s_why, "too big %luK > 1536K", (unsigned long)(s_size / 1024));
        f.close();
        return false;
    }

    uint8_t h[32];
    if (f.read(h, sizeof h) != (int)sizeof h) {
        snprintf(s_why, sizeof s_why, "short read"); f.close(); return false;
    }
    if (h[0] != 0xE9) { snprintf(s_why, sizeof s_why, "not an app image (0x%02X)", h[0]); f.close(); return false; }
    const uint16_t cid = (uint16_t)(h[12] | (h[13] << 8));
    if (cid != cfg::TARGET_CHIP) {
        snprintf(s_why, sizeof s_why, "chip %u != 5 (C3)", (unsigned)cid);
        f.close();
        return false;
    }

    // merged/full.bin 在 0x8000 处正好是分区表
    if (s_size > 0x8010) {
        uint8_t pt[2] = {0};
        if (f.seek(0x8000) && f.read(pt, 2) == 2 && pt[0] == 0xAA && pt[1] == 0x50) {
            snprintf(s_why, sizeof s_why, "full.bin: use *-app.bin");
            f.close();
            return false;
        }
    }

    // 整包 sha256（流式，不整包进内存）
    if (!f.seek(0)) { snprintf(s_why, sizeof s_why, "seek failed"); f.close(); return false; }
    sha::Sha256 c;
    c.init();
    static uint8_t buf[4096];
    uint32_t left = s_size;
    while (left) {
        const uint32_t take = left > sizeof buf ? sizeof buf : left;
        const int r = f.read(buf, take);
        if (r <= 0) { snprintf(s_why, sizeof s_why, "read err @%lu", (unsigned long)(s_size - left)); f.close(); return false; }
        c.update(buf, (size_t)r);
        left -= (uint32_t)r;
    }
    c.final(s_sha);
    f.close();

    char hex[17];
    for (int i = 0; i < 8; i++) snprintf(hex + i * 2, 3, "%02x", s_sha[i]);
    Serial.printf("meta ok name=%s size=%lu chip=%u sha=%s...\n",
                  s_e[s_sel].name, (unsigned long)s_size, (unsigned)cid, hex);
    s_metaOk = true;
    return true;
}

// 检查 flash 里的镜像（与 checkImage 同一套判据，只是源换成裸地址）
static bool checkFlash(uint32_t addr, uint32_t size) {
    s_fromFlash = true;
    s_flashAddr = addr;
    s_size = size;
    s_metaOk = false;
    s_why[0] = 0;

    if (size < 4096) { snprintf(s_why, sizeof s_why, "too small"); return false; }
    if (size > cfg::MAX_IMG) { snprintf(s_why, sizeof s_why, "too big"); return false; }

    uint8_t h[32];
    if (esp_flash_read(NULL, h, addr, sizeof h) != ESP_OK) {
        snprintf(s_why, sizeof s_why, "flash read fail");
        return false;
    }
    if (h[0] != 0xE9) { snprintf(s_why, sizeof s_why, "not app image"); return false; }
    if ((uint16_t)(h[12] | (h[13] << 8)) != cfg::TARGET_CHIP) {
        snprintf(s_why, sizeof s_why, "chip != 5");
        return false;
    }
    if (size > 0x8010) {
        uint8_t pt[2] = {0};
        if (esp_flash_read(NULL, pt, addr + 0x8000, 2) == ESP_OK && pt[0] == 0xAA && pt[1] == 0x50) {
            snprintf(s_why, sizeof s_why, "full.bin");
            return false;
        }
    }

    sha::Sha256 c;
    c.init();
    for (uint32_t o = 0; o < size; o += 4096) {
        const uint32_t take = (size - o > 4096) ? 4096 : (size - o);
        if (esp_flash_read(NULL, s_blk, addr + o, take) != ESP_OK) {
            snprintf(s_why, sizeof s_why, "flash read @%lu", (unsigned long)o);
            return false;
        }
        c.update(s_blk, take);
    }
    c.final(s_sha);
    Serial.printf("meta ok (flash) addr=0x%lX size=%lu\n", (unsigned long)addr, (unsigned long)size);
    s_metaOk = true;
    return true;
}

// ── 发送 ───────────────────────────────────────────────
static void airSend(const uint8_t* p, uint16_t n, void* ctx) {
    (void)ctx;
    enow::send(p, n);
}

static void airRecv(const uint8_t* d, size_t n) {
    s_tx.onFrame(d, (uint16_t)n, millis());
}

static bool startSend() {
    if (!s_metaOk && !checkImage()) return false;
    if (!s_fromFlash) {
        s_f = SD.open(s_path, FILE_READ);
        if (!s_f) { snprintf(s_why, sizeof s_why, "reopen failed"); return false; }
    }

    if (!enow::up()) {
        if (!enow::begin(s_chan)) {
            snprintf(s_why, sizeof s_why, "esp-now init failed");
            s_f.close();
            return false;
        }
    }
    enow::setRecv(airRecv);

    s_blob = (uint8_t)(esp_random() & 0xFE);
    if (!s_blob) s_blob = 0x3C;

    s_tx.begin(airSend, nullptr, s_blob, s_size, cfg::TARGET_CHIP, s_sha,
               s_e[s_sel].name, millis());
    s_t0 = millis();
    s_lastUi = 0;
    s_page = P_SEND;
    drawSend();
    Serial.printf("go name=%s size=%lu blob=%02X ch=%u\n",
                  s_e[s_sel].name, (unsigned long)s_size, s_blob, (unsigned)s_chan);
    return true;
}

// 从当前源读 len 字节到 dst，返回实际读到的字节数
static int readSrc(uint32_t off, uint8_t* dst, uint32_t len) {
    if (s_fromFlash) {
        if (esp_flash_read(NULL, dst, s_flashAddr + off, len) != ESP_OK) return -1;
        return (int)len;
    }
    if (!s_f.seek(off)) return -1;
    return s_f.read(dst, len);
}

static void stepSend() {
    const uint32_t now = millis();
    s_tx.poll(now);
    enow::poll();

    if (s_tx.needBlock()) {
        const uint32_t off = s_tx.nextOff();
        uint32_t len = (s_size - off > fwb::BLOCK) ? fwb::BLOCK : (s_size - off);
        if (len == 0) {                     // 不该发生：状态机认为还有数据
            s_tx.loadBlock(s_blk, 0, now);
        } else {
            const int r = readSrc(off, s_blk, len);
            if (r <= 0) {
                /* 源读不出来必须**有限次就收工**：SD 半坏、卡被拔、裸 flash 地址越界
                 * 都会走到这里，而 S_NEED_BLOCK 没有自己的超时 —— 老写法只是
                 * 每轮 poll 一下再 return，于是永远停在发送页、按键也不响应，
                 * 只能断电。3 次读不出就判失败（重试间隔由主循环 2ms 兜着）。 */
                if (++s_srcFail >= 3) {
                    s_tx.forceFail("source read failed");
                }
                s_tx.poll(now);
                return;
            }
            s_srcFail = 0;
            s_tx.loadBlock(s_blk, (uint32_t)r, now);
        }
    }

    if (s_tx.state() == fwb::S_DONE || s_tx.state() == fwb::S_FAIL) {
        if (s_f) s_f.close();
        s_fromFlash = false;
        s_page = P_RESULT;
        drawResult();
        Serial.printf("end st=%d done=%lu retx=%lu fail=%s\n",
                      (int)s_tx.state(), (unsigned long)s_tx.blocksDone,
                      (unsigned long)s_tx.frameRetx,
                      s_tx.state() == fwb::S_DONE ? "-" : s_tx.failReason());
        return;
    }

    if (now - s_lastUi >= 200) {
        s_lastUi = now;
        drawSend();
    }
}

// ── 按键 / 串口 ────────────────────────────────────────
static void doRescan() {
    s_sdOk = sdMount();
    scanFiles();
    s_page = P_LIST;
    if (s_n) checkImage();
    drawList();
}

static void onKey() {
    auto& kb = M5Cardputer.Keyboard;
    if (!kb.isChange()) return;
    auto st = kb.keysState();

    /* 调试口径：每次按键的原始解码结果都打到串口。
     * 排查"按某个键没反应"时，第一件事就是看这行到底有没有出现、enter 是 0 还是 1
     * —— 有这行说明键盘在刷新，没这行说明 update() 没跑或键盘没初始化。
     * 只在按键时打，正常使用不刷屏。 */
    if (kb.isPressed()) {
        Serial.printf("key enter=%d del=%d sp=%d fn=%d word=",
                      (int)st.enter, (int)st.del, (int)st.space, (int)st.fn);
        for (char c : st.word) Serial.printf("%c", c);
        Serial.println();
    } else {
        return;                        // 松开事件，不处理
    }

    if (s_page == P_SEND) return;      // 传输中不响应任何键

    if (st.enter) {
        if (s_page == P_LIST && s_n > 0) {
            if (checkImage()) startSend();
            else { drawList(); }
        }
        return;
    }
    for (char c : st.word) {
        if (c == ';' || c == 'k') {
            if (s_page == P_LIST && s_sel > 0) { s_sel--; checkImage(); drawList(); }
        } else if (c == '.' || c == 'j') {
            if (s_page == P_LIST && s_sel + 1 < s_n) { s_sel++; checkImage(); drawList(); }
        } else if (c == 'r' || c == 'R') {
            if (s_page == P_RESULT) { ESP.restart(); }
            else doRescan();
        }
    }
}

static void serialCmd(char* line) {
    if (!strcmp(line, "ver")) { Serial.printf("ver=%s\n", cfg::FW_VERSION); return; }
    if (!strcmp(line, "ls")) {
        for (int i = 0; i < s_n; i++)
            Serial.printf("  %d %s %lu\n", i, s_e[i].name, (unsigned long)s_e[i].size);
        Serial.printf("ls n=%d sel=%d\n", s_n, s_sel);
        return;
    }
    if (!strcmp(line, "sd")) { doRescan(); return; }
    if (!strncmp(line, "sel ", 4)) {
        const int i = atoi(line + 4);
        if (i < 0 || i >= s_n) { Serial.println("sel bad"); return; }
        s_sel = i;
        const bool ok = checkImage();
        Serial.printf("sel=%d ok=%d why=%s path=%s\n", s_sel, ok ? 1 : 0, s_why, s_path);
        drawList();
        return;
    }
    if (!strncmp(line, "goflash ", 8)) {
        // goflash <addr> <size> —— 从裸 flash 地址发（真机链路验证用，正常使用不需要）
        char* p2 = line + 8;
        char* sp = strchr(p2, ' ');
        if (!sp) { Serial.println("goflash <addr> <size>"); return; }
        *sp = 0;
        const uint32_t addr = (uint32_t)strtoul(p2, nullptr, 0);
        const uint32_t size = (uint32_t)strtoul(sp + 1, nullptr, 0);
        if (!checkFlash(addr, size)) { Serial.printf("goflash check fail: %s\n", s_why); return; }
        s_e[0].name[0] = 0;
        snprintf(s_e[0].name, sizeof s_e[0].name, "flash-0x%lX.bin", (unsigned long)addr);
        s_e[0].size = size;
        s_sel = 0;
        if (s_n == 0) s_n = 1;
        if (!startSend()) Serial.printf("goflash start fail: %s\n", s_why);
        return;
    }
    if (!strcmp(line, "go")) {
        const bool ok = startSend();
        if (!ok) Serial.printf("go fail: %s\n", s_why);
        return;
    }
    if (!strcmp(line, "stat")) {
        Serial.printf("apf ch=%u sd=%d n=%d sel=%d page=%d txst=%d off=%lu size=%lu "
                      "blk=%lu retx=%lu freed=%u\n",
                      (unsigned)s_chan, s_sdOk ? 1 : 0, s_n, s_sel, (int)s_page,
                      (int)s_tx.state(), (unsigned long)s_tx.nextOff(),
                      (unsigned long)s_size, (unsigned long)s_tx.blocksDone,
                      (unsigned long)s_tx.frameRetx,
                      (unsigned)(ESP.getFreeHeap() / 1024));
        return;
    }
    if (!strncmp(line, "ch ", 3)) {
        const int c = atoi(line + 3);
        if (c < 1 || c > 13) { Serial.println("ch 1..13"); return; }
        s_chan = (uint8_t)c;
        s_prefs.begin("apflasher", false);
        s_prefs.putUChar("ch", s_chan);
        s_prefs.end();
        if (enow::up()) { enow::end(); }
        enow::begin(s_chan);
        enow::setRecv(airRecv);
        Serial.printf("ch=%u\n", (unsigned)s_chan);
        return;
    }
    if (!strcmp(line, "reboot")) { Serial.println("reboot"); Serial.flush(); ESP.restart(); return; }
    Serial.printf("?\n");
}

// ── setup / loop ───────────────────────────────────────
void setup() {
    Serial.begin(115200);
    ui::begin();
    delay(200);

    Serial.println();
    Serial.printf("apflasher v%s\n", cfg::FW_VERSION);

    s_prefs.begin("apflasher", true);
    s_chan = s_prefs.getUChar("ch", cfg::DEF_CHANNEL);
    s_prefs.end();
    if (s_chan < 1 || s_chan > 13) s_chan = cfg::DEF_CHANNEL;

    s_sdOk = sdMount();
    scanFiles();
    if (s_n) checkImage();
    drawList();
}

void loop() {
    /* ★ 必须每轮刷一次。Cardputer 的键盘是外挂 TCA8418（I2C），
     * 只有 M5Cardputer.update() 会去 updateKeyList()/updateKeysState()；
     * M5.begin() 里的 M5.update() 不管它。漏掉这一行的后果是
     * Keyboard.isChange() 永远是 false —— 全键盘（含 ENTER、R、;/.）一律无响应，
     * 而传感到界面上就是"按了没反应"，很容易被误判成按键坏了。
     * 这条是 1.0.5 之前一直存在的真 bug：之前所有真机验证都走串口命令，没暴露。 */
    M5Cardputer.update();

    static char line[64];
    static int ln = 0;
    while (Serial.available()) {
        const int c = Serial.read();
        if (c < 0) break;
        if (c == '\r' || c == '\n') {
            line[ln] = 0;
            if (ln) serialCmd(line);
            ln = 0;
        } else if (ln < (int)sizeof line - 1) {
            line[ln++] = (char)c;
        }
    }

    onKey();

    if (s_page == P_SEND) stepSend();

    delay(2);
}
