#ifdef ARDUINO
#include <Arduino.h>
/* Arduino.h 里 bitSet/bitGet 是**宏**（单参版本），会和本文件的位图函数撞名，
 * 报的是 "expected ')' before '*' token" —— 看着完全不像宏冲突。
 * 只在固件侧需要 Arduino.h（为了打一行串口日志），所以顺手把这两个宏撤掉。 */
#undef bitSet
#undef bitGet
#endif
#include "frag.h"
#include "../crypto.h"
#include <stdlib.h>
#include <string.h>

namespace frag {

/* 分片层和加密层对"一片明文多大"必须完全一致。
 * 写在一处、另一处随手改一个数字的话，现象是"加密模式下每 25 片错位 8 字节"，
 * 语音听起来像被剪掉了极短的一截 —— 几乎不可能靠耳朵定位。 */
static_assert((size_t)kChunkC == cryp::kPlainMax, "加密分片长度必须等于 cryp::kPlainMax");
static_assert(cryp::kPlainMax + cryp::kTagLen <= proto::MAX_BODY, "密文不能超过单帧载荷");

static inline bool bitGet(const uint8_t* bm, int i) { return (bm[i >> 3] >> (i & 7)) & 1; }
static inline void bitSet(uint8_t* bm, int i)       { bm[i >> 3] |= (uint8_t)(1u << (i & 7)); }

Link::~Link() {
  free(rxbuf_);
}

bool Link::init(SendFn s, MsgFn m, void* user, uint16_t srcId, uint16_t group,
                size_t rxCap, size_t maxMsg) {
  sendFn_ = s;
  msgFn_  = m;
  user_   = user;
  srcId_  = srcId;
  group_  = group;

  maxMsg_ = maxMsg ? maxMsg : 8192;
  const size_t oldCap = rxCap_;
  rxCap_  = rxCap ? rxCap : 8192;

  /* 容量够就直接复用旧缓冲，不要再 free+malloc。
   * Cardputer ADV 内部 RAM 320KB，开机后 s_buf + s_lastVoice + canvas + WiFi 栈
   * 已经把堆切成几段；反复 fn+0 开关会不停 malloc 24KB 又还给系统，碎片越切越碎 ——
   * 实测 off 再 en 明明 free 还有 60KB 却 malloc 失败，toast 一句"内存不足"，
   * 链路从此起不来，只能拔电池。复用后这条路径完全不碰堆。
   * （Passport（C3）上踩的是同一件事，只是数字换成 400KB / 25KB。） */
  if (rxbuf_ && oldCap >= rxCap_) {
    tx_.active = false;
    rx_.active = false;
    return true;
  }

  // 真的需要换大小：先还回去，否则泄漏。
  // 更要命的是：malloc 失败时若把 rxbuf_ 覆盖成 null，而接收回调还挂着，
  // 下一帧进来就往地址 0 写 → StoreProhibited 崩溃（实测踩过）。
  free(rxbuf_);
  rxbuf_ = nullptr;

  rxbuf_ = (uint8_t*)malloc(rxCap_);
  if (!rxbuf_) return false;
  tx_.active = false;
  rx_.active = false;
  return true;
}

// ---------------- 加密 ----------------
bool Link::setPasscode(uint32_t code) {
  code %= 1000000u;                    // 6 位，超出部分没有意义
  if (code == code_ && crypt_ == (code != 0)) return false;   // 没变

  code_ = code;
  crypt_ = (code != 0);
  if (crypt_) cryp::deriveKey(code_, key_);
  else        memset(key_, 0, sizeof key_);

  /* 分片尺寸变了，在飞的和收了一半的都作废。
   * 不清的话：tx 用旧 cursor(=total，按 200 算) 加新 chunk(192) 去取偏移，
   * 会读到 txData_ 尾部之外；rx 的位图是按旧 total 记的，拼出来的长度也不对。
   * 表现是"改了配对码之后，第一条语音怎么都不通，重启就好"。 */
  tx_ = TxState{};
  rx_ = RxState{};
  ackRepLeft_ = 0;
  return true;
}

// ---------------- 发送 ----------------
int Link::send(uint8_t kind, const uint8_t* data, size_t n, uint32_t now,
               uint32_t msgId) {
  if (!data || n == 0 || n > maxMsg_) return -1;
  if (n > (size_t)(crypt_ ? kChunkC : kChunk) * kMaxFrags) return -1;

  // 上一条还没完成就被顶掉：记一笔，别静默吞掉
  if (tx_.active) st_.txFails++;

  txData_      = data;          // 只存指针，不拷贝
  tx_.len      = (uint16_t)n;
  tx_.chunk    = (uint16_t)(crypt_ ? kChunkC : kChunk);
  tx_.total    = (uint16_t)((n + tx_.chunk - 1) / tx_.chunk);
  if (tx_.total == 0 || tx_.total > kMaxFrags) return -1;
  tx_.msgId    = msgId ? msgId : proto::makeMsgId(srcId_, (uint16_t)seq_++);
  tx_.kind     = kind;
  tx_.rounds   = 1;
  tx_.active   = true;
  tx_.waitingAck = false;
  tx_.backoffUntil = 0;
  memset(tx_.acked, 0, sizeof tx_.acked);
  tx_.cursor = 0;
  tx_.roundOpen = true;

#ifdef ARDUINO
  /* 每一次开始发送都留一行：msgId 换了就是"又重新起了一条"。
   * 双机联调时最迷惑的现象是"对方收到的 msgId 变了"，而发送侧什么日志都没有。 */
  Serial.printf("tx start %08lX len=%u total=%u%s\n",
                (unsigned long)tx_.msgId, (unsigned)tx_.len, (unsigned)tx_.total,
                msgId ? " 重用" : " 新id");
#endif
  sendRound(now);
  return (int)(tx_.msgId & 0xFFFF);
}

/* 一轮发送不能一口气发完。
 *
 * enow 那边每片之间要 delay(2) 给 WiFi 栈排空，一条 24KB 语音 = 121 片 =
 * **主循环被按住 ~242ms**。这 242ms 里按键不被采样、录音的 I2S 断供 ——
 * 实测到的症状是"按住 4 秒只录到 186ms"，而且只在有语音在重传时出现，
 * 看起来像"按键时好时坏"。
 *
 * 所以按 kMaxBurst 片一小段发，状态记在 tx_.cursor 里，tick 每圈接着发。
 * 一轮发完（cursor 走到头）才设 ACK 等待时间。 */
void Link::sendRound(uint32_t now) {
  constexpr uint16_t kMaxBurst = 8;          // 8 片 ≈ 16ms，和一次播放分块同量级
  uint8_t frame[proto::MAX_FRAME];
  uint16_t sent = 0;
  while (tx_.cursor < tx_.total && sent < kMaxBurst) {
    const uint16_t i = tx_.cursor++;
    if (bitGet(tx_.acked, i)) continue;
    const size_t off  = (size_t)i * tx_.chunk;
    size_t blen = (size_t)tx_.len - off;
    if (blen > tx_.chunk) blen = tx_.chunk;

    /* 加密就地做在栈上的帧缓冲里（frame + DATA_HDR），不额外申请内存：
     * C3 只有 400KB 且语音缓冲已经是 24KB 静态块，再要一块 24KB 就是自找 OOM。
     * 代价是 seal() 必须在 packData 之后才能写 flags —— 见下面的 frame[3] |= 。 */
    const uint8_t* body = txData_ + off;
    size_t bodyLen = blen;
    uint8_t sealed[proto::MAX_BODY];
    if (crypt_) {
      const size_t cn = cryp::seal(key_, srcId_, tx_.msgId, i, tx_.total,
                                   txData_ + off, blen, sealed, sizeof sealed);
      if (!cn) { st_.dropped++; continue; }   // 理论上不会：blen <= kChunkC
      body = sealed;
      bodyLen = cn;
    }

    // ⚠ 帧里的 flags 必须和实际发送方式一致：
    // M1 不知道对端 MAC，全走广播地址，所以组播位必须置起来。
    // 标成"单播"却发到广播地址，接收方不会转发 → 中继整条路是死的（实测踩过）。
    size_t fn = proto::packData(frame, sizeof frame, srcId_, group_, tx_.msgId,
                               i, tx_.total, tx_.kind, body, bodyLen,
                               proto::TTL_DEFAULT, txBcast_, true);
    if (!fn) { st_.dropped++; continue; }
    /* 加密位在这里置。
     * 不用 packData 加参数，是为了让 proto.cpp 一个字节都不用改 ——
     * 那是两端 + 主机测试共四份文件，动它一次就要四处同步。
     * relay() 只改 TTL 那几位（withTtl 保留其余位），中转后这个标志跟着走，
     * 所以多跳也能正确解密。 */
    if (crypt_) frame[3] |= proto::F_CRYPT;
    if (sendFn_(frame, fn, txBcast_, user_)) {
      st_.txFrags++;
      ++sent;
    } else {
      // 队列满之类的硬失败：本轮就此打住，剩下的片留给下一轮补
      st_.dropped++;
      tx_.cursor = tx_.total;              // 本轮结束
      break;
    }
  }
  if (tx_.cursor >= tx_.total) {
    tx_.roundOpen  = false;
    tx_.deadline   = now + kAckWait;
    tx_.waitingAck = true;
  }
}

void Link::tick(uint32_t now) {
  // 冗余 ACK 的补发不依赖发送状态，所以放在最前面
  if (ackRepLeft_ && (int32_t)(now - ackRepAt_) >= 0) {
    ackRepLeft_ = 0;
    sendAck(ackRepMsgId_, ackRepTotal_, nullptr, now);
  }
  if (!tx_.active) return;
  // 本轮还没发完：继续发下一小段。这里必须排在"退避/等 ACK"之前，
  // 否则 deadline 会在只发出 8 片的时候就被当成"等 ACK"，剩下的片永远补不上。
  if (tx_.roundOpen) { sendRound(now); return; }
  // 退避中
  if (tx_.backoffUntil && (int32_t)(now - tx_.backoffUntil) < 0) return;
  // 还在等 ACK
  if ((int32_t)(now - tx_.deadline) < 0) return;

  if (tx_.backoffUntil) {
    // 退避结束 → 重发缺片
    tx_.backoffUntil = 0;
    tx_.rounds++;
    st_.retries++;
    tx_.cursor = 0;
    tx_.roundOpen = true;
    sendRound(now);
    return;
  }

  if (tx_.rounds >= roundsMax()) {
    tx_.active = false;
    st_.txFails++;
    return;
  }
  // 随机退避 20–80ms：防两台同时补片撞车
  rnd_ ^= rnd_ << 13; rnd_ ^= rnd_ >> 17; rnd_ ^= rnd_ << 5;
  tx_.backoffUntil = now + 20 + (rnd_ % 61);
}

// ---------------- 收 ----------------
void Link::onFrame(const uint8_t* d, size_t n, uint32_t now) {
  if (!rxbuf_) return;          // init 没成功 / 已被释放：安静丢弃，别往 0 地址写
  proto::Frame f;
  if (!proto::parse(d, n, f)) { st_.dropped++; return; }
  if (f.group != group_)      { st_.dropped++; return; }   // 别人组的包，静默丢

  /* ★ 自己发的帧一律不进接收路径。
   * 中继会把广播帧转回广播域（`maybeRelay` 里"自己发的不转"只挡住了再转发，
   * 挡不住**自己收下**）：于是发送方收到了自己那条消息的分片，拼齐后按"接收方"
   * 身份回了一个全 1 的 ACK —— 它把自己刚发出去的东西当成了"已收到"，
   * 把自己真正没送达的片标成 acked，从此再也不补。
   * 现场症状：对端永远卡在 119/121，发送方显示"轮 5/5"放弃，两边日志都正常。
   * （应用层也有一层 `f.src == s_selfId` 过滤，但那是在消息已经拼完之后，
   *   这条路径上有副作用，必须在最前面拦。） */
  if (f.src == srcId_ && !allowSelf_) return;

  maybeRelay(d, n, f);

  switch (f.type) {
    case proto::T_DATA:   onData(f, now); break;
    case proto::T_ACK:    onAck(f, now);  break;
    default: break;   // BEACON / BYE 由上层处理（本层只负责中继）
  }
}

void Link::onData(const proto::Frame& f, uint32_t now) {
  st_.rxFrags++;

  // 整条已收过 → 只补一个全 1 的 ACK，不再上屏（重传必然重复）
  if (f.msgId && seenBefore(f.msgId)) {
    st_.dupMsgs++;
    sendAck(f.msgId, f.fragTotal, nullptr, now);
    return;
  }
  if (f.fragTotal == 0 || f.fragTotal > kMaxFrags) { st_.dropped++; return; }
  if (f.fragIdx >= f.fragTotal)                    { st_.dropped++; return; }
  if (f.bodyLen == 0 || f.bodyLen > kChunk)         { st_.dropped++; return; }

  /* ★ 模式必须与本机一致，否则一律丢。
   * 两个方向都要拦：
   *   对端加密、本机明文 → 不能"当明文收下"（那是把密文当语音播）；
   *   对端明文、本机加密 → 不能"当明文收下"（这就是**降级攻击**：
   *                        攻击者发未加密的假消息就能冒充对端）。
   * 单独计数而不是并进 dropped：配置不一致时这一条会飞涨，
   * 而 dropped 涨的原因有五六种，看它等于什么都没说。 */
  if (f.crypt() != crypt_) {
    st_.cryptMismatch++;
#ifdef ARDUINO
    /* 这个现场最需要一行字：用户看到的是"什么都收不到"，
     * 而两台设备的屏幕上都显示正常在线。每 2 秒只打一次，别刷屏。 */
    static uint32_t lastLog = 0;
    if ((uint32_t)(now - lastLog) > 2000) {
      lastLog = now;
      Serial.printf("rx mode mismatch: peer=%s local=%s (配对码不一致)\n",
                    f.crypt() ? "crypt" : "plain", crypt_ ? "crypt" : "plain");
    }
#endif
    return;
  }

  /* 解密到栈上，随后就 memcpy 进 rxbuf_，所以这块临时缓冲的生命周期
   * 只在本函数内 —— 不需要静态化（静态化 = 常驻 200 字节，C3 上寸土寸金）。 */
  const uint16_t chunk = (uint16_t)(crypt_ ? kChunkC : kChunk);
  uint8_t  plain[proto::MAX_BODY];
  const uint8_t* body = f.body;
  uint16_t bodyLen = f.bodyLen;
  if (crypt_) {
    /* 任何一片解不开（tag 不符）就单独丢掉这一片，**不要 abort 整条**：
     * 发送方靠 ACK 位图会重传它，等于自动修好；abort 的话整条语音白录。
     * 这也顺手挡住了"拿上一条消息的同位置密文来替换"这种篡改 ——
     * nonce 里有 msgId，换过去 tag 必然不符。 */
    const size_t pn = cryp::open(key_, f.src, f.msgId, f.fragIdx, f.fragTotal,
                                 f.body, f.bodyLen, plain, sizeof plain);
    if (!pn) { st_.cryptBad++; return; }
    body = plain;
    bodyLen = (uint16_t)pn;
  }

  size_t off = (size_t)f.fragIdx * chunk;
  if (off + bodyLen > rxCap_) { st_.dropped++; return; }

  if (rx_.active && (rx_.msgId != f.msgId || rx_.total != f.fragTotal)) {
    /* ★ 别让一条来路不明的帧把"快拼完的整条"打死。
     * 实测：A 收到 120/121 片时，冒出一个 total=12 的帧（121 片的帧被干扰读成
     * 12 完全可能），abort 立刻把整条 3 秒语音扔掉 —— 而且是每条都扔，
     * 表现为"从一个方向到另一个方向，成功率 0/5"，日志却只说 abort。
     * 规则：当前这条已经过半、并且最近 400ms 还在进片，就先无视外来片；
     * 真换了消息的话对端会重发（它收不到 ACK），400ms 后自然接手。 */
    const bool halfDone = rx_.total && (uint32_t)rx_.got * 2 >= rx_.total;
    const bool stillLive = (uint32_t)(now - rx_.lastNewAt) < 400;
    if (halfDone && stillLive) {
      st_.dropped++;
      return;
    }
    // 换了一条：上一条没收齐，只能丢（没有足够 RAM 同时拼两条）
    st_.rxAborted++;
    st_.abortOldMsg   = rx_.msgId;
    st_.abortNewMsg   = f.msgId;
    st_.abortOldGot   = rx_.got;
    st_.abortOldTotal = rx_.total;
    st_.abortNewIdx   = f.fragIdx;
    st_.abortNewTotal = f.fragTotal;
    rx_.active = false;
  }
  if (!rx_.active) {
    rx_ = RxState{};
    rx_.active = true;
    rx_.msgId  = f.msgId;
    rx_.src    = f.src;
    rx_.kind   = f.kind;
    rx_.total  = f.fragTotal;
    rx_.chunk  = chunk;
    /* lastAck 必须初始化为"现在"，不能是 0。
     * 为 0 的话 millis() 早已是几千，第一片一到就满足 ">80ms" 立刻发一个
     * 只含第一片的部分 ACK → 发送方以为缺片 → 白补一轮。
     * 真机上表现为"每条消息都恰好重传一次"（实测踩过）。 */
    rx_.lastAck = now;
  }

  if (bitGet(rx_.bits, f.fragIdx)) {
    st_.dupFrags++;
  } else {
    bitSet(rx_.bits, f.fragIdx);
    rx_.got++;
    rx_.lastNewAt = now;
  }
  memcpy(rxbuf_ + off, body, bodyLen);   // 重复片也覆盖（内容应一致）
  if (f.fragIdx == f.fragTotal - 1) rx_.lastLen = bodyLen;

  if (rx_.got == rx_.total) {
    sendAck(rx_.msgId, rx_.total, nullptr, now);   // 全 1
    // 再排一个冗余 ACK（丢一个不至于把发送方拖进无谓的补片轮）
    ackRepMsgId_ = rx_.msgId;
    ackRepTotal_ = rx_.total;
    ackRepLeft_  = 1;
    ackRepAt_    = now + 25;
    remember(rx_.msgId);
    st_.rxMsgs++;
    size_t len = msgLen();
    rx_.active = false;
    // ⚠ 回调里不许再调 send()，tx 状态会被顶掉
    if (msgFn_) msgFn_(f.msgId, rx_.src, rx_.kind, rxbuf_, len, user_);
    return;
  }

  // 没齐：每 80ms 聚合回一次，让发送方知道该补哪几片（不是逐包 ACK）
  if ((uint32_t)(now - rx_.lastAck) > 80) {
    sendAck(rx_.msgId, rx_.total, rx_.bits, now);
  }
}

size_t Link::msgLen() const {
  if (rx_.total == 0) return 0;
  return (size_t)(rx_.total - 1) * rx_.chunk + rx_.lastLen;
}

void Link::onAck(const proto::Frame& f, uint32_t now) {
  if (!tx_.active || f.msgId != tx_.msgId) return;
  st_.ackRecv++;

  for (uint8_t b = 0; b < f.bitmapLen; b++) {
    for (int k = 0; k < 8; k++) {
      if (!((f.bitmap[b] >> k) & 1)) continue;
      int idx = (int)f.ackBase + b * 8 + k;
      if (idx >= 0 && idx < tx_.total) bitSet(tx_.acked, idx);
    }
  }

  bool all = true;
  for (uint16_t i = 0; i < tx_.total; i++) {
    if (!bitGet(tx_.acked, i)) { all = false; break; }
  }
  if (all) {
    tx_.active = false;
    tx_.waitingAck = false;
    st_.txMsgs++;
    return;
  }

  // 本轮还在分段发送中：这次 ACK 只是"收到了前面几片"，不能当成新一轮。
  // 分段发送后接收方会在我们还发着的时候就回 ACK（它不知道我们没发完），
  // 若按部分确认处理，轮数会被这些中间 ACK 提前吃掉 → 该补的片补不上，
  // 实测成功率从 98% 掉到 96.5%（40 片 / 15% 丢包），语音条还会被记一次失败。
  if (tx_.roundOpen) return;

  // 部分确认：立刻补缺片，不必等 200ms 超时
  if (tx_.rounds >= roundsMax()) {
    tx_.active = false;
    st_.txFails++;
    return;
  }
  tx_.rounds++;
  st_.retries++;
  tx_.backoffUntil = 0;
  // ⚠ 这里也必须重置 cursor：分圈发之后 cursor 已经停在 total，
  //   不重置就等于"这一轮一片都不发"，白等 200ms 再超时（实测成功率 98%→89%）。
  tx_.cursor = 0;
  tx_.roundOpen = true;
  sendRound(now);
}

void Link::sendAck(uint32_t msgId, uint16_t total, const uint8_t* bits, uint32_t now) {
  if (total == 0) return;
  uint8_t bm[proto::MAX_ACK_BM] = {0};
  size_t  nb = ((size_t)total + 7) / 8;
  if (nb > sizeof bm) nb = sizeof bm;

  if (bits) memcpy(bm, bits, nb);
  else      memset(bm, 0xFF, nb);
  // 尾部多余位必须清掉：1 片消息"全收到"是 0x01，不是 0xFF（0xFF 表示 8 片）
  int rem = total % 8;
  if (rem) bm[nb - 1] &= (uint8_t)((1u << rem) - 1);

  uint8_t frame[proto::ACK_HDR + proto::MAX_ACK_BM];
  size_t fn = proto::packAck(frame, sizeof frame, srcId_, group_, msgId, 0, bm, nb);
  if (fn && sendFn_(frame, fn, true, user_)) st_.ackSent++;
  rx_.lastAck = now;
}

// ---------------- 中继（§4.5） ----------------
void Link::maybeRelay(const uint8_t* d, size_t n, const proto::Frame& f) {
  if (!relayOn_) return;
  if (!f.bcast()) return;                 // 只转组播
  if (f.src == srcId_) return;            // 自己发的，不转
  if (f.type == proto::T_ACK) return;     // ACK 的 TTL 恒 0
  if (f.type == proto::T_DATA && seenBefore(f.msgId)) return;   // 防环
  if (f.ttl() <= 0) return;               // 到 0 只收不转

  uint8_t tmp[proto::MAX_FRAME];
  if (n > sizeof tmp) return;
  memcpy(tmp, d, n);
  if (!proto::relay(tmp, n)) return;
  if (sendFn_(tmp, n, true, user_)) st_.relayed++;
}

// ---------------- 去重表 ----------------
bool Link::seenBefore(uint32_t msgId) const {
  for (uint8_t i = 0; i < seenN_; i++) {
    if (seen_[i] == msgId) return true;
  }
  return false;
}

void Link::remember(uint32_t msgId) {
  seen_[seenPos_] = msgId;
  seenPos_ = (uint8_t)((seenPos_ + 1) % kSeenSlots);
  if (seenN_ < kSeenSlots) seenN_++;
}

}  // namespace frag

namespace frag {

Link::Live Link::live() const {
  Live l;
  l.rxActive  = rx_.active;
  l.rxMsgId   = rx_.msgId;
  l.rxGot     = rx_.got;
  l.rxTotal   = rx_.total;
  l.txActive  = tx_.active;
  l.txMsgId   = tx_.msgId;
  int k = 0;
  for (uint16_t i = 0; i < rx_.total && k < 4; i++) {
    if (!bitGet(rx_.bits, i)) l.rxMissing[k++] = i;
  }
  l.txRound   = tx_.rounds;
  l.txRounds  = (uint8_t)roundsMax();
  return l;
}

}  // namespace frag
