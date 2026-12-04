#!/usr/bin/env python3
"""icmp_ping.py - a tiny ping: raw ICMP echo with our own checksum and RTT.

  python3 -I icmp_ping.py DST COUNT [--timeout S]

Builds the ICMP echo request by hand (type 8, Internet checksum over the
ICMP message), waits for the matching echo reply (type 0, same id and seq).
"""
import os, select, socket, struct, sys, time

def csum(b):
    if len(b) % 2:
        b += b"\0"
    s = sum(struct.unpack("!%dH" % (len(b) // 2), b))
    s = (s & 0xFFFF) + (s >> 16)
    s = (s & 0xFFFF) + (s >> 16)
    return ~s & 0xFFFF

dst, count = sys.argv[1], int(sys.argv[2])
timeout = float(sys.argv[4]) if len(sys.argv) > 4 and sys.argv[3] == "--timeout" else 1.0
s = socket.socket(socket.AF_INET, socket.SOCK_RAW, socket.IPPROTO_ICMP)
ident = os.getpid() & 0xFFFF
ok, rtts = 0, []
for seq in range(1, count + 1):
    data = b"ch30-ping" + bytes(23)
    hdr = struct.pack("!BBHHH", 8, 0, 0, ident, seq)
    pkt = struct.pack("!BBHHH", 8, 0, csum(hdr + data), ident, seq) + data
    t0 = time.perf_counter()
    s.sendto(pkt, (dst, 0))
    got = False
    while not got:
        left = timeout - (time.perf_counter() - t0)
        if left <= 0 or not select.select([s], [], [], left)[0]:
            break
        r, src = s.recvfrom(2048)
        ihl = (r[0] & 0xF) * 4
        t, c, ck, rid, rseq = struct.unpack("!BBHHH", r[ihl:ihl + 8])
        if t == 0 and rid == ident and rseq == seq:
            rtt = (time.perf_counter() - t0) * 1e6
            good = csum(r[ihl:]) == 0
            print(f"echo reply seq={seq} from {src[0]} ttl={r[8]} rtt={rtt:.0f} us "
                  f"icmp_cksum={'ok' if good else 'BAD'}")
            ok += 1; rtts.append(rtt); got = True
    if not got:
        print(f"seq={seq}: timeout")
    time.sleep(0.05)
med = sorted(rtts)[len(rtts) // 2] if rtts else 0
print(f"icmp_ping: {count} sent, {ok} received, median rtt {med:.0f} us")
