#!/usr/bin/env python3
"""copp_report.py - summarise the CoPP flood rounds (median of 5, min, max).

  python3 -I copp_report.py copp.jsonl

Input: one JSON line per round with the per-round deltas that run.sh took
from /capstone/stats, the flood sender's count and the sink's count.
"""
import json, statistics, sys

rows = [json.loads(l) for l in open(sys.argv[1]) if l.strip()]
keys = [("flood", "ARP requests sent by the flooder"),
        ("router_rx", "frames the router received on wire 0"),
        ("imissed", "frames the kernel dropped: af_packet ring full"),
        ("punt_arp", "ARP frames punted to the kernel (tap)"),
        ("copp_drop_arp", "ARP frames dropped by the CoPP meter"),
        ("inject", "kernel frames injected back (ARP replies)"),
        ("tap_cpu_pct", "% of the data lcore spent in tap syscalls"),
        ("stream_delivered", "of 1000 UDP datagrams forwarded ns1->ns2")]
by = {m: [r for r in rows if r["mode"] == m] for m in ("on", "off")}
print(f"{'per 1-s flood round (5 rounds)':48s} {'CoPP on: median [min..max]':>30s}   {'CoPP off: median [min..max]':>30s}")
for k, desc in keys:
    cells = []
    for m in ("on", "off"):
        v = [r[k] for r in by[m]]
        med = statistics.median(v)
        f = (lambda x: f"{x:.1f}") if k == "tap_cpu_pct" else (lambda x: f"{x:,.0f}")
        cells.append(f"{f(med)} [{f(min(v))}..{f(max(v))}]")
    print(f"{desc:48s} {cells[0]:>30s}   {cells[1]:>30s}")
on = by["on"]
print("CHECK on_punt_small", "yes" if statistics.median(r["punt_arp"] for r in on) < 1000 else "no")
m_on = statistics.median(r["stream_delivered"] for r in on)
m_off = statistics.median(r["stream_delivered"] for r in by["off"])
t_on = statistics.median(r["tap_cpu_pct"] for r in on)
t_off = statistics.median(r["tap_cpu_pct"] for r in by["off"])
# CoPP cannot help once the flood exceeds what the lcore can even receive
# (drops then happen in the kernel ring, before the meter), so the check is
# relative: with CoPP the stream does better and tap I/O costs less.
print("CHECK on_stream_ok", "yes" if m_on > m_off and t_on < t_off / 2 else "no")
print("JSON " + json.dumps({m: {k: statistics.median(r[k] for r in by[m]) for k, _ in keys} for m in by}))
