#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-3-Clause
# Chapter 29: sysprep.sh - READ-ONLY report of how ready this host is for
# DPDK, followed by a recommended kernel command line. Changes nothing.
#   ./sysprep.sh            (root not required, but some files need it)
set -u
ENV_SH=${ENV_SH:-/tmp/claude-0/-home-user-ai-lab/fae9d2b5-bcbe-5be9-a4f0-08ae6c821ee6/scratchpad/dpdk-env.sh}
# shellcheck disable=SC1090
[ -f "$ENV_SH" ] && source "$ENV_SH"
U=$DPDK_SRC/usertools
hdr() { echo; echo "=== $*"; }

hdr "CPU layout (usertools/cpu_layout.py)"
python3 -I "$U/cpu_layout.py" | sed -n '/^cores/,$p' | sed '/^$/d'
NCPU=$(nproc --all)
VENDOR=$(grep -m1 vendor_id /proc/cpuinfo | awk '{print $3}')
echo "vendor: $VENDOR, $(grep -m1 'model name' /proc/cpuinfo | cut -d: -f2 | sed 's/^ //')"
echo "hypervisor flag: $(grep -qw hypervisor /proc/cpuinfo && echo yes '(we are a VM)' || echo no)"
echo "1 GB page support (pdpe1gb): $(grep -qw pdpe1gb /proc/cpuinfo && echo yes || echo no)"

hdr "Hugepages (usertools/dpdk-hugepages.py -s)"
python3 -I "$U/dpdk-hugepages.py" -s
for d in /sys/kernel/mm/hugepages/hugepages-*; do
	echo "$(basename "$d"): total=$(cat "$d/nr_hugepages") free=$(cat "$d/free_hugepages")"
done
echo "transparent hugepages: $(cat /sys/kernel/mm/transparent_hugepage/enabled)"
MEM_GB=$(awk '/MemTotal/ {printf "%d", $2/1048576}' /proc/meminfo)
echo "RAM: ${MEM_GB} GiB"

hdr "Kernel command line (/proc/cmdline), DPDK-relevant parameters only"
CMDLINE=$(cat /proc/cmdline)
found=0
for p in default_hugepagesz hugepagesz hugepages isolcpus nohz_full rcu_nocbs irqaffinity iommu intel_iommu amd_iommu processor.max_cstate intel_idle.max_cstate; do
	for w in $CMDLINE; do case $w in "$p"=*|"$p") echo "  $w"; found=1;; esac; done
done
[ $found = 0 ] && echo "  (none of the usual DPDK parameters are set)"
echo "isolated CPUs: '$(cat /sys/devices/system/cpu/isolated 2>/dev/null)'  nohz_full: '$(cat /sys/devices/system/cpu/nohz_full 2>/dev/null || echo n/a)'"
echo "default IRQ affinity mask: $(cat /proc/irq/default_smp_affinity)"
echo "irqbalance: $(command -v irqbalance >/dev/null && echo installed || echo 'not installed')   tuned: $(command -v tuned-adm >/dev/null && echo installed || echo 'not installed')"

hdr "IOMMU and VFIO"
NG=$(ls /sys/kernel/iommu_groups 2>/dev/null | wc -l)
echo "IOMMU groups: $NG $( [ "$NG" = 0 ] && echo '(no IOMMU enabled: vfio-pci would need no-IOMMU mode)')"
echo "vfio-pci module: $( [ -d /sys/module/vfio_pci ] && echo loaded || echo 'not loaded')"
echo "/dev/vfio: $(ls /dev/vfio 2>/dev/null | tr '\n' ' ' || true)"
echo "locked-memory limit (ulimit -l): $(ulimit -l) KiB"

hdr "Network devices (usertools/dpdk-devbind.py --status)"
python3 -I "$U/dpdk-devbind.py" --status 2>&1 | head -6
echo "fallback from sysfs:"
for n in /sys/class/net/*; do
	i=$(basename "$n"); [ -e "$n/device" ] || continue
	echo "  $i: pci=$(basename "$(readlink -f "$n/device/..")") driver=$(basename "$(readlink "$n/device/driver")") numa=$(cat "$n/device/../numa_node" 2>/dev/null) mtu=$(cat "$n/mtu") queues=$(ls "$n/queues" | tr '\n' ' ')"
done

hdr "Recommendation for THIS machine (not applied)"
LAST=$((NCPU - 1))
ISO="1-$LAST"
if grep -qw pdpe1gb /proc/cpuinfo; then
	NPG=$(( MEM_GB / 4 )); [ "$NPG" -lt 1 ] && NPG=1
	HP="default_hugepagesz=1G hugepagesz=1G hugepages=$NPG"
else
	NPG=$(( MEM_GB * 1024 / 2 / 4 ))
	HP="default_hugepagesz=2M hugepagesz=2M hugepages=$NPG"
fi
if [ "$VENDOR" = GenuineIntel ]; then IOMMU="intel_iommu=on iommu=pt"; else IOMMU="amd_iommu=on iommu=pt"; fi
# In a guest with no IOMMU groups, the hypervisor offers no vIOMMU: the
# IOMMU parameters would do nothing, and vfio-pci needs no-IOMMU mode.
NOVIOMMU=0
if grep -qw hypervisor /proc/cpuinfo && [ "$NG" = 0 ]; then NOVIOMMU=1; fi
if [ "$NOVIOMMU" = 1 ]; then
	echo "$HP isolcpus=$ISO nohz_full=$ISO rcu_nocbs=$ISO irqaffinity=0"
else
	echo "$HP isolcpus=$ISO nohz_full=$ISO rcu_nocbs=$ISO irqaffinity=0 $IOMMU"
fi
cat <<TXT
  $HP
      reserve hugepages at boot, before memory fragments (1/4 of ${MEM_GB} GiB RAM)
  isolcpus=$ISO
      the scheduler puts no ordinary tasks on CPUs $ISO: they are for lcores
  nohz_full=$ISO   rcu_nocbs=$ISO
      no periodic timer tick and no RCU callbacks on those CPUs (less jitter)
  irqaffinity=0
      device interrupts go to CPU 0, the housekeeping CPU (with the main lcore)
TXT
if [ "$NOVIOMMU" = 1 ]; then cat <<TXT
  (no $IOMMU)
      VM without IOMMU groups: the hypervisor exposes no vIOMMU, so these
      parameters would do nothing here. Either ask for a vIOMMU (e.g. QEMU
      -device intel-iommu) and then add them, or use vfio-pci in no-IOMMU mode
      (enable_unsafe_noiommu_mode=1: no DMA isolation, see vm_probe.sh)
TXT
else cat <<TXT
  $IOMMU
      turn the IOMMU on for vfio-pci DMA isolation; pass-through for host devices
TXT
fi
echo "Persist it: add to GRUB_CMDLINE_LINUX in /etc/default/grub, then update-grub (Debian/Ubuntu)"
echo "or grubby --update-kernel=ALL --args=\"...\" (RHEL/Fedora), and reboot."
