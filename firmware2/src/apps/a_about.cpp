// 关于页：版本、已接硬件、合规提示
//
// 第 9 格原来是个空框（"+"），比空白更没意义的是它什么都不说明。
// 做成关于页之后，桌面正好九格填满，顺手把"这个固件能用来干什么、不该用来干什么"
// 写在设备上 —— 上架审核和拿到手的人都看得见。
#include <M5Cardputer.h>

#include "cfg.h"
#include "core/app.h"
#include "core/chrome.h"
#include "hal/grove_port.h"
#include "i18n.h"
#include "legacy/cc1101_cap.h"
#include "legacy/nfc_reader.h"
#include "ui.h"

extern CapCC1101 rf;

namespace app_about {

using core::AppId;

// 每帧 probe 四次 I2C 会把界面拖慢（每次事务约 1 ms）。两秒刷一次就够，
// 插拔 Unit 也不会等太久。
static bool     s_present[3] = {false, false, false};
static uint32_t s_nextCheck = 0;

static void refresh(uint32_t now) {
    if (now < s_nextCheck) return;
    s_nextCheck = now + 2000;
    s_present[0] = hal::GrovePort::probe(0x44) || hal::GrovePort::probe(0x70);
    s_present[1] = hal::GrovePort::probe(0x29);
    s_present[2] = true;   // 红外是 GPIO 器件，没有地址可探，插上就算在
}

void enter() { s_nextCheck = 0; }
void leave() {}

void render(uint32_t now) {
    refresh(now);
    chrome::begin(AppId::ABOUT);

    // 标题 + 版本胶囊。Font4 太占地方：26 px 的标题会把这页挤到放不下
    // 「四行硬件 + 一行合规」—— 末两行只差 3 px，看着像叠字。改 Font2（16 px），
    // 省出的 10 px 全给行距和合规说明。
    // 双色字标：小字号下纯白一行字会显得没重心，LAB 用主色压一下
    ui::setFont(&fonts::Font2);
    ui::text(10, 20, cfg::TEXT, "CAP");
    ui::text(10 + ui::width("CAP "), 20, cfg::ACCENT, "LAB");

    ui::setFont(&fonts::efontCN_12);
    const int vw = ui::width(cfg::FW_VERSION) + 14;
    ui::panel(232 - vw, 20, vw, 16, ui::shade(cfg::ACCENT, 22), cfg::ACCENT, 8);
    ui::cn(232 - vw + 7, 22, cfg::ACCENT, cfg::FW_VERSION);

    ui::canvas.drawFastHLine(10, 40, 222, cfg::LINE);

    struct Row {
        const char* name;
        bool online;
        const char* addr;
    };
    const Row rows[] = {
        {"Cap CC1101 + NFC", rf.present() && nfc::ready(), "U219"},
        {"ENV III", s_present[0], "0x44/70"},
        {"Laser ToF", s_present[1], "0x29"},
        {"Unit IR", s_present[2], "G1/G2"},
    };

    // 硬件清单按"是否真的在线"上色：插着的是绿的，没插的是灰的。
    // 这比写死一段文字有用 —— 拔了 Cap 一眼就能看出来。
    // 四行落在 42..92，合规说明 97..109，提示条 118 —— 各段都留得出空隙。
    for (int i = 0; i < 4; ++i) {
        const int y = 42 + i * 13;
        const uint16_t c = rows[i].online ? cfg::TEXT : cfg::DIM;
        ui::dot(13, y + 6, 2, rows[i].online ? cfg::OK : cfg::LINE);
        ui::cnFit(22, y, 130, c, rows[i].name);
        ui::canvas.setFont(&fonts::efontCN_10);
        ui::textRight(232, y + 2, cfg::DIM, rows[i].addr);
    }

    // 合规说明单独隔一条线：不然 12 px 同色字紧跟第四行，读起来像第五个硬件
    ui::canvas.drawFastHLine(10, 94, 222, ui::shade(cfg::LINE, 70));
    ui::cnFit(10, 99, 222, cfg::MUTED, T(S_ABOUT_TIP));

    chrome::hint(i18n::S_HINT_APP);
}

bool key(const core::KeyEvent& ev) {
    (void)ev;
    return false;
}

}  // namespace app_about
