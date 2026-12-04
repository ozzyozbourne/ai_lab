#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-3-Clause
# Chapter 29: abi_inspect.sh - what "ABI 27" means on disk.
# Reads the installed shared libraries (read-only): sonames, the versioned
# PMD plugin directory, and the symbol-version tags that separate stable
# (DPDK_27), EXPERIMENTAL and INTERNAL symbols.
set -u
cd "$(dirname "$0")"
ENV_SH=${ENV_SH:-/tmp/claude-0/-home-user-ai-lab/fae9d2b5-bcbe-5be9-a4f0-08ae6c821ee6/scratchpad/dpdk-env.sh}
# shellcheck disable=SC1090
[ -f "$ENV_SH" ] && source "$ENV_SH"
L=$(pkg-config --variable=libdir libdpdk)
short() { sed "s#$L#\$LIBDIR#g"; }

echo "\$ cat \$DPDK_SRC/VERSION \$DPDK_SRC/ABI_VERSION"
echo "    $(cat "$DPDK_SRC/VERSION")   ABI $(cat "$DPDK_SRC/ABI_VERSION")"
echo "\$ pkg-config --modversion libdpdk"
echo "    $(pkg-config --modversion libdpdk)"

echo
echo "\$ ls -l \$LIBDIR/librte_eal.so*      # dev link -> soname link -> real file"
ls -l "$L"/librte_eal.so* | awk '{print "    " $9, $10, $11}' | short
echo "\$ readelf -d librte_eal.so.27.0 | grep -E 'SONAME|NEEDED.*rte'"
readelf -d "$L/librte_eal.so.27.0" | grep -E 'SONAME|NEEDED.*rte' | sed 's/^ *0x[0-9a-f]* */    /'

echo
echo "\$ ls \$LIBDIR/dpdk/        # PMD plugins live in a directory named after the ABI"
ls "$L/dpdk/" | sed 's/^/    /'
echo "    $(ls "$L/dpdk/pmds-27.0" | grep -c '\.so$') driver .so links, e.g. $(ls "$L/dpdk/pmds-27.0" | grep '\.so$' | head -4 | tr '\n' ' ')"

echo
echo "\$ objdump -T <lib> | count symbols per version tag"
printf "    %-22s %8s %13s %9s\n" library DPDK_27 EXPERIMENTAL INTERNAL
for lib in eal ethdev mbuf mempool net ring; do
	objdump -T "$L/librte_$lib.so" | awk -v lib="librte_$lib.so" '
		/ DPDK_27 /      { s++ }
		/ EXPERIMENTAL / { e++ }
		/ INTERNAL /     { i++ }
		END { printf "    %-22s %8d %13d %9d\n", lib, s, e, i }'
done
echo "\$ objdump -T librte_net.so | grep -E ' rte_net_get_ptype$| rte_pktmbuf'   ; objdump -T librte_mbuf.so | grep __rte_pktmbuf_read"
objdump -T "$L/librte_net.so" | grep -E ' rte_net_get_ptype$' | awk '{print "    " $(NF-1), $NF}'
objdump -T "$L/librte_mbuf.so" | grep -E '__rte_pktmbuf_read$' | awk '{print "    " $(NF-1), $NF}'
echo "\$ objdump -T librte_ethdev.so | grep -m3 EXPERIMENTAL"
objdump -T "$L/librte_ethdev.so" | grep -m3 ' EXPERIMENTAL ' | awk '{print "    " $(NF-1), $NF}'

echo
echo "### what the compiler does with the markers (lib/eal/include/rte_compat.h)"
CF="-Wall $(pkg-config --cflags libdpdk)"
echo "\$ gcc -Wall -c abi_markers.c                                  # calls an __rte_experimental API"
gcc $CF -c abi_markers.c -o /dev/null 2>&1 | grep -E 'warning|error' | sed 's/^/    /'; echo "    [exit status ${PIPESTATUS[0]}]"
echo "\$ gcc -Wall -DALLOW_EXPERIMENTAL_API -c abi_markers.c"
gcc $CF -DALLOW_EXPERIMENTAL_API -c abi_markers.c -o /dev/null 2>&1 | sed 's/^/    /'; echo "    [exit status ${PIPESTATUS[0]}]"
echo "\$ gcc -Wall -DALLOW_EXPERIMENTAL_API -DUSE_INTERNAL -c abi_markers.c   # calls an __rte_internal API"
gcc $CF -DALLOW_EXPERIMENTAL_API -DUSE_INTERNAL -c abi_markers.c -o /dev/null 2>&1 | grep -E 'warning|error' | sed 's/^/    /'; echo "    [exit status ${PIPESTATUS[0]}]"

echo
echo "### run-time version of a static binary"
./hello_dpdk -l 0 --no-pci --no-huge -m 32 --in-memory --no-telemetry --log-level=lib.eal:error 2>&1 | grep '^DPDK'
