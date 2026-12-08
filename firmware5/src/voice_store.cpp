#include "voice_store.h"

#ifdef ARDUINO
#include <Arduino.h>
#define VLOG Serial.printf
#else
#define VLOG printf
#endif
#include <esp_partition.h>
#include <string.h>
#include <stdio.h>

namespace vstore {
namespace {

constexpr uint32_t kMagic  = 0x31535643u;   // 'CVS1' 小端
constexpr int      kSlotSz = 24576;         // 6 扇区；24000B 语音 + 16B 头
constexpr int      kIdxMax = 96;            // 索引表上限（RAM 96×8 = 768B）

/* 头 16 字节。crc 用 Fletcher-16：比 CRC32 便宜，够抓"被下一条覆盖了一半"。
 * 长度也进校验：零填充的槽如果只比 crc 会被当成有效空槽。 */
struct Head {
  uint32_t magic;
  uint32_t msgId;
  uint16_t len;
  uint16_t dur;
  uint16_t crc;
  uint16_t rsv;
};

struct Idx {
  uint32_t msgId;
  int16_t  slot;
};

const esp_partition_t* s_part = nullptr;
int      s_slots = 0;
int      s_next  = 0;      // 下一个要写的槽（环形）
Idx      s_idx[kIdxMax];
int      s_n = 0;          // 索引里有效条数

uint16_t fletcher(const uint8_t* d, size_t n) {
  uint16_t a = 0, b = 0;
  for (size_t i = 0; i < n; i++) { a = (uint16_t)((a + d[i]) % 255); b = (uint16_t)((b + a) % 255); }
  return (uint16_t)((b << 8) | a);
}

int find(uint32_t msgId) {
  for (int i = 0; i < s_n; i++)
    if (s_idx[i].msgId == msgId) return i;
  return -1;
}

void idxPush(uint32_t msgId, int slot) {
  const int k = find(msgId);
  if (k >= 0) { s_idx[k].slot = (int16_t)slot; return; }
  if (s_n < kIdxMax) { s_idx[s_n].msgId = msgId; s_idx[s_n].slot = (int16_t)slot; s_n++; return; }
  // 满了就整体前移一格，丢最老的
  memmove(&s_idx[0], &s_idx[1], sizeof(Idx) * (kIdxMax - 1));
  s_idx[kIdxMax - 1].msgId = msgId;
  s_idx[kIdxMax - 1].slot = (int16_t)slot;
}

}  // namespace

bool ready() { return s_part != nullptr; }
int  count() { return s_n; }
int  capacity() { return s_slots; }

bool begin() {
  s_part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                    ESP_PARTITION_SUBTYPE_DATA_SPIFFS, nullptr);
  if (!s_part) { VLOG("[vstore] 找不到 spiffs 分区\n"); return false; }
  s_slots = (int)(s_part->size / kSlotSz);
  if (s_slots <= 0) { s_part = nullptr; return false; }

  /* 扫一遍建索引。84 个头 × 16B，读一次约 10ms，开机做一次无所谓。
   * 扫到的顺序就是槽序，而槽是环形写的 —— 所以最后一个有效槽的下一格
   * 才是"最老"的那个，从那里续写正好先覆盖最旧的数据。 */
  int lastValid = -1;
  for (int i = 0; i < s_slots; i++) {
    Head h;
    if (esp_partition_read(s_part, (size_t)i * kSlotSz, &h, sizeof h) != ESP_OK) continue;
    if (h.magic != kMagic) continue;
    if (h.len == 0 || h.len > kSlotSz - (int)sizeof(Head)) continue;
    idxPush(h.msgId, i);
    lastValid = i;
  }
  s_next = (lastValid + 1) % s_slots;

  VLOG("[vstore] ok 槽=%d 已存=%d next=%d\n", s_slots, s_n, s_next);
  return true;
}

bool has(uint32_t msgId) { return s_part && find(msgId) >= 0; }

bool save(uint32_t msgId, const uint8_t* d, size_t n, uint16_t durMs) {
  if (!s_part || !d || n == 0) return false;
  if (n > (size_t)(kSlotSz - (int)sizeof(Head))) {
    VLOG("[vstore] 存不下 %uB\n", (unsigned)n);
    return false;
  }
  const int slot = s_next % s_slots;
  const size_t off = (size_t)slot * kSlotSz;

  /* 先擦后写。擦 6 个扇区要 150~250ms —— 调用方必须保证此刻没在录/没在放，
   * 否则 I2S 断供（录音丢字、放音破音）。main 里的调度就是按这条设计的。 */
  if (esp_partition_erase_range(s_part, off, kSlotSz) != ESP_OK) {
    VLOG("[vstore] 擦除失败 slot=%d\n", slot);
    return false;
  }
  Head h{kMagic, msgId, (uint16_t)n, durMs, fletcher(d, n), 0};
  if (esp_partition_write(s_part, off, &h, sizeof h) != ESP_OK) return false;
  if (esp_partition_write(s_part, off + sizeof h, d, n) != ESP_OK) return false;

  idxPush(msgId, slot);
  s_next = (slot + 1) % s_slots;
  return true;
}

size_t load(uint32_t msgId, uint8_t* out, size_t cap, uint16_t* durMs) {
  if (!s_part || !out) return 0;
  const int k = find(msgId);
  if (k < 0) return 0;
  const int slot = s_idx[k].slot;
  const size_t off = (size_t)slot * kSlotSz;
  Head h;
  if (esp_partition_read(s_part, off, &h, sizeof h) != ESP_OK) return 0;
  if (h.magic != kMagic || h.len == 0 || h.len > cap) return 0;
  if (esp_partition_read(s_part, off + sizeof h, out, h.len) != ESP_OK) return 0;
  if (fletcher(out, h.len) != h.crc) {
    /* 校验不过：槽被后来的写入覆盖了，或掉电写了一半。和"没存过"不是一回事。 */
    VLOG("[vstore] 校验失败 id=%08X slot=%d\n", (unsigned)msgId, slot);
    return 0;
  }
  if (durMs) *durMs = h.dur;
  return h.len;
}

void info(char* out, size_t cap) {
  snprintf(out, cap, "vstore %s slots=%d n=%d next=%d",
           s_part ? "ok" : "off", s_slots, s_n, s_next);
}

}  // namespace vstore
