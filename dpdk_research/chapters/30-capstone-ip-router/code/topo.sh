# topo.sh - build and tear down the stage 3/4 topology (sourced by run.sh).
#
#   ch30ns1 [ch30b 10.30.1.2/24] ==veth== [ch30a] --+                 +-- [ch30c] ==veth== [ch30d 10.30.2.2/24] ch30ns2
#                                                  |   ch30nsr        |                     (+ 10.30.99.1/32 on lo)
#                                     net_af_packet0   (router)   net_af_packet1
#                                                  |                  |
#                                   ch30tap0 10.30.1.1/24     ch30tap1 10.30.2.1/24   <- kernel of ch30nsr
#
# The router process runs inside netns ch30nsr ("the router box"), so its
# taps, its kernel routes and the TCP server live there and the host
# namespace is never touched.
R="ip netns exec ch30nsr"
N1="ip netns exec ch30ns1"
N2="ip netns exec ch30ns2"

topo_down() {
	ip netns del ch30ns1 2>/dev/null
	ip netns del ch30ns2 2>/dev/null
	ip netns del ch30nsr 2>/dev/null   # takes ch30a/ch30c (and their peers) with it
	ip link del ch30a 2>/dev/null
	ip link del ch30c 2>/dev/null
	return 0
}

topo_up() {
	topo_down
	ip netns add ch30nsr && ip netns add ch30ns1 && ip netns add ch30ns2 || return 1
	ip link add ch30a type veth peer name ch30b || return 1
	ip link add ch30c type veth peer name ch30d || return 1
	ip link set ch30a netns ch30nsr; ip link set ch30c netns ch30nsr
	ip link set ch30b netns ch30ns1; ip link set ch30d netns ch30ns2
	for ns in "$R" "$N1" "$N2"; do $ns ip link set lo up; done
	for i in ch30a ch30c; do
		$R ip link set $i up
		# af_packet only COPIES frames: without this the router netns'
		# own kernel would also answer ARP and accept IP on the wires.
		# tc ingress runs after packet sockets got their copy. The filter
		# is a one-instruction classic BPF program "return 2" in
		# direct-action mode: 2 = TC_ACT_SHOT = drop. (This kernel has no
		# matchall classifier and no gact action, so no "action drop".)
		$R tc qdisc add dev $i clsact
		$R tc filter add dev $i ingress bpf da bytecode '1,6 0 0 2,'
	done
	$N1 ip addr add 10.30.1.2/24 dev ch30b; $N1 ip link set ch30b up
	$N1 ip route add default via 10.30.1.1
	$N2 ip addr add 10.30.2.2/24 dev ch30d; $N2 ip link set ch30d up
	$N2 ip route add default via 10.30.2.1
	$N2 ip addr add 10.30.99.1/32 dev lo          # a "remote network" behind ns2
	return 0
}

# wait until the router created its taps, then give them the router's IPs
taps_up() {
	local i
	for i in $(seq 100); do
		$R ip link show ch30tap1 >/dev/null 2>&1 && break
		sleep 0.1
	done
	$R ip addr add 10.30.1.1/24 dev ch30tap0
	$R ip addr add 10.30.2.1/24 dev ch30tap1
	$R ip link set ch30tap0 up
	$R ip link set ch30tap1 up
}

wire_mac() { $R cat /sys/class/net/$1/address; }
