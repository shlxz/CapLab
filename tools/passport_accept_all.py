#!/usr/bin/env python3
"""CapTalk Passport 一键验收（把整轮证据压成一条命令）

    python tools/passport_accept_all.py               # 全跑（含双机 + 回归）
    python tools/passport_accept_all.py --host-only    # 只跑不需要板子的五段（H1/H2/H3/H4/P1）
    python tools/passport_accept_all.py --rounds 6     # 连发压测轮数（默认 12）
    python tools/passport_accept_all.py --only H1,V1   # 只跑指定阶段
    python tools/passport_accept_all.py --list         # 看阶段清单

为什么要这么一个东西：这个项目的验收散在八个脚本里，每个都有自己的
前提（两个口 / 一个口 / 不用口），而且顺序有依赖 ——
先证明"烧的是这版源码"（A0），再谈语音能不能通；先证明"单机能录能放"，
再谈"两台能对讲"。顺序错了，后面红了也定位不到。

判据一律是**串口里的硬数字**（`ver=` / `mbox n=` / `bytes=` / `[PASS]` 行），
不看 toast、不看抓图 —— 这块屏 SPI 只写不读，`barpx` 已经证明抓不到像素。

退出码：0 全通过；1 有失败；2 环境不满足（口/编译器）。
"""
import argparse
import os
import re
import struct
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)

from passport_link2_test import find_ports, open_port, cmd  # noqa: E402

FW5 = os.path.join(ROOT, "firmware5")
FW4 = os.path.join(ROOT, "firmware4")
CFG5 = os.path.join(FW5, "src", "cfg.h")
CFG4 = os.path.join(FW4, "src", "cfg.h")
TMP = os.environ.get("TEMP", "/tmp")

try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    pass


# ── 小工具 ──────────────────────────────────────────────────
def src_ver(path):
    m = re.search(r'FW_VERSION\s*=\s*"([^"]+)"', open(path, encoding="utf-8").read())
    return m.group(1) if m else "?"


def run_stream(argv, cwd, timeout, prefix="    │ "):
    """跑子进程并**实时**把输出打出来（压测要跑几分钟，静默等于看起来卡死）。"""
    t0 = time.time()
    try:
        p = subprocess.Popen(argv, cwd=cwd, stdout=subprocess.PIPE,
                             stderr=subprocess.STDOUT, bufsize=1,
                             text=True, encoding="utf-8", errors="replace")
    except FileNotFoundError as e:
        return 1, "找不到命令：%s" % e, "", 0.0
    out = []
    while True:
        line = p.stdout.readline()
        if line:
            out.append(line)
            sys.stdout.write(prefix + line)
            sys.stdout.flush()
            continue
        if p.poll() is not None:
            break
        if time.time() - t0 > timeout:
            p.kill()
            p.wait()
            return 124, "超时 %ds" % timeout, "".join(out), time.time() - t0
    rest = p.stdout.read()
    if rest:
        out.append(rest)
        sys.stdout.write(prefix + rest)
    p.wait()
    return p.returncode, "", "".join(out), time.time() - t0


def dwidth(s):
    """显示宽度：汉字按 2 列算，否则表格永远对不齐。"""
    import unicodedata
    return sum(2 if unicodedata.east_asian_width(c) in "WF" else 1 for c in s)


def pad(s, w):
    d = dwidth(s)
    return s + " " * max(0, w - d)


def clip(s, w):
    out = ""
    for c in s:
        if dwidth(out + c) > w:
            break
        out += c
    return out


def count_marks(text):
    """两种写法都要认：link2/stress 打 `[PASS] 名字`，ptt 打 `  发送段: PASS`。"""
    p = len(re.findall(r"\[PASS\]", text)) + len(re.findall(r":\s*PASS", text))
    f = len(re.findall(r"\[FAIL\]", text)) + len(re.findall(r":\s*FAIL", text))
    return p, f


def pick_ports(explicit_a="", explicit_b=""):
    """认出哪个口是 Passport、哪个是 Cardputer。

    按 COM 号排序猜是危险的：两块板都插着时 COM6/COM7 只是枚举顺序，
    重插一次就换。所以这里**问版本号** —— 两个固件的 FW_VERSION 不同，
    对得上哪个就是哪个板。
    """
    cand = [p for p in (explicit_a, explicit_b) if p] or find_ports()
    if not cand:
        return None, None
    v5, v4 = src_ver(CFG5), src_ver(CFG4)
    found = {}
    for port in cand:
        try:
            s = open_port(port, settle=0.4)
        except Exception as e:
            print("  跳过 %s（打不开：%s）" % (port, e))
            continue
        try:
            v = re.search(r"ver=(\S+)", cmd(s, "ver", 0.5))
        finally:
            s.close()
        if not v:
            continue  # 不是我们的固件（或正忙），不留用
        ver = v.group(1).strip()
        if ver == v5:
            found["A"] = (port, ver)
        elif ver == v4:
            found["B"] = (port, ver)
        else:
            print("  %s 报 ver=%s，与源码 %s/%s 都不符（旧固件？）" % (port, ver, v5, v4))
            found.setdefault("?", (port, ver))
    a = found.get("A", (None, None))[0]
    b = found.get("B", (None, None))[0]
    return a, b


# ── 阶段实现（每个返回 (ok, 证据)）─────────────────────────
def stage_host_proto(ctx):
    exe = os.path.join(TMP, "captalk_test_host.exe")
    rc, err, out, _ = run_stream(
        ["g++", "-std=gnu++17", "-O1", "-I", "src", "test/test_proto_host.cpp",
         "src/proto.cpp", "src/link/frag.cpp", "src/crypto.cpp", "-o", exe],
        FW5, 180, "    │ ")
    if rc != 0:
        return False, "编译失败" + ("：" + err if err else "")
    rc, err, out, _ = run_stream([exe], FW5, 120, "    │ ")
    m = re.search(r"通过 (\d+)，失败 (\d+)", out)
    if not m:
        return False, "没拿到汇总行" + ("：" + err if err else "")
    good, bad = int(m.group(1)), int(m.group(2))
    return bad == 0 and rc == 0, "%d 项通过 / %d 失败" % (good, bad)


def stage_host_passport(ctx):
    exe = os.path.join(TMP, "captalk_test_passport.exe")
    rc, err, out, _ = run_stream(
        ["g++", "-std=gnu++17", "-O1", "-I", "src", "test/test_passport_host.cpp",
         "src/proto.cpp", "src/link/frag.cpp", "src/crypto.cpp", "-o", exe],
        FW5, 180, "    │ ")
    if rc != 0:
        return False, "编译失败" + ("：" + err if err else "")
    rc, err, out, _ = run_stream([exe], FW5, 120, "    │ ")
    m = re.search(r"通过 (\d+)，失败 (\d+)", out)
    if not m:
        return False, "没拿到汇总行"
    good, bad = int(m.group(1)), int(m.group(2))
    return bad == 0 and rc == 0, "%d 项通过 / %d 失败" % (good, bad)


def stage_package(ctx):
    """发布包静态自检（只看字节）。这一条不看板子，所以能随时跑。"""
    ver = src_ver(CFG5)
    d = os.path.join(ROOT, "release", "captalk-passport-%s" % ver)
    full = os.path.join(d, "CapTalk-Passport-%s-full.bin" % ver)
    app = os.path.join(d, "CapTalk-Passport-%s-app.bin" % ver)
    if not (os.path.exists(full) and os.path.exists(app)):
        return False, "缺 release/captalk-passport-%s/（先跑出包脚本）" % ver
    data = open(full, "rb").read()
    appbytes = open(app, "rb").read()
    APP_OFF, NVS_OFF, NVS_LEN = 0x20000, 0x9000, 0x5000
    bad = []
    if data[0] != 0xE9:
        bad.append("bootloader 头")
    if struct.unpack("<H", data[0x8000:0x8002])[0] != 0x50AA:
        bad.append("分区表魔数")
    if data[APP_OFF] != 0xE9:
        bad.append("app 头 @0x20000")
    if data[APP_OFF + 0x0C] != 5:
        bad.append("chip_id 不是 5(C3)=%d" % data[APP_OFF + 0x0C])
    if data[APP_OFF:APP_OFF + len(appbytes)] != appbytes:
        bad.append("app 段与 app.bin 不一致")
    nvs = data[NVS_OFF:NVS_OFF + NVS_LEN]
    if nvs != b"\xff" * NVS_LEN:
        bad.append("NVS 非空（%d 字节）" % sum(1 for b in nvs if b != 0xFF))
    i, app0 = 0, None
    while i + 32 <= 0xC00:
        magic, ptype, subtype, off, size = struct.unpack("<HBBII", data[0x8000 + i:0x8000 + i + 12])
        if magic != 0x50AA:
            break
        label = data[0x8000 + i + 12:0x8000 + i + 28].split(b"\x00")[0].decode("utf-8", "replace")
        if not label:
            break
        if label == "app0":
            app0 = off
        i += 32
    if app0 != APP_OFF:
        bad.append("分区表 app0=%s" % (("0x%X" % app0) if app0 is not None else "缺失"))
    if len(data) > 8 * 1024 * 1024:
        bad.append("超过 8MB")
    ev = "%s %s" % (os.path.basename(full), "{:,}B".format(len(data)))
    return (not bad), (ev if not bad else "问题：" + "、".join(bad))


def stage_ver_a(ctx):
    a = ctx.get("a")
    if not a:
        return False, "没有 Passport 口"
    s = open_port(a, settle=0.4)
    try:
        out = cmd(s, "ver", 0.5)
    finally:
        s.close()
    want = src_ver(CFG5)
    return ("ver=%s" % want) in out, "%s 报 %s" % (a, out.strip().splitlines()[0] if out.strip() else "空")


def stage_ver_b(ctx):
    b = ctx.get("b")
    if not b:
        return False, "没有 Cardputer 口"
    s = open_port(b, settle=0.4)
    try:
        out = cmd(s, "ver", 0.5)
    finally:
        s.close()
    want = src_ver(CFG4)
    return ("ver=%s" % want) in out, "%s 报 %s" % (b, out.strip().splitlines()[0] if out.strip() else "空")


def stage_ptt(ctx):
    a = ctx.get("a")
    if not a:
        return False, "没有 Passport 口"
    rc, err, out, _ = run_stream(
        [sys.executable, os.path.join(HERE, "passport_ptt_test.py"),
         "--port", a, "--fill", "6", "--rounds", "3", "--full"],
        ROOT, 420)
    p, f = count_marks(out)
    if rc == 0 and f == 0:
        return True, "发送 / 接收 / 录满 三段全 PASS（%d 个 PASS 行）" % p
    return False, err or ("%d PASS / %d FAIL" % (p, f))


def stage_link2(ctx):
    a, b = ctx.get("a"), ctx.get("b")
    if not (a and b):
        return False, "需要两个口（Passport=%s Cardputer=%s）" % (a, b)
    rc, err, out, _ = run_stream(
        [sys.executable, os.path.join(HERE, "passport_link2_test.py"),
         "--a", a, "--b", b, "--hold", "3.0", "--hold-b", "3"],
        ROOT, 600)
    p, f = count_marks(out)
    # 时长判据在脚本内部已断言（±450ms 且必须是 not mine）
    if rc == 0 and f == 0:
        return True, "双向 3 秒语音 全 PASS（%d 项）" % p
    return False, err or ("%d PASS / %d FAIL" % (p, f))


def stage_stress(ctx):
    a, b = ctx.get("a"), ctx.get("b")
    if not (a and b):
        return False, "需要两个口"
    n = ctx.get("rounds", 12)
    rc, err, out, _ = run_stream(
        [sys.executable, os.path.join(HERE, "passport_link_stress.py"),
         "--a", a, "--b", b, "--rounds", str(n), "--hold", "3.0"],
        ROOT, 300 + n * 45)
    # 压测脚本的收尾行是「全部 24 条都落地  |  24/24」
    m = re.search(r"全部\s*(\d+)\s*条都落地.*?(\d+)/(\d+)", out)
    if rc == 0:
        if m:
            return True, "%s/%s 条落地（时长吻合 + 内存不塌）" % (m.group(2), m.group(3))
        return True, "全通过"
    p, f = count_marks(out)
    return False, err or ((m.group(0) if m else "%d PASS / %d FAIL" % (p, f)))


def _crypt_state(ser):
    """读一端的 stat，抽出加密相关的四个数。

    ⚠ 必须锚定 `^link` 行。Passport 的 stat 里 `rx=` 出现两次
    （link 行是"收齐的消息条数"，enow 行是"射频帧数"），
    取错的话判据会一直在涨、永远"通过"，等于没测。
    """
    out = cmd(ser, "stat", 1.2)
    rx = re.search(r"(?m)^link[^\n]*?\brx=(\d+)", out)
    st = re.search(r"crypt=(on|off)", out)
    bad = re.search(r"rxbad=(\d+)", out)
    mis = re.search(r"rxmismatch=(\d+)", out)
    return {
        "rx": int(rx.group(1)) if rx else None,
        "crypt": st.group(1) if st else None,
        "bad": int(bad.group(1)) if bad else None,
        "mis": int(mis.group(1)) if mis else None,
    }


def stage_crypt(ctx):
    """加密互通：同码通 / 异码不通 / 改回来即通 / 关掉回明文。

    为什么这几条必须端到端跑，而不能只靠 H1/H3 的主机自检：
    主机测试验的是"同一个 Link 类的两个实例"，而真机上两端是**两份不同的
    编译产物**（C3 的 gcc 和 S3 的 gcc、不同的 -O 等级、不同的 int 宽度假设）。
    密文差一个字节，tag 就全废，而两边日志都"正在收包"。

    最后一律回到明文态再收工 —— 验收脚本不能给用户留下"设了码但忘了"的设备。
    """
    a, b = ctx.get("a"), ctx.get("b")
    if not (a and b):
        return False, "需要两个口（Passport=%s Cardputer=%s）" % (a, b)
    sa = open_port(a, settle=0.4)
    sb = open_port(b, settle=0.4)
    ev = []
    try:
        # ── 1. 两端设同一个码
        oa = cmd(sa, "pass 482913", 0.8)
        ob = cmd(sb, "pass 482913", 0.8)
        if "crypt=on" not in oa or "crypt=on" not in ob:
            return False, "设码失败：%s / %s" % (oa.strip()[:40], ob.strip()[:40])

        # ── 2. 同码 双向各一条
        base = _crypt_state(sa)
        cmd(sb, "send c1-c2p", 0.8)
        time.sleep(2.6)
        st = _crypt_state(sa)
        if st["rx"] != (base["rx"] or 0) + 1:
            return False, "同码 C→P 没收到（rx %s→%s，bad %s→%s）" % (
                base["rx"], st["rx"], base["bad"], st["bad"])
        ev.append("同码 C→P")

        base = _crypt_state(sb)
        cmd(sa, "send c1-p2c", 0.8)
        time.sleep(2.6)
        st = _crypt_state(sb)
        if st["rx"] != (base["rx"] or 0) + 1:
            return False, "同码 P→C 没收到（rx %s→%s）" % (base["rx"], st["rx"])
        ev.append("同码 P→C")

        # ── 3. 异码：一条都不能进来，且必须记 rxbad
        cmd(sa, "pass 111111", 0.8)
        base = _crypt_state(sa)
        cmd(sb, "send c1-wrong", 0.8)
        time.sleep(2.6)
        st = _crypt_state(sa)
        if st["rx"] != base["rx"]:
            return False, "配对码不同却收到了（rx %s→%s）" % (base["rx"], st["rx"])
        if not (st["bad"] > base["bad"]):
            return False, "配对码不同却没记 rxbad（%s→%s）" % (base["bad"], st["bad"])
        ev.append("异码不通·rxbad+%d" % (st["bad"] - base["bad"]))

        # ── 4. 改回来必须**立刻**能通（用户最关心的一件事）
        cmd(sa, "pass 482913", 0.8)
        time.sleep(0.8)
        base = _crypt_state(sa)
        cmd(sb, "send c1-back", 0.8)
        time.sleep(2.6)
        st = _crypt_state(sa)
        if st["rx"] != base["rx"] + 1:
            return False, "改回同码后仍不通（rx %s→%s）" % (base["rx"], st["rx"])
        ev.append("改回来即通")

        # ── 5. 关掉加密，默认明文模式不能被这次改动破坏
        cmd(sa, "pass 0", 0.8)
        cmd(sb, "pass 0", 0.8)
        time.sleep(0.8)
        sa_st = _crypt_state(sa)
        sb_st = _crypt_state(sb)
        if sa_st["crypt"] != "off" or sb_st["crypt"] != "off":
            return False, "关掉加密后状态没回去（%s / %s）" % (sa_st["crypt"], sb_st["crypt"])
        base = sa_st
        cmd(sb, "send c1-plain", 0.8)
        time.sleep(2.6)
        st = _crypt_state(sa)
        if st["rx"] != base["rx"] + 1:
            return False, "明文模式不通（rx %s→%s）" % (base["rx"], st["rx"])
        ev.append("明文回退")
    finally:
        sa.close()
        sb.close()
    return True, " / ".join(ev)


def stage_regress_cardputer(ctx):
    b = ctx.get("b")
    if not b:
        return False, "没有 Cardputer 口"
    rc, err, out, _ = run_stream(
        [sys.executable, os.path.join(HERE, "test_captalk.py"), b],
        ROOT, 900)
    m = re.search(r"====\s*(\d+)/(\d+)\s*PASS\s*====", out)
    if not m:
        return False, "没拿到汇总行" + ("：" + err if err else "")
    good, total = int(m.group(1)), int(m.group(2))
    return rc == 0 and good == total, "%d/%d PASS" % (good, total)


def stage_soak(ctx):
    a, b = ctx.get("a"), ctx.get("b")
    if not (a and b):
        return False, "需要两个口"
    m = ctx.get("soak_minutes", 12)
    rc, err, out, _ = run_stream(
        [sys.executable, os.path.join(HERE, "passport_soak.py"),
         "--a", a, "--b", b, "--minutes", str(m)],
        ROOT, m * 60 + 180)
    p, f = count_marks(out)
    if rc == 0 and f == 0:
        # 抓「前半 xKB → 后半 yKB」和「送达 n/n」
        leak = re.findall(r"前半 ([\d.]+)KB → 后半 ([\d.]+)KB", out)
        dl = re.search(r"(\d+)/(\d+)  \|", out) or re.search(r"(\d+)/(\d+)\)", out)
        ev = "挂机 %d 分钟：%d 项全 PASS" % (m, p)
        if leak:
            ev += "，free " + " / ".join("%s→%sKB" % (x, y) for x, y in leak)
        return True, ev
    return False, err or ("%d PASS / %d FAIL" % (p, f))


def stage_image(ctx):
    """把 flash 里的 app 读回来和发布包比 sha256。

    A0 只比 `ver=` 字符串 —— 版本号对不代表字节对（这个项目真的烧到过表外偏移，
    esptool 照样报 verified，设备跑的还是上一版）。这一条是唯一能证明
    "设备里现在就是那个 bin"的判据。代价：读 1.1MB，要 ROM 模式，~40 秒。
    """
    a = ctx.get("a")
    if not a:
        return False, "没有 Passport 口"
    rc, err, out, _ = run_stream(
        [sys.executable, os.path.join(HERE, "passport_verify_image.py"), "--port", a],
        ROOT, 300)
    m = re.search(r"读回：([\d,]+) B  sha256 (\w+)…", out)
    if rc == 0:
        return True, "设备 %s B，sha256 %s… 与发布包一致" % (m.group(1), m.group(2)) if m else "字节一致"
    return False, err or "不一致（见上）"


def stage_host_crypto(ctx):
    """加密层自检：AES/SHA 标准向量 + CCM 跨实现向量 + 篡改/换位/换码。

    单独一个阶段而不是并进 H1：它验的是**另一件事**——
    H1 验"分片和位图对不对"，这里验"密文是不是和别人算的一样"。
    跨实现向量对不上时，H1 会全绿而两台设备永远解不开，
    所以这一条必须能被单独点名跑（`--only H3`）。
    """
    exe = os.path.join(TMP, "captalk_test_crypto.exe")
    rc, err, out, _ = run_stream(
        ["g++", "-std=gnu++17", "-O1", "-I", "src", "test/test_crypto_host.cpp",
         "src/crypto.cpp", "-o", exe],
        FW5, 180, "    │ ")
    if rc != 0:
        return False, "编译失败" + ("：" + err if err else "")
    rc, err, out, _ = run_stream([exe], FW5, 120, "    │ ")
    m = re.search(r"通过 (\d+)，失败 (\d+)", out)
    if not m:
        return False, "没拿到汇总行" + ("：" + err if err else "")
    good, bad = int(m.group(1)), int(m.group(2))
    return bad == 0 and rc == 0, "%d 项通过 / %d 失败" % (good, bad)


def stage_host_fwb(ctx):
    """FWB v1 固件传输协议主机双端模拟（不需板子）。

    为什么单独一个阶段：丢帧、乱序、ACK 丢失、写失败这些分支在真机上极难复现，
    上真机调一次 = 烧一版固件 + 十几分钟。这里把发送端与接收端放进同一个进程，
    中间插一个可注入故障的信道，把 160 项判据一次跑完。
    """
    exe = os.path.join(TMP, "captalk_test_fwb.exe")
    rc, err, out, _ = run_stream(
        ["g++", "-std=gnu++17", "-O1", "-I", "src", "test/test_fwb_host.cpp",
         "src/link/fwb.cpp", "-o", exe],
        FW5, 180, "    │ ")
    if rc != 0:
        return False, "编译失败" + ("：" + err if err else "")
    rc, err, out, _ = run_stream([exe], FW5, 180, "    │ ")
    m = re.search(r"通过 (\d+)，失败 (\d+)", out)
    if not m:
        return False, "没拿到汇总行" + ("：" + err if err else "")
    good, bad = int(m.group(1)), int(m.group(2))
    return bad == 0 and rc == 0 and good >= 30, "%d 项通过 / %d 失败" % (good, bad)


STAGES = [
    # id, 标题, 需要, 函数
    ("H1", "主机自检·协议/分片（不需板子）", "—", stage_host_proto),
    ("H2", "主机自检·Passport 容量（不需板子）", "—", stage_host_passport),
    ("H3", "主机自检·加密向量与篡改（不需板子）", "—", stage_host_crypto),
    ("H4", "主机自检·FWB 固件传输双端模拟（不需板子）", "—", stage_host_fwb),
    ("P1", "发布包静态自检（字节级）", "—", stage_package),
    ("A0", "Passport 版本 = 源码", "A", stage_ver_a),
    ("A1", "Cardputer 版本 = 源码", "B", stage_ver_b),
    ("I1", "设备内容 = 发布包（读回比 sha256）", "A", stage_image),
    ("V1", "单机录音/放音（PTT 三段）", "A", stage_ptt),
    ("L1", "双机双向 3 秒语音", "A+B", stage_link2),
    ("L2", "连发压力（每条都要落地）", "A+B", stage_stress),
    ("C1", "加密互通（同码通 / 异码不通 / 恢复）", "A+B", stage_crypt),
    ("R1", "Cardputer 87 项回归", "B", stage_regress_cardputer),
    ("S1", "长时挂机（慢泄漏/复位/残留）", "A+B", stage_soak),
]

# 只有显式要才跑：它们慢（S1 十几分钟）或者会动设备状态（I1 会把设备重启一次）。
OPTIONAL = {"S1", "I1"}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--a", default=os.environ.get("PASSPORT_PORT", ""), help="Passport 口")
    ap.add_argument("--b", default=os.environ.get("CAP_PORT", ""), help="Cardputer 口")
    ap.add_argument("--rounds", type=int, default=12, help="L2 连发轮数（1 轮 = 双向各 1 条）")
    ap.add_argument("--host-only", action="store_true", help="只跑不需要板子的阶段")
    ap.add_argument("--only", default="", help="逗号分隔的阶段 id，如 H1,V1,L2")
    ap.add_argument("--skip", default="", help="逗号分隔要跳过的阶段 id")
    ap.add_argument("--keep-going", action="store_true", help="失败也继续跑后面的阶段")
    ap.add_argument("--with-soak", action="store_true", help="加上 S1 长时挂机（默认不跑）")
    ap.add_argument("--deep", action="store_true",
                    help="加上所有可选阶段：I1 镜像比对 + S1 长时挂机")
    ap.add_argument("--soak-minutes", type=float, default=12, help="S1 挂机分钟数")
    ap.add_argument("--list", action="store_true", help="只列阶段")
    ap.add_argument("--report", default="", help="总表写到哪个 md（默认 docs/验收总表.md）")
    args = ap.parse_args()

    if args.list:
        for sid, title, need, _ in STAGES:
            tail = "  （可选：--deep 或 --only %s）" % sid if sid in OPTIONAL else ""
            print("%-3s %-36s 需要 %-3s%s" % (sid, title, need, tail))
        return 0

    only = [x.strip().upper() for x in args.only.split(",") if x.strip()]
    skip = set(x.strip().upper() for x in args.skip.split(",") if x.strip())
    plan = [s for s in STAGES
            if (not only or s[0] in only) and s[0] not in skip
            and (s[0] not in OPTIONAL or s[0] in only or args.deep
                 or (args.with_soak and s[0] == "S1"))]

    need_board = any(s[2] != "—" for s in plan) and not args.host_only
    if args.host_only:
        plan = [s for s in plan if s[2] == "—"]
        need_board = False

    ctx = {"rounds": args.rounds, "soak_minutes": args.soak_minutes}
    if need_board:
        print("找口中…")
        a, b = pick_ports(args.a, args.b)
        ctx["a"], ctx["b"] = a, b
        print("  Passport  = %s" % (a or "（没找到）"))
        print("  Cardputer = %s" % (b or "（没找到）"))
        if not a and not b:
            print("\n两块板都没认出来。检查：数据线、pnputil 重启端口、固件是否本版。")
            return 2

    print("\n计划：%s\n" % " → ".join(s[0] for s in plan))
    results = []
    t_start = time.time()
    for sid, title, need, fn in plan:
        print("── %s %s " % (sid, title) + "─" * max(0, 48 - len(title)))
        t0 = time.time()
        try:
            ok, ev = fn(ctx)
        except Exception as e:  # 脚本自己崩了也要记成失败，不能吞
            ok, ev = False, "异常：%s: %s" % (type(e).__name__, e)
        dt = time.time() - t0
        results.append((sid, title, ok, dt, ev))
        print("   → %s  %.1fs  %s\n" % ("PASS" if ok else "FAIL", dt, ev))
        if not ok and not args.keep_going:
            print("中断（后面阶段依赖前面的结论）。要全跑完加 --keep-going。")
            break

    total = time.time() - t_start
    npass = sum(1 for r in results if r[2])
    width = 36
    print("=" * 78)
    print(pad("id", 4) + pad("阶段", width + 2) + pad("结果", 6) + pad("耗时", 9) + "证据")
    print("-" * 78)
    for sid, title, ok, dt, ev in results:
        print(pad(sid, 4) + pad(clip(title, width), width + 2) +
              pad("PASS" if ok else "FAIL", 6) + pad("%.1fs" % dt, 9) + ev)
    print("-" * 78)
    print("%d/%d PASS   总耗时 %.1f 分钟" % (npass, len(results), total / 60))
    if npass != len(results):
        print("未通过：" + "、".join(r[0] for r in results if not r[2]))

    # 落一份总表，早上回来先看这个
    rep = args.report or os.path.join(ROOT, "docs", "验收总表.md")
    try:
        rev = subprocess.run(["git", "rev-parse", "--short", "HEAD"], cwd=ROOT,
                             capture_output=True, text=True).stdout.strip() or "?"
        # HEAD 只是"最后一次提交"，工作区可能带着没提交的改动 —— 两个都要写，
        # 否则日后拿总表回查会对不上"当时到底跑的哪份代码"。
        dirty = subprocess.run(["git", "status", "--porcelain"], cwd=ROOT,
                               capture_output=True, text=True).stdout.strip()
        if dirty:
            rev += "+未提交改动"
    except Exception:
        rev = "?"
    try:
        with open(rep, "w", encoding="utf-8", newline="") as f:
            f.write("# CapTalk Passport 验收总表\n\n")
            f.write("生成时间：%s　耗时 %.1f 分钟　git %s\n\n" % (
                time.strftime("%Y-%m-%d %H:%M:%S"), total / 60, rev))
            f.write("| id | 阶段 | 结果 | 耗时 | 证据 |\n|---|---|---|---|---|\n")
            for sid, title, ok, dt, ev in results:
                f.write("| %s | %s | %s | %.1fs | %s |\n" % (
                    sid, title, "PASS" if ok else "**FAIL**", dt,
                    ev.replace("|", "/")))
            f.write("\n源码版本：Passport %s / Cardputer %s\n" % (src_ver(CFG5), src_ver(CFG4)))
        print("\n总表已写入 %s" % os.path.relpath(rep, ROOT))
    except OSError as e:
        print("\n总表写不出去：%s" % e)

    return 0 if npass == len(results) else 1


if __name__ == "__main__":
    sys.exit(main())
