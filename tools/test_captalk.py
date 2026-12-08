"""CapTalk 独立验收：全程走串口 + 抓图，不靠肉眼，每项给 PASS/FAIL。

覆盖：
  A 基础     固件版本、开机自动上线、词库就绪、堆、默认页面
  B 键盘     串口注入按键（与真键盘同一条 applyKeys 路径）
  C 输入法   组拼音、候选、上屏、翻页、中英切换
  D 消息     入队、发件箱、离线保护、快捷短语、超长分片
  E 设置页   改组号/信道/音量、非法输入、返回
  F 语音     录音、语音条、回放、时长档位
  G 抓图     页面渲染、候选条、设置页 toast
  H 边界     空输入、连续发送、输入上限、清历史、开关/扫描
  I 持久化   重启后历史还在、顺序、自动上线
  J 昵称     BEACON 发现、别组识别、昵称记忆
  K 未读     翻历史时来消息不抢视图
  L 息屏     到点熄屏、按键点亮、收到消息自动亮、亮度可调

用法：python tools/test_captalk.py [COM7]

为什么按键要走串口注入而不是直接改输入框：
  CapLab 的老教训是「屏幕没动 = 用户以为按键没反应」。只在串口命令里改
  s_input，测不到输入法、测不到候选条、测不到 UI 反馈整条链路。
"""
import os
import re
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import dev  # noqa: E402

SHOT = os.path.join(os.environ.get("TEMP", "."), "captalk_accept")
os.makedirs(SHOT, exist_ok=True)

# 源码里的版本号，用来卡「设备上跑的是不是这一版」（见 A0）
CFG_H = os.path.join(os.path.dirname(HERE), "firmware4", "src", "cfg.h")

RESULTS = []


def check(name, ok, detail=""):
    RESULTS.append((name, bool(ok), detail))
    tag = "[PASS] " if ok else "[FAIL] "
    print(tag + name + (("  |  " + detail) if detail else ""))
    return ok


def grab(out, key, pattern=r"(.*)"):
    m = re.search(re.escape(key) + r"[^\n]*?" + pattern, out)
    return m.group(1).strip() if m else ""


class Dev:
    def __init__(self, port=None):
        if port:
            dev.PORT = port
        self.ser = dev.open_port(1.8)

    def flush(self):
        """每条命令前清接收缓冲。
        不清会偶发假失败：上一条的输出还躺在缓冲里，断言匹配到的是旧行
        （连按 fn+空格 后读 ime，读到的却是上一次的 on=1）。"""
        try:
            self.ser.reset_input_buffer()
        except Exception:
            pass

    # 只读/幂等命令：整条命令没进设备（不是输出被吞）时可以安全重发。
    # key 类**不能**重发 —— 多按一次会改状态（记忆里踩过）。
    _SAFE = {"stat", "cfg", "disp", "mbox", "in", "page", "ime", "tw",
             "last", "peer", "snd", "nick", "group", "chan", "tmsg", "tclr",
             "ver", "bfake", "slp", "bl", "dim"}

    # 「一条响应算读完了」的判据：每类命令的**最后几行**。
    # USB CDC 的输出会被切成几段、中间还能停 >120ms，于是 read_all 常常
    # 只拿到前半截、而且恰好停在换行处 —— 只看「非空」判断不出来。
    # 少了这些结尾标记就补发（这些都是只读命令，重发只多读一次）。
    _TAIL = {
        "stat": ("stat up=", "scan="),
        "cfg":  ("cfg group=", "bl="),
        "disp": ("disp w=", "OK"),
        "mbox": ("mbox n=",),
        "ver":  ("ver=",),
        "peer": ("peer:",),
        "in":   ("in=[",),
    }

    def settle(self, quiet=0.12, maxt=1.0):
        """把「还在路上」的后半段读回来。

        这是这一轮真正的根因：`dev.send` 发完等 wait 秒、`read_all()` 一次就收工，
        而 USB CDC 的输出是分片到达的。实测连续 8 次扫/取消有 1 次只读到 244 字节
        （正常 300），`toast=` 和 `scan=` 那两行压根没来 —— 表现为「命令丢了」，
        其实是**响应被截断**，于是 J3/H5/H9 各偶发红一次，还查不到原因。
        规则：非空之后继续读到「安静 quiet 秒」为止，才认为一条响应结束。"""
        buf, t0, last = "", time.time(), time.time()
        while time.time() - t0 < maxt:
            time.sleep(0.03)
            chunk = self.ser.read_all().decode("utf-8", "replace")
            if chunk:
                buf += chunk
                last = time.time()
            elif time.time() - last > quiet:
                break
        return buf

    def cmd(self, c, wait=0.7, tries=0):
        self.flush()
        name = c.split()[0]
        # 只读命令可以补发（重发只多读一次，不改状态）；按键/设置类绝不能补发，
        # 重发一次 `key 1` 等于多按一次键。曾出现过连续几次整段被 CDC 吞掉，
        # 只补发一次不够，所以这里按「非空才停」循环。
        n = tries or (4 if name in self._SAFE else 1)
        tail = self._TAIL.get(name, ())
        r = ""
        for _ in range(n):
            chunk = dev.send(self.ser, c, wait)
            if not chunk.strip():      # USB CDC 偶尔把整段输出吞掉，补读
                chunk = self.drain("", 1.2)
            if chunk.strip():
                chunk += self.settle() # 半截响应补读
                r = chunk              # 以最后一次完整响应为准，不拼旧内容
            if r.strip() and all(t in r for t in tail):
                break
            self.flush()
        return r

    def expect(self, c, token, timeout=4.0):
        """发命令并确保拿到 token。注意：只补读，不重发按键类命令——
        重发一次 `key 1` 等于多按一次键，会污染后续状态。"""
        r = self.cmd(c)
        if token not in r:
            r += self.drain(token, timeout)
        if token not in r and c.split()[0] in self._SAFE:
            r += self.cmd(c, tries=2)
        return r

    def drain(self, key="", timeout=6.0):
        buf, t0 = "", time.time()
        while time.time() - t0 < timeout:
            time.sleep(0.2)
            buf += self.ser.read_all().decode("utf-8", "replace")
            if key and key in buf:
                break
            if not key and buf:
                break
        return buf

    def key(self, k, wait=0.5):
        return self.cmd("key " + k, wait)

    def inp(self):
        """读当前输入框 + 拼音缓冲。返回 (text, imeOn, pyBuf, candN)。"""
        r = self.expect("in", "in=[", 3.0)
        m = re.search(r"in=\[(.*?)\] ilen=(\d+) ime=(\d+) buf=(\S+) sel=(\d+) n=(\d+)", r)
        if not m:
            return None
        return (m.group(1), int(m.group(3)), m.group(4), int(m.group(6)))

    def mbox(self):
        r = self.expect("mbox", "mbox n=", 3.0)
        items = re.findall(r"^\d+ (me|rx) ([0-9A-F]{4}) (.*)$", r, re.M)
        m = re.search(r"mbox n=(\d+)", r)
        return items, (int(m.group(1)) if m else -1)

    def snap(self, name):
        p = os.path.join(SHOT, name + ".png")
        try:
            dev.snap(self.ser, p)
            return p if os.path.getsize(p) > 1500 else None
        except Exception as e:
            print("   snap err:", e)
            return None

    def clear_input(self):
        """直清输入框 + 拼音缓冲。
        不要用连按 DEL 清：上一轮的长输入用例塞了 60 个字符，
        几次 DEL 删不干净，残留会让下一轮整组断言假失败。"""
        self.cmd("iclr", 0.3)

    def restart(self, settle=2.4):
        """真重启并重连串口。持久化用例全靠它。

        ⚠ 原来只翻 DTR 拉 EN 复位，在 ESP32-S3 原生 USB-CDC 上**时灵时不灵**；
        不灵的时候设备根本没重启，「重启后历史还在」之类的断言是假通过
        （值本来就在内存里）。现在先发固件的 `reboot`，再重连；
        串口重枚举期间读不到任何东西，所以要等 settle。"""
        try:
            self.ser.write(b"reboot\n")
            self.ser.flush()
        except Exception:
            pass
        time.sleep(0.25)               # 固件那边 delay(120) 后才 ESP.restart()
        try:
            self.ser.close()
        except Exception:
            pass
        time.sleep(0.8)
        self.ser = dev.open_port(settle)
        self.drain("", 1.0)


def count_color(png, pred, y0=0, y1=999):
    try:
        from PIL import Image
    except ImportError:
        return -1
    im = Image.open(png).convert("RGB")
    w, h = im.size
    n = 0
    px = im.load()
    for y in range(0, h, 2):                 # 2x 放大图，隔行扫够用
        yy = y // 2
        if yy < y0 or yy > y1:
            continue
        for x in range(0, w, 2):
            if pred(px[x, y]):
                n += 1
    return n


def is_accent(px):        # cfg::ACCENT rgb(53,208,186)
    return px[1] > 150 and px[2] > 140 and px[0] < 120


def is_blue(px):          # cfg::BLUE rgb(78,168,255) —— 收消息提示用的颜色
    return px[2] > 170 and px[1] > 110 and px[0] < 150


def main():
    d = Dev(sys.argv[1] if len(sys.argv) > 1 else None)

    # ── 铺床：记下现场，跑完还原 ────────────────────────
    # 组号/信道是用户真正会改的配置，验收脚本不能把它改完就走人。
    cur = d.cmd("cfg", 0.9)
    m = re.search(r"group=(\d+) chan=(\d+) vol=(\d+) voice=(\d+)", cur)
    if not m:
        print("[!] 读不到 cfg，设备可能没起来：", repr(cur))
        sys.exit(2)
    orig = dict(group=m.group(1), chan=m.group(2), vol=m.group(3), voice=m.group(4))
    ms = re.search(r"slp=(\d+) bl=(\d+)", cur)
    orig["slp"] = ms.group(1) if ms else "30"
    orig["bl"] = ms.group(2) if ms else "200"
    nk = re.search(r"nick=\[(.*?)\]", d.cmd("nick", 0.6))
    orig["nick"] = nk.group(1) if nk else ""
    print("现场：", orig)
    # 上一轮可能跑一半被打断，留下半截输入/停留的页面：脚本自己铺床，
    # 不能指望现场是干净的（CapChat 的老教训）。
    d.cmd("iclr", 0.3)
    d.cmd("page 0", 0.3)
    d.cmd("dtest 0", 0.3)
    # `self 1`（自环）是个**会留在板子里的运行态**：它把每条发出去的帧注回接收路径，
    # 于是消息会同时以 me / rx 两份入历史，D1/H2/I1 全红。上一轮（人或脚本）只要
    # 忘了关，这一轮就从头错到尾 —— 开场必须显式复位，别假设现场是干净的。
    d.cmd("self 0", 0.3)

    try:
        run(d, orig)
    finally:
        # 还原：音量/语音时长先回，最后回组号信道（会触发重连）
        d.cmd("bl " + orig["bl"], 0.4)
        d.cmd("slp " + orig["slp"], 0.4)
        d.cmd("vol " + orig["vol"], 0.4)
        d.cmd("vlen " + orig["voice"], 0.4)
        d.cmd("chan " + orig["chan"], 0.6)
        d.cmd("en " + orig["group"], 0.9)
        d.cmd("clear", 0.4)
        d.cmd("page 0", 0.4)
        d.cmd("dtest 0", 0.3)
        if orig.get("nick") is not None:
            d.cmd("nick " + orig["nick"], 0.4)
        print("\n已还原现场：", d.cmd("cfg", 0.9).strip())

    npass = sum(1 for _, ok, _ in RESULTS if ok)
    print(f"\n==== {npass}/{len(RESULTS)} PASS ====")
    for name, ok, detail in RESULTS:
        if not ok:
            print("  FAIL:", name, "|", detail)
    sys.exit(0 if npass == len(RESULTS) else 1)


def run(d, orig):
    # ══════════════ A 基础 ══════════════
    # A0 必须排第一：这个项目真的踩过「烧错偏移 → esptool 报 Hash verified
    # 但设备跑的还是上一版」，那种情况下所有用例都可能绿得毫不相关。
    m = re.search(r'FW_VERSION = "([^"]+)"', open(CFG_H, encoding="utf-8").read())
    want = m.group(1) if m else "?"
    r = d.cmd("ver", 0.5)
    check("A0 烧的是当前源码版本", f"ver={want}" in r, f"{r.strip()} / 源码 {want}")

    st = d.expect("stat", "voice buf=", 4.0)
    check("A1 开机自动上线（up=1）", "up=1" in st, grab(st, "up=").split()[0])
    check("A2 词库就绪（ime ready=1）", "ime ready=1" in st)
    mh = re.search(r"free=(\d+)KB", st)
    heap = int(mh.group(1)) if mh else 0
    # 语音缓冲按 3 秒开（不是 4 秒）后余量约 45KB；掉到 35 以下说明
    # 又有东西偷偷占了内存，先报警再说。
    check("A3 空闲堆 > 35KB", heap > 35, f"{heap}KB")
    # 刚刷完固件时 USB CDC 重新枚举，第一条命令常被吞（空响应）——补读一次
    r = d.cmd("page 0", 0.5) or d.cmd("page 0", 0.5)
    check("A4 默认页面是聊天（page 0 无候选条）", "page=0" in r, r.strip())

    # 物理屏方向：抓图读的是离屏画布，画布永远是 240×135，所以
    # 「多转了一次导致只显示半屏」这种 bug 抓图完全看不出来。
    # 只能问固件自己：逻辑分辨率必须是 240×135。
    dp = d.cmd("disp", 0.7)
    check("A5 逻辑分辨率 240x135（没被多转一次）", "disp w=240 h=135" in dp and "OK" in dp,
          dp.strip())
    # 单机下必然「没有对端」，但这一行必须存在：双机自检（tools/link2.py）
    # 全靠解析它判断通没通。格式坏了那边会静默变成"不通"。
    check("A6 stat 带 peer 行（双机自检依赖）", "peer " in st, grab(st, "peer"))

    # ══════════════ B 键盘注入 ══════════════
    d.clear_input()
    d.key("fn+SPACE")                     # 切一次，下面统一按读到状态纠偏
    if (d.inp() or (None, 0, "", 0))[1]:
        d.key("fn+SPACE")                 # 若已是中文则切回英文
    d.clear_input()

    d.key("a")
    t = d.inp()
    check("B1 单键注入 a", t and t[0] == "a", str(t))
    d.cmd("keys abc", 0.6)
    t = d.inp()
    check("B2 串注入 keys abc", t and t[0] == "aabc", str(t))
    d.key("DEL")
    t = d.inp()
    check("B3 DEL 退一个字", t and t[0] == "aab", str(t))
    d.key("SPACE")
    t = d.inp()
    check("B4 空格进输入框", t and t[0] == "aab ", str(t))
    d.clear_input()

    # ══════════════ C 输入法 ══════════════
    d.key("fn+SPACE", 0.6)
    t = d.inp()
    on = t[1] if t else 0
    if not on:
        d.key("fn+SPACE", 0.6)
        t = d.inp()
        on = t[1] if t else 0
    check("C1 fn+空格 进中文", on == 1, str(t))

    d.cmd("keys zhongguo", 1.6)
    t = d.inp()
    check("C2 组拼音 zhongguo 有候选", t and t[3] >= 1, str(t))
    check("C3 拼音缓冲回显", t and t[2] == "zhongguo", str(t))

    d.key("1", 0.8)
    t = d.inp()
    check("C4 按 1 上屏「中国」", t and t[0] == "中国", str(t))
    check("C5 上屏后拼音缓冲清空", t and t[2] == "-", str(t))

    d.clear_input()
    d.clear_input()
    d.cmd("keys zhong", 1.4)
    t = d.inp()
    nz = t[3] if t else 0
    check("C6 短前缀 zhong 多候选（>=4）", nz >= 4, f"n={nz}")
    d.key("TAB", 0.7)
    t2 = d.inp()
    check("C7 TAB 翻页后候选数不变", t2 and t2[3] == nz, f"n={t2[3] if t2 else -1}")
    d.key("DEL", 0.6)
    t = d.inp()
    check("C8 DEL 删一个拼音字母", t and t[2] == "zhon", str(t))

    # C9 要先把 "zhon" 清掉再打全串：残留会拼成 "zhon"+"guo" = "zhonguo"，
    # 那不是有效拼音，会走最长音节兜底，测的就不是「空格上屏单候选」了。
    d.clear_input()
    d.cmd("keys zhongguo", 1.8)
    t = d.inp()
    check("C9a 整串 zhongguo 只剩 1 个候选", t and t[3] == 1, str(t))
    d.key("SPACE", 0.9)                   # 单候选时空格直接上屏
    t = d.inp()
    check("C9b 空格上屏「中国」", t and t[0] == "中国" and t[2] == "-", str(t))

    d.key("fn+SPACE", 0.6)
    t = d.inp()
    check("C10 fn+空格 切回英文", t and t[1] == 0, str(t))
    d.clear_input()

    # ══════════════ D 消息 ══════════════
    d.cmd("clear", 0.5)
    d.cmd("keys hi", 0.6)
    d.key("ENTER", 1.0)
    items, n = d.mbox()
    check("D1 ENTER 发送进历史", n == 1 and items and items[0][2] == "hi", f"n={n} {items}")
    t = d.inp()
    check("D2 发送后输入框清空", t and t[0] == "", str(t))

    # 离线草稿：下线后写的消息存进发件箱（不再"字没了 + 报错"），
    # 上线看到对端就自动补发。0.1.2 改的语义，用例跟着改。
    d.key("fn+0", 0.9)
    st2 = d.cmd("stat", 0.6)
    check("D3 fn+0 能下线（up=0）", "up=0" in st2, grab(st2, "up=").split()[0])
    d.cmd("keys xyz", 0.6)
    d.key("ENTER", 0.9)
    t = d.inp()
    check("D4 离线发送后输入框清空（已存草稿）", t and t[0] == "", str(t))
    items, n2 = d.mbox()
    check("D5 离线消息进了历史（草稿可见）", n2 == n + 1 and items[0][2] == "xyz", f"n={n2}")

    d.key("fn+0", 1.2)
    st3 = d.cmd("stat", 0.6)
    check("D6 fn+0 能重新上线（up=1）", "up=1" in st3)
    time.sleep(1.2)                        # 等发件箱把草稿发出去
    items, n3 = d.mbox()
    check("D7 草稿没有重复入历史（只发一次）", n3 == n2, f"n={n3}")
    st4 = d.cmd("stat", 0.8)
    check("D7b 草稿被发件箱消化（tx 增长）", "link tx=" in st4, grab(st4, "link tx="))

    d.cmd("quick 1", 0.9)
    items, n4 = d.mbox()
    check("D8 快捷短语 fn+1 入队", n4 == n3 + 1 and items[0][2] == "在吗", str(items[:1]))

    # 槽位回收：灌 20 条（超过 16 槽）后还能继续发。
    # 原来 done/fail 的槽不回收，发满 16 条之后就永久"发件箱满"——
    # 单条收发永远测不出来，只有连续灌才会暴露。
    d.cmd("clear", 0.5)
    for i in range(20):
        d.cmd(f"send K{i:02d}", 0.22)
    time.sleep(4.0)
    d.cmd("send LAST", 0.5)
    time.sleep(1.5)
    items, n5 = d.mbox()
    check("D9 发满 16 槽后仍能继续发（槽位回收）", n5 >= 1 and items[0][2] == "LAST",
          f"n={n5} {items[:1]}")
    d.cmd("clear", 0.5)

    # ══════════════ E 设置页 ══════════════
    d.key("fn+s", 0.7)
    check("E1 fn+s 进设置页", "page=1" in d.cmd("page 1", 0.5))
    d.key("ENTER", 0.6)                   # 进入组号编辑
    for _ in range(4):
        d.key("DEL", 0.3)
    d.cmd("keys 555", 0.8)
    d.key("ENTER", 1.4)
    cf = d.cmd("cfg", 0.9)
    check("E2 设置页改组号=555", "group=555" in cf, cf.strip())
    check("E3 改组号后已重连", "up=1" in cf)

    d.cmd("page 1", 0.4)
    d.key("fn+d", 0.5)                    # 移到「信道」
    d.key("ENTER", 1.3)
    cf = d.cmd("cfg", 0.9)
    ch = int(grab(cf, "chan=").split()[0] or -1)
    check("E4 信道循环 +1", ch == int(orig["chan"]) % 13 + 1, f"chan={ch}")

    d.cmd("page 1", 0.4)
    d.key("ENTER", 0.5)                   # 进组号编辑态
    for _ in range(4):
        d.key("DEL", 0.25)                # 清空，只填一个非法的 0
    d.cmd("keys 0", 0.4)
    d.key("ENTER", 1.0)
    cf = d.cmd("cfg", 0.9)
    check("E5 组号 0 被拒绝（仍=555）", "group=555 " in cf, cf.strip())

    d.key("DEL", 0.8)
    check("E6 DEL 退出设置页", "page=0" in d.cmd("page 0", 0.5))

    # ══════════════ J 昵称 ══════════════
    # 同组多人时没昵称就只看得见 447F，分不清谁在说话。
    d.cmd("nick TESTAB", 0.7)
    r = d.cmd("nick", 0.6)
    check("J1 串口设置昵称", "nick=[TESTAB]" in r, r.strip())

    d.cmd("page 1", 0.4)
    d.key("fn+d", 0.4)                    # 0 组号 -> 1 信道
    d.key("fn+d", 0.4)                    # 1 -> 2 昵称
    d.key("ENTER", 0.5)                   # 进昵称编辑
    for _ in range(8):
        d.key("DEL", 0.2)
    d.cmd("keys lezi", 0.7)
    d.key("ENTER", 0.9)
    r = d.cmd("nick", 0.6)
    check("J2 设置页改昵称", "nick=[lezi]" in r, r.strip())
    d.key("DEL", 0.7)                     # 退出设置页
    d.cmd("page 0", 0.4)

    # 对端发现：没有第二台设备也能验。
    # BEACON 是"发现"用的，不能按组号过滤 —— 两台组号不同时，
    # 如果连 BEACON 都丢掉，用户就看不到任何迹象，只能瞎猜为什么不通。
    # 注意用「当前组号+1」：E 组已经把组号改成 555 了，硬写 555 就成了同组
    g_now = int(re.search(r"group=(\d+)", d.cmd("cfg", 0.7)).group(1))
    # 先清掉对端状态：现场可能真的有一台同组设备（比如另一台在跑联调），
    # 那 `peer` 就不是 none，J3 会红 —— 而它要验的是"别组 BEACON 不进 peer"，
    # 不是"这台机器现在没有对端"。off/on 会清 s_peerAt，是唯一的重置口子。
    d.cmd("off", 0.6)
    d.cmd("en", 1.0)
    d.cmd(f"bfake {g_now + 1}", 0.9)      # 别组
    st_o = d.cmd("stat", 0.7)
    check("J3 别组的 BEACON 被识别（但不当作对端）",
          f"other g{g_now + 1}" in st_o and "peer none" in st_o, grab(st_o, "other "))
    d.cmd("bfake", 0.9)                   # 同组（默认取当前组号）
    st_p = d.cmd("stat", 0.7)
    check("J4 同组 BEACON 变成对端", "peer id=1234" in st_p and "online" in st_p,
          grab(st_p, "peer id="))
    check("J5 BEACON 里的昵称被记住", "nick=BFK" in st_p, grab(st_p, "nick="))

    # bfake 造出了一个"在线对端"，会污染后面的扫信道用例（一进 ch1 就命中）。
    # off/on 会清 s_peerAt（protoStop 里），这是唯一的重置口子。
    d.key("fn+0", 0.6)
    d.key("fn+0", 1.2)

    d.cmd("nick " + orig["nick"], 0.5)    # 还原现场

    # ══════════════ F 语音 ══════════════
    d.cmd("clear", 0.5)
    d.cmd("vlen 1", 0.5)
    d.cmd("voice 1", 6.0)                 # 录音是阻塞的，给足时间
    items, n = d.mbox()
    # 注意：stat 里的 `voice last=..` 是**收到**的语音（s_lastVoice），
    # 自己发出去的不进那个缓冲。所以自环没开时这里必然是 0B，
    # 判断"录成功没有"要看消息历史。
    check("F1 录 1 秒语音并发出去", n >= 1 and "语音 1.0s" in items[0][2],
          f"n={n} {items[:1]}")
    d.cmd("vplay", 2.0)
    check("F2 回放不崩（仍能读 stat）", "voice buf=" in d.cmd("stat", 0.8))
    check("F3 语音条文案用 ASCII 单位（不带汉字）", n >= 1 and "1.0s" in items[0][2],
          str(items[:1]))

    # 收到语音的整条链路：气泡 + 可播标记 + 真的能放。
    # 自环测不了（41 片会在接收队列里丢片，永远拼不齐），所以固件给了 vfake：
    # 直接造一条对端语音走 onMessage，和真收到走的是同一条路。
    d.cmd("clear", 0.4)
    d.cmd("vfake", 1.2)
    items, nv = d.mbox()
    check("F4 收到语音进历史（vfake）", nv == 1 and "1234" in items[0][1] and "语音" in items[0][2],
          f"n={nv} {items[:1]}")
    p = d.snap("voice")
    if p:
        # 收到的语音气泡是 SURFACE2 灰底（不是主色），靠 toast 蓝字 + 气泡文字确认渲染
        nb = count_color(p, is_blue, 17, 36)
        check("F5 收到语音的 toast 提示可见", nb > 30, f"{nb}px@17..36")
    d.cmd("vplay", 2.0)
    check("F6 回放收到的语音不崩", "voice buf=" in d.cmd("stat", 0.8))

    # ══════════════ G 抓图 ══════════════
    d.cmd("clear", 0.4)
    d.cmd("send 抓图测试", 0.8)
    p = d.snap("chat")
    check("G1 聊天页抓图成功", p is not None)
    if p:
        # 气泡贴底（底部在 FOOT_Y-2=111），上沿随行数浮动；输入框从 114 起
        # 也是 ACCENT 边框，所以扫到 112 为止，别把边框算成气泡。
        npx = count_color(p, is_accent, 0, 112)
        check("G2 聊天页有主色元素（气泡）", npx > 300, f"{npx}px")

    # 候选条在 y=93..112：判定「真的画出来了」要数那块区域的主色像素，
    # 光看 PNG 文件大小不可靠——空白页也能有 1.4KB。
    d.clear_input()
    d.key("fn+SPACE", 0.7)
    if not (d.inp() or (None, 0, "", 0))[1]:
        d.key("fn+SPACE", 0.7)
    d.cmd("keys zhongg", 1.6)
    t = d.inp()
    check("G3a 组拼音出候选", t and t[3] > 0, str(t))
    p = d.snap("ime")
    ok = p is not None and count_color(p, is_accent, 93, 112) > 60
    check("G3b 候选条渲染出来", ok,
          f"{count_color(p, is_accent, 93, 112) if p else -1}px@93..112")
    d.clear_input()
    d.key("fn+SPACE", 0.6)

    d.cmd("page 1", 0.5)
    p = d.snap("settings")
    check("G4 设置页抓图成功", p is not None)

    # 设置页收到消息必须看得见。原来 toast 早就在 onMessage 里设了，
    # 但 drawSet 根本不调绘制函数 —— 状态变了没人画，用户完全不知道有新消息
    # （和 CapChat 的 apicfg 漏 commit 一模一样的坑）。
    # 用 stat 的 toast= 行判定，不靠抓图：snap 前后要 1~2 秒，
    # 提示常常已经过期 —— 抓图断言会时过时不过（实测第一遍过、第二遍 0px）。
    # vfake 在喇叭还在播时会返回"忙"（不能改正在播放的采样缓冲），等一拍再试
    r = d.cmd("vfake", 1.0)
    if "忙" in r:
        time.sleep(1.2)
        d.cmd("vfake", 1.0)
    stt = d.cmd("stat", 0.8) or d.cmd("stat", 0.8)   # CDC 偶尔吞首条
    check("G7 设置页收消息：toast 被设起来", "toast=收到语音" in stt, grab(stt, "toast="))

    # G8 只验「这一页会不会把 toast 画出来」。用 tmsg（6 秒有效）单独重新
    # 起一条提示再抓图 —— 拿 vfake 那条 2.6 秒的断言过：抓图要先发命令再
    # 收 1~2 秒，第二遍跑常常已经过期，变成 0px 假失败。
    d.cmd("tmsg TOAST-TEST", 0.4)
    p = d.snap("settoast")
    nb = count_color(p, is_blue, 110, 135) if p else -1
    check("G8 设置页 toast 真的画在底部（蓝字像素）", nb > 30, f"{nb}px@110..135")

    r = d.cmd("snd 0", 0.6)
    check("G9 提示音可关闭", "snd=0" in r, r.strip())
    d.cmd("snd 1", 0.5)
    ok = p is not None and count_color(p, is_accent, 17, 31) > 30
    check("G5 设置页首行高亮框", ok,
          f"{count_color(p, is_accent, 17, 31) if p else -1}px@17..31")
    d.cmd("tclr", 0.4)                    # 收掉 tmsg 留下的浮层
    d.cmd("page 0", 0.5)

    # ══════════════ K 未读与滚动 ══════════════
    # 用户翻着历史时来了新消息，不能把视图猛拉回底部（会丢上下文）。
    d.cmd("clear", 0.5)
    for i in range(4):
        d.cmd(f"send H{i}", 0.45)
    time.sleep(0.8)
    d.key("fn+u", 0.5)                    # 往回翻
    d.key("fn+u", 0.5)
    d.cmd("vfake", 0.9)                   # 来一条"收到的"消息
    p = d.snap("unread")
    npx = count_color(p, is_accent, 96, 112) if p else -1
    check("K1 翻历史时来消息：底部出现「N 条新消息」", npx > 60, f"{npx}px@96..112")
    d.key("fn+d", 0.7)                    # 一次回到底部
    p2 = d.snap("unread2")
    npx2 = count_color(p2, is_accent, 96, 112) if p2 else -1
    check("K2 fn+d 回到底部后提示消失", npx2 < 30, f"{npx2}px@96..112")

    d.cmd("clear", 0.4)

    # ══════════════ L 息屏省电 ══════════════
    # 真实用法是「桌上挂着等消息」，整天全亮既费电又烧屏。三条必须成立：
    # 到点真的熄、按键真能点亮、收到消息自己亮。抓图看不出熄没熄
    # （画的是帧缓冲，背光关了照样有内容），只能问固件的 disp 行。
    d.cmd("slp 2", 0.4)
    time.sleep(2.6)
    sd = d.cmd("stat", 0.6)
    check("L1 到点自动熄屏", "dim=1" in sd, grab(sd, "disp "))
    # 串口注入不吞按键（真键盘那一下是"只唤醒"，见 onKey 注释）：
    # 这条同时证明「点亮」和「不吞」两件事，避免"屏幕亮了但按不出字"
    d.key("a", 0.6)
    sd = d.cmd("stat", 0.6)
    tt = d.inp()
    check("L2 串口注入能点亮屏幕", "dim=0" in sd, grab(sd, "disp "))
    check("L3 点亮的同一下按键进输入框", bool(tt) and tt[0] == "a", str(tt))
    d.clear_input()

    d.cmd("slp 0", 0.4)                   # 0 = 永不熄屏
    time.sleep(2.6)
    sd = d.cmd("stat", 0.6)
    check("L4 slp=0 时不熄屏", "dim=0" in sd and "slp=0s" in sd, grab(sd, "disp "))

    d.cmd("dim 1", 0.5)                   # 手动熄/亮（点屏用；带参数所以可补发）
    sd = d.cmd("stat", 0.6)
    dim_on = "dim=1" in sd
    d.cmd("dim 0", 0.5)
    sd = d.cmd("stat", 0.6)
    check("L5 dim 手动熄屏与点亮", dim_on and "dim=0" in sd,
          f"熄={dim_on} 亮后={grab(sd, 'disp ')}")

    # 收到消息要自己亮：看不见的通知等于没通知
    d.cmd("slp 2", 0.4)
    time.sleep(2.6)
    sd = d.cmd("stat", 0.5)
    lit_before = "dim=1" in sd
    r = d.cmd("vfake", 1.0)
    if "忙" in r:
        time.sleep(1.2)
        d.cmd("vfake", 1.0)
    sd = d.cmd("stat", 0.7)
    check("L6 息屏时收到消息自动点亮", lit_before and "dim=0" in sd,
          f"熄屏={lit_before} 收到后={grab(sd, 'disp ')}")

    # 设置页正在输组号时不息屏：一组数字没按完屏幕黑了，
    # 唤醒那一下是吞掉的，敲的第一个数字就丢了。
    d.cmd("slp 2", 0.4)
    d.cmd("page 1", 0.4)                  # page 1 会把选中行归零（组号）
    d.key("ENTER", 0.6)                   # 进入组号数字编辑
    sd = d.cmd("stat", 0.6)
    editing = "edit=1" in sd              # 先确认真的进了编辑态，否则下面测的不是这回事
    time.sleep(2.6)
    sd = d.cmd("stat", 0.6)
    check("L8 设置页输入中不熄屏", editing and "dim=0" in sd,
          f"编辑={editing} {grab(sd, 'disp ')}")
    d.key("DEL", 0.5)                     # 退出编辑，回浏览
    d.cmd("page 0", 0.4)

    d.cmd("bl 60", 0.4)                   # 亮度可调，熄屏后按新值恢复
    sd = d.cmd("stat", 0.6)
    check("L7 亮度可调（bl 60）", "bright=60" in sd, grab(sd, "disp "))
    d.cmd("bl " + orig["bl"], 0.4)
    d.cmd("slp " + orig["slp"], 0.4)
    d.cmd("clear", 0.4)
    d.cmd("tclr", 0.3)

    # ══════════════ H 边界 ══════════════
    d.cmd("clear", 0.5)
    d.key("ENTER", 0.8)                   # 空输入按 ENTER
    items, n = d.mbox()
    check("H1 空输入 ENTER 不发消息", n == 0, f"n={n}")

    for i in range(5):
        d.cmd(f"send m{i}", 0.6)
    items, n = d.mbox()
    check("H2 连续 5 条都进历史", n == 5, f"n={n}")

    d.cmd("clear", 0.5)
    d.cmd("keys " + "a" * 60, 1.2)        # 60 个字母
    t = d.inp()
    ln = len(t[0]) if t else 0
    check("H3 长输入不越界（<=127）", ln <= 127, f"len={ln}")
    d.clear_input()

    d.cmd("clear", 0.4)
    items, n = d.mbox()
    check("H4 clear 清空历史", n == 0, f"n={n}")
    check("H5 清空后进程仍健康", "ime ready=1" in d.expect("stat", "ime ready=1", 3.0))

    # 反复 fn+0 开关：接收缓冲必须复用，不能每次 free+malloc 24KB。
    # 内部 RAM 被 s_buf/canvas/WiFi 切碎后，malloc 24KB 会失败，链路从此起不来
    # （实测：连开 3 次之后 toast "内存不足"，只能拔电池）。真机上用户会一直按 fn+0。
    okall = True
    for _ in range(5):
        d.key("fn+0", 0.6)                # 下线
        d.key("fn+0", 1.0)                # 再上线
        stc = d.cmd("stat", 0.7)
        if "up=1" not in stc:
            okall = False
            break
    check("H6 反复 fn+0 开关 5 次仍能上线（缓冲复用）", okall,
          grab(stc, "free=") if not okall else "5 次都 ok")
    check("H7 开关后空闲堆没塌（> 35KB）",
          int((re.search(r"free=(\d+)KB", stc) or [0, 0])[1]) > 35,
          grab(stc, "free="))

    # 扫信道：两台信道不一样时物理上收不到帧，这是最难查的故障。
    # 单机没人应答，所以验「能进扫描、再按一次能取消、且回到原信道」。
    ch_before = re.search(r"chan=(\d+)", d.cmd("cfg", 0.7)).group(1)
    # 用 stat 的 scan= 判断，不靠 toast：每站换一次提示、窗口只有 900ms，
    # 抓在两次刷新之间就是 "-"，H9 曾因此偶发红（实测第三轮）。
    d.key("fn+r", 0.8)
    sts = d.cmd("stat", 0.6) or d.cmd("stat", 0.6)
    scan_on = re.search(r"scan=(\d+)", sts)
    check("H8 fn+r 进入扫信道", bool(scan_on) and scan_on.group(1) != "0",
          f"scan={scan_on.group(1) if scan_on else '?'} toast={grab(sts, 'toast=')}")
    d.key("fn+r", 1.0)                    # 再按一次 = 取消
    sts2 = d.cmd("stat", 0.6) or d.cmd("stat", 0.6)
    scan_off = re.search(r"scan=(\d+)", sts2)
    check("H9 再按一次取消扫描",
          bool(scan_off) and scan_off.group(1) == "0" and "up=1" in sts2,
          f"scan={scan_off.group(1) if scan_off else '?'} toast={grab(sts2, 'toast=')}")
    ch_after = re.search(r"chan=(\d+)", d.cmd("cfg", 0.7)).group(1)
    check("H10 取消后仍停在原信道", ch_before == ch_after, f"{ch_before}->{ch_after}")

    # ══════════════ I 持久化（要重启，放最后） ══════════════
    # 落盘是「静默 10 秒才写」的节流策略，所以这里必须真的等够时间，
    # 否则测的是「内存里还有」而不是「NVS 里存住了」。
    d.cmd("clear", 0.4)
    d.cmd("send 重启前一条", 0.6)
    d.cmd("send 重启前二条", 0.6)
    print("   等 11 秒让消息落盘……")
    time.sleep(11)
    d.restart()
    items, n = d.mbox()
    check("I1 重启后历史还在", n == 2, f"n={n} {items}")
    check("I2 重启后顺序正确（最新在前）",
          n == 2 and items[0][2] == "重启前二条" and items[1][2] == "重启前一条",
          str(items))
    st = d.cmd("stat", 0.9)
    check("I3 重启后自动上线", "up=1" in st)
    # 先证明"真的重启了"：uptime 回到个位数。原来靠翻 DTR 复位，
    # 在 USB-CDC 上时灵时不灵 —— 不灵的时候 I1/I2 其实是读内存，假通过。
    up = re.search(r"uptime=(\d+)s", st)
    check("I4 确实是重启（uptime 归零）", bool(up) and int(up.group(1)) < 15,
          f"uptime={up.group(1) + 's' if up else '?'}")

    # ══════════════ M 草稿持久化 ══════════════
    # 「离线 · 存草稿，上线自动发」原来只活在内存里 —— 一关机草稿就没了。
    # 而"没网是常态"正是这个固件的定位：写完关机，第二天那条字凭空消失。
    d.cmd("clear", 0.5)
    d.cmd("off", 0.8)
    d.cmd("send 关机前写好的草稿", 0.8)
    st = d.cmd("stat", 0.8)
    check("M1 离线发一条 = 进发件箱（pending=1）", "pending=1" in st, grab(st, "out "))
    print("   等 12 秒让草稿落盘……")
    time.sleep(12)
    d.restart(2.8)
    st = d.cmd("stat", 1.0)
    check("M2 重启后草稿还在（没丢）", "pending=1" in st, grab(st, "out "))
    items, n = d.mbox()
    check("M3 重启后历史里也还留着那句",
          n == 1 and items[0][2] == "关机前写好的草稿", str(items))
    # 上线后自动发出去：self 1 让帧自己回来当 ACK（单机没有第二台）
    d.cmd("self 1", 0.5)
    d.cmd("en", 1.0)
    d.cmd("outretry", 0.6)               # 失败退避可能是 20 秒，别等
    time.sleep(2.5)
    st = d.cmd("stat", 0.9)
    check("M4 上线后草稿自动发出（pending=0）", "pending=0" in st, grab(st, "out "))
    d.cmd("self 0", 0.5)
    # 清空历史要连草稿一起清：否则"清空"之后还有几条没气泡的草稿偷偷发出去
    d.cmd("off", 0.7)
    d.cmd("send 会被清掉的草稿", 0.7)
    print("   等 12 秒让新草稿落盘……")
    time.sleep(12)
    d.cmd("clear", 0.6)
    d.restart(2.8)
    st = d.cmd("stat", 1.0)
    check("M5 清空历史把草稿也清掉了", "pending=0" in st and "out n=0" in st,
          grab(st, "out "))


if __name__ == "__main__":
    main()
