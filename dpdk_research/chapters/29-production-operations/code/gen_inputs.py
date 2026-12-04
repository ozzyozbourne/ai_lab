#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
# Chapter 29: gen_inputs.py - writes the fuzz seed corpus (corpus/*.bin) and
# the CI input capture (in.pcap). Pure Python, no scapy.
#   python3 -I gen_inputs.py
# Corpus files: byte 0 selects how the fuzz target splits the frame into
# mbuf segments (0 -> 1 segment, 1 -> 2, 2 -> 3); the rest is the frame.
import os
import struct

HERE = os.path.dirname(os.path.abspath(__file__))
DST = bytes.fromhex("020000000001")
SRC = bytes.fromhex("020000000002")


def csum(b):
    if len(b) % 2:
        b += b"\0"
    s = sum(struct.unpack("!%dH" % (len(b) // 2), b))
    while s >> 16:
        s = (s & 0xFFFF) + (s >> 16)
    return (~s) & 0xFFFF


def eth(etype, payload, vlans=()):
    tags = b"".join(struct.pack("!HH", 0x8100, v) for v in vlans)
    return DST + SRC + tags + struct.pack("!H", etype) + payload


def ipv4(proto, payload, src="10.29.0.1", dst="10.29.1.1", ttl=64, opts=b""):
    ihl = 5 + len(opts) // 4
    hdr = struct.pack("!BBHHHBBH4s4s", 0x40 | ihl, 0, 4 * ihl + len(payload), 0x2900,
                      0, ttl, proto, 0, bytes(map(int, src.split("."))),
                      bytes(map(int, dst.split(".")))) + opts
    hdr = hdr[:10] + struct.pack("!H", csum(hdr)) + hdr[12:]
    return hdr + payload


def udp(sport, dport, data):
    return struct.pack("!HHHH", sport, dport, 8 + len(data), 0) + data


def tcp(sport, dport, data, opts=b""):
    doff = (20 + len(opts)) // 4
    return struct.pack("!HHIIBBHHH", sport, dport, 1, 0, doff << 4, 0x18,
                       65535, 0, 0) + opts + data


def ipv6(nh, payload, ext=b""):
    return struct.pack("!IHBB16s16s", 0x60000000, len(ext) + len(payload), nh, 64,
                       bytes(15) + b"\1", bytes(15) + b"\2") + ext + payload


def corpus():
    d = os.path.join(HERE, "corpus")
    os.makedirs(d, exist_ok=True)
    seeds = {
        "udp4": (0, eth(0x0800, ipv4(17, udp(1234, 53, b"hello")))),
        "udp4_2seg": (1, eth(0x0800, ipv4(17, udp(1234, 53, b"split across segs")))),
        "tcp4_opts": (0, eth(0x0800, ipv4(6, tcp(40000, 80, b"GET /",
                                                  opts=b"\x02\x04\x05\xb4\x01\x01\x04\x02")))),
        "ip4_options": (0, eth(0x0800, ipv4(17, udp(7, 7, b"x"), opts=b"\x94\x04\x00\x00"))),
        "vlan_udp4": (0, eth(0x0800, ipv4(17, udp(5000, 5001, b"vlan")), vlans=(100,))),
        "qinq_tcp4": (2, eth(0x0800, ipv4(6, tcp(1, 2, b"")), vlans=(10, 20))),
        "frag4": (0, eth(0x0800, ipv4(17, b"\0" * 16)[:6] + b"\x00\x10" + ipv4(17, b"\0" * 16)[8:])),
        "udp6": (0, eth(0x86DD, ipv6(17, udp(546, 547, b"dhcp6")))),
        "ip6_hbh_tcp": (1, eth(0x86DD, ipv6(0, tcp(22, 50000, b"ssh"),
                                            ext=bytes([6, 0]) + b"\x01\x04\0\0\0\0"))),
        "arp": (0, eth(0x0806, bytes(28))),
        "runt": (0, eth(0x0800, b"\x45\x00")),
    }
    for name, (sel, frame) in seeds.items():
        with open(os.path.join(d, name + ".bin"), "wb") as f:
            f.write(bytes([sel]) + frame)
    print("corpus/: %d seed inputs" % len(seeds))


def pcap(path, frames):
    with open(path, "wb") as f:
        f.write(struct.pack("<IHHiIII", 0xA1B2C3D4, 2, 4, 0, 0, 65535, 1))
        for i, fr in enumerate(frames):
            f.write(struct.pack("<IIII", 1700000000 + i, 0, len(fr), len(fr)) + fr)


def ci_pcap():
    frames = []
    for i in range(8):     # routable UDP, TTL 64..57
        frames.append(eth(0x0800, ipv4(17, udp(10000 + i, 53, b"q%02d" % i),
                                       dst="10.29.1.%d" % (i + 1), ttl=64 - i)))
    frames.append(eth(0x0800, ipv4(6, tcp(40000, 80, b"GET / HTTP/1.0\r\n"))))
    frames.append(eth(0x0800, ipv4(17, udp(1, 2, b"dying"), ttl=1)))   # must be dropped
    frames.append(eth(0x0806, bytes(28)))                               # not IPv4: dropped
    frames.append(eth(0x0800, ipv4(17, udp(3, 4, b"vlan")), vlans=(29,)))
    pcap(os.path.join(HERE, "in.pcap"), frames)
    print("in.pcap: %d frames" % len(frames))


if __name__ == "__main__":
    corpus()
    ci_pcap()
