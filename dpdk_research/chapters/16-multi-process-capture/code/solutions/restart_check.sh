#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-3-Clause
# solutions/restart_check.sh - Chapter 16, exercise 1 (easy).
#
# Restart mp_pipeline's secondary three times while the primary keeps
# producing, then let the primary drain the ring and count the mbufs still in
# use. A clean secondary frees every mbuf it dequeued and flushes its lcore's
# mempool cache before it exits, so the primary reports "no mbufs leaked".
# The second round restarts a secondary in "leak" mode: it exits holding one
# burst, and the primary's final in_use count shows exactly that burst.
set -u
cd "$(dirname "$0")/.."
ENV_SH=${ENV_SH:-/tmp/claude-0/-home-user-ai-lab/fae9d2b5-bcbe-5be9-a4f0-08ae6c821ee6/scratchpad/dpdk-env.sh}
# shellcheck disable=SC1090
[ -f "$ENV_SH" ] && source "$ENV_SH"
P=ch16-restart
OUT=$(mktemp)
cleanup() { pkill -INT -f "^[^ ]*(timeout|mp_pipeline) .*file-prefix=$P" 2>/dev/null; wait 2>/dev/null
	rm -rf "/run/dpdk/$P" /dev/hugepages/"$P"map_* "$OUT"; }
trap cleanup EXIT INT TERM
[ -x ./mp_pipeline ] || make -s mp_pipeline
EAL="--no-pci --file-prefix=$P"
filt() { sed 's/\x1b\[[0-9;]*m//g' | grep -v '^EAL: \(Detected\|Selected\|Multi-process\)'; }

for mode in clean leak; do
	echo "--- round: secondary restarts, mode=$mode ---"
	timeout -s INT -k 5 20 stdbuf -oL ./mp_pipeline -l 0 -m 64 $EAL --proc-type=primary -- 5 \
		> "$OUT" 2>&1 &
	sleep 1
	for i in 1 2 3; do
		extra=""
		[ "$mode" = leak ] && [ "$i" = 3 ] && extra=leak
		echo "\$ ./mp_pipeline -l 1 $EAL --proc-type=secondary -- 0.8 $extra   # run $i"
		timeout -s INT -k 5 10 stdbuf -oL ./mp_pipeline -l 1 $EAL --proc-type=secondary -- 0.8 $extra 2>&1 \
			| filt
		sleep 0.3
	done
	wait
	filt < "$OUT" | grep '^\[P\] \(done\|pool\|RESULT\)'
	rm -rf "/run/dpdk/$P" /dev/hugepages/"$P"map_*
done
