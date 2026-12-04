#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-3-Clause
# Chapter 24: build and run every example (and the exercise solutions).
# To refresh the captured output:
#     ./run.sh 2>&1 | tee expected_output.txt
#
# Everything runs as pairs of ordinary processes on one machine: no VM, no
# NIC. All DPDK runs use --no-pci, a unique --file-prefix=ch24-*, timeout,
# and --no-huge -m 256, except the memif zero-copy client which needs
# hugepages (-m 64 --single-file-segments). Sockets live in this directory
# and are removed on exit. The management NIC (eth0) is never touched.
# Long absolute socket paths are shown as "./x.sock" in the output.
#
# Env: RUNS=N  runs per measurement (default 5), SKIP_MATRIX=1 skips the
#      ~3 minute virtio path matrix.
set -u
cd "$(dirname "$0")"
HERE=$PWD

ENV_SH=${ENV_SH:-/tmp/claude-0/-home-user-ai-lab/fae9d2b5-bcbe-5be9-a4f0-08ae6c821ee6/scratchpad/dpdk-env.sh}
# shellcheck disable=SC1090
[ -f "$ENV_SH" ] && source "$ENV_SH"
RUNS=${RUNS:-5}
LOGS=$(mktemp -d)

PREFIXES="ch24-vh ch24-vu ch24-app ch24-app-vu ch24-ds-vh ch24-ds-vu ch24-ms ch24-mc
ch24-mz ch24-tel ch24-tel-vu ch24-rc ch24-rc-vu ch24-mv ch24-mx"
cleanup() {
	jobs -p | xargs -r kill -INT 2>/dev/null
	sleep 1
	jobs -p | xargs -r kill -KILL 2>/dev/null
	for p in $PREFIXES; do
		rm -rf "/var/run/dpdk/$p" "/run/dpdk/$p"
		rm -f /dev/hugepages/"$p"map_* /dev/hugepages/"$p"*
	done
	rm -f "$HERE"/*.sock
	rm -rf "$LOGS"
	return 0
}
trap cleanup EXIT INT TERM

make -s all || { echo "build failed"; exit 1; }

# tidy: strip ANSI codes and testpmd's screen clears, shorten socket paths
tidy() { sed -e 's/\x1b\[[0-9;]*[A-Za-z]//g' -e "s|$HERE/|./|g" -e 's/^testpmd> //'; }
EAL="--no-pci --no-huge -m 256"
hdr() { echo; echo "########## $*"; }

###########################################################################
hdr "1. testpmd(net_vhost, macswap)  <->  testpmd(virtio_user, io --tx-first)"
echo "\$ (cmds) | dpdk-testpmd -l 2-3 $EAL --file-prefix=ch24-vh --log-level=lib.vhost.config:info --vdev=net_vhost0,iface=./vh.sock -- -i --total-num-mbufs=8192"
echo "\$ dpdk-testpmd -l 0-1 $EAL --file-prefix=ch24-vu --vdev=virtio_user0,path=./vh.sock -- --total-num-mbufs=8192 --tx-first --stats-period 2"
( sleep 1; echo "set fwd macswap"; echo start; sleep 5.5
  echo "show port xstats 0"; sleep 3; echo stop; echo quit ) |
	timeout -s INT -k 5 20 dpdk-testpmd -l 2-3 $EAL --file-prefix=ch24-vh \
	--log-level=lib.vhost.config:info --vdev=net_vhost0,iface=$HERE/vh.sock \
	-- -i --total-num-mbufs=8192 > "$LOGS/A.log" 2>&1 &
APID=$!
sleep 2.5
timeout -s INT -k 5 6 dpdk-testpmd -l 0-1 $EAL --file-prefix=ch24-vu \
	--vdev=virtio_user0,path=$HERE/vh.sock -- --total-num-mbufs=8192 \
	--tx-first --stats-period 2 > "$LOGS/B.log" 2>&1
wait $APID
echo "--- process A (vhost side): the vhost-user handshake, as logged by librte_vhost"
tidy < "$LOGS/A.log" | grep -E "VHOST_CONFIG|state change|queue state" | grep -v "^\s*$"
echo "--- process A: 'show port xstats 0' while traffic runs (non-zero lines + size bins)"
tidy < "$LOGS/A.log" | sed -n '/NIC extended statistics/,/^$/p' | grep -E "NIC ext|: [1-9]|size_"
echo "--- process B (virtio side)"
tidy < "$LOGS/B.log" | grep -E "VIRTIO|Link|Rx-pps|Forward statistics|Accumulated forward|RX-packets: [0-9]+ +RX-dropped|TX-packets: [0-9]+ +TX-dropped" | head -20
cp "$LOGS/A.log" "$LOGS/handshake.log"

###########################################################################
hdr "2. feature_decode.py: decode what the vhost side logged"
echo "\$ python3 -I feature_decode.py --log vhost-side.log"
python3 -I feature_decode.py --log "$LOGS/handshake.log" | awk '!seen[$0]++'
echo "\$ python3 -I feature_decode.py 0x950008000 0xd50008000   # split vs packed_vq=1"
python3 -I feature_decode.py 0x950008000 0xd50008000 | tail -2

###########################################################################
hdr "3. virtio path matrix (matrix.sh, $RUNS runs per row)"
if [ "${SKIP_MATRIX:-0}" = 1 ]; then
	echo "(skipped: SKIP_MATRIX=1)"
else
	echo "\$ ./matrix.sh"
	RUNS=$RUNS ./matrix.sh 2>&1 | tidy
fi

###########################################################################
hdr "4. vhostapp: raw librte_vhost echo backend"
echo "\$ ./vhostapp -l 2 $EAL --file-prefix=ch24-app --log-level=lib.vhost.config:warning -- --seconds 13 ./app.sock"
timeout -s INT -k 5 20 ./vhostapp -l 2 $EAL --file-prefix=ch24-app \
	--log-level=lib.vhost.config:warning -- --seconds 13 "$HERE/app.sock" \
	> "$LOGS/app.log" 2>&1 &
APID=$!
sleep 1
echo "\$ dpdk-testpmd -l 0-1 $EAL --file-prefix=ch24-app-vu --vdev=virtio_user0,path=./app.sock -- --total-num-mbufs=8192 --forward-mode=txonly --stats-period 1   # 4 s"
timeout -s INT -k 5 4 dpdk-testpmd -l 0-1 $EAL --file-prefix=ch24-app-vu \
	--vdev=virtio_user0,path=$HERE/app.sock -- --total-num-mbufs=8192 \
	--forward-mode=txonly --stats-period 1 > "$LOGS/app_b1.log" 2>&1
sleep 1
echo "\$ dpdk-testpmd -l 0-1 $EAL --file-prefix=ch24-app-vu --vdev=virtio_user0,path=./app.sock -- --total-num-mbufs=8192 --forward-mode=io --tx-first --stats-period 1   # 5 s"
timeout -s INT -k 5 5 dpdk-testpmd -l 0-1 $EAL --file-prefix=ch24-app-vu \
	--vdev=virtio_user0,path=$HERE/app.sock -- --total-num-mbufs=8192 \
	--forward-mode=io --tx-first --stats-period 1 > "$LOGS/app_b2.log" 2>&1
wait $APID
echo "--- vhostapp output"
tidy < "$LOGS/app.log" | grep -v "^EAL"
echo "--- peer 1 (txonly) forward stats"
tidy < "$LOGS/app_b1.log" | grep -A2 "Forward statistics for port 0" | tail -2
echo "--- peer 2 (io --tx-first) forward stats"
tidy < "$LOGS/app_b2.log" | grep -A2 "Forward statistics for port 0" | tail -2

###########################################################################
hdr "5. desc_status_vhost: queue count / descriptor status on net_vhost and virtio_user"
echo "\$ ./desc_status_vhost -l 2 $EAL --file-prefix=ch24-ds-vh --log-level=lib.vhost.config:warning --vdev=net_vhost0,iface=./ds.sock"
echo "\$ ./desc_status_vhost -l 1 $EAL --file-prefix=ch24-ds-vu --vdev=virtio_user0,path=./ds.sock"
timeout -s INT -k 5 20 ./desc_status_vhost -l 2 $EAL --file-prefix=ch24-ds-vh \
	--log-level=lib.vhost.config:warning \
	--vdev=net_vhost0,iface=$HERE/ds.sock > "$LOGS/ds_a.log" 2>&1 &
APID=$!
sleep 1.5
timeout -s INT -k 5 15 ./desc_status_vhost -l 1 $EAL --file-prefix=ch24-ds-vu \
	--vdev=virtio_user0,path=$HERE/ds.sock > "$LOGS/ds_b.log" 2>&1
wait $APID
echo "--- vhost side (slow consumer)"
tidy < "$LOGS/ds_a.log" | grep -v "^EAL"
echo "--- virtio side (sender)"
tidy < "$LOGS/ds_b.log" | grep -v "^EAL"

###########################################################################
hdr "6. memif: server (rxonly) and client (txonly) over a filesystem socket"
MS="dpdk-testpmd -l 0-1 $EAL --file-prefix=ch24-ms --log-level=pmd.net.memif:debug"
MC="dpdk-testpmd -l 2-3 $EAL --file-prefix=ch24-mc --log-level=pmd.net.memif:debug"
SOCKARGS="socket=$HERE/memif.sock,socket-abstract=no"
memif_server() {   # $1 = extra devargs, $2 = seconds
	timeout -s INT -k 5 "$2" $MS --vdev=net_memif0,role=server,$SOCKARGS$1 \
		-- --total-num-mbufs=8192 --forward-mode=rxonly --stats-period 2
}

echo "--- 6a. matching secret"
echo "\$ $MS --vdev=net_memif0,role=server,socket=./memif.sock,socket-abstract=no,secret=ch24 -- --total-num-mbufs=8192 --forward-mode=rxonly --stats-period 2"
memif_server ",secret=ch24" 9 > "$LOGS/ms.log" 2>&1 &
APID=$!
sleep 1.5
echo "\$ ls -l memif.sock"
ls -l memif.sock | awk '{print $1, $NF}'
echo "\$ $MC --vdev=net_memif0,role=client,socket=./memif.sock,socket-abstract=no,secret=ch24 -- --total-num-mbufs=8192 --forward-mode=txonly --stats-period 2"
timeout -s INT -k 5 5 $MC --vdev=net_memif0,role=client,$SOCKARGS,secret=ch24 \
	-- --total-num-mbufs=8192 --forward-mode=txonly --stats-period 2 > "$LOGS/mc.log" 2>&1
wait $APID
echo "server:"; tidy < "$LOGS/ms.log" | grep -E "MEMIF|Rx-pps: +[1-9]" | grep -v "^\s*$"
echo "client:"; tidy < "$LOGS/mc.log" | grep -E "MEMIF|TX-packets: [0-9]+ +TX-dropped" | head -30
echo "\$ ls memif.sock   # after both exited"
ls memif.sock 2>&1

echo; echo "--- 6b. wrong secret on the client"
memif_server ",secret=ch24" 6 > "$LOGS/ms2.log" 2>&1 &
APID=$!
sleep 1.5
echo "\$ $MC --vdev=net_memif0,role=client,socket=./memif.sock,socket-abstract=no,secret=wrong -- ... --forward-mode=txonly"
timeout -s INT -k 5 3 $MC --vdev=net_memif0,role=client,$SOCKARGS,secret=wrong \
	-- --total-num-mbufs=8192 --forward-mode=txonly --stats-period 2 > "$LOGS/mc2.log" 2>&1
wait $APID
echo "server:"; tidy < "$LOGS/ms2.log" | grep -E "MEMIF" | head -8
echo "client:"; tidy < "$LOGS/mc2.log" | grep -E "MEMIF|TX-packets: [0-9]+ +TX-dropped" | head -8

echo; echo "--- 6c. zero-copy client with --no-huge (expected to fail)"
echo "\$ $MC --vdev=net_memif0,role=client,socket=./memif.sock,socket-abstract=no,zero-copy=yes -- ..."
timeout -s INT -k 5 5 $MC --vdev=net_memif0,role=client,$SOCKARGS,zero-copy=yes \
	-- --total-num-mbufs=8192 --forward-mode=txonly 2>&1 | tidy | grep -E "MEMIF|EAL: Fail|Error|error" | head -5

echo; echo "--- 6d. zero-copy client on hugepages (-m 64 --single-file-segments)"
memif_server "" 9 > "$LOGS/ms3.log" 2>&1 &
APID=$!
sleep 1.5
echo "\$ dpdk-testpmd -l 2-3 -m 64 --single-file-segments --no-pci --file-prefix=ch24-mz --log-level=pmd.net.memif:debug --vdev=net_memif0,role=client,socket=./memif.sock,socket-abstract=no,zero-copy=yes -- --total-num-mbufs=8192 --forward-mode=txonly --stats-period 2"
timeout -s INT -k 5 5 dpdk-testpmd -l 2-3 -m 64 --single-file-segments --no-pci \
	--file-prefix=ch24-mz --log-level=pmd.net.memif:debug \
	--vdev=net_memif0,role=client,$SOCKARGS,zero-copy=yes -- \
	--total-num-mbufs=8192 --forward-mode=txonly --stats-period 2 > "$LOGS/mz.log" 2>&1
wait $APID
rm -f /dev/hugepages/ch24-mz*
echo "client:"; tidy < "$LOGS/mz.log" | grep -E "MEMIF.*(Sent|Received|Connected|connected)|TX-packets: [0-9]+ +TX-dropped" | head -20
echo "server:"; tidy < "$LOGS/ms3.log" | grep -E "region|Rx-pps: +[1-9]" | head -6

###########################################################################
hdr "7. memif copy vs zero-copy client: server rxonly Mpps ($RUNS runs, 2 s window)"
# exercise 3: measure; both use hugepages so only zero-copy differs
bench() {   # $1 = zero-copy=yes|no ; prints Mpps
	( timeout -s INT -k 5 7 dpdk-testpmd -l 0-1 --no-pci --no-huge -m 256 \
		--file-prefix=ch24-ms --vdev=net_memif0,role=server,$SOCKARGS -- \
		--total-num-mbufs=8192 --forward-mode=rxonly --stats-period 2 \
		> "$LOGS/b_s.log" 2>&1 ) &
	local spid=$!
	sleep 1.2
	timeout -s INT -k 5 5.5 dpdk-testpmd -l 2-3 -m 64 --single-file-segments \
		--no-pci --file-prefix=ch24-mz \
		--vdev=net_memif0,role=client,$SOCKARGS,zero-copy=$1 -- \
		--total-num-mbufs=8192 --forward-mode=txonly --stats-period 5 \
		> /dev/null 2>&1
	wait $spid
	rm -f /dev/hugepages/ch24-mz*
	tidy < "$LOGS/b_s.log" | sed -n 's/.*Rx-pps: *\([0-9]*\).*/\1/p' | sort -n | tail -1
}
for zc in no yes; do
	vals=()
	for ((r = 1; r <= RUNS; r++)); do vals+=("$(bench $zc)"); done
	printf '%s\n' "${vals[@]}" | sort -n | awk -v zc=$zc '{ v[NR] = $1 } END {
		printf "zero-copy=%-3s  Mpps median %.2f  min %.2f  max %.2f  (n=%d)\n",
		       zc, v[int((NR + 1) / 2)] / 1e6, v[1] / 1e6, v[NR] / 1e6, NR }'
done

###########################################################################
hdr "8. exercise 1 solution: vhostapp_tel exposes /vhostapp/stats over telemetry"
echo "\$ ./vhostapp_tel -l 2 $EAL --file-prefix=ch24-tel -- --seconds 7 ./tel.sock"
timeout -s INT -k 5 12 ./vhostapp_tel -l 2 $EAL --file-prefix=ch24-tel \
	--log-level=lib.vhost.config:warning -- --seconds 7 "$HERE/tel.sock" \
	> "$LOGS/tel.log" 2>&1 &
APID=$!
sleep 1
timeout -s INT -k 5 6 dpdk-testpmd -l 0-1 $EAL --file-prefix=ch24-tel-vu \
	--vdev=virtio_user0,path=$HERE/tel.sock -- --total-num-mbufs=8192 \
	--forward-mode=io --tx-first --stats-period 5 > /dev/null 2>&1 &
sleep 3
for i in 1 2; do
	echo "\$ echo /vhostapp/stats | dpdk-telemetry.py -f ch24-tel"
	echo "/vhostapp/stats" | timeout 5 dpdk-telemetry.py -f ch24-tel
	sleep 1
done
wait
tidy < "$LOGS/tel.log" | grep -E "telemetry|exiting"

###########################################################################
hdr "9. exercise 2 solution: virtio_user server=1, vhost as client, vhost restarts"
echo "\$ ./solutions/reconnect.sh"
./solutions/reconnect.sh 2>&1 | tidy

echo; echo "done"
