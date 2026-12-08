/* CapTalk 应用层加密（AES-128-CCM*，M=8，L=2）
 *
 * 为什么是应用层而不是 ESP-NOW 自带的 LMK 加密：
 *   ESP-NOW 的加密只对**单播 peer** 生效，广播帧（M1 阶段全部走
 *   FF:FF:FF:FF:FF:FF）根本没地方放 LMK。而广播是"插上就通"的前提，
 *   不能为了加密牺牲它。所以加密必须自己做在载荷上：
 *     - 8 字节公共头（magic/ver/type/flags/src/group）保持**明文**，
 *       接收端不解密就能先按 group 过滤丢包 —— 否则全世界的同款设备
 *       都要为你这一条解密 121 片才知道"不是我这组的"。
 *     - 只加密 DATA 的 body。ACK 里只有 msgId 和位图，没有隐私内容，
 *       保持明文可以让中继和丢包判据继续工作。
 *
 * 为什么是 CCM* 而不是 CBC/CTR 裸用：
 *   分片层每一片都可能被丢、被重排、被中继转两次。裸 CTR 没有任何
 *   完整性保护：一片被换成上一条消息的同位置密文，接收端拼出来的语音
 *   是两段杂音，而协议层完全"正常"。CCM 的 8 字节 tag 让每一片自带
 *   "这片是不是原样"的判据，篡改概率 2^-64。
 *
 * 为什么 nonce 可以一个字节都不占载荷：
 *   nonce 全部由**帧头里已有的字段**派生（src / msgId / fragIdx / fragTotal）。
 *   把第 5 片挪到第 6 片的位置 → nonce 变了 → tag 校验失败 → 丢弃。
 *   代价：nonce 不能带随机数，所以**重放无法在密码层阻止**，只能靠
 *   分片层已有的 64 槽 msgId 去重表（见 frag.cpp `seenBefore`）。
 *
 * 纯 C++，不依赖 Arduino / mbedtls —— 因为它必须能在主机上用 g++ 跑
 * 自测向量（firmware5/test/test_crypto_host.cpp），和 Python 的 AESCCM
 * 解出同样的字节。只有一份实现时它随时能自欺欺人。
 */
#pragma once
#include <stdint.h>
#include <stddef.h>

namespace cryp {

constexpr size_t kKeyLen   = 16;   // AES-128
constexpr size_t kTagLen   = 8;    // 2^-64 伪造概率，半双工语音够用
constexpr size_t kNonceLen = 13;   // L=2 → 明文上限 65535，一片 192 远够
constexpr size_t kPlainMax = 192;  // 单片明文上限（200 载荷 - 8 tag）

/* 6 位数字配对码 → 密钥。
 * code 取 000001..999999（0 表示"不加密"，调用方自己判断）。
 * 用 SHA-256 而不是直接拿 4 字节当密钥：直接塞的话 10^6 个码只填满
 * 密钥空间的一小片，且高位恒定，肉眼能从密钥里读出配对码。
 *
 * ⚠ 诚实说明：6 位数字只有 20 bit 熵。这挡的是"隔壁装同一个固件、
 *   拿默认明文模式听你"这种情况，不是专业对手。真要抗离线爆破
 *   得上 128 bit 随机码，但那就得扫码或传文件了，跟三键设备不兼容。 */
void deriveKey(uint32_t code, uint8_t key[kKeyLen]);

/* 封一片：pt[n] → out[n + 8]。返回密文长度，0 表示参数非法。
 * out 和 pt 可以是同一块内存（原地加密）。 */
size_t seal(const uint8_t key[kKeyLen], uint16_t src, uint32_t msgId,
            uint16_t fragIdx, uint16_t fragTotal,
            const uint8_t* pt, size_t n, uint8_t* out, size_t cap);

/* 解一片：ct[n] → out[n - 8]。返回明文长度，0 表示**校验失败**（tag 不符）。
 * n 必须 >= 9（至少 1 字节明文 + 8 字节 tag）。 */
size_t open(const uint8_t key[kKeyLen], uint16_t src, uint32_t msgId,
            uint16_t fragIdx, uint16_t fragTotal,
            const uint8_t* ct, size_t n, uint8_t* out, size_t cap);

// ── 基础件：主机自测单独验标准向量用，业务代码不该直接调 ──
void sha256(const uint8_t* d, size_t n, uint8_t out[32]);
void aes128EncBlock(const uint8_t key[kKeyLen], const uint8_t in[16], uint8_t out[16]);

}  // namespace cryp
