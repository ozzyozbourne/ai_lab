#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-3-Clause
# Chapter 20: build and run every example, the testpmd command files, the
# two tools and the exercise solutions. To refresh the captured output:
#     ./run.sh 2>&1 | tee expected_output.txt
#
# All runs: --no-pci, --no-huge, a unique --file-prefix=ch20-*, timeout -s INT.
# Interfaces: net_tap creates ch20tap0..ch20tap7 itself and deletes them when
# the port is closed; the trap removes any that a killed run left behind.
# Total run time: about 20 seconds.
set -u
cd "$(dirname "$0")"

ENV_SH=${ENV_SH:-/tmp/claude-0/-home-user-ai-lab/fae9d2b5-bcbe-5be9-a4f0-08ae6c821ee6/scratchpad/dpdk-env.sh}
# shellcheck disable=SC1090
[ -f "$ENV_SH" ] && source "$ENV_SH"

cleanup() {
	kill $(jobs -p) 2>/dev/null
	for i in 0 1 2 3 4 5 6 7; do
		ip link del ch20tap$i 2>/dev/null
	done
	rm -rf /var/run/dpdk/ch20-* /run/dpdk/ch20-*
	rm -f /dev/hugepages/ch20-*map_* 2>/dev/null
}
trap cleanup EXIT INT TERM

make -s all || { echo "build failed"; exit 1; }

# strip ANSI codes and the EAL start-up lines that are the same every run
filter() {
	sed 's/\x1b\[[0-9;]*m//g' |
	grep -v '^EAL: \(Detected\|Selected\|Multi-process\)'
}
run() {
	echo "\$ $*" | sed "s#${DPDK_SRC:-@none@}#\$DPDK_SRC#g"
	timeout -s INT -k 5 20 stdbuf -oL "$@" 2>&1 | filter
	local rc=${PIPESTATUS[0]}
	[ "$rc" -ne 0 ] && echo "[exit status $rc]"
	return 0
}
# testpmd fed from a command file: keep everything from the first prompt
testpmd_file() {
	local cmds=$1; shift
	echo "\$ dpdk-testpmd $* < $cmds"
	timeout -s INT -k 5 20 stdbuf -oL dpdk-testpmd "$@" < "$cmds" 2>&1 |
		filter | grep -v -E 'hash index=([4-9]|[0-9]{2,3}), ' |
		sed -n '/testpmd>/,$p' | sed '/^Stopping port/,$d'
}

EAL="--no-pci --no-huge"

echo "=== 1. flow_validate: default masks (rte_flow_conv) and validate errors on tap ==="
run ./flow_validate -l 0 $EAL -m 128 --file-prefix=ch20-val \
	--vdev=net_tap0,iface=ch20tap1

echo
echo "=== 2. flow_steer_sw: create fails on tap -> software matcher on a pcap ==="
python3 -I mkflows.py flows.pcap
run ./flow_steer_sw -l 0 $EAL -m 128 --file-prefix=ch20-flow \
	--vdev=net_tap0,iface=ch20tap0 \
	--vdev=net_pcap0,rx_pcap=flows.pcap,tx_pcap=/dev/null

echo
echo "=== 2b. the same in isolate mode (misses are dropped, not RSS'ed) ==="
run ./flow_steer_sw -l 0 $EAL -m 128 --file-prefix=ch20-flow \
	--vdev=net_tap0,iface=ch20tap0 \
	--vdev=net_pcap0,rx_pcap=flows.pcap,tx_pcap=/dev/null -- isolate

echo
echo "=== 3. testpmd flow commands on net_tap, 2 queues ==="
testpmd_file flow_cmds.txt -l 0-1 $EAL -m 256 --file-prefix=ch20-tp \
	--vdev=net_tap0,iface=ch20tap2 -- -i --rxq=2 --txq=2 \
	--total-num-mbufs=8192

echo
echo "=== 3b. testpmd on net_null, 4 queues: RETA works, rte_flow does not ==="
echo "    (run.sh keeps only RETA entries 0-3 of 128)"
testpmd_file reta_cmds.txt -l 0-1 $EAL -m 256 --file-prefix=ch20-tpn \
	--vdev=net_null0 -- -i --rxq=4 --txq=4 --total-num-mbufs=8192

echo
echo "=== 4. switch_probe: e-switch / representor capability probe ==="
run ./switch_probe -l 0 $EAL -m 128 --file-prefix=ch20-sw \
	--vdev=net_null0 --vdev=net_tap0,iface=ch20tap3 \
	--log-level=pmd.net.null:debug

echo
echo "=== 5. flow_caps: metadata, DCB/VMDq (26.11 rules), templates, indirect ==="
run ./flow_caps -l 0 $EAL -m 128 --file-prefix=ch20-caps \
	--vdev=net_tap0,iface=ch20tap5 --vdev=net_null0

echo
echo "=== 6. dpdk-test-flow-perf on tap (insertion-rate tool) ==="
run dpdk-test-flow-perf -l 0-1 $EAL -m 256 --file-prefix=ch20-fp \
	--vdev=net_tap0,iface=ch20tap4 -- --rules-count=100 --rules-batch=10 \
	--ingress --ether --ipv4 --udp --queue

echo
echo "=== 7. usertools/dpdk-rss-flows.py: flows that land on each of 4 queues ==="
run python3 -I "$DPDK_SRC/usertools/dpdk-rss-flows.py" -i -s 40000-40100 \
	-d 5001 4 10.20.0.0/30 10.20.1.1

echo
echo "=== 8. solution ex1: tap_items ==="
run ./tap_items -l 0 $EAL -m 128 --file-prefix=ch20-items \
	--vdev=net_tap0,iface=ch20tap7

echo
echo "=== 9. solution ex2: flow_steer_mark (MARK implemented) ==="
run ./flow_steer_mark -l 0 $EAL -m 128 --file-prefix=ch20-mark \
	--vdev=net_tap0,iface=ch20tap0 \
	--vdev=net_pcap0,rx_pcap=flows.pcap,tx_pcap=/dev/null -- isolate

echo
echo "=== 10. solution ex4: template_sketch (template/async API) ==="
run ./template_sketch -l 0 $EAL -m 128 --file-prefix=ch20-tmpl \
	--vdev=net_tap0,iface=ch20tap6
