#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-3-Clause
# Chapter 22: power_and_noise.sh - power modes of l3fwd-power, and a noisy neighbour.
#
#  1. busy poll vs --interrupt-only (examples/l3fwd-power) on a net_tap port:
#     CPU% of the polling thread, measured from /proc/<pid>/task/*/stat.
#  2. --pmd-mgmt=pause: the Rx-callback power manager (rte_power_pmd_mgmt.c).
#  3. --pmd-mgmt=monitor and --pmd-mgmt=scale: captured failures on this VM.
#  4. Noisy neighbour: testpmd io forwarding Mpps, quiet vs a busy loop
#     pinned to the forwarding CPU vs testpmd's own "noisy" forward mode.
#
# Usage: ./power_and_noise.sh    (root; creates/removes ch22tap0; ~70 s)
set -u
cd "$(dirname "$0")"
: "${DPDK_SRC:?source the DPDK env script first}"
E=$DPDK_SRC/build/examples
TMP=$(mktemp -d)
HOG=""
cleanup() {
	[ -n "$HOG" ] && kill "$HOG" 2>/dev/null
	pkill -INT -f 'file-prefix=ch22-pw' 2>/dev/null
	wait 2>/dev/null
	ip link del ch22tap0 2>/dev/null
	rm -rf "$TMP" /var/run/dpdk/ch22-pw* /var/run/dpdk/ch22-nz*
}
trap cleanup EXIT

# cpu_by_thread PID SECONDS: %CPU of every thread over a window, from the
# utime+stime clock ticks in /proc/PID/task/TID/stat (fields 14 and 15).
cpu_by_thread() {
	local pid=$1 secs=$2 hz
	hz=$(getconf CLK_TCK)
	for t in /proc/"$pid"/task/*; do
		echo "$(basename "$t") $(awk '{print $14 + $15}' "$t/stat") $(cat "$t/comm")"
	done > "$TMP/a"
	sleep "$secs"
	for t in /proc/"$pid"/task/*; do
		echo "$(basename "$t") $(awk '{print $14 + $15}' "$t/stat")"
	done > "$TMP/b"
	awk -v hz="$hz" -v s="$secs" 'NR==FNR {b[$1]=$2; next}
		($1 in b) {pc = 100 * (b[$1] - $2) / hz / s;
		 if (pc >= 0.5 || $3 ~ /main|worker|l3fwd/) printf "    %-16s %6.1f%% CPU\n", $3, pc}' \
		"$TMP/b" "$TMP/a"
}

# run_l3fwd NAME BINARY EXTRA-ARGS...: start on lcore 1, wait 2 s, measure 3 s
run_l3fwd() {
	local name=$1 bin=$2; shift 2
	echo "\$ $(basename "$bin") -l 1 --no-pci --no-huge -m 256 --vdev=net_tap0,iface=ch22tap0 -- -p 0x1 --config='(0,0,1)' $*"
	timeout -s INT -k 5 12 "$bin" -l 1 --no-pci --no-huge -m 256 \
		--file-prefix=ch22-pw-"$name" --vdev=net_tap0,iface=ch22tap0 -- \
		-p 0x1 --config='(0,0,1)' "$@" > "$TMP/$name.log" 2>&1 &
	local tp=$! pid=""
	sleep 2
	pid=$(pgrep -P "$tp" | head -1)
	if [ -z "$pid" ] || [ ! -d "/proc/$pid" ]; then
		echo "  (exited early) last lines of its log:"
		wait "$tp" 2>/dev/null
		grep -v '^EAL: \(Detected\|Multi\|Selected\)\|^TAP' "$TMP/$name.log" | tail -4 | sed 's/^/    /'
		return
	fi
	# a few probe frames so the interrupt mode has something to wake up for
	python3 -I tap_sender.py ch22tap0 --bursts 5 --per-burst 2 --period-ms 400 \
		--wait-s 2 > /dev/null 2>&1 &
	echo "  CPU over 3 s (5 bursts of 2 frames arrive meanwhile):"
	cpu_by_thread "$pid" 3
	kill -INT "$pid" 2>/dev/null
	wait 2>/dev/null
	grep -c "waked up from rx interrupt" "$TMP/$name.log" | sed 's/^/  log lines "waked up from rx interrupt": /'
}

echo "=== 1. busy poll vs interrupt-only (examples/l3fwd and l3fwd-power, net_tap) ==="
run_l3fwd busy "$E/dpdk-l3fwd" --parse-ptype
run_l3fwd intr "$E/dpdk-l3fwd-power" --interrupt-only --parse-ptype

echo
echo "=== 2. PMD power management: pause (rte_power_ethdev_pmgmt_queue_enable PAUSE) ==="
run_l3fwd pause "$E/dpdk-l3fwd-power" --pmd-mgmt=pause --max-empty-polls=64 \
	--pause-duration=100 --parse-ptype
grep -i "pause\|power" "$TMP/pause.log" | grep -v "^EAL" | head -3 | sed 's/^/  log: /'

echo
echo "=== 3. monitor and scale: what this VM cannot do ==="
for m in monitor scale; do
	run_l3fwd "$m" "$E/dpdk-l3fwd-power" --pmd-mgmt=$m --parse-ptype
done

echo
echo "=== 4. Noisy neighbour: testpmd io on net_null, forwarding lcore 1 (CPU 1) ==="
# tp_mpps: one 3 s run, prints the last Rx-pps of port 0 in Mpps
tp_mpps() {
	timeout -s INT -k 5 4 dpdk-testpmd -l 0-1 --no-pci --no-huge -m 256 \
		--file-prefix=ch22-nz --vdev=net_null0 --vdev=net_null1 -- \
		--total-num-mbufs=16384 --stats-period 1 "$@" > "$TMP/tp.log" 2>&1
	awk '/statistics for port 0/ {p=1} p && /Rx-pps:/ {v=$2; p=0} END {printf "%.2f\n", v/1e6}' "$TMP/tp.log"
}
med5() { sort -g | awk '{v[NR]=$1} END {printf "median %6.2f  min %6.2f  max %6.2f", v[3], v[1], v[5]}'; }

printf "  %-44s" "quiet:"
for r in 1 2 3 4 5; do tp_mpps; done | med5; echo " Mpps"

taskset -c 1 sh -c 'while :; do :; done' & HOG=$!
printf "  %-44s" "busy loop pinned to CPU 1 (taskset -c 1):"
for r in 1 2 3 4 5; do tp_mpps; done | med5; echo " Mpps"
kill "$HOG"; wait "$HOG" 2>/dev/null; HOG=""

printf "  %-44s" "--forward-mode=noisy, 64 MB, 16 rd+wr/pkt:"
for r in 1 2 3 4 5; do
	tp_mpps --forward-mode=noisy --noisy-lkup-memory=64 --noisy-lkup-num-reads-writes=16
done | med5; echo " Mpps"
