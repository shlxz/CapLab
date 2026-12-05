#!/usr/bin/env python3
"""CapTalk 协议 v0 —— 第二份实现（Python 参考实现）

存在的意义：一份规范只有一份实现时，随时可以自欺欺人。
这份代码的唯一职责是**跟固件解出同样的字节**，所以它只做字节，
不碰 UI、不碰 ESP-NOW、不碰任何平台特性。

对齐文档：docs/CapTalk-协议规范-v0.md
自检：python test_proto.py
"""

import struct

MAGIC = 0xCB
VER = 0

# 帧类型
T_DATA = 0x10
T_ACK = 0x11
T_BEACON = 0x12
T_BYE = 0x13

# 消息类型（DATA 帧的 kind）
K_TEXT = 1
K_VOICE = 2
K_QUICK = 3
K_HELLO = 4

MAX_BODY = 200          # 单帧 body 上限（整帧 18+200=218，装进 ESP-NOW 250）

# flags 位
F_BROADCAST = 1 << 0
F_NEEDACK = 1 << 1
F_CRYPT = 1 << 2
TTL_SHIFT = 3
TTL_MASK = 0xF


# ---------------------------------------------------------------- flags

def ttl_of(flags):
    return (flags >> TTL_SHIFT) & TTL_MASK


def with_ttl(flags, ttl):
    return (flags & ~(TTL_MASK << TTL_SHIFT)) | ((ttl & TTL_MASK) << TTL_SHIFT)


def make_msg_id(src_id, seq):
    """msgId 高 16 位是 srcId。写成纯自增会让两台设备撞车、去重互吃消息。"""
    return ((src_id & 0xFFFF) << 16) | (seq & 0xFFFF)


# ---------------------------------------------------------------- 打包

def _header(type_, flags, src_id, group):
    # < 表示小端且无对齐填充
    return struct.pack('<BBBBHH', MAGIC, VER, type_, flags, src_id, group)


def pack_beacon(src_id, group, dev_type, cap_flags, max_voice_sec,
                codecs, max_body, name, ttl=3, broadcast=True):
    nb = name.encode('utf-8')[:24]
    flags = (F_BROADCAST if broadcast else 0) | (ttl << TTL_SHIFT)
    body = struct.pack('<BBBBHB', dev_type, cap_flags, max_voice_sec,
                       codecs, max_body, len(nb)) + nb
    return _header(T_BEACON, flags, src_id, group) + body


def pack_data(src_id, group, msg_id, frag_idx, frag_total, kind, body,
              ttl=3, broadcast=False, need_ack=True):
    if len(body) > MAX_BODY:
        raise ValueError('body 超过 %d 字节（要分片）' % MAX_BODY)
    flags = (ttl << TTL_SHIFT)
    if broadcast:
        flags |= F_BROADCAST
    if need_ack:
        flags |= F_NEEDACK
    payload = struct.pack('<IHHBB', msg_id, frag_idx, frag_total,
                          kind, len(body)) + body
    return _header(T_DATA, flags, src_id, group) + payload


def pack_ack(src_id, group, msg_id, ack_base, bitmap):
    if len(bitmap) > 32:
        raise ValueError('ACK 位图最多 32 字节（256 片）')
    # ACK 的 TTL 恒为 0：不转发，省信道
    return (_header(T_ACK, 0, src_id, group)
            + struct.pack('<IHB', msg_id, ack_base, len(bitmap)) + bitmap)


def pack_bye(src_id, group, reason=0, ttl=1):
    return _header(T_BYE, ttl << TTL_SHIFT, src_id, group) + struct.pack('<B', reason)


# ---------------------------------------------------------------- 解析

def parse(buf):
    if len(buf) < 8:
        raise ValueError('帧太短：%d 字节' % len(buf))
    magic, ver, typ, flags, src, group = struct.unpack('<BBBBHH', buf[:8])
    if magic != MAGIC:
        raise ValueError('magic 错：0x%02X' % magic)

    f = {
        'ver': ver, 'type': typ, 'flags': flags, 'ttl': ttl_of(flags),
        'broadcast': bool(flags & F_BROADCAST),
        'need_ack': bool(flags & F_NEEDACK),
        'src_id': src, 'group': group, 'raw': bytes(buf),
    }

    if typ == T_DATA:
        if len(buf) < 18:
            raise ValueError('DATA 头不完整')
        msg_id, fi, ft, kind, blen = struct.unpack('<IHHBB', buf[8:18])
        if 18 + blen > len(buf):
            raise ValueError('DATA body 被截断：声明 %d，实际 %d' % (blen, len(buf) - 18))
        f.update(msg_id=msg_id, frag_idx=fi, frag_total=ft, kind=kind,
                 body=bytes(buf[18:18 + blen]))
    elif typ == T_ACK:
        if len(buf) < 15:
            raise ValueError('ACK 头不完整')
        msg_id, base, n = struct.unpack('<IHB', buf[8:15])
        if 15 + n > len(buf):
            raise ValueError('ACK 位图被截断')
        f.update(msg_id=msg_id, ack_base=base, bitmap=bytes(buf[15:15 + n]))
    elif typ == T_BEACON:
        if len(buf) < 15:
            raise ValueError('BEACON 头不完整')
        dev, cap, mvs, codecs, maxbody, nlen = struct.unpack('<BBBBHB', buf[8:15])
        if 15 + nlen > len(buf):
            raise ValueError('BEACON 名字被截断')
        f.update(dev_type=dev, cap_flags=cap, max_voice_sec=mvs, codecs=codecs,
                 max_body=maxbody, name=bytes(buf[15:15 + nlen]).decode('utf-8', 'replace'))
    elif typ == T_BYE:
        f['reason'] = buf[8] if len(buf) > 8 else 0

    return f


# ---------------------------------------------------------------- 中继

def relay(buf):
    """中继转发：只把 TTL 减 1，其余字节一个不动。

    - 不重算 msgId（重算了去重表认不出来，会无限转发）
    - TTL 到 0 就只收不发，返回 None
    """
    f = parse(buf)
    if f['ttl'] <= 0:
        return None
    b = bytearray(buf)
    b[3] = with_ttl(b[3], f['ttl'] - 1)
    return bytes(b)


# ---------------------------------------------------------------- 分片

def split_utf8(data, n=MAX_BODY):
    """按字节切块，但不切断 UTF-8 多字节字符（一个汉字 3 字节）。"""
    out = []
    i = 0
    while i < len(data):
        end = min(i + n, len(data))
        # 回退到字符边界：0b10xxxxxx 是续字节
        while end < len(data) and (data[end] & 0xC0) == 0x80:
            end -= 1
        if end == i:                 # 单字符比块还大（n < 4），只能硬切
            end = min(i + n, len(data))
        out.append(data[i:end])
        i = end
    return out


def fragments_for_text(src_id, group, msg_id, text, ttl=3, broadcast=False):
    """把一条文本切成若干 DATA 帧。"""
    data = text.encode('utf-8')
    chunks = split_utf8(data) or [b'']
    total = len(chunks)
    return [pack_data(src_id, group, msg_id, i, total, K_TEXT, c,
                      ttl=ttl, broadcast=broadcast)
            for i, c in enumerate(chunks)]


def reassemble(frames):
    """校验并拼回一条消息；缺片或 msgId 不一致直接报错，不静默半条。"""
    if not frames:
        raise ValueError('没有帧')
    first = parse(frames[0])
    msg_id, total, kind = first['msg_id'], first['frag_total'], first['kind']
    got = {}
    for fr in frames:
        f = parse(fr)
        if f['msg_id'] != msg_id:
            raise ValueError('混入了别的消息 %08X' % f['msg_id'])
        got[f['frag_idx']] = f['body']
    missing = [i for i in range(total) if i not in got]
    if missing:
        raise ValueError('缺片 %s' % missing[:8])
    return kind, b''.join(got[i] for i in range(total))
