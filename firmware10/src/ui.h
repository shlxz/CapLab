// Mirage chrome：状态条 + 软键条 + toast + 开机自检。
//
// 全是**直接画屏**，不走 M5Canvas —— 240x135 的离屏画布要 63KB，
// 而中间 240x100 那块归云端，chrome 只有上下 35px，不值得为它掏内存。
// 三块区域互不重叠，pushImage 和 drawString 可以共存，不会互相擦除。
#pragma once
#include <stdint.h>

namespace ui {

struct Status {
    int link;      // 0=断 1=连中 2=连上
    int latMs;     // 往返延迟，-1 未知
    int fps;       // 端上实测到达帧率
    int zoom;      // 1/2/4
    int vx, vy;    // 视口在桌面上的物理坐标
    int sw, sh;    // 桌面物理尺寸
};

void begin();
int  battery();                        // 15 秒缓存，别直接读 PMIC（和键盘共用 I2C）
void statusBar(const Status& st);
void softKeys(const char* a, const char* b, const char* c);
void toast(const char* msg, uint16_t col);
void drawToast(uint32_t now);
void splash(const char* ver, uint32_t freeHeap);

}  // namespace ui
