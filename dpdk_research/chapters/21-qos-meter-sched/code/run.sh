#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-3-Clause
# Chapter 21: build and run every example, the prebuilt dpdk-qos_meter and
# dpdk-qos_sched samples, the exercise solutions and the band 3 project.
#
# To refresh the captured output:
#     ./run.sh 2>&1 | tee expected_output.txt
#
# All chapter programs: --no-pci --no-huge, -m <= 256, unique
# --file-prefix=ch21-*, timeout -s INT. Built binaries are removed on exit
# unless KEEP_BIN=1 is set. Interfaces created: ch21tap0/1/3
# (net_tap removes them when the port closes; the trap deletes leftovers).
set -u
cd "$(dirname "$0")"

ENV_SH=${ENV_SH:-/tmp/claude-0/-home-user-ai-lab/fae9d2b5-bcbe-5be9-a4f0-08ae6c821ee6/scratchpad/dpdk-env.sh}
# shellcheck disable=SC1090
[ -f "$ENV_SH" ] && source "$ENV_SH"
: "${DPDK_SRC:?DPDK_SRC must point to the DPDK 26.11 source tree}"
E=$DPDK_SRC/build/examples

PREFIXES="ch21-meter ch21-pol ch21-sched ch21-red ch21-qos ch21-qm ch21-qs ch21-wred"
cleanup() {
	jobs -p | xargs -r kill -INT 2>/dev/null
	sleep 0.5
	for p in $PREFIXES; do
		rm -rf "/var/run/dpdk/$p" "/run/dpdk/$p"
		rm -f /dev/hugepages/"$p"map_* 2>/dev/null
	done
	for i in ch21tap0 ch21tap1 ch21tap3; do ip link del "$i" 2>/dev/null; done
	rm -f traffic.pcap policed.pcap qm.log qs.log profile.cfg
	# do not leave ~10 MB of static binaries in the source tree
	# (set KEEP_BIN=1 to keep them for experiments)
	if [ -z "${KEEP_BIN:-}" ]; then
		make -s clean >/dev/null 2>&1
		make -s -C band3_project clean >/dev/null 2>&1
	fi
}
trap cleanup EXIT INT TERM

make -s all || { echo "build failed"; exit 1; }

# run <bin> <args...>: echo the command, run it bounded, strip ANSI colour
# codes and the EAL start-up lines (identical for every run)
run() {
	local bin=$1; shift
	echo
	echo "\$ ${bin/#$E/\$E} $*"
	timeout -s INT -k 5 20 stdbuf -oL "$bin" "$@" 2>&1 \
		| sed 's/\x1b\[[0-9;]*m//g' \
		| grep -v '^EAL: \(Detected\|Selected\|Multi-process\)'
	local rc=${PIPESTATUS[0]}
	[ "$rc" -ne 0 ] && echo "[exit status $rc]"
	return 0
}

echo "=== 1. meter_demo: srTCM, trTCM and RFC 4115 with synthetic time ==="
run ./meter_demo -l 0 --no-pci --no-huge -m 64 --file-prefix=ch21-meter

echo
echo "=== 2. policer: per-flow trTCM + policy table on a pcap trace ==="
python3 -I gen_traffic.py traffic.pcap
run ./policer -l 0 --no-pci --no-huge -m 128 --file-prefix=ch21-pol \
	--vdev=net_pcap0,rx_pcap=traffic.pcap,tx_pcap=policed.pcap
python3 -I pcap_dscp.py policed.pcap

echo
echo "=== 3. sched_mini: rte_sched port/subport/pipe/TC/queue ==="
run ./sched_mini -l 0 --no-pci --no-huge -m 256 --file-prefix=ch21-sched

echo
echo "=== 4. red_curve: RED drop curve, EWMA, PIE ==="
run ./red_curve -l 0 --no-pci --no-huge -m 64 --file-prefix=ch21-red

echo
echo "=== 5. qos_caps: rte_mtr and rte_tm on virtual ports ==="
run ./qos_caps -l 0 --no-pci --no-huge -m 128 --file-prefix=ch21-qos \
	--vdev=net_null0 --vdev=net_tap0,iface=ch21tap3

echo
echo "=== 6a. prebuilt dpdk-qos_meter on net_ring: the Rx offload check ==="
run "$E/dpdk-qos_meter" -l 1 --no-pci --no-huge -m 256 --file-prefix=ch21-qm \
	--vdev=net_ring0 --vdev=net_ring1 -- -p 0x3

echo
echo "=== 6b. prebuilt dpdk-qos_meter on two net_tap ports (srTCM colour-blind, CIR 46 MB/s) ==="
echo "\$ \$E/dpdk-qos_meter -l 1 --no-pci --no-huge -m 256 --file-prefix=ch21-qm \\"
echo "    --vdev=net_tap0,iface=ch21tap0 --vdev=net_tap1,iface=ch21tap1 -- -p 0x3 &"
timeout -s INT -k 5 20 stdbuf -oL "$E/dpdk-qos_meter" -l 1 --no-pci --no-huge -m 256 \
	--file-prefix=ch21-qm --vdev=net_tap0,iface=ch21tap0 \
	--vdev=net_tap1,iface=ch21tap1 -- -p 0x3 > qm.log 2>&1 &
QM=$!
for i in $(seq 50); do ip link show ch21tap1 >/dev/null 2>&1 && break; sleep 0.1; done
sleep 1
for rate in 23 46 92 184; do
	echo "\$ python3 -I qm_inject.py ch21tap0 ch21tap1 20000 $rate"
	python3 -I qm_inject.py ch21tap0 ch21tap1 20000 "$rate"
done
kill -INT $QM; wait $QM 2>/dev/null
grep -v '^EAL: \(Detected\|Selected\|Multi-process\)' qm.log

echo
echo "=== 6c. prebuilt dpdk-qos_sched on two net_null ports (profile.cfg, 4096 pipes) ==="
cp "$DPDK_SRC/examples/qos_sched/profile.cfg" .
echo "\$ \$E/dpdk-qos_sched -l 1-3 --no-pci --no-huge -m 256 --file-prefix=ch21-qs \\"
echo "    --vdev=net_null0 --vdev=net_null1 -- --pfc \"0,1,2,3\" --cfg profile.cfg --msz 16384"
timeout -s INT -k 5 7 stdbuf -oL "$E/dpdk-qos_sched" -l 1-3 --no-pci --no-huge -m 256 \
	--file-prefix=ch21-qs --vdev=net_null0 --vdev=net_null1 -- \
	--pfc "0,1,2,3" --cfg profile.cfg --msz 16384 > qs.log 2>&1
echo "[exit status $? (124 = stopped by timeout)]"
grep -v '^EAL: \(Detected\|Selected\|Multi-process\)' qs.log | head -30
echo "--- default mempool size instead of --msz 16384:"
timeout -s INT -k 5 7 "$E/dpdk-qos_sched" -l 1-3 --no-pci --no-huge -m 256 \
	--file-prefix=ch21-qs --vdev=net_null0 --vdev=net_null1 -- \
	--pfc "0,1,2,3" --cfg profile.cfg 2>&1 | grep -iE 'cannot|error|fail' | head -3

echo
echo "=== 7. exercise solutions ==="
run ./policer_aware -l 0 --no-pci --no-huge -m 128 --file-prefix=ch21-pol \
	--vdev=net_pcap0,rx_pcap=traffic.pcap,tx_pcap=policed.pcap
python3 -I pcap_dscp.py policed.pcap
run ./sched_pipe0x2 -l 0 --no-pci --no-huge -m 256 --file-prefix=ch21-sched
run ./wred_colors -l 0 --no-pci --no-huge -m 64 --file-prefix=ch21-wred

echo
echo "=== 8. band 3 project: acceptance check and throughput ==="
./band3_project/run.sh
./band3_project/run.sh perf
