#include "crypto.h"
#include <stdio.h>
#include <string.h>

namespace cryp {
namespace {

// ═══════════════════════════════════════════════════════════
// AES-128（只做加密方向）
// CCM 的两个部件（CBC-MAC 和 CTR）全都只用 AES 的正向加密，
// 从来没有解密方向，所以解密轮函数和逆 S 盒都别写 —— 那是纯浪费 flash。
// 实测软件实现的代价：一片 192B = 12 个 MAC 块 + 12 个 CTR 块 = 24 次，
// 3 秒语音 125 片 ≈ 3000 次 ≈ 10ms，摊到每圈 8 片里是 0.7ms，够用。
// ═══════════════════════════════════════════════════════════

const uint8_t kSbox[256] = {
  0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
  0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
  0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
  0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
  0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
  0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
  0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
  0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
  0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
  0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
  0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
  0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
  0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
  0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
  0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
  0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16
};

const uint8_t kRcon[11] = {0x00,0x01,0x02,0x04,0x08,0x10,0x20,0x40,0x80,0x1b,0x36};

// 扩展后的轮密钥：11 轮 × 16 字节
struct AesKey { uint8_t rk[176]; };

void keyExpand(AesKey& k, const uint8_t key[16]) {
  memcpy(k.rk, key, 16);
  uint8_t t[4];
  for (int i = 4; i < 44; i++) {
    memcpy(t, k.rk + (i - 1) * 4, 4);
    if (i % 4 == 0) {
      const uint8_t a = t[0];
      t[0] = (uint8_t)(kSbox[t[1]] ^ kRcon[i / 4]);
      t[1] = kSbox[t[2]];
      t[2] = kSbox[t[3]];
      t[3] = kSbox[a];
    }
    for (int j = 0; j < 4; j++) k.rk[i * 4 + j] = (uint8_t)(k.rk[(i - 4) * 4 + j] ^ t[j]);
  }
}

inline uint8_t xtime(uint8_t x) { return (uint8_t)((x << 1) ^ ((x & 0x80) ? 0x1b : 0x00)); }

// state 按列优先存放：s[0..3] 是第 0 列
void encBlock(const AesKey& k, const uint8_t in[16], uint8_t out[16]) {
  uint8_t s[16];
  memcpy(s, in, 16);
  for (int i = 0; i < 16; i++) s[i] ^= k.rk[i];

  for (int round = 1; round <= 10; round++) {
    // SubBytes
    for (int i = 0; i < 16; i++) s[i] = kSbox[s[i]];
    // ShiftRows（列优先布局：第 r 行左移 r）
    uint8_t t;
    t = s[1]; s[1] = s[5]; s[5] = s[9]; s[9] = s[13]; s[13] = t;
    t = s[2]; s[2] = s[10]; s[10] = t; t = s[6]; s[6] = s[14]; s[14] = t;
    t = s[15]; s[15] = s[11]; s[11] = s[7]; s[7] = s[3]; s[3] = t;
    // MixColumns（最后一轮不做）
    if (round != 10) {
      for (int c = 0; c < 4; c++) {
        uint8_t* p = s + c * 4;
        const uint8_t a0 = p[0], a1 = p[1], a2 = p[2], a3 = p[3];
        const uint8_t x = (uint8_t)(a0 ^ a1 ^ a2 ^ a3);
        p[0] ^= (uint8_t)(x ^ xtime((uint8_t)(a0 ^ a1)));
        p[1] ^= (uint8_t)(x ^ xtime((uint8_t)(a1 ^ a2)));
        p[2] ^= (uint8_t)(x ^ xtime((uint8_t)(a2 ^ a3)));
        p[3] ^= (uint8_t)(x ^ xtime((uint8_t)(a3 ^ a0)));
      }
    }
    for (int i = 0; i < 16; i++) s[i] ^= k.rk[round * 16 + i];
  }
  memcpy(out, s, 16);
}

// ═══════════════════════════════════════════════════════════
// SHA-256（只用来派生密钥，一次调用，不进热路径）
// ═══════════════════════════════════════════════════════════
const uint32_t kShaK[64] = {
  0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
  0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
  0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
  0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
  0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
  0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
  0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
  0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2
};

inline uint32_t rotr(uint32_t x, int n) { return (uint32_t)((x >> n) | (x << (32 - n))); }

void sha256Block(uint32_t h[8], const uint8_t blk[64]) {
  uint32_t w[64];
  for (int i = 0; i < 16; i++) {
    w[i] = ((uint32_t)blk[i * 4] << 24) | ((uint32_t)blk[i * 4 + 1] << 16) |
           ((uint32_t)blk[i * 4 + 2] << 8) | (uint32_t)blk[i * 4 + 3];
  }
  for (int i = 16; i < 64; i++) {
    const uint32_t s0 = rotr(w[i-15],7) ^ rotr(w[i-15],18) ^ (w[i-15] >> 3);
    const uint32_t s1 = rotr(w[i-2],17) ^ rotr(w[i-2],19)  ^ (w[i-2] >> 10);
    w[i] = (uint32_t)(w[i-16] + s0 + w[i-7] + s1);
  }
  uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
  uint32_t e = h[4], f = h[5], g = h[6], hh = h[7];
  for (int i = 0; i < 64; i++) {
    const uint32_t S1 = rotr(e,6) ^ rotr(e,11) ^ rotr(e,25);
    const uint32_t ch = (e & f) ^ (~e & g);
    const uint32_t t1 = (uint32_t)(hh + S1 + ch + kShaK[i] + w[i]);
    const uint32_t S0 = rotr(a,2) ^ rotr(a,13) ^ rotr(a,22);
    const uint32_t mj = (a & b) ^ (a & c) ^ (b & c);
    const uint32_t t2 = (uint32_t)(S0 + mj);
    hh = g; g = f; f = e; e = (uint32_t)(d + t1);
    d = c; c = b; b = a; a = (uint32_t)(t1 + t2);
  }
  h[0] += a; h[1] += b; h[2] += c; h[3] += d;
  h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
}

// ═══════════════════════════════════════════════════════════
// CCM* 内部
// ═══════════════════════════════════════════════════════════

/* nonce 全部由帧头字段派生，一个字节都不占载荷。
 * 最后 3 个字节是"域标签"：0xC7 / 版本 / 0 保留。
 * 存在它的意义不是防重放（做不到），而是让**别的用途的密文**不能
 * 拿来冒充语音片 —— 将来如果给 BEACON 或文件传输也上加密，
 * 只要换掉这两个字节，两边的 tag 就天然不通用。 */
void makeNonce(uint8_t nc[kNonceLen], uint16_t src, uint32_t msgId,
               uint16_t fragIdx, uint16_t fragTotal) {
  nc[0] = (uint8_t)(src & 0xFF);
  nc[1] = (uint8_t)(src >> 8);
  nc[2] = (uint8_t)(msgId & 0xFF);
  nc[3] = (uint8_t)((msgId >> 8) & 0xFF);
  nc[4] = (uint8_t)((msgId >> 16) & 0xFF);
  nc[5] = (uint8_t)((msgId >> 24) & 0xFF);
  nc[6] = (uint8_t)(fragIdx & 0xFF);
  nc[7] = (uint8_t)(fragIdx >> 8);
  nc[8] = (uint8_t)(fragTotal & 0xFF);
  nc[9] = (uint8_t)(fragTotal >> 8);
  nc[10] = 0xC7;
  nc[11] = 0x01;     // 协议版本，改格式必须递增
  nc[12] = 0x00;
}

// CTR 加密/解密（同一操作）
void ctrXor(const AesKey& k, const uint8_t nc[kNonceLen],
            const uint8_t* in, size_t n, uint8_t* out) {
  uint8_t a[16], ks[16];
  /* ⚠ A0 的首字节是 **L-1**（L = 长度字段字节数 = 16-nonceLen = 2），
   * 不是 "nonceLen-1"。写成 0x0C 的话自己加自己解完全正常
   * （两边错得一样），但跟 Python/其他实现一个字节都对不上 ——
   * 这正是跨实现向量存在的意义，只做 round-trip 永远发现不了。 */
  a[0] = (uint8_t)(14 - kNonceLen);   // L-1，L = 15-nonceLen = 2 → 0x01
  memcpy(a + 1, nc, kNonceLen);
  size_t off = 0;
  uint16_t ctr = 1;
  while (off < n) {
    a[14] = (uint8_t)(ctr >> 8);
    a[15] = (uint8_t)(ctr & 0xFF);
    encBlock(k, a, ks);
    const size_t nb = (n - off) < 16 ? (n - off) : 16;
    for (size_t i = 0; i < nb; i++) out[off + i] = (uint8_t)(in[off + i] ^ ks[i]);
    off += nb;
    ctr++;
  }
}

/* CBC-MAC over 明文 + B0，返回 S0（tag 掩码）。
 * B0 里的明文长度字段用 2 字节（L=2 的上限 65535）—— 一片最多 192，
 * 远在范围内。 */
void ccmMac(const AesKey& k, const uint8_t nc[kNonceLen],
            const uint8_t* pt, size_t n, uint8_t mac[16], uint8_t s0[16]) {
  uint8_t b0[16], x[16], blk[16], a[16];
  // flags: Adata=0 | M'=3 (M=8) <<3 | L'=1  → 0b0_011_001
  b0[0] = (uint8_t)0x19;
  memcpy(b0 + 1, nc, kNonceLen);
  b0[14] = (uint8_t)(n >> 8);
  b0[15] = (uint8_t)(n & 0xFF);
  encBlock(k, b0, x);

  size_t off = 0;
  while (off < n) {
    const size_t nb = (n - off) < 16 ? (n - off) : 16;
    memset(blk, 0, 16);
    memcpy(blk, pt + off, nb);
    for (int i = 0; i < 16; i++) blk[i] ^= x[i];
    encBlock(k, blk, x);
    off += nb;
  }
  memcpy(mac, x, 16);

  a[0] = (uint8_t)(14 - kNonceLen);   // L-1，同 ctrXor 里的 A0
  memcpy(a + 1, nc, kNonceLen);
  a[14] = 0; a[15] = 0;             // counter = 0 → 只取密钥流做掩码
  encBlock(k, a, s0);
}

/* tag 比较必须常数时间。
 * 用 memcmp 的话第一个不同的字节就返回，攻击者能靠时序一位一位试出
 * 合法 tag —— 8 字节只需 2048 次测量。这里差异全累加，时间恒定。 */
inline bool tagEqual(const uint8_t* a, const uint8_t* b, size_t n) {
  uint8_t d = 0;
  for (size_t i = 0; i < n; i++) d |= (uint8_t)(a[i] ^ b[i]);
  return d == 0;
}

}  // namespace

// ═══════════════════════════════════════════════════════════
// 公开接口
// ═══════════════════════════════════════════════════════════

void sha256(const uint8_t* d, size_t n, uint8_t out[32]) {
  uint32_t h[8] = {0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,
                   0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
  uint8_t blk[64];
  size_t off = 0;
  while (n - off >= 64) {
    sha256Block(h, d + off);
    off += 64;
  }
  const size_t rest = n - off;
  memset(blk, 0, 64);
  if (rest) memcpy(blk, d + off, rest);
  blk[rest] = 0x80;
  if (rest >= 56) {
    sha256Block(h, blk);
    memset(blk, 0, 64);
  }
  const uint64_t bits = (uint64_t)n * 8u;
  for (int i = 0; i < 8; i++) blk[63 - i] = (uint8_t)(bits >> (8 * i));
  sha256Block(h, blk);
  for (int i = 0; i < 8; i++) {
    out[i * 4]     = (uint8_t)(h[i] >> 24);
    out[i * 4 + 1] = (uint8_t)(h[i] >> 16);
    out[i * 4 + 2] = (uint8_t)(h[i] >> 8);
    out[i * 4 + 3] = (uint8_t)(h[i]);
  }
}

void aes128EncBlock(const uint8_t key[kKeyLen], const uint8_t in[16], uint8_t out[16]) {
  AesKey k;
  keyExpand(k, key);
  encBlock(k, in, out);
}

void deriveKey(uint32_t code, uint8_t key[kKeyLen]) {
  /* 前缀不能省。不加前缀就等于 SHA-256("123456")，网上任何一张
   * 密码彩虹表都直接命中 —— 而且攻击者根本不用猜是哪个固件。 */
  char msg[32];
  const int n = snprintf(msg, sizeof msg, "CapTalk-pair-v1|%06lu",
                         (unsigned long)(code % 1000000u));
  uint8_t h[32];
  sha256((const uint8_t*)msg, (size_t)n, h);
  memcpy(key, h, kKeyLen);
}

size_t seal(const uint8_t key[kKeyLen], uint16_t src, uint32_t msgId,
            uint16_t fragIdx, uint16_t fragTotal,
            const uint8_t* pt, size_t n, uint8_t* out, size_t cap) {
  if (!pt || !out || n == 0 || n > kPlainMax) return 0;
  if (cap < n + kTagLen) return 0;

  AesKey k;
  keyExpand(k, key);
  uint8_t nc[kNonceLen];
  makeNonce(nc, src, msgId, fragIdx, fragTotal);

  /* 先在明文上算 MAC，再 CTR 加密。
   * 顺序不能反：CCM 的 MAC 定义作用在**明文**上（这叫 MAC-then-encrypt）。
   * 反过来（先加密再算 MAC）就退化成 MAC-then-encrypt 的变体，
   * 与 Python cryptography.AESCCM 的向量对不上，互通性直接断。 */
  uint8_t mac[16], s0[16];
  ccmMac(k, nc, pt, n, mac, s0);

  /* 密文可能写到与明文重叠的内存。原地加密时必须先算完 MAC 再动 pt，
   * 上面这一行已经保证了；CTR 是逐块读写，重叠安全。 */
  ctrXor(k, nc, pt, n, out);

  for (size_t i = 0; i < kTagLen; i++) out[n + i] = (uint8_t)(mac[i] ^ s0[i]);
  return n + kTagLen;
}

size_t open(const uint8_t key[kKeyLen], uint16_t src, uint32_t msgId,
            uint16_t fragIdx, uint16_t fragTotal,
            const uint8_t* ct, size_t n, uint8_t* out, size_t cap) {
  if (!ct || !out || n <= kTagLen) return 0;
  const size_t plen = n - kTagLen;
  if (plen > kPlainMax || cap < plen) return 0;

  AesKey k;
  keyExpand(k, key);
  uint8_t nc[kNonceLen];
  makeNonce(nc, src, msgId, fragIdx, fragTotal);

  // 先解出明文，才能对它算 MAC
  ctrXor(k, nc, ct, plen, out);

  uint8_t mac[16], s0[16], want[kTagLen];
  ccmMac(k, nc, out, plen, mac, s0);
  for (size_t i = 0; i < kTagLen; i++) want[i] = (uint8_t)(mac[i] ^ s0[i]);
  if (!tagEqual(want, ct + plen, kTagLen)) {
    memset(out, 0, plen);     // 别把未验证的明文留在缓冲里
    return 0;
  }
  return plen;
}

}  // namespace cryp
