// FWB v1 实现 —— 见 fwb.h 顶部说明（两端必须逐字节一致）
#include "fwb.h"

namespace fwb {

// ── CRC16 / CCITT-FALSE ────────────────────────────────
// 不用查表：全程 1.2MB 也只算 ~10M 次位移，80MHz 下 100ms 量级，可忽略。
uint16_t crc16(const uint8_t* p, size_t n) {
    uint16_t c = 0xFFFF;
    for (size_t i = 0; i < n; i++) {
        c ^= (uint16_t)p[i] << 8;
        for (int b = 0; b < 8; b++)
            c = (c & 0x8000) ? (uint16_t)((c << 1) ^ 0x1021) : (uint16_t)(c << 1);
    }
    return c;
}

static inline uint32_t validMask(uint8_t n) {
    return (n >= 32) ? 0xFFFFFFFFu : ((1u << n) - 1u);
}
static inline uint16_t rd16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static inline uint32_t rd32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline void wr16(uint8_t* p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static inline void wr32(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

// ── 帧构造 ─────────────────────────────────────────────
uint16_t buildData(uint8_t* out, uint8_t blobId, uint8_t flags,
                   uint32_t off, const uint8_t* data, uint16_t len) {
    // len==0 也拒：零长 DATA 帧没有任何意义，放行只会在接收端变成"结构错"，
    // 让它在这里就建不出来更能暴露调用方的 bug。
    if (len == 0 || len > DATA_MAX) return 0;
    out[0] = MAGIC_DATA;
    out[1] = T_DATA;
    out[2] = blobId;
    out[3] = flags;
    wr32(out + 4, off);
    wr16(out + 8, len);
    wr16(out + 10, crc16(data, len));
    memcpy(out + HDR_DATA, data, len);
    return (uint16_t)(HDR_DATA + len);
}

uint16_t buildAck(uint8_t* out, const AckFrame& a) {
    out[0] = MAGIC_ACK;
    out[1] = T_ACK;
    out[2] = a.blobId;
    out[3] = a.state;
    wr32(out + 4, a.nextOff);
    wr32(out + 8, a.bitmap);
    wr32(out + 12, a.blockOff);
    return HDR_ACK;
}

uint16_t buildHello(uint8_t* out, uint8_t blobId, uint8_t seq,
                    uint32_t imgSize, uint16_t chipId,
                    const uint8_t sha[32], const char* name) {
    uint16_t nl = 0;
    if (name) { while (name[nl] && nl < 64) nl++; }
    out[0] = MAGIC_CTRL;
    out[1] = T_HELLO;
    out[2] = blobId;
    out[3] = seq;
    wr32(out + 4, imgSize);
    wr16(out + 8, chipId);
    out[10] = (uint8_t)nl;
    out[11] = 0;
    if (sha) memcpy(out + 12, sha, 32); else memset(out + 12, 0, 32);
    if (nl) memcpy(out + HDR_HELLO, name, nl);
    // ★ 必须补 NUL：接收端拿到的只是一个指针，`std::string(name)` / strcpy 一律
    //   越过 nameLen 继续读。少了这个字节，帧缓冲恰好后面有 0 时一切正常，
    //   换个内存布局就读到垃圾（主机单测真的因此挂过一次）。
    out[HDR_HELLO + nl] = 0;
    return (uint16_t)(HDR_HELLO + nl + 1);
}

uint16_t buildBye(uint8_t* out, uint8_t blobId, uint8_t reason) {
    out[0] = MAGIC_CTRL;
    out[1] = T_BYE;
    out[2] = blobId;
    out[3] = reason;
    return HDR_BYE;
}

// ── 帧解析 ─────────────────────────────────────────────
// 返回 1 成功 / 0 不是本协议（安静忽略）/ -1 结构非法 / -2 CRC 错
int parseData(const uint8_t* p, uint16_t n, DataHdr* h, const uint8_t** data) {
    if (n < HDR_DATA || p[0] != MAGIC_DATA || p[1] != T_DATA) return 0;
    uint16_t len = rd16(p + 8);
    if (len == 0 || len > DATA_MAX) return -1;
    if (n != (uint16_t)(HDR_DATA + len)) return -1;
    h->blobId = p[2];
    h->flags  = p[3];
    h->off    = rd32(p + 4);
    h->len    = len;
    h->crc    = rd16(p + 10);
    *data = p + HDR_DATA;
    if (crc16(*data, len) != h->crc) return -2;
    return 1;
}

int parseAck(const uint8_t* p, uint16_t n, AckFrame* a) {
    if (n < HDR_ACK || p[0] != MAGIC_ACK || p[1] != T_ACK) return 0;
    a->blobId   = p[2];
    a->state    = p[3];
    a->nextOff  = rd32(p + 4);
    a->bitmap   = rd32(p + 8);
    a->blockOff = rd32(p + 12);
    return 1;
}

int parseHello(const uint8_t* p, uint16_t n, uint8_t* blobId, uint8_t* seq,
               uint32_t* imgSize, uint16_t* chipId, uint8_t sha[32],
               const char** name, uint16_t* nameLen) {
    if (n < HDR_HELLO || p[0] != MAGIC_CTRL || p[1] != T_HELLO) return 0;
    uint8_t nl = p[10];
    if (nl > 64) return -1;
    if (n != (uint16_t)(HDR_HELLO + nl + 1)) return -1;
    if (p[HDR_HELLO + nl] != 0) return -1;      // 必须带着 NUL 来
    *blobId  = p[2];
    *seq     = p[3];
    *imgSize = rd32(p + 4);
    *chipId  = rd16(p + 8);
    memcpy(sha, p + 12, 32);
    *name    = (const char*)(p + HDR_HELLO);
    *nameLen = nl;
    return 1;
}

// ── 发送端 ─────────────────────────────────────────────
void Sender::begin(SendFn fn, void* ctx, uint8_t blobId, uint32_t imgSize,
                   uint16_t chipId, const uint8_t sha[32], const char* name,
                   uint32_t nowMs) {
    fn_ = fn; ctx_ = ctx;
    blob_ = blobId; imgSize_ = imgSize; chip_ = chipId;
    if (sha) memcpy(sha_, sha, 32); else memset(sha_, 0, 32);
    memset(name_, 0, sizeof(name_));
    if (name) { strncpy(name_, name, 64); }

    st_ = S_HELLO;
    nextOff_ = 0;
    blockOff_ = 0; blockLen_ = 0; nFrames_ = 0;
    lastBlock_ = false; sentMask_ = 0; goodMask_ = 0;
    tries_ = 0; helloTries_ = 0; helloTry = 0;
    framesSent = frameRetx = blocksDone = blockRetx = 0;
    fail_ = "";

    if (imgSize_ == 0) { st_ = S_FAIL; fail_ = "empty image"; return; }
    sendHello(nowMs);
}

void Sender::sendHello(uint32_t nowMs) {
    uint8_t buf[FRAME_MAX];
    uint16_t n = buildHello(buf, blob_, helloTries_, imgSize_, chip_, sha_, name_);
    if (fn_) fn_(buf, n, ctx_);
    helloTries_++; helloTry = helloTries_;
    deadline_ = nowMs + T_HELLO_RETRY;
    if (helloTries_ > MAX_HELLO_TRY) { st_ = S_FAIL; fail_ = "hello timeout"; }
}

void Sender::sendFrame(uint8_t idx) {
    uint32_t off = blockOff_ + (uint32_t)idx * DATA_MAX;
    uint32_t rem = blockLen_ - (uint32_t)idx * DATA_MAX;
    uint16_t len = (rem > DATA_MAX) ? DATA_MAX : (uint16_t)rem;
    uint8_t flags = 0;
    if (idx == (uint8_t)(nFrames_ - 1)) {
        flags |= F_LAST_IN_BLOCK;
        if (lastBlock_) flags |= F_LAST_BLOCK;
    }
    if (sentMask_ & (1u << idx)) frameRetx++;
    uint8_t buf[FRAME_MAX];
    uint16_t n = buildData(buf, blob_, flags, off, blockBuf_ + idx * DATA_MAX, len);
    if (fn_) fn_(buf, n, ctx_);
    framesSent++;
    sentMask_ |= (1u << idx);
}

void Sender::sendWholeBlock(bool countRetx) {
    if (countRetx) blockRetx++;
    uint32_t vm = validMask(nFrames_);
    for (uint8_t i = 0; i < nFrames_; i++)
        if (!((goodMask_ >> i) & 1u)) sendFrame(i);
    (void)vm;
}

void Sender::forceFail(const char* why) {
    if (st_ == S_DONE || st_ == S_FAIL) return;   // 已有结论就不覆盖
    st_ = S_FAIL;
    fail_ = why;
}

void Sender::loadBlock(const uint8_t* data, uint32_t len, uint32_t nowMs) {
    if (st_ != S_NEED_BLOCK) return;
    if (len == 0 || len > BLOCK) { st_ = S_FAIL; fail_ = "bad block len"; return; }
    blockOff_ = nextOff_;
    blockLen_ = len;
    memcpy(blockBuf_, data, len);
    nFrames_ = framesIn(len);
    lastBlock_ = (blockOff_ + len >= imgSize_);
    sentMask_ = 0; goodMask_ = 0; tries_ = 0;
    st_ = S_WAIT_ACK;
    sendWholeBlock(false);
    deadline_ = nowMs + T_BLOCK_RETRY;
}

void Sender::onFrame(const uint8_t* p, uint16_t n, uint32_t nowMs) {
    AckFrame a;
    if (parseAck(p, n, &a) != 1) return;
    if (a.blobId != blob_) return;                 // 串台：别的传输的 ACK

    if (st_ == S_HELLO) {
        if (a.blockOff != ACK_HELLO_MARK) return;
        if (a.state == A_REJECT) { st_ = S_FAIL; fail_ = "receiver rejected"; return; }
        nextOff_ = 0;
        st_ = S_NEED_BLOCK;
        return;
    }
    if (st_ != S_WAIT_ACK) return;
    if (a.blockOff != blockOff_) return;           // 过期 ACK（上一块的），丢掉

    if (a.state == A_WFAIL)  { st_ = S_FAIL; fail_ = "flash write fail"; return; }
    if (a.state == A_REJECT) { st_ = S_FAIL; fail_ = "rejected"; return; }

    uint32_t vm = validMask(nFrames_);
    goodMask_ |= (a.bitmap & vm);

    if (goodMask_ == vm) {
        blocksDone++;
        nextOff_ = blockOff_ + blockLen_;
        if (a.state == A_DONE || lastBlock_ || nextOff_ >= imgSize_) {
            st_ = S_DONE;
        } else {
            st_ = S_NEED_BLOCK;
        }
        return;
    }

    // 还缺帧 → 只补缺的那几帧
    tries_++;
    if (tries_ > MAX_BLOCK_TRY) { st_ = S_FAIL; fail_ = "block retry limit"; return; }
    sendWholeBlock(true);
    deadline_ = nowMs + T_BLOCK_RETRY;
}

void Sender::poll(uint32_t nowMs) {
    if (st_ == S_HELLO) {
        if ((int32_t)(nowMs - deadline_) < 0) return;
        if (helloTries_ >= MAX_HELLO_TRY) { st_ = S_FAIL; fail_ = "hello timeout"; return; }
        sendHello(nowMs);
        return;
    }
    if (st_ != S_WAIT_ACK) return;
    if ((int32_t)(nowMs - deadline_) < 0) return;
    tries_++;
    if (tries_ > MAX_BLOCK_TRY) { st_ = S_FAIL; fail_ = "block timeout"; return; }
    sendWholeBlock(true);
    deadline_ = nowMs + T_BLOCK_RETRY;
}

// ── 接收端 ─────────────────────────────────────────────
void Receiver::begin(Sink sink, uint16_t selfChipId, uint32_t maxImg) {
    sink_ = sink;
    selfChip_ = selfChipId;
    maxImg_ = maxImg;
    st_ = R_IDLE;
    blob_ = 0; imgSize_ = 0; chip_ = 0;
    writeOff_ = 0; blocksTotal_ = 0; blocksDone_ = 0;
    blockOpen_ = false; gotMask_ = 0;
    ackPending_ = false; ackLen_ = 0;
    lastDataMs_ = 0;
    fail_ = "";
    blocksWritten = 0; crcBad = 0; dropDup = 0; dropBad = 0; werr = 0;
}

/* 作废当前会话（对端消失/窗口到期）。必须回调 sink.finish(false)，
 * 否则上层（esp_ota）的句柄一直开着，下一次 begin() 还得靠它自己兜底。 */
void Receiver::failSession(const char* why) {
    if (sink_.finish) sink_.finish(false, sink_.ctx);
    st_ = R_FAIL;
    fail_ = why;
    blockOpen_ = false;
    gotMask_ = 0;
    ackPending_ = false;
    ackLen_ = 0;
}

void Receiver::makeAck(uint8_t state, uint32_t blockOff, uint32_t bitmap) {
    AckFrame a;
    a.blobId = blob_;
    a.state = state;
    a.nextOff = writeOff_;
    a.bitmap = bitmap;
    a.blockOff = blockOff;
    ackLen_ = buildAck(ackBuf_, a);
    ackPending_ = true;
}

bool Receiver::takeAck(uint8_t out[16], uint16_t* outLen) {
    if (!ackPending_) return false;
    memcpy(out, ackBuf_, ackLen_);
    if (outLen) *outLen = ackLen_;
    ackPending_ = false;
    return true;
}

bool Receiver::tryCommitBlock(uint32_t nowMs) {
    (void)nowMs;
    uint32_t base = blockOff_;
    uint32_t len = blockLen_;
    uint32_t bm = gotMask_;
    int rc = sink_.write ? sink_.write(base, blockBuf_, len, sink_.ctx) : -1;
    if (rc != 0) {
        werr++;
        st_ = R_FAIL; fail_ = "write fail";
        makeAck(A_WFAIL, base, bm);
        if (sink_.finish) sink_.finish(false, sink_.ctx);
        return false;
    }
    writeOff_ += len;
    blocksWritten++;
    blocksDone_++;
    blockOpen_ = false;
    if (writeOff_ >= imgSize_) {
        st_ = R_DONE;
        makeAck(A_DONE, base, bm);
        if (sink_.finish) sink_.finish(true, sink_.ctx);
    } else {
        makeAck(A_OK, base, bm);
    }
    return true;
}

bool Receiver::onFrame(const uint8_t* p, uint16_t n, uint32_t nowMs) {
    if (n < 2) return false;

    // ---- HELLO ----
    if (p[0] == MAGIC_CTRL && p[1] == T_HELLO) {
        uint8_t blobId, seq; uint32_t imgSize; uint16_t cid;
        uint8_t sha[32]; const char* name; uint16_t nl;
        if (parseHello(p, n, &blobId, &seq, &imgSize, &cid, sha, &name, &nl) != 1) {
            dropBad++;
            return false;
        }
        // 同一个传输重复的 HELLO（我方 ACK 丢了）→ 只重发 ACK，绝不重复 begin()
        if (st_ == R_RECV && blobId == blob_ && writeOff_ == 0 && imgSize == imgSize_) {
            makeAck(A_OK, ACK_HELLO_MARK, 0xFFFFFFFFu);
            return true;
        }
        if (imgSize == 0 || imgSize > maxImg_) {
            blob_ = blobId;
            st_ = R_FAIL; fail_ = "image too large";
            makeAck(A_REJECT, ACK_HELLO_MARK, 0);
            return true;
        }
        if (cid != selfChip_) {
            blob_ = blobId;
            st_ = R_FAIL; fail_ = "chip id mismatch";
            makeAck(A_REJECT, ACK_HELLO_MARK, 0);
            return true;
        }
        if (sink_.begin && !sink_.begin(imgSize, cid, sha, name, sink_.ctx)) {
            blob_ = blobId;
            st_ = R_FAIL; fail_ = "sink refused";
            makeAck(A_REJECT, ACK_HELLO_MARK, 0);
            return true;
        }
        blob_ = blobId;
        imgSize_ = imgSize;
        chip_ = cid;
        writeOff_ = 0;
        blocksDone_ = 0;
        blocksTotal_ = (uint16_t)((imgSize_ + BLOCK - 1) / BLOCK);
        blockOpen_ = false;
        gotMask_ = 0;
        lastDataMs_ = nowMs ? nowMs : 1;   // 停摆计时从 HELLO 开始算
        st_ = R_RECV;
        makeAck(A_OK, ACK_HELLO_MARK, 0xFFFFFFFFu);
        return true;
    }

    // ---- DONE 之后重复的 DATA（最后一个 ACK 丢了）----
    if (st_ == R_DONE) {
        DataHdr h; const uint8_t* d;
        int r = parseData(p, n, &h, &d);
        if (r == 1 && h.blobId == blob_) {
            uint32_t base = blockBase(h.off);
            makeAck(A_DONE, base, validMask(framesIn(blockLenAt(base, imgSize_))));
            return true;
        }
        return false;
    }

    if (p[0] != MAGIC_DATA || p[1] != T_DATA) return false;
    if (st_ != R_RECV) { dropBad++; return false; }

    DataHdr h; const uint8_t* d;
    int r = parseData(p, n, &h, &d);
    if (r == -2) { crcBad++; return false; }     // 真位错
    if (r != 1)  { dropBad++; return false; }
    if (h.blobId != blob_) return false;
    if (h.off >= imgSize_) { dropBad++; return false; }
    // 任何一帧合协议的 DATA 都证明发送端还活着（哪怕它是重发的旧块）
    lastDataMs_ = nowMs ? nowMs : 1;

    // 已经写过的块（ACK 丢了，发送端在重发）
    uint32_t base = blockBase(h.off);
    if (base + blockLenAt(base, imgSize_) <= writeOff_) {
        dropDup++;
        makeAck(A_OK, base, validMask(framesIn(blockLenAt(base, imgSize_))));
        return true;
    }

    // 开新块
    if (!blockOpen_ || base != blockOff_) {
        if (base != writeOff_) {                 // 停等协议下不该出现，静默丢弃
            dropBad++;
            return false;
        }
        blockOff_ = base;
        blockLen_ = blockLenAt(base, imgSize_);
        nFrames_ = framesIn(blockLen_);
        gotMask_ = 0;
        blockOpen_ = true;
        partialAckAt_ = nowMs + T_PARTIAL_ACK;
    }

    uint32_t idx = (h.off - blockOff_) / DATA_MAX;
    if (h.off != blockOff_ + idx * DATA_MAX || idx >= nFrames_) { dropBad++; return false; }
    uint32_t rem = blockLen_ - idx * DATA_MAX;
    uint16_t want = (rem > DATA_MAX) ? DATA_MAX : (uint16_t)rem;
    if (h.len != want) { dropBad++; return false; }

    if (gotMask_ & (1u << idx)) dropDup++;
    memcpy(blockBuf_ + idx * DATA_MAX, d, h.len);
    gotMask_ |= (1u << idx);

    if (gotMask_ == validMask(nFrames_)) {
        tryCommitBlock(nowMs);
        return true;
    }
    return false;
}

bool Receiver::poll(uint32_t nowMs) {
    if (st_ != R_RECV) return false;
    /* ★ 停摆判定必须在"要不要回部分 ACK"之前：对端没了还在回 ACK 是纯浪费空口，
     *   而且 R_RECV 挂着 = 上层 busy() = 聊天页不画、不录音，只能断电才能出来。 */
    if (lastDataMs_ && (int32_t)(nowMs - lastDataMs_) > (int32_t)T_RX_STALL) {
        failSession("rx stall: sender gone");
        return false;
    }
    if (!blockOpen_) return false;
    if ((int32_t)(nowMs - partialAckAt_) < 0) return false;
    makeAck(A_OK, blockOff_, gotMask_);
    partialAckAt_ = nowMs + T_PARTIAL_ACK;
    return true;
}

}  // namespace fwb
