#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-3-Clause
# Chapter 19: build and run every example and both exercise solutions.
# Needs root (net_tap and veth creation). Total run time ~70 seconds.
# To refresh the captured output:
#     ./run.sh 2>&1 | tee expected_output.txt
#
# Every DPDK run: --no-pci, --no-huge, a unique --file-prefix=ch19-*,
# timeout -s INT. Interfaces created here (all deleted by the trap):
#   veth ch19a/ch19b, ch19c/ch19d, ch19va/ch19vb, ch19e/ch19f
#   tap  ch19tap0..ch19tap5 (they disappear when the DPDK app exits)
set -u
cd "$(dirname "$0")"

ENV_SH=${ENV_SH:-/tmp/claude-0/-home-user-ai-lab/fae9d2b5-bcbe-5be9-a4f0-08ae6c821ee6/scratchpad/dpdk-env.sh}
# shellcheck disable=SC1090
[ -f "$ENV_SH" ] && source "$ENV_SH"
E=${DPDK_SRC:-}/build/examples
TMP=$(mktemp -d)

cleanup() {
	kill $(jobs -p) 2>/dev/null
	wait 2>/dev/null
	for v in ch19a ch19c ch19va ch19e; do ip link del "$v" 2>/dev/null; done
	rm -rf /var/run/dpdk/ch19-* /run/dpdk/ch19-* "$TMP"
	rm -f /dev/hugepages/ch19-*map_* 2>/dev/null
}
trap cleanup EXIT INT TERM

make -s all || { echo "build failed"; exit 1; }

# strip ANSI codes and EAL start-up lines that are the same every run
filter() {
	sed 's/\x1b\[[0-9;]*m//g' |
	grep -v '^EAL: \(Detected\|Selected\|Multi-process\)'
}
run() {
	echo "\$ $*"
	timeout -s INT -k 5 20 stdbuf -oL "$@" 2>&1 | filter
	return 0
}
# run a DPDK app in the background, writing to $TMP/app.out
bg() {
	echo "\$ $* &"
	timeout -s INT -k 5 20 stdbuf -oL "$@" > "$TMP/app.out" 2>&1 &
}
wait_up() {   # wait until interface $1 exists and is UP
	for _ in $(seq 100); do
		ip link show "$1" 2>/dev/null | grep -q ',UP' && return 0
		sleep 0.1
	done
	echo "interface $1 did not come up"
}
veth() {      # veth pair $1 <-> $2, both up
	ip link del "$1" 2>/dev/null
	ip link add "$1" type veth peer name "$2"
	ip link set "$1" up
	ip link set "$2" up
}
show_app() { wait %1 2>/dev/null; filter < "$TMP/app.out"; }

EAL="--no-pci --no-huge -m 128"

echo "=== 1. offload_caps: capability model and optional APIs ==="
veth ch19a ch19b
run ./offload_caps -l 0 $EAL --file-prefix=ch19-caps \
	--vdev=net_null0 --vdev=net_ring0 --vdev=net_tap0,iface=ch19tap0 \
	--vdev=net_af_packet0,iface=ch19a
ip link del ch19a

echo
echo "=== 2a. txoff: TX checksum + TSO on net_tap (Tx queue set up first) ==="
bg ./txoff -l 0 $EAL --file-prefix=ch19-tx --vdev=net_tap0,iface=ch19tap1
wait_up ch19tap1
python3 -I cap.py ch19tap1 5 > "$TMP/cap.out" 2>&1
show_app
echo "--- kernel side (python3 -I cap.py ch19tap1 5) ---"
cat "$TMP/cap.out"

echo
echo "=== 2b. txoff rxfirst: the same, Rx queue set up first ==="
bg ./txoff -l 0 $EAL --file-prefix=ch19-tx --vdev=net_tap0,iface=ch19tap1 -- rxfirst
wait_up ch19tap1
python3 -I cap.py ch19tap1 5 > "$TMP/cap.out" 2>&1
show_app
echo "--- kernel side (python3 -I cap.py ch19tap1 5) ---"
cat "$TMP/cap.out"

for mode in off on; do
	echo
	echo "=== 3. rx_cksum $mode: RX checksum flags on net_tap ==="
	bg ./rx_cksum -l 0 $EAL --file-prefix=ch19-rx --vdev=net_tap0,iface=ch19tap2 -- $mode
	wait_up ch19tap2
	sleep 0.5
	python3 -I inject.py ch19tap2
	show_app
done

echo
echo "=== 4. gso_gro: segment with lib/gso, merge with lib/gro ==="
run ./gso_gro -l 0 $EAL --file-prefix=ch19-gso

echo
echo "=== 5. frag_reasm: IPv4 fragmentation, reassembly, death row ==="
run ./frag_reasm -l 0 $EAL --file-prefix=ch19-frag

echo
echo "=== 6a. timesync_probe: PTP API and RX timestamps ==="
veth ch19c ch19d
bg ./timesync_probe -l 0 $EAL --file-prefix=ch19-ts --vdev=net_null0 \
	--vdev=net_tap0,iface=ch19tap3 --vdev=net_af_packet0,iface=ch19c
wait_up ch19tap3
sleep 1
python3 -I ptp_inject.py send ch19d 3
show_app
ip link del ch19c

echo
echo "=== 6b. dpdk-ptp_tap_relay_sw: software transparent clock ==="
veth ch19va ch19vb
echo "\$ \$DPDK_SRC/build/examples/dpdk-ptp_tap_relay_sw -l 1-2 --no-pci --no-huge -m 256 --file-prefix=ch19-ptp --vdev=net_af_packet0,iface=ch19va --vdev=net_tap0,iface=ch19tap4 -- -p 0 -t 1 -T 3 &"
timeout -s INT -k 5 8 stdbuf -oL "$E/dpdk-ptp_tap_relay_sw" -l 1-2 --no-pci --no-huge -m 256 \
	--file-prefix=ch19-ptp --vdev=net_af_packet0,iface=ch19va \
	--vdev=net_tap0,iface=ch19tap4 -- -p 0 -t 1 -T 3 > "$TMP/app.out" 2>&1 &
wait_up ch19tap4
sleep 1
echo "\$ python3 -I ptp_inject.py relay ch19vb ch19tap4"
python3 -I ptp_inject.py relay ch19vb ch19tap4
wait %1 2>/dev/null
# print the start-up banner and only the final statistics block
filter < "$TMP/app.out" | awk '/=== Statistics ===/{blk=""; inblk=1}
	inblk{blk=blk $0 "\n"; next} {print} END{printf "%s", blk}' |
	grep -v '^\[PTP-SW\] Signal .* received'
ip link del ch19va

echo
echo "=== Exercise 1 solution: vlan_tx on net_tap (no VLAN_INSERT capa) ==="
bg ./vlan_tx -l 0 $EAL --file-prefix=ch19-vlan --vdev=net_tap0,iface=ch19tap5
wait_up ch19tap5
python3 -I cap.py ch19tap5 3 > "$TMP/cap.out" 2>&1
show_app
echo "--- kernel side ---"; cat "$TMP/cap.out"

echo
echo "=== Exercise 1 solution: vlan_tx on net_af_packet (VLAN_INSERT offload) ==="
veth ch19e ch19f
python3 -I cap.py ch19f 3 > "$TMP/cap.out" 2>&1 &
sleep 0.3
run ./vlan_tx -l 0 $EAL --file-prefix=ch19-vlan --vdev=net_af_packet0,iface=ch19e
wait
echo "--- kernel side (peer ch19f) ---"; cat "$TMP/cap.out"
ip link del ch19e

echo
echo "=== Exercise 2 solution: frag6 (IPv6) ==="
run ./frag6 -l 0 $EAL --file-prefix=ch19-frag6
