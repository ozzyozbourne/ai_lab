#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
# cap.py IFACE SECONDS [SRC_IP]
# Capture IPv4 frames on IFACE (kernel side of a net_tap / veth) with an
# AF_PACKET socket and recompute the IP and L4 checksums of each one, so we
# can prove whether TX checksum offload / TSO really happened. Also prints a
# VLAN tag if the frame carries one (exercise 1).
import socket, struct, sys, time

def csum(b):
    if len(b) % 2:
        b += b'\0'
    s = sum(struct.unpack('!%dH' % (len(b) // 2), b))
    s = (s >> 16) + (s & 0xffff)
    s += s >> 16
    return (~s) & 0xffff

iface, secs = sys.argv[1], float(sys.argv[2])
src = bytes(int(x) for x in (sys.argv[3] if len(sys.argv) > 3 else '10.19.1.2').split('.'))
s = socket.socket(socket.AF_PACKET, socket.SOCK_RAW, socket.htons(0x0003))  # ETH_P_ALL
s.bind((iface, 0))
# The kernel strips a VLAN tag before packet sockets see the frame and hands
# it over as ancillary data (PACKET_AUXDATA), so ask for it.
SOL_PACKET, PACKET_AUXDATA, TP_STATUS_VLAN_VALID = 263, 8, 0x10
s.setsockopt(SOL_PACKET, PACKET_AUXDATA, 1)
s.settimeout(0.5)
print('cap.py: listening on %s for %.0f s' % (iface, secs), flush=True)
end = time.time() + secs
while time.time() < end:
    try:
        f, anc, _, addr = s.recvmsg(65535, socket.CMSG_LEN(32))
    except socket.timeout:
        continue
    except OSError:          # the tap vanished: the DPDK app exited
        break
    if addr[2] == socket.PACKET_OUTGOING:
        continue
    off, vlan = 14, ''
    for lvl, typ, data in anc:
        if lvl == SOL_PACKET and typ == PACKET_AUXDATA and len(data) >= 20:
            status, _, _, _, _, tci = struct.unpack('IIIHHH', data[:18])
            if status & TP_STATUS_VLAN_VALID:
                vlan = ' vlan=%d prio=%d (tag stripped by kernel)' % (tci & 0xfff, tci >> 13)
    etype = struct.unpack('!H', f[12:14])[0]
    if etype == 0x8100:
        tci = struct.unpack('!H', f[14:16])[0]
        vlan = ' vlan=%d prio=%d' % (tci & 0xfff, tci >> 13)
        etype = struct.unpack('!H', f[16:18])[0]
        off = 18
    if etype != 0x0800:
        continue
    ip = f[off:off + 20]
    if ip[12:16] != src:
        continue
    proto, tl = ip[9], struct.unpack('!H', ip[2:4])[0]
    l4 = f[off + 20:off + tl]
    ph = ip[12:20] + struct.pack('!BBH', 0, proto, len(l4))
    extra = ''
    if proto == 6:
        extra = ' seq=%d' % struct.unpack('!I', l4[4:8])[0]
    print('captured %s len=%d ip_id=%d%s%s ip_csum=%s l4_csum=%s' % (
        'TCP' if proto == 6 else 'UDP', len(f), struct.unpack('!H', ip[4:6])[0],
        extra, vlan, 'valid' if csum(ip) == 0 else 'INVALID',
        'valid' if csum(ph + l4) == 0 else 'INVALID'), flush=True)
