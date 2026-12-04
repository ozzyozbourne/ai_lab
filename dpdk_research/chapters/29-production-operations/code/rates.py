#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
# Chapter 29: rates.py <file-prefix> [samples] [interval-s] [pool-name]
#
# The golden-signals runbook in 80 lines. Telemetry counters are cumulative
# ("rx_nombuf = 18 412 since start") and useless as they are: what pages
# someone is a RATE ("rx_nombuf grows by 900/s") or a RATIO ("the pool is 99%
# in use"). This script reads the DPDK telemetry socket every interval,
# turns counters into per-second deltas, and evaluates the same rules as
# alerts.yaml, printing the alert that would fire and the first thing to check.
import json
import os
import socket
import sys
import time

# signal, condition, first diagnostic step (the runbook)
RULES = [
    ("rx_missed/s", lambda r: r["imissed/s"] > 0,
     "NIC dropped: core too slow or Rx ring too small -> /eal/lcore/usage, ring size"),
    ("rx_nombuf/s", lambda r: r["rx_nombuf/s"] > 0,
     "no mbufs for Rx: pool undersized or LEAKING -> watch pool in_use over time"),
    ("tx_errors/s", lambda r: r["oerrors/s"] > 0,
     "Tx failing: next hop or Tx ring full -> tx retry counters, link state"),
    ("pool in use", lambda r: r["pool_used_pct"] > 90,
     "mempool almost empty -> if it only grows, it is a leak (ch13 mbuf history)"),
    ("rx stalled", lambda r: r["ipackets/s"] == 0 and r["link"] == 1,
     "link up but nothing received -> upstream, rx_nombuf, port stopped?"),
]


class Telemetry:
    def __init__(self, prefix):
        base = os.environ.get("RUNTIME_BASE", "/run/dpdk")
        self.path = "%s/%s/dpdk_telemetry.v2" % (base, prefix)
        self.s = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
        self.s.connect(self.path)
        hello = json.loads(self.s.recv(4096).decode())
        self.maxlen = hello["max_output_len"]

    def cmd(self, c):
        self.s.send(c.encode())
        reply = json.loads(self.s.recv(self.maxlen).decode())
        return reply[c.split(",")[0]]


def sample(t, pool):
    st = t.cmd("/ethdev/stats,0")
    link = t.cmd("/ethdev/link_status,0")
    mp = t.cmd("/mempool/info," + pool)
    use = t.cmd("/eal/lcore/usage")
    avail = mp["common_pool_count"] + mp["total_cache_count"]
    return {
        "t": time.monotonic(),
        "ipackets": st["ipackets"], "imissed": st["imissed"],
        "rx_nombuf": st["rx_nombuf"], "oerrors": st["oerrors"],
        "link": 1 if link.get("status") == "UP" else 0,
        "pool_used_pct": 100.0 * (mp["size"] - avail) / mp["size"],
        "busy": use["busy_cycles"][0], "total": use["total_cycles"][0],
    }


def main():
    prefix = sys.argv[1]
    n = int(sys.argv[2]) if len(sys.argv) > 2 else 4
    interval = float(sys.argv[3]) if len(sys.argv) > 3 else 1.0
    pool = sys.argv[4] if len(sys.argv) > 4 else "mon_pool"
    t = Telemetry(prefix)
    print("socket %s (max_output_len %d)" % (t.path, t.maxlen))
    print("%-5s %9s %9s %11s %9s %8s %7s  %s" % ("t", "rx pps", "missed/s", "nombuf/s",
                                                "txerr/s", "pool %", "busy %", "alerts"))
    prev = sample(t, pool)
    t0 = prev["t"]
    for _ in range(n):
        time.sleep(interval)
        cur = sample(t, pool)
        dt = cur["t"] - prev["t"]
        r = {k + "/s": (cur[k] - prev[k]) / dt
             for k in ("ipackets", "imissed", "rx_nombuf", "oerrors")}
        r["pool_used_pct"] = cur["pool_used_pct"]
        r["link"] = cur["link"]
        dtot = cur["total"] - prev["total"]
        busy = 100.0 * (cur["busy"] - prev["busy"]) / dtot if dtot else 0.0
        fired = [name for name, cond, _ in RULES if cond(r)]
        print("%-5.1f %9.0f %9.0f %11.0f %9.0f %8.1f %7.1f  %s" % (
            cur["t"] - t0, r["ipackets/s"], r["imissed/s"], r["rx_nombuf/s"],
            r["oerrors/s"], r["pool_used_pct"], busy, ", ".join(fired) or "-"))
        prev = cur
    for name, cond, hint in RULES:
        if cond(r):
            print("FIRING %-12s first step: %s" % (name, hint))


if __name__ == "__main__":
    main()
