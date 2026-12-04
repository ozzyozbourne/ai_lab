#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-3-Clause
# Chapter 26: build and run every example, cross-check the crypto results
# with the openssl command line tool and Python, run the prebuilt
# dpdk-test-crypto-perf (openssl sweep and crypto_scheduler), build and run
# dpdk-test-sad from app/test-sad, and run the exercise solutions.
#
# To refresh the captured output:
#     ./run.sh 2>&1 | tee expected_output.txt
#
# All runs: --no-pci, --no-huge, -m <= 256, unique --file-prefix=ch26-*,
# timeout -s INT. Only virtual crypto/event devices are used (crypto_null,
# crypto_openssl, crypto_scheduler, event_sw): no veths, taps or hugepages.
# Timings come from a shared 4-vCPU VM with software PMDs: they are printed
# as median (min..max) of 5 runs and are not hardware numbers.
set -u
cd "$(dirname "$0")"

ENV_SH=${ENV_SH:-/tmp/claude-0/-home-user-ai-lab/fae9d2b5-bcbe-5be9-a4f0-08ae6c821ee6/scratchpad/dpdk-env.sh}
# shellcheck disable=SC1090
[ -f "$ENV_SH" ] && source "$ENV_SH"
: "${DPDK_SRC:?DPDK_SRC must point to the DPDK 26.11 source tree}"
PERF=$(command -v dpdk-test-crypto-perf || echo "$DPDK_SRC/build/app/dpdk-test-crypto-perf")

PREFIXES="ch26-caps ch26-cbc ch26-gcm ch26-asym ch26-perf ch26-sch ch26-sad ch26-esp ch26-cea ch26-tsad ch26-ctr ch26-b32"
TMP=$(mktemp -d)
cleanup() {
	for p in $PREFIXES; do
		rm -rf "/var/run/dpdk/$p" "/run/dpdk/$p"
		rm -f /dev/hugepages/"$p"map_* 2>/dev/null
	done
	rm -rf "$TMP"
}
trap cleanup EXIT INT TERM

make -s all || { echo "build failed"; exit 1; }

# run <bin> <args...>: echo the command, run it bounded, strip ANSI colour
# codes and the EAL start-up lines that are identical for every run
run() {
	local bin=$1; shift
	echo
	echo "\$ $bin $*"
	timeout -s INT -k 5 30 stdbuf -oL "$bin" "$@" 2>&1 \
		| sed 's/\x1b\[[0-9;]*m//g' \
		| grep -v '^EAL: \(Detected\|Selected\|Multi-process\)'
	local rc=${PIPESTATUS[0]}
	[ "$rc" -ne 0 ] && echo "[exit status $rc]"
	return 0
}
hex() { od -An -tx1 | tr -d ' \n'; }

EAL="--no-pci --no-huge -m 128"

echo "=== 1. Capabilities: crypto_null and crypto_openssl (incl. rte_crypto_rsa_capa) ==="
run ./crypto_caps -l 0 $EAL --file-prefix=ch26-caps --vdev=crypto_null0 --vdev=crypto_openssl0

echo
echo "=== 2. AES-128-CBC + HMAC-SHA1 chain, checked against the openssl CLI ==="
run ./aes_cbc_hmac -l 0 $EAL --file-prefix=ch26-cbc --vdev=crypto_openssl0
echo
echo "--- the same computation with the openssl command line tool ---"
PT='DPDK lookaside crypto: 64 bytes of plaintext, exactly 4 blocks!!'
printf '%s' "$PT" | openssl enc -aes-128-cbc -nopad \
	-K "$(printf 0123456789abcdef | hex)" -iv "$(printf IVIVIVIVIVIVIVIV | hex)" > "$TMP/ct.bin"
echo "openssl enc  ciphertext: $(hex < "$TMP/ct.bin")"
echo "openssl dgst hmac-sha1:  $(openssl dgst -sha1 -mac HMAC -macopt key:hmac-sha1-key-20byte -r "$TMP/ct.bin" | cut -d' ' -f1)"

echo
echo "=== 3. AES-128-GCM AEAD: NIST vector, AUTH_FAILED, partial enqueue, CPU crypto ==="
run ./aes_gcm -l 0 $EAL --file-prefix=ch26-gcm --vdev=crypto_openssl0

echo
echo "=== 4. Asymmetric: MODEX and MODINV, checked against Python ==="
run ./asym_modexp -l 0 $EAL --file-prefix=ch26-asym --vdev=crypto_openssl0
echo
echo "--- python3: pow(b, 65537, n) and pow(b, -1, n) ---"
python3 -I -c 'n=0xC3517F119A2B44E5016D8E3F7790ABCD; b=0x123456789ABCDEF0; print(hex(pow(b, 65537, n)), hex(pow(b, -1, n)))'

echo
echo "=== 5a. dpdk-test-crypto-perf on crypto_openssl: buffer-size sweep, 5 runs each ==="
PERF_EAL="-l 0-1 --no-pci --no-huge -m 256 --file-prefix=ch26-perf --vdev=crypto_openssl0"
CBC_ARGS="--ptest throughput --devtype crypto_openssl --optype cipher-then-auth \
--cipher-algo aes-cbc --cipher-op encrypt --cipher-key-sz 16 --cipher-iv-sz 16 \
--auth-algo sha1-hmac --auth-op generate --auth-key-sz 64 --digest-sz 12"
GCM_ARGS="--ptest throughput --devtype crypto_openssl --optype aead --aead-algo aes-gcm \
--aead-op encrypt --aead-key-sz 16 --aead-iv-sz 12 --aead-aad-sz 8 --digest-sz 16"
COMMON="--buffer-sz 64,256,1024,2048 --total-ops 100000 --burst-sz 32 --silent"
echo "\$ dpdk-test-crypto-perf $PERF_EAL -- $CBC_ARGS $COMMON   (x5)"
echo "one raw run:"
# shellcheck disable=SC2086
timeout -s INT -k 5 60 "$PERF" $PERF_EAL -- $CBC_ARGS $COMMON 2>&1 | sed -n '/lcore id/,$p' | sed '/^$/d'
for i in 1 2 3 4 5; do
	# shellcheck disable=SC2086
	timeout -s INT -k 5 60 "$PERF" $PERF_EAL -- $CBC_ARGS $COMMON 2>/dev/null
done | python3 -I perf_median.py "AES-128-CBC + SHA1-HMAC (cipher-then-auth), 1 worker lcore"
echo "\$ dpdk-test-crypto-perf $PERF_EAL -- $GCM_ARGS $COMMON   (x5)"
for i in 1 2 3 4 5; do
	# shellcheck disable=SC2086
	timeout -s INT -k 5 60 "$PERF" $PERF_EAL -- $GCM_ARGS $COMMON 2>/dev/null
done | python3 -I perf_median.py "AES-128-GCM (aead), 1 worker lcore"

echo
echo "=== 5b. crypto_scheduler round-robin over two crypto_null vs one crypto_null (5 runs) ==="
NULL_ARGS="--ptest throughput --optype cipher-only --cipher-algo null --cipher-key-sz 0 \
--cipher-iv-sz 0 --total-ops 1000000 --burst-sz 32 --buffer-sz 64 --silent"
SCH_VDEV='crypto_scheduler0,worker=crypto_null0,worker=crypto_null1,mode=round-robin'
echo "\$ dpdk-test-crypto-perf -l 0-1 ... --vdev crypto_null0 --vdev crypto_null1 --vdev \"$SCH_VDEV\" -- --devtype crypto_scheduler $NULL_ARGS"
timeout -s INT -k 5 60 "$PERF" -l 0-1 --no-pci --no-huge -m 256 --file-prefix=ch26-sch \
	--vdev crypto_null0 --vdev crypto_null1 --vdev "$SCH_VDEV" -- --devtype crypto_scheduler \
	$NULL_ARGS 2>&1 | grep 'SCHEDULER_DRIVER'
for i in 1 2 3 4 5; do
	# shellcheck disable=SC2086
	timeout -s INT -k 5 60 "$PERF" -l 0-1 --no-pci --no-huge -m 256 --file-prefix=ch26-sch \
		--vdev crypto_null0 --vdev crypto_null1 --vdev "$SCH_VDEV" -- \
		--devtype crypto_scheduler $NULL_ARGS 2>/dev/null
done | python3 -I perf_median.py "crypto_scheduler (round-robin, 2 x crypto_null)"
for i in 1 2 3 4 5; do
	# shellcheck disable=SC2086
	timeout -s INT -k 5 60 "$PERF" -l 0-1 --no-pci --no-huge -m 256 --file-prefix=ch26-sch \
		--vdev crypto_null0 -- --devtype crypto_null $NULL_ARGS 2>/dev/null
done | python3 -I perf_median.py "crypto_null alone"

echo
echo "=== 6. IPsec SAD: SPI / SPI+DIP / SPI+DIP+SIP, most specific wins ==="
run ./ipsec_sad -l 0 $EAL --file-prefix=ch26-sad

echo
echo "=== 7. lib/ipsec ESP tunnel (lookaside none, AES-GCM on crypto_openssl) ==="
run ./ipsec_esp -l 0 $EAL --file-prefix=ch26-esp --vdev=crypto_openssl0

echo
echo "=== 8. Event crypto adapter, OP_NEW mode (event_sw + crypto_null, service lcore 2) ==="
run ./crypto_event_adapter -l 0-2 -S 2 $EAL --file-prefix=ch26-cea --vdev=event_sw0 --vdev=crypto_null0

echo
echo "=== 9. dpdk-test-sad (built from app/test-sad/main.c) ==="
TSAD_ARGS="-n 3000 -l 1000000 -b 32"
run ./dpdk-test-sad -l 0 --no-pci --no-huge -m 256 --file-prefix=ch26-tsad -- $TSAD_ARGS
echo
echo "--- 5 runs, lookup cost only ---"
for i in 1 2 3 4 5; do
	# shellcheck disable=SC2086
	timeout -s INT -k 5 30 ./dpdk-test-sad -l 0 --no-pci --no-huge -m 256 \
		--file-prefix=ch26-tsad -- $TSAD_ARGS 2>/dev/null | grep 'Average lookup cycles'
done | python3 -I -c '
import statistics, sys
v = [float(l.split()[3].rstrip(",")) for l in sys.stdin]
print("dpdk-test-sad lookup: median %.2f cycles/lookup (min %.2f, max %.2f), %d runs"
      % (statistics.median(v), min(v), max(v), len(v)))'

echo
echo "=== 10. Exercise solutions ==="
run ./aes_ctr_inplace -l 0 $EAL --file-prefix=ch26-ctr --vdev=crypto_openssl0
printf '%s' 'AES-CTR needs no padding: 42 bytes, done..' | openssl enc -aes-128-ctr \
	-K "$(printf 0123456789abcdef | hex)" -iv f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff > "$TMP/ctr.bin"
echo "openssl enc -aes-128-ctr:  $(hex < "$TMP/ctr.bin")"
run ./gcm_burst32 -l 0 $EAL --file-prefix=ch26-b32 --vdev=crypto_openssl0
echo
echo "--- exercise 3: scheduler in packet-size-distr mode (threshold 512) over two crypto_openssl ---"
PSD_VDEV='crypto_scheduler0,worker=crypto_openssl0,worker=crypto_openssl1,mode=packet-size-distr,mode_param=threshold:512'
echo "\$ dpdk-test-crypto-perf -l 0-1 ... --vdev \"$PSD_VDEV\" -- ${GCM_ARGS/crypto_openssl/crypto_scheduler} --buffer-sz 64,1024 (x5)"
for i in 1 2 3 4 5; do
	# shellcheck disable=SC2086
	timeout -s INT -k 5 60 "$PERF" -l 0-1 --no-pci --no-huge -m 256 --file-prefix=ch26-sch \
		--vdev crypto_openssl0 --vdev crypto_openssl1 --vdev "$PSD_VDEV" -- \
		${GCM_ARGS/crypto_openssl/crypto_scheduler} --buffer-sz 64,1024 --total-ops 100000 \
		--burst-sz 32 --silent 2>/dev/null
done | python3 -I perf_median.py "AES-128-GCM through crypto_scheduler packet-size-distr"

echo
echo "run.sh: done"
