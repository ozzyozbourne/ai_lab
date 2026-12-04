#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-3-Clause
# Chapter 22: isolation_check.sh - is anything else running on my lcores?
#
# Read-only. Answers four questions about the CPUs a DPDK process polls on:
#   1. Did the kernel isolate them?  (isolcpus, nohz_full, rcu_nocbs, irqaffinity)
#   2. Which interrupts hit them?    (/proc/interrupts delta over N seconds)
#   3. Which other threads run there? (per-thread CPU time delta over the same
#      N seconds from /proc/*/task/*/stat, with the CPU each was on at the end)
#   4. Does the hypervisor steal time? (/proc/stat "steal" column delta)
#
# Usage: ./isolation_check.sh [PID-of-DPDK-process] [seconds (default 5)]
# Without a PID it reports on all CPUs.
set -u
PID=${1:-}
SECS=${2:-5}
NCPU=$(nproc)

echo "== 1. Kernel isolation settings =="
printf "  %-36s %s\n" "/sys/devices/system/cpu/isolated:" "$(cat /sys/devices/system/cpu/isolated 2>/dev/null || echo '(missing)')"
printf "  %-36s %s\n" "/sys/devices/system/cpu/nohz_full:" "$(cat /sys/devices/system/cpu/nohz_full 2>/dev/null || echo '(missing: kernel without NO_HZ_FULL)')"
printf "  %-36s %s\n" "/proc/irq/default_smp_affinity:" "$(cat /proc/irq/default_smp_affinity 2>/dev/null)"
for p in isolcpus nohz_full rcu_nocbs irqaffinity; do
	v=$(tr ' ' '\n' < /proc/cmdline | grep "^$p=" || true)
	printf "  %-36s %s\n" "kernel cmdline $p:" "${v:-(not set)}"
done

# CPUs to look at: the ones the DPDK process's threads last ran on
if [ -n "$PID" ] && [ -d "/proc/$PID" ]; then
	echo
	echo "== threads of PID $PID ($(cat /proc/$PID/comm)) =="
	ps -L -o tid=,psr=,pcpu=,comm= -p "$PID" | awk '{printf "  tid %-8s cpu %-3s %%cpu %-6s %s\n", $1, $2, $3, $4}'
	# pcpu is the thread's lifetime average: > 20% marks a polling thread even
	# when a neighbour takes half of its CPU
	CPUS=$(ps -L -o psr=,pcpu= -p "$PID" | awk '$2 > 20 {print $1}' | sort -un | tr '\n' ' ')
	[ -z "$CPUS" ] && CPUS=$(ps -L -o psr= -p "$PID" | sort -un | tr '\n' ' ')
	echo "  busy (polling) CPUs: $CPUS"
else
	CPUS=$(seq 0 $((NCPU - 1)) | tr '\n' ' ')
fi

# install the cleanup BEFORE the first snapshot, so Ctrl-C during the
# sleep does not leave the temp files behind
trap 'rm -f /tmp/.iso_*.$$' EXIT
trap 'exit 130' INT TERM
snap_irq()  { cat /proc/interrupts; }
snap_stat() { grep '^cpu[0-9]' /proc/stat; }
# one line per thread: pid tid utime+stime(ticks) cpu-it-is-on comm
# (comm may hold spaces, so split the line after the ") S " that ends it)
snap_thr() {
	awk '{
		s = $0; i = match(s, /\) [A-Za-z] /); if (!i) next
		comm = substr(s, index(s, "(") + 1, i - index(s, "(") - 1); gsub(/ /, "_", comm)
		n = split(substr(s, i + 2), f, " ")
		split(FILENAME, pp, "/")
		print pp[3], pp[5], f[12] + f[13], f[37], comm
	}' /proc/[0-9]*/task/[0-9]*/stat 2>/dev/null
}
snap_irq > /tmp/.iso_irq1.$$; snap_stat > /tmp/.iso_stat1.$$; snap_thr > /tmp/.iso_thr1.$$
sleep "$SECS"
snap_irq > /tmp/.iso_irq2.$$; snap_stat > /tmp/.iso_stat2.$$; snap_thr > /tmp/.iso_thr2.$$

echo
echo "== 2. Interrupts per CPU during ${SECS}s (rows with any activity) =="
awk -v ncpu="$NCPU" '
	NR == FNR { if (FNR > 1) { k = $1; for (i = 2; i <= ncpu + 1; i++) a[k, i] = $i } next }
	FNR == 1 { printf "  %-8s", "irq"; for (i = 0; i < ncpu; i++) printf " %9s", "CPU" i; printf "  %s\n", "name"; next }
	{
		k = $1; tot = 0; line = sprintf("  %-8s", k)
		for (i = 2; i <= ncpu + 1; i++) { d = $i - a[k, i]; tot += d; line = line sprintf(" %9d", d) }
		name = ""; for (j = ncpu + 2; j <= NF; j++) name = name " " $j
		if (tot > 0) print line " " substr(name, 1, 40)
	}' /tmp/.iso_irq1.$$ /tmp/.iso_irq2.$$
echo "  (LOC = local timer ticks: ~250/s or ~1000/s per busy CPU unless nohz_full stops them)"

echo
echo "== 3. Other threads that used CPU during the ${SECS}s window, on the watched CPUs =="
printf "  %-5s %-8s %-8s %6s  %s\n" cpu pid tid "%cpu" command
HZ=$(getconf CLK_TCK)
for c in $CPUS; do
	awk -v c="$c" -v me="$PID" -v hz="$HZ" -v secs="$SECS" '
		NR == FNR { t[$2] = $3; next }
		($2 in t) && $4 == c && $1 != me && $3 > t[$2] {
			printf "  %-5s %-8s %-8s %6.1f  %s\n", $4, $1, $2, 100 * ($3 - t[$2]) / (hz * secs), $5
		}' /tmp/.iso_thr1.$$ /tmp/.iso_thr2.$$ | sort -k4 -gr | head -5
done
echo "  (%cpu = CPU time used in the window; cpu = where the thread was at the end of it,"
echo "   so a thread that migrated away during the window is listed under its new CPU."
echo "   Kernel threads such as kworker/N, ksoftirqd/N, rcuc/N belong to CPU N.)"

echo
echo "== 4. Steal time per CPU during ${SECS}s (time the hypervisor ran someone else) =="
paste /tmp/.iso_stat1.$$ /tmp/.iso_stat2.$$ | awk '{
	n = (NF / 2); t1 = 0; t2 = 0
	for (i = 2; i <= n; i++) { t1 += $i; t2 += $(i + n) }
	st = $(9 + n) - $9; tot = t2 - t1
	printf "  %-6s steal %6.2f%%  (user %5.1f%% system %5.1f%% idle %5.1f%%)\n", $1,
		tot ? 100 * st / tot : 0, tot ? 100 * ($(2 + n) - $2) / tot : 0,
		tot ? 100 * ($(4 + n) - $4) / tot : 0, tot ? 100 * ($(5 + n) - $5) / tot : 0 }'
echo
echo "Deeper checks on a real host: 'rtla osnoise top -c <cpus>' and 'rtla hwlat' (not installed here)."
