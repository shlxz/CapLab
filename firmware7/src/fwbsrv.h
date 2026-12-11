// Passport 侧：FWB 接收 → 写进"另一个" app 槽
//
// 为什么必须写另一个槽：esp_ota_write 只能写非运行分区。写自己正在跑的那个槽，
// 擦除的瞬间就在擦正在执行的代码 → 立刻崩。所以 A/B 双槽是硬前提（M1 分区手术）。
//
// 安全闸门（默认关闭）：
//   `fwb arm` 才接受固件，默认 120 秒窗口，超时自动关。
//   没 arm 时任何 HELLO 都被 A_REJECT，日常聊天完全不受影响。
//
// 三层校验里的前两层在 fwb 内部（帧 CRC、块 bitmap），这一层负责：
//   · 镜像头检查（首字节 0xE9、chip_id==5）
//   · esp_ota_end 让 IDF 校验整包结构与校验和
//   · **读回分区算 SHA-256 与 HELLO 里的对拍** —— 这是唯一能证明"真的写进去了"的一层
//
// ⚠ 真正危险的只有**esp_ota_* / esp_partition_read 正在执行的那一小段**（cache 被禁）。
//   写操作跑在 WiFi 任务里，一次几毫秒，中间有大量空档 —— 主循环在空档里画进度条
//   是安全的。所以界面的重绘闸门是 inFlash()（"此刻正在动 flash"），
//   busy()（"整场传输进行中"）只用于别的地方。

#pragma once

#include <stdint.h>
#include <stddef.h>

namespace fwbsrv {

void init();

// 进入接收态窗口（毫秒）。只在这个窗口内接受固件。
void arm(uint32_t windowMs = 120000);
void disarm();
bool armed();
uint32_t armLeftSec();      // 剩余秒数（未 arm 返回 0），给界面显示倒计时

// 进度（给接收中的整屏提示用）
uint32_t rxDone();          // 已确认写入的字节数
uint32_t rxTotal();         // 本次镜像总字节（未开始为 0）

/* 发送端在 HELLO 里声明的文件名。接收页把它显示出来 ——
 * "正在写入 ota_1" 和 "正在写入 FoloToy-AI-Passport-tv.bin" 是两种完全不同的
 * 可信度：后者一眼就能看出是不是点错了文件。 */
const char* rxName();

// 终态（给结果提示用）：0 = 无结论 / 1 = 校验通过已切槽 / 2 = 校验失败未切槽 /
//                       3 = 中断 / 4 = 镜像会把分区表换掉，拒绝切槽
/* ⚠ 前缀必须带 S：`R_OK` 是 newlib <sys/stat.h> 里的权限宏，直接用会被
 * 预处理器替成 4，报的错是"expected unqualified-id before numeric constant"，
 * 位置指在枚举上，完全看不出真正原因（编译踩过）。 */
enum : uint8_t { RS_NONE = 0, RS_VERIFIED = 1, RS_BADSHA = 2, RS_ABORTED = 3,
                 RS_UNSAFE = 4 };
uint8_t lastResult();

// 整场传输进行中（HELLO 之后到终态之前）
bool busy();

/* 此刻正在动 flash（正在执行 esp_ota_* / esp_partition_read）。
 * 只有这一个窗口里主循环不许碰 flash 里的任何东西（字体表、常量）。
 * 由 WiFi 任务里的 sink 置位/清零，主循环只读。 */
bool inFlash();

// 在 enow 收帧分发处调用。返回 true = 这帧属于 FWB，已被吃下
bool onFrame(const uint8_t* d, size_t n, uint32_t nowMs);

// 主循环调用：发 ACK、处理部分块超时、arm 窗口超时
void poll(uint32_t nowMs);

// 串口诊断 `fwb`：一行 `fwb ...`（口径见计划书 4.6）
void cmdStat();

}  // namespace fwbsrv
