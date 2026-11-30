#include <string.h>

#include "core/app.h"
#include "cfg.h"

// ── 各 App 的实现（都在 apps/ 下，只暴露这 5 个函数）──
namespace app_home {
void enter(); void leave(); void render(uint32_t now); bool key(const core::KeyEvent& ev);
}
namespace app_settings {
void enter(); void leave(); void render(uint32_t now); bool key(const core::KeyEvent& ev);
}
namespace app_diag {
void enter(); void leave(); void render(uint32_t now); bool key(const core::KeyEvent& ev);
}
namespace app_env {
void enter(); void leave(); void render(uint32_t now); bool key(const core::KeyEvent& ev);
}
namespace app_tof {
void enter(); void leave(); void render(uint32_t now); bool key(const core::KeyEvent& ev);
}
namespace app_dash {
void enter(); void leave(); void render(uint32_t now); bool key(const core::KeyEvent& ev);
}
namespace app_rf {
void enter(); void leave(); void render(uint32_t now); bool key(const core::KeyEvent& ev);
void tick(uint32_t now);
}
namespace app_nfc {
void enter(); void leave(); void render(uint32_t now); bool key(const core::KeyEvent& ev);
void tick(uint32_t now);
}
namespace app_ir {
void enter(); void leave(); void render(uint32_t now); bool key(const core::KeyEvent& ev);
void tick(uint32_t now);
}
namespace app_about {
void enter(); void leave(); void render(uint32_t now); bool key(const core::KeyEvent& ev);
}

namespace core {

using i18n::S_NONE;

static const App kApps[(int)AppId::COUNT] = {
    /* HOME     */ {AppId::HOME,     i18n::S_SB_HOME, S_NONE, cfg::ACCENT, true,
                    app_home::enter, app_home::leave, app_home::render, app_home::key, nullptr},
    /* RF       */ {AppId::RF,       i18n::S_APP_RF, i18n::S_SUB_RF, cfg::DANGER, true,
                    app_rf::enter, app_rf::leave, app_rf::render, app_rf::key, app_rf::tick},
    /* NFC      */ {AppId::NFC,      i18n::S_APP_NFC, i18n::S_G_NFC, cfg::BLUE, true,
                    app_nfc::enter, app_nfc::leave, app_nfc::render, app_nfc::key, app_nfc::tick},
    /* ENV      */ {AppId::ENV,      i18n::S_APP_ENV, i18n::S_SUB_ENV, cfg::OK, true,
                    app_env::enter, app_env::leave, app_env::render, app_env::key, nullptr},
    /* IR       */ {AppId::IR,       i18n::S_APP_IR, i18n::S_SUB_IR, cfg::WARN, true,
                    app_ir::enter, app_ir::leave, app_ir::render, app_ir::key, app_ir::tick},
    /* TOF      */ {AppId::TOF,      i18n::S_APP_TOF, i18n::S_SUB_TOF, cfg::WARN, true,
                    app_tof::enter, app_tof::leave, app_tof::render, app_tof::key, nullptr},
    /* DASH     */ {AppId::DASH,     i18n::S_APP_DASH, i18n::S_SUB_DASH, cfg::ACCENT, true,
                    app_dash::enter, app_dash::leave, app_dash::render, app_dash::key, nullptr},
    /* SETTINGS */ {AppId::SETTINGS, i18n::S_APP_SETTINGS, i18n::S_SUB_SETTINGS, cfg::MUTED, true,
                    app_settings::enter, app_settings::leave, app_settings::render, app_settings::key, nullptr},
    /* DIAG     */ {AppId::DIAG,     i18n::S_APP_DIAG, i18n::S_SUB_DIAG, cfg::BLUE, true,
                    app_diag::enter, app_diag::leave, app_diag::render, app_diag::key, nullptr},
    /* ABOUT    */ {AppId::ABOUT,    i18n::S_APP_ABOUT, i18n::S_SUB_ABOUT, cfg::MUTED, true,
                    app_about::enter, app_about::leave, app_about::render, app_about::key, nullptr},
};

const App& app(AppId id) {
    int i = (int)id;
    if (i < 0 || i >= (int)AppId::COUNT) i = (int)AppId::HOME;
    return kApps[i];
}

int count() { return (int)AppId::COUNT; }

// 桌面 3x3 的排布：0..7 是真实 App，第 9 格留空（alpha1 接 Unit 时填 PbHub）
static const AppId kGrid[GRID_CELLS] = {
    AppId::RF,  AppId::NFC, AppId::ENV,
    AppId::IR,  AppId::TOF, AppId::DASH,
    AppId::SETTINGS, AppId::DIAG, AppId::ABOUT,
};

AppId gridAt(int i) {
    if (i < 0 || i >= GRID_CELLS) return AppId::COUNT;
    return kGrid[i];
}

uint8_t& homeSel() {
    static uint8_t sel = 0;
    return sel;
}

namespace nav {

static AppId    s_stack[4] = {AppId::HOME, AppId::COUNT, AppId::COUNT, AppId::COUNT};
static uint8_t  s_depth    = 1;

AppId current() { return s_stack[s_depth - 1]; }
bool  atHome()  { return s_depth <= 1; }
int   depth()   { return s_depth; }

void open(AppId id) {
    if (id == AppId::COUNT) return;
    if (s_depth >= 4) return;
    const App& a = app(id);
    if (a.enter) a.enter();
    s_stack[s_depth++] = id;
}

void back() {
    if (s_depth <= 1) return;
    const App& a = app(s_stack[s_depth - 1]);
    if (a.leave) a.leave();
    --s_depth;
}

void goHome() {
    while (s_depth > 1) back();
}

}  // namespace nav

}  // namespace core
