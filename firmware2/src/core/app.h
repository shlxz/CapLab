// App 框架契约 —— 2.0 的全部界面都实现这一个结构体
//
// 设计取舍：
//   * 用裸函数指针而不是虚函数：App 表是静态常量，不占 RAM、不产生 vtable、
//     也不会因为某个 App 忘记实现虚函数而在链接期报一堆晦涩错误。
//   * 每个 App 只拥有自己屏内的状态（static 在各自 .cpp 里），框架不管。
//   * 框架只负责：进/出、每帧 render、把按键派发给当前 App、回到桌面。
#pragma once
#include <stdint.h>
#include <stddef.h>
#include "i18n.h"

namespace core {

enum class AppId : uint8_t {
    HOME = 0,
    RF,
    NFC,
    ENV,
    IR,
    TOF,
    DASH,
    SETTINGS,
    DIAG,
    ABOUT,
    COUNT
};

// 统一按键事件：把 Cardputer 的物理键（; . , / ENTER SPACE DEL 字母数字）
// 归一化成方向 + 字符，App 只认这一套，换键盘不用改 App。
struct KeyEvent {
    enum Type : uint8_t { NONE, ENTER, SPACE, DEL, CHAR, UP, DOWN, LEFT, RIGHT };
    Type type = NONE;
    char ch   = 0;

    bool is(Type t) const { return type == t; }
    bool isChar(char c) const { return type == CHAR && ch == c; }
    bool isCharCI(char c) const {
        if (type != CHAR) return false;
        char a = (ch >= 'A' && ch <= 'Z') ? (char)(ch - 'A' + 'a') : ch;
        char b = (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
        return a == b;
    }
};

struct App {
    AppId     id;
    i18n::Str title;    // 桌面格子标题 + 状态条标题
    i18n::Str sub;      // 桌面格子副标题（可为 S_NONE）
    uint16_t  tint;     // 图标/强调色
    bool      enabled;  // false = 桌面置灰，进去只显示“未实现”
    void (*enter)();
    void (*leave)();
    void (*render)(uint32_t now);
    bool (*key)(const KeyEvent& ev);  // 返回 true 表示已消费（阻止默认返回键）
    void (*tick)(uint32_t now);       // 可为空；主循环每帧调用，用于轮询硬件
};

// 由 registry.cpp 提供
const App& app(AppId id);
int       count();

// 桌面 3x3：9 个格子，返回 AppId::COUNT 表示空格子（alpha1 预留）
constexpr int GRID_CELLS = 9;
AppId     gridAt(int i);

namespace nav {
void   open(AppId id);      // 压栈并进入
void   back();              // 出栈回上一屏（桌面时为空操作）
AppId  current();
bool   atHome();
void   goHome();
int    depth();
}  // namespace nav

// 桌面选中格（供 a_home 与串口命令共用）
uint8_t& homeSel();

}  // namespace core
