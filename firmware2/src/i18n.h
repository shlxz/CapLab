// CAP LAB 双语言字符串表 —— 所有界面文案的唯一来源
// 加文案时只改这里；中英两列必须一一对应，编译期 static_assert 会校验长度。
#pragma once
#include <stdint.h>

#define CAPLAB_STRINGS(X) \
    X(S_MENU_CAPTURE, "采集遥控", "Capture") \
    X(S_MENU_SCAN, "频谱扫描", "Spectrum") \
    X(S_MENU_NFC, "读卡收录", "NFC Read") \
    X(S_MENU_EMU, "卡片模拟", "Emulate") \
    X(S_MENU_INFO, "系统信息", "System") \
    X(S_MENU_HELP, "操作帮助", "Help") \
    X(S_SUB_CAPTURE, "学习/重放", "Learn / Replay") \
    X(S_SUB_SCAN, "信号强度", "RSSI level") \
    X(S_SUB_NFC, "NFC 标签", "NFC tags") \
    X(S_SUB_EMU, "变成一张卡", "Act as a tag") \
    X(S_SUB_INFO, "状态诊断", "Diagnostics") \
    X(S_SUB_HELP, "按 H 查看", "Press H") \
    X(S_SB_MAIN, "主控", "Home") \
    X(S_TX_UNLOCKED, "发射已解锁", "TX armed") \
    X(S_TX_LOCKED, "发射已锁定", "TX locked") \
    X(S_HINT_MENU_L, "ENTER 进入    ; . 上下", "ENTER Open    ; . Move") \
    X(S_HINT_MENU_R, "1-6 直选", "1-6 Go") \
    X(S_SB_KEYS, "按键说明", "Keys") \
    X(S_COL_GLOBAL, "通用键", "Global") \
    X(S_COL_APP, "专用键", "Screen") \
    X(S_H_HELP, "随时帮助", "Help") \
    X(S_H_CONFIRM, "确认", "Confirm") \
    X(S_H_SPACE, "空格", "Space") \
    X(S_H_ONOFF, "开 / 停", "On / Off") \
    X(S_H_UPDOWN, "上下选", "Up/Down") \
    X(S_H_BACK, "返回", "Back") \
    X(S_H_DIRECT, "切频段", "Switch band") \
    X(S_H_LIB, "卡库", "Library") \
    X(S_H_DEL, "删除", "Delete") \
    X(S_H_BUILTIN, "内置卡", "Built-in") \
    X(S_H_CONTENT, "内容 / UID", "Text / UID") \
    X(S_H_REPLAY, "重放 / 清空", "Replay/Clr") \
    X(S_H_TX, "发射开关", "TX toggle") \
    X(S_HINT_HELP_L, "G 切换中英", "G Language") \
    X(S_HINT_HELP_R, "H / DEL 返回", "H / DEL Back") \
    X(S_NO_SIGNAL, "暂无信号", "No signal") \
    X(S_LISTENING, "正在监听", "Listening") \
    X(S_NOISE_ANT, "只有噪声·检查天线", "Noise - check antenna") \
    X(S_RAW_WAVE, "原始波形", "Raw waveform") \
    X(S_NO_CAPTURE, "还没有采集", "No capture yet") \
    X(S_PRESS_CAPTURE, "按 ENTER 开始采集", "Press ENTER to capture") \
    X(S_HINT_CAP_STOP, "ENTER 停止   R 重放  C 清空", "ENTER Stop  R Play  C Clr") \
    X(S_HINT_CAP_GO, "ENTER 采集   R 重放  C 清空", "ENTER Rec   R Play  C Clr") \
    X(S_HINT_BACK, "DEL 返回", "DEL Back") \
    X(S_PEAK, "峰值", "Peak") \
    X(S_SCANNING, "扫描中", "Scanning") \
    X(S_PAUSED, "已暂停", "Paused") \
    X(S_HINT_SCAN, "ENTER 暂停  C 清峰值  DEL 返回", "ENTER Pause  C Clr Peak  DEL Back") \
    X(S_READY, "就绪", "Ready") \
    X(S_SAVING, "收录中", "Saving") \
    X(S_READ_OK, "已读到", "Read OK") \
    X(S_ERROR, "故障", "Error") \
    X(S_NFC_OFF, "NFC 未就绪", "NFC offline") \
    X(S_WAIT_CARD, "正在等卡", "Waiting for card") \
    X(S_PLACE_TAG, "把卡贴在读卡区", "Place tag on back") \
    X(S_AUTO_SAVE, "读到会自动收录", "Auto-saves on read") \
    X(S_TRIES, "已找 %u 次", "Tries: %u") \
    X(S_HINT_WAIT, "DEL 返回    ENTER 取消", "DEL Back   ENTER Cancel") \
    X(S_NO_TIMEOUT, "不贴就一直等", "No timeout") \
    X(S_PLACE_TAG_BIG, "请贴卡", "Place tag") \
    X(S_BACK_SIDE, "背面感应 · 读到自动收录", "Back antenna - auto-save") \
    X(S_HINT_NFC, "ENTER 收录    空格 重扫", "ENTER Save   SPACE Rescan") \
    X(S_D_READ, "D 读取内容", "D Read NDEF") \
    X(S_NO_NDEF, "无 NDEF 内容", "No NDEF") \
    X(S_HINT_NFC_FOUND, "ENTER 收录此卡    D 读内容", "ENTER Save   D Read NDEF") \
    X(S_N_CARDS, "%d 张", "%d cards") \
    X(S_NO_CARDS, "还没有卡片", "No cards yet") \
    X(S_GO_NFC, "去读卡屏，贴卡后按 ENTER 收录", "NFC Read screen, press ENTER") \
    X(S_HINT_LIB, "ENTER 使用  D 删除  ; . 上下", "ENTER Use  D Del  ; . Move") \
    X(S_EMU_ACTIVE, "正在被读取", "Being read") \
    X(S_EMU_READY, "读卡器已靠近", "Reader near") \
    X(S_EMU_ERROR, "模拟出错", "Emu error") \
    X(S_EMU_IDLE, "等待手机靠近", "Waiting for phone") \
    X(S_EMU_ON, "模拟中", "Emulating") \
    X(S_EMU_OFF, "已停止", "Stopped") \
    X(S_HITS, "已读 %u 次", "Read %u times") \
    X(S_CONTENT, "内容", "Content") \
    X(S_CLONE_BYTES, "克隆卡  %u 字节", "Clone  %u bytes") \
    X(S_HINT_EMU_LIB, "ENTER 开关  L 卡库  B 内置", "ENTER On/Off  L Lib  B Def") \
    X(S_HINT_EMU_DEF, "ENTER 开关  N 内容  U 换号", "ENTER On/Off  N Text U UID") \
    X(S_OK_VER, "正常  v%s", "OK  v%s") \
    X(S_NOT_FOUND, "未检测到", "Not found") \
    X(S_RF_STATE, "射频状态", "RF state") \
    X(S_IDLE, "未接收", "Idle") \
    X(S_BAND, "频段", "Band") \
    X(S_ARMED, "已解锁", "Armed") \
    X(S_LOCKED, "已锁定", "Locked") \
    X(S_NFC_CHIP, "NFC 芯片", "NFC chip") \
    X(S_OK, "正常", "OK") \
    X(S_NO_ID, "无 ID", "No ID") \
    X(S_BATTERY, "电池", "Battery") \
    X(S_UPTIME, "运行时间", "Uptime") \
    X(S_HINT_INFO_LOCK, "T 锁定发射    DEL 返回", "T Lock TX    DEL Back") \
    X(S_HINT_INFO_UNLOCK, "T 解锁发射    DEL 返回", "T Unlock TX    DEL Back") \
    X(S_STOPPED_FOR_NFC, "已停止模拟，切到读卡", "Emu stopped for NFC") \
    X(S_CAPTURE_DONE, "采集完成", "Capture done") \
    X(S_GOT_RAW, "采到原始波形", "Got raw waveform") \
    X(S_NO_SIG, "没收到信号", "No signal") \
    X(S_TX_LOCK_HINT, "发射已锁定 · 信息屏按 T", "TX locked - press T in Info") \
    X(S_NOTHING_REPLAY, "没有可重放的数据", "Nothing to replay") \
    X(S_REPLAYED, "已重放", "Replayed") \
    X(S_PLACE_AUTO, "把卡贴在读卡区，读到自动收录", "Place tag - auto-saves") \
    X(S_CANCELLED, "已取消收录", "Cancelled") \
    X(S_MIFARE_NO, "MIFARE Classic 无法克隆", "MIFARE Classic: no clone") \
    X(S_TAG_UNSUPPORTED, "这种卡暂不支持", "Tag not supported") \
    X(S_READ_FAIL, "读取失败，请把卡贴稳", "Read failed, hold still") \
    X(S_LIB_FULL, "卡库已满（最多 8 张）", "Library full (max 8)") \
    X(S_SAVE_FAIL, "已读到但保存失败", "Read OK, save failed") \
    X(S_SAVED_N, "已收录第 %d 张 · 共 %d 张", "Saved #%d - total %d") \
    X(S_EMU_STOPPED, "已停止模拟", "Emu stopped") \
    X(S_EMU_STARTED, "模拟已开 · 手机贴上来", "Emu on - tap phone") \
    X(S_USING_CARD, "正在用第 %d 张", "Using card #%d") \
    X(S_DELETED, "已删除", "Deleted") \
    X(S_CLONE_MODE, "克隆模式下请按 B 回内置卡", "Clone mode: press B") \
    X(S_BACK_BUILTIN, "已切回内置卡", "Back to built-in") \
    X(S_TX_ARM_ANT, "发射已解锁 · 装好天线", "TX armed - fit antenna") \
    X(S_CAP_CLEARED, "已清空采集", "Capture cleared") \
    X(S_NOISE_ONLY_ANT, "只有底噪 · 检查天线", "Noise only - check antenna") \
    X(S_NOISE_ONLY, "只有噪声", "Noise only") \
    X(S_TX_LOCKED_HINT, "TX 已锁定", "TX locked") \
    X(S_NO_DATA, "没有数据", "No data") \
    X(S_RMT_FAIL, "RMT 失败", "RMT failed") \
    X(S_SEND_FAIL, "发送失败", "Send failed") \
    X(S_LANG_TOAST, "界面已切换为中文", "Language: English") \
    X(S_BOOT_POWER, "正在启动射频...", "powering cap...") \
    X(S_BOOT_READY, "就绪", "ready") \
    X(S_BOOT_NFC_OFF, "就绪（NFC 离线）", "ready (nfc offline)") \
    /* ── 2.0 桌面 / App 框架 ───────────────────────── */ \
    X(S_NONE, "", "") \
    X(S_SB_HOME, "桌面", "Home") \
    X(S_SB_UNITS, "Unit", "Units") \
    X(S_APP_RF, "射频", "Radio") \
    X(S_APP_NFC, "NFC", "NFC") \
    X(S_APP_ENV, "环境", "ENV") \
    X(S_APP_IR, "红外", "IR") \
    X(S_APP_TOF, "测距", "ToF") \
    X(S_APP_DASH, "仪表盘", "Dash") \
    X(S_APP_SETTINGS, "设置", "Setup") \
    X(S_APP_DIAG, "诊断", "Diag") \
    X(S_SUB_RF, "采集/重放", "Capture/Play") \
    X(S_G_NFC, "读卡/模拟", "Read/Emulate") \
    X(S_SUB_ENV, "温湿气压", "Temp/Hum") \
    X(S_SUB_IR, "学习/发射", "Learn/Send") \
    X(S_SUB_TOF, "激光测距", "Laser ToF") \
    X(S_SUB_DASH, "同屏仪表", "Two units") \
    X(S_DASH_H, "湿度", "Hum") \
    X(S_DASH_P, "气压", "Press") \
    X(S_SUB_SETTINGS, "屏幕语言", "Screen/keys") \
    X(S_SUB_DIAG, "总线状态", "Bus/status") \
    X(S_HINT_GRID_L, "ENTER 打开    1-9 直选", "ENTER Open   1-9 Go") \
    X(S_HINT_GRID_R, "H 帮助  G 语言", "H Help  G Lang") \
    X(S_HINT_APP, "DEL 返回    H 帮助", "DEL Back   H Help") \
    X(S_ALPHA_PENDING, "这一格还没接功能", "Nothing here yet") \
    /* ── 设置 ──────────────────────────────────────── */ \
    X(S_SET_BRIGHT, "亮度", "Brightness") \
    X(S_SET_VOLUME, "音量", "Volume") \
    X(S_SET_LANG, "语言", "Language") \
    X(S_SET_TX, "发射许可", "TX permit") \
    X(S_SET_SLEEP, "自动息屏", "Auto sleep") \
    X(S_SET_RESET, "恢复出厂", "Factory reset") \
    X(S_SET_ON, "开", "On") \
    X(S_SET_OFF, "关", "Off") \
    X(S_SET_NEVER, "从不", "Never") \
    X(S_SET_ZH, "中文", "Chinese") \
    X(S_SET_EN, "English", "English") \
    X(S_SAVED, "已保存", "Saved") \
    X(S_RESET_DONE, "已恢复默认值", "Defaults restored") \
    X(S_RESET_CONFIRM, "再按 ENTER 确认恢复出厂", "ENTER again to confirm") \
    /* ── 诊断 ──────────────────────────────────────── */ \
    X(S_DIAG_I2C, "Grove 总线", "Grove bus") \
    X(S_DIAG_UNIT, "识别到 Unit", "Units found") \
    X(S_DIAG_NONE, "未接 Unit", "No unit") \
    X(S_DIAG_SCANNING, "扫描中...", "scanning...") \
    X(S_DIAG_FW, "固件", "FW ver") \
    X(S_DIAG_HEAP, "可用内存", "Free heap") \
    X(S_DIAG_UP, "运行", "Uptime") \
    X(S_DIAG_RF, "射频", "Radio") \
    X(S_DIAG_NFC, "NFC", "NFC") \
    X(S_DIAG_BAT, "电池", "Battery") \
    X(S_DIAG_RESCAN, "R 重扫总线", "R Rescan") \
    X(S_UNIT_SHT30, "SHT30 温湿度", "SHT30 temp/hum") \
    X(S_UNIT_QMP, "QMP6988 气压", "QMP6988 press") \
    X(S_UNIT_VL53, "VL53L1X 测距", "VL53L1X ToF") \
    X(S_UNIT_PBHUB, "PbHub", "PbHub") \
    X(S_UNIT_UNKNOWN, "未知器件", "Unknown") \
    X(S_H_LR, "左右选", "Left/Right") \
    X(S_H_NUM, "打开格子", "Open cell") \
    /* ── Unit 读数页 ───────────────────────────────── */ \
    X(S_ENV_TEMP, "温度", "Temp") \
    X(S_ENV_HUM, "湿度", "Humidity") \
    X(S_ENV_PRESS, "气压", "Pressure") \
    X(S_ENV_ALT, "海拔", "Altitude") \
    X(S_ENV_SAMPLES, "采样 %u 次", "%u samples") \
    X(S_UNIT_MISSING, "没找到 Unit", "Unit not found") \
    X(S_UNIT_PLUG_HINT, "插到 Grove 口，按 R 重扫", "Plug to Grove, press R") \
    X(S_TOF_RANGE, "距离", "Range") \
    X(S_TOF_WEAK, "信号弱", "Weak signal") \
    X(S_TOF_FAR, "超量程", "Out of range") \
    X(S_TOF_WAIT, "测量中", "Measuring") \
    X(S_TOF_AVG, "均值", "avg") \
    X(S_TOF_5AVG, "5 次滑动平均", "5-sample avg") \
    X(S_UNIT_ONLINE, "在线", "online") \
    X(S_UNIT_OFFLINE, "离线", "offline") \
    X(S_DASH_HINT, "ENV III + ToF 同屏", "ENV III + ToF") \
    /* ── 2.0 射频页 ────────────────────────────────── */ \
    X(S_TAB_SCAN, "频谱", "Spectrum") \
    X(S_TAB_CAP, "采集", "Capture") \
    X(S_RF_NO_CAP, "Cap 未就绪", "Cap not ready") \
    X(S_RF_EDGES, "边沿", "Edges") \
    X(S_RF_BASE, "基准", "Base") \
    X(S_RF_REPS, "重复", "Reps") \
    X(S_RF_SEGS, "段", "segs") \
    X(S_RF_BITS, "位", "bits") \
    X(S_RF_KEEP8S, "8 秒后自动停", "auto-stop in 8s") \
    X(S_RF_NO_EDGE, "还没收到边沿 · 按一下遥控器", "No edges yet - press a remote") \
    X(S_RF_LEFT, "剩 %us", "%us left") \
    X(S_HINT_RF_ARMED, "ENTER 停止  R 重放  C 清空", "ENTER Stop  R Play  C Clr") \
    X(S_RF_LISTEN, "守候中", "Listening") \
    X(S_RF_STOPPED, "已停止", "Stopped") \
    X(S_HINT_RF_SCAN, "ENTER 暂停  C 清峰  < > 换页", "ENTER Pause  C Clr  < > Tab") \
    X(S_HINT_RF_CAP, "ENTER 采集  R 重放  C 清空", "ENTER Rec  R Play  C Clr") \
    X(S_RF_NEED_TX, "先在设置里打开发射许可", "Enable TX in Setup first") \
    /* ── 2.0 NFC 页 ────────────────────────────────── */ \
    X(S_NFC_UID, "UID", "UID") \
    X(S_NFC_KIND, "类型", "Type") \
    X(S_NFC_CAP, "容量", "Size") \
    X(S_NFC_LIB, "卡库", "Library") \
    X(S_NFC_EMU, "模拟", "Emulate") \
    X(S_NFC_SCANNING, "扫卡中", "Scanning") \
    X(S_NFC_SAVED, "已收录", "Saved") \
    X(S_NFC_SLOT, "第 %d/%d 张", "#%d of %d") \
    X(S_HINT_NFC_MAIN, "ENTER 收录  E 模拟  L 卡库", "ENTER Save  E Emu  L Lib") \
    X(S_HINT_NFC_EMU, "ENTER 收录  E 停模拟  L 卡库", "ENTER Save  E Stop  L Lib") \
    X(S_HINT_NFC_LIB, "; . 选  ENTER 用  D 删  L 关", "; . Move  ENTER Use  D Del  L Close") \
    X(S_NFC_LIB_EMPTY, "卡库是空的", "Library empty") \
    X(S_NFC_NO_TAG, "还没读到卡", "No tag yet") \
    X(S_NFC_EMU_START, "模拟已开 · 手机贴上来", "Emu on - tap phone") \
    X(S_NFC_EMU_STOP, "模拟已停", "Emu off") \
    X(S_NFC_UNSUPPORTED, "这张卡不能克隆", "Not clonable") \
    X(S_NFC_MIFARE, "MIFARE Classic 克隆不了", "MIFARE Classic: no clone") \
    /* ── 2.0 红外页 ────────────────────────────────── */ \
    X(S_IR_LEARN, "学习", "Learn") \
    X(S_IR_SEND, "发射", "Send") \
    X(S_IR_NO_CODE, "还没学到码", "No code learned") \
    X(S_IR_POINT, "对着设备按遥控器", "Point the remote here") \
    X(S_IR_GOT, "已学到", "Learned") \
    X(S_IR_SENT, "已发射", "Sent") \
    X(S_IR_TX_FAIL, "发射失败", "Send failed") \
    X(S_IR_PULSES, "脉冲", "Pulses") \
    X(S_IR_ADDR, "地址", "Addr") \
    X(S_IR_CMD, "命令", "Cmd") \
    X(S_IR_PROTO, "协议", "Proto") \
    X(S_IR_RAW, "原始", "Raw") \
    X(S_IR_TX_LOCKED, "发射许可没开", "TX not armed") \
    X(S_HINT_IR_LEARN, "ENTER 重新学  S 发射", "ENTER Re-learn  S Send") \
    X(S_HINT_IR_IDLE, "ENTER 开始学习", "ENTER Learn") \
    /* ── 2.0 关于页 ────────────────────────────────── */ \
    X(S_APP_ABOUT, "关于", "About") \
    X(S_SUB_ABOUT, "版本/硬件", "Version/hardware") \
    X(S_ABOUT_HW, "已接硬件", "Hardware") \
    X(S_ABOUT_TIP, "仅限自有设备与授权测试", "Own devices / authorised use only") \
    X(S_ABOUT_LANG, "中英双语 · G 切换", "Bilingual - G toggles") \
    /* ── 2.0 帮助页补充键位 ────────────────────────── */ \
    X(S_H_LANG, "切换中英", "Language") \
    X(S_H_RESEND, "重放 / 重扫", "Replay/Scan") \
    X(S_H_CLEAR, "清空 / 清峰", "Clear") \
    X(S_H_EMU2, "模拟开关", "Emulate") \
    X(S_H_SEND, "发射红外", "Send IR") \
    X(S_H_TAB, "频谱 / 采集", "Spectrum / Capture")

namespace i18n {
enum Str : uint16_t {
#define CAPLAB_ROW(id, zh, en) id,
    CAPLAB_STRINGS(CAPLAB_ROW)
#undef CAPLAB_ROW
    S_COUNT
};

extern bool english;              // true = English
const char* t(Str s);            // 取当前语言的文案
inline bool isEn() { return english; }
inline void setEn(bool e) { english = e; }
inline const char* tag() { return english ? "EN" : "中"; }
}  // namespace i18n

#define T(id)  i18n::t(i18n::id)   // 传枚举名
#define TV(e)  i18n::t(e)         // 传枚举变量
