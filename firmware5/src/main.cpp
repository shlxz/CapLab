/* CapTalk Passport —— AI Passport（FoloToy / ESP32-C3）上的 ESP-NOW 聊天/对讲固件
 *
 * 和 Cardputer ADV 版（firmware4）是同一套协议、同一套链路层，但交互彻底不同：
 *
 *   Cardputer：有键盘 → 打字聊天是主线，语音是附加功能
 *   Passport ：只有三颗键（上/下/确定，而且共用一根 ADC 引脚）→ **发不了长文本**
 *
 * 所以这一版把主线换成了「语音对讲 + 快捷短句」：
 *   · 按住确定 = 说话（按下就开始录，不是等长按判定，否则前 500ms 白说）
 *   · 松开 = 发送；不足 0.4 秒当点击，用来打开短句面板
 *   · 短句面板：上下选、确定发。12 条常用话，可串口改
 *   · 收到语音自动播（可穿戴设备看不见屏幕的时候，声音才是通知）
 *
 * 另外三条硬约束决定了代码形状：
 *   1. **没有 PSRAM**：400KB SRAM 里 WiFi 栈就要吃掉一大块，所以没有整屏 canvas，
 *      也没有 32 条 × 长文本的历史。历史和草稿都落 NVS。
 *   2. **C3 只有单核 RISC-V 160MHz**：整帧重绘要包 startWrite/endWrite，
 *      并且只在脏标记或 250ms 兜底时才画。
 *   3. **音频寄存器表没法在没硬件时验证**：areg/ard/amic 三个命令就是为现场校准留的。
 */
#include <Arduino.h>
#include <Preferences.h>
#include <Wire.h>
#include <math.h>
#include <string.h>

#include "audio.h"
#include "bsp.h"
#include "btn.h"
#include "cfg.h"
#include "codec.h"
#include "lcd.h"
#include "link/espnow_tp.h"
#include "link/frag.h"
#include "proto.h"
#include "ui.h"

// ═══════════════════════════════════════════════════════════
// 配置（NVS 命名空间 captalk）
// ═══════════════════════════════════════════════════════════
static Preferences s_prefs;

static uint16_t s_group   = 427;
static uint8_t  s_chan    = 1;
static int      s_vol     = 70;
static uint16_t s_sleepSec = 30;
static uint8_t  s_bright  = 200;
static char     s_nick[14] = "Passport";
static bool     s_online  = true;
static bool     s_snd     = true;
static uint32_t s_seq     = 0;

// ═══════════════════════════════════════════════════════════
// 消息 / 发件箱
// ═══════════════════════════════════════════════════════════
enum OutState : uint8_t { OS_FREE = 0, OS_PENDING, OS_SENDING, OS_DONE, OS_FAIL };

struct Msg {
  bool     used = false;
  bool     mine = false;
  uint8_t  kind = 0;
  uint16_t src  = 0;
  uint32_t msgId = 0;
  int16_t  voiceMs = -1;    // >=0 表示语音条
  int8_t   out = -1;        // 关联的发件箱槽
  uint8_t  rows = 0;        // 折行行数缓存（0 = 还没算过）
  char     text[cfg::MSG_TEXT] = {0};
};

struct Out {
  bool     used = false;
  uint8_t  state = OS_FREE;
  uint8_t  kind = 0;
  uint32_t nextTry = 0;
  int16_t  bytes = 0;       // 语音时是载荷长度
  int16_t  back = -1;       // 关联消息在历史里的位置（0=最新），重启后靠它重挂气泡
  char     text[cfg::MSG_TEXT] = {0};
};

static Msg s_msgs[cfg::MSG_MAX];
static int s_msgPos = 0;         // 下一个写入位置（环形）
static int s_msgCount = 0;
static int s_scroll = 0;         // 往回滚了几条
static int s_newBelow = 0;       // 滚动期间新到的条数

static Out s_out[cfg::OUT_MAX];
static int s_curOut = -1;
static uint32_t s_prevTxOk = 0;
static bool s_histDirty = false;
static uint32_t s_histAt = 0;
static bool s_outDirty = false;

// 语音：一份给"待发/重播"，录音缓冲在 audio 里。
//
// 缓冲**自带 4 字节协议头**（durMs:2 / codec:1 / rsv:1），s_voice 指向载荷起点。
// 早先另开了一个 s_voiceTx[24004] 专门拼包，等于同一份语音在 RAM 里躺两遍 ——
// C3 没有 PSRAM，这 24KB 就是白扔的。现在 g_link 直接引用这块缓冲发送。
static uint8_t s_voiceBuf[4 + cfg::VOICE_BUF];
static uint8_t* const s_voice = s_voiceBuf + 4;
static int     s_voiceLen = 0;
static bool    s_voiceMine = true;
static bool    s_wantPlay = false;

// ═══════════════════════════════════════════════════════════
// 链路
// ═══════════════════════════════════════════════════════════
static frag::Link s_link;

static uint16_t s_selfId = 0;
static uint32_t s_peerAt = 0;
static uint16_t s_peerId = 0;
static char     s_peerNick[14] = {0};
static uint32_t s_otherAt = 0;
static uint8_t  s_otherGroup = 0;

static uint32_t s_beaconAt = 0;

// ═══════════════════════════════════════════════════════════
// 页面 / 交互状态
// ═══════════════════════════════════════════════════════════
enum Page : uint8_t { P_CHAT = 0, P_PICK = 1, P_SET = 2 };
static Page s_page = P_CHAT;

static int  s_pickSel = 0;
static int  s_setSel = 0;
static bool s_setEdit = false;
static int  s_editVal = 0;

static bool     s_ptt = false;       // 正在按住说话
static bool     s_pttLong = false;   // 已过长按门限（UI 进入"录音中"）
static bool     s_dirty = true;
static uint32_t s_lastDraw = 0;

// 息屏
static bool     s_dimmed = false;
static uint32_t s_lastAct = 0;

// 短句
static const char* const kDefaultQuick[] = {
    "在吗", "收到", "马上到", "等我一下", "好的", "不行",
    "吃饭了吗", "晚点说", "帮我一下", "我这边没事", "信号不好", "先这样",
};
static constexpr int QUICK_N = (int)(sizeof kDefaultQuick / sizeof kDefaultQuick[0]);
static char s_quick[QUICK_N][48];

static bool     s_linkUp = false;
static bool     s_booted = false;

// ═══════════════════════════════════════════════════════════
// 小工具
// ═══════════════════════════════════════════════════════════
static inline bool after(uint32_t now, uint32_t t, uint32_t ms) {
  return (int32_t)(now - t) >= (int32_t)ms;
}

static void markDirty() { s_dirty = true; }

static void toast(const char* m, uint16_t c) { ui::toast(m, c); markDirty(); }

static void wake() {
  if (!s_dimmed) { s_lastAct = millis(); return; }
  s_dimmed = false;
  screen.setBright(s_bright);
  s_lastAct = millis();
  markDirty();
}

// 历史落盘节流：NVS 擦写寿命约 10 万次，聊天这种频率必须攒着写
static void histMark() { s_histDirty = true; s_histAt = millis(); }

// ═══════════════════════════════════════════════════════════
// 历史（NVS blob）
// ═══════════════════════════════════════════════════════════
static Msg* msgAt(int back);   // 0 = 最新，定义在下面

static Msg s_histTmp[cfg::MSG_MAX];

/* 存历史：先按时间顺序重排成一份，再整块写。
 *
 * 早先试过"环形缓冲分两段存"（hist + hist2），读回来时两段的顺序和
 * 写入时的顺序对不上 —— 绕圈之后所有气泡都会错位、甚至把别人的话当成自己的。
 * 32 条 × 176B 才 5.6KB，重排一次的代价远小于"历史乱掉"这种 bug。 */
static void histSave() {
  int n = 0;
  for (int back = s_msgCount - 1; back >= 0 && n < cfg::MSG_MAX; back--) {
    const Msg* m = msgAt(back);
    if (m) s_histTmp[n++] = *m;
  }
  s_prefs.begin("captalk", false);
  if (n == 0) s_prefs.remove("hist");
  else s_prefs.putBytes("hist", s_histTmp, (size_t)n * sizeof(Msg));
  s_prefs.end();
  s_histDirty = false;
}

static void histLoad() {
  s_prefs.begin("captalk", true);
  const size_t one = sizeof(Msg);
  size_t got = s_prefs.getBytesLength("hist");
  if (got >= one && got % one == 0 && got <= sizeof s_msgs) {
    got = s_prefs.getBytes("hist", s_msgs, sizeof s_msgs);
    s_msgCount = (int)(got / one);
    s_msgPos = s_msgCount % cfg::MSG_MAX;
  }
  s_prefs.end();
  s_histDirty = false;
}

static Out s_outTmp[cfg::OUT_MAX];

static int backOfSlot(int slot) {
  for (int b = 0; b < s_msgCount; b++) {
    const Msg* m = msgAt(b);
    if (m && m->out == (int8_t)slot) return b;
  }
  return -1;
}

/* 只存"还没发出去的"（PENDING/FAIL）。
 *
 * 已发的不能存：它们已经在 hist 里，重启后再存一遍会被当成草稿重发，
 * 对方收到重复消息。语音草稿也不存 —— 24KB 的 μ-law 放进 NVS 太重，
 * 而且隔天补发一条昨天的语音没有意义；语音失败就扔，界面上给个"!"。 */
static void outSave() {
  int n = 0;
  for (int i = 0; i < cfg::OUT_MAX; i++) {
    const Out& o = s_out[i];
    if (!o.used) continue;
    if (o.state != OS_PENDING && o.state != OS_FAIL) continue;
    if (o.kind == proto::K_VOICE) continue;
    Out t = o;
    t.back = (int16_t)backOfSlot(i);
    s_outTmp[n++] = t;
  }
  s_prefs.begin("captalk", false);
  if (n == 0) s_prefs.remove("out");
  else s_prefs.putBytes("out", s_outTmp, (size_t)n * sizeof(Out));
  s_prefs.end();
  s_outDirty = false;
}

static void outLoad() {
  s_prefs.begin("captalk", true);
  const size_t one = sizeof(Out);
  const size_t got = s_prefs.getBytesLength("out");
  if (got >= one && got % one == 0 && got <= sizeof s_out) {
    const size_t n = s_prefs.getBytes("out", s_outTmp, sizeof s_outTmp);
    const int cnt = (int)(n / one);
    for (int i = 0; i < cnt && i < cfg::OUT_MAX; i++) {
      s_out[i] = s_outTmp[i];
      s_out[i].used = true;
      s_out[i].state = OS_PENDING;   // 重启后重新排队，退避清零
      s_out[i].nextTry = 0;
      // 把气泡重新挂回这个槽 —— 否则历史里那句话没有 "."，
      // 用户会以为它已经发出去了（这正是 0.1.7 在 Cardputer 上修过的坑）。
      if (s_out[i].back >= 0) {
        Msg* m = msgAt(s_out[i].back);
        if (m && m->mine && m->out < 0) m->out = (int8_t)i;
      }
    }
  }
  s_prefs.end();
  s_outDirty = false;
}

static Msg* msgAt(int back) {   // 0 = 最新
  if (back >= s_msgCount) return nullptr;
  int idx = (s_msgPos - 1 - back) % cfg::MSG_MAX;
  if (idx < 0) idx += cfg::MSG_MAX;
  return &s_msgs[idx];
}

static void msgPush(bool mine, const char* text, size_t n, int8_t outSlot,
                    uint8_t kind, uint16_t src, uint32_t msgId, int16_t voiceMs) {
  Msg& m = s_msgs[s_msgPos];
  memset(&m, 0, sizeof m);
  m.used = true;
  m.mine = mine;
  m.kind = kind;
  m.src = src;
  m.msgId = msgId;
  m.voiceMs = voiceMs;
  m.out = outSlot;
  if (text && n) {
    const size_t take = n < cfg::MSG_TEXT - 1 ? n : cfg::MSG_TEXT - 1;
    memcpy(m.text, text, take);
    m.text[take] = 0;
  }
  s_msgPos = (s_msgPos + 1) % cfg::MSG_MAX;
  if (s_msgCount < cfg::MSG_MAX) ++s_msgCount;
  histMark();
}

// ═══════════════════════════════════════════════════════════
// 发件箱
// ═══════════════════════════════════════════════════════════
static bool outReferenced(int idx) {
  for (int i = 0; i < cfg::MSG_MAX; i++) {
    if (s_msgs[i].used && s_msgs[i].out == idx) return true;
  }
  return false;
}

static int outNew(uint8_t kind, const char* text, size_t n, int16_t bytes) {
  for (int i = 0; i < cfg::OUT_MAX; i++) {
    if (!s_out[i].used) {
      memset(&s_out[i], 0, sizeof s_out[i]);
      s_out[i].used = true;
      s_out[i].state = OS_PENDING;
      s_out[i].kind = kind;
      s_out[i].bytes = bytes;
      if (text && n) {
        const size_t take = n < cfg::MSG_TEXT - 1 ? n : cfg::MSG_TEXT - 1;
        memcpy(s_out[i].text, text, take);
      }
      return i;
    }
  }
  // 回收已发完且没有气泡再指向它的槽（不回收的话发满 8 条就永久"发件箱满"）
  for (int i = 0; i < cfg::OUT_MAX; i++) {
    if ((s_out[i].state == OS_DONE || s_out[i].state == OS_FAIL) && !outReferenced(i)) {
      memset(&s_out[i], 0, sizeof s_out[i]);
      s_out[i].used = true;
      s_out[i].state = OS_PENDING;
      s_out[i].kind = kind;
      s_out[i].bytes = bytes;
      if (text && n) {
        const size_t take = n < cfg::MSG_TEXT - 1 ? n : cfg::MSG_TEXT - 1;
        memcpy(s_out[i].text, text, take);
      }
      return i;
    }
  }
  return -1;
}

static int outPending() {
  int n = 0;
  for (int i = 0; i < cfg::OUT_MAX; i++) {
    if (s_out[i].used && (s_out[i].state == OS_PENDING ||
                          s_out[i].state == OS_SENDING || s_out[i].state == OS_FAIL))
      ++n;
  }
  return n;
}

static const uint8_t* outPayload(const Out& o, size_t& len) {
  if (o.kind == proto::K_VOICE) {
    const int ms = o.bytes * 1000 / codec::RATE;
    s_voiceBuf[0] = (uint8_t)(ms & 0xFF);
    s_voiceBuf[1] = (uint8_t)(ms >> 8);
    s_voiceBuf[2] = codec::CODEC_ULAW;
    s_voiceBuf[3] = 0;
    len = (size_t)o.bytes + 4;
    return s_voiceBuf;
  }
  len = strlen(o.text);
  return (const uint8_t*)o.text;
}

// ═══════════════════════════════════════════════════════════
// 协议
// ═══════════════════════════════════════════════════════════
static bool onSend(const uint8_t* d, size_t n, bool bcast, void*) {
  (void)bcast;
  return enow::sendBcast(d, n);
}

static void onLinkMsg(uint32_t msgId, uint16_t src, uint8_t kind,
                      const uint8_t* data, size_t n, void*) {
  // ⚠ 这里还在 onFrame 里，不能画屏、不能发东西。只挂标志。
  if (kind == proto::K_VOICE && n > codec::HDR) {
    const uint16_t dur = (uint16_t)(data[0] | (data[1] << 8));
    const size_t pay = n - codec::HDR;
    if (pay <= sizeof s_voice) {
      memcpy(s_voice, data + codec::HDR, pay);
      s_voiceLen = (int)pay;
      s_voiceMine = false;
      s_wantPlay = true;
      msgPush(false, nullptr, 0, -1, kind, src, msgId, (int16_t)dur);
      markDirty();
    }
  } else if (n > 0) {
    char tmp[cfg::MSG_TEXT];
    const size_t take = n < sizeof tmp - 1 ? n : sizeof tmp - 1;
    memcpy(tmp, data, take);
    tmp[take] = 0;
    msgPush(false, tmp, take, -1, kind, src, msgId, -1);
    markDirty();
  }
}

static void handleBeacon(const proto::Frame& f) {
  if (f.src == s_selfId) return;
  if (f.group != s_group) {
    // 别的组：记下来，好解释"为什么收不到"
    s_otherGroup = (uint8_t)(f.group & 0xFF);
    s_otherAt = millis();
    return;
  }
  s_peerId = f.src;
  s_peerAt = millis();
  if (f.name && f.nameLen) {
    const uint8_t take = f.nameLen < sizeof s_peerNick - 1 ? f.nameLen : sizeof s_peerNick - 1;
    memcpy(s_peerNick, f.name, take);
    s_peerNick[take] = 0;
  }
}

static void onFrame(const uint8_t* d, size_t n) {
  proto::Frame f;
  if (proto::parse(d, n, f)) {
    if (f.type == proto::T_BEACON) handleBeacon(f);
  }
  s_link.onFrame(d, n, millis());
}

static bool protoStart() {
  if (!s_online) return false;
  if (!enow::begin(s_chan)) return false;
  enow::setRecv(onFrame);
  s_selfId = enow::selfId();
  s_link.init(onSend, onLinkMsg, nullptr, s_selfId, s_group, cfg::RX_CAP, cfg::VOICE_BUF + 64);
  s_link.setTxBcast(true);
  s_link.setSeq(s_seq);
  s_peerAt = 0;
  s_peerId = 0;
  s_beaconAt = 0;
  s_linkUp = true;
  return true;
}

static void protoStop() {
  enow::end();
  s_linkUp = false;
  s_peerAt = 0;
  s_peerId = 0;
  s_curOut = -1;
}

static void sendBeacon() {
  if (!s_linkUp) return;
  uint8_t buf[proto::BEACON_HDR + 14];
  const uint8_t nl = (uint8_t)strlen(s_nick);
  const size_t n = proto::packBeacon(buf, sizeof buf, s_selfId, s_group,
                                     /*devType*/ 0x02, /*capFlags*/ 0x03,
                                     (uint8_t)cfg::VOICE_MAX_SEC,
                                     /*codecs*/ codec::CODEC_ULAW,
                                     (uint16_t)proto::MAX_BODY, s_nick, nl);
  if (n) enow::sendBcast(buf, n);
  s_beaconAt = millis();
}

// ═══════════════════════════════════════════════════════════
// 发送
// ═══════════════════════════════════════════════════════════
static bool queueText(const char* t, size_t n, uint8_t kind = proto::K_TEXT) {
  if (!t || n == 0) return false;
  const int slot = outNew(kind, t, n, 0);
  if (slot < 0) { toast("发件箱满（8 条）", cfg::DANGER); return false; }
  msgPush(true, t, n, (int8_t)slot, kind, s_selfId, 0, -1);
  s_outDirty = true;
  if (!s_online) toast("离线 · 存草稿，上线自动发", cfg::WARN);
  return true;
}

static bool queueVoice(int bytes) {
  if (bytes <= 0) return false;
  // g_link.send() **不拷贝**载荷，引用的是 s_voiceTx。再录一条会把这份缓冲
  // 覆盖掉，正在重传的那条语音就会把后半截发成新内容（听到"两句拼一起"）。
  for (int i = 0; i < cfg::OUT_MAX; i++) {
    const Out& o = s_out[i];
    if (o.used && o.kind == proto::K_VOICE &&
        (o.state == OS_PENDING || o.state == OS_SENDING || o.state == OS_FAIL)) {
      toast("上一条语音还在发", cfg::WARN);
      return false;
    }
  }
  const int slot = outNew(proto::K_VOICE, nullptr, 0, (int16_t)bytes);
  if (slot < 0) { toast("发件箱满（8 条）", cfg::DANGER); return false; }
  s_voiceLen = bytes;
  s_voiceMine = true;
  msgPush(true, nullptr, 0, (int8_t)slot, proto::K_VOICE, s_selfId, 0,
          (int16_t)(bytes * 1000 / codec::RATE));
  s_outDirty = true;
  return true;
}

static void pumpOut(uint32_t now) {
  if (s_curOut >= 0) {
    if (!s_link.busy()) {
      Out& o = s_out[s_curOut];
      if (s_link.stats().txMsgs > s_prevTxOk) {
        o.state = OS_DONE;
        // 立刻落盘：晚 10 秒的话，这期间一重启就会把"已发出的"当草稿再发一遍
        histSave();
        outSave();
      } else {
        o.state = OS_FAIL;
        o.nextTry = now + (s_peerAt ? 5000 : 20000);
        histSave();
        outSave();
      }
      s_curOut = -1;
    }
    return;
  }
  if (!s_online || !s_linkUp) return;

  for (int i = 0; i < cfg::OUT_MAX; i++) {
    Out& o = s_out[i];
    if (!o.used || (o.state != OS_PENDING && o.state != OS_FAIL)) continue;
    if ((int32_t)(now - o.nextTry) < 0) continue;
    size_t len = 0;
    const uint8_t* p = outPayload(o, len);
    if (!p || !len) { o.state = OS_FAIL; continue; }
    const int r = s_link.send(o.kind, p, len, now);
    if (r >= 0) {
      s_prevTxOk = s_link.stats().txMsgs;
      o.state = OS_SENDING;
      s_curOut = i;
      s_outDirty = true;
    }
    return;   // 一次只发一条
  }
}

// 短句发送
static void sendQuick() {
  if (s_pickSel < 0 || s_pickSel >= QUICK_N) return;
  if (queueText(s_quick[s_pickSel], strlen(s_quick[s_pickSel]), proto::K_QUICK)) {
    s_page = P_CHAT;
    s_scroll = 0;
    markDirty();
  }
}

// ═══════════════════════════════════════════════════════════
// 绘制
// ═══════════════════════════════════════════════════════════
static int bubbleWidth(const char* text) {
  int w = ui::cnWidth(text);
  if (w > cfg::TEXT_W - 24) w = cfg::TEXT_W - 24;
  return w + 20;
}

static void drawBubble(int x, int y, int w, int h, bool mine) {
  const uint16_t bg = mine ? cfg::SURFACE2 : cfg::SURFACE;
  const uint16_t bd = mine ? cfg::ACCENT : cfg::LINE;
  ui::panel(x, y, w, h, bg, bd, 5);
}

static void drawChat() {
  char idbuf[8];
  snprintf(idbuf, sizeof idbuf, "%04X", s_selfId);
  char mid[24];
  if (!s_online) snprintf(mid, sizeof mid, "离线 g%u ch%u", (unsigned)s_group, (unsigned)s_chan);
  else if (s_peerAt) snprintf(mid, sizeof mid, "%s ch%u", s_peerNick[0] ? s_peerNick : "在线", (unsigned)s_chan);
  else snprintf(mid, sizeof mid, "g%u ch%u", (unsigned)s_group, (unsigned)s_chan);

  ui::statusBar(idbuf, mid, s_online && s_linkUp, ui::battery());

  // 消息区：从最新往回堆，直到顶部
  int y = cfg::BODY_Y + cfg::BODY_H - 2;
  char rows[ui::ROW_MAX][ui::ROW_LEN];

  if (s_msgCount == 0) {
    const int cx = cfg::W / 2;
    (void)cx;
    ui::cn(52, cfg::BODY_Y + 70, cfg::DIM, "还没有消息");
    ui::cn(30, cfg::BODY_Y + 96, cfg::MUTED, "按住「确定」说话");
    ui::cn(30, cfg::BODY_Y + 116, cfg::DIM, "短按打开快捷短句");
    ui::cn(30, cfg::BODY_Y + 136, cfg::DIM, "长按「上」进设置");
    if (!s_online) ui::cn(30, cfg::BODY_Y + 156, cfg::WARN, "长按「下」上线");
  }

  for (int back = s_scroll; back < s_msgCount && back < s_scroll + 24; back++) {
    Msg* m = msgAt(back);
    if (!m) break;

    int lines = 1;
    if (m->voiceMs < 0) {
      // 行数缓存：每帧把 30 条消息重新折一次，在 160MHz 的单核 C3 上是
      // 几百次 textWidth + 逐字符测量，翻历史会明显掉帧。
      if (m->rows == 0) m->rows = (uint8_t)ui::linesOf(m->text, cfg::TEXT_W - 20);
      lines = m->rows ? m->rows : 1;
    }
    const int h = lines * cfg::LINE_H + 14;
    const int w = m->voiceMs >= 0 ? 88 : bubbleWidth(m->text);
    const int bx = m->mine ? (cfg::W - cfg::MARGIN - w) : cfg::MARGIN;

    y -= h;
    if (y < cfg::BODY_Y) break;

    drawBubble(bx, y, w, h, m->mine);

    if (m->voiceMs >= 0) {
      char vb[24];
      snprintf(vb, sizeof vb, "▶ %.1fs", m->voiceMs / 1000.0f);
      ui::cn(bx + 10, y + 6, m->mine ? cfg::ACCENT : cfg::BLUE, vb);
    } else {
      // 重新折一次（上面那次是算高度用的）
      const int n = ui::wrap(m->text, cfg::TEXT_W - 20, rows, ui::ROW_MAX);
      for (int i = 0; i < n; i++) {
        ui::cn(bx + 10, y + 7 + i * cfg::LINE_H,
               m->mine ? cfg::TEXT : cfg::TEXT, rows[i]);
      }
    }

    // 发送状态点：只有我的消息才有
    if (m->mine && m->out >= 0) {
      const Out& o = s_out[(int)m->out];
      const char* st = o.state == OS_DONE ? "" : (o.state == OS_FAIL ? "!" : ".");
      if (st[0]) ui::cn(bx + w - 12, y + h - 14, o.state == OS_FAIL ? cfg::DANGER : cfg::MUTED, st);
    }
  }

  // 底部浮条
  const int by = cfg::BAR_Y;
  screen.fillRect(0, by, cfg::W, cfg::BAR_H, cfg::SURFACE);
  screen.drawFastHLine(0, by, cfg::W, cfg::LINE);

  if (s_ptt) {
    const int ms = audio::recMs();
    screen.fillRect(0, by + 2, cfg::W, 3, cfg::DANGER);
    const int pct = ms * 100 / (cfg::VOICE_MAX_SEC * 1000);
    screen.fillRect(0, by + 2, cfg::W * (pct > 100 ? 100 : pct) / 100, 3, cfg::DANGER);
    char tb[32];
    snprintf(tb, sizeof tb, "● 录音 %.1fs", ms / 1000.0f);
    ui::cn(cfg::MARGIN, by + 16, cfg::DANGER, tb);
    ui::cn(cfg::MARGIN, by + 34, cfg::DIM, "松开就发 · 不足 0.4s 算点击");
  } else {
    const int pend = outPending();
    if (!s_online) {
      ui::cn(cfg::MARGIN, by + 10, cfg::WARN, "离线 · 写完会存草稿");
      ui::cn(cfg::MARGIN, by + 28, cfg::DIM, "长按「下」上线");
    } else if (pend > 0) {
      char tb[40];
      snprintf(tb, sizeof tb, "待发 %d 条", pend);
      ui::cn(cfg::MARGIN, by + 10, ui::toastActive() ? cfg::MUTED : cfg::WARN, tb);
      ui::cn(cfg::MARGIN, by + 28, cfg::DIM, "确定 说话 · 短按 短句");
    } else {
      ui::cn(cfg::MARGIN, by + 10, cfg::MUTED, "按住确定 说话");
      ui::cn(cfg::MARGIN, by + 28, cfg::DIM, "短按 短句 · 上长按 设置");
    }
  }

  // 新消息提示（滚上去的时候）
  if (s_newBelow > 0 && s_scroll > 0) {
    char nb[32];
    snprintf(nb, sizeof nb, "%d 条新 · 下到底", s_newBelow);
    const int w = ui::cnWidth(nb) + 16;
    ui::panel(cfg::W - w - 6, cfg::BAR_Y - 24, w, 20, cfg::SURFACE2, cfg::ACCENT, 4);
    ui::cn(cfg::W - w - 6 + 8, cfg::BAR_Y - 20, cfg::ACCENT, nb);
  }
}

static void drawPick() {
  char idbuf[8];
  snprintf(idbuf, sizeof idbuf, "%04X", s_selfId);
  ui::statusBar(idbuf, "快捷短句", s_online && s_linkUp, ui::battery());

  const int top = cfg::BODY_Y;
  const int rowH = 26;
  const int vis = cfg::BODY_H / rowH;
  int first = 0;
  if (s_pickSel >= vis) first = s_pickSel - vis + 1;
  if (s_pickSel < first) first = s_pickSel;

  for (int i = 0; i < vis && first + i < QUICK_N; i++) {
    const int idx = first + i;
    const int y = top + i * rowH;
    const bool sel = (idx == s_pickSel);
    ui::panel(6, y, cfg::W - 12, rowH - 2,
              sel ? cfg::SURFACE2 : cfg::SURFACE, sel ? cfg::ACCENT : cfg::LINE, 4);
    ui::cnFit(16, y + 6, cfg::W - 40, sel ? cfg::ACCENT : cfg::TEXT, s_quick[idx]);
  }

  const int by = cfg::BAR_Y;
  screen.fillRect(0, by, cfg::W, cfg::BAR_H, cfg::SURFACE);
  screen.drawFastHLine(0, by, cfg::W, cfg::LINE);
  ui::cn(cfg::MARGIN, by + 16, cfg::MUTED, "上下选 · 确定发送");
  ui::cn(cfg::MARGIN, by + 34, cfg::DIM, "长按确定 返回聊天");
}

static void drawSet() {
  char idbuf[8];
  snprintf(idbuf, sizeof idbuf, "%04X", s_selfId);
  ui::statusBar(idbuf, "设置", s_online && s_linkUp, ui::battery());

  const char* label[] = {"组号", "信道", "音量", "息屏", "清空历史", "关于"};
  const int n = 6;
  const int rowH = 30;
  const int top = cfg::BODY_Y + 4;

  for (int i = 0; i < n; i++) {
    const int y = top + i * rowH;
    const bool sel = (i == s_setSel);
    ui::panel(6, y, cfg::W - 12, rowH - 3,
              sel ? cfg::SURFACE2 : cfg::SURFACE, sel ? cfg::ACCENT : cfg::LINE, 4);
    ui::cn(16, y + 6, sel ? cfg::ACCENT : cfg::TEXT, label[i]);

    char vb[32] = {0};
    switch (i) {
      case 0: snprintf(vb, sizeof vb, "%s%u", s_setEdit && s_setSel == 0 ? "" : "", (unsigned)s_group);
              if (s_setEdit && s_setSel == 0) snprintf(vb, sizeof vb, "[%u]", (unsigned)s_editVal);
              break;
      case 1: snprintf(vb, sizeof vb, "ch%u", (unsigned)(s_setEdit && s_setSel == 1 ? s_editVal : s_chan));
              break;
      case 2: snprintf(vb, sizeof vb, "%d%%", s_setEdit && s_setSel == 2 ? s_editVal : s_vol);
              break;
      case 3: snprintf(vb, sizeof vb, "%us", s_setEdit && s_setSel == 3 ? s_editVal : s_sleepSec);
              break;
      case 4: snprintf(vb, sizeof vb, "→ 长按确定"); break;
      case 5: snprintf(vb, sizeof vb, "v%s", cfg::FW_VERSION); break;
    }
    ui::cnFit(140, y + 6, cfg::W - 150, sel ? cfg::TEXT : cfg::MUTED, vb);
  }

  const int by = cfg::BAR_Y;
  screen.fillRect(0, by, cfg::W, cfg::BAR_H, cfg::SURFACE);
  screen.drawFastHLine(0, by, cfg::W, cfg::LINE);
  if (s_setEdit) {
    ui::cn(cfg::MARGIN, by + 16, cfg::ACCENT, "上下调整 · 确定保存");
    ui::cn(cfg::MARGIN, by + 34, cfg::DIM, "长按上 取消");
  } else {
    ui::cn(cfg::MARGIN, by + 16, cfg::MUTED, "上下选 · 确定进入");
    ui::cn(cfg::MARGIN, by + 34, cfg::DIM, "长按上 回聊天");
  }
}

static void draw(uint32_t now) {
  ui::frameBegin();
  ui::clear(cfg::BG);
  switch (s_page) {
    case P_CHAT: drawChat(); break;
    case P_PICK: drawPick(); break;
    case P_SET:  drawSet();  break;
  }
  ui::drawToast();
  ui::frameEnd();
  s_lastDraw = now;
  s_dirty = false;
}

// ═══════════════════════════════════════════════════════════
// 按键
// ═══════════════════════════════════════════════════════════
static void setApply(int i) {
  switch (i) {
    case 0:
      if (s_editVal < 1 || s_editVal > 9999) { toast("组号要 1-9999", cfg::WARN); return; }
      s_group = (uint16_t)s_editVal;
      break;
    case 1:
      s_chan = (uint8_t)s_editVal;
      break;
    case 2:
      s_vol = s_editVal;
      audio::setVol(s_vol);
      break;
    case 3:
      s_sleepSec = (uint16_t)s_editVal;
      s_lastAct = millis();
      break;
  }
  s_prefs.begin("captalk", false);
  s_prefs.putUShort("group", s_group);
  s_prefs.putUChar("chan", s_chan);
  s_prefs.putInt("vol", s_vol);
  s_prefs.putUShort("slp", s_sleepSec);
  s_prefs.end();
  toast("已保存", cfg::OK);

  // 组号/信道变了必须重建链路：ESP-NOW 这层组号是软件过滤，
  // 但 s_link 里的 group 也要跟着换，否则新组号的消息会被分片层当别人的丢掉。
  if (i <= 1) {
    const bool was = s_online;
    if (was) { protoStop(); protoStart(); }
  }
}

static void onChatBtn(const btn::Ev& e) {
  if (e.kind == btn::PRESS && e.id == btn::UP) { if (s_scroll < s_msgCount - 1) ++s_scroll; markDirty(); return; }
  if (e.kind == btn::PRESS && e.id == btn::DOWN) {
    if (s_scroll > 0) { --s_scroll; if (s_scroll == 0) s_newBelow = 0; }
    markDirty();
    return;
  }
  if (e.kind == btn::REPEAT) {
    if (e.id == btn::UP && s_scroll < s_msgCount - 1) { ++s_scroll; markDirty(); }
    if (e.id == btn::DOWN && s_scroll > 0) { --s_scroll; if (s_scroll == 0) s_newBelow = 0; markDirty(); }
    return;
  }
  if (e.kind == btn::LONG && e.id == btn::UP) { s_page = P_SET; s_setSel = 0; s_setEdit = false; markDirty(); return; }
  if (e.kind == btn::LONG && e.id == btn::DOWN) {
    s_online = !s_online;
    if (s_online) { if (protoStart()) toast("已上线", cfg::OK); else toast("上线失败", cfg::DANGER); }
    else { protoStop(); toast("已离线", cfg::WARN); }
    markDirty();
    return;
  }
  // 确定：按下就开录（对讲机手感，别等长按判定才开录，否则前 500ms 白说）
  if (e.kind == btn::PRESS && e.id == btn::OK) {
    if (s_online && s_linkUp) { s_ptt = audio::recStart(); s_pttLong = false; }
    else toast("离线，先长按下上线", cfg::WARN);
    markDirty();
    return;
  }
  if (e.kind == btn::LONG && e.id == btn::OK && s_ptt) { s_pttLong = true; markDirty(); return; }
  if (e.kind == btn::RELEASE && e.id == btn::OK) {
    if (!s_ptt) return;
    const int ms = audio::recMs();
    const int bytes = audio::recStop();
    s_ptt = false;
    s_pttLong = false;
    if (ms >= 400) {
      if (bytes > 0 && queueVoice(bytes)) {
        memcpy(s_voice, audio::recBuf(), (size_t)bytes);   // 发件箱要留一份，录音缓冲会复用
        s_voiceLen = bytes;
        s_voiceMine = true;
      }
    } else {
      s_page = P_PICK;
      s_pickSel = 0;
    }
    markDirty();
    return;
  }
}

static void onPickBtn(const btn::Ev& e) {
  if (e.kind == btn::PRESS && e.id == btn::UP) { if (s_pickSel > 0) --s_pickSel; markDirty(); return; }
  if (e.kind == btn::PRESS && e.id == btn::DOWN) { if (s_pickSel < QUICK_N - 1) ++s_pickSel; markDirty(); return; }
  if (e.kind == btn::REPEAT) {
    if (e.id == btn::UP && s_pickSel > 0) { --s_pickSel; markDirty(); }
    if (e.id == btn::DOWN && s_pickSel < QUICK_N - 1) { ++s_pickSel; markDirty(); }
    return;
  }
  if (e.kind == btn::RELEASE && e.id == btn::OK) { sendQuick(); return; }
  if (e.kind == btn::LONG && e.id == btn::OK) { s_page = P_CHAT; markDirty(); return; }
  if (e.kind == btn::LONG && e.id == btn::UP) { s_page = P_CHAT; markDirty(); return; }
}

static int setValueOf(int i) {
  switch (i) {
    case 0: return s_group;
    case 1: return s_chan;
    case 2: return s_vol;
    case 3: return s_sleepSec;
  }
  return 0;
}

static void setStep(int i, int d) {
  switch (i) {
    case 0: s_editVal += d; if (s_editVal < 1) s_editVal = 1; if (s_editVal > 9999) s_editVal = 9999; break;
    case 1: s_editVal += d; if (s_editVal < 1) s_editVal = 13; if (s_editVal > 13) s_editVal = 1; break;
    case 2: s_editVal += d * 5; if (s_editVal < 0) s_editVal = 0; if (s_editVal > 100) s_editVal = 100; break;
    case 3: s_editVal += d * 10; if (s_editVal < 0) s_editVal = 0; if (s_editVal > 600) s_editVal = 600; break;
  }
}

static void onSetBtn(const btn::Ev& e) {
  if (s_setEdit) {
    if (e.id == btn::UP && (e.kind == btn::PRESS || e.kind == btn::REPEAT)) { setStep(s_setSel, +1); markDirty(); return; }
    if (e.id == btn::DOWN && (e.kind == btn::PRESS || e.kind == btn::REPEAT)) { setStep(s_setSel, -1); markDirty(); return; }
    if (e.kind == btn::RELEASE && e.id == btn::OK) { setApply(s_setSel); s_setEdit = false; markDirty(); return; }
    if (e.kind == btn::LONG && e.id == btn::UP) { s_setEdit = false; markDirty(); return; }
    return;
  }
  if (e.kind == btn::PRESS && e.id == btn::UP) { if (s_setSel > 0) --s_setSel; markDirty(); return; }
  if (e.kind == btn::PRESS && e.id == btn::DOWN) { if (s_setSel < 5) ++s_setSel; markDirty(); return; }
  if (e.kind == btn::LONG && e.id == btn::UP) { s_page = P_CHAT; markDirty(); return; }
  if (e.kind == btn::RELEASE && e.id == btn::OK) {
    if (s_setSel <= 3) {
      s_setEdit = true;
      s_editVal = setValueOf(s_setSel);
      markDirty();
      return;
    }
    if (s_setSel == 4) {
      // 清空历史：草稿一起清，否则"清空"之后还有几条看不见的草稿在后台排队
      memset(s_msgs, 0, sizeof s_msgs);
      memset(s_out, 0, sizeof s_out);
      s_msgPos = 0;
      s_msgCount = 0;
      s_scroll = 0;
      s_newBelow = 0;
      s_curOut = -1;
      s_prefs.begin("captalk", false);
      s_prefs.remove("hist");
      s_prefs.remove("hist2");
      s_prefs.remove("out");
      s_prefs.end();
      histMark();
      toast("已清空", cfg::OK);
      markDirty();
      return;
    }
    // 关于
    char ab[64];
    snprintf(ab, sizeof ab, "v%s %04X", cfg::FW_VERSION, s_selfId);
    toast(ab, cfg::ACCENT);
    markDirty();
  }
}

static uint8_t s_swallow = 0xFF;   // 用来点亮屏幕的那一次按键，整组吞掉

static void onBtn(const btn::Ev& e) {
  if (s_dimmed) {
    // 息屏后的第一下只负责点亮，**而且连它的松开也吞掉**。
    // 只吞按下的话，松开那一下照样会走短按逻辑 —— 用户想点亮屏幕，
    // 结果"确定"的松开打开了短句面板（或直接发出去一句）。
    if (e.kind != btn::RELEASE) { s_swallow = e.id; wake(); }
    return;
  }
  if (e.kind == btn::RELEASE && s_swallow == e.id) { s_swallow = 0xFF; return; }
  if (e.kind != btn::RELEASE) s_lastAct = millis();
  switch (s_page) {
    case P_CHAT: onChatBtn(e); break;
    case P_PICK: onPickBtn(e); break;
    case P_SET:  onSetBtn(e);  break;
  }
}

// ═══════════════════════════════════════════════════════════
// 息屏
// ═══════════════════════════════════════════════════════════
static void sleepTick(uint32_t now) {
  if (!s_sleepSec || s_dimmed) return;          // slp=0 只关自动，不禁手动
  if (s_setEdit) return;                        // 正在调数值时不许黑屏
  if (s_ptt) return;                            // 正在说话更不许黑
  if (after(now, s_lastAct, (uint32_t)s_sleepSec * 1000)) {
    s_dimmed = true;
    screen.setBright(0);
  }
}

// ═══════════════════════════════════════════════════════════
// 串口（没有键盘，调试全靠这里）
// ═══════════════════════════════════════════════════════════
static void cmdStat() {
  Serial.printf("stat up=%d link=%d self=%04X peer=%04X g%u ch%u vol=%d slp=%u\n",
                (int)enow::up(), (int)s_linkUp, s_selfId, s_peerId,
                (unsigned)s_group, (unsigned)s_chan, s_vol, (unsigned)s_sleepSec);
  Serial.printf("ver=%s page=%d msgs=%d scroll=%d pend=%d peak=%d\n",
                cfg::FW_VERSION, (int)s_page, s_msgCount, s_scroll,
                outPending(), audio::peak());
  Serial.printf("free=%dKB audio=%d gross=%lu\n",
                (int)(ESP.getFreeHeap() / 1024), (int)audio::ok(),
                (unsigned long)s_link.nextSeq());
  Serial.printf("link tx=%lu fail=%lu rx=%lu rxfrag=%lu dup=%lu\n",
                (unsigned long)s_link.stats().txMsgs, (unsigned long)s_link.stats().txFails,
                (unsigned long)s_link.stats().rxMsgs, (unsigned long)s_link.stats().rxFrags,
                (unsigned long)s_link.stats().dupMsgs);
  Serial.printf("enow txok=%lu txfail=%lu rx=%lu drop=%lu\n",
                (unsigned long)enow::stats().txOk, (unsigned long)enow::stats().txFail,
                (unsigned long)enow::stats().rx, (unsigned long)enow::stats().rxDrop);
  Serial.printf("peer %s\n", s_peerAt ? s_peerNick : "none");
  Serial.printf("batt %d%% %dmV\n", ui::battery(), ui::batteryMv());
  Serial.printf("disp bright=%u dim=%d mv=%d\n", (unsigned)s_bright, (int)s_dimmed, btn::mv());
  Serial.printf("uptime=%lus\n", (unsigned long)(millis() / 1000));
}

static void cmdLine(char* line) {
  // 去掉前后空白
  while (*line == ' ') ++line;
  char* end = line + strlen(line);
  while (end > line && (end[-1] == '\r' || end[-1] == '\n' || end[-1] == ' ')) *--end = 0;
  if (!*line) return;

  if (!strcmp(line, "ver")) { Serial.printf("ver=%s\n", cfg::FW_VERSION); return; }
  if (!strcmp(line, "stat")) { cmdStat(); return; }
  if (!strcmp(line, "disp")) {
    Serial.printf("disp w=%d h=%d rot=%d want=%dx%d %s\n", screen.width(), screen.height(),
                  (int)screen.getRotation(), cfg::W, cfg::H,
                  (screen.width() == cfg::W && screen.height() == cfg::H) ? "OK" : "MISMATCH");
    return;
  }
  if (!strcmp(line, "cfg")) {
    Serial.printf("cfg group=%u chan=%u vol=%d slp=%u bl=%u up=%d nick=%s\n",
                  (unsigned)s_group, (unsigned)s_chan, s_vol,
                  (unsigned)s_sleepSec, (unsigned)s_bright, (int)s_online, s_nick);
    return;
  }
  if (!strcmp(line, "en")) {
    s_online = true;
    const bool ok = protoStart();
    Serial.printf("en=%d up=%d\n", (int)ok, (int)enow::up());
    markDirty();
    return;
  }
  if (!strcmp(line, "off")) { protoStop(); s_online = false; Serial.println("off"); markDirty(); return; }
  if (!strcmp(line, "reboot")) {
    Serial.println("reboot");
    Serial.flush();
    delay(120);
    ESP.restart();
    return;
  }
  if (!strncmp(line, "send ", 5)) {
    const bool ok = queueText(line + 5, strlen(line + 5));
    Serial.printf("send=%d pend=%d\n", (int)ok, outPending());
    markDirty();
    return;
  }
  if (!strcmp(line, "mbox")) {
    Serial.printf("mbox n=%d\n", s_msgCount);
    for (int back = 0; back < s_msgCount && back < 20; back++) {
      Msg* m = msgAt(back);
      if (!m) break;
      if (m->voiceMs >= 0) Serial.printf(" [%d] %s voice %dms\n", back, m->mine ? "me" : "peer", m->voiceMs);
      else Serial.printf(" [%d] %s %s\n", back, m->mine ? "me" : "peer", m->text);
    }
    return;
  }
  if (!strcmp(line, "clear")) {
    memset(s_msgs, 0, sizeof s_msgs);
    memset(s_out, 0, sizeof s_out);
    s_msgPos = s_msgCount = 0;
    s_curOut = -1;
    s_prefs.begin("captalk", false);
    s_prefs.remove("hist");
    s_prefs.remove("hist2");
    s_prefs.remove("out");
    s_prefs.end();
    Serial.println("cleared");
    markDirty();
    return;
  }
  if (!strncmp(line, "group ", 6)) {
    const long v = atol(line + 6);
    if (v >= 1 && v <= 9999) {
      s_group = (uint16_t)v;
      s_prefs.begin("captalk", false);
      s_prefs.putUShort("group", s_group);
      s_prefs.end();
      if (s_online) { protoStop(); protoStart(); }
      Serial.printf("group=%u\n", (unsigned)s_group);
      markDirty();
    }
    return;
  }
  if (!strncmp(line, "chan ", 5)) {
    const long v = atol(line + 5);
    if (v >= 1 && v <= 13) {
      s_chan = (uint8_t)v;
      s_prefs.begin("captalk", false);
      s_prefs.putUChar("chan", s_chan);
      s_prefs.end();
      if (s_online) { protoStop(); protoStart(); }
      Serial.printf("chan=%u\n", (unsigned)s_chan);
    }
    return;
  }
  if (!strncmp(line, "nick ", 5)) {
    snprintf(s_nick, sizeof s_nick, "%s", line + 5);
    s_prefs.begin("captalk", false);
    s_prefs.putString("nick", s_nick);
    s_prefs.end();
    Serial.printf("nick=%s\n", s_nick);
    return;
  }
  if (!strncmp(line, "vol ", 4)) {
    s_vol = atoi(line + 4);
    if (s_vol < 0) s_vol = 0;
    if (s_vol > 100) s_vol = 100;
    audio::setVol(s_vol);
    s_prefs.begin("captalk", false);
    s_prefs.putInt("vol", s_vol);
    s_prefs.end();
    Serial.printf("vol=%d\n", s_vol);
    return;
  }
  if (!strncmp(line, "slp ", 4)) {
    const long v = atol(line + 4);
    if (v >= 0 && v <= 600) {
      s_sleepSec = (uint16_t)v;
      s_lastAct = millis();
      if (!s_sleepSec) wake();
      s_prefs.begin("captalk", false);
      s_prefs.putUShort("slp", s_sleepSec);
      s_prefs.end();
      Serial.printf("slp=%u\n", (unsigned)s_sleepSec);
    }
    return;
  }
  if (!strncmp(line, "bl ", 3)) {
    const long v = atol(line + 3);
    if (v >= 10 && v <= 255) {
      s_bright = (uint8_t)v;
      if (!s_dimmed) screen.setBright(s_bright);
      s_prefs.begin("captalk", false);
      s_prefs.putUChar("bl", s_bright);
      s_prefs.end();
      Serial.printf("bl=%u\n", (unsigned)s_bright);
    }
    return;
  }
  if (!strncmp(line, "dim", 3)) {
    if (line[3] == '1') { s_dimmed = true; screen.setBright(0); }
    else if (line[3] == '0') { wake(); }
    else if (s_dimmed) wake();
    else { s_dimmed = true; screen.setBright(0); }
    Serial.printf("dim=%d\n", (int)s_dimmed);
    return;
  }
  if (!strncmp(line, "quick", 5)) {
    if (!strcmp(line, "quicklist")) {
      for (int i = 0; i < QUICK_N; i++) Serial.printf(" [%d] %s\n", i, s_quick[i]);
      return;
    }
    // quick <i> <text>
    char* p = line + 6;
    const int i = atoi(p);
    char* sp = strchr(p, ' ');
    if (i < 0 || i >= QUICK_N || !sp) { Serial.println("usage: quick <0-11> <text>"); return; }
    snprintf(s_quick[i], sizeof s_quick[i], "%s", sp + 1);
    s_prefs.begin("captalk", false);
    char qk[8];
    snprintf(qk, sizeof qk, "q%d", i);
    s_prefs.putString(qk, s_quick[i]);
    s_prefs.end();
    Serial.printf("quick[%d]=%s\n", i, s_quick[i]);
    return;
  }
  if (!strncmp(line, "key ", 4)) {
    // 注入按键：没有硬件时唯一的交互测试手段
    const char* k = line + 4;
    btn::Ev ev;
    if (!strncmp(k, "up", 2)) ev.id = btn::UP;
    else if (!strncmp(k, "down", 4)) ev.id = btn::DOWN;
    else if (!strncmp(k, "ok", 2)) ev.id = btn::OK;
    else { Serial.println("key up|down|ok [press|long|release|repeat]"); return; }
    const char* colon = strchr(k, ':');
    ev.kind = btn::PRESS;
    if (colon) {
      const char* t = colon + 1;
      if (!strncmp(t, "long", 4)) ev.kind = btn::LONG;
      else if (!strncmp(t, "release", 7)) ev.kind = btn::RELEASE;
      else if (!strncmp(t, "repeat", 6)) ev.kind = btn::REPEAT;
    }
    onBtn(ev);
    Serial.printf("key %s:%d page=%d\n", btn::name(ev.id), (int)ev.kind, (int)s_page);
    return;
  }
  if (!strcmp(line, "self 1") || !strcmp(line, "self 0")) {
    Serial.println("self: 本版用 enow 回环注入代替，见 vfake");
    return;
  }
  if (!strcmp(line, "vfake")) {
    // 造一条收到的语音（跳过射频），验证播放链路
    if (s_voiceLen > 0 && !audio::playing()) {
      s_voiceMine = false;
      s_wantPlay = true;
      Serial.printf("vfake=%d\n", s_voiceLen);
    } else {
      // 没有现成语音就造 1 秒 440Hz
      const int n = codec::RATE;
      for (int i = 0; i < n; i++)
        s_voice[i] = codec::ulawEncode((int16_t)(9000.0f * sinf(2.0f * PI * 440.0f * i / codec::RATE)));
      s_voiceLen = n;
      s_voiceMine = false;
      s_wantPlay = true;
      Serial.printf("vfake=%d\n", s_voiceLen);
    }
    return;
  }
  if (!strcmp(line, "batt")) {
    Serial.printf("batt %d%% %dmV\n", ui::battery(), ui::batteryMv());
    return;
  }
  if (!strncmp(line, "areg ", 5)) {
    int r = 0, v = 0;
    if (sscanf(line + 5, "%x %x", &r, &v) == 2) {
      const bool ok = audio::regWrite((uint8_t)r, (uint8_t)v);
      Serial.printf("areg %02X=%02X %d\n", r, v, (int)ok);
    }
    return;
  }
  if (!strncmp(line, "ard ", 4)) {
    int r = 0;
    if (sscanf(line + 4, "%x", &r) == 1) {
      Serial.printf("ard %02X=%d\n", r, audio::regRead((uint8_t)r));
    }
    return;
  }
  if (!strncmp(line, "amic", 4)) {
    const int ms = line[4] ? atoi(line + 5) : 1000;
    if (!audio::recStart()) { Serial.println("amic: audio not ready"); return; }
    const uint32_t t0 = millis();
    while ((int32_t)(millis() - t0) < ms) { audio::recTick(); delay(1); }
    const int n = audio::recStop();
    Serial.printf("amic ms=%d bytes=%d peak=%d\n", ms, n, audio::peak());
    return;
  }
  if (!strcmp(line, "toast")) {
    toast("测试提示", cfg::ACCENT);
    Serial.println("toast=测试提示");
    return;
  }
  Serial.printf("?\n");
}

static void serialTick() {
  static char buf[160];
  static int n = 0;
  while (Serial.available()) {
    const int c = Serial.read();
    if (c < 0) break;
    if (c == '\n' || c == '\r') {
      if (n > 0) { buf[n] = 0; cmdLine(buf); n = 0; }
    } else if (n < (int)sizeof buf - 1) {
      buf[n++] = (char)c;
    }
  }
}

// ═══════════════════════════════════════════════════════════
// setup / loop
// ═══════════════════════════════════════════════════════════
static void loadCfg() {
  s_prefs.begin("captalk", true);
  s_group = s_prefs.getUShort("group", 427);
  s_chan = s_prefs.getUChar("chan", 1);
  s_vol = s_prefs.getInt("vol", 70);
  s_sleepSec = s_prefs.getUShort("slp", 30);
  s_bright = s_prefs.getUChar("bl", 200);
  s_seq = s_prefs.getULong("seq", 0);
  String nk = s_prefs.getString("nick", "Passport");
  snprintf(s_nick, sizeof s_nick, "%s", nk.c_str());
  for (int i = 0; i < QUICK_N; i++) {
    char key[8];
    snprintf(key, sizeof key, "q%d", i);
    String s = s_prefs.getString(key, kDefaultQuick[i]);
    snprintf(s_quick[i], sizeof s_quick[i], "%s", s.c_str());
  }
  s_prefs.end();
}

void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.printf("\n%s %s (AI Passport / ESP32-C3)\n", cfg::FW_NAME, cfg::FW_VERSION);

  loadCfg();

  if (!screen.begin()) Serial.println("LCD 初始化失败");
  ui::begin();
  screen.setBright(s_bright);

  // 开机画面（没有硬件时，这一段"上电看得见"就是最容易确认的存活信号）
  ui::frameBegin();
  ui::clear(cfg::BG);
  ui::cn(56, 88, cfg::ACCENT, cfg::FW_NAME);
  ui::cn(52, 110, cfg::MUTED, cfg::FW_VERSION);
  ui::cn(30, 150, cfg::DIM, "ESP-NOW · 无网也能用");
  ui::frameEnd();

  btn::begin();
  histLoad();
  outLoad();   // 必须在 histLoad 之后：草稿要靠它把气泡重新挂回去

  const bool aok = audio::begin();
  Serial.printf("audio=%d (codec 不应答也能用文本)\n", (int)aok);
  audio::setVol(s_vol);

  if (s_online) {
    if (protoStart()) Serial.printf("ESP-NOW up ch%u self=%04X\n", (unsigned)s_chan, s_selfId);
    else { Serial.println("ESP-NOW 起不来，已转离线"); s_online = false; }
  }

  delay(600);
  s_lastAct = millis();
  s_booted = true;
  markDirty();
  Serial.println("ready");
}

void loop() {
  const uint32_t now = millis();

  serialTick();
  enow::poll();
  s_link.tick(now);
  audio::recTick();

  btn::Ev e;
  while (btn::poll(e)) onBtn(e);

  pumpOut(now);

  // BEACON：5 秒一次。带昵称和组号，对端靠它判断"有人在同组"
  if (s_online && s_linkUp && after(now, s_beaconAt, 5000)) sendBeacon();

  // 历史/草稿落盘（节流 10 秒；发送成功那一刻是立刻写的，见 pumpOut）
  if (s_histDirty && after(now, s_histAt, 10000)) histSave();
  if (s_outDirty && after(now, s_histAt, 10000)) outSave();

  // msgId 的高 16 位是设备 id、低 16 位是 seq。seq 回零会让对端把新消息
  // 当成"重传的旧消息"丢掉，所以每 5 秒存一次（它不是慢变量，但也不值得每条都写）。
  {
    static uint32_t savedSeq = 0;
    static uint32_t seqAt = 0;
    s_seq = s_link.nextSeq();
    if (s_seq != savedSeq && after(now, seqAt, 5000)) {
      savedSeq = s_seq;
      seqAt = now;
      s_prefs.begin("captalk", false);
      s_prefs.putULong("seq", s_seq);
      s_prefs.end();
    }
  }

  // 收到语音自动播（可穿戴设备看不见屏幕，声音才是通知）
  if (s_wantPlay && !audio::playing() && s_voiceLen > 0 && !s_voiceMine) {
    s_wantPlay = false;
    audio::play(s_voice, (size_t)s_voiceLen);
    markDirty();
  }

  sleepTick(now);

  if (s_dirty || after(now, s_lastDraw, 250)) draw(now);
  delay(2);
}
