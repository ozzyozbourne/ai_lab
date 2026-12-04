#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-3-Clause
# Chapter 17: build and run every example and both exercise solutions.
# To refresh the captured output:
#     ./run.sh 2>&1 | tee expected_output.txt
#
# All runs: --no-pci, --no-huge, a unique --file-prefix=ch17-*, timeout -s INT.
# No network interfaces are created. Total run time ~15 seconds.
set -u
cd "$(dirname "$0")"

ENV_SH=${ENV_SH:-/tmp/claude-0/-home-user-ai-lab/fae9d2b5-bcbe-5be9-a4f0-08ae6c821ee6/scratchpad/dpdk-env.sh}
# shellcheck disable=SC1090
[ -f "$ENV_SH" ] && source "$ENV_SH"

cleanup() {
	kill $(jobs -p) 2>/dev/null
	rm -rf /var/run/dpdk/ch17-* /run/dpdk/ch17-*
	rm -f /dev/hugepages/ch17-*map_* 2>/dev/null
	rm -f flows.pcap
}
trap cleanup EXIT INT TERM

make -s all || { echo "build failed"; exit 1; }

# strip ANSI codes and the EAL start-up lines that are the same every run
filter() {
	sed 's/\x1b\[[0-9;]*m//g' | grep -v '^EAL: \(Detected\|Selected\|Multi-process\)'
}
run() {
	echo "\$ $*"
	timeout -s INT -k 5 30 stdbuf -oL "$@" 2>&1 | filter
	local rc=${PIPESTATUS[0]}
	[ "$rc" -ne 0 ] && echo "[exit status $rc]"
	return 0
}

EAL="--no-pci --no-huge"

echo "=== 1. hash_fill: load factor and lookup cost ==="
run ./hash_fill -l 0 $EAL -m 256 --file-prefix=ch17-fill

echo
echo "=== 2. flow_table: per-flow counters from a pcap ==="
python3 -I mkflows.py flows.pcap
run ./flow_table -l 0 $EAL -m 128 --file-prefix=ch17-flow \
	--vdev=net_pcap0,rx_pcap=flows.pcap,tx_pcap=/dev/null

echo
echo "=== 3. hash_rcu: lock-free table, 1 writer + 2 readers, RCU vs unsafe ==="
run ./hash_rcu -l 0-2 $EAL -m 128 --file-prefix=ch17-rcu
echo
run ./hash_rcu -l 0-2 $EAL -m 128 --file-prefix=ch17-rcu -- unsafe

echo
echo "=== 4. efd_member: memory and false positives for 100k flows ==="
run ./efd_member -l 0 $EAL -m 256 --file-prefix=ch17-efd \
	--log-level=lib.efd:debug --log-level=lib.member:debug

echo
echo "=== 5. zero_key: the all-zero key with a zero CRC seed (26.11 pitfall) ==="
run ./zero_key -l 0 $EAL -m 64 --file-prefix=ch17-zero

echo
echo "=== 6. solution, exercise 1: flow_aging ==="
run ./flow_aging -l 0 $EAL -m 128 --file-prefix=ch17-age \
	--vdev=net_pcap0,rx_pcap=flows.pcap,tx_pcap=/dev/null

echo
echo "=== 7. solution, exercise 2: cuckoo_xray (displacement chains, primary/secondary) ==="
run ./cuckoo_xray -l 0 $EAL -m 128 --file-prefix=ch17-xray
