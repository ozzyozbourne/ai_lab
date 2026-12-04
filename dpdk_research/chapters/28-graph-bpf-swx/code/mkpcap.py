#!/usr/bin/env python3
"""mkpcap.py - make the chapter's input pcaps and summarise output pcaps.
Standard library only (no scapy/tcpdump on this machine).

  mkpcap.py route OUT N   IPv4/UDP to 198.18.(i%4).(1+i%200), TTL 64,
                          dport 2000+i%7  (l3fwd-graph and SWX input)
  mkpcap.py bpf   OUT N   mixed traffic for the BPF filters:
                          i%10==0 -> 1.2.3.4:5000 (matches examples/bpf/t1.c)
                          i%7==1  -> dport 2001   (dropped by bpf_filter.c)
                          i%5==2  -> TTL 3        (for the TTL<5 exercise)
                          i%13==4 -> an ARP frame (not IPv4)
  mkpcap.py sum   FILE... count packets per (dst MAC, dst /24, TTL)
"""
import collections
import struct
import sys


def csum(b):
    if len(b) % 2:
        b += b'\0'
    s = sum(struct.unpack('!%dH' % (len(b) // 2), b))
    while s >> 16:
        s = (s & 0xffff) + (s >> 16)
    return (~s) & 0xffff


def udp_pkt(src, dst, sport, dport, ttl=64, plen=18):
    payload = bytes(plen)
    udp = struct.pack('!HHHH', sport, dport, 8 + plen, 0) + payload
    ip = struct.pack('!BBHHHBBH4s4s', 0x45, 0, 20 + len(udp), 1, 0, ttl, 17, 0,
                     bytes(src), bytes(dst))
    ip = ip[:10] + struct.pack('!H', csum(ip)) + ip[12:]
    eth = bytes.fromhex('020000000001' '020000000002' '0800')
    return eth + ip + udp


def arp_pkt():
    eth = bytes.fromhex('ffffffffffff' '020000000002' '0806')
    arp = struct.pack('!HHBBH6s4s6s4s', 1, 0x0800, 6, 4, 1,
                      bytes.fromhex('020000000002'), bytes([10, 28, 0, 1]),
                      bytes(6), bytes([10, 28, 0, 2]))
    return eth + arp + bytes(18)


def write(out, pkts):
    with open(out, 'wb') as f:
        f.write(struct.pack('<IHHiIII', 0xa1b2c3d4, 2, 4, 0, 0, 65535, 1))
        for i, p in enumerate(pkts):
            f.write(struct.pack('<IIII', 0, i, len(p), len(p)) + p)
    print(f'wrote {out}: {len(pkts)} packets')


def route(n):
    return [udp_pkt([10, 0, 0, 1 + i % 10], [198, 18, i % 4, 1 + i % 200],
                    1000 + i % 50, 2000 + i % 7) for i in range(n)]


def bpf(n):
    pkts = []
    for i in range(n):
        if i % 13 == 4:
            pkts.append(arp_pkt())
        elif i % 10 == 0:
            pkts.append(udp_pkt([10, 0, 0, 9], [1, 2, 3, 4], 1234, 5000))
        elif i % 7 == 1:
            pkts.append(udp_pkt([10, 0, 0, 7], [198, 18, 0, 7], 1000, 2001))
        elif i % 5 == 2:
            pkts.append(udp_pkt([10, 0, 0, 3], [198, 18, 0, 3], 1000, 3000, ttl=3))
        else:
            pkts.append(udp_pkt([10, 0, 0, 1], [198, 18, 0, 1], 1000, 3000))
    return pkts


def summary(files):
    for fn in files:
        try:
            d = open(fn, 'rb').read()
        except OSError as e:
            print(fn.split('/')[-1], 'missing:', e.strerror)
            continue
        off = 24
        c = collections.Counter()
        while off + 16 <= len(d):
            _, _, incl, _ = struct.unpack('<IIII', d[off:off + 16])
            p = d[off + 16:off + 16 + incl]
            off += 16 + incl
            if p[12:14] != b'\x08\x00':
                c[('non-IPv4',)] += 1
                continue
            mac = p[0:6].hex(':')
            dst = '.'.join(map(str, p[30:33])) + '.x'
            c[(mac, dst, 'ttl=%d' % p[22])] += 1
        print(fn.split('/')[-1], sum(c.values()), 'pkts')
        for k, v in sorted(c.items()):
            print('   ', ' '.join(k), v)


if __name__ == '__main__':
    mode = sys.argv[1]
    if mode == 'route':
        write(sys.argv[2], route(int(sys.argv[3])))
    elif mode == 'bpf':
        write(sys.argv[2], bpf(int(sys.argv[3])))
    elif mode == 'sum':
        summary(sys.argv[2:])
