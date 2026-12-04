#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-3-Clause
# Chapter 29: rates_demo.sh - mon_app with a seeded mbuf leak, watched by
# rates.py (telemetry deltas + runbook rules) and by the shipped
# dpdk-telemetry-exporter.py (the metric names alerts.yaml uses).
set -u
cd "$(dirname "$0")"
PFX=ch29-mon
T=$(mktemp -d)
cleanup() {
	[ -n "${EXP:-}" ] && kill "$EXP" 2>/dev/null
	[ -n "${APP:-}" ] && kill -INT "$APP" 2>/dev/null
	wait 2>/dev/null
	rm -rf "$T" /run/dpdk/$PFX
}
trap cleanup EXIT INT TERM

# 300 000 minimum-size frames for net_pcap to read
python3 -I - "$T/big.pcap" <<'PY'
import struct, sys
fr = bytes.fromhex("020000000001020000000002") + b"\x08\x00" + bytes(46)
with open(sys.argv[1], "wb") as f:
    f.write(struct.pack("<IHHiIII", 0xA1B2C3D4, 2, 4, 0, 0, 65535, 1))
    f.write((struct.pack("<IIII", 0, 0, len(fr), len(fr)) + fr) * 300000)
PY
echo "\$ ./mon_app -l 0 --no-pci --no-huge -m 128 --file-prefix=$PFX --vdev=net_pcap0,rx_pcap=big.pcap,tx_pcap=/dev/null -- --leak 32 --seconds 9 &"
timeout -s INT -k 5 20 ./mon_app -l 0 --no-pci --no-huge -m 128 --file-prefix=$PFX \
	--vdev=net_pcap0,rx_pcap="$T/big.pcap",tx_pcap=/dev/null -- --leak 32 --seconds 9 > "$T/app.log" 2>&1 &
APP=$!
for _ in $(seq 50); do [ -S /run/dpdk/$PFX/dpdk_telemetry.v2 ] && break; sleep 0.05; done
echo "\$ python3 -I rates.py $PFX 6 1"
python3 -I rates.py $PFX 6 1

echo
echo "\$ dpdk-telemetry-exporter.py -o openmetrics://127.0.0.1:29290 -p \$DPDK_PREFIX/share/dpdk/telemetry-endpoints -s /run/dpdk/$PFX/dpdk_telemetry.v2 &   # then one scrape"
dpdk-telemetry-exporter.py -o openmetrics://127.0.0.1:29290 -p "$DPDK_PREFIX/share/dpdk/telemetry-endpoints" -s /run/dpdk/$PFX/dpdk_telemetry.v2 > "$T/exp.log" 2>&1 &
EXP=$!
sleep 1
python3 -I -c 'import urllib.request; print(urllib.request.urlopen("http://127.0.0.1:29290/", timeout=5).read().decode())' 2>&1 \
	| grep -E '^dpdk_(counters_rx_(packets|nombuf|missed)|counters_tx_errors|cpu_busy_cycles|cpu_total_cycles|memory_used)' \
	| sed 's/^/    /'
kill "$EXP" 2>/dev/null; EXP=
wait "$APP" 2>/dev/null; APP=
grep '^mon_app' "$T/app.log"
