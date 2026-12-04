#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-3-Clause
# Chapter 24: the virtio path matrix.
#
# One background testpmd owns net_vhost0 (macswap, lcores 2-3). For every row
# of the matrix a fresh testpmd with virtio_user0 connects with different
# devargs (packed_vq, mrg_rxbuf, in_order, vectorized) and a different
# --force-max-simd-bitwidth, runs "start tx_first" (io forwarding: the
# packets bounce virtio -> vhost macswap -> virtio forever), and we read:
#   - the Rx/Tx functions the virtio PMD picked (pmd.net.virtio.init log),
#   - the Tx burst mode string (show txq info),
#   - the feature bits the driver set (virtio_user_dev_set_features log),
#   - Rx pps over 1.5 s (only one 32-packet burst in flight: latency-bound, noisy).
# Each row runs RUNS times (default 5); we print median, min and max Mpps.
#
# Numbers are software-only (two DPDK processes on a 4-vCPU VM, shared with
# other jobs); compare rows with each other, not with NIC line rates.
set -u
cd "$(dirname "$0")"
ENV_SH=${ENV_SH:-/tmp/claude-0/-home-user-ai-lab/fae9d2b5-bcbe-5be9-a4f0-08ae6c821ee6/scratchpad/dpdk-env.sh}
# shellcheck disable=SC1090
[ -f "$ENV_SH" ] && source "$ENV_SH"

RUNS=${RUNS:-5}
SOCK=$PWD/mx.sock
TMP=$(mktemp -d)
VH_PID=
cleanup() {
	[ -n "$VH_PID" ] && kill -INT "$VH_PID" 2>/dev/null && wait "$VH_PID" 2>/dev/null
	rm -rf "$TMP" "$SOCK" /var/run/dpdk/ch24-mv /var/run/dpdk/ch24-mx
	return 0
}
trap cleanup EXIT INT TERM

# the vhost side stays up for the whole matrix
timeout -s INT -k 5 400 dpdk-testpmd -l 2-3 --no-huge -m 256 --no-pci \
	--file-prefix=ch24-mv --vdev=net_vhost0,iface=$SOCK -- \
	--total-num-mbufs=8192 --forward-mode=macswap --stats-period 120 \
	> "$TMP/vhost.log" 2>&1 &
VH_PID=$!
sleep 2

# one virtio_user run: $1 = devargs suffix, $2 = simd bitwidth
one_run() {
	( sleep 1.5; echo "start tx_first"; sleep 1; echo "show port stats 0"
	  sleep 1.5; echo "show port stats 0"; echo "show txq info 0 0"
	  echo stop; echo quit ) |
	timeout -s INT -k 5 15 dpdk-testpmd -l 0-1 --no-huge -m 256 --no-pci \
		--file-prefix=ch24-mx --force-max-simd-bitwidth="$2" \
		--log-level=pmd.net.virtio.init:info \
		--log-level=pmd.net.virtio.driver:info \
		--vdev="virtio_user0,path=$SOCK$1" -- -i --total-num-mbufs=8192 \
		2>&1 | sed 's/\x1b\[[0-9;]*[A-Za-z]//g'
}

printf '%-44s %-5s %-34s %-22s %-12s %s\n' "virtio_user devargs" "simd" \
	"Rx function picked" "Tx burst mode" "features" "Mpps median [min..max]"
printf '%s\n' "$(printf '%.0s-' {1..150})"

row() {
	local args=$1 simd=$2 rx="" tx="" feat="" rates=()
	for ((r = 1; r <= RUNS; r++)); do
		out=$(one_run "$args" "$simd")
		rx=$(echo "$out" | sed -n 's/.*virtio: using \(.*\) Rx path.*/\1/p' | head -1)
		tx=$(echo "$out" | sed -n 's/^Burst mode: //p' | tail -1)
		feat=$(echo "$out" | sed -n 's/.*set features: \(0x[0-9a-f]*\).*/\1/p' | head -1)
		pps=$(echo "$out" | sed -n 's/.*Rx-pps: *\([0-9]*\).*/\1/p' | tail -1)
		rates+=("${pps:-0}")
		if echo "$out" | grep -q "requirements not met\|disabled .*vectorized"; then
			note=$(echo "$out" | grep -o "disabled .*vectorized.*" | head -1)
		fi
	done
	stats=$(printf '%s\n' "${rates[@]}" | sort -n | awk '
		{ v[NR] = $1 } END {
		  printf "%.2f [%.2f..%.2f]", v[int((NR + 1) / 2)] / 1e6, v[1] / 1e6, v[NR] / 1e6 }')
	printf '%-44s %-5s %-34s %-22s %-12s %s\n' "${args#,}" "$simd" "$rx" "$tx" "$feat" "$stats"
	[ -n "${note:-}" ] && printf '%-44s       note: %s\n' "" "$note"
	note=
}

note=
row ""                                          512   # split ring, defaults: mrg_rxbuf=1 in_order=1
row ",in_order=0"                               512
row ",mrg_rxbuf=0,in_order=0,vectorized=1"      512
row ",mrg_rxbuf=0,in_order=0,vectorized=1"      64
row ",packed_vq=1"                              512
row ",packed_vq=1,mrg_rxbuf=0,vectorized=1"     512
row ",packed_vq=1,mrg_rxbuf=0,vectorized=1"     256
echo "(${RUNS} runs per row, 1.5 s window each; software PMDs on a shared 4-vCPU VM)"
