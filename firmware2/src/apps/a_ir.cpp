// 红外 App：Unit IR 学习 / 发射
//
// 交互只有两个动作：ENTER 学习、S 发送。学到就把 NEC 的地址+命令解析出来，
// 学不到就显示实时脉冲计数 —— 让人一眼分清「没对准」和「没有这个 Unit」。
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

void render(uint32_t now) {
    chrome::begin(AppId::IR);

    const hal::ir::Frame& f = hal::ir::last();

    if (s_learning) {
        // 学习态：大号提示 + 实时脉冲计数（数字在跳说明线通了，一直是 0 就是没接）
        ui::cn(12, 30, cfg::TEXT, T(S_IR_POINT));
        const uint16_t p = hal::ir::pulses();
        char buf[32];
        snprintf(buf, sizeof(buf), "%s %u", T(S_IR_PULSES), (unsigned)p);
        ui::cn(12, 52, p ? cfg::ACCENT : cfg::MUTED, buf);

        // 脉冲进度条：一格 8 段，一帧 NEC 是 66 段，收满 8 格就该弹"已学到"了。
        // 比一个呼吸点信息量大得多 —— 能看出"收到一点但不够一帧"这种情况。
        const int cellW = 26;
        for (int i = 0; i < 8; ++i) {
            const bool on = (int)p > i * 8;
            ui::panel(12 + i * cellW, 76, cellW - 4, 14,
                      on ? cfg::ACCENT : cfg::SURFACE,
                      on ? cfg::ACCENT : cfg::LINE, 2);
        }
        chrome::hint(i18n::S_HINT_IR_LEARN);
        ui::drawToast(now);
        return;
    }

    if (!hal::ir::has()) {
        ui::cn(12, 36, cfg::MUTED, T(S_IR_NO_CODE));
        ui::small(12, 58, cfg::DIM, T(S_IR_POINT));
        chrome::hint(i18n::S_HINT_IR_IDLE);
        ui::drawToast(now);
        return;
    }

    // 学到之后：协议 + 地址/命令 + 脉冲数
    if (f.nec) {
        char buf[40];
        snprintf(buf, sizeof(buf), "NEC%s", f.addrExt ? "-EXT" : "");
        ui::small(10, 20, cfg::ACCENT, buf);

        snprintf(buf, sizeof(buf), "0x%02X", f.addr);
        ui::smallFit(10, 34, 46, cfg::MUTED, T(S_IR_ADDR));
        ui::cnBig(10, 44, cfg::TEXT, buf);

        snprintf(buf, sizeof(buf), "0x%02X", f.cmd);
        ui::smallFit(120, 34, 46, cfg::MUTED, T(S_IR_CMD));
        ui::cnBig(120, 44, cfg::BLUE, buf);

        // 原始 32 位也留着：换台设备协议稍有出入时，靠它对照
        snprintf(buf, sizeof(buf), "%08lX", (unsigned long)f.data);
        ui::small(10, 74, cfg::DIM, buf);
    } else {
        ui::small(10, 20, cfg::WARN, T(S_IR_RAW));
        char buf[40];
        snprintf(buf, sizeof(buf), "%s %u", T(S_IR_PULSES), (unsigned)f.n);
        ui::cnBig(10, 32, cfg::TEXT, buf);
    }

    char buf[40];
    snprintf(buf, sizeof(buf), "%s %u", T(S_RF_EDGES), (unsigned)f.edges);
    ui::small(10, 92, cfg::MUTED, buf);

    if (s_msg[0] && now - s_msgAt < 1600) {
        ui::smallFit(120, 92, 110, s_msgCol, s_msg);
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
