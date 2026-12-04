#!/usr/bin/env python3
"""udp_client.py - send UDP datagrams and report replies, RTTs and ICMP errors.

  python3 -I udp_client.py DST PORT COUNT [--size N] [--ttl N] [--sport N]
                           [--flows N] [--no-reply] [--icmp] [--gap S] [--timeout S]

Echo mode (default): wait for each reply and print its RTT.
--no-reply: fire-and-forget (the router stages; a sink in the other netns counts).
--flows N: rotate the source port over N values (sport, sport+1, ...) so the
           kernel's flow hash spreads the datagrams over fanout queues (stage 4).
--icmp: also listen on a raw ICMP socket and print every ICMP error that
        comes back (time exceeded, unreachable) with the address that sent it.
"""
import argparse, select, socket, struct, time

ap = argparse.ArgumentParser()
ap.add_argument("dst"); ap.add_argument("port", type=int); ap.add_argument("count", type=int)
ap.add_argument("--size", type=int, default=32)
ap.add_argument("--ttl", type=int, default=64)
ap.add_argument("--sport", type=int, default=0)
ap.add_argument("--flows", type=int, default=1)
ap.add_argument("--no-reply", action="store_true")
ap.add_argument("--icmp", action="store_true")
ap.add_argument("--gap", type=float, default=0.0)
ap.add_argument("--timeout", type=float, default=1.0)
a = ap.parse_args()

ICMP_NAMES = {(11, 0): "time exceeded (TTL)", (3, 0): "net unreachable",
              (3, 1): "host unreachable", (3, 3): "port unreachable"}

socks = []
for f in range(a.flows):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.setsockopt(socket.IPPROTO_IP, socket.IP_TTL, a.ttl)
    if a.sport:
        s.bind(("0.0.0.0", a.sport + f))
    s.settimeout(a.timeout)
    socks.append(s)
icmp = socket.socket(socket.AF_INET, socket.SOCK_RAW, socket.IPPROTO_ICMP) if a.icmp else None

ok, rtts, errors = 0, [], []

def drain_icmp(wait):
    if icmp is None:
        return
    end = time.time() + wait
    while True:
        left = end - time.time()
        if left <= 0 or not select.select([icmp], [], [], left)[0]:
            return
        pkt, src = icmp.recvfrom(2048)
        ihl = (pkt[0] & 0xF) * 4
        t, c = pkt[ihl], pkt[ihl + 1]
        if t in (3, 11):
            inner = pkt[ihl + 8:]
            idst = socket.inet_ntoa(inner[16:20])
            errors.append((t, c, src[0], idst))

payload = (b"capstone-ch30 " * 700)[: a.size]
for i in range(a.count):
    s = socks[i % a.flows]
    t0 = time.perf_counter()
    s.sendto(payload, (a.dst, a.port))
    if not a.no_reply:
        try:
            data, src = s.recvfrom(65535)
            rtt = (time.perf_counter() - t0) * 1e6
            if data == payload:
                ok += 1
                rtts.append(rtt)
                if a.count <= 10:
                    print(f"reply {i+1}: {len(data)} bytes from {src[0]}:{src[1]} rtt {rtt:.0f} us")
        except (socket.timeout, ConnectionRefusedError):
            print(f"reply {i+1}: timeout")
    drain_icmp(0)
    if a.gap:
        time.sleep(a.gap)

drain_icmp(a.timeout if a.icmp else 0)
if not a.no_reply:
    med = sorted(rtts)[len(rtts) // 2] if rtts else 0
    print(f"udp_client: sent {a.count} x {a.size} B to {a.dst}:{a.port}, "
          f"{ok} echoed, median rtt {med:.0f} us")
else:
    print(f"udp_client: sent {a.count} x {a.size} B to {a.dst}:{a.port} "
          f"(ttl {a.ttl}, {a.flows} flow(s)), not waiting for replies")
for t, c, src, idst in errors[:5]:
    print(f"udp_client: ICMP type {t} code {c} ({ICMP_NAMES.get((t, c), '?')}) "
          f"from {src} about a datagram to {idst}")
if a.icmp:
    print(f"udp_client: {len(errors)} ICMP error(s) received")
