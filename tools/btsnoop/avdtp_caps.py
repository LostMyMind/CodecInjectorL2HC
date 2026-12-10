#!/usr/bin/env python3
"""分析 btsnoop 抓包：抽取 AVDTP 里的 L2HC Media Codec 能力块与 RTP 时间戳。

只读原始抓包，不引用老项目的任何逻辑。"""
import struct, sys, collections

def records(path):
    with open(path, 'rb') as f:
        data = f.read()
    if data[:8] != b'btsnoop\x00':
        raise SystemExit('not btsnoop: %r' % data[:8])
    version, datalink = struct.unpack('>II', data[8:16])
    off = 16
    while off + 24 <= len(data):
        orig, incl, flags, drops, ts = struct.unpack('>IIIIQ', data[off:off+24])
        off += 24
        if incl == 0 or off + incl > len(data):
            break
        pkt = data[off:off+incl]
        off += incl
        yield flags, pkt

def l2cap(payload):
    if len(payload) < 4:
        return None
    ln, cid = struct.unpack('>HH', payload[:4])
    return cid, payload[4:4+ln]

def parse_media_codec(blob):
    """从 service capability 列表里找 media codec 能力块，返回 CIE 列表。"""
    out = []
    i = 0
    while i + 3 <= len(blob):
        cat = blob[i]
        ln = struct.unpack('>H', blob[i+1:i+3])[0]
        body = blob[i+3:i+3+ln]
        i += 3 + ln
        if cat == 1 and len(body) >= 8:
            mt, ct = body[0], body[1]
            if ct == 0xFF:  # vendor
                vid = struct.unpack('<I', body[2:6])[0]
                cid = struct.unpack('<H', body[6:8])[0]
                if vid == 0x027D:
                    out.append((mt, cid, body[8:]))
            else:
                out.append((mt, ct, body[2:]))
    return out

def analyze(path):
    print('=' * 78)
    print('FILE', path)
    sgn = collections.Counter()
    caps = []
    rtp = []
    for flags, pkt in records(path):
        if not pkt:
            continue
        if pkt[0] != 0x02:      # 只看 ACL
            continue
        rx = flags & 1
        if len(pkt) < 5:
            continue
        acl = pkt[5:]
        parsed = l2cap(acl)
        if not parsed:
            continue
        cid, payload = parsed
        if len(payload) >= 4 and payload[0] >> 6 == 2 and payload[1] < 0x80:
            # 可能是 RTP 媒体包（L2CAP 媒体通道）
            seq = struct.unpack('>H', payload[2:4])[0]
            ts = struct.unpack('>I', payload[4:8])[0]
            rtp.append((ts, seq, len(payload)))
            continue
        # L2CAP 信令通道：cid 可能是 0x0001/0x0002/0x0040/0x0041
        if cid in (0x0001, 0x0002, 0x0003, 0x0004, 0x0040, 0x0041):
            if len(payload) < 4:
                continue
            psm = struct.unpack('>H', payload[2:4])[0]
            if psm != 0x0019:
                continue
            sig = payload[4:]
            if len(sig) < 2:
                continue
            sid = sig[1]
            sgn[(('rx' if rx else 'tx'), sid)] += 1
            if sid in (0x02, 0x03, 0x0C):   # GET_CAP / SET_CONFIG / GET_ALL_CAPS
                for mt, ct, csi in parse_media_codec(sig[3:]):
                    caps.append((rx, sid, mt, ct, csi))
    print('AVDTP 信号计数 (方向, 信号ID) -> 次数:')
    names = {1: 'DISCOVER', 2: 'GET_CAPABILITIES', 3: 'SET_CONFIGURATION',
             4: 'GET_CONFIGURATION', 5: 'RECONFIGURE', 6: 'OPEN', 7: 'START',
             8: 'CLOSE', 9: 'SUSPEND', 0x0A: 'ABORT', 0x0C: 'GET_ALL_CAPS',
             0x0D: 'DELAY_REPORT'}
    for (dirn, sid), n in sorted(sgn.items()):
        print('   %s %-18s x%d' % (dirn, names.get(sid, hex(sid)), n))
    print('\nMedia Codec 能力块（含 0x027D vendor 或标准 codec）:')
    seen = set()
    for rx, sid, mt, ct, csi in caps:
        key = (rx, sid, mt, ct, bytes(csi))
        if key in seen:
            continue
        seen.add(key)
        tag = 'rx(耳机->手机)' if rx else 'tx(手机->耳机)'
        if ct == 0xFF:
            extra = ''
            if len(csi) >= 4:
                extra = ' bits=%02x rate=%02x bitrate=%02x%02x' % (
                    csi[0], csi[1], csi[2], csi[3])
            print('   %s sig=%-2s vendor027D csi=%s%s' % (
                tag, names.get(sid, hex(sid)), csi.hex(), extra))
        else:
            print('   %s sig=%-2s std_type=%s csi=%s' % (
                tag, names.get(sid, hex(sid)), ct, csi.hex()))
    if len(rtp) > 1:
        deltas = collections.Counter()
        for a, b in zip(rtp, rtp[1:]):
            d = (b[0] - a[0]) & 0xFFFFFFFF
            deltas[d] += 1
        print('\nRTP 媒体包: %d 个' % len(rtp))
        print('  前 6 个 ts:', [hex(x[0]) for x in rtp[:6]])
        print('  ts 增量分布 (前 6):', deltas.most_common(6))
        print('  平均包长: %.1f' % (sum(x[2] for x in rtp) / len(rtp)))
    return caps, rtp

if __name__ == '__main__':
    for p in sys.argv[1:]:
        analyze(p)
