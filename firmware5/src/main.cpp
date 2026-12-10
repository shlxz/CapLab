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
#include <nvs.h>
#include <esp_sleep.h>
#include <esp_system.h>
#include <WiFi.h>          // chk：射频实际状态探针
#include <esp_wifi.h>
#include <esp_phy_init.h>
#include <nvs_flash.h>     // esp_random()：生成配对码
#include <esp_ota_ops.h>   // ota：当前槽 / 下一个可写槽（A/B 手术后的诊断）
#include <esp_partition.h>
#include <Wire.h>
#include <math.h>
#include <string.h>

#include "audio.h"
#include "btn.h"
#include "cfg.h"
#include "codec.h"
#include "bootguard.h"

// 与 Passport Launcher 的握手（实现在文件末尾 setup 之前）
static bool launcherPresent();
static void  gotoLauncher();
#include "fwbsrv.h"
#include "lcd.h"
#include "link/espnow_tp.h"
#include "link/frag.h"
#include "proto.h"
#include "ui.h"
#include "voice_store.h"

// ═══════════════════════════════════════════════════════════
// 配置（NVS 命名空间 captalk）
// ═══════════════════════════════════════════════════════════
static Preferences s_prefs;

static uint16_t s_group   = 427;
static uint8_t  s_chan    = 1;
static int      s_vol     = 70;
static uint16_t s_sleepSec = 30;
/* 配对码（6 位，0 = 明文直通）。
 * Passport 上**只显示、不输入**：三键设备输入 6 位数字是刑罚。
 * 用户在 Cardputer 上输入同一个码，两台就通了。 */
static uint32_t s_cryptCode = 0;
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
  /* 这条消息的 msgId，**第一次发出去时分配、之后一直沿用**。
   * 不钉住的话，丢包重试会换新 msgId，接收端拼到一半就被顶掉（frag abort），
   * 每次都从第 1 片重来 —— 121 片的语音永远拼不齐，两边还都打"正常"日志。 */
  uint32_t msgId = 0;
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
/* 待存档的语音：收到时只记 msgId，真正的 flash 写在主循环里"没在录也没在放"
 * 的那一刻做。擦 6 个扇区要 150~250ms，插在播放中间就是一次断供破音。 */
static uint32_t s_pendSaveMsg = 0;
static uint16_t s_pendSaveDur = 0;

// ═══════════════════════════════════════════════════════════
// 链路
// ═══════════════════════════════════════════════════════════
static frag::Link s_link;

static uint16_t s_selfId = 0;
static uint32_t s_loopN = 0;        // 主循环计数：除以 uptime 就是每秒圈数（看有没有被阻塞）
static uint32_t s_peerAt = 0;
static uint16_t s_peerId = 0;
static char     s_peerNick[14] = {0};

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
/* 下一次重绘必须整屏（不能只画底部浮条）。说话/播放期间为了不拖慢主循环
 * 只重画浮条，但**新气泡到了必须立刻出现** —— 收到一条 3 秒语音，
 * 用户不能盯着空白气泡区等 3 秒才看到"有人说话"。 */
static bool     s_needFull = true;
static uint32_t s_lastDraw = 0;

// 息屏
static bool     s_dimmed = false;
static uint32_t s_lastAct = 0;

// 面板自检：置位后 loop 不再重绘，屏幕留着 ptest 画的色块。
// 用途 —— 分不清「屏没通」和「UI 没画」时，色块是最省事的判据。
static bool     s_dbgHold = false;

// 短句
static const char* const kDefaultQuick[] = {
    "在吗", "收到", "马上到", "等我一下", "好的", "不行",
    "吃饭了吗", "晚点说", "帮我一下", "我这边没事", "信号不好", "先这样",
};
static constexpr int QUICK_N = (int)(sizeof kDefaultQuick / sizeof kDefaultQuick[0]);
static char s_quick[QUICK_N][48];

static bool     s_linkUp = false;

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
  if (n == 0) {
    s_prefs.remove("hist");
    Serial.println("hist 存 0 条（已清）");
  } else {
    const size_t want = (size_t)n * sizeof(Msg);
    const size_t got = s_prefs.putBytes("hist", s_histTmp, want);
    /* 必须打出来：NVS 的 blob 有容量上限（分区 97% 与 508000B 取小），
     * 32 条 × sizeof(Msg)=176B ≈ 5.6KB 一般没问题，但超了会**静默失败** ——
     * 现场表现正是"聊天记录每次重启都没了"，而屏幕上从来不会说。 */
    Serial.printf("hist 存 %d 条 %uB → %s free=%u\n", n, (unsigned)want,
                  got == want ? "ok" : "FAIL(容量?)", (unsigned)s_prefs.freeEntries());
  }
  s_prefs.end();
  /* ⚠ putBytes 返回长度 **不代表落盘成功**：它只是 nvs_set_blob 的结果，
   * 真正的 commit 发生在 end()。分区满/页耗尽时 commit 失败，写进去的东西
   * 下次开机读出来是 0 —— 于是"存 ok、载入 0 条"。这里当场回读一次，
   * 把"写完能不能读回来"变成可以断言的证据。 */
  {
    s_prefs.begin("captalk", true);
    const size_t back = s_prefs.getBytesLength("hist");
    s_prefs.end();
    Serial.printf("hist 回读 %uB %s\n", (unsigned)back,
                  back >= (size_t)n * sizeof(Msg) ? "ok" : "!! 落盘失败（NVS 满？）");
  }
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
  Serial.printf("hist 载入 %d 条（blob %uB / 单条 %uB）\n",
                s_msgCount, (unsigned)got, (unsigned)one);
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
  s_prefs.putUChar("outver", 2);   // 与 outLoad 的 kOutVer 对齐，结构变了就递增
  s_prefs.end();
  s_outDirty = false;
}

static void outLoad() {
  s_prefs.begin("captalk", true);
  /* 结构改过（Out 里加了 msgId）就必须换版本号：`got % one == 0` 挡不住
   * "旧版块刚好也是 sizeof 的整数倍" 这种情况（32/48/64 都会命中），
   * 于是旧字节被当成新结构读出来，草稿变成乱码文本。宁可丢草稿。 */
  constexpr uint8_t kOutVer = 2;
  if (s_prefs.getUChar("outver", 0) != kOutVer) {
    s_prefs.end();
    s_prefs.begin("captalk", false);
    s_prefs.remove("out");
    s_prefs.putUChar("outver", kOutVer);
    s_prefs.end();
    s_outDirty = false;
    return;
  }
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
  s_needFull = true;      // 内容变了，下一次重绘不能再是"只画浮条"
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
  // 最后一轮回收：槽已经发完/发不出去、只是**还有气泡指着它**。
  // 上面那条"没人指才回收"看着安全，实际会死锁：MSG_MAX=32 条气泡、OUT_MAX=8 个槽，
  // 单向连发 8 条以后每个槽都被气泡指着 → 从此永远"发件箱满（8 条）"，
  // 必须重启才恢复（真实的现场表现是"发到第 9 条就说发件箱满"）。
  // 气泡右下角那个发送状态点只对最近几条有意义，为它把发件箱焊死不值得：
  // 这里把指针摘掉（out=-1，不再画状态点），槽就可以用了。
  for (int i = 0; i < cfg::OUT_MAX; i++) {
    if (s_out[i].state != OS_DONE && s_out[i].state != OS_FAIL) continue;
    for (int k = 0; k < cfg::MSG_MAX; k++)
      if (s_msgs[k].used && s_msgs[k].out == (int8_t)i) s_msgs[k].out = -1;
    memset(&s_out[i], 0, sizeof s_out[i]);
    s_out[i].used = true;
    s_out[i].state = OS_PENDING;
    s_out[i].kind = kind;
    s_out[i].bytes = bytes;
    if (text && n) {
      const size_t take = n < cfg::MSG_TEXT - 1 ? n : cfg::MSG_TEXT - 1;
      memcpy(s_out[i].text, text, take);
    }
    s_histDirty = true;        // 气泡的 out 指针变了，落盘一次
    s_outDirty = true;
    return i;
  }
  // 最后一轮：真的满了（8 个槽全在排队/重试）。这一轮决定了"没对端时发不发得出去"：
  //   `pumpOut` 在 `!s_linkUp` 时直接 return，所以没有对端时槽会**永远停在 PENDING**，
  //   既不重试也不失败 —— 连发第 11 条就开始 `send=0 pend=8`，一直到重启为止。
  //   一个人自己试机时这是最常见的状态，所以必须淘汰：优先淘汰已发完/发不出去的，
  //   其次淘汰最老的排队项（槽序≈年龄）。淘汰时把气泡的 out 摘成 -1。
  {
    int pick = -1;
    for (int i = 0; i < cfg::OUT_MAX; i++) {
      if (s_curOut == i || s_out[i].state == OS_SENDING) continue;
      if (s_out[i].state == OS_DONE || s_out[i].state == OS_FAIL) { pick = i; break; }
      if (pick < 0) pick = i;
    }
    if (pick >= 0) {
      for (int k = 0; k < cfg::MSG_MAX; k++)
        if (s_msgs[k].used && s_msgs[k].out == (int8_t)pick) s_msgs[k].out = -1;
      memset(&s_out[pick], 0, sizeof s_out[pick]);
      s_out[pick].used = true;
      s_out[pick].state = OS_PENDING;
      s_out[pick].kind = kind;
      s_out[pick].bytes = bytes;
      if (text && n) {
        const size_t take = n < cfg::MSG_TEXT - 1 ? n : cfg::MSG_TEXT - 1;
        memcpy(s_out[pick].text, text, take);
      }
      s_histDirty = true;
      s_outDirty = true;
      return pick;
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
    /* ★ 这里原来写的是 `pay <= sizeof s_voice`。`s_voice` 是 `uint8_t* const`
     * （指向 s_voiceBuf+4 的指针），**sizeof 一个指针 = 4** —— 于是任何超过 4 字节
     * 的语音都被静默丢掉：对方明明发出去了（它自己那边 tx=ok），这边 rxfrag 一路涨、
     * rxMsgs 也 +1，屏上却什么都不出现，串口一个字都不打。
     * 这个分支以前从没被真机走过（`vfake` 是绕过它直接写 s_voice 的），
     * 双机联调第一次就撞上了。判据必须用容量常数，不是 sizeof。 */
    /* ★ 容量判据要拿「音频字节」比 VOICE_BUF，不能拿整条载荷比。
     * 载荷 = 4 字节 codec 头（采样率/时长）+ 音频。3 秒语音音频 24000B，
     * 整条 24004B —— 判 `pay <= VOICE_BUF` 时就差这 4 个字节，
     * 于是**恰好满 3 秒的那条**被当成"超容量"整条丢掉（1.5 秒的一直好，
     * 所以前面所有测试都过）。而且这判据只影响"能不能播 + 上不上屏"，
     * 好在这条路径会打串口，否则又是"发得出去收不到、屏上一个字都没有"。 */
    const bool fits = cfg::voicePayloadFits(pay);
    if (fits) {
      /* ⚠ 收发共用同一块缓冲（s_voice = s_voiceBuf+4，g_link.send 也引用它）。
       * 正在发自己的语音、或正按着说话时把对方的语音 memcpy 进来，
       * 会**把正在发送的那条改掉** —— 对方听到的是两条拼起来的怪音。
       * 对讲机本来也是半双工：忙的时候只记气泡、不播，别拿数据换"听到了"。
       * 这一条必须判：s_link.busy()（分片还在发）/ s_curOut（发件箱在等 ACK）/ s_ptt。 */
      const bool busyTx = (s_curOut >= 0) || s_link.busy() || s_ptt;
      if (!busyTx) {
        memcpy(s_voice, data + codec::HDR, pay);
        s_voiceLen = (int)pay;
        s_voiceMine = false;
        s_wantPlay = true;
        s_pendSaveMsg = msgId;      // 播完再落 flash（见主循环）
        s_pendSaveDur = dur;
        Serial.printf("voice rx ok bytes=%d dur=%d\n", (int)pay, (int)dur);
      } else {
        Serial.printf("voice rx 忙(发/录中) bytes=%d dur=%d 只记气泡不播\n", (int)pay, (int)dur);
      }
      msgPush(false, nullptr, 0, -1, kind, src, msgId, (int16_t)dur);
      markDirty();
    } else {
      Serial.printf("voice rx 丢弃: 载荷 %u > 缓冲 %d\n", (unsigned)pay, cfg::VOICE_BUF);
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
  if (f.group != s_group) return;      // 别的组：不是给我们发的，忽略
  s_peerId = f.src;
  s_peerAt = millis();
  if (f.name && f.nameLen) {
    const uint8_t take = f.nameLen < sizeof s_peerNick - 1 ? f.nameLen : sizeof s_peerNick - 1;
    memcpy(s_peerNick, f.name, take);
    s_peerNick[take] = 0;
  }
}

static void onFrame(const uint8_t* d, size_t n) {
  // ★ FWB 固件传输旁路优先：它用 0xF7/0xF8/0xF9 三种 magic，
  //   与 chat 协议（0xC1 起步）不会撞。不先拦，固件帧会被当垃圾消息解析。
  //   注意这里已经在主循环里（enow::poll 的回调），写 flash 是安全的。
  if (fwbsrv::onFrame(d, n, millis())) return;

  proto::Frame f;
  if (proto::parse(d, n, f)) {
    // ★ 自己的帧一律不收。广播发出去之后会被对端**中继回来**（relay 是协议特性），
    //   不带这个判据时，自己说的话会以 peer 的身份再收到一遍 —— 屏幕上看起来
    //   就是"消息成对重复、对方重复了你的话"，而且对方还会再去中继你的中继。
    //   `handleBeacon()` 早就判了 `f.src == s_selfId`，DATA/ACK 这一路漏了。
    if (f.src == s_selfId) return;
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
  /* 加密状态要**每次上线都重设**：init() 只管缓冲，不动加密；
   * 但 off→en 之间用户可能改了配对码，这里跟着当前值走就不会有"改完要重启"。
   * setPasscode 是幂等的（同码返回 false），重复调用没有代价。 */
  s_link.setPasscode(s_cryptCode);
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

// queueVoice 的拒绝原因。**失败必须带回原因**：现场只看到"按键没反应"，
// 而拦下来的可能是"上一条还在发"、"发件箱满"，也可能是"根本没录到字节" ——
// 三者的修法完全不同。串口行里带 why= 就不用再猜。
enum : int { QV_OK = 0, QV_NOBYTES, QV_BUSY, QV_FULL, QV_TOOSHORT };

static const char* qvName(int why) {
  switch (why) {
    case QV_OK:       return "ok";
    case QV_NOBYTES:  return "nobytes";    // 录到 0 字节：录音层没供数
    case QV_BUSY:     return "busy";       // 上一条语音还在发，不能覆盖缓冲
    case QV_FULL:     return "full";       // 发件箱 8 个槽全在排队，回收不出来
    case QV_TOOSHORT: return "short";      // 不足 400ms，当点击处理（进短句面板）
    default:          return "?";
  }
}

/* ★ 「录音优先」：新录的这一句必须进得去，前面发不出去的直接放弃。
 *
 * g_link.send() **不拷贝载荷**，直接引用 s_voiceBuf；录音一开始就把这块缓冲
 * 覆盖掉。所以"上一条还在发"不能当成拒绝新录音的理由 —— 拒绝了就是
 * 按住说了话却什么都没发生（现场最容易被当成"按键坏了"，本机确实这样卡过）。
 *
 * 代价是那条没发出去的语音就此消失，气泡留着但不带送达标记。
 * 这是明确的产品取舍：不做留存、不排队等重试，发不出去就发不出去。
 * 只作废语音 —— 在飞的文字不引用 s_voiceBuf，让它照常发完。 */
static void dropVoicesForNewRecording() {
  bool abort = false;
  for (int i = 0; i < cfg::OUT_MAX; i++) {
    Out& o = s_out[i];
    if (!o.used || o.kind != proto::K_VOICE) continue;
    if (o.state == OS_DONE || o.state == OS_FREE) continue;
    if (o.state == OS_SENDING) abort = true;
    o.state = OS_DONE;
    s_outDirty = true;
  }
  if (s_curOut >= 0 && s_out[s_curOut].kind == proto::K_VOICE) s_curOut = -1;
  if (abort) s_link.abortTx();
}

static int queueVoice(int bytes) {
  if (bytes <= 0) return QV_NOBYTES;
  // g_link.send() **不拷贝**载荷，引用的是 s_voiceTx。再录一条会把这份缓冲
  // 覆盖掉，正在重传的那条语音就会把后半截发成新内容（听到"两句拼一起"）。
  // 所以全局只能有**一条**语音在发件箱里。但"正在发"和"发不出去"要区别对待：
  //   · OS_SENDING / OS_PENDING —— 真的在发，覆盖会把包拼错，必须拒绝；
  //   · OS_FAIL —— 已经确定发不出去（没有对端、多次重试失败），
  //     这条会一直重试下去，于是**后面每一句新录的话都被丢掉**，
  //     用户看到的就是"按住说了半天什么也没发出去"。
  //     这种情况直接用新的替换旧的（旧的气泡留着，那是已经说过的话）。
  for (int i = 0; i < cfg::OUT_MAX; i++) {
    Out& o = s_out[i];
    if (!o.used || o.kind != proto::K_VOICE) continue;
    if (o.state == OS_FAIL) { o.state = OS_DONE; s_outDirty = true; continue; }
    if (o.state == OS_SENDING) {
      toast("上一条语音还在发", cfg::WARN);
      return QV_BUSY;
    }
    if (o.state == OS_PENDING) {
      // 没有链路时 PENDING 也不可能真的在发（只由 pumpOut 调 send，而它要求 linkUp），
      // 这种"永远等下去"的排队项一样要能被替换：一个人自己试机就是没有对端，
      // 否则整个开机周期只能录**一条**，第二条起全被"上一条语音还在发"顶回来。
      if (!s_linkUp) { o.state = OS_DONE; s_outDirty = true; continue; }
      toast("上一条语音还在发", cfg::WARN);
      return QV_BUSY;
    }
  }
  const int slot = outNew(proto::K_VOICE, nullptr, 0, (int16_t)bytes);
  if (slot < 0) { toast("发件箱满（8 条）", cfg::DANGER); return QV_FULL; }
  s_voiceLen = bytes;
  s_voiceMine = true;
  msgPush(true, nullptr, 0, (int8_t)slot, proto::K_VOICE, s_selfId, 0,
          (int16_t)(bytes * 1000 / codec::RATE));
  s_outDirty = true;
  return QV_OK;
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
    const int r = s_link.send(o.kind, p, len, now, o.msgId);
    if (r >= 0) {
      // send() 返回的是 msgId 低 16 位；首次发送时 msgId 还是 0，需要补全高位
      if (!o.msgId) {
        o.msgId = proto::makeMsgId(s_selfId, (uint16_t)r);
        // 自己说的话也要能重播：msgId 只有发出去的那一刻才存在，所以在这里回填
        // 到对应的气泡上，并排进存档队列。否则翻历史时自己那条永远是「不能重播」，
        // 而微信里自己的语音是能重放的。
        for (int k = 0; k < cfg::MSG_MAX; k++) {
          Msg& m = s_msgs[k];
          if (!m.used || !m.mine || m.out != (int8_t)i || m.msgId) continue;
          m.msgId = o.msgId;
          if (m.voiceMs >= 0 && o.kind == proto::K_VOICE) {
            s_pendSaveMsg = o.msgId;
            s_pendSaveDur = (uint16_t)m.voiceMs;
          }
          break;
        }
      }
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

static void drawChatBar(bool force);

static void drawChat() {
  char idbuf[8];
  snprintf(idbuf, sizeof idbuf, "%04X", s_selfId);
  char mid[24];
  if (!s_online) snprintf(mid, sizeof mid, "离线 g%u ch%u", (unsigned)s_group, (unsigned)s_chan);
  else if (s_peerAt) snprintf(mid, sizeof mid, "%s ch%u", s_peerNick[0] ? s_peerNick : "在线", (unsigned)s_chan);
  else snprintf(mid, sizeof mid, "g%u ch%u", (unsigned)s_group, (unsigned)s_chan);

  /* 固件接收态必须**在聊天页上看得见**：这是三个键里唯一能表达的状态，
   * 用户进了设置点完"固件接收"回到聊天页，如果屏幕毫无变化，
   * 他会以为没生效、再点一遍，或者在 Cardputer 那边干等。 */
  if (fwbsrv::armed()) snprintf(mid, sizeof mid, "刷机就绪 %lus", (unsigned long)fwbsrv::armLeftSec());

  ui::statusBar(idbuf, mid, s_online && s_linkUp, ui::battery());

  // 消息区：从最新往回堆，直到顶部
  int y = cfg::BODY_Y + cfg::BODY_H - 2;
  char rows[ui::ROW_MAX][ui::ROW_LEN];

  if (s_msgCount == 0) {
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
      /* ▶ 只画在"真的能重播"的那些上。没存档的（重启前的老消息、或存档失败）
       * 画了三角就是骗人 —— 点下去只会弹「没有存档」。
       * 反过来，这条前缀也是"存档到底成没成功"的肉眼判据。 */
      if (vstore::has(m->msgId)) snprintf(vb, sizeof vb, "▶ %.1fs", m->voiceMs / 1000.0f);
      else                       snprintf(vb, sizeof vb, "%.1fs",   m->voiceMs / 1000.0f);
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

  /* force=true：上面刚 clear() 过整屏，缓存键必须作废，否则会被"没变化"跳过，
   * 浮条整条留白（看起来像"底部画不出来了"）。 */
  drawChatBar(true);   // 底部浮条抽出去，说话时可以只重画这一条
}

// 底部浮条：独立成函数，因为**说话期间只重画这一条**。
// 整屏重绘实测要 250ms（8 个气泡 + efont 中文），若每圈都整屏重绘，主循环只剩
// 4 圈/秒，录音跟着掉到 1/6 采样 —— 表现为"按住说了 1.5 秒只录到 0.16 秒"。
/* 接收固件的整屏提示。
 *
 * 为什么传输期间**只画这一屏**：写 flash 时 cache 被禁用，这时候去读字体常量
 * 或者重排 24 条气泡都可能取指失败。这一屏只有几行字和两个方块，是最轻的。
 * 画在两次 esp_ota_write 之间（单线程，不可能重叠），所以安全。
 *
 * 为什么必须有：没有它，用户看到的就是"屏幕卡住不动" —— 而刷机最长要一分钟，
 * 这一分钟里唯一能做的事就是盯着屏幕，什么都不变等于没有反馈。 */
static void drawFwRecv() {
  const uint32_t done = fwbsrv::rxDone();
  const uint32_t total = fwbsrv::rxTotal();
  const int pct = total ? (int)((uint64_t)done * 100 / total) : 0;

  ui::frameBegin();
  ui::clear(cfg::BG);
  ui::cn(16, cfg::BODY_Y + 40, cfg::ACCENT, "接收固件");

  char b[32];
  snprintf(b, sizeof b, "%d%%", pct);
  ui::cn(16, cfg::BODY_Y + 70, cfg::TEXT, b);

  const int bw = cfg::W - 32;
  screen.fillRect(16, cfg::BODY_Y + 100, bw, 14, cfg::SURFACE);
  screen.drawRect(16, cfg::BODY_Y + 100, bw, 14, cfg::LINE);
  if (total) screen.fillRect(17, cfg::BODY_Y + 101, (bw - 2) * pct / 100, 12, cfg::ACCENT);

  snprintf(b, sizeof b, "%lu / %lu KB", (unsigned long)(done / 1024),
           (unsigned long)(total / 1024));
  ui::cn(16, cfg::BODY_Y + 122, cfg::MUTED, b);
  ui::cn(16, cfg::BODY_Y + 150, cfg::MUTED, "写入后会自动校验");
  ui::cn(16, cfg::BODY_Y + 170, cfg::WARN, "请勿断电");
  ui::frameEnd();
}

static void drawChatBar(bool force);   // drawChat 在下面调它

/* 浮条分「静态」和「动态」两半。
 *
 * 为什么要拆：一句中文在 C3 上是逐字符画 12px 点阵，整条浮条 ≈ 62ms。
 * 录音时秒数每 0.1 秒变一次，如果每次都整条重画，就是 62ms × 10 次/秒 ——
 * 主循环被拖到 4~9 圈/秒，按键、收包、I2S 供数全跟着慢（实测 `slow loop` 刷屏）。
 * 拆开之后：静态那半（提示语/分隔线）只在状态真的变了才画，
 * 动态那半只有 3px 进度条 + "● 录音 1.2s" 这几个字。 */
static uint32_t s_barStaticKey = 0xFFFFFFFFu;
static uint32_t s_barDynKey    = 0xFFFFFFFFu;

/* 音量浮条：播放时按上/下调音量，浮条盖住底部两行提示，1.5 秒后自动收回。
 * 用"截止时间戳"而不是布尔位——布尔位要靠另一个定时器清，多一处状态就多一处
 * 忘记清的机会（息屏/切页/断链都会走到那些分支）。 */
static uint32_t s_volBarAt = 0;
static bool volBarOn() { return s_volBarAt && (int32_t)(millis() - s_volBarAt) < 0; }

static uint32_t barStaticKey() {
  uint32_t k = 0;
  if (s_ptt)    k |= 1u;          // 录音态与待机态文案完全不同
  if (s_online) k |= 2u;
  const int pend = outPending();
  k |= (uint32_t)(pend & 0x3F) << 4;
  if (ui::toastActive())                k |= 1u << 12;   // toast 会盖住浮条首行
  if (s_newBelow > 0 && s_scroll > 0)   k |= 1u << 13;
  if (s_scroll > 0)                     k |= 1u << 15;   // 历史态：浮条文案整段不同
  if (volBarOn()) { k |= 1u << 14; k |= (uint32_t)(s_vol & 0x7F) << 16; }
  return k;
}

static void drawChatBar(bool force) {
  const int by = cfg::BAR_Y;
  const uint32_t sk = barStaticKey();
  const int ms = s_ptt ? audio::recMs() : -1;
  const uint32_t dk = ms < 0 ? 0u : (uint32_t)(ms / 100);

  const bool redrawStatic = force || sk != s_barStaticKey;
  if (!redrawStatic && dk == s_barDynKey) return;   // 什么都没变 → 一次 flash 都不写

  if (redrawStatic) {
    s_barStaticKey = sk;
    screen.fillRect(0, by, cfg::W, cfg::BAR_H, cfg::SURFACE);
    screen.drawFastHLine(0, by, cfg::W, cfg::LINE);
  }

  if (s_ptt) {
    /* 动态：进度条 + 秒数。秒数那行先擦一条出来，避免旧字符残留
     * （"1.9s" 与 "1.10s"… 长度不同，只覆盖画会留尾巴）。 */
    screen.fillRect(0, by + 2, cfg::W, 3, cfg::SURFACE);
    const int pct = ms * 100 / (cfg::VOICE_MAX_SEC * 1000);
    screen.fillRect(0, by + 2, cfg::W * (pct > 100 ? 100 : pct) / 100, 3, cfg::DANGER);
    screen.fillRect(cfg::MARGIN, by + 14, 110, 20, cfg::SURFACE);
    char tb[32];
    snprintf(tb, sizeof tb, "● 录音 %.1fs", ms / 1000.0f);
    ui::cn(cfg::MARGIN, by + 16, cfg::DANGER, tb);
    if (redrawStatic) ui::cn(cfg::MARGIN, by + 34, cfg::DIM, "松开就发 · 不足 0.4s 算点击");
    s_barDynKey = dk;
    return;
  }
  s_barDynKey = 0xFFFFFFFFu;   // 退出录音态：下次进来必须重画动态

  /* 音量浮条：盖掉两行提示，画"音量 NN%" + 一条横条。
   * 这是微信里"听语音时按音量键"的那个反馈——没有它用户按了上/下
   * 只能看到屏幕没反应，会以为按键坏了。 */
  if (volBarOn()) {
    screen.fillRect(0, by, cfg::W, cfg::BAR_H, cfg::SURFACE);
    screen.drawFastHLine(0, by, cfg::W, cfg::LINE);
    char vb[32];
    snprintf(vb, sizeof vb, "音量 %d%%", s_vol);
    ui::cn(cfg::MARGIN, by + 8, cfg::ACCENT, vb);
    const int bw = cfg::W - 2 * cfg::MARGIN;
    screen.fillRect(cfg::MARGIN, by + 34, bw, 8, cfg::SURFACE2);
    screen.fillRect(cfg::MARGIN, by + 34, bw * s_vol / 100, 8, cfg::ACCENT);
    if (redrawStatic) ui::cn(cfg::MARGIN + 90, by + 8, cfg::DIM, "上/下 调 · 松手即存");
    s_barDynKey = 0xFFFFFFFFu;
    return;
  }

  if (redrawStatic) {
    const int pend = outPending();
    if (!s_online) {
      ui::cn(cfg::MARGIN, by + 10, cfg::WARN, "离线 · 写完会存草稿");
      ui::cn(cfg::MARGIN, by + 28, cfg::DIM, "长按「下」上线");
    } else if (pend > 0) {
      char tb[40];
      snprintf(tb, sizeof tb, "待发 %d 条", pend);
      ui::cn(cfg::MARGIN, by + 10, ui::toastActive() ? cfg::MUTED : cfg::WARN, tb);
      ui::cn(cfg::MARGIN, by + 28, cfg::DIM, "确定 说话 · 短按 短句");
    } else if (s_scroll > 0) {
      /* 翻历史时的浮条：必须明说"按确定是重播"，否则用户以为按了会录音，
       * 或者以为按了会发出去。这一条比什么图标都管用。 */
      ui::cn(cfg::MARGIN, by + 10, cfg::ACCENT, "确定 重播这条");
      ui::cn(cfg::MARGIN, by + 28, cfg::DIM, "上 更早 · 下 回最新");
    } else {
      ui::cn(cfg::MARGIN, by + 10, cfg::MUTED, "按住确定 说话");
      ui::cn(cfg::MARGIN, by + 28, cfg::DIM, "短按 短句 · 上长按 设置");
    }
  }

  // 新消息提示（滚上去的时候）
  if (redrawStatic && s_newBelow > 0 && s_scroll > 0) {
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

  /* 7 行。BODY_H 是 244，rowH 30 → 210，放得下。
   * 配对码排在"关于"之前，因为它是设置里唯一一台设备上改不了、必须去另一台改的项。 */
  /* 第 7 项的文字随环境变：装了 Launcher 时它是"进 Launcher"（把控制权交回去），
   * 没装时才退回老的"固件接收"。同一个位置两种含义，文字必须自己说清楚。 */
  static char s_lbl6[16] = "固件接收";
  snprintf(s_lbl6, sizeof s_lbl6, "%s", launcherPresent() ? "进 Launcher" : "固件接收");
  const char* label[] = {"组号", "信道", "音量", "息屏", "配对码", "清空历史", s_lbl6, "关于"};
  const int n = 8;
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
      case 0: snprintf(vb, sizeof vb, "%u", (unsigned)s_group);
              if (s_setEdit && s_setSel == 0) snprintf(vb, sizeof vb, "[%u]", (unsigned)s_editVal);
              break;
      case 1: snprintf(vb, sizeof vb, "ch%u", (unsigned)(s_setEdit && s_setSel == 1 ? s_editVal : s_chan));
              break;
      case 2: snprintf(vb, sizeof vb, "%d%%", s_setEdit && s_setSel == 2 ? s_editVal : s_vol);
              break;
      case 3: snprintf(vb, sizeof vb, "%us", s_setEdit && s_setSel == 3 ? s_editVal : s_sleepSec);
              break;
      /* 配对码：显示成 6 位数字，方便照抄到另一台。
       * 0 显示 off —— 让"我现在是明文"这件事一眼可见，而不是空白
       * （空白会被当成"还没加载"）。 */
      case 4:
        if (s_cryptCode) snprintf(vb, sizeof vb, "%06lu", (unsigned long)s_cryptCode);
        else             snprintf(vb, sizeof vb, "off");
        break;
      case 5: snprintf(vb, sizeof vb, "→ 长按确定"); break;
      case 6:
        if (fwbsrv::armed()) snprintf(vb, sizeof vb, "%lus", (unsigned long)fwbsrv::armLeftSec());
        else                 snprintf(vb, sizeof vb, "%s", launcherPresent() ? "→ 重启" : "→ 确定");
        break;
      case 7: snprintf(vb, sizeof vb, "v%s", cfg::FW_VERSION); break;
    }
    ui::cnFit(140, y + 6, cfg::W - 150, sel ? cfg::TEXT : cfg::MUTED, vb);
  }

  const int by = cfg::BAR_Y;
  screen.fillRect(0, by, cfg::W, cfg::BAR_H, cfg::SURFACE);
  screen.drawFastHLine(0, by, cfg::W, cfg::LINE);
  if (s_setEdit) {
    ui::cn(cfg::MARGIN, by + 16, cfg::ACCENT, "上下调整 · 确定保存");
    ui::cn(cfg::MARGIN, by + 34, cfg::DIM, "长按上 取消");
  } else if (s_setSel == 4) {
    /* 配对码这一行的提示必须独立写。
     * 沿用"确定进入"会让人以为能在这儿输入数字 —— 这台只有三个键，
     * 输不了 6 位。真正的输入在另一台设备上。 */
    ui::cn(cfg::MARGIN, by + 16, cfg::ACCENT, "确定 生成配对码");
    ui::cn(cfg::MARGIN, by + 34, cfg::DIM, "长按确定 关闭加密");
  } else {
    ui::cn(cfg::MARGIN, by + 16, cfg::MUTED, "上下选 · 确定进入");
    ui::cn(cfg::MARGIN, by + 34, cfg::DIM, "长按上 回聊天");
  }
}

static void draw(uint32_t now) {
  (void)now;
  ui::frameBegin();
  // 「只重画底部浮条」的判据要覆盖**放对方的语音**：播放和录音都会每圈刷进度，
  // 只放行 ptt 的话，收到一条 3 秒语音就是连续 3 秒的整屏重绘（实测 110ms/圈、
  // 主循环 9 圈/秒）—— 这期间串口命令、按键、收包全都被拖慢，而且完全没必要：
  // 播放中气泡区不会变。两个状态合成一个条件。
  /* 录音/放音期间**一律只画浮条**，即使有新消息（s_needFull）也不整屏重画。
   * 原因不是"好看不好看"，是**音频**：一次整屏重画实测 200ms（24 条气泡），
   * 这 200ms 里主循环不转，I2S 的 DMA 环直接溢出 —— 实测按住 3 秒只录到
   * 45248/48000 帧（差 5.7%），放音同理会出现断续。
   * 新消息留到语音结束后补一次整屏（loop 里看 busy 的下降沿 markDirty）。 */
  const bool busyBar = (s_ptt || audio::playing()) && s_page == P_CHAT;
  if (busyBar) {
    drawChatBar(false);
  } else {
    ui::clear(cfg::BG);
    switch (s_page) {
      case P_CHAT: drawChat(); break;
      case P_PICK: drawPick(); break;
      case P_SET:  drawSet();  break;
    }
  }
  ui::drawToast();
  ui::frameEnd();
  // ⚠ 必须用 millis()，不能用入参 now：now 是进 loop() 时抓的，而这一圈
  //   可能已经跑了 250ms（重绘比想象的慢得多）。用旧时间戳写回去，
  //   下一圈"距上次重绘 > 250ms"立刻成立 → 又重绘 → **自锁在 250ms 一圈**。
  s_lastDraw = millis();
  s_dirty = false;
  if (!busyBar) s_needFull = false;   // 只画了浮条就不算"已整屏"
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
  s_prefs.putInt("volv", 2);        // 标记：这份 vol 是新语义（0..100 → DAC 0dB 满）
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

/* 配对码的统一入口（设置页和串口命令都走这里）。
 * 一定要落 NVS 再改链路：先改内存的话，掉电重启会回到旧码 ——
 * 用户会认为"设过了但没生效，是不是坏了"。 */
static void applyPasscode(uint32_t code) {
  s_cryptCode = code % 1000000u;
  s_prefs.begin("captalk", false);
  s_prefs.putUInt("pass", s_cryptCode);
  s_prefs.end();

  s_link.setPasscode(s_cryptCode);

  char b[40];
  if (s_cryptCode) snprintf(b, sizeof b, "配对码 %06lu", (unsigned long)s_cryptCode);
  else             snprintf(b, sizeof b, "加密已关闭");
  /* 关掉加密用 WARN 色：这是个"降级"操作（之后谁都能听），
   * 而且另一台如果还开着，立刻就断联 —— 得让这一个瞬间显眼。 */
  toast(b, s_cryptCode ? cfg::OK : cfg::WARN);
  markDirty();
}

/* 生成一个新码。范围 100000..999999：**不要前导零**，
 * 因为用户是照着屏幕一位一位往另一台设备上敲的，
 * "0482913" 少打一个 0 就变成另一个码，而这种错误最难自查。 */
static void newPasscode() {
  uint32_t c = s_cryptCode;
  while (c == s_cryptCode) c = 100000u + (esp_random() % 900000u);
  applyPasscode(c);
}

static void saveVolNow() {
  s_prefs.begin("captalk", false);
  s_prefs.putInt("vol", s_vol);
  s_prefs.putInt("volv", 2);
  s_prefs.end();
}

/* 音量条到期：收回浮条 + 落盘一次。
 * 不在按键里直接存：按住连调会一次写好几十遍 NVS，白磨损。
 * 也不能等"下次进设置页才存"：那样重启就回旧值，用户会以为音量根本没生效。 */
static void volBarTick() {
  if (!s_volBarAt) return;
  if ((int32_t)(millis() - s_volBarAt) < 0) return;
  s_volBarAt = 0;
  saveVolNow();
  markDirty();
  Serial.printf("vol=%d 已存\n", s_vol);
}

/* 待存的那条，立刻写掉。
 * 为什么需要"立刻"这个变体：重播会拿 s_voice 当读缓冲，把还没落盘的那条覆盖掉。
 * 与其在重播路径里加一堆"等一会儿再点"的判断，不如先把账结清。 */
static void flushVStore() {
  if (!s_pendSaveMsg) return;
  const uint32_t id = s_pendSaveMsg;
  s_pendSaveMsg = 0;
  const size_t n = (size_t)s_voiceLen;
  if (vstore::save(id, s_voice, n, s_pendSaveDur))
    Serial.printf("vstore 存 ok id=%08X %uB\n", (unsigned)id, (unsigned)n);
  else
    Serial.printf("vstore 存 fail id=%08X %uB\n", (unsigned)id, (unsigned)n);
}

/* 重播历史里的某一条语音。back 与 msgAt 同一套编号（0 = 最新）。
 * 用 s_voice 当读缓冲：那份 24KB 本来就在（收语音用），不额外占内存。
 * 代价是重播期间若刚好来新语音会互相覆盖 —— 半双工的设备本来就不会一边听
 * 一边收，真撞上了也是"新语音优先"（用户在等的显然是新的那条）。 */
static void replayVoice(int back) {
  Msg* m = msgAt(back);
  if (!m || !m->used) { Serial.printf("replay: back=%d 不存在\n", back); return; }
  if (m->voiceMs < 0) {
    /* 翻到的是文字（历史里文字和语音混着，这是常态）。微信里点文字不会播，
     * 但我们只有三颗键、没有"点哪条"的精度，弹个 toast 就等于"这一下白按"。
     * 所以就近找一条能播的：先往新的方向找，再往旧的方向找。 */
    int pick = -1;
    for (int d = 1; d < s_msgCount && pick < 0; d++) {
      const int cands[2] = {back - d, back + d};
      for (int ci = 0; ci < 2 && pick < 0; ci++) {
        const int c = cands[ci];
        if (c < 0 || c >= s_msgCount) continue;
        Msg* o = msgAt(c);
        if (o && o->used && o->voiceMs >= 0 && vstore::has(o->msgId)) pick = c;
      }
    }
    if (pick < 0) {
      Serial.printf("replay: back=%d 是文字，附近也没有存档语音\n", back);
      toast("附近没有可重播的语音", cfg::WARN);
      return;
    }
    Serial.printf("replay: back=%d 是文字 → 就近改用 back=%d\n", back, pick);
    back = pick;
    m = msgAt(back);
  }
  if (s_ptt) { Serial.println("replay: 正在录音，忽略"); toast("正在录音", cfg::WARN); return; }
  flushVStore();
  if (audio::playing()) audio::stopPlay();
  uint16_t dur = 0;
  const size_t n = vstore::load(m->msgId, s_voice, cfg::VOICE_BUF, &dur);
  if (!n) {
    Serial.printf("replay: back=%d id=%08X 没有存档\n", back, (unsigned)m->msgId);
    toast("没有存档（重启前的老消息）", cfg::WARN);
    return;
  }
  s_voiceLen = (int)n;
  s_voiceMine = true;          // 重播不触发"再存一次"
  s_wantPlay = false;
  audio::playStart(s_voice, n);
  Serial.printf("replay ok back=%d id=%08X bytes=%u dur=%d\n", back, (unsigned)m->msgId,
                (unsigned)n, (int)dur);
  markDirty();
}

static void onChatBtn(const btn::Ev& e) {
  /* 正在放语音时，上/下 = 调音量（微信里"听着觉得小，掏音量键"就是这个动作）。
   * 浮条还没消失（1.5s）时也算 —— 一条 2 秒的语音，等用户反应过来想再调一档，
   * 声音已经放完了；那时按下去若变回"翻历史"，手感就是"按一下调音量、再按一下就
   * 不知道跑到哪去了"。所以判据是"正在放 或 浮条还亮着"。 */
  if ((audio::playing() || volBarOn()) &&
      (e.kind == btn::PRESS || e.kind == btn::REPEAT) &&
      (e.id == btn::UP || e.id == btn::DOWN)) {
    s_vol += (e.id == btn::UP) ? 5 : -5;
    if (s_vol < 0) s_vol = 0;
    if (s_vol > 100) s_vol = 100;
    audio::setVol(s_vol);
    s_volBarAt = millis() + 1500;
    markDirty();
    Serial.printf("vol=%d 音量条\n", s_vol);
    return;
  }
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
    /* 正在翻历史（s_scroll > 0）时，确定键是「点这条」而不是「我要说话」。
     * 微信里翻着旧消息按下去不会开始录音，这里同理；而且照旧开录的话，
     * 那 0.4 秒会白占 s_voice，重播反而听不成了。 */
    if (s_scroll > 0) {
      Serial.printf("ok 选消息 back=%d（松手重播）\n", s_scroll);
      return;
    }
    // 只看「在线」，不再要求 linkUp：linkUp 是"最近收到过对端"的标志，
    // 对端一断就掉。原来两样都要，结果是**没人应答时按确定完全没反应**
    // （不录音、不提示、串口也不说话）——现场只会得出"按键坏了"的结论。
    // 录音本身是本地操作，录完进发件箱，对端回来自然重发。
    if (s_online) {
      // ⚠ 已经在录的时候再来一次 PRESS（按住不放的重复事件、或上一轮没收干净）
      //   绝不能把 s_ptt 写成 recStart() 的返回值：recStart 会因为 s_recOn 为真
      //   返回 false，于是 s_ptt=false 而 audio 还在录 —— 录音层永远停不下来，
      //   codec 一直通电，而且**之后每一次按键都会因为 s_recOn 为真而录不了音**，
      //   表现就是"对讲彻底没反应，必须重启"。这个坑真踩过（0.3.20 那轮时好时坏）。
      if (!s_ptt) {
        // 正在放对方的语音就先掐掉：按住说话 = 我要说话了，别让播放占着 DAC
        if (audio::playing()) audio::stopPlay();
        dropVoicesForNewRecording();     // 录音优先：在飞的语音让路
        s_ptt = audio::recStart();
        if (!s_ptt) audio::recStop();     // 清掉可能卡住的录音状态，别留后患
        s_pttLong = false;
      }
      Serial.printf("ptt start ok=%d link=%d\n", (int)s_ptt, (int)s_linkUp);
    } else {
      Serial.printf("ptt start 拒绝 online=%d link=%d\n", (int)s_online, (int)s_linkUp);
      toast("离线，先长按下上线", cfg::WARN);
    }
    markDirty();
    return;
  }
  if (e.kind == btn::LONG && e.id == btn::OK && s_ptt) { s_pttLong = true; markDirty(); return; }
  if (e.kind == btn::RELEASE && e.id == btn::OK) {
    if (!s_ptt) {
      // 翻历史时按确定：这一下是"点那条语音听一遍"
      if (s_scroll > 0) { replayVoice(s_scroll); return; }
      return;
    }
    const int ms = audio::recMs();
    const int bytes = audio::recStop();
    s_ptt = false;
    s_pttLong = false;
    // 串口必须回这一行：PTT 的失败分支（时长不够 / 发件箱拒收）在屏幕上只是
    // 一个一闪而过的 toast，抓图抓不到、自动化也没法断言。数值才是判据。
    int queued = 0;
    int why = QV_OK;
    if (ms >= 400) {
      why = bytes > 0 ? queueVoice(bytes) : QV_NOBYTES;
      if (why == QV_OK) {
        memcpy(s_voice, audio::recBuf(), (size_t)bytes);   // 发件箱要留一份，录音缓冲会复用
        s_voiceLen = bytes;
        s_voiceMine = true;
        queued = 1;
      }
    } else {
      // 不足 400ms 当"点击"处理 → 进快捷短句面板。这一分支必须留下痕迹，
      // 否则和"按键被吞掉"看起来一模一样（自动化只会报"没入队"）。
      why = QV_TOOSHORT;
      s_page = P_PICK;
      s_pickSel = 0;
    }
    // starve：录音期间 i2s_read 空手而归的次数。按住 1.5 秒只录到 0.15 秒时，
    // 这个数就是判据：涨得很凶 = I2S 没供数；几乎不动 = 数据被别人读走了。
    // peak：本次录音的峰值（0..32767）。"声音小"到底是录小了还是放小了，
    // 只有这个数能分得开——放音端再怎么归一化也救不回一条 -40dBFS 的录音。
    Serial.printf("ptt ms=%d bytes=%d queued=%d why=%s pend=%d peak=%d starve=%lu tick=%lu frames=%lu\n",
                  ms, bytes, queued, qvName(why), outPending(), audio::peak(),
                  (unsigned long)audio::recStarve(),
                  (unsigned long)audio::recTicks(), (unsigned long)audio::recFrames());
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

/* 「确定」按下时刻。btn 层的语义是 PRESS →（长按）LONG → RELEASE，
 * 短按和长按**都会**收到 RELEASE，所以只靠 kind 分不出这两者，
 * 只能自己记时间。700ms 比 btn::LONG（默认 600ms）略大一点，
 * 留出抖动余量 —— 卡在边界上的长按不该变成"关掉加密"。 */
static uint32_t s_okAt = 0;

static void onSetBtn(const btn::Ev& e) {
  if (s_setEdit) {
    if (e.id == btn::UP && (e.kind == btn::PRESS || e.kind == btn::REPEAT)) { setStep(s_setSel, +1); markDirty(); return; }
    if (e.id == btn::DOWN && (e.kind == btn::PRESS || e.kind == btn::REPEAT)) { setStep(s_setSel, -1); markDirty(); return; }
    if (e.kind == btn::RELEASE && e.id == btn::OK) { setApply(s_setSel); s_setEdit = false; markDirty(); return; }
    if (e.kind == btn::LONG && e.id == btn::UP) { s_setEdit = false; markDirty(); return; }
    return;
  }
  if (e.kind == btn::PRESS && e.id == btn::OK) { s_okAt = millis(); return; }
  if (e.kind == btn::PRESS && e.id == btn::UP) { if (s_setSel > 0) --s_setSel; markDirty(); return; }
  if (e.kind == btn::PRESS && e.id == btn::DOWN) { if (s_setSel < 7) ++s_setSel; markDirty(); return; }
  if (e.kind == btn::LONG && e.id == btn::UP) { s_page = P_CHAT; markDirty(); return; }
  if (e.kind == btn::RELEASE && e.id == btn::OK) {
    /* 配对码这一行**不进入编辑态**：这台只有上/下/确定，输不了 6 位数字。
     *   短按 = 开 / 关切换
     *   长按 = 换一个新码（另一台还没改的时候用这个，避免"先关再开"两次断联）
     */
    if (s_setSel == 4) {
      const uint32_t held = millis() - s_okAt;
      if (held >= 700)       newPasscode();          // 长按：换码
      else if (s_cryptCode)  applyPasscode(0);       // 短按：关掉
      else                   newPasscode();          // 短按：开启
      return;
    }
    if (s_setSel <= 3) {
      s_setEdit = true;
      s_editVal = setValueOf(s_setSel);
      markDirty();
      return;
    }
    if (s_setSel == 5) {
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
    if (s_setSel == 6) {
      /* 装了 Launcher 时，接收固件交给它做，这里只负责把控制权交回去。
       * ⚠ 绝不能在 ota_1 上 arm：运行在 ota_1 时 esp_ota_get_next_update_partition()
       * 返回的是 app0 —— 那正是 Launcher 自己，写进去等于把唯一能救命的东西擦掉。 */
      if (launcherPresent()) {
        toast("重启进 Launcher", cfg::OK);
        markDirty();
        gotoLauncher();
        return;
      }
      /* 固件接收：这是**没有键盘的这台设备**唯一能进接收态的入口。
       * 窗口 120 秒，超时自动关闭；期间聊天页状态栏显示倒计时。
       * 不常开是为了防止"平时挂着"—— 接收态会真的写 flash。 */
      if (fwbsrv::armed()) {
        fwbsrv::disarm();
        toast("已退出固件接收", cfg::WARN);
      } else {
        fwbsrv::arm(120000);
        toast("等待接收 120s", cfg::OK);
        s_page = P_CHAT;          // 倒计时画在聊天页状态栏上，回那儿才看得见
      }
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
static uint8_t s_wokeBy = 0xFF;    // 是哪一键把屏幕点亮的（用来识别"黑屏按住就要说话"）

static bool s_injecting = false;   // 正在注入按键（区分"键盘/真按键"与"串口注入"）

static void onBtn(const btn::Ev& e) {
  // 按键事件全从这里过，打一行是最省事的排错手段：
  // 真按键和串口注入走同一条路，但来源不同 —— "按键消失了/多出来一次"
  // 这类问题只有把两者分开看才能定案。
  Serial.printf("ev %s:%d%s%s\n", btn::name(e.id), (int)e.kind,
                s_injecting ? " inj" : " hw", s_dimmed ? " dim" : "");
  if (s_dimmed) {
    // 息屏后的第一下只负责点亮，**而且连它的松开也吞掉**。
    // 只吞按下的话，松开那一下照样会走短按逻辑 —— 用户想点亮屏幕，
    // 结果"确定"的松开打开了短句面板（或直接发出去一句）。
    if (e.kind != btn::RELEASE) { s_swallow = e.id; s_wokeBy = e.id; wake(); }
    /* ★ 串口注入不算"人按一下只想看看屏幕"。
     * 自动化在屏幕自动息屏（默认 30 秒）之后发 `key ok`，会被上面这条整组吞掉：
     * 串口里只有 `ev OK:0 inj dim`，没有 `ptt start`，没有任何 ptt 行 ——
     * 现场只能得出"按键注入坏了"或"录音坏了"，其实是屏幕黑着在吞键。
     * 注入一律先点亮再照常处理（真人路径保持"吞一下"的语义不变）。 */
    if (!s_injecting) return;
    s_swallow = 0xFF;
    s_wokeBy = 0xFF;
  }
  // ★ 息屏状态下按住确定不放 = 直接说话。
  //   对讲机的真实用法是"不看屏、按住就说"，而上面那条"第一下只点亮"会让
  //   第一口话整段丢掉（屏幕黑着按确定 → 只有背光起来，什么都没录）。
  //   按键稳定按住到 LONG 就说明用户确实在按着 —— 这时候补开录音，
  //   并放掉 s_swallow，让随后的松手正常走"收工入队"。
  //   （OK 的 LONG 在别的分支只用于"已录音时标记长按"，放这里没有冲突。）
  if (s_wokeBy == btn::OK && e.id == btn::OK && e.kind == btn::LONG) {
    s_wokeBy = 0xFF;
    s_swallow = 0xFF;
    if (s_online && !s_ptt) {
      if (audio::playing()) audio::stopPlay();
      dropVoicesForNewRecording();     // 录音优先：在飞的语音让路
      s_ptt = audio::recStart();
      if (!s_ptt) audio::recStop();
      s_pttLong = false;
      Serial.printf("ptt start ok=%d via=wake link=%d\n", (int)s_ptt, (int)s_linkUp);
      markDirty();
    }
    return;
  }
  if (e.kind == btn::RELEASE && s_swallow == e.id) { s_swallow = 0xFF; s_wokeBy = 0xFF; return; }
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

// ── 时钟测量 ────────────────────────────────────────────
// 曾经用松循环数边沿（pinHz）和 RMT 读 RMTMEM（rmtHz）两条路，都废了：
// 前者 digitalRead 一次 1~2µs，2MHz 的 MCLK 跟不上；后者在 C3 上一碰
// RMTMEM 就 Store access fault，把设备直接打崩。两个函数已删除，别再捡回来。
// 可靠判据只剩两个：
//   · i2sRate() —— 驱动按寄存器反算的采样率，和 kHwRate 不一致 = 分频/槽数配错
//   · beep 的耗时比值 —— 数据吞吐被 DMA 实际消费速率限制，比值 >1 就是速率不对

/* barpx：把浮条区域真的读回来数"着色像素"。
 *
 * 为什么需要它：浮条现在带绘制缓存（键没变就不重画），一旦"整屏 clear 之后
 * 缓存键却命中了"，浮条会整条留白 —— 而串口、toast、逻辑全都正常，
 * 自动化只能看到"什么都没发生"。读回像素是唯一能证明"它真的画出来了"的判据。
 * （读屏走 SPI 回读，慢，但这只在自检时调一次。） */
static void cmdBarPx() {
  static uint16_t row[cfg::W];
  int ink = 0;
  uint16_t lo = 0xFFFF, hi = 0;
  /* 浮条的底色是 cfg::SURFACE（不是全局 BG），所以"墨迹"要按 SURFACE 判 ——
   * 按 BG 数的话整条 240x52 都是"墨迹"，判据等于没有。 */
  for (int y = cfg::BAR_Y; y < cfg::BAR_Y + cfg::BAR_H; y += 4) {
    screen.readRect(0, y, cfg::W, 1, row);   // LovyanGFX 的 readRect 返回 void
    for (int x = 0; x < cfg::W; ++x) {
      const uint16_t v = row[x];
      if (v < lo) lo = v;
      if (v > hi) hi = v;
      if (v != cfg::SURFACE) ++ink;
    }
  }
  /* 这块 ST7789 的 SPI 只管写：readRect 拿回来的是恒定值（实测三种状态
   * 都是 3120 = 采样点总数，全等于同一个值）。所以这里必须自证有效性 ——
   * 全片同值就明说"无效"，否则会给出一个"看起来通过"的假判据。 */
  if (lo == hi) {
    Serial.printf("barpx 回读无效（全 0x%04X）：这块屏 SPI 只写不读，"
                  "别拿它当像素判据\n", lo);
    return;
  }
  Serial.printf("barpx=%d barsk=%08lX 值域 %04X..%04X bar 区 %dx%d\n", ink,
                (unsigned long)s_barStaticKey, lo, hi, cfg::W, cfg::BAR_H);
}

static void cmdStat() {
  Serial.printf("stat up=%d link=%d self=%04X peer=%04X g%u ch%u vol=%d slp=%u\n",
                (int)enow::up(), (int)s_linkUp, s_selfId, s_peerId,
                (unsigned)s_group, (unsigned)s_chan, s_vol, (unsigned)s_sleepSec);
  Serial.printf("ver=%s page=%d msgs=%d scroll=%d pend=%d peak=%d\n",
                cfg::FW_VERSION, (int)s_page, s_msgCount, s_scroll,
                outPending(), audio::peak());
  // ptt/recms：对讲时唯一能从外部看到的进度。peak 只在录音里才有意义
  // （录完立刻断电，所以不录音时它停在"上一次的值"）。
  Serial.printf("free=%dKB audio=%d gross=%lu\n",
                (int)(ESP.getFreeHeap() / 1024), (int)audio::ok(),
                (unsigned long)s_link.nextSeq());
  // play/rec：播放是**阻塞**主循环的（最长一条语音 3 秒），这期间按键和串口都不响应。
  // 自动化测试必须能看到这个状态，否则"命令发出去没反应"会被误判成固件坏了。
  // recms/starve/loop 是"按住 1.5 秒只录到 0.15 秒"这类问题的三分法：
  //   recms 不涨 + starve 涨  → I2S 没供数（或主循环没转，看 loop/秒）
  //   loop/秒 明显偏低        → 主循环被别处阻塞（play 是阻塞的、NVS 写也会卡）
  //   recms 涨但字节数不对    → 数据被别人读走了（有残留的采集任务）
  // pgain/ppeak：播放端归一化的现场。响度问题以后只认这两个数，不靠耳朵：
  //   ppeak 是这条语音解码后的原始峰值，pgain 是最终乘的增益（100% = 不动）。
  //   ppeak 很低而 pgain 又撞到 200% 上限 → 那是录音太小，不是放音不够响。
  Serial.printf("audio play=%d rec=%d recms=%d plays=%lu starve=%lu loop=%lu pgain=%lu%% ppeak=%d\n",
                (int)audio::playing(), (int)audio::recording(), audio::recMs(),
                (unsigned long)audio::playCount(),
                (unsigned long)audio::recStarve(), (unsigned long)s_loopN,
                (unsigned long)audio::playGainX100(), (int)audio::playPeak());
  // rxAbort/drop/dup：一条语音"对方说发了、这边没上屏"时，这三个数就能定位
  //   rxAbort 涨 → 收一半被别条顶掉（并发两条消息）
  //   drop 涨    → 片本身非法（超容量/组号不符/fragTotal 越界）
  //   dup 涨     → 对方没收到 ACK，在反复重传
  Serial.printf("link tx=%lu fail=%lu rx=%lu rxfrag=%lu dup=%lu abort=%lu drop=%lu\n",
                (unsigned long)s_link.stats().txMsgs, (unsigned long)s_link.stats().txFails,
                (unsigned long)s_link.stats().rxMsgs, (unsigned long)s_link.stats().rxFrags,
                (unsigned long)s_link.stats().dupMsgs, (unsigned long)s_link.stats().rxAborted,
                (unsigned long)s_link.stats().dropped);
  /* 加密状态必须进 stat —— 自动化判据（以及"为什么一条都收不到"）
   * 全靠这三项。rxmismatch 非 0 就等于一句话说出了根因：两端模式不一致。 */
  Serial.printf("crypt=%s pass=%06lu rxbad=%lu rxmismatch=%lu\n",
                s_link.cryptOn() ? "on" : "off", (unsigned long)s_link.passcode(),
                (unsigned long)s_link.stats().cryptBad,
                (unsigned long)s_link.stats().cryptMismatch);
  // abort 的现场：只有真出过 abort 才打，平时不占行宽
  if (s_link.stats().rxAborted) {
    const auto& s = s_link.stats();
    Serial.printf("abort 现场: 旧 %08lX 收 %u/%u 片 | 新 %08lX 第 %u/%u 片\n",
                  (unsigned long)s.abortOldMsg, (unsigned)s.abortOldGot,
                  (unsigned)s.abortOldTotal, (unsigned long)s.abortNewMsg,
                  (unsigned)s.abortNewIdx + 1, (unsigned)s.abortNewTotal);
  }
  Serial.printf("enow txok=%lu txfail=%lu rx=%lu drop=%lu err=%lu busy=%lu last=%ld init=%ld st=%ld\n",
                (unsigned long)enow::stats().txOk, (unsigned long)enow::stats().txFail,
                (unsigned long)enow::stats().rx, (unsigned long)enow::stats().rxDrop,
                (unsigned long)enow::stats().txErr, (unsigned long)enow::stats().txBusy,
                (long)enow::stats().lastErr, (long)enow::stats().initRc, (long)enow::stats().lastStatus);
  Serial.printf("peer %s\n", s_peerAt ? s_peerNick : "none");
  Serial.printf("batt %d%% %dmV\n", ui::battery(), ui::batteryMv());
  Serial.printf("disp bright=%u dim=%d mv=%d\n", (unsigned)s_bright, (int)s_dimmed, btn::mv());
  { char vb[96]; vstore::info(vb, sizeof vb); Serial.println(vb); }
  Serial.printf("uptime=%lus\n", (unsigned long)(millis() / 1000));
}

/* ── 分区手术的诊断命令 ────────────────────────────────────────────────
 *
 * part / ota 存在的意义只有一个：**证明设备里现在到底是哪张分区表**。
 *
 * 为什么不能只看 `ver=0.4.0`：版本字符串来自 app 镜像，而分区表是另一块
 * flash（0x8000）。烧过「新 app + 旧分区表」这种半成品时，ver 会老老实实
 * 报 0.4.0，但 ota_1 根本不存在 —— 一切看起来正常，直到第一次 OTA 失败。
 * 所以这两个命令打的是**运行时从 flash 读回来的真值**，不是编译期常量。
 */
static const char* otaStateName(int s) {
  switch (s) {
    case ESP_OTA_IMG_NEW:            return "new";
    case ESP_OTA_IMG_PENDING_VERIFY: return "pending";
    case ESP_OTA_IMG_VALID:          return "valid";
    case ESP_OTA_IMG_INVALID:        return "invalid";
    case ESP_OTA_IMG_ABORTED:        return "aborted";
    case ESP_OTA_IMG_UNDEFINED:      return "undef";
    default:                         return "?";
  }
}

static void cmdPart() {
  static const char* labels[] = {"nvs", "otadata", "phy_init", "app0", "ota_1", "spiffs"};
  Serial.println("part:");
  for (size_t i = 0; i < sizeof labels / sizeof labels[0]; i++) {
    const esp_partition_t* p = esp_partition_find_first(
        ESP_PARTITION_TYPE_ANY, ESP_PARTITION_SUBTYPE_ANY, labels[i]);
    if (!p) {
      Serial.printf("  %-9s MISSING\n", labels[i]);
      continue;
    }
    Serial.printf("  %-9s off=0x%06lX size=0x%06lX end=0x%06lX type=%u sub=0x%02X\n",
                  p->label, (unsigned long)p->address, (unsigned long)p->size,
                  (unsigned long)(p->address + p->size),
                  (unsigned)p->type, (unsigned)p->subtype);
  }

  /* 判据写成一行结论，省得人眼逐行比对 —— 三个数同时对上才算手术成功：
   *   app0  1.5MB  ·  ota_1 起点 0x1A0000  ·  spiffs 起点仍是 0x320000
   * 最后一个尤其关键：它证明语音存档没有被迁走。 */
  const esp_partition_t* a = esp_partition_find_first(
      ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, NULL);
  const esp_partition_t* b = esp_partition_find_first(
      ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_1, NULL);
  const esp_partition_t* sp = esp_partition_find_first(
      ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, NULL);
  const bool ok = a && b && sp &&
                  a->size == 0x180000 &&
                  b->address == 0x1A0000 && b->size == 0x180000 &&
                  sp->address == 0x320000;
  Serial.println(ok ? "part AB=OK（双槽就位，spiffs 起点未变）"
                    : "part AB=FAIL（分区表不是手术后的版本）");
}

static void cmdOta() {
  const esp_partition_t* run = esp_ota_get_running_partition();
  const esp_partition_t* next = esp_ota_get_next_update_partition(NULL);
  esp_ota_img_states_t st = ESP_OTA_IMG_UNDEFINED;
  const esp_err_t rc = esp_ota_get_state_partition(run, &st);
  Serial.printf("ota run=%s@0x%06lX state=%s next=%s@0x%06lX\n",
                run ? run->label : "?",
                run ? (unsigned long)run->address : 0UL,
                (rc == ESP_OK) ? otaStateName((int)st) : "undef",
                next ? next->label : "none",
                next ? (unsigned long)next->address : 0UL);
  if (!next) Serial.println("ota 无双槽：烧 OTA 会写到自己身上，禁止");
}

static void fwbCmd(const char* args) {
  while (*args == ' ') ++args;
  if (!*args || !strcmp(args, "stat")) { fwbsrv::cmdStat(); return; }
  if (!strcmp(args, "arm") || !strncmp(args, "arm ", 4)) {
    // 默认窗口 120 秒。收完一包会自动退出接收态，但为了允许「这次不行再来一次」，
    // 窗口内可重复接收；超时自动关，避免忘了关一直挂着。
    uint32_t sec = 120;
    if (args[3] == ' ') sec = (uint32_t)atoi(args + 4);
    if (sec == 0) sec = 120;
    fwbsrv::arm(sec * 1000u);
    Serial.printf("fwb arm=%us\n", (unsigned)sec);
    return;
  }
  if (!strcmp(args, "off") || !strcmp(args, "disarm")) {
    fwbsrv::disarm();
    Serial.println("fwb armed=0");
    return;
  }
  Serial.println("fwb 用法: fwb | fwb arm [秒] | fwb off");
}

static void cmdLine(char* line) {
  // 去掉前后空白
  while (*line == ' ') ++line;
  char* end = line + strlen(line);
  while (end > line && (end[-1] == '\r' || end[-1] == '\n' || end[-1] == ' ')) *--end = 0;
  if (!*line) return;

  if (!strcmp(line, "ver")) { Serial.printf("ver=%s\n", cfg::FW_VERSION); return; }
  if (!strcmp(line, "part")) { cmdPart(); return; }
  if (!strcmp(line, "boot")) { bootguard::cmdStat(); return; }
  if (!strcmp(line, "home")) {
    if (!launcherPresent()) { Serial.println("no launcher"); return; }
    gotoLauncher();
  }
  if (!strcmp(line, "slot")) {
    const esp_partition_t* me = esp_ota_get_running_partition();
    const esp_partition_t* nx = esp_ota_get_next_update_partition(nullptr);
    Preferences p;
    p.begin("plch", true);
    const uint8_t pres = p.getUChar("present", 0);
    const uint8_t t = p.getUChar("try", 0);
    const uint8_t b = p.getUChar("bad", 0);
    p.end();
    Serial.printf("slot run=%s next=%s pl=%u try=%u bad=%u\n",
                  me ? me->label : "?", nx ? nx->label : "?",
                  (unsigned)pres, (unsigned)t, (unsigned)b);
    return;
  }
  if (!strcmp(line, "ota")) { cmdOta(); return; }
  // ★ 必须前缀匹配：写成 !strcmp(line,"fwb") 时 line+3 永远是空串，
  //   `fwb arm` / `fwb off` 根本到不了 fwbCmd，全部落到末尾的 `?`。
  //   （0.4.4 的实测现象：`fwb` 有完整输出，`fwb arm 300` 只回一个 ?）
  if (!strncmp(line, "fwb", 3) && (line[3] == 0 || line[3] == ' ')) { fwbCmd(line + 3); return; }
  if (!strcmp(line, "stat")) { cmdStat(); return; }
  if (!strcmp(line, "barpx")) { cmdBarPx(); return; }
  if (!strcmp(line, "clk")) {
    // 时钟没法靠测量边沿判定（RMT 读 RMTMEM 在 C3 上会 Store access fault，
    // 环形数边沿也跟不上 2MHz，两条测得的路都已删掉）。可靠判据只有两个：
    //   · i2sRate() —— 驱动按寄存器反算的采样率，和 kHwRate 不一致 = 分频/槽数配错
    //   · beep 的耗时比值 —— 数据吞吐被 DMA 实际消费速率限制，比值 >1 就是速率不对
    Serial.printf("clk i2sRate=%.1fHz(期望%d) 集线=%d codec=%s\n",
                  audio::i2sRate(), audio::hwRate(),
                  audio::ok() ? "OK" : "NO");
    return;
  }
  if (!strcmp(line, "mclkpin") || !strcmp(line, "mclkbclk")) {
    // 两条时钟路线现场切换。目标都是让内部 MCLK = 256×fs = 2.048MHz，
    // 区别只是「从 MCLK 引脚拿」还是「从 BCLK 拿再 ×8」。
    const bool pin = !strcmp(line, "mclkpin");
    const bool okc = pin ? audio::clockFromPin() : audio::clockFromBclk();
    Serial.printf("clk src=%s %s ledc=%dHz\n", pin ? "MCLK-pin" : "BCLK-x8",
                  okc ? "OK" : "FAIL", audio::mclkLedcHz());
    return;
  }
  if (!strcmp(line, "regs")) {
    // 读回校验：寄存器写得「成功」（I2C 有 ACK）不等于值落进去了。
    // 这一张表是唯一能证明 codec 真的按我们意图配置的证据。
    Serial.printf("regs ledc=%dHz res=%dbit\n", audio::mclkLedcHz(), audio::mclkRes());
    const uint8_t list[] = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06,
                            0x07, 0x08, 0x09, 0x0A, 0x0D, 0x0E,
                            0x12, 0x13, 0x14, 0x17, 0x1C, 0x32, 0x37, 0x44};
    for (size_t i = 0; i < sizeof list; i++) {
      const int v = audio::regRead(list[i]);
      if (v < 0) Serial.printf("  %02X=--\n", list[i]);
      else Serial.printf("  %02X=%02X\n", list[i], (unsigned)v);
    }
    return;
  }
  if (!strcmp(line, "disp")) {
    Serial.printf("disp w=%d h=%d rot=%d want=%dx%d %s\n", screen.width(), screen.height(),
                  (int)screen.getRotation(), cfg::W, cfg::H,
                  (screen.width() == cfg::W && screen.height() == cfg::H) ? "OK" : "MISMATCH");
    return;
  }
  if (!strncmp(line, "ptest", 5)) {
    // 四象限色块（左上红 右上绿 左下蓝 右下白）。一眼能判四件事：
    // 数据通路通没通、颜色顺序（RGB/BGR）、几何偏移、有没有翻转。
    const char* rest = line + 5;
    if (*rest == ' ' && rest[1] == '0') {
      s_dbgHold = false;
      markDirty();
      Serial.println("ptest hold=0");
      return;
    }
    s_dbgHold = true;
    screen.startWrite();
    screen.fillScreen(0x0000);
    screen.fillRect(0, 0, cfg::W / 2, cfg::H / 2, 0xF800);
    screen.fillRect(cfg::W / 2, 0, cfg::W / 2, cfg::H / 2, 0x07E0);
    screen.fillRect(0, cfg::H / 2, cfg::W / 2, cfg::H / 2, 0x001F);
    screen.fillRect(cfg::W / 2, cfg::H / 2, cfg::W / 2, cfg::H / 2, 0xFFFF);
    screen.endWrite();
    Serial.println("ptest hold=1 (四象限：左上红 右上绿 左下蓝 右下白)");
    return;
  }
  if (!strncmp(line, "ttest", 5)) {
    // 文字通路自检：白底黑字，三行分别走三条不同的绘制路径。
    //   第 1 行 Font2（LovyanGFX 内置点阵，纯 ASCII）→ 验 SPI + 基本文字通路
    //   第 2 行 efontCN_12 直接 drawString             → 验 efont 字库能不能用
    //   第 3 行 ui::cn()                                → 验我们自己的封装
    // 三行缺哪一行就知道问题在哪一层。
    s_dbgHold = true;
    screen.startWrite();
    screen.fillScreen(0xFFFF);
    screen.setTextWrap(false);
    screen.setTextDatum(lgfx::textdatum_t::top_left);

    screen.setFont(&lgfx::fonts::Font2);
    screen.setTextColor(0x0000);
    screen.drawString("FONT2 OK 123", 8, 8);

    screen.setFont(&lgfx::fonts::efontCN_12);
    screen.setTextColor(0xF800);
    screen.drawString("efont12 ABC 中文", 8, 40);

    ui::cn(8, 80, 0x0000, "ui cn 中文测试");

    screen.drawFastHLine(0, 110, cfg::W, 0x0000);
    screen.fillRect(0, 130, cfg::W / 2, 40, 0xF800);
    screen.fillRect(cfg::W / 2, 130, cfg::W / 2, 40, 0x001F);
    screen.endWrite();
    Serial.println("ttest hold=1 白底：8px=Font2 / 40px=efont12 / 80px=ui::cn / 130px=红蓝块");
    return;
  }
  if (!strncmp(line, "beepdump", 8)) {
    // beepdump [hz] [ms] —— 边放边录，把麦克风收到的样本原样打出来，
    // 由 PC 侧做 FFT。判据是谐波失真，而不是"我觉得破"。
    float hz = 1000.0f;
    int ms = 250;
    int ampd = 9000;
    if (line[8]) sscanf(line + 8, "%f %d %d", &hz, &ms, &ampd);
    if (ms < 60) ms = 250;
    if (ms > 1200) ms = 1200;
    if (!audio::beepDump(hz, ms, ampd)) { Serial.println("beepdump FAIL"); return; }
    const int nm = audio::micLen();
    Serial.printf("mic n=%d rate=%d hz=%.0f\n", nm, audio::hwRate(), hz);
    const int16_t* p = audio::micBuf();
    char buf[5 * 64 + 1];
    for (int i = 0; i < nm; i += 64) {
      const int cnt = (nm - i) < 64 ? (nm - i) : 64;
      int o = 0;
      for (int k = 0; k < cnt; k++) o += sprintf(buf + o, "%04X", (uint16_t)p[i + k]);
      buf[o] = 0;
      Serial.println(buf);
    }
    Serial.println("mic end");
    return;
  }
  if (!strncmp(line, "sweep", 5)) {
    // sweep [f0] [f1] [ms] [amp] —— 扫频。
    // 判据：数字域的错对所有频率一样破；小喇叭是低频闷、1~2kHz 最响、高频干净。
    float f0 = 200, f1 = 3000;
    int ms = 2500, amp = 10000;
    if (line[5]) sscanf(line + 5, "%f %f %d %d", &f0, &f1, &ms, &amp);
    if (ms < 200 || ms > 8000) ms = 2500;
    audio::sweep(f0, f1, ms, amp);
    Serial.printf("sweep %.0f->%.0fHz %dms amp=%d\n", f0, f1, ms, amp);
    return;
  }
  if (!strncmp(line, "alttone", 7)) {
    // alttone [ms] [amp] —— 交替 ±amp。喇叭出来的频率 = 真实采样率 ÷ 2，
    // 是「硬件到底跑多少 Hz」唯一不需要仪器的判据（旧驱动无 i2s_get_clk）。
    int ms = 600, amp = 16000;
    if (line[7]) sscanf(line + 7, "%d %d", &ms, &amp);
    if (ms < 100) ms = 600;
    if (ms > 3000) ms = 3000;
    audio::altTone(ms, amp);
    Serial.printf("alttone %dms amp=%d  听到的频率应为实际采样率/2（16k→8kHz）\n", ms, amp);
    return;
  }
  if (!strcmp(line, "adtest")) {
    // 一次监听回答四个问题，省得来回试：
    //   ① 大音量纯音 —— 音调准不准、破不破
    //   ② 数字静音但模拟级通电 —— 有没有嘶嘶/嗡嗡（底噪是否来自功放）
    //   ③ 极小音量纯音 —— 小声时还破吗（破=格式/时钟；不破=增益或喇叭）
    //   ④ 扫频 —— 是全程破（数字域）还是只有某段破（喇叭机械）
    Serial.println("adtest 1/4 大音量 1kHz");
    audio::beep(1000, 1200, 12000);
    delay(250);
    Serial.println("adtest 2/4 数字静音（模拟级仍通电）");
    audio::beep(0, 1200, 0);
    delay(250);
    Serial.println("adtest 3/4 极小音量 1kHz");
    audio::beep(1000, 1200, 800);
    delay(250);
    Serial.println("adtest 4/4 扫频 200->3000Hz");
    audio::sweep(200, 3000, 2500, 10000);
    Serial.println("adtest done");
    return;
  }
  if (!strncmp(line, "beep", 4)) {
    // beep [hz] [ms] [amp] —— 不经过射频和编解码，直接灌 I2S，用来验发声通路
    // amp 是区分「削波」和「数据错位」的判据：极小幅度的破音=格式问题，
    // 只有大振幅才破=增益/削波问题。
    float hz = 440.0f;
    int ms = 800;
    int amp = 6000;
    const char* a = line + 4;
    if (*a) sscanf(a, "%f %d %d", &hz, &ms, &amp);
    if (hz < 0 || hz > 3000) hz = 440;   // hz=0 表示写纯 0（数字静音），用来分辨噪声来源
    if (ms < 50 || ms > 5000) ms = 800;
    audio::beep(hz, ms, amp);
    Serial.printf("beep %.0fHz %dms amp=%d\n", hz, ms, amp);
    return;
  }
  if (!strncmp(line, "watch", 5)) {
    // watch [ms] —— 每 100ms 打一次按键电压，用来现场标定三键分压窗口。
    // 阻塞式：这段时间界面不刷新，属于调试命令，正常使用不会用到。
    int ms = atoi(line + 5);
    if (ms < 500 || ms > 30000) ms = 8000;
    const uint32_t t0 = millis();
    Serial.printf("watch %dms start (请依次按住 上 / 下 / 确定)\n", ms);
    while (!after(millis(), t0, (uint32_t)ms)) {
      Serial.printf("t=%lu mv=%d\n", (unsigned long)(millis() - t0), btn::mv());
      delay(100);
    }
    Serial.println("watch end");
    return;
  }
  if (!strncmp(line, "fill ", 5)) {
    s_dbgHold = true;
    const uint32_t c = strtoul(line + 5, nullptr, 16);
    screen.fillScreen(c);
    Serial.printf("fill=%04X hold=1\n", (unsigned)c);
    return;
  }
  if (!strcmp(line, "cfg")) {
    Serial.printf("cfg group=%u chan=%u vol=%d slp=%u bl=%u up=%d nick=%s\n",
                  (unsigned)s_group, (unsigned)s_chan, s_vol,
                  (unsigned)s_sleepSec, (unsigned)s_bright, (int)s_online, s_nick);
    return;
  }
  if (!strcmp(line, "wifiscan")) {
    /* 和 Cardputer 同一份诊断：扫 AP 看接收灵敏度，用来判断
     * "发不出去"是天线/前端的问题，还是纯发射通路的问题。*/
    Serial.println("wifiscan ...");
    const int n = WiFi.scanNetworks(false, true);
    Serial.printf("wifiscan n=%d\n", n);
    for (int i = 0; i < n && i < 10; i++)
      Serial.printf("  %-20s ch%-2d %ddBm\n", WiFi.SSID(i).c_str(), WiFi.channel(i), (int)WiFi.RSSI(i));
    WiFi.scanDelete();
    enow::setChannel(s_chan);
    Serial.printf("wifiscan done ch=%u\n", (unsigned)s_chan);
    return;
  }
  if (!strncmp(line, "deep", 4)) {
    /* 真断电一次（deep sleep 会关掉射频和大部分电源域），用来清掉
     * 只靠 esp_restart 清不掉的射频前端状态。N 秒后自动唤醒。*/
    int secs = atoi(line + 4); if (secs < 3) secs = 5;
    Serial.printf("deep %ds 后唤醒\n", secs); Serial.flush();
    esp_sleep_enable_timer_wakeup((uint64_t)secs * 1000000ULL);
    delay(150);
    esp_deep_sleep_start();
    return;
  }
  if (!strcmp(line, "phyreset")) {
    const esp_err_t r = esp_phy_erase_cal_data_in_nvs();
    Serial.printf("phyreset=%d（重启后重新校准）\n", (int)r);
    return;
  }
  if (!strcmp(line, "chk") || !strncmp(line, "txp ", 4)) {
    /* 射频"实际状态"探针：这些值决定 esp_now_send 能不能真的发出去，
     * 而它们和我们在 NVS 里记的配置是两回事 —— 中间任何一步失败都不会报错。*/
    if (!strncmp(line, "txp ", 4)) {
      const int v = atoi(line + 4);
      if (v >= 8 && v <= 84) { esp_wifi_set_max_tx_power((int8_t)v); }
    }
    uint8_t pri = 0; wifi_second_chan_t sec = WIFI_SECOND_CHAN_NONE;
    int8_t tp = 0; wifi_ps_type_t ps = WIFI_PS_NONE; uint8_t proto = 0;
    esp_wifi_get_channel(&pri, &sec);
    esp_wifi_get_max_tx_power(&tp);
    esp_wifi_get_ps(&ps);
    esp_wifi_get_protocol(WIFI_IF_STA, &proto);
    uint8_t mg[6]; WiFi.macAddress(mg);
    Serial.printf("chk pri=%u sec=%u txp=%d(%.2fdBm) ps=%d proto=0x%02X up=%d s_chan=%u\n",
                  (unsigned)pri, (unsigned)sec, (int)tp, tp * 0.25, (int)ps, (unsigned)proto,
                  (int)enow::up(), (unsigned)s_chan);
    Serial.printf("chk mac=%02X:%02X:%02X:%02X:%02X:%02X mode=%d\n",
                  mg[0],mg[1],mg[2],mg[3],mg[4],mg[5], (int)WiFi.getMode());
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
  if (!strcmp(line, "linkdbg")) {
    const auto l = s_link.live();
    Serial.printf("live rx=%d %08lX %u/%u tx=%d %08lX 轮 %u/%u\n",
                  (int)l.rxActive, (unsigned long)l.rxMsgId, (unsigned)l.rxGot,
                  (unsigned)l.rxTotal, (int)l.txActive, (unsigned long)l.txMsgId,
                  (unsigned)l.txRound, (unsigned)l.txRounds);
    if (l.rxActive)
      Serial.printf("live 缺片 %u %u %u %u\n", (unsigned)l.rxMissing[0],
                    (unsigned)l.rxMissing[1], (unsigned)l.rxMissing[2],
                    (unsigned)l.rxMissing[3]);
    return;
  }
  if (!strncmp(line, "nvstest", 7)) {
    /* NVS 到底能不能写：`putBytes` 返回长度**不代表落盘**（真正的 commit 在 end()）。
     * 这条命令做三步，把"写进去了 / 会话内读得回来 / 重启后还在不在"分开：
     *   nvstest w   写 tv=4242 并立刻用**另一个 Preferences 对象**读回来
     *   nvstest r   只读（重启后跑这条就能判定是否真落盘）
     */
    const bool doWrite = (line[7] == ' ' && line[8] == 'w');
    if (doWrite) {
      Preferences w;
      const bool okb = w.begin("captalk", false);
      const size_t n = w.putUShort("tv", 4242);
      w.end();
      Serial.printf("nvstest 写 begin=%d put=%u\n", (int)okb, (unsigned)n);
    }
    Preferences r;
    const bool okr = r.begin("captalk", true);
    const uint16_t v = r.getUShort("tv", 0xFFFF);
    const size_t len = r.getBytesLength("hist");
    r.end();
    Serial.printf("nvstest 读 begin=%d tv=%u hist=%uB\n", (int)okr, (unsigned)v, (unsigned)len);
    /* 直接打 esp_err_t：Arduino 的 Preferences 把 nvs 的错误码全吞了，
     * 只回一个"成功/0"，而这里的现象是 put 成功、读回默认值 —— 必须看到
     * nvs_commit 到底报什么（NOT_ENOUGH_SPACE / 无空闲页 / 分区没找到）。 */
    if (line[7] == ' ' && line[8] == 'e') {
      // 整片擦掉 NVS 再测：如果擦完就能写，说明是**旧数据/旧页格式**让写失败
      esp_err_t ee = nvs_flash_erase();
      esp_err_t ei = nvs_flash_init();
      Serial.printf("nvs erase=%d init=%d\n", (int)ee, (int)ei);
    }
    if (line[7] == ' ' && line[8] == 'r' && line[9] == 'a') {
      nvs_handle_t h;
      esp_err_t e1 = nvs_flash_init();
      esp_err_t e2 = nvs_open("captalk", NVS_READWRITE, &h);
      esp_err_t e3 = (e2 == ESP_OK) ? nvs_set_u16(h, "tv", 4242) : e2;
      esp_err_t e4 = (e2 == ESP_OK) ? nvs_commit(h) : e2;
      if (e2 == ESP_OK) nvs_close(h);
      // 写完之后**另开一个句柄读回来**：这一步才是"到底落没落盘"的判据
      nvs_handle_t h2;
      uint16_t v2 = 0;
      esp_err_t e6 = nvs_open("captalk", NVS_READONLY, &h2);
      esp_err_t e7 = (e6 == ESP_OK) ? nvs_get_u16(h2, "tv", &v2) : e6;
      if (e6 == ESP_OK) nvs_close(h2);
      nvs_stats_t st;
      esp_err_t e5 = nvs_get_stats(nullptr, &st);
      Serial.printf("nvs raw: init=%d open=%d set=%d commit=%d stats=%d entries=%u/%u\n",
                    (int)e1, (int)e2, (int)e3, (int)e4, (int)e5,
                    (unsigned)(e5 == ESP_OK ? st.used_entries : 0),
                    (unsigned)(e5 == ESP_OK ? st.total_entries : 0));
      Serial.printf("nvs raw 回读: open=%d get=%d tv=%u\n", (int)e6, (int)e7, (unsigned)v2);
    }
    return;
  }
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
  /* tmsg：本地灌一条"对端发来的"假消息，不碰射频。
   * 和 firmware4 的 tmsg 对齐 —— 没有它就没法单独验证"历史落盘/界面刷新"，
   * 而这两件事每次都要连第二台机器才能测，太贵了。 */
  if (!strncmp(line, "tmsg ", 5)) {
    const char* t = line + 5;
    msgPush(false, t, strlen(t), -1, proto::K_TEXT, 0x1234,
            (uint32_t)(millis() & 0xFFFF), -1);
    Serial.printf("tmsg n=%d\n", s_msgCount);
    markDirty();
    return;
  }
  if (!strncmp(line, "playtone ", 9)) {
    /* 走**完整真实播放链路**的测试音：μ-law 编码 → playStart 的峰值归一化 →
     * 软限幅 → DAC。beep 是直接写 I2S 的正弦表，绕过了归一化和限幅，
     * 所以它测不出"加了归一化之后还削不削波"——这条命令才测得出。
     * sinf 只在生成时算一次（24k 样本，几十毫秒），播放循环里依然零三角函数。 */
    int hz = 1000, ms = 1500, amp = 12000;
    sscanf(line + 9, "%d %d %d", &hz, &ms, &amp);
    if (hz < 100) hz = 100;
    if (ms < 100) ms = 100;
    if (ms > 3000) ms = 3000;
    const size_t pn = (size_t)codec::RATE * (size_t)ms / 1000;
    if (pn > cfg::VOICE_BUF) { Serial.println("playtone 太长"); return; }
    for (size_t i = 0; i < pn; i++)
      s_voice[i] = codec::ulawEncode((int16_t)(amp * sinf(6.2831853f * hz * i / codec::RATE)));
    s_voiceLen = (int)pn;
    s_voiceMine = true;
    s_wantPlay = false;
    Serial.printf("playtone %dHz %dms amp=%d n=%u\n", hz, ms, amp, (unsigned)pn);
    /* 用阻塞版 play()：这条命令是给测量工具用的，测的时候串口正在被脚本密集读，
     * 主循环会被 settle 卡住 1.6 秒（实测 slow loop 1602ms worst=serial），
     * 非阻塞播放一样断供 —— 那测到的就是"没声音"，不是链路失真。
     * beep 能测出结果也正是因为它自己把数据灌进 DMA，不依赖主循环转圈。 */
    audio::play(s_voice, pn);
    return;
  }
  if (!strcmp(line, "vs")) {
    char vb[96];
    vstore::info(vb, sizeof vb);
    Serial.println(vb);
    for (int back = 0; back < s_msgCount && back < 20; back++) {
      Msg* m = msgAt(back);
      if (!m) break;
      if (m->voiceMs >= 0)
        Serial.printf(" [%d] id=%08X %dms has=%d\n", back, (unsigned)m->msgId,
                      (int)m->voiceMs, (int)vstore::has(m->msgId));
    }
    return;
  }
  if (!strncmp(line, "replay ", 7)) {
    const int back = atoi(line + 7);
    Serial.printf("replay 请求 back=%d\n", back);
    replayVoice(back);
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
    s_link.abortTx();       // 还在外轰的那条也停掉（见 abortTx 注释）
    s_curOut = -1;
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
    s_needFull = true;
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
  if (!strncmp(line, "pass", 4) && (line[4] == 0 || line[4] == ' ')) {
    /* 无参数 = 查（自动化判据靠这行）；有参数 = 设。
     * 输出永远是同一句：`pass=482913 crypt=on` / `pass=0 crypt=off`。
     * 只打数字的话，"现在到底加不加密" 还得靠 0 与非 0 去推，
     * 脚本里容易写错，人看着也不直观。 */
    if (!line[4]) {
      Serial.printf("pass=%06lu crypt=%s rxbad=%lu rxmismatch=%lu\n",
                    (unsigned long)s_cryptCode, s_cryptCode ? "on" : "off",
                    (unsigned long)s_link.stats().cryptBad,
                    (unsigned long)s_link.stats().cryptMismatch);
      return;
    }
    const char* a = line + 5;
    if (!strcmp(a, "new")) {
      newPasscode();
    } else {
      const long v = atol(a);
      if (v < 0 || v > 999999) { Serial.println("pass 要 0-999999"); return; }
      applyPasscode((uint32_t)v);
    }
    Serial.printf("pass=%06lu crypt=%s\n", (unsigned long)s_cryptCode,
                  s_cryptCode ? "on" : "off");
    return;
  }
  if (!strncmp(line, "vol ", 4)) {
    s_vol = atoi(line + 4);
    if (s_vol < 0) s_vol = 0;
    if (s_vol > 100) s_vol = 100;
    audio::setVol(s_vol);
    s_prefs.begin("captalk", false);
    s_prefs.putInt("vol", s_vol);
    s_prefs.putInt("volv", 2);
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
    // ⚠ 原来判的是 `line[3]=='1'` / `'0'`，而实际写法是 `dim 1`（第 4 个字符是空格），
    //   两个分支永远进不去 → `dim 0` 反而走最后那个 else **把屏幕关掉**。
    //   "想点亮屏幕的命令把屏幕弄黑"，现场会直接判定背光坏了。按参数解析。
    int v = -1;
    if (line[3]) {
      const char* p = line + 3;
      while (*p == ' ') ++p;
      if (*p == '0' || *p == '1') v = *p - '0';
    }
    if (v == 1) { s_dimmed = true; screen.setBright(0); }
    else if (v == 0) { wake(); }
    else if (s_dimmed) { wake(); }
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
    s_injecting = true;
    onBtn(ev);
    s_injecting = false;
    Serial.printf("key %s:%d page=%d\n", btn::name(ev.id), (int)ev.kind, (int)s_page);
    return;
  }
  if (!strncmp(line, "page ", 5)) {
    // page 0|1|2 —— 强制切页。自动化测试必须能用：一次"不足 0.4s 的点击"就会
    // 进快捷短句页（P_PICK），那一页上按确定是**发短句**不是录音。测试脚本如果
    // 不先回到聊天页，后面会看到"按了确定却没录音"，误判成固件丢按键（真踩过）。
    const int v = atoi(line + 5);
    if (v >= 0 && v <= 2) { s_page = (Page)v; s_setEdit = false; markDirty();
                            Serial.printf("page=%d\n", v); }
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
  if (!strcmp(line, "rall")) {
    // rall —— 把 0x00~0x5F 全读一遍。重点是采集链上我们从没写过的寄存器：
    //   0x15 ADC ramp/dmic sense、0x16 ADC、0x17 ADC volume、
    //   0x18 ALC enable/winsize、0x19 ALC maxlevel、0x1A ALC automute、
    //   0x1B ALC automute + ADC HPF s1、0x1C ADC EQ + HPF s2。
    // 官方驱动只写 0x14/0x17/0x1C，其余保持复位值 —— 如果复位值把 ALC 的
    // automute 打开了，安静时 ADC 就会一直输出常量，看起来像"麦克风没接"。
    for (uint8_t r = 0x00; r < 0x60; r++) {
      const int v = audio::regRead(r);
      if (v < 0) { Serial.printf("%02X=--", r); }
      else       { Serial.printf("%02X=%02X", r, v); }
      Serial.print((r % 8 == 7) ? "\n" : " ");
    }
    Serial.println();
    Serial.printf("ID: FA=%d FD=%d FE=%d FF=%d\n", audio::regRead(0xFA),
                  audio::regRead(0xFD), audio::regRead(0xFE), audio::regRead(0xFF));
    return;
  }
  if (!strcmp(line, "iscan")) {
    // iscan —— 扫内部 I2C 总线。目的：确认这块板上除了 ES8311(0x18) 与
    // CW2017(0x63) 之外，还有没有别的音频器件（例如 ES7210 0x40/0x41
    // 那种专门做麦克风采集的四声道 ADC）。有它，麦克风就不在 ES8311 上。
    Serial.print("iscan:");
    int found = 0;
    for (uint8_t a = 0x08; a < 0x78; a++) {
      Wire.beginTransmission(a);
      if (Wire.endTransmission() == 0) { Serial.printf(" %02X", a); found++; }
    }
    Serial.printf("  共%d个\n", found);
    return;
  }
  if (!strncmp(line, "loopchk", 7)) {
    // loopchk [hz] [ms] [amp] —— 录放闭环自检：麦克风听一段纯音 → 原样回放
    // → 用 DAC2ADC 回环再把回放录一遍。两边幅度都不为零就说明整条链通了，
    // 不需要人耳参与（凌晨也能自己验收）。
    float hz = 1000;
    int ms = 300, amp = 16000;
    if (line[7]) sscanf(line + 7, "%f %d %d", &hz, &ms, &amp);
    int mA = 0, mB = 0, rA = 0, rB = 0;
    if (!audio::loopCheck(hz, ms, amp, &mA, &mB, &rA, &rB)) {
      Serial.println("loopchk FAIL");
      return;
    }
    const bool ok = (mA > 60) && (mB > 60);
    Serial.printf("loopchk 麦克风 mag=%.0fHz:%d rms=%d | 回放回环 mag=%d rms=%d → %s\n",
                  hz, mA, rA, mB, rB, ok ? "PASS" : "FAIL");
    return;
  }
  if (!strncmp(line, "micstat", 7)) {
    // micstat [ms] [hz] [amp] —— 采集一段 RX 左槽，只回统计量（不回原始数据），
    // 为的是能快速扫完 256 个寄存器取值。给了 hz 就用设备自己的喇叭同时放音。
    // 判据：真实麦克风的噪声必须随 ADC 音量（REG17）/PGA（REG14）成比例变化，
    // 且对小喇叭的频响敏感（300Hz 明显弱于 1kHz）；电气回环则是平的。
    int ms = 200;
    float hz = 0;
    int amp = 16000;
    if (line[7]) sscanf(line + 7, "%d %f %d", &ms, &hz, &amp);
    if (!audio::rawDump(ms, hz, amp)) { Serial.println("micstat FAIL"); return; }
    const int n = audio::rawLen() / 2;
    const int16_t* p = audio::rawBuf();
    if (n < 64) { Serial.printf("micstat n=%d 太短\n", n); return; }
    int64_t sum = 0;
    for (int i = 0; i < n; i++) sum += p[2 * i];
    const int mean = (int)(sum / n);
    int64_t sq = 0;
    int mx = -32768, mn = 32767, zc = 0, last = 0;
    for (int i = 0; i < n; i++) {
      const int v = p[2 * i] - mean;
      sq += (int64_t)v * v;
      if (v > mx) mx = v;
      if (v < mn) mn = v;
      if ((v < 0) != (last < 0)) zc++;
      last = v;
    }
    // 1kHz 窄带能量（Goertzel 的粗版：直接对 1kHz 做 DFT 的一项，整数运算也够）。
    // 用后半段，避开 DMA 刚启动时那段空缓冲。
    const int half = n / 2;
    double re = 0, im = 0;
    const double w = 2.0 * 3.14159265358979 * 1000.0 / (double)audio::hwRate();
    for (int i = 0; i < half; i++) {
      const double s2 = (double)(p[2 * (half + i)] - mean);
      re += s2 * cos(w * i);
      im -= s2 * sin(w * i);
    }
    const int mag = (int)(sqrt(re * re + im * im) / half);
    Serial.printf("micstat n=%d rms=%d min=%d max=%d zc=%d mag1k=%d\n", n,
                  (int)sqrt((double)sq / n), mn, mx, zc, mag);
    return;
  }
  if (!strncmp(line, "snrscan", 7)) {
    // snrscan <reg> <lo> <hi> [step] [hz] —— 扫一个寄存器（hex），逐个报
    // 「静音 rms / 放音时 hz 的幅度 / 估出来的信噪比」。
    // 例：snrscan 14 00 1F        （模拟 PGA 全扫）
    //     snrscan 17 80 FF        （ADC 数字音量下半段）
    // 判据：真实声学路径的 rms 与 mag 会**同向**随增益变（噪声跟着放大），
    // 所以要看 SNR 而不是绝对值；SNR 最高的那一档才是设计点。
    unsigned reg = 0, lo = 0, hi = 0, step = 1;
    float hz = 1000;
    const int got = sscanf(line + 7, "%x %x %x %u %f", &reg, &lo, &hi, &step, &hz);
    if (got < 3 || reg > 0xFF || lo > 0xFF || hi > 0xFF || lo > hi) {
      Serial.println("用法: snrscan <reg> <lo> <hi> [step] [hz]   例 snrscan 14 00 1F");
      return;
    }
    if (step < 1) step = 1;
    static audio::SnrRow rows[64];
    const int n = audio::snrScan((uint8_t)reg, (uint8_t)lo, (uint8_t)hi, (int)step,
                                 hz, 200, 16000, rows, 64);
    if (n < 0) { Serial.println("snrscan: audio not ready"); return; }
    Serial.printf("snrscan reg=%02X %02X..%02X step=%u hz=%.0f\n",
                  reg, lo, hi, step, hz);
    int best = -1, bestSnr = -99999;
    for (int i = 0; i < n; i++) {
      int snr = -9999;
      if (rows[i].noise > 0 && rows[i].mag > 0)
        snr = (int)(200.0 * log10(2.0 * rows[i].mag / rows[i].noise));   // 0.1dB
      if (rows[i].noise <= 0 || rows[i].mag <= 0) Serial.printf("%02X=%02X n=%d m=%d snr=---\n",
                     reg, rows[i].val, rows[i].noise, rows[i].mag);
      else { Serial.printf("%02X=%02X n=%d m=%d snr=%d.%d\n", reg, rows[i].val,
                     rows[i].noise, rows[i].mag, snr / 10, abs(snr % 10)); }
      if (snr > bestSnr) { bestSnr = snr; best = i; }
    }
    if (best >= 0) Serial.printf("snrscan 最佳 %02X=%02X snr=%d.%ddB\n",
                                 reg, rows[best].val, bestSnr / 10, abs(bestSnr % 10));
    Serial.printf("snrscan 共%d个\n", n);
    return;
  }
  if (!strncmp(line, "rdump", 5)) {
    // rdump [ms] [hz] —— 倒出未经解释的 RX 16 位字序列（含左右两槽）。
    // 给了 hz 就用设备自己的喇叭同时放一个纯音，用来判"麦克风到底响不响应"。
    int ms = 256;
    float hz = 0;
    if (line[5]) sscanf(line + 5, "%d %f", &ms, &hz);
    if (!audio::rawDump(ms, hz)) { Serial.println("rdump FAIL"); return; }
    const int n = audio::rawLen();
    Serial.printf("raw n=%d rate=%d hz=%.0f\n", n, audio::hwRate(), hz);
    const int16_t* p = audio::rawBuf();
    char buf[5 * 64 + 1];
    for (int i = 0; i < n; i += 64) {
      const int cnt = (n - i) < 64 ? (n - i) : 64;
      int o = 0;
      for (int k = 0; k < cnt; k++) o += sprintf(buf + o, "%04X", (uint16_t)p[i + k]);
      buf[o] = 0;
      Serial.println(buf);
    }
    Serial.println("raw end");
    return;
  }
  if (!strncmp(line, "rec", 3)) {
    // rec [ms] [音高目标] —— 录一段立刻回放。750ms 上限（缓冲 12000 样本 @16k）。
    int ms = 1000, tgt = 18000;
    if (line[3]) sscanf(line + 3, "%d %d", &ms, &tgt);
    int pk = 0, n = 0;
    double ratio = 0;
    Serial.println("rec 开始（说话）…");
    const bool ok = audio::recPlay(ms, tgt, &pk, &n, &ratio);
    if (!ok) { Serial.printf("rec FAIL n=%d peak=%d\n", n, pk); return; }
    Serial.printf("rec n=%d peak=%d 回放耗时比=%.2f\n", n, pk, ratio);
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
  /* 音量语义在 0.3.74 变了：老默认 70 是"为了不削波"的妥协（REG32=178 ≈ −6.5dB）。
   * 现在播放端有峰值归一化 + 软限幅（见 audio.cpp 的 playGainQ12），DAC 可以开满，
   * 响度实打实高 8dB 且不削。老设备 NVS 里存着 70 —— 那是旧默认值不是用户选择，
   * 用 volv 标记区分：没有 volv 就说明是旧固件写的，按新的 100 走并迁移一次。 */
  if (s_prefs.getInt("volv", 0) < 2) {
    s_vol = 100;
    s_prefs.end();
    s_prefs.begin("captalk", false);
    s_prefs.putInt("vol", s_vol);
    s_prefs.putInt("volv", 2);
    s_prefs.end();
    s_prefs.begin("captalk", true);
  } else {
    s_vol = s_prefs.getInt("vol", 100);
  }
  s_sleepSec = s_prefs.getUShort("slp", 30);
  /* 配对码。默认 0 = 明文直通 —— 新机器插上就能通，不需要先配对。
   * 用户主动生成过一次之后才会走加密。取模是防御性的：NVS 里若存了
   * 别的固件写进去的脏值，也不能让它进到 deriveKey 里产生一个"看似有效"
   * 的 7 位码。 */
  s_cryptCode = s_prefs.getUInt("pass", 0) % 1000000u;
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
  /* ★ 每次开机把 msgId 序号往前跳一段，**不能原地续**（0.3.46 定案）。
   * msgId = src<<16 | seq，对端靠它去重（frag 的 seen_ 环形表）。
   * seq 只在"变了且距上次写满 5 秒"时落盘，于是**最后几条的序号会随掉电丢**：
   * 重启后又从旧值开始，前几条的 msgId 与上一轮完全相同。
   * 对端看到"这条我收过" → 回一个全 1 ACK 但**不上屏**，发送方这边 tx 成功、
   * 屏幕上却什么都没有。现象就是"时好时坏、重烧一次就丢几条"，
   * 而且 `stat` 里对端的 `dup=` 会一路涨 —— 这是唯一能认出来的证据。
   * 跳 512 远大于 seen_ 环的槽数，一次开机就彻底跳出旧区间。 */
  s_seq += 512;
  s_prefs.putULong("seq", s_seq);   // 立刻落盘（每次开机只写一次，擦写寿命无压力）
  s_prefs.end();
}

// ── Passport Launcher 握手 ───────────────────────────────
// Launcher 常驻 ota_0，本固件在 ota_1。Launcher 每次启动会写下 plch/present=1。
//
// 本固件启动时若看到这个标记，就**立刻**把 otadata 指回 ota_0：
// 之后任何复位（含 panic、卡死、看门狗）都会先进 Launcher —— 只有它能数出
// "这版启动失败了几次"，并在连续三次后停手不再自动启动。
//
// 没有这个标记（裸烧 captalk、设备上没装 Launcher）时什么都不做，保持老行为；
// 那种情况继续用 bootguard 的旧回滚（它只认 capboot 里的 lslot）。
static bool     s_plLinked    = false;
static uint32_t s_plHealthyAt = 0;

static bool launcherPresent() {
  Preferences p;
  p.begin("plch", true);
  const uint8_t v = p.getUChar("present", 0);
  p.end();
  return v == 1;
}

static void launcherLink() {
  s_plLinked = true;
  s_plHealthyAt = millis() + 6000;      // 跑满 6 秒才算"这版能用"
  const esp_partition_t* home = esp_partition_find_first(
      ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, nullptr);
  if (!home) return;
  if (esp_ota_get_running_partition() == home) return;   // 自己就在 ota_0，不用切
  if (esp_ota_set_boot_partition(home) == ESP_OK) Serial.println("otadata -> launcher");
}

/* loop 里每轮调。有 Launcher 时：6 秒后清掉 try/bad（告诉它"这版起来了"）；
 * 没有 Launcher 时：走老的 bootguard（跑够 10 秒登记当前槽）。 */
static void launcherTick(uint32_t nowMs) {
  if (!s_plLinked) { bootguard::poll(nowMs); return; }
  if ((int32_t)(nowMs - s_plHealthyAt) < 0) return;
  s_plLinked = false;
  Preferences p;
  p.begin("plch", false);
  p.putUChar("try", 0);
  p.putUChar("bad", 0);
  p.end();
  Serial.println("launcher: healthy");
}

/* 把控制权交回 Launcher：切 otadata 到 ota_0 再重启。
 * 没装 Launcher 时切过去会把设备送进一个空槽 —— 所以调用方必须先判 launcherPresent()。 */
static void gotoLauncher() {
  const esp_partition_t* h = esp_partition_find_first(
      ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, nullptr);
  if (!h) { Serial.println("gotoLauncher: no ota_0"); return; }
  if (esp_ota_set_boot_partition(h) != ESP_OK) { Serial.println("gotoLauncher: fail"); return; }
  Serial.println("gotoLauncher: reboot");
  Serial.flush();
  delay(120);
  ESP.restart();
}

void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.printf("\n%s %s (AI Passport / ESP32-C3)\n", cfg::FW_NAME, cfg::FW_VERSION);
  /* 必须在最前面：这一版要是起不来（panic/重启），只有它能数清是第几次，
   * 数够了就把 boot 切回上一个可用槽。放在 loadCfg/屏幕之后就已经太晚了。 */
  {
    const bool pl = launcherPresent();
    if (pl) launcherLink();      // 装了 Launcher：把启动权交回它
    else    bootguard::early();  // 裸环境：老的回滚逻辑
  }
#ifdef PANIC_TEST
  /* 黑盒测试专用：能过一个字的校验，但一启动就重启 ——
   * 专门用来验证 bootguard 到底会不会把 boot 切回去。
   * 只在 -DPANIC_TEST=1 时编进来，正式包永远不含这段。 */
  Serial.println("PANIC_TEST: 立即重启（模拟新固件起不来）");
  Serial.flush();
  delay(400);
  ESP.restart();
#endif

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
  vstore::begin();     // 语音存档：失败只是不能重播历史，不影响收发

  if (s_online) {
    if (protoStart()) Serial.printf("ESP-NOW up ch%u self=%04X\n", (unsigned)s_chan, s_selfId);
    else { Serial.println("ESP-NOW 起不来，已转离线"); s_online = false; }
  }

  delay(600);
  s_lastAct = millis();
  markDirty();
  Serial.println("ready");
}

// 慢圈诊断：主循环里哪一段把时间吃掉了。
// 这块板没有 RTOS 看门狗可读，而"按键按了没反应"十有八九就是某一段阻塞，
// 光看现象分不清是 I2S、射频还是 NVS 写。这里每段打点，一圈超过 60ms 就报一行，
// 并指出最慢的那一段。正常情况下不会输出。
static uint32_t s_tMark = 0;
static uint32_t s_tLoop0 = 0;
static const char* s_worstTag = "";
static uint32_t s_worstMs = 0;
static void markSlow(const char* tag) {
  const uint32_t t = millis();
  const uint32_t d = t - s_tMark;
  if (d > s_worstMs) { s_worstMs = d; s_worstTag = tag; }
  s_tMark = t;
}
static void markLoopEnd() {
  const uint32_t t = millis();
  const uint32_t total = t - s_tLoop0;
  if (total > 60)
    Serial.printf("slow loop %lums worst=%s:%lums\n", (unsigned long)total,
                  s_worstTag, (unsigned long)s_worstMs);
  s_worstMs = 0;
  s_worstTag = "";
}

void loop() {
  const uint32_t now = millis();
  ++s_loopN;
  s_tMark = now;
  s_tLoop0 = now;
  s_worstMs = 0;
  s_worstTag = "";

  serialTick();
  markSlow("serial");
  launcherTick(now);           // 有 Launcher 时 6 秒报到；没有则走 bootguard
  markSlow("bootguard");
  enow::poll();
  markSlow("enow");
  fwbsrv::poll(now);
  markSlow("fwbpoll");

  /* 固件传输期间收窄主循环：写 flash 时 cache 被禁用，这时候画屏（读字体常量）
   * 和写语音存档都可能卡住甚至取指失败。只保留收帧、ACK 与按键。
   * 传输结束补一次整屏重画，否则屏幕上会一直挂着"正在接收"的残影。 */
  const bool fwbBusy = fwbsrv::busy();
  {
    static bool wasFwbBusy = false;
    if (wasFwbBusy && !fwbBusy) markDirty();
    wasFwbBusy = fwbBusy;
  }
  if (fwbBusy) {
    if (s_ptt) { audio::recStop(); s_ptt = false; s_pttLong = false; }
    if (audio::playing()) audio::stopPlay();
    s_wantPlay = false;
    static uint32_t fwUiAt = 0;
    if (after(now, fwUiAt, 300)) { fwUiAt = now; drawFwRecv(); }
  }
  s_link.tick(now);
  markSlow("link");
  audio::recTick();
  markSlow("rectick");
  audio::playStep();          // 播放推进（非阻塞，一块 16ms 音频）
  markSlow("playstep");

  // 兜底 watchdog：s_ptt 为假但录音层还在录 = 两边状态失步（重复 PRESS、异常返回）。
  // 不收掉的话 codec 一直通着电、语音缓冲一直被占，下一次按键会直接录不了音。
  // 这里以 s_ptt 为唯一真值，看到失步就停。
  if (!s_ptt && audio::recording()) audio::recStop();

  // 录满自动收工（真对讲机到时限就自动发出去）。
  // 语音缓冲到上限后 audio 层会自己停（recording() 变 false），但 s_ptt 还挂着：
  // 用户继续说是**空白**，屏幕上还一直显示"● 录音 3.0s"，最容易出的判断是
  // "录音坏了"。到限就当场入队，把话说到的部分先发出去。
  if (s_ptt && !audio::recording()) {
    const int ms = audio::recMs();
    const int bytes = audio::recStop();
    int queued = 0;
    int why = QV_OK;
    if (ms >= 400) {
      why = bytes > 0 ? queueVoice(bytes) : QV_NOBYTES;
      if (why == QV_OK) {
        memcpy(s_voice, audio::recBuf(), (size_t)bytes);
        s_voiceLen = bytes;
        s_voiceMine = true;
        queued = 1;
      }
    } else {
      why = QV_TOOSHORT;
    }
    s_ptt = false;
    s_pttLong = false;
    Serial.printf("ptt full ms=%d bytes=%d queued=%d why=%s pend=%d peak=%d\n",
                  ms, bytes, queued, qvName(why), outPending(), audio::peak());
    toast(queued ? "录满，已发出" : "录满，发件箱忙", queued ? cfg::OK : cfg::WARN);
    markDirty();
  }

  btn::Ev e;
  while (btn::poll(e)) onBtn(e);
  markSlow("btn");

  pumpOut(now);
  markSlow("pumpout");

  /* 两端配对码不一致：两边屏幕都显示"在线"，却一条消息都收不到。
   * 这是加密上线后最容易被当成"固件坏了"的现场 —— 必须自己喊一声，
   * 否则用户唯一的判据是"今天怎么不通了"，然后去反复重启。
   * 限速：前 3 次都提示（用户这时候正在操作），之后每 100 次一次。 */
  {
    static uint32_t seenMismatch = 0;
    const uint32_t mm = s_link.stats().cryptMismatch;
    if (mm > seenMismatch) {
      seenMismatch = mm;
      if (mm <= 3 || (mm % 100) == 0) toast("配对码与对端不一致", cfg::DANGER);
    }
  }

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
    audio::playStart(s_voice, (size_t)s_voiceLen);   // 非阻塞：主循环继续转
    markDirty();
  }

  /* 语音存档：等这一条放完、也没在录音时才写 flash。
   * 顺序是"先放后存"，不是"先存后放"——写一槽要擦 6 个扇区（150~250ms），
   * 插在播放中间就是一次 I2S 断供，听起来是破音；插在录音中间就是吞字。 */
  if (s_pendSaveMsg && !s_ptt && !audio::playing() && !fwbsrv::busy()) {
    const uint32_t id = s_pendSaveMsg;
    s_pendSaveMsg = 0;
    const size_t vn = (size_t)s_voiceLen;
    if (vstore::save(id, s_voice, vn, s_pendSaveDur)) {
      Serial.printf("vstore 存 ok id=%08X %uB\n", (unsigned)id, (unsigned)vn);
    } else {
      Serial.printf("vstore 存 fail id=%08X %uB\n", (unsigned)id, (unsigned)vn);
    }
    markDirty();     // 气泡的时长前缀会从「2.4s」变成可重播的样子
  }

  sleepTick(now);
  volBarTick();

  /* 说/放结束的下降沿：这时候才补那次被推迟的整屏重画（见 draw 里 busyBar 注释）。 */
  {
    static bool wasBusy = false;
    const bool busy = s_ptt || audio::playing();
    if (wasBusy && !busy) markDirty();
    wasBusy = busy;
  }

  /* 250ms 兜底重绘只留给"真的有东西在动"的场合。
   * 过去这条是**无条件**的：聊天页空闲时也每 250ms 整屏重画一次，
   * 24 条气泡实测 202ms/次 —— 空闲烧掉大半 CPU，还拖慢收包和按键。
   * 现在只在录音/播放（浮条进度）或 toast 显示期间走这条节拍；
   * toast 到期那一刻靠下面这一行补一次 markDirty 把它擦掉（否则会一直挂着）。 */
  {
    static bool wasToast = false;
    const bool nowToast = ui::toastActive();
    if (wasToast && !nowToast) markDirty();
    wasToast = nowToast;
  }
  const bool anim = s_ptt || audio::playing() || ui::toastActive();
  if (!fwbsrv::busy() && (s_dirty || (anim && after(now, s_lastDraw, 250)))) {
    if (s_dbgHold) s_dirty = false;      // 自检色块别被 250ms 兜底重绘盖掉
    else draw(now);
  }
  markSlow("draw");
  markLoopEnd();
  delay(2);
}
