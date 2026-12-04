#!/usr/bin/env python3
"""pcapng_comments.py FILE - list the packets in a pcapng file written by the
graph library's pcap tracer (lib/graph/graph_pcap.c) with their opt_comment,
which holds "<graph>: <node>", plus the UDP destination port and IPv4 TTL.
Standard library only (no tshark/scapy here)."""
import struct
import sys


def blocks(data):
    off = 0
    while off + 12 <= len(data):
        btype, blen = struct.unpack_from('<II', data, off)
        yield btype, data[off + 8:off + blen - 4]
        off += blen


def options(buf):
    off = 0
    while off + 4 <= len(buf):
        code, olen = struct.unpack_from('<HH', buf, off)
        if code == 0:
            break
        yield code, buf[off + 4:off + 4 + olen]
        off += 4 + ((olen + 3) & ~3)


def main(path):
    data = open(path, 'rb').read()
    n = 0
    ifaces = 0
    for btype, body in blocks(data):
        if btype == 1:               # Interface Description Block
            ifaces += 1
        if btype != 6:               # Enhanced Packet Block
            continue
        ifid, _th, _tl, caplen, _origlen = struct.unpack_from('<IIIII', body, 0)
        pkt = body[20:20 + caplen]
        opts = body[20 + ((caplen + 3) & ~3):]
        comment = ''
        for code, val in options(opts):
            if code == 1:
                comment = val.decode(errors='replace')
        ttl = pkt[14 + 8] if len(pkt) > 22 else -1
        dport = struct.unpack_from('!H', pkt, 14 + 20 + 2)[0] if len(pkt) > 37 else -1
        n += 1
        print(f'pkt {n:2d} if={ifid} len={caplen} ttl={ttl} udp.dport={dport:5d}  comment="{comment}"')
    print(f'{n} packets, {ifaces} interface block(s)')


if __name__ == '__main__':
    main(sys.argv[1])
