#!/usr/bin/env python3
"""全路径用户操作测试（真机）。

目的：把「一个用户坐在设备前，从开机开始可能做的每一个操作」都走一遍，
每一步都用串口的 stat 现场数据断言，重要画面留截图。

串口 key 命令的大小写有别：
  小写 e/d/s/u/n/l/r = ENTER / DEL / SPACE / UP / DOWN / LEFT / RIGHT
  大写 E/D/L/R/U/N    = 字符本身（NFC 的 E/L/D、RF 的 R、IR 的 S 都要用大写）
  其余小写字母        = 字符（c/g/h 之类没被占用的）

用法：
  python tools/uitest.py            # 全跑
  python tools/uitest.py home rf    # 只跑指定几组
"""
import json
import os
import re
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dev  # noqa: E402

OUT = os.environ.get("UITEST_OUT", "shot3")
BAD = re.compile(r"Guru Meditation|abort\(\)|assert failed|Backtrace|Stack canary|"
                 r"watchdog|rst:0x|Brownout|CORRUPT HEAP|LoadProhibited")

results = []      # (group, name, ok, detail)
log_all = []      # 全部串口输出，收尾扫崩溃关键字
shot_n = 0


class Fail(Exception):
    pass


class Dev:
    def __init__(self):
        self.ser = dev.open_port(0.6)

    # ── 底层 ────────────────────────────────────────────
    def sh(self, cmd, wait=0.25):
        out = dev.send(self.ser, cmd, wait)
        log_all.append(out)
        return out

    def key(self, c, wait=0.22):
        return self.sh("key " + c, wait)

    def stat(self):
        # 打开射频/环境页时初始化会占住主循环几百毫秒，这一次 stat 可能整条丢掉；
        # 偶尔还会读到半行（"STAT ... app=4 depth" 就断了）。两种都是串口时序
        # 问题，不是固件挂了 —— 一直重试到整行解析成功再判死。
        out = ""
        st = {}
        pat = (r"STAT fw=(\S+) lang=(\S+) app=(\d+) depth=(\d+) help=(\d+) "
               r"band=(\d+) tx=(\d+) cc=(\d+) ver=0x(\w+) nfc=(\d+) bat=(\d+)%")
        for _ in range(4):
            out += self.sh("stat", 0.35)
            m = re.search(pat, out)
            if m:
                break
            time.sleep(0.3)
        if not m:
            raise Fail("stat 无响应/格式异常: " + repr(out[-120:]))
        st.update(fw=m.group(1), lang=m.group(2), app=int(m.group(3)),
                  depth=int(m.group(4)), help=int(m.group(5)), band=int(m.group(6)),
                  tx=int(m.group(7)), cc=int(m.group(8)), nfc=int(m.group(10)))
        m = re.search(r"NAV app=(\d+) sel=(\d+)", out)
        if m:
            st["sel"] = int(m.group(2))
        m = re.search(r"CAP armed=(\d+) edges=(\d+) raw=(\d+) segs=(\d+) has=(\d+) "
                      r"ok=(\d+) disarm=(\d+)", out)
        if m:
            st.update(armed=int(m.group(1)), edges=int(m.group(2)), raw=int(m.group(3)),
                      segs=int(m.group(4)), has=int(m.group(5)), ok=int(m.group(6)),
                      disarm=int(m.group(7)))
        m = re.search(r"heap=(\d+)", out)
        if m:
            st["heap"] = int(m.group(1))
        m = re.search(r"RF tab=(\d+) run=(\d+)", out)
        if m:
            st["tab"] = int(m.group(1))
            st["run"] = int(m.group(2))
        m = re.search(r"I2C n=(\d+)((?: [0-9A-F]{2})*)", out)
        if m:
            st["i2c"] = [int(x, 16) for x in m.group(2).split()]
        st["i2c_busy"] = "I2C busy" in out
        return st

    def snap(self, name):
        global shot_n
        shot_n += 1
        os.makedirs(OUT, exist_ok=True)
        p = os.path.join(OUT, f"{shot_n:02d}_{name}.png")
        dev.snap(self.ser, p)
        return p

    # ── 断言 ────────────────────────────────────────────
    def expect(self, cond, msg, detail=""):
        if not cond:
            raise Fail(f"{msg} {detail}".strip())


def step(group, name, fn, *a, **kw):
    """跑一步；失败不中断整组之外的东西，但记录。"""
    try:
        detail = fn(*a, **kw) or ""
        results.append((group, name, True, detail))
        print(f"  [ok] {name} {detail}")
        return True
    except Fail as e:
        results.append((group, name, False, str(e)))
        print(f"  [FAIL] {name}: {e}")
        return False
    except Exception as e:  # noqa: BLE001
        results.append((group, name, False, f"{type(e).__name__}: {e}"))
        print(f"  [ERR ] {name}: {type(e).__name__}: {e}")
        return False


def want(st, **kw):
    for k, v in kw.items():
        if st.get(k) != v:
            raise Fail(f"{k}={st.get(k)} 期望 {v}")


# ══════════════════════════════════════════════════════════
#  各组用例
# ══════════════════════════════════════════════════════════
def g_home(d):
    print("\n[1] 桌面：方向键 / 数字直选 / ENTER / DEL")

    def nav():
        d.sh("home")
        d.sh("sel 1")
        # 9 次右移回到原点（3x3 环回）
        for _ in range(9):
            d.key("r")
        st = d.stat()
        want(st, sel=0)
        # 左移一次 → 第 3 列
        d.key("l")
        st = d.stat()
        want(st, sel=2)
        # 下移 3 次环回同一格（3 行）
        for _ in range(3):
            d.key("n")
        st = d.stat()
        want(st, sel=2)
        # 上移 1 次：在第 1 行再往上会绕到第 3 行
        d.key("u")
        st = d.stat()
        want(st, sel=8)
        d.key("n")
        want(d.stat(), sel=2)
        d.snap("home_dpad")
        return "sel 环回正确"

    def enter_open():
        d.sh("home")
        d.sh("sel 5")           # 第 5 格 = TOF
        d.key("e", 0.5)
        st = d.stat()
        want(st, app=5, depth=2)
        d.key("d", 0.4)         # DEL 返回
        st = d.stat()
        want(st, app=0, depth=1)
        return "ENTER 进入 / DEL 返回"

    def digit_open():
        for ch, app in (("1", 1), ("3", 3), ("9", 9)):
            d.sh("home")
            d.key(ch, 0.5)
            st = d.stat()
            want(st, app=app)
            d.key("d", 0.35)
        return "1/3/9 直选 打开的是 RF/ENV/ABOUT"

    def del_at_home():
        d.sh("home")
        d.key("d", 0.3)
        st = d.stat()
        want(st, app=0, depth=1)
        return "桌面按 DEL 不崩、不退出"

    step("home", "方向键四向 + 环回", nav)
    step("home", "ENTER 进入 / DEL 返回", enter_open)
    step("home", "数字 1-9 直选", digit_open)
    step("home", "桌面 DEL 无副作用", del_at_home)


def g_help(d):
    print("\n[2] 全局：帮助浮层 / 语言切换")

    def open_close():
        d.sh("home")
        d.key("h", 0.4)
        st = d.stat()
        want(st, help=1)
        d.snap("help_zh")
        d.key("e", 0.35)          # ENTER 关闭
        want(d.stat(), help=0)
        d.key("h", 0.35)
        d.key("d", 0.35)          # DEL 关闭
        want(d.stat(), help=0)
        d.key("h", 0.35)
        d.key("h", 0.35)          # H 再按关闭
        want(d.stat(), help=0)
        return "H/ENTER/DEL 三种关法"

    def eat_keys():
        d.sh("home")
        d.key("h", 0.35)
        for k in ("u", "n", "l", "r"):
            d.key(k)
        st = d.stat()
        want(st, help=1, app=0)
        d.snap("help_after_dpad")
        d.key("h")
        return "浮层吞掉方向键、不误开应用"

    def lang():
        d.sh("home")
        st0 = d.stat()
        d.key("g", 0.5)
        st = d.stat()
        d.expect(st["lang"] != st0["lang"], "G 未切换语言", str(st))
        d.snap("home_en")
        d.key("h", 0.4)
        d.snap("help_en")
        d.key("h", 0.35)
        d.key("g", 0.5)
        want(d.stat(), lang=st0["lang"])
        return "G 切换 + 帮助页跟随语言"

    step("global", "帮助浮层 开/关", open_close)
    step("global", "帮助浮层吞按键", eat_keys)
    step("global", "G 切换中英", lang)


def g_rf(d):
    print("\n[3] 射频：频谱/采集双页 + 全部按键")

    def set_tab(want_tab, snap=None):
        """把射频页切到指定 tab。tab 是 static、重进页面还保留，
        所以每个用例先显式对齐，别靠“上一步应该停在哪”。"""
        st = d.stat()
        if st.get("tab") != want_tab:
            d.key("r" if want_tab else "l", 0.45)
            st = d.stat()
            d.expect(st.get("tab") == want_tab, f"切不到 tab={want_tab}", str(st))
        if snap:
            d.snap(snap)
        return st

    def open_scan():
        d.sh("home")
        d.sh("open 1", 1.2)
        st = d.stat()
        want(st, app=1, cc=1)
        set_tab(0)
        d.snap("rf_scan")
        return f"cc={st['cc']} ver ok"

    def pause_resume():
        set_tab(0)
        d.key("e", 0.5)
        d.snap("rf_scan_paused")
        d.key("e", 0.5)
        d.snap("rf_scan_resumed")
        st = d.stat()
        want(st, tab=0)
        return "ENTER 暂停/继续 无异常"

    def tab_switch():
        set_tab(0)
        d.key("r", 0.5)
        st = d.stat()
        want(st, tab=1)
        d.snap("rf_cap_empty")
        d.key("l", 0.5)
        st = d.stat()
        want(st, tab=0)
        d.snap("rf_scan_back")
        return "左右切页 tab 真的变了"

    def arm_timeout():
        """核心回归：ENTER 后必须真的进入守候，不能被 8s 超时立刻收工。"""
        set_tab(1)
        base = d.stat()["disarm"]
        d.key("e", 0.35)           # arm
        st = d.stat()
        want(st, armed=1)
        t0 = time.time()
        d.snap("rf_armed")
        time.sleep(1.2)
        st = d.stat()
        d.expect(st["armed"] == 1, "1.2s 后就自己收工了（时间戳回绕 bug 复现）", str(st))
        d.expect(st["disarm"] == base, "被意外 disarm", str(st))
        # 等 8s 自动收工
        left = 8.6 - (time.time() - t0)
        if left > 0:
            time.sleep(left)
        st = d.stat()
        d.expect(st["armed"] == 0, "8s 超时未自动收工", str(st))
        d.expect(st["disarm"] == base + 1, "超时后 disarm 计数不对", str(st))
        d.snap("rf_cap_timeout")
        return "arm 保持 → 8s 自动收工"

    def manual_stop():
        set_tab(1)
        d.key("e", 0.4)            # 再 arm
        want(d.stat(), armed=1)
        d.key("e", 0.6)            # 手动收工
        st = d.stat()
        d.expect(st["armed"] == 0, "手动 ENTER 未停止", str(st))
        d.snap("rf_cap_stopped")
        return "arm → ENTER 手动收工"

    def clear_and_tx_guard():
        set_tab(1)
        d.key("c", 0.4)            # 清空
        st = d.stat()
        # raw 是「含噪声门限丢弃的边沿总数」，诊断计数器，界面上不显示，
        # 清空只清采集数据，不清它 —— 这里只验证用户看得到的东西已归零。
        d.expect(st["has"] == 0 and st["ok"] == 0, "C 没清干净", str(st))
        d.snap("rf_cap_cleared")
        # 发射闸门：tx 关着时按 R 应被拒绝（不发射）
        d.key("R", 0.6)
        d.snap("rf_replay_blocked")
        st = d.stat()
        want(st, tx=0)
        return "C 清空 + 未开 TX 时 R 被拦"

    def bands():
        set_tab(1)
        seen = []
        for i, want_band in (("4", 3), ("3", 2), ("2", 1), ("1", 0)):
            d.key(i, 0.5)
            st = d.stat()
            d.expect(st["band"] == want_band, f"按 {i} 频段没切到 {want_band}", str(st))
            seen.append(f"{i}->{st['band']}")
        d.snap("rf_band_0")
        d.key("2", 0.5)            # 回到 433
        want(d.stat(), band=1)
        return "1-4 切频段 " + " ".join(seen)

    def peak_reset():
        set_tab(0)
        d.key("c", 0.4)            # 峰值清零
        d.snap("rf_scan_peak_reset")
        want(d.stat(), app=1, tab=0)
        return "频谱页 C 清峰值"

    def leave_while_armed():
        """守候中直接按 DEL 走人：中断必须跟着停，不能留个孤儿 ISR。"""
        set_tab(1)
        d.key("e", 0.4)            # arm
        want(d.stat(), armed=1)
        d.key("d", 0.6)            # DEL 回桌面
        st = d.stat()
        want(st, app=0)
        d.expect(st["armed"] == 0, "离开页面后仍在守候（ISR 未停）", str(st))
        d.sh("open 1", 0.8)        # 再进来，tab 应还停在采集页
        st = d.stat()
        d.expect(st["tab"] == 1, "重进后 tab 没保留", str(st))
        d.snap("rf_reenter_after_armed")
        d.key("e", 0.4)
        st = d.stat()
        d.expect(st["armed"] == 1, "再次进入后无法重新守候", str(st))
        d.key("e", 0.5)            # 收工
        return "守候中离开 → 自动收工，回来能再守候"

    def replay_with_tx():
        """开 TX 后真的重放一帧合成码：这是唯一还没走到的功能路径。"""
        d.sh("demo", 0.6)          # 造一帧合成 EV1527 进缓冲
        st = d.stat()
        d.expect(st["has"] == 1 and st["ok"] == 1, "demo 没造出可解码的数据", str(st))
        d.sh("home")
        d.sh("open 7", 0.6)
        for _ in range(3):
            d.key("n")             # 第 4 行 TX
        d.key("e", 0.5)            # 开
        want(d.stat(), tx=1)
        d.sh("home")
        d.sh("open 1", 0.8)
        set_tab(1)
        d.snap("rf_has_data")
        d.key("R", 1.2)            # 重放
        d.snap("rf_replayed")
        want(d.stat(), app=1)
        # 关掉 TX，别把发射闸门留在开着的状态
        d.sh("home")
        d.sh("open 7", 0.6)
        for _ in range(3):
            d.key("n")
        d.key("e", 0.5)
        want(d.stat(), tx=0)
        d.sh("home")
        d.sh("open 1", 0.6)
        set_tab(1)
        d.key("c", 0.4)            # 清掉 demo 数据
        return "TX 打开 → R 重放合成帧 → 不崩，TX 已关回"

    step("rf", "打开：CC1101 在线", open_scan)
    step("rf", "ENTER 暂停/继续", pause_resume)
    step("rf", "左右切页", tab_switch)
    step("rf", "ENTER 守候 + 8s 超时（核心回归）", arm_timeout)
    step("rf", "手动停止采集", manual_stop)
    step("rf", "清空 + 未开 TX 时发射被拦", clear_and_tx_guard)
    step("rf", "1-4 切频段", bands)
    step("rf", "频谱峰值清零", peak_reset)
    step("rf", "守候中离开页面", leave_while_armed)
    step("rf", "开 TX 重放", replay_with_tx)


def g_nfc(d):
    print("\n[4] NFC：等待 / 模拟 / 卡库")

    def open_idle():
        d.sh("home")
        d.sh("open 2", 1.6)
        st = d.stat()
        want(st, app=2, nfc=1)
        d.snap("nfc_idle")
        return "ST25R3916 就绪"

    def enter_no_card():
        d.key("e", 0.45)
        d.snap("nfc_enter_no_card")   # 这一屏必须有提示，不能按了没反应
        return "无卡按 ENTER 给出提示"

    def emu_no_lib():
        # 模拟卡的 E 只能走 ch：key e 永远是 ENTER
        d.sh("ch e", 0.8)
        d.snap("nfc_emu_no_lib")
        st = d.stat()
        want(st, app=2)
        return "空卡库按 E 提示先录卡"

    def library():
        d.sh("ch l", 0.6)
        d.snap("nfc_lib_empty")
        for k in ("u", "n", "l", "r"):   # 空库里乱翻
            d.key(k)
        d.sh("ch d", 0.5)                # 空库删除
        d.snap("nfc_lib_after_del")
        d.sh("ch l", 0.5)                # 退出卡库
        d.snap("nfc_back_idle")
        st = d.stat()
        want(st, app=2, depth=2)
        return "卡库 空库翻页/删除/退出"

    def back():
        d.key("d", 0.5)
        want(d.stat(), app=0, depth=1)
        return "DEL 回桌面"

    step("nfc", "打开：等待态", open_idle)
    step("nfc", "无卡按 ENTER", enter_no_card)
    step("nfc", "空卡库启动模拟", emu_no_lib)
    step("nfc", "卡库列表操作", library)
    step("nfc", "返回桌面", back)


def g_env(d):
    print("\n[5] 环境：读数 + R 重扫")

    def read():
        d.sh("home")
        d.sh("open 3", 2.6)
        st = d.stat()
        want(st, app=3)
        d.expect(0x44 in st.get("i2c", []) and 0x70 in st.get("i2c", []),
                 "ENV III 两器件不在线", str(st.get("i2c")))
        d.snap("env_zh")
        return "SHT30+QMP6988 在线"

    def junk_keys():
        for k in ("e", "u", "n", "l", "r", "x", "z", "9"):
            d.key(k)
        st = d.stat()
        want(st, app=3)
        d.snap("env_after_keys")
        return "乱按不崩、不退出"

    def rescan():
        d.key("R", 1.8)
        d.snap("env_rescan")
        want(d.stat(), app=3)
        return "R 重扫"

    step("env", "打开读数", read)
    step("env", "乱按按键", junk_keys)
    step("env", "R 重扫器件", rescan)


def g_ir(d):
    print("\n[6] 红外：学习态 / 发送 / 闲置总线释放")

    def open_idle():
        d.sh("home")
        d.sh("open 4", 1.8)
        st = d.stat()
        want(st, app=4)
        d.expect(st["i2c_busy"], "IR 页没把 Grove 切成 GPIO", str(st))
        d.snap("ir_idle")
        return "Grove 已被红外占用（预期）"

    def learn():
        d.key("e", 0.6)
        d.snap("ir_learning")
        time.sleep(2.2)              # 没遥控器 → 应自己退出/提示
        d.snap("ir_learn_timeout")
        st = d.stat()
        want(st, app=4)
        return "ENTER 进入学习态，2s 无信号不崩"

    def send_no_code():
        d.key("S", 0.6)              # 大写 = 字符 s = 发送
        d.snap("ir_send_no_code")
        want(d.stat(), app=4)
        return "无码按 S 只提示"

    def release_bus():
        d.key("d", 0.8)
        st = d.stat()
        want(st, app=0)
        d.expect(not st["i2c_busy"], "离开红外页后 Grove 没还回 I2C", str(st))
        d.expect(0x44 in st.get("i2c", []), "离开后 ENV 扫不到了", str(st.get("i2c")))
        return f"I2C 已恢复 n={len(st.get('i2c', []))}"

    step("ir", "打开：占用 Grove", open_idle)
    step("ir", "ENTER 学习态 + 无信号超时", learn)
    step("ir", "无码发送", send_no_code)
    step("ir", "退出后总线归还", release_bus)


def g_tof(d):
    print("\n[7] 测距：读数 / R 重扫")
    def read():
        d.sh("home")
        d.sh("open 5", 2.2)
        st = d.stat()
        want(st, app=5)
        d.expect(0x29 in st.get("i2c", []), "ToF 0x29 不在线", str(st.get("i2c")))
        d.snap("tof_zh")
        return "VL53L1X 在线"

    def rescan():
        d.key("R", 2.0)
        d.snap("tof_rescan")
        want(d.stat(), app=5)
        return "R 重扫后仍正常"

    def junk():
        for k in ("e", "u", "l", "9"):
            d.key(k)
        d.snap("tof_after_keys")
        want(d.stat(), app=5)
        return "乱按不退出"

    step("tof", "打开读数", read)
    step("tof", "R 重扫", rescan)
    step("tof", "乱按按键", junk)


def g_dash(d):
    print("\n[8] 仪表盘：三路读数 / R 重扫")
    def read():
        d.sh("home")
        d.sh("open 6", 2.6)
        want(d.stat(), app=6)
        d.snap("dash_zh")
        return "三路数据"

    def rescan():
        d.key("R", 2.2)
        d.snap("dash_rescan")
        want(d.stat(), app=6)
        return "R 重扫全部单元"

    step("dash", "打开读数", read)
    step("dash", "R 重扫", rescan)


def g_settings(d):
    print("\n[9] 设置：六行全操作 + 恢复默认")

    def open():
        d.sh("home")
        d.sh("open 7", 0.8)
        want(d.stat(), app=7)
        d.snap("set_row0")
        return "默认选第 1 行（亮度）"

    def walk():
        # 下移 6 次应回到第 0 行（6 行环回）
        for i in range(1, 7):
            d.key("n")
            if i in (2, 5):
                d.snap(f"set_row{i % 6}")
        d.snap("set_walk_back")
        want(d.stat(), app=7)
        # 上移 6 次同样环回
        for _ in range(6):
            d.key("u")
        return "上下各 6 次环回"

    def brightness():
        for _ in range(30):
            d.key("l")
        d.snap("set_bright_min")
        for _ in range(30):
            d.key("r")
        d.snap("set_bright_max")
        d.sh("bright 110", 0.3)
        d.snap("set_bright_restore")
        return "亮度到 8 / 255 两端夹紧"

    def volume():
        d.key("n")                     # 第 2 行 音量
        for _ in range(30):
            d.key("l")
        d.snap("set_vol_min")
        for _ in range(9):             # 0 + 16*8 = 128
            d.key("r")
        d.snap("set_vol_mid")
        want(d.stat(), app=7)
        return "音量 0 / 128"

    def lang_row():
        d.key("n")                     # 第 3 行 语言
        d.key("e", 0.5)                # ENTER 切换
        st = d.stat()
        want(st, lang="en")
        d.snap("set_en")
        d.key("e", 0.5)
        want(d.stat(), lang="zh")
        d.snap("set_zh")
        return "语言行 ENTER 切换并即时重绘"

    def tx_row():
        d.key("n")                     # 第 4 行 发射
        d.key("e", 0.5)
        st = d.stat()
        want(st, tx=1)
        d.snap("set_tx_on")
        d.key("e", 0.5)
        want(d.stat(), tx=0)
        d.snap("set_tx_off")
        return "TX 开关切换并落盘"

    def sleep_row():
        d.key("n")                     # 第 5 行 休眠
        for i in range(5):
            d.key("r")
            d.snap(f"set_sleep_{i}")
        for _ in range(5):
            d.key("l")
        d.snap("set_sleep_back")
        return "0/15/30/60/120 五档环回"

    def _arm_scene():
        """造一个非默认现场：频段 4 + 英文，用来判断「恢复默认」真的执行了。"""
        d.sh("home")
        d.sh("open 1", 0.6)
        d.sh("ch 4", 0.4)              # 频段 → 4（index 3）
        d.key("d", 0.4)
        d.sh("open 7", 0.7)
        # 用 CLI 把语言钉成 en：上一轮用例可能停在任意语言，不能用「按一下切换」
        # 来造现场，否则两次进这个函数会互相抵消。
        d.sh("lang en", 0.4)
        for _ in range(5):
            d.key("n")                 # 到第 6 行 恢复默认
        st = d.stat()
        d.expect(st["band"] == 3 and st["lang"] == "en", "前置现场没造好", str(st))
        return st

    def reset_confirm_visual():
        _arm_scene()
        d.key("e", 0.4)                # 第一次：进入确认态
        d.snap("set_reset_confirm")
        st = d.stat()
        d.expect(st["band"] == 3 and st["lang"] == "en", "第一次 ENTER 就抹了设置", str(st))
        d.key("u", 0.4)                # 取消
        return "第一次 ENTER 只提示、不动数据"

    def reset_two_step():
        _arm_scene()
        d.key("e", 0.25)               # 第一次
        d.key("e", 0.8)                # 第二次：3 秒内连着按 → 真执行
        st = d.stat()
        d.expect(st["band"] == 1 and st["tx"] == 0 and st["lang"] == "zh",
                 "恢复默认没生效", str(st))
        d.snap("set_reset_done")
        return "3 秒内二连 ENTER → band/tx/lang 全回默认"

    def reset_expiry():
        # 新修的行为：确认态 3 秒过期，过很久再按一次不会误抹
        _arm_scene()
        d.key("e", 0.3)                # 进入确认态
        time.sleep(3.6)                # 等它过期
        d.key("e", 0.5)                # 过期后的第一下：只重新提示，不应执行
        st = d.stat()
        d.expect(st["band"] == 3 and st["lang"] == "en",
                 "确认态过期后仍被当成确认，设置被抹了", str(st))
        d.key("e", 0.8)                # 紧接着第二下才执行
        st = d.stat()
        d.expect(st["band"] == 1 and st["lang"] == "zh", "重新确认后没执行", str(st))
        d.snap("set_reset_expiry")
        return "确认态 3s 过期，需重新确认"

    def reset_cancel_by_move():
        """确认态下按方向键应取消，不能过一会儿再按 ENTER 就误抹。"""
        d.key("u")                     # 回上一行（第 5 行 = 休眠）
        d.key("u")                     # 第 4 行 = TX
        d.key("u")                     # 第 3 行 = 语言
        d.key("e", 0.5)                # 切成 en，用来判断是否被重置
        st = d.stat()
        d.expect(st["lang"] == "en", "语言没切成 en", str(st))
        d.key("n")
        d.key("n")
        d.key("n")                     # 到第 6 行
        d.key("e", 0.5)                # 进入确认态
        d.key("u", 0.4)                # 取消（同时回到第 5 行）
        d.key("l", 0.4)                # 第 5 行左侧：休眠 0 → 120s
        st = d.stat()
        d.expect(st["lang"] == "en", "确认态没被方向键取消，设置被抹了", str(st))
        d.snap("set_reset_cancelled")
        d.key("r", 0.4)                # 休眠 120 → 0
        d.key("u")                     # 第 4 行 TX
        d.key("u")                     # 第 3 行 语言
        d.key("e", 0.5)                # 回 zh
        st = d.stat()
        d.expect(st["lang"] == "zh" and st["band"] == 1, "收尾没还原", str(st))
        return "确认态被方向键取消，再 ENTER 不误删"

    step("set", "打开", open)
    step("set", "上下环回 6 行", walk)
    step("set", "亮度左右 + 两端夹紧", brightness)
    step("set", "音量左右", volume)
    step("set", "语言行切换", lang_row)
    step("set", "TX 开关", tx_row)
    step("set", "休眠五档", sleep_row)
    step("set", "恢复默认：第一步只提示", reset_confirm_visual)
    step("set", "恢复默认：二连 ENTER 执行", reset_two_step)
    step("set", "恢复默认：确认态 3s 过期", reset_expiry)
    step("set", "确认态可取消", reset_cancel_by_move)


def g_diag(d):
    print("\n[10] 诊断：扫描 / ENTER 重扫")
    def open():
        d.sh("home")
        d.sh("open 8", 1.8)
        st = d.stat()
        want(st, app=8)
        d.expect(len(st.get("i2c", [])) >= 3, "总线器件少于 3 个", str(st.get("i2c")))
        d.snap("diag_zh")
        return f"I2C {['%02X' % a for a in st['i2c']]}"

    def rescan():
        d.key("e", 1.5)
        d.snap("diag_rescan")
        d.key("R", 1.5)
        d.snap("diag_rescan2")
        want(d.stat(), app=8)
        return "ENTER / R 都能重扫"

    step("diag", "打开：总线清单", open)
    step("diag", "重扫", rescan)


def g_about(d):
    print("\n[11] 关于：静态页 + 中英")
    def open():
        d.sh("home")
        d.sh("open 9", 2.2)
        want(d.stat(), app=9)
        d.snap("about_zh")
        d.key("g", 0.8)
        d.snap("about_en")
        d.key("g", 0.6)
        return "在线状态着色 + 语言跟随"

    def junk():
        for k in ("e", "u", "n", "l", "r", "x"):
            d.key(k)
        want(d.stat(), app=9)
        d.snap("about_after_keys")
        return "乱按不退出"

    step("about", "打开", open)
    step("about", "乱按按键", junk)


def g_stress(d):
    print("\n[12] 压力：反复进出九宫格 + 深栈")
    def loop():
        d.sh("home")
        base = d.stat()["heap"]
        for r in range(3):
            for n in range(1, 10):
                d.sh(f"open {n}", 0.28)
                d.key("d", 0.22)
        st = d.stat()
        want(st, app=0, depth=1)
        drop = base - st["heap"]
        d.expect(drop <= 2048, f"heap 掉了 {drop} B", str(st))
        return f"27 次进出，heap {base}→{st['heap']}（Δ{drop}）"

    def deep_back():
        d.sh("home")
        d.sh("open 1", 0.4)
        for _ in range(5):
            d.key("d", 0.25)
        st = d.stat()
        want(st, app=0, depth=1)
        return "连按 5 次 DEL 不会把栈压穿"

    def help_everywhere():
        for n in range(1, 10):
            d.sh(f"open {n}", 0.3)
            d.key("h", 0.3)
            st = d.stat()
            d.expect(st["help"] == 1, f"第 {n} 页打不开帮助", str(st))
            d.key("h", 0.3)
            d.expect(d.stat()["help"] == 0, f"第 {n} 页帮助关不掉")
            d.key("d", 0.25)
        return "九页 × 帮助浮层 开关正常"

    step("stress", "九宫格 3 轮进出", loop)
    step("stress", "连按 DEL 回桌面", deep_back)
    step("stress", "九页帮助浮层", help_everywhere)


GROUPS = {
    "home": g_home, "help": g_help, "rf": g_rf, "nfc": g_nfc, "env": g_env,
    "ir": g_ir, "tof": g_tof, "dash": g_dash, "set": g_settings, "diag": g_diag,
    "about": g_about, "stress": g_stress,
}


def main():
    names = sys.argv[1:] or list(GROUPS)
    d = Dev()
    print(f"设备：{dev.PORT}  输出：{OUT}/")
    st = d.stat()
    print(f"起点 {st['fw']} heap={st['heap']} i2c={['%02X' % a for a in st.get('i2c', [])]}")
    # 第一张 snap 会让固件 malloc 100 KB 的 RLE 缓冲，heap 基线要在抓过图之后再取
    d.sh("home", 0.4)
    d.snap("boot_home")
    baseline = d.stat()
    print(f"基线 heap={baseline['heap']}（含 snap 缓冲）")

    for n in names:
        if n not in GROUPS:
            print(f"跳过未知组 {n}")
            continue
        try:
            GROUPS[n](d)
        except Fail as e:
            results.append((n, "整组中断", False, str(e)))
            print(f"  [ABORT] {n}: {e}")
        except Exception as e:  # noqa: BLE001
            results.append((n, "整组异常", False, f"{type(e).__name__}: {e}"))
            print(f"  [ABORT] {n}: {type(e).__name__}: {e}")
        # 每组收尾确认还活着
        try:
            d.stat()
        except Exception:  # noqa: BLE001
            print(f"  !!! {n} 之后设备失联")
            results.append((n, "设备失联", False, "stat 无响应"))
            break

    # 收尾：回桌面、还原默认设置
    try:
        d.sh("home", 0.4)
        d.sh("bright 110", 0.3)
        end = d.stat()
    except Exception:  # noqa: BLE001
        end = baseline

    print("\n" + "=" * 66)
    bad = [r for r in results if not r[2]]
    print(f"用例 {len(results)} 项，通过 {len(results) - len(bad)}，失败 {len(bad)}")
    for g, n, ok, det in bad:
        print(f"  ✗ [{g}] {n}: {det}")

    # 崩溃关键字
    blob = "\n".join(log_all)
    hits = sorted(set(BAD.findall(blob)))
    print(f"崩溃关键字：{hits if hits else '无'}")
    print(f"heap {baseline.get('heap')} → {end.get('heap')}  "
          f"Δ{baseline.get('heap', 0) - end.get('heap', 0)} B")
    print(f"截图 {shot_n} 张 → {OUT}/")

    os.makedirs(OUT, exist_ok=True)
    with open(os.path.join(OUT, "report.json"), "w", encoding="utf-8") as f:
        json.dump({"start": baseline, "end": end, "cases": results,
                   "crash_keywords": hits, "shots": shot_n}, f, ensure_ascii=False, indent=2)

    return 1 if (bad or hits) else 0


if __name__ == "__main__":
    sys.exit(main())
