#!/usr/bin/env python3
"""arp_flood.py - flood ARP requests for the router's address (CoPP test).

  python3 -I arp_flood.py IFACE TARGET_IP SECONDS

Sends broadcast ARP "who-has TARGET tell <our ip>" as fast as one Python
process can, from IFACE (an AF_PACKET socket), and prints the rate.
"""
import fcntl, socket, struct, sys, time
iface, target, secs = sys.argv[1], sys.argv[2], float(sys.argv[3])
s = socket.socket(socket.AF_PACKET, socket.SOCK_RAW)
s.bind((iface, 0))
mac = bytes.fromhex(open(f"/sys/class/net/{iface}/address").read().strip().replace(":", ""))
# our own IPv4 address on IFACE, asked from the kernel (SIOCGIFADDR)
ifr = struct.pack("16sH14s", iface.encode(), socket.AF_INET, bytes(14))
src_ip = fcntl.ioctl(socket.socket(), 0x8915, ifr)[20:24]
frame = (b"\xff" * 6 + mac + b"\x08\x06" +
         struct.pack("!HHBBH", 1, 0x0800, 6, 4, 1) + mac + src_ip + bytes(6) +
         socket.inet_aton(target))
n, end = 0, time.time() + secs
while time.time() < end:
    for _ in range(100):
        s.send(frame)
    n += 100
print(f"arp_flood: {n} ARP requests in {secs:.1f} s ({n/secs:,.0f}/s) from {iface}")
