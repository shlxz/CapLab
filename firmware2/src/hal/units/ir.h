// 红外 Unit（Grove 口的两根线：一根收、一根发）
//
// 为什么不用第三方 IRremote 库：
//   * IRremote 默认按 Arduino 的定时器/中断分配来抢资源，和本工程的 RMT 采集
//     （sub-GHz 重放用 RMT_CHANNEL_0）容易打架；
//   * 它自带的协议表对我们只需要 NEC 一个协议来说太重，还会把 38 kHz 载波
//     写死在 PWM 通道上，而 Grove 口的 TX 是普通 GPIO，没有 LEDC 绑定。
// 这里只做三件事：边沿采集 → NEC 解码 → RMT 带载波重发。
//
// 硬件事实（2026-11-29 实测）：
//   * RX = GPIO2（Grove 的 SDA 线）。按遥控器 3 秒记到 350 个边沿，静止时为 0。
//   * TX = GPIO1（SCL 线），推测值，实机未接示波器确认，故发送失败不算致命错误。
//   * 红外接收头输出是**低电平有效**：收到 38 kHz 载波时输出低，空闲为高。
//     所以“有载波的一段”在采集缓冲里是 lvl == 0，解码与重发都按这个约定。
#pragma once
#include <stdint.h>

namespace hal {
namespace ir {

// 一帧 NEC 最多 34 个脉冲段（帧头 2 + 32 位 × 2），留 4 倍余量给带重复码的遥控器
constexpr int MAX_PULSES = 160;

struct Frame {
    uint8_t  n = 0;                 // 段数
    uint16_t dur[MAX_PULSES] = {0};  // 每段时长（微秒）
    uint8_t  lvl[MAX_PULSES] = {0};  // 该段电平：0 = 有载波（接收头拉低）

    bool     nec  = false;          // 是否解出标准 NEC
    uint32_t data = 0;              // NEC 32 位原始值（LSB first）
    uint8_t  addr = 0;              // 地址字节
    uint8_t  cmd  = 0;              // 命令字节
    bool     addrExt = false;       // 地址高字节是 ~addr 还是扩展地址
    uint16_t edges = 0;             // 采集时的总边沿数（含被丢弃的毛刺）
};

bool begin();          // 占用 Grove 口为 GPIO 模式（RX 上拉、TX 高阻）
void end();            // 归还总线给 I2C
bool held();           // 当前是否占着 Grove 口

void arm();            // 开始等遥控器
void disarm();
bool armed();
uint16_t pulses();     // 当前缓冲里已有多少段
uint32_t edges();

// 主循环必须调用：静默 45 ms 即判定一帧结束，搬到 last() 并自动 disarm。
// 返回 true 表示这一轮刚好收到一帧。
bool poll();

const Frame& last();
bool has();

bool send(const Frame& f, bool allowTx);   // 38 kHz 载波重发；返回是否成功
const char* sendHint();

}  // namespace ir
}  // namespace hal
