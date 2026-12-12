"""Mirage 的内容源：把 Windows 上的「窗口文本 / 目录 / 文件」变成给端上的**行**。

设计要点（都是被坑出来的）：
1. **行在服务端算好**。端上只有 12px 字库和一个行数组，不做折行、不做编码转换 ——
   ESP32 上每省一件事就少一个卡顿点。
2. **路径不进协议**。中文字节流经 `TEXT` 会撞编码（relay 按 UTF-8 解 head），所以
   服务端为每个会话维护一个 cwd 和一张目录项表，端上只发 `CD <idx>` / `UP` / `CAT <idx>`。
3. **传 GB2312**。端上字库就是 GB2312 索引，少一张几万行的 UTF-8→GB 表。
4. UIA 的 COM 是 **per-thread** 的，每个线程第一次用必须 CoInitializeEx。

文本提取实测（2026-12-13）：`WM_GETTEXT` 和 MSAA 对 Electron/Chrome/资源管理器全空，
只有 UIA 有内容 —— 见 mirage_uia.py 的 selftest。
"""
from __future__ import annotations

import ctypes
import os
import time
from dataclasses import dataclass, field

COLS = 20                       # 240 / 12
MAX_TEXT = 24000                # 一次最多给端上 24000 字节（约 12000 汉字，60 屏）


def _flat(s: str) -> str:
    """把内嵌的换行/制表/回车压成空格。

    TEXT 协议是靠 '\n' 切行的，正文里哪怕混进一个裸换行，端上就会多切一行，
    后续每一项的显示行号 +1、CD/CAT 的 idx 全部错位（打开隔壁文件）。
    """
    return s.replace("\r\n", " ").replace("\r", " ").replace("\n", " ").replace("\t", " ")


def fit(s: str, cols: int = COLS) -> str:
    """列表项：超宽就截断加省略号 —— 列表**不能**折行，否则一项占两行看不出边界。"""
    s = _flat(s)
    if len(s) <= cols:
        return s
    # 目录以 '/' 结尾，恰好在最后一格被截掉时 lineIsDir() 会判成文件 →
    # 回车发 CAT 进不去目录。所以带目录标记的串要把 '/' 钉在末格。
    if s.endswith("/"):
        return s[:cols - 2] + "…" + "/"
    return s[:cols - 1] + "…"


def gb(s: str) -> bytes:
    """GB2312 编码，超集字符降级成 '?'（端上字库覆盖不到）。"""
    return s.encode("gb2312", "replace")


def reflow(lines: list[str], cols: int = COLS, atomic: list[bool] | None = None) -> list[str]:
    """把 UIA 切碎的片段拼成定宽行。

    UIA 会把「编辑(」「E」「)」切成三个节点，原样排版就变成一行一个字符。
    规则：短片段（<=7 字）当流连排；长片段（独立成句）前后强制断行；
    纯 ASCII 单字母（菜单快捷键 E/W/H）直接丢。

    `atomic[i]=True` 表示第 i 段是**独立条目**（ListItem：桌面图标、文件列表、
    下拉项），必须自己占一行 —— 否则四个短名字会被连成
    "此电脑回收站XLZ控制面板"这种根本没法读的东西。
    """
    out: list[str] = []
    cur = ""
    for i, raw in enumerate(lines):
        s = _flat(raw).strip()
        if not s:
            continue
        hard = bool(atomic[i]) if atomic else False
        if hard:
            if cur:
                out.append(cur)
                cur = ""
            while len(s) > cols:
                out.append(s[:cols])
                s = s[cols:]
            out.append(s)
            continue
        if len(s) <= 2 and s.isascii() and s.isalpha():
            continue
        if len(s) <= 7:
            cur += s
            while len(cur) >= cols:
                out.append(cur[:cols])
                cur = cur[cols:]
        else:
            if cur:
                out.append(cur)
                cur = ""
            while len(s) > cols:
                out.append(s[:cols])
                s = s[cols:]
            out.append(s)
    if cur:
        out.append(cur)
    return out


# ── 窗口 ────────────────────────────────────────────────
_EnumProc = ctypes.WINFUNCTYPE(ctypes.c_bool, ctypes.c_void_p, ctypes.c_void_p)


@dataclass
class Win:
    hwnd: int
    title: str
    cls: str
    pid: int
    w: int
    h: int


def enum_windows(min_w: int = 300, min_h: int = 200) -> list[Win]:
    u = ctypes.WinDLL("user32")
    out: list[Win] = []

    def cb(h, _l):
        if not u.IsWindowVisible(h):
            return True
        n = u.GetWindowTextLengthW(h)
        if n <= 0:
            return True
        b = ctypes.create_unicode_buffer(n + 1)
        u.GetWindowTextW(h, b, n + 1)
        c = ctypes.create_unicode_buffer(128)
        u.GetClassNameW(h, c, 128)
        r = (ctypes.c_long * 4)()
        u.GetWindowRect(h, ctypes.byref(r))
        ww, hh = r[2] - r[0], r[3] - r[1]
        if ww < min_w or hh < min_h:
            return True
        pid = ctypes.c_ulong()
        u.GetWindowThreadProcessId(h, ctypes.byref(pid))
        out.append(Win(int(h), b.value, c.value, int(pid.value), ww, hh))
        return True

    u.EnumWindows(_EnumProc(cb), 0)
    return out


class Source:
    """一个会话一份：窗口缓存 + 当前目录 + 目录项表。"""

    def __init__(self):
        self.wins: list[Win] = []
        self.wins_at = 0.0
        self.cwd = os.path.expanduser("~")
        self.entries: list[os.DirEntry] = []
        self._uia = None
        self._com = False

    # ── COM / UIA ─────────────────────────────────────
    def _uia_lazy(self):
        if not self._com:
            ctypes.WinDLL("ole32").CoInitializeEx(None, 0x2)
            self._com = True
        if self._uia is None:
            import mirage_uia
            self._uia = mirage_uia.UIA()
        return self._uia

    # ── 窗口 ──────────────────────────────────────────
    def windows(self, refresh: bool = False) -> list[Win]:
        # **不再自动过期**。以前这里是 `time.time() - wins_at > 3.0` 自动重枚举，
        # 用户在窗口列表上停 3 秒以上再回车，TXT n 取到的就是刷新后的第 n 个，
        # 经常"打开隔壁窗口"（标题相同的窗口更没救）。现在只有 `WIN`（refresh=True）
        # 或首次才枚举，TXT 用用户当时看到的那份快照的 hwnd 去抓。
        if refresh or not self.wins:
            self.wins = enum_windows()
            self.wins_at = time.time()
        return self.wins

    def window_lines(self, idx: int) -> list[str]:
        """取第 idx 个窗口的文本，已重排成 20 字一行。"""
        ws = self.windows()
        if not (0 <= idx < len(ws)):
            return ["窗口不存在"]
        win = ws[idx]
        try:
            u = self._uia_lazy()
        except OSError as e:
            return [f"UIA 不可用: {e}"]

        # 50020 Text / 50030 Document / 50007 ListItem / 50025 Custom。
        # **50007 必须在内**：资源管理器与桌面上的每一项（"此电脑""回收站""XLZ"…）
        # 的 ControlType 都是 ListItem，以前只认 Text+Custom，于是 `ui win` 选到
        # 文件管理器/桌面永远是"该窗口没有可读文字"。50025 Custom 保留：不少
        # 自绘控件（Electron、游戏 UI）只暴露 Custom。
        CTP_TEXT = (50020, 50030, 50007, 50025)
        el = u.from_handle(win.hwnd)
        if not el:
            return [f"{win.title}", "(无法访问该窗口)"]
        import mirage_uia as M
        raw: list[str] = []
        atomic: list[bool] = []
        elems = u.descendants(el, limit=4000)
        try:
            for e in elems:
                ct = self._prop_i4(e, 30003)
                nm = u.name_of(e)
                if nm and ct in CTP_TEXT:
                    raw.append(nm)
                    atomic.append(ct == 50007)     # ListItem 是独立条目，不能当流连排
                if len(raw) >= 600:
                    break
        finally:
            # **必须全量释放**：UIA 的每个元素都是一个 COM 对象，
            # 提前 break 会导致剩下几千个既没用到也没释放 → 进程句柄持续上涨。
            for e in elems:
                M._release(e)
            M._release(el)
        if not raw:
            return [win.title, "(该窗口没有可读文字，只能用像素视图)"]
        return reflow(raw, atomic=atomic)

    @staticmethod
    def _prop_i4(el, pid: int) -> int:
        import mirage_uia as M
        v = M.VARIANT()
        hr = M._mk(el, 10, ctypes.c_int, ctypes.POINTER(M.VARIANT))(el, pid, ctypes.byref(v))
        return v.i4() if hr == 0 and v.vt == 3 else -1

    # ── 文件 ──────────────────────────────────────────
    def ls(self) -> list[str]:
        self.entries = []
        try:
            with os.scandir(self.cwd) as it:
                dirs, files = [], []
                for e in it:
                    try:
                        if e.is_dir():
                            dirs.append(e)
                        elif e.is_file():
                            files.append(e)
                    except OSError:
                        continue
            dirs.sort(key=lambda x: x.name.lower())
            files.sort(key=lambda x: x.name.lower())
            self.entries = dirs + files
        except OSError as e:
            return [f"打不开: {e}"]

        lines = [f"[{os.path.basename(self.cwd) or self.cwd}]"]
        for e in self.entries:
            try:
                sz = e.stat().st_size
            except OSError:
                sz = 0
            mark = "/" if e.is_dir() else ""
            kb = "" if e.is_dir() else f" {sz // 1024}K" if sz >= 1024 else f" {sz}B"
            lines.append(fit(f"{e.name}{mark}{kb}"))
        return lines

    def cd(self, idx: int) -> bool:
        if 0 <= idx < len(self.entries) and self.entries[idx].is_dir():
            self.cwd = self.entries[idx].path
            return True
        return False

    def up(self) -> bool:
        parent = os.path.dirname(self.cwd.rstrip("\\/"))
        if parent and parent != self.cwd:
            self.cwd = parent
            return True
        return False

    def cat(self, idx: int) -> list[str]:
        if not (0 <= idx < len(self.entries)):
            return ["没有这个文件"]
        e = self.entries[idx]
        if e.is_dir():
            return ["这是目录"]
        try:
            with open(e.path, "r", encoding="utf-8", errors="replace") as f:
                data = f.read(200000)
        except OSError as ex:
            return [f"读不了: {ex}"]
        lines: list[str] = []
        for para in data.splitlines():
            s = para.rstrip()
            if not s:
                lines.append("")
                continue
            while len(s) > COLS:
                lines.append(s[:COLS])
                s = s[COLS:]
            lines.append(s)
        return lines[:2000] or ["(空文件)"]

    def close(self):
        if self._uia:
            try:
                self._uia.close()
            except Exception:
                pass
            self._uia = None
        if self._com:
            try:
                ctypes.WinDLL("ole32").CoUninitialize()
            except Exception:
                pass
            self._com = False
