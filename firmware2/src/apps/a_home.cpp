// 桌面：3x3 网格
//
// 交互沿用 1.x 的习惯：1-9 直选、方向键移动、ENTER 打开、DEL 回桌面。
// 方向键用 Cardputer 底部那排 ; . , /，和 1.x 的 ; . 上下保持一致。
//
// 视觉：每格左边一个 16px 矢量图标（见 drawIcon），标题 12px 垂直居中，
// 右上角一枚小号序号，让人顺手记住「第几格是哪个」。选中格用双线描边 +
// 抬高一档的底色，不再靠角落里一个 3x3 的小方块暗示。
#include <M5Cardputer.h>

#include "cfg.h"
#include "core/app.h"
#include "core/chrome.h"
#include "core/settings.h"
#include "i18n.h"
#include "ui.h"

namespace app_home {

using core::AppId;

// 16x16 图标，全部用最基本的线/圆/矩形拼，不占 flash（比塞位图省 2 KB）
static void drawIcon(AppId id, int x, int y, uint16_t c) {
    auto& g = ui::canvas;
    switch (id) {
        case AppId::RF:   // 频谱：三根高低不同的柱子
            g.fillRect(x + 1, y + 9, 3, 6, c);
            g.fillRect(x + 6, y + 3, 3, 12, c);
            g.fillRect(x + 11, y + 7, 3, 8, c);
            break;
        case AppId::NFC:  // 非接触：一个点 + 三道弧
            g.fillCircle(x + 3, y + 8, 1, c);
            g.drawArc(x + 2, y + 8, 4, 5, -55, 55, c);
            g.drawArc(x + 2, y + 8, 8, 9, -55, 55, c);
            g.drawArc(x + 2, y + 8, 12, 13, -55, 55, c);
            break;
        case AppId::ENV:  // 温湿度：温度计
            g.drawRoundRect(x + 6, y + 1, 4, 10, 2, c);
            g.fillRect(x + 7, y + 4, 2, 7, c);
            g.fillCircle(x + 8, y + 12, 3, c);
            break;
        case AppId::IR:   // 红外：三道向右的箭头
            for (int i = 0; i < 3; ++i) {
                const int bx = x + 1 + i * 4;
                g.drawLine(bx, y + 5, bx + 3, y + 8, c);
                g.drawLine(bx + 3, y + 8, bx, y + 11, c);
            }
            break;
        case AppId::TOF:  // 测距：一面墙 + 向右扩散的声波
            g.drawFastVLine(x + 1, y + 2, 12, c);
            g.drawArc(x + 2, y + 8, 3, 4, -50, 50, c);
            g.drawArc(x + 2, y + 8, 7, 8, -50, 50, c);
            g.drawArc(x + 2, y + 8, 11, 12, -50, 50, c);
            break;
        case AppId::DASH:  // 仪表盘：半圆表盘 + 指针
            g.drawArc(x + 8, y + 13, 7, 8, 180, 360, c);
            g.drawLine(x + 8, y + 13, x + 12, y + 6, c);
            g.fillCircle(x + 8, y + 13, 1, c);
            break;
        case AppId::SETTINGS:  // 设置：两条滑杆
            g.drawFastHLine(x + 1, y + 5, 14, c);
            g.fillCircle(x + 5, y + 5, 2, c);
            g.drawFastHLine(x + 1, y + 11, 14, c);
            g.fillCircle(x + 11, y + 11, 2, c);
            break;
        case AppId::DIAG:  // 诊断：心电图
            g.drawLine(x + 1, y + 8, x + 4, y + 8, c);
            g.drawLine(x + 4, y + 8, x + 6, y + 3, c);
            g.drawLine(x + 6, y + 3, x + 8, y + 13, c);
            g.drawLine(x + 8, y + 13, x + 10, y + 8, c);
            g.drawLine(x + 10, y + 8, x + 15, y + 8, c);
            break;
        case AppId::ABOUT:  // 关于：i
            g.drawCircle(x + 8, y + 8, 7, c);
            g.fillRect(x + 7, y + 3, 2, 2, c);
            g.fillRect(x + 7, y + 7, 2, 6, c);
            break;
        default:
            break;
    }
}

static void drawCell(int i, int x, int y) {
    const AppId id = core::gridAt(i);
    const bool selected = ((int)core::homeSel() == i);

    if (id == AppId::COUNT) {
        ui::panel(x, y, cfg::CELL_W, cfg::CELL_H, cfg::BG, cfg::LINE, 4);
        ui::cn(x + cfg::CELL_W / 2 - 4, y + 9, cfg::DIM, "+");
        return;
    }

    const core::App& a = core::app(id);
    const uint16_t bg = selected ? cfg::SURFACE2 : cfg::SURFACE;
    const uint16_t border = selected ? cfg::ACCENT : cfg::LINE;

    // 选中格描两圈：外圈主色，内圈压暗一档，看起来边框有 2px 粗但不刺眼
    ui::panel(x, y, cfg::CELL_W, cfg::CELL_H, bg, border, 4);
    if (selected) ui::canvas.drawRoundRect(x + 1, y + 1, cfg::CELL_W - 2, cfg::CELL_H - 2, 3, ui::shade(cfg::ACCENT, 45));

    const uint16_t tint = a.enabled ? a.tint : cfg::DIM;
    drawIcon(id, x + 7, y + 7, selected ? tint : ui::shade(tint, 70));

    ui::cnFit(x + 27, y + 9, cfg::CELL_W - 36, selected ? cfg::TEXT : (a.enabled ? cfg::TEXT : cfg::MUTED), TV(a.title));

    // 右上角序号：浅到不影响读标题，但看两眼就能把「3 号是环境」记住
    char nb[4];
    snprintf(nb, sizeof(nb), "%d", i + 1);
    ui::canvas.setFont(&fonts::Font0);
    ui::textRight(x + cfg::CELL_W - 4, y + 1, selected ? cfg::ACCENT : ui::shade(cfg::DIM, 85), nb);
}

void enter() {}

void leave() {}

void render(uint32_t now) {
    (void)now;

    // 副标题放状态条中间：格子里只留图标 + 标题，彻底避免 30px 高度下的压字
    const AppId selId = core::gridAt((int)core::homeSel());
    const char* mid = (selId == AppId::COUNT) ? T(S_SB_UNITS) : TV(core::app(selId).sub);
    chrome::begin(AppId::HOME, mid);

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
