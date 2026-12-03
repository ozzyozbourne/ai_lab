#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-3-Clause
# Chapter 22: pmp_profile.sh - a "poor man's profiler" built from gdb.
#
# No perf and no PMU here, but gdb can attach to a running process and print
# every thread's stack. Do that N times and count which functions appear:
#   - "self" = the function at the top of the stack (where the CPU was)
#   - "total" = the function anywhere on the stack (it or its callees)
# The folded lines at the end ("a;b;c count") are the input format of
# flamegraph.pl / speedscope, if you copy them to a machine that has them.
#
# Target: testpmd io-forwarding between two net_null ports; we profile its
# forwarding lcore (thread name dpdk-worker1). Each attach stops the whole
# process for some milliseconds: this is a sampling profiler with a big
# probe effect, fine for "where is the time", useless for exact cycle counts.
#
# Usage: ./pmp_profile.sh [samples (default 20)] [interval s (default 0.1)]
set -u
cd "$(dirname "$0")"
N=${1:-20}
GAP=${2:-0.1}
TMP=$(mktemp -d)
cleanup() {
	[ -n "${TP:-}" ] && kill -INT "$TP" 2>/dev/null
	wait 2>/dev/null
	rm -rf "$TMP" /var/run/dpdk/ch22-pmp
}
trap cleanup EXIT

timeout -s INT -k 5 40 dpdk-testpmd -l 0-1 --no-pci --no-huge -m 256 \
	--file-prefix=ch22-pmp --vdev=net_null0 --vdev=net_null1 -- \
	--total-num-mbufs=8192 --stats-period 1 > "$TMP/testpmd.log" 2>&1 &
TP=$!
# wait until forwarding has started, then find the real testpmd pid
for _ in $(seq 1 50); do
	grep -q "Port statistics" "$TMP/testpmd.log" && break
	sleep 0.1
done
PID=$(pgrep -P "$TP" -f dpdk-testpmd | head -1)
[ -z "$PID" ] && { echo "testpmd did not start"; cat "$TMP/testpmd.log"; exit 1; }
echo "testpmd pid $PID, threads:"
ps -L -o tid=,psr=,comm= -p "$PID" | awk '{printf "  tid %-8s cpu %-3s %s\n", $1, $2, $3}'

t0=$(date +%s.%N)
for i in $(seq 1 "$N"); do
	gdb -p "$PID" -batch -nx -ex "set pagination off" \
	    -ex "thread apply all bt" > "$TMP/s$i.txt" 2>/dev/null
	sleep "$GAP"
done
t1=$(date +%s.%N)
echo "took $N samples in $(awk -v a="$t0" -v b="$t1" 'BEGIN{printf "%.1f", b-a}') s"

# Keep only the forwarding thread's frames: from its "Thread ... dpdk-worker1"
# header to the next blank line. Turn each sample into one ";"-joined stack
# (outermost first), e.g. start_thread;...;pkt_burst_io_forward;eth_null_rx
for i in $(seq 1 "$N"); do
	awk '/^Thread .*"dpdk-worker1"/ {on=1; next} on && /^$/ {on=0}
	     on && /^#[0-9]+ / {
		f = $0; sub(/^#[0-9]+ +/, "", f); sub(/^0x[0-9a-f]+ in /, "", f)
		sub(/ .*/, "", f); fr[n++] = f }
	     END { s = ""; for (k = n - 1; k >= 0; k--) s = s (s == "" ? "" : ";") fr[k]; print s }' \
	    "$TMP/s$i.txt"
done | grep -v '^$' > "$TMP/stacks"

TOTAL=$(wc -l < "$TMP/stacks")
echo
echo "flat profile of dpdk-worker1 ($TOTAL samples)"
printf "  %6s %6s  %s\n" "self%" "total%" function
awk -F';' -v T="$TOTAL" '
	{ self[$NF]++; delete seen; for (i = 1; i <= NF; i++) if (!seen[$i]++) tot[$i]++ }
	END { for (f in tot) printf "  %5.0f%% %5.0f%%  %s\n", 100*self[f]/T, 100*tot[f]/T, f }' \
	"$TMP/stacks" | sort -k2 -gr -k1 -gr | head -12

echo
echo "folded stacks (flamegraph.pl input: 'frames count'):"
sort "$TMP/stacks" | uniq -c | sort -nr | awk '{c=$1; $1=""; sub(/^ /, ""); print "  " $0 " " c}'
