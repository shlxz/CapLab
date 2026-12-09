// FWB v1 主机双端模拟单测（不烧机）
//
// 为什么要先在这里跑：丢帧、乱序、CRC 错、ACK 丢失这些分支在真机上极难复现，
// 一旦上真机调就是"传一半卡住" + 烧一次固件，一轮十几分钟。
//
// 编译（由 tools/passport_accept_all.py 的 H4 阶段调用，也可手动）：
//   g++ -std=gnu++17 -O1 -I src src/link/fwb.cpp test/test_fwb_host.cpp -o out.exe
//   ./out.exe
//
// 输出末行格式与 H1/H3 一致：`通过 N，失败 M`

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "link/fwb.h"
#include "sha256mini.h"

using namespace fwb;

static int g_pass = 0, g_fail = 0;

#define CHECK(c) do { \
    if (c) { g_pass++; } else { \
        g_fail++; printf("    [FAIL] L%d  %s\n", __LINE__, #c); } } while (0)
#define CHECKM(c, fmt, ...) do { \
    if (c) { g_pass++; } else { \
        g_fail++; printf("    [FAIL] L%d  %s  (" fmt ")\n", __LINE__, #c, __VA_ARGS__); } } while (0)

// ── 确定性伪随机（不用 rand，保证可复现） ──────────────
struct Rng {
    uint32_t s;
    explicit Rng(uint32_t seed = 1) : s(seed ? seed : 1) {}
    uint32_t next() { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s; }
};

// ── 模拟器：发送端 ⇄ 虚拟信道 ⇄ 接收端 ────────────────
struct Sim {
    std::vector<uint8_t> img;
    std::vector<uint8_t> out;          // 接收端重建

    uint32_t now = 0;
    Sender   tx;
    Receiver rx;
    uint8_t  blob = 1;

    struct Pkt { std::vector<uint8_t> d; uint32_t at; };
    std::vector<Pkt> q_tx, q_rx;

    // 注入（0 正常 / 1 丢 / 2 破坏）
    std::function<int(uint32_t off, uint16_t len)> dataAct;
    std::function<bool(uint32_t blockOff, int nth)> ackAct;
    std::function<bool(int nth)> ctrlAct;
    bool reverse = false;         // 同一批内按 off 倒序投递（乱序）
    bool dupEvery = false;        // 每帧发两遍

    // sink 记录
    int  beginCalls = 0;
    bool beginOk = true;
    uint32_t beginSize = 0; uint16_t beginChip = 0;
    uint8_t beginSha[32] = {0};
    std::string beginName;
    int  finishCalls = 0; bool finishOk = false;
    int  writeFailAt = -1;
    int  writeCount = 0;
    bool writeOffBad = false;

    int ackNth = 0, ctrlNth = 0;
    uint32_t maxBatch = 0;

    static bool sBegin(uint32_t imgSize, uint16_t chipId, const uint8_t sha[32],
                       const char* name, void* ctx) {
        Sim* s = (Sim*)ctx;
        s->beginCalls++;
        s->beginSize = imgSize; s->beginChip = chipId;
        if (sha) memcpy(s->beginSha, sha, 32);
        s->beginName = name ? std::string(name) : std::string();
        return s->beginOk;
    }
    static int sWrite(uint32_t off, const uint8_t* d, uint32_t len, void* ctx) {
        Sim* s = (Sim*)ctx;
        if (s->writeFailAt >= 0 && s->writeCount == s->writeFailAt) {
            s->writeCount++;
            return 1;
        }
        if (off != s->out.size()) { s->writeOffBad = true; return 2; }
        s->out.insert(s->out.end(), d, d + len);
        s->writeCount++;
        return 0;
    }
    static void sFinish(bool ok, void* ctx) {
        Sim* s = (Sim*)ctx;
        s->finishCalls++; s->finishOk = ok;
    }
    static void sSend(const uint8_t* p, uint16_t n, void* ctx) {
        Sim* s = (Sim*)ctx;
        s->q_tx.push_back({std::vector<uint8_t>(p, p + n), s->now + 1});
        if (s->dupEvery)
            s->q_tx.push_back({std::vector<uint8_t>(p, p + n), s->now + 1});
    }

    void reset(Sim* self, uint32_t nbytes, uint32_t seed, uint16_t chip, uint8_t blobId) {
        img.assign(nbytes, 0);
        Rng r(seed);
        for (uint32_t i = 0; i < nbytes; i++) img[i] = (uint8_t)(r.next() >> 24);
        out.clear(); q_tx.clear(); q_rx.clear();
        now = 0; ackNth = 0; ctrlNth = 0; writeCount = 0;
        finishCalls = 0; finishOk = false;
        beginCalls = 0; beginOk = true; writeOffBad = false; maxBatch = 0;
        writeFailAt = -1; reverse = false; dupEvery = false;
        dataAct = nullptr; ackAct = nullptr; ctrlAct = nullptr;
        blob = blobId;

        Receiver::Sink sink{sBegin, sWrite, sFinish, self};
        rx.begin(sink, chip, 0x180000);       // app0 槽 1.5MB
        uint8_t sha[32];
        for (int i = 0; i < 32; i++) sha[i] = (uint8_t)(i * 7 + 3);
        tx.begin(sSend, self, blobId, nbytes, chip, sha, "captalk-passport-app.bin", 0);
    }

    void setup(uint32_t nbytes, uint32_t seed = 12345, uint16_t chip = 5) {
        reset(this, nbytes, seed, chip, 1);
    }

    static uint32_t offOf(const std::vector<uint8_t>& d) {
        if (d.size() < 8) return 0;
        return (uint32_t)d[4] | ((uint32_t)d[5] << 8) | ((uint32_t)d[6] << 16) | ((uint32_t)d[7] << 24);
    }

    void flushAck() {
        uint8_t ack[16]; uint16_t an = 0;
        if (!rx.takeAck(ack, &an)) return;
        uint32_t bo = (uint32_t)ack[12] | ((uint32_t)ack[13] << 8) |
                      ((uint32_t)ack[14] << 16) | ((uint32_t)ack[15] << 24);
        int nth = ackNth++;
        if (ackAct && ackAct(bo, nth)) return;
        q_rx.push_back({std::vector<uint8_t>(ack, ack + an), now + 2});
    }

    void toReceiver(const std::vector<uint8_t>& d) {
        std::vector<uint8_t> f = d;
        if (d.size() >= 2 && d[0] == MAGIC_CTRL) {
            int nth = ctrlNth++;
            if (ctrlAct && ctrlAct(nth)) return;
        } else if (d.size() >= 12 && d[0] == MAGIC_DATA && dataAct) {
            int act = dataAct(offOf(d), (uint16_t)(d[8] | (d[9] << 8)));
            if (act == 1) return;
            if (act == 2) f[12] ^= 0x5A;
        }
        if (rx.onFrame(f.data(), (uint16_t)f.size(), now)) flushAck();
    }

    void deliver(std::vector<Pkt>& q, uint32_t t, bool toRx) {
        std::vector<Pkt> due;
        for (auto it = q.begin(); it != q.end();) {
            if (it->at <= t) { due.push_back(*it); it = q.erase(it); }
            else ++it;
        }
        maxBatch = (due.size() > maxBatch) ? (uint32_t)due.size() : maxBatch;
        if (reverse && toRx) {
            std::stable_sort(due.begin(), due.end(), [](const Pkt& a, const Pkt& b) {
                return offOf(a.d) > offOf(b.d);
            });
        }
        for (auto& p : due) {
            if (toRx) toReceiver(p.d);
            else      tx.onFrame(p.d.data(), (uint16_t)p.d.size(), now);
        }
    }

    // 返回 true = 跑到终态
    bool run(uint32_t limitMs = 600000) {
        while (now < limitMs) {
            now++;
            tx.poll(now);
            if (tx.needBlock()) {
                uint32_t off = tx.nextOff();
                if (off < img.size()) {
                    uint32_t len = (img.size() - off > BLOCK) ? BLOCK : (uint32_t)(img.size() - off);
                    tx.loadBlock(img.data() + off, len, now);
                }
            }
            deliver(q_tx, now, true);
            deliver(q_rx, now, false);
            if (rx.poll(now)) flushAck();
            if (tx.state() == S_DONE || tx.state() == S_FAIL) return true;
        }
        return false;
    }
};

static void title(const char* s) { printf("  · %s\n", s); }

// 每块只丢/坏一次的工具：key = 块号*32 + 帧号
static bool once(std::vector<uint8_t>& seen, uint32_t off, uint8_t idx) {
    uint32_t b = off / BLOCK;
    size_t k = (size_t)b * 32 + idx;
    if (k >= seen.size()) seen.resize(k + 8, 0);
    if (seen[k]) return false;
    seen[k] = 1;
    return true;
}

// ══════════════════════════════════════════════════════
int main() {
    printf("FWB v1 主机双端模拟单测\n");

    // ── A. CRC 与编解码 ───────────────────────────────
    title("A1 CRC16/CCITT-FALSE 标准向量");
    CHECKM(crc16((const uint8_t*)"123456789", 9) == 0x29B1, "实得 0x%04X",
           crc16((const uint8_t*)"123456789", 9));
    CHECK(crc16(nullptr, 0) == 0xFFFF);

    title("A2 DATA 帧编解码往返（满载 238B）");
    {
        uint8_t d[238]; for (int i = 0; i < 238; i++) d[i] = (uint8_t)i;
        uint8_t f[FRAME_MAX]; uint16_t n = buildData(f, 7, F_LAST_IN_BLOCK, 0x1234, d, 238);
        CHECK(n == 250);
        DataHdr h; const uint8_t* p;
        CHECK(parseData(f, n, &h, &p) == 1);
        CHECK(h.blobId == 7 && h.off == 0x1234 && h.len == 238 && h.flags == F_LAST_IN_BLOCK);
        CHECK(memcmp(p, d, 238) == 0);
    }

    title("A3 DATA 帧拒绝非法长度");
    {
        uint8_t d[8] = {0};
        uint8_t f[FRAME_MAX];
        CHECK(buildData(f, 1, 0, 0, d, 0) == 0);
        uint16_t n = buildData(f, 1, 0, 0, d, 8);
        CHECK(n == 20);
        f[8] = 0; f[9] = 0;
        DataHdr h; const uint8_t* p;
        CHECK(parseData(f, 20, &h, &p) == -1);
    }

    title("A4 单帧位错被 CRC 抓住（-2，与结构错的 -1 分开）");
    {
        uint8_t d[100]; memset(d, 0xA5, sizeof d);
        uint8_t f[FRAME_MAX]; uint16_t n = buildData(f, 3, 0, 0, d, 100);
        f[50] ^= 0x01;
        DataHdr h; const uint8_t* p;
        int r = parseData(f, n, &h, &p);
        CHECKM(r == -2, "实得 %d", r);
    }

    title("A5 ACK 帧往返");
    {
        AckFrame a; a.blobId = 9; a.state = A_OK; a.nextOff = 0x320000;
        a.bitmap = 0x3FFFF; a.blockOff = 0x1000;
        uint8_t f[16]; uint16_t n = buildAck(f, a);
        CHECK(n == 16);
        AckFrame b;
        CHECK(parseAck(f, n, &b) == 1);
        CHECK(b.blobId == 9 && b.state == A_OK && b.nextOff == 0x320000 &&
              b.bitmap == 0x3FFFF && b.blockOff == 0x1000);
    }

    title("A6 HELLO 往返（含文件名与 sha）");
    {
        uint8_t sha[32]; for (int i = 0; i < 32; i++) sha[i] = (uint8_t)(255 - i);
        uint8_t f[FRAME_MAX];
        uint16_t n = buildHello(f, 5, 2, 1163152, 5, sha, "captalk-passport-0.4.0-app.bin");
        CHECK(n <= FRAME_MAX);
        uint8_t id, seq; uint32_t sz; uint16_t cid; uint8_t s2[32]; const char* nm; uint16_t nl;
        CHECK(parseHello(f, n, &id, &seq, &sz, &cid, s2, &nm, &nl) == 1);
        CHECK(id == 5 && seq == 2 && sz == 1163152 && cid == 5);
        CHECK(memcmp(s2, sha, 32) == 0);
        CHECK(nl == strlen("captalk-passport-0.4.0-app.bin"));
        CHECK(strncmp(nm, "captalk-passport", 16) == 0);
    }

    title("A8 流式 SHA-256 标准向量（读回校验用）");
    {
        uint8_t d[32];
        auto hex = [](const uint8_t* h) {
            static char s[65];
            for (int i = 0; i < 32; i++) sprintf(s + i * 2, "%02x", h[i]);
            return std::string(s);
        };
        sha::hash((const uint8_t*)"", 0, d);
        CHECKM(hex(d) == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
               "%s", hex(d).c_str());
        sha::hash((const uint8_t*)"abc", 3, d);
        CHECKM(hex(d) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
               "%s", hex(d).c_str());
        {
            const char* v = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
            sha::hash((const uint8_t*)v, strlen(v), d);
            CHECKM(hex(d) == "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1",
                   "%s", hex(d).c_str());
        }
        // 分片喂（每 7 字节一次）必须与一次性相同
        {
            std::vector<uint8_t> big(100000);
            for (size_t i = 0; i < big.size(); i++) big[i] = (uint8_t)(i * 31 + 7);
            uint8_t once[32], piece[32];
            sha::hash(big.data(), big.size(), once);
            sha::Sha256 c; c.init();
            for (size_t i = 0; i < big.size(); i += 7)
                c.update(big.data() + i, (big.size() - i >= 7) ? 7 : (big.size() - i));
            c.final(piece);
            CHECK(memcmp(once, piece, 32) == 0);
        }
        // 恰好 55/56/64/65 字节的边界（padding 分支最容易写错）
        {
            uint8_t a[65], b[65], c1[65], d1[65];
            memset(a, 'x', 65);
            for (int n : {55, 56, 63, 64, 65}) {
                sha::hash(a, n, b);
                sha::Sha256 cc; cc.init(); cc.update(a, n); cc.final(c1);
                CHECK(memcmp(b, c1, 32) == 0);
            }
            (void)d1;
        }
    }

    title("A7 块/帧算术");
    CHECK(framesIn(4096) == 18);
    CHECK(framesIn(238) == 1);
    CHECK(framesIn(237) == 1);
    CHECK(framesIn(239) == 2);
    CHECK(framesIn(1) == 1);
    CHECK(blockBase(0) == 0 && blockBase(4095) == 0 && blockBase(4096) == 4096);
    CHECK(blockLenAt(0, 10000) == 4096);
    CHECK(blockLenAt(8192, 10000) == 1808);

    // ── B. 干净链路整包传输 ───────────────────────────
    title("B1 单块镜像（4096B）一次成功");
    {
        Sim s; s.setup(4096);
        CHECK(s.run());
        CHECK(s.tx.state() == S_DONE);
        CHECK(s.rx.state() == R_DONE);
        CHECK(s.out.size() == 4096);
        CHECK(memcmp(s.out.data(), s.img.data(), 4096) == 0);
        CHECK(s.writeCount == 1);
        CHECK(s.finishCalls == 1 && s.finishOk);
        CHECK(s.beginCalls == 1 && s.beginSize == 4096 && s.beginChip == 5);
        CHECK(s.beginName == "captalk-passport-app.bin");
        CHECK(s.writeOffBad == false);
    }

    title("B2 末块不满一块（4095B）");
    {
        Sim s; s.setup(4095);
        CHECK(s.run());
        CHECK(s.tx.state() == S_DONE && s.rx.state() == R_DONE);
        CHECK(s.out.size() == 4095 && memcmp(s.out.data(), s.img.data(), 4095) == 0);
        CHECK(s.writeCount == 1);
    }

    title("B3 四块（12345B）字节级一致");
    {
        Sim s; s.setup(12345);
        CHECK(s.run());
        CHECK(s.tx.state() == S_DONE);
        CHECK(s.writeCount == 4);
        CHECK(s.out.size() == 12345);
        CHECK(s.out == s.img);
        CHECK(s.tx.blocksDone == 4);
        CHECK(s.rx.blocksWritten == 4);
    }

    title("B4 单字节镜像");
    {
        Sim s; s.setup(1);
        CHECK(s.run());
        CHECK(s.tx.state() == S_DONE && s.out.size() == 1 && s.out[0] == s.img[0]);
    }

    title("B5 真实尺寸 1,163,152B 整包（284 块）");
    {
        Sim s; s.setup(1163152, 0xBEEF);
        CHECK(s.run(600000));
        CHECKM(s.tx.state() == S_DONE, "st=%d fail=%s", (int)s.tx.state(), s.tx.failReason());
        CHECK(s.rx.state() == R_DONE);
        CHECK(s.out.size() == 1163152);
        CHECK(s.out == s.img);
        CHECK(s.tx.blocksDone == 284);
        CHECK(s.rx.blocksWritten == 284);
        CHECK(s.out.size() == (size_t)s.rx.nextOff());
        printf("     284 块：发 %u 帧 / 重发 %u 帧 / 整块重来 %u 次 / 虚拟耗时 %ums\n",
               s.tx.framesSent, s.tx.frameRetx, s.tx.blockRetx, s.now);
    }

    // ── C. 丢帧 / 重传 ────────────────────────────────
    title("C1 丢掉 block0 第 5 帧一次 → 只补那 1 帧");
    {
        Sim s; s.setup(12345);
        std::vector<uint8_t> seen;
        s.dataAct = [&](uint32_t off, uint16_t) {
            uint32_t idx = (off % BLOCK) / DATA_MAX;
            if (off < BLOCK && idx == 4 && once(seen, off, (uint8_t)idx)) return 1;
            return 0;
        };
        CHECK(s.run());
        CHECK(s.tx.state() == S_DONE);
        CHECK(s.out == s.img);
        CHECKM(s.tx.frameRetx >= 1, "frameRetx=%u", s.tx.frameRetx);
        CHECKM(s.tx.frameRetx <= 2, "只该补 1 帧，实得 %u", s.tx.frameRetx);
    }

    title("C2 每块丢最后一帧一次 → 部分 ACK + bitmap 补齐");
    {
        Sim s; s.setup(20000);
        std::vector<uint8_t> seen;
        s.dataAct = [&](uint32_t off, uint16_t) {
            uint32_t idx = (off % BLOCK) / DATA_MAX;
            if (idx == 17 && once(seen, off, (uint8_t)idx)) return 1;
            return 0;
        };
        CHECK(s.run());
        CHECK(s.tx.state() == S_DONE);
        CHECK(s.out == s.img);
        printf("     重发 %u 帧，块重来 %u 次\n", s.tx.frameRetx, s.tx.blockRetx);
    }

    title("C3 每块丢 5 帧（位置固定，各丢一次）");
    {
        Sim s; s.setup(20000);
        std::vector<uint8_t> seen;
        s.dataAct = [&](uint32_t off, uint16_t) {
            uint32_t idx = (off % BLOCK) / DATA_MAX;
            if ((idx == 1 || idx == 4 || idx == 7 || idx == 11 || idx == 15) &&
                once(seen, off, (uint8_t)idx)) return 1;
            return 0;
        };
        CHECK(s.run());
        CHECK(s.tx.state() == S_DONE);
        CHECK(s.out == s.img);
        CHECKM(s.tx.frameRetx >= 5, "frameRetx=%u", s.tx.frameRetx);
    }

    title("C4 整块 2 全丢一次（18 帧）→ 超时整块重发");
    {
        Sim s; s.setup(20000);
        int left = FRAMES_PER_BLOCK;
        s.dataAct = [&](uint32_t off, uint16_t) {
            if (off >= 8192 && off < 12288 && left > 0) { left--; return 1; }
            return 0;
        };
        CHECK(s.run());
        CHECK(s.tx.state() == S_DONE);
        CHECK(s.out == s.img);
        CHECKM(s.tx.blockRetx >= 1, "blockRetx=%u", s.tx.blockRetx);
    }

    title("C5 丢 1 个 ACK 一次");
    {
        Sim s; s.setup(12345);
        s.ackAct = [&](uint32_t, int n) { return n == 3; };
        CHECK(s.run());
        CHECK(s.tx.state() == S_DONE);
        CHECK(s.out == s.img);
    }

    title("C6 连续丢 3 个 ACK");
    {
        Sim s; s.setup(12345);
        s.ackAct = [&](uint32_t, int n) { return n >= 2 && n <= 4; };
        CHECK(s.run());
        CHECK(s.tx.state() == S_DONE);
        CHECK(s.out == s.img);
    }

    title("C7 每块丢 2 帧 + 每 4 个 ACK 丢 1 个（复合故障）");
    {
        Sim s; s.setup(30000);
        std::vector<uint8_t> seen;
        s.dataAct = [&](uint32_t off, uint16_t) {
            uint32_t idx = (off % BLOCK) / DATA_MAX;
            if ((idx == 2 || idx == 9) && once(seen, off, (uint8_t)idx)) return 1;
            return 0;
        };
        s.ackAct = [&](uint32_t, int n) { return (n % 4) == 3; };
        CHECK(s.run());
        CHECK(s.tx.state() == S_DONE);
        CHECK(s.out == s.img);
    }

    // ── D. 乱序 / 重复 / 位错 ─────────────────────────
    title("D1 块内完全倒序投递");
    {
        Sim s; s.setup(12345);
        s.reverse = true;
        CHECK(s.run());
        CHECK(s.tx.state() == S_DONE);
        CHECK(s.out == s.img);
    }

    title("D2 每帧都重复发一遍");
    {
        Sim s; s.setup(20000);
        s.dupEvery = true;
        CHECK(s.run());
        CHECK(s.tx.state() == S_DONE);
        CHECK(s.out == s.img);
        CHECKM(s.rx.dropDup > 0, "dropDup=%u", s.rx.dropDup);
    }

    title("D3 每块第 4 帧位错一次 → crcBad 涨且能补回");
    {
        Sim s; s.setup(20000);
        std::vector<uint8_t> seen;
        s.dataAct = [&](uint32_t off, uint16_t) {
            uint32_t idx = (off % BLOCK) / DATA_MAX;
            if (idx == 3 && once(seen, off, (uint8_t)idx)) return 2;
            return 0;
        };
        CHECK(s.run());
        CHECK(s.tx.state() == S_DONE);
        CHECK(s.out == s.img);
        CHECKM(s.rx.crcBad >= 4, "crcBad=%u", s.rx.crcBad);
    }

    title("D4 位错与丢帧混着来（前 8 块各 1 错 1 丢）");
    {
        Sim s; s.setup(60000);
        int ci = 0, di = 0;
        s.dataAct = [&](uint32_t off, uint16_t) {
            uint32_t idx = (off % BLOCK) / DATA_MAX;
            if (idx == 6 && ci < 8) { ci++; return 2; }
            if (idx == 12 && di < 8) { di++; return 1; }
            return 0;
        };
        CHECK(s.run());
        CHECK(s.tx.state() == S_DONE);
        CHECK(s.out == s.img);
        CHECK(s.rx.crcBad >= 8);
    }

    // ── E. 拒绝与失败路径 ─────────────────────────────
    title("E1 chipId 不符（把 S3 的包发给 C3）→ 立刻拒绝");
    {
        Sim s; s.setup(12345);
        Receiver::Sink sink{Sim::sBegin, Sim::sWrite, Sim::sFinish, &s};
        s.rx.begin(sink, 9, 0x180000);        // 接收端自称 ESP32-S3
        s.run(5000);
        CHECKM(s.tx.state() == S_FAIL, "tx st=%d", (int)s.tx.state());
        CHECKM(strstr(s.tx.failReason(), "reject") != nullptr, "fail=%s", s.tx.failReason());
        CHECK(s.out.empty());
        CHECK(s.beginCalls == 0);
    }

    title("E2 镜像超过槽容量 → 拒绝，一字节不写");
    {
        Sim s; s.setup(0x180000 + 1);
        s.run(5000);
        CHECK(s.tx.state() == S_FAIL);
        CHECK(s.out.empty());
    }

    title("E3 接收端拒绝（sink.begin 返回 false）");
    {
        Sim s; s.setup(12345);
        s.beginOk = false;
        s.run(5000);
        CHECK(s.tx.state() == S_FAIL);
        CHECK(s.out.empty());
        CHECKM(s.beginCalls >= 1, "beginCalls=%d", s.beginCalls);
    }

    title("E4 第 3 块写失败 → werr=1、finish(false)、发送端停");
    {
        Sim s; s.setup(30000);
        s.writeFailAt = 2;
        s.run(20000);
        CHECK(s.rx.werr == 1);
        CHECK(s.rx.state() == R_FAIL);
        CHECK(s.finishCalls == 1 && !s.finishOk);
        CHECKM(s.tx.state() == S_FAIL, "tx st=%d", (int)s.tx.state());
        CHECK(s.out.size() == 8192);
    }

    title("E5 100% 丢帧 → 有限时间内失败，不无限重传");
    {
        Sim s; s.setup(20000);
        s.dataAct = [](uint32_t, uint16_t) { return 1; };
        CHECK(s.run(120000));
        CHECKM(s.tx.state() == S_FAIL, "tx st=%d", (int)s.tx.state());
        CHECKM(s.tx.blockRetx <= MAX_BLOCK_TRY + 2, "blockRetx=%u", s.tx.blockRetx);
    }

    title("E6 HELLO 全丢 → 重试用尽后失败，接收端不动");
    {
        Sim s; s.setup(1000);
        s.ctrlAct = [](int) { return true; };
        CHECK(s.run(60000));
        CHECK(s.tx.state() == S_FAIL);
        CHECKM(strstr(s.tx.failReason(), "hello") != nullptr, "fail=%s", s.tx.failReason());
        CHECK(s.beginCalls == 0);
    }

    title("E7 HELLO 丢 2 个后成功");
    {
        Sim s; s.setup(12345);
        s.ctrlAct = [](int n) { return n < 2; };
        CHECK(s.run());
        CHECK(s.tx.state() == S_DONE);
        CHECK(s.out == s.img);
        CHECKM(s.tx.helloTry >= 3, "helloTry=%u", s.tx.helloTry);
    }

    // ── F. 协议防御 ───────────────────────────────────
    title("F1 未 HELLO 先来 DATA → 丢弃，不写 flash");
    {
        Sim s;
        Receiver::Sink sink{Sim::sBegin, Sim::sWrite, Sim::sFinish, &s};
        s.rx.begin(sink, 5, 0x180000);
        uint8_t d[100] = {0};
        uint8_t f[FRAME_MAX];
        uint16_t n = buildData(f, 1, 0, 0, d, 100);
        s.rx.onFrame(f, n, 0);
        CHECK(s.out.empty());
        CHECK(s.rx.dropBad == 1);
    }

    title("F2 块号不连续（未写 block0 就来 block2）→ 丢弃");
    {
        Sim s;
        Receiver::Sink sink{Sim::sBegin, Sim::sWrite, Sim::sFinish, &s};
        s.rx.begin(sink, 5, 0x180000);
        uint8_t sha[32] = {0};
        uint8_t f[FRAME_MAX];
        uint16_t hn = buildHello(f, 1, 0, 30000, 5, sha, "p.bin");
        s.rx.onFrame(f, hn, 0);
        uint8_t ab[16]; uint16_t an = 0;
        s.rx.takeAck(ab, &an);
        uint8_t d[100]; memset(d, 1, sizeof d);
        uint16_t n = buildData(f, 1, 0, 8192, d, 100);
        s.rx.onFrame(f, n, 10);
        CHECK(s.out.empty());
        CHECK(s.rx.dropBad >= 1);
    }

    title("F3 blobId 不符的帧被忽略");
    {
        Sim s; s.setup(4096);
        s.run(2);
        uint8_t d[100]; memset(d, 2, sizeof d);
        uint8_t f[FRAME_MAX];
        uint16_t n = buildData(f, (uint8_t)(s.blob + 5), 0, 0, d, 100);
        s.rx.onFrame(f, n, s.now);
        CHECK(s.out.empty());
    }

    title("F4 过期 ACK（blockOff 对不上）不影响发送端");
    {
        Sim s; s.setup(200000);
        s.run(40);
        SState before = s.tx.state();
        AckFrame a; a.blobId = s.blob; a.state = A_OK;
        a.nextOff = 0; a.bitmap = 0xFFFFFFFF; a.blockOff = 0xFFFF0000;
        uint8_t f[16]; uint16_t n = buildAck(f, a);
        s.tx.onFrame(f, n, s.now);
        CHECK(s.tx.state() == before);
    }

    title("F5 重复的 HELLO 只重发 ACK，不重复 begin()");
    {
        Sim s; s.setup(12345);
        s.run(1);
        CHECK(s.beginCalls == 1);
        uint8_t sha[32] = {0};
        uint8_t f[FRAME_MAX];
        uint16_t n = buildHello(f, s.blob, 5, 12345, 5, sha, "x.bin");
        s.rx.onFrame(f, n, s.now);
        CHECK(s.beginCalls == 1);
    }

    title("F6 DONE 之后重复的 DATA 仍回 A_DONE（末 ACK 丢了）");
    {
        Sim s; s.setup(4096);
        CHECK(s.run());
        CHECK(s.rx.state() == R_DONE);
        uint8_t d[DATA_MAX]; memset(d, 9, sizeof d);
        uint8_t f[FRAME_MAX];
        uint16_t n = buildData(f, s.blob, F_LAST_BLOCK | F_LAST_IN_BLOCK, 4046, d, 50);
        CHECK(s.rx.onFrame(f, n, s.now));
        uint8_t ab[16]; uint16_t an = 0;
        CHECK(s.rx.takeAck(ab, &an));
        AckFrame a; parseAck(ab, an, &a);
        CHECK(a.state == A_DONE);
        CHECK(s.out.size() == 4096);
    }

    title("F7 停等：任何时刻空口上不超过一块的帧");
    {
        Sim s; s.setup(30000);
        uint32_t maxDelta = 0, prev = 0;
        while (s.now < 200000 && s.tx.state() != S_FAIL && s.tx.state() != S_DONE) {
            s.now++;
            s.tx.poll(s.now);
            if (s.tx.needBlock()) {
                uint32_t off = s.tx.nextOff();
                uint32_t len = (s.img.size() - off > BLOCK) ? BLOCK : (uint32_t)(s.img.size() - off);
                s.tx.loadBlock(s.img.data() + off, len, s.now);
            }
            uint32_t d = s.tx.framesSent - prev;
            prev = s.tx.framesSent;
            if (d > maxDelta) maxDelta = d;
            // 只往接收端投，不投 ACK：看发送端会不会自己狂发
            s.deliver(s.q_tx, s.now, true);
        }
        CHECKM(maxDelta <= FRAMES_PER_BLOCK, "一次最多 %u 帧", maxDelta);
    }

    title("F8 imgSize=0 直接失败，不发 HELLO");
    {
        Sim s;
        uint8_t sha[32] = {0};
        Sender z; z.begin(Sim::sSend, &s, 9, 0, 5, sha, "z.bin", 0);
        CHECK(z.state() == S_FAIL);
        CHECK(s.q_tx.empty());
    }

    title("F9 loadBlock 在非 NEED_BLOCK 状态被拒绝");
    {
        Sim s; s.setup(12345);
        CHECK(s.tx.state() == S_HELLO);
        uint8_t b[BLOCK]; memset(b, 0, sizeof b);
        uint32_t before = s.tx.framesSent;
        s.tx.loadBlock(b, 100, s.now);
        CHECK(s.tx.framesSent == before);
    }

    title("F10 两次连续传输（不同 blobId）互不干扰");
    {
        Sim s; s.setup(9000, 77);
        CHECK(s.run());
        CHECK(s.tx.state() == S_DONE);
        size_t firstLen = s.out.size();

        s.img.resize(5000);
        s.out.clear(); s.q_tx.clear(); s.q_rx.clear(); s.now = 0;
        s.writeCount = 0; s.beginCalls = 0; s.finishCalls = 0;
        Receiver::Sink sink{Sim::sBegin, Sim::sWrite, Sim::sFinish, &s};
        s.rx.begin(sink, 5, 0x180000);
        uint8_t sha[32]; memset(sha, 0x11, 32);
        s.tx.begin(Sim::sSend, &s, (uint8_t)(s.blob + 1), 5000, 5, sha, "b.bin", 0);
        CHECK(s.run());
        CHECK(s.tx.state() == S_DONE);
        CHECK(s.out.size() == 5000);
        CHECK(s.out.size() != firstLen);
        CHECK(memcmp(s.out.data(), s.img.data(), 5000) == 0);
    }

    title("F11 ACK bitmap 语义：缺帧位置精确");
    {
        Sim s;
        Receiver::Sink sink{Sim::sBegin, Sim::sWrite, Sim::sFinish, &s};
        s.rx.begin(sink, 5, 0x180000);
        uint8_t sha[32] = {0};
        uint8_t f[FRAME_MAX];
        uint16_t hn = buildHello(f, 1, 0, 4096, 5, sha, "p.bin");
        s.rx.onFrame(f, hn, 0);
        uint8_t ab[16]; uint16_t an = 0;
        s.rx.takeAck(ab, &an);
        uint8_t d[DATA_MAX]; memset(d, 3, sizeof d);
        uint16_t n = buildData(f, 1, 0, 0, d, DATA_MAX);
        s.rx.onFrame(f, n, 10);
        CHECK(s.rx.poll(10 + T_PARTIAL_ACK + 1));
        CHECK(s.rx.takeAck(ab, &an));
        AckFrame a; parseAck(ab, an, &a);
        CHECK(a.state == A_OK);
        CHECKM(a.bitmap == 0x1, "bitmap=0x%X", a.bitmap);
        CHECK(a.blockOff == 0);
        CHECK(a.nextOff == 0);
    }

    title("F12 写偏移严格顺序（乱序写=数据错位）");
    {
        Sim s; s.setup(30000);
        s.reverse = true;
        CHECK(s.run());
        CHECK(!s.writeOffBad);
        CHECK(s.out == s.img);
    }

    title("F13 尾部被截断的镜像（比 HELLO 声称的短）→ 不能算成功");
    {
        Sim s; s.setup(12345);
        s.img.resize(9000);          // 源数据短了，但 HELLO 仍说 12345
        CHECK(s.run(20000));
        CHECKM(s.tx.state() != S_DONE || s.out.size() != 12345,
               "tx st=%d out=%zu", (int)s.tx.state(), s.out.size());
    }

    title("F14 发送端半路消失 → 接收端 T_RX_STALL 后作废会话（不能永远挂在 R_RECV）");
    {
        Sim s; s.setup(20000);          // 5 块，跑到一半就不投了
        Receiver::Sink sink{Sim::sBegin, Sim::sWrite, Sim::sFinish, &s};
        s.rx.begin(sink, 5, 0x180000);
        uint8_t sha[32] = {0};
        uint8_t f[FRAME_MAX];
        uint16_t hn = buildHello(f, 1, 0, 20000, 5, sha, "stall.bin");
        s.rx.onFrame(f, hn, 1000);
        CHECK(s.rx.state() == R_RECV);

        // 投一块完整的，再投半块（模拟写 flash 中途对端断电）
        uint8_t blk[BLOCK]; memset(blk, 0x5A, sizeof blk);
        for (int i = 0; i < FRAMES_PER_BLOCK; i++) {
            uint16_t n = buildData(f, 1, 0, (uint32_t)i * DATA_MAX, blk + i * DATA_MAX, DATA_MAX);
            s.rx.onFrame(f, n, 2000);
        }
        uint16_t n2 = buildData(f, 1, 0, BLOCK, blk, DATA_MAX);
        s.rx.onFrame(f, n2, 3000);
        CHECK(s.beginCalls == 1);
        CHECK(s.finishCalls == 0);

        // 停摆未到上限：还在收，什么都不能动（此时 poll 照常回部分 ACK，返回 true 是对的）
        s.rx.poll(3000 + T_RX_STALL - 1);
        CHECK(s.rx.state() == R_RECV);
        CHECK(s.finishCalls == 0);

        // 越过上限：作废会话 + 回调 finish(false)
        s.rx.poll(3000 + T_RX_STALL + 1);
        CHECKM(s.rx.state() == R_FAIL, "st=%d", (int)s.rx.state());
        CHECK(s.finishCalls == 1);
        CHECK(!s.finishOk);
        CHECKM(std::string(s.rx.failReason()).find("stall") != std::string::npos,
               "fail=%s", s.rx.failReason());
        // 作废后不能再空发部分 ACK
        CHECK(!s.rx.poll(3000 + T_RX_STALL + 2 * T_PARTIAL_ACK));

        // 重来一次必须还能收（同一台设备不重启）
        Receiver::Sink sink2{Sim::sBegin, Sim::sWrite, Sim::sFinish, &s};
        s.rx.begin(sink2, 5, 0x180000);
        s.out.clear(); s.q_tx.clear(); s.q_rx.clear();
        s.beginCalls = 0; s.finishCalls = 0;
        s.img.resize(9000);
        s.now = 0;
        s.tx.begin(Sim::sSend, &s, 2, 9000, 5, sha, "again.bin", 0);
        CHECK(s.run(40000));
        CHECK(s.tx.state() == S_DONE);
        CHECK(s.out.size() == 9000);
    }

    printf("\n通过 %d，失败 %d\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
