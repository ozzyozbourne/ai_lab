#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-3-Clause
# mp_errors.sh - Chapter 16: multi-process start-up errors, captured for real.
#
#   E1  secondary, but no primary with that --file-prefix
#   E2  dpdk-dumpcap / dpdk-proc-info against a --no-huge primary
#   E3  --in-memory primary: no shared config, no IPC
#   E4  secondary sharing an lcore with the primary (-l 0 twice): NO error,
#       silent corruption of the mempool cache (sequence gaps)
#   E5  primary drops its own config lock (rte_eal_primary_proc_alive()
#       called in the primary); a --proc-type=auto process then becomes a
#       SECOND primary
#   E6  a second --proc-type=primary while the first one is alive
#
# Every run is bounded by timeout and uses a --file-prefix=ch16-err-*.
set -u
cd "$(dirname "$0")"
ENV_SH=${ENV_SH:-/tmp/claude-0/-home-user-ai-lab/fae9d2b5-bcbe-5be9-a4f0-08ae6c821ee6/scratchpad/dpdk-env.sh}
# shellcheck disable=SC1090
[ -f "$ENV_SH" ] && source "$ENV_SH"
TMP=$(mktemp -d)
cleanup() {
	pkill -INT -f '^[^ ]*(timeout|mp_ipc|mp_pipeline|mp_ipc_async|dpdk-[a-z_]+) .*file-prefix=ch16-err' 2>/dev/null
	wait 2>/dev/null
	rm -rf /run/dpdk/ch16-err-* /dev/hugepages/ch16-err-*map_* "$TMP"
}
trap cleanup EXIT INT TERM
make -s mp_ipc mp_pipeline || exit 1

# show <cmd...>: echo the command, run it bounded, print output and exit code
show() {
	local a line="\$"
	for a in "$@"; do case $a in *" "*) line+=" '$a'";; *) line+=" $a";; esac; done
	echo "$line"
	timeout -s INT -k 5 10 "$@" 2>&1 | sed 's/\x1b\[[0-9;]*m//g' |
		grep -v '^EAL: \(Detected CPU\|Detected NUMA\|Detected static\)'
	echo "[exit status ${PIPESTATUS[0]}]"
}
bg_primary() {   # bg_primary <logfile> <cmd...>
	local log=$1; shift
	timeout -s INT -k 5 15 stdbuf -oL "$@" > "$log" 2>&1 &
	BG=$!
	sleep "${WAIT:-2}"
}
stop_bg() { kill -INT "$BG" 2>/dev/null; wait "$BG" 2>/dev/null; }

echo "=== E1. A secondary with no primary ==="
show ./mp_ipc -l 1 --no-pci --file-prefix=ch16-err-none --proc-type=secondary

echo
echo "=== E2. Tools against a --no-huge primary ==="
echo "(primary: dpdk-testpmd -l 0-1 --no-pci --no-huge -m 256 --file-prefix=ch16-err-nohuge ...)"
bg_primary "$TMP/e2.txt" dpdk-testpmd -l 0-1 --no-pci --no-huge -m 256 \
	--file-prefix=ch16-err-nohuge --vdev=net_null0 -- --total-num-mbufs=8192 --stats-period 1
show dpdk-dumpcap --file-prefix=ch16-err-nohuge -D
show dpdk-proc-info --file-prefix=ch16-err-nohuge --no-pci -- --stats
stop_bg

echo
echo "=== E3. An --in-memory primary (no shared files, IPC disabled) ==="
bg_primary "$TMP/e3.txt" ./mp_ipc -l 0 -m 64 --no-pci --in-memory --file-prefix=ch16-err-inmem
echo "primary output:"
grep -v '^EAL: \(Detected CPU\|Detected NUMA\|Detected static\)' "$TMP/e3.txt"
show ./mp_ipc -l 1 --no-pci --file-prefix=ch16-err-inmem --proc-type=secondary
stop_bg

echo
echo "=== E4. Primary and secondary both on lcore 0 (overlapping -l) ==="
echo "No error is printed. The race on the shared per-lcore mempool cache is"
echo "timing dependent, so we try 3 times and print what each attempt saw."
for i in 1 2 3; do
	WAIT=1 bg_primary "$TMP/e4.txt" ./mp_pipeline -l 0 -m 64 --no-pci \
		--file-prefix=ch16-err-ovl --proc-type=primary -- 3
	timeout -s INT -k 5 10 ./mp_pipeline -l 0 --no-pci --file-prefix=ch16-err-ovl \
		--proc-type=secondary -- 1.8 > "$TMP/e4s.txt" 2>&1
	echo "[exit status $?]"
	wait "$BG"
	echo "attempt $i: secondary: $(grep '^\[S\] stopping' "$TMP/e4s.txt")"
	echo "attempt $i: primary:   $(grep '^\[P\] pool' "$TMP/e4.txt")"
	rm -rf /run/dpdk/ch16-err-ovl /dev/hugepages/ch16-err-ovlmap_*
done
echo "(the same run with the secondary on -l 1 always reports seq_gaps=0)"

echo
echo "=== E5. The primary loses its config lock, --proc-type=auto becomes a 2nd primary ==="
WAIT=1.5 bg_primary "$TMP/e5.txt" ./mp_ipc -l 0 -m 64 --no-pci \
	--file-prefix=ch16-err-lock --proc-type=primary -- lockbug
show ./mp_ipc -l 1 --no-pci --file-prefix=ch16-err-lock --proc-type=auto
echo "a correct --proc-type=secondary now, against the damaged runtime files:"
show ./mp_ipc -l 2 --no-pci --file-prefix=ch16-err-lock --proc-type=secondary
echo "(exit status 124 = killed by timeout: the secondary hung while attaching)"
stop_bg
echo "primary output:"
grep -v '^EAL: \(Detected CPU\|Detected NUMA\|Detected static\)' "$TMP/e5.txt"

echo
echo "=== E6. Two explicit primaries with one prefix ==="
WAIT=1.5 bg_primary "$TMP/e6.txt" ./mp_ipc -l 0 -m 64 --no-pci \
	--file-prefix=ch16-err-two --proc-type=primary
show ./mp_ipc -l 1 -m 64 --no-pci --file-prefix=ch16-err-two --proc-type=primary
stop_bg

echo
echo "=== Hugepage hygiene ==="
echo "hugepage files left by ch16-err-* runs before cleanup: $(ls /dev/hugepages | grep -c '^ch16-err')"
