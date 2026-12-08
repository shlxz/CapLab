/* ESP-NOW 传输层 —— CapTalk 的默认（也是唯一）绑定
 *
 * 只做"收发字节"。分片、ACK、重传全在 link/frag 里，换个传输不用改它。
 *
 * 两个必须知道的硬件事实：
 *   1. 单包 250B 硬上限，超了 `esp_now_send` 直接失败，不会自动分片。
 *   2. 连了 WiFi 之后信道被 AP 锁死。所以这里主动 `esp_wifi_set_channel`，
 *      并且**不连 AP**——两台设备信道一致才通。
 *
 * 接收回调跑在 WiFi 任务里，不能在里面做重活（malloc / 拼包 / 画屏）。
 * 只往环形队列里塞，主循环 poll() 取出来处理。
 */
#pragma once
#include <stdint.h>
#include <stddef.h>

namespace enow {

typedef void (*RecvFn)(const uint8_t* d, size_t n);

bool begin(uint8_t channel = 1);
void end();
bool up();

/* 广播发送。返回 true 只代表"进了发送队列"，不代表对方收到——
 * ESP-NOW 的发送结果在回调里，而这里刻意不暴露，因为协议层本来就按
 * "不可靠传输"处理（靠 ACK 兜）。 */
bool send(const uint8_t* d, size_t n);
bool sendBcast(const uint8_t* d, size_t n);

void setRecv(RecvFn f);
void poll();                 // 主循环调

/* 把一帧塞进接收队列，就像刚从空中收到。
 * 只用于单机自测（没有第二台设备时验证整条链路）。 */
void inject(const uint8_t* d, size_t n);

uint16_t selfId();           // MAC 后两字节，首次 begin 后有效
uint8_t  channel();

/* 只换信道，不重新初始化 ESP-NOW（扫信道找对端用）。
 * 注意必须同时改 peer 里的 channel：esp_now 的 peer 记录会记住信道，
 * 只调 esp_wifi_set_channel 的话广播还发在旧信道上，收也收不到。 */
bool setChannel(uint8_t ch);
float    txKbps();           // 粗估：已发字节 / 秒

struct Stats {
  uint32_t txOk = 0;         // 发送回调报成功
  uint32_t txFail = 0;       // 发送回调报失败（对方不在/信道不通）
  uint32_t txErr = 0;        // 重试后仍发不出去
  uint32_t txBusy = 0;       // 撞上发送队列满，等了一下才发出
  uint32_t rx = 0;
  uint32_t rxDrop = 0;       // 队列满 / 长度不对
  uint32_t bytes = 0;
  int32_t  lastErr = 0;      // 最近一次 esp_now_send 的返回码（诊断 C3 发不出去）
  int32_t  initRc = 0;       // begin() 里 esp_now_init / add_peer 的返回码
  int32_t  lastStatus = -1;  // 发送回调收到的原始状态值
};
Stats stats();

}  // namespace enow
