#include "espnow_tp.h"
#include <WiFi.h>
#include <esp_wifi.h>
#include <esp_now.h>
#include <string.h>

namespace enow {

static const uint8_t kBroadcast[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
/* 64 × 250B = 16KB。
 * 试过 128 格（32KB）：ESP-NOW 初始化直接拿不到资源、en 起不来——
 * 这块板子没有 PSRAM，内部 RAM 每一 KB 都是抢来的。
 * 64 格能装 40 片，够一条 1 秒语音；3 秒语音（121 片）在真机双发时
 * 由接收方主循环自己边收边处理，不受队列大小限制。 */
static constexpr int kQSize = 64;

struct Item {
  uint16_t len;
  uint8_t  data[250];
};

static Item             s_q[kQSize];
static volatile uint8_t s_head = 0;    // WiFi 任务写
static volatile uint8_t s_tail = 0;    // 主循环写
static RecvFn           s_cb = nullptr;
static uint16_t         s_selfId = 0;
static uint8_t          s_ch = 1;
static bool             s_up = false;
static Stats            s_st;
static uint32_t         s_t0 = 0;

// ---- 入队（WiFi 回调和自注入共用）----
static void enqueue(const uint8_t* data, int len) {
  if (len <= 0 || len > (int)sizeof(Item::data)) { s_st.rxDrop++; return; }
  uint8_t next = (uint8_t)((s_head + 1) % kQSize);
  if (next == s_tail) { s_st.rxDrop++; return; }   // 满了就丢，别在回调里阻塞
  memcpy(s_q[s_head].data, data, len);
  s_q[s_head].len = (uint16_t)len;
  s_head = next;
  s_st.rx++;
}

// ---- 回调 ----
static void onRecv(const uint8_t* mac, const uint8_t* data, int len) {
  (void)mac;
  enqueue(data, len);
}

static void onSent(const uint8_t* mac, esp_now_send_status_t status) {
  (void)mac;
  s_st.lastStatus = (int32_t)status;
  if (status == ESP_NOW_SEND_SUCCESS) s_st.txOk++;
  else                                s_st.txFail++;
}

static uint16_t macId() {
  uint8_t m[6];
  WiFi.macAddress(m);
  return (uint16_t)((uint16_t)m[4] | ((uint16_t)m[5] << 8));
}

// ---- 生命周期 ----
bool begin(uint8_t channel) {
  if (s_up) end();

  WiFi.mode(WIFI_STA);
  WiFi.disconnect();          // 不连 AP：连了信道就被 AP 锁死
  /* ★ 必须关掉 modem sleep。默认是 WIFI_PS_MIN_MODEM(=1)，STA 没连 AP 时
   *   没有 DTIM 可用，芯片按自己的节奏睡；这时 esp_now_send() 照样返回 OK，
   *   但帧在驱动里被丢掉，发送回调报 FAIL —— 现象就是"RX 完全正常、
   *   TX 100% 失败"，而 esp_wifi_get_channel/协议/发射功率全都看着没问题。
   *   S3 上这个坑不明显，C3 上必现。 */
  esp_wifi_set_ps(WIFI_PS_NONE);
  delay(120);

  {
    const esp_err_t ir = esp_now_init();
    s_st.initRc = (int32_t)ir;
    if (ir != ESP_OK) return false;
  }

  // 两台设备必须同信道。不设的话默认跟着 station 配置走（通常是 1）。
  esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE);
  s_ch = channel;

  esp_now_register_recv_cb(onRecv);
  esp_now_register_send_cb(onSent);

  esp_now_peer_info_t p;
  memset(&p, 0, sizeof p);
  memcpy(p.peer_addr, kBroadcast, 6);
  p.channel = channel;
  p.encrypt = false;
  p.ifidx   = WIFI_IF_STA;
  if (!esp_now_is_peer_exist(kBroadcast)) {
    const esp_err_t ar = esp_now_add_peer(&p);
    s_st.initRc = s_st.initRc * 1000 + (int32_t)ar;   // 千位存 init、个位存 add_peer
    if (ar != ESP_OK) { esp_now_deinit(); return false; }
  }

  s_selfId = macId();
  s_t0 = millis();
  s_head = s_tail = 0;
  s_up = true;
  return true;
}

bool setChannel(uint8_t ch) {
  if (!s_up || ch < 1 || ch > 13) return false;
  if (esp_wifi_set_channel(ch, WIFI_SECOND_CHAN_NONE) != ESP_OK) return false;
  s_ch = ch;
  esp_now_del_peer(kBroadcast);
  esp_now_peer_info_t p;
  memset(&p, 0, sizeof p);
  memcpy(p.peer_addr, kBroadcast, 6);
  p.channel = ch;
  p.encrypt = false;
  p.ifidx   = WIFI_IF_STA;
  return esp_now_add_peer(&p) == ESP_OK;
}

void end() {
  if (!s_up) return;
  esp_now_deinit();
  s_up = false;
}

bool up()      { return s_up; }
uint16_t selfId() { return s_selfId; }
uint8_t  channel() { return s_ch; }

bool sendBcast(const uint8_t* d, size_t n) {
  if (!s_up || !d || n == 0 || n > 250) return false;
  /* ESP-NOW 的发送队列很浅：连发几十片就回 NO_MEM（实测 4000B/20 片时
   * 有 26 片直接失败）。语音条 121 片连发时实测撞了 1085 次，
   * 所以这里必须限流：每片之间让 1ms 给 WiFi 栈排空。
   * 只重试 2 次——真发不出去就交给协议层重传，别在这儿死等。 */
  for (int attempt = 0; attempt < 2; attempt++) {
    esp_err_t e = esp_now_send(kBroadcast, d, n);
    s_st.lastErr = (int32_t)e;
    if (e == ESP_OK) {
      s_st.bytes += n;
      delay(2);           // 排空节奏：121 片 ≈ 242ms，让接收方主循环跟得上
      return true;
    }
    if (e != ESP_ERR_ESPNOW_NO_MEM && e != ESP_ERR_ESPNOW_IF) {
      s_st.txErr++;
      return false;
    }
    s_st.txBusy++;
    delay(2);
  }
  s_st.txErr++;
  return false;
}

bool send(const uint8_t* d, size_t n) { return sendBcast(d, n); }

void setRecv(RecvFn f) { s_cb = f; }

void inject(const uint8_t* d, size_t n) { enqueue(d, (int)n); }

void poll() {
  uint8_t buf[250];
  while (s_tail != s_head) {
    uint16_t n = s_q[s_tail].len;
    memcpy(buf, s_q[s_tail].data, n);
    s_tail = (uint8_t)((s_tail + 1) % kQSize);
    if (s_cb) s_cb(buf, n);       // 拷贝后再交出去，回调期间队列可继续写入
  }
}

float txKbps() {
  uint32_t ms = millis() - s_t0;
  if (!ms) return 0;
  return (float)s_st.bytes * 8.0f / (float)ms;
}

Stats stats() { return s_st; }

}  // namespace enow
