#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-3-Clause
# pci_status.sh - Chapter 23: a READ-ONLY look at the PCI devices, the same
# information dpdk-devbind.py --status prints, taken straight from sysfs
# (dpdk-devbind.py needs 'lspci', which this machine does not have).
# It never binds or unbinds anything.
set -u
active=$(readlink -f /sys/class/net/eth0/device 2>/dev/null | sed 's#/virtio[0-9]*$##')
printf "%-13s %-8s %-6s %-6s %-12s %s\n" "PCI address" "class" "vendor" "device" "driver" "notes"
for d in /sys/bus/pci/devices/*; do
	a=$(basename "$d")
	drv=$(basename "$(readlink "$d/driver" 2>/dev/null)" 2>/dev/null)
	cls=$(cat "$d/class"); note=""
	case $cls in 0x0200*) note="Ethernet controller";; esac
	if [ "$(readlink -f "$d")" = "$active" ]; then
		note="$note, carries eth0 (*Active*: never bind it)"
	fi
	printf "%-13s %-8s %-6s %-6s %-12s %s\n" "$a" "${cls:0:6}" \
		"$(cat "$d/vendor")" "$(cat "$d/device")" "${drv:-none}" "$note"
done
echo
nic=$(basename "$active")
echo "BARs of $nic (start end flags, from $active/resource; zero lines omitted):"
awk '$1 != "0x0000000000000000" {printf "  BAR/region %d: %s - %s flags %s\n", NR-1, $1, $2, $3}' \
	"$active/resource"
echo
echo "IOMMU groups: $(ls /sys/kernel/iommu_groups 2>/dev/null | wc -l)"
echo "/dev/vfio: $(ls /dev/vfio 2>/dev/null || echo absent)   /dev/iommu: $([ -e /dev/iommu ] && echo present || echo absent)"
echo "vfio-pci driver loaded: $([ -d /sys/bus/pci/drivers/vfio-pci ] && echo yes || echo no)"
