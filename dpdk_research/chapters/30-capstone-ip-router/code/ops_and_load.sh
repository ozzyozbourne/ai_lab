#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-3-Clause
# ops_and_load.sh - capstone stage 5: operate the router, then load it.
#
# Part A (operability): the stage 3 router runs as a HUGEPAGE primary
#   (-m 128: dpdk-dumpcap is a secondary process and can only attach to a
#   primary whose memory is in shared hugepage files) with --pdump. We query
#   /capstone/stats with dpdk-telemetry.py, capture 10 routed packets with
#   dpdk-dumpcap and drive the shell.
# Part B (load): the router's wire 0 is a memif (server) fed by a testpmd
#   txonly peer (client), wire 1 is net_null (a sink). 5 runs; in each we
#   read /capstone/stats twice, 1 s apart, after 2 s of warm-up.
#   We report median, min and max (ch22 method).
#
# Called by run.sh (stage 5) or on its own. Prefixes ch30-ops, ch30-load,
# ch30-gen; the trap removes netns, runtime dirs and hugepage files.
set -u
cd "$(dirname "$0")"
ENV_SH=${ENV_SH:-/tmp/claude-0/-home-user-ai-lab/fae9d2b5-bcbe-5be9-a4f0-08ae6c821ee6/scratchpad/dpdk-env.sh}
# shellcheck disable=SC1090
[ -f "$ENV_SH" ] && source "$ENV_SH"
OWN_TMP=0
TMP=${CH30_TMP:-}
if [ -z "$TMP" ] || [ ! -d "$TMP" ]; then TMP=$(mktemp -d /tmp/ch30.XXXXXX); OWN_TMP=1; fi
T5=$TMP/s5; mkdir -p "$T5"
source ./topo.sh

cleanup5() {
	exec 7>&- 2>/dev/null
	jobs -p | xargs -r kill -INT 2>/dev/null; sleep 0.5
	jobs -p | xargs -r kill -KILL 2>/dev/null
	topo_down
	for p in ch30-ops ch30-load ch30-gen; do
		rm -rf "/var/run/dpdk/$p"; rm -f /dev/hugepages/"$p"map_* 2>/dev/null
	done
	[ "$OWN_TMP" = 1 ] && rm -rf "$TMP"
}
trap cleanup5 EXIT
trap 'exit 130' INT TERM
P=0; F=0
check() { local d=$1; shift
	if "$@"; then echo "  [PASS] $d"; P=$((P + 1)); else echo "  [FAIL] $d"; F=$((F + 1)); fi; }
show() { echo "\$ $*" | sed "s#$TMP#\$TMP#g"; }
make -s router || exit 1

# ------------------------------------------------------------ Part A
echo "======== 5A: telemetry, dumpcap and the shell on a hugepage primary"
topo_up || exit 1
$N1 python3 -I vethtool.py ch30b off >/dev/null; $N2 python3 -I vethtool.py ch30d off >/dev/null
M0=$(wire_mac ch30a); M1=$(wire_mac ch30c)
BASE="-l 0-1 --no-pci -m 128 --file-prefix=ch30-ops \
--vdev=net_af_packet0,iface=ch30a,ignore_outgoing=1 --vdev=net_af_packet1,iface=ch30c,ignore_outgoing=1 \
--vdev=net_tap0,iface=ch30tap0,mac=$M0 --vdev=net_tap1,iface=ch30tap1,mac=$M1 \
-- --ip0 10.30.1.1 --ip1 10.30.2.1 --mbufs 2047 --no-shell"
echo "--- first attempt: the stage 3 router as it is (its netlink thread calls rte_thread_register)"
show "$R ./router $BASE &" | sed 's/mac=[0-9a-f:]*/mac=<wire MAC>/g'
# shellcheck disable=SC2086
timeout -s INT -k 5 15 $R stdbuf -oL ./router $BASE > "$T5/ops0.log" 2>&1 &
RP=$!
taps_up; sleep 1
show "$R dpdk-dumpcap --file-prefix=ch30-ops -D"
$R dpdk-dumpcap --file-prefix=ch30-ops -D > "$T5/dc0.txt" 2>&1
grep -v "^EAL: \(Detected\|Multi\|Selected\)" "$T5/dc0.txt"
kill -INT $RP; wait $RP
grep "^\[nl\]" "$T5/ops0.log"
rm -f /dev/hugepages/ch30-opsmap_*
echo "--- second attempt: --pdump (calls rte_pdump_init and leaves the netlink thread unregistered)"
rm -f "$T5/ctl"; mkfifo "$T5/ctl"; exec 7<>"$T5/ctl"
ARGS="-l 0-1 --no-pci -m 128 --file-prefix=ch30-ops \
--vdev=net_af_packet0,iface=ch30a,ignore_outgoing=1 --vdev=net_af_packet1,iface=ch30c,ignore_outgoing=1 \
--vdev=net_tap0,iface=ch30tap0,mac=$M0 --vdev=net_tap1,iface=ch30tap1,mac=$M1 \
-- --ip0 10.30.1.1 --ip1 10.30.2.1 --pdump --mbufs 2047"
show "$R ./router $ARGS < ctl &" | sed 's/mac=[0-9a-f:]*/mac=<wire MAC>/g'
# shellcheck disable=SC2086
timeout -s INT -k 5 40 $R stdbuf -oL ./router $ARGS < "$T5/ctl" > "$T5/ops.log" 2>&1 &
RP=$!
taps_up; sleep 1
show "ls /dev/hugepages | grep -c ch30-opsmap_"
ls /dev/hugepages | grep -c ch30-opsmap_
$N1 python3 -I udp_client.py 10.30.2.2 9000 5 --no-reply --gap 0.01 >/dev/null; sleep 0.3
# steady background traffic while we capture: 600 datagrams, ~2 ms apart
$N1 python3 -I udp_client.py 10.30.2.2 9000 600 --no-reply --gap 0.002 > /dev/null &
show "$R dpdk-dumpcap --file-prefix=ch30-ops -D"
$R dpdk-dumpcap --file-prefix=ch30-ops -D 2>&1 | grep -v "^EAL: \(Detected\|Multi\|Selected\)"
show "$R dpdk-dumpcap --file-prefix=ch30-ops --lcore=2 -i net_af_packet1 -c 10 -w \$TMP/routed.pcapng"
$R dpdk-dumpcap --file-prefix=ch30-ops --lcore=2 -i net_af_packet1 -c 10 \
	-w "$T5/routed.pcapng" 2>&1 | tr '\r' '\n' > "$T5/dc.txt"
grep -v "^EAL: \(Detected\|Multi\|Selected\)" "$T5/dc.txt"
show "python3 -I pcapng_summary.py \$TMP/routed.pcapng 4"
python3 -I pcapng_summary.py "$T5/routed.pcapng" 4 | tee "$T5/pc.txt"
wait %2 2>/dev/null
show "echo /capstone/stats | dpdk-telemetry.py -f ch30-ops"
echo /capstone/stats | dpdk-telemetry.py -f ch30-ops 2>&1 | tee "$T5/tel.txt"
echo "show stats" >&7; sleep 0.4
echo quit >&7; exec 7>&-
wait $RP
echo "--- router output"; sed 's/\x1b\[[0-9;]*[A-Za-z]//g' "$T5/ops.log"
topo_down
show "ls /dev/hugepages | grep -c ch30-opsmap_    # after a clean exit"
ls /dev/hugepages | grep -c ch30-opsmap_
echo "--- acceptance"
check "first attempt refused: a registered non-EAL thread disables multi-process" \
	grep -q "refused secondary attachment" "$T5/dc0.txt"
# -c 10 stops after the burst that reaches 10, so 11 or 12 can happen
check "dumpcap (secondary) captured >= 10 packets from the running router" \
	grep -Eq "received/dropped on interface 'net_af_packet1': [1-9][0-9]+/0" "$T5/dc.txt"
check "the captured packets are routed: TTL 63 out of wire 1" grep -q "ttl=63" "$T5/pc.txt"
check "/capstone/stats answers through dpdk-telemetry.py with fwd > 0" \
	grep -Eq '"fwd": [1-9]' "$T5/tel.txt"

# ------------------------------------------------------------ Part B
echo
echo "======== 5B: load test, testpmd txonly -> memif -> router -> net_null (5 runs)"
SOCK=$T5/memif.sock
ip netns add ch30nsr
RA="-l 0-1 --no-pci --no-huge -m 256 --file-prefix=ch30-load \
--vdev=net_memif0,role=server,socket=$SOCK,socket-abstract=no,mac=02:30:00:00:05:01 \
--vdev=net_null0,no-rx=1 --vdev=net_tap0,iface=ch30tap0 --vdev=net_tap1,iface=ch30tap1 \
-- --ip0 10.30.5.1 --ip1 10.30.6.1 --route 198.18.0.0/24,1 \
--neigh 198.18.0.2,1,02:00:00:00:00:02 --no-shell"
GA="-l 2-3 --no-pci --no-huge -m 256 --file-prefix=ch30-gen \
--vdev=net_memif0,role=client,socket=$SOCK,socket-abstract=no \
-- --total-num-mbufs=8192 --forward-mode=txonly --eth-peer=0,02:30:00:00:05:01 \
--tx-ip=198.18.0.1,198.18.0.2 --stats-period 1"
show "$R ./router $RA &"
show "dpdk-testpmd $GA &"
: > "$T5/load.jsonl"
for k in 1 2 3 4 5; do
	# shellcheck disable=SC2086
	timeout -s INT -k 5 20 $R stdbuf -oL ./router $RA > "$T5/load$k.log" 2>&1 &
	LP=$!
	for _ in $(seq 50); do [ -S "$SOCK" ] && break; sleep 0.1; done
	# shellcheck disable=SC2086
	timeout -s INT -k 5 20 stdbuf -oL dpdk-testpmd $GA > "$T5/gen$k.log" 2>&1 &
	GP=$!
	sleep 2
	python3 -I tel.py ch30-load /capstone/stats > "$T5/a.json"; date +%s.%N > "$T5/ta"
	sleep 1
	python3 -I tel.py ch30-load /capstone/stats > "$T5/b.json"; date +%s.%N > "$T5/tb"
	kill -INT $GP; wait $GP
	kill -INT $LP; wait $LP
	python3 -I - "$T5" >> "$T5/load.jsonl" <<'EOF'
import json, sys
t = sys.argv[1]
a = json.load(open(t + "/a.json"))["/capstone/stats"]
b = json.load(open(t + "/b.json"))["/capstone/stats"]
dt = float(open(t + "/tb").read()) - float(open(t + "/ta").read())
print(json.dumps({"fwd_mpps": round((b["fwd"] - a["fwd"]) / dt / 1e6, 3),
      "rx_mpps": round((b["rx_wire"] - a["rx_wire"]) / dt / 1e6, 3),
      "cyc_mean": b["cyc_per_pkt_mean"], "cyc_p50": b["cyc_per_pkt_p50"],
      "cyc_p99": b["cyc_per_pkt_p99"], "tx_drop": b["tx_drop"] - a["tx_drop"],
      "ns_per_pkt": round(b["cyc_per_pkt_mean"] * 1e9 / b["tsc_hz"], 1)}))
EOF
	echo "run $k: $(tail -1 "$T5/load.jsonl")"
done
echo "--- testpmd (generator), last statistics of run 5:"
sed 's/\x1b\[[0-9;]*[A-Za-z]//g' "$T5/gen5.log" | grep -E "Tx-pps|TX-packets" | tail -2
echo "--- router, run 5:"
grep -E "^(port|router|\[route\]|\[neigh\]|final)" "$T5/load5.log"
python3 -I - "$T5/load.jsonl" <<'EOF' | tee "$T5/loadr.txt"
import json, statistics, sys
rows = [json.loads(l) for l in open(sys.argv[1]) if l.strip()]
for k, d in [("fwd_mpps", "router forwarding rate, Mpps"), ("cyc_mean", "cycles per packet, mean"),
             ("ns_per_pkt", "ns per packet, mean"), ("cyc_p50", "cycles/packet p50 (log2 bucket)"),
             ("cyc_p99", "cycles/packet p99 (log2 bucket)")]:
    v = [r[k] for r in rows]
    print(f"{d:36s} median {statistics.median(v):>8} [min {min(v)} .. max {max(v)}]")
print("CHECK load_ok", "yes" if statistics.median(r["fwd_mpps"] for r in rows) > 0.1 else "no")
EOF
ip netns del ch30nsr
echo "--- acceptance"
check "memif load test: the router forwards (median > 0.1 Mpps over 5 runs)" \
	grep -q "CHECK load_ok yes" "$T5/loadr.txt"
echo "ops_and_load.sh: $P passed, $F failed"
