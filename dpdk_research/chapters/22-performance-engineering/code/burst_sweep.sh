#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-3-Clause
# Chapter 22: burst_sweep.sh - what does a burst buy? Measured with testpmd.
#
# testpmd io-forwards between two net_null ports on one forwarding lcore
# with --burst B and --record-core-cycles. At exit it prints
#     CPU cycles/packet=X (busy cycles=... / total io packets=...)
# i.e. only the cycles spent in iterations that moved packets, divided by the
# packets moved. We take the median of 5 runs per burst size, then print
# chapter 8's own C sweep (burst_sweep.c, its expected_output.txt) next to it.
#
# Usage: ./burst_sweep.sh [seconds-per-run (default 3)] [runs (default 5)]
set -u
cd "$(dirname "$0")"
SECS=${1:-3}
RUNS=${2:-5}
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"; rm -rf /var/run/dpdk/ch22-bs*' EXIT

TESTPMD=$(command -v dpdk-testpmd) || { echo "dpdk-testpmd not on PATH"; exit 1; }

median_min_max() {   # reads numbers on stdin, prints "median min max"
	sort -g | awk '{v[NR]=$1} END {
		m = (NR % 2) ? v[(NR+1)/2] : (v[NR/2] + v[NR/2+1]) / 2;
		printf "%.2f %.2f %.2f", m, v[1], v[NR] }'
}

echo "testpmd io forwarding, net_null0 <-> net_null1, 1 forwarding lcore, ${SECS}s x ${RUNS} runs per burst"
printf "%6s %12s %8s %8s %14s\n" burst "cyc/pkt med" min max "Mpps/core*"
for b in 1 4 8 16 32 64 128; do
	: > "$TMP/b$b"
	for r in $(seq 1 "$RUNS"); do
		timeout -s INT -k 5 "$SECS" "$TESTPMD" -l 0-1 --no-pci --no-huge -m 256 \
			--file-prefix=ch22-bs$b --vdev=net_null0 --vdev=net_null1 -- \
			--burst=$b --total-num-mbufs=16384 --stats-period 1 \
			--record-core-cycles > "$TMP/log" 2>&1
		sed -n 's/.*CPU cycles\/packet=\([0-9.]*\).*/\1/p' "$TMP/log" >> "$TMP/b$b"
	done
	read -r med mn mx < <(median_min_max < "$TMP/b$b")
	mhz=$(sed -n 's/.* at \([0-9]*\) MHz Clock.*/\1/p' "$TMP/log")
	printf "%6s %12s %8s %8s %14.1f\n" "$b" "$med" "$mn" "$mx" \
		"$(awk -v m="$mhz" -v c="$med" 'BEGIN{print m/c}')"
	echo "$b $med" >> "$TMP/testpmd.csv"
done
echo "* Mpps/core = clock MHz / (cycles per packet): what one fully busy core could do."
echo "  testpmd divides busy cycles by RECEIVED packets in io mode: one packet = one rx + one tx."

# one extra run at burst 32 with --record-burst-stats: how full are the bursts?
timeout -s INT -k 5 "$SECS" "$TESTPMD" -l 0-1 --no-pci --no-huge -m 256 \
	--file-prefix=ch22-bs32 --vdev=net_null0 --vdev=net_null1 -- \
	--burst=32 --total-num-mbufs=16384 --stats-period 1 --record-burst-stats \
	> "$TMP/log" 2>&1
echo
echo "--record-burst-stats at burst 32 (last forward statistics block):"
grep -E "Forward statistics for port|RX-bursts|TX-bursts" "$TMP/log" | tail -6 | sed "s/ *-* *Forward statistics for/ /; s/ *-*$//"

# chapter 8's own C sweep (rte_rdtsc_precise around rx+tx on one net_null port)
CH8=../../08-ethdev-first-port/code/expected_output.txt
if [ -f "$CH8" ]; then
	echo
	echo "Side by side with chapter 8's burst_sweep.c (cycles per packet, median of 5;"
	echo "read from 08-ethdev-first-port/code/expected_output.txt, so it follows that file):"
	printf "%6s %18s %22s\n" burst "ch8 burst_sweep.c" "ch22 testpmd io"
	sed -n 's/^CSV \([0-9]*\),\([0-9.]*\)$/\1 \2/p' "$CH8" | while read -r b c; do
		t=$(awk -v b="$b" '$1==b {print $2}' "$TMP/testpmd.csv")
		printf "%6s %18s %22s\n" "$b" "$c" "${t:--}"
	done
fi
