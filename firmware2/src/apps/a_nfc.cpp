// NFC App：读卡 / 收录 / 模拟 / 卡库
//
// 一个页面四件事，靠状态机串起来：
//   IDLE  → 每 180 ms 轮询一次（clonePoll 单次握手，失败立刻返回，不阻塞 UI）
//   FOUND → 停轮询，显示卡信息，等你决定收不收录
//   EMU   → 芯片切到被动目标模式，此时**不能**再轮询，否则互相打架
//   LIB   → 卡库列表，选一张直接换过去
//
// 与 1.5.1 的最大区别：这里不再"读到就自动收"，而是读到先展示、
// ENTER 才写 NVS。理由是 2.0 的卡库容量固定 8 格，误触一次就顶掉一张。
#include <M5Cardputer.h>
#include <string.h>

#include "cfg.h"
#include "core/app.h"
#include "core/chrome.h"
#include "i18n.h"
#include "legacy/nfc_reader.h"
#include "ui.h"

namespace app_nfc {

using core::AppId;

static nfc::Tag  s_tag;
static bool      s_found = false;
static bool      s_lib = false;
static int       s_libSel = 0;
static uint32_t  s_nextPoll = 0;
static uint32_t  s_tries = 0;
// 反馈统一走全局 toast。等待态这块屏没有位置放状态行，早先只把文字塞进
// 一个静态缓冲却从没画出来 —— 空卡库按 E、存卡、删卡、保存失败全是
// 「按了没反应」。
static void say(const char* m, uint16_t col) { ui::toast(m, col); }

static void uidText(const nfc::Tag& t, char* buf, size_t n) {
    size_t o = 0;
    buf[0] = 0;
    for (int i = 0; i < t.uidLen && o + 4 < n; ++i) {
        o += (size_t)snprintf(buf + o, n - o, i ? " %02X" : "%02X", t.uid[i]);
    }
}

void enter() {
    nfc::begin();
    // 模拟会独占芯片，进页面先让位（否则轮询永远扫不到卡，看着像坏了）
    if (nfc::emuRunning()) {
        nfc::emuStop();
        say(T(S_STOPPED_FOR_NFC), cfg::WARN);
    }
    s_found = false;
    s_lib = false;
    s_tries = 0;
    s_nextPoll = 0;
}

void leave() {
    if (nfc::emuRunning()) nfc::emuStop();
    s_lib = false;
}

void tick(uint32_t now) {
    if (core::nav::current() != AppId::NFC) return;
    if (s_lib) return;
    if (nfc::emuRunning()) return;   // 模拟中不轮询
    if (s_found) return;             // 已经抓到一张，停下来等人决定
    if (now < s_nextPoll) return;

    s_nextPoll = now + 180;
    ++s_tries;
    if (nfc::clonePoll(s_tag)) {
        s_found = true;
        say(T(S_READ_OK), cfg::OK);
    }
}

// ── 绘制 ────────────────────────────────────────────────
static void drawLib() {
    const int n = nfc::libCount();
    const int cur = nfc::libCurrent();

    ui::small(10, 20, cfg::MUTED, T(S_NFC_LIB));

    if (n == 0) {
        ui::cn(10, 48, cfg::MUTED, T(S_NFC_LIB_EMPTY));
        chrome::hint(i18n::S_HINT_NFC_LIB);
        return;
    }

    // 8 张卡竖向排不下（每行 12 px 也只有 8 行），改成两列各 4 行
    for (int i = 0; i < n; ++i) {
        const nfc::Tag* t = nfc::libGet(i);
        if (!t) continue;
        const int col = i / 4, row = i % 4;
        const int x = 10 + col * 116;
        const int y = 34 + row * 17;
        const bool sel = (i == s_libSel);

        if (sel) {
            ui::panel(x - 4, y - 3, 112, 16, cfg::SURFACE2, cfg::LINE, 3);
            ui::fill(x - 3, y - 1, 2, 12, cfg::ACCENT);
        }

        char buf[32];
        uidText(*t, buf, sizeof(buf));
        // 只显示后 3 字节，一行放得下；完整 UID 在选中行下面单独显示
        const char* tail = buf;
        const int len = (int)strlen(buf);
        if (len > 11) tail = buf + (len - 11);

        ui::smallFit(x, y, 74, sel ? cfg::TEXT : cfg::MUTED, tail);
        if (i == cur) ui::fill(x + 78, y + 2, 4, 4, cfg::OK);
    }

    const nfc::Tag* st = nfc::libGet(s_libSel);
    if (st) {
        char buf[48];
        snprintf(buf, sizeof(buf), "%s   %u B", nfc::tagTypeName(st->typeCode), (unsigned)st->userLen);
        ui::cnFit(10, 102, 220, cfg::ACCENT, buf);
    }

    chrome::hint(i18n::S_HINT_NFC_LIB);
}

static void drawEmu(uint32_t now) {
    const bool run = nfc::emuRunning();

    // 大标签 + 状态点：一眼看出现在是不是在骗读卡器
    ui::dot(14, 33, 4, run ? cfg::OK : cfg::DIM);
    ui::cnBig(24, 26, run ? cfg::OK : cfg::DIM, run ? T(S_EMU_ON) : T(S_EMU_OFF));

    char buf[48];
    snprintf(buf, sizeof(buf), "%s %u", T(S_HITS), (unsigned)nfc::emuHits());
    ui::textRight(230, 30, cfg::MUTED, buf);

    // 被读的瞬间闪一下，手机贴上去时能看见反馈
    if (run && nfc::emuFrames() && (now / 150) % 2 == 0) {
        ui::canvas.drawCircle(212, 33, 6, cfg::OK);
        ui::canvas.drawCircle(212, 33, 4, ui::shade(cfg::OK, 60));
    }

    ui::panel(10, 52, 220, 24, cfg::SURFACE, cfg::LINE, 3);
    ui::smallFit(17, 58, 206, cfg::MUTED, nfc::emuUidText());

    ui::cnFit(10, 84, 220, cfg::DIM, nfc::cloneSummary());

    chrome::hint(i18n::S_HINT_NFC_EMU);
}

void render(uint32_t now) {
    chrome::begin(AppId::NFC, "ST25R3916");

    if (!nfc::ready()) {
        ui::cn(10, 44, cfg::MUTED, T(S_NFC_OFF));
        ui::small(10, 64, cfg::DIM, nfc::lastError());
        chrome::hint(i18n::S_HINT_APP);
        return;
    }

    if (s_lib) {
        drawLib();
        ui::drawToast(now);
        return;
    }

    if (nfc::emuRunning()) {
        drawEmu(now);
        ui::drawToast(now);
        return;
    }

    if (s_found) {
        char buf[48];

        // 卡类型做成胶囊，和红外页的协议标签同一套语言
        const char* tn = nfc::tagTypeName(s_tag.typeCode);
        const int tw = ui::cnWidth(tn) + 14;
        ui::panel(10, 20, tw, 15, ui::shade(cfg::ACCENT, 22), cfg::ACCENT, 7);
        ui::cn(17, 21, cfg::ACCENT, tn);

        // UID 用等宽 16px：读卡时最想核对的就是它
        uidText(s_tag, buf, sizeof(buf));
        ui::canvas.setFont(&fonts::Font2);
        ui::text(10, 42, cfg::TEXT, buf);

        snprintf(buf, sizeof(buf), "%s %u B", T(S_NFC_CAP), (unsigned)s_tag.userLen);
        ui::cn(10, 64, cfg::MUTED, buf);

        if (s_tag.userLen) {
            const bool can = nfc::supported(s_tag);
            ui::dot(15, 85, 3, can ? cfg::OK : cfg::DANGER);
            ui::cnFit(22, 79, 206, can ? cfg::OK : cfg::DANGER,
                      can ? T(S_READ_OK) : T(S_NFC_UNSUPPORTED));
        }

        chrome::hint(i18n::S_HINT_NFC_MAIN);
        ui::drawToast(now);
        return;
    }

    // 等待态
    ui::cnBig(10, 28, cfg::TEXT, T(S_PLACE_TAG));
    ui::cn(10, 56, cfg::MUTED, T(S_BACK_SIDE));

    char buf[40];
    snprintf(buf, sizeof(buf), T(S_TRIES), (unsigned)s_tries);
    ui::small(10, 76, cfg::MUTED, buf);

    // 不定长进度条：一段亮块来回滑，证明轮询还在跑（卡了会停住）
    {
        const int bw = 44, track = 220, span = track - bw;
        const int ph = (int)((now / 9) % (2 * span));
        const int bx = 10 + (ph < span ? ph : 2 * span - ph);
        ui::fill(10, 96, track, 4, cfg::TRACK);
        ui::fill(bx, 96, bw, 4, cfg::ACCENT);
    }

    chrome::hint(i18n::S_HINT_NFC_MAIN);
    ui::drawToast(now);
}

// ── 按键 ────────────────────────────────────────────────
static void saveFound() {
    // 还没读到卡就按 ENTER：以前是直接 return，用户看到的是完全没反应。
    if (!s_found) {
        say(T(S_NFC_NO_TAG), cfg::MUTED);
        return;
    }
    if (!nfc::supported(s_tag)) {
        // SAK 0x08 / 0x09 / 0x18 都是 MIFARE Classic 家族：没有 Crypto1，
        // 读不出扇区数据，也模拟不了。单独说清楚，免得被当成固件坏了。
        const bool classic = (s_tag.sak == 0x08 || s_tag.sak == 0x09 || s_tag.sak == 0x18);
        say(classic ? T(S_NFC_MIFARE) : T(S_NFC_UNSUPPORTED), cfg::DANGER);
        return;
    }
    if (!nfc::cloneApply(s_tag)) {
        say(T(S_NFC_UNSUPPORTED), cfg::DANGER);
        return;
    }
    if (!nfc::cloneSave()) {
        say(T(S_SAVE_FAIL), cfg::DANGER);
        return;
    }
    char buf[48];
    snprintf(buf, sizeof(buf), T(S_SAVED_N), nfc::libCount(), nfc::libCount());
    say(buf, cfg::OK);
    s_found = false;
    s_nextPoll = millis() + 300;
}

bool key(const core::KeyEvent& ev) {
    if (s_lib) {
        const int n = nfc::libCount();
        if (ev.type == core::KeyEvent::UP || ev.type == core::KeyEvent::LEFT) {
            if (n) s_libSel = (s_libSel + n - 1) % n;
            return true;
        }
        if (ev.type == core::KeyEvent::DOWN || ev.type == core::KeyEvent::RIGHT) {
            if (n) s_libSel = (s_libSel + 1) % n;
            return true;
        }
        if (ev.type == core::KeyEvent::ENTER) {
            if (nfc::libSelect(s_libSel)) {
                char buf[40];
                snprintf(buf, sizeof(buf), T(S_USING_CARD), s_libSel + 1);
                say(buf, cfg::OK);
            } else {
                say(T(S_NFC_LIB_EMPTY), cfg::MUTED);
            }
            return true;
        }
        if (ev.isCharCI('d')) {
            if (nfc::libRemove(s_libSel)) {
                if (s_libSel >= nfc::libCount() && s_libSel > 0) --s_libSel;
                say(T(S_DELETED), cfg::MUTED);
            } else {
                say(T(S_NFC_LIB_EMPTY), cfg::MUTED);
            }
            return true;
        }
        if (ev.isCharCI('l')) {
            s_lib = false;
            return true;
        }
        return false;
    }

    if (ev.type == core::KeyEvent::ENTER) {
        if (nfc::emuRunning()) return false;   // 交给下面的 E 处理
        saveFound();
        return true;
    }

    if (ev.isCharCI('e')) {
        if (nfc::emuRunning()) {
            nfc::emuStop();
            say(T(S_NFC_EMU_STOP), cfg::MUTED);
            s_nextPoll = millis() + 400;
        } else {
            if (nfc::libCount() == 0 && !nfc::cloneActive()) {
                say(T(S_GO_NFC), cfg::WARN);
                return true;
            }
            s_found = false;
            if (nfc::emuStart()) say(T(S_NFC_EMU_START), cfg::OK);
            else say(nfc::lastError(), cfg::DANGER);
        }
        return true;
    }

    if (ev.isCharCI('l')) {
        if (nfc::emuRunning()) nfc::emuStop();
        s_lib = true;
        s_libSel = nfc::libCurrent() >= 0 ? nfc::libCurrent() : 0;
        return true;
    }

    return false;
}

}  // namespace app_nfc
