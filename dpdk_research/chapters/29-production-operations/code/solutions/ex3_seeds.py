#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
# Chapter 29, exercise 3 (solution): two new fuzz seeds.
#   python3 -I ex3_seeds.py <dir>   then   ../fuzz_replay <dir> 50000
# - qinq_8021ad: 802.1ad outer tag (0x88a8) + 802.1Q inner tag + IPv4/UDP
# - ip6_ext_chain: IPv6 with 9 Destination-Options headers then UDP: one more
#   than parse_ipv6() walks, so it must end as "ext-chain", never a crash
import os
import struct
import sys

d = sys.argv[1]
os.makedirs(d, exist_ok=True)
mac = bytes.fromhex("020000000001020000000002")
udp = struct.pack("!HHHH", 1, 2, 8 + 4, 0) + b"seed"
ip4 = struct.pack("!BBHHHBBH4s4s", 0x45, 0, 20 + len(udp), 0, 0, 64, 17, 0,
                  bytes([10, 29, 0, 1]), bytes([10, 29, 0, 2])) + udp
qinq = mac + struct.pack("!HHHH", 0x88A8, 100, 0x8100, 200) + b"\x08\x00" + ip4
ext = b""
for i in range(9):                       # next header: 60 (DSTOPTS) ... 17 (UDP)
    nh = 60 if i < 8 else 17
    ext += bytes([nh, 0]) + b"\x01\x04\0\0\0\0"
ip6 = struct.pack("!IHBB16s16s", 0x60000000, len(ext) + len(udp), 60, 64,
                  bytes(15) + b"\1", bytes(15) + b"\2") + ext + udp
chain = mac + b"\x86\xdd" + ip6
for name, frame in (("qinq_8021ad", qinq), ("ip6_ext_chain", chain)):
    with open(os.path.join(d, name + ".bin"), "wb") as f:
        f.write(b"\0" + frame)
print("wrote 2 seeds to", d)
