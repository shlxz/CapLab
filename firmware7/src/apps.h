// 分区/应用视图 —— Launcher 的"内容"从哪来
//
// ⚠ 为什么不用镜像里的 esp_app_desc 显示名字和版本：Arduino 的预编译框架把
//   desc 写死成 `arduino-lib-builder` / `esp-idf: v4.4.7`（实测读回确认过两次：
//   ota_1 和 app0 的描述区一模一样），跟 sketch 版本毫无关系。
//   所以名字/版本只能记"刷进来时那个文件名"，恰好带着版本号 —— 这是本机唯一可信的元数据。
#pragma once
#include <esp_partition.h>
#include <stdint.h>
#include <stddef.h>

namespace apps {

struct App {
    const esp_partition_t* p = nullptr;
    bool     self  = false;      // 就是 Launcher 自己（只读，不许删）
    bool     valid = false;      // 0xE9 + chip_id==5
    uint32_t size  = 0;          // 分区容量
    char     label[16] = {0};    // 分区 label
    char     name[44]  = {0};    // 最后一次刷入的文件名（NVS）
    char     ver[16]   = {0};    // 从文件名抠出来的版本号
};

struct Part {
    char     label[16] = {0};
    uint8_t  type = 0, sub = 0;
    uint32_t addr = 0, size = 0;
};

// 枚举所有 app 分区（app0 / ota_1）。返回写进 out 的条数。
int list(App* out, int max);

// 枚举所有分区（含 nvs / otadata / spiffs），给"分区"页用。
int parts(Part* out, int max);

// 从文件名里抠版本号（`CapTalk-Passport-0.4.9-app.bin` → `0.4.9`）。
// 找不到返回 false，out 置空串。
bool verOf(const char* filename, char* out, size_t n);

// 卸载目标槽：擦掉镜像头 4KB（= 这个槽不再有可启动镜像），并清掉 NVS 记账。
// 只允许对 ota_1 做，绝不碰 Launcher 自己。
bool uninstall();

// 目标槽的 App 视图（含 NVS 里的名字/版本）
App installed();

}  // namespace apps
