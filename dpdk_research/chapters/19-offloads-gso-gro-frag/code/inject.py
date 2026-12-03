#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
# inject.py IFACE
# Write five IPv4 test frames into IFACE with an AF_PACKET socket. For a tap
# interface, a frame sent on the kernel side is received by the DPDK net_tap
# port. Each payload starts with a 10-byte label that rx_cksum prints.
import socket, struct, sys

def csum(b):
    if len(b) % 2:
        b += b'\0'
    s = sum(struct.unpack('!%dH' % (len(b) // 2), b))
    s = (s >> 16) + (s & 0xffff)
    s += s >> 16
    return (~s) & 0xffff

SRC, DST = bytes([10, 19, 2, 2]), bytes([10, 19, 2, 1])

def frame(proto, label, bad_ip=False, bad_l4=False, zero_l4=False):
    payload = label.ljust(10).encode() + b'x' * 22
    if proto == 17:
        l4 = struct.pack('!HHHH', 5555, 9999, 8 + len(payload), 0) + payload
        off = 6
    else:
        l4 = struct.pack('!HHIIBBHHH', 5555, 80, 1, 0, 5 << 4, 0x18, 65535, 0, 0) + payload
        off = 16
    ph = SRC + DST + struct.pack('!BBH', 0, proto, len(l4))
    c = 0 if zero_l4 else csum(ph + l4)
    if bad_l4:
        c ^= 0x00ff
    l4 = l4[:off] + struct.pack('!H', c) + l4[off + 2:]
    ip = struct.pack('!BBHHHBBH4s4s', 0x45, 0, 20 + len(l4), 1, 0, 64, proto, 0, SRC, DST)
    ic = csum(ip)
    if bad_ip:
        ic ^= 0x0f0f
    ip = ip[:10] + struct.pack('!H', ic) + ip[12:]
    eth = b'\xff' * 6 + b'\x02\x19\x00\x00\x00\x02' + b'\x08\x00'
    return eth + ip + l4

s = socket.socket(socket.AF_PACKET, socket.SOCK_RAW)
s.bind((sys.argv[1], 0))
for f in (frame(17, 'udp-good'), frame(17, 'udp-badIP', bad_ip=True),
          frame(17, 'udp-badL4', bad_l4=True), frame(17, 'udp-zero', zero_l4=True),
          frame(6, 'tcp-good')):
    s.send(f)
print('inject.py: sent 5 frames on %s' % sys.argv[1], flush=True)
