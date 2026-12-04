#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-3-Clause
# Chapter 22: build and run every example. To refresh the captured output:
#     ./run.sh 2>&1 | tee expected_output.txt        (about 9 minutes)
#
# All DPDK runs use --no-pci, a unique --file-prefix=ch22-*, timeout -s INT
# and --no-huge, except the prefetch runs that show hugepages (-m 128).
# Creates (and removes) tap interfaces ch22tap0/ch22tap1 and a busy loop
# pinned to CPU 1 for the noisy-neighbour runs. Needs root.
#
# These are numbers from a shared 4-vCPU KVM guest with software PMDs: they
# show mechanisms and ratios, not what a real NIC on bare metal does.
set -u
cd "$(dirname "$0")"

# Requirements (see README.md): pkg-config must find libdpdk
# (PKG_CONFIG_PATH), dpdk-testpmd must be on PATH, and DPDK_SRC must point
# at a DPDK 26.11 tree whose build/examples holds dpdk-l3fwd and
# dpdk-l3fwd-power (power_and_noise.sh). If you keep those settings in a
# script, pass it as ENV_SH=/path/to/env.sh ./run.sh and it is sourced here.
if [ -n "${ENV_SH:-}" ]; then
	# shellcheck disable=SC1090
	source "$ENV_SH" || { echo "cannot source ENV_SH=$ENV_SH"; exit 1; }
fi
missing=""
pkg-config --exists libdpdk 2>/dev/null || missing="$missing pkg-config:libdpdk(PKG_CONFIG_PATH)"
command -v dpdk-testpmd > /dev/null || missing="$missing dpdk-testpmd(PATH)"
[ -x "${DPDK_SRC:-/nonexistent}/build/examples/dpdk-l3fwd-power" ] || missing="$missing DPDK_SRC(build/examples/dpdk-l3fwd-power)"
if [ -n "$missing" ]; then
	echo "run.sh: missing:$missing"
	echo "  set PKG_CONFIG_PATH, PATH and DPDK_SRC (or ENV_SH=<script that sets them>)"
	exit 1
fi

HOG=""
cleanup() {
	[ -n "$HOG" ] && kill "$HOG" 2>/dev/null
	pkill -INT -f 'file-prefix=ch22-' 2>/dev/null
	wait 2>/dev/null
	ip link del ch22tap0 2>/dev/null
	ip link del ch22tap1 2>/dev/null
	rm -rf /var/run/dpdk/ch22-* /run/dpdk/ch22-*
	rm -f /dev/hugepages/ch22-*map_* 2>/dev/null
}
trap cleanup EXIT INT TERM

make -s all || { echo "build failed"; exit 1; }

# run <bin> <args...>: echo the command, run it bounded, strip ANSI colours
# and the EAL start-up banner (identical for every run)
run() {
	local bin=$1; shift
	echo "\$ ./$bin $*"
	timeout -s INT -k 5 60 stdbuf -oL "./$bin" "$@" 2>&1 \
		| sed 's/\x1b\[[0-9;]*m//g' \
		| grep -v '^EAL: \(Detected\|Selected\|Multi-process\)\|^TAP: '
	local rc=${PIPESTATUS[0]}
	[ "$rc" -ne 0 ] && echo "[exit status $rc]"
	return 0
}
hog_on()  { taskset -c 1 sh -c 'while :; do :; done' & HOG=$!; }
hog_off() { kill "$HOG" 2>/dev/null; wait "$HOG" 2>/dev/null; HOG=""; }

echo "=== 0. Machine ==="
lscpu | grep -E '^(Model name|CPU\(s\)|L1d|L2|L3|Hypervisor vendor)' | sed 's/  */ /g'
echo

echo "=== 1. Struct layout (gdb ptype /o; pahole is not installed) ==="
echo "\$ make ptype"
make -s ptype
echo
run layout_lab -l 0 --no-pci --no-huge -m 512 --file-prefix=ch22-lay
echo

echo "=== 2. Prefetch distance: 4 KB pages vs 2 MB hugepages, interleaved ==="
# The two page sizes run in alternation (4K, 2M, 2M, 4K) so that a slow
# phase of the shared VM does not land on only one of them. All four runs
# are kept and summarised at the end; the tables of the first pair are the
# ones plotted in index.html.
PF4K="-l 0 --no-pci --no-huge -m 256 --file-prefix=ch22-pf -- --mb 64"
PF2M="-l 0 --no-pci -m 128 --file-prefix=ch22-pf2 -- --mb 64"
pf_n=0
pf_run() {   # pf_run <label> <args...>: run, keep a copy for the summary
	local label=$1; shift
	pf_n=$((pf_n + 1))
	run prefetch_lab "$@" | tee "/tmp/ch22_pf.$$.$pf_n.$label"
	echo
}
# shellcheck disable=SC2086
pf_run 4K $PF4K
# shellcheck disable=SC2086
pf_run 2M $PF2M
# shellcheck disable=SC2086
pf_run 2M $PF2M
# shellcheck disable=SC2086
pf_run 4K $PF4K
echo "Summary of the 4 runs (cycles/elem, median of 5 within each run):"
printf "  %-4s %-6s %16s %14s %10s %10s\n" run pages "d=0 [min-max]" "best d" "d=4096" "d=16384"
for f in /tmp/ch22_pf.$$.*; do
	awk -v n="${f##*.$$.}" '
	/^ +[0-9]+ +[0-9.]+ +[0-9.]+ +[0-9.]+ +[0-9.]+x/ {
		if ($1 == 0) d0 = sprintf("%.1f [%.1f-%.1f]", $2, $3, $4)
		if ($1 == 4096) d4 = $2
		if ($1 == 16384) d16 = $2
	}
	/^best distance/ { sub(":", "", $3); best = sprintf("%.1f (d=%s)", $4, $3) }
	END { split(n, a, "."); printf "  %-4s %-6s %16s %14s %10s %10s\n", a[1], a[2], d0, best, d4, d16 }' "$f"
done
rm -f /tmp/ch22_pf.$$.*
echo

echo "=== 3. Branch hints, application SIMD and rte_memcpy ==="
run branch_simd_lab -l 0 --no-pci --no-huge -m 64 --file-prefix=ch22-simd
echo
run branch_simd_lab -l 0 --no-pci --no-huge -m 64 --file-prefix=ch22-simd --force-max-simd-bitwidth=512 -- --part B
echo
run branch_simd_lab -l 0 --no-pci --no-huge -m 64 --file-prefix=ch22-simd --force-max-simd-bitwidth=128 -- --part B
echo

echo "=== 4. Burst size with testpmd --record-core-cycles (+ chapter 8 data) ==="
echo "\$ ./burst_sweep.sh"
./burst_sweep.sh 3 5
echo

echo "=== 5. Rx interrupts on net_tap (sender: tap_sender.py) ==="
rx_case() {   # rx_case "<sender args>" <rx_intr args...>
	local sargs=$1; shift
	# shellcheck disable=SC2086
	python3 -I tap_sender.py ch22tap1 $sargs > /tmp/ch22_sender.$$ 2>&1 &
	run rx_intr -l 0 --no-pci --no-huge -m 128 --file-prefix=ch22-intr \
		--vdev=net_tap0,iface=ch22tap1 -- --seconds 4 "$@"
	wait
	cat /tmp/ch22_sender.$$; rm -f /tmp/ch22_sender.$$
	echo
}
rx_case "" --busy
rx_case ""
echo "--- widen the race window on purpose: 30 ms gap before arming, a packet every 20 ms"
rx_case "--bursts 100 --period-ms 20 --per-burst 1" --gap-us 30000
rx_case "--bursts 100 --period-ms 20 --per-burst 1" --gap-us 30000 --no-repoll

echo "=== 6. Power API probe ==="
run power_probe -l 0-1 --no-pci --no-huge -m 128 --file-prefix=ch22-pp --vdev=net_ring0
echo

echo "=== 7. l3fwd-power modes and the noisy neighbour ==="
echo "\$ ./power_and_noise.sh"
./power_and_noise.sh
echo

echo "=== 8. Latency percentiles: quiet, then with a busy loop on the receiver's CPU ==="
for rate in 200000 1000000; do
	run latency_hist -l 0-1 --no-pci --no-huge -m 128 --file-prefix=ch22-lat --vdev=net_ring0 -- --rate $rate --hist
	echo
	echo "\$ taskset -c 1 sh -c 'while :; do :; done' &     # the noisy neighbour"
	hog_on
	run latency_hist -l 0-1 --no-pci --no-huge -m 128 --file-prefix=ch22-lat --vdev=net_ring0 -- --rate $rate --hist
	hog_off
	echo
done
hog_on
echo "--- find the noise source: isolation_check.sh while latency_hist runs (hog still on)"
timeout -s INT -k 5 20 ./latency_hist -l 0-1 --no-pci --no-huge -m 128 --file-prefix=ch22-lat2 \
	--vdev=net_ring0 -- --rate 200000 --seconds 6 > /dev/null 2>&1 &
TL=$!
sleep 1
LPID=$(pgrep -P "$TL" | head -1)
echo "\$ ./isolation_check.sh $LPID 3"
./isolation_check.sh "$LPID" 3
wait "$TL" 2>/dev/null
hog_off
echo

echo "=== 9. Zero-loss throughput search ==="
echo "\$ ./loss_search.sh"
./loss_search.sh
echo

echo "=== 10. gdb sampling profiler on testpmd ==="
echo "\$ ./pmp_profile.sh 20 0.1"
./pmp_profile.sh 20 0.1
echo

echo "=== 11. Exercise 1 solution: mini_l2fwd with prefetch (net_ring pair) ==="
run mini_l2fwd_prefetch -l 0 --no-pci --no-huge -m 128 --file-prefix=ch22-ex1 \
	--vdev=net_ring0 --vdev=net_ring1 -- --inject 2000 --seconds 1 --prefetch 1
echo
echo "5 runs each, alternating, 1 s each; Mpps = port 0 rx in the final line:"
for pf in 0 1; do : > /tmp/ch22_ex1_$pf.$$; done
for r in 1 2 3 4 5; do
	for pf in 0 1; do
		timeout -s INT -k 5 20 ./mini_l2fwd_prefetch -l 0 --no-pci --no-huge -m 128 \
			--file-prefix=ch22-ex1 --vdev=net_ring0 --vdev=net_ring1 -- \
			--inject 2000 --seconds 1 --prefetch $pf 2>/dev/null |
			awk '/^final +port 0/ {sub("rx=", "", $4); printf "%.2f\n", $4 / 1e6}' >> /tmp/ch22_ex1_$pf.$$
	done
done
for pf in 0 1; do
	printf "  --prefetch %s: runs %s -> " "$pf" "$(tr '\n' ' ' < /tmp/ch22_ex1_$pf.$$)"
	sort -g /tmp/ch22_ex1_$pf.$$ | awk '{v[NR]=$1} END {printf "median %.2f Mpps (min %.2f, max %.2f)\n", v[3], v[1], v[5]}'
	rm -f /tmp/ch22_ex1_$pf.$$
done
echo
echo "done"
