#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-3-Clause
# Chapter 23: build and run every example and the exercise solutions.
# To refresh the captured output:
#     ./run.sh 2>&1 | tee expected_output.txt
#
# All DPDK runs: --no-pci, --no-huge -m 64..128, a unique
# --file-prefix=ch23-*, bounded by timeout -s INT. Ports are virtual:
# net_toy (our own PMD, compiled into my_pmd), net_null, net_tap
# (interface ch23tap1, removed by the PMD when the port closes) and
# net_ring. Nothing here binds, unbinds or touches eth0: the PCI part is
# read-only.
set -u
cd "$(dirname "$0")"

ENV_SH=${ENV_SH:-/tmp/claude-0/-home-user-ai-lab/fae9d2b5-bcbe-5be9-a4f0-08ae6c821ee6/scratchpad/dpdk-env.sh}
# shellcheck disable=SC1090
[ -f "$ENV_SH" ] && source "$ENV_SH"

PREFIXES="ch23-sim ch23-toy ch23-toyx ch23-toybad ch23-knob ch23-sol2"
cleanup() {
	for p in $PREFIXES; do
		rm -rf "/var/run/dpdk/$p" "/run/dpdk/$p"
		rm -f /dev/hugepages/"$p"map_* 2>/dev/null
	done
	ip link del ch23tap1 2>/dev/null
	rm -f features.json
	return 0
}
trap cleanup EXIT INT TERM

make -s all || { echo "build failed"; exit 1; }

# run <secs> <binary> <args...>: print the command, run it bounded, strip ANSI
run() {
	local secs=$1 bin=$2; shift 2
	echo
	echo "\$ $bin $*"
	timeout -s INT -k 5 "$secs" stdbuf -oL "$bin" "$@" 2>&1 |
		sed 's/\x1b\[[0-9;]*m//g'
	local rc=${PIPESTATUS[0]}
	[ "$rc" -ne 0 ] && [ "$rc" -ne 124 ] && echo "[exit status $rc]"
	[ "$rc" -eq 124 ] && echo "[stopped by SIGINT from timeout after ${secs}s]"
	return 0
}

EAL="--no-pci --no-huge -m 128"

echo "########## 1. desc_ring_sim: live ring on 2 lcores + deterministic model"
run 30 ./desc_ring_sim -l 0-1 $EAL --file-prefix=ch23-sim

echo; echo "########## 2. my_pmd: the net_toy PMD and an app that drives it"
run 20 ./my_pmd -l 0 $EAL --file-prefix=ch23-toy --vdev=net_toy0,pattern=0xab

echo; echo "########## 3. my_pmd with a devarg net_toy does not know"
run 20 ./my_pmd -l 0 $EAL --file-prefix=ch23-toybad --vdev=net_toy0,colour=red

echo; echo "########## 4. is net_toy visible to dpdk-pmdinfo.py?"
echo "\$ nm my_pmd | grep -E 'this_pmd_namenet_(toy|null)|net_toy_param'"
nm my_pmd | grep -E 'this_pmd_namenet_(toy|null)|net_toy_param'
echo "\$ dpdk-pmdinfo.py my_pmd | (names only)"
timeout 20 python3 "$DPDK_SRC/usertools/dpdk-pmdinfo.py" ./my_pmd 2>&1 |
	python3 -I -c 'import json,sys; d=json.load(sys.stdin); print(len(d), "PMDs:", " ".join(sorted(x["name"] for x in d)))'

echo; echo "########## 5. knobs_probe: physical-port knobs on three virtual PMDs"
run 20 ./knobs_probe -l 0 $EAL --file-prefix=ch23-knob \
	--vdev=net_null0 --vdev=net_tap0,iface=ch23tap1 --vdev=net_ring0

echo; echo "########## 6. nic_features.py: parse doc/guides/nics/features/*.ini"
echo "\$ python3 -I nic_features.py \$DPDK_SRC/doc/guides/nics/features > features.json"
python3 -I nic_features.py "$DPDK_SRC/doc/guides/nics/features" > features.json
echo "features.json: $(wc -c < features.json) bytes"
# the chapter page loads the same data from ../features_data.js
python3 -I nic_features.py "$DPDK_SRC/doc/guides/nics/features" \
	--js ../features_data.js 2>/dev/null

echo; echo "########## 7. dpdk-devbind.py --status (read-only), then the same from sysfs"
echo "\$ python3 \$DPDK_SRC/usertools/dpdk-devbind.py --status"
timeout 20 python3 "$DPDK_SRC/usertools/dpdk-devbind.py" --status 2>&1 | head -20
echo "[exit status ${PIPESTATUS[0]}]"
echo "\$ ./pci_status.sh"
./pci_status.sh

echo; echo "########## 8. solutions"
echo "--- exercise 1: net_toy with driver xstats (my_pmd.c built with -DTOY_XSTATS)"
run 20 ./my_pmd_xstats -l 0 $EAL --file-prefix=ch23-toyx \
	--vdev=net_toy0,pattern=0x11,rate=6 --log-level=lib.eal:error
echo; echo "--- exercise 2: fewest doorbells at 80% load without extra imissed"
echo "\$ ./solutions/min_doorbells.sh"
./solutions/min_doorbells.sh
