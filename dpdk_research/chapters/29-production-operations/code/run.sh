#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-3-Clause
# Chapter 29: build and run every example. To refresh the captured output:
#     ./run.sh 2>&1 | tee expected_output.txt
#
# Everything is bounded by timeout, uses --no-pci, a unique --file-prefix
# (ch29-*) or --in-memory, at most -m 64 of hugepages, and cleans up after
# itself (runtime dirs, hugepage files, mounts made in private namespaces).
# Must run as root (setpriv, unshare, mount in a private namespace).
# Nothing here binds, unbinds or reconfigures eth0.
set -u
cd "$(dirname "$0")"
ENV_SH=${ENV_SH:-/tmp/claude-0/-home-user-ai-lab/fae9d2b5-bcbe-5be9-a4f0-08ae6c821ee6/scratchpad/dpdk-env.sh}
# shellcheck disable=SC1090
[ -f "$ENV_SH" ] && source "$ENV_SH"
export ENV_SH
TMP=$(mktemp -d)

PREFIXES="ch29-hello ch29-nr ch29-svc ch29-svc2 ch29-ctr ch29-perm ch29-mon ch29-rb"
cleanup() {
	for p in $PREFIXES; do
		rm -rf "/run/dpdk/$p" "/tmp/dpdk/$p"
		rm -f /dev/hugepages/"$p"map_* 2>/dev/null
	done
	rmdir /tmp/dpdk 2>/dev/null
	rm -rf "$TMP" crash.bin
}
trap cleanup EXIT INT TERM
strip() { sed 's/\x1b\[[0-9;]*[A-Za-z]//g'; }
section() { echo; echo "################ $*"; }

section "0. build (make: static, -Wall; fuzz drivers with -fsanitize=address,undefined)"
make -s all 2>&1 | grep -E 'warning|error' ; echo "[make exit status ${PIPESTATUS[0]}]"
python3 -I gen_inputs.py

section "1. sysprep.sh: read-only host report + recommended kernel command line"
./sysprep.sh 2>&1 | strip

section "2. vm_probe.sh: what this guest offers DPDK (read-only)"
./vm_probe.sh 2>&1 | strip

section "3. nonroot.sh: running as an unprivileged uid"
./nonroot.sh 2>&1 | strip

section "4. service_lint.sh: systemd unit lint + prestart.sh after SIGKILL"
./service_lint.sh 2>&1 | strip

section "5. container_unshare.sh: container-style isolation without Docker"
docker info >/dev/null 2>&1 || echo "(docker: $(command -v docker >/dev/null && echo 'no daemon running' || echo 'not installed') -> unshare instead)"
./container_unshare.sh 2>&1 | strip

section "6. perms.sh: who may connect to the telemetry socket"
./perms.sh 2>&1 | strip

section "7. abi_inspect.sh: sonames, pmds-27.0, symbol versions, ABI markers"
./abi_inspect.sh 2>&1 | strip

section "8. fuzzing the packet parser (gcc ASan+UBSan, replay + mutation)"
echo "\$ ls corpus/"
ls corpus | tr '\n' ' '; echo
echo "\$ ./fuzz_replay corpus 200000          # fixed parser"
timeout 60 ./fuzz_replay corpus 200000 2>&1 | strip
echo
asan() { grep -E '^replayed|new path|ERROR: AddressSanitizer|^READ of size|    #[0-2] |is located|^SUMMARY|== fuzz_replay' \
	| sed 's#/home/[^ ]*/code/##; s/ (BuildId[^)]*)//; s/0x[0-9a-f]\{8,\}/0x.../g; s/==[0-9]*==/==PID==/' | strip; }
echo "\$ ./fuzz_replay_bug corpus 200000      # -DBUG=1: trusts IHL and the first segment"
timeout 60 ./fuzz_replay_bug corpus 200000 > "$TMP/fz.log" 2>&1; rc=$?
asan < "$TMP/fz.log"; echo "[exit status $rc]"
echo "\$ cmp crash.bin corpus/udp4_2seg.bin && echo same"
cmp crash.bin corpus/udp4_2seg.bin && echo "same: an unmodified, VALID seed (UDP split over 2 mbuf segments) crashed the BUG build"
mkdir -p regress && cp crash.bin regress/udp4_2seg_chain.bin
echo
echo "\$ ./fuzz_replay_bug corpus-without-2seg 200000   # now the mutator has to find one"
mkdir -p "$TMP/c1" && cp corpus/*.bin "$TMP/c1/" && rm -f "$TMP/c1/"*2seg*
timeout 60 ./fuzz_replay_bug "$TMP/c1" 200000 > "$TMP/fz.log" 2>&1; rc=$?
asan < "$TMP/fz.log" | tail -n 12; echo "[exit status $rc]"
echo "\$ od -A d -t x1 crash.bin"
od -A d -t x1 crash.bin
echo "\$ ./fuzz_replay_bug crash.bin           # the saved input reproduces the bug"
./fuzz_replay_bug crash.bin 2>&1 | grep -E '^SUMMARY' | sed 's#/home/[^ ]*/code/##'
echo "\$ ./fuzz_replay crash.bin               # the fixed parser handles it"
./fuzz_replay crash.bin 2>&1
cp crash.bin regress/mutated_overread.bin
echo "\$ cp crash.bin regress/mutated_overread.bin; ./fuzz_replay regress    # what CI replays on every commit"
./fuzz_replay regress 2>&1
echo
echo "\$ ./fuzz_replay_odd corpus 2000         # -DODD_SPLIT=1: harness splits mbufs at odd offsets"
timeout 60 ./fuzz_replay_odd corpus 2000 2>&1 | grep -m2 'runtime error' | sed 's#/home/[^ ]*/code/##'
echo
echo "\$ make libfuzzer                        # clang -fsanitize=fuzzer,address,undefined"
make libfuzzer 2>&1 | grep -E 'cannot find' | sed 's/^/    /'
echo "[clang's sanitizer/fuzzer runtimes are not installed here: gcc + replay_main.c instead]"

section "9. golden_pcap_test.sh: CI regression test over net_pcap"
./golden_pcap_test.sh 2>&1 | strip; echo "[exit status ${PIPESTATUS[0]}]"
echo
echo "\$ BUG=1 ./golden_pcap_test.sh"
BUG=1 ./golden_pcap_test.sh 2>&1 | strip; echo "[exit status ${PIPESTATUS[0]}]"

section "10. rates_demo.sh: golden signals from live telemetry (seeded mbuf leak)"
./rates_demo.sh 2>&1 | strip

section "11. restart_budget.sh: rte_eal_init + port setup time vs -m (median of 5)"
./restart_budget.sh 2>&1 | strip

section "12. atlas.py: every example, app and usertool"
echo "\$ python3 -I atlas.py \$DPDK_SRC ../.. > atlas.json"
python3 -I atlas.py "$DPDK_SRC" ../.. > atlas.json
python3 -I - <<'PY'
import json
rows = json.load(open("atlas.json"))
for r in rows:
    if not r["runnable"]:
        print("  %-26s %-9s ch%-3s %s" % (r["name"], r["kind"], r["chapter"], r["note"]))
PY

section "13. exercise 3 solution: QinQ (802.1ad) and an IPv6 extension-header chain"
echo "\$ python3 -I solutions/ex3_seeds.py \$TMP/extra && ./fuzz_replay \$TMP/extra 50000"
python3 -I solutions/ex3_seeds.py "$TMP/extra" >/dev/null && timeout 60 ./fuzz_replay "$TMP/extra" 50000 2>&1 | grep -E '^replayed|^done|^results'
