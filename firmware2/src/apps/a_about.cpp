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
    chrome::begin(AppId::ABOUT, T(S_ABOUT_HW));

    ui::setFont(&fonts::Font4);
    ui::text(10, 18, cfg::TEXT, "CAP LAB");
    ui::setFont(&fonts::efontCN_12);
    ui::textRight(232, 24, cfg::ACCENT, cfg::FW_VERSION);

    ui::canvas.drawFastHLine(10, 46, 222, cfg::LINE);

    // 硬件清单按"是否真的在线"上色：插着的是绿的，没插的是灰的。
    // 这比写死一段文字有用 —— 拔了 Cap 一眼就能看出来。
    struct Row {
        const char* name;
        bool online;
        const char* addr;
    };
    const Row rows[] = {
        {"Cap CC1101 + NFC (U219)", rf.present() && nfc::ready(), "SPI 5/6"},
        {"ENV III", s_present[0], "0x44/0x70"},
        {"Laser ToF", s_present[1], "0x29"},
        {"Unit IR", s_present[2], "G1/G2"},
    };

    // "已接硬件" 挪到状态条中间，省出一行给合规说明。
    // 行距 12、从 54 起：四行落在 54..100，合规说明 104..114，提示条在 118。
    for (int i = 0; i < 4; ++i) {
        const int y = 52 + i * 11;
        const uint16_t c = rows[i].online ? cfg::TEXT : cfg::DIM;
        ui::canvas.fillCircle(12, y + 5, 2, rows[i].online ? cfg::OK : cfg::LINE);
        ui::smallFit(20, y, 150, c, rows[i].name);
        ui::small(174, y, cfg::DIM, rows[i].addr);
    }

    ui::cnFit(10, 100, 222, cfg::MUTED, T(S_ABOUT_TIP));

    chrome::hint(i18n::S_HINT_APP);
}

bool key(const core::KeyEvent& ev) {
    (void)ev;
    return false;
}

}  // namespace app_about
