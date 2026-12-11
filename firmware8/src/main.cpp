// BookReader Passport —— 把内嵌的书按章读出来
//
// 设计取舍（都是为了 400KB SRAM 无 PSRAM 的 C3）：
//   · 正文按章压缩存 flash（book_data.cpp，逐章 raw deflate）
//   · 进章时**整章解压到一块 24KB 静态缓冲**，再在缓冲里折行
//   · 折行结果只存 (offset,len) 小数组（512 行 × 4B），翻页 O(1)
//   · 屏上没有离屏画布（240x320x16 = 150KB 拿不出来），直写屏 + 整帧包 startWrite
//
// 按键（三键共用 GPIO0 ADC）：
//   UP  / DOWN  翻页；在目录页是上下滚动
//   OK          打开/关闭目录
//   OK 长按     在目录页 = 跳到选中章；在正文页 = 回到本书开头
#include <Arduino.h>
#include <Preferences.h>
#include <Wire.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <string.h>

#include "bsp.h"
#include "btn.h"
#include "cfg.h"
#include "lcd.h"
#include "ui.h"
#include "book_data.h"
#include "esp32c3/rom/miniz.h"

namespace {

enum class View : uint8_t { PAGE, TOC };

// ── 章内折行结果 ───────────────────────────────────────────
struct Row {
  uint16_t off;   // 在 s_buf 里的起点
  uint16_t len;   // 字节数（不含 \n）
  uint8_t  para;  // 段首 = 1（用于首行缩进 / 段间距）
};

uint8_t  s_buf[cfg::CHAP_BUF];           // 当前章解压缓冲（必须是 32KB，见 cfg.h）
Row      s_rows[512];
uint16_t s_rowCount = 0;
uint16_t s_pageCount = 1;

int      s_ch = 0;                       // 当前章
int      s_page = 0;                     // 章内页
View     s_view = View::PAGE;
int      s_tocTop = 0;                   // 目录页滚动顶
bool     s_dirty = true;
bool     s_firstDrawn = false;
int      s_bat = -1;
uint32_t s_batAt = 0;

Preferences s_nvs;

void savePos();   // 定义在后面，这里先声明（gotoLauncher 要用）

// ═══════════════════════════════════════════════════════════
// 与 Passport Launcher 的约定（与 CapTalk 完全一致）
//
// Launcher 占 app0，我们占 ota_1。它的 NVS `plch/present=1` 表示"我在"。
//   · 起来后把 otadata 切回 ota_0（这样下次开机先进 Launcher，不是死在这本书里）
//   · 跑满 6 秒清掉 plch/try，等于告诉它"这版能用，别再回滚"
//   · 用户按"返回启动器"时再切回 ota_0 并重启
// 没装 Launcher（present != 1）时全都不做 —— 否则会把自己扔进一个空槽。
// ═══════════════════════════════════════════════════════════
bool     s_plLinked = false;
uint32_t s_plHealthyAt = 0;

bool launcherPresent() {
  Preferences p;
  p.begin("plch", true);
  const uint8_t v = p.getUChar("present", 0);
  p.end();
  return v == 1;
}

void launcherLink() {
  s_plLinked = true;
  s_plHealthyAt = millis() + 6000;
  const esp_partition_t* home = esp_partition_find_first(
      ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, nullptr);
  if (!home) return;
  if (esp_ota_get_running_partition() == home) return;
  if (esp_ota_set_boot_partition(home) == ESP_OK) Serial.println("otadata -> launcher");
}

void launcherTick(uint32_t nowMs) {
  if (!s_plLinked) return;
  if ((int32_t)(nowMs - s_plHealthyAt) < 0) return;
  s_plLinked = false;
  Preferences p;
  p.begin("plch", false);
  p.putUChar("try", 0);
  p.putUChar("bad", 0);
  p.end();
  Serial.println("launcher: healthy");
}

void gotoLauncher() {
  if (!launcherPresent()) { Serial.println("no launcher"); return; }
  const esp_partition_t* h = esp_partition_find_first(
      ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, nullptr);
  if (!h) { Serial.println("gotoLauncher: no ota_0"); return; }
  if (esp_ota_set_boot_partition(h) != ESP_OK) { Serial.println("gotoLauncher: fail"); return; }
  savePos();
  Serial.println("gotoLauncher: reboot");
  Serial.flush();
  delay(120);
  ESP.restart();
}

// ── 解压一章 ───────────────────────────────────────────────
/* ⚠ 解压必须放在**独立任务**里做，不能直接在 loopTask 里调。
 *
 * ROM 里的 `tinfl_decompress_mem_to_mem()` 内部在栈上放一个 `tinfl_decompressor`，
 * 那是 8.8KB 的结构（3 张 Huffman 表各 2.7KB + 码长表）。Arduino 的 loopTask 栈只有
 * 8192B —— 一次解压直接把栈踩穿，而症状极具误导性：
 *   setup 里解压"成功"、layout 正常、第一帧画得好好的，
 *   然后 `***ERROR*** A stack overflow in task loopTask has been detected.`，
 *   MEPC 指向 ROM 里的 SPI/GPIO 写，完全指不回解压那行。
 * 所以这里开一个 20KB 栈的临时任务专门解压，解完就删。
 * （别试图调大 loopTask —— CONFIG_ARDUINO_LOOP_STACK_SIZE 在预编译的 sdkconfig.h 里，
 *   用 build_flags 覆盖不掉。） */
struct UnpackJob {
  const uint8_t* src;
  uint32_t       srcLen;
  uint32_t       expect;
  volatile int32_t got;     // -1 = 失败；否则解压字节数
  volatile bool  done;
};

void unpackTask(void* arg) {
  UnpackJob* j = (UnpackJob*)arg;
  const size_t r = tinfl_decompress_mem_to_mem(
      s_buf, cfg::CHAP_BUF, j->src, j->srcLen,
      TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
  j->got = ((int32_t)r == (int32_t)j->expect) ? (int32_t)j->expect : -1;
  j->done = true;
  vTaskDelete(nullptr);
}

int32_t unpackInTask(const uint8_t* src, uint32_t srcLen, uint32_t expect) {
  UnpackJob j{src, srcLen, expect, -1, false};
  if (xTaskCreate(unpackTask, "unpack", 20480, &j, 5, nullptr) != pdPASS) {
    Serial.println("解压任务创建失败");
    return -1;
  }
  for (int i = 0; i < 400 && !j.done; i++) vTaskDelay(pdMS_TO_TICKS(10));  // 最多 4s
  if (!j.done) { Serial.println("解压超时"); return -1; }
  return j.got;
}

bool loadChapter(int idx) {
  if (idx < 0 || idx >= book::CH_COUNT) return false;
  const book::Chapter& c = book::CH[idx];
  if (c.rawLen > sizeof(s_buf)) {
    Serial.printf("chap %d rawLen=%u 超出缓冲 %u\n", idx, (unsigned)c.rawLen,
                  (unsigned)sizeof(s_buf));
    return false;
  }
  const int32_t got = unpackInTask(book::BLOB + c.dataOff, c.compLen, c.rawLen);
  if (got < 0) {
    Serial.printf("chap %d 解压失败 → want=%u\n", idx, (unsigned)c.rawLen);
    return false;
  }
  s_ch = idx;
  /* 这里**不能**清 s_page：setup 里 loadPos() 先读出上次的页码，再调 loadChapter()
   * 恢复正文，清掉就等于"进度只剩章、页码永远回到第 1 页"。页码归零由
   * gotoChapter / nextPage 这些真正换页的地方负责。 */
  return true;
}

// ── 折行：\n 分段，段内按像素宽度断行 ──────────────────────
// 12px 字体：ASCII 6px，其余按 12px（全角）。用固定宽度而不是 textWidth()：
// 后者每次要查字形宽度表，9.7KB 正文一次折行会拖到几百毫秒。
inline int charW(uint32_t cp) { return cp < 0x80 ? 6 : 12; }

// 从 p 起解一个 UTF-8 码点，返回消耗字节数
int utf8Next(const uint8_t* p, uint32_t& cp) {
  if (p[0] < 0x80) { cp = p[0]; return 1; }
  if ((p[0] & 0xE0) == 0xC0) { cp = ((p[0] & 0x1F) << 6) | (p[1] & 0x3F); return 2; }
  if ((p[0] & 0xF0) == 0xE0) {
    cp = ((p[0] & 0x0F) << 12) | ((p[1] & 0x3F) << 6) | (p[2] & 0x3F);
    return 3;
  }
  cp = ((p[0] & 0x07) << 18) | ((p[1] & 0x3F) << 12) | ((p[2] & 0x3F) << 6) | (p[3] & 0x3F);
  return 4;
}

void layout() {
  const uint32_t raw = book::CH[s_ch].rawLen;
  uint16_t n = 0;
  uint32_t i = 0;
  bool firstInPara = true;

  while (i < raw && n < (uint16_t)(sizeof(s_rows) / sizeof(s_rows[0]))) {
    // 找这一段的结束位置
    uint32_t end = i;
    while (end < raw && s_buf[end] != '\n') end++;

    // 空段（连续两个 \n）→ 半个行距的空白，用 len=0 标记
    if (end == i) {
      s_rows[n].off = 0;
      s_rows[n].len = 0;
      s_rows[n].para = 0;
      n++;
      i = end + 1;
      firstInPara = true;
      continue;
    }

    // 段内按宽度切行
    uint32_t p = i;
    while (p < end) {
      int w = 0;
      uint32_t q = p;
      // 首行缩进两个全角（在宽度预算里吃掉 24px）
      if (firstInPara) w = 24;
      while (q < end) {
        uint32_t cp;
        int adv = utf8Next(s_buf + q, cp);
        if (q + adv > end) break;
        if (w + charW(cp) > cfg::TEXT_W) break;
        w += charW(cp);
        q += adv;
      }
      if (q == p) break;   // 单字都放不下（不会发生，防死循环）
      if (n >= (uint16_t)(sizeof(s_rows) / sizeof(s_rows[0]))) break;
      s_rows[n].off = (uint16_t)p;
      s_rows[n].len = (uint16_t)(q - p);
      s_rows[n].para = firstInPara ? 1 : 0;
      n++;
      firstInPara = false;
      p = q;
    }
    i = end + 1;
    firstInPara = true;
  }
  s_rowCount = n;
  s_pageCount = (n + cfg::LINES_PER_PAGE - 1) / cfg::LINES_PER_PAGE;
  if (s_pageCount == 0) s_pageCount = 1;
}

// ── 进度持久化（NVS）──────────────────────────────────────
void savePos() {
  s_nvs.putInt("ch", s_ch);
  s_nvs.putInt("pg", s_page);
}

void loadPos() {
  s_ch = s_nvs.getInt("ch", 0);
  s_page = s_nvs.getInt("pg", 0);
  if (s_ch < 0 || s_ch >= book::CH_COUNT) s_ch = 0;
}

// ── 绘制 ───────────────────────────────────────────────────
void drawStatus() {
  screen.fillRect(0, 0, cfg::W, cfg::STATUS_H, cfg::SURFACE);
  screen.drawFastHLine(0, cfg::STATUS_H - 1, cfg::W, cfg::LINE);
  const char* t = book::TITLES + book::CH[s_ch].titleOff;
  char buf[48];
  snprintf(buf, sizeof buf, "%d/%d %s", s_ch + 1, book::CH_COUNT, t);
  ui::cnFit(cfg::MARGIN, 3, cfg::W - cfg::MARGIN * 2 - 30, cfg::ACCENT, buf);

  if (s_bat >= 0) {
    char b[8];
    snprintf(b, sizeof b, "%d", s_bat);
    ui::cn(cfg::W - 24, 3, s_bat <= 15 ? cfg::DANGER : cfg::MUTED, b);
  }
}

void drawFooter() {
  screen.fillRect(0, cfg::FOOT_Y, cfg::W, cfg::FOOT_H, cfg::SURFACE);
  screen.drawFastHLine(0, cfg::FOOT_Y, cfg::W, cfg::LINE);
  char b[32];
  snprintf(b, sizeof b, "第 %d/%d 页", s_page + 1, s_pageCount);
  ui::cn(cfg::MARGIN, cfg::FOOT_Y + 2, cfg::DIM, b);
  // 右侧细进度条
  const int bx = cfg::W - 68, by = cfg::FOOT_Y + 8, bw = 60;
  screen.fillRect(bx, by, bw, 3, cfg::LINE);
  int w = (int)((long)bw * (s_page + 1) / s_pageCount);
  if (w > 0) screen.fillRect(bx, by, w, 3, cfg::ACCENT);
}

void drawPage() {
  ui::frameBegin();
  screen.fillRect(0, cfg::BODY_Y, cfg::W, cfg::BODY_H, cfg::BG);
  drawStatus();

  const int lineH = cfg::LINE_H;
  const int start = s_page * cfg::LINES_PER_PAGE;
  int y = cfg::BODY_Y + 4;
  for (int k = 0; k < cfg::LINES_PER_PAGE; k++) {
    const int r = start + k;
    if (r >= s_rowCount) break;
    const Row& row = s_rows[r];
    if (row.len == 0) { y += lineH / 2; continue; }   // 段间空行
    char line[cfg::ROW_LEN + 4];
    int n = row.len < cfg::ROW_LEN ? row.len : cfg::ROW_LEN;
    memcpy(line, s_buf + row.off, n);
    line[n] = 0;
    ui::cn(cfg::MARGIN + (row.para ? 24 : 0), y, cfg::TEXT, line);
    y += lineH;
  }
  drawFooter();
  ui::frameEnd();
  s_dirty = false;
}

void drawToc() {
  ui::frameBegin();
  screen.fillRect(0, 0, cfg::W, cfg::H, cfg::BG);
  screen.fillRect(0, 0, cfg::W, cfg::STATUS_H, cfg::SURFACE);
  screen.drawFastHLine(0, cfg::STATUS_H - 1, cfg::W, cfg::LINE);
  char b[32];
  snprintf(b, sizeof b, "目录 %d 章", book::CH_COUNT);
  ui::cn(cfg::MARGIN, 3, cfg::ACCENT, b);

  const int rowH = 22;
  const int top = cfg::STATUS_H + 2;
  const int perPage = (cfg::H - top) / rowH;
  for (int i = 0; i < perPage; i++) {
    const int idx = s_tocTop + i;
    if (idx >= book::CH_COUNT) break;
    const int y = top + i * rowH;
    const bool cur = (idx == s_ch);
    if (cur) screen.fillRect(0, y, cfg::W, rowH, cfg::SURFACE2);
    char t[48];
    snprintf(t, sizeof t, "%s", book::TITLES + book::CH[idx].titleOff);
    ui::cnFit(cfg::MARGIN, y + 4, cfg::W - cfg::MARGIN * 2, cur ? cfg::ACCENT : cfg::TEXT, t);
  }
  screen.drawFastHLine(0, cfg::H - 16, cfg::W, cfg::LINE);
  ui::cn(cfg::MARGIN, cfg::H - 14, cfg::DIM, "短按跳转 · 长按回启动器");
  ui::frameEnd();
  s_dirty = false;
}

void render() { (s_view == View::PAGE) ? drawPage() : drawToc(); }

// ── 动作 ───────────────────────────────────────────────────
void gotoChapter(int idx) {
  if (idx < 0) idx = 0;
  if (idx >= book::CH_COUNT) idx = book::CH_COUNT - 1;
  if (idx != s_ch) {
    if (!loadChapter(idx)) return;
    layout();
  } else {
    s_page = 0;
  }
  s_view = View::PAGE;
  savePos();
  s_dirty = true;
}

void nextPage() {
  if (s_page + 1 < s_pageCount) {
    s_page++;
  } else if (s_ch + 1 < book::CH_COUNT) {
    if (!loadChapter(s_ch + 1)) return;
    layout();
    s_page = 0;
  } else {
    ui::toast("已经是最后一页", cfg::WARN);
    return;
  }
  savePos();
  s_dirty = true;
}

void prevPage() {
  if (s_page > 0) {
    s_page--;
  } else if (s_ch > 0) {
    if (!loadChapter(s_ch - 1)) return;
    layout();
    s_page = s_pageCount - 1;
  } else {
    ui::toast("已经是第一页", cfg::WARN);
    return;
  }
  savePos();
  s_dirty = true;
}

// ── 串口命令（屏只写不读，验收靠这里）────────────────────
//   stat        当前章/页/总页/章数
//   toc [n]     列出第 n 章起的标题
//   ch <n>      跳到第 n 章（1 基）
//   page <n>    跳到本章第 n 页（1 基）
//   home        切回 Launcher 并重启
void cmdStat() {
  Serial.printf("book v%s ch=%d/%d page=%d/%d rows=%d blob=%d launcher=%d\n",
                cfg::FW_VERSION, s_ch + 1, book::CH_COUNT, s_page + 1, s_pageCount,
                s_rowCount, book::BLOB_SIZE, launcherPresent() ? 1 : 0);
}

void pollSerial() {
  static char line[64];
  static int n = 0;
  while (Serial.available()) {
    const char c = (char)Serial.read();
    if (c == '\r') continue;
    if (c != '\n') {
      if (n < (int)sizeof(line) - 1) line[n++] = c;
      continue;
    }
    line[n] = 0;
    n = 0;
    if (!line[0]) continue;

    if (!strcmp(line, "stat")) {
      cmdStat();
    } else if (!strcmp(line, "reboot")) {
      savePos();
      Serial.println("reboot");
      Serial.flush();
      delay(100);
      ESP.restart();
    } else if (!strcmp(line, "home")) {
      gotoLauncher();
    } else if (!strcmp(line, "dump")) {
      const int start = s_page * cfg::LINES_PER_PAGE;
      for (int k = 0; k < cfg::LINES_PER_PAGE; k++) {
        const int r = start + k;
        if (r >= s_rowCount) break;
        const Row& row = s_rows[r];
        if (row.len == 0) { Serial.println("[空行]"); continue; }
        char t[cfg::ROW_LEN + 4];
        int len = row.len < cfg::ROW_LEN ? row.len : cfg::ROW_LEN;
        memcpy(t, s_buf + row.off, len);
        t[len] = 0;
        Serial.printf("%02d|%s\n", k, t);
      }
    } else if (!strcmp(line, "toc")) {
      for (int i = 0; i < book::CH_COUNT; i++)
        Serial.printf("%d %s\n", i + 1, book::TITLES + book::CH[i].titleOff);
    } else if (!strncmp(line, "ch ", 3)) {
      const int v = atoi(line + 3);
      if (v >= 1 && v <= book::CH_COUNT) {
        gotoChapter(v - 1);
        cmdStat();
      } else {
        Serial.println("ch 越界");
      }
    } else if (!strncmp(line, "page ", 5)) {
      const int v = atoi(line + 5);
      if (v >= 1 && v <= s_pageCount) {
        s_page = v - 1;
        savePos();
        s_dirty = true;
        cmdStat();
      } else {
        Serial.printf("page 越界（1..%d）\n", s_pageCount);
      }
    } else {
      Serial.printf("未知命令: %s\n", line);
    }
  }
}

}  // namespace

void setup() {
  Serial.begin(115200);
  delay(120);

  /* 必须在最前面：装了 Launcher 就把启动权交回它的 app0。
   * 否则每次开机都直接进这本书，用户永远回不到启动器菜单。 */
  if (launcherPresent()) launcherLink();

  if (!screen.begin()) {
    Serial.println("lcd 初始化失败");
  }
  screen.setBrightness(180);
  ui::begin();
  btn::begin();

  /* 电量计 CW2017 在 I2C 上。CapTalk 那边是 audio.cpp 顺手 begin 的，
   * 这里没有音频模块 —— 不自己 begin，15 秒后读电量就是一次未初始化总线访问。 */
  Wire.begin(bsp::I2C_SDA, bsp::I2C_SCL, 100000);

  s_nvs.begin("book", false);
  loadPos();

  Serial.printf("\n%s v%s 章数=%d 压缩块=%d 最长章=%d\n", cfg::FW_NAME, cfg::FW_VERSION,
                book::CH_COUNT, book::BLOB_SIZE, book::MAX_RAW);

  int wantPage = s_page;
  if (!loadChapter(s_ch)) { s_ch = 0; loadChapter(0); wantPage = 0; }
  layout();
  s_page = (wantPage >= 0 && wantPage < s_pageCount) ? wantPage : 0;
  s_dirty = true;
  Serial.printf("layout rows=%d pages=%d\n", s_rowCount, s_pageCount);
  Serial.println("setup done");
}

void loop() {
  pollSerial();

  btn::Ev e;
  while (btn::poll(e)) {
    if (s_view == View::TOC) {
      const int rowH = 22;
      const int perPage = (cfg::H - cfg::STATUS_H - 2) / rowH;
      if (e.kind == btn::PRESS || e.kind == btn::REPEAT) {
        if (e.id == btn::UP) {
          if (s_tocTop > 0) s_tocTop--;
          s_dirty = true;
        } else if (e.id == btn::DOWN) {
          if (s_tocTop + perPage < book::CH_COUNT) s_tocTop++;
          s_dirty = true;
        } else if (e.id == btn::OK && e.kind == btn::PRESS) {
          gotoChapter(s_tocTop);          // 目录页短按 OK = 跳到选中章并退出目录
        }
      } else if (e.kind == btn::LONG && e.id == btn::OK) {
        gotoLauncher();                   // 目录页长按 OK = 回启动器
      }
    } else {
      if (e.kind == btn::PRESS || e.kind == btn::REPEAT) {
        if (e.id == btn::UP) {
          prevPage();
        } else if (e.id == btn::DOWN) {
          nextPage();
        } else if (e.id == btn::OK && e.kind == btn::PRESS) {
          s_view = View::TOC;
          s_tocTop = s_ch > 4 ? s_ch - 4 : 0;
          s_dirty = true;
        }
      } else if (e.kind == btn::LONG && e.id == btn::OK) {
        gotoChapter(s_ch);                // 正文页长按 OK = 回到本章开头
      }
    }
  }

  const uint32_t now = millis();
  launcherTick(now);

  if (now - s_batAt > 15000) {
    s_batAt = now;
    const int b = ui::battery();
    if (b != s_bat) { s_bat = b; s_dirty = true; }
  }

  if (s_dirty) {
    render();
    if (!s_firstDrawn) {
      s_firstDrawn = true;
      Serial.printf("first frame ok  stack_free=%u\n",
                    (unsigned)uxTaskGetStackHighWaterMark(nullptr));
    }
  }
  ui::drawToast();
  delay(4);
}
