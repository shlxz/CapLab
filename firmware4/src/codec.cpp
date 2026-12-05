#include "codec.h"

namespace codec {

uint8_t ulawEncode(int16_t pcm) {
  constexpr int BIAS = 0x84;
  constexpr int CLIP = 32635;

  int sign = (pcm >> 8) & 0x80;
  int v = sign ? -pcm : pcm;
  if (v > CLIP) v = CLIP;
  v += BIAS;

  int exponent = 7;
  for (int mask = 0x4000; exponent > 0 && (v & mask) == 0; mask >>= 1) exponent--;
  int mantissa = (v >> (exponent + 3)) & 0x0F;

  return (uint8_t)~(sign | (exponent << 4) | mantissa);
}

int16_t ulawDecode(uint8_t u) {
  u = (uint8_t)~u;
  int t = ((u & 0x0F) << 3) + 0x84;
  t <<= (u & 0x70) >> 4;
  return (int16_t)((u & 0x80) ? (0x84 - t) : (t - 0x84));
}

size_t encode(const int16_t* src, size_t n, uint8_t* dst) {
  for (size_t i = 0; i < n; i++) dst[i] = ulawEncode(src[i]);
  return n;
}

void decode(const uint8_t* src, size_t n, int16_t* dst) {
  for (size_t i = 0; i < n; i++) dst[i] = ulawDecode(src[i]);
}

}  // namespace codec
