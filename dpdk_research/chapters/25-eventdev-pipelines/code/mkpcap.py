#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Write a pcap of Ethernet/IPv4/UDP packets for event_pipeline.

usage: python3 -I mkpcap.py out.pcap [packets] [flows]

Packet i belongs to flow f = i % flows. Flows differ in their SOURCE IP
(10.25.0.<f+1>) because the event Rx adapter computes the event flow_id as
a software RSS hash of the IP addresses when the NIC gave no RSS hash.
The UDP payload carries two big-endian u32: the per-flow sequence number
and the global sequence number, so verify_order.py can check ordering.
"""
import struct
import sys


def csum(data):
    if len(data) % 2:
        data += b"\0"
    s = sum(struct.unpack("!%dH" % (len(data) // 2), data))
    while s >> 16:
        s = (s & 0xFFFF) + (s >> 16)
    return ~s & 0xFFFF


def packet(flow, fseq, gseq):
    payload = struct.pack("!II", fseq, gseq) + bytes(10)    # 60 B + 4 B FCS = 64
    udp = struct.pack("!HHHH", 1000 + flow, 5000, 8 + len(payload), 0) + payload
    ip = struct.pack("!BBHHHBBH4s4s", 0x45, 0, 20 + len(udp), gseq & 0xFFFF, 0,
                     64, 17, 0, bytes([10, 25, 0, flow + 1]), bytes([10, 25, 1, 1]))
    ip = ip[:10] + struct.pack("!H", csum(ip)) + ip[12:]
    eth = bytes.fromhex("020000000002" "020000000001") + struct.pack("!H", 0x0800)
    return eth + ip + udp


def main():
    out = sys.argv[1]
    n = int(sys.argv[2]) if len(sys.argv) > 2 else 4096
    flows = int(sys.argv[3]) if len(sys.argv) > 3 else 8
    fseq = [0] * flows
    with open(out, "wb") as f:
        f.write(struct.pack("<IHHiIII", 0xA1B2C3D4, 2, 4, 0, 0, 65535, 1))
        for i in range(n):
            fl = i % flows
            p = packet(fl, fseq[fl], i)
            fseq[fl] += 1
            f.write(struct.pack("<IIII", i // 1000000, i % 1000000, len(p), len(p)))
            f.write(p)
    print("wrote %s: %d packets, %d flows, %d bytes each" % (out, n, flows, len(p)))


if __name__ == "__main__":
    main()
