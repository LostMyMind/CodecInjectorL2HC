#!/usr/bin/env python3
"""批量扫描抓包：统计 L2HC 流���实际参数与线上宣告的 CIE。"""
import struct, sys, collections, glob, os

def recs(p):
    d = open(p, 'rb').read()
    if d[:8] != b'btsnoop\x00':
        return
    off = 16
    while off + 24 <= len(d):
        o, i, f, dr, ts = struct.unpack('>IIIIQ', d[off:off+24]); off += 24
        if i == 0 or off + i > len(d):
            break
        yield f, d[off:off+i]; off += i

def cie_scan(p):
    """在原始字节里找 L2HC 的 vendor 块 FF 7D 02 00 00 37 4C，统计其 rate/bitrate。"""
    d = open(p, 'rb').read()
    pat = bytes([0xFF, 0x7D, 0x02, 0x00, 0x00, 0x37, 0x4C])
    out = collections.Counter()
    i = d.find(pat)
    while i >= 0:
        csi = d[i+7:i+11]
        if len(csi) == 4:
            out[(csi[0], csi[1], csi[2], csi[3])] += 1
        i = d.find(pat, i + 1)
    return out

def media(p):
    tsd = collections.Counter(); lens = collections.Counter(); n = 0; pt = 0
    for f, pkt in recs(p):
        if not pkt or pkt[0] != 2:
            continue
        acl = pkt[5:]
        if len(acl) < 5:
            continue
        ln, cid = struct.unpack('>HH', acl[:4]); pay = acl[4:4+ln]
        if len(pay) < 12 or pay[0] >> 6 != 2 or pay[1] >= 0x80:
            continue
        lens[len(pay)] += 1; pt = pay[1] & 0x7f; n += 1
        ts = struct.unpack('>I', pay[4:8])[0]
        tsd[ts] = 1
    steps = collections.Counter()
    prev = None
    for f, pkt in recs(p):
        if not pkt or pkt[0] != 2:
            continue
        acl = pkt[5:]
        if len(acl) < 5:
            continue
        ln, cid = struct.unpack('>HH', acl[:4]); pay = acl[4:4+ln]
        if len(pay) < 12 or pay[0] >> 6 != 2 or pay[1] >= 0x80:
            continue
        ts = struct.unpack('>I', pay[4:8])[0]
        if prev is not None:
            steps[(ts - prev) & 0xFFFFFFFF] += 1
        prev = ts
    return n, steps.most_common(3), lens.most_common(3), pt

files = []
for pat in sys.argv[1:]:
    files.extend(sorted(glob.glob(pat)))
for p in files:
    if os.path.getsize(p) < 100:
        continue
    try:
        n, steps, lens, pt = media(p)
    except Exception as e:
        print('%-52s 解析失败 %s' % (os.path.basename(p), e)); continue
    cies = cie_scan(p)
    cs = ' '.join('bits=%02x/rate=%02x/br=%02x%02x(x%d)' % (a, b, c, d_, n2)
                  for (a, b, c, d_), n2 in cies.most_common(4))
    print('%-46s media=%-6d pt=%-3s ts步进=%-14s 包长=%-10s %s' % (
        os.path.basename(p), n, pt, str(steps[:2]), str(lens[:2]), cs or '(无线上 CIE)'))
