#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-3-Clause
# Band 3 project (chapter 21): acceptance check, and a throughput mode.
#
#   ./run.sh          generate traffic, run the forwarder (BIN, default the
#                     reference solution), check counters and output pcaps,
#                     print BAND 3 PROJECT: PASS or FAIL
#   ./run.sh perf     5 runs of 2 s on an endlessly replayed pcap
#                     (net_pcap infinite_rx=1, Tx dropped by the PMD):
#                     median packets/s with min and max
#   BIN=./my_l3fwd_qos ./run.sh      check your own version (make mine)
set -u
cd "$(dirname "$0")"
ENV_SH=${ENV_SH:-/tmp/claude-0/-home-user-ai-lab/fae9d2b5-bcbe-5be9-a4f0-08ae6c821ee6/scratchpad/dpdk-env.sh}
# shellcheck disable=SC1090
[ -f "$ENV_SH" ] && source "$ENV_SH"
BIN=${BIN:-./l3fwd_qos}
PREFIX=ch21-b3
OUT=$(mktemp /tmp/ch21b3.XXXXXX)
cleanup() {
	rm -f "$OUT" in.pcap empty.pcap out0.pcap out1.pcap expected.txt
	rm -rf /var/run/dpdk/$PREFIX /run/dpdk/$PREFIX
	rm -f /dev/hugepages/${PREFIX}map_* 2>/dev/null
}
trap cleanup EXIT INT TERM
[ "$BIN" = ./l3fwd_qos ] && { make -s l3fwd_qos || exit 1; }
python3 -I gen_band3.py
EAL="-l 0-1 --no-pci --no-huge -m 256 --file-prefix=$PREFIX --log-level=lib.eal:error"

if [ "${1:-}" = perf ]; then
	echo "\$ $BIN $EAL --vdev=net_pcap0,rx_pcap=in.pcap,infinite_rx=1 --vdev=net_pcap1,rx_pcap=empty.pcap -- --perf 2   (x5)"
	for i in 1 2 3 4 5; do
		timeout -s INT -k 5 20 "$BIN" $EAL --vdev=net_pcap0,rx_pcap=in.pcap,infinite_rx=1 \
			--vdev=net_pcap1,rx_pcap=empty.pcap -- --perf 2 2>&1 | grep '^PERF'
	done | tee "$OUT"
	sed -n 's/.*rate=\([0-9.]*\) Mpps.*/\1/p' "$OUT" | sort -n | awk '{v[NR]=$1}
		END { if (NR == 5) printf "median %.3f Mpps (min %.3f, max %.3f), 5 runs, 1 data-path lcore\n", v[3], v[1], v[5] }'
	exit 0
fi

echo "\$ $BIN $EAL \\"
echo "    --vdev=net_pcap0,rx_pcap=in.pcap,tx_pcap=out0.pcap --vdev=net_pcap1,rx_pcap=empty.pcap,tx_pcap=out1.pcap"
timeout -s INT -k 5 20 "$BIN" $EAL \
	--vdev=net_pcap0,rx_pcap=in.pcap,tx_pcap=out0.pcap \
	--vdev=net_pcap1,rx_pcap=empty.pcap,tx_pcap=out1.pcap > "$OUT" 2>&1
echo "[exit status $?]"
cat "$OUT"
echo "--- expected (from gen_band3.py):" $(cat expected.txt)
python3 -I check_band3.py "$OUT" expected.txt out0.pcap out1.pcap
