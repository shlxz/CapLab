// 桌面：3x3 网格（8 个 App + 1 个预留格）
//
// 交互沿用 1.x 的习惯：1-9 直选、方向键移动、ENTER 打开、DEL 回桌面。
// 方向键用 Cardputer 底部那排 ; . , /，和 1.x 的 ; . 上下保持一致。
#include <M5Cardputer.h>

#include "cfg.h"
#include "core/app.h"
#include "core/chrome.h"
#include "core/settings.h"
#include "i18n.h"
#include "ui.h"

namespace app_home {

using core::AppId;

static constexpr int ICON_W = 22;   // 左侧色块宽度

static void drawCell(int i, int x, int y) {
    const core::AppId id = core::gridAt(i);
    const bool selected = ((int)core::homeSel() == i);

    if (id == core::AppId::COUNT) {
        // 预留格：只画空框，不假装有功能
        ui::panel(x, y, cfg::CELL_W, cfg::CELL_H, cfg::BG, cfg::LINE, 3);
        ui::cn(x + cfg::CELL_W / 2 - 4, y + 9, cfg::DIM, "+");
        return;
    }

    const core::App& a = core::app(id);
    const uint16_t bg = selected ? cfg::SURFACE2 : cfg::SURFACE;
    const uint16_t border = selected ? cfg::ACCENT : cfg::LINE;
    ui::panel(x, y, cfg::CELL_W, cfg::CELL_H, bg, border, 3);

    // 左侧色条：未启用时压暗，一眼看出哪些还没接
    const uint16_t tint = a.enabled ? a.tint : cfg::DIM;
    ui::canvas.fillRoundRect(x + 1, y + 1, 3, cfg::CELL_H - 2, 1, tint);

    // 单行标题：cn12 行高正好 12，垂直居中在 30px 格里就是 y+9（实测 fontHeight=12）
    ui::cnFit(x + 9, y + 9, cfg::CELL_W - 14, a.enabled ? cfg::TEXT : cfg::MUTED, TV(a.title));

    // 选中的格子右上角点一个色块，颜色来自 App 主色
    if (selected) ui::canvas.fillRect(x + cfg::CELL_W - 7, y + 3, 3, 3, a.tint);
}

void enter() {}

void leave() {}

void render(uint32_t now) {
    (void)now;

    // 副标题放状态条中间：格子里只留标题，彻底避免 30px 高度下的压字/截字
    const core::AppId selId = core::gridAt((int)core::homeSel());
    const char* mid = (selId == core::AppId::COUNT) ? T(S_SB_UNITS) : TV(core::app(selId).sub);
    chrome::begin(core::AppId::HOME, mid);

    for (int i = 0; i < core::GRID_CELLS; ++i) {
        const int cx = cfg::GRID_X0 + (i % cfg::GRID_COLS) * (cfg::CELL_W + cfg::CELL_GAP_X);
        const int cy = cfg::GRID_Y0 + (i / cfg::GRID_COLS) * (cfg::CELL_H + cfg::CELL_GAP_Y);
        drawCell(i, cx, cy);
    }

    chrome::hint(i18n::S_HINT_GRID_L, i18n::S_HINT_GRID_R);
}

static void openSel() {
    const AppId id = core::gridAt((int)core::homeSel());
    if (id == AppId::COUNT) {
        ui::toast(T(S_ALPHA_PENDING), cfg::WARN);
        return;
    }
    const core::App& a = core::app(id);
    if (!a.enabled) {
        ui::toast(T(S_ALPHA_PENDING), cfg::WARN);
        return;
    }
    core::nav::open(id);
}

bool key(const core::KeyEvent& ev) {
    uint8_t& sel = core::homeSel();
    int col = sel % cfg::GRID_COLS;
    int row = sel / cfg::GRID_COLS;

    switch (ev.type) {
        case core::KeyEvent::UP:
            row = (row + cfg::GRID_ROWS - 1) % cfg::GRID_ROWS;
            sel = (uint8_t)(row * cfg::GRID_COLS + col);
            return true;
        case core::KeyEvent::DOWN:
            row = (row + 1) % cfg::GRID_ROWS;
            sel = (uint8_t)(row * cfg::GRID_COLS + col);
            return true;
        case core::KeyEvent::LEFT:
            col = (col + cfg::GRID_COLS - 1) % cfg::GRID_COLS;
            sel = (uint8_t)(row * cfg::GRID_COLS + col);
            return true;
        case core::KeyEvent::RIGHT:
            col = (col + 1) % cfg::GRID_COLS;
            sel = (uint8_t)(row * cfg::GRID_COLS + col);
            return true;
        case core::KeyEvent::ENTER:
            openSel();
            return true;
        case core::KeyEvent::CHAR:
            if (ev.ch >= '1' && ev.ch <= '9') {
                sel = (uint8_t)(ev.ch - '1');
                openSel();
                return true;
            }
            return false;
        default:
            return false;
    }
}

}  // namespace app_home
