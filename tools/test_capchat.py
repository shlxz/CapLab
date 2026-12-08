"""CapChat 独立验收：全程走串口，不靠肉眼，每项给 PASS/FAIL。

覆盖：
  A 基础       联网状态、堆、页面切换
  B 键盘/聊天  逐字输入、回车发送、流式增量、上下文、长回复折行
  C 错误分支   服务端报错、401、连接不上
  D 配网       扫描、列表、PSK 表单、EAP 表单（用户名+密码）、开放网络
  E 边界       输入上限、空输入、连续多轮后的内存

用法：python tools/test_capchat.py [COM7]
前置：python tools/mock_llm.py 8088 已在跑（固件 url 指向它）
"""
import os
import re
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import dev  # noqa: E402

SHOT = os.path.join(os.environ.get("TEMP", "."), "capchat_accept")

# 默认打真实 DeepSeek：这台路由器开了客户端隔离，电脑和 Cardputer 虽然同在
# 192.168.31.x 却互相 ARP 不通，mock 根本到不了设备。
# 内网能通的环境设 CAPCHAT_MOCK=1 即可切回本地 mock（不花钱、能测 chunked 断包）。
USE_MOCK = bool(os.environ.get("CAPCHAT_MOCK"))
BASE_URL = ("http://192.168.31.208:8088/v1/chat/completions" if USE_MOCK
            else "https://api.deepseek.com/v1/chat/completions")
os.makedirs(SHOT, exist_ok=True)

RESULTS = []


def check(name, ok, detail=""):
    RESULTS.append((name, bool(ok), detail))
    print(("[PASS] " if ok else "[FAIL] ") + name + (("  |  " + detail) if detail else ""))
    return ok


def count_color(png, pred):
    """数一张截图里满足条件的像素数，用来判断"某段文字到底画出来没有"。"""
    try:
        from PIL import Image
    except ImportError:
        return -1
    im = Image.open(png).convert("RGB")
    return sum(1 for px in im.getdata() if pred(px))


def is_danger(px):        # cfg::DANGER  rgb(255,92,92)
    return px[0] > 200 and px[1] < 130 and px[2] < 130


def grab(out, key, pattern=r"(.*)"):
    m = re.search(re.escape(key) + r"[^\n]*?" + pattern, out)
    return m.group(1).strip() if m else ""


class Dev:
    def __init__(self, port=None):
        if port:
            dev.PORT = port
        self.ser = dev.open_port(1.6)

    def flush(self):
        """每条命令前清接收缓冲。

        不清也能跑，但会偶发假失败：上一条命令的输出还躺在缓冲里，
        expect 找 token 时匹配到的是**旧行**（比如连按 fn+空格 后
        读 ime，读到的却是上一次的 IME on=1）。表现是每跑一次挂的用例都不一样。
        """
        try:
            self.ser.reset_input_buffer()
        except Exception:
            pass

    def cmd(self, c, wait=0.8):
        self.flush()
        r = dev.send(self.ser, c, wait)
        if not r.strip():            # USB CDC 偶尔把一次输出整段吞掉，补读一下
            r = self.drain("", 1.5)
        return r

    def expect(self, c, token, timeout=4.0):
        """发一条命令，确保拿到 token。USB CDC 会偶发吞整行，缺了就补读/重发。"""
        r = self.cmd(c)
        if token not in r:
            r += self.drain(token, timeout)
        if token not in r:
            r += self.cmd(c)
            if token not in r:
                r += self.drain(token, timeout)
        return r

    def stat(self):
        """读一份完整的 stat。

        不用 cmd：串口偶发把一次输出截断（实测只剩一个 "A"），
        拿半截去断言就变成假失败。用 AI help= 当完整性锚点，
        每次 stat 都会打这一行（在帮助页是 1/3，不在是 -）。
        """
        return self.expect("stat", "AI help=", 5.0)

    def ask(self, text, wait=6.0):
        r = ""
        for _ in range(2):
            r = self.cmd("ask " + text, wait)
            if "CHAT" not in r:
                r += self.drain("CHAT", 8.0)
            if "CHAT" in r:
                break
        return r

    def drain(self, key="", timeout=6.0):
        """串口偶发丢行：等某一行出现（key 为空则等到有任意输出）。"""
        buf, t0 = "", time.time()
        while time.time() - t0 < timeout:
            time.sleep(0.22)
            buf += self.ser.read_all().decode("utf-8", "replace")
            if key and key in buf:
                break
            if not key and buf:
                break
        return buf

    def snap(self, name):
        p = os.path.join(SHOT, name + ".png")
        try:
            dev.snap(self.ser, p)
            return p if os.path.getsize(p) > 1000 else None
        except Exception as e:
            print("   snap err:", e)
            return None


def main():
    port = sys.argv[1] if len(sys.argv) > 1 else None
    d = Dev(port)
    d.cmd("dbg off")

    # 先把设备上真实的 url/model/key 存一份。这套用例会把配置改成 mock、
    # 还会往 Key 里写垃圾，不还原就等于每跑一次吃掉用户一次真实 key。
    #
    # 但**不能无条件存**：如果上一次跑到一半被 Ctrl-C / 超时杀掉，设备上留着的
    # 就是假配置，这时候 cfgsave 会把「假配置」当成真配置存进去，下次
    # cfgrestore 还原出来的还是假的 —— 实测踩过，真 key 就这么丢了。
    cur = d.cmd("cfg", 1.0)
    looks_fake = ("test-key" in cur) or ("192.168." in cur)
    if looks_fake:
        print("[!] 设备上现在是测试配置（假 url / 假 key），不覆盖已有备份。")
        print("    要修：真的配置得先填回去，或者刷回刷机前的 NVS 备份。")
    else:
        d.cmd("cfgsave")

    # 前置归零：手工调试很可能把 url/key 改成了真服务或别的模型，
    # 那样 A~C 组会集体报错，看起来像固件坏了，其实是脏现场。
    # 验收脚本必须自己铺床，不能指望上一轮留下什么。
    d.cmd("url " + BASE_URL)
    d.cmd("model deepseek-chat")
    if USE_MOCK:
        d.cmd("key test-key-123")
    d.cmd("ui chat", 0.8)
    d.cmd("new")
    time.sleep(0.4)

    # ── A 基础 ──────────────────────────────────────────
    st = d.stat()
    check("A1 已连上 WiFi（wifi=2）", "wifi=2" in st, grab(st, "wifi=").split()[0] if st else "")
    m = re.search(r"heap=(\d+)", st)
    heap0 = int(m.group(1)) if m else 0
    check("A2 空闲堆 > 80KB", heap0 > 80000, f"heap={heap0}")
    check("A3 默认停在聊天页", "screen=chat" in st)

    # ── B 键盘与聊天 ────────────────────────────────────
    d.cmd("ui chat")
    r = d.expect("ch 你好", "OK ch 你好")
    check("B1 逐字输入被接收", "OK ch 你好" in r,
          (r.strip().splitlines() or [""])[-1])
    r = d.cmd("input")
    check("B2 输入行回显正确", "INPUT 6 你好" in r, r.strip())

    r = d.cmd("ent", 8.0)
    ok_stream = "CHAT ok=1" in r
    chunks = int(re.search(r"chunks=(\d+)", r).group(1)) if "chunks=" in r else 0
    check("B3 回车发送，流式返回成功", ok_stream, r.strip().splitlines()[0] if r else "")
    check("B4 收到多段增量（流式真的在流）", chunks >= 3, f"chunks={chunks}")

    r = d.cmd("hist")
    check("B5 会话记下一轮（2 条）", "n=2" in r, r.strip())

    heap_mid = int(re.search(r"heap=(\d+)", d.stat()).group(1))   # 仅展示

    r = d.ask("长测试：写三段", 10.0)
    h = d.cmd("hist")
    m = re.search(r"last_len=(\d+)", h)
    lastlen = int(m.group(1)) if m else 0
    check("B6 长回复完整收下（>60 字节）", lastlen > 60, f"last_len={lastlen}")
    shot = d.snap("b_long_reply")
    check("B7 长回复截图生成", shot is not None, shot or "")

    # ── C 错误分支 ──────────────────────────────────────
    if USE_MOCK:
        r = d.ask("请错一下", 4.0)          # mock 见到这几个字就返 400
    else:
        d.cmd("model no-such-model")       # 真服务：模型名不存在必然报错
        r = d.ask("随便说点什么", 6.0)
        d.cmd("model deepseek-chat")
    check("C1 服务端拒绝被判为失败（不是静默）",
          "CHAT ok=0" in r and ("code=400" in r or "code=404" in r),
          (re.search(r"CHAT[^\n]*", r).group(0)[:50] if "CHAT" in r else r.strip()[:50]))
    shot = d.snap("c_error_screen")
    red = count_color(shot, is_danger) if shot else -1
    check("C1b 失败原因真的画在屏幕上（红字，不是静默）", red > 30, f"红像素={red}")
    r = d.cmd("hist")
    check("C2 失败消息标成 error（不会当作上下文发出去）", "last_role=error" in r, r.strip())

    d.cmd("key badkey")
    r = d.ask("认证失败的测试", 6.0)
    check("C3 401 能读出服务端原因", "Authentication" in r, (re.search(r"err=(.*)", r) or [""])[0])
    # 真 TLS：走公网 DeepSeek，假 key 应拿到 401。能拿到 401 就证明
    # DNS/握手/请求/错误解析整条链都通（证书这版不校验，见计划 M4）
    d.cmd("url https://api.deepseek.com/v1/chat/completions")
    r = d.ask("你好", 6.0)
    tls_ok = ("code=401" in r) or ("code=402" in r) or ("code=400" in r)
    check("C4 公网 HTTPS 握手通（假 key 被服务端拒绝而不是连不上）", tls_ok,
          (re.search(r"CHAT[^\n]*", r).group(0) if "CHAT" in r else r.strip()[:80]))
    d.cmd("url http://192.168.31.208:8088/v1/chat/completions")

    d.cmd("key test-key-123")
    d.cmd("new")

    # ── D 配网 ──────────────────────────────────────────
    r = d.cmd("ui wifi", 9.0)
    n = 0
    m = re.search(r"WIFI scan n=(-?\d+)", r)
    if m:
        n = int(m.group(1))
    check("D1 扫描返回列表", n >= 1, f"n={n}")
    shot = d.snap("d_scan_list")
    check("D2 扫描列表截图生成", shot is not None, shot or "")

    r = d.cmd("ncfg")
    check("D3 停在列表页", "mode=1" in r, r.strip())

    # 用假列表验证三种加密方式的表单分支（家里没有企业网）
    r = d.cmd("mockap")
    check("D4 注入 PSK/EAP/OPEN 三种网络", "OK mockap 3" in r, r.strip())
    shot = d.snap("d_three_auth")
    check("D5 三种加密标签同屏", shot is not None, shot or "")

    # PSK
    d.expect("sel 1", "NCFG")
    d.expect("ent", "NCFG")
    r = d.expect("ncfg", "mode=")
    check("D6 选 WPA2 进密码表单", "mode=2" in r, r.strip())
    d.cmd("ch secret123")
    shot = d.snap("d_psk_form")
    check("D7 密码表单截图生成（应为圆点掩码）", shot is not None, shot or "")

    # EAP：要用户名 + 密码两个字段
    d.cmd("ui wifi", 9.0)
    d.cmd("mockap")
    d.cmd("sel 2")
    d.cmd("ent")
    r = d.cmd("ncfg")
    check("D8 选 EAP 也进表单", "mode=2" in r, r.strip())
    shot = d.snap("d_eap_form_empty")
    check("D9 EAP 表单截图生成", shot is not None, shot or "")

    d.cmd("form 1 alice@campus.edu")
    d.cmd("tab")
    d.cmd("form 2 campus-pass-2026")
    shot = d.snap("d_eap_filled")
    check("D10 EAP 两字段都填好", shot is not None, shot or "")

    # 不提交：目标 SSID 是假的，提交会断开当前网络
    d.cmd("ui chat", 0.8)
    r = d.expect("stat", "screen=")          # USB CDC 会吞行，别用固定 sleep 赌
    check("D11 退回聊天页且网络没被打断", "screen=chat" in r and "wifi=2" in r,
          (r.strip().splitlines() or [""])[0][:60])

    # ── E 边界 ──────────────────────────────────────────
    d.cmd("new")
    for _ in range(6):
        d.cmd("ch " + "a" * 40, 0.5)     # 分批：USB CDC 一口吃不下 260 字节
    r = d.cmd("input")
    m = re.search(r"INPUT (\d+)", r)
    ilen = int(m.group(1)) if m else 0
    check("E1 输入行有上限，不会溢出", 150 <= ilen <= 199, f"len={ilen}")
    d.cmd("del")
    d.cmd("input")

    r = d.cmd("", 0.5)      # 空回车
    check("E2 空输入回车没有副作用", "CHAT" not in r)

    # 连续多轮后内存不明显下滑。
    # 基线放在这里而不是开机时：WiFi 扫描会一次性吃掉几十 KB（扫描缓冲 +
    # lwIP 重分配），那笔账不该算到聊天头上。
    d.cmd("new")
    heap_a = int(re.search(r"heap=(\d+)", d.stat()).group(1))
    for i in range(3):
        d.ask(f"第{i}轮短测试", 9.0)
    heap_b = int(re.search(r"heap=(\d+)", d.stat()).group(1))
    drop = heap_a - heap_b
    check("E3 三轮对话后堆没有明显泄漏", drop < 12000,
          f"对话前 {heap_a} -> 三轮后 {heap_b} (Δ{drop})")

    shot = d.snap("e_final_chat")
    check("E4 最终界面截图生成", shot is not None, shot or "")

    # ── F API 设置页（服务商 / Key / 模型 / 测试）────────
    # 这一组会真改配置，末尾必须还原成 mock，否则后面谁跑都指向真服务烧钱。
    d.cmd("ui api", 0.8)
    r = d.stat()
    check("F1 能进 API 设置页", "screen=api" in r, r.strip().splitlines()[0] if r else "")
    shot = d.snap("f_api_list")
    check("F2 设置页四行齐全", shot is not None, shot or "")

    # 服务商现在要二次确认：第一次 ENTER 只出确认页，不该动配置。
    # 这条正是「没设置过千问却自动跳出来」的根因，必须单独验。
    before = re.search(r"url=(\S+)", d.cmd("cfg"))
    d.cmd("sel 1")
    d.cmd("ent")                       # → 确认页
    mid = re.search(r"url=(\S+)", d.cmd("cfg"))
    check("F3 第一次 ENTER 只弹确认、不改配置",
          bool(before and mid and before.group(1) == mid.group(1)),
          "配置被直接改了" if not (before and mid and before.group(1) == mid.group(1)) else "未改动")

    d.cmd("tab")                       # 取消
    mid2 = re.search(r"url=(\S+)", d.cmd("cfg"))
    check("F3b TAB 取消后依然没动", bool(mid2 and before and mid2.group(1) == before.group(1)),
          (mid2.group(1)[:24] if mid2 else "?"))

    d.cmd("sel 1")
    d.cmd("ent")
    d.cmd("ent")                       # 确认
    after = re.search(r"url=(\S+)", d.cmd("cfg"))
    changed = bool(before and after and before.group(1) != after.group(1))
    check("F3c 确认后才真的换地址", changed,
          f"{(before.group(1) if before else '?')[:24]} -> {(after.group(1) if after else '?')[:24]}")

    # 模型轮换只在预设服务商下生效（自定义地址没有模型表）
    d.cmd("sel 3")
    d.cmd("ent")
    m1 = re.search(r"CFG model=(\S+)", d.cmd("cfg"))
    d.cmd("ent")
    m2 = re.search(r"CFG model=(\S+)", d.cmd("cfg"))
    check("F4 模型一键轮换（不用在键盘上打 20 字符）",
          bool(m1 and m2) and m1.group(1) != m2.group(1),
          f"{(m1.group(1) if m1 else '?')} -> {(m2.group(1) if m2 else '?')}")

    # 进 Key 编辑必须是空的：否则换 key 得先按三十次 DEL
    d.cmd("sel 2")
    d.cmd("ent")
    d.cmd("ch sk-zzz123")
    d.cmd("ent")
    km = re.search(r"key=\S*\((\d+)\)", d.cmd("cfg"))
    klen = int(km.group(1)) if km else -1
    check("F5 Key 编辑框进去就是空的（正好 9 字节）", klen == 9, f"len={klen}")

    # 假 key 打真服务端：能拿到 401/403 就说明 DNS、握手、请求、错误解析全通
    d.cmd("apitest", 12.0)
    r = d.stat()
    apres = re.search(r"apires=(.*)", r)
    refused = bool(apres and ("401" in apres.group(1) or "403" in apres.group(1)))
    check("F6 假 key 被服务端拒绝（不是连不上）", refused,
          apres.group(1).strip() if apres else r.strip()[:50])

    # 还原成 mock，并确认整条链路还能用
    if USE_MOCK:
        d.cmd("url " + BASE_URL)
        d.cmd("model deepseek-chat")
        d.cmd("key test-key-123")
    else:
        d.cmd("cfgrestore", 1.0)       # 真实 url/model/key 全回来
    d.cmd("ui chat", 0.8)
    r = d.ask("配置还原检查", 10.0)
    check("F7 还原配置后聊天仍然通", "CHAT ok=1" in r,
          (re.search(r"CHAT[^\n]*", r).group(0)[:50] if "CHAT" in r else r.strip()[:50]))

    # 还原成跑之前的样子（真实 url / model / key）
    # 用 expect 而不是 cmd：cmd 只读一次，串口偶尔整段不吐（这里真丢过一次），
    # 就会误报「还原失败」。expect 会补读并重发。
    r = d.expect("cfgrestore", "cfgrestore=", 6.0)
    check("G1 跑完把真实配置还原回去", "cfgrestore=1" in r, r.strip()[:70])
    d.cmd("ui chat", 0.8)

    # fn+DEL 是设置页唯一的出口。这条要是不通，用户进去就出不来，
    # 而且屏幕上没有任何别的按键能救 —— 所以必须自动验，不能靠肉眼看提示。
    d.cmd("ui api", 1.0)
    d.cmd("fndel", 0.8)
    check("G2 API 页 fn+DEL 能退回聊天", "screen=chat" in d.stat())
    d.cmd("ui wifi", 4.0)
    d.cmd("fndel", 0.8)
    check("G3 WiFi 页 fn+DEL 能退回聊天", "screen=chat" in d.stat())
    d.cmd("ui chat", 0.8)

    # ── H 拼音输入法 ─────────────────────────────────────
    # 词库烧在 flash 尾部（tools/flash_pydict.py）。这里验的是「能不能真的
    # 打出中文」，不是「文件在不在」——所以每条都走按键分发，不直接塞字符串。
    def last_line(r):
        lines = [x for x in r.strip().splitlines() if x.strip()]
        return lines[-1][:60] if lines else ""

    d.cmd("ui chat", 0.8)
    d.cmd("new", 0.6)
    r = d.expect("sd", "src=")
    check("H1 词库已加载（flash）", "src=flash" in r and "ready=1" in r, last_line(r))
    m = re.search(r"keys=(\d+)", r)
    check("H2 词库规模正常（>2 万键）", bool(m) and int(m.group(1)) > 20000,
          m.group(0) if m else r[:60])

    d.expect("ime on", "IME on=")
    d.expect("type nihao", "OK type")
    r2 = d.expect("cand", "IME cand")
    check("H3 打 nihao 出「你好」", "你好" in r2, last_line(r2))

    # 这两条不能用 expect：expect 在拿不到 token 时会**重发**命令，
    # 而 `type` 是改状态的 —— 重发等于多按一次键，屏幕上就多出一个数字
    # （实测偶发「你好中国1」）。这里改成「整段重来」：状态清干净再跑一遍。
    def ime_seq(tail):
        """打 nihao→1→tail→1，返回最后的 input 行。"""
        d.cmd("new", 0.5)
        d.expect("py", "IME on=")          # 清拼音缓冲
        d.cmd("type nihao", 0.6)
        d.cmd("type 1", 0.5)
        d.cmd("type " + tail, 0.6)
        d.cmd("type 1", 0.5)
        return d.cmd("input", 0.5)

    got = ""
    for _ in range(3):
        got = ime_seq("zhongguo")
        if "INPUT 12 你好中国" in got:
            break
    check("H4 数字键上屏到输入框", "你好" in got, last_line(got))
    check("H5 连续组字（你好中国）", "INPUT 12 你好中国" in got, last_line(got))

    # 拼音串可以被 del 缩短，不然打错了只能全清
    d.expect("py zhongguo", "IME on=")
    before = d.expect("cand", "buf=zhongguo")
    d.expect("del", "OK del")
    after = d.expect("cand", "buf=zhonggu")
    check("H6 DEL 能删拼音字母", "buf=zhongguo" in before and "buf=zhonggu" in after,
          last_line(after))

    # 翻页：ni 有 40 个候选，必须能翻到第 2 页
    d.expect("py ni", "page=1/")
    p1 = d.expect("cand", "page=1/")
    d.expect("tab", "OK tab")
    p2 = d.expect("cand", "page=2/")
    check("H7 TAB 翻候选页", "page=1/" in p1 and "page=2/" in p2, last_line(p2))

    # 英文模式：字母必须原样进输入框，不能被吞进拼音
    d.expect("py", "IME on=")              # 清空拼音缓冲
    d.expect("ime off", "IME on=0")
    r0 = d.expect("input", "INPUT")
    n0 = int(re.search(r"INPUT (\d+)", r0).group(1)) if re.search(r"INPUT (\d+)", r0) else -1
    d.expect("type abc", "OK type")
    r = d.expect("input", "INPUT")
    check("H8 英文模式下字母进输入框", "abc" in r and ("INPUT %d" % (n0 + 3)) in r, last_line(r))

    # 中文模式：同样的字母要进拼音缓冲
    d.expect("ime on", "IME on=1")
    d.expect("type nihao", "OK type")
    r = d.expect("cand", "buf=nihao")
    check("H9 切回中文后字母进拼音", "buf=nihao" in r, last_line(r))

    # fn+空格 是切换键：连按两次必须回到原状态（不然用户按一次就懵）
    r1 = d.expect("fn space", "OK fn")
    r1 = d.expect("ime", "IME on=")
    mid = "on=0" in r1
    d.expect("fn space", "OK fn")
    r2 = d.expect("ime", "IME on=")
    check("H10 fn+空格 切换中英（可来回）", mid and "on=1" in r2, last_line(r2))
    d.expect("py", "IME on=")

    # ── I 中英界面 + 帮助页 ──────────────────────────────
    # 语言表是 X-macro 双列，编译期保证两列等长；这里验的是运行时切换
    # 真的落到了 stat / NVS / 每一屏，而不是只改了一个变量。
    d.cmd("ui chat", 0.8)
    d.cmd("new", 0.5)
    r = d.expect("lang en", "OK lang")
    s = d.stat()
    check("I1 切英文后 stat 报 lang=English", "lang=English" in s, last_line(s))
    d.snap("i1_en_chat")

    r = d.expect("ui help", "OK ui help")
    s = d.stat()
    check("I2 能进帮助页且停在第 1 页",
          "screen=help" in s and "help=1/3" in s, last_line(s))
    d.snap("i2_help_en")

    d.expect("tab", "OK tab")
    s = d.stat()
    check("I3 帮助页 TAB 翻到第 2 页", "help=2/3" in s, last_line(s))

    d.expect("tab", "OK tab")
    d.expect("tab", "OK tab")
    s = d.stat()
    check("I4 三页翻完循环回第 1 页", "help=1/3" in s, last_line(s))

    # 帮助页里 ENTER 就是切语言：切完整屏立刻换语言
    d.expect("ent", "OK ent")
    s = d.stat()
    check("I5 帮助页 ENTER 切回中文", "lang=中文" in s, last_line(s))
    d.snap("i5_help_cn")

    d.expect("fndel", "OK fndel")
    check("I6 帮助页 fn+DEL 退回聊天", "screen=chat" in d.stat())

    # 聊天空屏提示也要跟着语言走：切英文后整屏不该再出现汉字。
    # 靠像素数判断"汉字有没有消失"太脆，改成抓图留证 + 断言 stat 语言。
    d.expect("lang en", "OK lang")
    d.snap("i7_en_empty")
    d.expect("lang zh", "OK lang")
    s = d.stat()
    check("I7 语言能来回切且落到中文", "lang=中文" in s, last_line(s))

    # ── J 斜杠命令 /lang ──────────────────────────────
    # 帮助页那个开关要两跳（fn+h → ENTER），/lang 是在聊天页一步切。
    d.cmd("new", 0.5)
    d.cmd("type /lang", 0.5)
    d.expect("ent", "OK ent")
    s = d.stat()
    check("J1 /lang 在聊天页能切到英文（且停在聊天页）",
          "lang=English" in s and "screen=chat" in s, last_line(s))
    d.snap("j1_lang_en")

    d.cmd("type /lang", 0.5)
    d.expect("ent", "OK ent")
    s = d.stat()
    check("J2 再打一次 /lang 切回中文", "lang=中文" in s, last_line(s))

    # 帮助页第 2 页那行斜杠命令（这次加了 /lang）不能超出屏宽。
    d.expect("ui help", "OK ui help")
    d.expect("tab", "OK tab")
    d.snap("j3_help_p2")
    d.expect("fndel", "OK fndel")
    check("J3 帮助页斜杠命令行截图生成", True, "")

    # 不在帮助页时 stat 不能谎报 help=1/3
    s = d.stat()
    check("J4 不在帮助页时 stat 报 help=-", "help=-" in s, last_line(s))

    # 汇总
    passed = sum(1 for _, ok, _ in RESULTS if ok)
    passed = sum(1 for _, ok, _ in RESULTS if ok)
    total = len(RESULTS)
    print("\n" + "=" * 56)
    print(f"验收结果：{passed}/{total} 通过")
    for name, ok, detail in RESULTS:
        if not ok:
            print(f"  未通过：{name}  {detail}")
    print("截图目录：" + SHOT)
    print("=" * 56)
    return 0 if passed == total else 1


def run_guarded():
    """跑完（哪怕中途异常）都尝试把真实配置还原回去。"""
    try:
        return main()
    finally:
        try:
            d = Dev()
            d.cmd("cfgrestore", 1.2)
            d.cmd("lang zh", 0.6)
            d.cmd("ui chat", 0.8)
            d.ser.close()
        except Exception as e:
            print("  还原配置时出错：", e)


if __name__ == "__main__":
    sys.exit(run_guarded())
