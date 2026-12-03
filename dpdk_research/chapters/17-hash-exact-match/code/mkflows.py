#!/usr/bin/env python3
"""mkflows.py - write a pcap with a skewed mix of IPv4 UDP/TCP flows.

usage: python3 -I mkflows.py flows.pcap [packets] [flows]

Flow f (0-based) gets a weight of 1/(f+1) (a Zipf-like mix: a few
"elephant" flows and many "mice"), so the top-N report has a clear order.
Addresses are 10.17.0.x -> 10.17.1.y, as the course naming convention asks.
A few non-IPv4 frames (ARP) are mixed in so the parser has something to
skip. No external modules are needed.
"""
import random
import struct
import sys


def csum(b):
    if len(b) % 2:
        b += b'\0'
    s = sum(struct.unpack('!%dH' % (len(b) // 2), b))
    while s >> 16:
        s = (s & 0xffff) + (s >> 16)
    return (~s) & 0xffff


def ipv4(src, dst, proto, l4):
    hdr = struct.pack('!BBHHHBBH4s4s', 0x45, 0, 20 + len(l4), 0, 0, 64,
                      proto, 0, bytes(src), bytes(dst))
    hdr = hdr[:10] + struct.pack('!H', csum(hdr)) + hdr[12:]
    return hdr + l4


def frame(src, dst, proto, sport, dport, plen):
    payload = bytes(plen)
    if proto == 17:
        l4 = struct.pack('!HHHH', sport, dport, 8 + plen, 0) + payload
    else:  # TCP, 20-byte header, ACK flag
        l4 = struct.pack('!HHIIBBHHH', sport, dport, 1, 1, 0x50, 0x10,
                         65535, 0, 0) + payload
    eth = bytes.fromhex('020000001701' '020000001702' '0800')
    return eth + ipv4(src, dst, proto, l4)


def arp():
    eth = bytes.fromhex('ffffffffffff' '020000001701' '0806')
    return eth + bytes(28)


def main():
    out = sys.argv[1]
    npkts = int(sys.argv[2]) if len(sys.argv) > 2 else 3000
    nflows = int(sys.argv[3]) if len(sys.argv) > 3 else 64
    rnd = random.Random(17)
    flows = []
    for f in range(nflows):
        proto = 6 if f % 3 == 0 else 17
        flows.append(([10, 17, 0, 1 + f % 250], [10, 17, 1, 1 + (f * 7) % 250],
                      proto, 1024 + f, 53 if proto == 17 else 443))
    weights = [1.0 / (f + 1) for f in range(nflows)]
    with open(out, 'wb') as fp:
        fp.write(struct.pack('<IHHiIII', 0xa1b2c3d4, 2, 4, 0, 0, 65535, 1))
        for i in range(npkts):
            if i % 100 == 99:
                p = arp()
            else:
                src, dst, proto, sp, dp = rnd.choices(flows, weights)[0]
                p = frame(src, dst, proto, sp, dp, rnd.choice((18, 64, 200, 1000)))
            fp.write(struct.pack('<IIII', 0, i, len(p), len(p)) + p)
    print('wrote %s: %d packets, %d flows' % (out, npkts, nflows))


if __name__ == '__main__':
    main()
