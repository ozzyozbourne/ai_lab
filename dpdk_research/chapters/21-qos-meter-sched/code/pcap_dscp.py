#!/usr/bin/env python3
"""pcap_dscp.py - count packets per (source IP, DSCP) in a pcap and verify
every IPv4 header checksum (chapter 21)."""
import struct, sys, collections
NAMES = {10: 'AF11', 12: 'AF12', 14: 'AF13'}
def csum_ok(h):
    s = sum(struct.unpack('!10H', h))
    while s >> 16:
        s = (s & 0xffff) + (s >> 16)
    return s == 0xffff
for fn in sys.argv[1:]:
    d = open(fn, 'rb').read(); off = 24; c = collections.Counter(); bad = 0
    while off + 16 <= len(d):
        incl = struct.unpack('<IIII', d[off:off + 16])[2]
        p = d[off + 16:off + 16 + incl]; off += 16 + incl
        ip = p[14:34]
        bad += not csum_ok(ip)
        c[('.'.join(map(str, ip[12:16])), NAMES.get(ip[1] >> 2, str(ip[1] >> 2)))] += 1
    print('%s: %d packets, %d bad IPv4 checksums' % (fn, sum(c.values()), bad))
    for (src, dscp), n in sorted(c.items()):
        print('    src %-10s DSCP %-4s %5d' % (src, dscp, n))
