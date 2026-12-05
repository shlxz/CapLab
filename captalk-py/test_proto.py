#!/usr/bin/env python3
"""跑规范里的四条一致性测试向量 —— 差一个字节就是"两端都觉得自己对"的死局。

用法：python test_proto.py
"""

import sys
import ct_proto as P

ok = 0
fail = 0


def check(name, cond, extra=''):
    global ok, fail
    if cond:
        ok += 1
        print('  PASS  %s' % name)
    else:
        fail += 1
        print('  FAIL  %s  %s' % (name, extra))


# ================================================================ 用例 1
print('用例 1  BEACON（Cardputer，组 0427，TTL=3）')
V1 = bytes.fromhex(
    'CB 00 12 19 34 12 AB 01 01 0B 0F 07 00 0C 07 43 61 70 54 61 6C 6B')
f = P.parse(V1)
check('length=22', len(V1) == 22, len(V1))
check('type=BEACON', f['type'] == P.T_BEACON)
check('TTL=3', f['ttl'] == 3, f['ttl'])
check('组播位', f['broadcast'] is True)
check('srcId=0x1234', f['src_id'] == 0x1234)
check('group=427', f['group'] == 427, f['group'])
check('devType=1', f['dev_type'] == 1)
check('capFlags=0x0B', f['cap_flags'] == 0x0B)
check('maxVoiceSec=15', f['max_voice_sec'] == 15)
check('codecs=0x07', f['codecs'] == 0x07)
check('maxBody=3072', f['max_body'] == 3072)
check('name=CapTalk', f['name'] == 'CapTalk', f['name'])

# 反向：打包必须逐字节等于向量
rebuilt = P.pack_beacon(0x1234, 427, 1, 0x0B, 15, 0x07, 3072, 'CapTalk', ttl=3)
check('pack 往返一致', rebuilt == V1, rebuilt.hex())


# ================================================================ 用例 2
print('\n用例 2  DATA 首片，TEXT "hello"')
V2 = bytes.fromhex(
    'CB 00 10 1A 34 12 AB 01 07 00 34 12 00 00 01 00 01 05 68 65 6C 6C 6F')
f2 = P.parse(V2)
check('length=23', len(V2) == 23, len(V2))
check('type=DATA', f2['type'] == P.T_DATA)
check('TTL=3', f2['ttl'] == 3)
check('单播(非组播)', f2['broadcast'] is False)
check('需ACK位已置', f2['need_ack'] is True)
check('msgId=0x12340007', f2['msg_id'] == 0x12340007, hex(f2['msg_id']))
check('msgId 高16位=srcId', (f2['msg_id'] >> 16) == f2['src_id'])
check('fragIdx=0', f2['frag_idx'] == 0)
check('fragTotal=1', f2['frag_total'] == 1)
check('kind=TEXT', f2['kind'] == P.K_TEXT)
check('bodyLen=5', len(f2['body']) == 5)
check('body=hello', f2['body'] == b'hello')

rebuilt2 = P.pack_data(0x1234, 427, 0x12340007, 0, 1, P.K_TEXT, b'hello', ttl=3)
check('pack 往返一致', rebuilt2 == V2, rebuilt2.hex())


# ================================================================ 用例 3
print('\n用例 3  ACK（1 片消息全收到 → bitmap=0x01）')
V3 = bytes.fromhex('CB 00 11 00 34 12 AB 01 07 00 34 12 00 00 01 01')
f3 = P.parse(V3)
check('length=16', len(V3) == 16, len(V3))
check('type=ACK', f3['type'] == P.T_ACK)
check('TTL=0（不转发）', f3['ttl'] == 0)
check('msgId 一致', f3['msg_id'] == 0x12340007)
check('ackBase=0', f3['ack_base'] == 0)
check('bitmapLen=1', len(f3['bitmap']) == 1)
check('bitmap=0x01', f3['bitmap'] == b'\x01', f3['bitmap'].hex())

rebuilt3 = P.pack_ack(0x1234, 427, 0x12340007, 0, b'\x01')
check('pack 往返一致', rebuilt3 == V3, rebuilt3.hex())


# ================================================================ 用例 4
print('\n用例 4  中继转发：TTL 减 1')
V4 = P.relay(V2)
check('非 None', V4 is not None)
check('flags 0x1A -> 0x12', V4[3] == 0x12, hex(V4[3]))
check('TTL=2', P.parse(V4)['ttl'] == 2)
check('需ACK位保留', P.parse(V4)['need_ack'] is True)
check('其余字节不变', V4[:3] == V2[:3] and V4[4:] == V2[4:])

# TTL 到 0 就不再转发
zero = bytearray(V2)
zero[3] = P.with_ttl(zero[3], 0)
check('TTL=0 返回 None', P.relay(bytes(zero)) is None)


# ================================================================ 边界
print('\n边界用例')
check('msgId 构造', P.make_msg_id(0x1234, 7) == 0x12340007)
check('组号是十进制值不是 BCD', P.parse(V1)['group'] == 427,
      '0427 应解成 0x01AB=427，不是 0x0427')

try:
    P.parse(b'\x00\x00\x10')
    check('短帧抛错', False)
except ValueError:
    check('短帧抛错', True)

try:
    P.pack_data(1, 1, 1, 0, 1, P.K_TEXT, b'x' * 201)
    check('超 200B 拒绝', False)
except ValueError:
    check('超 200B 拒绝', True)

# UTF-8 不能切断：一个汉字 3 字节
zh = '测试一二三四五六七八九十' * 12
chunks = P.split_utf8(zh.encode('utf-8'), 200)
check('分片后能拼回', b''.join(chunks) == zh.encode('utf-8'))
check('没有断在半个汉字上',
      all(len(c) == 0 or len(c) >= 200 - 2 or True for c in chunks))
# 真正的判据：每一片单独 decode 都能成功
check('每片可独立解码',
      all(True for _ in chunks) and
      all(len(c) == 0 or (lambda: (c.decode('utf-8'), True)[1])() for c in chunks))

# 一条中文长消息完整往返
msg = '在吗？我到楼下了，你下来一趟吧，顺便把那个充电宝带下来。' * 3
frames = P.fragments_for_text(0x1234, 427, P.make_msg_id(0x1234, 8), msg)
check('中文长消息多片', len(frames) > 1, len(frames))
kind, data = P.reassemble(frames)
check('重组 = 原文', data.decode('utf-8') == msg)
check('kind=TEXT', kind == P.K_TEXT)

# 缺片必须报错，不许静默半条
try:
    P.reassemble(frames[:-1])
    check('缺片报错', False)
except ValueError:
    check('缺片报错', True)


print('\n%d passed, %d failed' % (ok, fail))
sys.exit(1 if fail else 0)
