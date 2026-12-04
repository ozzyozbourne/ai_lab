#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-3-Clause
# Chapter 29: golden_pcap_test.sh - a CI regression test for a DPDK app.
#
#   ./golden_pcap_test.sh              test the normal build   (expect PASS)
#   BUG=1 ./golden_pcap_test.sh        test the -DBUG=1 build  (expect FAIL)
#   UPDATE_GOLDEN=1 ./golden_pcap_test.sh   re-record golden/l3_lite.txt
#                                           (review the diff before committing!)
#
# Recipe: fixed input capture -> app over net_pcap (no NIC, no hugepages,
# --in-memory so parallel CI jobs never share runtime files) -> summarise the
# output capture into stable text -> diff against the reviewed golden file.
set -u
cd "$(dirname "$0")"
ENV_SH=${ENV_SH:-/tmp/claude-0/-home-user-ai-lab/fae9d2b5-bcbe-5be9-a4f0-08ae6c821ee6/scratchpad/dpdk-env.sh}
# shellcheck disable=SC1090
[ -f "$ENV_SH" ] && source "$ENV_SH"
BIN=./l3_lite
[ "${BUG:-0}" = 1 ] && BIN=./l3_lite_bug
OUT=$(mktemp -d)
trap 'rm -rf "$OUT"' EXIT INT TERM

make -s l3_lite l3_lite_bug >/dev/null || { echo "FAIL: build"; exit 1; }
[ -f in.pcap ] || python3 -I gen_inputs.py >/dev/null

echo "\$ $BIN -l 0 --no-pci --no-huge -m 64 --in-memory --log-level=lib.*:warning --vdev=net_pcap0,rx_pcap=in.pcap,tx_pcap=out.pcap"
timeout -s INT -k 5 20 "$BIN" -l 0 --no-pci --no-huge -m 64 --in-memory --log-level='lib.*:warning' \
	--vdev=net_pcap0,rx_pcap=in.pcap,tx_pcap="$OUT/out.pcap" > "$OUT/app.log" 2>&1
rc=$?
grep -v '^EAL: Detected\|^EAL: Selected' "$OUT/app.log"
if [ $rc -ne 0 ]; then echo "FAIL: application exited with status $rc"; exit 1; fi

python3 -I pcap_summary.py "$OUT/out.pcap" > "$OUT/actual.txt"
if [ "${UPDATE_GOLDEN:-0}" = 1 ]; then
	mkdir -p golden && cp "$OUT/actual.txt" golden/l3_lite.txt
	echo "golden/l3_lite.txt re-recorded ($(wc -l < golden/l3_lite.txt) frames)"
	exit 0
fi
if diff -u --label golden/l3_lite.txt --label actual golden/l3_lite.txt "$OUT/actual.txt" > "$OUT/diff.txt"; then
	echo "PASS: $(wc -l < "$OUT/actual.txt") output frames match golden/l3_lite.txt"
	exit 0
fi
echo "FAIL: output differs from golden/l3_lite.txt:"
sed 's/^/    /' "$OUT/diff.txt" | head -24
exit 1
