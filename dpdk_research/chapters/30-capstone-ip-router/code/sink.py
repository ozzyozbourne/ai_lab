#!/usr/bin/env python3
"""sink.py - count and verify routed UDP datagrams on an interface (AF_PACKET).

  python3 -I sink.py IFACE PORT SECONDS [--expect N] [--ttl T]

For every IPv4/UDP frame to PORT seen on IFACE it checks: IPv4 header
checksum, UDP checksum (pseudo-header included), TTL, and the MAC addresses.
Prints one summary line and PASS/FAIL when --expect is given.
"""
import argparse, socket, struct, time

ap = argparse.ArgumentParser()
ap.add_argument("iface"); ap.add_argument("port", type=int); ap.add_argument("secs", type=float)
ap.add_argument("--expect", type=int); ap.add_argument("--ttl", type=int, default=63)
ap.add_argument("--ready")
a = ap.parse_args()

def csum(b):
    if len(b) % 2:
        b += b"\0"
    s = sum(struct.unpack("!%dH" % (len(b) // 2), b))
    while s >> 16:
        s = (s & 0xFFFF) + (s >> 16)
    return s

s = socket.socket(socket.AF_PACKET, socket.SOCK_RAW, socket.htons(0x0800))
s.bind((a.iface, 0))
s.settimeout(0.2)
# also bind a UDP socket to PORT so the kernel does not answer every
# datagram with ICMP port unreachable (which the router would forward back)
quiet = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
quiet.bind(("0.0.0.0", a.port))
if a.ready:
    open(a.ready, "w").close()
n = ip_ok = udp_ok = ttl_ok = 0
macs, ttls, flows = set(), set(), set()
end = time.time() + a.secs
while time.time() < end:
    try:
        f, addr = s.recvfrom(65535)
    except socket.timeout:
        continue
    if addr[2] == socket.PACKET_OUTGOING:
        continue
    ip = f[14:]
    ihl = (ip[0] & 0xF) * 4
    if ip[9] != 17:
        continue
    udp = ip[ihl:]
    sport, dport, ulen, uck = struct.unpack("!HHHH", udp[:8])
    if dport != a.port:
        continue
    n += 1
    ip_ok += csum(ip[:ihl]) == 0xFFFF
    phdr = ip[12:20] + struct.pack("!BBH", 0, 17, ulen)
    udp_ok += uck == 0 or csum(phdr + udp[:ulen]) == 0xFFFF
    ttls.add(ip[8]); ttl_ok += ip[8] == a.ttl
    macs.add(f[6:12].hex(":") + " -> " + f[0:6].hex(":"))
    flows.add(sport)
print(f"sink {a.iface}: {n} datagrams to port {a.port}, ip_cksum_ok={ip_ok} "
      f"udp_cksum_ok={udp_ok} ttl={sorted(ttls)} flows={len(flows)}")
for m in sorted(macs):
    print(f"sink {a.iface}: L2 {m}")
if a.expect is not None:
    good = n == a.expect and ip_ok == n and udp_ok == n and ttl_ok == n
    print(f"sink {a.iface}: expect {a.expect} with TTL {a.ttl} and valid checksums: "
          f"{'PASS' if good else 'FAIL'}")
