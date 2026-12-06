/* CapTalk Passport 主机自检（不需要板子）
 *
 * 手上没有 AI Passport 实机，硬件相关的三处（LCD 反色、ADC 阈值、ES8311 寄存器）
 * 只能在真机上校准。但**协议/分片/容量**这三样跟硬件无关，可以在这里跑死。
 *
 * 重点是语音条：Passport 的主线就是按住说话，3 秒 = 24000 字节 = 121 片。
 * 这一层如果装不下，界面上一切正常，只是每一条语音都悄悄消失。
 *
 * 编译运行（在 firmware5/ 下）：
 *   g++ -std=gnu++17 -O1 -I src test/test_passport_host.cpp src/proto.cpp \
 *       src/link/frag.cpp -o test_passport.exe && ./test_passport.exe
 */
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <deque>
#include <string>
#include <vector>

#include "../src/cfg.h"
#include "../src/link/frag.h"
#include "../src/proto.h"

static int g_pass = 0, g_fail = 0;

static void check(const char* name, bool ok, const std::string& detail = "") {
  if (ok) { g_pass++; printf("  [ok]   %s\n", name); }
  else {
    g_fail++;
    printf("  [FAIL] %s", name);
    if (!detail.empty()) printf("   -> %s", detail.c_str());
    printf("\n");
  }
}

// ── 假空中接口：两个方向各一条队列，按百分比丢包 ─────────────
struct Air { std::deque<std::vector<uint8_t>> q; };
static Air toB, toA;
static int      dropPct = 0;
static uint32_t rngS = 0x12345678;
static uint32_t rnd() { rngS ^= rngS << 13; rngS ^= rngS >> 17; rngS ^= rngS << 5; return rngS; }

static bool sendAB(const uint8_t* d, size_t n, bool, void*) {
  if (n > 250) return false;                       // ESP-NOW 单包硬上限
  if ((int)(rnd() % 100) < dropPct) return true;   // 丢了，但发送方以为成功
  toB.q.emplace_back(d, d + n);
  return true;
}
static bool sendBA(const uint8_t* d, size_t n, bool, void*) {
  if (n > 250) return false;
  if ((int)(rnd() % 100) < dropPct) return true;
  toA.q.emplace_back(d, d + n);
  return true;
}

static frag::Link A, B;
static uint8_t  rxKind = 0;
static uint32_t rxId = 0;
static std::vector<uint8_t> rxData;
static int      rxCount = 0;

static void onMsgB(uint32_t msgId, uint16_t src, uint8_t kind,
                   const uint8_t* d, size_t n, void*) {
  (void)src;
  rxId = msgId;
  rxKind = kind;
  rxData.assign(d, d + n);
  ++rxCount;
}

static void reset() {
  toA.q.clear();
  toB.q.clear();
  rxData.clear();
  rxKind = 0;
  rxCount = 0;
  rngS = 0x12345678;
}

// 推进模拟时间；每 5ms 一步，双向投递
static void run(uint32_t ms) {
  for (uint32_t t = 5; t <= ms; t += 5) {
    A.tick(t);
    while (!toB.q.empty()) {
      auto v = toB.q.front();
      toB.q.pop_front();
      B.onFrame(v.data(), v.size(), t);
    }
    B.tick(t);
    while (!toA.q.empty()) {
      auto v = toA.q.front();
      toA.q.pop_front();
      A.onFrame(v.data(), v.size(), t);
    }
  }
}

static std::vector<uint8_t> makeVoice(size_t n) {
  std::vector<uint8_t> v(n);
  for (size_t i = 0; i < n; i++) v[i] = (uint8_t)((i * 37 + 11) & 0xFF);
  return v;
}

int main() {
  printf("CapTalk Passport 主机自检\n");
  printf("RX_CAP=%d  VOICE_BUF=%d  MAX_BODY=%zu\n",
         cfg::RX_CAP, cfg::VOICE_BUF, proto::MAX_BODY);

  A.init(sendAB, nullptr, nullptr, 0x447F, 427, cfg::RX_CAP, cfg::VOICE_BUF + 64);
  B.init(sendBA, onMsgB, nullptr, 0x1001, 427, cfg::RX_CAP, cfg::VOICE_BUF + 64);
  A.setTxBcast(true);
  B.setTxBcast(true);

  // ══════════════ 1. 容量：重组缓冲必须装得下一条语音 ══════════════
  printf("\n=== 1. 语音条容量（Passport 主线就是按住说话）===\n");
  {
    const size_t voiceBytes = (size_t)cfg::VOICE_BUF;        // 24000
    const size_t wire = voiceBytes + 4;                      // 4 字节 codec 头
    check("1 语音条字节数 = 24004", wire == 24004,
          std::to_string((unsigned long)wire));
    check("1 重组缓冲装得下（RX_CAP >= 消息长）",
          (size_t)cfg::RX_CAP >= wire,
          "RX_CAP=" + std::to_string(cfg::RX_CAP) + " wire=" + std::to_string((unsigned long)wire));
    check("1 分片数 = 121", (wire + proto::MAX_BODY - 1) / proto::MAX_BODY == 121,
          std::to_string((unsigned)((wire + proto::MAX_BODY - 1) / proto::MAX_BODY)));
    check("1 分片数没超过位图上限（256）",
          (wire + proto::MAX_BODY - 1) / proto::MAX_BODY <= 256);
  }

  // ══════════════ 2. 满血链路：121 片一次不丢 ══════════════
  printf("\n=== 2. 3 秒语音条，无丢包 ===\n");
  {
    reset();
    dropPct = 0;
    auto voice = makeVoice(24004);
    const int r = A.send(proto::K_VOICE, voice.data(), voice.size(), 0);
    check("2 send 接受", r >= 0);
    run(3000);
    check("2 对方收齐", rxCount == 1, "rxCount=" + std::to_string(rxCount));
    check("2 kind=VOICE", rxKind == proto::K_VOICE);
    check("2 长度一致", rxData.size() == voice.size(),
          std::to_string((unsigned long)rxData.size()));
    check("2 内容逐字节一致", rxData == voice);
    check("2 发送方记完成", A.stats().txMsgs == 1,
          "txMsgs=" + std::to_string(A.stats().txMsgs) +
          " fails=" + std::to_string(A.stats().txFails));
  }

  // ══════════════ 3. 15% 丢包：靠位图 ACK 补片 ══════════════
  printf("\n=== 3. 3 秒语音条，15%% 丢包 ===\n");
  {
    reset();
    dropPct = 15;
    auto voice = makeVoice(24004);
    // stats 是累计的（frag 没有 reset 接口），断言要看增量，不能看绝对值 ——
    // 上一节刚发过一条，绝对值的 2 会让人以为"发了两遍"。
    const uint32_t baseOk = A.stats().txMsgs;
    A.send(proto::K_VOICE, voice.data(), voice.size(), 0);
    run(20000);
    check("3 对方仍然收齐", rxCount == 1, "rxCount=" + std::to_string(rxCount));
    check("3 内容没被补片搞坏", rxData == voice);
    check("3 确实重传过", A.stats().retries > 0,
          "retries=" + std::to_string(A.stats().retries));
    check("3 发送方最终记完成", A.stats().txMsgs == baseOk + 1,
          "txMsgs=" + std::to_string(A.stats().txMsgs) +
          " (base=" + std::to_string(baseOk) + ")" +
          " fails=" + std::to_string(A.stats().txFails));
    printf("       片数=%u 重传轮=%u 收发片=%u/%u\n",
           (unsigned)A.stats().txFrags, (unsigned)A.stats().retries,
           (unsigned)A.stats().txFrags, (unsigned)B.stats().rxFrags);
  }

  // ══════════════ 4. 文本短句（Passport 的另一半）══════════════
  printf("\n=== 4. 快捷短句：短文本 15%% 丢包 ===\n");
  {
    reset();
    dropPct = 15;
    const char* q = "马上到";
    A.send(proto::K_QUICK, (const uint8_t*)q, strlen(q), 0);
    run(5000);
    check("4 对方收到", rxCount == 1);
    check("4 内容正确", rxData.size() == strlen(q) &&
                         memcmp(rxData.data(), q, strlen(q)) == 0);
    check("4 kind=QUICK", rxKind == proto::K_QUICK);
  }

  // ══════════════ 5. 组号不同的语音块不许进来 ══════════════
  printf("\n=== 5. 组号过滤 ===\n");
  {
    reset();
    dropPct = 0;
    // B 改成 428 组，A 还在 427
    B.init(sendBA, onMsgB, nullptr, 0x1001, 428, cfg::RX_CAP, cfg::VOICE_BUF + 64);
    auto voice = makeVoice(1200);
    A.send(proto::K_VOICE, voice.data(), voice.size(), 0);
    run(3000);
    check("5 别组消息被丢弃", rxCount == 0, "rxCount=" + std::to_string(rxCount));
    check("5 记了 dropped", B.stats().dropped > 0,
          "dropped=" + std::to_string(B.stats().dropped));
  }

  printf("\n================================\n");
  printf("通过 %d，失败 %d\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}
