// 红外 App：Unit IR 学习 / 发射
//
// 交互只有两个动作：ENTER 学习、S 发送。学到就把 NEC 的地址+命令解析出来，
// 学不到就显示实时脉冲计数 —— 让人一眼分清「没对准」和「没有这个 Unit」。
//
// 排版：学到之后用两张卡片并排（地址 / 命令），比原来「一列数字堆在左上角」
// 更容易比较；学习态用一条脉冲进度条，能看出「收到一点但不够一帧」。
#include <M5Cardputer.h>

#include "cfg.h"
#include "core/app.h"
#include "core/chrome.h"
#include "core/settings.h"
#include "hal/units/ir.h"
#include "i18n.h"
#include "ui.h"

namespace app_ir {

using core::AppId;

static bool  s_learning = false;
static char  s_msg[44] = "";
static uint16_t s_msgCol = cfg::TEXT;
static uint32_t s_msgAt = 0;

// 一帧 NEC 标准是 67 个边沿（1 引导 + 32 位 × 2 + 1 结束 + 1 重复）
static constexpr int NEC_EDGES = 67;

static void say(const char* m, uint16_t col) {
    snprintf(s_msg, sizeof(s_msg), "%s", m);
    s_msgCol = col;
    s_msgAt = millis();
}

static void startLearn() {
    hal::ir::begin();
    hal::ir::arm();
    s_learning = true;
}

void enter() {
    hal::ir::begin();
    s_msg[0] = 0;
    s_learning = false;
    // 进页面就等遥控器，省一次按键
    startLearn();
}

void leave() {
    hal::ir::disarm();
    hal::ir::end();     // 把 Grove 口还给 I2C，否则环境/测距页会全瞎
    s_learning = false;
}

void tick(uint32_t now) {
    (void)now;
    if (!s_learning) return;
    if (hal::ir::poll()) {
        s_learning = false;
        const hal::ir::Frame& f = hal::ir::last();
        say(f.nec ? T(S_IR_GOT) : T(S_IR_RAW), f.nec ? cfg::OK : cfg::WARN);
    }
}

static void card(int x, int y, int w, int h, i18n::Str label, const char* value, uint16_t col) {
    ui::panel(x, y, w, h, cfg::SURFACE, cfg::LINE, 4);
    ui::cn(x + 8, y + 5, cfg::MUTED, TV(label));
    ui::cnBig(x + 8, y + 20, col, value);
}

void render(uint32_t now) {
    chrome::begin(AppId::IR, "38 kHz");

    const hal::ir::Frame& f = hal::ir::last();

    if (s_learning) {
        // 学习态：提示 + 实时脉冲计数 + 进度条
        ui::cnBig(12, 22, cfg::TEXT, T(S_IR_POINT));

        const uint16_t p = hal::ir::pulses();
        char buf[24];
        snprintf(buf, sizeof(buf), "%u", (unsigned)p);
        ui::setFont(&fonts::Font6);
        ui::text(12, 50, p ? cfg::ACCENT : cfg::DIM, buf);
        const int vw = ui::width(buf);
        ui::cn(12 + vw + 6, 72, cfg::MUTED, T(S_IR_PULSES));

        // 进度条：一帧 NEC 67 段，收满就该弹「已学到」了
        int pct = (int)((long)p * 100 / NEC_EDGES);
        if (pct > 100) pct = 100;
        ui::bar(12, 94, 216, 8, pct, cfg::ACCENT);
        ui::barTicks(12, 94, 216, 8, 4, ui::shade(cfg::BG, 60));

        // 8px Font0 在 240px 宽的屏上几乎看不清，换 10px 并调亮一档
        snprintf(buf, sizeof(buf), "%u / %d", (unsigned)p, NEC_EDGES);
        ui::canvas.setFont(&fonts::efontCN_10);
        ui::textRight(228, 103, cfg::MUTED, buf);

        chrome::hint(i18n::S_HINT_IR_LEARN);
        ui::drawToast(now);
        return;
    }

    if (!hal::ir::has()) {
        ui::cn(12, 34, cfg::MUTED, T(S_IR_NO_CODE));
        ui::small(12, 58, cfg::DIM, T(S_IR_POINT));
        chrome::hint(i18n::S_HINT_IR_IDLE);
        ui::drawToast(now);
        return;
    }

    char buf[40];

    // 协议标签
    if (f.nec) {
        snprintf(buf, sizeof(buf), "NEC%s", f.addrExt ? "-EXT" : "");
        const int w = ui::cnWidth(buf) + 14;
        ui::panel(10, 20, w, 15, ui::shade(cfg::ACCENT, 25), cfg::ACCENT, 7);
        ui::cn(17, 21, cfg::ACCENT, buf);
    } else {
        const int w = ui::cnWidth(T(S_IR_RAW)) + 14;
        ui::panel(10, 20, w, 15, ui::shade(cfg::WARN, 25), cfg::WARN, 7);
        ui::cn(17, 21, cfg::WARN, T(S_IR_RAW));
    }

    if (f.nec) {
        snprintf(buf, sizeof(buf), "0x%02X", f.addr);
        card(10, 40, 108, 42, i18n::S_IR_ADDR, buf, cfg::TEXT);

        snprintf(buf, sizeof(buf), "0x%02X", f.cmd);
        card(122, 40, 108, 42, i18n::S_IR_CMD, buf, cfg::BLUE);

        // 原始 32 位也留着：换台设备协议稍有出入时，靠它对照
        snprintf(buf, sizeof(buf), "%08lX", (unsigned long)f.data);
        ui::canvas.setFont(&fonts::Font2);
        ui::text(10, 84, cfg::DIM, buf);
    } else {
        snprintf(buf, sizeof(buf), "%u", (unsigned)f.n);
        card(10, 40, 108, 42, i18n::S_IR_PULSES, buf, cfg::TEXT);
        snprintf(buf, sizeof(buf), "%u", (unsigned)f.edges);
        card(122, 40, 108, 42, i18n::S_RF_EDGES, buf, cfg::TEXT);
    }

    snprintf(buf, sizeof(buf), "%s %u", T(S_RF_EDGES), (unsigned)f.edges);
    ui::cnFit(10, 101, 120, cfg::MUTED, buf);

    // 有符号差：s_msgAt 是按键里用 millis() 记的，可能比本帧的 now 还新
    if (s_msg[0] && (int32_t)(now - s_msgAt) < 1600 && (int32_t)(now - s_msgAt) > -2000) {
        ui::cnFit(120, 101, 112, s_msgCol, s_msg);
    }

    chrome::hint(i18n::S_HINT_IR_LEARN);
    ui::drawToast(now);
}

bool key(const core::KeyEvent& ev) {
    if (ev.type == core::KeyEvent::ENTER) {
        startLearn();
        say(T(S_IR_POINT), cfg::MUTED);
        return true;
    }
    if (ev.isCharCI('s') && !s_learning) {
        if (!hal::ir::has()) {
            say(T(S_IR_NO_CODE), cfg::WARN);
            return true;
        }
        const bool ok = hal::ir::send(hal::ir::last(), core::settings().tx);
        say(ok ? T(S_IR_SENT) : hal::ir::sendHint(), ok ? cfg::OK : cfg::DANGER);
        return true;
    }
    return false;
}

}  // namespace app_ir
