#include "fwbsrv.h"

#include <Arduino.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <string.h>

#include "cfg.h"
#include "link/espnow_tp.h"
#include "link/fwb.h"
#include "sha256mini.h"
#include "slot.h"

// SHA-256 见 sha256mini.h（纯 C++、可主机单测；本机只用于读回校验）

namespace fwbsrv {

namespace {

// ── 状态 ───────────────────────────────────────────────
fwb::Receiver s_rx;

bool     s_inited   = false;
bool     s_armed    = false;
uint32_t s_armUntil = 0;

/* WiFi 任务里在执行 flash 操作时置 1，主循环据此决定"这一帧能不能画"。
 * volatile：两个任务之间只有这一个信号，不需要别的同步。 */
volatile bool s_inFlash = false;

struct FlashGuard {
    FlashGuard()  { s_inFlash = true; }
    ~FlashGuard() { s_inFlash = false; }
};

/* ★ 两个任务会同时摸 s_rx / s_open / s_h：
 *   · onFrame() 跑在 **WiFi 任务**（ESP-NOW 回调），里面直接 esp_ota_write；
 *   · arm()/disarm()/窗口到期/poll 里的收尾跑在**主循环**。
 * 单核也挡不住抢占（FreeRTOS 时间片可以停在任意指令上），所以用递归互斥锁
 * 把"处理一帧"和"复位/收尾"串起来。递归是因为 otaBegin 里可能要顺手做收尾。
 * 持锁最久的就是一次 4KB 写（几毫秒），主循环等得起。 */
SemaphoreHandle_t s_mtx = nullptr;

static void lockBus()   { if (s_mtx) xSemaphoreTakeRecursive(s_mtx, portMAX_DELAY); }
static void unlockBus() { if (s_mtx) xSemaphoreGiveRecursive(s_mtx); }

const esp_partition_t* s_part = nullptr;
esp_ota_handle_t       s_h    = 0;
bool     s_open     = false;
uint32_t s_written  = 0;
uint8_t  s_expect[32] = {0};
char     s_name[65]  = {0};
uint32_t s_imgSize   = 0;
bool     s_hdrOk     = false;
uint32_t s_rebootAt  = 0;   // 收完 2 秒后自动重启进新固件
bool     s_pending   = false;  // 收尾（end/读回/切槽）还没做，等主循环来收

/* 当前对话的 blobId（发送端每包随机）与终态。blobId 抄自 HELLO 帧头，
 * 用于把"校验结论"回给**这一包**的发送端 —— 空口是广播，同组另一台
 * 正在发的设备也会听到，标对了才不会互相干扰。 */
uint8_t  s_curBlob   = 0;
uint8_t  s_result    = RS_NONE;

/* 应用层扩展帧：校验完给发送端报一句结论。
 *
 * 为什么需要它：A_DONE 是在"最后一个字节写进 flash"那一刻回的，接收端此时
 * **才**开始 esp_ota_end + 读回 1.2MB 算 SHA-256。发送端因此只能笼统地说
 * "字节到了，它可能会切槽"。这一帧补上真正的答案。
 *
 * 为什么不写进 fwb.h：fwb 两端必须逐字节一致，而 firmware5（CapTalk Passport
 * 0.4.9）已经发布 —— 为了一个 UI 提示去动协议、逼所有在跑的 Passport 重刷，
 * 代价远大于收益。BYE 本来就在协议里定义着（`buildBye`），只是从没用过，
 * 所以这里直接按它的布局手搓 4 字节，老固件收到会安静忽略，完全向后兼容。 */
void sendVerdict(bool ok) {
    uint8_t b[4] = {fwb::MAGIC_CTRL, fwb::T_BYE, s_curBlob,
                    (uint8_t)(ok ? 0 : 1)};
    for (int i = 0; i < 2; i++) {          // 发两次：单帧丢包很常见，不值得等 ACK
        enow::send(b, sizeof b);
        delay(15);
    }
    Serial.printf("verdict blob=%02X %s\n", (unsigned)b[2], ok ? "ok" : "bad");
}

struct Stats {
    uint32_t arms = 0, helloOk = 0, helloBad = 0, aborts = 0, done = 0;
    uint32_t blocks = 0;
    uint32_t wrSum = 0, wrMax = 0;
    uint32_t shaOk = 0, shaBad = 0, hdrBad = 0, orderBad = 0;
    uint32_t unsafe = 0;                 // 2.2.3：被"会重写分区表"挡下的次数
    int32_t  lastRc = 0;
    uint32_t lastMs = 0;
};
Stats s_st;

// ── sink ───────────────────────────────────────────────
bool doFinalize();                       // 定义在 otaFinish 旁边（先声明给 otaBegin 用）

bool otaBegin(uint32_t imgSize, uint16_t chipId, const uint8_t sha[32],
              const char* name, void* ctx) {
    (void)ctx;
    /* 上一包的收尾（end/读回/切槽）如果还没被主循环取走，就地先做完：
     * 否则下面看到 s_open 为真会去 abort 一个"其实已经收全、正在校验"的镜像。 */
    if (s_pending) doFinalize();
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
    /* 传 image_size：让 IDF 一次把这块镜像要用的扇区全擦好。
     *
     * 代价是这一下要 5~10 秒（1.18MB≈288 扇区、1.31MB≈322 扇区），期间 cache 停、
     * WiFi 停摆，HELLO 的 ACK 只能等擦完才发得出去 —— 所以发送端必须肯盲等：
     * 那就是 MAX_HELLO_TRY=80（16 秒）。
     *
     * 也试过反过来（OTA_SIZE_UNKNOWN、每块自己擦一个扇区），能在 100ms 内 ACK，
     * 但每块多 7~10ms 盲区，实测稳定卡在 ~49%（retx=180 = 18帧×10次）超时。
     * 停等协议对"每块写窗口"很敏感，所以还是预擦。 */
    esp_err_t e;
    {
        FlashGuard g;
        e = esp_ota_begin(s_part, imgSize, &s_h);
    }
    s_st.lastRc = (int32_t)e;
    if (e != ESP_OK) { s_st.helloBad++; return false; }

    s_open = true;
    s_written = 0;
    s_imgSize = imgSize;
    s_hdrOk = false;
    s_result = RS_NONE;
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

    /* 协议层已经按 imgSize 校验过帧长，这里再守一道：万一以后换了发送端，
     * 超出声明的字节绝不能悄悄写进槽里（那会让"读回比对"只校验前缀，通过得很假）。 */
    if (off + len > s_imgSize) { s_st.orderBad++; return 5; }

    uint32_t t0 = millis();
    esp_err_t e;
    {
        FlashGuard g;
        e = esp_ota_write(s_h, data, len);
    }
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
    FlashGuard g;                        // 读 1.2MB 全程要 cache
    sha::Sha256 ctx;
    ctx.init();
    static uint8_t buf[4096];            // 4KB 别放栈上：C3 的 loop/WiFi 任务栈都不宽裕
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

// ── "这个镜像会不会把分区表换掉" ───────────────────────
/* 事故原型：MetaPass 2.4.0（2026-12-11 实测）。
 *
 * 它被无线写进 ota_1 后**能正常启动**，启动后按自己的布局把分区表重写掉：
 *   我们的： nvs 0x9000 / otadata 0xE000 / app0 0x20000 / ota_1 0x1A0000 / spiffs 0x320000
 *   它的  ： factory 0x10000 / pool_0 0x180000 / pool_1 0x360000 / cardid / store / otadata 0x7FE000
 * 重写完一复位，bootloader 从 0x10000 找 app —— 那里是空的，而唯一的 app 分区
 * 就是 factory 自己，没有别的槽可退 → bootloader_reset() 无限复位。
 * 屏上只剩背光，串口只有 ROM banner（`rst:0x3` + `Saved PC:0x403cf94c` 每轮相同）。
 * 而 Launcher 的镜像明明还完好地躺在 0x20000，bootloader 根本不看那个地址。
 *
 * 镜像头看不出这件事——它是完全合法的 C3 app（0xE9 / chip_id 5 / 1.07MB）。
 * 但这类固件必然带着它要建的分区名，所以去字符串里认组合：
 *   meta_carve                       切分存储池的入口，正常固件不可能有
 *   pool_0 且 pool_1                 官方布局的一对存储池
 *   cardid 且 storeSha256            官方布局的设备标识 + 分区表校验
 * 18 个社区/自研镜像实测：只有 metapass 命中，其余 17 个全为 0（零误报）。
 *
 * 命中就**不切槽**：设备保持原状，装不上而不是变砖。 */
static bool hasNeedle(const uint8_t* p, uint32_t n, const char* s) {
    const uint32_t k = (uint32_t)strlen(s);
    if (n < k || k == 0) return false;
    const uint8_t c0 = (uint8_t)s[0];
    for (uint32_t i = 0; i + k <= n; i++)
        if (p[i] == c0 && memcmp(p + i, s, k) == 0) return true;
    return false;
}

bool scanPartitionTakeover() {
    FlashGuard g;
    /* 4KB + 16 字节重叠窗口：最长的 needle 是 "storeSha256"（11 字节），
     * 留 15 字节足够跨块边界命中。这块内存必须是 static —— C3 的 WiFi/loop
     * 任务栈都不宽裕（400KB SRAM 还要分给 WiFi 缓冲）。 */
    static uint8_t buf[4096 + 16];
    uint32_t prev = 0, left = s_imgSize, off = 0;
    bool n1 = false, n2a = false, n2b = false, n3a = false, n3b = false;

    while (left) {
        uint32_t take = left > 4096u ? 4096u : left;
        if (esp_partition_read(s_part, off, buf + prev, take) != ESP_OK) return false;
        const uint32_t n = prev + take;
        if (!n1  && hasNeedle(buf, n, "meta_carve"))  n1  = true;
        if (!n2a && hasNeedle(buf, n, "pool_0"))      n2a = true;
        if (!n2b && hasNeedle(buf, n, "pool_1"))      n2b = true;
        if (!n3a && hasNeedle(buf, n, "cardid"))      n3a = true;
        if (!n3b && hasNeedle(buf, n, "storeSha256")) n3b = true;
        if (n1 || (n2a && n2b) || (n3a && n3b)) return true;   // 早退：不必扫完
        prev = n > 15u ? 15u : n;
        memmove(buf, buf + n - prev, prev);
        off += take; left -= take;
    }
    return false;
}

/* 收尾：esp_ota_end → 读回 1.2MB 算 SHA-256 → 切槽 → 回报 → 排重启。
 *
 * ★ 为什么不在 otaFinish() 里做：ACK 是在 onFrame() **返回之后**才发出去的
 * （见 onFrame 里 takeAck 那段），而这一整段重活要 0.5~0.7 秒。发送端每块的
 * 等待预算只有 140ms×10 = 1.4 秒，实测余量不到 0.5 秒 —— 卡一下就报
 * "block timeout / transfer failed"，可设备其实已经收全并切了槽。
 * 所以 otaFinish() 只置标志立刻返回（让 A_DONE 马上飞出去），重活留给主循环。 */
bool doFinalize() {
    if (!s_open) { s_pending = false; return false; }
    s_open = false;
    s_pending = false;
    s_st.lastMs = millis();

    esp_err_t e;
    {
        FlashGuard g;
        e = esp_ota_end(s_h);            // IDF 在这里校验整包结构与校验和
    }
    s_st.lastRc = (int32_t)e;
    if (e != ESP_OK) {
        s_st.aborts++;
        s_part = nullptr;
        s_result = RS_BADSHA;
        sendVerdict(false);
        return false;
    }

    if (!verifyReadback()) {
        s_st.shaBad++;                   // 写坏了：**不切槽**
        s_part = nullptr;
        s_result = RS_BADSHA;
        sendVerdict(false);
        return false;
    }
    s_st.shaOk++;

    /* ★ 校验通过 ≠ 能装。MetaPass 2.4.0 是个完全合法的 C3 app，写进来也
     * 校验得对，但它跑起来之后会重写分区表（见 scanPartitionTakeover 的注释），
     * 让设备重启后只剩背光。这一类必须在切槽之前挡掉 —— 切了就救不回来了。 */
    if (scanPartitionTakeover()) {
        s_st.unsafe++;
        {
            FlashGuard g;                // 擦掉刚写的那份，否则界面会把 ota_1 当成"有固件"
            esp_partition_erase_range(s_part, 0, 4096);
        }
        s_part = nullptr;
        s_result = RS_UNSAFE;
        sendVerdict(false);
        return false;                    // 不设 s_rebootAt：设备停在结果页，旧固件照常跑
    }

    e = esp_ota_set_boot_partition(s_part);
    s_st.lastRc = (int32_t)e;
    if (e != ESP_OK) {
        s_part = nullptr;
        s_result = RS_BADSHA;
        sendVerdict(false);
        return false;
    }
    s_st.done++;
    s_result = RS_VERIFIED;
    /* 记下"刷进去的是哪个文件"，再记一次"待确认"：
     * 两秒后重启进新固件，若它在启动早期把 otadata 指回来（captalk 会），
     * Launcher 下次起来就会把 try 清掉；没报到就累计 bad。 */
    slot::noteInstalled(s_name, s_imgSize);
    slot::markTrying();
    sendVerdict(true);
    s_rebootAt = millis() + 2000;
    s_part = nullptr;
    return true;
}

void otaFinish(bool ok, void* ctx) {
    (void)ctx;
    if (!s_open) return;

    if (!ok) {                           // 中断：abort 很快，就地做完再回 ACK
        esp_ota_abort(s_h);
        s_open = false;
        s_st.aborts++;
        s_part = nullptr;
        s_result = RS_ABORTED;
        sendVerdict(false);              // 中断也要说一声：发送端才不会一直等
        return;
    }
    s_pending = true;                    // 重活交给主循环，A_DONE 立刻发
}

const fwb::Receiver::Sink kSink = {otaBegin, otaWrite, otaFinish, nullptr};

}  // namespace

// ── 对外接口 ───────────────────────────────────────────
void init() {
    if (s_inited) return;
    s_mtx = xSemaphoreCreateRecursiveMutex();
    lockBus();
    s_rx.begin(kSink, 5 /* ESP32-C3 */, 0x180000u /* app0 槽 1.5MB */);
    unlockBus();
    s_inited = true;
}

void arm(uint32_t windowMs) {
    init();
    lockBus();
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
    s_st.unsafe = 0;
    s_result = RS_NONE;
    s_curBlob = 0;
    memset(s_name, 0, sizeof s_name);
    s_rx.begin(kSink, 5, 0x180000u);     // 清掉上一次的残余状态
    unlockBus();
}

void disarm() {
    init();
    lockBus();
    s_pending = false;
    if (s_open) {
        esp_ota_abort(s_h);
        s_open = false;
        s_st.aborts++;
    }
    s_armed = false;
    s_rx.begin(kSink, 5, 0x180000u);
    unlockBus();
}

bool armed() { return s_armed; }

uint32_t rxDone() { return s_rx.nextOff(); }
uint32_t rxTotal() { return s_imgSize; }
const char* rxName() { return s_name[0] ? s_name : ""; }
uint8_t lastResult() { return s_result; }

uint32_t armLeftSec() {
    if (!s_armed) return 0;
    const int32_t left = (int32_t)(s_armUntil - millis());
    return left > 0 ? (uint32_t)(left / 1000) : 0;
}

bool busy() { return s_open || (s_rx.state() == fwb::R_RECV); }
bool inFlash() { return s_inFlash; }

bool onFrame(const uint8_t* d, size_t n, uint32_t nowMs) {
    if (!s_inited) init();
    if (n < 2) return false;
    uint8_t m = d[0];
    if (m != fwb::MAGIC_DATA && m != fwb::MAGIC_ACK && m != fwb::MAGIC_CTRL) return false;

    init();
    lockBus();
    /* 抄下这一包对话的 blobId（HELLO 帧第 2 字节）。Receiver 认识它但不外露，
     * 而回报结论时必须标对包 —— 同组第二台正在发的设备也会听到这一帧。 */
    if (n >= 4 && d[0] == fwb::MAGIC_CTRL && d[1] == fwb::T_HELLO) s_curBlob = d[2];
    bool ack = s_rx.onFrame(d, (uint16_t)n, nowMs);
    if (ack) {
        uint8_t buf[16];
        uint16_t len = 0;
        if (s_rx.takeAck(buf, &len) && len) {
            /* ★ HELLO 的 ACK 必须晚 30ms 再发（2026-12-12 实测定位）。
             *
             * ESP-NOW 是半双工：发送端刚把 HELLO（79B）推进射频，我们收到后
             * 几毫秒就回 ACK —— 两个发送窗口直接撞在一起，ACK 在那次发送里被
             * 吞掉。于是发送端重发 HELLO，我们再立刻回 ACK，再撞……形成
             * 100% 丢包的死循环。实测连发 40 轮 ACK 全是 `sent=1`、对端一次
             * 都没收到，日志上两边都"正常"：
             *     revc: dbg ack blob=AA len=16 st=0 sent=1 up=1   ×40
             *     send: end st=5 blk=0 final=-1 fail=hello timeout
             *
             * 以前能过纯属巧合：那会儿 `esp_ota_begin(part, imgSize)` 会先预擦
             * 5~6 秒，ACK 出来时发送端早已进入两次 HELLO 之间的空闲期，正好收得到。
             * 把预擦改成按块擦（见 otaBegin 的注释）之后 ACK 变快，反而必撞。
             *
             * 只对 HELLO 的 ACK 延迟（blockOff == ACK_HELLO_MARK，位于帧尾 12..16）；
             * 数据块的 ACK 不能延迟 —— 那是停等协议的节奏，延迟直接砍吞吐。 */
            const uint32_t blockOff = (uint32_t)buf[12] | ((uint32_t)buf[13] << 8) |
                                      ((uint32_t)buf[14] << 16) | ((uint32_t)buf[15] << 24);
            if (len >= 16 && blockOff == fwb::ACK_HELLO_MARK) delay(30);
            enow::send(buf, len);
        }
    }
    unlockBus();
    return true;
}

void poll(uint32_t nowMs) {
    /* 收尾重活（esp_ota_end + 读回 1.2MB + 切槽）。放在这里而不是 WiFi 任务的
     * 回调里，是为了让最后一块的 A_DONE 立刻发出去 —— 见 doFinalize() 的注释。 */
    if (s_pending) {
        lockBus();
        doFinalize();
        unlockBus();
    }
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
        lockBus();
        s_armed = false;
        s_pending = false;
        if (s_open) {
            esp_ota_abort(s_h);
            s_open = false;
            s_st.aborts++;
        }
        s_rx.begin(kSink, 5, 0x180000u);
        unlockBus();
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
                  "crc=%u dup=%u bad=%u werr=%u state=%u rx=%u result=%u unsafe=%u\n",
                  s_armed ? 1 : 0, s_name, (unsigned)s_imgSize, (unsigned)s_st.blocks,
                  (unsigned)wrAvg, (unsigned)s_st.wrMax,
                  (unsigned)s_st.shaOk, (unsigned)s_st.shaBad,
                  (unsigned)s_st.hdrBad, (unsigned)s_st.orderBad,
                  (int)s_st.lastRc, (unsigned)s_st.aborts, (unsigned)s_st.done,
                  (unsigned)s_rx.crcBad, (unsigned)s_rx.dropDup,
                  (unsigned)s_rx.dropBad, (unsigned)s_rx.werr,
                  (unsigned)s_rx.state(), (unsigned)s_rx.nextOff(),
                  (unsigned)s_result, (unsigned)s_st.unsafe);
}

}  // namespace fwbsrv
