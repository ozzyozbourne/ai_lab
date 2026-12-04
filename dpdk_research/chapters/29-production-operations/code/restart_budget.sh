#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-3-Clause
# Chapter 29: restart_budget.sh - how long is a DPDK service "down" while it
# restarts? Measures rte_eal_init() and port set-up time of hello_dpdk
# (one net_null port) for -m 16/32/64 MB in three memory modes, 5 runs each,
# and prints median [min..max]. (--legacy-mem is deliberately NOT measured:
# it maps every free hugepage of the host during init, see the chapter.) Small-scale numbers from a 4-vCPU VM with a
# software port: they show the SHAPE of the budget, not your server's values.
set -u
cd "$(dirname "$0")"
RUNS=${RUNS:-5}
PFX=ch29-rb
cleanup() { rm -rf /run/dpdk/$PFX; rm -f /dev/hugepages/${PFX}map_*; }
trap cleanup EXIT INT TERM

stats() {   # stats <numbers...> -> "median [min..max]" in ms
	printf '%s\n' "$@" | sort -n | awk '{v[NR]=$1} END {
		m = (NR % 2) ? v[(NR+1)/2] : (v[NR/2] + v[NR/2+1]) / 2
		printf "%6.1f [%5.1f..%5.1f]", m/1000, v[1]/1000, v[NR]/1000 }'
}

printf "%-26s %4s   %-22s %-22s\n" "mode" "-m" "rte_eal_init ms" "port setup ms"
for mode in "--no-huge" "hugepages" "hugepages --in-memory"; do
	extra=""
	case $mode in
		--no-huge) extra="--no-huge" ;;
		"hugepages --in-memory") extra="--in-memory" ;;
	esac
	for mem in 16 32 64; do
		init=(); port=()
		for _ in $(seq "$RUNS"); do
			line=$(timeout -k 2 10 ./hello_dpdk -l 0 --no-pci $extra -m $mem --file-prefix=$PFX \
				--vdev=net_null0 -- --quiet 2>/dev/null | grep '^BUDGET')
			cleanup
			[ -z "$line" ] && { echo "run failed ($mode -m $mem)"; continue; }
			init+=("$(echo "$line" | sed 's/.*init_us=\([0-9]*\).*/\1/')")
			port+=("$(echo "$line" | sed 's/.*ports_us=\([0-9]*\).*/\1/')")
		done
		printf "%-26s %4s   %-22s %-22s\n" "$mode" "$mem" "$(stats "${init[@]}")" "$(stats "${port[@]}")"
	done
done

echo
echo "Where do ~100 ms of rte_eal_init go? strace the sleeps:"
echo "\$ strace -f -e trace=clock_nanosleep,nanosleep -T ./hello_dpdk ... | grep -v 'tv_nsec=1000}'"
strace -f -e trace=clock_nanosleep,nanosleep -T ./hello_dpdk -l 0 --no-pci --no-huge -m 16 \
	--in-memory -- --quiet 2>&1 | grep 'nanosleep' | grep -v 'tv_nsec=1000}' | sed 's/^\[pid *[0-9]*\] /    /'
echo "-> one 100 ms nanosleep: TSC calibration in get_tsc_freq() (lib/eal/linux/eal_timer.c),"
echo "   taken because this VM's CPUID does not report the TSC frequency."
