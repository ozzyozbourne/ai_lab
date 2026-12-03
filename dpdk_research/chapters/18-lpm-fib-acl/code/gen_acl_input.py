#!/usr/bin/env python3
"""Make a bigger rule file and trace file for dpdk-test-acl (IPv4 5-tuple).
Rule line:  @src/len  dst/len  sport_lo : sport_hi  dport_lo : dport_hi  proto/mask
Trace line: 0xSRC 0xDST sport dport proto
usage: gen_acl_input.py RULES TRACE nrules ntraces"""
import random, sys
rf, tf, nr, nt = sys.argv[1], sys.argv[2], int(sys.argv[3]), int(sys.argv[4])
random.seed(18)
LENS = [0, 8, 16, 20, 24, 28, 32]

def pfx(l):
    a = (10 << 24) | random.getrandbits(24)
    a &= (0xffffffff << (32 - l)) & 0xffffffff if l else 0
    return '%d.%d.%d.%d/%d' % (a >> 24, (a >> 16) & 255, (a >> 8) & 255, a & 255, l)

with open(rf, 'w') as f:
    for _ in range(nr):
        sp = random.randrange(1024, 9216); dp = random.randrange(0, 1024)
        proto = random.choice(['6/0xff', '17/0xff', '0/0'])
        f.write('@%s\t%s\t%d : %d\t%d : %d\t%s\n' % (
            pfx(random.choice(LENS)), pfx(random.choice(LENS)),
            sp, sp + random.randrange(4096), dp, dp + random.randrange(64), proto))
with open(tf, 'w') as f:
    for _ in range(nt):
        f.write('0x%08x 0x%08x %d %d %d\n' % (
            (10 << 24) | random.getrandbits(24), (10 << 24) | random.getrandbits(24),
            random.randrange(1024, 13312), random.randrange(0, 1100), random.choice([6, 17])))
