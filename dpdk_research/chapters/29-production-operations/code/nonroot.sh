#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-3-Clause
# Chapter 29: nonroot.sh - run hello_dpdk as an unprivileged user.
#
# It first captures the real errors an unprivileged DPDK process hits, then
# shows the configurations that work. It does NOT create a user account:
# setpriv switches to a bare numeric UID/GID (29029) that has no /etc/passwd
# entry, which is enough for the kernel's permission checks.
#
# The private hugetlbfs mount is made inside "unshare -m", so it exists only
# in that throw-away mount namespace and disappears with it.
#
# Run as root (it needs setpriv and mount):   ./nonroot.sh
set -u
cd "$(dirname "$0")"
ID=29029
PFX=ch29-nr
AS_USER="setpriv --reuid=$ID --regid=$ID --clear-groups"
BASE="-l 0 --no-pci --file-prefix=$PFX --vdev=net_null0"

cleanup() {
	rm -rf /tmp/dpdk/$PFX /tmp/ch29-xdg /run/dpdk/$PFX
	rmdir /tmp/dpdk 2>/dev/null   # only if empty (other users may share it)
	rm -f /dev/hugepages/${PFX}map_* 2>/dev/null
	rmdir /mnt/ch29huge 2>/dev/null
}
trap cleanup EXIT INT TERM

step() {   # step <title> <command...>: show only what matters (EAL errors + result)
	local title=$1; shift
	echo
	echo "--- $title"
	echo "\$ $*" | sed "s#setpriv --reuid=$ID --regid=$ID --clear-groups#<as uid $ID>#"
	timeout -k 2 10 "$@" 2>&1 | grep -E 'EAL: (get_seg_fd|Couldn|Cannot|Error)|hello_dpdk|runtime dir|BUDGET|DPDK 26' \
		| sed 's/^/    /'
}

echo "### who are we going to be?"
echo "uid $ID has no account: $(getent passwd $ID || echo 'no passwd entry (fine for setpriv)')"
echo "locked-memory limit (ulimit -l) for this shell: $(ulimit -l) KiB"
echo "/dev/hugepages: $(stat -c '%A %U:%G' /dev/hugepages)   /run/dpdk: $(stat -c '%A %U:%G' /run/dpdk 2>/dev/null || echo absent)"

step "1. hugepages through the shared /dev/hugepages mount (root-owned, 0755)" \
	$AS_USER ./hello_dpdk $BASE -m 32
rm -rf /tmp/dpdk/$PFX

step "2. runtime directory that the user cannot write (XDG_RUNTIME_DIR=/run)" \
	env XDG_RUNTIME_DIR=/run $AS_USER ./hello_dpdk $BASE --no-huge -m 32

step "3. --no-huge: plain anonymous memory, no hugetlbfs needed" \
	$AS_USER ./hello_dpdk $BASE --no-huge -m 32
echo "    (no XDG_RUNTIME_DIR set, so the EAL fell back to /tmp/dpdk/<prefix>)"
rm -rf /tmp/dpdk/$PFX

step "4. --in-memory with hugepages: memfd hugepages, no hugetlbfs files; only the telemetry socket in the runtime dir" \
	$AS_USER ./hello_dpdk $BASE --in-memory -m 32
rm -rf /tmp/dpdk/$PFX

echo
echo "--- 5. a private hugetlbfs mount owned by the service user (+ its own runtime dir)"
mkdir -p /mnt/ch29huge
unshare -m --propagation private sh -c "
  mount -t hugetlbfs -o uid=$ID,gid=$ID,mode=0700,size=64M,pagesize=2M nodev /mnt/ch29huge &&
  install -d -m 0700 -o $ID -g $ID /tmp/ch29-xdg &&
  echo '    mount: '\"\$(mount | grep ch29huge)\" &&
  $AS_USER env XDG_RUNTIME_DIR=/tmp/ch29-xdg timeout -k 2 10 ./hello_dpdk $BASE \
      --huge-dir=/mnt/ch29huge -m 32 -- --hold 1 > /tmp/ch29-xdg.out 2>&1 &
  sleep 0.6
  echo '    files the service owns while it runs:'
  echo '      /mnt/ch29huge:'
  ls -l /mnt/ch29huge | sed -n 2,3p | sed 's/^/      /'
  echo \"      ... \$(ls /mnt/ch29huge | wc -l) hugepage files in all\"
  echo '      /tmp/ch29-xdg/dpdk/$PFX:'
  ls -l /tmp/ch29-xdg/dpdk/$PFX | tail -n +2 | sed 's/^/      /'
  wait
  grep -E 'runtime dir|BUDGET' /tmp/ch29-xdg.out | sed 's/^/    /'
  rm -f /tmp/ch29-xdg.out
"
echo
echo "### outside the namespace the private mount is gone: $(mount | grep -c ch29huge) mounts named ch29huge"
