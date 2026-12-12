"""CloudTerm 真机端到端验收（WorkBuddy 桥接版）。

串口配网 -> 起 --wb 中继 -> 设备发一行 prompt -> 等回帧 -> 抓屏确认结果。
前置: 设备已装 CloudTerm 0.1.1；PC 2.4G 热点已开；本机已跑过 codebuddy /login。
用法: python tools/cloudterm_accept_wb.py [--port COM7] [--ssid LAPTOP2533] [--pass 69i6B0=3]
"""
import argparse
import os
import sys
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import serial  # noqa: E402
from cloudterm_server import Server  # noqa: E402

ap = argparse.ArgumentParser()
ap.add_argument("--port", default="COM7")
ap.add_argument("--ssid", default="LAPTOP2533")
ap.add_argument("--pass", dest="passwd", default="69i6B0=3")
ap.add_argument("--host", default="192.168.137.1")
ap.add_argument("--port-tcp", type=int, default=2323)
ap.add_argument("--token", default="testtoken")
ap.add_argument("--prompt", default="只回复四个字：桥接成功")
ap.add_argument("--wait-ip", type=int, default=40)
args = ap.parse_args()

results = []


def check(name, ok, detail=""):
    print("[%s] %s%s" % ("PASS" if ok else "FAIL", name,
                         (" -- " + detail) if detail else ""), flush=True)
    results.append((name, ok))


# 1) 起 --wb 中继
srv_args = argparse.Namespace(
    host="0.0.0.0", port=args.port_tcp, token=args.token, cols=40, rows=6,
    shell="cmd.exe", no_pty=True, fake_url="", fake_key="", fake_model="deepseek-chat",
    wb=True, wb_cwd=os.getcwd(), wb_model="", wb_timeout=180,
)
srv = Server(srv_args)
threading.Thread(target=srv.run, daemon=True).start()
time.sleep(0.4)

# 2) 串口
s = serial.Serial(args.port, 115200, timeout=0.2)
s.reset_input_buffer()
s.write(b"\n")
time.sleep(0.4)


def cmd(line, marker=None, timeout=4):
    s.write((line + "\n").encode())
    out = b""
    t = time.time() + timeout
    while time.time() < t:
        d = s.read(256)
        if d:
            out += d
        if marker and marker.encode() in out:
            break
    return out.decode("utf-8", "replace").strip()


r = cmd("stat", "CT fw=")
check("A1 固件版本", "fw=0.1.1" in r or "fw=0.1.0" in r, r.splitlines()[0] if r else "")

r = cmd("wifi psk %s %s" % (args.ssid, args.passwd), "OK wifi psk")
check("B1 写 WiFi", "OK wifi psk" in r, r)
r = cmd("wifi connect", "OK wifi connect")
check("B2 触发连接", "OK wifi connect" in r, r)

ip = ""
for i in range(args.wait_ip):
    r = cmd("wifi", "WIFI ssid=", 3)
    for ln in r.splitlines():
        if ln.startswith("WIFI ") and "ip=" in ln:
            v = ln.split("ip=")[1].split()[0]
            if v.startswith("192.168."):
                ip = v
            break
    if ip and ip != "0.0.0.0":
        check("B3 拿到 IP", True, "第 %d 次轮询 ip=%s" % (i + 1, ip))
        break
    time.sleep(1)
else:
    check("B3 拿到 IP", False, "等了 %ds，最后: %s" % (args.wait_ip, r[:120]))

r = cmd("host %s %d" % (args.host, args.port_tcp), "OK host")
check("C1 设中继地址", "OK host=" in r, r)
r = cmd("token %s" % args.token, "OK token")
check("C2 设 token", "OK token=" in r, r)
cmd("conn", "OK conn")

linked = False
for i in range(30):
    r = cmd("stat", "CT screen=", 3)
    for ln in r.splitlines():
        if ln.startswith("CT relay=") and "connected=1" in ln:
            linked = True
            break
    if linked:
        check("C3 relay 连上", True, "第 %d 次轮询" % (i + 1))
        break
    time.sleep(1)
else:
    errs = [ln for ln in r.splitlines() if "err=" in ln]
    check("C3 relay 连上", False, (errs[0] if errs else r[:120]))

if linked:
    # 设备键盘没法一次敲中文，用 ascii prompt 做真机验证：问一句让 WB 回 CT_MARK_77
    prompt_ascii = "reply exactly: CT_MARK_77"
    r = cmd("key %s" % prompt_ascii, "KEY send=", 4)
    check("D1 发送 prompt", "ok=1" in r, r)

    got = False
    for i in range(90):  # codebuddy 无头 ~20-40s，留足 90s
        r = cmd("stat", "CT screen=", 3)
        for ln in r.splitlines():
            if ln.startswith("CT relay=") and "frames=" in ln:
                seg = ln.split("frames=")[1].split()[0]
                if seg.isdigit() and int(seg) > 1:
                    got = True
                    check("D2 收到回帧", True, "frames=%s 第%d次" % (seg, i + 1))
                break
        if got:
            break
        time.sleep(1)
    if not got:
        check("D2 收到回帧", False, r[:120])

    r = cmd("snap", timeout=6)
    check("D3 抓屏", bool(r) and len(r) > 20, r.splitlines()[0] if r else "")
    # snap 输出交给 cloudterm_snap.py 还原成 PNG，肉眼确认 CT_MARK_77

srv.shutdown()
s.close()

passed = sum(1 for _, ok in results if ok)
failed = [name for name, ok in results if not ok]
print("\n==== 结果: %d PASS / %d FAIL ====" % (passed, len(failed)))
if failed:
    print("失败项: " + ", ".join(failed))
    sys.exit(1)
print("真机 WB 桥接端到端全过")
