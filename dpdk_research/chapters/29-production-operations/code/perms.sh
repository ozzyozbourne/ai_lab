#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-3-Clause
# Chapter 29: perms.sh - who can talk to a running DPDK process?
#
# The EAL creates <base>/dpdk and <base>/dpdk/<prefix> with mode 0700 and its
# files with 0600 (lib/eal/unix/eal_filesystem.c); the two UNIX sockets
# (mp_socket for secondaries, dpdk_telemetry.v2 for telemetry) get their mode
# from the process umask. connect() on a UNIX socket needs search (x) on
# every directory and WRITE permission on the socket file.
#
# Experiment: a service (root here) and a monitoring agent (uid 29031, member
# of group 29030 "dpdkmon"; numeric ids, no accounts are created). Base dir is
# a private RUNTIME_DIRECTORY (the variable systemd sets for RuntimeDirectory=,
# honoured by the EAL even for root) so the shared /run/dpdk is never touched.
set -u
cd "$(dirname "$0")"
PFX=ch29-perm
BASE=/tmp/ch29-perm-rt
MON="setpriv --reuid=29031 --regid=29031 --groups=29030"
cleanup() { [ -n "${APP:-}" ] && kill -INT "$APP" 2>/dev/null; wait 2>/dev/null; rm -rf "$BASE"; }
trap cleanup EXIT INT TERM
mkdir -p -m 0755 "$BASE"

probe() {   # can uid 29031 (group 29030) open the telemetry socket?
	$MON python3 -I -c '
import socket, sys
s = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
try:
    s.connect(sys.argv[1]); s.recv(1024); s.send(b"/eal/params"); print("    monitor: connected, /eal/params ->", s.recv(4096).decode()[:60] + "...")
except OSError as e:
    print("    monitor: connect failed:", e.strerror)
' "$BASE/dpdk/$PFX/dpdk_telemetry.v2"
}
start() {   # start <umask>
	( umask "$1"; RUNTIME_DIRECTORY=$BASE exec timeout -s INT -k 2 20 ./hello_dpdk -l 0 --no-pci --no-huge -m 32 \
		--file-prefix=$PFX --vdev=net_null0 -- --hold 15 > /dev/null 2>&1 ) &
	APP=$!
	for _ in $(seq 60); do [ -S "$BASE/dpdk/$PFX/dpdk_telemetry.v2" ] && break; sleep 0.05; done
}
stop() { kill -INT "$APP" 2>/dev/null; wait "$APP" 2>/dev/null; APP=; rm -rf "$BASE/dpdk"; }
show() { stat -c '    %A %U:%G %n' "$BASE/dpdk" "$BASE/dpdk/$PFX" "$BASE/dpdk/$PFX/config" \
	"$BASE/dpdk/$PFX/mp_socket" "$BASE/dpdk/$PFX/dpdk_telemetry.v2" | sed "s#$BASE#\$BASE#"; }

echo "### 1. defaults (umask 022)"
start 022; show; probe
echo "### 2. open the directories to group dpdkmon (chgrp 29030, chmod 0750), umask still 022"
chgrp 29030 "$BASE/dpdk" "$BASE/dpdk/$PFX" "$BASE/dpdk/$PFX/dpdk_telemetry.v2"
chmod 0750 "$BASE/dpdk" "$BASE/dpdk/$PFX"; show; probe
stop
echo "### 3. service started with umask 007, then the unit's ExecStartPost helper"
start 007
echo "\$ ./telemetry_share.sh $PFX \$BASE 29030"
./telemetry_share.sh $PFX "$BASE" 29030 | sed "s#$BASE#\$BASE#"; show; probe
echo "    (the monitor can now also reach mp_socket? $( $MON test -w "$BASE/dpdk/$PFX/mp_socket" && echo 'yes: chgrp only the telemetry socket in production' || echo 'no: mp_socket kept its root group'))"
stop
