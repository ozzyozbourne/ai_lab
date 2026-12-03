#!/usr/bin/env python3
"""Exercise 3 solution: a pcap whose 5-tuples are in l3fwd's em_default_v4.cfg.
The file has lines like  R198.18.0.0 198.18.0.1 9 9 0x11 0
and the columns are DST address first, then SRC (see em_route_parse.c:
CB_FLD_DST_ADDR, CB_FLD_SRC_ADDR, ...). So packets 198.18.N.1 -> 198.18.N.0,
UDP 9 -> 9, hit the exact-match table and go to port N.
usage: mkpcap_em.py out.pcap N"""
import struct, sys

def csum(b):
    if len(b) % 2:
        b += b'\0'
    s = sum(struct.unpack('!%dH' % (len(b) // 2), b))
    while s >> 16:
        s = (s & 0xffff) + (s >> 16)
    return (~s) & 0xffff

def pkt(src, dst, sport, dport):
    udp = struct.pack('!HHHH', sport, dport, 8 + 18, 0) + bytes(18)
    ip = struct.pack('!BBHHHBBH4s4s', 0x45, 0, 20 + len(udp), 1, 0, 64, 17, 0,
                     bytes(src), bytes(dst))
    ip = ip[:10] + struct.pack('!H', csum(ip)) + ip[12:]
    return bytes.fromhex('020000000001' '020000000002' '0800') + ip + udp

out, n = sys.argv[1], int(sys.argv[2])
with open(out, 'wb') as f:
    f.write(struct.pack('<IHHiIII', 0xa1b2c3d4, 2, 4, 0, 0, 65535, 1))
    for i in range(n):
        net = i % 4                       # 198.18.0..3 -> ports 0..3 in the table
        p = pkt([198, 18, net, 1], [198, 18, net, 0], 9, 9)   # src, dst
        f.write(struct.pack('<IIII', 0, i, len(p), len(p)) + p)
