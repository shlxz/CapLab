"""Mirage 内容提取探针：从 Windows 窗口里取「文本内容」，而不是像素。

为什么要走这条路：240x96 的屏 1:1 挖窗只能看到桌面的 1/86，字虽锐利但看不全；
把整屏缩进去字又太小。真正「既完整又可读」只有一条路 ——
把窗口里的文本按 240 宽重新排版，端上用点阵字库画。这样一屏能读 200 个汉字，
而且能滚动读完一整页。

本脚本只验证「取不取得到」：
  1. Win32 EnumWindows  → 窗口清单（标题/类名/进程/PID）
  2. IAccessible        → 控件树文本（get_accName / get_accValue 递归）
  3. WM_GETTEXT 递归    → 老式 Win32 控件兜底

纯标准库（ctypes），不装任何东西。
"""
from __future__ import annotations

import argparse
import ctypes
import ctypes.wintypes as w
import sys
from dataclasses import dataclass, field

user32 = ctypes.WinDLL("user32", use_last_error=True)
oleacc = ctypes.WinDLL("oleacc", use_last_error=True)
ole32 = ctypes.WinDLL("ole32", use_last_error=True)

OBJID_CLIENT = 0xFFFFFFFC
CHILDID_SELF = 0
GA_ROOT = 2


class GUID(ctypes.Structure):
    _fields_ = [("Data1", ctypes.c_ulong), ("Data2", ctypes.c_ushort),
                ("Data3", ctypes.c_ushort), ("Data4", ctypes.c_ubyte * 8)]


# IID_IAccessible = 618736E0-3C3D-11CF-810C-00AA00389B71
IID_IAccessible = GUID(0x618736E0, 0x3C3D, 0x11CF,
                       (ctypes.c_ubyte * 8)(0x81, 0x0C, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71))


class VARIANT(ctypes.Structure):
    """64 位下 24 字节：vt(2) + 保留(6) + union(8) + padding。

    只需要 VT_I4 一种用法（varChild 传子元素索引），所以 union 当成 8 字节整数。
    """
    _fields_ = [("vt", ctypes.c_ushort), ("r1", ctypes.c_ushort),
                ("r2", ctypes.c_ushort), ("r3", ctypes.c_ushort),
                ("val", ctypes.c_ulonglong)]

    def __init__(self, i4: int = 0):
        super().__init__()
        self.vt = 3          # VT_I4
        self.val = i4 & 0xFFFFFFFF


class RECT(ctypes.Structure):
    _fields_ = [("left", ctypes.c_long), ("top", ctypes.c_long),
                ("right", ctypes.c_long), ("bottom", ctypes.c_long)]


# ── IAccessible vtable 索引（IUnknown 3 + IDispatch 4 = 7 起）───────
VT_GET_ACC_PARENT = 7
VT_GET_ACC_CHILD_COUNT = 8
VT_GET_ACC_CHILD = 9
VT_GET_ACC_NAME = 10
VT_GET_ACC_VALUE = 11
VT_GET_ACC_ROLE = 13
VT_GET_ACC_STATE = 14
VT_ACC_LOCATION = 22


def _vtbl(p, idx):
    """取 COM 接口第 idx 个函数指针。"""
    vtable = ctypes.cast(p, ctypes.POINTER(ctypes.POINTER(ctypes.c_void_p))).contents
    return ctypes.cast(vtable[idx], ctypes.c_void_p)


def _call(p, idx, *args):
    fn = ctypes.WINFUNCTYPE(ctypes.c_long, ctypes.c_void_p, *args)(_vtbl(p, idx).value)
    return fn


@dataclass
class Win:
    hwnd: int
    title: str
    cls: str
    pid: int
    rect: tuple[int, int, int, int]
    exe: str = ""

    @property
    def size(self) -> str:
        return f"{self.rect[2]}x{self.rect[3]}"


def enum_windows(min_w: int = 200, min_h: int = 120) -> list[Win]:
    out: list[Win] = []
    EnumProc = ctypes.WINFUNCTYPE(ctypes.c_bool, w.HWND, w.LPARAM)

    def cb(h, _l):
        if not user32.IsWindowVisible(h):
            return True
        n = user32.GetWindowTextLengthW(h)
        if n <= 0:
            return True
        b = ctypes.create_unicode_buffer(n + 1)
        user32.GetWindowTextW(h, b, n + 1)
        c = ctypes.create_unicode_buffer(128)
        user32.GetClassNameW(h, c, 128)
        r = RECT()
        user32.GetWindowRect(h, ctypes.byref(r))
        ww, hh = r.right - r.left, r.bottom - r.top
        if ww < min_w or hh < min_h:
            return True
        pid = w.DWORD()
        user32.GetWindowThreadProcessId(h, ctypes.byref(pid))
        out.append(Win(int(h), b.value, c.value, int(pid.value),
                       (r.left, r.top, ww, hh)))
        return True

    user32.EnumWindows(EnumProc(cb), 0)
    return out


def wm_gettext(hwnd: int) -> str:
    n = user32.SendMessageW(hwnd, 0x000E, 0, 0)      # WM_GETTEXT, lParam=0 → 长度
    if n <= 0 or n > 8000:
        return ""
    buf = ctypes.create_unicode_buffer(n + 1)
    user32.SendMessageW(hwnd, 0x000E, n + 1, ctypes.byref(buf))
    return buf.value


def walk_child_text(hwnd: int, max_depth: int = 4, max_items: int = 120) -> list[str]:
    """EnumChildWindows 递归取 WM_GETTEXT —— 老式 Win32 控件靠这个。"""
    lines: list[str] = []

    def visit(h, depth):
        if depth > max_depth or len(lines) >= max_items:
            return
        t = wm_gettext(h).strip()
        if t and len(t) < 400:
            lines.append(t)
        return

    EnumProc = ctypes.WINFUNCTYPE(ctypes.c_bool, w.HWND, w.LPARAM)
    user32.EnumChildWindows(hwnd, EnumProc(lambda h, _l: (visit(h, 0), True)[1]), 0)
    return lines


def acc_text(hwnd: int, max_items: int = 160) -> list[str]:
    """IAccessible 递归：对 Chrome/Electron/UWP 这类才有用（它们没有原生子控件）。"""
    p = ctypes.c_void_p()
    hr = oleacc.AccessibleObjectFromWindow(ctypes.c_void_p(hwnd),
                                           ctypes.c_uint(OBJID_CLIENT),
                                           ctypes.byref(IID_IAccessible),
                                           ctypes.byref(p))
    if hr != 0 or not p:
        return []
    lines: list[str] = []
    seen: set[int] = set()

    def name_of(acc, child: int) -> str:
        b = ctypes.c_wchar_p()
        var = VARIANT(child)
        try:
            fn = _call(acc, VT_GET_ACC_NAME, ctypes.POINTER(VARIANT),
                       ctypes.POINTER(ctypes.c_wchar_p))
            fn(acc, ctypes.byref(var), ctypes.byref(b))
        except OSError:
            return ""
        s = b.value or ""
        if b:
            oleaut32.SysFreeString(b)
        return s.strip()

    oleaut32 = ctypes.WinDLL("oleaut32")

    def rec(acc, depth: int):
        if depth > 6 or len(lines) >= max_items:
            return
        cnt = ctypes.c_long()
        try:
            fn = _call(acc, VT_GET_ACC_CHILD_COUNT, ctypes.POINTER(ctypes.c_long))
            fn(acc, ctypes.byref(cnt))
        except OSError:
            return
        for i in range(1, min(int(cnt.value or 0), 400) + 1):
            if len(lines) >= max_items:
                return
            t = name_of(acc, i)
            if t and 1 < len(t) < 300:
                lines.append(t)
            # 取子对象继续下钻（get_accChild）
            vchild = VARIANT(i)
            pp = ctypes.c_void_p()
            try:
                fn = _call(acc, VT_GET_ACC_CHILD, ctypes.POINTER(VARIANT),
                           ctypes.POINTER(ctypes.c_void_p))
                fn(acc, ctypes.byref(vchild), ctypes.byref(pp))
            except OSError:
                continue
            if pp and pp.value and pp.value not in seen:
                seen.add(pp.value)
                rec(pp, depth + 1)
                try:
                    _call(pp, 2, ctypes.POINTER(ctypes.c_ulong))(pp, None)  # Release
                except OSError:
                    pass

    rec(p, 0)
    return lines


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--match", default="", help="只看标题/类名含此串的窗口")
    ap.add_argument("--max-windows", type=int, default=12)
    args = ap.parse_args()

    ole32.CoInitializeEx(None, 0x2)      # STA

    wins = enum_windows()
    if args.match:
        wins = [x for x in wins if args.match.lower() in (x.title + x.cls).lower()]
    print(f"可见窗口 {len(wins)} 个\n")

    for x in wins[:args.max_windows]:
        print("=" * 62)
        print(f"「{x.title}」")
        print(f"  cls={x.cls}  pid={x.pid}  {x.size} @ ({x.rect[0]},{x.rect[1]})")

        wt = walk_child_text(x.hwnd)
        at = acc_text(x.hwnd)
        print(f"  WM_GETTEXT 子控件: {len(wt)} 行    IAccessible: {len(at)} 行")
        for s in (wt or at)[:6]:
            print(f"    | {s[:56]}")
        if not wt and not at:
            print("    (两者都拿不到 —— 这类窗口只能走像素)")

    ole32.CoUninitialize()
    return 0


if __name__ == "__main__":
    sys.exit(main())
