// 中/英文界面文案表
//
// 只有一张表（X-macro），中英两列并排写，加一句就加一行 —— 两列长度不等
// 编译器直接报错，不会出现「英文界面少半句」这种只有真机才看得出的问题。
//
// ⚠️ 绘制时一律现取 T()，**不许把返回的指针存成 static**：
// 切语言后那份缓存还是旧语言，得重启才对。
//
// ⚠️ 包含顺序：<M5Cardputer.h> 必须在 i18n.h 之前（M5GFX 模板参数里有 T）。
// 本头文件不 include 任何 M5 头，只依赖 stdint.h。
//
// ⚠️ 文案要短：`ui::cnFit` 超宽是「截断 + ..」，不是缩字号，英文往往比中文长一倍
//    （"Provider" vs "服务商"），按英文那列的量宽来写，中文这列自然够用。
// ⚠️ 这张表在 #define 里，注释行**不能**插在 X(...) 之间——行尾的反斜杠会被注释吃掉，
//    宏提前结束，报的错还完全指向别处（`STR_COUNT was not declared`）。
#pragma once
#include <stdint.h>

#define CAPCHAT_STRS(X)                                                              \
    /* ── 聊天页 ── */                                                               \
    X(S_THINKING,       "生成中",                  "Thinking")                       \
    X(S_NO_CONN,        "连接失败",                "No connection")                  \
    X(S_CONNECTING,     "连接中",                  "Connecting")                     \
    X(S_NO_WIFI_CFG,    "未配置 WiFi",             "WiFi not set")                   \
    X(S_CHAT_TIP1,      "直接打字，回车发送",      "Type a message, then ENTER")     \
    X(S_CHAT_TIP2,      "/api 配 API   /wifi 配网", "/api API   /wifi network")      \
    X(S_CHAT_TIP3,      "/new 清空   fn+;. 翻历史", "/new clear   fn+;. scroll")     \
    X(S_CHAT_TIP4,      "fn+a 设置   fn+h 帮助",   "fn+a settings   fn+h help")      \
    X(S_IME_HINT,       "拼音输入，fn+空格切英文", "Pinyin · fn+Space = English")    \
    X(S_TYPE_HINT,      "打个字，回车发送",        "Type, ENTER to send")            \
    X(S_PINYIN_TAG,     "拼",                      "PY")                             \
    X(S_ERR_NO_WIFI,    "WiFi 还没连上",           "WiFi not connected")             \
    X(S_ERR_NO_KEY,     "还没配 API key",          "No API key yet")                 \
    X(S_ERR_NO_REPLY,   "没有回复",                "No reply")                       \
    X(S_STOPPED,        "已中断",                  "Stopped")                        \
    /* ── 全局 ── */                                                                \
    X(S_CHAT_CLEARED,   "会话已清空",              "Chat cleared")                   \
    X(S_UNKNOWN_CMD,    "未知命令，试 /help",      "Unknown cmd, try /help")         \
    X(S_NO_DICT,        "没词库 · 只能打英文",     "No dict · English only")         \
    X(S_IME_CN,         "中文输入",                "Chinese input")                  \
    X(S_IME_EN,         "英文输入",                "English input")                  \
    X(S_BOOTING,        "启动中",                  "Booting")                        \
    X(S_BRAND_SUB,      "掌上 AI 终端",            "AI on your palm")                \
    /* 发给模型的系统提示词：跟着界面语言走，用户切英文就别让模型回中文了 */            \
    X(S_SYSTEM_PROMPT,                                                                 \
      "你在 M5Stack Cardputer 掌机上运行，屏幕只有 240x135。"                           \
      "回答务必简短口语化，一般不超过 60 字；除非用户明确要求详细解释。"                \
      "不要用 Markdown 表格和代码块。",                                                \
      "You run on an M5Stack Cardputer handheld with a 240x135 screen. "               \
      "Keep answers short and conversational, under 60 words unless the user asks "     \
      "for detail. No Markdown tables or code blocks, plain text only.")                \
    /* ── API 设置页 ── */                                                          \
    X(S_API_TITLE,      "API 设置",                "API Setup")                      \
    X(S_OFFLINE,        "未连网",                  "offline")                        \
    X(S_PROVIDER,       "服务商",                  "Provider")                       \
    X(S_MODEL,          "模型",                    "Model")                          \
    X(S_TEST,           "测试",                    "Test")                           \
    X(S_TEST_HINT,      "ENTER 试连一次",          "ENTER to test")                  \
    X(S_API_KEYS_HINT,  "; . 选   ENTER 切换   fn+DEL 返回",                          \
                        "; . move   ENTER change   fn+DEL back")                     \
    X(S_SWITCH_TO,      "切到 %s？",               "Switch to %s?")                  \
    X(S_KEY_KEPT,       "沿用这家已存的 key",      "Keeps this provider's key")      \
    X(S_KEY_MISSING,    "这家还没 key，切完要填",  "No key saved, fill it after")    \
    X(S_OK_CANCEL_HINT, "ENTER 确认   TAB 取消",   "ENTER ok   TAB cancel")          \
    X(S_TESTING,        "正在测试…",               "Testing…")                       \
    X(S_TEST_WAIT,      "最多等 20 秒",            "up to 20 s")                     \
    X(S_PLEASE_WAIT,    "请稍候",                  "Please wait")                    \
    X(S_MODEL_NAME,     "模型名",                  "Model name")                     \
    X(S_KEY_TIP,        "sk- 开头，控制台复制",    "starts with sk-, copy it")        \
    X(S_MODEL_TIP,      "如 deepseek-chat",        "e.g. deepseek-chat")             \
    X(S_SAVE_CANCEL,    "ENTER 保存   TAB 取消",   "ENTER save   TAB cancel")        \
    X(S_CUSTOM,         "自定义",                  "Custom")                         \
    X(S_NOT_SET,        "未填写",                  "not set")                        \
    X(S_SWITCHED,       "已切换 · 记得测试",       "Switched · test it")             \
    X(S_KEY_REJECTED,   "Key 被拒 (%d)",           "Key rejected (%d)")              \
    X(S_NO_CREDIT,      "余额不足 (402)",          "Out of credit (402)")            \
    X(S_BAD_URL,        "地址或模型不对 (404)",    "Bad URL or model (404)")         \
    X(S_UNREACHABLE,    "连不上",                  "unreachable")                    \
    X(S_TEST_OK,        "通 · %ums · %d 字",       "OK · %ums · %d chars")           \
    /* ── 配网页 ── */                                                              \
    X(S_WIFI_TITLE,     "WiFi 设置",               "WiFi Setup")                     \
    X(S_ON_NET,         "已连 %s",                 "on %s")                          \
    X(S_NOT_CONNECTED,  "未连接",                  "offline")                        \
    X(S_NOT_CONFIGURED, "未配置",                  "not set")                        \
    X(S_SCANNING,       "%c 正在扫描…",            "%c Scanning…")                   \
    X(S_SCAN_TIP,       "2~4 秒，附近网络多会慢一点", "2-4 s, slower if crowded")     \
    X(S_PLEASE_HOLD,    "稍等",                    "Please wait")                    \
    X(S_SCAN_N,         "%d 个网 · r 重扫 · fn+DEL 返回",                            \
                        "%d nets · r rescan · fn+DEL back")                          \
    X(S_PASSWORD,       "密码",                    "Password")                       \
    X(S_PWD_TIP,        "WPA2/WPA3 · 一般至少 8 位", "WPA2/WPA3 · usually 8+ chars") \
    X(S_USERNAME,       "用户名",                  "Username")                       \
    X(S_FORM_HINT1,     "ENTER 连接 · DEL 删字 · fn+DEL 返回",                       \
                        "ENTER connect · DEL erase · fn+DEL back")                   \
    X(S_FORM_HINT2,     "TAB 换行 · ENTER 连接 · fn+DEL 返回",                       \
                        "TAB next · ENTER connect · fn+DEL back")                    \
    X(S_CONNECTING_SP,  "%c 正在连接",             "%c Connecting")                  \
    X(S_CONN_FAIL,      "连不上",                  "Failed")                         \
    X(S_CONN_FAIL_TIP,  "密码/用户名多半不对；也可能信号太弱",                        \
                        "Wrong password/user, or weak signal")                      \
    X(S_EAP_TIP,        "企业网第一次握手要 5~10 秒", "Enterprise handshake 5-10 s")  \
    X(S_CONN_WAIT_HINT, "看看能不能连上",          "connecting")                     \
    X(S_FAIL_HINT,      "ENTER 重试 · fn+DEL 换一个网络",                            \
                        "ENTER retry · fn+DEL pick another")                         \
    X(S_PWD_EMPTY,      "密码不能空",              "Password is empty")              \
    X(S_NEED_BOTH,      "用户名和密码都要填",      "Username and password required") \
    X(S_CONNECTED,      "已连接",                  "Connected")                      \
    /* ── WiFi 失败原因（诊断文案）── */                                             \
    X(S_W_AUTH_EXP,     "认证过期",                "auth expired")                   \
    X(S_W_HANDSHAKE,    "四次握手超时（多半密码错）",                                 \
                        "4-way handshake timeout (password?)")                       \
    X(S_W_NO_BEACON,    "收不到信标（信号太弱）",  "no beacon (weak signal)")        \
    X(S_W_NO_SSID,      "找不到这个 WiFi",         "SSID not found")                 \
    X(S_W_AUTH_FAIL,    "认证失败（密码错）",      "auth failed (password)")         \
    X(S_W_ASSOC_FAIL,   "关联失败（路由器拒了）",  "assoc rejected by router")       \
    X(S_W_HS_TIMEOUT,   "握手超时",                "handshake timeout")              \
    X(S_W_CONN_FAIL,    "连接失败（AP 拒绝或根本不回）",                             \
                        "connect failed (AP refused)")                               \
    X(S_W_UNKNOWN,      "未知原因",                "unknown reason")                 \
    X(S_W_AUTH_BAD,     "认证失败（密码/用户名）", "auth failed (user/password)")    \
    X(S_W_LOST,         "连接被断开",              "link dropped")                   \
    X(S_W_DOWN,         "连接已断开",              "disconnected")                   \
    X(S_W_WEAK,         "信号太弱或超时",          "weak signal or timeout")         \
    X(S_W_FAIL,         "连接失败",                "connect failed")                 \
    X(S_W_EAP_INIT,     "企业认证初始化失败 %d",   "EAP init failed %d")             \
    /* ── 模型请求错误 ── */                                                        \
    X(S_E_BAD_URL,      "URL 不合法",              "bad URL")                        \
    X(S_E_UNREACHABLE,  "连不上 (%d)",             "unreachable (%d)")               \
    X(S_E_NO_BODY,      "响应里没有正文",          "empty response")                 \
    X(S_E_EMPTY,        "模型返回空内容",          "empty reply from model")         \
    X(S_E_NO_STREAM,    "拿不到数据流",            "no stream")                      \
    X(S_E_TIMEOUT,      "响应超时",                "timeout")                        \
    X(S_E_ABORTED,      "已中断",                  "stopped")                        \
    X(S_E_TOO_LONG,     "输入太长",                "input too long")                 \
    X(S_E_MODEL_LONG,   "模型名太长",              "model name too long")            \
    /* ── 帮助页 ── */                                                              \
    X(S_HELP_TITLE,     "帮助",                    "Help")                           \
    X(S_HELP_LANG,      "界面语言",                "Language")                       \
    X(S_HELP_HINT,      "TAB 翻页  ENTER 切语言  fn+DEL 返回",                       \
                        "TAB page  ENTER language  fn+DEL back")                     \
    X(S_HELP_PG,        "%d/%d",                   "%d/%d")                          \
    X(S_H1_1,           "· 直接打字，ENTER 发送",  "* Type, ENTER sends")            \
    X(S_H1_2,           "· 生成中随便按个键就停",  "* Any key stops generation")     \
    X(S_H1_3,           "· fn+空格 切中/英输入",   "* fn+Space toggles CN/EN")       \
    X(S_H1_4,           "· fn+;. 翻历史",          "* fn+;. scroll history")         \
    X(S_H1_5,           "· 状态条：WiFi/模型/电量", "* Top bar: WiFi/model/battery") \
    X(S_H2_1,           "· fn+a   API 设置",       "* fn+a  API setup")              \
    X(S_H2_2,           "· fn+w   配置 WiFi",      "* fn+w  WiFi setup")             \
    X(S_H2_3,           "· fn+h   本页帮助",       "* fn+h  this page")              \
    X(S_H2_4,           "· fn+n   清空会话",       "* fn+n  clear chat")             \
    X(S_H2_5,           "· 斜杠：/api /wifi /help /lang",                           \
                        "* type /api /wifi /help /lang")                             \
    X(S_H3_1,           "· 打字母是拼音，1-4 选字", "* Letters = pinyin, 1-4 pick")   \
    X(S_H3_2,           "· ; . 移动，TAB 翻页",    "* ; . move, TAB next page")       \
    X(S_H3_3,           "· 空格上屏，DEL 删拼音",  "* Space commits, DEL erases")     \
    X(S_H3_4,           "· 斜杠 / 开头强制英文",   "* Leading / forces English")      \
    X(S_H3_5,           "· 装词库：电脑跑 flash_pydict.py",                          \
                        "* Dict: run flash_pydict.py on PC")                         \
    X(S_NONE,           "",                        "")

namespace i18n {

enum Str : uint16_t {
#define AS_ENUM(id, zh, en) id,
    CAPCHAT_STRS(AS_ENUM)
#undef AS_ENUM
    STR_COUNT
};

enum Lang : uint8_t { LANG_ZH = 0, LANG_EN = 1 };

// 从 NVS 读上次选的语言（setup 里调一次）
void load();

Lang lang();
void setLang(Lang l);
void toggleLang();
const char* langName();      // 当前语言的自称："中文" / "English"

// 取当前语言的文案。**不要缓存返回值**。
const char* T(Str id);

}  // namespace i18n
