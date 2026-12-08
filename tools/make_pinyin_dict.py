#!/usr/bin/env python3
"""生成 CapChat 拼音输入法词库（SD 卡上的 py.idx / py.dat）。

为什么放 SD：CapChat 在 Launcher 的分区只剩 48KB，一个能用的词库要 200KB+。

数据来源
    --jieba  jieba 的 dict.txt（词 + 词频），从 sdist 里取：
             https://pypi.tuna.tsinghua.edu.cn/packages/c6/cb/18eeb235f833b726522d7ebed54f2278ce28ba9438e3135ab0278d9792a2/jieba-0.42.1.tar.gz
             tar xzf jieba-0.42.1.tar.gz && 用 jieba-0.42.1/jieba/dict.txt
    依赖     pypinyin（离线 wheel 装：
             pip install --no-index --no-deps pypinyin-0.9.5-py2.py3-none-any.whl）

产物格式（小端）
    py.idx  header 32B + N 条定长记录 28B，按 key 升序
        header: magic "PYD1" | u32 nKeys | u32 recSize | u32 datBytes | u32 wordCount
        rec   : char key[16] | u32 chOff | u16 chLen | u32 wdOff | u16 wdLen
    py.dat  字符块（每个音节的候选字，UTF-8，按词频降序）+ 词组块（每个 key 的候选词，
            以 '\n' 分隔，按词频降序）

固件端只做「定长记录二分查找 + 一次 fseek 读一小段」，RAM 占用几百字节。
"""
from __future__ import annotations

import argparse
import os
import struct
import sys
from collections import defaultdict

KEY_MAX = 16          # 16 字节 key 含结尾 NUL → 最长 15 个字母
REC_SIZE = 28         # 16 + 4 + 2 + 4 + 2
CHARS_PER_SYL = 40    # 每个音节保留多少候选字
WORDS_PER_KEY = 12    # 每个拼音串保留多少候选词
MIN_WORD_FREQ = 60    # 太生僻的词不要，省 SD 也省翻页
MAX_WORDS = 90000


def load_jieba(path):
    """返回 (单字词频 dict, 词条 list[(word, freq)])"""
    char_freq = {}
    words = []
    with open(path, "r", encoding="utf-8", errors="ignore") as f:
        for line in f:
            parts = line.split()
            if len(parts) < 2:
                continue
            w = parts[0]
            try:
                fr = int(parts[1])
            except ValueError:
                continue
            if len(w) == 1:
                char_freq[w] = max(char_freq.get(w, 0), fr)
            else:
                words.append((w, fr))
    return char_freq, words


def is_han(ch):
    return "\u4e00" <= ch <= "\u9fff"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--jieba", required=True, help="jieba dict.txt 路径")
    ap.add_argument("--out", default="pydict", help="输出目录")
    ap.add_argument("--min-freq", type=int, default=MIN_WORD_FREQ)
    args = ap.parse_args()

    from pypinyin import NORMAL, lazy_pinyin
    from pypinyin.pinyin_dict import pinyin_dict

    def syls_of(word):
        # heteronym=False 会走短语词典，多音字（银行/重庆）能读对
        out = lazy_pinyin(word, style=NORMAL, errors="ignore")
        if len(out) != len(word):
            return None
        if any(not s.isascii() or not s.isalpha() for s in out):
            return None
        return [s.lower() for s in out]

    char_freq, raw_words = load_jieba(args.jieba)
    print(f"jieba: 单字 {len(char_freq)} 个, 词条 {len(raw_words)} 条")

    # ── 单字：pinyin_dict 是 码点 -> "nǐ" / "xíng,háng"（带调号）──────
    # 固件只认纯 a-z，这里把调号拆掉；ü 按拼音输入法惯例写成 v。
    import unicodedata
    UMAP = str.maketrans({"ü": "v", "ǖ": "v", "ǘ": "v", "ǚ": "v", "ǜ": "v"})

    def plain(py):
        py = py.translate(UMAP)
        py = "".join(c for c in unicodedata.normalize("NFD", py)
                     if not unicodedata.combining(c))
        return py.lower()

    syl2chars = defaultdict(list)
    for cp, py in pinyin_dict.items():
        ch = chr(cp)
        if not is_han(ch):
            continue
        # 多音字每个读音都挂上，不然「行」打 hang 出不来
        for one in py.split(",")[:2]:
            syl = plain(one)
            if not syl or len(syl) > 6 or not (syl.isascii() and syl.isalpha()):
                continue
            if ch not in syl2chars[syl]:
                syl2chars[syl].append(ch)
    # 按词频排序，没有词频的排后面（用码点稳定）
    for syl, lst in syl2chars.items():
        lst.sort(key=lambda c: (-char_freq.get(c, 0), ord(c)))
        del lst[CHARS_PER_SYL:]

    # ── 词组：只留 2~4 个汉字、拼音 15 字母以内 ───────────────────────
    syl2words = defaultdict(list)
    seen = set()
    raw_words.sort(key=lambda x: -x[1])
    for w, fr in raw_words:
        if fr < args.min_freq:
            break
        if not (2 <= len(w) <= 4) or not all(is_han(c) for c in w):
            continue
        if w in seen:
            continue
        s = syls_of(w)
        if not s:
            continue
        key = "".join(s)
        if not (2 <= len(key) < KEY_MAX):
            continue
        seen.add(w)
        syl2words[key].append((w, fr))
        if len(seen) >= MAX_WORDS:
            break

    for key, lst in syl2words.items():
        lst.sort(key=lambda x: -x[1])
        del lst[WORDS_PER_KEY:]

    # ── 落盘 ────────────────────────────────────────────────────────
    keys = sorted(k for k in (set(syl2chars) | set(syl2words))
                  if k.isascii() and k.isalpha())
    os.makedirs(args.out, exist_ok=True)

    dat = bytearray()
    recs = []
    n_words = 0
    for k in keys:
        chars = "".join(syl2chars.get(k, []))
        ch_off = len(dat)
        dat += chars.encode("utf-8")
        ch_len = len(dat) - ch_off

        words = syl2words.get(k, [])
        wd_off = len(dat)
        for w, _ in words:
            dat += w.encode("utf-8") + b"\n"
        wd_len = len(dat) - wd_off
        n_words += len(words)

        recs.append((k, ch_off, ch_len, wd_off, wd_len))

    idx = bytearray()
    idx += struct.pack("<4sIIII", b"PYD1", len(recs), REC_SIZE, len(dat), n_words)
    # header 固定 32 字节
    idx += b"\0" * (32 - len(idx))
    for k, ch_off, ch_len, wd_off, wd_len in recs:
        kb = k.encode("ascii")[: KEY_MAX - 1]
        idx += kb + b"\0" * (KEY_MAX - len(kb))
        idx += struct.pack("<IHIH", ch_off, ch_len, wd_off, wd_len)

    ipath = os.path.join(args.out, "py.idx")
    dpath = os.path.join(args.out, "py.dat")
    with open(ipath, "wb") as f:
        f.write(idx)
    with open(dpath, "wb") as f:
        f.write(dat)

    print(f"key {len(recs)} 个, 词组 {n_words} 条, 单字 {sum(len(v) for v in syl2chars.values())} 个")
    print(f"py.idx {os.path.getsize(ipath):,} B   py.dat {os.path.getsize(dpath):,} B")
    for probe in ("ni", "nihao", "woaini", "yinhang", "chongqing", "zhongguo"):
        r = next((x for x in recs if x[0] == probe), None)
        if not r:
            print(f"  {probe:10s} -")
            continue
        _, co, cl, wo, wl = r
        chars = dat[co:co + cl].decode("utf-8")
        words = dat[wo:wo + wl].decode("utf-8").split("\n")
        print(f"  {probe:10s} 字:{chars[:14]}  词:{'/'.join(w for w in words[:4] if w)}")


if __name__ == "__main__":
    sys.exit(main())
