#!/usr/bin/env bash
# ex2_test.sh - acceptance test for exercise 2 (router_ex2 = router.c + solutions/ex2.patch).
# 5 frames tagged VLAN 100 must be routed (untagged, TTL 63) to ns2;
# 3 frames tagged VLAN 200 must be punted to the kernel (vlan_punt=3).
set -u
cd "$(dirname "$0")"
ENV_SH=${ENV_SH:-/tmp/claude-0/-home-user-ai-lab/fae9d2b5-bcbe-5be9-a4f0-08ae6c821ee6/scratchpad/dpdk-env.sh}
# shellcheck disable=SC1090
[ -f "$ENV_SH" ] && source "$ENV_SH"
source ./topo.sh
X=$(mktemp -d /tmp/ch30x.XXXXXX)
trap 'exec 7>&- 2>/dev/null; jobs -p | xargs -r kill -INT 2>/dev/null; sleep 0.3; topo_down; rm -rf /var/run/dpdk/ch30-ex2 "$X"' EXIT
make -s router_ex2 || exit 1
topo_up
$N1 python3 -I vethtool.py ch30b off >/dev/null; $N2 python3 -I vethtool.py ch30d off >/dev/null
M0=$(wire_mac ch30a); M1=$(wire_mac ch30c)
mkfifo "$X/ctl"; exec 7<>"$X/ctl"
timeout -s INT -k 5 30 $R stdbuf -oL ./router_ex2 -l 0-1 --no-pci --no-huge -m 256 --file-prefix=ch30-ex2 \
	--vdev=net_af_packet0,iface=ch30a,ignore_outgoing=1 --vdev=net_af_packet1,iface=ch30c,ignore_outgoing=1 \
	--vdev=net_tap0,iface=ch30tap0,mac=$M0 --vdev=net_tap1,iface=ch30tap1,mac=$M1 \
	-- --ip0 10.30.1.1 --ip1 10.30.2.1 --neigh 10.30.2.2,1,$($N2 cat /sys/class/net/ch30d/address) \
	< "$X/ctl" > "$X/r.log" 2>&1 &
RP=$!
taps_up; sleep 1
$N2 python3 -I sink.py ch30d 9000 2 --expect 5 > "$X/sink" & SP=$!; sleep 0.4
echo "\$ $N1 python3 -I solutions/vlan_send.py ch30b <router MAC> 100 5"
$N1 python3 -I solutions/vlan_send.py ch30b "$M0" 100 5
echo "\$ $N1 python3 -I solutions/vlan_send.py ch30b <router MAC> 200 3"
$N1 python3 -I solutions/vlan_send.py ch30b "$M0" 200 3
wait $SP; cat "$X/sink"
sleep 0.3
echo "\$ python3 -I tel.py ch30-ex2 /capstone/stats | (vlan keys)"
python3 -I tel.py ch30-ex2 /capstone/stats | grep -o '"vlan_[a-z]*": [0-9]*' | tee "$X/tel"
echo quit >&7; exec 7>&-; wait $RP
if grep -q PASS "$X/sink" && grep -q '"vlan_routed": 5' "$X/tel" && grep -q '"vlan_punt": 3' "$X/tel"; then
	echo "  [PASS] exercise 2: VLAN 100 routed untagged with TTL 63, VLAN 200 punted to the kernel"
else
	echo "  [FAIL] exercise 2"
fi
