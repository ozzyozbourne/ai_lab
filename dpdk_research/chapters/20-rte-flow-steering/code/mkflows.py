#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
# Chapter 20: write flows.pcap, the input of flow_steer_sw.
# Pure standard library (no scapy). Usage: python3 -I mkflows.py flows.pcap
import struct
import sys

SRC_MAC = bytes.fromhex("020000002001")
DST_MAC = bytes.fromhex("020000002002")


def csum(data):
    if len(data) % 2:
        data += b"\0"
    s = sum(struct.unpack("!%dH" % (len(data) // 2), data))
    while s >> 16:
        s = (s & 0xFFFF) + (s >> 16)
    return (~s) & 0xFFFF


def ip4(a):
    return bytes(int(x) for x in a.split("."))


def ipv4(src, dst, proto, payload):
    hdr = struct.pack("!BBHHHBBH4s4s", 0x45, 0, 20 + len(payload), 1, 0,
                      64, proto, 0, ip4(src), ip4(dst))
    hdr = hdr[:10] + struct.pack("!H", csum(hdr)) + hdr[12:]
    return hdr + payload


def udp(src, dst, sport, dport, payload=b"x" * 18):
    l4 = struct.pack("!HHHH", sport, dport, 8 + len(payload), 0) + payload
    return DST_MAC + SRC_MAC + b"\x08\x00" + ipv4(src, dst, 17, l4)


def tcp(src, dst, sport, dport):
    l4 = struct.pack("!HHIIBBHHH", sport, dport, 1, 0, 0x50, 0x02,
                     65535, 0, 0)
    return DST_MAC + SRC_MAC + b"\x08\x00" + ipv4(src, dst, 6, l4)


def vxlan(src, dst, sport, vni):
    inner = udp("192.168.1.1", "192.168.1.2", 1000, 2000)
    vx = struct.pack("!II", 0x08000000, vni << 8) + inner
    return udp(src, dst, sport, 4789, vx)


def arp():
    body = struct.pack("!HHBBH6s4s6s4s", 1, 0x0800, 6, 4, 1, SRC_MAC,
                       ip4("10.20.0.1"), b"\0" * 6, ip4("10.20.0.2"))
    return b"\xff" * 6 + SRC_MAC + b"\x08\x06" + body


A, B, BAD = "10.20.0.1", "10.20.0.2", "10.20.0.66"
pkts = []
pkts += [udp(A, B, 40000 + i, 5001) for i in range(6)]   # -> rule udp5001
pkts += [udp(A, B, 41000 + i, 5002) for i in range(5)]   # -> rule udp5002
pkts += [udp(A, B, 42000 + i, 6000 + 3 * i) for i in range(4)]  # 6000,6003,6006,6009 range
pkts += [udp(A, B, 42100, 6010)]                         # just outside range
pkts += [vxlan(A, B, 43000 + i, 100 + i) for i in range(3)]  # udp 4789
pkts += [tcp(A, B, 44000 + i, 80) for i in range(4)]     # tcp -> jump -> port 80
pkts += [tcp(A, B, 45000 + i, 22) for i in range(3)]     # tcp -> jump -> catch-all
pkts += [udp(BAD, B, 46000 + i, 5001) for i in range(3)]  # blocked source
pkts += [udp(A, B, 47000 + i, 7000) for i in range(6)]   # no rule: port RSS
pkts += [arp(), arp()]                                   # not IP at all

with open(sys.argv[1] if len(sys.argv) > 1 else "flows.pcap", "wb") as f:
    f.write(struct.pack("<IHHiIII", 0xA1B2C3D4, 2, 4, 0, 0, 65535, 1))
    for i, p in enumerate(pkts):
        f.write(struct.pack("<IIII", 1700000000, i, len(p), len(p)))
        f.write(p)
print("wrote %d packets" % len(pkts))
