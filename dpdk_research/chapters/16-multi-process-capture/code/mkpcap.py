#!/usr/bin/env python3
"""mkpcap.py OUT N [FRAME_LEN] - write a classic pcap with N UDP/IPv4 frames.

Source ports cycle 1000..1007, so a BPF filter 'udp src port 1003' matches
exactly 1 packet in 8 (12.5 %). FRAME_LEN defaults to 60 bytes (min 60).
Run with: python3 -I mkpcap.py in.pcap 64
"""
import socket
import struct
import sys

out, n = sys.argv[1], int(sys.argv[2])
flen = max(60, int(sys.argv[3])) if len(sys.argv) > 3 else 60
with open(out, 'wb') as f:
    # pcap global header: magic, v2.4, tz, sigfigs, snaplen, LINKTYPE_ETHERNET
    f.write(struct.pack('<IHHiIII', 0xa1b2c3d4, 2, 4, 0, 0, 65535, 1))
    for i in range(n):
        payload = b'pkt%05d' % i
        payload += bytes(flen - 14 - 20 - 8 - len(payload))
        ip = struct.pack('!BBHHHBBH4s4s', 0x45, 0, 28 + len(payload), i, 0, 64,
                         17, 0, socket.inet_aton('10.16.0.%d' % (1 + i % 4)),
                         socket.inet_aton('10.16.1.1'))
        udp = struct.pack('!HHHH', 1000 + i % 8, 53, 8 + len(payload), 0)
        fr = (b'\x02\x00\x00\x00\x16\x02' + b'\x02\x00\x00\x00\x16\x01' +
              b'\x08\x00' + ip + udp + payload)
        f.write(struct.pack('<IIII', 1700000000 + i, 0, len(fr), len(fr)) + fr)
print(f"wrote {n} frames of {flen} bytes to {out}")
