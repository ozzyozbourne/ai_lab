#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-3-Clause
# Chapter 16: build and run every example. To refresh the captured output:
#     ./run.sh 2>&1 | tee expected_output.txt
#
# Multi-process needs hugepages: a secondary cannot attach to a --no-huge or
# --in-memory primary. So the primaries here use -m 64 (32 x 2 MB pages) and a
# unique --file-prefix=ch16-*. The hugepage pool on this machine is shared with
# other users: the trap removes /run/dpdk/ch16-* and /dev/hugepages/ch16-*map_*
# because a primary stopped by a signal (or killed) leaves its 32 files behind.
# Every process runs under timeout. No veth, tap or real NIC is used.
set -u
cd "$(dirname "$0")"

ENV_SH=${ENV_SH:-/tmp/claude-0/-home-user-ai-lab/fae9d2b5-bcbe-5be9-a4f0-08ae6c821ee6/scratchpad/dpdk-env.sh}
# shellcheck disable=SC1090
[ -f "$ENV_SH" ] && source "$ENV_SH"
E=$DPDK_SRC/build/examples          # prebuilt samples are not on PATH
TMP=$(mktemp -d)

cleanup() {
	pkill -INT -f '^[^ ]*(timeout|mp_ipc|mp_pipeline|mp_ipc_async|dpdk-[a-z_]+) .*file-prefix=ch16-' 2>/dev/null
	sleep 0.5
	pkill -KILL -f '^[^ ]*(timeout|mp_ipc|mp_pipeline|mp_ipc_async|dpdk-[a-z_]+) .*file-prefix=ch16-' 2>/dev/null
	wait 2>/dev/null
	rm -rf /run/dpdk/ch16-* /var/run/dpdk/ch16-* /dev/hugepages/ch16-*map_* "$TMP"
}
trap cleanup EXIT INT TERM

make -s all || { echo "build failed"; exit 1; }

# filter: strip ANSI codes and the EAL lines that are the same in every run
filt() {
	sed 's/\x1b\[[0-9;]*m//g' |
		grep -v '^EAL: \(Detected CPU\|Detected NUMA\|Detected static\)'
}
# bg <log> <cmd...>: start a primary in the background (line-buffered)
bg() {
	local log=$1; shift
	timeout -s INT -k 5 "${T:-20}" stdbuf -oL "$@" > "$log" 2>&1 &
	BG=$!
}
# fg <cmd...>: echo and run a bounded foreground command
fg() {
	local a line="\$"
	for a in "$@"; do case $a in *" "*) line+=" '$a'";; *) line+=" $a";; esac; done
	echo "$line"
	timeout -s INT -k 5 "${T:-15}" stdbuf -oL "$@" 2>&1 | filt
	local rc=${PIPESTATUS[0]}
	[ "$rc" -ne 0 ] && echo "[exit status $rc]"
	return 0
}
hugefiles() { ls /dev/hugepages 2>/dev/null | grep -c "^$1map_"; }

echo "=== 1. mp_ipc: one memzone, identical addresses, rte_mp IPC ==="
echo "\$ ./mp_ipc -l 0 -m 64 --no-pci --file-prefix=ch16-ipc --proc-type=primary &"
bg "$TMP/ipc_p.txt" ./mp_ipc -l 0 -m 64 --no-pci --file-prefix=ch16-ipc --proc-type=primary
sleep 1.5
echo "\$ ls /run/dpdk/ch16-ipc   # the runtime directory the primary created"
ls /run/dpdk/ch16-ipc | tr '\n' ' '; echo
echo "\$ ls /dev/hugepages | grep -c ch16-ipcmap_   # its hugepage files"
hugefiles ch16-ipc
fg ./mp_ipc -l 1 --no-pci --file-prefix=ch16-ipc --proc-type=auto
wait "$BG"
echo "--- primary output:"
filt < "$TMP/ipc_p.txt"
echo "\$ ls /dev/hugepages | grep -c ch16-ipcmap_   # after a CLEAN exit"
hugefiles ch16-ipc
rm -rf /run/dpdk/ch16-ipc /dev/hugepages/ch16-ipcmap_*

echo
echo "=== 2. mp_pipeline: shared ring + mempool, producer and consumer processes ==="
echo "\$ ./mp_pipeline -l 0 -m 64 --no-pci --file-prefix=ch16-pipe --proc-type=primary -- 4 &"
bg "$TMP/pipe_p.txt" ./mp_pipeline -l 0 -m 64 --no-pci --file-prefix=ch16-pipe --proc-type=primary -- 4
sleep 1
fg ./mp_pipeline -l 1 --no-pci --file-prefix=ch16-pipe --proc-type=secondary -- 2.5
wait "$BG"
echo "--- primary output:"
filt < "$TMP/pipe_p.txt"
rm -rf /run/dpdk/ch16-pipe /dev/hugepages/ch16-pipemap_*

echo
echo "=== 3. mp_pipeline: SIGKILL the primary while the secondary runs ==="
echo "\$ ./mp_pipeline -l 0 -m 64 --no-pci --file-prefix=ch16-kill --proc-type=primary -- 10 &"
bg "$TMP/kill_p.txt" ./mp_pipeline -l 0 -m 64 --no-pci --file-prefix=ch16-kill --proc-type=primary -- 10
# We are about to SIGKILL this job on purpose. disown it so bash does not
# print its job-control "Killed" notice (which appears only on some runs).
disown "$BG"
sleep 1
echo "\$ ./mp_pipeline -l 1 --no-pci --file-prefix=ch16-kill --proc-type=secondary -- 10 &"
T=20 bg "$TMP/kill_s.txt" ./mp_pipeline -l 1 --no-pci --file-prefix=ch16-kill --proc-type=secondary -- 10
SBG=$BG
sleep 2.2
echo "\$ kill -9 <primary pid>"
pkill -KILL -f '^[^ ]*mp_pipeline -l 0 -m 64 --no-pci --file-prefix=ch16-kill'
wait "$SBG" 2>/dev/null
sleep 0.3   # let timeout notice its child died (the primary log is complete)
echo "--- primary output (killed):"
filt < "$TMP/kill_p.txt"
echo "--- secondary output:"
filt < "$TMP/kill_s.txt"
echo "\$ ls /dev/hugepages | grep -c ch16-killmap_   # left behind by the killed primary"
hugefiles ch16-kill
rm -rf /run/dpdk/ch16-kill /dev/hugepages/ch16-killmap_*

echo
echo "=== 4. Exercise 1 solution: restart the secondary, check for leaks ==="
./solutions/restart_check.sh 2>&1 | filt

echo
echo "=== 5. Exercise 2 solution: asynchronous IPC with a timeout ==="
echo "\$ ./mp_ipc -l 0 -m 64 --no-pci --file-prefix=ch16-async --proc-type=primary &"
bg "$TMP/async_p.txt" ./mp_ipc -l 0 -m 64 --no-pci --file-prefix=ch16-async --proc-type=primary
sleep 1.5
fg ./solutions/mp_ipc_async -l 1 --no-pci --file-prefix=ch16-async --proc-type=secondary
wait "$BG"
echo "--- primary output:"
filt < "$TMP/async_p.txt"
rm -rf /run/dpdk/ch16-async /dev/hugepages/ch16-asyncmap_*

echo
echo "=== 6. dpdk-hotplug_mp: a secondary attaches a vdev, the primary sees it ==="
echo "\$ (commands: list at t=2,5,7 s) | \$E/dpdk-hotplug_mp -l 0 -m 32 --no-pci --file-prefix=ch16-hp &"
( sleep 2; echo list; sleep 3; echo list; sleep 2; echo list; echo quit ) |
	timeout -s INT -k 5 20 "$E/dpdk-hotplug_mp" -l 0 -m 32 --no-pci --file-prefix=ch16-hp \
	> "$TMP/hp_p.txt" 2>&1 &
HP=$!
sleep 1
echo "\$ (attach net_null5; list; detach net_null5; list) | \$E/dpdk-hotplug_mp -l 1 --no-pci --proc-type=secondary --file-prefix=ch16-hp"
( sleep 1; echo "attach net_null5"; sleep 1; echo list; sleep 2.5; echo "detach net_null5"; sleep 1; echo list; echo quit ) |
	timeout -s INT -k 5 20 "$E/dpdk-hotplug_mp" -l 1 --no-pci --proc-type=secondary --file-prefix=ch16-hp 2>&1 | filt
wait "$HP"
echo "--- primary output:"
filt < "$TMP/hp_p.txt"
rm -rf /run/dpdk/ch16-hp /dev/hugepages/ch16-hpmap_*

echo
echo "=== 7. pcapng_write: the pcapng library in one process ==="
fg ./pcapng_write -l 0 --no-pci --no-huge -m 128 --file-prefix=ch16-png --vdev=net_null0 -- "$TMP/demo.pcapng"
echo "\$ python3 -I pcapng_dump.py demo.pcapng 8"
python3 -I pcapng_dump.py "$TMP/demo.pcapng" 8

echo
echo "=== 8. dpdk-dumpcap: capture from a running testpmd primary ==="
python3 -I mkpcap.py "$TMP/in.pcap" 64
echo "\$ dpdk-testpmd -l 0-1 --no-pci -m 64 --file-prefix=ch16-dc --vdev=net_pcap0,rx_pcap=in.pcap,infinite_rx=1 -- --total-num-mbufs=8192 --stats-period 1 --forward-mode=macswap &"
T=25 bg "$TMP/dc_p.txt" dpdk-testpmd -l 0-1 --no-pci -m 64 --file-prefix=ch16-dc \
	--vdev="net_pcap0,rx_pcap=$TMP/in.pcap,infinite_rx=1" -- \
	--total-num-mbufs=8192 --stats-period 1 --forward-mode=macswap
TP=$BG
sleep 3
fg dpdk-dumpcap --file-prefix=ch16-dc -D
fg dpdk-dumpcap --file-prefix=ch16-dc -i 0 -f 'udp src port 1003' -d
fg dpdk-dumpcap --file-prefix=ch16-dc --lcore=2 -i 0 -c 20 -f 'udp src port 1003' -w "$TMP/cap.pcapng"
echo "\$ python3 -I pcapng_dump.py cap.pcapng 3"
python3 -I pcapng_dump.py "$TMP/cap.pcapng" 3
echo "\$ ls /run/dpdk/ch16-dc   # a secondary's mp_socket_<pid>_<tsc> appears while it runs, and goes away"
ls /run/dpdk/ch16-dc | tr '\n' ' '; echo
kill -INT "$TP"; wait "$TP" 2>/dev/null
echo "--- testpmd (primary), last statistics block:"
sed 's/\x1b\[[0-9;]*[A-Za-z]//g' "$TMP/dc_p.txt" | grep -B8 'Tx-bps' | tail -9
echo "\$ ls /dev/hugepages | grep -c ch16-dcmap_   # testpmd stopped by SIGINT"
hugefiles ch16-dc
rm -rf /run/dpdk/ch16-dc /dev/hugepages/ch16-dcmap_*

echo
echo "=== 9. dpdk-proc-info: statistics from a secondary ==="
echo "\$ dpdk-testpmd -l 0-1 --no-pci -m 64 --file-prefix=ch16-pi --vdev=net_null0 --vdev=net_null1 -- --total-num-mbufs=8192 --stats-period 1 &"
T=25 bg "$TMP/pi_p.txt" dpdk-testpmd -l 0-1 --no-pci -m 64 --file-prefix=ch16-pi \
	--vdev=net_null0 --vdev=net_null1 -- --total-num-mbufs=8192 --stats-period 1
TP=$BG
sleep 3
fg dpdk-proc-info --file-prefix=ch16-pi --no-pci -- --stats
fg dpdk-proc-info --file-prefix=ch16-pi --no-pci -- -p 1 --xstats=hide_zero
echo "# --stats and --xstats together: proc-info prints only --stats (if/else in app/proc-info/main.c)"
fg dpdk-proc-info --file-prefix=ch16-pi --no-pci -- -p 1 --stats --xstats
fg dpdk-proc-info --file-prefix=ch16-pi --no-pci -- --show-mempool=mb_pool_0
fg dpdk-proc-info --file-prefix=ch16-pi --no-pci -- --show-ring
kill -INT "$TP"; wait "$TP" 2>/dev/null
rm -rf /run/dpdk/ch16-pi /dev/hugepages/ch16-pimap_*

echo
echo "=== 10. capture_cost.sh: forwarding rate while dumpcap is attached ==="
# capture_cost.csv is the snapshot the HTML page was built from. Fresh
# numbers go to capture_cost.latest.csv so a re-run never overwrites it;
# rates vary from run to run on a shared VM.
./capture_cost.sh capture_cost.latest.csv

echo
echo "=== 11. mp_errors.sh: multi-process start-up errors ==="
./mp_errors.sh

echo
echo "=== done; hugepage files left by ch16 runs: $(ls /dev/hugepages | grep -c '^ch16-') (trap cleans up) ==="
