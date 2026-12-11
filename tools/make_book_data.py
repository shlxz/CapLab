#!/usr/bin/env python3
"""把 book.zip 里的书正文压成可直接编译进固件的 C++ 数据表。

为什么不用 book.bin（AIB3）：
  AIB3 已是"每章一条、未压缩"的容器，体积 1,177,613 B。它的压缩版只有 599 KB，
  而 AIB3 里没有校验和的独立用途、也没有跨章字典；用它还得反解它的索引格式。
  我们的需求只有"按章取一段 UTF-8 正文"，直接用 merged_*.txt 切章 + 逐章 deflate
  更小、更可控（还能选择装哪几章）。

输出：
  src/book_data.h   接口（章节表 + 压缩块 + 标题表）
  src/book_data.cpp 数据本体（const 数组，落在 .rodata → flash，不占 RAM）

⚠ 逐章压缩必然比整本书一次压缩大（丢掉跨章上下文）。实测这 152 章：
  整体 606 KB，逐章 740 KB（+22%）。这里的取舍是**必须能随机访问章节**，
  所以接受这 22%；要更小只能减少章数（见 --from/--to/--limit）。
"""
import argparse
import os
import re
import zlib
import zipfile

DEFAULT_ZIP = (r"C:/Users/XLZ/Documents/xwechat_files/wxid_rse0sefnxobc22_3612/"
               r"temp/RWTemp/2026-12/fdc0a074aac65710f732a64e45d7d54f/book.zip")
DEFAULT_ENTRY = "book/merged_550_700.txt"


def split_chapters(text):
    text = text.replace("\r\n", "\n").replace("\r", "\n")
    parts = re.split(r"(?m)^(第\d+章[^\n]*)\n", text)
    out = []
    for i in range(1, len(parts) - 1, 2):
        title = parts[i].strip()
        body = parts[i + 1].strip("\n")
        out.append((title, body))
    return out


def c_bytes(data, per_line=24):
    lines = []
    for i in range(0, len(data), per_line):
        chunk = data[i:i + per_line]
        lines.append("    " + ",".join("0x%02X" % b for b in chunk) + ",")
    return "\n".join(lines)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--zip", default=DEFAULT_ZIP)
    ap.add_argument("--entry", default=DEFAULT_ENTRY)
    ap.add_argument("--title", default="福尔摩斯在霍格沃茨")
    ap.add_argument("--from", dest="ch_from", type=int, default=0,
                    help="起始章序号（0 基，含）")
    ap.add_argument("--to", dest="ch_to", type=int, default=0,
                    help="结束章序号（0 基，不含）；0 = 到末尾")
    ap.add_argument("--limit", type=int, default=0, help="最多装几章（0 = 不限）")
    ap.add_argument("--outdir", default="firmware8/src")
    a = ap.parse_args()

    z = zipfile.ZipFile(a.zip)
    text = z.read(a.entry).decode("utf-8")
    chaps = split_chapters(text)
    print(f"解析到 {len(chaps)} 章：{chaps[0][0]} … {chaps[-1][0]}")

    lo = a.ch_from
    hi = a.ch_to if a.ch_to > 0 else len(chaps)
    sel = chaps[lo:hi]
    if a.limit and len(sel) > a.limit:
        sel = sel[:a.limit]

    blob = bytearray()
    titles = bytearray()
    rows = []
    max_raw = 0
    for title, body in sel:
        raw = (title + "\n" + body).encode("utf-8")
        comp = zlib.compressobj(9, zlib.DEFLATED, -15)   # raw deflate，无 zlib 头
        pack = comp.compress(raw) + comp.flush()
        title_off = len(titles)
        titles += title.encode("utf-8") + b"\x00"
        rows.append((len(blob), len(pack), len(raw), title_off))
        blob += pack
        max_raw = max(max_raw, len(raw))

    total_raw = sum(r[2] for r in rows)
    print(f"装入 {len(rows)} 章：原文 {total_raw:,} B → 压缩 {len(blob):,} B "
          f"({100 * len(blob) / total_raw:.1f}%)，最长一章 {max_raw:,} B")

    os.makedirs(a.outdir, exist_ok=True)
    h = os.path.join(a.outdir, "book_data.h")
    c = os.path.join(a.outdir, "book_data.cpp")

    with open(h, "w", encoding="utf-8", newline="\n") as f:
        f.write(f"""// 由 tools/make_book_data.py 生成，不要手改。
// 书：{a.title}（{sel[0][0]} … {sel[-1][0]}）
// 章数 {len(rows)}，压缩块 {len(blob):,} B，原文 {total_raw:,} B，最长一章 {max_raw:,} B
#pragma once
#include <stdint.h>

namespace book {{

constexpr const char* TITLE = "{a.title}";
constexpr int   CH_COUNT  = {len(rows)};
constexpr int   MAX_RAW   = {max_raw};      // 单章解压后的最大字节数
constexpr int   BLOB_SIZE = {len(blob)};

struct Chapter {{
  uint32_t dataOff;    // 在 BLOB 里的偏移
  uint32_t compLen;    // 压缩长度（raw deflate）
  uint32_t rawLen;     // 解压后长度
  uint32_t titleOff;   // 在 TITLES 里的偏移
}};

extern const Chapter CH[CH_COUNT];
extern const uint8_t BLOB[BLOB_SIZE];
extern const char    TITLES[];
extern const uint32_t TITLES_SIZE;

}}  // namespace book
""")

    with open(c, "w", encoding="utf-8", newline="\n") as f:
        f.write(f"""// 由 tools/make_book_data.py 生成，不要手改。
#include "book_data.h"

namespace book {{

const uint32_t TITLES_SIZE = {len(titles)};

const char TITLES[] = {{
""")
        # 标题表：按原始字节输出成转义串会超长（行续 + \0 混进去易错），
        # 这里直接用字符数组形式（因为表里有 \0 分隔，必须走整数列表而非字符串字面量）。
        f.write(c_bytes(titles) + "\n};\n\n")

        f.write("const Chapter CH[CH_COUNT] = {\n")
        for off, cl, rl, to in rows:
            f.write(f"  {{{off}u, {cl}u, {rl}u, {to}u}},\n")
        f.write("};\n\n")

        f.write("const uint8_t BLOB[BLOB_SIZE] = {\n")
        f.write(c_bytes(blob) + "\n};\n\n")
        f.write("}  // namespace book\n")

    print(f"写出 {h}\n     {c}")
    sz_h = os.path.getsize(h)
    sz_c = os.path.getsize(c)
    print(f"源文件体积：.h {sz_h:,} B / .cpp {sz_c:,} B（编译后才算真占多少）")


if __name__ == "__main__":
    main()
