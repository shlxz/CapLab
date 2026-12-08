/* CapTalk 加密层主机自检（不需要板子）
 *
 * 这一层最怕的不是"跑不通"而是"两边各自跑通但对不上"：
 * 一台 Passport 加密、一台 Cardputer 解不开，现象是"完全没反应"，
 * 和"没开机"一模一样。所以判据必须是**跨实现**的：
 *
 *   1. AES-128 / SHA-256 对 FIPS-197、NIST 标准向量
 *   2. CCM 对 Python cryptography.AESCCM 生成的向量（同一组 key/nonce/明文
 *      必须解出同样的密文）—— 这是唯一的互通性证据
 *   3. 篡改 / 换位 / 换码 必须一律解不开（tag 真的起作用）
 *   4. 原地加密、边界长度、缓冲不足
 *
 * 编译（在 firmware5/ 或 firmware4/ 下）：
 *   g++ -std=gnu++17 -O1 -I src test/test_crypto_host.cpp src/crypto.cpp \
 *       -o test_crypto.exe && ./test_crypto.exe
 */
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <string>
#include <vector>

#include "../src/crypto.h"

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

// "00112233..." → 字节数组；返回字节数
static size_t unhex(const char* s, uint8_t* out, size_t cap) {
  size_t n = 0;
  int hi = -1;
  for (; *s; s++) {
    int v;
    const char c = *s;
    if (c >= '0' && c <= '9') v = c - '0';
    else if (c >= 'a' && c <= 'f') v = c - 'a' + 10;
    else if (c >= 'A' && c <= 'F') v = c - 'A' + 10;
    else if (c == ' ' || c == '\n') continue;
    else return (size_t)-1;
    if (hi < 0) hi = v;
    else {
      if (n >= cap) return (size_t)-1;
      out[n++] = (uint8_t)((hi << 4) | v);
      hi = -1;
    }
  }
  return n;
}

static bool eqHex(const uint8_t* got, size_t gn, const char* wantHex) {
  uint8_t want[512];
  const size_t wn = unhex(wantHex, want, sizeof want);
  return wn != (size_t)-1 && wn == gn && memcmp(got, want, gn) == 0;
}

// ================================================================ AES-128
static void testAes() {
  printf("\n[1] AES-128 正向加密（FIPS-197 附录 C.1）\n");
  uint8_t key[16], pt[16], ct[16];
  unhex("000102030405060708090a0b0c0d0e0f", key, sizeof key);
  unhex("00112233445566778899aabbccddeeff", pt, sizeof pt);
  cryp::aes128EncBlock(key, pt, ct);
  check("key=000102…0F, pt=001122…EEFF → 69c4e0d8…",
        eqHex(ct, 16, "69c4e0d86a7b0430d8cdb78070b4c55a"),
        hex(ct, 16).c_str());

  // 全零 key/明文（另一组常见的独立参照，用来抓 sbox/轮常数抄错）
  uint8_t zk[16] = {0}, zp[16] = {0};
  cryp::aes128EncBlock(zk, zp, ct);
  check("全零 key/明文 → 66e94bd4ef8a2c3b884cfa59ca342b2e",
        eqHex(ct, 16, "66e94bd4ef8a2c3b884cfa59ca342b2e"),
        hex(ct, 16).c_str());
}

// ================================================================ SHA-256
static void testSha() {
  printf("\n[2] SHA-256（NIST 向量，含 padding 两个分支）\n");
  uint8_t h[32];

  cryp::sha256((const uint8_t*)"abc", 3, h);
  check("sha256(\"abc\")", eqHex(h, 32,
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));

  cryp::sha256(nullptr, 0, h);
  check("sha256(\"\")", eqHex(h, 32,
        "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));

  /* 55/56/64 三个长度必须各测一次：
   * rest==56 时要多压一个块（0x80 落在第 56 字节、长度字段放不下），
   * 这个分支写错的话短消息全对、长消息全错，而配对码正好是短消息 ——
   * 只测 "abc" 永远发现不了。 */
  uint8_t a56[56];
  memset(a56, 'a', 56);
  cryp::sha256(a56, 56, h);
  check("sha256(56×'a')", eqHex(h, 32,
        "b35439a4ac6f0948b6d6f9e3c6af0f5f590ce20f1bde7090ef7970686ec6738a"));

  uint8_t a64[64];
  memset(a64, 'a', 64);
  cryp::sha256(a64, 64, h);
  check("sha256(64×'a')", eqHex(h, 32,
        "ffe054fe7ae0cb6dc65c3af9b61d5209f439851db43d0ba5997337df154668eb"));
}

// ================================================================ 密钥派生
static void testDerive() {
  printf("\n[3] 配对码 → 密钥（与 Python 侧同式）\n");
  uint8_t k[16];

  cryp::deriveKey(123456, k);
  check("derive(123456) == 78278f5edbdbc16e82ec2a998fa0493f",
        eqHex(k, 16, "78278f5edbdbc16e82ec2a998fa0493f"), hex(k, 16).c_str());

  cryp::deriveKey(1, k);
  check("derive(1) == 138520d4b73d240d0fea408ad49080ac",
        eqHex(k, 16, "138520d4b73d240d0fea408ad49080ac"), hex(k, 16).c_str());

  cryp::deriveKey(999999, k);
  check("derive(999999) == d34addc3424f81aec6e71cd0ab78ab28",
        eqHex(k, 16, "d34addc3424f81aec6e71cd0ab78ab28"), hex(k, 16).c_str());

  // 前导零也要区分：6 与 000006 是同一个码，06 与 60 不能撞
  uint8_t k6[16], k60[16];
  cryp::deriveKey(6, k6);
  cryp::deriveKey(60, k60);
  check("derive(6) != derive(60)", memcmp(k6, k60, 16) != 0);
}

// ================================================================ CCM 互通
/* 下面四条密文全部由 Python cryptography 的 AESCCM 生成：
 *   AESCCM(key, tag_length=8).encrypt(nonce13, pt, None)
 * nonce = src(2) | msgId(4) | fragIdx(2) | fragTotal(2) | 0xC7 0x01 0x00
 * 这不是"自己跟自己一致"，是**跨实现**一致 —— 唯一能证明互通的办法。 */
static void testCcmVectors() {
  printf("\n[4] CCM 交叉向量（对 Python cryptography.AESCCM）\n");
  uint8_t key[16];
  cryp::deriveKey(123456, key);

  struct Case { uint16_t src; uint32_t msgId; uint16_t fi, ft; const char* pt; const char* ct; const char* note; };
  const Case cases[] = {
    {0x1234, 0x12340001,   0,   3, "00",
     "971f981000c3cb7f50", "n=1（最小片）"},
    {0x1234, 0x12340001,   1,   3, "000102030405060708090a0b0c0d0e0f",
     "5c0cf9925b17f7ccd1f37c89f4981a96e6668ebcbc4a01ad", "n=16（整块边界）"},
    {0x1234, 0x12340001,   2,   3,
     "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
     "aa471a4d4e05db36a824cfe7ecc7cd674720e9bb2ba6d29c84", "n=17（块 + 1）"},
    {0x9ABC, 0x9ABC00FF, 124, 125,
     "030a11181f262d343b424950575e656c737a81888f969da4abb2b9c0c7ced5dce3eaf1f8ff060d141b222930373e454c535a61686f767d848b9299a0a7aeb5bcc3cad1d8dfe6edf4fb020910171e252c333a41484f565d646b727980878e959ca3aab1b8bfc6cdd4dbe2e9f0f7fe050c131a21282f363d444b525960676e757c838a91989fa6adb4bbc2c9d0d7dee5ecf3fa01080f161d242b323940474e555c636a71787f868d949ba2a9b0b7bec5ccd3dae1e8eff6fd040b121920272e353c",
     "be63cd313411225b50339ae7c21b0b7ec16eb13ce18c45820f8f3990d24cfa4584129689531f9d3848108296ff0f8ad2202cfe67b69fb24db385be1aafba3d62db59d3c7fcec947c8ec7015b33eaea6df46474baba80c0b3707977b4ea4e93b2b9fbdd1106314986006ad6f33e3cda99fde838ed2dbab9025fa3b5e8f4f72244d21023f4cea229ecf2021326d483d194865037f599a8d60ca9973ce91ddc090d6e1872317b090093a62b760e21c235e6dbbfaefae35c9096ef77cdd7d8a56c438026569cadb966e2",
     "n=192（满载片）"},
  };

  for (const auto& c : cases) {
    uint8_t pt[256], want[256], got[256], back[256];
    const size_t pn = unhex(c.pt, pt, sizeof pt);
    const size_t wn = unhex(c.ct, want, sizeof want);
    if (pn == (size_t)-1 || wn == (size_t)-1) { check(c.note, false, "向量解析失败"); continue; }

    const size_t gn = cryp::seal(key, c.src, c.msgId, c.fi, c.ft, pt, pn, got, sizeof got);
    char d[160];
    snprintf(d, sizeof d, "len %zu/%zu  %s", gn, wn, gn ? hex(got, gn).substr(0, 46).c_str() : "-");
    check(c.note, gn == wn && memcmp(got, want, wn) == 0, d);

    const size_t bn = cryp::open(key, c.src, c.msgId, c.fi, c.ft, want, wn, back, sizeof back);
    check("  同一片能解回原样", bn == pn && memcmp(back, pt, pn) == 0,
          bn == pn ? "" : "明文长度不符");
  }
}

// ================================================================ tag 真的在拦
static void testTamper() {
  printf("\n[5] 篡改 / 换位 / 换码 必须一律解不开\n");
  uint8_t key[16], key2[16];
  cryp::deriveKey(123456, key);
  cryp::deriveKey(654321, key2);

  uint8_t pt[64], ct[80], out[80];
  for (size_t i = 0; i < sizeof pt; i++) pt[i] = (uint8_t)(i * 11 + 5);
  const size_t cn = cryp::seal(key, 0x1234, 0x12340007, 3, 5, pt, sizeof pt, ct, sizeof ct);
  check("基线：正解", cryp::open(key, 0x1234, 0x12340007, 3, 5, ct, cn, out, sizeof out) == sizeof pt);

  // 改密文任意一位
  int caught = 0;
  for (int pos = 0; pos < (int)(sizeof pt); pos++) {
    uint8_t bad[80];
    memcpy(bad, ct, cn);
    bad[pos] ^= 0x01;
    if (cryp::open(key, 0x1234, 0x12340007, 3, 5, bad, cn, out, sizeof out) == 0) caught++;
  }
  char d[80];
  snprintf(d, sizeof d, "%d/%zu 个位置的翻转被拦下", caught, sizeof pt);
  check("改密文任一字节 → 0", caught == (int)sizeof pt, d);

  // 改 tag 任意一位
  caught = 0;
  for (size_t i = 0; i < cryp::kTagLen; i++) {
    uint8_t bad[80];
    memcpy(bad, ct, cn);
    bad[sizeof pt + i] ^= 0x80;
    if (cryp::open(key, 0x1234, 0x12340007, 3, 5, bad, cn, out, sizeof out) == 0) caught++;
  }
  check("改 tag 任一字节 → 0", caught == (int)cryp::kTagLen);

  // 整片挪位置（把第 3 片当第 4 片用）—— nonce 里带 fragIdx，必须失败
  check("第 3 片的密文冒充第 4 片 → 0",
        cryp::open(key, 0x1234, 0x12340007, 4, 5, ct, cn, out, sizeof out) == 0);
  // 换个 total 也不行
  check("换 fragTotal → 0",
        cryp::open(key, 0x1234, 0x12340007, 3, 6, ct, cn, out, sizeof out) == 0);
  // 换 msgId → 变成"另一条语音的第 3 片"
  check("换 msgId → 0",
        cryp::open(key, 0x1234, 0x12340008, 3, 5, ct, cn, out, sizeof out) == 0);
  // 换 src → 冒充别人发的
  check("换 src → 0",
        cryp::open(key, 0x9999, 0x12340007, 3, 5, ct, cn, out, sizeof out) == 0);
  // 配对码不同
  check("不同配对码 → 0",
        cryp::open(key2, 0x1234, 0x12340007, 3, 5, ct, cn, out, sizeof out) == 0);

  // 解不开时明文缓冲必须被抹掉，不能留下半截可用数据
  uint8_t bad2[80];
  memcpy(bad2, ct, cn);
  bad2[0] ^= 0xFF;
  memset(out, 0xCC, sizeof out);
  cryp::open(key, 0x1234, 0x12340007, 3, 5, bad2, cn, out, sizeof out);
  bool allZero = true;
  for (size_t i = 0; i < sizeof pt; i++) if (out[i] != 0) allZero = false;
  check("校验失败后不留未验证明文", allZero);
}

// ================================================================ 边界
static void testEdges() {
  printf("\n[6] 边界与原地加密\n");
  uint8_t key[16];
  cryp::deriveKey(123456, key);

  uint8_t buf[256], out[256];
  memset(buf, 0x5A, sizeof buf);

  check("n=0 → seal 返 0", cryp::seal(key, 1, 2, 0, 1, buf, 0, out, sizeof out) == 0);
  check("n=193（超满载片）→ 0",
        cryp::seal(key, 1, 2, 0, 1, buf, cryp::kPlainMax + 1, out, sizeof out) == 0);
  check("cap 不够 → 0",
        cryp::seal(key, 1, 2, 0, 1, buf, 10, out, 17) == 0);
  check("cap 正好够 → 18",
        cryp::seal(key, 1, 2, 0, 1, buf, 10, out, 18) == 10 + cryp::kTagLen);
  check("open n<=8（没有 tag）→ 0",
        cryp::open(key, 1, 2, 0, 1, out, cryp::kTagLen, buf, sizeof buf) == 0);

  /* 原地加密：frag.cpp 里就是直接把 txData_ 的一段加密进栈上的帧缓冲，
   * 但将来若有人改成"就地加密"（out == pt），也不能因为 CTR 读后写
   * 把明文破坏掉。
   * ⚠ 唯一要小心的是 MAC 必须在加密**之前**算完 —— 上面 seal 已经保证。 */
  uint8_t a[256], b[256];
  for (size_t i = 0; i < 100; i++) a[i] = b[i] = (uint8_t)(i * 3 + 1);
  const size_t n1 = cryp::seal(key, 7, 8, 1, 2, a, 100, a, sizeof a);        // 原地
  const size_t n2 = cryp::seal(key, 7, 8, 1, 2, b, 100, out, sizeof out);    // 分离
  check("原地加密 == 分离加密", n1 == n2 && memcmp(a, out, n1) == 0);

  // 满载片往返
  for (size_t i = 0; i < cryp::kPlainMax; i++) buf[i] = (uint8_t)(i ^ 0x3C);
  uint8_t ct[256], pt[256];
  const size_t cn = cryp::seal(key, 0xFFFF, 0xFFFFFFFF, 0xFFFF, 0xFFFF, buf, cryp::kPlainMax, ct, sizeof ct);
  const size_t pn = cryp::open(key, 0xFFFF, 0xFFFFFFFF, 0xFFFF, 0xFFFF, ct, cn, pt, sizeof pt);
  check("满载片 + 全 F 头字段往返", cn == cryp::kPlainMax + cryp::kTagLen &&
        pn == cryp::kPlainMax && memcmp(pt, buf, cryp::kPlainMax) == 0);

  /* 192 字节明文 → 200 字节密文，正好是 proto::MAX_BODY。
   * 这个相等关系是分片层"载荷刚好不溢出"的前提，改任何一个都得同步。 */
  check("满载片密文 == proto::MAX_BODY(200)", cn == 200);
}

// ================================================================ main
int main() {
  setbuf(stdout, nullptr);
  printf("CapTalk 加密层主机自检\n");
  testAes();
  testSha();
  testDerive();
  testCcmVectors();
  testTamper();
  testEdges();

  printf("\n================================\n");
  printf("通过 %d，失败 %d\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}
