#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Check the pcap written by event_pipeline (net_pcap tx_pcap=...).

usage: python3 -I verify_order.py out.pcap

Reports: packets, flows, how many packets arrived out of PER-FLOW order
(must be 0 when every stage is ATOMIC or ORDERED), how many are out of
GLOBAL order (allowed: different flows may overtake each other), and
whether stage 2 swapped the MAC addresses.
"""
import struct
import sys


def read_pcap(path):
    with open(path, "rb") as f:
        hdr = f.read(24)
        if len(hdr) < 24:
            return
        while True:
            rec = f.read(16)
            if len(rec) < 16:
                return
            _, _, incl, _ = struct.unpack("<IIII", rec)
            yield f.read(incl)


def main():
    last = {}
    n = per_flow_bad = global_bad = swapped = 0
    prev_g = -1
    for p in read_pcap(sys.argv[1]):
        n += 1
        if p[0:6] == bytes.fromhex("020000000001"):
            swapped += 1
        flow = p[14 + 15] - 1                     # last byte of source IP
        fseq, gseq = struct.unpack("!II", p[42:50])
        if flow in last and fseq < last[flow]:
            per_flow_bad += 1
        last[flow] = max(fseq, last.get(flow, -1))
        if gseq < prev_g:
            global_bad += 1
        prev_g = max(prev_g, gseq)
    print("%s: %d packets, %d flows, MAC swapped on %d" %
          (sys.argv[1], n, len(last), swapped))
    print("  out of per-flow order: %d   out of global order: %d" %
          (per_flow_bad, global_bad))
    print("  RESULT:", "PASS (per-flow order kept)" if per_flow_bad == 0 and n
          else "FAIL (per-flow order broken)" if n else "FAIL (no packets)")


if __name__ == "__main__":
    main()
