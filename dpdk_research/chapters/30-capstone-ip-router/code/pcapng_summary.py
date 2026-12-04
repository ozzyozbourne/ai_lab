#!/usr/bin/env python3
"""pcapng_summary.py - list the packets in a pcapng file (no tshark here).

  python3 -I pcapng_summary.py FILE [N]

Walks the pcapng blocks (SHB, IDB, EPB, ISB ...), prints the interface
names dpdk-dumpcap recorded and, for the first N Enhanced Packet Blocks,
the MACs, IPs, TTL and UDP ports.
"""
import socket, struct, sys
d = open(sys.argv[1], "rb").read()
limit = int(sys.argv[2]) if len(sys.argv) > 2 else 5
off, counts, shown = 0, {}, 0
names = {0x0A0D0D0A: "SHB", 1: "IDB", 6: "EPB", 5: "ISB", 3: "SPB"}
while off + 8 <= len(d):
    t, l = struct.unpack_from("<II", d, off)
    n = names.get(t, hex(t))
    counts[n] = counts.get(n, 0) + 1
    if t == 1:                                   # interface description: options
        o = off + 16
        while o + 4 <= off + l - 4:
            code, ln = struct.unpack_from("<HH", d, o)
            if code == 0:
                break
            if code in (2, 3):                   # if_name, if_description
                print(f"IDB {'name' if code == 2 else 'desc'}: {d[o+4:o+4+ln].decode(errors='replace')}")
            o += 4 + ((ln + 3) & ~3)
    if t == 6 and shown < limit:
        ifid, th, tl, cap, orig = struct.unpack_from("<IIIII", d, off + 8)
        p = d[off + 28: off + 28 + cap]
        if len(p) >= 42 and p[12:14] == b"\x08\x00":
            ihl = (p[14] & 0xF) * 4
            sp, dp = struct.unpack("!HH", p[14 + ihl: 18 + ihl])
            print(f"EPB if={ifid} len={orig} {p[6:12].hex(':')} -> {p[0:6].hex(':')} "
                  f"{socket.inet_ntoa(p[26:30])}:{sp} -> {socket.inet_ntoa(p[30:34])}:{dp} ttl={p[22]}")
        else:
            print(f"EPB if={ifid} len={orig} ethertype=0x{p[12:14].hex()}")
        shown += 1
    off += l
print("blocks:", counts)
