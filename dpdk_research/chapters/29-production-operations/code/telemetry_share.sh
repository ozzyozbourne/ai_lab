#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-3-Clause
# Chapter 29: telemetry_share.sh <file-prefix> <runtime-base> <group> [timeout-s]
#
# ExecStartPost= helper for dpdk-app.service. The EAL creates
# <runtime-base>/dpdk and <runtime-base>/dpdk/<prefix> with mode 0700 owned by
# the service user (lib/eal/unix/eal_filesystem.c), so UMask=0007 alone does
# NOT let a monitoring agent in another group reach dpdk_telemetry.v2.
# This script waits for the telemetry socket to appear, then opens the two
# directories to <group> (chgrp + chmod 0750) and hands ONLY the telemetry
# socket to that group. mp_socket keeps the service's own group, so the
# monitoring group cannot attach as a secondary process.
# Tested by perms.sh (step 3). <group> may be a name or a numeric gid.
#
# Exit status: 0 = shared, 1 = socket did not appear in time, 2 = usage.
set -u
PFX=${1:-}; BASE=${2:-}; GRP=${3:-}; WAIT=${4:-10}
case $PFX in
	''|*/*|.*|*' '*) echo "telemetry_share: bad prefix '$PFX'"; exit 2 ;;
esac
[ -n "$BASE" ] && [ -n "$GRP" ] || { echo "usage: telemetry_share.sh <prefix> <runtime-base> <group> [timeout-s]"; exit 2; }
SOCK=$BASE/dpdk/$PFX/dpdk_telemetry.v2
# Type=simple: ExecStartPost runs right after fork, before rte_eal_init()
# has created the socket, so poll for it.
for _ in $(seq $((WAIT * 20))); do [ -S "$SOCK" ] && break; sleep 0.05; done
[ -S "$SOCK" ] || { echo "telemetry_share: $SOCK did not appear within ${WAIT}s"; exit 1; }
chgrp "$GRP" "$BASE/dpdk" "$BASE/dpdk/$PFX" "$SOCK" &&
chmod 0750 "$BASE/dpdk" "$BASE/dpdk/$PFX" &&
echo "telemetry_share: $SOCK shared with group $GRP"
