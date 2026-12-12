#include "app.h"

#include <Arduino.h>
#include <M5Cardputer.h>
#include <stdio.h>
#include <string.h>

#include "cfg.h"
#include "net/relay.h"
#include "text/hzk.h"
#include <stdlib.h>

#include "text/i18n_gb.h"

namespace app {

static Mode     s_mode = HOME;
static int      s_sel = 0;                 // 列表/磁贴选中项
static int      s_top = 0;                 // 阅读页顶部行

// 一页正文：服务端发来的 GB2312 文本（已按 20 字折行）。上限两个：
// cfg::RX_MAX（单包）与这里的数组大小，改一个必须同时改另一个。
static char     s_text[24576];        // 24000B 正文 + 余量
static size_t   s_textLen = 0;
static int      s_rows = 0;
static uint16_t s_off[1400];         // 最多 1398 行（一屏 7 行）

static Mode     s_prev = HOME;          // 进入当前页之前在哪
static bool     s_wait = false;
static uint32_t s_waitAt = 0;
static char     s_hint[28] = {0};          // 顶部提示（GB2312）

static const int VTOP = cfg::VIEW_Y;
static const int VH   = cfg::VIEW_H;
static const int PER  = cfg::VIEW_H / hzk::LINE;   // 一屏 7 行

// ── 工具 ────────────────────────────────────────────────
static void hint(const char* gb) {
    strncpy(s_hint, gb ? gb : "", sizeof(s_hint) - 1);
    s_hint[sizeof(s_hint) - 1] = 0;
}

static int maxTop() { return s_rows > PER ? s_rows - PER : 0; }

// 把第 i 行拷成 C 串（截断到 60 字节，够 20 个汉字）
static int lineAt(int i, char* out, int cap) {
    if (cap <= 0) return 0;              // 不先挡这一下，cap=0 时 m<-1 不进循环但仍写 out[0]
    if (i < 0 || i >= s_rows) return 0;
    const char* p = s_text + s_off[i];
    int m = 0;
    while (p[m] && p[m] != '\n' && m < cap - 1) { out[m] = p[m]; ++m; }
    out[m] = 0;
    return m;
}

static bool lineIsDir(int i) {
    char b[80];
    const int m = lineAt(i, b, sizeof(b));
    return m > 1 && b[m - 1] == '/';
}

// 目录列表的 0 行是 cwd 标题（"[XLZ]"），**不是** entries[0] —— 服务端的 entries 从行 1 开始。
// 少减这一下，进目录会 всегда 跳到隔壁那个（踩过）。
static int lineIndex(int i) { return i - 1; }

// ── 接收 ────────────────────────────────────────────────
static void onText(int rows, const char* t, size_t n, void*) {
    size_t k = (n < sizeof(s_text) - 1) ? n : sizeof(s_text) - 1;
    memcpy(s_text, t, k);
    s_text[k] = 0;
    s_textLen = k;

    s_rows = 0;
    s_off[0] = 0;
    for (size_t i = 0; i < k && s_rows < 1398; ++i)
        if (s_text[i] == '\n') s_off[++s_rows] = (uint16_t)(i + 1);

    // 行数按 '\n' 重算，服务端头里的 rows 只是个提示。两者对不上就是正文里混进了
    // 裸换行（或服务端切行有 bug）→ 之后列表行号与 entries 会整体偏移，
    // 选中第 k 行却打开第 k-1 个。至少留一条日志，不要静默。
    if (rows > 0 && rows != s_rows)
        Serial.printf("TEXT rows mismatch: hdr=%d nl=%d (检查正文裸换行)\n", rows, s_rows);

    s_wait = false;
    s_top = 0;
    if (s_mode == READ || s_mode == WINLIST || s_mode == FILELIST) {
        if (s_mode != READ) s_sel = 0;
    }
    // 以前这里有一条「只有一行且内容恰好是 PIX/HOME 就切模式」的捷径。
    // 它是个陷阱：打开一个正文只有 "PIX" 的 txt 会让设备自己切进像素页，
    // 而服务端的 pix_on 还是 False（只由命令改）→ 屏上是旧列表、按键却打到云端。
    // 服务端的 HOME 本来就故意不回 TEXT，脚本注入有 `ui pix` / `ui home`，不需要它。
    draw();
}

// ── 绘制 ────────────────────────────────────────────────
static void clearView() {
    M5Cardputer.Display.fillRect(0, VTOP, cfg::W, VH, cfg::BG);
}

static void drawHome() {
    auto& d = M5Cardputer.Display;
    clearView();
    static const char* NAMES[4] = {T_WIN, T_FILE, T_TERM, T_ZOOM};
    const int cw = 116, ch = 42;
    for (int i = 0; i < 4; ++i) {
        const int x = 4 + (i % 2) * 120;
        const int y = VTOP + 4 + (i / 2) * 46;
        const bool sel = (i == s_sel);
        d.fillRect(x, y, cw, ch, sel ? cfg::SURFACE : cfg::BG);
        if (sel) d.drawRect(x, y, cw, ch, cfg::OK);
        d.fillRect(x + 4, y + 4, 3, ch - 8, sel ? cfg::OK : cfg::LINE);
        hzk::draw(x + 12, y + 8, NAMES[i], sel ? cfg::TEXT : cfg::DIM, sel ? cfg::SURFACE : cfg::BG, cw - 16);
    }
}

static void drawList() {
    clearView();
    auto& d = M5Cardputer.Display;
    int first = 0;
    if (s_sel >= PER) first = s_sel - PER + 1;
    char b[80];
    for (int i = 0; i < PER; ++i) {
        const int li = first + i;
        if (li >= s_rows) break;
        const int y = VTOP + i * hzk::LINE;
        const bool sel = (li == s_sel && s_mode != READ);
        const uint16_t bg = sel ? cfg::SURFACE : cfg::BG;
        if (sel) d.fillRect(0, y, cfg::W, hzk::LINE, bg);
        lineAt(li, b, sizeof(b));
        // x 从 0 起、maxW 给满宽：正好 20 格。原来 x=2 + maxW=W-4 只放得下 19 格，
        // 第 20 个字符（fit 的省略号）会折到下一行擦掉下一项首字。
        hzk::draw(0, y, b, sel ? cfg::TEXT : cfg::DIM, bg, cfg::W);
    }
}

static void drawRead() {
    clearView();
    auto& d = M5Cardputer.Display;
    char b[80];
    for (int i = 0; i < PER; ++i) {
        const int li = s_top + i;
        if (li >= s_rows) break;
        lineAt(li, b, sizeof(b));
        hzk::draw(0, VTOP + i * hzk::LINE, b, cfg::TEXT, cfg::BG, cfg::W);
    }
    // 右侧滚动条：一共 s_rows 行，当前窗口在 s_top 处
    if (s_rows > PER) {
        const int trackY = VTOP + 1, trackH = VH - 2;
        const int barH = trackH * PER / s_rows;
        const int barY = trackY + (trackH - barH) * s_top / maxTop();
        d.fillRect(cfg::W - 2, trackY, 2, trackH, cfg::BG);
        d.fillRect(cfg::W - 2, barY, 2, barH, cfg::DIM);
    }
}

static void drawWait() {
    clearView();
    auto& d = M5Cardputer.Display;
    d.setTextColor(cfg::DIM, cfg::BG);
    d.setTextDatum(middle_center);
    d.drawString("...", cfg::W / 2, VTOP + VH / 2);
    d.setTextDatum(top_left);
    hzk::draw(0, VTOP + VH - hzk::LINE, s_hint[0] ? s_hint : T_LOAD, cfg::DIM, cfg::BG, cfg::W);
}

static void drawFooter() {
    auto& d = M5Cardputer.Display;
    d.fillRect(0, cfg::SOFT_Y, cfg::W, cfg::SOFT_H, cfg::SURFACE);
    d.drawFastHLine(0, cfg::SOFT_Y, cfg::W, cfg::LINE);
    const char* t = (s_mode == READ)      ? T_FOOT_READ
                  : (s_mode == HOME)      ? T_FOOT_HOME
                  :                          T_FOOT_LIST;
    hzk::draw(2, cfg::SOFT_Y + (cfg::SOFT_H - hzk::CELL) / 2, t, cfg::DIM, cfg::SURFACE, cfg::W);
}

void draw() {
    if (s_mode == PIXEL) return;
    if (s_wait) { drawWait(); drawFooter(); return; }
    switch (s_mode) {
        case HOME:     drawHome(); break;
        case WINLIST:
        case FILELIST: drawList(); break;
        case READ:     drawRead(); break;
        default: break;
    }
    drawFooter();
}

// ── 动作 ────────────────────────────────────────────────
static void request(const char* cmd, Mode m, const char* h) {
    if (m != s_mode) s_prev = s_mode;
    // 进文本页要先让云端停推像素帧 —— 否则每帧都会把这一页盖掉（踩过）
    if (m != PIXEL) relay::sendLine("HOME");
    s_wait = true;
    s_waitAt = millis();
    hint(h);
    s_mode = m;
    relay::sendLine(cmd);
    draw();
}

static void enterSelected() {
    if (s_mode == HOME) {
        switch (s_sel) {
            case 0: s_sel = 0; request("WIN", WINLIST, T_WIN); break;
            case 1: s_sel = 0; request("LS", FILELIST, T_FILE); break;
            case 2: s_sel = 0; request("PIX", PIXEL, T_TERM); break;
            default: request("PIX", PIXEL, T_ZOOM); break;
        }
        return;
    }
    if (s_mode == WINLIST) {
        char cmd[24];
        snprintf(cmd, sizeof(cmd), "TXT %d", s_sel);
        request(cmd, READ, T_LOAD);
        return;
    }
    if (s_mode == FILELIST) {
        if (s_sel <= 0) return;                    // 标题行不可进入
        char cmd[24];
        const int idx = lineIndex(s_sel);
        if (lineIsDir(s_sel)) {
            snprintf(cmd, sizeof(cmd), "CD %d", idx);
            request(cmd, FILELIST, T_FILE);
        } else {
            snprintf(cmd, sizeof(cmd), "CAT %d", idx);
            request(cmd, READ, T_LOAD);
        }
        return;
    }
}

static void goBack() {
    if (s_mode == READ) {
        // 阅读页从哪来就回哪去：窗口正文 → 窗口列表，文件正文 → 文件列表
        s_sel = 0;
        if (s_prev == FILELIST) request("LS", FILELIST, T_FILE);
        else                    request("WIN", WINLIST, T_WIN);
        return;
    }
    if (s_mode == WINLIST || s_mode == FILELIST) {
        s_mode = HOME;
        s_sel = 0;
        hint(T_HOME);
        draw();
        return;
    }
    if (s_mode == PIXEL) {
        s_mode = HOME;
        s_sel = 0;
        hint(T_HOME);
        relay::sendLine("HOME");   // 不回这一句，云端会继续全速抓屏（端上每帧都丢）
        draw();
    }
}

// ── 按键 ────────────────────────────────────────────────
bool onKey(char c, bool fn, bool del, bool enter, bool tab) {
    (void)tab;
    if (s_mode == PIXEL) {
        // fn+del 是像素模式下唯一的端上退出口。以前这里直接 return false，
        // 结果进了像素页只能靠串口 `ui home` 回来 —— 真机上根本出不去。
        if (fn && del) { goBack(); return true; }
        return false;      // 其余全交主程序（平移/缩放/打字）
    }

    if (enter) { if (!s_wait) enterSelected(); return true; }
    if (del)   { goBack(); return true; }

    // HOME 是固定 2x2 磁贴，边界是 4 —— **不能拿 s_rows 当上限**：
    // 冷启动 s_rows=0 会一个都动不了，读过长文又会让 s_sel 跑到 133 去。
    const int listMax = (s_rows > 0) ? s_rows - 1 : 0;
    switch (c) {
        case ';':                                   // 上
            if (s_mode == READ) { if (s_top > 0) { --s_top; draw(); } }
            else if (s_mode == HOME) { if (s_sel >= 2) { s_sel -= 2; draw(); } }
            else if (s_sel > 0) { --s_sel; draw(); }
            return true;
        case '.':                                   // 下
            if (s_mode == READ) { if (s_top < maxTop()) { ++s_top; draw(); } }
            else if (s_mode == HOME) { if (s_sel + 2 < 4) { s_sel += 2; draw(); } }
            else if (s_sel < listMax) { ++s_sel; draw(); }
            return true;
        case ',':                                   // 左 / 上一页
            if (s_mode == READ) { s_top = s_top > PER ? s_top - PER : 0; draw(); }
            else if (s_sel > 0) { --s_sel; draw(); }
            return true;
        case '/':                                   // 右 / 下一页
            if (s_mode == READ) { s_top = s_top + PER < maxTop() ? s_top + PER : maxTop(); draw(); }
            else if (s_mode == HOME) { if (s_sel < 3) { ++s_sel; draw(); } }
            else if (s_sel < listMax) { ++s_sel; draw(); }
            return true;
        default:
            return true;                            // 桌面壳里其它键吞掉，别打到云端
    }
}

// ── 生命周期 ────────────────────────────────────────────
void begin() {
    relay::onText(onText, nullptr);
    s_mode = HOME;
    s_sel = 0;
    hint(T_HOME);
    draw();
}

void loop(uint32_t now) {
    if (s_wait && (int32_t)(now - s_waitAt) > 4000) {   // 请求超时，别让屏一直挂着
        s_wait = false;
        hint(T_EMPTY);
        draw();
    }
}

// 串口注入：屏是只写不读，键盘也没法自动化，所以留一条命令行入口做验收。
void command(const char* c) {
    if (!strncmp(c, "win", 3))  { request("WIN", WINLIST, T_WIN); return; }
    if (!strncmp(c, "ls", 2))   { request("LS", FILELIST, T_FILE); return; }
    if (!strncmp(c, "home", 4)) {
        relay::sendLine("HOME");
        s_mode = HOME; s_sel = 0; hint(T_HOME); draw(); return;
    }
    if (!strncmp(c, "pix", 3))  { request("PIX", PIXEL, T_ZOOM); return; }
    if (!strncmp(c, "txt ", 4)) {
        char b[24]; snprintf(b, sizeof(b), "TXT %d", atoi(c + 4));
        s_sel = atoi(c + 4) < s_rows ? atoi(c + 4) : 0;
        request(b, READ, T_LOAD); return;
    }
    if (!strncmp(c, "cat ", 4)) {
        char b[24]; snprintf(b, sizeof(b), "CAT %d", atoi(c + 4));
        request(b, READ, T_LOAD); return;
    }
    if (!strncmp(c, "cd ", 3)) {
        char b[24]; snprintf(b, sizeof(b), "CD %d", atoi(c + 3));
        request(b, FILELIST, T_FILE); return;
    }
    if (!strncmp(c, "sel ", 4)) { s_sel = atoi(c + 4); draw(); return; }
    if (!strncmp(c, "top ", 4)) { s_top = atoi(c + 4); if (s_top > maxTop()) s_top = maxTop(); draw(); return; }
    if (!strncmp(c, "dump", 4)) {
        Serial.printf("APP mode=%d rows=%d top=%d len=%u\n", (int)s_mode, s_rows, s_top,
                      (unsigned)s_textLen);
        for (int i = 0; i < s_rows && i < 40; ++i) {
            char b[80]; lineAt(i, b, sizeof(b));
            Serial.printf("  %02d: %s\n", i, b);   // 原样 GB2312 字节，验收脚本自己解
        }
        return;
    }
}

Mode mode() { return s_mode; }
void setMode(Mode m) { s_mode = m; }
const char* modeName() { return "app"; }

}  // namespace app
