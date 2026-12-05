#include "ime.h"

#include <M5Cardputer.h>
#include <SD.h>
#include <SPI.h>
#include <esp_flash.h>
#include <stdio.h>
#include <string.h>

#include "../cfg.h"
#include "../ui.h"

namespace ime {
namespace {

// Cardputer ADV 的 microSD：和官方 sdcard 例子一致
constexpr int PIN_SCK  = 40;
constexpr int PIN_MISO = 39;
constexpr int PIN_MOSI = 14;
constexpr int PIN_CS   = 12;

constexpr int REC  = 28;
constexpr int MAXC = 40;      // 候选上限（一屏 4 个，10 页够用了）
constexpr int MAXBUF = 32;

File     s_idx, s_dat;
bool     s_ok  = false;
bool     s_flash = false;      // 词库来自 flash 尾部而不是 SD
uint32_t s_base  = 0;          // flash 模式下 py.idx 的物理地址
uint32_t s_dbase = 0;          // flash 模式下 py.dat 的物理地址
bool     s_on  = false;
uint32_t s_nKeys = 0;

char     s_buf[MAXBUF + 1];
char     s_cands[MAXC][20];
uint8_t  s_consume[MAXC];
int      s_n   = 0;
int      s_sel = 0;
char     s_out[20];

// 一次读一小段用，绝不整库进 RAM
char     s_tmp[768];

struct Rec {
    char     key[16];
    uint32_t chOff;
    uint16_t chLen;
    uint32_t wdOff;
    uint16_t wdLen;
};

// 读失败次数（重试之后仍失败）。`ime` 命令会打印，用来判断
// 「打出来的词不对」到底是词库问题还是读 flash 偶发失败。
static uint32_t s_rfail = 0;
uint32_t readFails() { return s_rfail; }

// ── 读词库：flash 直接用内存映射读，SD 走 seek+read ───────────────
// 必须重试！esp_flash_read 会偶发返回非 OK（WiFi/NVS 正在写 flash 时抢锁、
// 缓存被关的那一小段）。一次失败看着无害，实际会让 lowerBound 直接返回末尾，
// 精确查找和前缀扫描**同时**失效，最后落到「最长词前缀」兜底——
// 打 zhongguo 出来「中古」而不是「中国」，就是这个引信。
bool rawRead(uint32_t addr, void* dst, uint32_t len) {
    for (int i = 0; i < 3; ++i) {
        if (esp_flash_read(esp_flash_default_chip, dst, addr, len) == ESP_OK) return true;
        delayMicroseconds(200);
    }
    ++s_rfail;
    return false;
}

bool idxRead(uint32_t off, void* dst, uint32_t len) {
    if (s_flash) return rawRead(s_base + off, dst, len);
    if (!s_idx.seek(off)) return false;
    return (uint32_t)s_idx.read((uint8_t*)dst, len) == len;
}

bool datRead(uint32_t off, void* dst, uint32_t len) {
    if (s_flash) return rawRead(s_dbase + off, dst, len);
    if (!s_dat.seek(off)) return false;
    return (uint32_t)s_dat.read((uint8_t*)dst, len) == len;
}

void lower(char* s) {
    for (; *s; ++s)
        if (*s >= 'A' && *s <= 'Z') *s = (char)(*s - 'A' + 'a');
}

void parseHeader() {
    s_ok = false;
    uint8_t h[32];
    if (!idxRead(0, h, 32)) return;
    if (memcmp(h, "PYD1", 4)) return;
    s_nKeys = (uint32_t)h[4] | ((uint32_t)h[5] << 8) | ((uint32_t)h[6] << 16) |
              ((uint32_t)h[7] << 24);
    if (!s_nKeys) return;
    s_ok = true;
}

bool readRec(uint32_t i, Rec& r) {
    if (i >= s_nKeys) return false;
    uint8_t b[REC];
    if (!idxRead(32 + (uint32_t)REC * i, b, REC)) return false;
    memcpy(r.key, b, 16);
    r.key[15] = 0;
    r.chOff = (uint32_t)b[16] | ((uint32_t)b[17] << 8) | ((uint32_t)b[18] << 16) |
              ((uint32_t)b[19] << 24);
    r.chLen = (uint16_t)(b[20] | (b[21] << 8));
    r.wdOff = (uint32_t)b[22] | ((uint32_t)b[23] << 8) | ((uint32_t)b[24] << 16) |
              ((uint32_t)b[25] << 24);
    r.wdLen = (uint16_t)(b[26] | (b[27] << 8));
    return true;
}

// 第一条 key >= prefix 的位置。
// 读记录失败时**不能**直接返回 s_nKeys 了事：那等于「整个键不存在」，
// 上层会静默走兜底。这里退化成线性扫描继续找，宁可慢也不要答错。
uint32_t lowerBound(const char* prefix) {
    uint32_t lo = 0, hi = s_nKeys;
    Rec r;
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2;
        if (!readRec(mid, r)) {
            for (uint32_t k = 0; k < s_nKeys; ++k) {
                if (!readRec(k, r)) continue;
                if (strcmp(r.key, prefix) >= 0) return k;
            }
            return s_nKeys;
        }
        if (strcmp(r.key, prefix) < 0) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

// 精确命中（key 完全等于 prefix）
bool findKey(const char* prefix, Rec& out) {
    const uint32_t i = lowerBound(prefix);
    if (i >= s_nKeys || !readRec(i, out)) return false;
    return !strcmp(out.key, prefix);
}

void addCand(const char* text, int consume) {
    if (s_n >= MAXC || !text || !*text) return;
    strncpy(s_cands[s_n], text, sizeof(s_cands[0]) - 1);
    s_cands[s_n][sizeof(s_cands[0]) - 1] = 0;
    s_consume[s_n] = (uint8_t)(consume > 0 ? consume : 0);
    ++s_n;
}

// 读 dat 上一段，返回可用的字节数
int readBlock(uint32_t off, uint16_t len) {
    if (!len || len >= (uint16_t)sizeof(s_tmp)) return 0;
    if (!datRead(off, s_tmp, len)) { s_tmp[0] = 0; return 0; }
    s_tmp[len] = 0;
    return len;
}

int utf8Len(unsigned char c) {
    if (c < 0x80) return 1;
    if ((c & 0xE0) == 0xC0) return 2;
    if ((c & 0xF0) == 0xE0) return 3;
    return 4;
}

void addChars(const Rec& r, int consume, int skip, int take) {
    if (!r.chLen) return;
    const int got = readBlock(r.chOff, r.chLen);
    if (!got) return;
    int i = 0, idx = 0, added = 0;
    while (i < got && added < take && s_n < MAXC) {
        const int l = utf8Len((unsigned char)s_tmp[i]);
        if (i + l > got) break;
        if (idx >= skip) {
            char one[8] = {0};
            memcpy(one, s_tmp + i, l);
            addCand(one, consume);
            ++added;
        }
        i += l;
        ++idx;
    }
}

void addWords(const Rec& r, int consume) {
    if (!r.wdLen) return;
    const int got = readBlock(r.wdOff, r.wdLen);
    if (!got) return;
    int start = 0;
    for (int i = 0; i <= got; ++i) {
        if (i == got || s_tmp[i] == '\n') {
            if (i > start && s_n < MAXC) {
                char one[20] = {0};
                int l = i - start;
                if (l > (int)sizeof(one) - 1) l = (int)sizeof(one) - 1;
                memcpy(one, s_tmp + start, l);
                addCand(one, consume);
            }
            start = i + 1;
        }
    }
}

int longestSyllable() {
    const int n = (int)strlen(s_buf);
    Rec r;
    for (int l = (n < 6 ? n : 6); l >= 1; --l) {
        char p[8];
        memcpy(p, s_buf, l);
        p[l] = 0;
        if (findKey(p, r) && r.chLen) return l;
    }
    return 0;
}

void gen() {
    s_n   = 0;
    s_sel = 0;
    if (!s_ok) return;
    const int n = (int)strlen(s_buf);
    if (!n) return;

    Rec r;
    const bool exact    = findKey(s_buf, r);
    const bool hasChars = exact && r.chLen;
    const bool hasWords = exact && r.wdLen;
    // 打满 5 个字母基本是词（nihao），这时词优先；短的先给单字
    const bool wordsFirst = (n >= 5);

    if (wordsFirst) {
        if (hasWords) addWords(r, n);
        if (hasChars) addChars(r, n, 0, 12);
        if (hasChars) addChars(r, n, 12, MAXC);
    } else {
        if (hasChars) {
            addChars(r, n, 0, hasWords ? 8 : MAXC);
            if (hasWords) addWords(r, n);
            addChars(r, n, 8, MAXC);      // 剩下的字排在词后面，别被词顶掉
        } else if (hasWords) {
            addWords(r, n);
        }
    }

    // 前缀扫描要排在「音节兜底」前面：
    // 打 nih 时用户想看到 你好，而不是先把 ni 的单字全铺一遍
    if (!s_n) {
        uint32_t i = lowerBound(s_buf);
        while (i < s_nKeys && s_n < MAXC) {
            Rec q;
            if (!readRec(i, q)) break;
            if (strncmp(q.key, s_buf, n)) break;
            ++i;
            if ((int)strlen(q.key) > n + 4) continue;   // 别把长词堆进来
            addWords(q, n);
        }
    }

    // 整串不是词（woaini）：先找「最长且本身是词」的前缀，用户想打的是「我爱」
    if (!s_n) {
        for (int l = n - 1; l >= 1; --l) {
            char p[8];
            if (l > (int)sizeof(p) - 1) continue;
            memcpy(p, s_buf, l);
            p[l] = 0;
            Rec q;
            if (findKey(p, q) && q.wdLen) { addWords(q, l); break; }
        }
    }

    // 再退一级：取最长音节前缀，剩下的留在缓冲里
    if (!s_n) {
        const int seg = longestSyllable();
        if (seg > 0 && seg < n) {
            char p[8];
            memcpy(p, s_buf, seg);
            p[seg] = 0;
            Rec s;
            if (findKey(p, s)) {
                addChars(s, seg, 0, MAXC);
                addWords(s, seg);
            }
        }
    }
}

}  // namespace

// 词库烧在 flash 尾部（tools/flash_pydict.py）：比 SD 快，也不依赖卡。
// 布局：0x500000 起放 py.idx 原文件，紧跟 py.dat；dat 起点 = base+32+nKeys*28。
static bool beginFlash() {
    uint8_t h[32];
    if (!rawRead(IME_FLASH_BASE, h, 32)) return false;
    if (memcmp(h, "PYD1", 4)) return false;
    const uint32_t n = (uint32_t)h[4] | ((uint32_t)h[5] << 8) | ((uint32_t)h[6] << 16) |
                       ((uint32_t)h[7] << 24);
    if (!n || n > 200000) return false;
    s_flash = true;
    s_base  = IME_FLASH_BASE;
    s_dbase = IME_FLASH_BASE + 32 + n * (uint32_t)REC;
    s_idx = File();
    s_dat = File();
    parseHeader();
    Serial.printf("IME flash=1 dict=%d keys=%u\n", (int)s_ok, (unsigned)s_nKeys);
    return s_ok;
}

bool begin() {
    if (beginFlash()) return true;
    s_flash = false;
    SPI.begin(PIN_SCK, PIN_MISO, PIN_MOSI, PIN_CS);

    // 卡上电后要几百毫秒才肯应答 CMD0。开机那一刻只试一次几乎必挂，
    // 第二轮再来就成了（实测：boot 一次失败，sdinit 一次成功）。
    // 所以外层是「重来」，内层是「降速」，两层都试完才算没卡。
    bool mounted = false;
    for (int attempt = 0; attempt < 6 && !mounted; ++attempt) {
        for (int hz : {20000000, 10000000, 4000000}) {
            if (SD.begin(PIN_CS, SPI, (uint32_t)hz)) {
                Serial.printf("IME sd=1 clk=%d try=%d\n", hz, attempt);
                mounted = true;
                break;
            }
            SD.end();
            delay(30);
        }
        if (!mounted) delay(300);
    }
    if (!mounted) {
        Serial.println("IME sd=0 (no card / unmountable)");
        return false;
    }
    s_idx = SD.open("/capchat/py.idx", FILE_READ);
    s_dat = SD.open("/capchat/py.dat", FILE_READ);
    if (!s_idx || !s_dat) {
        Serial.println("IME sd=1 dict=0");
        if (s_idx) s_idx.close();
        if (s_dat) s_dat.close();
        return false;
    }
    s_idx.seek(0);
    parseHeader();
    Serial.printf("IME sd=1 dict=%d keys=%u\n", (int)s_ok, (unsigned)s_nKeys);
    return s_ok;
}

bool ready() { return s_ok; }

void diag() {
    Serial.printf("IME src=%s ready=%d on=%d keys=%u\n", s_flash ? "flash" : "sd",
                  (int)s_ok, (int)s_on, (unsigned)s_nKeys);
    Serial.printf("IME cd=%d type=%d mb=%llu\n", (int)SD.cardType(),
                  (int)SD.cardType(), (unsigned long long)(SD.cardSize() / (1024ULL * 1024ULL)),
                  (int)s_ok, (int)s_on);
    File root = SD.open("/");
    if (!root) { Serial.println("IME root=open-fail"); return; }
    int n = 0;
    for (File f = root.openNextFile(); f && n < 12; f = root.openNextFile(), ++n) {
        Serial.printf("IME dir %s%s %u\n", f.isDirectory() ? "[d]" : "", f.name(),
                      (unsigned)f.size());
        f.close();
    }
    root.close();
    if (SD.exists("/capchat/py.idx")) Serial.println("IME idx=yes");
    else Serial.println("IME idx=no");
}
bool on() { return s_ok && s_on; }

void setOn(bool v) { s_on = v && s_ok; }
/* 切语言必须把拼音缓冲清掉。
 * 不清的话上一轮没上屏的拼音会留在缓冲里：界面把「已上屏文字 + 拼音」
 * 拼在输入框显示，用户就会看到 "uozhongg" 这种半截残留，
 * 而且这些字母还会被当成新拼音的前缀去查词（实测打 zhongg 一个候选都没有）。 */
void toggle() {
    s_on = !(s_on && s_ok);
    if (!s_ok) s_on = false;
    s_buf[0] = 0;
    s_n      = 0;
    s_sel    = 0;
}

bool hasBuf() { return s_buf[0] != 0; }
const char* buf() { return s_buf; }

void reset() {
    s_buf[0] = 0;
    s_n      = 0;
    s_sel    = 0;
}

void feed(char c) {
    const size_t n = strlen(s_buf);
    if (n >= MAXBUF) return;
    if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    if (c < 'a' || c > 'z') return;
    s_buf[n]     = c;
    s_buf[n + 1] = 0;
    gen();
}

bool backspace() {
    const size_t n = strlen(s_buf);
    if (!n) return false;
    s_buf[n - 1] = 0;
    gen();
    return true;
}

int count() { return s_n; }
const char* cand(int i) { return (i >= 0 && i < s_n) ? s_cands[i] : ""; }
int sel() { return s_sel; }
void setSel(int i) { if (i >= 0 && i < s_n) s_sel = i; }

int pages() { return s_n ? (s_n + 3) / 4 : 1; }
int page() { return s_sel / 4; }

void nextPage() {
    if (!s_n) return;
    s_sel = (((s_sel / 4) + 1) % pages()) * 4;
    if (s_sel >= s_n) s_sel = s_n - 1;
}

void moveSel(int d) {
    if (!s_n) return;
    s_sel += d;
    if (s_sel < 0) s_sel = s_n - 1;
    if (s_sel >= s_n) s_sel = 0;
}

const char* commit(int i) {
    if (i < 0 || i >= s_n) return nullptr;
    strncpy(s_out, s_cands[i], sizeof(s_out) - 1);
    s_out[sizeof(s_out) - 1] = 0;

    int cons = s_consume[i];
    const int len = (int)strlen(s_buf);
    if (cons > len) cons = len;
    memmove(s_buf, s_buf + cons, (size_t)(len - cons) + 1);
    gen();
    return s_out;
}

void drawBar(int y) {
    if (!s_n) return;
    ui::fill(0, y, cfg::W, 20, cfg::SURFACE2);
    ui::fill(0, y, cfg::W, 1, cfg::LINE);

    for (int k = 0; k < 4; ++k) {
        const int i = page() * 4 + k;
        if (i >= s_n) break;
        const int x = 2 + k * 54;
        const bool on = (i == s_sel);
        if (on) ui::panel(x, y + 2, 52, 16, cfg::ACCENT, cfg::ACCENT, 3);

        char num[4];
        snprintf(num, sizeof(num), "%d", k + 1);
        ui::small(x + 3, y + 5, on ? cfg::INK : cfg::DIM, num);
        ui::cnFit(x + 12, y + 3, 38, on ? cfg::INK : cfg::TEXT, s_cands[i]);
    }
    // 有下一页就给个小提示，不然用户以为只有 4 个候选
    if (pages() > 1) {
        char pg[8];
        snprintf(pg, sizeof(pg), "%d/%d", page() + 1, pages());
        ui::small(cfg::W - 3 - (int)ui::smallWidth(pg), y + 5, cfg::DIM, pg);
    }
}

void dump() {
    Serial.printf("IME on=%d ready=%d buf=%s n=%d sel=%d page=%d/%d rfail=%u\n",
                  (int)on(), (int)s_ok, s_buf, s_n, s_sel, page() + 1, pages(),
                  (unsigned)s_rfail);
    for (int i = 0; i < s_n && i < 12; ++i)
        Serial.printf("IME cand %d %s\n", i + 1, s_cands[i]);
}

}  // namespace ime
