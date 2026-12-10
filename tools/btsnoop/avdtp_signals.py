#!/usr/bin/env python3
"""解析 BR/EDR 上面向连接的 AVDTP 信令，抽取 Media Codec 能力块。

BR/EDR 的 L2CAP 是面向连接模式：CID 动态，信道负载直接以 AVDTP 头开始，
没有 PSM。因此不能靠 PSM 过滤，只能按 AVDTP 头结构判定。
"""
import struct, sys, collections

SIG = {1: 'DISCOVER', 2: 'GET_CAPS', 3: 'SET_CONFIG', 4: 'GET_CONFIG',
       5: 'RECONF', 6: 'OPEN', 7: 'START', 8: 'CLOSE', 9: 'SUSPEND',
       0x0A: 'ABORT', 0x0B: 'SEC_CTRL', 0x0C: 'GET_ALL_CAPS', 0x0D: 'DELAY_RPT'}


def acl_payloads(path):
    d = open(path, 'rb').read()
    off = 16
    while off + 24 <= len(d):
        o, i, f, dr, ts = struct.unpack('>IIIIQ', d[off:off + 24]); off += 24
        if i == 0 or off + i > len(d):
            break
        pkt = d[off:off + i]; off += i
        if not pkt or pkt[0] != 2 or len(pkt) < 9:
            continue
        acl = pkt[5:]
        ln, cid = struct.unpack('>HH', acl[:4])
        yield (f & 1), cid, acl[4:4 + ln]


def caps_of(blob):
    """按 AVDTP service capability 结构抽取 Media Codec 能力。"""
    out = []
    i = 0
    while i + 3 <= len(blob):
        cat = blob[i]
        ln = struct.unpack('>H', blob[i + 1:i + 3])[0]
        body = blob[i + 3:i + 3 + ln]
        i += 3 + ln
        if cat in (0x01, 0x06) and len(body) >= 8 and body[1] == 0xFF:
            vid = struct.unpack('<I', body[2:6])[0]
            cid = struct.unpack('<H', body[6:8])[0]
            out.append((cat, vid, cid, body[8:]))
        elif cat in (0x01, 0x06) and len(body) >= 2:
            out.append((cat, None, body[1], body[2:]))
    return out


def analyze(path):
    print('=' * 76)
    print('FILE', path)
    sigs = collections.Counter()
    interesting = []
    for rx, cid, pay in acl_payloads(path):
        if len(pay) < 2:
            continue
        h = pay[0]
        if (h >> 6) == 2:            # RTP 媒体
            continue
        tl = (h >> 4) & 0x0F
        pkt_type = (h >> 3) & 1
        msg_type = (h >> 2) & 1
        sid = h & 0x0F
        if sid not in SIG:
            continue
        # 面向连接的信令：payload = header(+SEID for some)+caps
        sigs[('rx' if rx else 'tx', sid, pkt_type)] += 1
        if sid in (0x02, 0x03, 0x0C):
            interesting.append((rx, sid, pkt_type, pay))
    print('  AVDTP 信令统计:')
    for k, v in sorted(sigs.items()):
        print('    %s %-12s pkt_type=%d  x%d' % (k[0], SIG[k[1]], k[2], v))
    print('  Media Codec 能力块:')
    seen = set()
    for rx, sid, pt, pay in interesting:
        # 命令：GET_CAPS 无 SEID；SET_CONFIG 有 SEID(2)；响应：有 SEID(2)
        for off in (0, 2):
            for cat, vid, cid, csi in caps_of(pay[off:]):
                if vid != 0x027D:
                    continue
                key = (rx, sid, pt, cat, bytes(csi))
                if key in seen:
                    continue
                seen.add(key)
                extra = ''
                if len(csi) >= 4:
                    extra = ' bits=%02x rate=%02x bitrate=%02x%02x' % (
                        csi[0], csi[1], csi[2], csi[3])
                print('    %s %-12s pt=%d cat=0x%02x vendor027D csi=%s%s' % (
                    'rx(耳机->手机)' if rx else 'tx(手机->耳机)',
                    SIG[sid], pt, cat, csi.hex(), extra))


if __name__ == '__main__':
    for p in sys.argv[1:]:
        analyze(p)
