/* CapTalk —— Cardputer ADV 掌上聊天盒
 *
 * M0 音频链路 ✅   M1 ESP-NOW + 分片/ACK/重传 ✅   M2 聊天界面
 *
 * 键盘：
 *   直接打字 → 输入框；ENTER 发送；DEL 退格
 *   fn+1..8  快捷短语        fn+空格  切中英输入
 *   中文模式下 1-4 选候选    TAB 翻候选页
 *
 * 串口（115200，USB CDC）：
 *   en [group] / off / send <text> / big N / self / mbox / peer / chan N / stat
 *   rec [s] / play / loop [s] / beep / gain N / last / mic / vol N
 */
#include <M5Cardputer.h>
#include <Preferences.h>
#include <WiFi.h>          // 诊断：wifiscan
#include <esp_wifi.h>      // 诊断：sniff（混杂模式抓包）
#include <esp_system.h>     // esp_random()：生成配对码
#include <cmath>
#include <cstdarg>
#include <cstring>

#include "cfg.h"
#include "ui.h"
#include "proto.h"
#include "codec.h"
#include "link/frag.h"
#include "link/espnow_tp.h"
#include "ime/ime.h"

// ================================================================ 全局
static constexpr int      kRate   = 8000;
static constexpr uint32_t kMaxSec = 20;

static int16_t* s_buf = nullptr;
static size_t   s_cap = 0;
static size_t   s_len = 0;

static bool s_micOk = false;
static bool s_micDirty = false;
static int  s_vol = 220;

static frag::Link  g_link;
static uint16_t    s_selfId = 0;
static uint16_t    s_group  = 427;
static uint8_t     s_chan   = 1;
static bool        s_selfLoop = false;

/* ── 语音条 ──────────────────────────────────────────────
 * 3 秒上限，不是随口定的：这块板子没有 PSRAM，可用内部 RAM 只有 320KB，
 * 减去离屏画布 65KB、WiFi 栈、收拼接缓冲，留给"一条语音"的只有 ~100KB。
 * 3 秒 μ-law 是 24KB（PCM 48KB，压缩后原地写回同一个缓冲 → 零额外内存）。
 * 5 秒就要 80KB，会挤爆。3 秒 ≈ 一句话，微信语音平均也就 3–5 秒。 */
static constexpr uint32_t kVoiceSec  = 3;      // 缓冲上限对应的档位上限，别再往上加
static constexpr size_t   kUlawMax   = kVoiceSec * 8000;
/* 实际录音长度做成可调（设置页）：安静屋子 1 秒够，嘈杂环境要 2~3 秒。
 * 上限锁死在 kVoiceSec，因为 s_buf 是按 4 秒分配的，超了就踩内存。 */
static uint32_t s_voiceSec = 3;
static uint8_t* s_lastVoice = nullptr;      // 最后一条收到的语音（μ-law）
static size_t   s_lastVoiceLen = 0;
static uint16_t s_lastVoiceDur = 0;

/* 在线判定：收到别人的 BEACON 才算"对面有人在"。
 * 15 秒没收到就当离线——BEACON 每 5 秒一次，三次没到基本就是走开了。
 * 没有这个的话，发消息要傻等 3~5 轮重传（约 1.5 秒）才肯报失败。 */
static uint32_t s_peerAt = 0;
/* 扫信道找对端：0 = 没在扫，1..13 = 当前停在哪个信道 */
/* ── 诊断：混杂模式抓包 ───────────────────────────────
 * 它绕开 ESP-NOW，直接看空口上的 802.11 帧。用来分辨
 * 「对端根本没发」和「发了但本机的 ESP-NOW 收不到」——
 * 这两件事在 rx=0 这个现象上完全一样。 */
static volatile uint32_t s_snAll = 0, s_snHit = 0, s_snBeacon = 0, s_snAct = 0;
static uint8_t s_snMac[6] = {0};

static void sniffCb(void* buf, wifi_promiscuous_pkt_type_t type) {
  (void)type;
  const wifi_promiscuous_pkt_t* p = (const wifi_promiscuous_pkt_t*)buf;
  const uint8_t* d = p->payload;
  const int n = p->rx_ctrl.sig_len;
  s_snAll++;
  if (n < 24) return;
  const uint8_t fc = d[0];
  /* ESP-NOW 的载体是 802.11 **Action 管理帧**（fc=0xD0），不是数据帧。
   * 一开始只判数据帧，结果对端明明在发也数出 0 —— 判据本身错了。
   * 这里按 addr2（发送方）匹配，不限帧类型。 */
  if (!memcmp(d + 10, s_snMac, 6)) s_snHit++;
  if ((fc & 0xF0) == 0xD0) s_snAct++;
  if ((fc & 0xFC) == 0x80) s_snBeacon++;
}

static uint8_t  s_scanCh = 0;
static uint32_t s_scanAt = 0;
/* 两个基准必须分开存：s_peerAt 和 s_otherAt 是两个不同的时间戳，
 * 先把它们混成一个 mark 再比 != ，会在 peer=0、other=大值 时立刻误判"命中"。 */
static uint32_t s_scanPeerMark = 0;
static uint32_t s_scanOtherMark = 0;
/* BEACON 是"发现"用的，不能按组号过滤：两台一个 g427 一个 g555 时，
 * 如果连 BEACON 都按组号丢掉，用户就永远看不到对方的任何迹象，
 * 只能对着"为什么不通"瞎猜。这里记下别组的对端，扫描时给提示。 */
static uint16_t s_otherGroup = 0;
static uint32_t s_otherAt = 0;
static uint16_t s_peerId = 0;
static Preferences s_prefs;
static uint32_t    s_lastBeacon = 0;
static bool        s_dirty = true;

// ── 页面与设置页状态（真机上唯一改得了组号/信道的地方）──
static int  s_page    = 0;     // 0 = 聊天，1 = 设置
static int  s_setSel  = 0;
static int  s_setEdit = 0;     // 0=浏览 1=组号数字 2=昵称文本 3=配对码数字
static char s_setBuf[16] = {0};
static constexpr int kSetItems = 7;

/* 配对码（6 位，0 = 明文直通）。
 * 这一端是**负责输入**的那一端：有键盘，敲 6 位数字是几秒钟的事。
 * Passport 那边只有三个键，只负责显示码。 */
static uint32_t s_cryptCode = 0;

/* 昵称：BEACON 里广播，对端收到就显示这个名字而不是 447F。
 * 同组多人时没它就分不清谁在说话。只收 ASCII（设置页不做中文输入，
 * 走输入法在设置页里太绕）。 */
static char s_nick[14]     = "";
static char s_peerNick[14] = "";      // 最后一个 BEACON 的昵称，状态栏用

/* 同组可能不止一个人。只记一个昵称时，B 一发消息 A 的昵称就被顶掉，
 * 气泡头整排跟着改——三个人在群里就是一团乱。
 * 按 src 存 4 个（轮转覆盖），气泡头按消息自己的 src 查。 */
static constexpr int kPeerSlots = 4;
struct PeerName { uint16_t id = 0; char nick[14] = {0}; };
static PeerName s_peers[kPeerSlots];
static int      s_peerRot = 0;

static const char* nickOf(uint16_t src) {
  for (int i = 0; i < kPeerSlots; i++)
    if (s_peers[i].id == src && s_peers[i].nick[0]) return s_peers[i].nick;
  return nullptr;
}

static void rememberPeer(uint16_t src, const char* nick, size_t len) {
  if (!nick || !len || len > sizeof(s_peers[0].nick) - 1) return;
  for (int i = 0; i < kPeerSlots; i++) {
    if (s_peers[i].id == src) {
      if (!strncmp(s_peers[i].nick, nick, len) && s_peers[i].nick[len] == 0) return;
      memcpy(s_peers[i].nick, nick, len);
      s_peers[i].nick[len] = 0;
      s_dirty = true;
      return;
    }
  }
  PeerName& p = s_peers[s_peerRot];
  s_peerRot = (s_peerRot + 1) % kPeerSlots;
  p.id = src;
  memcpy(p.nick, nick, len);
  p.nick[len] = 0;
  s_dirty = true;
}

static void drawAll();
static void toast(const char* s, uint16_t col = cfg::ACCENT, uint32_t ms = 1600);
static bool toastActive();
static void drawToast(int y);
static void beep(float hz, uint32_t ms);
static void sendBeacon();
static int  outNew(uint8_t kind, const char* t, size_t n);   // 草稿落盘要用（见 outLoad）

/* 新消息提示音开关。放在 NVS（`captalk`/`snd`），默认开。
 * 不占设置页位置——那页 6 行已经排满了，再加一行就压到提示行。 */
static bool s_snd = true;

/* ── 自动息屏 ────────────────────────────────────────────────
 * 这台机器的真实用法是「放在桌上挂着等消息」，整天全亮背光既费电又容易烧屏。
 * 到点把背光关掉，任意按键点亮 —— 而且那一下按键要吞掉：否则唤醒用的那下
 * 会顺手把字打进输入框、或者把 ENTER 当发送，很吓人。
 * （CapLab 的 1.5.x 就是这个做法，在这里复用，行为一致。）
 * 收到消息也要亮：看不见的通知等于没通知。 */
static uint16_t s_sleepSec = 30;      // 0 = 不熄屏
static uint8_t  s_bright   = 200;
static bool     s_dimmed   = false;
static uint32_t s_lastAct  = 0;

static void wakeScreen() {
  if (!s_dimmed) { s_lastAct = millis(); return; }
  s_dimmed = false;
  s_lastAct = millis();
  M5Cardputer.Display.setBrightness(s_bright);
  s_dirty = true;
}

/* 最后一条收到的语音属于哪条消息：气泡靠它标 ▶（可播）/ 灰点（已被覆盖）。
 * 只留一条语音是内存决定的（24KB/条，没有 PSRAM），所以必须让用户看得出
 * 哪条还能听——否则按 ENTER 播了一条完全不相干的语音，像 bug。 */
static uint32_t s_lastVoiceMsg = 0;

// ================================================================ 消息模型
static constexpr int kMsgSlots = 10;
static constexpr int kOutSlots = 16;

enum OutState : uint8_t { OS_PENDING, OS_SENDING, OS_DONE, OS_FAIL };

struct Msg {
  bool     used = false;
  bool     mine = false;
  uint16_t src = 0;
  uint8_t  kind = proto::K_TEXT;
  uint32_t msgId = 0;
  uint32_t at = 0;
  int8_t   out = -1;          // 发件箱下标，-1 = 收到的
  char     text[160] = {0};
};

struct Out {
  bool     used = false;
  uint8_t  state = OS_PENDING;
  uint8_t  kind = proto::K_TEXT;
  uint16_t len = 0;
  uint32_t msgId = 0;
  uint32_t nextTry = 0;
  char     text[160] = {0};
};

static Msg s_msgs[kMsgSlots];
static int s_msgPos = 0;
static int s_scroll = 0;     // 往回翻了几条（0 = 最新）
/* 用户翻着历史时来了新消息：**不要**把视图猛拉回底部——
 * 正在读老消息的人会直接丢掉上下文（微信也是给一条"↓ 新消息"）。
 * 这里只计数，等他自己按 fn+d 回到底部。 */
static int s_newBelow = 0;
static Out s_out[kOutSlots];
static int s_curOut = -1;
static uint32_t s_prevOk = 0, s_prevFail = 0;
static bool     s_msgsDirty = false;     // 有未落盘的消息变更
static uint32_t s_lastMsgAt  = 0;        // 最后一次变更的时刻（落盘节流用）
static bool     s_outDirty  = false;     // 发件箱有未落盘的变更（草稿）

static Msg* msgNew(bool mine, uint16_t src, uint8_t kind, uint32_t msgId,
                   const char* text, size_t n, int8_t outIdx) {
  Msg& m = s_msgs[s_msgPos];
  m = Msg{};
  m.used = true;
  m.mine = mine;
  m.src = src;
  m.kind = kind;
  m.msgId = msgId;
  m.at = millis();
  m.out = outIdx;
  if (!mine && s_scroll > 0) ++s_newBelow;    // 正在看历史：只记数，不打断
  else { s_scroll = 0; s_newBelow = 0; }
  size_t c = n < sizeof(m.text) - 1 ? n : sizeof(m.text) - 1;
  memcpy(m.text, text, c);
  m.text[c] = 0;
  s_msgPos = (s_msgPos + 1) % kMsgSlots;
  s_msgsDirty = true;
  s_lastMsgAt = millis();
  s_dirty = true;
  return &m;
}

static const Msg* msgAt(int back) {
  int idx = (s_msgPos - 1 - back + kMsgSlots * 2) % kMsgSlots;
  return s_msgs[idx].used ? &s_msgs[idx] : nullptr;
}

// ---- 消息持久化 ----
/* 聊天记录存 NVS（Preferences blob）。不存 SD 是因为用户不一定插卡，
 * 而 NVS 本来就在用（组号/信道/seq）。
 *
 * 为什么不是每条都写：NVS 擦写寿命约 10 万次，连续聊天每条落盘，
 * 几天就磨光。折中 —— 消息变更后**静默 10 秒**才写，一次对话只落一次盘。 */
static constexpr int kDiskMsgSize = 152;
static constexpr int kDiskMsgVer = 2;   // 版号：布局变了就把旧 blob 丢掉，别硬解
struct DiskMsg {
  uint8_t  mine;
  uint8_t  kind;
  /* ★ src 必须存。原来只有 mine/kind/text —— 重启后 `msgsLoad()` 拿 `s_selfId`
   * 当所有人的 id 塞回去，于是**历史里每一条收到的消息都变成"自己发的"**
   * （串口 mbox 打 `rx 447F …`，而 447F 就是本机）。群聊里根本分不出谁说的。
   * 布局改了，用 msgver 把旧 blob 判废一次，比按新结构硬解老数据安全得多。 */
  uint16_t src;
  char     text[kDiskMsgSize - 4];      // 148 字节，够屏幕排 12 行
};

static void msgsSave() {
  DiskMsg d[kMsgSlots];
  int n = 0;
  // 从最老往最新排（msgAt(back) 的 back 越大越老）
  for (int back = kMsgSlots - 1; back >= 0 && n < kMsgSlots; --back) {
    const Msg* m = msgAt(back);
    if (!m) continue;
    d[n] = DiskMsg{};
    d[n].mine = m->mine ? 1 : 0;
    d[n].kind = m->kind;
    d[n].src  = m->src;
    strncpy(d[n].text, m->text, sizeof(d[n].text) - 1);
    ++n;
  }
  bool ok;
  if (n) ok = s_prefs.putBytes("msgs", d, (size_t)n * sizeof(DiskMsg)) > 0;
  else   ok = s_prefs.remove("msgs");
  s_prefs.putUChar("msgver", (uint8_t)kDiskMsgVer);
  s_msgsDirty = false;
  Serial.printf("msgs 存 %d 条 %s\n", n, ok ? "ok" : "fail");
}

static void msgsLoad() {
  DiskMsg d[kMsgSlots];
  if (s_prefs.getUChar("msgver", 0) != (uint8_t)kDiskMsgVer) {
    // 老布局（没有 src）：留着只会让所有收件变成"自己说的"，直接判废
    s_prefs.remove("msgs");
    Serial.println("msgs 旧版布局，已丢弃");
    return;
  }
  size_t got = s_prefs.getBytes("msgs", d, sizeof d);
  const int n = (int)(got / sizeof(DiskMsg));
  if (n <= 0) return;
  for (int i = 0; i < n && i < kMsgSlots; i++) {
    if (!d[i].text[0]) continue;
    d[i].text[sizeof(d[i].text) - 1] = 0;      // 存坏了也要能安全显示
    msgNew(d[i].mine != 0, d[i].mine ? s_selfId : d[i].src, d[i].kind, 0, d[i].text,
           strlen(d[i].text), -1);
  }
  s_msgsDirty = false;                          // 刚读出来的不用再写回去
  s_dirty = true;
  Serial.printf("msgs 载入 %d 条\n", n);
}

// ---- 草稿持久化 ----
/* 发件箱原来只活在内存里：「离线 · 存草稿，上线自动发」听着很好，
 * 可一关机草稿就没了 —— 而"没网是常态"正是这个固件的定位，
 * 写完消息随手关机/没电，第二天开机那条字就凭空消失了。
 *
 * 只存**没发出去的**（PENDING / FAIL）。已发出的不存：它们已经进了历史
 * （msgs 那份），再存一遍重启后就会重复发一次。
 * 节流 10 秒（和 msgs 同一套理由：NVS 擦写寿命），但发送成功要立刻重写 ——
 * 否则重启会把"已经发出的那条"当成草稿再发一遍。 */
static constexpr int kDiskOutSize = 154;
struct DiskOut {
  uint8_t  kind;
  uint8_t  reserved;
  uint16_t len;
  char     text[kDiskOutSize - 4];      // 150
};

static void outSave();

static void outSave() {
  DiskOut d[kOutSlots];
  int n = 0;
  for (int i = 0; i < kOutSlots; i++) {
    const Out& o = s_out[i];
    if (!o.used || o.state == OS_DONE) continue;
    d[n] = DiskOut{};
    d[n].kind = o.kind;
    size_t c = strlen(o.text);
    if (c > sizeof(d[n].text) - 1) c = sizeof(d[n].text) - 1;
    memcpy(d[n].text, o.text, c);
    d[n].len = (uint16_t)c;
    if (++n >= kOutSlots) break;
  }
  /* 没有草稿就删掉这个 key：`remove` 比写一条空 blob 干净，
   * 也不会让"草稿数"统计读到 0 长度记录。 */
  if (n) s_prefs.putBytes("out", d, (size_t)n * sizeof(DiskOut));
  else   s_prefs.remove("out");
  s_outDirty = false;
}

static void outLoad() {
  DiskOut d[kOutSlots];
  size_t got = s_prefs.getBytes("out", d, sizeof d);
  const int n = (int)(got / sizeof(DiskOut));
  if (n <= 0) return;
  int loaded = 0;
  for (int i = 0; i < n && i < kOutSlots; i++) {
    d[i].text[sizeof(d[i].text) - 1] = 0;      // 存坏了也要能安全用
    if (!d[i].text[0]) continue;
    const int idx = outNew(d[i].kind, d[i].text, strlen(d[i].text));
    if (idx < 0) break;                        // 发件箱满，剩下的下次开机再说
    /* 把历史里"同一句、还没挂上发件箱"的那条气泡重新接回去，
     * 否则重启后气泡没有 . / v / ! 状态点，用户看不出还在排队。
     * 匹配靠文本相等 —— 重复的同一句话只会配到最老的那条未挂载的，
     * 顺序上是对的（草稿是按发送顺序存的）。 */
    for (int back = kMsgSlots - 1; back >= 0; --back) {
      const int mi = (s_msgPos - 1 - back + kMsgSlots * 2) % kMsgSlots;
      Msg& m = s_msgs[mi];
      if (!m.used || !m.mine || m.out >= 0) continue;
      if (strcmp(m.text, s_out[idx].text)) continue;
      m.out = (int8_t)idx;
      break;
    }
    ++loaded;
  }
  s_outDirty = false;                          // 刚读出来的不用再写
  Serial.printf("out 载入 %d 条草稿\n", loaded);
}

// ================================================================ 协议
static bool linkTx(const uint8_t* d, size_t n, bool bcast, void*) {
  (void)bcast;
  bool ok = enow::sendBcast(d, n);
  if (s_selfLoop) enow::inject(d, n);
  return ok;
}

static void onMessage(uint32_t msgId, uint16_t src, uint8_t kind,
                      const uint8_t* data, size_t n, void*) {
  char brief[40];
  if (kind == proto::K_VOICE && n >= codec::HDR) {
    const uint16_t dur = (uint16_t)(data[0] | (data[1] << 8));
    const uint8_t  cd  = data[2];
    if (cd == codec::CODEC_ULAW && s_lastVoice) {
      size_t ulen = n - codec::HDR;
      if (ulen > kUlawMax) ulen = kUlawMax;
      memcpy(s_lastVoice, data + codec::HDR, ulen);
      s_lastVoiceLen = ulen;
      s_lastVoiceDur = dur;
      s_lastVoiceMsg = msgId;          // 标记"这条才是能播的那条"
    }
    /* 单位用 ASCII：12px 点阵里数字紧跟汉字只隔 1px，「1.0秒」抓图糊成一团 */
    snprintf(brief, sizeof brief, "语音 %u.%us", dur / 1000, (dur % 1000) / 100);
    if (s_lastVoiceLen) toast("收到语音 · ENTER 播放", cfg::BLUE, 2600);
  } else {
    size_t c = n < sizeof(brief) - 1 ? n : sizeof(brief) - 1;
    memcpy(brief, data, c);
    brief[c] = 0;
    /* 在聊天页时新消息自己会冒出来，不用提示；
     * 但在设置页里改配置时收到消息，屏幕上一点动静都没有——
     * 用户不会知道自己错过了什么。 */
    if (s_page == 1) toast("收到新消息 · DEL 返回", cfg::BLUE, 3000);
  }
  /* 提示音：把设备放在桌上没看屏幕时，只有声音能通知到。
   * 自己发的（自环测试）不响——src == s_selfId 就是自己回来的。 */
  if (src != s_selfId && s_snd && s_vol > 0)
    beep(kind == proto::K_VOICE ? 880.0f : 1320.0f, 70);
  /* 息屏时收到消息要亮起来：看不见的通知等于没通知。
   * 亮的时长就按一次"窗口活动"算（再走一遍 s_sleepSec），
   * 群里有消息连着来的时候屏幕会一直亮着，那也符合用户预期。 */
  if (src != s_selfId) wakeScreen();
  msgNew(false, src, kind, msgId, brief, strlen(brief), -1);
}

static void onEspFrame(const uint8_t* d, size_t n) {
  proto::Frame f;
  bool ok = proto::parse(d, n, f);
  /* ★ 自己的帧一律不收。广播发出去以后会被对端**中继回来**（relay 是协议特性），
   * 不判 src 的话自己说的话会以 "rx" 身份再上屏一遍 —— 现象就是"消息成对重复、
   * 对方像是复读机"，而且对端还会再去中继这个中继。BEACON 早就判了，DATA/ACK 漏了。
   * 自环测试（self 1）例外：那是人为注入的本机回环，本来就要收。 */
  if (ok && f.src == s_selfId && !s_selfLoop) return;
  if (ok && f.type == proto::T_BEACON) {
    if (f.src == s_selfId) return;        // 自环时自己的 BEACON 会回来，别把自己当对端
    if (f.group != s_group) {             // 别组：不当对端，但记下来给提示
      s_otherGroup = f.group;
      s_otherAt = millis();
      return;
    }
  }
  if (ok && f.group == s_group) {
    if (f.type == proto::T_BEACON) {
      // 自环时自己发的 BEACON 也会回来，别把自己当对端
      if (f.src != s_selfId) {
        const bool wasOffline = !s_peerAt || (uint32_t)(millis() - s_peerAt) >= 15000;
        s_peerAt = millis();
        /* 对方在找我（可能在扫信道）：立刻回一个 BEACON，别让他等满 5 秒周期。
         * 限流 1 秒，避免两台互相回应成风暴。 */
        if ((uint32_t)(millis() - s_lastBeacon) > 1000) {
          s_lastBeacon = millis();
          sendBeacon();
        }
        /* 对端刚出现：把所有失败的草稿 nextTry 清零，立刻补发。
         * 否则用户收起来等 20 秒才看到"发出去"，还以为没连上。 */
        if (wasOffline) {
          for (int i = 0; i < kOutSlots; i++)
            if (s_out[i].used && s_out[i].state == OS_FAIL) s_out[i].nextTry = 0;
          s_dirty = true;
        }
        if (s_peerId != f.src) { s_peerId = f.src; s_dirty = true; }
        if (f.name && f.nameLen) {
          char tmp[sizeof s_peerNick] = {0};
          size_t c = f.nameLen < sizeof tmp - 1 ? f.nameLen : sizeof tmp - 1;
          memcpy(tmp, f.name, c);
          if (strcmp(tmp, s_peerNick)) {
            strncpy(s_peerNick, tmp, sizeof s_peerNick - 1);
            s_dirty = true;
          }
          rememberPeer(f.src, tmp, strlen(tmp));
        }
      }
      return;
    }
    if (f.type == proto::T_BYE) return;
  }
  g_link.onFrame(d, n, millis());
}

static void sendBeacon() {
  uint8_t buf[48];
  // 没设昵称就不带 name 字段（nameLen=0），对端退回显示 447F
  const char* nm = s_nick;
  size_t n = proto::packBeacon(buf, sizeof buf, s_selfId, s_group,
                               1, 0x07, (uint8_t)kVoiceSec, 0x01, 3072,
                               nm, (uint8_t)strlen(nm),
                               proto::TTL_DEFAULT, true);
  if (n) enow::sendBcast(buf, n);
}

static bool protoStart(uint16_t group, uint8_t chan) {
  if (!enow::begin(chan)) { toast("ESP-NOW 启动失败", cfg::DANGER); return false; }
  s_selfId = enow::selfId();
  s_group = group;
  s_chan = chan;

  s_prefs.begin("captalk", false);
  uint32_t seq = s_prefs.getUInt("seq", 0);
  if (!seq) seq = 1;
  /* ★ 每次开机把 msgId 序号跳一段，不能原地续（同 Passport 那边 0.3.46 的理由）。
   * msgId = src<<16 | seq，对端靠它去重。seq 是"变了才偶尔落盘"，最后几条会随掉电丢，
   * 重启后从头再来 → 前几条的 msgId 与上一轮一模一样 → 对端当重复：回全 1 ACK
   * 但不上屏。表现是"发出去显示成功、对方什么都没收到"，`dup=` 一路涨。 */
  seq += 512;
  s_prefs.putUInt("seq", seq);
  // 组号/信道记下来：下次开机直接按这套上线，用户不用每次重新配
  s_prefs.putUInt("group", group);
  s_prefs.putUInt("chan", chan);

  /* 收拼接缓冲要给整条语音条留位：3 秒 μ-law = 24000B + 4 字节头。
   * 发送不再拷贝（frag 引用调用方的缓冲），省掉一整个 24KB。 */
  if (!g_link.init(linkTx, onMessage, nullptr, s_selfId, group,
                   /*rxCap=*/24064, /*maxMsg=*/24064)) {
    toast("内存不足", cfg::DANGER);
    return false;
  }
  g_link.setSeq(seq);
  g_link.setTxBcast(true);
  /* 每次上线都按当前配对码重设一次（setPasscode 幂等）。
   * 不这样做的话，off→en 之间改的码要等到重启才生效 —— 用户会认为"设了没用"。 */
  g_link.setPasscode(s_cryptCode);
  enow::setRecv(onEspFrame);
  sendBeacon();
  s_lastBeacon = millis();
  s_dirty = true;
  char b[40];
  snprintf(b, sizeof b, "已上线 %04X", s_selfId);
  toast(b, cfg::OK);
  Serial.printf("en ok id=%04X g%u ch%u\n", s_selfId, (unsigned)group, (unsigned)chan);
  return true;
}

static void protoStop() {
  enow::end();
  s_peerAt = 0;      // 下线了就不该再显示对端在线
  s_peerId = 0;
  s_dirty = true;
  toast("离线", cfg::WARN);
  Serial.println("off");
}

// ---- 发件箱 ----
/* 还有没有历史气泡指着这个槽（气泡靠 m->out 读发送状态）。
 * 槽被复用前必须确认为 false，否则老消息会显示新消息的状态图标。 */
static bool outReferenced(int idx) {
  for (const Msg& m : s_msgs)
    if (m.used && m.out == idx) return true;
  return false;
}

static int outNew(uint8_t kind, const char* t, size_t n) {
  int pick = -1;
  for (int i = 0; i < kOutSlots && pick < 0; i++)
    if (!s_out[i].used) pick = i;
  /* 槽位不回收的话，发满 16 条之后就永远"发件箱满"了——
   * 这是压力测试灌到第 17 条才炸出来的（单条收发永远看不见）。
   * 已完成/已失败、且没有气泡指着的槽可以安全复用。 */
  if (pick < 0) {
    for (int i = 0; i < kOutSlots && pick < 0; i++)
      if (s_out[i].used && (s_out[i].state == OS_DONE || s_out[i].state == OS_FAIL)
          && !outReferenced(i)) pick = i;
  }
  if (pick < 0) return -1;
  {
    const int i = pick;
    Out& o = s_out[i];
    o = Out{};
    o.used = true;
    o.state = OS_PENDING;
    o.kind = kind;
    size_t c = n < sizeof(o.text) - 1 ? n : sizeof(o.text) - 1;
    memcpy(o.text, t, c);
    o.text[c] = 0;
    o.len = (uint16_t)c;
    return i;
  }
}

/* 发件箱泵：一次只发一条（分片层只有一条 tx），失败的 5 秒后重试。
 * 对方关机时消息不会凭空消失，只是标成"!"（对方离线），
 * 等它再出现（BEACON 回来）自然就发出去了。 */
static void pumpOut(uint32_t now) {
  auto st = g_link.stats();
  if (s_curOut >= 0) {
    if (st.txMsgs > s_prevOk) {
      s_out[s_curOut].state = OS_DONE;
      s_curOut = -1;
      s_dirty = true;
      /* 立刻重写草稿表：晚 10 秒的话，这期间一重启就会把"已经发出去的"
       * 当成草稿再发一遍（对方会收到重复消息）。 */
      outSave();
    } else if (st.txFails > s_prevFail) {
      s_out[s_curOut].state = OS_FAIL;
      /* 没看到对端时别每 5 秒硬发一次：对方关机/不在范围内的话，
       * 这是在白烧电 + 刷 txFail。等 BEACON 回来会把 nextTry 清零。 */
      const bool peerOn = s_peerAt && (uint32_t)(now - s_peerAt) < 15000;
      s_out[s_curOut].nextTry = now + (peerOn ? 5000 : 20000);
      s_curOut = -1;
      s_dirty = true;
      s_outDirty = true;                // 漏一句都得存，重启继续排队
    }
  }
  s_prevOk = st.txMsgs;
  s_prevFail = st.txFails;

  if (s_curOut >= 0 || g_link.busy()) return;

  for (int i = 0; i < kOutSlots; i++) {
    Out& o = s_out[i];
    if (!o.used) continue;
    bool due = (o.state == OS_PENDING) ||
               (o.state == OS_FAIL && (int32_t)(now - o.nextTry) >= 0);
    if (!due) continue;
    int seq = g_link.send(o.kind, (const uint8_t*)o.text, o.len, now, o.msgId);
    if (seq < 0) continue;
    /* ★ 只在第一次发送时分配 msgId，之后重试一律沿用。
     * 原来这里无条件覆盖：丢包重试 = 换新 id，接收端拼到 98/121 就被顶掉
     * （frag abort），121 片的语音永远拼不齐，两端日志却都显示"正常重传"。 */
    if (!o.msgId) o.msgId = proto::makeMsgId(s_selfId, (uint16_t)seq);
    o.state = OS_SENDING;
    s_curOut = i;
    s_prefs.putUInt("seq", g_link.nextSeq());
    s_dirty = true;
    break;
  }
}

/* 返回 true = 真的进了发件箱。
 * 调用方必须检查：没能入队就不能清输入框，否则用户打的字凭空消失
 * （原来 sendInput 无条件 inClear()，没上线时按 ENTER 就是"字没了 + 闪个 toast"）。
 *
 * 离线也照收（存草稿）——这是个随身设备，大部分时候对方不在射频范围内。
 * 「写完先存着，一见到人就自动发」比「按 ENTER 弹个错误把字退回来」有用得多。
 * 草稿只在本次开机内有效：s_out 不进 NVS（重启丢草稿，但消息正文在历史里）。 */
static bool queueText(uint8_t kind, const char* t, size_t n) {
  const bool online = enow::up();
  if (online && (!s_peerAt || (uint32_t)(millis() - s_peerAt) >= 15000)) {
    // 不拦，只是提醒：第一次找对方本来就收不到 BEACON
    toast("没看到对端，先发出去试试", cfg::WARN);
  }
  int i = outNew(kind, t, n);
  if (i < 0) { toast("发件箱满（16 条）", cfg::DANGER); return false; }
  s_outDirty = true;
  msgNew(true, s_selfId, kind, 0, t, n, (int8_t)i);
  if (!online) toast("离线 · 存草稿，上线自动发", cfg::WARN);
  return true;
}

// ================================================================ 输入
static char     s_input[128];
static int      s_ilen = 0;

static void inAppend(const char* s) {
  size_t n = strlen(s);
  if (s_ilen + (int)n >= (int)sizeof(s_input) - 1) return;
  memcpy(s_input + s_ilen, s, n);
  s_ilen += (int)n;
  s_input[s_ilen] = 0;
  s_dirty = true;
}

static void inBackspace() {
  if (s_ilen <= 0) return;
  int i = s_ilen - 1;
  while (i > 0 && ((unsigned char)s_input[i] & 0xC0) == 0x80) i--;   // 退一个完整汉字
  s_ilen = i;
  s_input[s_ilen] = 0;
  s_dirty = true;
}

/* 清输入框必须连拼音缓冲一起清：
 * 界面把「已上屏文字 + 拼音」拼在输入框里显示，只清前者会让
 * 那串拼音字母继续留在屏幕上，看起来像输入框没清干净。 */
static void inClear() { s_ilen = 0; s_input[0] = 0; ime::reset(); s_dirty = true; }

static void sendInput() {
  if (s_ilen == 0) return;
  // 入队成功才清空（见 queueText 注释）
  if (queueText(proto::K_TEXT, s_input, s_ilen)) inClear();
}

// 快捷短语：fn+1..8，免打字
static const char* kQuick[8] = {
    "在吗", "马上到", "听不清", "等一下",
    "收到", "在哪", "回去了", "好",
};

static void quickSend(int i) {
  if (i < 0 || i >= 8) return;
  queueText(proto::K_QUICK, kQuick[i], strlen(kQuick[i]));
  char b[32];
  snprintf(b, sizeof b, "已发：%s", kQuick[i]);
  toast(b, cfg::ACCENT);
}

// ================================================================ 绘制
static char     s_toast[64];
static uint16_t s_toastCol = cfg::ACCENT;
static uint32_t s_toastUntil = 0;

static bool toastActive() { return millis() < s_toastUntil && s_toast[0]; }

/* 画一条覆盖在指定行上的提示。两个页面共用：
 * 聊天页画在消息区顶部（贴底会压住刚发出去那条气泡），
 * 设置页画在底部提示行（那里本来就是"临时说明"，被提示音/收消息占用正合适）。 */
static void drawToast(int y) {
  /* 背景用 SURFACE2 而不是 SURFACE：后者和页面底色只差一点，
   * 盖在半截气泡上时看起来像"气泡被渲染坏了"，而不是"这里有个浮层"。 */
  ui::canvas.fillRect(0, y, cfg::W, 19, cfg::SURFACE2);
  ui::canvas.drawFastHLine(0, y + 18, cfg::W, cfg::LINE);
  ui::cnFit(6, y + 3, cfg::W - 12, s_toastCol, s_toast);
}

static void toast(const char* s, uint16_t col, uint32_t ms) {
  snprintf(s_toast, sizeof s_toast, "%s", s);
  s_toastCol = col;
  s_toastUntil = millis() + ms;
  s_dirty = true;
}

static const char* stateIcon(uint8_t st) {
  switch (st) {
    case OS_PENDING: return ".";
    case OS_SENDING: return "o";
    case OS_DONE:    return "v";
    case OS_FAIL:    return "!";
  }
  return "";
}

// ================================================================ 设置页
static const char* kSetTitle[kSetItems] = {
    "组号", "信道", "昵称", "语音时长", "音量", "配对码", "清空历史",
};

static bool s_dtest = false;   // 排版自检画面常驻（串口 dtest 置位，dtest 0 复位）

/* 排版自检：把项目里所有「中英混排」形态一次画出来。
 * efontCN_12 的 ASCII 与 CJK advance 不一致，混合串会互相压字——
 * 这类问题看代码看不出来，只能抓图。 */
static void drawDtest() {
  ui::clear(cfg::BG);
  /* 排版自检：混排宽度对照。
   * 已知结论：数字紧跟汉字只隔 1px（"3秒" 实测），所以界面文案里
   * 数值一律用 ASCII 单位。这里留着是为了以后加中英混排文案时能复验。 */
  int y = 4;
  ui::cn(4, y, cfg::TEXT, "3秒");        y += 16;   // 紧邻（挤）
  ui::cn(4, y, cfg::TEXT, "3 秒");       y += 16;   // 加空格（可行）
  ui::cn(4, y, cfg::TEXT, "3s");         y += 16;   // ASCII 单位（推荐）
  ui::cn(4, y, cfg::TEXT, "abc中国");    y += 16;
  ui::cn(4, y, cfg::TEXT, "收到语音 · ENTER 播放");
  ui::commit();
}

static void drawSet() {
  ui::clear(cfg::BG);
  ui::statusBar("设置", cfg::FW_VERSION, enow::up() ? 2 : 0, 0, ui::battery());

  /* 7 项，屏上只放得下 6 行（BODY_H 96 / 行高 15）。
   * 早先 6 项刚好塞满，加"配对码"之后必须滚动：
   * 选中的那一项永远可见，其余跟着滚 —— 不做滚动的话最后一项
   * 会画到 FOOT_Y 下面被提示条盖住，用户根本选不到。
   * ⚠ 行号要用 `i - first`，不是 `i`；用 i 的话滚动后下半屏是空的。 */
  constexpr int kVis = cfg::BODY_H / 15;      // 6
  int first = 0;
  if (s_setSel >= kVis) first = s_setSel - kVis + 1;

  for (int i = first; i < kSetItems && i - first < kVis; i++) {
    const int  y   = cfg::BODY_Y + (i - first) * 15;
    const bool sel = (i == s_setSel);

    if (sel) ui::panel(2, y, cfg::W - 4, 14, cfg::SURFACE2, cfg::ACCENT, 3);
    ui::cn(7, y + 1, sel ? cfg::TEXT : cfg::MUTED, kSetTitle[i]);

    char val[24];
    switch (i) {
      case 0:                                  // 组号
        if (s_setEdit == 1) snprintf(val, sizeof val, "%s_", s_setBuf);
        else                snprintf(val, sizeof val, "%u", (unsigned)s_group);
        break;
      case 1: snprintf(val, sizeof val, "ch%u", (unsigned)s_chan); break;
      case 2:                                  // 昵称
        if (s_setEdit == 2)  snprintf(val, sizeof val, "%s_", s_setBuf);
        else if (s_nick[0])  snprintf(val, sizeof val, "%s", s_nick);
        else                 snprintf(val, sizeof val, "(未设)");
        break;
      /* 单位用 ASCII：12px 点阵里「数字紧跟汉字」两者间距只剩 1px，
       * 抓图看就是糊成一团（efontCN_12 的数字 6px、汉字 12px，
       * "3秒" 的墨迹实测只隔 1px）。纯 ASCII 的 3s 间距均匀。 */
      case 3: snprintf(val, sizeof val, "%us", (unsigned)s_voiceSec); break;
      case 4: snprintf(val, sizeof val, "%u", (unsigned)s_vol); break;
      /* 配对码：显示 6 位，方便照着 Passport 屏幕核对。
       * off 而不是空白 —— "我现在是明文"必须一眼看得出来。 */
      case 5:
        if (s_setEdit == 3)      snprintf(val, sizeof val, "%s_", s_setBuf);
        else if (s_cryptCode)    snprintf(val, sizeof val, "%06lu", (unsigned long)s_cryptCode);
        else                     snprintf(val, sizeof val, "off");
        break;
      default: snprintf(val, sizeof val, ">"); break;   // 清空历史
    }
    const bool editing = (i == 0 && s_setEdit == 1) || (i == 2 && s_setEdit == 2) ||
                         (i == 5 && s_setEdit == 3);
    const uint16_t vc = editing ? cfg::WARN : (sel ? cfg::TEXT : cfg::DIM);
    ui::cn(cfg::W - 10 - ui::cnWidth(val), y + 1, vc, val);
  }

  // 底部操作提示：不写清楚，用户不知道这页怎么退出
  const int hy = cfg::FOOT_Y + 4;
  ui::fill(0, cfg::FOOT_Y, cfg::W, cfg::FOOT_H, cfg::SURFACE);
  const char* hint = s_setEdit == 1 ? "数字键输入 · ENTER 确认"
                   : s_setEdit == 2 ? "字母数字 · ENTER 确认"
                   : s_setEdit == 3 ? "6 位数字 · ENTER 确认"
                   : "fn+u/d 选择 · ENTER 改 · DEL 返回";
  /* 设置页原来完全不画 toast —— 在这一页收到消息时屏幕上一点动静都没有，
   * 而 toast 早就被设成"收到新消息"了（和 CapChat 的 apicfg 漏 commit 同一个坑：
   * 状态变了但没人画）。底部提示行正好是临时消息该占的位置。 */
  if (toastActive()) drawToast(cfg::FOOT_Y);
  else               ui::cnFit(6, hy, cfg::W - 12, cfg::DIM, hint);
}

// ================================================================ 聊天页
static void drawChat() {
  ui::clear(cfg::BG);

  // ---- 状态条 ----
  /* 状态全靠左边那个点：绿=在线 / 黄=正在发 / 红=离线。
   * 不写字，就不会被电量挤到裁切（曾经 "在线" 被切成 "在"）。 */
  char left[24];
  int  dot;
  if (enow::up()) {
    /* 信道也要看得见：排错时"我在哪条信道"和"对方在哪条"是一等公民，
     * 藏在设置页里等于没有。 */
    snprintf(left, sizeof left, "%04X g%u ch%u", s_selfId, (unsigned)s_group,
             (unsigned)s_chan);
    dot = g_link.busy() ? 1 : 2;
  } else {
    snprintf(left, sizeof left, "离线 g%u ch%u", (unsigned)s_group, (unsigned)s_chan);
    dot = 0;
  }
  char mid[16] = "";
  if (enow::up()) {
    const bool peerOn = (uint32_t)(millis() - s_peerAt) < 15000 && s_peerAt;
    /* 有昵称就显示昵称（最多 8 字符，statusBar 会按宽度裁），没有退回 +1。
     * 同组三个人时 "+1" 完全没法区分谁在线。 */
    ui::statusBar(left, peerOn ? (s_peerNick[0] ? s_peerNick : "+1") : "", dot, 0, ui::battery());
  } else {
    ui::statusBar(left, mid, dot, 0, ui::battery());
  }

  // ---- 消息气泡（从底部往上） ----
  /* 组拼音时候选条浮在 FOOT_Y-20 起（93..112），气泡必须整体让位，
   * 否则最后一条气泡的下半截会被候选条盖掉——看起来像气泡被切断。 */
  /* 候选条 / 未读提示都浮在消息区底部，气泡要让位——
   * 不让位就是"最后一条气泡下半截被切掉"，看着像渲染坏了。 */
  int y = ime::hasBuf()      ? cfg::FOOT_Y - 22
        : (s_newBelow > 0)   ? cfg::FOOT_Y - 18
                             : cfg::FOOT_Y - 2;
  /* 空状态：屏幕上只有一个输入框时，用户根本不知道这机器能干什么。
   * 三条最关键的入口直接写出来（README 在口袋里，设备上才是现场）。 */
  if (!msgAt(0)) {
    /* 注意不能加 static：static 局部变量只在第一次初始化，
     * 第四行那句「对不上？fn+r / fn+0 上线」会永远停在首次进页面时的状态。 */
    const struct { const char* t; uint16_t c; int dy; } kEmpty[] = {
      /* 一行只讲一件事：挤在一行里最右边会顶到屏幕边缘，
       * 而且"找对端"是排错用的，单独一行更容易被记住。
       * 最后一行动态：离线时提 fn+r 是废话（扫描要求先上线）。 */
      { "还没有消息",                       cfg::DIM,    8 },
      { "打字 → ENTER 发送",                 cfg::MUTED, 30 },
      { "fn+ENTER 语音 · fn+s 设置",         cfg::DIM,  50 },
      { enow::up() ? "对不上？fn+r 扫信道" : "fn+0 上线就能发",
                                            cfg::DIM,  70 },
    };
    for (auto& e : kEmpty) {
      const int w = ui::cnWidth(e.t);
      ui::cn((cfg::W - w) / 2, cfg::BODY_Y + e.dy, e.c, e.t);     // 居中
    }
  }

  for (int k = 0; k < kMsgSlots; k++) {
    const Msg* m = msgAt(k + s_scroll);
    if (!m) break;

    char head[14] = {0};
    if (!m->mine) {
      const char* nk = nickOf(m->src);
      if (nk) snprintf(head, sizeof head, "%s", nk);
      else    snprintf(head, sizeof head, "%04X", m->src);
    }
    const int hw = head[0] ? ui::smallWidth(head) + 5 : 0;

    const int maxW = 172;
    int natW = hw + ui::cnWidth(m->text) + 12;
    if (natW > maxW) natW = maxW;
    if (natW < 44) natW = 44;

    int lines = ui::linesOf(m->text, natW - 12 - hw);
    if (lines < 1) lines = 1;
    int h = lines * cfg::LINE_H + 6;

    y -= h;
    if (y < cfg::BODY_Y) break;

    const int bx = m->mine ? (cfg::W - 4 - natW) : 4;
    ui::panel(bx, y, natW, h,
              m->mine ? cfg::ACCENT : cfg::SURFACE2,
              m->mine ? cfg::ACCENT : cfg::LINE, 3);

    int tx = bx + 6;
    if (hw) {
      ui::small(tx, y + 3, m->mine ? cfg::INK : cfg::MUTED, head);
      tx += hw;
    }
    /* 语音条只留最后一条（24KB），所以必须标出「这条还能不能听」：
     * ▶ = 就是 s_lastVoice 那条（按 ENTER 会播它）；· = 已被后来的语音覆盖。 */
    if (m->kind == proto::K_VOICE && !m->mine) {
      const bool playable = s_lastVoiceLen && m->msgId && m->msgId == s_lastVoiceMsg;
      ui::small(tx, y + 2, playable ? cfg::OK : cfg::DIM, playable ? ">" : "-");
      tx += 8;
    }
    ui::textBlock(tx, y + 2, natW - 12 - hw, lines,
                  m->mine ? cfg::INK : cfg::TEXT, m->text);

    /* 发送状态画在气泡**左侧外面**（微信就是这样）。
     * 画在气泡内右下角会压在文字上——中文一行排满时尤其明显。
     * 已送达不画，界面才干净。 */
    if (m->mine && m->out >= 0 && s_out[m->out].used) {
      const uint8_t stt = s_out[m->out].state;
      if (stt == OS_FAIL)         ui::small(bx - 11, y + h - 12, cfg::DANGER, "!");
      else if (stt == OS_SENDING) ui::small(bx - 11, y + h - 12, cfg::MUTED, "o");
      else if (stt == OS_PENDING) ui::small(bx - 11, y + h - 12, cfg::DIM, ".");
    }
    y -= 4;
  }

  // ---- 有未读但不打断阅读时的提示 ----
  if (s_newBelow > 0 && !ime::hasBuf()) {
    ui::fill(0, cfg::FOOT_Y - 16, cfg::W, 15, cfg::SURFACE2);
    char b[40];
    snprintf(b, sizeof b, "%d 条新消息 · fn+d 回到底部", s_newBelow);
    ui::cnFit(6, cfg::FOOT_Y - 14, cfg::W - 12, cfg::ACCENT, b);
  }

  // ---- 候选条（浮在消息区底部） ----
  if (ime::hasBuf()) ime::drawBar(cfg::FOOT_Y - 20);

  // ---- 输入框 ----
  /* 组拼音时必须让用户看见自己按下的字母。
   * 之前候选条只显示候选词，拼音全在 ime 内部缓冲里，屏幕上完全看不见——
   * 用户按了 zhongg 却没有任何回显，跟「按键没反应」是同一种体验。
   * 拼成「已上屏文字 + 拼音」：inputBox 是从右往左截断的，
   * 所以长了先牺牲左边，拼音那几个字母永远可见。 */
  const bool cursorOn = ((millis() / 500) & 1) != 0;
  char disp[160];
  const char* shown = s_input;
  if (ime::hasBuf()) {
    const char* py = ime::buf();
    const size_t a = (size_t)s_ilen, b = strlen(py);
    if (a + b + 1 < sizeof disp) {
      memcpy(disp, s_input, a);
      memcpy(disp + a, py, b + 1);
      shown = disp;
    }
  }
  ui::inputBox(2, cfg::FOOT_Y + 1, cfg::W - 4, cfg::FOOT_H - 3,
               shown, true, false, cursorOn);

  // ---- toast ----
  /* 画在消息区**顶部**，不是底部。
   * 原来贴底（FOOT_Y-16）正好压住最新那条气泡，用户刚按完 ENTER 想看一眼
   * 发出去没有，结果被自己的提示条盖了 1.6 秒。顶部盖的是最老的消息，
   * 那时候用户的注意力本来就不在那儿。 */
  if (toastActive()) drawToast(cfg::BODY_Y);

  ui::commit();
  s_dirty = false;
}

/* 页面分发：设置页自己 commit，聊天页由 drawChat 内部 commit。 */
static void drawAll() {
  if (s_dtest) return;             // 排版自检画面，别被自动重绘盖掉
  if (s_page == 1) {
    drawSet();
    ui::commit();
    s_dirty = false;
    return;
  }
  drawChat();
}

// ================================================================ 音频（M0 保留）
static void micReset() {
  M5.Speaker.stop();
  M5.Mic.end();
  s_micOk = M5.Mic.begin();
  if (s_micOk) delay(1200);
  s_micDirty = false;
  Serial.println("mic 重配 ok");
}

/* 录 n 个样本到指定缓冲。
 * 必须整段一次 record()：分块流水在块边界会断流（M0 实测只有 1/12 时段有数据）。 */
static bool recPcm(int16_t* dst, size_t n) {
  if (!dst || !n) return false;
  if (s_micDirty) micReset();
  if (!s_micOk) { Serial.println("mic 未就绪"); return false; }
  // 播放没结束就录音会互相踩：喇叭一响麦克风就全 0（M0 实测）
  while (M5.Speaker.isPlaying()) delay(10);

  n &= ~(size_t)1;
  memset(dst, 0, n * sizeof(int16_t));
  if (!M5.Mic.record(dst, n, kRate, false)) {
    Serial.printf("record 失败 %u\n", (unsigned)n);
    return false;
  }
  uint32_t t0 = millis();
  uint32_t lastUi = 0;
  while (M5.Mic.isRecording()) {
    uint32_t el = millis() - t0;
    // 录音状态只能靠屏幕表达（不能用提示音：那一声会把麦克风挤掉，M0 实测）
    if (el - lastUi > 150) {
      lastUi = el;
      char b[40];
      snprintf(b, sizeof b, "● REC %.1fs / %.1fs", el / 1000.0,
               (double)n / (double)kRate);
      ui::canvas.fillRect(0, cfg::FOOT_Y - 16, cfg::W, 15, cfg::DANGER);
      ui::cn(6, cfg::FOOT_Y - 15, cfg::TEXT, b);
      ui::commit();
    }
    if ((int32_t)(millis() - t0) > (int32_t)(n * 1000 / kRate + 3000)) {
      Serial.println("录音超时");
      M5.Mic.end();
      s_micOk = M5.Mic.begin();
      delay(1200);
      return false;
    }
    delay(2);
  }
  Serial.printf("录 %u 样本\n", (unsigned)n);
  return true;
}

static bool recSeconds(uint32_t sec) {
  if (sec == 0) sec = 1;
  if (sec > kMaxSec) sec = kMaxSec;
  size_t want = (size_t)kRate * sec;
  if (want > s_cap) want = s_cap;
  if (!recPcm(s_buf, want)) return false;
  s_len = want & ~(size_t)1;
  return true;
}

/* ── 语音条：录 → 原地压 μ-law → 发 ────────────────────────
 * 缓冲布局（全在一个 s_buf 里，零额外内存）：
 *   byte 0..3   [durMs:2][codec:1][rsv:1]      ← 消息体头
 *   byte 4..    μ-law 数据（3 秒 = 24000B）
 * PCM 从 int16 索引 2 开始（byte 4），压缩时 dst(1B) 永远落后于 src(2B)，原地安全。 */
static void recordVoice(uint32_t sec = 0) {
  /* 语音不能存草稿：24KB 一条，发件箱里放不下第二条。
   * 文字走 queueText 可以离线写（草稿只占几十字节），语音只能等上线。
   *
   * ⚠ 每一条提前 return 都必须打串口。原来四条都只 toast：
   *   "离线"、"正在发送"、"缓冲没了"、"录音失败" —— 屏幕上都是一闪而过，
   *   自动化与现场排查都只能看到"敲了 voice 2 什么都发生"，然后判"语音坏了"。
   *   这和 Passport 那边 PTT 的教训是同一条：**串口行才是判据，toast 不算**。 */
  if (!enow::up()) { Serial.println("voice 拒绝: 离线"); toast("离线不发语音 · 文字可存草稿", cfg::WARN); return; }
  if (g_link.busy() || s_curOut >= 0) { Serial.println("voice 拒绝: 链路忙"); toast("正在发送，稍等", cfg::WARN); return; }
  if (!s_buf) { Serial.println("voice 拒绝: 语音缓冲没分配上（堆不够）"); return; }

  if (!sec) sec = s_voiceSec;                // 0 = 用设置页里的档位
  if (sec < 1) sec = 1;
  if (sec > kVoiceSec) sec = kVoiceSec;
  size_t samples = (size_t)codec::RATE * sec;
  if (samples * 2 > s_cap * 2) samples = s_cap;
  int16_t* pcm = s_buf + 2;                 // byte offset 4
  if (!recPcm(pcm, samples)) {
    Serial.printf("voice 拒绝: 采集失败 mic=%d cap=%u 样本=%u\n",
                  (int)s_micOk, (unsigned)s_cap, (unsigned)samples);
    toast("录音失败", cfg::DANGER);
    return;
  }

  uint8_t* body = (uint8_t*)s_buf;
  codec::encode(pcm, samples, body + codec::HDR);   // 原地压

  const uint16_t durMs = (uint16_t)(samples * 1000 / codec::RATE);
  body[0] = (uint8_t)(durMs & 0xFF);
  body[1] = (uint8_t)(durMs >> 8);
  body[2] = codec::CODEC_ULAW;
  body[3] = 0;

  size_t total = codec::HDR + samples;
  int seq = g_link.send(proto::K_VOICE, body, total, millis());
  if (seq < 0) { toast("发送失败", cfg::DANGER); return; }
  s_prefs.putUInt("seq", g_link.nextSeq());

  char b[32];
  snprintf(b, sizeof b, "语音 %u.%us", durMs / 1000, (durMs % 1000) / 100);
  msgNew(true, s_selfId, proto::K_VOICE, 0, b, strlen(b), -1);
  toast("语音已发", cfg::OK);
  Serial.printf("voice %u 字节 %u 片\n", (unsigned)total,
                (unsigned)((total + proto::MAX_BODY - 1) / proto::MAX_BODY));
}

static void playLastVoice() {
  if (!s_lastVoice || !s_lastVoiceLen) { toast("还没有收到语音", cfg::WARN); return; }
  if (g_link.busy()) { toast("正在发送，稍等", cfg::WARN); return; }
  // 解码到 s_buf（最多 48KB，s_buf 有 80KB）
  size_t n = s_lastVoiceLen;
  if (n * sizeof(int16_t) > s_cap * sizeof(int16_t)) n = s_cap;
  codec::decode(s_lastVoice, n, s_buf);
  s_len = n;

  // 语音同样要压：不压的话比提示音小 17dB（见 loudnessBoost 注释）
  const float ceil = 30000.0f;
  int peak = 0;
  for (size_t i = 0; i < n; i++) if (abs(s_buf[i]) > peak) peak = abs(s_buf[i]);
  if (peak > 200) {
    float g = 24000.0f / (float)peak;
    if (g > 6.0f) g = 6.0f;
    float k = g * 3.0f;
    for (size_t i = 0; i < n; i++)
      s_buf[i] = (int16_t)(tanhf((float)s_buf[i] * k / ceil) * ceil);
  }

  M5.Speaker.setVolume((uint8_t)s_vol);
  M5.Speaker.playRaw(s_buf, n, codec::RATE, false, 1, -1, true);
  s_micDirty = true;
  char b[32];
  snprintf(b, sizeof b, "播放语音 %u.%us", s_lastVoiceDur / 1000,
           (s_lastVoiceDur % 1000) / 100);
  toast(b, cfg::ACCENT);
  Serial.printf("vplay %u 样本\n", (unsigned)n);
}

static void analyze(const char* tag) {
  if (!s_len) return;
  int64_t sq = 0;
  int peak = 0;
  for (size_t i = 0; i < s_len; i++) {
    int v = s_buf[i];
    sq += (int64_t)v * v;
    if (abs(v) > peak) peak = abs(v);
  }
  Serial.printf("%s rms=%.0f 峰=%d\n", tag, sqrt((double)sq / (double)s_len), peak);
}

/* 归一化 + tanh 软限幅：语音峰均比约 0.1，纯音 0.71，同样峰值下平均能量差 17dB，
 * 所以只归一化永远"比提示音小声"。
 *
 * ★ drive 从 3.0 降到 1.0（0.1.26）。原来实际驱动是 `g*3`（g 上限 6）＝最高 **18×**，
 *   tanh(x*18/30000) 在输入 −20dBFS 就已经饱和 → 整条语音被压成近似方波，
 *   奇次谐波拉满。单机自听只觉得"响"，但对端一旦再放大就直接变成**炸麦**：
 *   实测一条 2 秒录音在 Passport 上 peak=1884、被乘 13.8× 顶到满刻度，
 *   听感是"很响的破裂声 + 全是环境音"。
 *   现在 drive=1 → 峰值落在 24000*tanh(0.8)≈19800（−4.4dBFS），波形基本线性。
 *   ⚠ 别再靠 drive 治"声音小"：那是把动态压没，不是把声音放大。 */
static void loudnessBoost(float drive = 1.0f) {
  if (!s_len) return;
  const float ceil = 30000.0f;
  int peak = 0;
  for (size_t i = 0; i < s_len; i++)
    if (abs(s_buf[i]) > peak) peak = abs(s_buf[i]);
  /* 噪声地板：μ-law/PCM 静音底噪的峰值实测一两百，环境音 500~3000。
   * 低于 700 的"录音"里没有语声，放大它只会把电流声抬到能听见 ——
   * Passport 的播放端有同一条判据（kNoisePeak），两边必须一致。 */
  if (peak < 700) { Serial.println("boost skip（低于噪声地板）"); return; }
  float g = 24000.0f / (float)peak;
  if (g > 6.0f) g = 6.0f;
  float k = g * drive;
  for (size_t i = 0; i < s_len; i++)
    s_buf[i] = (int16_t)(tanhf((float)s_buf[i] * k / ceil) * ceil);
  Serial.printf("boost %.1fx\n", k);
}

static void playLast() {
  if (!s_len) return;
  M5.Speaker.setVolume((uint8_t)s_vol);
  M5.Speaker.playRaw(s_buf, s_len, kRate, false, 1, -1, true);
  s_micDirty = true;
  Serial.println("播放");
}

static void beep(float hz, uint32_t ms) {
  M5.Speaker.setVolume((uint8_t)s_vol);
  M5.Speaker.tone(hz, ms, -1, true);
  s_micDirty = true;
}

// ================================================================ 键盘
/* 扫信道：两台设备的信道不一致时，物理上连帧都收不到，
 * 日志里只能看到 `enow rx=0` 一直不动——这是最难查的故障。
 * 按 fn+r 让设备依次停在 ch1..13，每站主动发 BEACON，
 * 对端收到会立刻回一个（见 onEspFrame），所以每站 1.2 秒就够。 */
static void startScan() {
  if (!enow::up()) { toast("先上线再扫", cfg::WARN); return; }
  if (s_scanCh) { s_scanCh = 0; enow::setChannel(s_chan); toast("取消扫描", cfg::WARN); Serial.println("scan cancel"); return; }
  s_scanPeerMark  = s_peerAt;
  s_scanOtherMark = s_otherAt;
  s_scanCh = 1;
  s_scanAt = millis();
  enow::setChannel(1);
  sendBeacon();
  s_lastBeacon = millis();
  toast("扫信道 1/13", cfg::ACCENT, 900);      // 第一站也要有反馈，否则屏幕静止
  Serial.println("scan start");
}

/* 返回 true 表示这一轮 loop 被扫描占用（不要再做别的） */
static bool scanTick(uint32_t now) {
  if (!s_scanCh) return false;
  if (s_otherAt != s_scanOtherMark) {             // 发现了别组的设备
    /* ⚠ 只提示、**不要停下**。原来这里直接 protoStart 跳到那个信道并结束扫描，
     * 于是"邻居家也有一台、在 ch1"就会让扫描在第一站就地结束 —— 用户永远
     * 找不到自己那台在 ch13 的设备，而屏幕上还写着"组号不同"像是已经找过了。
     * 扫信道的目的是找**同组**对端，别组的只当路况信息。 */
    s_scanOtherMark = s_otherAt;
    char b[48];
    snprintf(b, sizeof b, "ch%u 有设备在 g%u · 组号不同", s_scanCh, (unsigned)s_otherGroup);
    toast(b, cfg::WARN, 1500);
    Serial.printf("scan other ch%u g%u\n", (unsigned)s_scanCh, (unsigned)s_otherGroup);
  }
  if (s_peerAt != s_scanPeerMark) {             // 有人应答
    const uint8_t hit = s_scanCh;
    s_scanCh = 0;
    protoStart(s_group, hit);                   // 用新信道重开（rxbuf 复用，不碰堆）
    char b[40];
    snprintf(b, sizeof b, "找到对端 · ch%u 已切换", hit);
    toast(b, cfg::OK);
    Serial.printf("scan hit ch%u\n", hit);
    return true;
  }
  if ((uint32_t)(now - s_scanAt) < 1200) return true;

  ++s_scanCh;
  if (s_scanCh > 13) {
    s_scanCh = 0;
    enow::setChannel(s_chan);
    sendBeacon();
    s_lastBeacon = millis();
    toast("13 个信道都没人应答", cfg::WARN);
    Serial.println("scan miss");
    return true;
  }
  s_scanAt = now;
  enow::setChannel(s_scanCh);
  sendBeacon();
  s_lastBeacon = now;
  char b[28];
  snprintf(b, sizeof b, "扫信道 %u/13", s_scanCh);
  toast(b, cfg::ACCENT, 900);
  return true;
}

/* fn+0：在线/离线切换。断开再上线要重新 init 分片层，
 * 而且 rxbuf 必须能重新 malloc 成功——所以只能走 protoStart/protoStop 这一对。 */
static void toggleOnline() {
  if (enow::up()) protoStop();
  else             protoStart(s_group, s_chan);
}
/* 键事件统一表示：真键盘和串口注入都走 applyKeys() 这一条路径。
 *
 * 为什么不直接在串口命令里改 s_input：那样测不到输入法。
 * CapLab 的老教训是「屏幕没动 = 用户以为按键没反应」，
 * 所以自动化验证必须覆盖「按键 → 界面/缓冲变化」整条链路，
 * 而不是绕过键盘去改数据。 */
struct KeyEv {
  bool fn = false, del = false, ent = false, tab = false;
  char word[8] = {0};
  int  n = 0;
};

// ---- 设置页交互 ----
/* 改完组号/信道必须重新 protoStart：ESP-NOW 这边组号是软件过滤，
 * 但 g_link 里的 group 也要跟着换，否则新组号的消息会被分片层当别人的丢掉。 */
static void setApply() {
  switch (s_setSel) {
    case 0: {
      const long g = atol(s_setBuf);
      if (g < 1 || g > 9999) { toast("组号要 1-9999", cfg::WARN); return; }
      s_group = (uint16_t)g;
      break;
    }
    case 1:
      s_chan = (uint8_t)(s_chan >= 13 ? 1 : s_chan + 1);
      break;
    case 2: {
      // 昵称：空串表示"不广播名字"，对端就退回显示本机 ID
      strncpy(s_nick, s_setBuf, sizeof s_nick - 1);
      s_nick[sizeof s_nick - 1] = 0;
      s_prefs.putString("nick", s_nick);
      if (enow::up()) { sendBeacon(); s_lastBeacon = millis(); }  // 让对端马上看到
      char b[32];
      snprintf(b, sizeof b, "昵称 = %s", s_nick[0] ? s_nick : "(空)");
      toast(b, cfg::OK);
      s_dirty = true;
      return;
    }
    case 3:
      s_voiceSec = (s_voiceSec >= kVoiceSec) ? 1 : s_voiceSec + 1;
      return;                        // 不用重连
    case 4:
      s_vol += 30;
      if (s_vol > 255) s_vol = 60;
      M5.Speaker.setVolume((uint8_t)s_vol);
      return;
    case 5: {
      /* 配对码：空 / 0 = 关闭加密，否则必须**正好 6 位**。
       * 4 位、5 位要拦下来 —— 半截的码会让两台都拿着"看起来像码的错码"，
       * 现象是彻底不通，而且没有任何提示能指出问题在哪。 */
      if (s_setBuf[0] == 0) {
        s_cryptCode = 0;
      } else {
        const long v = atol(s_setBuf);
        if (v == 0)                       s_cryptCode = 0;
        else if (v < 100000 || v > 999999) { toast("要 6 位数字", cfg::WARN); return; }
        else                              s_cryptCode = (uint32_t)v;
      }
      s_prefs.putUInt("pass", s_cryptCode);
      /* 立即生效，不用重连：setPasscode 会自己把在飞的 tx 掐掉。
       * 不立刻生效的话，用户输完码看不到任何变化，会以为没设上。 */
      g_link.setPasscode(s_cryptCode);
      char b[32];
      if (s_cryptCode) snprintf(b, sizeof b, "码 %06lu", (unsigned long)s_cryptCode);
      else             snprintf(b, sizeof b, "加密已关闭");
      toast(b, s_cryptCode ? cfg::OK : cfg::WARN);
      s_dirty = true;
      return;
    }
    default:
      memset(s_msgs, 0, sizeof s_msgs);
      s_msgPos = 0; s_scroll = 0; s_curOut = -1;
      memset(s_out, 0, sizeof s_out);
      s_msgsDirty = true;
      s_lastMsgAt = millis() - 11000;      // 让 loop 下一轮立刻落盘（n=0 → remove）
      toast("历史已清空", cfg::OK);
      return;
  }
  // 组号/信道变了 → 重连（protoStart 内部会把新值写回 NVS）
  if (enow::up()) protoStart(s_group, s_chan);
  else            { s_prefs.putUInt("group", s_group); s_prefs.putUInt("chan", s_chan); }
}

static void applyKeysSet(const KeyEv& ev) {
  // 编辑组号：只吃数字
  if (s_setEdit) {
    for (int i = 0; i < ev.n; i++) {
      const char c = ev.word[i];
      const size_t k = strlen(s_setBuf);
      /* 组号（最多 4 位）和配对码（正好 6 位）都只吃数字。
       * 上限分开写而不是共用 4 —— 配对码 4 位就够不进 100000 的下限，
       * 会让用户敲到第 5 位时字符被无声吞掉。 */
      if (s_setEdit == 1 || s_setEdit == 3) {
        const size_t maxd = (s_setEdit == 1) ? 4 : 6;
        if (c >= '0' && c <= '9' && k < maxd) {
          s_setBuf[k] = c;
          s_setBuf[k + 1] = 0;
        }
      } else {
        // 昵称：字母/数字/-/空格，最多 8 个（BEACON 的 name 字段不长）
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '-' || c == ' ';
        if (ok && k < 8) {
          s_setBuf[k] = c;
          s_setBuf[k + 1] = 0;
        }
      }
    }
    if (ev.del) {
      size_t k = strlen(s_setBuf);
      if (k) s_setBuf[k - 1] = 0;
    }
    if (ev.ent) {
      s_setEdit = 0;
      setApply();
    }
    s_dirty = true;
    return;
  }

  for (int i = 0; i < ev.n; i++) {
    const char c = ev.word[i];
    if (ev.fn && (c == 'u' || c == 'U')) { s_setSel = (s_setSel + kSetItems - 1) % kSetItems; s_dirty = true; return; }
    if (ev.fn && (c == 'd' || c == 'D')) { s_setSel = (s_setSel + 1) % kSetItems; s_dirty = true; return; }
    if (ev.fn && (c == 's' || c == 'S')) { s_page = 0; s_dirty = true; return; }
  }

  if (ev.tab) { s_setSel = (s_setSel + 1) % kSetItems; s_dirty = true; return; }
  if (ev.del) { s_page = 0; s_dirty = true; return; }
  if (ev.ent) {
    if (s_setSel == 0) {
      s_setEdit = 1;
      snprintf(s_setBuf, sizeof s_setBuf, "%u", (unsigned)s_group);
    } else if (s_setSel == 2) {
      s_setEdit = 2;
      snprintf(s_setBuf, sizeof s_setBuf, "%s", s_nick);
    } else if (s_setSel == 5) {
      /* 配对码从**空**开始敲，不预填旧值：
       * 预填 "482913" 之后用户想换成 7 开头的码，得先按 6 次 DEL ——
       * 而 DEL 在这里同时是"退出设置页"的键（见上面 ev.del 分支），
       * 按到最后一下会直接跳回聊天页，人完全反应不过来。 */
      s_setEdit = 3;
      s_setBuf[0] = 0;
    } else {
      setApply();
    }
    s_dirty = true;
  }
}

static void applyKeys(const KeyEv& ev) {
  if (s_page == 1) { applyKeysSet(ev); return; }

  const bool fn = ev.fn, del = ev.del, ent = ev.ent, tab = ev.tab;

  bool handled = false;
  for (int i = 0; i < ev.n; i++) {
    const char c = ev.word[i];
    // ⚠ fn+空格 必须判在"空格"之前，否则永远切不了中英
    if (fn && c == ' ') {
      ime::toggle();
      toast(ime::on() ? "中文" : "English", cfg::ACCENT);
      handled = true;
      continue;
    }
    // fn+u / fn+d 翻历史（没有独立方向键）
    if (fn && (c == 'u' || c == 'U')) {
      if (s_scroll < kMsgSlots - 1) s_scroll++;
      s_dirty = true;
      handled = true;
      continue;
    }
    if (fn && (c == 'd' || c == 'D')) {
      if (s_newBelow) { s_scroll = 0; s_newBelow = 0; }   // 一次回到底部
      else if (s_scroll > 0) s_scroll--;
      s_dirty = true;
      handled = true;
      continue;
    }
    // 字母组拼音 / 1-4 选候选，都要在 fn+数字 之前排除
    if (fn && c >= '1' && c <= '8') { quickSend(c - '1'); handled = true; continue; }
    // fn+r：扫信道找对端（两台信道不一致时唯一的自救手段）
    if (fn && (c == 'r' || c == 'R')) { startScan(); handled = true; continue; }
    // fn+0：上线/离线（真机上唯一的协议开关入口，不能只留串口命令）
    if (fn && c == '0') { toggleOnline(); handled = true; continue; }
    // fn+s：设置页（组号/信道不改就只能和同组设备通，必须有界面入口）
    if (fn && (c == 's' || c == 'S')) {
      s_page = 1; s_setSel = 0; s_setEdit = false;
      s_dirty = true; handled = true; continue;
    }

    if (ime::on()) {
      if (c >= '1' && c <= '4' && ime::count() > 0) {
        const char* t = ime::commit(c - '1');
        if (t && *t) inAppend(t);
        handled = true;
        continue;
      }
      if (c >= 'a' && c <= 'z') { ime::feed(c); handled = true; continue; }
      if (c == ' ') {
        if (ime::hasBuf()) {
          const char* t = ime::commit(ime::sel());
          if (t && *t) inAppend(t);
        } else {
          inAppend(" ");
        }
        handled = true;
        continue;
      }
    }
    char b[2] = {c, 0};
    inAppend(b);
    handled = true;
  }

  if (handled) { s_dirty = true; return; }

  if (del) {
    if (ime::on() && ime::hasBuf()) ime::backspace();
    else inBackspace();
  } else if (ent && fn) {
    recordVoice();                 // fn+ENTER：录 3 秒语音条
  } else if (ent) {
    if (ime::on() && ime::hasBuf()) {
      const char* t = ime::commit(ime::sel());
      if (t && *t) inAppend(t);
    } else if (s_ilen == 0 && s_lastVoiceLen) {
      playLastVoice();             // 输入框空着按 ENTER = 播放最后一条语音
    } else {
      sendInput();
    }
  } else if (tab && ime::on()) {
    ime::nextPage();
  }
  s_dirty = true;
}

static void onKey() {
  auto& kb = M5Cardputer.Keyboard;
  if (!kb.isChange() || !kb.isPressed()) return;
  /* 息屏状态下第一下按键只负责点亮，不往下传 —— 用户是想看看屏幕，
   * 不是想往输入框里塞一个字符（这个坑 CapLab 上踩过）。 */
  if (s_dimmed) { wakeScreen(); return; }
  s_lastAct = millis();
  auto st = kb.keysState();

  KeyEv ev;
  ev.fn  = st.fn;
  ev.del = st.del;
  ev.ent = st.enter;
  ev.tab = st.tab;
  for (char c : st.word) {
    if (ev.n >= (int)sizeof(ev.word) - 1) break;
    ev.word[ev.n++] = c;
  }
  applyKeys(ev);
}

/* 串口注入：与真按键完全同一条路径。
 *   key z            普通字符
 *   key fn+SPACE     切中英
 *   key ENTER / DEL / TAB / SPACE / fn+ENTER
 *   keys zhongguo    一次注入一串（组拼音用，避免 8 次往返） */
static void injectKey(const char* spec) {
  if (!spec || !*spec) return;
  /* 串口注入也点亮屏幕，但不吞按键：验收脚本要能证明「息屏时注入的字符
   * 照样进输入框」（真键盘是吞的，见 onKey —— 两者的差别是有意的）。 */
  if (s_dimmed) wakeScreen();
  s_lastAct = millis();
  KeyEv ev;
  if (!strncmp(spec, "fn+", 3)) { ev.fn = true; spec += 3; }

  if (!strcmp(spec, "ENTER"))      ev.ent = true;
  else if (!strcmp(spec, "DEL"))   ev.del = true;
  else if (!strcmp(spec, "TAB"))   ev.tab = true;
  else if (!strcmp(spec, "SPACE")) ev.word[ev.n++] = ' ';
  else if (spec[0] && !spec[1])    ev.word[ev.n++] = spec[0];
  else { Serial.printf("key? %s\n", spec); return; }

  applyKeys(ev);
  Serial.printf("key %s in=[%s] ime=%d buf=%s\n", spec, s_input,
                (int)ime::on(), ime::hasBuf() ? ime::buf() : "-");
}

/* 息屏检查：放在 loop 里每轮跑，不占额外定时器。 */
static void sleepTick(uint32_t now) {
  /* slp=0 只是关掉"自动"熄屏，不等于禁止手动 dim ——
   * 早先这里写成 `if (!s_sleepSec) wakeScreen()`，结果 slp=0 时
   * 手动点屏后下一轮 loop 立刻又把它点亮，dim 命令看着完全没作用。 */
  /* 正在输入组号/昵称时不息屏：一组数字还没按完屏幕黑了，
   * 用户会以为键盘坏了（而且唤醒那一下是吃掉的，敲的第一个数字就没了）。 */
  if (s_setEdit) { s_lastAct = now; return; }
  if (!s_sleepSec || s_dimmed) return;
  if ((uint32_t)(now - s_lastAct) >= (uint32_t)s_sleepSec * 1000) {
    s_dimmed = true;
    M5Cardputer.Display.setBrightness(0);
  }
}

// ================================================================ 串口抓图
/* RLE + base64 分块，每块带 CRC32 —— 协议与 CapLab/CapChat 一致，
 * tools/dev.py snap 直接可用。
 * 不分块必挂：USB CDC 没流控，一次喷 20KB base64 会静默丢字节。 */
static const char*   kB64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
static const size_t  kSnapChunk = 240;      // RLE 字节/块
/* ⚠ 24KB **不能常驻**。原来写成 `static uint8_t s_rle[24576]`，理由是"抓图时再
 * malloc 48KB 大概率失败"。它确实让抓图稳，但代价是开机就少 24KB 内部堆 ——
 * 实测到这步就出事了：开机 `free=12KB`，M5Unified 装 Speaker/Mic 时
 * `i2s_alloc_dma_buffer` 报 `Error malloc dma buffer` → **麦克风与喇叭全程不可用**，
 * 表现为 `voice 2` 什么都不录、收到语音也不出声（现场只会说"语音坏了"）。
 * 抓图是验收工具，语音是本机主功能，先后顺序不能反：
 * 改成用到才 malloc（用完不释放，第二次起不再涨），失败就老实报 nomem。 */
static uint8_t*      s_rle = nullptr;
static const size_t  kRleCap = 24576;
static size_t        s_rleLen = 0;

static bool rleEnsure() {
  if (s_rle) return true;
  s_rle = (uint8_t*)malloc(kRleCap);
  return s_rle != nullptr;
}

static void snapEmitChunk(size_t idx) {
  const size_t off = idx * kSnapChunk;
  if (!s_rle || off >= s_rleLen) return;
  size_t n = s_rleLen - off;
  if (n > kSnapChunk) n = kSnapChunk;

  uint32_t crc = 0xFFFFFFFFu;
  for (size_t i = 0; i < n; i++) {
    crc ^= s_rle[off + i];
    for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320u & (-(int32_t)(crc & 1)));
  }
  Serial.printf("C%u %08x:", (unsigned)idx, (unsigned)(crc ^ 0xFFFFFFFFu));

  char out[4];
  size_t o = 0;
  for (size_t j = 0; j < n; j += 3) {
    uint32_t v = (uint32_t)s_rle[off + j] << 16;
    if (j + 1 < n) v |= (uint32_t)s_rle[off + j + 1] << 8;
    if (j + 2 < n) v |= (uint32_t)s_rle[off + j + 2];
    out[o++] = kB64[(v >> 18) & 63];
    out[o++] = kB64[(v >> 12) & 63];
    out[o++] = kB64[(v >> 6) & 63];
    out[o++] = kB64[v & 63];
    if (o == 4) { Serial.write((const uint8_t*)out, o); o = 0; }
  }
  if (o) Serial.write((const uint8_t*)out, o);
  Serial.println();
}

static void cmdSnap() {
  drawAll();

  if (!rleEnsure()) { Serial.println("ERR snap nomem"); return; }
  const size_t cap = kRleCap;   // 典型界面 RLE 后 1~4KB，24KB 足够

  size_t n = 0;
  const uint8_t* raw = ui::framebuffer(n);
  if (!raw) { Serial.println("ERR snap nofb"); return; }
  const uint16_t* px = (const uint16_t*)raw;
  const size_t total = (size_t)cfg::W * cfg::H;

  size_t k = 0, i = 0;
  while (i < total && k + 3 <= cap) {
    const uint16_t c = px[i];
    size_t run = 1;
    while (i + run < total && px[i + run] == c && run < 255) run++;
    s_rle[k++] = (uint8_t)run;
    s_rle[k++] = (uint8_t)(c & 0xFF);
    s_rle[k++] = (uint8_t)(c >> 8);
    i += run;
  }
  s_rleLen = k;

  const size_t chunks = (k + kSnapChunk - 1) / kSnapChunk;
  Serial.printf("SNAP %d %d RLE %u CHUNKS %u\n", cfg::W, cfg::H,
                (unsigned)(k / 3), (unsigned)chunks);
  for (size_t c = 0; c < chunks; c++) snapEmitChunk(c);
  Serial.flush();
}

// ================================================================ 串口命令
static char s_cmd[256];
static int  s_clen = 0;

static void cmdStat() {
  auto a = g_link.stats();
  auto e = enow::stats();
  Serial.printf("stat up=%d id=%04X g%u ch%u pos=%d free=%uKB\n",
                (int)enow::up(), s_selfId, (unsigned)s_group, (unsigned)s_chan,
                s_msgPos, (unsigned)(esp_get_free_heap_size() / 1024));
  Serial.printf("link tx=%u/%u rx=%u retry=%u dup=%u relay=%u drop=%u\n",
                (unsigned)a.txMsgs, (unsigned)a.txFails, (unsigned)a.rxMsgs,
                (unsigned)a.retries, (unsigned)a.dupMsgs, (unsigned)a.relayed,
                (unsigned)a.dropped);
  /* 加密状态：契约和 Passport 那边完全一致（同一行、同样的键），
   * 验收脚本两端共用一条正则。rxmismatch 非 0 = 两端配对码不一致。 */
  Serial.printf("crypt=%s pass=%06lu rxbad=%lu rxmismatch=%lu\n",
                g_link.cryptOn() ? "on" : "off", (unsigned long)g_link.passcode(),
                (unsigned long)a.cryptBad, (unsigned long)a.cryptMismatch);
  Serial.printf("enow ok=%u fail=%u err=%u busy=%u rx=%u drop=%u %.1fkbps\n",
                (unsigned)e.txOk, (unsigned)e.txFail, (unsigned)e.txErr,
                (unsigned)e.txBusy, (unsigned)e.rx, (unsigned)e.rxDrop,
                enow::txKbps());
  Serial.printf("ime ready=%d on=%d\n", (int)ime::ready(), (int)ime::on());
  // pcm/mic：`voice` 的四条拒绝分支里有两处跟缓冲与麦克风有关，只报"有/没有"不够，
  // 得看到 s_cap（实际能录几秒）和 mic 是否起来，才能分清"没内存"和"驱动没装上"。
  Serial.printf("voice buf=%d last=%uB dur=%ums pcm=%u mic=%d\n",
                (int)(s_lastVoice != nullptr),
                (unsigned)s_lastVoiceLen, (unsigned)s_lastVoiceDur,
                (unsigned)s_cap, (int)s_micOk);
  /* 对端在线：BEACON 5 秒一发，15 秒没收到就当离线。
   * 双机自检就是读这一行 —— 没有它，只能靠"发一条看看对方有没有"，
   * 那是黑箱。ago 是「最后一次收到 BEACON 距今多少毫秒」。 */
  if (s_peerAt) {
    Serial.printf("peer id=%04X nick=%s ago=%ums %s\n", s_peerId,
                  s_peerNick[0] ? s_peerNick : "-",
                  (unsigned)(millis() - s_peerAt),
                  (uint32_t)(millis() - s_peerAt) < 15000 ? "online" : "stale");
  } else {
    Serial.println("peer none（还没收到过 BEACON）");
  }
  /* toast 状态也报出来：抓图验证受时机影响（snap 前后要 1~2 秒，
   * 提示可能已经过期），问固件自己是确定的。 */
  if (s_otherAt)
    Serial.printf("other g%u ago=%ums\n", (unsigned)s_otherGroup,
                  (unsigned)(millis() - s_otherAt));
  Serial.printf("toast=%s\n", toastActive() ? s_toast : "-");
  /* 扫描是否在进行中：只靠 toast 判断会和 900ms 的提示窗口赛跑
   * （每站换一次提示，中间那一下可能刚好过期），验收脚本会偶发红。
   * 0 = 没在扫，其余 = 当前停在的信道。 */
  Serial.printf("scan=%u\n", (unsigned)s_scanCh);
  /* 背光/息屏状态：验「到点有没有真的熄」「按键有没有点亮」只能问固件，
   * 抓图看不出来（画的是帧缓冲，背光关了照样有内容）。 */
  Serial.printf("disp bright=%u dim=%d slp=%us idle=%us\n", (unsigned)s_bright,
                (int)s_dimmed, (unsigned)s_sleepSec,
                (unsigned)((millis() - s_lastAct) / 1000));
  /* 设置页的选中行/编辑态：验收脚本要能确定「现在是不是在输入数字」，
   * 靠抓图猜不太行（光标是一闪一闪的）。 */
  Serial.printf("set sel=%d edit=%d page=%d\n", s_setSel, (int)s_setEdit, s_page);
  /* 电量：状态栏只有 4 根小柱子，看不出"一小时掉了多少"。
   * 挂机耐久测试靠这一行算续航 —— 电压比百分比细，掉一格电之前先看到 mV 在走。 */
  {
    int used = 0, pend = 0;
    for (int i = 0; i < kOutSlots; i++) {
      if (!s_out[i].used) continue;
      ++used;
      if (s_out[i].state == OS_PENDING || s_out[i].state == OS_SENDING ||
          s_out[i].state == OS_FAIL) ++pend;
    }
    Serial.printf("out n=%d pending=%d\n", used, pend);
  }
  /* 开机多久：验收脚本靠它确认"重启"是真的重启了 —— 翻 DTR 那套在
   * USB-CDC 上时灵时不灵，不灵的时候持久化断言全是假通过。 */
  Serial.printf("uptime=%lus\n", (unsigned long)(millis() / 1000));
  Serial.printf("batt %d%% %ldmV chg=%d\n", ui::battery(),
                (long)M5.Power.getBatteryVoltage(), (int)M5.Power.isCharging());
}

static void handle(char* line) {
  while (*line == ' ') line++;
  if (!*line) return;

  if (!strncmp(line, "en", 2) && (line[2] == 0 || line[2] == ' ')) {
    uint16_t g = s_group;
    if (line[2] == ' ') g = (uint16_t)atoi(line + 3);
    if (!g || g > 9999) g = 427;
    protoStart(g, s_chan);
  } else if (!strcmp(line, "off")) {
    protoStop();
  } else if (!strncmp(line, "send ", 5)) {
    const char* t = line + 5;
    queueText(proto::K_TEXT, t, strlen(t));
    Serial.println("已入发件箱");
  } else if (!strncmp(line, "big", 3)) {
    int n = atoi(line + 3);
    if (n <= 0) n = 1000;
    if (n > 4000) n = 4000;
    static char big[4001];
    for (int i = 0; i < n; i++) big[i] = (char)('a' + (i % 26));
    big[n] = 0;
    queueText(proto::K_TEXT, big, n);
  } else if (!strcmp(line, "mac")) {
    uint8_t m[6]; WiFi.macAddress(m);
    Serial.printf("mac %02X:%02X:%02X:%02X:%02X:%02X\n", m[0],m[1],m[2],m[3],m[4],m[5]);
    return;
  } else if (!strncmp(line, "sniff", 5)) {
    unsigned v[6] = {0}; int secs = 5; char mstr[32] = {0};
    sscanf(line + 5, "%d %31s", &secs, mstr);
    if (secs < 2) secs = 2; if (secs > 20) secs = 20;
    if (sscanf(mstr, "%x:%x:%x:%x:%x:%x", &v[0],&v[1],&v[2],&v[3],&v[4],&v[5]) != 6) {
      Serial.println("sniff: 用法 sniff 6 98:C3:77:F4:DC:60"); return;
    }
    for (int i = 0; i < 6; i++) s_snMac[i] = (uint8_t)v[i];
    s_snAll = s_snHit = s_snBeacon = s_snAct = 0;
    wifi_promiscuous_filter_t f; f.filter_mask = WIFI_PROMIS_FILTER_MASK_ALL;
    const int r1 = (int)esp_wifi_set_promiscuous_filter(&f);
    const int r2 = (int)esp_wifi_set_promiscuous_rx_cb(sniffCb);
    const int r3 = (int)esp_wifi_set_promiscuous(true);
    uint8_t c1 = 0; wifi_second_chan_t c2 = WIFI_SECOND_CHAN_NONE;
    esp_wifi_get_channel(&c1, &c2);
    Serial.printf("sniff rets f=%d cb=%d on=%d ch=%u\n", r1, r2, r3, (unsigned)c1);
    Serial.printf("sniff %ds 目标 %s\n", secs, mstr);
    const uint32_t t0 = millis();
    while (millis() - t0 < (uint32_t)secs * 1000) delay(20);
    esp_wifi_set_promiscuous(false);
    Serial.printf("sniff all=%lu hit=%lu action=%lu beacon=%lu\n",
                  (unsigned long)s_snAll, (unsigned long)s_snHit,
                  (unsigned long)s_snAct, (unsigned long)s_snBeacon);
    enow::setChannel(s_chan);
    return;
  } else if (!strcmp(line, "wifiscan")) {
    /* 诊断用：直接扫 2.4G 的 AP。它跟 ESP-NOW 走同一条射频接收通路，
     * 却完全不经过 enow——所以「rx=0」到底是对端没发、还是本机收不到，
     * 就看这里能不能数出网络。扫完必须把信道还原，扫描会自己遛遍全频道。*/
    Serial.println("wifiscan ...");
    const int n = WiFi.scanNetworks(/*async*/false, /*show_hidden*/true);
    Serial.printf("wifiscan n=%d\n", n);
    for (int i = 0; i < n && i < 10; i++) {
      Serial.printf("  %-20s ch%-2d %ddBm\n", WiFi.SSID(i).c_str(), WiFi.channel(i), (int)WiFi.RSSI(i));
    }
    WiFi.scanDelete();
    enow::setChannel(s_chan);
    Serial.printf("wifiscan done ch=%u\n", (unsigned)s_chan);
    return;
  } else if (!strncmp(line, "self", 4)) {
    if (line[4] == ' ') s_selfLoop = atoi(line + 5) != 0;
    else                 s_selfLoop = !s_selfLoop;
    /* 自环的帧 src 就是自己，分片层默认会把它们当"自发帧"丢掉（真实网络必须丢，
     * 否则发送方会给自己回全 1 ACK）。单机自检要的就是这个回环，所以同步打开闸门。 */
    g_link.setAllowSelf(s_selfLoop);
    Serial.printf("self loop = %d allow=%d\n", (int)s_selfLoop, (int)s_selfLoop);
  } else if (!strcmp(line, "linkdbg")) {
    const auto l = g_link.live();
    Serial.printf("live rx=%d %08lX %u/%u tx=%d %08lX 轮 %u/%u\n",
                  (int)l.rxActive, (unsigned long)l.rxMsgId, (unsigned)l.rxGot,
                  (unsigned)l.rxTotal, (int)l.txActive, (unsigned long)l.txMsgId,
                  (unsigned)l.txRound, (unsigned)l.txRounds);
  } else if (!strcmp(line, "mbox")) {
    /* 从最新往回列（msgAt(0) 就是最新）。
     * 早先从 kMsgSlots-1（最老）开始、遇空槽就 break —— 缓冲没填满时
     * 第一个槽永远是空的，于是「有消息也打不出来」，排查时白折腾半天。
     * 末尾一定打一行计数：否则分不清「真的没消息」和「命令没跑到」。 */
    int cnt = 0;
    for (int back = 0; back < kMsgSlots; back++) {
      const Msg* m = msgAt(back);
      if (!m) break;
      Serial.printf("%d %s %04X %s\n", back, m->mine ? "me" : "rx", m->src, m->text);
      ++cnt;
    }
    Serial.printf("mbox n=%d\n", cnt);
  } else if (!strcmp(line, "peer")) {
    Serial.println("peer: BEACON 只在串口可见");
  } else if (!strncmp(line, "snd", 3)) {
    /* 收到消息的提示音开关（设置页 6 行已满，这里留个口子）。
     * 放桌上不看屏幕时，只有声音能通知到；反过来开会时也想关掉。 */
    if (line[3] == ' ') {
      s_snd = atoi(line + 4) != 0;
      s_prefs.putUInt("snd", s_snd ? 1 : 0);
    }
    Serial.printf("snd=%d\n", (int)s_snd);
  } else if (!strncmp(line, "pass", 4) && (line[4] == 0 || line[4] == ' ')) {
    /* 与 Passport 侧同一套输出格式。
     * 无参数 = 查；`pass 482913` = 设；`pass 0` = 关；`pass new` = 随机生成。 */
    if (!line[4]) {
      Serial.printf("pass=%06lu crypt=%s rxbad=%lu rxmismatch=%lu\n",
                    (unsigned long)s_cryptCode, s_cryptCode ? "on" : "off",
                    (unsigned long)g_link.stats().cryptBad,
                    (unsigned long)g_link.stats().cryptMismatch);
      return;
    }
    const char* p = line + 5;
    if (!strcmp(p, "new")) {
      uint32_t c = s_cryptCode;
      while (c == s_cryptCode) c = 100000u + (esp_random() % 900000u);
      s_cryptCode = c;
    } else {
      const long v = atol(p);
      if (v < 0 || v > 999999) { Serial.println("pass 要 0-999999"); return; }
      s_cryptCode = (uint32_t)v;
    }
    s_prefs.putUInt("pass", s_cryptCode);
    g_link.setPasscode(s_cryptCode);
    Serial.printf("pass=%06lu crypt=%s\n", (unsigned long)s_cryptCode,
                  s_cryptCode ? "on" : "off");
  } else if (!strncmp(line, "group", 5)) {
    /* 组号是软件过滤：收得到但组号不对会被丢。信道不一致则连收都收不到，
     * 所以对齐两台设备时先看信道、再看组号。 */
    int v = atoi(line + 5);
    if (v >= 1 && v <= 9999) {
      s_group = (uint16_t)v;
      if (enow::up()) protoStart(s_group, s_chan);
      else            s_prefs.putUInt("group", s_group);
    }
    Serial.printf("group=%u chan=%u\n", (unsigned)s_group, (unsigned)s_chan);
  } else if (!strncmp(line, "chan", 4)) {
    int v = atoi(line + 4);
    if (v < 1) v = 1;
    if (v > 13) v = 13;
    s_chan = (uint8_t)v;
    if (enow::up()) protoStart(s_group, s_chan);
    Serial.printf("chan=%u\n", s_chan);
  } else if (!strcmp(line, "snap")) {
    cmdSnap();
  } else if (!strncmp(line, "chunk", 5)) {
    snapEmitChunk((size_t)atoi(line + 5));
  } else if (!strcmp(line, "stat")) {
    cmdStat();
  } else if (!strcmp(line, "disp")) {
    /* 物理屏方向自查：逻辑宽高必须是 240×135。
     * 如果这里是 135×240，说明被多转了一次（抓图仍会是 240×135，
     * 因为抓的是离屏画布，所以只看抓图永远发现不了这个问题）。 */
    auto& d = M5Cardputer.Display;
    Serial.printf("disp w=%d h=%d rot=%d board=%d want=%dx%d %s\n",
                  d.width(), d.height(), (int)d.getRotation(), (int)d.getBoard(),
                  cfg::W, cfg::H,
                  (d.width() == cfg::W && d.height() == cfg::H) ? "OK" : "MISMATCH");
  } else if (!strcmp(line, "ver")) {
    /* 固件版本。验收脚本拿它和 cfg.h 对比 —— 这个项目真的发生过
     * "烧到了旧偏移、esptool 照样报 Hash verified、设备跑的还是上一版固件"，
     * 光看测试全绿分不出是新版还是老版。 */
    Serial.printf("ver=%s\n", cfg::FW_VERSION);
  } else if (!strcmp(line, "ime")) {
    ime::diag();
  } else if (!strncmp(line, "keys ", 5)) {
    for (const char* p = line + 5; *p; ++p) {
      KeyEv ev;
      ev.word[0] = *p;
      ev.n = 1;
      applyKeys(ev);
    }
    Serial.printf("keys %s in=[%s] buf=%s\n", line + 5, s_input,
                  ime::hasBuf() ? ime::buf() : "-");
  } else if (!strncmp(line, "key ", 4)) {
    injectKey(line + 4);
  } else if (!strcmp(line, "in")) {
    Serial.printf("in=[%s] ilen=%d ime=%d buf=%s sel=%d n=%d\n", s_input, s_ilen,
                  (int)ime::on(), ime::hasBuf() ? ime::buf() : "-",
                  ime::sel(), ime::count());
  } else if (!strcmp(line, "iclr")) {
    /* 回归脚本要清输入框。用连按 DEL 清是不行的：
     * 上一轮测了 60 个字符的长输入，4 次 DEL 根本删不完，
     * 残留会污染下一轮的所有断言（实测 B1..D1 集体假失败）。 */
    inClear();
    Serial.printf("in=[]\n");
  } else if (!strncmp(line, "page", 4)) {
    s_page = (line[4] && atoi(line + 4)) ? 1 : 0;
    s_setSel = 0;
    s_setEdit = false;
    s_dirty = true;
    Serial.printf("page=%d\n", s_page);
  } else if (!strcmp(line, "tw")) {
    /* 混排重叠的取证：把每个字符 textWidth 和整串 textWidth 全打出来。
     * 若 textWidth("3秒") != textWidth("3") + textWidth("秒")，说明字体
     * 宽度表对数字/汉字的组合在骗人，排版只能自己逐个累加。 */
    Serial.printf("tw a=%d 3=%d 0=%d v=%d .=%d 中=%d 秒=%d\n",
                  ui::cnWidth("a"), ui::cnWidth("3"), ui::cnWidth("0"),
                  ui::cnWidth("v"), ui::cnWidth("."),
                  ui::cnWidth("中"), ui::cnWidth("秒"));
    Serial.printf("tw abc=%d v0=%d 3秒=%d a中=%d v版=%d\n",
                  ui::cnWidth("abc"), ui::cnWidth("v0"),
                  ui::cnWidth("3秒"), ui::cnWidth("a中"), ui::cnWidth("v版"));
  } else if (!strncmp(line, "dtest", 5)) {
    s_dtest = (line[5] != 0) && atoi(line + 6) != 0;
    if (s_dtest) drawDtest();
    else s_dirty = true;
    Serial.printf("dtest=%d\n", (int)s_dtest);
  } else if (!strncmp(line, "nick", 4)) {
    if (line[4] == ' ') {
      strncpy(s_nick, line + 5, sizeof s_nick - 1);
      s_nick[sizeof s_nick - 1] = 0;
      s_prefs.putString("nick", s_nick);
      if (enow::up()) { sendBeacon(); s_lastBeacon = millis(); }
      s_dirty = true;
    }
    Serial.printf("nick=[%s] peer=[%s]\n", s_nick, s_peerNick);
  } else if (!strcmp(line, "cfg")) {
    Serial.printf("cfg group=%u chan=%u vol=%d voice=%u up=%d slp=%u bl=%u\n",
                  (unsigned)s_group, (unsigned)s_chan, s_vol,
                  (unsigned)s_voiceSec, (int)enow::up(),
                  (unsigned)s_sleepSec, (unsigned)s_bright);
  } else if (!strncmp(line, "slp", 3)) {
    /* 自动息屏秒数。0 = 永不熄屏。走串口而不是设置页：那页 6 行已经排满。
     * 验收脚本靠它把「等 30 秒」缩到「等 2 秒」——等 30 秒的用例没人愿意跑第二遍。 */
    if (line[3] == ' ') {
      int v = atoi(line + 4);
      s_sleepSec = (v >= 0 && v <= 600) ? (uint16_t)v : s_sleepSec;
      s_prefs.putUInt("slp", s_sleepSec);
      s_lastAct = millis();               // 刚改完不该立刻熄屏
      if (!s_sleepSec && s_dimmed) wakeScreen();   // 设成"不熄屏"时顺便点亮
    }
    Serial.printf("slp=%u\n", (unsigned)s_sleepSec);
  } else if (!strncmp(line, "bl", 2) && (line[2] == ' ' || line[2] == 0)) {
    if (line[2] == ' ') {
      int v = atoi(line + 3);
      if (v >= 20 && v <= 255) {
        s_bright = (uint8_t)v;
        s_prefs.putUInt("bl", s_bright);
        if (!s_dimmed) M5Cardputer.Display.setBrightness(s_bright);
      }
    }
    Serial.printf("bl=%u dim=%d\n", (unsigned)s_bright, (int)s_dimmed);
  } else if (!strcmp(line, "reboot")) {
    /* 真重启。验收脚本原来靠翻转 DTR 复位，那个在 ESP32-S3 原生 USB-CDC 上
     * 时灵时不灵 —— 不灵的时候"重启后 XXX 还在"的断言全是假通过
     * （设备根本没重启，值当然还在内存里）。 */
    Serial.println("reboot");
    Serial.flush();
    delay(120);
    ESP.restart();
  } else if (!strcmp(line, "outretry")) {
    /* 把失败的草稿立刻标成"可以重试"。
     * 失败退避是按「有没有看到对端」算的（5 秒 / 20 秒），验收脚本等不起
     * 20 秒；也顺手给了个"我现在就想再试一次"的口子。 */
    int n = 0;
    for (int i = 0; i < kOutSlots; i++)
      if (s_out[i].used && s_out[i].state == OS_FAIL) { s_out[i].nextTry = 0; ++n; }
    Serial.printf("outretry=%d\n", n);
  } else if (!strncmp(line, "dim", 3)) {
    /* 立刻进/出息屏。带参数是"设成"（幂等，验收脚本可以补发），
     * 不带参数是"切换"（人工点屏用）。 */
    bool want = (line[3] == ' ') ? atoi(line + 4) != 0 : !s_dimmed;
    if (want && !s_dimmed) {
      s_dimmed = true;
      M5Cardputer.Display.setBrightness(0);
    } else if (!want && s_dimmed) {
      wakeScreen();
    }
    Serial.printf("dim=%d\n", (int)s_dimmed);
  } else if (!strncmp(line, "vlen", 4)) {
    // 语音时长只能走设置页对人来说太绕，给回归脚本留个后门
    uint32_t v = (uint32_t)atoi(line + 4);
    if (v >= 1 && v <= kVoiceSec) { s_voiceSec = v; Serial.printf("vlen=%u\n", (unsigned)v); }
    else                          Serial.printf("vlen? 1-%u\n", (unsigned)kVoiceSec);
  } else if (!strcmp(line, "clear")) {
    g_link.abortTx();          // 还在外轰的那条也停掉（见 frag.h 的 abortTx）
    memset(s_msgs, 0, sizeof s_msgs);
    s_msgPos = 0; s_scroll = 0; s_curOut = -1;
    memset(s_out, 0, sizeof s_out);
    /* 草稿也要一起清：用户按"清空历史"是想要干净，留着几条没有气泡的
     * 草稿在后台排队、过一会儿自己发出去，比不清理还让人困惑。
     * 立刻重写草稿表（remove blob），否则重启会把它们捞回来。 */
    outSave();
    s_msgsDirty = true;
    s_lastMsgAt = millis() - 11000;        // 立刻落盘（n=0 → remove blob）
    s_dirty = true;
    Serial.println("cleared");
  } else if (!strcmp(line, "cn")) {
    ime::toggle();
    Serial.printf("ime on=%d\n", (int)ime::on());
  } else if (!strncmp(line, "voice", 5)) {
    uint32_t sec = line[5] ? (uint32_t)atoi(line + 5) : kVoiceSec;
    recordVoice(sec);
  } else if (!strncmp(line, "bfake", 5)) {
    /* 注入一个伪造 BEACON：src 用 1234，组号可指定。
     * 没有第二台设备时，靠它验证「同组会发现对方 / 别组能识别出来」——
     * 这两条决定了用户通不上时能不能得到有意义的提示。 */
    uint16_t g = (uint16_t)atoi(line + 5);
    if (!g) g = s_group;
    uint8_t buf[48];
    size_t n = proto::packBeacon(buf, sizeof buf, 0x1234, g, 1, 0x07,
                                 (uint8_t)kVoiceSec, 0x01, 3072,
                                 "BFK", 3, proto::TTL_DEFAULT, true);
    if (n) enow::inject(buf, n);
    Serial.printf("bfake g=%u\n", (unsigned)g);
  } else if (!strcmp(line, "vfake")) {
    /* 没有第二台设备时验证"收到语音"的整条链路：
     * 造 1 秒 440Hz → μ-law → 调 onMessage(src=对端) →
     * 气泡出现、带 > 可播标记、ENTER 能放出来。
     * 自环（self 1）测不了语音：41 片会在接收队列里丢片，永远拼不齐。 */
    /* 复用 s_buf（录音/播放缓冲，空闲时 48KB），不要另开 8KB 静态数组——
     * 这块板子每一 KB 都要抠。正在放音时先拒绝，否则会改掉正在播的采样。 */
    if (!s_buf || M5.Speaker.isPlaying()) { Serial.println("vfake: 忙"); return; }
    uint8_t* body = (uint8_t*)s_buf;
    const size_t n = 8000;
    for (size_t i = 0; i < n; i++)
      body[codec::HDR + i] = codec::ulawEncode((int16_t)(sinf(i * 2.0f * 3.14159265f * 440.0f / 8000.0f) * 12000));
    const uint16_t durMs = 1000;
    body[0] = (uint8_t)(durMs & 0xFF);
    body[1] = (uint8_t)(durMs >> 8);
    body[2] = codec::CODEC_ULAW;
    body[3] = 0;
    onMessage(0xA1B2C3D4u, 0x1234, proto::K_VOICE, body, codec::HDR + n, nullptr);
    Serial.println("vfake: 注入一条 1 秒语音");
  } else if (!strncmp(line, "tmsg", 4)) {
    /* 提示条自检：给一段文本 + 6 秒有效期。
     * 为什么需要它：抓图要先发命令再收回 1~2 秒，之后还得再查一次 stat，
     * 而真实事件的提示只有 2.6 秒 —— 拿它断言「toast 有没有被画出来」
     * 会时过时不过（实测第一遍过、第二遍 0px）。回归脚本不能有偶发红，
     * 所以把「事件设了 toast」（由 vfake + stat 验）和「页面把 toast 画出来」
     * （由本命令 + 抓图验）拆成两条各自确定的断言。 */
    toast(line[4] ? line + 5 : "TOAST", cfg::BLUE, 6000);
    Serial.printf("toast=%s\n", s_toast);
  } else if (!strcmp(line, "tclr")) {
    /* 手动收掉提示条：抓图用例之间不能留着一条 6 秒的浮层，
     * 否则后面测气泡/新消息条的像素断言会被上面那层盖住。 */
    s_toast[0] = 0;
    s_toastUntil = 0;
    s_dirty = true;
    Serial.println("toast cleared");
  } else if (!strcmp(line, "vplay")) {
    playLastVoice();
  } else if (!strncmp(line, "quick", 5)) {
    int i = atoi(line + 5);
    quickSend(i > 0 ? i - 1 : 0);
  } else if (!strncmp(line, "rec", 3)) {
    uint32_t sec = line[3] ? (uint32_t)atoi(line + 3) : 3;
    if (recSeconds(sec)) { analyze("录"); loudnessBoost(); }
  } else if (!strcmp(line, "play")) {
    playLast();
  } else if (!strncmp(line, "loop", 4)) {
    uint32_t sec = line[4] ? (uint32_t)atoi(line + 4) : 3;
    if (recSeconds(sec)) { analyze("录"); loudnessBoost(); playLast(); }
  } else if (!strncmp(line, "beep", 4)) {
    uint32_t ms = 2000;
    float hz = 1000;
    sscanf(line + 4, "%u %f", &ms, &hz);
    beep(hz, ms);
  } else if (!strncmp(line, "gain", 4)) {
    int v = atoi(line + 4);
    if (v < 1) v = 1;
    if (v > 255) v = 255;
    auto c = M5.Mic.config();
    c.magnification = (uint8_t)v;
    M5.Mic.end();
    M5.Mic.config(c);
    s_micOk = M5.Mic.begin();
    if (s_micOk) delay(1200);
    s_micDirty = false;
    Serial.printf("gain=%d\n", v);
  } else if (!strncmp(line, "vol", 3)) {
    int v = atoi(line + 3);
    if (v < 0) v = 0;
    if (v > 255) v = 255;
    s_vol = v;
    M5.Speaker.setVolume((uint8_t)s_vol);
    Serial.printf("vol=%d\n", s_vol);
  } else if (!strcmp(line, "last")) {
    analyze("last");
  } else if (!strcmp(line, "mic")) {
    auto c = M5.Mic.config();
    Serial.printf("mic %d run=%d gain=%d\n", (int)s_micOk, (int)M5.Mic.isRunning(),
                  (int)c.magnification);
  } else {
    Serial.printf("未知: %s\n", line);
  }
}

// ================================================================ setup / loop
void setup() {
  auto cfgM5 = M5.config();
  M5Cardputer.begin(cfgM5, true);

  /* 只在「库给的是竖屏」时才转。
   * M5GFX 0.3.0 的 board_M5CardputerADV 分支已经 `w=240; h=135; r=0`，
   * 也就是 begin() 出来就是 240×135 横屏。无条件 setRotation(1) 会把它
   * 再转一次 → 逻辑分辨率变成 135×240，240 宽的画面只剩左边 135 列，
   * 物理屏上就是「画面横躺着、只占一半」。CapLab / CapChat 都有这个判断，
   * 这版抄漏了。 */
  if (M5Cardputer.Display.height() > M5Cardputer.Display.width()) {
    M5Cardputer.Display.setRotation(1);
  }

  Serial.begin(115200);
  delay(500);
  Serial.println();
  Serial.flush();

  if (!ui::begin()) Serial.println("ui::begin 失败");

  /* 4 秒就够：语音条只用 3 秒（48KB PCM → 24KB μ-law），
   * 再往上要的每一秒都是 16KB 内部 RAM，而没有 PSRAM 可借。 */
  /* 语音缓冲就按 3 秒开（kVoiceSec），别再多给。
   * 原来开 4 秒是留余量，但上线后堆只剩 30KB，多出来的 16KB 白占着——
   * 这块板子没有 PSRAM，内部 RAM 每一 KB 都是从别人碗里抢的。
   * +4 是给消息头留的：PCM 从 s_buf+2（int16 索引）开始写。 */
  s_cap = (size_t)kRate * kVoiceSec + 4;
  s_buf = (int16_t*)malloc(s_cap * sizeof(int16_t));
  if (!s_buf) {
    s_cap = (size_t)kRate * 2;
    s_buf = (int16_t*)malloc(s_cap * sizeof(int16_t));
  }

  // 最后一条收到的语音（μ-law）。分配失败就只是没有语音功能，聊天照常。
  s_lastVoice = (uint8_t*)malloc(kUlawMax);
  if (!s_lastVoice) Serial.println("!! 语音缓冲分配失败，语音功能关闭");

  M5.Speaker.setVolume((uint8_t)s_vol);
  s_micOk = M5.Mic.begin();

  // 词库在 flash 0x500000（与 CapChat 共用），有就开中文
  bool imeOk = ime::begin();

  /* 开机即上线：这是个聊天盒，不是开发板。
   * 早先只能靠串口 `en` 开协议，真机上用户打完字按 ENTER 只会看到
   * 输入框清空 + 一句 "先开协议：en"，等于没法用。
   * 组号/信道从 NVS 读，没存过就用 427 / ch1。 */
  s_prefs.begin("captalk", false);
  {
    uint32_t g = s_prefs.getUInt("group", 427);
    uint32_t c = s_prefs.getUInt("chan", 1);
    s_group = (g >= 1 && g <= 9999) ? (uint16_t)g : 427;
    s_chan  = (c >= 1 && c <= 13) ? (uint8_t)c : 1;
    String nk = s_prefs.getString("nick", "");
    strncpy(s_nick, nk.c_str(), sizeof s_nick - 1);
    s_nick[sizeof s_nick - 1] = 0;
    s_snd = s_prefs.getUInt("snd", 1) != 0;
    /* 息屏秒数：0 = 永不熄屏；默认 30 秒。亮度 20~255 防 0 之外看不清。 */
    uint32_t slp = s_prefs.getUInt("slp", 30);
    s_sleepSec = (slp <= 600) ? (uint16_t)slp : 30;
    uint32_t bri = s_prefs.getUInt("bl", 200);
    s_bright = (uint8_t)((bri >= 20 && bri <= 255) ? bri : 200);
    /* 配对码。默认 0 = 明文直通，插上就能通，不需要先配对。 */
    s_cryptCode = s_prefs.getUInt("pass", 0) % 1000000u;
  }
  M5Cardputer.Display.setBrightness(s_bright);
  s_lastAct = millis();
  protoStart(s_group, s_chan);
  msgsLoad();          // 必须在 protoStart 之后：selfId 定了才认得自己的消息
  outLoad();           // 草稿在 msgs 之后：要把气泡重新挂上发件箱

  Serial.printf("CapTalk %s  ime=%d mem=%uKB\n", cfg::FW_VERSION, (int)imeOk,
                (unsigned)(esp_get_free_heap_size() / 1024));
  Serial.println("cmd: en/off / key / keys / in / send / big / voice / vplay / self / mbox / stat / ime");

  toast(imeOk ? "READY" : "READY 无词库", cfg::OK);
  drawAll();
}

/* 射频自恢复：ESP-NOW 偶尔会卡住（信道被别的东西长期占用、驱动异常），
 * 表现是 up=1 但每次发送都 txErr —— 界面看着"在线"，实际永远发不出去，
 * 甚至连对端 BEACON 都收不到。用户没法判断，只能拔电池。
 * 30 秒采样一次：失败暴涨且一直没对端 → 重开射频，最多连做 3 次
 * （避免对方真关机时无限重启）。 */
static void radioWatchdog(uint32_t now) {
  static uint32_t lastAt = 0, lastFail = 0;
  static int restarts = 0;
  if ((uint32_t)(now - lastAt) < 30000) return;
  auto e = enow::stats();
  const uint32_t fail = e.txFail + e.txErr;
  const uint32_t add  = fail - lastFail;
  lastFail = fail;
  lastAt   = now;

  if (add < 40) { restarts = 0; return; }       // 正常波动，别动
  if (s_peerAt && (uint32_t)(now - s_peerAt) < 60000) { restarts = 0; return; }
  if (restarts >= 3) return;                    // 连着重启都没用，先停手

  ++restarts;
  Serial.printf("radio 自恢复 #%d (fail+%u)\n", restarts, (unsigned)add);
  protoStart(s_group, s_chan);
}

void loop() {
  M5Cardputer.update();
  onKey();

  if (enow::up()) {
    enow::poll();
    if (!scanTick(millis())) {
      g_link.tick(millis());
      pumpOut(millis());
    }
    /* 两端配对码不一致：双方状态栏都显示"在线"，却一条都收不到。
     * 这是加密上线后最像"固件坏了"的现场，必须自己喊一声。 */
    {
      static uint32_t seenMismatch = 0;
      const uint32_t mm = g_link.stats().cryptMismatch;
      if (mm > seenMismatch) {
        seenMismatch = mm;
        if (mm <= 3 || (mm % 100) == 0) toast("配对码与对端不一致", cfg::WARN);
      }
    }
    if (!s_scanCh && (int32_t)(millis() - s_lastBeacon) > 5000) {
      s_lastBeacon = millis();
      sendBeacon();
    }
    if (!s_scanCh) radioWatchdog(millis());
  }

  /* 周期重绘只给"真的有东西要擦/要走"的场合：toast 会自己过期，
   * 到期那一下必须重画一次才能把它擦掉；录音/放音要推进度条。
   * 过去这里是**无条件** 600ms 一次 —— 聊天页空闲也在整屏重绘（canvas + 推屏），
   * 白白烧 CPU、还和"收包/按键"抢时间。 */
  static uint32_t s_lastDraw = 0;
  static bool s_wasToast = false;
  uint32_t now = millis();
  sleepTick(now);
  if (s_wasToast && !toastActive()) s_dirty = true;      // toast 刚过期：擦掉它
  s_wasToast = toastActive();
  const bool anim = toastActive() || M5.Speaker.isPlaying();
  bool need = s_dirty || (anim && (uint32_t)(now - s_lastDraw) > 600);
  if (need && (uint32_t)(now - s_lastDraw) > 100) {
    drawAll();
    s_lastDraw = now;
  }

  // 消息落盘：静默 10 秒才写，一次对话只写一次 NVS（见 msgsSave 注释）
  if (s_msgsDirty && (uint32_t)(now - s_lastMsgAt) > 10000) msgsSave();
  if (s_outDirty  && (uint32_t)(now - s_lastMsgAt) > 10000) outSave();

  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == '\r') continue;
    if (c == '\n') {
      s_cmd[s_clen] = 0;
      handle(s_cmd);
      s_clen = 0;
    } else if (s_clen < (int)sizeof(s_cmd) - 1) {
      s_cmd[s_clen++] = c;
    }
  }
  delay(3);
}
