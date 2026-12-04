#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-3-Clause
# Chapter 27: build and run every example, the exercise solutions and the
# two perf tools built from app/. To refresh the captured output:
#     ./run.sh 2>&1 | tee expected_output.txt
#
# All DPDK runs: --no-pci, --no-huge -m 64..256, a unique
# --file-prefix=ch27-*, bounded by timeout -s INT. Devices are virtual
# (compress_zlib, dma_skeleton, event_sw, baseband_null, rawdev_skeleton,
# crypto_null, net_null). Nothing touches eth0, no interfaces are created,
# and the trap removes runtime dirs and generated files.
set -u
cd "$(dirname "$0")"

ENV_SH=${ENV_SH:-/tmp/claude-0/-home-user-ai-lab/fae9d2b5-bcbe-5be9-a4f0-08ae6c821ee6/scratchpad/dpdk-env.sh}
# shellcheck disable=SC1090
[ -f "$ENV_SH" ] && source "$ENV_SH"

PREFIXES="ch27-dmafwd ch27-comp ch27-dma ch27-dmaev ch27-bb ch27-ml ch27-census ch27-ex1 ch27-ex2 ch27-tool"
cleanup() {
	pkill -INT -f 'file-prefix=ch27-' 2>/dev/null
	for p in $PREFIXES; do
		rm -rf "/var/run/dpdk/$p" "/run/dpdk/$p"
		rm -f /dev/hugepages/"$p"map_* 2>/dev/null
	done
	rm -f deflate_l6.bin tools/input.txt tools/dma_res.csv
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
		sed 's/\x1b\[[0-9;]*m//g' | tr '\r' '\n' |
		grep -v '^EAL: \(Detected\|Multi-process\|Selected IOVA\)'
	local rc=${PIPESTATUS[0]}
	[ "$rc" -ne 0 ] && [ "$rc" -ne 124 ] && echo "[exit status $rc]"
	[ "$rc" -eq 124 ] && echo "[stopped by SIGINT from timeout after ${secs}s]"
	return 0
}

EAL="--no-pci --no-huge"

echo "########## 1. comp_roundtrip: stateless DEFLATE on compress_zlib"
run 20 ./comp_roundtrip -l 0 $EAL -m 128 --file-prefix=ch27-comp --vdev=compress_zlib0
echo
echo "\$ python3 -I -c 'zlib.decompress(deflate_l6.bin, wbits=-15)'   # independent decoder"
python3 -I -c "import zlib,sys; d=zlib.decompress(open('deflate_l6.bin','rb').read(), -15); print('python zlib (raw DEFLATE) decoded', len(d), 'bytes, starts', repr(d[:40]))"

echo; echo "########## 2. dma_copy: dmadev on dma_skeleton (worker thread on lcore 1)"
run 30 ./dma_copy -l 0-1 $EAL -m 128 --file-prefix=ch27-dma --vdev=dma_skeleton0,lcore=1

echo; echo "########## 3. dma_adapter: eventdev DMA adapter, OP_FORWARD, all software"
run 20 ./dma_adapter -l 0-2 $EAL -m 128 --file-prefix=ch27-dmaev \
	--vdev=event_sw0 --vdev=dma_skeleton0,lcore=2

echo; echo "########## 4. bbdev_null: baseband loopback, device and queue stats"
run 20 ./bbdev_null -l 0 $EAL -m 128 --file-prefix=ch27-bb --vdev=baseband_null0,max_nb_queues=2

echo; echo "########## 5. census: device count per class + rawdev self-test"
run 20 ./census -l 0 $EAL -m 128 --file-prefix=ch27-census \
	--vdev=crypto_null0 --vdev=compress_zlib0 --vdev=dma_skeleton0 --vdev=event_sw0 \
	--vdev=baseband_null0 --vdev=rawdev_skeleton0 --vdev=net_null0
echo; echo "# there is no ml_null driver in 26.11: the vdev name is rejected by EAL"
run 20 ./census -l 0 $EAL -m 128 --file-prefix=ch27-census --vdev=ml_null0
echo; echo "# per-device mldev call with zero ML devices (expected: SIGSEGV, exit 139)"
run 20 ./census -l 0 $EAL -m 128 --file-prefix=ch27-census -- unsafe

echo; echo "########## 6. ml_quantize: mldev type conversion without a device"
run 20 ./ml_quantize -l 0 $EAL -m 64 --file-prefix=ch27-ml

echo; echo "########## 7. solutions/two_vchans (exercise 1)"
run 20 ./solutions/two_vchans -l 0-3 $EAL -m 128 --file-prefix=ch27-ex1 \
	--vdev=dma_skeleton0,lcore=2 --vdev=dma_skeleton1,lcore=3

echo; echo "########## 8. solutions/dma_payload (exercise 2)"
run 30 ./solutions/dma_payload -l 0-1 $EAL -m 128 --file-prefix=ch27-ex2 \
	--vdev=dma_skeleton0,lcore=1

echo; echo "########## 9. perf tools built from app/ sources (one attempt each)"
echo "\$ make tools"
if make -s tools 2>&1 | tail -5; then :; fi
if [ -x tools/dpdk-test-dma-perf ]; then
	echo "tools/dpdk-test-dma-perf: built"
	echo
	echo "\$ tools/dpdk-test-dma-perf --config dma_perf.ini --result tools/dma_res.csv"
	timeout -s INT -k 5 40 tools/dpdk-test-dma-perf --config dma_perf.ini \
		--result tools/dma_res.csv > /dev/null 2>&1
	echo "[exit status $?]  result CSV (summary rows):"
	grep -E '^Case|Summary' tools/dma_res.csv 2>/dev/null
else
	echo "tools/dpdk-test-dma-perf: NOT built here"
fi
if [ -x tools/dpdk-test-compress-perf ]; then
	echo "tools/dpdk-test-compress-perf: built"
	cat "$DPDK_SRC"/doc/guides/prog_guide/*.rst | head -c 262144 > tools/input.txt
	run 40 tools/dpdk-test-compress-perf -l 0-1 $EAL -m 256 --file-prefix=ch27-tool \
		--vdev=compress_zlib0 -- --driver-name compress_zlib --input-file tools/input.txt \
		--seg-sz 4096 --compress-level 1:3:9 --num-iter 3 --ptest throughput
else
	echo "tools/dpdk-test-compress-perf: NOT built here"
fi

echo; echo "########## 10. dpdk-dma sample: forward packets, copying each one with dmadev"
echo "# two net_null ports, one dma_skeleton per port; stopped by SIGINT after 5 s; last full report shown (from \"Statistics for port 0\")"
echo
E=$DPDK_SRC/build/examples
echo "\$ \$DPDK_SRC/build/examples/dpdk-dma -l 0-3 $EAL -m 512 --file-prefix=ch27-dmafwd --vdev=net_null0 --vdev=net_null1 --vdev=dma_skeleton0,lcore=2 --vdev=dma_skeleton1,lcore=3 -- -p 0x3 -q 1 -c hw"
timeout -s INT -k 5 5 stdbuf -oL "$E/dpdk-dma" -l 0-3 $EAL -m 512 --file-prefix=ch27-dmafwd \
	--vdev=net_null0 --vdev=net_null1 --vdev=dma_skeleton0,lcore=2 --vdev=dma_skeleton1,lcore=3 \
	-- -p 0x3 -q 1 -c hw 2>&1 | sed 's/\x1b\[[0-9;]*[a-zA-Z]//g' | tr '\r' '\n' | grep -v '^$' \
	| tac | sed '/^Statistics for port 0 /q' | tac   # last full report: from its port 0 header to the end
echo "[exit status ${PIPESTATUS[0]}: 124 = stopped by SIGINT from timeout, as intended]"

echo
echo "########## done"
