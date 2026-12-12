"""CloudTerm ↔ WorkBuddy 桥接。

把设备发来的每一行文本当成 prompt，交给本机 codebuddy CLI 的无头模式执行，
把返回文本喂回 CloudTerm 的 Screen（40x6 滚动显示）。

接口和 cloudterm_server 里的 FakeShell 一致：write(text) / pump() / close()。
"""
from __future__ import annotations

import os
import queue
import re
import shutil
import subprocess
import sys
import threading
import time

ANSI_RE = re.compile(r"\x1b\[[0-9;?]*[A-Za-z]|\x1b\][^\x07]*(?:\x07|\x1b\\)|\x1b[=>()][0-9A-Za-z]?")
MAX_PROMPT = 800          # 设备输入行有限，800 足够
MAX_LINES = 200           # 防止一次输出把内存撑爆


class WorkBuddyBridge:
    def __init__(self, cwd: str | None = None, model: str = "",
                 timeout: int = 180, skip_permissions: bool = True):
        self.cwd = cwd or os.getcwd()
        self.model = model
        self.timeout = timeout
        self.skip_permissions = skip_permissions
        self.q: queue.Queue[str] = queue.Queue()
        self.buf = ""
        self.busy = False
        self.jobs = 0
        self.last_err = "-"

    # ---------- 与 FakeShell 相同的接口 ----------
    def write(self, text: str) -> None:
        for ch in text:
            if ch in ("\r", "\n"):
                prompt = self.buf.strip()
                self.buf = ""
                if not prompt:
                    continue
                if prompt in ("/help", "help"):
                    self.q.put("[wb] 输入一行任务发给 WorkBuddy；/real 切回 shell；"
                               "/fake 切 LLM 假终端；/status 看状态\r\n")
                    continue
                if prompt == "/status":
                    self.q.put("[wb] jobs=%d busy=%s err=%s\r\n" % (
                        self.jobs, self.busy, self.last_err))
                    continue
                if self.busy:
                    self.q.put("[wb] 上一个任务还在跑，请稍等…\r\n")
                    continue
                if len(prompt) > MAX_PROMPT:
                    self.q.put("[wb] 任务太长（>%d 字），已截断\r\n" % MAX_PROMPT)
                    prompt = prompt[:MAX_PROMPT]
                self.busy = True
                self.jobs += 1
                threading.Thread(target=self._run, args=(prompt,), daemon=True).start()
            elif ch == "\b":
                self.buf = self.buf[:-1]
            else:
                self.buf += ch

    def pump(self) -> str:
        out: list[str] = []
        while True:
            try:
                out.append(self.q.get_nowait())
            except queue.Empty:
                break
        return "".join(out)

    def close(self) -> None:
        pass  # codebuddy 子进程是短命的，随任务结束自然退出

    # ---------- 内部 ----------
    def _run(self, prompt: str) -> None:
        tag = "[wb #%d]" % self.jobs
        self.q.put("%s 收到: %s\r\n" % (tag, _one_line(prompt, 34)))
        t0 = time.time()
        cmd = _cli_cmd(prompt, self.skip_permissions, self.model)
        try:
            proc = subprocess.run(
                cmd, cwd=self.cwd, capture_output=True, timeout=self.timeout,
                encoding="utf-8", errors="replace", env=_clean_env(),
            )
            raw = (proc.stdout or "") + (proc.stderr or "")
            text = _clean(raw, proc.returncode)
        except subprocess.TimeoutExpired:
            self.last_err = "timeout %ds" % self.timeout
            text = "%s 超时（%ds），任务可能仍在后台执行\r\n" % (tag, self.timeout)
        except FileNotFoundError:
            self.last_err = "codebuddy not found"
            text = ("%s 找不到 codebuddy CLI，请先 npm install -g "
                    "@tencent-ai/codebuddy-code\r\n" % tag)
        except Exception as exc:                       # noqa: BLE001
            self.last_err = str(exc)[:80]
            text = "%s 失败: %s\r\n" % (tag, str(exc)[:80])
        self.q.put(text)
        self.q.put("%s 完成 %.1fs\r\n" % (tag, time.time() - t0))
        self.busy = False


def _clean_env() -> dict[str, str]:
    """去掉 WorkBuddy 注入的 CODEBUDDY_* 变量，避免无头 CLI 读不到用户自己的登录态。"""
    env = os.environ.copy()
    for key in list(env):
        if key.startswith("CODEBUDDY_") or key.startswith("WORKBUDDY_"):
            env.pop(key, None)
    return env


def _cli_cmd(prompt: str, skip_permissions: bool, model: str) -> list[str]:
    """Windows 上 codebuddy 是 .cmd 批处理，subprocess 无法直接执行；
    直接调同目录 node.exe 跑它的 JS 入口，绕开 cmd.exe。"""
    found = shutil.which("codebuddy") or ""
    if found:
        base = os.path.dirname(os.path.dirname(found))   # .../versions/<ver>
        node = os.path.join(base, "node.exe")
        entry = os.path.join(base, "node_modules", "@tencent-ai",
                             "codebuddy-code", "bin", "codebuddy")
        if os.path.isfile(node) and os.path.isfile(entry):
            cmd = [node, entry]
        else:
            cmd = ["cmd.exe", "/c", found]
    else:
        cmd = ["codebuddy"]
    cmd += ["-p", prompt, "--output-format", "text"]
    if skip_permissions:
        cmd.append("-y")
    if model:
        cmd += ["--model", model]
    return cmd


def _one_line(s: str, maxlen: int) -> str:
    s = " ".join(s.split())
    return s if len(s) <= maxlen else s[:maxlen - 1] + "…"


def _clean(raw: str, rc: int) -> str:
    raw = ANSI_RE.sub("", raw)
    raw = raw.replace("\r\n", "\n").replace("\r", "\n")
    lines = [ln.rstrip() for ln in raw.split("\n")]
    # 去掉头部空行和尾部空行，保留中间结构
    while lines and not lines[0]:
        lines.pop(0)
    while lines and not lines[-1]:
        lines.pop()
    if not lines:
        lines = ["(WorkBuddy 返回空内容)"]
    if rc != 0:
        lines.append("(exit=%d)" % rc)
    return "\n".join(lines[:MAX_LINES]) + "\r\n"


# ---------------- 本地自测 ----------------
def _selftest() -> None:
    print("== WorkBuddyBridge 本地自测 ==", flush=True)
    b = WorkBuddyBridge()
    b.write("/help\n")
    out = b.pump()
    assert "输入一行任务" in out, out
    print("[PASS] /help", flush=True)

    b.write("/status\n")
    out = b.pump()
    assert "jobs=0" in out, out
    print("[PASS] /status", flush=True)

    b.write("hel")
    b.write("lo\b\n")       # hello（带退格）
    assert b.busy, "任务应启动"
    print("[PASS] 行缓冲 + 退格 + 触发任务", flush=True)

    # 不等真跑完，只验证不阻塞和异步状态
    b.write("第二条\n")
    out = b.pump()
    assert "还在跑" in out, out
    print("[PASS] 忙时不重复排队", flush=True)

    print("自测通过（不等待 CLI 实际返回）", flush=True)


if __name__ == "__main__":
    if len(sys.argv) > 1 and sys.argv[1] == "--selftest":
        _selftest()
    else:
        prompt = " ".join(sys.argv[1:]) or "只回复四个字：桥接成功"
        b = WorkBuddyBridge()
        b.write(prompt + "\n")
        deadline = time.time() + 200
        while time.time() < deadline:
            out = b.pump()
            if out:
                sys.stdout.write(out)
                sys.stdout.flush()
            if not b.busy:
                break
            time.sleep(0.2)
