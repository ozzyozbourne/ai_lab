#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-3-Clause
# Chapter 29: vm_probe.sh - READ-ONLY look at what a guest VM offers DPDK.
# Never binds, unbinds or reconfigures anything; eth0 carries this session.
set -u
ENV_SH=${ENV_SH:-/tmp/claude-0/-home-user-ai-lab/fae9d2b5-bcbe-5be9-a4f0-08ae6c821ee6/scratchpad/dpdk-env.sh}
# shellcheck disable=SC1090
[ -f "$ENV_SH" ] && source "$ENV_SH"

echo "### 1. Are we a guest?"
echo "cpu 'hypervisor' flag: $(grep -qw hypervisor /proc/cpuinfo && echo present || echo absent)"
echo "DMI product: $(cat /sys/class/dmi/id/product_name 2>/dev/null || echo 'n/a (no DMI: microVM such as Firecracker)')"

echo
echo "### 2. IOMMU inside the guest (vIOMMU)"
NG=$(find /sys/kernel/iommu_groups -mindepth 1 -maxdepth 1 2>/dev/null | wc -l)
echo "IOMMU groups: $NG"
if [ "$NG" = 0 ]; then
	echo "-> no vIOMMU: vfio-pci could only run with"
	echo "   'modprobe vfio enable_unsafe_noiommu_mode=1' (no DMA isolation, taints the kernel)"
fi
P=/sys/module/vfio/parameters/enable_unsafe_noiommu_mode
echo "vfio noiommu parameter: $( [ -r $P ] && cat $P || echo 'vfio module not loaded (no /sys/module/vfio)')"

echo
echo "### 3. The NIC (eth0) - read from sysfs because ethtool/lspci are not installed"
command -v ethtool >/dev/null || echo "(ethtool: not installed here; 'ethtool -i eth0' / 'ethtool -l eth0' would show driver and channels)"
D=$(readlink -f /sys/class/net/eth0/device)
PCI=$(basename "$(dirname "$D")")
echo "eth0 -> $(basename "$D") on PCI $PCI, driver $(basename "$(readlink "$D/driver")")"
echo "PCI id $(cat "/sys/bus/pci/devices/$PCI/vendor"):$(cat "/sys/bus/pci/devices/$PCI/device") (0x1af4:0x1041 = virtio 1.0 network device)"
echo "queues: $(ls /sys/class/net/eth0/queues | tr '\n' ' ') -> a single queue pair: no RSS to spread over cores"
echo "MTU: $(cat /sys/class/net/eth0/mtu)"
F=$(cat "$D/features" 2>/dev/null)
if [ -n "$F" ]; then
	echo "virtio feature bits negotiated (sysfs "features"): $F"
	bit() { [ "${F:$1:1}" = 1 ] && echo yes || echo no; }
	echo "  CSUM(0)=$(bit 0) GUEST_CSUM(1)=$(bit 1) MAC(5)=$(bit 5) MRG_RXBUF(15)=$(bit 15) CTRL_VQ(17)=$(bit 17) MQ(22)=$(bit 22) VERSION_1(32)=$(bit 32)"
fi

echo
echo "### 4. dpdk-devbind.py --status"
python3 -I "$DPDK_SRC/usertools/dpdk-devbind.py" --status 2>&1 | head -4
echo "(on a host with lspci it would list eth0 under 'Network devices using kernel driver'"
echo " marked *Active* because the routing table uses it: devbind will not touch it without --force)"
