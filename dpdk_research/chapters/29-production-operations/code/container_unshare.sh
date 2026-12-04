#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-3-Clause
# Chapter 29: container_unshare.sh - what a container gives a DPDK process,
# built by hand with unshare(1), because there is no Docker daemon here.
#
# A container is mostly namespaces + mounts. We create new mount, network,
# PID and UTS namespaces, then, inside them:
#   - mount a PRIVATE hugetlbfs with a size limit over /dev/hugepages
#     (what a Kubernetes "hugepages-2Mi" emptyDir volume does),
#   - mount a private tmpfs over /run/dpdk (the runtime dir is per container),
#   - run hello_dpdk, then the same with --in-memory (no files at all).
# Nothing leaks out: when the namespace's last process exits, its mounts go.
set -u
cd "$(dirname "$0")"
PFX=ch29-ctr
echo "### host view before: hugetlbfs mounts=$(mount | grep -c hugetlbfs), /run/dpdk entries=$(ls /run/dpdk | wc -l), interfaces=$(ls /sys/class/net | wc -l)"

timeout -k 2 20 unshare --mount --net --pid --uts --fork --mount-proc --propagation private \
	env APP="$PWD/hello_dpdk" PFX=$PFX bash -c '
set -u
hostname ch29-container
mount -t hugetlbfs -o size=64M,pagesize=2M,mode=0700 nodev /dev/hugepages
mount -t tmpfs -o size=8M,mode=0755 tmpfs /run/dpdk
echo "### inside: hostname=$(hostname)  my PID=$$"
echo "\$ ps -e -o pid,comm"; ps -e -o pid,comm | sed "s/^/    /"
echo "\$ ip -br link     # new network namespace: no eth0, only a down lo"; ip -br link | sed "s/^/    /"
echo "\$ mount | grep -E \"hugetlbfs|/run/dpdk\""; mount | grep -E "hugetlbfs|/run/dpdk" | sed "s/^/    /"
echo "\$ ls /dev/hugepages /run/dpdk   # the host files are invisible"
echo "    /dev/hugepages: $(ls /dev/hugepages | wc -l) files, /run/dpdk: $(ls /run/dpdk | wc -l) entries"

echo
echo "\$ hello_dpdk -l 0 --no-pci -m 32 --file-prefix=$PFX --vdev=net_null0 -- --hold 1 &"
"$APP" -l 0 --no-pci -m 32 --file-prefix=$PFX --vdev=net_null0 -- --hold 1 > /tmp/ch29-ctr.log 2>&1 &
sleep 0.6
echo "    while running: /dev/hugepages has $(ls /dev/hugepages | wc -l) files; /run/dpdk/$PFX: $(ls /run/dpdk/$PFX | tr "\n" " ")"
wait
grep -E "^DPDK|runtime dir|BUDGET" /tmp/ch29-ctr.log | sed "s/^/    /"
echo "\$ hello_dpdk ... -m 80 (more than the 64 MiB volume)"
rm -rf /run/dpdk/$PFX
"$APP" -l 0 --no-pci -m 80 --file-prefix=$PFX --vdev=net_null0 2>&1 | grep -E "EAL: (Not enough|Cannot)|hello_dpdk:|BUDGET" | sed "s/^/    /"
echo "    a FAILED init still leaves: /run/dpdk/$PFX: $(ls /run/dpdk/$PFX | tr "\n" " ")"

echo
echo "\$ hello_dpdk -l 0 --no-pci -m 32 --in-memory --vdev=net_null0 -- --hold 1 &"
"$APP" -l 0 --no-pci -m 32 --in-memory --vdev=net_null0 -- --hold 1 > /tmp/ch29-ctr.log 2>&1 &
sleep 0.6
rm -rf /run/dpdk/$PFX
echo "    while running: /dev/hugepages has $(ls /dev/hugepages | wc -l) files; files under /run/dpdk: $(cd /run/dpdk && find . -mindepth 2 | tr "\n" " ")"
wait
grep -E "^DPDK|BUDGET" /tmp/ch29-ctr.log | sed "s/^/    /"
rm -f /tmp/ch29-ctr.log
'
echo
echo "### host view after: hugetlbfs mounts=$(mount | grep -c hugetlbfs), leftover $PFX files: $(ls /dev/hugepages /run/dpdk 2>/dev/null | grep -c $PFX)"
