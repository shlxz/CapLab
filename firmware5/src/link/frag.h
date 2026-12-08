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
/* 加密模式下每片的**明文**上限：200 载荷 − 8 字节 CCM tag = 192。
 * 3 秒语音 24000B 因此从 121 片变成 125 片，空口开销 +3.3%。
 * 这个数字必须和 cryp::kPlainMax 一致（frag.cpp 里有 static_assert）。 */
constexpr size_t kChunkC    = 192;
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
  /* 最近一次 abort 的现场：哪条被谁顶掉、顶在第几片。
   * 没有这三样，"abort=1" 只是个数字 —— 到底是被自己的中继回环顶的、
   * 还是对端真的并发发了第二条，只能靠猜。加上就能一次定案。 */
  uint32_t abortOldMsg = 0;
  uint32_t abortNewMsg = 0;
  uint16_t abortOldGot = 0;
  uint16_t abortOldTotal = 0;
  uint16_t abortNewIdx = 0;
  uint16_t abortNewTotal = 0;
  uint32_t retries = 0;      // 重传轮数
  uint32_t dupMsgs = 0;      // 整条重复（去重生效）
  uint32_t dupFrags = 0;
  uint32_t ackSent = 0;
  uint32_t ackRecv = 0;
  uint32_t relayed = 0;
  uint32_t dropped = 0;      // 非法 / 超容量 / 组号不符
  /* 加密相关的两个计数。它们必须分开，因为它们指向完全不同的现场：
   *   cryptBad      —— 两端密码一致，但这一片真的被篡改/错位了（空口噪声、中继转坏）
   *   cryptMismatch —— 一端开了加密、另一端还是明文（**配置不一致**，
   *                    此时收帧会一直涨但一条消息都出不来，且屏幕上毫无提示）
   * 合成一个 "dropped" 的话，"配对码打错了" 和 "耳机有干扰" 看起来一样。 */
  uint32_t cryptBad = 0;
  uint32_t cryptMismatch = 0;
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
   * ⚠ 不拷贝：data 在发完（或放弃）之前必须保持有效。
   *
   * msgId != 0 时**沿用这个 id**（不再消耗 seq）。这是重传必需的：
   * 早先每次重试都新分配一个 msgId，于是 121 片的语音在丢包重试时
   * 变成"另一条消息"——接收端拼到 98/121 就被新 id 顶掉（abort），
   * 每次都从头再来，永远拼不齐。现场表现是"对方 rx 一直是 0、我这边
   * tx 一直 fail 重试"，而两边日志都很"正常"。 */
  int  send(uint8_t kind, const uint8_t* data, size_t n, uint32_t now,
            uint32_t msgId = 0);

  void onFrame(const uint8_t* d, size_t n, uint32_t now);
  void tick(uint32_t now);

  bool     busy()      const { return tx_.active; }
  uint32_t lastMsgId() const { return tx_.msgId; }
  uint32_t nextSeq()   const { return seq_; }
  void     setRelay(bool on)  { relayOn_ = on; }
  void     setTxBcast(bool on) { txBcast_ = on; }   // 不知道对端 MAC 时必须开
  /* 允许把"自己发出去的帧"也当接收帧处理。
   * 默认关闭 —— 真实网络里自发帧只会带来"自己收到自己"的假 ACK（见 onFrame）。
   * 只有单机自检（`self 1`，把广播帧直接注回接收路径当回环）才需要打开；
   * 关掉它之后 `self 1` 的草稿自动发送、bfake 这类钩子全部失灵。 */
  void     setAllowSelf(bool on) { allowSelf_ = on; }

  /* ── 应用层加密（AES-128-CCM*）──
   * 默认**关闭**：插上就通，和旧固件互操作。两端设了同一个配对码才走加密。
   * 这就是"开箱即用"和"私密"能同时存在的方式 —— 不是二选一，是两档。
   *
   * 语义：
   *   setPasscode(0)        → 明文直通
   *   setPasscode(100000..) → 之后每片 DATA 的 body 都被 seal() 加密
   * 换了模式必须把在飞的 tx 掐掉、把收了一半的 rx 丢掉：分片尺寸
   * （200 vs 192）和载荷布局都变了，留着只会拼出一条乱码。
   *
   * 返回 false 表示"没变"（新旧码一样），调用方可以据此避免无谓重连。
   */
  bool setPasscode(uint32_t code);
  bool     cryptOn()  const { return crypt_; }
  uint32_t passcode() const { return code_; }

  /* 立刻放弃正在发的那条。
   * 用途：`clear`（清空历史/草稿）必须把还在外轰的那条也停掉 ——
   * 否则用户按了"清空"，链路还在重发 121 片语音；更糟的是它和"接收对端语音"
   * 撞在一起（半双工），两边都收不全，现象是"对端永远差几片"。 */
  void     abortTx() { tx_.active = false; tx_.waitingAck = false; tx_.roundOpen = false; }
  void     setSeq(uint32_t s) { seq_ = s; }          // 上电从 NVS 恢复，别回零
  const Stats& stats() const  { return st_; }
  int      roundsMax() const { return tx_.total > 4 ? kRoundsBulk : kRoundsSmall; }

  /* 实时收发状态。没有它，"收了半截"和"压根没收到"在外部完全一样：
   * 两者都只表现为 drop/abort 数字不动或缓慢上涨，而屏上一个字都没有。 */
  struct Live {
    bool     rxActive = false;
    uint32_t rxMsgId = 0;
    uint16_t rxGot = 0;
    uint16_t rxTotal = 0;
    bool     txActive = false;
    uint32_t txMsgId = 0;
    uint8_t  txRound = 0;
    uint8_t  txRounds = 0;
    /* 缺哪几片（前 4 个）。"120/121" 只说明差一片，不说是哪一片 ——
     * 而"永远差最后一片"和"随机差一片"是两种完全不同的病。 */
    uint16_t rxMissing[4] = {0, 0, 0, 0};
  };
  Live live() const;

 private:
  struct TxState {
    bool     active = false;
    bool     waitingAck = false;
    uint32_t msgId = 0;
    uint16_t len = 0;
    uint16_t total = 0;
    uint8_t  kind = 0;
    uint8_t  rounds = 0;
    /* 每片的明文长度。200（明文）或 192（加密）。
     * ⚠ 必须存在状态里而不是每次现算 crypt_：发送过程中用户可能正好
     *   改了配对码，现算的话前后几片的偏移会差 8 字节，整条错位。
     *   （setPasscode 也会掐掉在飞的 tx，双保险。） */
    uint16_t chunk = (uint16_t)kChunk;
    uint16_t cursor = 0;       // 本轮发到第几片了（分圈发，不一次发完）
    bool     roundOpen = false; // true = 本轮还没发完，tick 继续发，别进等 ACK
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
    uint16_t chunk = (uint16_t)kChunk;   // 每片明文长度，同上
    uint32_t lastNewAt = 0;    // 上一次"拿到新片"的时间（判"这条是不是还活着"）
    uint32_t lastAck = 0;
    uint8_t  bits[kMaxFrags / 8] = {};
  };

  void sendRound(uint32_t now);

  /* 收全之后的冗余 ACK：一条消息收齐时先回一个全 1 ACK，再在 ~25ms 后补一个。
   * 只回一次的话，那个 ACK 一旦丢了，发送方会以为还缺片、继续补 121 片里的尾巴 ——
   * 而这时候对端往往已经开始发下一条（半双工），两边互相打断，
   * 现场表现就是"有时通有时不通，且发完这一条下一条必失败"。 */
  uint32_t ackRepMsgId_ = 0;
  uint16_t ackRepTotal_  = 0;
  uint8_t  ackRepLeft_   = 0;
  uint32_t ackRepAt_     = 0;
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
  /* 中继**默认关闭**。
   * 协议里 TTL 中继是为三台以上、有人站在中间准备的；只有两台时它是纯负担：
   * 双方都把对方的广播转回广播域，每条分片在空口上跑两遍以上，
   * 实测 B 侧 `relay=781 / enow drop=482`、发送方 `retry=20`、
   * 3 秒语音每到 120/121 就卡死。真要多跳时用 setRelay(true) 显式打开。 */
  bool     relayOn_ = false;
  bool     txBcast_ = true;    // M1：没有对端 MAC，全部用广播地址发
  bool     allowSelf_ = false;  // 见 setAllowSelf()

  /* 加密状态。key_ 只在 crypt_ 为真时有意义（此时 code_ 一定非 0）。
   * 不放 nvs、不管持久化 —— 那是上层的事，本层只管"当前用哪把钥匙"。 */
  uint8_t  key_[16] = {};
  bool     crypt_ = false;
  uint32_t code_ = 0;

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
