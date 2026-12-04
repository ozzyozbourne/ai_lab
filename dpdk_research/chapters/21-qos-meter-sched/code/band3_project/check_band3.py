#!/usr/bin/env python3
"""check_band3.py - acceptance check for the band 3 project.
usage: check_band3.py program_output.txt expected.txt out0.pcap out1.pcap
Checks the program's RESULT line against expected.txt (exact for every
bucket except the meter, which may differ by 2 packets because rte_meter
works in TSC periods and the model in nanoseconds) and inspects every
packet written to the two output pcaps."""
import struct, sys

out, expf, p0, p1 = sys.argv[1:5]
res = {}
for line in open(out):
    if line.startswith('RESULT '):
        res = dict(kv.split('=') for kv in line.split()[1:])
res = {k: int(v) for k, v in res.items()}
exp = {k: int(v) for k, v in (l.strip().split('=') for l in open(expf) if '=' in l)}
ok = True

def check(name, cond, detail):
    global ok
    ok &= bool(cond)
    print('  [%s] %-34s %s' % ('PASS' if cond else 'FAIL', name, detail))

if not res:
    check('RESULT line present', False, 'no RESULT line in program output')
    print('BAND 3 PROJECT: FAIL'); sys.exit(1)
for k in ('rx', 'not_ipv4', 'ttl', 'acl', 'no_route'):
    check('count %s' % k, res.get(k) == exp[k], 'got %s, expected %d' % (res.get(k), exp[k]))
for k in ('meter_red', 'yellow', 'fwd_port0'):
    check('count %s (+-2)' % k, abs(res.get(k, -99) - exp[k]) <= 2,
          'got %s, expected %d' % (res.get(k), exp[k]))
check('count fwd_port1', res.get('fwd_port1') == exp['fwd_port1'],
      'got %s, expected %d' % (res.get('fwd_port1'), exp['fwd_port1']))
check('no tx failures', res.get('tx_fail') == 0, 'tx_fail=%s' % res.get('tx_fail'))
check('every packet in one bucket', sum(res[k] for k in res if k not in ('rx', 'yellow')) == res['rx'],
      'sum of buckets vs rx')

def read(fn):
    d = open(fn, 'rb').read(); off = 24; pk = []
    while off + 16 <= len(d):
        incl = struct.unpack('<IIII', d[off:off + 16])[2]
        pk.append(d[off + 16:off + 16 + incl]); off += 16 + incl
    return pk

def csum_ok(h):
    s = sum(struct.unpack('!10H', h))
    while s >> 16:
        s = (s & 0xffff) + (s >> 16)
    return s == 0xffff

nh = {0: {'10.21.1.': '02:21:00:00:01:01'},
      1: {'10.21.2.': '02:21:00:00:02:01', '10.21.': '02:21:00:00:02:fe'}}
for port, fn in ((0, p0), (1, p1)):
    pk = read(fn)
    check('out%d.pcap packet count' % port, len(pk) == res.get('fwd_port%d' % port),
          '%d packets' % len(pk))
    bad_ttl = bad_ck = bad_mac = blocked = 0
    for p in pk:
        ip = p[14:34]
        dst = '.'.join(map(str, ip[16:20])); src = '.'.join(map(str, ip[12:16]))
        dport = struct.unpack('!H', p[36:38])[0]
        bad_ttl += ip[8] != 63
        bad_ck += not csum_ok(ip)
        want = next(m for pre, m in sorted(nh[port].items(), key=lambda x: -len(x[0])) if dst.startswith(pre))
        bad_mac += p[0:6].hex(':') != want
        blocked += src.startswith('10.21.66.') or dport == 23 or dst == '10.21.2.99'
    check('out%d: TTL 64 -> 63' % port, bad_ttl == 0, '%d wrong' % bad_ttl)
    check('out%d: IPv4 checksums valid' % port, bad_ck == 0, '%d bad' % bad_ck)
    check('out%d: next-hop MAC per route' % port, bad_mac == 0, '%d wrong' % bad_mac)
    check('out%d: no ACL-blocked packet' % port, blocked == 0, '%d leaked' % blocked)
print('BAND 3 PROJECT: %s' % ('PASS' if ok else 'FAIL'))
sys.exit(0 if ok else 1)
