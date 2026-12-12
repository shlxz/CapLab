// 掌上桌面壳：HOME 磁贴 → 窗口/文件列表 → 文本阅读页。
//
// 和像素视图的分工：
//   PIXEL  —— v1 的 1:1 挖窗，看画面（字只要云端渲染好就锐利，但只看得到一角）
//   HOME+  —— v2 的桌面壳，看**文字**（20 字 x 7 行 = 140 汉字/屏，能读完整篇）
//
// 端上不做的事：不做折行、不做编码转换、不解析窗口语义。
// 服务端把行排好、转成 GB2312 发过来，这里只管"显示第 top..top+6 行"。
#pragma once
#include <stdint.h>

namespace app {

enum Mode : uint8_t { HOME = 0, WINLIST, READ, FILELIST, PIXEL };

void begin();                          // 注册 TEXT 回调
void loop(uint32_t now);               // 超时重试、状态提示
bool onKey(char c, bool fn, bool del, bool enter, bool tab);  // true = 已消费
void draw();
Mode mode();
void setMode(Mode m);
const char* modeName();
void command(const char* c);   // 串口注入：win/ls/txt N/cd N/cat N/home/pix（无键盘验收用）

}  // namespace app
