#include "proto.h"
#include <string.h>

namespace proto {

// ---------------- 小端读写（不依赖主机字节序，也不依赖结构体对齐） ----------------
static inline void put16(uint8_t* p, uint16_t v) {
  p[0] = (uint8_t)(v & 0xFF);
  p[1] = (uint8_t)(v >> 8);
}
static inline void put32(uint8_t* p, uint32_t v) {
  p[0] = (uint8_t)(v & 0xFF);
  p[1] = (uint8_t)((v >> 8) & 0xFF);
  p[2] = (uint8_t)((v >> 16) & 0xFF);
  p[3] = (uint8_t)((v >> 24) & 0xFF);
}
static inline uint16_t get16(const uint8_t* p) {
  return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}
static inline uint32_t get32(const uint8_t* p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
         ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static size_t packHeader(uint8_t* out, size_t cap, uint8_t type, uint8_t flags,
                         uint16_t src, uint16_t group) {
  if (cap < HDR) return 0;
  out[0] = MAGIC;
  out[1] = VER;
  out[2] = type;
  out[3] = flags;
  put16(out + 4, src);
  put16(out + 6, group);
  return HDR;
}

// ---------------- 解析 ----------------
bool parse(const uint8_t* d, size_t n, Frame& f) {
  if (!d || n < HDR) return false;
  if (d[0] != MAGIC) return false;
  if (d[1] != VER) return false;   // 版本不匹配：优雅失败，别硬解

  f = Frame{};
  f.type  = d[2];
  f.flags = d[3];
  f.src   = get16(d + 4);
  f.group = get16(d + 6);

  switch (f.type) {
    case T_DATA: {
      if (n < DATA_HDR) return false;
      f.msgId     = get32(d + 8);
      f.fragIdx   = get16(d + 12);
      f.fragTotal = get16(d + 14);
      f.kind      = d[16];
      f.bodyLen   = d[17];
      if (DATA_HDR + (size_t)f.bodyLen > n) return false;   // 截断
      f.body = d + DATA_HDR;
      return true;
    }
    case T_ACK: {
      if (n < ACK_HDR) return false;
      f.msgId     = get32(d + 8);
      f.ackBase   = get16(d + 12);
      f.bitmapLen = d[14];
      if (ACK_HDR + (size_t)f.bitmapLen > n) return false;
      f.bitmap = d + ACK_HDR;
      return true;
    }
    case T_BEACON: {
      if (n < BEACON_HDR) return false;
      f.devType     = d[8];
      f.capFlags    = d[9];
      f.maxVoiceSec = d[10];
      f.codecs      = d[11];
      f.maxBody     = get16(d + 12);
      f.nameLen     = d[14];
      if (BEACON_HDR + (size_t)f.nameLen > n) return false;
      f.name = d + BEACON_HDR;
      return true;
    }
    case T_BYE: {
      f.reason = (n > HDR) ? d[HDR] : 0;
      return true;
    }
    default:
      return false;   // 未知类型：丢掉，别硬解
  }
}

// ---------------- 打包 ----------------
size_t packData(uint8_t* out, size_t cap, uint16_t src, uint16_t group,
                uint32_t msgId, uint16_t fi, uint16_t ft, uint8_t kind,
                const uint8_t* body, size_t n, int ttl, bool bcast, bool needAck) {
  if (!out || n > MAX_BODY) return 0;
  if (cap < DATA_HDR + n) return 0;

  uint8_t flags = (uint8_t)((ttl & TTL_MASK) << TTL_SHIFT);
  if (bcast)   flags |= F_BROADCAST;
  if (needAck) flags |= F_NEEDACK;

  if (!packHeader(out, cap, T_DATA, flags, src, group)) return 0;
  put32(out + 8, msgId);
  put16(out + 12, fi);
  put16(out + 14, ft);
  out[16] = kind;
  out[17] = (uint8_t)n;
  if (n && body) memcpy(out + DATA_HDR, body, n);
  return DATA_HDR + n;
}

size_t packAck(uint8_t* out, size_t cap, uint16_t src, uint16_t group,
               uint32_t msgId, uint16_t ackBase,
               const uint8_t* bitmap, size_t nb) {
  if (!out || nb > MAX_ACK_BM) return 0;
  if (cap < ACK_HDR + nb) return 0;

  // ACK 的 TTL 恒为 0：确认帧不转发，省信道
  if (!packHeader(out, cap, T_ACK, 0, src, group)) return 0;
  put32(out + 8, msgId);
  put16(out + 12, ackBase);
  out[14] = (uint8_t)nb;
  if (nb && bitmap) memcpy(out + ACK_HDR, bitmap, nb);
  return ACK_HDR + nb;
}

size_t packBeacon(uint8_t* out, size_t cap, uint16_t src, uint16_t group,
                  uint8_t devType, uint8_t capFlags, uint8_t maxVoiceSec,
                  uint8_t codecs, uint16_t maxBody,
                  const char* name, uint8_t nameLen, int ttl, bool bcast) {
  if (!out) return 0;
  if (nameLen > 24) nameLen = 24;
  if (cap < BEACON_HDR + (size_t)nameLen) return 0;

  uint8_t flags = (uint8_t)((ttl & TTL_MASK) << TTL_SHIFT);
  if (bcast) flags |= F_BROADCAST;

  if (!packHeader(out, cap, T_BEACON, flags, src, group)) return 0;
  out[8]  = devType;
  out[9]  = capFlags;
  out[10] = maxVoiceSec;
  out[11] = codecs;
  put16(out + 12, maxBody);
  out[14] = nameLen;
  if (nameLen && name) memcpy(out + BEACON_HDR, name, nameLen);
  return BEACON_HDR + nameLen;
}

size_t packBye(uint8_t* out, size_t cap, uint16_t src, uint16_t group,
               uint8_t reason, int ttl) {
  if (!out || cap < HDR + 1) return 0;
  uint8_t flags = (uint8_t)((ttl & TTL_MASK) << TTL_SHIFT);
  if (!packHeader(out, cap, T_BYE, flags, src, group)) return 0;
  out[HDR] = reason;
  return HDR + 1;
}

// ---------------- 中继 ----------------
bool relay(uint8_t* d, size_t n) {
  if (!d || n < HDR || d[0] != MAGIC || d[1] != VER) return false;
  int ttl = ttlOf(d[3]);
  if (ttl <= 0) return false;
  d[3] = withTtl(d[3], ttl - 1);
  return true;
}

}  // namespace proto
