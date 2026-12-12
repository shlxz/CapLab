#include "i18n.h"

#include <Preferences.h>

namespace i18n {

// 两列并排，索引与 enum Str 一一对应。加文案只改 i18n.h 那一张表。
static const char* const ZH[] = {
#define AS_ZH(id, zh, en) zh,
    CAPCHAT_STRS(AS_ZH)
#undef AS_ZH
};

static const char* const EN[] = {
#define AS_EN(id, zh, en) en,
    CAPCHAT_STRS(AS_EN)
#undef AS_EN
};

// 编译期兜底：两列数量必须一致（X-macro 保证，这里再挡一次手抖）
static_assert(sizeof(ZH) / sizeof(ZH[0]) == STR_COUNT, "ZH 列数量不对");
static_assert(sizeof(EN) / sizeof(EN[0]) == STR_COUNT, "EN 列数量不对");

static Lang s_lang = LANG_ZH;

void load() {
    Preferences p;
    if (!p.begin("capchat", true)) return;
    const uint8_t v = p.getUChar("lang", 0);
    p.end();
    s_lang = (v == 1) ? LANG_EN : LANG_ZH;
}

Lang lang() { return s_lang; }

void setLang(Lang l) {
    s_lang = l;
    Preferences p;
    if (!p.begin("capchat", false)) return;
    p.putUChar("lang", (uint8_t)l);
    p.end();
    Serial.printf("LANG %s\n", langName());
}

void toggleLang() { setLang(s_lang == LANG_EN ? LANG_ZH : LANG_EN); }

const char* langName() { return s_lang == LANG_EN ? "English" : "中文"; }

const char* T(Str id) {
    if ((uint16_t)id >= (uint16_t)STR_COUNT) return "";
    return s_lang == LANG_EN ? EN[id] : ZH[id];
}

}  // namespace i18n
