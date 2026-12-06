#include "frag.h"
#include <stdlib.h>
#include <string.h>

namespace frag {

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
   * 内部 RAM 只有 320KB，开机后 s_buf(48K)+s_lastVoice(24K)+canvas(65K)+WiFi 栈
   * 已经把堆切成几段；反复 fn+0 开关会不停 malloc 24KB 又还给系统，碎片越切越碎——
   * 实测 off 再 en 明明 free 还有 60KB 却 malloc 失败，toast 一句"内存不足"，
   * 链路从此起不来，只能拔电池。复用后这条路径完全不碰堆。 */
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

// ---------------- 发送 ----------------
int Link::send(uint8_t kind, const uint8_t* data, size_t n, uint32_t now) {
  if (!data || n == 0 || n > maxMsg_) return -1;
  if (n > (size_t)kChunk * kMaxFrags) return -1;

  // 上一条还没完成就被顶掉：记一笔，别静默吞掉
  if (tx_.active) st_.txFails++;

  txData_      = data;          // 只存指针，不拷贝
  tx_.len      = (uint16_t)n;
  tx_.total    = (uint16_t)((n + kChunk - 1) / kChunk);
  if (tx_.total == 0 || tx_.total > kMaxFrags) return -1;
  tx_.msgId    = proto::makeMsgId(srcId_, (uint16_t)seq_++);
  tx_.kind     = kind;
  tx_.rounds   = 1;
  tx_.active   = true;
  tx_.waitingAck = false;
  tx_.backoffUntil = 0;
  memset(tx_.acked, 0, sizeof tx_.acked);

  sendRound(now);
  return (int)(tx_.msgId & 0xFFFF);
}

void Link::sendRound(uint32_t now) {
  uint8_t frame[proto::MAX_FRAME];
  for (uint16_t i = 0; i < tx_.total; i++) {
    if (bitGet(tx_.acked, i)) continue;
    size_t off  = (size_t)i * kChunk;
    size_t blen = (size_t)tx_.len - off;
    if (blen > kChunk) blen = kChunk;
    // ⚠ 帧里的 flags 必须和实际发送方式一致：
    // M1 不知道对端 MAC，全走广播地址，所以组播位必须置起来。
    // 标成"单播"却发到广播地址，接收方不会转发 → 中继整条路是死的（实测踩过）。
    size_t fn = proto::packData(frame, sizeof frame, srcId_, group_, tx_.msgId,
                               i, tx_.total, tx_.kind, txData_ + off, blen,
                               proto::TTL_DEFAULT, txBcast_, true);
    if (!fn) { st_.dropped++; continue; }
    if (sendFn_(frame, fn, txBcast_, user_)) {
      st_.txFrags++;
    } else {
      // 队列满之类的硬失败：本轮就此打住，剩下的片留给下一轮补
      st_.dropped++;
      break;
    }
  }
  tx_.deadline   = now + kAckWait;
  tx_.waitingAck = true;
}

void Link::tick(uint32_t now) {
  if (!tx_.active) return;
  // 退避中
  if (tx_.backoffUntil && (int32_t)(now - tx_.backoffUntil) < 0) return;
  // 还在等 ACK
  if ((int32_t)(now - tx_.deadline) < 0) return;

  if (tx_.backoffUntil) {
    // 退避结束 → 重发缺片
    tx_.backoffUntil = 0;
    tx_.rounds++;
    st_.retries++;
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

  size_t off = (size_t)f.fragIdx * kChunk;
  if (off + f.bodyLen > rxCap_) { st_.dropped++; return; }

  if (rx_.active && (rx_.msgId != f.msgId || rx_.total != f.fragTotal)) {
    // 换了一条：上一条没收齐，只能丢（没有足够 RAM 同时拼两条）
    st_.rxAborted++;
    rx_.active = false;
  }
  if (!rx_.active) {
    rx_ = RxState{};
    rx_.active = true;
    rx_.msgId  = f.msgId;
    rx_.src    = f.src;
    rx_.kind   = f.kind;
    rx_.total  = f.fragTotal;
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
  }
  memcpy(rxbuf_ + off, f.body, f.bodyLen);   // 重复片也覆盖（内容应一致）
  if (f.fragIdx == f.fragTotal - 1) rx_.lastLen = f.bodyLen;

  if (rx_.got == rx_.total) {
    sendAck(rx_.msgId, rx_.total, nullptr, now);   // 全 1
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
  return (size_t)(rx_.total - 1) * kChunk + rx_.lastLen;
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

  // 部分确认：立刻补缺片，不必等 200ms 超时
  if (tx_.rounds >= roundsMax()) {
    tx_.active = false;
    st_.txFails++;
    return;
  }
  tx_.rounds++;
  st_.retries++;
  tx_.backoffUntil = 0;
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
