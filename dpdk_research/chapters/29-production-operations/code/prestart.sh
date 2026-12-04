#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-3-Clause
# Chapter 29: prestart.sh <file-prefix> [runtime-base] [huge-dir]
#
# ExecStartPre= helper for dpdk-app.service. A DPDK primary that dies by
# SIGKILL, OOM or a crash cannot clean up after itself. It leaves behind:
#   <runtime-base>/<prefix>/         config, fbarray_*, sockets (mp_socket,
#                                    dpdk_telemetry.v2)
#   <huge-dir>/<prefix>map_*         hugepage backing files (the memory
#                                    stays pinned until they are deleted)
# The next DPDK primary on the same hugedir would also delete unlocked map
# files of ANY prefix in rte_eal_init() (clear_hugedir() in
# lib/eal/linux/eal_hugepage_info.c), unless it runs with
# --huge-unlink=never. This script still matters: the stale runtime dir,
# the memory held between the crash and the restart, a dedicated hugedir
# that nothing else starts on, and --huge-unlink=never (reuse) set-ups.
# Deleting them while the process is still alive would corrupt it, so this
# script first proves that NO process maps or holds any of those files.
#
# Exit status: 0 = clean (or cleaned), 1 = still in use (refuse), 2 = usage.
set -u
PFX=${1:?usage: prestart.sh <file-prefix> [runtime-base] [huge-dir]}
RUNBASE=${2:-/run/dpdk}
HUGEDIR=${3:-/dev/hugepages}
RUNDIR=$RUNBASE/$PFX

# A prefix is a single path component chosen by us; refuse anything that
# could make the rm below escape its directory.
case $PFX in
	''|*/*|.*|*' '*) echo "prestart: refusing suspicious prefix '$PFX'"; exit 2 ;;
esac

# Who still uses the runtime dir or the hugepage files? Look at every
# process's open fds and memory maps (what fuser/lsof would do).
users=""
for p in /proc/[0-9]*; do
	pid=${p#/proc/}
	[ "$pid" = "$$" ] && continue
	if grep -qsE "($RUNDIR/|$HUGEDIR/${PFX}map_)" "$p/maps" 2>/dev/null ||
	   ls -l "$p/fd" 2>/dev/null | grep -qE "($RUNDIR/|$HUGEDIR/${PFX}map_)"; then
		users="$users $pid"
	fi
done
if [ -n "$users" ]; then
	echo "prestart: prefix '$PFX' is still in use by pid(s):$users -> refusing to clean"
	exit 1
fi

nfiles=$(find "$HUGEDIR" -maxdepth 1 -name "${PFX}map_*" 2>/dev/null | wc -l)
if [ -d "$RUNDIR" ] || [ "$nfiles" -gt 0 ]; then
	echo "prestart: stale state for '$PFX': runtime dir $( [ -d "$RUNDIR" ] && echo present || echo absent ), $nfiles hugepage file(s)"
	rm -rf -- "$RUNDIR"
	find "$HUGEDIR" -maxdepth 1 -name "${PFX}map_*" -delete 2>/dev/null
	echo "prestart: removed; $(find "$HUGEDIR" -maxdepth 1 -name "${PFX}map_*" | wc -l) hugepage files left"
else
	echo "prestart: nothing to clean for '$PFX'"
fi
exit 0
