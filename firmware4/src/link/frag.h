/* CapTalk 分片层（帧层的可靠部分）
 *
 * 与传输无关：只要求一个 "把 n 字节发出去" 的回调。
 * 因此可以在主机上用一个会随机丢包的假传输跑完整流程（见 test_host_bench），
 * 不必等第二台板子。这是没有对端设备时唯一的验证手段。
 *
 * 规则（§4）：
 *   发送：切片 → 连发 → 等 ACK 200ms → 按位图只补缺片 → 最多 3 轮
 *   接收：收片记位图 → 全齐回 ACK(全 1) → 交给消息层
 *   去重：按 msgId 判重（重传必然重复）
 *
 * 时间全部由调用方传入（uint32_t，毫秒），本层不调 millis()。
 */
#pragma once
#include <stdint.h>
#include <stddef.h>
#include "../proto.h"

namespace frag {

typedef bool (*SendFn)(const uint8_t* d, size_t n, bool bcast, void* user);

/* 收齐一条消息的回调。
 * ⚠ 在 onFrame 里被调用：**不许在里面调 send()**，tx 状态会被顶掉。
 *   需要回话就置个标志，回主循环再发。 */
typedef void (*MsgFn)(uint32_t msgId, uint16_t src, uint8_t kind,
                      const uint8_t* data, size_t n, void* user);

constexpr size_t kChunk     = proto::MAX_BODY;   // 每片 200B
constexpr int    kMaxFrags  = 256;               // 256 片 = 51.2KB，够 5 秒 μ-law
constexpr uint32_t kAckWait = 200;               // 等 ACK 200ms
/* 轮数上限：小消息 3 轮够（1 片 @15% 丢包 3 轮失败率 0.34%）；
 * 大消息必须更多——实测 40 片 @15% 丢包只用 3 轮有 13% 概率补不齐，
 * 5 轮降到 0.08%。语音条 200 片更是必须给足。 */
constexpr int    kRoundsSmall = 3;               // <= 4 片
constexpr int    kRoundsBulk  = 5;               // > 4 片
constexpr int    kSeenSlots = 64;                // 去重表：少于 64 会在密集消息下反复转发

struct Stats {
  uint32_t txMsgs = 0;       // 发完且全确认
  uint32_t txFails = 0;      // 3 轮后仍缺片 / 被新消息顶掉
  uint32_t txFrags = 0;      // 实际发出的 DATA 片（含重传）
  uint32_t rxMsgs = 0;       // 完整收齐
  uint32_t rxFrags = 0;
  uint32_t rxAborted = 0;    // 收一半被别条顶掉
  uint32_t retries = 0;      // 重传轮数
  uint32_t dupMsgs = 0;      // 整条重复（去重生效）
  uint32_t dupFrags = 0;
  uint32_t ackSent = 0;
  uint32_t ackRecv = 0;
  uint32_t relayed = 0;
  uint32_t dropped = 0;      // 非法 / 超容量 / 组号不符
};

class Link {
 public:
  /* init(rxCap, maxMsg) 传 0 用默认值。rxCap 是接收拼接缓冲，从堆上分配。
   * 发送**不拷贝**：send() 只存指针，调用方必须保证缓冲在发完前不被覆盖
   * （语音条 24KB，再拷一份就是白白吃掉一整个 PSRAM 的量）。 */
  bool init(SendFn s, MsgFn m, void* user, uint16_t srcId, uint16_t group,
            size_t rxCap = 0, size_t maxMsg = 0);
  ~Link();

  /* 发一条消息。返回 msgId 低 16 位（>=0），-1 失败。
   * ⚠ 不拷贝：data 在发完（或放弃）之前必须保持有效。 */
  int  send(uint8_t kind, const uint8_t* data, size_t n, uint32_t now);

  void onFrame(const uint8_t* d, size_t n, uint32_t now);
  void tick(uint32_t now);

  bool     busy()      const { return tx_.active; }
  uint32_t lastMsgId() const { return tx_.msgId; }
  uint32_t nextSeq()   const { return seq_; }
  void     setRelay(bool on)  { relayOn_ = on; }
  void     setTxBcast(bool on) { txBcast_ = on; }   // 不知道对端 MAC 时必须开
  void     setSeq(uint32_t s) { seq_ = s; }          // 上电从 NVS 恢复，别回零
  const Stats& stats() const  { return st_; }
  int      roundsMax() const { return tx_.total > 4 ? kRoundsBulk : kRoundsSmall; }

 private:
  struct TxState {
    bool     active = false;
    bool     waitingAck = false;
    uint32_t msgId = 0;
    uint16_t len = 0;
    uint16_t total = 0;
    uint8_t  kind = 0;
    uint8_t  rounds = 0;
    uint32_t deadline = 0;
    uint32_t backoffUntil = 0;
    uint8_t  acked[kMaxFrags / 8] = {};
  };

  struct RxState {
    bool     active = false;
    uint32_t msgId = 0;
    uint16_t src = 0;
    uint8_t  kind = 0;
    uint16_t total = 0;
    uint16_t got = 0;
    uint16_t lastLen = 0;      // 最后一片的长度（乱序也要能算出总长）
    uint32_t lastAck = 0;
    uint8_t  bits[kMaxFrags / 8] = {};
  };

  void sendRound(uint32_t now);
  void sendAck(uint32_t msgId, uint16_t total, const uint8_t* bits, uint32_t now);
  void onData(const proto::Frame& f, uint32_t now);
  void onAck(const proto::Frame& f, uint32_t now);
  void maybeRelay(const uint8_t* d, size_t n, const proto::Frame& f);
  bool seenBefore(uint32_t msgId) const;
  void remember(uint32_t msgId);
  size_t msgLen() const;

  SendFn  sendFn_ = nullptr;
  MsgFn   msgFn_  = nullptr;
  void*   user_   = nullptr;
  uint16_t srcId_ = 0;
  uint16_t group_ = 0;
  bool     relayOn_ = true;
  bool     txBcast_ = true;    // M1：没有对端 MAC，全部用广播地址发

  const uint8_t* txData_ = nullptr;   // 引用，不拷贝
  size_t   maxMsg_ = 0;
  uint8_t* rxbuf_ = nullptr;
  size_t   rxCap_ = 0;

  uint32_t seq_ = 0;
  uint32_t rnd_ = 0x1234ABCD;   // 退避用的 xorshift 状态

  TxState tx_;
  RxState rx_;
  Stats   st_;

  uint32_t seen_[kSeenSlots] = {};
  uint8_t  seenN_ = 0;
  uint8_t  seenPos_ = 0;
};

}  // namespace frag
