#!/usr/bin/env python3
"""gen_band3.py - test traffic and expected results for the band 3 project.

Writes (into the current directory):
  in.pcap        1 s of traffic with exact nanosecond timestamps
  empty.pcap     a pcap with no packets (the Rx side of port 1)
  expected.txt   key=value lines: how many packets must end in each bucket

Traffic (every IPv4 packet has TTL 64 unless noted):
  * 40 normal UDP flows, 25 packets each, 200..1000 bytes, spread over 1 s:
    dst 10.21.1.x (route /24 -> port 0), 10.21.2.x (/24 -> port 1) and
    10.21.7.x (only the covering 10.21.0.0/16 -> port 1)
  * 1 over-rate flow 10.21.0.50:7000 -> 10.21.1.50:7000, 1000-byte packets
    at 3 MB/s (3x the 1 MB/s CIR) for 1 s = 3000 packets
  * ACL drop list hits: 60 from 10.21.66.0/24, 40 to UDP port 23,
    30 to host 10.21.2.99
  * 50 packets to 192.0.2.x (no route), 10 with TTL 1, 5 ARP frames
Each packet lands in exactly ONE bucket; the first stage that rejects it
wins, in this order: not_ipv4, ttl, acl, no_route, meter_red, forwarded.
The meter numbers come from a model of srTCM (RFC 2697) with CIR 1 MB/s,
CBS = EBS = 10000 bytes, metering the IP total length.
"""
import random
import struct

CIR, CBS, EBS = 1000000, 10000, 10000
random.seed(2111)


def csum(b):
    s = sum(struct.unpack('!%dH' % (len(b) // 2), b))
    while s >> 16:
        s = (s & 0xffff) + (s >> 16)
    return (~s) & 0xffff


def ip4(a):
    return bytes(int(x) for x in a.split('.'))


def udp_frame(src, dst, sport, dport, iplen, ttl=64):
    plen = iplen - 28
    udp = struct.pack('!HHHH', sport, dport, 8 + plen, 0) + bytes(plen)
    ip = struct.pack('!BBHHHBBH4s4s', 0x45, 10 << 2, iplen, 0, 0, ttl, 17, 0,
                     ip4(src), ip4(dst))
    ip = ip[:10] + struct.pack('!H', csum(ip)) + ip[12:]
    return bytes.fromhex('02210000aa01' '02210000bb01' '0800') + ip + udp


def arp_frame():
    return bytes.fromhex('ffffffffffff' '02210000bb01' '0806') + bytes(28)


pkts = []        # (timestamp ns, frame, bucket, flow key or None)
NS = 1000000000

# normal flows
dsts = ['10.21.1.%d', '10.21.2.%d', '10.21.7.%d']
for f in range(40):
    src = '10.21.0.%d' % (100 + f)
    dst = dsts[f % 3] % (10 + f)
    for i in range(25):
        ts = f * 997 + i * (NS // 25) + random.randrange(0, 1000000)
        pkts.append((ts, udp_frame(src, dst, 1000 + f, 2000 + f, random.choice([200, 400, 600, 1000])),
                     'fwd_port0' if dst.startswith('10.21.1.') else 'fwd_port1', None))

# the over-rate flow: metered, model decides
gap = 1000 * NS // (3 * CIR)                     # 1000 B at 3 MB/s
over = []
for i in range(3000):
    ts = 500 + i * gap
    over.append(ts)
    pkts.append((ts, udp_frame('10.21.0.50', '10.21.1.50', 7000, 7000, 1000), 'meter', None))

# ACL drop list hits
for i in range(60):
    pkts.append((random.randrange(0, NS), udp_frame('10.21.66.%d' % (1 + i % 200), '10.21.1.9', 3000, 3000, 300), 'acl', None))
for i in range(40):
    pkts.append((random.randrange(0, NS), udp_frame('10.21.0.9', '10.21.2.%d' % (1 + i), 4000 + i, 23, 300), 'acl', None))
for i in range(30):
    pkts.append((random.randrange(0, NS), udp_frame('10.21.0.9', '10.21.2.99', 5000 + i, 5000, 300), 'acl', None))
# no route, TTL expired, not IPv4
for i in range(50):
    pkts.append((random.randrange(0, NS), udp_frame('10.21.0.9', '192.0.2.%d' % (1 + i), 6000, 6000, 300), 'no_route', None))
for i in range(10):
    pkts.append((random.randrange(0, NS), udp_frame('10.21.0.9', '10.21.1.9', 6100, 6100, 300, ttl=1), 'ttl', None))
for i in range(5):
    pkts.append((random.randrange(0, NS), arp_frame(), 'not_ipv4', None))

pkts.sort(key=lambda p: p[0])

# srTCM model for the over-rate flow (the only flow that exceeds CIR)
tc, te, last = CBS, EBS, None
green = yellow = red = 0
for ts in over:
    if last is None:
        last = ts
    add = (ts - last) * CIR // NS                 # whole bytes earned
    last += add * NS // CIR                       # keep the remainder
    tc += add
    if tc > CBS:
        te = min(EBS, te + tc - CBS)
        tc = CBS
    if tc >= 1000:
        tc -= 1000; green += 1
    elif te >= 1000:
        te -= 1000; yellow += 1
    else:
        red += 1

exp = {k: 0 for k in ('not_ipv4', 'ttl', 'acl', 'no_route', 'meter_red', 'fwd_port0', 'fwd_port1')}
for _, _, b, _ in pkts:
    if b in exp:
        exp[b] += 1
exp['meter_red'] = red
exp['fwd_port0'] += green + yellow               # the over-rate flow goes to port 0
exp['yellow'] = yellow
exp['rx'] = len(pkts)

with open('in.pcap', 'wb') as f:
    f.write(struct.pack('<IHHiIII', 0xa1b23c4d, 2, 4, 0, 0, 65535, 1))   # ns pcap
    for ts, fr, _, _ in pkts:
        f.write(struct.pack('<IIII', ts // NS, ts % NS, len(fr), len(fr)) + fr)
with open('empty.pcap', 'wb') as f:
    f.write(struct.pack('<IHHiIII', 0xa1b23c4d, 2, 4, 0, 0, 65535, 1))
with open('expected.txt', 'w') as f:
    for k in ('rx', 'not_ipv4', 'ttl', 'acl', 'no_route', 'meter_red', 'yellow', 'fwd_port0', 'fwd_port1'):
        f.write('%s=%d\n' % (k, exp[k]))
print('in.pcap: %d packets; over-rate flow model: green %d yellow %d red %d'
      % (len(pkts), green, yellow, red))
