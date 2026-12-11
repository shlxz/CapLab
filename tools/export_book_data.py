#!/usr/bin/env python3
"""从 firmware8/src/book_data.cpp 反解出全书明文。

为什么需要它：书源（微信 temp 里的 book.zip）会被清掉，而这份 .cpp 是唯一
还活着的副本。生成器只写不读，一旦源没了就再也没法改章数/换书。
这个工具把它解回 merged.txt，等于给数据留一条回来的路。

用法：
  python tools/export_book_data.py                    # 解到 temp/book_export/
  python tools/export_book_data.py --out some.txt     # 合并成单个 txt
"""
import argparse
import os
import re
import zlib

SRC = "firmware8/src/book_data.cpp"


def parse_array(text, name):
    """抓 `const TYPE name[...] = { a,b,c };` 里的全部整数。"""
    m = re.search(r"const\s+\w+\s+" + name + r"\s*\[[^\]]*\]\s*=\s*\{(.*?)\n\};", text, re.S)
    if not m:
        raise SystemExit(f"没找到 {name} 数组")
    body = m.group(1)
    vals = re.findall(r"0x([0-9A-Fa-f]{2})", body)
    if not vals:
        vals = re.findall(r"\b(\d+)\b", body)
        return bytes(int(v) & 0xFF for v in vals)
    return bytes(int(v, 16) for v in vals)


def parse_chapters(text):
    m = re.search(r"const Chapter CH\[CH_COUNT\] = \{(.*?)\n\};", text, re.S)
    if not m:
        raise SystemExit("没找到 CH 表")
    rows = []
    for line in m.group(1).splitlines():
        line = line.strip()
        if not line.startswith("{"):
            continue
        nums = [int(v.rstrip("uU")) for v in re.findall(r"(\d+)u?", line)]
        if len(nums) >= 4:
            rows.append(tuple(nums[:4]))
    return rows


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--src", default=SRC)
    ap.add_argument("--out", default="temp/book_export")
    a = ap.parse_args()

    text = open(a.src, encoding="utf-8").read()
    blob = parse_array(text, "BLOB")
    titles = parse_array(text, "TITLES")
    chs = parse_chapters(text)
    print(f"BLOB {len(blob):,} B / TITLES {len(titles):,} B / 章数 {len(chs)}")

    os.makedirs(a.out, exist_ok=True)
    merged = []
    total = 0
    for i, (off, clen, rawlen, toff) in enumerate(chs):
        comp = blob[off:off + clen]
        raw = zlib.decompress(comp, -15)
        if len(raw) != rawlen:
            print(f"!! 第 {i+1} 章长度不符 {len(raw)} != {rawlen}")
        total += len(raw)
        title = titles[toff:].split(b"\x00")[0].decode("utf-8")
        body = raw.decode("utf-8")
        merged.append(body)
        safe = re.sub(r'[\\/:*?"<>|]', "_", title)[:60]
        open(os.path.join(a.out, f"{i+1:03d}_{safe}.txt"), "w",
             encoding="utf-8", newline="").write(body)
    open(os.path.join(a.out, "merged.txt"), "w",
         encoding="utf-8", newline="").write("\n".join(merged) + "\n")

    print(f"解出 {len(chs)} 章 / {total:,} B 明文 → {a.out}/")
    print(f"  首页标题: {merged[0].splitlines()[0]}")
    print(f"  末页标题: {merged[-1].splitlines()[0]}")


if __name__ == "__main__":
    main()
