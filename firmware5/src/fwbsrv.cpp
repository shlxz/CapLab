#include "fwbsrv.h"

#include <Arduino.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <string.h>

#include "cfg.h"
#include "link/espnow_tp.h"
#include "link/fwb.h"
#include "sha256mini.h"

// SHA-256 见 sha256mini.h（纯 C++、可主机单测；本机只用于读回校验）

namespace fwbsrv {

namespace {

// ── 状态 ───────────────────────────────────────────────
fwb::Receiver s_rx;

bool     s_inited   = false;
bool     s_armed    = false;
uint32_t s_armUntil = 0;

const esp_partition_t* s_part = nullptr;
esp_ota_handle_t       s_h    = 0;
bool     s_open     = false;
uint32_t s_written  = 0;
uint8_t  s_expect[32] = {0};
char     s_name[65]  = {0};
uint32_t s_imgSize   = 0;
bool     s_hdrOk     = false;
uint32_t s_rebootAt  = 0;   // 收完 2 秒后自动重启进新固件

struct Stats {
    uint32_t arms = 0, helloOk = 0, helloBad = 0, aborts = 0, done = 0;
    uint32_t blocks = 0;
    uint32_t wrSum = 0, wrMax = 0;
    uint32_t shaOk = 0, shaBad = 0, hdrBad = 0, orderBad = 0;
    int32_t  lastRc = 0;
    uint32_t lastMs = 0;
};
Stats s_st;

// ── sink ───────────────────────────────────────────────
bool otaBegin(uint32_t imgSize, uint16_t chipId, const uint8_t sha[32],
              const char* name, void* ctx) {
    (void)ctx;
    if (!s_armed) { s_st.helloBad++; return false; }
    if (chipId != 5) { s_st.helloBad++; return false; }
    if (imgSize < 4096u || imgSize > 0x180000u) { s_st.helloBad++; return false; }

    s_part = esp_ota_get_next_update_partition(nullptr);
    if (!s_part) { s_st.helloBad++; s_st.lastRc = -1; return false; }
    if (imgSize > s_part->size) { s_st.helloBad++; s_st.lastRc = -2; return false; }

    if (s_open) {                        // 上一个传输没清干净
        esp_ota_abort(s_h);
        s_open = false;
    }
    // 传 image_size 让 IDF 只擦"这块要用的"扇区，不整槽抹掉
    esp_err_t e = esp_ota_begin(s_part, imgSize, &s_h);
    s_st.lastRc = (int32_t)e;
    if (e != ESP_OK) { s_st.helloBad++; return false; }

    s_open = true;
    s_written = 0;
    s_imgSize = imgSize;
    s_hdrOk = false;
    memcpy(s_expect, sha, 32);
    memset(s_name, 0, sizeof s_name);
    if (name) {
        uint32_t k = 0;
        while (k < 64 && name[k]) { s_name[k] = name[k]; k++; }
        s_name[k] = 0;
    }
    s_st.helloOk++;
    return true;
}

int otaWrite(uint32_t off, const uint8_t* data, uint32_t len, void* ctx) {
    (void)ctx;
    if (!s_open) return 1;
    if (off != s_written) { s_st.orderBad++; return 2; }

    // 第一块到达时做镜像头检查：Cardputer 那边已经查过一次，
    // 这里是"不发也要拦"的第二道（防止别的发射端直接把 S3 的包打过来）
    if (off == 0) {
        if (len < 0x20 || data[0] != 0xE9 ||
            (uint16_t)(data[12] | (data[13] << 8)) != 5) {
            s_st.hdrBad++;
            return 3;
        }
        s_hdrOk = true;
    }

    uint32_t t0 = millis();
    esp_err_t e = esp_ota_write(s_h, data, len);
    uint32_t dt = millis() - t0;
    s_st.wrSum += dt;
    if (dt > s_st.wrMax) s_st.wrMax = dt;
    if (e != ESP_OK) { s_st.lastRc = (int32_t)e; return 4; }

    s_written += len;
    s_st.blocks++;
    return 0;
}

// 读回分区算 SHA-256 与 HELLO 对拍。分段读，绝不整包进内存。
bool verifyReadback() {
    sha::Sha256 ctx;
    ctx.init();
    uint8_t buf[4096];
    uint32_t left = s_imgSize, off = 0;
    while (left) {
        uint32_t take = left > sizeof buf ? sizeof buf : left;
        if (esp_partition_read(s_part, off, buf, take) != ESP_OK) return false;
        ctx.update(buf, take);
        off += take; left -= take;
    }
    uint8_t got[32];
    ctx.final(got);
    return memcmp(got, s_expect, 32) == 0;
}

void otaFinish(bool ok, void* ctx) {
    (void)ctx;
    if (!s_open) return;
    s_open = false;
    s_st.lastMs = millis();

    if (!ok) {
        esp_ota_abort(s_h);
        s_st.aborts++;
        s_part = nullptr;
        return;
    }

    esp_err_t e = esp_ota_end(s_h);      // IDF 在这里校验整包结构与校验和
    s_st.lastRc = (int32_t)e;
    if (e != ESP_OK) { s_st.aborts++; s_part = nullptr; return; }

    if (!verifyReadback()) {
        s_st.shaBad++;                   // 写坏了：**不切槽**
        s_part = nullptr;
        return;
    }
    s_st.shaOk++;

    e = esp_ota_set_boot_partition(s_part);
    s_st.lastRc = (int32_t)e;
    if (e == ESP_OK) {
        s_st.done++;
        /* 切完槽就自动重启 —— "它自己进新固件"必须是设备自己完成的动作。
         * 留 2 秒：最后那条 A_DONE 还在空口上，发送端要先收到它才算完成。
         * 万一新固件起不来，还有软件回滚标记那条路（见计划书）。 */
        s_rebootAt = millis() + 2000;
    }
    s_part = nullptr;
}

const fwb::Receiver::Sink kSink = {otaBegin, otaWrite, otaFinish, nullptr};

}  // namespace

// ── 对外接口 ───────────────────────────────────────────
void init() {
    if (s_inited) return;
    s_rx.begin(kSink, 5 /* ESP32-C3 */, 0x180000u /* app0 槽 1.5MB */);
    s_inited = true;
}

void arm(uint32_t windowMs) {
    init();
    /* ⚠ 运行在 ota_1 时一律拒绝接收。
     * `esp_ota_get_next_update_partition()` 会返回"非运行槽"，而在这里那就是 app0 ——
     * 也就是 Passport Launcher 自己。写进去等于把唯一能救命的槽擦掉。
     * 有 Launcher 的布局下刷机必须由 Launcher 做（captalk 里按"进 Launcher"）。
     * 这道闸门是第二道保险：即使有人从串口 `fwb arm` 也拒绝。 */
    {
        const esp_partition_t* me = esp_ota_get_running_partition();
        if (me && me->subtype == ESP_PARTITION_SUBTYPE_APP_OTA_1) {
            s_armed = false;
            Serial.println("fwb refuse: 运行在 ota_1，接收要用 Launcher");
            return;
        }
    }
    /* 上一包被中断（对端死在半路）时 esp_ota 的句柄还开着。
     * 收在这里，别指望 otaBegin 兜底 —— 那样 s_open 会一直为真，
     * busy() 就一直为真：聊天页不刷新、录音进不去。 */
    if (s_open) {
        esp_ota_abort(s_h);
        s_open = false;
        s_st.aborts++;
    }
    s_armed = true;
    s_armUntil = millis() + windowMs;
    s_st.arms++;
    s_st.helloOk = s_st.helloBad = s_st.aborts = s_st.done = 0;
    s_st.blocks = 0; s_st.wrSum = s_st.wrMax = 0;
    s_st.shaOk = s_st.shaBad = s_st.hdrBad = s_st.orderBad = 0;
    s_rx.begin(kSink, 5, 0x180000u);     // 清掉上一次的残余状态
}

void disarm() {
    if (s_open) {
        esp_ota_abort(s_h);
        s_open = false;
        s_st.aborts++;
    }
    s_armed = false;
    s_rx.begin(kSink, 5, 0x180000u);
}

bool armed() { return s_armed; }

uint32_t rxDone() { return s_rx.nextOff(); }
uint32_t rxTotal() { return s_imgSize; }

uint32_t armLeftSec() {
    if (!s_armed) return 0;
    const int32_t left = (int32_t)(s_armUntil - millis());
    return left > 0 ? (uint32_t)(left / 1000) : 0;
}

bool busy() { return s_open || (s_rx.state() == fwb::R_RECV); }

bool onFrame(const uint8_t* d, size_t n, uint32_t nowMs) {
    if (!s_inited) init();
    if (n < 2) return false;
    uint8_t m = d[0];
    if (m != fwb::MAGIC_DATA && m != fwb::MAGIC_ACK && m != fwb::MAGIC_CTRL) return false;

    init();
    bool ack = s_rx.onFrame(d, (uint16_t)n, nowMs);
    if (ack) {
        uint8_t buf[16];
        uint16_t len = 0;
        if (s_rx.takeAck(buf, &len) && len) enow::send(buf, len);
    }
    return true;
}

void poll(uint32_t nowMs) {
    if (s_rebootAt && (int32_t)(nowMs - s_rebootAt) >= 0) {
        s_rebootAt = 0;
        Serial.println("fwb 重启进入新固件");
        Serial.flush();
        delay(50);
        ESP.restart();
    }
    /* 窗口到期一律收工，**不因为"正在收"就放过**。旧写法是
     * `if (s_armed && !s_open && ...)`：一旦中途断掉，s_open 永远为真，
     * 窗口再也过不去，设备就僵在接收态（实测踩过）。 */
    if (s_armed && (int32_t)(nowMs - s_armUntil) >= 0) {
        s_armed = false;
        if (s_open) {
            esp_ota_abort(s_h);
            s_open = false;
            s_st.aborts++;
        }
        s_rx.begin(kSink, 5, 0x180000u);
    }
    init();
    if (s_rx.poll(nowMs)) {
        uint8_t buf[16];
        uint16_t len = 0;
        if (s_rx.takeAck(buf, &len) && len) enow::send(buf, len);
    }
}

void cmdStat() {
    init();
    uint32_t wrAvg = s_st.blocks ? (s_st.wrSum / s_st.blocks) : 0;
    Serial.printf("fwb armed=%d img=%s size=%u blk=%u wrms=%u/%u sha=%u/%u "
                  "hdrbad=%u orderbad=%u rc=%d aborts=%u done=%u "
                  "crc=%u dup=%u bad=%u werr=%u state=%u rx=%u\n",
                  s_armed ? 1 : 0, s_name, (unsigned)s_imgSize, (unsigned)s_st.blocks,
                  (unsigned)wrAvg, (unsigned)s_st.wrMax,
                  (unsigned)s_st.shaOk, (unsigned)s_st.shaBad,
                  (unsigned)s_st.hdrBad, (unsigned)s_st.orderBad,
                  (int)s_st.lastRc, (unsigned)s_st.aborts, (unsigned)s_st.done,
                  (unsigned)s_rx.crcBad, (unsigned)s_rx.dropDup,
                  (unsigned)s_rx.dropBad, (unsigned)s_rx.werr,
                  (unsigned)s_rx.state(), (unsigned)s_rx.nextOff());
}

}  // namespace fwbsrv
