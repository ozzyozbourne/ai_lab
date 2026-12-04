#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
# Chapter 22: tap_sender.py - send timestamped probe frames into a tap iface.
#
# Usage: python3 -I tap_sender.py IFACE [--bursts N] [--per-burst K]
#                 [--period-ms P] [--wait-s W]
#
# Writes raw Ethernet frames (EtherType 0x88B5, "local experimental") into
# the kernel side of IFACE with an AF_PACKET socket. The DPDK net_tap port
# that owns IFACE receives them. Each frame carries an 8-byte magic and the
# CLOCK_MONOTONIC send time in ns, so the receiver can compute latency.
# Needs root (CAP_NET_RAW). No scapy/tcpdump needed.
import os
import socket
import struct
import sys
import time

def main():
    args = sys.argv[1:]
    if not args:
        print(__doc__ or "usage: tap_sender.py IFACE ...")
        return 2
    iface = args[0]
    opts = {"--bursts": 15, "--per-burst": 4, "--period-ms": 200, "--wait-s": 5}
    i = 1
    while i < len(args):
        opts[args[i]] = int(args[i + 1])
        i += 2

    # wait until DPDK has created the interface and set it up
    t_end = time.monotonic() + opts["--wait-s"]
    while time.monotonic() < t_end:
        try:
            with open(f"/sys/class/net/{iface}/flags") as f:
                if int(f.read(), 16) & 0x1:          # IFF_UP
                    break
        except OSError:
            pass
        time.sleep(0.05)
    else:
        print(f"tap_sender: {iface} never came up", file=sys.stderr)
        return 1
    time.sleep(0.3)                                  # let the poll loop start

    s = socket.socket(socket.AF_PACKET, socket.SOCK_RAW)
    s.bind((iface, 0))
    dst = b"\xff" * 6                       # broadcast
    src = bytes.fromhex("020000002202")
    sent = 0
    for b in range(opts["--bursts"]):
        for k in range(opts["--per-burst"]):
            payload = struct.pack("<QQ", 0x43483232494E5452,
                                  time.clock_gettime_ns(time.CLOCK_MONOTONIC))
            frame = dst + src + struct.pack("!H", 0x88B5) + payload
            frame += bytes(60 - len(frame))          # pad to minimum size
            s.send(frame)
            sent += 1
        time.sleep(opts["--period-ms"] / 1000.0)
    print(f"tap_sender: sent {sent} frames to {iface} "
          f"({opts['--bursts']} bursts of {opts['--per-burst']}, "
          f"every {opts['--period-ms']} ms)", flush=True)
    return 0

if __name__ == "__main__":
    sys.exit(main())
