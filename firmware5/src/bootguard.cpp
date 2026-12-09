#include "bootguard.h"

#include <Arduino.h>
#include <Preferences.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>

namespace bootguard {
namespace {

constexpr const char* NS = "capboot";
constexpr uint8_t  SLOT_NONE = 0xFF;
constexpr uint32_t REPROBE_MS = 500;   // 等 flash 稳定后再切槽重启

bool     s_done = false;      // early() 已执行（只允许一次）
bool     s_pending = false;   // 当前槽还没被认定为可用
uint8_t  s_cur = SLOT_NONE;
uint8_t  s_lslot = SLOT_NONE;
uint8_t  s_bad = 0;
uint32_t s_firstMs = 0;
uint32_t s_reprobeAt = 0;
bool     s_rebooting = false;

// 槽号 ↔ 分区：本工程的 app0 就是 ota_0(0x20000)，ota_1 是 ota_1(0x1A0000)
const esp_partition_t* partOf(uint8_t slot) {
  if (slot > 1) return nullptr;
  return esp_partition_find_first(
      ESP_PARTITION_TYPE_APP,
      (esp_partition_subtype_t)(ESP_PARTITION_SUBTYPE_APP_OTA_0 + slot), nullptr);
}

uint8_t slotOf(const esp_partition_t* p) {
  if (!p) return SLOT_NONE;
  const esp_partition_subtype_t sub = (esp_partition_subtype_t)p->subtype;
  if (sub >= ESP_PARTITION_SUBTYPE_APP_OTA_0 && sub <= ESP_PARTITION_SUBTYPE_APP_OTA_1)
    return (uint8_t)(sub - ESP_PARTITION_SUBTYPE_APP_OTA_0);
  return SLOT_NONE;
}

void save() {
  Preferences p;
  if (!p.begin(NS, false)) return;
  p.putUChar("lslot", s_lslot);
  p.putUChar("bad", s_bad);
  p.end();
}

}  // namespace

void early() {
  if (s_done) return;
  s_done = true;
  s_firstMs = millis();

  s_cur = slotOf(esp_ota_get_running_partition());

  Preferences p;
  if (p.begin(NS, false)) {
    s_lslot = p.getUChar("lslot", SLOT_NONE);
    s_bad   = p.getUChar("bad", 0);
    p.end();
  }

  /* 第一次启用本机制：还不知道哪个槽可用，只能把当前这个记下来。
   * （所以升级到带 bootguard 的这版时，先让它跑满 COMMIT_MS 再刷别的。） */
  if (s_lslot == SLOT_NONE) {
    s_pending = true;
    Serial.printf("bootguard init: cur=%d（先跑满 %lums 再算可用）\n",
                  (int)s_cur, (unsigned long)COMMIT_MS);
    return;
  }

  if (s_cur == s_lslot) {
    if (s_bad) { s_bad = 0; save(); }
    return;
  }

  /* 正在跑的不是已知可用的槽 = 刚被刷进来的那一版 */
  if (s_bad < 255) s_bad++;
  Serial.printf("bootguard: cur=%d lslot=%d bad=%u/%u\n",
                (int)s_cur, (int)s_lslot, (unsigned)s_bad, (unsigned)MAX_BAD);

  if (s_bad >= MAX_BAD) {
    const esp_partition_t* go = partOf(s_lslot);
    if (!go) {
      Serial.println("bootguard: 回滚目标分区不存在，放弃（保持现状）");
      save();
      return;
    }
    Serial.printf("bootguard 回滚 -> 槽 %d @0x%06lx\n", (int)s_lslot, (unsigned long)go->address);
    Serial.flush();
    if (esp_ota_set_boot_partition(go) == ESP_OK) {
      s_bad = 0;
      save();
      s_rebooting = true;
      s_reprobeAt = millis() + REPROBE_MS;
      return;   // 重启在 poll() 里做，先让串口把话说完
    }
    Serial.println("bootguard: set_boot_partition 失败，保持现状");
    save();
    return;
  }

  s_pending = true;
  save();
}

void poll(uint32_t nowMs) {
  if (s_rebooting) {
    if ((int32_t)(nowMs - s_reprobeAt) >= 0) {
      Serial.println("bootguard 重启回可用槽");
      Serial.flush();
      delay(30);
      ESP.restart();
    }
    return;
  }
  if (!s_pending) return;
  if ((uint32_t)(nowMs - s_firstMs) < COMMIT_MS) return;

  s_pending = false;
  s_lslot = s_cur;
  s_bad = 0;
  save();
  Serial.printf("bootguard: 槽 %d 认定为可用\n", (int)s_cur);
}

void cmdStat() {
  Serial.printf("boot cur=%d lslot=%d bad=%u/%u pending=%d committed=%d\n",
                (int)s_cur, (int)s_lslot, (unsigned)s_bad, (unsigned)MAX_BAD,
                s_pending ? 1 : 0, (s_pending || s_rebooting) ? 0 : 1);
}

}  // namespace bootguard
