#!/usr/bin/env python3
"""qm_inject.py - drive the prebuilt dpdk-qos_meter through two tap ports.

Sends N UDP frames into <in_if> (DPDK receives them on its tap port 0) and
counts what DPDK transmits on its tap port 1, as seen by the kernel on
<out_if>. qos_meter writes the policer result into byte 5 of the frame
(the last byte of the destination MAC): 0 green, 1 yellow, 2 red.
We send with that byte = 0, i.e. every packet enters "green".
usage: qm_inject.py in_if out_if N [rate_MBps] [frame_len]
With rate_MBps the sender paces itself (busy-wait) to that L3 rate.
"""
import socket, struct, sys, time, collections
in_if, out_if, n = sys.argv[1], sys.argv[2], int(sys.argv[3])
rate = float(sys.argv[4]) * 1e6 if len(sys.argv) > 4 else 0
flen = int(sys.argv[5]) if len(sys.argv) > 5 else 1514
rx = socket.socket(socket.AF_PACKET, socket.SOCK_RAW, socket.htons(0x0800))
rx.bind((out_if, 0))
rx.setsockopt(socket.SOL_SOCKET, 33, 256 << 20)   # SO_RCVBUFFORCE (root): 256 MB
rx.settimeout(0.5)
tx = socket.socket(socket.AF_PACKET, socket.SOCK_RAW)
tx.bind((in_if, 0))
src = b'\x02\x21\x00\x00\x00\x01'
plen = flen - 14 - 28
ip = struct.pack('!BBHHHBBH4s4s', 0x45, 0, 28 + plen, 1, 0, 64, 17, 0,
                 socket.inet_aton('10.21.0.1'), socket.inet_aton('10.21.1.7'))
frame = b'\x02\x00\x00\x00\x00\x00' + src + b'\x08\x00' + ip + struct.pack('!HHHH', 1234, 5678, 8 + plen, 0) + bytes(plen)
t0 = time.time()
gap = (flen - 14) / rate if rate else 0
for i in range(n):
    if gap:
        while time.time() - t0 < i * gap:
            pass
    tx.send(frame)
dt = time.time() - t0
print('sent %d frames of %d B in %.3f s = %.1f MB/s offered (qos_meter CIR = 46 MB/s)'
      % (n, flen, dt, n * (flen - 14) / dt / 1e6))
c = collections.Counter()
try:
    while True:
        p = rx.recv(4096)
        if p[6:12] == src:
            c[p[5]] += 1
except socket.timeout:
    pass
names = {0: 'green', 1: 'yellow', 2: 'red'}
print('received on %s: %d frames; colour byte: %s' % (out_if, sum(c.values()),
      ', '.join('%s %d' % (names.get(k, k), v) for k, v in sorted(c.items()))))
