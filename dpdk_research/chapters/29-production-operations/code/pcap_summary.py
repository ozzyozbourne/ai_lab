#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
# Chapter 29: pcap_summary.py <file.pcap> - one stable text line per frame,
# the format the golden file is stored in. Only fields the application is
# responsible for are printed (no timestamps: they change on every run).
#   n  dst-mac  src-mac  ethertype  [src > dst  proto  ttl  ip-cksum ok/BAD]  len
import struct
import sys


def csum_ok(hdr):
    s = sum(struct.unpack("!%dH" % (len(hdr) // 2), hdr))
    while s >> 16:
        s = (s & 0xFFFF) + (s >> 16)
    return s == 0xFFFF


def mac(b):
    return ":".join("%02x" % x for x in b)


def main(path):
    with open(path, "rb") as f:
        data = f.read()
    magic = struct.unpack("<I", data[:4])[0]
    if magic not in (0xA1B2C3D4, 0xA1B23C4D):
        sys.exit("%s: not a classic little-endian pcap" % path)
    off, n = 24, 0
    while off + 16 <= len(data):
        _, _, incl, orig = struct.unpack("<IIII", data[off:off + 16])
        fr = data[off + 16:off + 16 + incl]
        off += 16 + incl
        n += 1
        et = struct.unpack("!H", fr[12:14])[0]
        line = "%2d %s %s 0x%04x" % (n, mac(fr[0:6]), mac(fr[6:12]), et)
        if et == 0x0800 and len(fr) >= 34:
            ihl = (fr[14] & 0xF) * 4
            ip = fr[14:14 + ihl]
            line += " %d.%d.%d.%d > %d.%d.%d.%d proto=%d ttl=%d cksum=%s" % (
                *ip[12:16], *ip[16:20], ip[9], ip[8], "ok" if csum_ok(ip) else "BAD")
        print(line + " len=%d" % orig)


if __name__ == "__main__":
    main(sys.argv[1])
