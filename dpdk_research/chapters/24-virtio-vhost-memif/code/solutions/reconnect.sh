#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-3-Clause
# Chapter 24, exercise 2: reconnect.
#
# Swap the usual roles: the virtio side (testpmd + virtio_user, server=1)
# owns the socket and listens; the vhost side (vhostapp --client, i.e.
# RTE_VHOST_USER_CLIENT) connects to it. Then we "restart the vswitch":
# vhostapp runs twice, 3 s each, with a 1 s gap. The virtio side survives
# both, sees link down/up, and its own log says the reconnection succeeded.
# This is the QEMU deployment model: QEMU is the server, OVS-DPDK the client,
# so OVS can restart without restarting the VMs.
set -u
cd "$(dirname "$0")/.."
HERE=$PWD
ENV_SH=${ENV_SH:-/tmp/claude-0/-home-user-ai-lab/fae9d2b5-bcbe-5be9-a4f0-08ae6c821ee6/scratchpad/dpdk-env.sh}
# shellcheck disable=SC1090
[ -f "$ENV_SH" ] && source "$ENV_SH"
make -s vhostapp || exit 1

L=$(mktemp -d)
cleanup() {
	jobs -p | xargs -r kill -INT 2>/dev/null; sleep 1
	jobs -p | xargs -r kill -KILL 2>/dev/null
	rm -rf "$L" "$HERE/rc.sock" /var/run/dpdk/ch24-rc /var/run/dpdk/ch24-rc-vu
	return 0
}
trap cleanup EXIT INT TERM
rm -f rc.sock

echo "\$ dpdk-testpmd -l 0-1 --no-huge -m 256 --no-pci --file-prefix=ch24-rc-vu --vdev=virtio_user0,path=./rc.sock,server=1 -- --total-num-mbufs=8192 --forward-mode=txonly --stats-period 3 &"
timeout -s INT -k 5 16 dpdk-testpmd -l 0-1 --no-huge -m 256 --no-pci \
	--file-prefix=ch24-rc-vu --vdev=virtio_user0,path=$HERE/rc.sock,server=1 \
	-- --total-num-mbufs=8192 --forward-mode=txonly --stats-period 3 \
	> "$L/virtio.log" 2>&1 &
VPID=$!
sleep 2
for i in 1 2; do
	echo "\$ ./vhostapp -l 2 --no-huge -m 256 --no-pci --file-prefix=ch24-rc -- --client --seconds 3 ./rc.sock   # start $i"
	timeout -s INT -k 5 8 ./vhostapp -l 2 --no-huge -m 256 --no-pci \
		--file-prefix=ch24-rc --log-level=lib.vhost.config:warning \
		-- --client --seconds 3 "$HERE/rc.sock" 2>&1 |
		grep -E "flags =|\[x\]|connecting|new_device|destroy|exiting|mismatch|resent"
	sleep 1
done
wait $VPID
echo "--- virtio side (server=1) log"
sed 's/\x1b\[[0-9;]*[A-Za-z]//g' "$L/virtio.log" |
	grep -E "waiting for client|reconnection|link state|port 0 is down|Tx-pps|TX-packets: [0-9]+ +TX-dropped" |
	awk '!(/is down/ && seen++)'
