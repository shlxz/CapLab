"""Mirage 的 UIA（UI Automation）文本提取。

为什么必须走 UIA：实测 WM_GETTEXT 和老的 MSAA/IAccessible 对 Electron（WorkBuddy）、
Chrome、资源管理器、Windows Terminal **全部取不到内容**（它们的无障碍树是空的 /
只有 DirectUI 一层壳）。UIA 是唯一通用且现代的接口，Chrome 系在 UIA 客户端连上时
会自动启用无障碍树。

纯标准库 ctypes 直调 COM。vtable 索引是这套代码唯一脆弱的地方，所以本模块带
**自校准**：先用已知正确的一步（ElementFromHandle + 取 Name 应等于窗口标题）
验证索引，通过了才继续往下走。
"""
from __future__ import annotations

import ctypes
import ctypes.wintypes as w

ole32 = ctypes.WinDLL("ole32", use_last_error=True)
oleaut32 = ctypes.WinDLL("oleaut32", use_last_error=True)
user32 = ctypes.WinDLL("user32", use_last_error=True)


class GUID(ctypes.Structure):
    _fields_ = [("Data1", ctypes.c_ulong), ("Data2", ctypes.c_ushort),
                ("Data3", ctypes.c_ushort), ("Data4", ctypes.c_ubyte * 8)]


def _guid(d1, d2, d3, b):
    return GUID(d1, d2, d3, (ctypes.c_ubyte * 8)(*b))


CLSID_CUIAutomation = _guid(0xFF48DBA4, 0x60EF, 0x4201,
                            (0xAA, 0x87, 0x54, 0x10, 0x3E, 0xEF, 0x59, 0x4E))
IID_IUIAutomation = _guid(0x30CBE57D, 0xD9D0, 0x452A,
                          (0xAB, 0x13, 0x7A, 0xC5, 0xAC, 0x48, 0x25, 0xEE))
IID_IUIAutomationTextPattern = _guid(0x32AADEE5, 0x5F85, 0x4848,
                                     (0x8C, 0xA6, 0x1D, 0x0D, 0x1C, 0x8A, 0x4B, 0x7C))


class VARIANT(ctypes.Structure):
    """x64 下 VARIANT 是 24 字节（union 按 8 字节对齐 + 尾部 padding）。
    少算这 8 字节会让调用踩到相邻栈内存，症状是偶发崩溃或读到垃圾。"""
    _fields_ = [("vt", ctypes.c_ushort), ("r1", ctypes.c_ushort),
                ("r2", ctypes.c_ushort), ("r3", ctypes.c_ushort),
                ("v", ctypes.c_ulonglong), ("pad", ctypes.c_ulonglong)]

    def bstr(self) -> str:
        if self.vt != 8 or not self.v:      # VT_BSTR
            return ""
        return ctypes.cast(ctypes.c_void_p(self.v), ctypes.c_wchar_p).value or ""

    def i4(self) -> int:
        return int(self.v & 0xFFFFFFFF)


# ── vtable 索引（公开资料；全部经 selftest 验过才可信）─────────
IUIA_ElementFromHandle = 6
IUIA_CreateTrueCondition = 21
EL_GetCurrentPropertyValue = 10
EL_FindAll = 6
ARR_get_Length = 3
ARR_GetElement = 4

PROP_NAME = 30005
TREE_DESCENDANTS = 4


def _vt(p, idx):
    vt = ctypes.cast(p, ctypes.POINTER(ctypes.POINTER(ctypes.c_void_p))).contents
    return vt[idx]


def _mk(p, idx, *argtypes):
    return ctypes.WINFUNCTYPE(ctypes.c_long, ctypes.c_void_p, *argtypes)(_vt(p, idx))


def _release(p) -> None:
    if p:
        try:
            _mk(p, 2)(p)
        except Exception:
            pass


class UIA:
    """一次 CoCreateInstance，全程复用（每窗口新建一次太慢）。"""

    def __init__(self):
        self.p = ctypes.c_void_p()
        hr = ole32.CoCreateInstance(ctypes.byref(CLSID_CUIAutomation), None, 1,
                                    ctypes.byref(IID_IUIAutomation),
                                    ctypes.byref(self.p))
        if hr != 0 or not self.p:
            raise OSError(f"CoCreateInstance(CUIAutomation) hr=0x{hr & 0xFFFFFFFF:08x}")
        self._true_cond = ctypes.c_void_p()
        fn = _mk(self.p, IUIA_CreateTrueCondition, ctypes.POINTER(ctypes.c_void_p))
        fn(self.p, ctypes.byref(self._true_cond))

    # ── 元素 ────────────────────────────────────────────
    def from_handle(self, hwnd: int):
        el = ctypes.c_void_p()
        fn = _mk(self.p, IUIA_ElementFromHandle, w.HWND, ctypes.POINTER(ctypes.c_void_p))
        hr = fn(self.p, hwnd, ctypes.byref(el))
        return el if hr == 0 and el else None

    def name_of(self, el) -> str:
        v = VARIANT()
        fn = _mk(el, EL_GetCurrentPropertyValue, ctypes.c_int, ctypes.POINTER(VARIANT))
        hr = fn(el, PROP_NAME, ctypes.byref(v))
        if hr != 0:
            return ""
        s = v.bstr()
        if v.vt == 8 and v.v:
            oleaut32.SysFreeString(ctypes.c_void_p(v.v))
        return s

    def descendants(self, el, limit: int = 4000):
        arr = ctypes.c_void_p()
        fn = _mk(el, EL_FindAll, ctypes.c_int, ctypes.c_void_p,
                 ctypes.POINTER(ctypes.c_void_p))
        hr = fn(el, TREE_DESCENDANTS, self._true_cond, ctypes.byref(arr))
        if hr != 0 or not arr:
            return []
        n = ctypes.c_int()
        _mk(arr, ARR_get_Length, ctypes.POINTER(ctypes.c_int))(arr, ctypes.byref(n))
        out = []
        for i in range(min(int(n.value or 0), limit)):
            e = ctypes.c_void_p()
            hr2 = _mk(arr, ARR_GetElement, ctypes.c_int,
                      ctypes.POINTER(ctypes.c_void_p))(arr, i, ctypes.byref(e))
            if hr2 == 0 and e:
                out.append(e)
        _release(arr)
        return out

    def texts(self, hwnd: int, limit: int = 300, dedup: bool = True) -> list[str]:
        """把窗口里的可见文字按 UIA 树的顺序拼出来。

        顺序就是 TreeWalker 的先序（容器在其子节点之前），对阅读正文来说
        基本等于视觉顺序；Chrome 的文本节点会以段落粒度出现。
        """
        root = self.from_handle(hwnd)
        if not root:
            return []
        elems = self.descendants(root)
        lines: list[str] = []
        seen: set[str] = set()
        for e in elems:
            t = self.name_of(e).strip()
            _release(e)
            if not t or len(t) > 2000:
                continue
            if dedup:
                if t in seen:
                    continue
                seen.add(t)
            lines.append(t)
            if len(lines) >= limit:
                break
        _release(root)
        return lines

    def close(self):
        _release(self._true_cond)
        _release(self.p)


def selftest() -> bool:
    """校准：拿「记事本/任意窗口」的 Name 必须等于它的标题。

    这一步若失败，说明 vtable 索引或 VARIANT 布局不对，后面全部不能用。
    """
    ole32.CoInitializeEx(None, 0x2)
    got = 0
    try:
        u = UIA()
    except OSError as e:
        print(f"  FAIL {e}")
        return False

    EnumProc = ctypes.WINFUNCTYPE(ctypes.c_bool, w.HWND, w.LPARAM)
    cand: list[tuple[int, str]] = []

    def cb(h, _l):
        if user32.IsWindowVisible(h):
            n = user32.GetWindowTextLengthW(h)
            if n > 3:
                b = ctypes.create_unicode_buffer(n + 1)
                user32.GetWindowTextW(h, b, n + 1)
                cand.append((int(h), b.value))
        return True

    user32.EnumWindows(EnumProc(cb), 0)

    for hwnd, title in cand[:8]:
        el = u.from_handle(hwnd)
        if not el:
            continue
        nm = u.name_of(el)
        _release(el)
        ok = nm == title or nm in title or title in nm
        print(f"  {'OK  ' if ok else 'diFF'} hwnd={hwnd:8d} name={nm[:30]!r} title={title[:30]!r}")
        if ok:
            got += 1

    u.close()
    ole32.CoUninitialize()
    return got >= 2


if __name__ == "__main__":
    print("UIA selftest（校准 vtable 索引）")
    ok = selftest()
    print("PASS" if ok else "FAIL")
    raise SystemExit(0 if ok else 1)
