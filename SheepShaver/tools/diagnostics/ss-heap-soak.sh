#!/usr/bin/env bash
# ss-heap-soak.sh — N-run determinism harness for the HEAVY heap/registry frontier (#82/#78).
#
# WHY: the HEAVY NewWorld boot is NON-DETERMINISTIC at the post-heap frontier — the same
# clean config flips between an out-of-RAM crash (ea=0xd3430000 @ r24=0x50077492) and the
# MemMgr free-walk SPIN (HOT-PC 0x680a5038 / 0x680b18a0), because the path races host 60Hz
# IRQ delivery. A single boot therefore can't gate a fix. This runs the SAME config N times
# via the slot protocol and tallies the outcome distribution, so "the fix works" becomes a
# measured rate (e.g. 0/20 spins AND 0/20 crashes) instead of one lucky run.
#
# USAGE:
#   tools/ss-heap-soak.sh [N] [-- <extra --env tokens>]
#   N            number of runs (default 8)
#   NS_SOAK_TIMEOUT   per-run timeout seconds (default 40)
#   NS_SOAK_BASEENV   override the base gate env (default = HEAVY 8-gate + NR_TRAP + NR_INIT=1)
#
# EXAMPLES:
#   tools/ss-heap-soak.sh 12
#   NS_SOAK_TIMEOUT=45 tools/ss-heap-soak.sh 20 -- 'NS_M18_HEAP_LIMIT=0x10100000'
#
# OUTPUT: one classified line per run + a distribution summary. Outcomes:
#   CRASH:<ea>@<r24>   SIGSEGV (EXIT=133); the ea/r24 identify the wall
#   SPIN:<hotpc>       free-walk spin / [ALARM] stall (EXIT=1 at timeout, guest still spinning)
#   ADVANCE            no crash, no spin, no alarm before timeout (candidate progress — inspect)
#   OTHER:<exit>       anything else (clean exit, early death) — inspect the log
set -u

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
[[ -d "$HERE/sheeplib" ]] || HERE="$(cd "$HERE/.." && pwd)"
BOOT="$HERE/ss-slot-boot.sh"

N="${1:-8}"; [[ "$N" =~ ^[0-9]+$ ]] || { echo "usage: $0 [N] [-- <extra env>]" >&2; exit 2; }
shift || true
EXTRA_ENV=""
if [[ "${1:-}" == "--" ]]; then shift; EXTRA_ENV="${*:-}"; fi

TIMEOUT="${NS_SOAK_TIMEOUT:-40}"
HEAVY8='NS_M18_TRAMPOLINE=1 NS_M18_NK_SUPERVISOR=1 NS_M18_PAGED_MMU=1 NS_M18_LIVE_KDP=1 NS_NW_PIC=1 NS_NW_HOST_IRQ=1 NS_NW_IRQ_CONSUME=1 NS_M18_HEAVY_68K=1'
BASEENV="${NS_SOAK_BASEENV:-$HEAVY8 NS_M18_NR_TRAP=1 NS_M18_NR_INIT=1}"
FULLENV="$BASEENV${EXTRA_ENV:+ $EXTRA_ENV}"

echo "ss-heap-soak: N=$N timeout=${TIMEOUT}s"
echo "ss-heap-soak: env = $FULLENV"
echo

VERDICTS="$(mktemp -t ss-heap-soak.XXXXXX)"
trap 'rm -f "$VERDICTS"' EXIT
classify() {  # $1 = run dir
  local log="$1/boot.log" exit ea r24 hot
  exit="$(grep -oE 'EXIT=[0-9]+' "$1/exit" 2>/dev/null | head -1)"
  [[ -z "$exit" ]] && exit="EXIT=?"
  if grep -q '^SIGSEGV' "$log" 2>/dev/null; then
    ea="$(grep -E '^  ea ' "$log" | tail -1 | grep -oE '0x[0-9a-f]+' | tail -1)"
    r24="$(grep -E '^r24 |[^a-z]r24 ' "$log" | tail -1 | grep -oE 'r24 [0-9a-f]+' | head -1 | awk '{print $2}')"
    echo "CRASH:${ea:-?}@${r24:-?}"
  elif grep -qE 'HOT-PC pc=680(a5038|b18a0)|\[ALARM\]' "$log" 2>/dev/null; then
    hot="$(grep -oE 'HOT-PC pc=680[0-9a-f]+' "$log" | tail -1 | grep -oE '680[0-9a-f]+')"
    echo "SPIN:${hot:-alarm}"
  elif [[ "$exit" == "EXIT=1" ]]; then
    echo "ADVANCE"   # timed out with no crash/spin/alarm — inspect
  else
    echo "OTHER:${exit#EXIT=}"
  fi
}

for i in $(seq 1 "$N"); do
  out="$("$BOOT" --label soak-$i --timeout "$TIMEOUT" --env "$FULLENV" 2>&1)"
  rundir="$(grep -oE 'RUNDIR=[^ ]+' <<<"$out" | head -1 | cut -d= -f2)"
  exitc="$(grep -oE 'EXIT=[0-9]+' <<<"$out" | head -1)"
  [[ -n "$rundir" ]] && echo "$exitc" > "$rundir/exit"
  verdict="$(classify "$rundir")"
  echo "$verdict" >> "$VERDICTS"
  printf 'run %2d/%d: %-22s %s\n' "$i" "$N" "$verdict" "$rundir"
done

echo
echo "=== distribution (N=$N) ==="
sort "$VERDICTS" | uniq -c | sort -rn | sed 's/^/  /'
