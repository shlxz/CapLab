/* CapTalk 主机自检（不需要板子）
 *
 *   1. 协议四条测试向量 —— 跟 captalk-py/test_proto.py 解出同样的字节
 *   2. 分片/位图ACK/重传 —— 用一个会丢包的假传输跑完整流程
 *   3. 中继 —— TTL 递减、防环
 *
 * 编译（在 firmware4/ 下）：
 *   g++ -std=gnu++17 -O1 -I src test/test_proto_host.cpp src/proto.cpp \
 *       src/link/frag.cpp -o test_host.exe && ./test_host.exe
 */
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <deque>
#include <vector>
#include <string>

#include "../src/proto.h"
#include "../src/link/frag.h"

static int g_pass = 0, g_fail = 0;

static void check(const char* name, bool ok, const char* detail = nullptr) {
  if (ok) {
    g_pass++;
    printf("  [ok]   %s\n", name);
  } else {
    g_fail++;
    printf("  [FAIL] %s", name);
    if (detail && *detail) printf("   -> %s", detail);
    printf("\n");
  }
}

static std::string hex(const uint8_t* d, size_t n) {
  std::string s;
  char b[4];
  for (size_t i = 0; i < n; i++) {
    snprintf(b, sizeof b, "%02X", d[i]);
    if (i) s += ' ';
    s += b;
  }
  return s;
}

static std::vector<uint8_t> fromHex(const char* s) {
  std::vector<uint8_t> v;
  int hi = -1;
  for (const char* p = s; *p; p++) {
    int x = -1;
    if (*p >= '0' && *p <= '9') x = *p - '0';
    else if (*p >= 'A' && *p <= 'F') x = *p - 'A' + 10;
    else if (*p >= 'a' && *p <= 'f') x = *p - 'a' + 10;
    else continue;
    if (hi < 0) hi = x;
    else { v.push_back((uint8_t)((hi << 4) | x)); hi = -1; }
  }
  return v;
}

// ================================================================ 1. 协议向量
static void testVectors() {
  printf("\n=== 1. 协议测试向量（须与 Python 实现完全一致）===\n");

  // ---- 用例 1：BEACON
  {
    auto v = fromHex("CB 00 12 19 34 12 AB 01 01 0B 0F 07 00 0C 07 43 61 70 54 61 6C 6B");
    proto::Frame f;
    bool ok = proto::parse(v.data(), v.size(), f);
    check("1 解析成功", ok);
    check("1 长度=22", v.size() == 22);
    check("1 type=BEACON", f.type == proto::T_BEACON);
    check("1 TTL=3", f.ttl() == 3);
    check("1 组播", f.bcast());
    check("1 src=0x1234", f.src == 0x1234);
    check("1 group=427(十进制，不是BCD)", f.group == 427);
    check("1 devType=1(Cardputer)", f.devType == 1);
    check("1 capFlags=0x0B", f.capFlags == 0x0B);
    check("1 maxVoiceSec=15", f.maxVoiceSec == 15);
    check("1 codecs=0x07", f.codecs == 0x07);
    check("1 maxBody=3072", f.maxBody == 3072);
    check("1 nameLen=7", f.nameLen == 7);
    check("1 name=CapTalk", std::string((const char*)f.name, f.nameLen) == "CapTalk");

    uint8_t out[64];
    size_t n = proto::packBeacon(out, sizeof out, 0x1234, 427, 1, 0x0B, 15, 0x07,
                                 3072, "CapTalk", 7);
    check("1 pack 往返一致", n == v.size() && memcmp(out, v.data(), n) == 0,
          hex(out, n).c_str());
  }

  // ---- 用例 1b：BEACON 昵称（对端靠它显示名字而不是 447F）----
  {
    uint8_t out[64];
    size_t n = proto::packBeacon(out, sizeof out, 0x447F, 555, 1, 0x07, 3, 0x01,
                                 3072, "LEZI", 4);
    proto::Frame f;
    check("1b 带昵称可解析", proto::parse(out, n, f));
    check("1b nameLen=4", f.nameLen == 4);
    check("1b name=LEZI", std::string((const char*)f.name, f.nameLen) == "LEZI");
    check("1b maxVoiceSec 跟随本机设置", f.maxVoiceSec == 3);
    check("1b group=555", f.group == 555);

    // 空昵称：不带 name 字节，总长应当正好是 BEACON_HDR
    size_t n0 = proto::packBeacon(out, sizeof out, 0x447F, 555, 1, 0x07, 3, 0x01,
                                  3072, "", 0);
    check("1b 空昵称总长=BEACON_HDR", n0 == proto::BEACON_HDR,
          std::to_string((unsigned)n0).c_str());
    proto::Frame f0;
    check("1b 空昵称可解析且 nameLen=0",
          proto::parse(out, n0, f0) && f0.nameLen == 0);
  }

  // ---- 用例 2：DATA 首片
  {
    auto v = fromHex("CB 00 10 1A 34 12 AB 01 07 00 34 12 00 00 01 00 01 05 68 65 6C 6C 6F");
    proto::Frame f;
    bool ok = proto::parse(v.data(), v.size(), f);
    check("2 解析成功", ok);
    check("2 长度=23", v.size() == 23);
    check("2 type=DATA", f.type == proto::T_DATA);
    check("2 TTL=3", f.ttl() == 3);
    check("2 单播（0x1A 无组播位）", !f.bcast());
    check("2 需ACK（0x1A 的 bit1）", f.needAck());
    check("2 msgId=0x12340007", f.msgId == 0x12340007u);
    check("2 msgId 高16位=srcId", (f.msgId >> 16) == f.src);
    check("2 fragIdx=0", f.fragIdx == 0);
    check("2 fragTotal=1", f.fragTotal == 1);
    check("2 kind=TEXT", f.kind == proto::K_TEXT);
    check("2 bodyLen=5", f.bodyLen == 5);
    check("2 body=hello", std::string((const char*)f.body, f.bodyLen) == "hello");

    uint8_t out[proto::MAX_FRAME];
    size_t n = proto::packData(out, sizeof out, 0x1234, 427, 0x12340007, 0, 1,
                               proto::K_TEXT, (const uint8_t*)"hello", 5);
    check("2 pack 往返一致", n == v.size() && memcmp(out, v.data(), n) == 0,
          hex(out, n).c_str());
  }

  // ---- 用例 3：ACK 全收到（1 片）
  {
    auto v = fromHex("CB 00 11 00 34 12 AB 01 07 00 34 12 00 00 01 01");
    proto::Frame f;
    bool ok = proto::parse(v.data(), v.size(), f);
    check("3 解析成功", ok);
    check("3 长度=16", v.size() == 16);
    check("3 type=ACK", f.type == proto::T_ACK);
    check("3 TTL=0（不转发）", f.ttl() == 0);
    check("3 msgId 一致", f.msgId == 0x12340007u);
    check("3 ackBase=0", f.ackBase == 0);
    check("3 bitmapLen=1", f.bitmapLen == 1);
    check("3 bitmap=0x01（1片全收，不是0xFF）", f.bitmap[0] == 0x01);

    uint8_t bm = 0x01;
    uint8_t out[64];
    size_t n = proto::packAck(out, sizeof out, 0x1234, 427, 0x12340007, 0, &bm, 1);
    check("3 pack 往返一致", n == v.size() && memcmp(out, v.data(), n) == 0,
          hex(out, n).c_str());
  }

  // ---- 用例 4：中继 TTL 减 1
  {
    auto v = fromHex("CB 00 10 1A 34 12 AB 01 07 00 34 12 00 00 01 00 01 05 68 65 6C 6C 6F");
    auto r = v;
    bool ok = proto::relay(r.data(), r.size());
    check("4 可转发", ok);
    check("4 flags 0x1A -> 0x12", r[3] == 0x12);
    check("4 TTL=2", proto::ttlOf(r[3]) == 2);
    check("4 其余字节不动", r[0] == v[0] && r[2] == v[2] && r[4] == v[4] &&
                            r[17] == v[17] && r.size() == v.size());

    // TTL 到 0 必须只收不转
    auto z = fromHex("CB 00 10 02 34 12 AB 01 07 00 34 12 00 00 01 00 01 05 68 65 6C 6C 6F");
    check("4 TTL=0 不转发", proto::relay(z.data(), z.size()) == false);
  }

  // ---- 边界：垃圾输入不许崩
  {
    proto::Frame f;
    uint8_t junk1[3] = {0xCB, 0x00, 0x10};
    check("边界 太短 -> false", proto::parse(junk1, sizeof junk1, f) == false);
    uint8_t junk2[8] = {0x00, 0x00, 0x10, 0x1A, 0, 0, 0, 0};
    check("边界 magic 错 -> false", proto::parse(junk2, sizeof junk2, f) == false);
    uint8_t junk3[9] = {0xCB, 0x01, 0x10, 0x1A, 0, 0, 0, 0, 0};
    check("边界 版本过高 -> false（优雅失败）", proto::parse(junk3, sizeof junk3, f) == false);
    // DATA 声明 bodyLen=200 但只有 1 字节
    uint8_t junk4[19] = {0xCB, 0x00, 0x10, 0x1A, 0x34, 0x12, 0xAB, 0x01,
                         7, 0, 0x34, 0x12, 0, 0, 1, 0, 1, 200, 'x'};
    check("边界 body 被截断 -> false", proto::parse(junk4, sizeof junk4, f) == false);
  }
}

// ================================================================ 2. 模拟链路
struct Sim {
  std::deque<std::vector<uint8_t>> q;
  int      loss = 0;          // 千分比
  uint32_t r = 0x9E3779B9;
  uint32_t sent = 0, dropped = 0, delivered = 0;

  uint32_t rnd() {
    r ^= r << 13; r ^= r >> 17; r ^= r << 5;
    return r;
  }
};

static bool simTx(const uint8_t* d, size_t n, bool /*bcast*/, void* user) {
  Sim* s = (Sim*)user;
  s->sent++;
  if ((int)(s->rnd() % 1000) < s->loss) { s->dropped++; return true; }
  s->q.emplace_back(d, d + n);
  return true;
}

static bool simDeliver(Sim& s, frag::Link& to, uint32_t now) {
  bool any = false;
  while (!s.q.empty()) {
    auto& v = s.q.front();
    to.onFrame(v.data(), v.size(), now);
    s.q.pop_front();
    s.delivered++;
    any = true;
  }
  return any;
}

struct Bench {
  bool     got = false;
  uint32_t msgId = 0;
  uint16_t src = 0;
  uint8_t  kind = 0;
  std::vector<uint8_t> data;
};

static void benchMsg(uint32_t msgId, uint16_t src, uint8_t kind,
                     const uint8_t* data, size_t n, void* user) {
  Bench* b = (Bench*)user;
  b->got = true;
  b->msgId = msgId;
  b->src = src;
  b->kind = kind;
  b->data.assign(data, data + n);
}

/* 一个"设备"在测试里的上下文：出口（模拟链路）+ 入口（收到的消息）。
 * init() 只收一个 user 指针，所以两者必须挂在同一个对象上——
 * 真实固件里也是同一个 App 对象，没有区别。 */
struct Peer {
  Sim   sim;
  Bench bench;
};

static bool peerTx(const uint8_t* d, size_t n, bool bcast, void* user) {
  return simTx(d, n, bcast, &((Peer*)user)->sim);
}

static void peerMsg(uint32_t msgId, uint16_t src, uint8_t kind,
                    const uint8_t* data, size_t n, void* user) {
  benchMsg(msgId, src, kind, data, n, &((Peer*)user)->bench);
}

/* 跑一条消息的完整往返。返回是否成功、以及收发统计。 */
struct OneRun {
  bool ok = false;
  bool contentOk = false;
  uint32_t rounds = 0;
  uint32_t txFrags = 0, ackSent = 0, delivered = 0;
};

static OneRun runOne(size_t bytes, int lossPermille, uint32_t seed, bool verbose = false) {
  OneRun res;
  Peer pa, pb;
  pa.sim.loss = pb.sim.loss = lossPermille;
  pa.sim.r = seed; pb.sim.r = seed ^ 0x5A5A5A5A;

  frag::Link a, b;
  a.init(peerTx, nullptr, &pa, 0x1234, 427);
  b.init(peerTx, peerMsg, &pb, 0x5678, 427);

  // 造数据：不是全 0，免得"看内容一致"没意义
  std::vector<uint8_t> src(bytes);
  for (size_t i = 0; i < bytes; i++) src[i] = (uint8_t)(i * 31 + 7);

  int r = a.send(proto::K_TEXT, src.data(), src.size(), 10000);
  if (r < 0) return res;

  // 从 10000 起跑：真机 millis() 早就不是 0 了。
  // 从 0 起跑会掩盖 "lastAck 初值为 0 导致立刻发部分 ACK" 这类 bug。
  for (uint32_t t = 10000; t < 30000; t++) {
    a.tick(t);
    b.tick(t);
    simDeliver(pa.sim, b, t);   // A 发 → B 收
    simDeliver(pb.sim, a, t);   // B 回 ACK → A 收
    if (pb.bench.got && !a.busy()) break;
  }

  res.ok = pb.bench.got && !a.busy();
  res.contentOk = pb.bench.got && pb.bench.data.size() == src.size() &&
                  memcmp(pb.bench.data.data(), src.data(), src.size()) == 0;
  res.rounds = a.stats().retries + 1;
  res.txFrags = a.stats().txFrags;
  res.ackSent = b.stats().ackSent;
  res.delivered = pa.sim.delivered + pb.sim.delivered;

  if (verbose) {
    printf("    发送 %u 片（含重传），投递 %u 帧，回 ACK %u，轮数 %u\n",
           (unsigned)res.txFrags, (unsigned)res.delivered,
           (unsigned)res.ackSent, (unsigned)res.rounds);
  }
  return res;
}

static void testFrag() {
  printf("\n=== 2. 分片 / 位图ACK / 重传（无损链路）===\n");
  {
    auto r = runOne(200, 0, 1, true);
    check("单帧消息 收齐", r.ok);
    check("单帧消息 内容一致", r.contentOk);
    check("单帧只发 1 片", r.txFrags == 1);
    check("回 1 个 ACK", r.ackSent >= 1);
  }
  {
    auto r = runOne(1000, 0, 2, true);
    check("5 片消息 收齐", r.ok);
    check("5 片消息 内容一致", r.contentOk);
    check("5 片只发 5 次（无重传）", r.txFrags == 5);
    check("只有 1 轮", r.rounds == 1);
  }
  {
    auto r = runOne(8000, 0, 3, true);
    check("40 片（最大量程）收齐", r.ok);
    check("40 片 内容一致", r.contentOk);
    check("40 片无重传", r.txFrags == 40);
  }

  printf("\n=== 3. 丢包重传（模拟 15%% 丢包）===\n");
  {
    // 40% 丢包才容易触发多轮，用来验证"补缺片"这条路真的走了
    auto r = runOne(2000, 400, 0xC0FFEE, true);
    check("10 片 @40%% 丢包 收齐", r.ok);
    check("10 片 @40%% 丢包 内容一致", r.contentOk);
    check("确实触发了重传", r.txFrags > 10);
    check("重传只补缺片（不是整条重发）", r.txFrags < 50);
  }

  // 200 轮不同种子：统计成功率
  printf("\n=== 4. 200 轮随机丢包统计（40 片，15%% 丢包，5 轮上限）===\n");
  int ok = 0, content = 0;
  uint32_t maxRounds = 0;
  for (uint32_t s = 1; s <= 200; s++) {
    auto r = runOne(8000, 150, s * 2654435761u);
    if (r.ok) ok++;
    if (r.contentOk) content++;
    if (r.rounds > maxRounds) maxRounds = r.rounds;
  }
  printf("    成功 %d/200，内容一致 %d/200，最多用了 %u 轮\n", ok, content, (unsigned)maxRounds);
  char buf[96];
  snprintf(buf, sizeof buf, "%d/200", ok);
  check("40 片 @15%% 丢包 成功率 >= 98%%", ok >= 196, buf);
  check("40 片 @15%% 丢包 内容全部一致", content == ok);
  check("轮数不超过 5", maxRounds <= 5);

  printf("\n=== 5. 去重（重传造成的重复片不能重复上屏）===\n");
  {
    // 手动构造：同一条消息的 1 片发三遍
    Peer p;
    frag::Link rx;
    rx.init(peerTx, peerMsg, &p, 0x5678, 427);

    uint8_t body[5] = {'h', 'e', 'l', 'l', 'o'};
    uint8_t fr[proto::MAX_FRAME];
    size_t n = proto::packData(fr, sizeof fr, 0x1234, 427, 0x12340009, 0, 1,
                               proto::K_TEXT, body, 5);
    rx.onFrame(fr, n, 0);
    rx.onFrame(fr, n, 10);      // 同一片再来
    rx.onFrame(fr, n, 20);      // 再来
    check("只上屏 1 次", rx.stats().rxMsgs == 1);
    check("重复被记 dupMsgs/dupFrags", rx.stats().dupMsgs >= 1 || rx.stats().dupFrags >= 2);
    check("收到的内容正确", p.bench.got && p.bench.data.size() == 5 &&
                            memcmp(p.bench.data.data(), body, 5) == 0);
  }

  printf("\n=== 6. 组号过滤 ===\n");
  {
    Peer p;
    frag::Link rx;
    rx.init(peerTx, peerMsg, &p, 0x5678, 427);
    uint8_t body[2] = {'x', 'y'};
    uint8_t fr[proto::MAX_FRAME];
    size_t n = proto::packData(fr, sizeof fr, 0x1234, 999, 0x12340001, 0, 1,
                               proto::K_TEXT, body, 2);
    rx.onFrame(fr, n, 0);
    check("别的组号被丢弃", !p.bench.got && rx.stats().dropped == 1);
  }
}

// ================================================================ 7. 中继（三台）
static void testRelay() {
  printf("\n=== 7. 中继：A -- B -- C，B 转发一次，回路帧不再转 ===\n");

  Peer pa, pb, pc, pd;
  frag::Link a, b, c, d;
  a.init(peerTx, nullptr, &pa, 0xAAAA, 427);
  b.init(peerTx, peerMsg, &pb, 0xBBBB, 427);
  c.init(peerTx, peerMsg, &pc, 0xCCCC, 427);
  d.init(peerTx, nullptr, &pd, 0xDDDD, 427);

  uint8_t body[3] = {'h', 'i', '!'};
  a.send(proto::K_TEXT, body, 3, 0);

  // A 发出的帧 → B
  simDeliver(pa.sim, b, 0);
  check("B 收到并上屏", pb.bench.got);
  check("B 转发了 1 帧", b.stats().relayed == 1);

  // B 的出口里应该有：转发帧（TTL=2）+ 给 A 的 ACK
  bool ttlOk = false;
  size_t dataIdx = SIZE_MAX;
  for (size_t i = 0; i < pb.sim.q.size(); i++) {
    auto& v = pb.sim.q[i];
    if (v.size() > 3 && v[0] == proto::MAGIC && v[2] == proto::T_DATA &&
        proto::ttlOf(v[3]) == 2) {
      ttlOk = true;
      dataIdx = i;
    }
  }
  check("转发帧 TTL=3 -> 2", ttlOk);
  check("B 也回了 ACK", b.stats().ackSent >= 1);

  // 转发帧 → C（先把 DATA 挑出来投给 C）
  printf("    B 出口：%u 帧，DATA 下标 %u\n", (unsigned)pb.sim.q.size(),
         (unsigned)dataIdx);
  if (dataIdx != SIZE_MAX) {
    auto v = pb.sim.q[dataIdx];
    c.onFrame(v.data(), v.size(), 1);
  }
  check("C 收到并上屏", pc.bench.got);
  check("C 转发 1 次（TTL 2 -> 1）", c.stats().relayed == 1);

  // C 的转发帧再喂回 B：msgId 已见过 → 必须拦住，否则无限绕圈
  bool fed = false;
  for (auto& v : pc.sim.q) {
    if (v.size() > 3 && v[2] == proto::T_DATA) {
      uint32_t before = b.stats().relayed;
      b.onFrame(v.data(), v.size(), 2);
      fed = true;
      check("回路帧被去重拦住，B 不再转发", b.stats().relayed == before);
      break;
    }
  }
  check("C 确实转出了帧", fed);

  // TTL=0：收到但不转发
  uint8_t fr[proto::MAX_FRAME];
  size_t n0 = proto::packData(fr, sizeof fr, 0xAAAA, 427, 0xAAAA0002, 0, 1,
                              proto::K_TEXT, body, 3, 0, true);
  d.onFrame(fr, n0, 3);
  // d 没有收消息的回调（msgFn=nullptr），所以只能看 rxMsgs 和 relayed
  check("TTL=0 收到了但没转发", d.stats().rxMsgs == 1 && d.stats().relayed == 0);

  // 自己发的帧不转发（组播、TTL>0）
  size_t n1 = proto::packData(fr, sizeof fr, 0xDDDD, 427, 0xDDDD0003, 0, 1,
                              proto::K_TEXT, body, 3, 3, true);
  uint32_t r0 = d.stats().relayed;
  d.onFrame(fr, n1, 4);
  check("自己发的帧不转发", d.stats().relayed == r0);
}

// ================================================================ 8. 边界
static void testFragEdges() {
  printf("\n=== 8. 分片层边界 ===\n");
  {
    Peer p;
    frag::Link l;
    check("init 成功", l.init(peerTx, nullptr, &p, 0x1234, 427));
    check("空消息被拒", l.send(proto::K_TEXT, (const uint8_t*)"", 0, 0) < 0);
    std::vector<uint8_t> big(9000, 'x');
    check("超过 txCap 被拒", l.send(proto::K_TEXT, big.data(), big.size(), 0) < 0);
  }
  {
    // 收到 fragIdx >= fragTotal 的坏帧
    Peer p;
    frag::Link rx;
    rx.init(peerTx, nullptr, &p, 0x5678, 427);
    uint8_t fr[proto::MAX_FRAME];
    uint8_t b1 = 'a';
    size_t n = proto::packData(fr, sizeof fr, 0x1234, 427, 0x12340001, 5, 3,
                               proto::K_TEXT, &b1, 1);
    rx.onFrame(fr, n, 0);
    check("fragIdx >= fragTotal 被丢", rx.stats().dropped == 1);
  }
  {
    // 3 轮用完就放弃，不能永远挂着
    Peer p;
    p.sim.loss = 1000;         // 全丢
    frag::Link tx;
    tx.init(peerTx, nullptr, &p, 0x1234, 427);
    tx.send(proto::K_TEXT, (const uint8_t*)"hello", 5, 0);
    for (uint32_t t = 0; t < 5000; t++) tx.tick(t);
    check("全丢链路 3 轮后放弃", !tx.busy() && tx.stats().txFails == 1);
    check("确实尝试了 3 轮", p.sim.sent == 3);
  }
}

// ================================================================ main
int main() {
  setbuf(stdout, nullptr);   // 崩溃时也要看到停在哪个用例
  printf("CapTalk 主机自检\n");
  testVectors();
  testFrag();
  testRelay();
  testFragEdges();

  printf("\n================================\n");
  printf("通过 %d，失败 %d\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}
