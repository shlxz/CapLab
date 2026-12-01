// 射频 App：频谱扫描 + sub-GHz 采集/重放
//
// 两页并成一台：左页看频谱（有没有信号、在哪个频点），右页采集重放。
// 一屏一个概念，比 1.5.1 那种「菜单 → 频谱」「菜单 → 采集」少一次跳转。
//
// 关键约束：扫频和采集不能同时进行 —— 都要独占 CC1101，切页时必须先停另一件事。
#include <M5Cardputer.h>

#include "cfg.h"
#include "core/app.h"
#include "core/chrome.h"
#include "core/settings.h"
#include "i18n.h"
#include "legacy/capture.h"
#include "legacy/cc1101_cap.h"
#include "ui.h"

extern CapCC1101 rf;

namespace app_rf {

using core::AppId;

enum Tab : uint8_t { TAB_SCAN = 0, TAB_CAP = 1 };

static Tab      s_tab = TAB_SCAN;
static bool     s_loaded = false;

// ── 频谱 ────────────────────────────────────────────────
static constexpr int SCAN_CH = 32;
static int8_t   s_val[SCAN_CH];
static int8_t   s_peak[SCAN_CH];
static int8_t   s_top = -120;
static uint16_t s_idx = 0;
static bool     s_run = true;
static uint32_t s_sweepAt = 0;

// ── 采集 ────────────────────────────────────────────────
static uint32_t s_armedAt = 0;
static char     s_msg[40] = "";
static uint16_t s_msgCol = cfg::TEXT;
static uint32_t s_msgAt = 0;

static void say(const char* m, uint16_t col) {
    snprintf(s_msg, sizeof(s_msg), "%s", m);
    s_msgCol = col;
    s_msgAt = millis();
}

static void resetPeak() {
    for (int i = 0; i < SCAN_CH; ++i) s_peak[i] = -120;
    s_top = -120;
    s_idx = 0;
}

// 扫一个频点：改频 → 进 RX（自动校准）→ 等 MARCSTATE 回 0x0D → 取几次 RSSI 的最大值。
// 1.5.1 踩过的坑：停在 IDLE 读 RSSI 会得到恒定假值，必须先 SRX。
static void sweepStep() {
    const float span = 3.0f;   // ±1.5 MHz，够覆盖 433.92 附近的常见遥控器
    const float center = CapCC1101::bandOf(rf.band());
    const float f = center - span / 2 + (float)s_idx * span / (SCAN_CH - 1);

    rf.idle();
    rf.setFrequencyMHz(f);
    rf.strobe(CC_SRX);

    const uint32_t t0 = micros();
    while (rf.marcState() != 0x0D && (micros() - t0) < 4000) {}

    int8_t v = -120;
    for (int k = 0; k < 3; ++k) {
        delayMicroseconds(130);
        const int8_t s = rf.rssi();
        if (s > v) v = s;
    }

    s_val[s_idx] = v;
    if (v > s_peak[s_idx]) s_peak[s_idx] = v;
    if (v > s_top) s_top = v;
    s_idx = (uint16_t)((s_idx + 1) % SCAN_CH);
}

// 扫频时要独占芯片，采集必须停
static void stopCapture() {
    if (capture::armed()) {
        Serial.println("[rf] stopCapture");
        capture::disarm();
        capture::save();
    }
}

static void startCapture() {
    if (!rf.present()) {
        say(T(S_RF_NO_CAP), cfg::DANGER);
        return;
    }
    s_run = false;              // 停扫频，把芯片让给采集
    capture::clear();
    if (!capture::arm()) {      // 以前这里是 void，失败了界面上一点反应都没有
        say(T(S_RF_NO_CAP), cfg::DANGER);
        return;
    }
    s_armedAt = millis();
    say(T(S_RF_LISTEN), cfg::ACCENT);
}

// ── 绘制 ────────────────────────────────────────────────
// 两个页签做成段控件（一个圆角底槽 + 一枚滑动药丸），比下划线更像“当前模式”
static void drawTabs() {
    const int y = cfg::BODY_Y;
    const int h = 14;
    const char* names[2] = {T(S_TAB_SCAN), T(S_TAB_CAP)};
    int w[2];
    int total = 4;
    for (int i = 0; i < 2; ++i) {
        w[i] = ui::cnWidth(names[i]) + 16;
        total += w[i];
    }

    ui::canvas.fillRoundRect(6, y, total, h, h / 2, cfg::SURFACE);
    ui::canvas.drawRoundRect(6, y, total, h, h / 2, cfg::LINE);

    // 药丸必须占满整个 tab 高度：原来内缩 2 px 只剩 10 px，而 12 px 的字
    // 上下笔画落在药丸外面（深色 INK 画在深色底上），选中项看着就是一团糊字。
    int x = 6 + 2;
    for (int i = 0; i < 2; ++i) {
        const bool on = ((int)s_tab == i);
        if (on) ui::canvas.fillRoundRect(x, y, w[i], h, h / 2, cfg::ACCENT);
        ui::setFont(&fonts::efontCN_12);
        const int tw = ui::width(names[i]);
        ui::text(x + (w[i] - tw) / 2, y + 1, on ? cfg::INK : cfg::MUTED, names[i]);
        x += w[i];
    }

    // 右侧标频段：采集和扫频都受它影响，放这儿两个页都能看见。
    // 必须带单位 —— 早先只画 "433"，看着像个不明所以的数字。
    char b[12];
    snprintf(b, sizeof(b), "%sMHz", CapCC1101::bandName(rf.band()));
    ui::canvas.setFont(&fonts::efontCN_12);
    ui::textRight(234, y + 1, cfg::BLUE, b);
}

static void drawScan() {
    // 右边留 30 px 给刻度数字：之前把刻度画在柱子上面，静噪时柱子只有 2 px，
    // 数字和柱子直接叠在一起，看着像花了。
    const int x0 = 8, plotW = 196, labX = 234;
    const int topY = 48, baseY = 98;
    const int slot = plotW / SCAN_CH;      // 6
    const int barW = slot - 1;             // 5

    constexpr int topDBm = -40, botDBm = -100;
    auto yOf = [&](int dbm) -> int {
        if (dbm < botDBm) dbm = botDBm;
        if (dbm > topDBm) dbm = topDBm;
        return baseY - (dbm - botDBm) * (baseY - topY) / (topDBm - botDBm);
    };

    // 参考线三条，用最暗的 DIM，免得盖过柱子
    for (int dbm = -90; dbm <= -50; dbm += 20) {
        const int y = yOf(dbm);
        ui::canvas.drawFastHLine(x0, y, plotW, ui::shade(cfg::LINE, 80));
        ui::canvas.setFont(&fonts::Font0);
        ui::textfRight(labX, y - 3, cfg::DIM, "%d", dbm);
    }

    for (int i = 0; i < SCAN_CH; ++i) {
        const int x = x0 + i * slot;
        const int v = s_val[i];
        if (v <= -119) {
            ui::fill(x, baseY - 2, barW, 2, ui::shade(cfg::LINE, 70));
            continue;
        }
        const int by = yOf(v);
        int h = baseY - by;
        if (h < 3) h = 3;
        const uint16_t c = (v > -60) ? cfg::DANGER : (v > -80 ? cfg::WARN : cfg::ACCENT);

        // 柱体暗、柱顶亮：整根同色的话，静噪时满屏青绿分不出高低
        ui::fill(x, baseY - h, barW, h, ui::shade(c, 38));
        ui::fill(x, baseY - h, barW, 2, c);

        const int pk = s_peak[i];
        if (pk > botDBm + 1) {
            const int py = yOf(pk);
            if (py < baseY - h - 2) ui::fill(x, py, barW, 1, ui::shade(cfg::TEXT, 70));
        }
    }

    // 竖向网格：没有信号时整片是空的，看着像渲染失败；
    // 每 8 个通道一条极淡的线，至少能把「扫了 32 个点」表达出来
    for (int i = 8; i < SCAN_CH; i += 8) {
        ui::canvas.drawFastVLine(x0 + i * slot, topY, baseY - topY, ui::shade(cfg::LINE, 55));
    }

    ui::canvas.drawFastHLine(x0, baseY, plotW, cfg::LINE);

    // 扫频游标：一根细竖线比底部进度条更直观（能直接看出扫到哪个频点）
    if (s_run) {
        const int cx = x0 + s_idx * slot;
        ui::canvas.drawFastVLine(cx, topY, baseY - topY, ui::shade(cfg::TEXT, 45));
    }

    // 峰顶读数：放页签下面一行，不再贴在下划线上
    char buf[24];
    ui::canvas.setFont(&fonts::efontCN_12);
    ui::cn(8, 35, cfg::MUTED, T(S_PEAK));
    const int lw = ui::cnWidth(T(S_PEAK));
    snprintf(buf, sizeof(buf), "%d dBm", (int)s_top);
    ui::cn(8 + lw + 6, 35, s_top > -60 ? cfg::DANGER : cfg::TEXT, buf);

    if (!s_run) {
        ui::cnFit(160, 35, 74, cfg::WARN, T(S_PAUSED));
    }

    // 频率轴：中心 ±1.5 MHz，三个标签
    const float c = CapCC1101::bandOf(rf.band());
    char f1[10], f2[10];
    snprintf(f1, sizeof(f1), "%.2f", c - 1.5f);
    snprintf(f2, sizeof(f2), "%.2f", c + 1.5f);
    // 单位挂在右端数字后面（"435.42 MHz"），比孤立地摆在正中间好读
    char f3[20];
    snprintf(f3, sizeof(f3), "%s MHz", f2);
    ui::canvas.setFont(&fonts::Font0);
    ui::text(x0, baseY + 5, cfg::DIM, f1);
    ui::textRight(234, baseY + 5, cfg::DIM, f3);

    chrome::hint(i18n::S_HINT_RF_SCAN);
}

// 底部状态行：所有分支共用同一个位置。
//
// 原先只有「有数据」那一支画 s_msg，于是按下 ENTER 后 8 秒自动收工、
// 一帧都没收到时，页面悄悄退回「还没有采集 / 按 ENTER 开始采集」——
// 和按之前一模一样，看着就像「按了没反应」。现在守候、无数据、有数据
// 三种状态都会把结论写在同一行上。
static void drawStatusLine(int y, uint32_t holdMs = 6000) {
    if (!s_msg[0]) return;
    if ((uint32_t)(millis() - s_msgAt) > holdMs) return;
    ui::cnFit(10, y, 224, s_msgCol, s_msg);
}

static void drawCap() {
    if (!rf.present()) {
        ui::cn(10, 44, cfg::MUTED, T(S_RF_NO_CAP));
        ui::small(10, 64, cfg::DIM, "EXT 5/13/14/39/40");
        chrome::hint(i18n::S_HINT_APP);
        return;
    }

    const Decoded& d = capture::decoded();
    const bool armed = capture::armed();

    char buf[48];

    if (armed) {
        // 采集中：状态点 + 边沿数。边沿数是判断「到底有没有东西进来」的
        // 唯一硬指标，所以放到右上角固定位置，并且一直是 0 时给出原因提示。
        const uint16_t n = capture::liveEdges();
        // <5 个边沿当作毛刺：计数器也按 0 显示，否则右上角写「边沿 1」、
        // 下面又提示「还没收到边沿」，两句话自相矛盾。
        const uint16_t shown = (n < 5) ? 0 : n;
        ui::dot(11, 41, 3, cfg::ACCENT);
        ui::cn(19, 35, cfg::ACCENT, T(S_RF_LISTEN));
        // 打印的是 shown 而不是 n：<5 个边沿下面会写「还没收到边沿」，
        // 右上角再写着「边沿 1」就是自己打自己脸。
        snprintf(buf, sizeof(buf), "%s %u", T(S_RF_EDGES), (unsigned)shown);
        ui::cnFit(150, 35, 84, shown ? cfg::TEXT : cfg::DIM, buf);

        // ISR 缓冲不对外暴露（避免读到写一半的数组），所以画的是「边沿数随时间涨」
        // 的心跳条 —— 条纹在动就说明真有信号进来，一直不动就是没收到东西。
        const int x0 = 10, w = 220, h = 28;
        ui::panel(x0 - 2, 54, w + 4, h + 4, cfg::BG, cfg::LINE, 3);

        static uint16_t hist[36] = {0};
        static uint32_t histAt = 0;
        if (millis() - histAt > 60) {
            histAt = millis();
            for (int i = 0; i < 35; ++i) hist[i] = hist[i + 1];
            hist[35] = n;
        }
        for (int i = 0; i < 36; ++i) {
            const uint16_t v = hist[i] > 400 ? 400 : hist[i];
            const int bh = 3 + (int)((uint32_t)v * (h - 6) / 400);
            ui::fill(x0 + i * 6, 56 + h - bh, 4, bh, v > 20 ? cfg::ACCENT : ui::shade(cfg::ACCENT, 30));
        }

        // 守候 1.2 秒还是零边沿：直接把原因写在屏上，别让人对着空图猜
        const uint32_t held = millis() - s_armedAt;
        // 边沿数 < 5 基本是前端毛刺（真实遥控一帧约 67 个边沿）
        if (shown == 0 && held > 1200) {
            ui::cnFit(10, 92, 224, cfg::WARN, T(S_RF_NO_EDGE));
        } else {
            // 右上角已经是「边沿 N」，这里再写一遍同一个数没意义 ——
            // 换成缓冲占用：1400 段填满就会丢后面的码，值不值得继续等一眼可见。
            // 用 shown 不用 n：和右上角保持同一口径，否则一边 0 一边 1。
            snprintf(buf, sizeof(buf), "%s %u/%u", T(S_RF_SEGS), (unsigned)shown,
                     (unsigned)CAP_MAX_SEG);
            ui::cn(10, 92, cfg::MUTED, buf);
            snprintf(buf, sizeof(buf), T(S_RF_LEFT),
                     (unsigned)(8 - (held > 8000 ? 8000 : held) / 1000));
            ui::cnFit(96, 92, 138, cfg::DIM, buf);
        }

        chrome::hint(i18n::S_HINT_RF_ARMED);
        ui::drawToast(millis());
        return;
    }

    if (!capture::hasData()) {
        ui::cn(10, 46, cfg::MUTED, T(S_NO_CAPTURE));
        ui::small(10, 68, cfg::DIM, T(S_PRESS_CAPTURE));
        // 上一次采集的结论（没收到信号 / 已清空 / 没有 Cap）留在这里，
        // 不能因为「没采到数据」就不显示，否则用户拿不到任何反馈。
        drawStatusLine(92);
        chrome::hint(i18n::S_HINT_RF_CAP);
        ui::drawToast(millis());
        return;
    }

    // 解码出数值就用大字，解不出就显示原始波形统计
    if (d.ok) {
        ui::cn(10, 35, cfg::ACCENT, d.kind);
        snprintf(buf, sizeof(buf), "%.1f ms", capture::totalUs() / 1000.0f);
        ui::textRight(232, 35, cfg::MUTED, buf);

        // Font4（约 26 px）：24 bit 的十六进制在这里是主角，隔一米也看得清
        ui::setFont(&fonts::Font4);
        ui::text(10, 50, cfg::TEXT, d.text);

        snprintf(buf, sizeof(buf), "%s %u    %s %uus    %s %u", T(S_RF_BITS), (unsigned)d.bits,
                 T(S_RF_BASE), (unsigned)d.base_us, T(S_RF_REPS), (unsigned)d.repeats);
        ui::cnFit(10, 82, 220, cfg::MUTED, buf);
    } else {
        ui::cn(10, 35, cfg::WARN, T(S_RAW_WAVE));
        snprintf(buf, sizeof(buf), "%s %u", T(S_RF_SEGS), (unsigned)capture::data().n);
        ui::setFont(&fonts::Font4);
        ui::text(10, 50, cfg::TEXT, buf);
        snprintf(buf, sizeof(buf), "%s %uus", T(S_RF_BASE), (unsigned)capture::minUs());
        ui::cnFit(10, 82, 220, cfg::MUTED, buf);
    }

    if (capture::bufferFull()) ui::cn(10, 100, cfg::WARN, "BUFFER FULL");

    drawStatusLine(100);

    chrome::hint(i18n::S_HINT_RF_CAP);
    ui::drawToast(millis());
}

void enter() {
    if (!s_loaded) {
        s_loaded = true;
        capture::load();   // 上次掉电前的那一帧，进页面就能直接重放
    }
    if (s_tab == TAB_SCAN) {
        stopCapture();     // 从采集页切过来时把芯片让出来
        s_run = true;
        resetPeak();
    }
    s_msg[0] = 0;
}

void leave() {
    // 离开射频页必须停采集：中断还在跑会一直吃 CPU，回桌面也停不下来。
    // 已经采到东西就存一份，拔电也不会丢（和 1.5.1 的行为一致）。
    if (capture::armed()) {
        Serial.println("[rf] leave");
        capture::disarm();
        capture::save();
    }
    rf.idle();
    s_run = false;
}

void tick(uint32_t now) {
    if (core::nav::current() != AppId::RF) return;

    // 采集超时自动收工：按住不放会把中断喂满，8 秒已经能收好几帧重复码
    //
    // 这里必须用有符号差：主循环是在开头取 now，按键处理排在它后面，
    // startCapture() 里记的 s_armedAt 会比 now 还大几微秒。直接写
    // `now - s_armedAt > 8000` 会得到 0xFFFFFFFD 这样的回绕值，
    // 于是「刚按下 ENTER 就立刻超时收工」—— 表现就是按了完全没反应。
    if (capture::armed() && (int32_t)(now - s_armedAt) > 8000) {
        Serial.printf("[rf] tick timeout d=%u\n", (unsigned)(now - s_armedAt));
        capture::disarm();
        capture::save();
        say(capture::hasData() ? T(S_CAPTURE_DONE) : T(S_NO_SIG),
            capture::hasData() ? cfg::OK : cfg::WARN);
        return;
    }

    if (s_tab != TAB_SCAN || !s_run || !rf.present()) return;
    if (capture::armed()) return;

    // 每帧扫 4 个通道：32 通道 8 帧一轮，约 0.26 s，肉眼是连续扫动
    if (now - s_sweepAt < 12) return;
    s_sweepAt = now;
    for (int k = 0; k < 4; ++k) sweepStep();
}

void render(uint32_t now) {
    (void)now;
    char mid[20];
    snprintf(mid, sizeof(mid), "%.2fMHz", CapCC1101::bandOf(rf.band()));
    chrome::begin(AppId::RF, mid);
    drawTabs();
    if (s_tab == TAB_SCAN) drawScan();
    else drawCap();
}

bool key(const core::KeyEvent& ev) {
    switch (ev.type) {
        case core::KeyEvent::LEFT:
        case core::KeyEvent::RIGHT: {
            const Tab nt = (s_tab == TAB_SCAN) ? TAB_CAP : TAB_SCAN;
            s_tab = nt;
            if (nt == TAB_SCAN) {
                stopCapture();
                s_run = true;
                resetPeak();
            } else {
                s_run = false;
            }
            return true;
        }
        case core::KeyEvent::ENTER:
            if (s_tab == TAB_SCAN) {
                s_run = !s_run;
                say(s_run ? T(S_SCANNING) : T(S_PAUSED), s_run ? cfg::ACCENT : cfg::WARN);
            } else if (capture::armed()) {
                Serial.println("[rf] ENTER stop");
                capture::disarm();
                capture::save();
                say(capture::hasData() ? T(S_CAPTURE_DONE) : T(S_NO_SIG),
                    capture::hasData() ? cfg::OK : cfg::WARN);
            } else {
                startCapture();
            }
            return true;
        case core::KeyEvent::CHAR:
            // 1-4 切频段：和 1.5.1 一致，两个页都生效
            if (ev.ch >= '1' && ev.ch <= '4') {
                const uint8_t b = (uint8_t)(ev.ch - '1');
                if (b < BAND_COUNT) {
                    stopCapture();
                    core::settings().band = b;
                    core::saveSettings();
                    rf.setBand((CapBand)b);
                    resetPeak();
                    for (int i = 0; i < SCAN_CH; ++i) s_val[i] = -120;
                    s_run = (s_tab == TAB_SCAN);
                    say(CapCC1101::bandName((CapBand)b), cfg::ACCENT);
                }
                return true;
            }
            if (ev.isCharCI('c')) {
                if (s_tab == TAB_SCAN) {
                    resetPeak();
                    say(T(S_PEAK), cfg::MUTED);
                } else {
                    if (capture::armed()) { Serial.println("[rf] C disarm"); capture::disarm(); }
                    capture::clear();
                    say(T(S_CAP_CLEARED), cfg::OK);
                }
                return true;
            }
            if (ev.isCharCI('r') && s_tab == TAB_CAP) {
                if (!core::settings().tx) {
                    say(T(S_RF_NEED_TX), cfg::WARN);
                    return true;
                }
                if (capture::armed()) {
                    capture::disarm();
                    capture::save();
                }
                const bool ok = capture::replay(true);
                say(ok ? T(S_REPLAYED) : capture::replayHint(), ok ? cfg::OK : cfg::DANGER);
                return true;
            }
            return false;
        default:
            return false;
    }
}

// 串口回归用：射频页当前停在哪个 tab、频谱有没有在扫。
// 这两个状态是 static、跨进出保留的，测试脚本光看屏幕推不出来。
bool onCapTab() { return s_tab == TAB_CAP; }
bool scanning() { return s_run; }

}  // namespace app_rf
