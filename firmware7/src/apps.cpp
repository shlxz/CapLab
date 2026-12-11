#include "apps.h"

#include <Arduino.h>
#include <Preferences.h>
#include <stdio.h>
#include <string.h>

#include "cfg.h"
#include "slot.h"

namespace apps {

namespace {

bool isDigit(char c) { return c >= '0' && c <= '9'; }

// 镜像头判据：0xE9 + chip_id（0x0C..0x0D）== C3
bool imageOk(const esp_partition_t* p, uint32_t* usedSize) {
    if (!p) return false;
    uint8_t h[256];
    if (esp_partition_read(p, 0, h, sizeof h) != ESP_OK) return false;
    if (usedSize) *usedSize = 0;
    const uint16_t chip = (uint16_t)(h[12] | (h[13] << 8));
    return h[0] == 0xE9 && chip == cfg::TARGET_CHIP;
}

void fillMeta(App& a, bool target) {
    if (!target) return;
    const slot::Info in = slot::info();
    snprintf(a.name, sizeof a.name, "%s", in.name);
    /* 只信 NVS 里记下的"刷入字节数"。USB 直写的镜像（社区固件）没有这条记录，
     * 宁可显示 "--" 也不要把分区容量 1.5MB 冒充成镜像大小。 */
    a.size = in.size;

    Preferences p;
    p.begin("plch", true);
    p.getString("ver", a.ver, sizeof a.ver);
    p.end();
    if (!a.ver[0]) verOf(in.name, a.ver, sizeof a.ver);   // 老记录没存 ver，现抠
}

}  // namespace

bool verOf(const char* filename, char* out, size_t n) {
    if (!out || n == 0) return false;
    out[0] = 0;
    if (!filename) return false;

    char best[16] = {0};
    const size_t len = strlen(filename);
    for (size_t i = 0; i < len; ++i) {
        if (!isDigit(filename[i])) continue;
        if (i > 0 && (isDigit(filename[i - 1]) || filename[i - 1] == '.')) continue;

        size_t j = i;
        bool dot = false;
        while (j < len && (isDigit(filename[j]) || filename[j] == '.')) {
            if (filename[j] == '.') dot = true;
            ++j;
        }
        // 结尾必须是数字（`0.4.` 这种半截不算）
        while (j > i && filename[j - 1] == '.') --j;
        const size_t seg = j - i;
        if (!dot || seg < 3 || seg >= sizeof best) continue;
        // 段后不能紧跟数字/点（说明被截断了）
        if (j < len && (isDigit(filename[j]) || filename[j] == '.')) continue;

        snprintf(best, sizeof best, "%.*s", (int)seg, filename + i);
    }
    if (!best[0]) return false;
    snprintf(out, n, "%s", best);
    return true;
}

int list(App* out, int max) {
    if (!out || max <= 0) return 0;
    int n = 0;

    const esp_partition_t* self = slot::self();
    const esp_partition_t* tgt  = slot::target();

    esp_partition_iterator_t it = esp_partition_find(
        ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_ANY, nullptr);
    for (; it && n < max; it = esp_partition_next(it)) {
        const esp_partition_t* p = esp_partition_get(it);
        App& a = out[n];
        a.p     = p;
        a.self  = (p == self);
        a.label[0] = 0;
        snprintf(a.label, sizeof a.label, "%s", p->label);
        a.size  = p->size;
        a.name[0] = 0;
        a.ver[0]  = 0;
        uint32_t used = 0;
        a.valid = imageOk(p, &used);
        // Launcher 自己永远是"有效"的：它此刻就在跑
        if (a.self) a.valid = true;
        if (p == tgt) fillMeta(a, true);
        if (a.self) {
            snprintf(a.name, sizeof a.name, "%s", cfg::FW_NAME);
            snprintf(a.ver, sizeof a.ver, "%s", cfg::FW_VERSION);
        }
        ++n;
    }
    esp_partition_iterator_release(it);
    return n;
}

int parts(Part* out, int max) {
    if (!out || max <= 0) return 0;
    int n = 0;
    esp_partition_iterator_t it = esp_partition_find(
        ESP_PARTITION_TYPE_ANY, ESP_PARTITION_SUBTYPE_ANY, nullptr);
    for (; it && n < max; it = esp_partition_next(it)) {
        const esp_partition_t* p = esp_partition_get(it);
        Part& q = out[n++];
        snprintf(q.label, sizeof q.label, "%s", p->label);
        q.type = (uint8_t)p->type;
        q.sub  = (uint8_t)p->subtype;
        q.addr = p->address;
        q.size = p->size;
    }
    esp_partition_iterator_release(it);
    return n;
}

App installed() {
    App a;
    const esp_partition_t* p = slot::target();
    if (!p) return a;
    a.p     = p;
    a.self  = false;
    snprintf(a.label, sizeof a.label, "%s", p->label);
    uint32_t used = 0;
    a.valid = imageOk(p, &used);
    fillMeta(a, true);
    /* ⚠ 不要在这里回落到 p->size。那会把 1.5MB 的**槽容量**当成镜像大小显示 ——
     * USB 整片刷进来的社区固件（Passport OS / Vibe / Muse…）没有 NVS 记录，
     * 屏幕上就报 1.5 MB，而真镜像是 2.9MB/1.18MB。宁可显示 "--"（未知）。 */
    return a;
}

bool uninstall() {
    const esp_partition_t* p = slot::target();
    const esp_partition_t* me = slot::self();
    if (!p || p == me) return false;        // 铁律：绝不碰自己在跑的槽

    /* 只擦头部 4KB（一个 sector）：
     *   · 0xE9 magic 没了 → 任何启动路径都不会再选它
     *   · 整片擦要 20 秒以上、还会把 flash 写寿命白白花掉
     * 想彻底回收空间再整片擦，那是"分区管理"的事，不属于日常卸载。 */
    if (esp_partition_erase_range(p, 0, 4096) != ESP_OK) return false;

    Preferences s;
    s.begin("plch", false);
    s.putString("name", "");
    s.putString("ver", "");
    s.putUInt("size", 0);
    s.putUChar("try", 0);
    s.end();

    slot::reset();
    return true;
}

}  // namespace apps
