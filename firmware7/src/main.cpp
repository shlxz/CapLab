// Passport Launcher —— 独立启动器 / 无线刷机器（AI Passport / ESP32-C3）
//
// 三条铁律（改代码前先看）：
//   1. 只写 ota_1。Launcher 自己住在 ota_0，**绝不擦自己的槽** —— 那是唯一能救命的地方。
//   2. 切槽前先记账（slot::markTrying），用户固件报到才清；连续三次没报到就停手。
//   3. 写 flash 期间（fwbsrv::busy()）不画屏、不做任何读 flash 的事。
//
// 与 CapTalk 的区别：这里没有音频、没有语音存档、没有对讲分片。
// 少初始化一片硬件就少一种"刷到一半被别的任务抢总线"的可能。

#include <Arduino.h>
#include <Preferences.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>

#include "bsp.h"
#include "btn.h"
#include "cfg.h"
#include "fwbsrv.h"
#include "lcd.h"
#include "link/espnow_tp.h"
#include "slot.h"
#include "ui.h"

// ── 页面 ───────────────────────────────────────────────
enum Page : uint8_t { P_MENU = 0, P_RECV, P_INFO };

static Page     s_page = P_MENU;
static int      s_sel = 0;
static uint32_t s_menuAt = 0;      // 本页进入时刻（自动启动倒计时原点）
static bool     s_noAuto = false;  // 用户动过键就不再自动启动
static uint8_t  s_chan = cfg::DEF_CHANNEL;
static uint32_t s_lastDraw = 0;
static bool     s_dirty = true;

static const char* MENU_TXT[3] = {"启动固件", "接收固件", "系统信息"};

// ── 一行辅助：画"标签 + 值"──────────────────────────────
static void row(int y, const char* k, const char* v, uint16_t vc) {
    ui::cn(cfg::MARGIN, y, cfg::MUTED, k);
    ui::cn(cfg::MARGIN + 72, y, vc, v);
}

static void drawMenu() {
    const slot::Info in = slot::info();
    const uint8_t bad = slot::bad();

    ui::frameBegin();
    ui::clear();

    // 顶条
    ui::panel(0, 0, cfg::W, cfg::STATUS_H, cfg::SURFACE, cfg::SURFACE);
    ui::cn(8, 5, cfg::ACCENT, "Passport Launcher");
    ui::cn(cfg::W - 8 - ui::cnWidth(cfg::FW_VERSION), 5, cfg::DIM, cfg::FW_VERSION);

    // 已装固件块
    ui::panel(cfg::MARGIN, 28, cfg::W - cfg::MARGIN * 2, 86, cfg::SURFACE, cfg::LINE, 6);
    ui::cn(cfg::MARGIN + 8, 34, cfg::MUTED, "已装固件");

    if (in.valid) {
        char nm[44];
        if (in.name[0]) {
            snprintf(nm, sizeof nm, "%s", in.name);
            ui::cnFit(cfg::MARGIN + 8, 52, cfg::W - cfg::MARGIN * 2 - 16, cfg::TEXT, nm);
        } else {
            ui::cn(cfg::MARGIN + 8, 52, cfg::TEXT, "(未知文件名)");
        }
        char sz[40];
        snprintf(sz, sizeof sz, "%lu KB", (unsigned long)((in.size ? in.size : 0) / 1024));
        ui::cn(cfg::MARGIN + 8, 72, cfg::DIM, sz);
        ui::cn(cfg::MARGIN + 80, 72, cfg::OK, "镜像有效");
    } else {
        ui::cn(cfg::MARGIN + 8, 52, cfg::WARN, "未安装固件");
        ui::cn(cfg::MARGIN + 8, 72, cfg::DIM, "用「接收固件」写入一包");
    }

    if (bad) {
        char s[48];
        snprintf(s, sizeof s, "启动失败 %u/%u 次", (unsigned)bad, (unsigned)cfg::MAX_BAD);
        ui::cn(cfg::MARGIN + 8, 92, bad >= cfg::MAX_BAD ? cfg::DANGER : cfg::WARN, s);
    }

    // 菜单
    const int y0 = 128;
    for (int i = 0; i < 3; i++) {
        const int y = y0 + i * 30;
        const bool on = (i == s_sel);
        if (on) ui::panel(cfg::MARGIN, y - 4, cfg::W - cfg::MARGIN * 2, 26, cfg::SURFACE2, cfg::ACCENT, 6);
        ui::cn(cfg::MARGIN + 12, y, on ? cfg::ACCENT : cfg::TEXT, MENU_TXT[i]);
    }

    // 底部：自动启动倒计时
    ui::panel(0, cfg::BAR_Y, cfg::W, cfg::BAR_H, cfg::SURFACE, cfg::SURFACE);
    char hint[48];
    if (in.valid && !s_noAuto && bad < cfg::MAX_BAD) {
        const int32_t left = (int32_t)cfg::AUTO_LAUNCH_MS - (int32_t)(millis() - s_menuAt);
        const int sec = left > 0 ? (int)(left / 1000) + 1 : 0;
        snprintf(hint, sizeof hint, "%d 秒后自动启动固件", sec);
        ui::cn(cfg::MARGIN, cfg::BAR_Y + 8, cfg::MUTED, hint);
    } else if (bad >= cfg::MAX_BAD) {
        ui::cn(cfg::MARGIN, cfg::BAR_Y + 8, cfg::DANGER, "已停止自动启动");
    } else if (!in.valid) {
        ui::cn(cfg::MARGIN, cfg::BAR_Y + 8, cfg::MUTED, "no firmware installed");
    } else {
        ui::cn(cfg::MARGIN, cfg::BAR_Y + 8, cfg::MUTED, "auto launch off");
    }
    ui::cn(cfg::MARGIN, cfg::BAR_Y + 24, cfg::DIM, "上/下 选择   确定 执行");

    ui::frameEnd();
    s_lastDraw = millis();
    s_dirty = false;
}

static void drawRecv() {
    const uint32_t done = fwbsrv::rxDone();
    const uint32_t total = fwbsrv::rxTotal();
    const int pct = total ? (int)((uint64_t)done * 100 / total) : 0;

    ui::frameBegin();
    ui::clear();
    ui::panel(0, 0, cfg::W, cfg::STATUS_H, cfg::SURFACE, cfg::SURFACE);
    ui::cn(8, 5, cfg::ACCENT, "接收固件");
    char w[24];
    snprintf(w, sizeof w, "%lu s", (unsigned long)fwbsrv::armLeftSec());
    ui::cn(cfg::W - 8 - ui::cnWidth(w), 5, cfg::DIM, w);

    if (total == 0) {
        ui::cn(cfg::MARGIN, 70, cfg::TEXT, "等待发送端…");
        ui::cn(cfg::MARGIN, 92, cfg::MUTED, "Cardputer 上选好 bin 按确定");
        ui::cn(cfg::MARGIN, 112, cfg::DIM, "同一信道才行");
        char ch[24];
        snprintf(ch, sizeof ch, "ch %u", (unsigned)s_chan);
        ui::cn(cfg::MARGIN, 132, cfg::DIM, ch);
    } else {
        char s[48];
        snprintf(s, sizeof s, "%lu / %lu KB", (unsigned long)(done / 1024),
                 (unsigned long)(total / 1024));
        ui::cn(cfg::MARGIN, 56, cfg::TEXT, s);
        // 进度条
        const int bx = cfg::MARGIN, by = 84, bw = cfg::W - cfg::MARGIN * 2, bh = 14;
        ui::panel(bx, by, bw, bh, cfg::SURFACE2, cfg::LINE, 4);
        const int fw = (int)((uint64_t)(bw - 4) * done / (total ? total : 1));
        if (fw > 0) ui::panel(bx + 2, by + 2, fw, bh - 4, cfg::ACCENT, cfg::ACCENT, 3);
        char p[16];
        snprintf(p, sizeof p, "%d%%", pct);
        ui::cn(cfg::W / 2 - ui::cnWidth(p) / 2, by + bh + 8, cfg::TEXT, p);
        ui::cn(cfg::MARGIN, by + bh + 30, cfg::WARN, "请勿断电");
    }

    ui::panel(0, cfg::BAR_Y, cfg::W, cfg::BAR_H, cfg::SURFACE, cfg::SURFACE);
    ui::cn(cfg::MARGIN, cfg::BAR_Y + 8, cfg::DIM, "确定 = 取消");
    ui::frameEnd();
    s_lastDraw = millis();
    s_dirty = false;
}

static void drawInfo() {
    ui::frameBegin();
    ui::clear();
    ui::panel(0, 0, cfg::W, cfg::STATUS_H, cfg::SURFACE, cfg::SURFACE);
    ui::cn(8, 5, cfg::ACCENT, "系统信息");
    ui::cn(cfg::W - 8 - ui::cnWidth(cfg::FW_VERSION), 5, cfg::DIM, cfg::FW_VERSION);

    const esp_partition_t* me = slot::self();
    const esp_partition_t* tg = slot::target();

    int y = 32;
    row(y, "运行槽", me ? me->label : "?", cfg::TEXT); y += 20;
    char a[24];
    if (me) { snprintf(a, sizeof a, "0x%06X", (unsigned)me->address); } else { snprintf(a, sizeof a, "-"); }
    row(y, "地址", a, cfg::DIM); y += 20;
    row(y, "目标槽", tg ? tg->label : "?", cfg::TEXT); y += 20;
    if (tg) { snprintf(a, sizeof a, "0x%06X", (unsigned)tg->address); } else { snprintf(a, sizeof a, "-"); }
    row(y, "地址", a, cfg::DIM); y += 20;

    const slot::Info in = slot::info();
    snprintf(a, sizeof a, "%lu KB", (unsigned long)(in.size / 1024));
    row(y, "镜像", in.valid ? a : "无", in.valid ? cfg::OK : cfg::WARN); y += 20;

    snprintf(a, sizeof a, "%u", (unsigned)slot::bad());
    row(y, "失败计数", a, slot::bad() ? cfg::WARN : cfg::DIM); y += 20;
    snprintf(a, sizeof a, "%u", (unsigned)slot::tryFlag());
    row(y, "待确认", a, cfg::DIM); y += 20;
    snprintf(a, sizeof a, "%u", (unsigned)s_chan);
    row(y, "信道", a, cfg::DIM); y += 20;
    snprintf(a, sizeof a, "%lu KB", (unsigned long)(ESP.getFreeHeap() / 1024));
    row(y, "空闲内存", a, cfg::DIM); y += 20;

    ui::panel(0, cfg::BAR_Y, cfg::W, cfg::BAR_H, cfg::SURFACE, cfg::SURFACE);
    ui::cn(cfg::MARGIN, cfg::BAR_Y + 8, cfg::DIM, "确定 = 返回（长按 清除失败计数）");
    ui::frameEnd();
    s_lastDraw = millis();
    s_dirty = false;
}

static void draw() {
    if (s_page == P_MENU) drawMenu();
    else if (s_page == P_RECV) drawRecv();
    else drawInfo();
}

// ── ESP-NOW 收包 → FWB ─────────────────────────────────
static void onAir(const uint8_t* d, size_t n) {
    /* 回调跑在 WiFi 任务里，只做"转给 fwb"，不画屏、不分配内存。
     * fwbsrv 内部会把 ACK 直接发回去（也是在这个上下文里，esp_now_send 可重入）。 */
    fwbsrv::onFrame(d, n, millis());
}

// ── 动作 ───────────────────────────────────────────────
static void startRecv() {
    if (!enow::up()) enow::begin(s_chan);
    fwbsrv::arm(cfg::ARM_WINDOW_MS);
    s_page = P_RECV;
    s_dirty = true;
    Serial.println("recv armed");
}

static void actSelect() {
    switch (s_sel) {
        case 0:   // 启动固件
            if (!slot::info().valid) { ui::toast("没有可用镜像", cfg::WARN); return; }
            Serial.println("launch...");
            if (!slot::launchTarget()) ui::toast("切槽失败", cfg::DANGER);
            return;
        case 1:   // 接收固件
            startRecv();
            return;
        case 2:   // 系统信息
            s_page = P_INFO;
            s_dirty = true;
            return;
        default:
            return;
    }
}

static void onBtn(const btn::Ev& e) {
    if (e.kind == btn::RELEASE) return;
    const bool ok = (e.kind == btn::PRESS);

    if (s_page == P_MENU) {
        s_noAuto = true;
        if (e.id == btn::UP && ok) { if (s_sel > 0) s_sel--; s_dirty = true; }
        else if (e.id == btn::DOWN && ok) { if (s_sel < 2) s_sel++; s_dirty = true; }
        else if (e.id == btn::OK && ok) actSelect();
        return;
    }
    if (s_page == P_RECV) {
        if (e.id == btn::OK && ok) {
            fwbsrv::disarm();
            s_page = P_MENU;
            s_menuAt = millis();
            s_dirty = true;
        }
        return;
    }
    // P_INFO
    if (e.id == btn::OK) {
        if (e.kind == btn::LONG) {
            slot::reset();
            ui::toast("失败计数已清零", cfg::OK);
            s_dirty = true;
        } else if (ok) {
            s_page = P_MENU;
            s_menuAt = millis();
            s_dirty = true;
        }
    }
}

// ── 串口（调试与验收用）────────────────────────────────
static void serialCmd(char* line) {
    if (!strcmp(line, "ver")) { Serial.printf("ver=%s\n", cfg::FW_VERSION); return; }
    if (!strcmp(line, "stat")) {
        const slot::Info in = slot::info();
        Serial.printf("pl bad=%u try=%u valid=%d name=%s size=%u ch=%u page=%u "
                      "free=%u arm=%d rx=%u/%u\n",
                      (unsigned)slot::bad(), (unsigned)slot::tryFlag(), in.valid ? 1 : 0,
                      in.name, (unsigned)in.size, (unsigned)s_chan, (unsigned)s_page,
                      (unsigned)(ESP.getFreeHeap() / 1024), fwbsrv::armed() ? 1 : 0,
                      (unsigned)fwbsrv::rxDone(), (unsigned)fwbsrv::rxTotal());
        return;
    }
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
    if (!strcmp(line, "off")) { fwbsrv::disarm(); s_page = P_MENU; s_dirty = true; return; }
    if (!strcmp(line, "launch")) {
        if (!slot::launchTarget()) Serial.println("launch fail");
        return;
    }
    if (!strcmp(line, "reset")) { slot::reset(); Serial.println("pl reset"); return; }
    if (!strcmp(line, "boot")) {
        Serial.printf("boot bad=%u try=%u\n", (unsigned)slot::bad(), (unsigned)slot::tryFlag());
        return;
    }
    if (!strncmp(line, "ch ", 3)) {
        const int c = atoi(line + 3);
        if (c < 1 || c > 13) { Serial.println("ch 1..13"); return; }
        s_chan = (uint8_t)c;
        Preferences p; p.begin("plch", false); p.putUChar("ch", s_chan); p.end();
        enow::setChannel(s_chan);
        Serial.printf("ch=%u\n", (unsigned)s_chan);
        s_dirty = true;
        return;
    }
    if (!strcmp(line, "reboot")) { Serial.println("reboot"); Serial.flush(); ESP.restart(); return; }
    Serial.println("?");
}

// ── setup / loop ───────────────────────────────────────
void setup() {
    Serial.begin(115200);
    delay(200);                       // 照抄 captalk：USB CDC 与供电稳定后再动外设
    Serial.println();
    Serial.printf("%s v%s\n", cfg::FW_NAME, cfg::FW_VERSION);

    slot::begin();

    /* ★ 启动自愈：数一下"上次有没有走到初始化完成"。
     * 屏驱动这种东西一旦卡住，整机连 USB 都不响应，人工只能拔电。
     * 所以第二次启动发现上次没走完，就**不进 UI**，直接切到用户固件重启 ——
     * 代价只是每次开机多一次复位，但设备永远可用。 */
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

    /* ★ 这一行是整套"防砖"的入口：把上次切槽留下的 try 兑现成 bad。
     * 用户固件如果在启动早期没把 otadata 指回来（panic / 卡死），
     * 复位后进的就是这里，bad 会 +1；三次之后不再自动启动。 */
    const uint8_t bad = slot::noteBoot();
    Serial.printf("boot note: bad=%u\n", (unsigned)bad);

    /* 屏与按键：与 captalk 完全同一顺序（那边在真机上跑了几十次都正常）。
     * init 失败也继续跑 —— 串口命令还能刷机、还能自救。 */
    if (!screen.begin()) Serial.println("LCD init fail");
    ui::begin();
    screen.setBright(200);
    btn::begin();

    Preferences p; p.begin("plch", true);
    s_chan = p.getUChar("ch", cfg::DEF_CHANNEL);
    p.end();
    if (s_chan < 1 || s_chan > 13) s_chan = cfg::DEF_CHANNEL;

    if (!enow::begin(s_chan)) Serial.println("enow begin fail");
    enow::setRecv(onAir);

    /* 走到这里说明初始化都完成了 —— 把自愈计数清零，
     * 下次上电如果又看到 1，那就是这次真的卡在 setup 里了。 */
    {
        Preferences q;
        q.begin("plch", false);
        q.putUChar("lcnt", 0);
        q.end();
    }

    s_menuAt = millis();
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

    // 按键
    btn::Ev e;
    if (btn::poll(e)) onBtn(e);

    // 自动启动（只在这三种条件都满足时）
    if (s_page == P_MENU && !s_noAuto && slot::bad() < cfg::MAX_BAD &&
        slot::info().valid && (now - s_menuAt) >= cfg::AUTO_LAUNCH_MS) {
        Serial.println("auto launch");
        slot::launchTarget();
    }

    /* 重绘：写 flash 期间不碰屏（cache 被禁，读常量会崩）。
     * 接收页 250ms 刷一次，其它页靠脏标记。 */
    if (!fwbsrv::busy()) {
        if (s_page == P_RECV) {
            if (now - s_lastDraw >= 250) s_dirty = true;
        }
        if (s_dirty) draw();
    }

    delay(2);
}
