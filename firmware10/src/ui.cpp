#include "ui.h"

#include <Arduino.h>
#include <M5Cardputer.h>
#include <stdio.h>
#include <string.h>

#include "cfg.h"

namespace ui {

// 时间戳必须是 uint32：uint16 在 millis() 跨过 65535（约 65 秒）后回绕，
// now - s_toastAt 立刻 > 2200 → 开机一分钟后所有 toast 一帧都不显示（踩过）。
static uint32_t s_toastAt = 0;
static char     s_toast[48] = {0};
static uint16_t s_toastCol = 0;
static uint32_t s_toastDraw = 0;   // 上次真正画到屏上的时刻（节流用）

void begin() {
    auto& d = M5Cardputer.Display;
    // Cardputer ADV 的屏在库默认 rotation 下**本身就是 240x135 横屏**（panel 物理 240x135）。
    // 无条件 setRotation(1) 会把画面再转 90°，变成竖着的一长条 —— CloudTerm 用的是
    // 「只有 height>width 时才转」的条件写法，照抄它。
    if (d.height() > d.width()) d.setRotation(1);
    d.fillScreen(cfg::BG);
    d.setTextDatum(top_left);
    d.setFont(&fonts::Font0);
}

// 电量：**必须缓存**。M5.Power 走 I2C（PMIC），和 TCA8418 键盘、BMI270 同一条总线；
// 250ms 重绘一次的状态条会一秒读四次，偶发争用能把主循环卡死几秒（CapChat 踩过）。
int battery() {
    static uint32_t at = 0;
    static int      lv = -1;
    const uint32_t  now = millis();
    if (lv < 0 || (int32_t)(now - at) > 15000) {
        at = now;
        const int v = M5.Power.getBatteryLevel();
        if (v >= 0) lv = (v > 100) ? 100 : v;   // 读失败保留旧值，别显示 0%
    }
    return lv < 0 ? 0 : lv;
}

// ── 状态条 240x12 ───────────────────────────────────────
void statusBar(const Status& st) {
    auto& d = M5Cardputer.Display;
    d.fillRect(0, 0, cfg::W, cfg::STATUS_H, cfg::SURFACE);
    d.drawFastHLine(0, cfg::STATUS_H - 1, cfg::W, cfg::LINE);
    d.setFont(&fonts::Font0);
    d.setTextDatum(top_left);

    // 左：连接状态点。颜色就是状态，不用另写字。
    const uint16_t lc = st.link >= 2 ? cfg::OK : (st.link == 1 ? cfg::WARN : cfg::DANGER);
    d.fillRect(3, 4, 4, 4, lc);
    int x = 10;

    char b[24];
    if (st.latMs >= 0) snprintf(b, sizeof(b), "%dms", st.latMs);
    else              snprintf(b, sizeof(b), "--");
    d.setTextColor(st.link >= 2 ? cfg::TEXT : cfg::DIM, cfg::SURFACE);
    d.drawString(b, x, 2);
    x += 30;

    snprintf(b, sizeof(b), "%df", st.fps);
    d.setTextColor(cfg::MUTED, cfg::SURFACE);
    d.drawString(b, x, 2);
    x += 22;

    snprintf(b, sizeof(b), "1:%d", st.zoom > 1 ? st.zoom : 1);
    d.drawString(b, x, 2);

    // 中右：桌面小地图 —— 外框是整块桌面，实心块是当前视口。
    // 240x100 只占桌面的几十分之一，这个小图是唯一能知道"我在哪"的东西。
    if (st.sw > 0 && st.sh > 0) {
        const int mw = 44, mh = 8, mx = 128, my = 2;
        d.drawRect(mx, my, mw, mh, cfg::DIM);
        int bw = (int)((int64_t)cfg::VIEW_W * st.zoom * mw / st.sw);
        int bh = (int)((int64_t)cfg::VIEW_H * st.zoom * mh / st.sh);
        if (bw < 2) bw = 2;
        if (bh < 2) bh = 2;
        int bx = mx + (int)((int64_t)st.vx * mw / st.sw);
        int by = my + (int)((int64_t)st.vy * mh / st.sh);
        if (bx + bw > mx + mw) bx = mx + mw - bw;
        if (by + bh > my + mh) by = my + mh - bh;
        if (bx < mx) bx = mx;
        if (by < my) by = my;
        d.fillRect(bx, by, bw, bh, cfg::ACCENT);
    }

    // 右：电量百分比 + 电池外壳
    const int bat = battery();
    snprintf(b, sizeof(b), "%d%%", bat);
    const uint16_t bc = bat > 50 ? cfg::OK : (bat > 20 ? cfg::WARN : cfg::DANGER);
    const int bw2 = (int)strlen(b) * 6;
    int rx = cfg::W - 4 - bw2;
    d.setTextColor(bc, cfg::SURFACE);
    d.drawString(b, rx, 2);
    rx -= 16;
    d.drawRect(rx, 3, 13, 7, cfg::DIM);
    d.fillRect(rx + 13, 5, 2, 3, cfg::DIM);
    int fw = (11 * bat) / 100;
    if (fw < 1) fw = 1;
    if (fw > 11) fw = 11;
    d.fillRect(rx + 1, 4, fw, 5, bc);
}

// ── 软键条 240x23 ───────────────────────────────────────
void softKeys(const char* a, const char* b, const char* c) {
    auto& d = M5Cardputer.Display;
    d.fillRect(0, cfg::SOFT_Y, cfg::W, cfg::SOFT_H, cfg::SURFACE);
    d.drawFastHLine(0, cfg::SOFT_Y, cfg::W, cfg::LINE);
    d.setFont(&fonts::Font0);
    d.setTextDatum(middle_center);
    d.setTextColor(cfg::MUTED, cfg::SURFACE);
    const int cy = cfg::SOFT_Y + cfg::SOFT_H / 2 + 1;
    if (a) d.drawString(a, 44, cy);
    if (b) d.drawString(b, 120, cy);
    if (c) d.drawString(c, 196, cy);
    // 分隔竖线
    d.drawFastVLine(82, cfg::SOFT_Y + 4, cfg::SOFT_H - 8, cfg::LINE);
    d.drawFastVLine(158, cfg::SOFT_Y + 4, cfg::SOFT_H - 8, cfg::LINE);
    d.setTextDatum(top_left);
}

// ── toast：压在视口下沿的一行 ───────────────────────────
void toast(const char* msg, uint16_t col) {
    snprintf(s_toast, sizeof(s_toast), "%s", msg ? msg : "");
    s_toastCol = col;
    s_toastAt = millis();
}

void drawToast(uint32_t now) {
    if (!s_toast[0]) return;
    if ((uint32_t)(now - s_toastAt) > 2200) {
        s_toast[0] = 0;
        return;
    }
    // 主循环 2ms 一拍，不节流的话这 2.2 秒里会重绘 1000 次 240x15 的块
    // （SPI 白烧、像素视口下沿肉眼可见地闪）。
    if ((uint32_t)(now - s_toastDraw) < 40) return;
    s_toastDraw = now;
    auto& d = M5Cardputer.Display;
    const int y = cfg::VIEW_Y + cfg::VIEW_H - 15;
    d.fillRect(0, y, cfg::W, 15, cfg::INK);
    d.drawFastHLine(0, y, cfg::W, s_toastCol);
    d.setFont(&fonts::Font0);
    d.setTextColor(s_toastCol, cfg::INK);
    d.drawString(s_toast, 5, y + 4);
}

// ── 开机自检 ───────────────────────────────────────────
void splash(const char* ver, uint32_t freeHeap) {
    auto& d = M5Cardputer.Display;
    d.fillScreen(cfg::BG);
    d.setTextDatum(middle_center);
    d.setFont(&fonts::Font2);
    d.setTextColor(cfg::ACCENT, cfg::BG);
    d.drawString("MIRAGE", cfg::W / 2, 38);
    d.setFont(&fonts::Font0);
    d.setTextColor(cfg::MUTED, cfg::BG);
    d.drawString(ver, cfg::W / 2, 58);

    char b[40];
    snprintf(b, sizeof(b), "RAM %uK free", (unsigned)(freeHeap / 1024));
    d.drawString(b, cfg::W / 2, 78);
    snprintf(b, sizeof(b), "VIEW %dx%d PAL16", cfg::VIEW_W, cfg::VIEW_H);
    d.setTextColor(cfg::DIM, cfg::BG);
    d.drawString(b, cfg::W / 2, 92);
    d.setTextDatum(top_left);
}

}  // namespace ui
