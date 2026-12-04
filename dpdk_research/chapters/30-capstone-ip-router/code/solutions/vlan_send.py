#!/usr/bin/env python3
"""vlan_send.py - send 802.1Q-tagged UDP frames from IFACE (exercise 2 test).

  python3 -I vlan_send.py IFACE DST_MAC VID COUNT

The kernel here has no 8021q module (no "ip link add ... type vlan"), so we
build the tagged frames by hand: dst, src, 0x8100, TCI, 0x0800, IPv4, UDP.
"""
import fcntl, socket, struct, sys

def csum(b):
    s = sum(struct.unpack("!%dH" % (len(b) // 2), b))
    while s >> 16:
        s = (s & 0xFFFF) + (s >> 16)
    return ~s & 0xFFFF

iface, dmac, vid, n = sys.argv[1], bytes.fromhex(sys.argv[2].replace(":", "")), int(sys.argv[3]), int(sys.argv[4])
s = socket.socket(socket.AF_PACKET, socket.SOCK_RAW); s.bind((iface, 0))
smac = bytes.fromhex(open(f"/sys/class/net/{iface}/address").read().strip().replace(":", ""))
src = fcntl.ioctl(socket.socket(), 0x8915, struct.pack("16sH14s", iface.encode(), socket.AF_INET, bytes(14)))[20:24]
dst = socket.inet_aton("10.30.2.2")
data = b"vlan%03d-ex2-test" % vid + bytes(2)
udp = struct.pack("!HHHH", 4000 + vid, 9000, 8 + len(data), 0) + data
ph = src + dst + struct.pack("!BBH", 0, 17, len(udp))
udp = udp[:6] + struct.pack("!H", csum(ph + udp)) + udp[8:]
ip = struct.pack("!BBHHHBBH4s4s", 0x45, 0, 20 + len(udp), 1, 0, 64, 17, 0, src, dst)
ip = ip[:10] + struct.pack("!H", csum(ip)) + ip[12:]
frame = dmac + smac + struct.pack("!HH", 0x8100, vid) + b"\x08\x00" + ip + udp
for _ in range(n):
    s.send(frame)
print(f"vlan_send: {n} frames on VLAN {vid} to {sys.argv[2]} from {iface}")
