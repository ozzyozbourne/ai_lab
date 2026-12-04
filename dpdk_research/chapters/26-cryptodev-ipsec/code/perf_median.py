#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Summarise repeated dpdk-test-crypto-perf throughput runs.

Reads the result rows of N runs (all concatenated) from stdin:
    lcore  buf  burst  enq  deq  fenq  fdeq  MOps  Gbps  cycles
and prints, per buffer size, the median (min, max) of MOps, Gbps and
cycles/buffer. Usage: ... | python3 -I perf_median.py "label"
"""
import statistics
import sys

label = sys.argv[1] if len(sys.argv) > 1 else ""
rows = {}
for line in sys.stdin:
    f = line.split()
    if len(f) != 10 or not f[0].isdigit():
        continue
    buf = int(f[1])
    rows.setdefault(buf, []).append((float(f[7]), float(f[8]), float(f[9])))

def mmm(vals, fmt):
    return "%s (%s..%s)" % (fmt % statistics.median(vals), fmt % min(vals), fmt % max(vals))

print("%s" % label)
print("  %6s  %4s  %-26s %-26s %s" % ("buf B", "runs", "MOps median (min..max)",
                                       "Gbps median (min..max)", "cycles/buf median"))
for buf in sorted(rows):
    r = rows[buf]
    print("  %6d  %4d  %-26s %-26s %.0f" % (buf, len(r),
          mmm([x[0] for x in r], "%.3f"), mmm([x[1] for x in r], "%.2f"),
          statistics.median([x[2] for x in r])))
