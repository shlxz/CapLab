#include "ui.h"
#include "lcd.h"
#include "bsp.h"
#include <Arduino.h>
#include <Wire.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

namespace ui {

namespace {

char     s_toast[80];
uint16_t s_toastCol = cfg::ACCENT;
uint32_t s_toastUntil = 0;

int      s_bat = -1, s_batMv = -1;
uint32_t s_batAt = 0;

int utf8Len(unsigned char c) {
  if (c < 0x80) return 1;
  if ((c & 0xE0) == 0xC0) return 2;
  if ((c & 0xF0) == 0xE0) return 3;
  if ((c & 0xF8) == 0xF0) return 4;
  return 1;                       // 非法首字节当单字节吞掉，绝不越界
}

int takeChar(const char*& p, char* out) {
  const int n = utf8Len((unsigned char)*p);
  int avail = 0;
  for (int i = 0; i < n; ++i) {
    if (!p[i]) break;
    ++avail;
  }
  if (avail == 0) { out[0] = 0; return 0; }
  memcpy(out, p, avail);
  out[avail] = 0;
  p += avail;
  return avail;
}

void font() {
  screen.setFont(&lgfx::fonts::efontCN_12);
  screen.setTextDatum(lgfx::textdatum_t::top_left);
  screen.setTextWrap(false);
}

}  // namespace

bool begin() {
  /* 这里**不**初始化屏：屏由 main 里按 captalk 的顺序显式 screen.begin()。
   * 之前把 init 塞进这里，实测导致整机卡死（USB-JTAG 都不响应）——
   * 同一份 lcd.cpp 在 captalk 里活得好，差别只在调用时机，所以不再自创顺序。 */
  font();
  screen.fillScreen(cfg::BG);
  return true;
}

void frameBegin() { screen.startWrite(); }
void frameEnd()   { screen.endWrite(); }

void clear(uint16_t c) { screen.fillScreen(c); }

// ── 文字 ────────────────────────────────────────────────
// ★ 一次 drawString 画完整串，**不要逐字符画**。
//   逐字符版本（每个字一次 drawString + textWidth）在满屏气泡时一帧要 400~470ms：
//   主循环被压到 2 圈/秒，按键延迟半秒、录音断供（实测就是"按住只录到 0.16 秒"）。
//   换成整串一次绘制后一帧降到几十毫秒。唯一的代价是中英混排的字距由库自己排，
//   比手工逐字紧 1px——这个可以接受，慢半秒不行。
void cn(int x, int y, uint16_t col, const char* s) {
  if (!s || !*s) return;
  font();
  screen.setTextColor(col);
  screen.drawString(s, x, y);
}

int cnWidth(const char* s) {
  if (!s) return 0;
  font();
  return screen.textWidth(s);
}

void cnFit(int x, int y, int maxW, uint16_t col, const char* s) {
  if (!s || !*s) return;
  font();
  if (screen.textWidth(s) <= maxW) { cn(x, y, col, s); return; }
  // 从尾部按字符回退（不是按字节），留两个点
  char buf[80];
  size_t n = strlen(s);
  if (n >= sizeof buf - 2) {
    n = sizeof buf - 3;
    while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80) --n;
  }
  memcpy(buf, s, n);
  buf[n] = 0;
  while (n > 0) {
    --n;
    while (n > 0 && ((unsigned char)buf[n] & 0xC0) == 0x80) --n;
    buf[n] = 0;
    char probe[84];
    snprintf(probe, sizeof probe, "%s..", buf);
    if (screen.textWidth(probe) <= maxW) { cn(x, y, col, probe); return; }
  }
}

// ── 形状 ────────────────────────────────────────────────
void panel(int x, int y, int w, int h, uint16_t fillCol, uint16_t border, int radius) {
  screen.fillRoundRect(x, y, w, h, radius, fillCol);
  if (border != fillCol) screen.drawRoundRect(x, y, w, h, radius, border);
}

// ── 折行 ────────────────────────────────────────────────
int wrap(const char* s, int maxW, char (*out)[ROW_LEN], int maxRows) {
  if (!s || !out || maxRows <= 0) return 0;
  font();
  int total = 0;
  char line[ROW_LEN];
  int li = 0, lw = 0;
  const char* p = s;
  char ch[8];

  auto flush = [&]() {
    line[li] = 0;
    if (total < maxRows) strcpy(out[total], line);
    ++total;
    li = 0;
    lw = 0;
  };

  while (*p) {
    if (*p == '\r') { ++p; continue; }
    if (*p == '\n') { ++p; flush(); continue; }

    const char* save = p;
    const int n = takeChar(p, ch);
    if (n <= 0) break;
    const int w = screen.textWidth(ch);

    // 行缓冲放不下 or 宽度放不下：先收行，再把这一个字放到新行
    if ((li + n >= ROW_LEN - 1) || (lw + w > maxW && li > 0)) {
      flush();
      if (li + n >= ROW_LEN - 1) { p = save; continue; }   // 极小 maxW 防死循环
    }
    memcpy(line + li, ch, (size_t)n);
    li += n;
    lw += w;
    // 超过数组容量的行直接丢（只在 maxW 异常小时出现）
    if (li >= ROW_LEN - 1) { li = ROW_LEN - 2; }
  }
  if (li > 0 || total == 0) flush();
  return total;
}

int linesOf(const char* s, int maxW) {
  static char tmp[ROW_MAX][ROW_LEN];
  return wrap(s, maxW, tmp, ROW_MAX);
}

// ── 状态条 ──────────────────────────────────────────────
void statusBar(const char* idHex, const char* mid, bool online, int bat) {
  screen.fillRect(0, 0, cfg::W, cfg::STATUS_H, cfg::SURFACE);
  screen.drawFastHLine(0, cfg::STATUS_H - 1, cfg::W, cfg::LINE);

  cn(cfg::MARGIN, 4, online ? cfg::ACCENT : cfg::DIM, idHex ? idHex : "----");
  if (mid) cnFit(cfg::MARGIN + 46, 4, 96, online ? cfg::MUTED : cfg::WARN, mid);

  // 右侧电量：图标 + 百分比。读不到就画 "?"，不画假数字。
  const int bx = cfg::W - 26, by = 7;
  screen.drawRect(bx, by, 18, 9, cfg::DIM);
  screen.fillRect(bx + 18, by + 3, 2, 3, cfg::DIM);
  if (bat >= 0) {
    const int w = (bat * 16) / 100;
    if (w > 0) screen.fillRect(bx + 1, by + 1, w, 7, bat <= 15 ? cfg::DANGER : cfg::OK);
  }
  char tb[8];
  if (bat >= 0) snprintf(tb, sizeof tb, "%d", bat);
  else          snprintf(tb, sizeof tb, "?");
  cn(cfg::W - 26 - 26, 4, bat >= 0 && bat <= 15 ? cfg::DANGER : cfg::MUTED, tb);
}

// ── toast（浮在消息区顶部，不贴底）────────────────────────
// 贴底会正好盖住刚发出去的那条气泡（CapTalk 踩过）。
void toast(const char* msg, uint16_t col) {
  if (!msg) return;
  snprintf(s_toast, sizeof s_toast, "%s", msg);
  s_toastCol = col;
  // 中文按 3 字节算，80 字节够 26 个汉字；再长就没法看了
  s_toastUntil = millis() + (uint32_t)(2200 + strlen(s_toast) * 12);
}

bool toastActive() { return s_toastUntil && (int32_t)(millis() - s_toastUntil) < 0; }

void drawToast() {
  if (!toastActive() || !s_toast[0]) return;
  const int h = 24;
  const int y = cfg::BODY_Y;
  screen.fillRect(0, y, cfg::W, h, cfg::SURFACE2);
  screen.drawFastHLine(0, y + h - 1, cfg::W, s_toastCol);
  cnFit(cfg::MARGIN, y + 6, cfg::W - cfg::MARGIN * 2, s_toastCol, s_toast);
}

// ── 主题色 ──────────────────────────────────────────────
namespace {
uint16_t s_accent = cfg::ACCENT;
}

void     accent(uint16_t c) { s_accent = c; }
uint16_t accent()           { return s_accent; }

// ── 骨架：顶条 / 底条 / 列表行 ──────────────────────────
void hdr(const char* title, const char* right) {
  screen.fillRect(0, 0, cfg::W, cfg::STATUS_H, cfg::SURFACE);
  screen.drawFastHLine(0, cfg::STATUS_H - 1, cfg::W, cfg::LINE);
  cn(cfg::MARGIN, 5, s_accent, title);
  if (right && *right) {
    const int w = cnWidth(right);
    cnFit(cfg::W - cfg::MARGIN - (w < 150 ? w : 150), 5, 150, cfg::DIM, right);
  }
}

void ftr(const char* l1, const char* l2) {
  screen.fillRect(0, cfg::BAR_Y, cfg::W, cfg::BAR_H, cfg::SURFACE);
  screen.drawFastHLine(0, cfg::BAR_Y, cfg::W, cfg::LINE);
  if (l1) cnFit(cfg::MARGIN, cfg::BAR_Y + 7, cfg::W - cfg::MARGIN * 2, cfg::MUTED, l1);
  if (l2) cnFit(cfg::MARGIN, cfg::BAR_Y + 24, cfg::W - cfg::MARGIN * 2, cfg::DIM, l2);
}

void listRow(int y, int h, bool sel, const char* text, const char* right, bool dimTxt) {
  const int x = cfg::MARGIN;
  const int w = cfg::W - cfg::MARGIN * 2;
  if (sel) {
    panel(x, y, w, h, cfg::SURFACE2, s_accent, 5);
    screen.fillRect(x, y + 4, 3, h - 8, s_accent);   // 左侧竖条：焦点一眼可见
  }
  const uint16_t c = sel ? cfg::TEXT : (dimTxt ? cfg::DIM : cfg::MUTED);
  cnFit(x + 10, y + (h - 12) / 2, w - 24, c, text);
  if (right && *right) {
    const int rw = cnWidth(right);
    const int rx = x + w - 8 - rw;
    // 右值最多占一半宽度，别把左边的标题挤没
    if (rx > x + 60) cnFit(rx, y + (h - 12) / 2, rw, dimTxt ? cfg::DIM : cfg::MUTED, right);
  }
}

void bar(int x, int y, int w, int h, int pct, uint16_t fill) {
  panel(x, y, w, h, cfg::SURFACE2, cfg::LINE, 3);
  if (pct < 0) pct = 0;
  if (pct > 100) pct = 100;
  const int fw = (int)((int64_t)(w - 4) * pct / 100);
  if (fw > 0) screen.fillRect(x + 2, y + 2, fw, h - 4, fill);
}

void scroll(int x, int y, int h, int total, int first, int vis) {
  if (total <= vis || vis <= 0) return;
  screen.fillRect(x, y, 3, h, cfg::SURFACE2);
  int bh = h * vis / total;
  if (bh < 10) bh = 10;
  int by = y + (h - bh) * first / (total - vis);
  screen.fillRect(x, by, 3, bh, s_accent);
}

void modal(const char* title, const char* l1, const char* l2, const char* okTxt) {
  const int w = cfg::W - 32;
  const int h = 116;
  const int x = (cfg::W - w) / 2;
  const int y = (cfg::H - h) / 2 - 10;
  panel(x, y, w, h, cfg::SURFACE2, s_accent, 8);
  cnFit(x + 12, y + 10, w - 24, s_accent, title);
  screen.drawFastHLine(x + 12, y + 30, w - 24, cfg::LINE);
  if (l1) cnFit(x + 12, y + 40, w - 24, cfg::TEXT, l1);
  if (l2) cnFit(x + 12, y + 58, w - 24, cfg::MUTED, l2);
  if (okTxt) cnFit(x + 12, y + h - 26, w - 24, cfg::WARN, okTxt);
}

void tri(int x, int y, int dir, uint16_t col) {
  if (dir == 0) screen.fillTriangle(x, y + 5, x + 8, y + 5, x + 4, y, col);
  else          screen.fillTriangle(x, y, x + 8, y, x + 4, y + 5, col);
}

void dot(int cx, int cy, uint16_t col) {
  screen.fillCircle(cx, cy, 4, col);
}

void bigText(int x, int y, uint16_t col, const char* s) {
  if (!s || !*s) return;
  screen.setFont(&lgfx::fonts::Font6);
  screen.setTextDatum(lgfx::textdatum_t::top_left);
  screen.setTextColor(col);
  screen.drawString(s, x, y);
  font();                       // 用完立刻回到 efontCN_12，别把字体状态漏出去
}

int bigWidth(const char* s) {
  if (!s || !*s) return 0;
  screen.setFont(&lgfx::fonts::Font6);
  const int w = screen.textWidth(s);
  font();
  return w;
}

// ── 电量：CW2017 ────────────────────────────────────────
// 0x02/0x03 = VCELL（14bit 无符号，1 LSB = 312.5µV）
// 0x04/0x05 = SOC（16bit；高字节即整数百分比，实测 0..100）
int batteryMv() {
  const uint32_t now = millis();
  if (s_batMv >= 0 && (uint32_t)(now - s_batAt) < 15000) return s_batMv;

  Wire.beginTransmission(bsp::ADDR_CW2017);
  Wire.write((uint8_t)0x02);
  if (Wire.endTransmission(false) != 0) { s_batAt = now; return s_batMv; }
  if (Wire.requestFrom((uint8_t)bsp::ADDR_CW2017, (uint8_t)2) != 2) {
    s_batAt = now;
    return s_batMv;
  }
  const int hi = Wire.read(), lo = Wire.read();
  const uint32_t raw = (uint32_t)((hi << 8) | lo) & 0x3FFF;
  s_batMv = (int)((raw * 3125) / 10000);      // raw × 312.5µV → mV
  s_batAt = now;
  return s_batMv;
}

int battery() {
  const uint32_t now = millis();
  if (s_bat >= 0 && (uint32_t)(now - s_batAt) < 15000) return s_bat;

  Wire.beginTransmission(bsp::ADDR_CW2017);
  Wire.write((uint8_t)0x04);
  if (Wire.endTransmission(false) != 0) { s_batAt = now; return s_bat; }
  if (Wire.requestFrom((uint8_t)bsp::ADDR_CW2017, (uint8_t)2) != 2) {
    s_batAt = now;
    return s_bat;
  }
  const int hi = Wire.read();
  (void)Wire.read();
  int pct = hi;
  if (pct < 0) pct = 0;
  if (pct > 100) pct = 100;
  s_bat = pct;
  s_batAt = now;
  return s_bat;
}

}  // namespace ui
