#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-3-Clause
# Chapter 25: build and run every example and the exercise solutions.
# To refresh the captured output:
#     ./run.sh 2>&1 | tee expected_output.txt
#
# All DPDK runs: --no-pci, --no-huge -m 128..256, a unique
# --file-prefix=ch25-*, bounded by timeout -s INT. Devices are virtual:
# event_sw0 (software eventdev), event_skeleton0, net_null0 and net_pcap0
# (pcap files generated here). Nothing touches eth0, no interfaces are
# created, and the trap removes runtime dirs and generated pcaps.
set -u
cd "$(dirname "$0")"

ENV_SH=${ENV_SH:-/tmp/claude-0/-home-user-ai-lab/fae9d2b5-bcbe-5be9-a4f0-08ae6c821ee6/scratchpad/dpdk-env.sh}
# shellcheck disable=SC1090
[ -f "$ENV_SH" ] && source "$ENV_SH"

PREFIXES="ch25-caps ch25-ev ch25-rel ch25-tim ch25-pipe ch25-stress ch25-t"
TMPD=$(mktemp -d /tmp/ch25.XXXXXX)
cleanup() {
	pkill -INT -f 'file-prefix=ch25-' 2>/dev/null
	for p in $PREFIXES; do
		rm -rf "/var/run/dpdk/$p" "/run/dpdk/$p"
		rm -f /dev/hugepages/"$p"map_* 2>/dev/null
	done
	rm -f in.pcap out_*.pcap
	rm -rf "$TMPD"
	return 0
}
trap cleanup EXIT INT TERM

make -s all || { echo "build failed"; exit 1; }

# run <secs> <binary> <args...>: print the command, run it bounded, strip ANSI
run() {
	local secs=$1 bin=$2; shift 2
	echo
	echo "\$ $bin $*"
	timeout -s INT -k 5 "$secs" stdbuf -oL "$bin" "$@" 2>&1 |
		sed 's/\x1b\[[0-9;]*m//g' | tr '\r' '\n' | tr -d '\b' | grep -v '^EAL: \(Detected\|Multi-process\|Selected IOVA\)'
	local rc=${PIPESTATUS[0]}
	[ "$rc" -ne 0 ] && [ "$rc" -ne 124 ] && echo "[exit status $rc]"
	[ "$rc" -eq 124 ] && echo "[stopped by SIGINT from timeout after ${secs}s]"
	return 0
}

EAL="--no-pci --no-huge"

echo "########## 1. event_caps: capability bits -> code consequences"
run 20 ./event_caps -l 0 $EAL -m 128 --file-prefix=ch25-caps \
	--vdev=event_sw0 --vdev=event_skeleton0 --vdev=net_null0

echo; echo "########## 2. event_sw_atomic: ATOMIC / ORDERED / PARALLEL, 5 runs each"
run 30 ./event_sw_atomic -l 0-2 $EAL -m 128 --file-prefix=ch25-ev --vdev=event_sw0

echo; echo "########## 3. solutions/missing_release (exercise 2): implicit, explicit, forgotten RELEASE"
for m in implicit release forget; do
	run 20 ./solutions/missing_release -l 0 $EAL -m 128 --file-prefix=ch25-rel \
		--vdev=event_sw0 -- $m
done

echo; echo "########## 4. event_timer_demo: timer adapters + dispatcher"
run 20 ./event_timer_demo -l 0-2 -S 2 $EAL -m 128 --file-prefix=ch25-tim --vdev=event_sw0

echo; echo "########## 5. event_pipeline: Rx adapter -> stages -> Tx adapter"
echo "\$ python3 -I mkpcap.py in.pcap 4096 8"
python3 -I mkpcap.py in.pcap 4096 8
PIPE="-l 0-3 -S 3 $EAL -m 256 --file-prefix=ch25-pipe --vdev=event_sw0"
pipe() {   # pipe <out-name> <app options...>
	local out=out_$1.pcap; shift
	rm -f "$out"
	echo; echo "---------- event_pipeline ${*:-(default: 2 ATOMIC stages)}"
	run 20 ./event_pipeline $PIPE --vdev=net_pcap0,rx_pcap=in.pcap,tx_pcap=$out -- "$@"
	echo "\$ python3 -I verify_order.py $out"
	python3 -I verify_order.py "$out"
}
pipe 2st
pipe 3ord --stages 3 --third ordered       # exercise 1 solution
pipe 3par --stages 3 --third parallel      # ... and what PARALLEL does instead
pipe vec --vector                          # event vector adapter
pipe rxvec --rx-vector                     # Rx adapter vectors (26.11.0 issue)
pipe nomap --no-map --duration 1500        # forgot to map adapter services

echo; echo "---------- stress: net_null at full speed, telemetry while running, stop with events in flight"
( timeout -s INT -k 5 20 stdbuf -oL ./event_pipeline -l 0-3 -S 3 $EAL -m 256 \
	--file-prefix=ch25-stress --vdev=event_sw0 --vdev=net_null0 -- \
	--work 5 --duration 2000 > "$TMPD/stress.log" 2>&1 ) &
BG=$!
sleep 1.2
for q in "/eventdev/queue_xstats,0,0" "/eventdev/port_xstats,0,0"; do
	echo "\$ echo $q | dpdk-telemetry.py -f ch25-stress"
	echo "$q" | timeout 10 python3 -I "$(command -v dpdk-telemetry.py)" -f ch25-stress 2>&1 | tail -1
done
wait $BG
echo "\$ ./event_pipeline -l 0-3 -S 3 $EAL -m 256 --file-prefix=ch25-stress --vdev=event_sw0 --vdev=net_null0 -- --work 5 --duration 2000"
grep -v '^EAL: \(Detected\|Multi-process\|Selected IOVA\)' "$TMPD/stress.log"

echo; echo "########## 6. dpdk-test-eventdev (prebuilt): order_queue"
run 30 dpdk-test-eventdev -l 0-3 -S 3 $EAL -m 256 --file-prefix=ch25-t --vdev=event_sw0 \
	-- --test=order_queue --plcores 1 --wlcores 2 --nb_flows 64 --nb_pkts 100000

echo; echo "########## 7. dpdk-test-eventdev perf_queue: 1 producer, 1 worker, event_sw on lcore 3"
# --nb_pkts 0 = produce forever; SIGINT after 6 s. Each run prints one
# sample per second; per run we take the median of samples 2..N (the
# first second includes the ramp-up).
perf_run() {   # perf_run <stlist> -> median Mpps of that run
	timeout -s INT -k 5 6 dpdk-test-eventdev -l 0-3 -S 3 $EAL -m 256 \
		--file-prefix=ch25-t --vdev=event_sw0 -- --test=perf_queue \
		--plcores 1 --wlcores 2 --stlist=$1 --nb_pkts 0 2>&1 |
		sed 's/\x1b\[[0-9;]*m//g' | tr '\r' '\n' | tr -d '\b' |
		awk '/mpps avg/ {n++; if (n > 1) print $1}' | sort -g |
		awk '{v[NR]=$1} END {if (NR == 0) print "NA"; else printf "%.3f\n", (NR%2) ? v[(NR+1)/2] : (v[NR/2]+v[NR/2+1])/2}'
}
echo "# 5 runs of 6 s per schedule type; per run: median of the 1 s samples 2..N"
echo "# shared 4-vCPU VM: other jobs steal CPU, so expect a wide spread"
for st in a o p; do
	vals=$(for k in 1 2 3 4 5; do perf_run $st; done | tr '\n' ' ')
	echo "stlist=$st runs: $vals" | awk '{for (i=3;i<=NF;i++) v[i-2]=$i; n=NF-2;
		for (i=1;i<=n;i++) for (j=i+1;j<=n;j++) if (v[j]+0 < v[i]+0) {t=v[i]; v[i]=v[j]; v[j]=t}
		printf "%s -> median %.3f (min %.3f .. max %.3f) Mpps\n", $0, v[3], v[1], v[5]}'
done
echo "# one more run with its full output (2.5M events, 1 producer, 1 worker):"
run 30 dpdk-test-eventdev -l 0-3 -S 3 $EAL -m 256 --file-prefix=ch25-t --vdev=event_sw0 \
	-- --test=perf_queue --plcores 1 --wlcores 2 --stlist=a --nb_pkts 2500000
echo
echo "done"
