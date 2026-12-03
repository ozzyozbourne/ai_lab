#!/usr/bin/env python3
"""gen_traffic.py - write the pcap that policer.c meters (chapter 21).

Four UDP flows to 10.21.1.1, 1000-byte IP packets, 1 second of traffic with
exact pcap timestamps (the policer uses them as its clock):
    flow A 10.21.0.1  0.5 MB/s      flow C 10.21.0.3  2 MB/s
    flow B 10.21.0.2  1.0 MB/s      flow D 10.21.0.4  4 MB/s
DSCP: every packet is AF11 (green, 10) except every 4th packet of flow B,
which arrives pre-marked AF12 (yellow, 12) and every 4th packet of flow C,
pre-marked AF13 (red, 14). Colour-blind meters ignore that; the
colour-aware exercise uses it.
usage: gen_traffic.py out.pcap
"""
import struct, sys

def csum(b):
    s = sum(struct.unpack('!%dH' % (len(b) // 2), b))
    while s >> 16:
        s = (s & 0xffff) + (s >> 16)
    return (~s) & 0xffff

def frame(src, dscp, seq, iplen=1000):
    plen = iplen - 28
    udp = struct.pack('!HHHH', 4000 + src[3], 5000, 8 + plen, 0) + struct.pack('!I', seq) + bytes(plen - 4)
    ip = struct.pack('!BBHHHBBH4s4s', 0x45, dscp << 2, iplen, seq & 0xffff, 0, 64, 17, 0,
                     bytes(src), bytes([10, 21, 1, 1]))
    ip = ip[:10] + struct.pack('!H', csum(ip)) + ip[12:]
    return bytes.fromhex('020000000002' '020000000001' '0800') + ip + udp

flows = [([10, 21, 0, 1], 500000, None, 0), ([10, 21, 0, 2], 1000000, 12, 0),
         ([10, 21, 0, 3], 2000000, 14, 0), ([10, 21, 0, 4], 4000000, None, 0)]
pkts = []
for src, rate, mark, _ in flows:
    gap_ns = 1000 * 1000000000 // rate          # 1000-byte packets
    for i in range(1000000000 // gap_ns):
        dscp = mark if (mark is not None and i % 4 == 3) else 10
        pkts.append((i * gap_ns + src[3] * 1000, src, dscp, i))   # small per-flow skew
pkts.sort(key=lambda p: p[0])
with open(sys.argv[1], 'wb') as f:
    f.write(struct.pack('<IHHiIII', 0xa1b23c4d, 2, 4, 0, 0, 65535, 1))   # nanosecond pcap
    for ts, src, dscp, seq in pkts:
        p = frame(src, dscp, seq)
        f.write(struct.pack('<IIII', ts // 1000000000, ts % 1000000000, len(p), len(p)) + p)
print('%s: %d packets, 4 flows, 1 s' % (sys.argv[1], len(pkts)))
