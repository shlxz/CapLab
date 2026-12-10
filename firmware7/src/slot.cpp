#include "slot.h"

#include <Arduino.h>
#include <Preferences.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <string.h>

#include "cfg.h"

namespace slot {

namespace {

constexpr const char* NS = "plch";

Preferences s_p;
bool        s_open = false;

void ensure() {
    if (s_open) return;
    s_p.begin(NS, false);
    s_open = true;
}

uint8_t   s_bad = 0;
uint8_t   s_try = 0;
bool      s_loaded = false;

void load() {
    if (s_loaded) return;
    ensure();
    s_bad = s_p.getUChar("bad", 0);
    s_try = s_p.getUChar("try", 0);
    if (s_bad > cfg::MAX_BAD) s_bad = cfg::MAX_BAD;
    s_loaded = true;
}

void saveBad(uint8_t v) {
    ensure();
    s_bad = v;
    s_p.putUChar("bad", v);
}

void saveTry(uint8_t v) {
    ensure();
    s_try = v;
    s_p.putUChar("try", v);
}

}  // namespace

void begin() {
    load();
    /* 告诉所有"用户固件"：Launcher 在。
     * 它们（见 firmware5 的 launcherLink）据此把 otadata 指回 ota_0 ——
     * 这一步是防砖链条的起点，没有它复位就永远进用户固件自己。 */
    ensure();
    s_p.putUChar("present", 1);
}

uint8_t bad() { load(); return s_bad; }
uint8_t tryFlag() { load(); return s_try; }

uint8_t noteBoot() {
    load();
    if (s_try) {
        /* 上次切过去了，但用户固件没在启动早期报到 —— 算一次失败。
         * 这里只加计数，不立刻改变启动策略：界面上的倒计时逻辑看 bad() 决定。 */
        if (s_bad < cfg::MAX_BAD) saveBad((uint8_t)(s_bad + 1));
        saveTry(0);
    }
    return s_bad;
}

void markTrying() {
    load();
    saveTry(1);
    ensure();
    s_p.putUChar("bad", s_bad);   // 确保同一次写入里 bad 也是最新的
}

void markHealthy() {
    load();
    saveTry(0);
    saveBad(0);
}

void noteInstalled(const char* name, uint32_t size) {
    ensure();
    s_p.putString("name", name ? name : "");
    s_p.putUInt("size", size);

    /* ★ 新装一包就把失败计数清零。
     * 用户是"主动"装的这包，之前那些没报到的次数不该算在它头上 ——
     * 否则连刷三次老固件（不认 launcherLink 的那种）就会把 bad 累到 3，
     * 自动启动被永久关掉，看起来像"启动器坏了"。 */
    load();
    if (s_bad) saveBad(0);

    /* 顺手把文件名里的版本号抠出来单存一份：
     * Arduino 的 esp_app_desc 是写死的 `arduino-lib-builder`（读回验过），
     * 文件名才是这台设备上唯一的版本来源。解析在 apps::verOf 里，
     * 这里只做一次（不带 apps.h 依赖，避免循环 include）。 */
    char ver[16] = {0};
    if (name) {
        const char* p = name;
        char best[16] = {0};
        auto digit = [](char c) { return c >= '0' && c <= '9'; };
        for (size_t i = 0; p[i]; ++i) {
            if (!digit(p[i])) continue;
            if (i > 0 && (digit(p[i - 1]) || p[i - 1] == '.')) continue;
            size_t j = i;
            bool dot = false;
            while (p[j] && (digit(p[j]) || p[j] == '.')) {
                if (p[j] == '.') dot = true;
                ++j;
            }
            while (j > i && p[j - 1] == '.') --j;
            const size_t seg = j - i;
            if (!dot || seg < 3 || seg >= sizeof best) continue;
            if (p[j] && (digit(p[j]) || p[j] == '.')) continue;
            snprintf(best, sizeof best, "%.*s", (int)seg, p + i);
        }
        snprintf(ver, sizeof ver, "%s", best);
    }
    s_p.putString("ver", ver);
}

void reset() {
    load();
    saveTry(0);
    saveBad(0);
}

Info info() {
    Info r;
    load();
    ensure();
    s_p.getString("name", r.name, sizeof r.name);
    r.size = s_p.getUInt("size", 0);

    const esp_partition_t* p = target();
    if (p) {
        /* 只读镜像头 256 字节判断"这里到底有没有东西"：
         *   0x00 = 0xE9（image magic）
         *   0x0C..0x0D = chip_id，C3 必须是 5
         * 真正的完整性由 esp_ota_end / 读回 SHA-256 保证，这里只做"能不能按启动"。 */
        uint8_t h[256];
        if (esp_partition_read(p, 0, h, sizeof h) == ESP_OK) {
            const uint16_t chip = (uint16_t)(h[12] | (h[13] << 8));
            r.valid = (h[0] == 0xE9 && chip == cfg::TARGET_CHIP);
        }
    }
    return r;
}

const esp_partition_t* target() {
    return esp_partition_find_first(ESP_PARTITION_TYPE_APP,
                                    ESP_PARTITION_SUBTYPE_APP_OTA_1, nullptr);
}

const esp_partition_t* self() { return esp_ota_get_running_partition(); }

bool launchTarget() {
    const esp_partition_t* p = target();
    if (!p) return false;
    if (!info().valid) return false;
    markTrying();                     // 先记账，再切
    if (esp_ota_set_boot_partition(p) != ESP_OK) {
        saveTry(0);
        return false;
    }
    Serial.printf("launch -> %s @0x%06X\n", p->label, (unsigned)p->address);
    Serial.flush();
    delay(120);
    ESP.restart();
    return true;                      // 不会走到这里
}

}  // namespace slot
