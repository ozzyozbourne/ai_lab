#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-3-Clause
# Chapter 30 capstone: build and run every stage with its acceptance tests.
#
#   ./run.sh                 all stages (1 2 3 copp 4 5 ex)
#   ./run.sh 3 4             only some stages
#   ./run.sh 2>&1 | tee expected_output.txt
#
# Needs root (network namespaces, veth, tap, raw sockets). Everything it
# creates is prefixed ch30 and removed by the trap: netns ch30ns0/ch30ns1/
# ch30ns2/ch30nsr (deleting a netns deletes its veths and taps), DPDK
# runtime dirs /var/run/dpdk/ch30-*, hugepage files /dev/hugepages/ch30-*.
# eth0 and the host namespace are never touched. DPDK runs: --no-pci,
# --no-huge -m 128/256 (stage 5 dumpcap: -m 128 hugepages), timeout -s INT.
set -u
cd "$(dirname "$0")"
HERE=$PWD
ENV_SH=${ENV_SH:-/tmp/claude-0/-home-user-ai-lab/fae9d2b5-bcbe-5be9-a4f0-08ae6c821ee6/scratchpad/dpdk-env.sh}
# shellcheck disable=SC1090
[ -f "$ENV_SH" ] && source "$ENV_SH"
TMP=$(mktemp -d /tmp/ch30.XXXXXX)
export CH30_TMP=$TMP
# shellcheck source=topo.sh
source ./topo.sh

PREFIXES="ch30-s1 ch30-plus ch30-rt ch30-nl ch30-copp ch30-mq ch30-ops ch30-load ch30-gen ch30-ex1 ch30-ex2"
cleanup() {
	exec 7>&- 2>/dev/null
	jobs -p | xargs -r kill -INT 2>/dev/null
	sleep 0.5
	jobs -p | xargs -r kill -KILL 2>/dev/null
	topo_down
	ip netns del ch30ns0 2>/dev/null
	for p in $PREFIXES; do
		rm -rf "/var/run/dpdk/$p"
		rm -f /dev/hugepages/"$p"map_* 2>/dev/null
	done
	rm -rf "$TMP"
}
trap cleanup EXIT
trap 'exit 130' INT TERM

PASS=0; FAIL=0
check() {       # check "description" <test command...>
	local d=$1; shift
	if "$@"; then echo "  [PASS] $d"; PASS=$((PASS + 1))
	else echo "  [FAIL] $d"; FAIL=$((FAIL + 1)); fi
}
show() { echo "\$ $*" | sed "s#$HERE/##g; s#$TMP#\$TMP#g"; }
strip() { sed 's/\x1b\[[0-9;]*[A-Za-z]//g'; }
# value of key=... in the last line of $1 that matches $2
val() { grep "$2" "$1" | tail -1 | sed -n "s/.*[ :]$3=\([0-9]*\).*/\1/p"; }

make -s all || { echo "build failed"; exit 1; }
STAGES=${*:-1 2 3 copp 4 5 ex}
EAL="--no-pci --no-huge"

# ===================================================================== 1
stage1() {
	echo "################ Stage 1: the ch10 responder on net_tap (recap)"
	ip netns add ch30ns0 && ip netns exec ch30ns0 ip link set lo up
	local N0="ip netns exec ch30ns0" L=$TMP/s1.log
	show "$N0 ./responder -l 1 $EAL -m 128 --file-prefix=ch30-s1 --vdev=net_tap0,iface=ch30tap1 -- 10.30.0.2 &"
	timeout -s INT -k 5 20 $N0 stdbuf -oL ./responder -l 1 $EAL -m 128 \
		--file-prefix=ch30-s1 --vdev=net_tap0,iface=ch30tap1 -- 10.30.0.2 > "$L" 2>&1 &
	local pid=$!
	for _ in $(seq 100); do $N0 ip link show ch30tap1 >/dev/null 2>&1 && break; sleep 0.1; done
	show "$N0 ip addr add 10.30.0.1/24 dev ch30tap1; ip link set ch30tap1 up"
	$N0 ip addr add 10.30.0.1/24 dev ch30tap1; $N0 ip link set ch30tap1 up; sleep 0.5
	show "$N0 python3 -I udp_client.py 10.30.0.2 9000 5"
	$N0 python3 -I udp_client.py 10.30.0.2 9000 5 | tee "$TMP/s1u"
	show "$N0 python3 -I icmp_ping.py 10.30.0.2 3"
	$N0 python3 -I icmp_ping.py 10.30.0.2 3 | tee "$TMP/s1p"
	show "$N0 ip neigh show dev ch30tap1"
	$N0 ip neigh show dev ch30tap1
	kill -INT $pid; wait $pid
	echo "--- responder output"; strip < "$L"
	echo "--- acceptance"
	check "5 UDP echoes answered" grep -q "5 echoed" "$TMP/s1u"
	check "3 pings answered" grep -q "3 received" "$TMP/s1p"
	check "counters: arp_replies>=1 icmp_echo=3 udp_echo=5" \
		grep -Eq "arp_replies=[1-9].*icmp_echo=3 udp_echo=5" "$L"
	ip netns del ch30ns0
}

# ===================================================================== 2
stage2_run() {   # $1 = label, rest = responder_plus options
	local label=$1; shift
	local N0="ip netns exec ch30ns0" L=$TMP/s2$label.log
	ip netns add ch30ns0 && $N0 ip link set lo up
	echo
	echo "======== stage 2, run $label: $*"
	show "$N0 ./responder_plus -l 0-1 $EAL -m 128 --file-prefix=ch30-plus --vdev=net_tap0,iface=ch30tap2 -- --ip 10.30.3.2 --age-ms 1500 $* &"
	timeout -s INT -k 5 20 $N0 stdbuf -oL ./responder_plus -l 0-1 $EAL -m 128 \
		--file-prefix=ch30-plus --vdev=net_tap0,iface=ch30tap2 -- \
		--ip 10.30.3.2 --age-ms 1500 "$@" > "$L" 2>&1 &
	local pid=$!
	for _ in $(seq 100); do $N0 ip link show ch30tap2 >/dev/null 2>&1 && break; sleep 0.1; done
	# accept gratuitous ARP so the kernel learns our MAC before any traffic
	$N0 sysctl -qw net.ipv4.conf.ch30tap2.arp_accept=1
	$N0 ip addr add 10.30.3.1/24 dev ch30tap2; $N0 ip link set ch30tap2 up
	sleep 1.5
	show "$N0 ip neigh show dev ch30tap2      # before any traffic"
	$N0 ip neigh show dev ch30tap2 | tee "$TMP/s2n$label"
	show "$N0 python3 -I udp_client.py 10.30.3.2 9000 3"
	$N0 python3 -I udp_client.py 10.30.3.2 9000 3 | tee "$TMP/s2u$label"
	show "$N0 python3 -I udp_client.py 10.30.3.2 9000 2 --size 3000   # 3 fragments each"
	$N0 python3 -I udp_client.py 10.30.3.2 9000 2 --size 3000 | tee "$TMP/s2b$label"
	show "$N0 python3 -I bad_ip.py ch30tap2 02:30:00:00:00:03 10.30.3.1 10.30.3.2"
	$N0 python3 -I bad_ip.py ch30tap2 02:30:00:00:00:03 10.30.3.1 10.30.3.2
	show "$N0 python3 -I icmp_ping.py 10.30.3.2 2"
	$N0 python3 -I icmp_ping.py 10.30.3.2 2
	show "sleep 2; $N0 python3 -I icmp_ping.py 10.30.3.2 2   # after the ARP entry aged out"
	sleep 2
	$N0 python3 -I icmp_ping.py 10.30.3.2 2
	kill -INT $pid; wait $pid
	echo "--- responder_plus output"; strip < "$L"
	ip netns del ch30ns0
}
stage2() {
	echo
	echo "################ Stage 2: ARP cache + aging, checksum offload/fallback, fragments"
	stage2_run A --frag reassemble
	stage2_run B --no-offload --frag drop
	echo "--- acceptance"
	check "gratuitous ARP: kernel knew 10.30.3.2 -> 02:30:00:00:00:03 before traffic" \
		grep -q "10.30.3.2 lladdr 02:30:00:00:00:03" "$TMP/s2nA"
	check "drop-on-miss policy: first datagram lost, then 2 echoed (run A)" \
		grep -q "3 x 32 B to 10.30.3.2:9000, 2 echoed" "$TMP/s2uA"
	check "run A uses TX checksum offload only (hw_cksum>0 sw_cksum=0)" \
		grep -Eq "hw_cksum=[1-9][0-9]* sw_cksum=0 " "$TMP/s2A.log"
	check "run B uses the software fallback only (hw_cksum=0 sw_cksum>0)" \
		grep -Eq "hw_cksum=0 sw_cksum=[1-9]" "$TMP/s2B.log"
	check "reassemble policy: 2 x 3000-byte datagrams echoed (run A)" \
		grep -q "2 echoed" "$TMP/s2bA"
	check "drop policy: 0 of 2 echoed and frag_drop=6 (run B)" \
		bash -c "grep -q '0 echoed' $TMP/s2bB && grep -q 'frag_drop=6 ' $TMP/s2B.log"
	check "ARP aging ran (arp_aged>=1 in both runs)" \
		bash -c "grep -Eq 'arp_aged=[1-9]' $TMP/s2A.log && grep -Eq 'arp_aged=[1-9]' $TMP/s2B.log"
	check "3 malformed IPv4 headers dropped, not echoed (bad_ip=3 in both runs)" \
		bash -c "grep -q 'bad_ip=3 ' $TMP/s2A.log && grep -q 'bad_ip=3 ' $TMP/s2B.log"
}

# ===================================================================== 3
start_router() {   # $1 = binary, $2 = prefix, $3 = queues, rest = extra router args
	local bin=$1 pfx=$2 nq=$3; shift 3
	local M0 M1 qa="" lc="0-1"
	M0=$(wire_mac ch30a); M1=$(wire_mac ch30c)
	[ "$nq" -gt 1 ] && qa=",qpairs=$nq,fanout_mode=hash" && lc="0-$nq"
	rm -f "$TMP/ctl"; mkfifo "$TMP/ctl"; exec 7<>"$TMP/ctl"
	RARGS="-l $lc $EAL -m 256 --file-prefix=$pfx \
--vdev=net_af_packet0,iface=ch30a$qa,ignore_outgoing=1 \
--vdev=net_af_packet1,iface=ch30c$qa,ignore_outgoing=1 \
--vdev=net_tap0,iface=ch30tap0,mac=$M0 --vdev=net_tap1,iface=ch30tap1,mac=$M1 \
-- --ip0 10.30.1.1 --ip1 10.30.2.1 $*"
	show "$R ./$bin $RARGS < \$TMP/ctl &" | sed 's/mac=[0-9a-f:]*/mac=<wire MAC>/g'
	# shellcheck disable=SC2086
	timeout -s INT -k 5 60 $R stdbuf -oL ./$bin $RARGS < "$TMP/ctl" > "$TMP/$pfx.log" 2>&1 &
	RPID=$!
	taps_up
	sleep 1
}
stop_router() {
	echo quit >&7; exec 7>&-
	wait "$RPID"
}
shell() { echo "$*" >&7; sleep "${SHELL_WAIT:-0.4}"; }

stage3() {
	echo
	echo "################ Stage 3: the two-port router next to the kernel"
	topo_up || { echo "topology failed"; return; }
	show "topo_up   # netns ch30nsr/ch30ns1/ch30ns2, veths ch30a-ch30b, ch30c-ch30d (see topo.sh)"
	show "$N1 python3 -I vethtool.py ch30b off; $N2 python3 -I vethtool.py ch30d off"
	$N1 python3 -I vethtool.py ch30b off; $N2 python3 -I vethtool.py ch30d off
	start_router router ch30-rt 1
	local L=$TMP/ch30-rt.log
	echo "--- T1 ping the router's address (served by the kernel through the tap)"
	show "$N1 python3 -I icmp_ping.py 10.30.1.1 3"
	$N1 python3 -I icmp_ping.py 10.30.1.1 3 | tee "$TMP/t1"
	echo "--- T2 100 UDP datagrams ns1 -> ns2 through the fast path"
	show "$N2 python3 -I sink.py ch30d 9000 3 --expect 100 &"
	$N2 python3 -I sink.py ch30d 9000 3 --expect 100 > "$TMP/t2s" &
	local sp=$!; sleep 0.5
	show "$N1 python3 -I udp_client.py 10.30.2.2 9000 100 --no-reply --gap 0.001"
	$N1 python3 -I udp_client.py 10.30.2.2 9000 100 --no-reply --gap 0.001
	wait $sp; cat "$TMP/t2s"
	echo "--- T3 TTL=1 -> ICMP time exceeded; T4 no route -> net unreachable; T5 dead host -> host unreachable"
	show "$N1 python3 -I udp_client.py 10.30.2.2 9000 1 --no-reply --ttl 1 --icmp"
	$N1 python3 -I udp_client.py 10.30.2.2 9000 1 --no-reply --ttl 1 --icmp | tee "$TMP/t3"
	show "$N1 python3 -I udp_client.py 10.30.77.7 9000 1 --no-reply --icmp"
	$N1 python3 -I udp_client.py 10.30.77.7 9000 1 --no-reply --icmp | tee "$TMP/t4"
	show "$N1 python3 -I udp_client.py 10.30.2.77 9000 1 --no-reply --icmp --timeout 2"
	$N1 python3 -I udp_client.py 10.30.2.77 9000 1 --no-reply --icmp --timeout 2 | tee "$TMP/t5"
	echo "--- T6 TCP to the router's address is served by the kernel"
	show "$R python3 -I tcp_check.py serve 8030 3 &"
	$R python3 -I tcp_check.py serve 8030 3 & local tp=$!; sleep 0.3
	show "$N1 python3 -I tcp_check.py connect 10.30.1.1 8030"
	$N1 python3 -I tcp_check.py connect 10.30.1.1 8030 | tee "$TMP/t6"
	wait $tp
	echo "--- T7 netlink sync: a kernel route appears in, and leaves, the LPM"
	show "$N1 python3 -I udp_client.py 10.30.99.1 9000 1 --no-reply --icmp     # before"
	$N1 python3 -I udp_client.py 10.30.99.1 9000 1 --no-reply --icmp | tee "$TMP/t7a"
	show "$R ip route add 10.30.99.0/24 via 10.30.2.2 dev ch30tap1"
	$R ip route add 10.30.99.0/24 via 10.30.2.2 dev ch30tap1; sleep 0.3
	show "$N1 python3 -I udp_client.py 10.30.99.1 9000 1 --no-reply --icmp     # with the route"
	$N1 python3 -I udp_client.py 10.30.99.1 9000 1 --no-reply --icmp | tee "$TMP/t7b"
	show "$R ip route del 10.30.99.0/24"
	$R ip route del 10.30.99.0/24; sleep 0.3
	show "$N1 python3 -I udp_client.py 10.30.99.1 9000 1 --no-reply --icmp     # after"
	$N1 python3 -I udp_client.py 10.30.99.1 9000 1 --no-reply --icmp | tee "$TMP/t7c"
	shell "show routes"; shell "show neigh"; shell "show stats"
	show "python3 -I tel.py ch30-rt /capstone/routes"
	python3 -I tel.py ch30-rt /capstone/routes
	stop_router
	echo "--- router output"; strip < "$L"
	stage3_t8
	topo_down
	echo "--- acceptance"
	check "T1 3 pings to 10.30.1.1 answered (kernel, via tap)" grep -q "3 received" "$TMP/t1"
	check "T2 100/100 arrive in ns2 with TTL 63 and valid IP+UDP checksums" grep -q "PASS" "$TMP/t2s"
	check "T2+T5 parked packets: 10.30.2.2 resolved and flushed, 10.30.2.77 timed out" \
		grep -q "final: .*pend_queued=2 pend_flushed=1 pend_timeout=1 " "$L"
	check "T3 TTL=1 -> ICMP time exceeded from 10.30.1.1" grep -q "type 11 code 0.*from 10.30.1.1" "$TMP/t3"
	check "T4 10.30.77.7 -> ICMP net unreachable" grep -q "type 3 code 0.*from 10.30.1.1" "$TMP/t4"
	check "T5 10.30.2.77 (no ARP reply) -> host unreachable after 1 s" grep -q "type 3 code 1" "$TMP/t5"
	check "T6 TCP connect to 10.30.1.1:8030 served by the kernel" grep -q "hello from the Linux kernel" "$TMP/t6"
	check "T7 before: net unreachable; with route: delivered (ns2 port unreachable); after: net unreachable" \
		bash -c "grep -q 'code 0 (net' $TMP/t7a && grep -q 'from 10.30.99.1' $TMP/t7b && grep -q 'code 0 (net' $TMP/t7c"
	check "T7 route freed after an RCU grace period" grep -q "freed after a .* us grace period" "$L"
	check "T8 netlink overrun (ENOBUFS) detected and resynced" \
		bash -c "grep -q 'ENOBUFS' $TMP/t8nl && grep -q 'resynced from a full dump' $TMP/t8nl"
	check "T8 after the route storm the LPM matches the kernel (100 of 100 storm routes)" \
		grep -q "kernel=100 lpm=100 match=yes" "$TMP/t8"
}

# T8: a route storm against a tiny netlink receive buffer. The router must
# notice the overrun (recv() -> ENOBUFS), re-dump, and end up with exactly the
# kernel's routes, including deletes it never saw as events.
stage3_t8() {
	local L=$TMP/t8nl B=$TMP/t8batch i
	echo "--- T8 route storm: 700 route events, 4 KB netlink buffer, sync thread slowed to 200 us per event"
	start_router router ch30-nl 1 --nl-rcvbuf 4096 --nl-delay-us 200
	{
		for i in $(seq 0 199); do echo "route add 10.31.$i.0/24 via 10.30.2.2 dev ch30tap1"; done
		for i in $(seq 0 199); do echo "route del 10.31.$i.0/24"; done
		for i in $(seq 0 199); do echo "route add 10.31.$i.0/24 via 10.30.2.2 dev ch30tap1"; done
		for i in $(seq 0 2 199); do echo "route del 10.31.$i.0/24"; done
	} > "$B"
	show "$R ip -batch \$TMP/t8batch   # add 200, del 200, add 200, del 100: 700 events in a few ms"
	$R ip -batch "$B"; sleep 2
	show "grep '^\[nl\]' router log; compare kernel and LPM"
	grep '^\[nl\]' "$TMP/ch30-nl.log" | tee "$L"
	local k
	k=$($R ip route show dev ch30tap1 | grep -c '^10\.31\.')
	python3 -I tel.py ch30-nl /capstone/routes | python3 -I -c "
import json, sys
r = json.load(sys.stdin)['/capstone/routes']
n = sum(1 for x in r if x.startswith('10.31.'))
print(f'kernel={$k} lpm={n} match={\"yes\" if n == $k else \"no\"}')" | tee "$TMP/t8"
	stop_router
}

# ===================================================================== CoPP
stage_copp() {
	echo
	echo "################ Stage 3b: control-plane policing under an ARP flood (5 rounds per mode)"
	topo_up || return
	$N1 python3 -I vethtool.py ch30b off >/dev/null; $N2 python3 -I vethtool.py ch30d off >/dev/null
	start_router router ch30-copp 1
	$N1 python3 -I icmp_ping.py 10.30.1.1 1 >/dev/null      # resolve neighbours
	$N1 python3 -I udp_client.py 10.30.2.2 9000 1 --no-reply >/dev/null; sleep 0.3
	echo "each round: 1 s ARP flood for 10.30.1.1 from ns1 + 1000 UDP datagrams ns1 -> ns2 at ~1 kpps"
	show "$N1 python3 -I arp_flood.py ch30b 10.30.1.1 1 & $N1 python3 -I udp_client.py 10.30.2.2 9000 1000 --no-reply --gap 0.001"
	local mode k
	: > "$TMP/copp.jsonl"
	for mode in on off; do
		shell "set copp $mode"
		for k in 1 2 3 4 5; do
			date +%s.%N > "$TMP/ta"
			python3 -I tel.py ch30-copp /capstone/stats > "$TMP/a.json"
			$N2 python3 -I sink.py ch30d 9000 2.2 > "$TMP/sink" &
			local sp=$!; sleep 0.3
			$N1 python3 -I arp_flood.py ch30b 10.30.1.1 1 > "$TMP/flood" &
			local fp=$!
			$N1 python3 -I udp_client.py 10.30.2.2 9000 1000 --no-reply --gap 0.001 > /dev/null
			wait $fp $sp
			sleep 0.3
			python3 -I tel.py ch30-copp /capstone/stats > "$TMP/b.json"
			date +%s.%N > "$TMP/tb"
			python3 -I - "$mode" "$TMP" >> "$TMP/copp.jsonl" <<'EOF'
import json, re, sys
mode, t = sys.argv[1], sys.argv[2]
a = json.load(open(t + "/a.json"))["/capstone/stats"]
b = json.load(open(t + "/b.json"))["/capstone/stats"]
d = {k: b[k] - a[k] for k in b if isinstance(b[k], int)}
dt = float(open(t + "/tb").read()) - float(open(t + "/ta").read())
flood = int(re.search(r": (\d+) ARP", open(t + "/flood").read()).group(1))
got = int(re.search(r": (\d+) datagrams", open(t + "/sink").read()).group(1))
print(json.dumps({"mode": mode, "flood": flood, "router_rx": d["rx_wire"],
      "imissed": d["wire0_imissed"], "punt_arp": d["punt_arp"],
      "copp_drop_arp": d["copp_drop_arp"], "inject": d["inject"],
      "tap_cpu_pct": round(100.0 * d["cyc_tap"] / b["tsc_hz"] / dt, 1),
      "stream_delivered": got}))
EOF
			tail -1 "$TMP/copp.jsonl"
		done
	done
	stop_router
	topo_down
	python3 -I copp_report.py "$TMP/copp.jsonl" | tee "$TMP/coppr"
	echo "--- acceptance"
	check "CoPP on: kernel gets only a trickle of ARP (median punt_arp < 1000 per round)" \
		grep -q "CHECK on_punt_small yes" "$TMP/coppr"
	check "CoPP on: the stream does better than with CoPP off, and tap I/O takes under half the lcore time it takes without CoPP" \
		grep -q "CHECK on_stream_ok yes" "$TMP/coppr"
}

# ===================================================================== 4
stage4() {
	echo
	echo "################ Stage 4: scale-out, af_packet fanout qpairs=2, 2 data lcores"
	topo_up || return
	$N1 python3 -I vethtool.py ch30b off >/dev/null; $N2 python3 -I vethtool.py ch30d off >/dev/null
	start_router router_mq ch30-mq 2
	local L=$TMP/ch30-mq.log
	show "$N1 python3 -I icmp_ping.py 10.30.1.1 2"
	$N1 python3 -I icmp_ping.py 10.30.1.1 2
	show "$N2 python3 -I sink.py ch30d 9000 4 --expect 1000 &"
	$N2 python3 -I sink.py ch30d 9000 4 --expect 1000 > "$TMP/s4s" &
	local sp=$!; sleep 0.5
	show "$N1 python3 -I udp_client.py 10.30.2.2 9000 1000 --no-reply --flows 40 --sport 10000 --gap 0.0005"
	$N1 python3 -I udp_client.py 10.30.2.2 9000 1000 --no-reply --flows 40 --sport 10000 --gap 0.0005
	wait $sp; cat "$TMP/s4s"
	shell "show stats"
	show "python3 -I tel.py ch30-mq /capstone/stats"
	python3 -I tel.py ch30-mq /capstone/stats | tee "$TMP/s4t"
	stop_router
	echo "--- router_mq output"; strip < "$L"
	topo_down
	echo "--- acceptance"
	check "1000/1000 datagrams of 40 flows arrive with TTL 63 and valid checksums" grep -q "PASS" "$TMP/s4s"
	check "both data lcores forwarded traffic" \
		bash -c "[ \$(grep -c 'final: lcore[12] (queue [01]): rx_wire=[1-9]' $L) -eq 2 ]"
	check "every test flow stayed on one lcore (flows seen by more than one lcore: 0)" \
		grep -q "final: test flows seen by more than one lcore: 0" "$L"
}

# ===================================================================== 5
stage5() {
	echo
	echo "################ Stage 5: operability (telemetry, dumpcap) and a memif load test"
	bash ./ops_and_load.sh
}

# ===================================================================== exercises
stage_ex() {
	echo
	echo "################ Exercise solutions (built from router.c + solutions/*.patch)"
	make -s solutions || { echo "solutions failed to build"; return; }
	topo_up || return
	$N1 python3 -I vethtool.py ch30b off >/dev/null; $N2 python3 -I vethtool.py ch30d off >/dev/null
	start_router router_ex1 ch30-ex1 1
	$N1 python3 -I udp_client.py 10.30.77.7 9000 3 --no-reply >/dev/null
	$N2 python3 -I udp_client.py 10.30.88.8 9000 2 --no-reply >/dev/null
	sleep 0.3
	show "python3 -I tel.py ch30-ex1 /capstone/stats | (no_route keys only)"
	python3 -I tel.py ch30-ex1 /capstone/stats | grep -o '"no_route[a-z0-9_]*": [0-9]*' | tee "$TMP/ex1"
	stop_router
	topo_down
	check "exercise 1: no_route_port0=3 and no_route_port1=2 in /capstone/stats" \
		bash -c "grep -q '\"no_route_port0\": 3' $TMP/ex1 && grep -q '\"no_route_port1\": 2' $TMP/ex1"
	bash ./ex2_test.sh
}

for s in $STAGES; do
	case $s in
	1) stage1 ;; 2) stage2 ;; 3) stage3 ;; copp) stage_copp ;; 4) stage4 ;;
	5) stage5 ;; ex) stage_ex ;; *) echo "unknown stage $s" ;;
	esac
done
echo
echo "################ run.sh acceptance summary: $PASS passed, $FAIL failed (stage 5 and exercise 2 report their own)"
