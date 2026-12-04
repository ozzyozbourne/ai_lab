#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-3-Clause
# Chapter 29: service_lint.sh - lint dpdk-app.service offline and test
# prestart.sh against the leftovers of a SIGKILLed DPDK primary.
# No systemd runs here (PID 1 is not systemd); "systemd-analyze verify" and
# "systemd-analyze security --offline=yes" only parse unit files.
set -u
cd "$(dirname "$0")"
PFX=ch29-svc
T=$(mktemp -d)
cleanup() { rm -rf "$T" /run/dpdk/$PFX; rm -f /dev/hugepages/${PFX}map_*; }
trap cleanup EXIT INT TERM

echo "### PID 1 is '$(ps -p 1 -o comm=)', not systemd: units can be linted, not started"
echo
echo "\$ systemd-analyze verify dpdk-app.service        # as shipped"
systemd-analyze verify ./dpdk-app.service 2>&1; echo "[exit status $?]"

echo
echo "\$ systemd-analyze verify <copy with ExecStart paths pointing at this folder>"
sed -e "s#/usr/local/libexec/dpdk-app/prestart.sh#$PWD/prestart.sh#" \
    -e "s#/usr/local/bin/hello_dpdk#$PWD/hello_dpdk#" dpdk-app.service > "$T/dpdk-app.service"
systemd-analyze verify "$T/dpdk-app.service" 2>&1; echo "[exit status $?]"

echo
echo "\$ systemd-analyze verify <copy with two typos: Restart=sometimes, LimitMEMLOCK=lots>"
sed -e 's/^Restart=on-failure/Restart=sometimes/' -e 's/^LimitMEMLOCK=infinity/LimitMEMLOCK=lots/' \
	"$T/dpdk-app.service" > "$T/bad.service"
systemd-analyze verify "$T/bad.service" 2>&1 | sed "s#$T/##"; echo "[exit status ${PIPESTATUS[0]}  <- typos are warnings, not errors!]"

echo
echo "\$ systemd-analyze security --offline=yes dpdk-app.service | tail -4"
systemd-analyze security --offline=yes "$T/dpdk-app.service" 2>&1 | tail -4 | sed 's/ *$//'

echo
echo "### prestart.sh against a primary killed with SIGKILL"
echo "\$ timeout -s KILL 3 ./hello_dpdk -l 0 --no-pci -m 32 --file-prefix=$PFX --vdev=net_null0 -- --hold 30 &"
timeout -s KILL 3 ./hello_dpdk -l 0 --no-pci -m 32 --file-prefix=$PFX --vdev=net_null0 -- --hold 30 >/dev/null 2>&1 &
sleep 1
echo "\$ ./prestart.sh $PFX          # while it is still running"
./prestart.sh $PFX; echo "[exit status $?]"
{ wait; } 2>/dev/null
echo "(killed by SIGKILL: no handler ran, no rte_eal_cleanup)"
echo "\$ ls /run/dpdk/$PFX; ls /dev/hugepages | grep -c ${PFX}map_"
ls /run/dpdk/$PFX | tr '\n' ' '; echo
ls /dev/hugepages | grep -c "${PFX}map_"
echo "\$ ./prestart.sh $PFX          # after the crash"
./prestart.sh $PFX; echo "[exit status $?]"
echo "\$ ./prestart.sh $PFX          # idempotent"
./prestart.sh $PFX; echo "[exit status $?]"
echo "\$ ./prestart.sh '../etc'      # input validation"
./prestart.sh '../etc'; echo "[exit status $?]"
