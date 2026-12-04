#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-3-Clause
# Chapter 18: build and run every example, the prebuilt l3fwd in four lookup
# modes, dpdk-test-fib / dpdk-test-acl (built from app/ sources) and the
# exercise solutions.
#
# To refresh the captured output:
#     ./run.sh 2>&1 | tee expected_output.txt
#
# All runs: --no-pci, --no-huge, -m <= 256 for chapter code (l3fwd em mode
# needs -m 1024 of ordinary memory: its hash has 4M entries), unique
# --file-prefix=ch18-*, timeout -s INT. Only net_pcap vdevs are used: no
# veths, taps or hugepages. Timings come from a shared 4-vCPU VM and are
# printed as median (min, max) of 5 runs.
set -u
cd "$(dirname "$0")"

ENV_SH=${ENV_SH:-/tmp/claude-0/-home-user-ai-lab/fae9d2b5-bcbe-5be9-a4f0-08ae6c821ee6/scratchpad/dpdk-env.sh}
# shellcheck disable=SC1090
[ -f "$ENV_SH" ] && source "$ENV_SH"
: "${DPDK_SRC:?DPDK_SRC must point to the DPDK 26.11 source tree}"
E=$DPDK_SRC/build/examples

PREFIXES="ch18-dir ch18-lpm ch18-acl ch18-rcu ch18-l3 ch18-tf ch18-ta ch18-r100k ch18-dns ch18-rib"
GENERATED="in.pcap em.pcap out0_*.pcap out1_*.pcap acl_big_rule acl_big_trace l3fwd_*.log"
cleanup() {
	for p in $PREFIXES; do
		rm -rf "/var/run/dpdk/$p" "/run/dpdk/$p"
		rm -f /dev/hugepages/"$p"map_* 2>/dev/null
	done
	# shellcheck disable=SC2086
	rm -f $GENERATED
}
trap cleanup EXIT INT TERM

make -s all || { echo "build failed"; exit 1; }

# run <bin> <args...>: echo the command, run it bounded, strip ANSI colour
# codes and the EAL start-up lines (identical for every run)
run() {
	local bin=$1; shift
	echo
	echo "\$ $bin $*"
	timeout -s INT -k 5 30 stdbuf -oL "$bin" "$@" 2>&1 \
		| sed 's/\x1b\[[0-9;]*m//g' \
		| grep -v '^EAL: \(Detected\|Selected\|Multi-process\)'
	local rc=${PIPESTATUS[0]}
	[ "$rc" -ne 0 ] && echo "[exit status $rc]"
	return 0
}

EAL="--no-pci --no-huge -m 256"

echo "=== 1. DIR-24-8 x-ray: tbl24/tbl8 writes and lookup walks ==="
run ./dir24_visual -l 0 $EAL --file-prefix=ch18-dir

echo
echo "=== 2. LPM vs FIB vs RIB: same routes, same answers, memory, cost ==="
run ./lpm_fib -l 0 $EAL --file-prefix=ch18-lpm
echo
echo "--- 2b. the timings again with AVX-512 allowed (FIB vector lookup) ---"
run ./lpm_fib -l 0 $EAL --file-prefix=ch18-lpm --force-max-simd-bitwidth=512 -- perf

echo
echo "=== 3. ACL: 5-tuple fields, two categories, every classify algorithm ==="
run ./acl_5tuple -l 0 $EAL --file-prefix=ch18-acl
echo
echo "--- 3d. ACL timings again with --force-max-simd-bitwidth=512 ---"
run ./acl_5tuple -l 0 $EAL --file-prefix=ch18-acl --force-max-simd-bitwidth=512 -- perf

echo
echo "=== 4. Route updates during lookups: no RCU vs RCU (defer queue / sync), LPM and FIB ==="
for mode in none none-real dq sync fib-dq; do
	run ./route_update_rcu -l 0-1 $EAL --file-prefix=ch18-rcu -- $mode
done

echo
echo "=== 5. Prebuilt l3fwd on two net_pcap ports: lpm, fib, acl, em ==="
python3 -I gen_pcap.py in.pcap 1000          # UDP to 198.18.{0,1,2,3}.x
python3 -I solutions/mkpcap_em.py em.pcap 1000
echo "in.pcap: 1000 UDP packets, dst 198.18.{0..3}.x, sport 1000-1049, dport 2000-2006, ttl 64"
l3fwd() {   # l3fwd <mode> <mem> <rx pcap> [extra l3fwd args...]
	local mode=$1 mem=$2 pcap=$3; shift 3
	echo
	echo "\$ \$E/dpdk-l3fwd -l 1 --no-pci --no-huge -m $mem --file-prefix=ch18-l3 --log-level=lib.eal:error \\"
	echo "    --vdev=net_pcap0,rx_pcap=$pcap,tx_pcap=out0_$mode.pcap \\"
	echo "    --vdev=net_pcap1,rx_pcap=$pcap,tx_pcap=out1_$mode.pcap \\"
	echo "    -- -p 0x3 --config='(0,0,1),(1,0,1)' --lookup=${mode%%-*} $* \\"
	echo "       --parse-ptype --disable-rss --relax-rx-offload"
	timeout -s INT -k 5 4 "$E/dpdk-l3fwd" -l 1 --no-pci --no-huge -m "$mem" \
		--file-prefix=ch18-l3 --log-level=lib.eal:error \
		--vdev=net_pcap0,rx_pcap="$pcap",tx_pcap=out0_"$mode".pcap \
		--vdev=net_pcap1,rx_pcap="$pcap",tx_pcap=out1_"$mode".pcap \
		-- -p 0x3 --config='(0,0,1),(1,0,1)' --lookup="${mode%%-*}" "$@" \
		--parse-ptype --disable-rss --relax-rx-offload > l3fwd_"$mode".log 2>&1
	local rc=$?
	grep -E 'Adding route|L3FWDACL|^.[0-9]:|alg=|num_tries|L3FWD: Missing|error|Error|Cannot|failed' \
		l3fwd_"$mode".log | head -16
	echo "--- packets written per TX port (dst MAC, dst /24, TTL): count"
	python3 -I pcap_summary.py out0_"$mode".pcap out1_"$mode".pcap
	# 124 = stopped by timeout's SIGINT: the normal end of a forwarding run
	echo "[l3fwd exit status $rc$([ "$rc" -eq 124 ] && echo ': stopped by timeout -s INT, as intended')]"
}
echo
echo "--- why the vdev flags: lpm WITHOUT --relax-rx-offload and --parse-ptype ---"
neg() {   # neg <extra args...>: l3fwd lpm with only the given flags
	echo "\$ \$E/dpdk-l3fwd -l 1 --no-pci --no-huge -m 256 --file-prefix=ch18-l3 --log-level=lib.eal:error <2 pcap vdevs> \\"
	echo "    -- -p 0x3 --config='(0,0,1),(1,0,1)' --lookup=lpm $*"
	timeout -s INT -k 5 4 "$E/dpdk-l3fwd" -l 1 --no-pci --no-huge -m 256 --file-prefix=ch18-l3 \
		--log-level=lib.eal:error \
		--vdev=net_pcap0,rx_pcap=in.pcap,tx_pcap=out0_x.pcap \
		--vdev=net_pcap1,rx_pcap=in.pcap,tx_pcap=out1_x.pcap \
		-- -p 0x3 --config='(0,0,1),(1,0,1)' --lookup=lpm "$@" 2>&1 \
		| grep -E 'does not support|Cannot configure|ptype|requested Rx offloads|Warning: modified|exiting' | grep -v '^Port 1' \
		| sed 's/^Initializing port 0 ... //; s/^Creating queues.*Port 0 modified/Port 0 modified/' | head -8
	echo "[exit status ${PIPESTATUS[0]}]"
	rm -f out0_x.pcap out1_x.pcap
}
neg --disable-rss
neg --disable-rss --relax-rx-offload
echo
echo "--- --disable-rss is optional here: lpm WITHOUT it (l3fwd masks the RSS hash types itself) ---"
timeout -s INT -k 5 4 "$E/dpdk-l3fwd" -l 1 --no-pci --no-huge -m 256 --file-prefix=ch18-l3 \
	--log-level=lib.eal:error \
	--vdev=net_pcap0,rx_pcap=in.pcap,tx_pcap=out0_norss.pcap \
	--vdev=net_pcap1,rx_pcap=in.pcap,tx_pcap=out1_norss.pcap \
	-- -p 0x3 --config='(0,0,1),(1,0,1)' --lookup=lpm --parse-ptype --relax-rx-offload \
	> l3fwd_norss.log 2>&1
rc=$?
echo "\$ \$E/dpdk-l3fwd ...same EAL args and vdevs... -- -p 0x3 --config='(0,0,1),(1,0,1)' --lookup=lpm --parse-ptype --relax-rx-offload"
grep -oE 'Port [0-9] modified RSS hash function[^,]*,? ?requested:0x[0-9a-f]+ configured:0x?[0-9a-f]*' l3fwd_norss.log | head -2
python3 -I pcap_summary.py out0_norss.pcap out1_norss.pcap
echo "[l3fwd exit status $rc$([ "$rc" -eq 124 ] && echo ': stopped by timeout -s INT, as intended')]"
rm -f out0_norss.pcap out1_norss.pcap
echo
echo "--- the four lookup modes, all with --parse-ptype --disable-rss --relax-rx-offload ---"
l3fwd lpm 256 in.pcap
l3fwd fib 256 in.pcap
l3fwd acl 256 in.pcap --rule_ipv4=acl_rules_v4.txt --rule_ipv6=acl_rules_v6.txt
l3fwd em 1024 in.pcap
l3fwd em-hit 1024 em.pcap
echo
echo "--- l3fwd with -m 256 in em mode (the 4M-entry hash does not fit) ---"
timeout -s INT -k 5 4 "$E/dpdk-l3fwd" -l 1 --no-pci --no-huge -m 256 --file-prefix=ch18-l3 \
	--log-level=lib.eal:error \
	--vdev=net_pcap0,rx_pcap=in.pcap,tx_pcap=out0_x.pcap \
	--vdev=net_pcap1,rx_pcap=in.pcap,tx_pcap=out1_x.pcap \
	-- -p 0x3 --config='(0,0,1),(1,0,1)' --lookup=em --parse-ptype --disable-rss \
	--relax-rx-offload 2>&1 | grep -iE 'error|cannot|unable|fail' | head -3
rm -f out0_x.pcap out1_x.pcap

echo
echo "=== 6. dpdk-test-fib and dpdk-test-acl, built from \$DPDK_SRC/app ==="
# test-fib prints one "AVG ... add/delete" line per 10% of the routes; join
# each run of them onto one line, and drop the per-depth histogram
run ./dpdk-test-fib -l 0 $EAL --file-prefix=ch18-tf -- -n 10000 -l 100000 -g 8192 -c -d 0:0 \
	| grep -v 'depth /' | awk '
	function flush() { if (k != "") { print k " (cycles, per 10% of the routes):" v; k = ""; v = "" } }
	/^AVG (FIB|LPM) (add|delete) / { kk = $1 " " $2 " " $3; if (kk != k) { flush(); k = kk }; v = v " " $4; next }
	{ flush(); print }
	END { flush() }'
python3 -I gen_acl_input.py acl_big_rule acl_big_trace 2000 65536
echo
echo "acl_big_rule: 2000 random IPv4 5-tuple rules; acl_big_trace: 65536 packets"
for alg in scalar sse avx2 avx512x16; do
	run ./dpdk-test-acl -l 0 $EAL --file-prefix=ch18-ta -- --rulesf=acl_big_rule \
		--tracef=acl_big_trace --iter=5 --verbose=0 --alg=$alg | grep -E '^\$|search_ip5tuples|exit'
done
run ./dpdk-test-acl -l 0 $EAL --file-prefix=ch18-ta --force-max-simd-bitwidth=512 -- \
	--rulesf=acl_big_rule --tracef=acl_big_trace --iter=5 --verbose=0 --alg=avx512x32 \
	| grep -E '^\$|search_ip5tuples|exit'
run ./dpdk-test-acl -l 0 $EAL --file-prefix=ch18-ta -- --rulesf=acl_big_rule \
	--tracef=acl_big_trace --iter=5 --verbose=0 --alg=avx512x32 | grep -E '^\$|search_ip5tuples|exit'

echo
echo "=== 7. Exercise solutions ==="
run ./routes100k -l 0 $EAL --file-prefix=ch18-r100k
run ./dns_acl -l 0 --no-pci --no-huge -m 64 --file-prefix=ch18-dns
run ./rib_walk -l 0 --no-pci --no-huge -m 64 --file-prefix=ch18-rib
