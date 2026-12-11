// Passport Launcher 2.0 —— AI Passport（ESP32-C3）上的启动器基底
//
// 定位：这不是"刷机时用的小工具"，而是这台设备的**门面**。
//   上电 → 启动屏（品牌 + 已装固件 + 倒计时）→ 无操作就启动固件
//   → 按任意键留在 Launcher：启动 / 固件管理 / 无线接收 / 设置 / 分区 / 关于
// 对标 M5Launcher 的那套骨架：顶条 + 列表 + 底条提示 + 确认框 + 进度条 + 设置项可调，
// 以及"没有 SD、没有 WiFi、只有三颗键"这个前提下能做到的全部等价物。
//
// 四条铁律（改代码前先看）：
//   1. 只写 ota_1。Launcher 自己住在 ota_0，**绝不擦自己的槽** —— 那是唯一能救命的地方。
//   2. 切槽前先记账（slot::markTrying），用户固件报到才清；连续三次没报到就停手。
//   3. 正在动 flash 的那几毫秒（fwbsrv::inFlash()）不画屏、不读 flash。
//   4. 屏初始化顺序照抄能跑的那份（delay(200) → screen.begin() → ui::begin()），
//      自创顺序实测会让整机连 USB 都不响应。
//
// 三颗键的语义（全项目统一）：
//   ▲/▼  移动；在"编辑态"里改值（长按连发）
//   ●    进入 / 确认；长按 = 取消（编辑态）或清计数
// 为了让这三条在无屏幕截图的情况下也能被验证，串口有一条 `key up|down|ok|long` 注入通道。

#include <Arduino.h>
#include <Preferences.h>
#include <Wire.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <stdio.h>
#include <string.h>

#include "apps.h"
#include "bsp.h"
#include "btn.h"
#include "cfg.h"
#include "fwbsrv.h"
#include "lcd.h"
#include "link/espnow_tp.h"
#include "settings.h"
#include "slot.h"
#include "ui.h"

// ── 页面 ───────────────────────────────────────────────
// 0/1/2 沿用老编号：验收脚本与 e2e 里看的是 `page=0`（菜单）与 `page=1`（接收），
// 不要为了"整齐"重排。
enum Page : uint8_t {
    P_MENU = 0,   // 首页（启动屏也画在这一页）
    P_RECV = 1,
    P_INFO = 2,   // 老的"系统信息"，现在挂在"关于"入口下（保留编号）
    P_FW   = 3,   // 固件管理
    P_SET  = 4,   // 设置
    P_PART = 5,   // 分区
    P_ABOUT = 6,  // 关于
};

enum Confirm : uint8_t { C_NONE = 0, C_UNINSTALL, C_FACTORY, C_REBOOT, C_STOPRECV };

static Page     s_page = P_MENU;
static Confirm  s_confirm = C_NONE;

static int      s_sel = 0;        // 当前页光标
static int      s_first = 0;      // 列表首行（滚动窗口）
static bool     s_edit = false;   // 设置项编辑态
static bool     s_splash = true;  // 首页 = 启动屏
static bool     s_noAuto = false; // 动过键就不再自动启动
static uint32_t s_bootAt = 0;     // 启动屏倒计时原点
static uint32_t s_keyAt = 0;      // 最后一次按键（熄屏用）
static uint32_t s_drawAt = 0;
static bool     s_dirty = true;
static bool     s_dimmed = false;

// 接收页的速率估算
static uint32_t s_rxPrev = 0, s_rxPrevAt = 0;
static uint32_t s_kbps = 0;

// ── 首页条目 ──────────────────────────────────────────
constexpr int HOME_N = 6;

static void fmtKB(char* b, size_t n, uint32_t bytes) {
    /* 0 = 未知。绝不能拿分区容量冒充镜像大小：
     * USB 直写进来的镜像（社区固件）没有 NVS 记录，报 "1.5 MB" 是错的。 */
    if (bytes == 0)                snprintf(b, n, "--");
    else if (bytes >= 1024u * 1024u) snprintf(b, n, "%.1f MB", (double)bytes / (1024.0 * 1024.0));
    else                        snprintf(b, n, "%lu KB", (unsigned long)((bytes + 1023) / 1024));
}

static const char* batStr(char* b, size_t n) {
    const int pct = ui::battery();
    if (pct < 0) snprintf(b, n, "--");
    else         snprintf(b, n, "%d%%", pct);
    return b;
}

static void themeApply() {
    switch (settings::get().themeIdx) {
        case 1:  ui::accent(cfg::BLUE); break;
        case 2:  ui::accent(cfg::WARN); break;
        case 3:  ui::accent(cfg::rgb(176, 140, 255)); break;
        default: ui::accent(cfg::ACCENT); break;
    }
}

// ══ 启动屏 ════════════════════════════════════════════
// partial = 只重画倒计时那一条（每 100ms 调一次，别整屏刷）
static void drawSplash(bool partial) {
    const apps::App in = apps::installed();
    const uint8_t bad = slot::bad();
    const uint32_t autoMs = settings::autoMs();
    const bool canAuto = in.valid && bad < cfg::MAX_BAD && !s_noAuto && autoMs > 0;

    if (!partial) {
        ui::frameBegin();
        ui::clear();

        const int tw = ui::bigWidth("PASSPORT");
        ui::bigText((cfg::W - tw) / 2, 44, ui::accent(), "PASSPORT");
        const char* sub = "LAUNCHER";
        ui::cn((cfg::W - ui::cnWidth(sub)) / 2, 78, cfg::MUTED, sub);

        char v[32];
        snprintf(v, sizeof v, "v%s", cfg::FW_VERSION);
        ui::cn((cfg::W - ui::cnWidth(v)) / 2, 96, cfg::DIM, v);

        screen.drawFastHLine(cfg::MARGIN, 118, cfg::W - cfg::MARGIN * 2, cfg::LINE);

        ui::cn(cfg::MARGIN, 130, cfg::MUTED, "已装固件");
        if (in.valid) {
            ui::cnFit(cfg::MARGIN, 148, cfg::W - cfg::MARGIN * 2, cfg::TEXT,
                      in.name[0] ? in.name : "(未命名镜像)");
            char meta[64];
            char kb[16];
            fmtKB(kb, sizeof kb, in.size);
            if (in.ver[0]) snprintf(meta, sizeof meta, "v%s  ·  %s", in.ver, kb);
            else           snprintf(meta, sizeof meta, "%s", kb);
            ui::cn(cfg::MARGIN, 164, ui::accent(), meta);
        } else {
            ui::cn(cfg::MARGIN, 148, cfg::WARN, "没有可启动的固件");
            ui::cn(cfg::MARGIN, 164, cfg::DIM, "用「无线接收」写一包进来");
        }

        if (bad) {
            char s[48];
            /* 文案不是「启动失败」：不认 launcherLink 的社区固件每次复位都回这里，
             * 这是设计行为（相当于试运行结束），不是故障。 */
            snprintf(s, sizeof s, "上次启动未确认 %u/%u", (unsigned)bad, (unsigned)cfg::MAX_BAD);
            ui::cn(cfg::MARGIN, 186, bad >= cfg::MAX_BAD ? cfg::DANGER : cfg::WARN, s);
        }

        ui::cn(cfg::MARGIN, 212, cfg::DIM, canAuto ? "正在倒计时…" : "停在启动屏");
        ui::ftr("按任意键进入 Launcher",
                canAuto ? nullptr : (in.valid ? "自动启动已关闭" : "无固件，等你刷"));
        ui::frameEnd();
    }

    // 倒计时条（连 partial 一起更新）
    {
        ui::frameBegin();
        const int bx = cfg::MARGIN, by = 232, bw = cfg::W - cfg::MARGIN * 2, bh = 10;
        int pct = 100;
        if (canAuto) {
            const uint32_t el = millis() - s_bootAt;
            pct = el >= autoMs ? 0 : (int)(100 - (uint64_t)el * 100 / autoMs);
        }
        ui::bar(bx, by, bw, bh, canAuto ? pct : 0, ui::accent());
        if (canAuto) {
            uint32_t left = autoMs > (millis() - s_bootAt) ? autoMs - (millis() - s_bootAt) : 0;
            char s[24];
            snprintf(s, sizeof s, "%lu s", (unsigned long)((left + 999) / 1000));
            ui::cnFit(bx, by + 16, bw, cfg::MUTED, s);
        }
        ui::frameEnd();
    }

    s_drawAt = millis();
    s_dirty = false;
}

// ══ 首页列表 ═════════════════════════════════════════
static void homeRow(int i, char* text, size_t tn, char* right, size_t rn, bool* dim) {
    const apps::App in = apps::installed();
    *dim = false;
    right[0] = 0;
    switch (i) {
        case 0:
            snprintf(text, tn, "启动固件");
            if (in.valid) {
                if (in.ver[0]) snprintf(right, rn, "v%s", in.ver);
                else           snprintf(right, rn, "就绪");
            } else { snprintf(right, rn, "未安装"); *dim = true; }
            break;
        case 1:
            snprintf(text, tn, "固件管理");
            if (in.valid) { char kb[16]; fmtKB(kb, sizeof kb, in.size); snprintf(right, rn, "%s", kb); }
            else *dim = true;
            break;
        case 2:
            snprintf(text, tn, "无线接收");
            snprintf(right, rn, "ch %u", (unsigned)settings::get().ch);
            break;
        case 3:
            snprintf(text, tn, "设置");
            snprintf(right, rn, "%u%%", (unsigned)((settings::bright() * 100 + 127) / 255));
            break;
        case 4: {
            snprintf(text, tn, "分区");
            apps::App tmp[4];
            snprintf(right, rn, "%d app", apps::list(tmp, 4));
            break;
        }
        default:
            snprintf(text, tn, "关于");
            snprintf(right, rn, "v%s", cfg::FW_VERSION);
            break;
    }
}

static void drawHome() {
    const apps::App in = apps::installed();
    char b[16];

    ui::frameBegin();
    ui::clear();
    ui::hdr("Launcher", batStr(b, sizeof b));

    // 已装固件卡片
    ui::panel(cfg::MARGIN, 28, cfg::W - cfg::MARGIN * 2, 66, cfg::SURFACE, cfg::LINE, 6);
    ui::cn(cfg::MARGIN + 8, 34, cfg::DIM, "已装固件");
    if (in.valid) {
        ui::cnFit(cfg::MARGIN + 8, 50, cfg::W - cfg::MARGIN * 2 - 16, cfg::TEXT,
                  in.name[0] ? in.name : "(未命名镜像)");
        char meta[48], kb[16];
        fmtKB(kb, sizeof kb, in.size);
        snprintf(meta, sizeof meta, "%s  ·  %s  ·  %s",
                 in.ver[0] ? in.ver : "v?", kb, in.p ? in.p->label : "-");
        ui::cnFit(cfg::MARGIN + 8, 68, cfg::W - cfg::MARGIN * 2 - 16, ui::accent(), meta);
    } else {
        ui::cn(cfg::MARGIN + 8, 54, cfg::WARN, "未安装");
        ui::cn(cfg::MARGIN + 8, 72, cfg::DIM, "用「无线接收」写入一包");
    }

    // 菜单
    const int y0 = 104, rh = 27;
    for (int i = 0; i < HOME_N; i++) {
        char t[32], r[24];
        bool dim = false;
        homeRow(i, t, sizeof t, r, sizeof r, &dim);
        ui::listRow(y0 + i * rh, rh - 1, i == s_sel, t, r, dim);
    }

    char l1[48];
    if (s_splash) l1[0] = 0;
    else snprintf(l1, sizeof l1, "▲▼ 选择    ● 确定");
    ui::ftr(l1, in.valid ? nullptr : "没有任何固件可以启动");
    ui::frameEnd();

    s_drawAt = millis();
    s_dirty = false;
}

// ══ 固件管理 ═════════════════════════════════════════
constexpr int FW_ACT_N = 3;
static const char* FW_ACT[FW_ACT_N] = {"启动固件", "卸载固件", "返回首页"};

static void drawFw() {
    const apps::App in = apps::installed();
    char b[16];

    ui::frameBegin();
    ui::clear();
    ui::hdr("固件管理", batStr(b, sizeof b));

    int y = 30;
    const char* k[] = {"名称", "版本", "大小", "状态", "槽位", "启动失败"};
    char v[6][44];
    snprintf(v[0], sizeof v[0], "%s", in.valid ? (in.name[0] ? in.name : "(未命名)") : "-");
    snprintf(v[1], sizeof v[1], "%s", in.ver[0] ? in.ver : "-");
    if (in.valid) { char kb[16]; fmtKB(kb, sizeof kb, in.size); snprintf(v[2], sizeof v[2], "%s", kb); }
    else          snprintf(v[2], sizeof v[2], "-");
    snprintf(v[3], sizeof v[3], "%s", in.valid ? "镜像有效" : "空槽");
    snprintf(v[4], sizeof v[4], "%s @0x%06X",
             in.p ? in.p->label : "?", in.p ? (unsigned)in.p->address : 0u);
    snprintf(v[5], sizeof v[5], "%u / %u", (unsigned)slot::bad(), (unsigned)cfg::MAX_BAD);

    for (int i = 0; i < 6; i++, y += 19) {
        ui::cn(cfg::MARGIN, y, cfg::DIM, k[i]);
        ui::cnFit(cfg::MARGIN + 68, y, cfg::W - cfg::MARGIN * 2 - 68,
                  i == 3 ? (in.valid ? cfg::OK : cfg::WARN) : cfg::TEXT, v[i]);
    }

    y += 6;
    screen.drawFastHLine(cfg::MARGIN, y - 4, cfg::W - cfg::MARGIN * 2, cfg::LINE);
    for (int i = 0; i < FW_ACT_N; i++) {
        const bool dim = (i == 0 && !in.valid) || (i == 1 && !in.valid);
        ui::listRow(y + i * 27, 26, i == s_sel, FW_ACT[i], nullptr, dim);
    }

    ui::ftr("▲▼ 选择    ● 执行", "卸载只擦镜像头，不动 Launcher");
    ui::frameEnd();
    s_drawAt = millis();
    s_dirty = false;
}

// ══ 设置 ═════════════════════════════════════════════
constexpr int SET_N = 8;
static const char* SET_TXT[SET_N] = {
    "亮度", "自动熄屏", "自动启动", "信道", "主题色", "清除失败计数", "恢复默认", "返回",
};

static void setRow(int i, char* right, size_t n) {
    const settings::Data& d = settings::get();
    right[0] = 0;
    switch (i) {
        case 0: snprintf(right, n, "%u%%", (unsigned)((settings::BRIGHT_STEPS[d.brightIdx] * 100 + 127) / 255)); break;
        case 1:
            if (!settings::DIM_STEPS[d.dimIdx]) snprintf(right, n, "关");
            else snprintf(right, n, "%u s", (unsigned)settings::DIM_STEPS[d.dimIdx]);
            break;
        case 2:
            if (!settings::AUTO_STEPS[d.autoIdx]) snprintf(right, n, "关");
            else snprintf(right, n, "%u s", (unsigned)settings::AUTO_STEPS[d.autoIdx]);
            break;
        case 3: snprintf(right, n, "ch %u", (unsigned)d.ch); break;
        case 4: snprintf(right, n, "%s", settings::themeName(d.themeIdx)); break;
        default: break;
    }
}

static void drawSet() {
    char b[16];
    ui::frameBegin();
    ui::clear();
    ui::hdr("设置", batStr(b, sizeof b));

    const int y0 = 30, rh = 28;
    for (int i = 0; i < SET_N; i++) {
        char r[24];
        setRow(i, r, sizeof r);
        const bool on = (i == s_sel);
        ui::listRow(y0 + i * rh, rh - 1, on, SET_TXT[i], r, false);
        // 编辑态：在右侧画一对小箭头，表示"现在改的是这一项"
        if (on && s_edit) {
            const int w = ui::cnWidth(r);
            const int x = cfg::W - cfg::MARGIN - 8 - w;
            ui::tri(x - 12, 22, 0, ui::accent());
            ui::tri(x - 12, 30, 1, ui::accent());
        }
    }

    if (s_edit) ui::ftr("▲▼ 改值（长按连发）", "● 完成");
    else        ui::ftr("▲▼ 选择    ● 进入 / 执行", "长按 ● 在信息页可清失败计数");
    ui::frameEnd();
    s_drawAt = millis();
    s_dirty = false;
}

// ══ 分区 ═════════════════════════════════════════════
static apps::Part s_parts[16];
static int        s_partN = 0;
static constexpr int PART_VIS = 8;

static void drawPart() {
    if (!s_partN) s_partN = apps::parts(s_parts, 16);
    char b[16];
    ui::frameBegin();
    ui::clear();
    ui::hdr("分区", batStr(b, sizeof b));

    const esp_partition_t* me = slot::self();
    const esp_partition_t* tg = slot::target();

    for (int i = 0; i < PART_VIS; i++) {
        const int idx = s_first + i;
        if (idx >= s_partN) break;
        const apps::Part& p = s_parts[idx];
        char t[32], r[24];
        snprintf(t, sizeof t, "%s", p.label);
        char kb[16];
        fmtKB(kb, sizeof kb, p.size);
        const bool isMe = me && strcmp(me->label, p.label) == 0;
        const bool isTg = tg && strcmp(tg->label, p.label) == 0;
        snprintf(r, sizeof r, "%s %s", kb, isMe ? "运行" : (isTg ? "目标" : ""));
        // 用 sel 表示"光标所在"，与其它页一致
        ui::listRow(30 + i * 29, 28, idx == s_sel, t, r, !(isMe || isTg));
    }
    ui::scroll(cfg::W - 6, 30, PART_VIS * 29, s_partN, s_first, PART_VIS);
    ui::ftr("▲▼ 滚动", "● 返回");
    ui::frameEnd();
    s_drawAt = millis();
    s_dirty = false;
}

// ══ 关于 ═════════════════════════════════════════════
static void drawAbout() {
    char bat[16];
    ui::frameBegin();
    ui::clear();
    ui::hdr("关于", batStr(bat, sizeof bat));

    const esp_partition_t* me = slot::self();
    const esp_partition_t* tg = slot::target();
    const apps::App in = apps::installed();

    struct KV { const char* k; char v[48]; uint16_t c; };
    char mv[16];
    KV rows[10];
    int n = 0;
    auto add = [&](const char* k, const char* v, uint16_t c) {
        rows[n].k = k;
        snprintf(rows[n].v, sizeof rows[n].v, "%s", v);
        rows[n].c = c;
        ++n;
    };

    add("固件", cfg::FW_NAME, cfg::TEXT);
    add("版本", cfg::FW_VERSION, ui::accent());
    add("构建", __DATE__ " " __TIME__, cfg::DIM);
    add("运行槽", me ? me->label : "?", cfg::TEXT);
    add("目标槽", tg ? tg->label : "?", cfg::TEXT);
    char s[48];
    snprintf(s, sizeof s, "%s @0x%06X", in.p ? in.p->label : "-", in.p ? (unsigned)in.p->address : 0u);
    add("固件槽", s, cfg::DIM);
    snprintf(s, sizeof s, "ch %u  %s", (unsigned)settings::get().ch, settings::themeName(settings::get().themeIdx));
    add("信道/主题", s, cfg::DIM);
    snprintf(s, sizeof s, "%lu KB", (unsigned long)(ESP.getFreeHeap() / 1024));
    add("空闲内存", s, cfg::DIM);
    snprintf(s, sizeof s, "%lu s", (unsigned long)(millis() / 1000));
    add("运行时长", s, cfg::DIM);
    if (ui::batteryMv() >= 0) snprintf(mv, sizeof mv, "%d mV", ui::batteryMv());
    else                     snprintf(mv, sizeof mv, "-");
    add("电池", mv, cfg::DIM);

    int y = 30;
    for (int i = 0; i < n; i++, y += 20) {
        ui::cn(cfg::MARGIN, y, cfg::DIM, rows[i].k);
        ui::cnFit(cfg::MARGIN + 72, y, cfg::W - cfg::MARGIN * 2 - 72, rows[i].c, rows[i].v);
    }
    ui::ftr("● 返回", "长按 ● 清除启动失败计数");
    ui::frameEnd();
    s_drawAt = millis();
    s_dirty = false;
}

// ══ 接收 ═════════════════════════════════════════════
static void drawRecv() {
    const uint32_t done = fwbsrv::rxDone();
    const uint32_t total = fwbsrv::rxTotal();
    const uint8_t  res = fwbsrv::lastResult();
    const int pct = total ? (int)((uint64_t)done * 100 / total) : 0;
    const char* nm = fwbsrv::rxName();
    char b[16];

    ui::frameBegin();
    ui::clear();
    ui::hdr("无线接收", batStr(b, sizeof b));

    if (res != fwbsrv::RS_NONE) {
        /* 终态页。这一屏是"到底成没成"的唯一答案，所以先说结论再补细节 ——
         * 校验失败时说"未切槽，旧固件照常启动"，用户才知道不用管它。 */
        const char* title = (res == fwbsrv::RS_VERIFIED)      ? "校验通过"
                          : (res == fwbsrv::RS_BADSHA)  ? "校验失败"
                          : (res == fwbsrv::RS_UNSAFE)  ? "拒绝安装"
                                                       : "已中断";
        const uint16_t tc = (res == fwbsrv::RS_VERIFIED) ? cfg::OK
                          : (res == fwbsrv::RS_BADSHA
                             || res == fwbsrv::RS_UNSAFE) ? cfg::DANGER : cfg::WARN;
        ui::panel(cfg::MARGIN, 34, cfg::W - cfg::MARGIN * 2, 92, cfg::SURFACE, cfg::LINE, 6);
        ui::cn(cfg::MARGIN + 10, 42, tc, title);
        if (res == fwbsrv::RS_VERIFIED) {
            ui::cn(cfg::MARGIN + 10, 64, cfg::TEXT, "已写入 ota_1 并切换启动槽");
            ui::cn(cfg::MARGIN + 10, 86, cfg::MUTED, "2 秒后自动重启进新固件");
            ui::cn(cfg::MARGIN + 10, 106, cfg::DIM, "SHA-256 读回校验一致");
        } else if (res == fwbsrv::RS_BADSHA) {
            ui::cn(cfg::MARGIN + 10, 64, cfg::TEXT, "未切槽：旧固件照常启动");
            ui::cn(cfg::MARGIN + 10, 86, cfg::MUTED, "多半是这一包写坏了，重发一次");
            ui::cn(cfg::MARGIN + 10, 106, cfg::DIM, "按 ● 重新进入接收");
        } else if (res == fwbsrv::RS_UNSAFE) {
            /* 校验是通过的，问题在"装上就回不来了"——所以文案不能说"重发一次"，
             * 那会让用户以为是传输抖动。说清后果 + 换什么路子。 */
            ui::cn(cfg::MARGIN + 10, 64, cfg::TEXT, "未切槽：它会重写分区表");
            ui::cn(cfg::MARGIN + 10, 86, cfg::MUTED, "装上就起不来，只剩背光");
            ui::cn(cfg::MARGIN + 10, 106, cfg::DIM, "要装只能 USB 整片刷");
        } else {
            ui::cn(cfg::MARGIN + 10, 64, cfg::TEXT, "对端断开了，本次写入作废");
            ui::cn(cfg::MARGIN + 10, 86, cfg::MUTED, "旧固件完好，可以再来一次");
            ui::cn(cfg::MARGIN + 10, 106, cfg::DIM, "按 ● 重新进入接收");
        }

        if (nm[0]) {
            ui::cn(cfg::MARGIN, 140, cfg::DIM, "这一包");
            ui::cnFit(cfg::MARGIN, 158, cfg::W - cfg::MARGIN * 2, cfg::TEXT, nm);
        }
        char s[48], kb1[16], kb2[16];
        fmtKB(kb1, sizeof kb1, done);
        fmtKB(kb2, sizeof kb2, total);
        snprintf(s, sizeof s, "%s / %s", kb1, kb2);
        ui::cn(cfg::MARGIN, 180, cfg::MUTED, s);
        ui::ftr(res == fwbsrv::RS_VERIFIED ? "即将自动重启" : "● 重新接收", nullptr);
        ui::frameEnd();
        s_drawAt = millis();
        s_dirty = false;
        return;
    }

    if (total == 0) {
        // 等发送端
        ui::panel(cfg::MARGIN, 34, cfg::W - cfg::MARGIN * 2, 96, cfg::SURFACE, cfg::LINE, 6);
        ui::cn(cfg::MARGIN + 10, 42, ui::accent(), "等待发送端…");
        ui::cn(cfg::MARGIN + 10, 62, cfg::TEXT, "Cardputer 上选好 bin 按确定");
        char s[32];
        snprintf(s, sizeof s, "信道 ch %u", (unsigned)settings::get().ch);
        ui::cn(cfg::MARGIN + 10, 82, cfg::MUTED, s);
        snprintf(s, sizeof s, "窗口剩余 %lu s", (unsigned long)fwbsrv::armLeftSec());
        ui::cn(cfg::MARGIN + 10, 100, cfg::DIM, s);
        ui::cn(cfg::MARGIN, 148, cfg::DIM, "同一信道才能收到。");
        ui::cn(cfg::MARGIN, 166, cfg::DIM, "一次只武装一台 Passport。");
        ui::cn(cfg::MARGIN, 184, cfg::DIM, "接收期间不要断电。");
    } else {
        /* 传输中。★ 这一屏刷不了：esp_ota_write 期间 cache 被禁，另一核读 flash
         * 里的字体表会 panic —— 所以 loop 里用 inFlash() 跳过重绘（不是整场传输）。
         * 这里画的内容是"进入这一屏时"的快照，真正可信的进度看结果页。 */
        ui::cnFit(cfg::MARGIN, 34, cfg::W - cfg::MARGIN * 2, cfg::TEXT,
                  nm[0] ? nm : "正在写入 ota_1");
        ui::bar(cfg::MARGIN, 56, cfg::W - cfg::MARGIN * 2, 14, pct, ui::accent());
        char s[48], kb1[16], kb2[16];
        fmtKB(kb1, sizeof kb1, done);
        fmtKB(kb2, sizeof kb2, total);
        snprintf(s, sizeof s, "%s / %s", kb1, kb2);
        ui::cn(cfg::MARGIN, 78, cfg::TEXT, s);
        snprintf(s, sizeof s, "%d%%", pct);
        ui::cn(cfg::W - cfg::MARGIN - ui::cnWidth(s), 78, ui::accent(), s);
        ui::cn(cfg::MARGIN, 148, cfg::WARN, "写入中，请勿断电");
        ui::cn(cfg::MARGIN, 168, cfg::DIM, "结束后会自动校验 SHA-256");
    }
    ui::ftr("● 取消接收", "取消后已写入的部分作废");
    ui::frameEnd();
    s_drawAt = millis();
    s_dirty = false;
}

// ══ 确认框 ═══════════════════════════════════════════
static void drawConfirm() {
    switch (s_confirm) {
        case C_UNINSTALL:
            ui::modal("卸载固件", "擦掉 ota_1 的镜像头", "Launcher 本身不受影响",
                      "● 确认   ▲ 取消");
            break;
        case C_FACTORY:
            ui::modal("恢复默认设置", "亮度 / 熄屏 / 自动启动 / 主题", "固件与失败计数不动",
                      "● 确认   ▲ 取消");
            break;
        case C_REBOOT:
            ui::modal("重新启动", "保存设置后重启设备", "会重新经过启动屏",
                      "● 确认   ▲ 取消");
            break;
        case C_STOPRECV:
            /* 传输中误按 ● 直接退出会把已经写进去的半包留在 ota_1 —— 槽是脏的、
             * 但镜像头还在，下次启动可能被判"有效"。必须问一句。 */
            ui::modal("停止接收", "已经写入的部分将作废", "旧的固件仍然完好",
                      "● 确认   ▲ 取消");
            break;
        default: break;
    }
}

static void draw() {
    switch (s_page) {
        case P_MENU:  s_splash ? drawSplash(false) : drawHome(); break;
        case P_RECV:  drawRecv(); break;
        case P_FW:    drawFw(); break;
        case P_SET:   drawSet(); break;
        case P_PART:  drawPart(); break;
        case P_ABOUT: drawAbout(); break;
        case P_INFO:  drawAbout(); break;   // 老编号复用
        default:      drawHome(); break;
    }
    if (s_confirm != C_NONE) {
        ui::frameBegin();
        drawConfirm();
        ui::frameEnd();
    }
}

// ══ 跳转 ═════════════════════════════════════════════
static void go(Page p) {
    s_page = p;
    s_sel = 0;
    s_first = 0;
    s_edit = false;
    s_confirm = C_NONE;
    s_dirty = true;
}

static void startRecv() {
    if (!enow::up()) enow::begin(settings::get().ch);
    fwbsrv::arm(cfg::ARM_WINDOW_MS);
    s_rxPrev = 0;
    s_rxPrevAt = millis();
    s_kbps = 0;
    go(P_RECV);
    Serial.println("recv armed");
}

static void doLaunch() {
    if (!slot::info().valid) { ui::toast("没有可用镜像", cfg::WARN); s_dirty = true; return; }
    Serial.println("launch...");
    if (!slot::launchTarget()) { ui::toast("切槽失败", cfg::DANGER); s_dirty = true; }
}

static void actHome() {
    switch (s_sel) {
        case 0: doLaunch(); break;
        case 1: if (!apps::installed().valid) { ui::toast("没有固件可管理", cfg::WARN); s_dirty = true; return; }
                go(P_FW); break;
        case 2: startRecv(); break;
        case 3: go(P_SET); break;
        case 4: s_partN = 0; go(P_PART); break;
        default: go(P_ABOUT); break;
    }
}

static void actFw() {
    switch (s_sel) {
        case 0: doLaunch(); break;
        case 1: if (apps::installed().valid) s_confirm = C_UNINSTALL; else ui::toast("已经是空槽", cfg::WARN);
                s_dirty = true; break;
        default: go(P_MENU); break;
    }
}

// 设置项改值。dir = +1 / -1
static void setAdjust(int i, int dir) {
    settings::Data& d = settings::d();
    switch (i) {
        case 0:
            d.brightIdx = (uint8_t)((d.brightIdx + settings::BRIGHT_LEVELS + dir) % settings::BRIGHT_LEVELS);
            screen.setBright(settings::bright());
            break;
        case 1: d.dimIdx = (uint8_t)((d.dimIdx + settings::DIM_COUNT + dir) % settings::DIM_COUNT); break;
        case 2: d.autoIdx = (uint8_t)((d.autoIdx + settings::AUTO_COUNT + dir) % settings::AUTO_COUNT); break;
        case 3: {
            int c = (int)d.ch + dir;
            if (c < 1) c = 13;
            if (c > 13) c = 1;
            d.ch = (uint8_t)c;
            enow::setChannel(d.ch);
            break;
        }
        case 4:
            d.themeIdx = (uint8_t)((d.themeIdx + settings::THEME_COUNT + dir) % settings::THEME_COUNT);
            themeApply();
            break;
        default: break;
    }
    settings::save();
    s_dirty = true;
}

static void actSet() {
    if (s_sel >= SET_N - 3) {
        if (s_sel == 5) {
            slot::reset();
            ui::toast("失败计数已清零", cfg::OK);
        } else if (s_sel == 6) {
            s_confirm = C_FACTORY;
        } else {
            settings::save();
            go(P_MENU);
        }
        s_dirty = true;
        return;
    }
    s_edit = !s_edit;
    s_dirty = true;
}

// ══ 按键 ═════════════════════════════════════════════
static void onConfirmKey(const btn::Ev& e) {
    if (s_confirm == C_NONE) return;
    if (e.kind == btn::PRESS || e.kind == btn::REPEAT) {
        if (e.id == btn::UP || e.id == btn::DOWN) { s_confirm = C_NONE; s_dirty = true; }
        else if (e.id == btn::OK) {
            // 长按在 PRESS 之后才来，先不执行，等 LONG 判取消
            const Confirm c = s_confirm;
            s_confirm = C_NONE;
            if (c == C_UNINSTALL) {
                if (apps::uninstall()) ui::toast("已卸载", cfg::OK);
                else                   ui::toast("卸载失败", cfg::DANGER);
                s_sel = 0;
                s_dirty = true;
            } else if (c == C_FACTORY) {
                settings::factory();
                themeApply();
                screen.setBright(settings::bright());
                ui::toast("已恢复默认", cfg::OK);
                s_sel = 0;
                s_dirty = true;
            } else if (c == C_REBOOT) {
                settings::save();
                Serial.println("reboot");
                Serial.flush();
                delay(120);
                ESP.restart();
            } else if (c == C_STOPRECV) {
                fwbsrv::disarm();
                go(P_MENU);
                Serial.println("recv cancelled");
            }
        }
    } else if (e.kind == btn::LONG && e.id == btn::OK) {
        s_confirm = C_NONE;          // 长按 = 取消
        s_dirty = true;
    }
}

static void onBtn(const btn::Ev& e) {
    s_keyAt = millis();
    if (s_dimmed) {                  // 熄屏中：任意键只负责点亮
        s_dimmed = false;
        screen.setBright(settings::bright());
        s_dirty = true;
        if (e.kind != btn::PRESS) return;
    }

    if (s_confirm != C_NONE) { onConfirmKey(e); return; }
    if (e.kind == btn::RELEASE) return;

    const bool ok   = (e.kind == btn::PRESS);
    const bool rep  = (e.kind == btn::REPEAT);   // 上下键长按连发
    const bool move = ok || rep;

    // 启动屏：任意键进主页并取消自动启动
    if (s_page == P_MENU && s_splash) {
        s_splash = false;
        s_noAuto = true;
        s_sel = 0;
        s_dirty = true;
        /* 用户主动按键 = 他要操作，把「上次没确认」的账清掉。
         * 社区固件每次复位都回启动器（不认 launcherLink），这个计数本来就没有
         * 故障含义，不该让它累加到 MAX_BAD 把自动启动关掉。 */
        if (slot::bad()) slot::reset();
        return;
    }

    switch (s_page) {
        case P_MENU: {
            if (move && e.id == btn::UP)   { if (s_sel > 0) s_sel--; s_dirty = true; }
            else if (move && e.id == btn::DOWN) { if (s_sel < HOME_N - 1) s_sel++; s_dirty = true; }
            else if (ok && e.id == btn::OK) actHome();
            return;
        }
        case P_FW: {
            if (move && e.id == btn::UP)   { if (s_sel > 0) s_sel--; s_dirty = true; }
            else if (move && e.id == btn::DOWN) { if (s_sel < FW_ACT_N - 1) s_sel++; s_dirty = true; }
            else if (ok && e.id == btn::OK) actFw();
            return;
        }
        case P_SET: {
            if (s_edit) {
                if (move && e.id == btn::UP)   { setAdjust(s_sel, +1); }
                else if (move && e.id == btn::DOWN) { setAdjust(s_sel, -1); }
                else if (ok && e.id == btn::OK) { s_edit = false; s_dirty = true; }
                else if (e.kind == btn::LONG && e.id == btn::OK) { s_edit = false; s_dirty = true; }
                return;
            }
            if (move && e.id == btn::UP)   { if (s_sel > 0) s_sel--; s_dirty = true; }
            else if (move && e.id == btn::DOWN) { if (s_sel < SET_N - 1) s_sel++; s_dirty = true; }
            else if (ok && e.id == btn::OK) actSet();
            return;
        }
        case P_PART: {
            if (s_partN == 0) s_partN = apps::parts(s_parts, 16);
            if (move && e.id == btn::UP && s_sel > 0) { s_sel--; if (s_sel < s_first) s_first = s_sel; s_dirty = true; }
            else if (move && e.id == btn::DOWN && s_sel < s_partN - 1) {
                s_sel++;
                if (s_sel >= s_first + PART_VIS) s_first = s_sel - PART_VIS + 1;
                s_dirty = true;
            } else if (ok && e.id == btn::OK) go(P_MENU);
            return;
        }
        case P_RECV: {
            if (ok && e.id == btn::OK) {
                if (fwbsrv::lastResult() != fwbsrv::RS_NONE ||
                    (fwbsrv::rxTotal() == 0 && !fwbsrv::armed())) {
                    startRecv();                 // 结果页/已关窗 → 再来一次
                } else {
                    s_confirm = C_STOPRECV;      // 传输中 → 先问
                }
                s_dirty = true;
            }
            return;
        }
        case P_ABOUT:
        case P_INFO: {
            if (e.kind == btn::LONG && e.id == btn::OK) {
                slot::reset();
                ui::toast("失败计数已清零", cfg::OK);
                s_dirty = true;
            } else if (ok && e.id == btn::OK) {
                go(P_MENU);
            }
            return;
        }
        default: return;
    }
}

// ══ ESP-NOW 收包 → FWB ════════════════════════════════
static void onAir(const uint8_t* d, size_t n) {
    /* 回调跑在 WiFi 任务里，只做"转给 fwb"，不画屏、不分配内存。 */
    fwbsrv::onFrame(d, n, millis());
}

// ══ 串口 ═════════════════════════════════════════════
static void cmdKey(const char* a) {
    btn::Ev e;
    e.id = btn::NONE;
    bool longPress = false;
    char tok[12] = {0};
    snprintf(tok, sizeof tok, "%s", a ? a : "");
    const size_t tl = strlen(tok);
    if (tl > 5 && !strcmp(tok + tl - 5, " long")) { longPress = true; tok[tl - 5] = 0; }

    if (!strcmp(tok, "up"))        e.id = btn::UP;
    else if (!strcmp(tok, "down")) e.id = btn::DOWN;
    else if (!strcmp(tok, "ok"))   e.id = btn::OK;
    if (e.id == btn::NONE) { Serial.println("key up|down|ok [long]"); return; }

    e.kind = btn::PRESS;
    onBtn(e);
    if (longPress) { e.kind = btn::LONG; onBtn(e); }
    Serial.printf("key %s%s\n", tok, longPress ? " long" : "");
}

static void serialCmd(char* line) {
    if (!strcmp(line, "ver")) { Serial.printf("ver=%s\n", cfg::FW_VERSION); return; }
    if (!strcmp(line, "stat")) {
        const apps::App in = apps::installed();
        Serial.printf("pl bad=%u try=%u valid=%d name=%s size=%u ch=%u page=%u "
                      "free=%u arm=%d rx=%u/%u boot=%d sel=%d edit=%d\n",
                      (unsigned)slot::bad(), (unsigned)slot::tryFlag(), in.valid ? 1 : 0,
                      in.name, (unsigned)in.size, (unsigned)settings::get().ch, (unsigned)s_page,
                      (unsigned)(ESP.getFreeHeap() / 1024), fwbsrv::armed() ? 1 : 0,
                      (unsigned)fwbsrv::rxDone(), (unsigned)fwbsrv::rxTotal(),
                      s_splash ? 1 : 0, s_sel, s_edit ? 1 : 0);
        return;
    }
    if (!strcmp(line, "cfg")) {
        const settings::Data& d = settings::get();
        Serial.printf("cfg bri=%u(%u%%) dim=%us auto=%us ch=%u thm=%u(%s)\n",
                      (unsigned)d.brightIdx, (unsigned)((settings::bright() * 100 + 127) / 255),
                      (unsigned)settings::DIM_STEPS[d.dimIdx],
                      (unsigned)settings::AUTO_STEPS[d.autoIdx],
                      (unsigned)d.ch, (unsigned)d.themeIdx, settings::themeName(d.themeIdx));
        return;
    }
    if (!strcmp(line, "apps")) {
        apps::App a[4];
        const int n = apps::list(a, 4);
        for (int i = 0; i < n; i++)
            Serial.printf("app %s self=%d valid=%d name=%s ver=%s size=%u\n", a[i].label,
                          a[i].self ? 1 : 0, a[i].valid ? 1 : 0, a[i].name, a[i].ver,
                          (unsigned)a[i].size);
        return;
    }
    if (!strcmp(line, "ui")) {
        Serial.printf("ui page=%u splash=%d sel=%d first=%d edit=%d confirm=%u\n",
                      (unsigned)s_page, s_splash ? 1 : 0, s_sel, s_first, s_edit ? 1 : 0,
                      (unsigned)s_confirm);
        return;
    }
    if (!strncmp(line, "key", 3) && (line[3] == 0 || line[3] == ' ')) {
        cmdKey(line[3] == ' ' ? line + 4 : "");
        return;
    }
    if (!strncmp(line, "bright ", 7)) {
        const int v = atoi(line + 7);
        if (v < 0 || v >= settings::BRIGHT_LEVELS) { Serial.println("bright 0..5"); return; }
        settings::d().brightIdx = (uint8_t)v;
        settings::save();
        screen.setBright(settings::bright());
        Serial.printf("bright=%u\n", (unsigned)settings::bright());
        s_dirty = true;
        return;
    }
    if (!strncmp(line, "dim ", 4)) {
        const int v = atoi(line + 4);
        if (v < 0 || v >= settings::DIM_COUNT) { Serial.println("dim 0..5"); return; }
        settings::d().dimIdx = (uint8_t)v;
        settings::save();
        s_dirty = true;
        return;
    }
    if (!strncmp(line, "auto ", 5)) {
        const int v = atoi(line + 5);
        if (v < 0 || v >= settings::AUTO_COUNT) { Serial.println("auto 0..4"); return; }
        settings::d().autoIdx = (uint8_t)v;
        settings::save();
        s_dirty = true;
        return;
    }
    if (!strncmp(line, "theme ", 6)) {
        const int v = atoi(line + 6);
        if (v < 0 || v >= settings::THEME_COUNT) { Serial.println("theme 0..3"); return; }
        settings::d().themeIdx = (uint8_t)v;
        settings::save();
        themeApply();
        s_dirty = true;
        return;
    }
    if (!strcmp(line, "menu")) { s_splash = false; s_noAuto = true; if (slot::bad()) slot::reset(); go(P_MENU); return; }
    if (!strcmp(line, "uninstall")) {
        Serial.printf("uninstall %s\n", apps::uninstall() ? "ok" : "fail");
        s_dirty = true;
        return;
    }
    if (!strcmp(line, "factory")) { settings::factory(); themeApply(); Serial.println("factory ok"); s_dirty = true; return; }
    if (!strcmp(line, "part")) {
        esp_partition_iterator_t it = esp_partition_find(
            ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_ANY, nullptr);
        for (; it; it = esp_partition_next(it)) {
            const esp_partition_t* p = esp_partition_get(it);
            Serial.printf("app %-10s sub=%#04x 0x%06X %uKB\n", p->label,
                          (unsigned)p->subtype, (unsigned)p->address,
                          (unsigned)(p->size / 1024));
        }
        esp_partition_iterator_release(it);
        const esp_partition_t* me = slot::self();
        const esp_partition_t* tg = slot::target();
        Serial.printf("self=%s target=%s AB=%s\n", me ? me->label : "?",
                      tg ? tg->label : "?", (me && tg && me != tg) ? "OK" : "BAD");
        return;
    }
    if (!strcmp(line, "fwb")) { fwbsrv::cmdStat(); return; }
    if (!strcmp(line, "arm")) { startRecv(); return; }
    if (!strcmp(line, "off")) { fwbsrv::disarm(); go(P_MENU); return; }
    if (!strcmp(line, "launch")) { if (!slot::launchTarget()) Serial.println("launch fail"); return; }
    if (!strcmp(line, "reset")) { slot::reset(); Serial.println("pl reset"); return; }
    if (!strcmp(line, "boot")) {
        Serial.printf("boot bad=%u try=%u\n", (unsigned)slot::bad(), (unsigned)slot::tryFlag());
        return;
    }
    if (!strncmp(line, "ch ", 3)) {
        const int c = atoi(line + 3);
        if (c < 1 || c > 13) { Serial.println("ch 1..13"); return; }
        settings::d().ch = (uint8_t)c;
        settings::save();
        enow::setChannel((uint8_t)c);
        Serial.printf("ch=%u\n", (unsigned)c);
        s_dirty = true;
        return;
    }
    if (!strcmp(line, "reboot")) { Serial.println("reboot"); Serial.flush(); ESP.restart(); return; }
    Serial.println("?");
}

// ══ setup / loop ═════════════════════════════════════
void setup() {
    Serial.begin(115200);
    delay(200);                       // 照抄 captalk：USB CDC 与供电稳定后再动外设
    Serial.println();
    Serial.printf("%s v%s\n", cfg::FW_NAME, cfg::FW_VERSION);

    slot::begin();
    settings::load();

    /* ★ 启动自愈：数一下"上次有没有走到初始化完成"。
     * 屏驱动这种东西一旦卡住，整机连 USB 都不响应，人工只能拔电。
     * 所以第二次启动发现上次没走完，就**不进 UI**，直接切到用户固件重启。 */
    {
        Preferences p;
        p.begin("plch", false);
        const uint8_t lcnt = p.getUChar("lcnt", 0);
        p.putUChar("lcnt", (uint8_t)(lcnt + 1));
        p.end();
        if (lcnt >= 1) {
            const esp_partition_t* t = slot::target();
            Serial.printf("上电自愈：上次初始化未完成（%u），直接启动用户固件\n",
                          (unsigned)(lcnt + 1));
            if (t && slot::info().valid) {
                Preferences q;
                q.begin("plch", false);
                q.putUChar("lcnt", 0);
                q.end();
                slot::markTrying();
                esp_ota_set_boot_partition(t);
                Serial.flush();
                delay(100);
                ESP.restart();
            }
            Serial.println("上电自愈：ota_1 没有可用镜像，继续进 UI");
        }
    }

    /* ★ 这一行是整套"防砖"的入口：把上次切槽留下的 try 兑现成 bad。 */
    const uint8_t bad = slot::noteBoot();
    Serial.printf("boot note: bad=%u\n", (unsigned)bad);

    /* 屏与按键：与 captalk 完全同一顺序。init 失败也继续跑 —— 串口还能刷机、还能自救。 */
    if (!screen.begin()) Serial.println("LCD init fail");
    ui::begin();
    screen.setBright(settings::bright());
    btn::begin();

    // 电池（CW2017）挂在同一条 I2C 上；Launcher 没有音频，不必担心总线争用
    Wire.begin(bsp::I2C_SDA, bsp::I2C_SCL, 100000);

    themeApply();

    if (!enow::begin(settings::get().ch)) Serial.println("enow begin fail");
    enow::setRecv(onAir);

    /* 走到这里说明初始化都完成了 —— 把自愈计数清零。 */
    {
        Preferences q;
        q.begin("plch", false);
        q.putUChar("lcnt", 0);
        q.end();
    }

    s_bootAt = millis();
    s_keyAt = millis();
    s_splash = true;
    s_sel = 0;
    draw();
    Serial.println("setup done");
}

void loop() {
    const uint32_t now = millis();

    // 串口
    static char line[64];
    static int ln = 0;
    while (Serial.available()) {
        const int c = Serial.read();
        if (c < 0) break;
        if (c == '\r' || c == '\n') {
            line[ln] = 0;
            if (ln) serialCmd(line);
            ln = 0;
        } else if (ln < (int)sizeof line - 1) {
            line[ln++] = (char)c;
        }
    }

    enow::poll();
    fwbsrv::poll(now);

    btn::Ev e;
    while (btn::poll(e)) onBtn(e);

    // 自动启动：只在启动屏、没动过键、镜像有效、失败次数没超限时
    if (s_page == P_MENU && s_splash && !s_noAuto && slot::bad() < cfg::MAX_BAD) {
        const uint32_t am = settings::autoMs();
        if (am && slot::info().valid && (now - s_bootAt) >= am) {
            Serial.println("auto launch");
            slot::launchTarget();
        }
    }

    /* 重绘：只有"正在动 flash"的那几毫秒不许碰屏（cache 被禁，读字体表会 panic）。
     * 整场传输都跳过的话，接收页会冻在 0% 直到结束 —— 那正是用户最需要看进度的 20 秒。
     * 启动屏 100ms 刷倒计时条；接收页 250ms；其它页靠脏标记。 */
    if (!fwbsrv::inFlash()) {
        if (s_page == P_MENU && s_splash) {
            if (now - s_drawAt >= 100) drawSplash(true);
        } else if (s_page == P_RECV) {
            // 速率：每 500ms 算一次
            const uint32_t done = fwbsrv::rxDone();
            if (now - s_rxPrevAt >= 500) {
                const uint32_t db = done - s_rxPrev;
                const uint32_t dt = now - s_rxPrevAt;
                s_kbps = dt ? (uint32_t)((uint64_t)db * 1000 / dt / 1024) : 0;
                s_rxPrev = done;
                s_rxPrevAt = now;
            }
            /* 走 draw() 而不是 drawRecv()：接收中按 ● 会弹「取消接收」确认框，
             * 而确认框只在 draw() 里画。直接调 drawRecv() 的后果是
             * 屏上什么都不出现，用户再按一次 ● 就把半包 abort 掉了。 */
            if (now - s_drawAt >= 250) draw();
        } else if (s_dirty) {
            draw();
        }
    }

    // 熄屏：自动关，或由设置里的秒数控制
    const int dimMs = settings::dimMs();
    if (dimMs && !s_dimmed && (now - s_keyAt) >= (uint32_t)dimMs) {
        s_dimmed = true;
        screen.setBright(8);
    } else if (!dimMs && s_dimmed) {
        s_dimmed = false;
        screen.setBright(settings::bright());
    }

    delay(2);
}
