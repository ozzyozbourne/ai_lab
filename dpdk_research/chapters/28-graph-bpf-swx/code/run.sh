#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-3-Clause
# Chapter 28: build and run every example and exercise solution.
# Refresh the captured output with:
#     ./run.sh 2>&1 | tee expected_output.txt
#
# All DPDK runs: --no-pci, --no-huge -m 128..640, a unique
# --file-prefix=ch28-*, bounded by timeout -s INT. Only virtual devices
# (net_null, net_pcap with pcap files) are used: nothing touches eth0, no
# interfaces are created. The trap removes runtime dirs, generated pcaps,
# generated SWX C/.so files and pcapng traces.
set -u
cd "$(dirname "$0")"

ENV_SH=${ENV_SH:-/tmp/claude-0/-home-user-ai-lab/fae9d2b5-bcbe-5be9-a4f0-08ae6c821ee6/scratchpad/dpdk-env.sh}
# shellcheck disable=SC1090
[ -f "$ENV_SH" ] && source "$ENV_SH"
: "${DPDK_SRC:?DPDK_SRC must point at the DPDK 26.11 source tree}"
E=$DPDK_SRC/build/examples           # prebuilt samples (not on PATH)
TMP=$(mktemp -d)                     # throwaway logs and cli variants

# Print long machine-specific paths as $DPDK_SRC and $TMP.
exec > >(sed -u -e "s#${DPDK_SRC}#\$DPDK_SRC#g" -e "s#${TMP}#\$TMP#g") 2>&1

PREFIXES="ch28-graph ch28-disp ch28-l3g ch28-l3gd ch28-bpf ch28-tp ch28-tpm ch28-swx ch28-swxrun ch28-dg ch28-ex1 ch28-ex2 ch28-ex3"
cleanup() {
	pkill -INT -f 'file-prefix=ch28-' 2>/dev/null
	for p in $PREFIXES; do
		rm -rf "/var/run/dpdk/$p" "/run/dpdk/$p"
		rm -f /dev/hugepages/"$p"map_* 2>/dev/null
	done
	rm -f o0.pcap o0b.pcap o1.pcap o1b.pcap tp_out.pcap swx_out0.pcap swx_out1.pcap \
	      route_out0.pcap route_out1.pcap macport_out0.pcap macport_out1.pcap \
	      dg0.pcap dg0b.pcap dg1.pcap dg1b.pcap ./*.pcapng solutions/*.dot \
	      graph_classcount.dot bpf.cmd bpf_m.cmd
	rm -rf swx/gen "$TMP"
	return 0
}
trap cleanup EXIT INT TERM

make -s all || { echo "build failed"; exit 1; }
mkdir -p swx/gen

# run <secs> <binary> <args...>: print the command, run it bounded, strip ANSI
run() {
	local secs=$1 bin=$2 a shown=""; shift 2
	for a in "$@"; do                # re-quote arguments that contain spaces
		case $a in *' '*) shown="$shown '$a'" ;; *) shown="$shown $a" ;; esac
	done
	echo
	echo "\$ $bin$shown"
	timeout -s INT -k 5 "$secs" stdbuf -oL "$bin" "$@" 2>&1 < /dev/null |
		sed 's/\x1b\[[0-9;]*[A-Za-z]//g' |
		grep -v '^EAL: \(Detected\|Multi-process\|Selected IOVA\)'
	local rc=${PIPESTATUS[0]}
	[ "$rc" -ne 0 ] && [ "$rc" -ne 124 ] && echo "[exit status $rc]"
	[ "$rc" -eq 124 ] && echo "[stopped by SIGINT from timeout after ${secs}s]"
	return 0
}

EAL="--no-pci --no-huge"

echo "########## 0. input pcaps"
python3 -I mkpcap.py route in.pcap 1000
python3 -I mkpcap.py bpf bpf_in.pcap 1000

echo; echo "########## 1. graph_mini: custom nodes, topological walk, stats, dot, pcap"
run 20 ./graph_mini -l 0 $EAL -m 128 --file-prefix=ch28-graph --vdev=net_null0
echo; echo "\$ cat graph_mini.dot"; cat graph_mini.dot
run 20 ./graph_mini -l 0 $EAL -m 128 --file-prefix=ch28-graph --vdev=net_null0 -- -p
echo; echo "\$ python3 pcapng_comments.py graph_mini_trace_*.pcapng"
python3 -I pcapng_comments.py graph_mini_trace_*.pcapng

echo; echo "########## 2. graph_dispatch: mcore dispatch model on lcores 1 and 2"
run 20 ./graph_dispatch -l 0-2 $EAL -m 128 --file-prefix=ch28-disp

echo; echo "########## 3. dpdk-l3fwd-graph (prebuilt) on two pcap ports"
echo "\$ $E/dpdk-l3fwd-graph -l 0,1 $EAL -m 640 --file-prefix=ch28-l3g --vdev=net_pcap0,rx_pcap=in.pcap,tx_pcap=o0.pcap,tx_pcap=o0b.pcap --vdev=net_pcap1,rx_pcap=in.pcap,tx_pcap=o1.pcap,tx_pcap=o1b.pcap -- -p 0x3 --config='(0,0,1),(1,0,1)'"
timeout -s INT -k 5 6 stdbuf -oL "$E/dpdk-l3fwd-graph" -l 0,1 $EAL -m 640 --file-prefix=ch28-l3g \
	--vdev=net_pcap0,rx_pcap=in.pcap,tx_pcap=o0.pcap,tx_pcap=o0b.pcap \
	--vdev=net_pcap1,rx_pcap=in.pcap,tx_pcap=o1.pcap,tx_pcap=o1b.pcap \
	-- -p 0x3 --config='(0,0,1),(1,0,1)' > "$TMP/l3g.log" 2>&1 < /dev/null
python3 -I statstable.py "$TMP/l3g.log" | grep -v '^EAL: \(Detected\|Multi-process\|Selected IOVA\)'
echo "[stopped by SIGINT from timeout after 6s]"
echo "\$ python3 mkpcap.py sum o0.pcap o0b.pcap o1.pcap o1b.pcap"
python3 -I mkpcap.py sum o0.pcap o0b.pcap o1.pcap o1b.pcap
echo; echo "--- same binary asked for the dispatch model:"
timeout -s INT -k 5 4 stdbuf -oL "$E/dpdk-l3fwd-graph" -l 0,1 $EAL -m 640 --file-prefix=ch28-l3gd \
	--vdev=net_pcap0,rx_pcap=in.pcap,tx_pcap=o0.pcap,tx_pcap=o0b.pcap \
	--vdev=net_pcap1,rx_pcap=in.pcap,tx_pcap=o1.pcap,tx_pcap=o1b.pcap \
	-- -p 0x3 --config='(0,0,1),(1,0,1)' --model dispatch 2>&1 < /dev/null |
	sed 's/\x1b\[[0-9;]*[A-Za-z]//g' | grep -i 'model'

echo; echo "########## 4. bpf_filter: raw eBPF, verifier, interpreter vs JIT, cBPF, Rx callback"
run 20 ./bpf_filter -l 0 $EAL -m 128 --file-prefix=ch28-bpf \
	--vdev=net_pcap0,rx_pcap=bpf_in.pcap,tx_pcap=/dev/null \
	--vdev=net_pcap1,rx_pcap=bpf_in.pcap,tx_pcap=/dev/null

echo; echo "########## 5. examples/bpf/t1.c: clang -> dpdk-validate-bpf -> testpmd bpf-load"
echo "\$ clang -O2 -target bpf -c \$DPDK_SRC/examples/bpf/t1.c -o t1_plain.o   # without the multiarch flags"
clang -O2 -target bpf -c "$DPDK_SRC/examples/bpf/t1.c" -o "$TMP/t1_plain.o" 2>&1 | head -4
echo "\$ clang -O2 -target bpf -D__x86_64__ -I/usr/include/x86_64-linux-gnu -c \$DPDK_SRC/examples/bpf/t1.c -o t1.o   # (done by make)"
echo "\$ llvm-objdump -d --no-show-raw-insn t1.o"
llvm-objdump -d --no-show-raw-insn t1.o | sed -n '/<entry>/,$p'
run 10 ./tools/dpdk-validate-bpf t1.o
run 10 ./tools/dpdk-validate-bpf --prog-arg='struct udp_headers *' t1.o
echo; echo "--- why the default fails: the validator's debugger, stopped at pc 17"
echo "\$ printf 'break 17\\ncontinue\\ninfo r1\\nquit\\n' | ./tools/dpdk-validate-bpf --debug t1.o"
printf 'break 17\ncontinue\ninfo r1\nquit\n' | timeout 10 ./tools/dpdk-validate-bpf --debug t1.o 2>&1
echo "\$ printf 'break 17\\ncontinue\\ninfo r1\\ncontinue\\nquit\\n' | ./tools/dpdk-validate-bpf --debug --prog-arg='struct udp_headers *' t1.o"
printf 'break 17\ncontinue\ninfo r1\ncontinue\nquit\n' | timeout 10 ./tools/dpdk-validate-bpf --debug --prog-arg='struct udp_headers *' t1.o 2>&1
printf 'bpf-load rx 0 0 J ./t1.o\n' > bpf.cmd
echo; echo "\$ cat bpf.cmd"; cat bpf.cmd
run 6 dpdk-testpmd -l 0-1 $EAL -m 256 --file-prefix=ch28-tp \
	--vdev=net_pcap0,rx_pcap=bpf_in.pcap,tx_pcap=tp_out.pcap \
	-- --total-num-mbufs=8192 --no-flush-rx --cmdline-file=bpf.cmd --stats-period 2 --forward-mode=io
echo "\$ python3 mkpcap.py sum tp_out.pcap"
python3 -I mkpcap.py sum tp_out.pcap
echo; echo "--- the same object with flag M (argument = struct rte_mbuf *): refused"
printf 'bpf-load rx 0 0 JM ./t1.o\n' > bpf_m.cmd
timeout -s INT -k 5 4 stdbuf -oL dpdk-testpmd -l 0-1 $EAL -m 256 --file-prefix=ch28-tpm \
	--vdev=net_pcap0,rx_pcap=bpf_in.pcap,tx_pcap=/dev/null \
	-- --total-num-mbufs=8192 --no-flush-rx --cmdline-file=bpf_m.cmd --stats-period 3 --forward-mode=io 2>&1 < /dev/null |
	grep -E 'bpf|BPF|^[0-9-]+:' | head -6

echo; echo "########## 6. SWX pipeline"
mkdir -p swx/gen
echo "--- 6a. dpdk-pipeline runs swx/l2fwd.spec (codegen -> libbuild -> build lib -> thread)"
(RTE_INSTALL_DIR=$DPDK_SRC timeout -s INT -k 5 7 stdbuf -oL "$E/dpdk-pipeline" -l 0,1 $EAL -m 256 \
	--file-prefix=ch28-swx -- -p 18628 -s swx/l2fwd_pcap.cli > "$TMP/swx.log" 2>&1 < /dev/null) &
BG=$!
sleep 2
echo "\$ RTE_INSTALL_DIR=\$DPDK_SRC $E/dpdk-pipeline -l 0,1 $EAL -m 256 --file-prefix=ch28-swx -- -p 18628 -s swx/l2fwd_pcap.cli &"
echo "\$ python3 swx_cli.py 18628 'pipeline PIPELINE0 stats'     # the CLI telnet would give you"
python3 -I swx_cli.py 18628 "pipeline PIPELINE0 stats"
wait $BG    # (a bare 'wait' would also wait for the output filter)
cat "$TMP/swx.log" | grep -v '^EAL: \(Detected\|Multi-process\|Selected IOVA\)' | grep -v '^;'
echo "\$ ls swx/gen"; ls swx/gen
echo "\$ python3 mkpcap.py sum swx_out0.pcap swx_out1.pcap"
python3 -I mkpcap.py sum swx_out0.pcap swx_out1.pcap
echo; echo "--- 6b. swx_run: the same flow by hand, for swx/route.spec"
echo "(first without RTE_INSTALL_DIR: the generated C needs an uninstalled header)"
(unset RTE_INSTALL_DIR; run 30 ./swx_run -l 0 $EAL -m 256 --file-prefix=ch28-swxrun)
echo; echo "(now with RTE_INSTALL_DIR=\$DPDK_SRC)"
RTE_INSTALL_DIR=$DPDK_SRC run 30 ./swx_run -l 0 $EAL -m 256 --file-prefix=ch28-swxrun
echo "\$ python3 mkpcap.py sum route_out0.pcap route_out1.pcap"
python3 -I mkpcap.py sum route_out0.pcap route_out1.pcap
echo "\$ grep -c INSTR_ swx/gen/route.c; grep -o 'INSTR_HDR_EMIT[0-9]*_TX' swx/gen/route.c"
grep -c INSTR_ swx/gen/route.c; grep -o 'INSTR_HDR_EMIT[0-9]*_TX' swx/gen/route.c

echo; echo "########## 7. dpdk-graph (app/graph): from err=-22 to a working run"
DG="dpdk-graph -l 0-1 $EAL -m 640 --file-prefix=ch28-dg"
DGV="--vdev=net_pcap0,rx_pcap=in.pcap,tx_pcap=dg0.pcap,tx_pcap=dg0b.pcap --vdev=net_pcap1,rx_pcap=in.pcap,tx_pcap=dg1.pcap,tx_pcap=dg1b.pcap"
DG1="--vdev=net_pcap0,rx_pcap=in.pcap,tx_pcap=dg0.pcap --vdev=net_pcap1,rx_pcap=in.pcap,tx_pcap=dg1.pcap"
sed 's#pcap_file /tmp/output.pcap#pcap_file ./dg_trace#' "$DPDK_SRC/app/graph/examples/l2fwd_pcap.cli" > "$TMP/a.cli"
sed 's/coremask 0xff/coremask 0x3/' "$TMP/a.cli" > "$TMP/b.cli"
sed 's/txq 8/txq 2/' "$TMP/b.cli" > "$TMP/c.cli"
echo "--- 7a. shipped examples/l2fwd_pcap.cli (only pcap_file moved), one tx_pcap per port"
run 10 $DG $DG1 -- -s "$TMP/a.cli"
echo "--- 7b. coremask 0xff -> 0x3"
run 10 $DG $DG1 -- -s "$TMP/b.cli"
echo "--- 7c. txq 8 -> 2 and two tx_pcap= per port"
run 10 $DG $DGV -- -s "$TMP/c.cli"
echo "--- 7d. dgraph/l2fwd_pcap_fixed.cli (also: mempool buffers 8192 -> 10240 bytes)"
timeout -s INT -k 5 6 stdbuf -oL $DG $DGV -- -s dgraph/l2fwd_pcap_fixed.cli > "$TMP/dg.log" 2>&1 < /dev/null
echo "\$ $DG $DGV -- -s dgraph/l2fwd_pcap_fixed.cli"
python3 -I statstable.py "$TMP/dg.log" | grep -v '^EAL: \(Detected\|Multi-process\|Selected IOVA\)'
echo "[stopped by SIGINT from timeout after 6s]"
echo "\$ python3 mkpcap.py sum dg0.pcap dg1.pcap"
python3 -I mkpcap.py sum dg0.pcap dg1.pcap
echo "\$ python3 pcapng_comments.py dg_trace_*.pcapng | tail -2"
python3 -I pcapng_comments.py dg_trace_*.pcapng | tail -2

echo; echo "########## 8. exercise solutions"
echo "--- Exercise 1: per-class counter node (ctx counters; -x also bumps the xstats)"
(cd solutions && run 20 ./graph_classcount -l 0 $EAL -m 128 --file-prefix=ch28-ex1 --vdev=net_null0)
(cd solutions && run 20 ./graph_classcount -l 0 $EAL -m 128 --file-prefix=ch28-ex1 --vdev=net_null0 -- -x)
echo "--- Exercise 2: TTL < 5 eBPF filter"
run 20 ./solutions/bpf_ttl -l 0 $EAL -m 128 --file-prefix=ch28-ex2 \
	--vdev=net_pcap0,rx_pcap=bpf_in.pcap,tx_pcap=/dev/null
echo "--- Exercise 3: SWX exact-match table rewriting the destination MAC per input port"
(RTE_INSTALL_DIR=$DPDK_SRC timeout -s INT -k 5 7 "$E/dpdk-pipeline" -l 0,1 $EAL -m 256 \
	--file-prefix=ch28-ex3 -- -p 18629 -s solutions/swx_macport/macport.cli > "$TMP/ex3.log" 2>&1 < /dev/null) &
BG=$!
sleep 2
echo "\$ python3 swx_cli.py 18629 'pipeline PIPELINE0 stats'"
python3 -I swx_cli.py 18629 "pipeline PIPELINE0 stats" | sed -n '/Tables:/,/Learner/p'
wait $BG    # (a bare 'wait' would also wait for the output filter)
echo "\$ python3 mkpcap.py sum macport_out0.pcap macport_out1.pcap"
python3 -I mkpcap.py sum macport_out0.pcap macport_out1.pcap
echo; echo "########## done"
