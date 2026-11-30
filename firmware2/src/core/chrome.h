// 统一页面外壳：状态条 + 提示条 + 电池/射频/NFC 状态
// 所有 App 都用它开头，保证 8 个界面长得像同一个产品。
#pragma once
#include <stdint.h>

#include "cfg.h"
#include "core/app.h"
#include "i18n.h"

namespace chrome {

bool ccReady();
bool nfcReady();
int  bat();

// 画状态条（标题取 App 的 title，右侧自动带电量/CC/NFC/语言徽标）
void begin(core::AppId id, const char* mid = nullptr);

// 底部提示条：left 为主提示，right 靠右（可省）
void hint(i18n::Str left, i18n::Str right = i18n::S_NONE);

// 大字数值（仪表盘/测距共用），带单位
void bigValue(int x, int y, const char* value, const char* unit, uint16_t col);

}  // namespace chrome
