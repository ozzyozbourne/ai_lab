#!/usr/bin/env python3
"""bad_ip.py - send three malformed IPv4 frames to the stage 2 responder.

  python3 -I bad_ip.py IFACE DST_MAC SRC_IP DST_IP

Each frame is at least 14+20 bytes, so it passes the dispatch length check,
and each breaks one rule of RFC 1812 5.2.2 that handle_ipv4() must catch:
  1. a wrong header checksum
  2. IHL = 15 (a 60-byte header) in a 60-byte frame: the header claims
     more bytes than the frame holds after the Ethernet header
  3. total_length = 1500 in a 60-byte frame
All three are UDP to port 9000; a responder that trusted them would echo.
"""
import socket, struct, sys

ifname, dmac, sip, dip = sys.argv[1:5]
s = socket.socket(socket.AF_PACKET, socket.SOCK_RAW)
s.bind((ifname, 0))
smac = s.getsockname()[4]
eth = bytes.fromhex(dmac.replace(":", "")) + smac + b"\x08\x00"


def cksum(b):
    if len(b) % 2:
        b += b"\0"
    t = sum(struct.unpack(f"!{len(b) // 2}H", b))
    while t >> 16:
        t = (t & 0xFFFF) + (t >> 16)
    return ~t & 0xFFFF


def ip_hdr(vhl, tot, good_ck=True):
    h = struct.pack("!BBHHHBBH4s4s", vhl, 0, tot, 1, 0, 64, 17, 0,
                    socket.inet_aton(sip), socket.inet_aton(dip))
    c = cksum(h) if good_ck else (cksum(h) ^ 0x5555)
    return h[:10] + struct.pack("!H", c) + h[12:]


udp = struct.pack("!HHHH", 40000, 9000, 8 + 4, 0) + b"bad!"
frames = [
    eth + ip_hdr(0x45, 20 + len(udp), good_ck=False) + udp,
    eth + ip_hdr(0x4F, 20 + len(udp)) + udp,
    eth + ip_hdr(0x45, 1500) + udp,
]
for f in frames:
    s.send(f.ljust(60, b"\0"))
print(f"bad_ip: sent {len(frames)} malformed IPv4 frames to {dmac} on {ifname} "
      "(bad checksum, IHL 15, total_length 1500)")
