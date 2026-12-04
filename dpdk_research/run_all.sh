#!/usr/bin/env bash
# run_all.sh - run every chapter's code/run.sh in order and report PASS/FAIL per chapter.
#
# Usage:
#   ./run_all.sh [options]
#
# Options:
#   --only LIST     run only these chapters, e.g. --only 5,7,10-12
#   --from N        start at chapter N (default 1)
#   --to N          stop after chapter N (default 30)
#   --quick         skip the long optional measurement sweeps (LADDER=0 for ch09,
#                   SKIP_MATRIX=1 for ch24); everything else runs as usual
#   --timeout SEC   wall-clock limit per chapter (default 1200; ch09/ch22 take ~9 min)
#   --env FILE      environment script to source (sets PKG_CONFIG_PATH, PATH, DPDK_SRC)
#   --logs DIR      where to write one log per chapter (default: a new dir under ${TMPDIR:-/tmp})
#   --stop          stop at the first failing chapter
#   --list          list the chapters and exit
#   -h, --help      this help
#
# Environment script lookup (first match wins): --env FILE, $ENV_SH, $DPDK_ENV,
# common/env.sh (copy it from common/env.sh.example). The chosen file is
# exported as both ENV_SH and DPDK_ENV, the two names the chapter scripts read.
#
# A chapter PASSES when its run.sh exits with status 0 within the time limit.
# Each run.sh cleans up after itself (file prefixes, taps, veths, netns).
# Needs root (tap, veth, af_xdp, hugepages) and DPDK 26.11 built with
# common/build_dpdk.sh. Exit status: 0 if every selected chapter passed, 1 otherwise.
set -u

ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
FROM=1 TO=30 ONLY="" QUICK=0 TMO=1200 ENVFILE="" LOGDIR="" STOP=0 LIST=0

usage() { sed -n '2,/^set -u/p' "$0" | sed '$d' | sed 's/^# \{0,1\}//'; }

while [ $# -gt 0 ]; do
	case "$1" in
	--only)    ONLY=$2; shift 2 ;;
	--from)    FROM=$2; shift 2 ;;
	--to)      TO=$2; shift 2 ;;
	--quick)   QUICK=1; shift ;;
	--timeout) TMO=$2; shift 2 ;;
	--env)     ENVFILE=$2; shift 2 ;;
	--logs)    LOGDIR=$2; shift 2 ;;
	--stop)    STOP=1; shift ;;
	--list)    LIST=1; shift ;;
	-h|--help) usage; exit 0 ;;
	*) echo "run_all.sh: unknown option: $1 (try --help)" >&2; exit 2 ;;
	esac
done

# ---- chapter list (directory order = reading order) ----
mapfile -t CHAPTERS < <(cd "$ROOT/chapters" && ls -d [0-9][0-9]-*/ 2>/dev/null | sed 's#/$##' | sort)
if [ ${#CHAPTERS[@]} -eq 0 ]; then echo "run_all.sh: no chapters under $ROOT/chapters" >&2; exit 2; fi

title_of() {	# first heading of the chapter README
	local t
	t=$(sed -n '/^# /{s/^# *//; s/^Chapter [0-9]*[:.,]* *//; p; q}' "$ROOT/chapters/$1/README.md" 2>/dev/null)
	echo "${t:-$1}"
}

if [ "$LIST" = 1 ]; then
	for d in "${CHAPTERS[@]}"; do printf '%s  %s\n' "${d%%-*}" "$(title_of "$d")"; done
	exit 0
fi

# expand --only "5,7,10-12" into a set of numbers
declare -A WANT=()
if [ -n "$ONLY" ]; then
	IFS=',' read -ra parts <<< "$ONLY"
	for p in "${parts[@]}"; do
		if [[ $p =~ ^([0-9]+)-([0-9]+)$ ]]; then
			for ((i = 10#${BASH_REMATCH[1]}; i <= 10#${BASH_REMATCH[2]}; i++)); do WANT[$i]=1; done
		elif [[ $p =~ ^[0-9]+$ ]]; then WANT[$((10#$p))]=1
		else echo "run_all.sh: bad --only item: $p" >&2; exit 2
		fi
	done
fi

# ---- environment ----
if [ -z "$ENVFILE" ]; then
	for c in "${ENV_SH:-}" "${DPDK_ENV:-}" "$ROOT/common/env.sh"; do
		if [ -n "$c" ] && [ -f "$c" ]; then ENVFILE=$c; break; fi
	done
fi
if [ -n "$ENVFILE" ]; then
	[ -f "$ENVFILE" ] || { echo "run_all.sh: env file not found: $ENVFILE" >&2; exit 2; }
	ENVFILE=$(cd "$(dirname "$ENVFILE")" && pwd)/$(basename "$ENVFILE")
	# shellcheck disable=SC1090
	source "$ENVFILE"
	export ENV_SH=$ENVFILE DPDK_ENV=$ENVFILE
fi
if ! pkg-config --exists libdpdk 2>/dev/null; then
	echo "run_all.sh: pkg-config cannot find libdpdk." >&2
	echo "  Build DPDK with common/build_dpdk.sh, then: cp common/env.sh.example common/env.sh (edit it)" >&2
	echo "  or pass --env /path/to/env.sh" >&2
	exit 2
fi
[ "$(id -u)" -eq 0 ] || echo "run_all.sh: warning: not root; chapters that create tap/veth devices or use hugepages will fail" >&2
if [ "$QUICK" = 1 ]; then export LADDER=0 SKIP_MATRIX=1; fi

if [ -z "$LOGDIR" ]; then
	LOGDIR=$(mktemp -d "${TMPDIR:-/tmp}/dpdk-course-run.XXXXXX")
fi
mkdir -p "$LOGDIR"
LOGDIR=$(cd "$LOGDIR" && pwd)

echo "DPDK course: running chapter examples"
echo "  libdpdk  : $(pkg-config --modversion libdpdk)"
echo "  env file : ${ENVFILE:-<none, using current environment>}"
echo "  logs     : $LOGDIR"
echo "  timeout  : ${TMO}s per chapter$([ "$QUICK" = 1 ] && echo ', quick mode (LADDER=0 SKIP_MATRIX=1)')"
echo

declare -a R_NUM=() R_RES=() R_SEC=() R_TTL=()
npass=0 nfail=0 nskip=0
t_all=$SECONDS
trap 'echo; echo "run_all.sh: interrupted"; INTERRUPTED=1' INT TERM
INTERRUPTED=0

for d in "${CHAPTERS[@]}"; do
	num=$((10#${d%%-*}))
	if [ -n "$ONLY" ]; then [ -n "${WANT[$num]:-}" ] || continue
	else { [ "$num" -ge "$FROM" ] && [ "$num" -le "$TO" ]; } || continue
	fi
	[ "$INTERRUPTED" = 1 ] && break
	ttl=$(title_of "$d")
	script="$ROOT/chapters/$d/code/run.sh"
	log="$LOGDIR/$d.log"
	printf '[%02d] %-60.60s ' "$num" "$ttl"
	if [ ! -f "$script" ]; then
		res=SKIP; secs=0; nskip=$((nskip + 1))
		echo "no code/run.sh" > "$log"
	else
		t0=$SECONDS
		# run from the chapter's code/ dir, in its own process group so a timeout kills everything
		( cd "$ROOT/chapters/$d/code" && exec timeout -s INT -k 30 "$TMO" bash ./run.sh ) </dev/null >"$log" 2>&1
		rc=$?
		secs=$((SECONDS - t0))
		if [ $rc -eq 0 ]; then res=PASS; npass=$((npass + 1))
		elif [ $rc -eq 124 ] || [ $rc -eq 137 ]; then res="FAIL (timeout)"; nfail=$((nfail + 1))
		else res="FAIL (exit $rc)"; nfail=$((nfail + 1))
		fi
	fi
	printf '%-16s %4ds\n' "$res" "$secs"
	if [[ $res == FAIL* ]]; then
		echo "     last lines of $log:"
		tail -n 5 "$log" | sed 's/\x1b\[[0-9;]*m//g; s/^/       | /'
	fi
	R_NUM+=("$num") R_RES+=("$res") R_SEC+=("$secs") R_TTL+=("$ttl")
	if [ "$STOP" = 1 ] && [[ $res == FAIL* ]]; then break; fi
done

total=$((SECONDS - t_all))
echo
echo "================ summary ================"
for i in "${!R_NUM[@]}"; do
	printf 'ch%02d  %-16s %4ds  %s\n' "${R_NUM[$i]}" "${R_RES[$i]}" "${R_SEC[$i]}" "${R_TTL[$i]}"
done | tee "$LOGDIR/summary.txt"
printf '\n%d passed, %d failed, %d skipped in %dm%02ds. Logs: %s\n' \
	"$npass" "$nfail" "$nskip" $((total / 60)) $((total % 60)) "$LOGDIR" | tee -a "$LOGDIR/summary.txt"
[ "$nfail" -eq 0 ] && [ "$INTERRUPTED" = 0 ]
