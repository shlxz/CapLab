// FWB v1 —— 固件块传输旁路协议（两端共用同一份实现）
//
// ⚠ 这份 fwb.h / fwb.cpp **必须两端逐字节一致**：
//   · 发送端  firmware6/ (AP-Flasher, ESP32-S3)
//   · 接收端  firmware5/ (CapTalk Passport, ESP32-C3)
//   任何字段、CRC 多项式、帧内偏移改了都要两边同时改，否则
//   "自己发自己收"在单机测试里全绿、换台设备一个字节都对不上。
//
// 设计要点（详见 docs/AP-Flasher-计划书.md 第 4 节）：
//   · 4KB 块 = flash 扇区粒度，一块写一次，没有读-改-写
//   · 停等：发完一块等 ACK，收到才发下一块
//   · 不丢人才丢帧 —— C3 写 flash 那 30ms 一定丢帧，所以发送端在那段时间本来就闭嘴
//   · 三层校验：帧 crc16 / 块 bitmap / 整包 sha256（sha 由上层比对）
//
// 为什么不用 frag.cpp 那套：那是给"消息"用的（200B 载荷 8 片/圈 + 整圈 ACK），
// 传 1.16MB 要 8000 条消息，ACK 风暴本身就把空口打爆。

#pragma once

#include <stdint.h>
#include <stddef.h>
#include <string.h>

namespace fwb {

// ── 常量 ────────────────────────────────────────────────
constexpr uint8_t  MAGIC_DATA = 0xF7;   // DATA 帧
constexpr uint8_t  MAGIC_ACK  = 0xF8;   // ACK 帧
constexpr uint8_t  MAGIC_CTRL = 0xF9;   // HELLO / BYE

constexpr uint8_t  T_DATA  = 0x01;
constexpr uint8_t  T_ACK   = 0x02;
constexpr uint8_t  T_HELLO = 0x03;
constexpr uint8_t  T_BYE   = 0x04;

constexpr uint16_t FRAME_MAX   = 250;   // ESP-NOW 单帧上限
constexpr uint16_t HDR_DATA    = 12;
constexpr uint16_t DATA_MAX    = FRAME_MAX - HDR_DATA;   // 238
constexpr uint16_t HDR_ACK     = 16;
constexpr uint16_t HDR_HELLO   = 44;
constexpr uint16_t HDR_BYE     = 4;
constexpr uint32_t BLOCK       = 4096;
constexpr uint8_t  FRAMES_PER_BLOCK = 18;  // ceil(4096/238) = 18

// DATA.flags
constexpr uint8_t F_LAST_IN_BLOCK = 0x01;
constexpr uint8_t F_LAST_BLOCK    = 0x02;

// ACK.state
constexpr uint8_t A_OK      = 0x00;   // 继续
constexpr uint8_t A_DONE    = 0x01;   // 整包收完
constexpr uint8_t A_WFAIL   = 0x02;   // flash 写失败
constexpr uint8_t A_REJECT  = 0x03;   // 拒绝（chipId/尺寸/sha 不符）
constexpr uint8_t A_BYE     = 0x04;   // 应答 BYE

// ACK.blockOff 用这个值表示"这一条是对 HELLO 的应答"
constexpr uint32_t ACK_HELLO_MARK = 0xFFFFFFFFu;

// 时序（毫秒）
constexpr uint32_t T_HELLO_RETRY  = 200;   // HELLO 重发间隔
constexpr uint32_t T_BLOCK_RETRY  = 140;   // 整块/缺帧重发超时
constexpr uint32_t T_PARTIAL_ACK  = 55;    // 块内缺帧时接收端主动回部分 ACK 的间隔
/* 接收端等 DATA 的上限。正常节奏里最长的静默是"发送端正等整块 ACK"（<=140ms），
 * 4KB 一读 SD 也就几毫秒，所以 10 秒只可能是对端没了。 */
/* ★ 2026-12-12：改成 25 秒。原来 10 秒是按 1.1MB（CapTalk）定的，
 * 而 `esp_ota_begin(part, imgSize)` 会先把整个镜像区擦掉：
 * 1.31MB（BookReader）要擦 322 个 4KB 扇区 ≈ 8~10 秒，
 * 期间一块 DATA 都收不到 —— 10 秒刚好判死，且是最难查的那种
 * "两边日志都正常但就是失败"。 */
constexpr uint32_t T_RX_STALL     = 25000;
/* ★ 8 次（1.6 秒）在真机上不够，会稳定地报 "hello timeout" 而接收端其实已经
 * 收下 HELLO 了（`fwb img=<文件名>`、`state=2 R_RECV`、`rx=0`）。
 * 根因不是丢帧，是**接收端处理 HELLO 时同步擦 flash**：`sink.begin()` 里
 * `esp_ota_begin()` 要擦 1.1MB（8MB QIO 实测 2~3 秒），这期间 cache 被禁、
 * WiFi 停摆，HELLO 与 ACK 全部听不见。擦完才回 ACK，而发送端早就放弃了。
 * 30 × 200ms = 6 秒，覆盖"最慢的擦除 + 一轮重传"。 */
/* ★ 2026-12-12：30 次（6 秒）对 1.31MB 的镜像仍然不够。
 * 擦除时间与 imgSize 成正比：1.18MB≈5.8s（边缘能过）、1.31MB≈8~10s（必超）。
 * 发送端在这段时间里只能盲等，收不到任何 ACK。
 * 80 × 200ms = 16 秒，覆盖 1.5MB 槽满（1.44MB≈11s）+ 一轮重传。 */
constexpr uint8_t  MAX_HELLO_TRY  = 80;
constexpr uint8_t  MAX_BLOCK_TRY  = 10;

constexpr const char* CTRL_NAME_MAX_NOTE = "nameLen<=64";

// ── CRC16 / CCITT-FALSE（poly 0x1021, init 0xFFFF）──────
uint16_t crc16(const uint8_t* p, size_t n);

// ── 帧构造/解析 ────────────────────────────────────────
struct DataHdr {
    uint8_t  blobId;
    uint8_t  flags;
    uint32_t off;
    uint16_t len;
    uint16_t crc;
};
struct AckFrame {
    uint8_t  blobId;
    uint8_t  state;
    uint32_t nextOff;
    uint32_t bitmap;
    uint32_t blockOff;
};

uint16_t buildData(uint8_t* out, uint8_t blobId, uint8_t flags,
                   uint32_t off, const uint8_t* data, uint16_t len);
uint16_t buildAck(uint8_t* out, const AckFrame& a);
uint16_t buildHello(uint8_t* out, uint8_t blobId, uint8_t seq,
                    uint32_t imgSize, uint16_t chipId,
                    const uint8_t sha[32], const char* name);
uint16_t buildBye(uint8_t* out, uint8_t blobId, uint8_t reason);

// 解析：返回 1 成功 / 0 不是本协议 / -1 坏帧（magic 对但内容非法）
int parseData(const uint8_t* p, uint16_t n, DataHdr* h, const uint8_t** data);
int parseAck(const uint8_t* p, uint16_t n, AckFrame* a);
int parseHello(const uint8_t* p, uint16_t n, uint8_t* blobId, uint8_t* seq,
               uint32_t* imgSize, uint16_t* chipId, uint8_t sha[32],
               const char** name, uint16_t* nameLen);

// 工具
inline uint32_t blockBase(uint32_t off) { return off - (off % BLOCK); }
inline uint32_t blockLenAt(uint32_t base, uint32_t imgSize) {
    return (imgSize - base >= BLOCK) ? BLOCK : (imgSize - base);
}
inline uint8_t framesIn(uint32_t blkLen) {
    return (uint8_t)((blkLen + DATA_MAX - 1) / DATA_MAX);
}

// ── 发送端 ─────────────────────────────────────────────
enum SState : uint8_t {
    S_IDLE = 0, S_HELLO, S_NEED_BLOCK, S_WAIT_ACK, S_DONE, S_FAIL
};

class Sender {
public:
    typedef void (*SendFn)(const uint8_t* p, uint16_t n, void* ctx);

    void begin(SendFn fn, void* ctx, uint8_t blobId, uint32_t imgSize,
               uint16_t chipId, const uint8_t sha[32], const char* name,
               uint32_t nowMs);
    // 主循环调用；负责 HELLO 重发与块超时重发
    void poll(uint32_t nowMs);
    // 收到一帧（可能是 ACK，也可能是别的；非 ACK 直接忽略）
    void onFrame(const uint8_t* p, uint16_t n, uint32_t nowMs);

    bool needBlock() const { return st_ == S_NEED_BLOCK; }
    void loadBlock(const uint8_t* data, uint32_t len, uint32_t nowMs);

    SState  state() const { return st_; }
    uint8_t blobId() const { return blob_; }
    uint32_t nextOff() const { return nextOff_; }
    const char* failReason() const { return fail_; }
    /* 由上层判定的失败（源读不出来：SD 半坏/被拔、裸 flash 地址越界）。
     * 不能让上层自己去改状态 —— 状态机内部还有 deadline_，只能从这里进。 */
    void forceFail(const char* why);

    // 统计（对应 Passport 侧 `fwb` 判据的发送端版本）
    uint32_t framesSent = 0;      // 总帧数（含重发）
    uint32_t frameRetx = 0;       // 重发帧数
    uint32_t blocksDone = 0;      // 已完成块数
    uint32_t blockRetx = 0;       // 整块重来次数
    uint32_t helloTry = 0;

private:
    void sendHello(uint32_t nowMs);
    void sendFrame(uint8_t idx);
    void sendWholeBlock(bool countAsRetx);

    SendFn   fn_ = nullptr;
    void*    ctx_ = nullptr;
    SState   st_ = S_IDLE;
    uint8_t  blob_ = 0;
    uint16_t chip_ = 0;
    uint32_t imgSize_ = 0;
    uint8_t  sha_[32] = {0};
    char     name_[65] = {0};

    uint8_t  blockBuf_[BLOCK];
    uint32_t blockOff_ = 0;
    uint32_t blockLen_ = 0;
    uint8_t  nFrames_ = 0;
    bool     lastBlock_ = false;
    uint32_t sentMask_ = 0;       // 本轮已发过的帧
    uint32_t goodMask_ = 0;       // 对端已确认收到的帧

    uint32_t nextOff_ = 0;        // 已确认连续写到的偏移
    uint32_t deadline_ = 0;
    uint8_t  tries_ = 0;          // 当前块的尝试次数
    uint8_t  helloTries_ = 0;
    const char* fail_ = "";
};

// ── 接收端 ─────────────────────────────────────────────
enum RState : uint8_t {
    R_IDLE = 0, R_HELLO_WAIT, R_RECV, R_DONE, R_FAIL
};

class Receiver {
public:
    struct Sink {
        // 决定要不要收。返回 false → 回 A_REJECT。sha 由上层留着最后对拍。
        bool (*begin)(uint32_t imgSize, uint16_t chipId, const uint8_t sha[32],
                      const char* name, void* ctx);
        // 顺序写一块。返回 0 成功，非 0 失败（调用方应已 esp_ota_abort）
        int  (*write)(uint32_t off, const uint8_t* data, uint32_t len, void* ctx);
        // 收完/失败
        void (*finish)(bool ok, void* ctx);
        void* ctx;
    };

    void begin(Sink sink, uint16_t selfChipId, uint32_t maxImg);
    // 处理一帧。返回 true = 有 ACK 待取（takeAck）
    bool onFrame(const uint8_t* p, uint16_t n, uint32_t nowMs);
    // 块内缺帧超时 → 主动回部分 ACK，让发送端只补缺帧
    bool poll(uint32_t nowMs);
    bool takeAck(uint8_t out[16], uint16_t* outLen);

    RState  state() const { return st_; }
    uint32_t nextOff() const { return writeOff_; }
    const char* failReason() const { return fail_; }
    uint32_t blocksWritten = 0;
    uint32_t crcBad = 0;          // 帧 CRC 错（真位错）
    uint32_t dropDup = 0;         // 重复帧/已写过的块（正常，ACK 丢了会这样）
    uint32_t dropBad = 0;         // 结构非法
    uint32_t werr = 0;            // flash 写失败

private:
    bool ackPending_ = false;
    uint8_t ackBuf_[HDR_ACK] = {0};
    uint16_t ackLen_ = 0;

    Sink     sink_{};
    uint16_t selfChip_ = 0;
    uint32_t maxImg_ = 0;
    RState   st_ = R_IDLE;

    uint8_t  blob_ = 0;
    uint32_t imgSize_ = 0;
    uint16_t chip_ = 0;

    uint8_t  blockBuf_[BLOCK];
    uint32_t blockOff_ = 0;
    uint32_t blockLen_ = 0;
    uint8_t  nFrames_ = 0;
    uint32_t gotMask_ = 0;
    bool     blockOpen_ = false;
    uint32_t partialAckAt_ = 0;

    uint32_t writeOff_ = 0;
    uint16_t blocksTotal_ = 0;    // 1.5MB/4KB = 366 块，uint8 装不下
    uint16_t blocksDone_ = 0;
    /* 停摆判定：发送端中途死掉（断电/重启/被另一台抢）时，接收端不能永远挂在
     * R_RECV —— 那会让 Passport 一直"正在接收"：不画聊天页、不录音，还每 55ms
     * 空发一个部分 ACK。真机踩过：Cardputer 在半路重启，Passport 就这么僵着，
     * 只能断电。给"多久没收到 DATA"定一个上限，超了就作废这次会话。 */
    uint32_t lastDataMs_ = 0;
    const char* fail_ = "";

    void makeAck(uint8_t state, uint32_t blockOff, uint32_t bitmap);
    bool tryCommitBlock(uint32_t nowMs);
    void failSession(const char* why);   // 作废会话：通知 sink 回滚 + 置 R_FAIL
};

}  // namespace fwb
