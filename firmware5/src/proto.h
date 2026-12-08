/* CapTalk 协议 v0 —— 帧编解码（固件侧实现）
 *
 * 只做字节，不碰 Arduino、不碰 UI、不碰传输。
 * 理由：这一层必须能在主机上用 g++ 跑，跟 captalk-py/ct_proto.py 对同一组
 * 测试向量解出同样的结果。两份实现对上，才叫"规范"；只有一份时它随时能自欺欺人。
 *
 * 对齐文档：docs/CapTalk-协议规范-v0.md
 * 主机自检：firmware4/test/test_proto_host.cpp
 */
#pragma once
#include <stdint.h>
#include <stddef.h>

namespace proto {

constexpr uint8_t MAGIC = 0xCB;
constexpr uint8_t VER   = 0x00;

// 帧类型（§2.2）
constexpr uint8_t T_DATA   = 0x10;
constexpr uint8_t T_ACK    = 0x11;
constexpr uint8_t T_BEACON = 0x12;
constexpr uint8_t T_BYE    = 0x13;

// 消息类型（DATA.kind，§3）
constexpr uint8_t K_TEXT  = 1;
constexpr uint8_t K_VOICE = 2;
constexpr uint8_t K_QUICK = 3;
constexpr uint8_t K_HELLO = 4;

constexpr size_t HDR        = 8;    // 公共头
constexpr size_t DATA_HDR   = 18;   // 头 + 10
constexpr size_t ACK_HDR    = 15;   // 头 + 7
constexpr size_t BEACON_HDR = 15;   // 头 + 7
constexpr size_t MAX_BODY   = 200;  // 单片 body 上限
constexpr size_t MAX_FRAME  = DATA_HDR + MAX_BODY;   // 218，装进 ESP-NOW 250
constexpr size_t MAX_ACK_BM = 32;   // ACK 位图最多 32 字节 = 256 片

// flags（§2.1）：bit0 组播 / bit1 需ACK / bit2 加密 / bit3-6 TTL
constexpr uint8_t F_BROADCAST = 1u << 0;
constexpr uint8_t F_NEEDACK   = 1u << 1;
constexpr uint8_t F_CRYPT     = 1u << 2;
constexpr int     TTL_SHIFT   = 3;
constexpr int     TTL_MASK    = 0x0F;
constexpr int     TTL_DEFAULT = 3;

inline int ttlOf(uint8_t f) { return (f >> TTL_SHIFT) & TTL_MASK; }

inline uint8_t withTtl(uint8_t f, int ttl) {
  return (uint8_t)((f & ~(uint8_t)(TTL_MASK << TTL_SHIFT)) |
                   (uint8_t)((ttl & TTL_MASK) << TTL_SHIFT));
}

/* msgId 高 16 位是 srcId。写成纯自增 → 两台设备撞车 → 去重互吃消息。 */
inline uint32_t makeMsgId(uint16_t src, uint16_t seq) {
  return ((uint32_t)src << 16) | (uint16_t)seq;
}

struct Frame {
  uint8_t  type  = 0;
  uint8_t  flags = 0;
  uint16_t src   = 0;
  uint16_t group = 0;

  // DATA
  uint32_t msgId     = 0;
  uint16_t fragIdx   = 0;
  uint16_t fragTotal = 0;
  uint8_t  kind      = 0;
  const uint8_t* body    = nullptr;   // 指向输入缓冲，零拷贝
  uint16_t bodyLen   = 0;

  // ACK
  uint16_t ackBase   = 0;
  const uint8_t* bitmap = nullptr;
  uint8_t  bitmapLen = 0;

  // BEACON
  uint8_t  devType = 0, capFlags = 0, maxVoiceSec = 0, codecs = 0;
  uint16_t maxBody = 0;
  const uint8_t* name = nullptr;      // 不是以 \0 结尾，长度看 nameLen
  uint8_t  nameLen = 0;

  // BYE
  uint8_t reason = 0;

  int  ttl()     const { return ttlOf(flags); }
  bool bcast()   const { return (flags & F_BROADCAST) != 0; }
  bool needAck() const { return (flags & F_NEEDACK) != 0; }
  /* body 是否已加密。
   * 只检查这一个位，**不看本机配置** —— 接收端要先知道"这片是加密的还是明文的"
   * 才能判断自己该不该解开。模式不符时由分片层记 cryptMismatch 后丢弃，
   * 绝不允许"本机没开加密就照收密文"（那就等于降级攻击）。 */
  bool crypt()   const { return (flags & F_CRYPT) != 0; }
};

/* 解析。返回 false 表示不是本协议的合法帧（magic 错 / 太短 / 长度对不上）。
 * 不抛异常、不分配内存，可以喂任意垃圾字节。 */
bool parse(const uint8_t* d, size_t n, Frame& f);

// 打包。返回帧长；0 表示参数非法或缓冲不够。
size_t packData(uint8_t* out, size_t cap, uint16_t src, uint16_t group,
                uint32_t msgId, uint16_t fi, uint16_t ft, uint8_t kind,
                const uint8_t* body, size_t n,
                int ttl = TTL_DEFAULT, bool bcast = false, bool needAck = true);

size_t packAck(uint8_t* out, size_t cap, uint16_t src, uint16_t group,
               uint32_t msgId, uint16_t ackBase,
               const uint8_t* bitmap, size_t nb);

size_t packBeacon(uint8_t* out, size_t cap, uint16_t src, uint16_t group,
                  uint8_t devType, uint8_t capFlags, uint8_t maxVoiceSec,
                  uint8_t codecs, uint16_t maxBody,
                  const char* name, uint8_t nameLen,
                  int ttl = TTL_DEFAULT, bool bcast = true);

size_t packBye(uint8_t* out, size_t cap, uint16_t src, uint16_t group,
               uint8_t reason, int ttl = 1);

/* 中继转发：原地把 TTL 减 1，其余字节一个不动（不重算 msgId——
 * 重算了去重表认不出来，会无限转发）。
 * 返回 false 表示 TTL 已为 0，只收不转。 */
bool relay(uint8_t* d, size_t n);

}  // namespace proto
