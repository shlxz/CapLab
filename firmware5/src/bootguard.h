// bootguard.h —— 起不来的新固件自动回滚到上一个可用槽
//
// 为什么需要它：A/B 双槽只保证"写坏不影响运行"，不保证"能跑起来"。
// `esp_ota_end` + 读回 SHA-256 只验字节，验不出"这版固件一进 setup 就 panic"。
// Arduino-ESP32 预编译 bootloader 的 `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE` 是关的，
// 所以只能用应用层兜底：
//
//   · 已知可用槽（lslot）存在 NVS `capboot` 里
//   · 每次开机对比"正在跑的槽"与 lslot，不一致就记一次失败（bad++）
//   · bad 累积到 BOOTGUARD_MAX_BAD → 把 boot 切回 lslot 并重启
//   · 连续跑满 BOOTGUARD_COMMIT_MS 才把当前槽认定为可用（lslot = cur, bad = 0）
//
// 边界：本机制**要求新固件至少能跑到 setup() 的第一行**。整包校验不过、
// 或者刷进来的是别人的 app（不含这段代码），它保护不了 —— 那种情况仍需 USB。
#pragma once
#include <stdint.h>

namespace bootguard {

// 起得来但反复 panic 时，最多试几次（含首次）
constexpr uint8_t  MAX_BAD   = 3;
// 连续运行多久才认为这版固件"能用"（毫秒）
constexpr uint32_t COMMIT_MS = 10000;

// setup() 最开头调用：读 NVS、必要时回滚并重启（不返回）
void early();
// loop() 里调用：跑够 COMMIT_MS 就把当前槽登记为可用
void poll(uint32_t nowMs);
// `boot` 命令用：打印当前判定状态
void cmdStat();

}  // namespace bootguard
