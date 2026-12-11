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

/* 接收端的"校验回执"。A_DONE 只代表字节收齐，esp_ota_end + 读回算 SHA 还在后面，
 * 所以 S_DONE 之后要再挂一会儿等这一帧（见 cfg::VERIFY_WAIT_MS）。 */
static int8_t       s_final = -1;       // -1 未收到 / 0 校验失败 / 1 通过
static uint32_t     s_doneAt = 0;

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

    /* 6 行 × 15px：17..106，下面留一行体检结果（108）和底栏（122）。
     * 1.0.6 只有 5 行，SD 上攒到十几个固件时要翻很久。 */
    const int rows = 6;
    if (s_sel < s_top) s_top = s_sel;
    if (s_sel >= s_top + rows) s_top = s_sel - rows + 1;

    for (int i = 0; i < rows && s_top + i < s_n; i++) {
        const int k = s_top + i;
        const int y = 17 + i * 15;
        const bool on = (k == s_sel);
        if (on) ui::bar(0, y - 2, cfg::W, 14, cfg::PANEL);
        char sz[12];
        snprintf(sz, sizeof sz, "%luK", (unsigned long)(s_e[k].size / 1024));
        const int szW = ui::textWidth(sz, 1);
        /* 名字按可用宽度截断：社区固件名很长（folo-ai-passport-niulai-v0.2.0-app.bin），
         * 固定 25 字符要么吃掉尾部关键区分位、要么压到大小上。 */
        char nm[40];
        snprintf(nm, sizeof nm, "%s", s_e[k].name);
        const int room = (cfg::W - 8 - szW - 4) / 6;
        if ((int)strlen(nm) > room) {
            if (room > 3) nm[room - 3] = 0, strcat(nm, "...");
            else nm[room > 0 ? room : 0] = 0;
        }
        ui::text(4, y, on ? cfg::ACC : cfg::FG, nm, 1);
        ui::text(cfg::W - 4 - szW, y, on ? cfg::ACC : cfg::DIMFG, sz, 1);
    }
    // 滚动条：一眼看出"底下还有"，否则 6 行以外的文件像是不存在
    if (s_n > rows) {
        const int track = rows * 15;
        const int th = track * rows / s_n;
        const int ty = 17 + track * s_top / s_n;
        ui::bar(cfg::W - 2, 17, 2, track, 0x2104);
        ui::bar(cfg::W - 2, ty, 2, th < 4 ? 4 : th, cfg::ACC);
    }

    // 选中项的体检结果（不点进去也知道能不能发）
    const int yb = 17 + rows * 15 + 1;
    if (s_metaOk && strcmp(s_path, "") != 0) {
        char s[40];
        snprintf(s, sizeof s, "OK: C3 app %luK  (%d/%d)", (unsigned long)(s_size / 1024),
                 s_sel + 1, s_n);
        ui::text(4, yb, cfg::OK, s, 1);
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

    if (s_tx.state() == fwb::S_HELLO) {
        ui::text(4, 100, cfg::WARN, "waiting for Passport: RECV page open,", 1);
        ui::text(4, 111, cfg::WARN, "same channel, then it auto-answers", 1);
    } else if (s_tx.state() == fwb::S_DONE) {
        ui::text(4, 100, cfg::OK, "all bytes in. device is verifying...", 1);
        ui::text(4, 111, cfg::DIMFG, "waiting for its verdict (max 4s)", 1);
    } else {
        ui::text(4, 100, cfg::DIMFG, "keep both devices close", 1);
    }
    ui::footer("do not touch  ·  no progress = 0");
}

static void drawResult() {
    ui::clear();
    const bool allBytes = (s_tx.state() == fwb::S_DONE);
    /* 判据只看**接收端的回执**，不看本机状态机：最后一帧 ACK 丢了的时候本机是
     * S_FAIL，但设备可能已经读回校验、切了槽、2 秒后重启 —— 这时候屏上写
     * "transfer failed" 会让人把一台装好的机器重刷一遍。 */
    const bool verified = (s_final == 1);
    const bool badSha   = (s_final == 0);
    const bool noReply  = allBytes && s_final < 0;

    const char* hdr = verified ? "AP-Flasher  INSTALLED"
                    : badSha   ? "AP-Flasher  CHECK FAILED"
                    : noReply  ? "AP-Flasher  SENT (unconfirmed)"
                               : "AP-Flasher  FAILED";
    ui::header(hdr);

    const char* big = verified ? "installed & verified"
                    : badSha   ? "device rejected the image"
                    : noReply  ? "all bytes delivered"
                               : "transfer failed";
    const uint16_t col = verified ? cfg::OK : (badSha || !allBytes) ? cfg::ERR : cfg::WARN;
    ui::text(4, 22, col, big, 2);

    if (verified) {
        /* 唯一一条能说"装好了"的路径：接收端把 ota_1 读回来算了 SHA-256，
         * 与 HELLO 里那个对上，才切槽并回这一帧。 */
        ui::text(4, 46, cfg::FG, "Passport rebooted into the new firmware.", 1);
        ui::text(4, 58, cfg::DIMFG, "SHA-256 read back and matched.", 1);
        char s[48];
        snprintf(s, sizeof s, "%luK in %lus   retx %lu",
                 (unsigned long)(s_size / 1024),
                 (unsigned long)((s_doneAt ? s_doneAt : millis()) - s_t0) / 1000,
                 (unsigned long)s_tx.frameRetx);
        ui::text(4, 74, cfg::DIMFG, s, 1);
    } else if (badSha) {
        ui::text(4, 46, cfg::FG, "Flash write verified BAD on the device.", 1);
        ui::text(4, 58, cfg::FG, "It did NOT switch slots: old FW still runs.", 1);
        ui::text(4, 74, cfg::DIMFG, "Re-send. If it repeats, check the SD card.", 1);
    } else if (noReply) {
        ui::text(4, 46, cfg::FG, "Device did not report back in time.", 1);
        ui::text(4, 58, cfg::DIMFG, "It may still have installed fine - check", 1);
        ui::text(4, 70, cfg::DIMFG, "the Passport screen before re-sending.", 1);
    } else {
        ui::text(4, 46, cfg::WARN, allBytes ? "no reply (see below)" : s_tx.failReason(), 1);
        /* hello timeout 是本机实测里唯一真出现过的失败：接收端**发得出去但发不到**
         * （发射侧间歇性故障），重启就好。现场最可能做错的动作是反复按发送、
         * 或者去怀疑镜像和分区 —— 所以直接把正确动作写在屏上。 */
        const bool helloTo = (strcmp(s_tx.failReason(), "hello timeout") == 0);
        ui::text(4, 62, cfg::DIMFG,
                 helloTo ? "reboot Passport, then arm again"
                 : allBytes ? "all bytes sent: it may have switched"
                            : "old firmware on Passport is intact", 1);
        ui::text(4, 74, cfg::DIMFG, "(A/B slots: nothing was erased)", 1);
    }

    ui::footer("SPACE = resend   R = reboot to Launcher");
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
/* ★ 快检与整包哈希必须分开。
 *
 * 1.0.6 把"算整包 SHA-256"塞在 checkImage() 里，而 checkImage() 在**每次移动光标**
 * 时都会调用（onKey → checkImage → drawList）。1.2MB 在 S3 上要 0.5 秒左右，
 * 于是"按一下方向键顿一下"，SD 卡慢的时候更明显 —— 用户只会觉得界面卡死。
 * 1.1 起：切行走 quickCheck（只读 32 字节头 + 2 字节分区表 magic，几毫秒）；
 * 整包 sha 只在真正按发送时算一次（hashImage），屏幕上有明确的"hashing…"提示。 */
static bool quickCheck() {
    s_metaOk = false;
    s_fromFlash = false;
    s_why[0] = 0;
    s_path[0] = 0;
    memset(s_sha, 0, sizeof s_sha);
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
    f.close();
    s_metaOk = true;
    return true;
}

// 整包 SHA-256（流式，不整包进内存）。只在按发送时调一次。
static bool hashImage() {
    File f = SD.open(s_path, FILE_READ);
    if (!f) { snprintf(s_why, sizeof s_why, "reopen failed"); return false; }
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
    Serial.printf("meta ok name=%s size=%lu sha=%s...\n", s_e[s_sel].name, (unsigned long)s_size, hex);
    return true;
}

// 老名字留着：串口 `sel` / `go` 都还从这里进
static bool checkImage() { return quickCheck(); }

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
    /* 应用层扩展：接收端校验完（esp_ota_end + 读回 SHA-256）后补发一帧 BYE 报结论。
     * 手搓 4 字节而不改 fwb.h —— fwb 两端必须逐字节一致，而 firmware5
     * （CapTalk Passport 0.4.9）已经发布，不该为了这件事再出一个包。
     * 布局就是 fwb::buildBye 的：F9 04 blob reason。 */
    if (n == 4 && d[0] == cfg::BYE_MAGIC && d[1] == cfg::BYE_TYPE && d[2] == s_blob) {
        s_final = (d[3] == cfg::BYE_OK) ? 1 : 0;
        Serial.printf("bye blob=%02X reason=%u\n", (unsigned)d[2], (unsigned)d[3]);
        return;
    }
    s_tx.onFrame(d, (uint16_t)n, millis());
}

static bool startSend() {
    if (!s_fromFlash) {
        if (!quickCheck()) return false;
        if (!hashImage()) return false;
        s_f = SD.open(s_path, FILE_READ);
        if (!s_f) { snprintf(s_why, sizeof s_why, "reopen failed"); return false; }
    } else if (!s_metaOk) {
        return false;                    // checkFlash 已经把 sha 算好了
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
    s_final = -1;
    s_doneAt = 0;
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

    if (s_tx.state() == fwb::S_DONE) {
        /* 最后一个 ACK 只说明"字节收齐了"。接收端此刻才开始 esp_ota_end 与读回
         * 1.2MB 算 SHA-256（实测 0.3~0.9 秒），所以先挂着等它的 BYE，别急着
         * 宣布成功 —— 1.0.6 的结果页写的是"它可能在切换"，那是没别的办法。 */
        if (!s_doneAt) { s_doneAt = now; if (s_f) s_f.close(); }
        if (s_final < 0 && (now - s_doneAt) < cfg::VERIFY_WAIT_MS) {
            enow::poll();
            if (now - s_lastUi >= 200) { s_lastUi = now; drawSend(); }
            return;
        }
    }

    if (s_tx.state() == fwb::S_DONE || s_tx.state() == fwb::S_FAIL) {
        if (s_f) s_f.close();
        s_fromFlash = false;
        s_page = P_RESULT;
        drawResult();
        Serial.printf("end st=%d done=%lu retx=%lu final=%d fail=%s\n",
                      (int)s_tx.state(), (unsigned long)s_tx.blocksDone,
                      (unsigned long)s_tx.frameRetx, (int)s_final,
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
            if (quickCheck()) startSend();
            else { drawList(); }
        } else if (s_page == P_RESULT) {
            /* 原地重发：失败页最该做的事是"再试一次"，而不是重启一轮
             * （重启要经 Launcher 启动屏、再进 flasher，中间还可能误触自动启动）。 */
            startSend();
        }
        return;
    }
    /* 空格 = 重发（结果页）。Cardputer 的 SPACE 不走 keysState().word，
     * 它是独立字段，所以只能单独判。 */
    if (st.space && s_page == P_RESULT) { startSend(); return; }
    for (char c : st.word) {
        if (c == ';' || c == 'k') {
            if (s_page == P_LIST && s_sel > 0) { s_sel--; quickCheck(); drawList(); }
        } else if (c == '.' || c == 'j') {
            if (s_page == P_LIST && s_sel + 1 < s_n) { s_sel++; quickCheck(); drawList(); }
        } else if (c == 'r' || c == 'R') {
            if (s_page == P_RESULT) { ESP.restart(); }
            else doRescan();
        } else if (c == 'b' || c == 'B') {
            if (s_page == P_RESULT) { s_page = P_LIST; quickCheck(); drawList(); }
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
                      "blk=%lu retx=%lu final=%d freed=%u\n",
                      (unsigned)s_chan, s_sdOk ? 1 : 0, s_n, s_sel, (int)s_page,
                      (int)s_tx.state(), (unsigned long)s_tx.nextOff(),
                      (unsigned long)s_size, (unsigned long)s_tx.blocksDone,
                      (unsigned long)s_tx.frameRetx, (int)s_final,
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
