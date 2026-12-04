#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-3-Clause
# Chapter 22: loss_search.sh - the highest rate with ZERO loss (RFC 2544 style).
#
# "Throughput" in a benchmark report must mean: the highest offered rate at
# which the device under test (DUT) loses nothing, measured in trials of a
# fixed duration. You find it with a binary search on the offered rate.
#
# Generator and DUT: latency_hist (this folder). lcore 0 offers a paced,
# constant rate into a net_ring port; lcore 1 is the DUT, which spends
# --work 400 TSC cycles per packet (a stand-in for "routing") plus ~60 cycles
# of rx/free overhead, so it can sustain about 2.7e9 / (400 + 60) = ~5.9 Mpps
# when nothing interrupts it. A trial loses
# packets when the 1024-entry ring (our "Rx descriptor ring") overflows.
#
# Why not two testpmd processes? testpmd cannot pace in software: 'set
# txtimes' needs a NIC with send-on-timestamp, 'set port ... rate' needs a
# hardware rate limiter. A real lab uses a hardware-timed generator (TRex,
# pktgen-dpdk on a separate box, or a traffic tester).
#
# Each probe point: 5 trials of 1 s; the point passes only if ALL 5 trials
# meet the loss criterion (a median would hide the bad trial). Two searches:
#   NDR  no-drop rate: zero loss (the classic RFC 2544 "throughput")
#   PDR  partial-drop rate: loss <= 0.5% (what FD.io CSIT also publishes,
#        because on shared/virtual machines NDR is dominated by rare stalls)
set -u
cd "$(dirname "$0")"
WORK=${WORK:-400}
LO=${LO:-100000}           # known-good rate (pps)
HI=${HI:-12000000}         # known-bad rate (pps)
STEPS=${STEPS:-6}
TRIALS=${TRIALS:-5}
trap 'rm -rf /var/run/dpdk/ch22-ls' EXIT

trial() {   # $1 = rate -> prints "drops sent p99_us"
	timeout -s INT -k 5 15 ./latency_hist -l 0-1 --no-pci --no-huge -m 128 \
		--file-prefix=ch22-ls --vdev=net_ring0 -- --rate "$1" --seconds 1 \
		--work "$WORK" 2>/dev/null |
		sed -n 's/^RESULT .*sent=\([0-9]*\) rx=[0-9]* drops=\([0-9]*\) p99_us=\([0-9.]*\)/\2 \1 \3/p'
}

# search NAME MAX_LOSS_PPM LO HI: binary search; a probe passes when the
# WORST of the trials loses at most MAX_LOSS_PPM parts per million.
search() {
	local name=$1 ppm=$2 lo=$3 hi=$4 best=0 s t mid d sent p worst p99max list verdict
	echo
	echo "$name: pass = every trial loses <= $ppm ppm; $TRIALS trials x 1 s per probe; [$lo, $hi] pps"
	printf "%5s %12s  %-44s %10s  %s\n" probe "rate (pps)" "drops per trial" "p99 (us)" verdict
	for s in $(seq 1 "$STEPS"); do
		mid=$(( (lo + hi) / 2 )); list=""; worst=0; p99max=0
		for t in $(seq 1 "$TRIALS"); do
			read -r d sent p < <(trial "$mid")
			d=${d:-999999}; sent=${sent:-1}; p=${p:-0}
			list="$list $d"
			# loss in ppm of the offered packets (sent + dropped)
			lp=$(awk -v d="$d" -v s="$sent" 'BEGIN{printf "%d", 1e6 * d / (d + s)}')
			[ "$lp" -gt "$worst" ] && worst=$lp
			p99max=$(awk -v a="$p99max" -v b="$p" 'BEGIN{print (b>a)?b:a}')
		done
		if [ "$worst" -le "$ppm" ]; then verdict="PASS (worst $worst ppm) -> higher"; lo=$mid; best=$mid
		else verdict="FAIL (worst $worst ppm) -> lower"; hi=$mid; fi
		printf "%5s %12s  %-44s %10s  %s\n" "$s" "$mid" "$list" "$p99max" "$verdict"
	done
	echo "$name = $best pps ($(awk -v b="$best" 'BEGIN{printf "%.2f", b/1e6}') Mpps), interval now [$lo, $hi]"
}

echo "DUT: net_ring loopback, receiver spends $WORK TSC cycles per packet (~$(awk -v w="$WORK" 'BEGIN{printf "%.1f", 2.7e9/(w+60)/1e6}') Mpps if never interrupted)"
search "NDR (no-drop rate, RFC 2544 throughput)" 0 "$LO" "$HI"
search "PDR (partial-drop rate, loss <= 0.5%)" 5000 "$LO" "$HI"
