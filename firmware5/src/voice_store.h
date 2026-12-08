// 语音存档：把收到的语音落到 flash，让历史里的语音条能重播。
//
// 为什么不用 NVS / 文件系统：NVS 一个 key 上限 ~4000 字节，一条语音 24KB 塞不进；
// SPIFFS 要挂载、要 4KB 粒度、还要额外的文件系统开销，而这里的需求简单到只需要
// "按 24KB 一槽顺序写、按 msgId 找回来"。
//
// 分区：partitions.csv 里那个 5.1MB 的 `spiffs` 区（0x320000）从移植到现在一直空着。
// 裸读写直接用它，不挂载任何文件系统 —— 也就不占 RAM、不掉启动速度。
//
// 一槽 = 6 个 4KB 扇区 = 24576 字节，装 24KB 语音（24000B）+ 16B 头正好。
#pragma once
#include <stdint.h>
#include <stddef.h>

namespace vstore {

bool begin();          // 找分区 + 扫头建索引；失败也不致命（只是不能重播）
bool ready();

/* 存一条。msgId 用来回查，durMs 是时长（写头里，重播时不用再算）。
 * ⚠ 会擦 6 个扇区，实测 150~250ms。**别在播放或录音中间调**，会饿死 I2S。 */
bool save(uint32_t msgId, const uint8_t* d, size_t n, uint16_t durMs);

/* 读回一条。返回实际长度（0 = 没有 / 校验失败）。
 * 校验失败要能和"没存过"区分开：前者是数据被覆盖了，后者是压根没存。 */
size_t load(uint32_t msgId, uint8_t* out, size_t cap, uint16_t* durMs);

bool has(uint32_t msgId);
int  count();          // 已存条数
int  capacity();       // 总槽数
void info(char* out, size_t cap);   // 一行诊断，给 stat / 串口用

}  // namespace vstore
