// 槽与"上次启动成不成功"的状态 —— Launcher 的全部判断都从这里来
//
// 三个数（NVS namespace `plch`）：
//   try : Launcher 刚把 boot 切到 ota_1、还没等到用户固件报到
//   bad : 连续多少次"切过去了但没报到"
//   name/size : 最后一次刷进去的文件名与大小（界面上显示，代替不可用的 app_desc 版本）
//
// 为什么不用镜像里的 esp_app_desc 显示版本：Arduino 预编译库里的 desc 是固定的
// `arduino-lib-builder` / `esp-idf: v4.4.7`，跟 sketch 版本无关 —— 实测确认过，
// 所以只能记"刷进去时那个文件名"，它恰好带着版本号。
#pragma once

#include <esp_partition.h>
#include <stdint.h>
#include <stddef.h>

namespace slot {

struct Info {
    bool     valid = false;    // ota_1 里有合法 app 镜像（0xE9 + chip_id==5）
    uint32_t size  = 0;        // 最后一次刷入的字节数（NVS，没用镜像实测值）
    char     name[44] = {0};   // 最后一次刷入的文件名
};

void begin();                  // 打开 NVS（幂等）

uint8_t bad();                 // 连续失败次数
uint8_t tryFlag();

/* Launcher 每次启动调一次：上次切槽后没报到 → bad++，并把 try 清掉。
 * 返回累加后的 bad，方便界面直接显示。 */
uint8_t noteBoot();

/* 切槽前的记号。必须在 esp_ota_set_boot_partition 之前写。 */
void markTrying();

/* 用户固件报到时调（在 captalk 里）：try=0、bad=0。 */
void markHealthy();

/* 接收成功：把文件名/大小记下来。 */
void noteInstalled(const char* name, uint32_t size);

Info info();

const esp_partition_t* target();   // ota_1（用户固件槽）
const esp_partition_t* self();     // 当前运行槽（应为 ota_0）

/* 切到 ota_1 并重启。镜像不合法 / set_boot_partition 失败返回 false，不重启。 */
bool launchTarget();

/* 清空启动状态（bad=0, try=0），界面"清除失败计数"用 */
void reset();

}  // namespace slot
