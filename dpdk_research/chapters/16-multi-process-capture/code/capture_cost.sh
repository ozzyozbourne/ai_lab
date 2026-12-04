#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-3-Clause
# capture_cost.sh - Chapter 16: what does packet capture cost the primary?
#
# One testpmd primary forwards (io mode, 1 forwarding lcore) packets replayed
# from a pcap file with infinite_rx. While it runs, dpdk-dumpcap attaches as a
# secondary several times with different filters and snap lengths. For each
# phase we take the primary's per-second Rx-pps samples while dumpcap is
# attached (5 samples, the ones at the edges of the phase are dropped) and
# print the median, min and max, plus dumpcap's final counters.
#
# Read the last two columns carefully. dumpcap always captures BOTH directions
# (RTE_PDUMP_FLAG_RXTX, app/dumpcap/main.c), so with --forward-mode=io every
# forwarded packet passes the pdump RX callback and the pdump TX callback.
# "seen" is what dumpcap reports as "received": pdump's accepted + filtered
# counters summed over RX and TX (app/dumpcap/main.c, report_packet_stats()).
# It counts packets the primary's callbacks examined (about 2x the packets
# forwarded), NOT packets dumpcap received: with a filter that matches
# nothing dumpcap receives zero. "dropped" is nombuf + ringfull: copies pdump
# made (or tried to make) but could not hand over to dumpcap.
#
# dumpcap writes to /dev/null here: a full-rate capture to a real file writes
# ~800 MB/s (we measured 2.4 GB in 3 s) and would fill the disk.
# Numbers come from a shared 4-vCPU VM with a software PMD: compare them with
# each other, not with a physical NIC.
#
# Usage: ./capture_cost.sh [csv_out]
set -u
cd "$(dirname "$0")"
ENV_SH=${ENV_SH:-/tmp/claude-0/-home-user-ai-lab/fae9d2b5-bcbe-5be9-a4f0-08ae6c821ee6/scratchpad/dpdk-env.sh}
# shellcheck disable=SC1090
[ -f "$ENV_SH" ] && source "$ENV_SH"
CSV=${1:-capture_cost.csv}
TMP=$(mktemp -d)
TP_PID=
cleanup() {
	[ -n "$TP_PID" ] && kill -INT "$TP_PID" 2>/dev/null
	wait 2>/dev/null
	pkill -INT -f '^[^ ]*dpdk-dumpcap --file-prefix=ch16-cc' 2>/dev/null
	for p in ch16-cc-small ch16-cc-big; do
		rm -rf "/run/dpdk/$p" /dev/hugepages/"$p"map_*
	done
	rm -rf "$TMP"
}
trap cleanup EXIT INT TERM

python3 -I mkpcap.py "$TMP/small.pcap" 64 60   >/dev/null
python3 -I mkpcap.py "$TMP/big.pcap"   64 1514 >/dev/null

# stats <first_sample> <last_sample> <file>: median/min/max Mpps of the
# Rx-pps samples [first, last] (1-based) printed by testpmd
stats() {
	sed 's/\x1b\[[0-9;]*m//g' "$3" | awk '/Rx-pps:/ {print $2}' |
		sed -n "$1,$2p" | python3 -I -c '
import sys, statistics as st
v = [int(x) / 1e6 for x in sys.stdin.read().split()]
v = v[:5] if len(v) > 5 else v
print("%.2f %.2f %.2f %d" % (st.median(v), min(v), max(v), len(v)) if v else "nan nan nan 0")'
}

nsamples() { sed 's/\x1b\[[0-9;]*m//g' "$1" | grep -c 'Rx-pps:'; }

# phase <label> <out> <dumpcap args or "-">: run one measurement phase
phase() {
	local label=$1 out=$2; shift 2
	local n0 n1 res drops="-" recv="-"
	n0=$(nsamples "$out")
	if [ "$1" = "-" ]; then
		sleep 8
	else
		timeout -k 3 15 dpdk-dumpcap --file-prefix="$PREFIX" --lcore=2 -q -i 0 \
			-w /dev/null -a duration:7 "$@" > "$TMP/dc.txt" 2>&1
		# "Packets received/dropped on interface 'net_pcap0': R/D (pct)"
		recv=$(sed -n "s|.*': \([0-9]*\)/\([0-9]*\).*|\1|p" "$TMP/dc.txt")
		drops=$(sed -n "s|.*': \([0-9]*\)/\([0-9]*\).*|\2|p" "$TMP/dc.txt")
	fi
	n1=$(nsamples "$out")
	# skip the first two samples (attach) and the last one (detach)
	res=$(stats $((n0 + 3)) $((n1 - 1)) "$out")
	set -- $res
	printf '%-34s %8s %8s %8s %3s %12s %10s\n' "$label" "$1" "$2" "$3" "$4" "$recv" "$drops"
	echo "$FRAME,\"$label\",$1,$2,$3,$4,$recv,$drops" >> "$CSV"
}

start_primary() {   # start_primary <prefix> <pcap>
	PREFIX=$1
	timeout -s INT -k 5 90 stdbuf -oL dpdk-testpmd -l 0-1 --no-pci -m 64 \
		--file-prefix="$PREFIX" --vdev="net_pcap0,rx_pcap=$2,infinite_rx=1" -- \
		--total-num-mbufs=8192 --stats-period 1 --forward-mode=io \
		> "$TMP/$PREFIX.txt" 2>&1 &
	TP_PID=$!
	sleep 4
}
stop_primary() {
	kill -INT "$TP_PID" 2>/dev/null
	wait "$TP_PID" 2>/dev/null
	TP_PID=
	rm -rf "/run/dpdk/$PREFIX" /dev/hugepages/"$PREFIX"map_*
}

echo "frame,phase,median_mpps,min_mpps,max_mpps,samples,pdump_seen_rx_tx,pdump_dropped" > "$CSV"
hdr() {
	printf '%-34s %8s %8s %8s %3s %12s %10s\n' "phase (dumpcap filter/snaplen)" \
		"median" "min" "max" "n" "seen by" "dropped"
	printf '%-34s %8s %8s %8s %3s %12s %10s\n' "" "Mpps" "Mpps" "Mpps" "" "pdump cbs*" "by pdump"
}

echo "== A. 60-byte frames: testpmd io, 1 forwarding lcore, dumpcap on lcore 2 =="
FRAME=60
hdr
start_primary ch16-cc-small "$TMP/small.pcap"
O="$TMP/ch16-cc-small.txt"
phase "no capture (baseline)"            "$O" -
phase "filter matches 0%, -s 64"         "$O" -f 'udp src port 9999' -s 64
phase "filter matches 12.5%, -s 64"      "$O" -f 'udp src port 1003' -s 64
phase "filter matches 100%, -s 64"       "$O" -f 'udp' -s 64
phase "no filter (all), -s 64"           "$O" -s 64
phase "no capture again (detached)"      "$O" -
stop_primary

echo
echo "== B. 1514-byte frames: the snap length matters for big packets =="
FRAME=1514
hdr
start_primary ch16-cc-big "$TMP/big.pcap"
O="$TMP/ch16-cc-big.txt"
phase "no capture (baseline)"            "$O" -
phase "filter matches 12.5%, -s 64"      "$O" -f 'udp src port 1003' -s 64
phase "filter matches 100%, -s 64"       "$O" -f 'udp' -s 64
phase "filter matches 100%, -s 1514"     "$O" -f 'udp' -s 1514
stop_primary
echo
echo "* seen by pdump callbacks = accepted + filtered, RX + TX (dumpcap prints it"
echo "  as \"received\"). Each forwarded packet is seen twice: once on RX, once on TX."
echo "(wrote $CSV)"
