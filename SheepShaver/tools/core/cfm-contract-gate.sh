#!/usr/bin/env bash
# cfm-contract-gate.sh — #101 CFM-publish contract ACCEPTANCE gate (TDD-for-the-fix).
#
# Asserts the FAITHFUL outcome of the CFM publish contract
# (docs/archive/2026-07/planning/newsheep/2026-07-01-cfm-publish-contract.md):
#
#   A NameRegistry fragment is PRESENT in the CFM CONNECT-RESOLVER store — the
#   +0x1c fragment list (head cell guest 0x1004d0dc = [locatorctx 0x1004d0c0+0x1c])
#   that the resolver search (0x500e438c -> 0x500e3cc0 -> 0x500e33a4) actually walks — AND that node has a
#   PREPARED BODY (node+8 != 0), i.e. the CFM PEF-prepare producer ran for NRLib.
#
# WHY THE TARGET CHANGED (2026-07-02, CanaryReaim +0x1c experiment):
#   The old gate asserted a name in store S = context+0x24. That was the WRONG store
#   (contract doc WRONG-STORE verdict): canary-1 called producer 0x500dd560 which DID
#   register into +0x24, yet the park PERSISTED — because the connect resolver does
#   NOT search +0x24. Measured at the park (NS_M18_CFMREG_DUMP): the +0x24 store holds
#   only a nameless bootstrap anchor (namelen=0, name=""), while the +0x1c resolver
#   store is EMPTY (*(0x1004d0dc)=0) => search miss => -2804 => park. The resolver
#   store (+0x1c) is the store the contract's consumer C reads; that is what to assert.
#
# WHY node+8 != 0 (not merely name-present) — POKE-IMMUNITY:
#   Two diagnostic canaries can put a NAME into the +0x1c list without a real fix:
#     - NS_M18_CFM_CANARY2 hand-forges a +0x1c node named "NameRegistryTraps" but with
#       NO prepared body; its node+8 stays 0 (and connect faults in prepare for lack of
#       a real PEF body — the "iceberg"). So a name-only signal is FORGEABLE.
#     - NS_M18_CFM_CONNECT forges the $ABE9 RoutineDescriptor downstream and touches no
#       store at all.
#   node+8 != 0 for a NameRegistry +0x1c node is the DIRECT output of the real CFM
#   PEF-prepare (it loads NRLib "Joy!peff" into a System-RAM image and links the prepared
#   body). Neither canary can produce it, so neither can green this gate. (Fallback signal:
#   boot advances PAST the 0x68067ed4 park — but that is only accepted with the poke gates
#   OFF; see below. The primary signal is the poke-immune node+8.)
#
# S40 site evidence now requires a V2 exact pre-handler or actual JIT block-leader
# observation at 0x500e1434. This witnesses a hook, not retirement or the identity
# of an importing parcel. Historical aggregate hits/zeros have unknown units.
# The store/output checks below remain the historical bounded CFM contract;
# neither their conjunction nor an entry hook establishes the whole causal chain.
#
# Usage: cfm-contract-gate.sh (--profile NAME | --prefs FILE)
#          [--timeout N] [--env 'EXTRA ...'] | --log FILE
# --log evaluates a retained log without launching a guest.
# Exit: 0 = bounded observations satisfy gate; 1 = outcome not satisfied;
#       2 = UNMEASURED or infrastructure/argument error.
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
[[ -d "$HERE/sheeplib" ]] || HERE="$(cd "$HERE/.." && pwd)"
TIMEOUT=60
EXTRA_ENV=""
LOG=""
OUT=""
REPLAY=0
PROFILE=""
PREFS=""
LAUNCH_RC=0
while [ $# -gt 0 ]; do
  case "$1" in
    --timeout|--env|--log|--profile|--prefs)
      [ $# -ge 2 ] && [ -n "$2" ] || {
        echo "[cfm-contract-gate] INFRA ERROR: $1 requires a nonempty value" >&2
        exit 2
      }
      case "$1" in
        --timeout) TIMEOUT="$2" ;;
        --env) EXTRA_ENV="$2" ;;
        --log) LOG="$2"; REPLAY=1 ;;
        --profile) PROFILE="$2" ;;
        --prefs) PREFS="$2" ;;
      esac
      shift 2 ;;
    *) echo "unknown arg: $1" >&2; exit 2 ;;
  esac
done

if [ "$REPLAY" = 1 ]; then
  if [ -n "$PROFILE" ] || [ -n "$PREFS" ]; then
    echo "[cfm-contract-gate] INFRA ERROR: --log is offline and cannot be combined with --profile or --prefs" >&2
    exit 2
  fi
elif [ -n "$PROFILE" ] && [ -n "$PREFS" ]; then
  echo "[cfm-contract-gate] INFRA ERROR: choose exactly one live launch owner: --profile or --prefs" >&2
  exit 2
elif [ -z "$PROFILE" ] && [ -z "$PREFS" ]; then
  echo "[cfm-contract-gate] INFRA ERROR: live mode requires an explicit --profile or --prefs owner" >&2
  exit 2
fi
if [ -n "$PREFS" ] && printf '%s\n' "$EXTRA_ENV" | grep -Eq '(^|[[:space:]])NS_M18_ATA_IMAGE='; then
  echo "[cfm-contract-gate] INFRA ERROR: --prefs owns writable media; NS_M18_ATA_IMAGE must be declared as a disk line in that template" >&2
  exit 2
fi

# HEAVY 8-gate diagnostic boot + the store-S walk (NS_M18_CFMREG_DUMP) + the S40 mechanism
# trace (NS_M18_DECODE_TRACE=0x500e1434 = the per-import CONNECT BODY; see S40.1 below).
# _PowerDispatch [0x67c] rung (2026-07-17): watch the 68k OS-trap slot 0x67c so we can read
# whether NativePowerMgrLib installed its real $A09F handler (see the [0x67c] block below).
# NS_JIT_WATCH_ADDR requires NS_JIT_TRACE_RING=1; DUMPS=0 keeps it report-only (no ring floods).
GATES="NS_M18_TRAMPOLINE=1 NS_M18_NK_SUPERVISOR=1 NS_M18_PAGED_MMU=1 NS_M18_LIVE_KDP=1 NS_NW_PIC=1 NS_NW_HOST_IRQ=1 NS_NW_IRQ_CONSUME=1 NS_M18_HEAVY_68K=1 NS_M18_CFMREG_DUMP=0x100538d0 NS_M18_DECODE_TRACE=0x500e1434 NS_M18_CFM_PROGRESS=1 NS_JIT_TRACE_RING=1 NS_JIT_WATCH_ADDR=67c NS_JIT_WATCH_DUMPS=0"
[ -n "$EXTRA_ENV" ] && GATES="$GATES $EXTRA_ENV"

if [ "$REPLAY" = 0 ]; then
  set +e
  if [ -n "$PROFILE" ]; then
    # `sheep boot` resolves the profile's logical assets and asks the slot wrapper
    # for its per-run writable media copy. Calling the slot wrapper directly here
    # used to leave the arm and medium implicit (#1460).
    SHEEP="${NS_CFM_CONTRACT_SHEEP:-$HERE/sheep}"
    OUT="$("$SHEEP" boot --profile "$PROFILE" --label cfm-contract-gate --timeout "$TIMEOUT" --env "$GATES" 2>&1)"
    LAUNCH_RC=$?
  else
    # A direct prefs owner is the supported low-level path. ss-slot-boot copies
    # each disk line into the run directory before launch. Remove an ambient ATA
    # image at the process boundary: the wrapper's --unset filters its configured
    # overlays, but deliberately does not rewrite its inherited environment.
    SLOT_BOOT="${NS_CFM_CONTRACT_SLOT_BOOT:-$HERE/ss-slot-boot.sh}"
    OUT="$(env -u NS_M18_ATA_IMAGE "$SLOT_BOOT" --prefs "$PREFS" --label cfm-contract-gate --timeout "$TIMEOUT" --env "$GATES" 2>&1)"
    LAUNCH_RC=$?
  fi
  set -e
  # The slot wrapper emits this receipt only after its child has exited, timeout
  # provenance has settled, and the lease is released. A path printed by a
  # failing launcher is not enough to authorize a retained log (#1471).
  COMPLETION="$(printf '%s\n' "$OUT" | grep -E '^SLOT=[0-9]+ RUNDIR=[^ ]+ EXIT=[0-9]+ TIMED_OUT=[01] LOG=[^ ]+ DIAG=[^ ]+$' || true)"
  COMPLETION_N="$(printf '%s\n' "$COMPLETION" | grep -c . || true)"
  if [ "$COMPLETION_N" -ne 1 ]; then
    echo "[cfm-contract-gate] INFRA ERROR: live launcher produced $COMPLETION_N valid completion receipts; need exactly one" >&2
    printf '%s\n' "$OUT" | tail -5 >&2
    exit 2
  fi
  SUMMARY_EXIT="$(printf '%s\n' "$COMPLETION" | sed -n 's/.* EXIT=\([0-9][0-9]*\) TIMED_OUT=.*/\1/p')"
  SUMMARY_TIMED_OUT="$(printf '%s\n' "$COMPLETION" | sed -n 's/.* TIMED_OUT=\([01]\) LOG=.*/\1/p')"
  SUMMARY_RUNDIR="$(printf '%s\n' "$COMPLETION" | sed -n 's/^SLOT=[0-9][0-9]* RUNDIR=\([^ ]*\) EXIT=.*/\1/p')"
  LOG="$(printf '%s\n' "$COMPLETION" | sed -n 's/.* LOG=\([^ ]*\) DIAG=.*/\1/p')"
  if [ "$LAUNCH_RC" -ne "$SUMMARY_EXIT" ]; then
    echo "[cfm-contract-gate] INFRA ERROR: launcher exit $LAUNCH_RC disagrees with completion EXIT=$SUMMARY_EXIT" >&2
    printf '%s\n' "$OUT" | tail -5 >&2
    exit 2
  fi
  if [ "$LOG" != "$SUMMARY_RUNDIR/boot.log" ]; then
    echo "[cfm-contract-gate] INFRA ERROR: completion LOG is not the slot-owned RUNDIR/boot.log" >&2
    printf '%s\n' "$OUT" | tail -5 >&2
    exit 2
  fi
  if [ "$SUMMARY_TIMED_OUT" -eq 0 ] && [ "$SUMMARY_EXIT" -ne 0 ]; then
    echo "[cfm-contract-gate] UNMEASURED: live launch ended with EXIT=$SUMMARY_EXIT without completing the timed observation window" >&2
    printf '%s\n' "$OUT" | tail -5 >&2
    exit 2
  fi
fi
if [ -z "${LOG:-}" ] || [ ! -f "$LOG" ]; then
  echo "[cfm-contract-gate] INFRA ERROR: no boot log produced" >&2
  printf '%s\n' "$OUT" | tail -5 >&2
  exit 2
fi

# Fail explicitly before unrelated historical grep pipelines can turn a missing
# trace into an unexplained set-e exit. The shared parser refuses partial/mixed
# protocols, and zero/fetch-attempt/containment observations cannot green it.
if SITE_RECEIPT="$(python3 "$HERE/diagnostics/decode_trace_receipt.py" --log "$LOG" --pc 500e1434)"; then
  S40_MECH_OK=1
else
  echo "[cfm-contract-gate] UNMEASURED: exact site observation unavailable"
  echo "$SITE_RECEIPT"
  exit 2
fi
echo "[cfm-contract-gate] site observation (not retirement or importing-parcel identity): $SITE_RECEIPT"

# The +0x1c resolver-store nodes (NS_M18_CFMREG_DUMP prints [CFMREG] L[i] ... node+8(body)=0x.. name="...").
STORE_L="$(grep -E '\[CFMREG\]  L\[' "$LOG" || true)"
echo "----- +0x1c resolver store (head 0x1004d0dc — the store the connect resolver walks) -----"
echo "${STORE_L:-  (no +0x1c nodes printed — list EMPTY or boot did not reach the CFM/atexit phase)}"
echo "  (for reference, +0x24 producer store — the OLD, wrong target:)"
grep -E '\[CFMREG\]  S\[' "$LOG" || echo "    (none)"
echo "----------------------------------------------------------------------------------------"

# ACCEPTANCE (poke-immune): a +0x1c node whose Pascal name matches NameRegistry AND whose
# node+8 (prepared body) is nonzero. A name-only node (node+8=0) is FORGEABLE by CANARY2 and
# does NOT satisfy this gate. The awk matches an L[] line with name ~NameRegistr and body!=0.
NR_PREPARED="$(printf '%s\n' "$STORE_L" | awk '
  /name="[^"]*[Nn]ame[Rr]egistr/ {
    if (match($0, /node\+8\(body\)=0x[0-9a-fA-F]+/)) {
      body = substr($0, RSTART+13, RLENGTH-13);
      if (body !~ /^0x0+$/) print;
    }
  }')"

# --- CFM-PREPARE PROGRESS LADDER (NS_M18_CFM_PROGRESS, 2026-07-06): the one line that makes every
# candidate's outcome instantly comparable. Read-only; emitted at atexit. Echo it prominently and,
# on RED, name WHICH rung failed so the 3-candidate fan-out reads at a glance. ---
PROGRESS_LINE="$(grep -E '\[CFM-PROGRESS\] descent' "$LOG" | tail -1 || true)"
echo "================================ CFM-PREPARE PROGRESS LADDER ================================"
if [ -n "$PROGRESS_LINE" ]; then
  echo "  $PROGRESS_LINE"
else
  echo "  (no [CFM-PROGRESS] line — NS_M18_CFM_PROGRESS not armed or boot did not reach atexit)"
fi
echo "============================================================================================"

# Rung verdict: parse the ladder cells and report the FIRST rung that failed.
if [ -n "$PROGRESS_LINE" ]; then
  P_DESCENT="$(printf '%s' "$PROGRESS_LINE" | grep -oE 'descent0x500e1434=-?[0-9]+' | sed 's/.*=//')"
  P_NRLIB="$(printf '%s' "$PROGRESS_LINE"   | grep -oE 'NRLib\.record\+8\[0x1004f1c8\]=0x[0-9a-fA-F]+' | grep -oE '0x[0-9a-fA-F]+$')"
  P_PROCMGR="$(printf '%s' "$PROGRESS_LINE" | grep -oE 'ProcMgr\.record\+8\[0x1004e3e0\]=0x[0-9a-fA-F]+' | grep -oE '0x[0-9a-fA-F]+$')"
  P_NODE8="$(printf '%s' "$PROGRESS_LINE"   | grep -oE 'node\+8=0x[0-9a-fA-F]+' | grep -oE '0x[0-9a-fA-F]+$')"
  P_ABE9="$(printf '%s' "$PROGRESS_LINE"    | grep -oE '\[0x1da4\]=0x[0-9a-fA-F]+' | grep -oE '0x[0-9a-fA-F]+$')"
  P_PARK="$(printf '%s' "$PROGRESS_LINE"    | grep -oE 'parkPC=0x[0-9a-fA-F]+' | grep -oE '0x[0-9a-fA-F]+$')"
  is_zero() { case "$1" in 0x0|0x00000000|"") return 0;; *) return 1;; esac; }
  POSCTL="(ProcMgr posctl $P_PROCMGR)"
  if [ "${P_DESCENT:-0}" -le 0 ] 2>/dev/null; then
    RUNG_VERDICT="rung 1 FAILED: descent 0x500e1434 never ran (hits=${P_DESCENT:-n/a}) — no NRLib-importing parcel enumerated as a connect target"
  elif is_zero "$P_NRLIB"; then
    RUNG_VERDICT="rung 2 FAILED: NRLib prepared? no (record+8=0, $POSCTL) — descent ran but NRLib PEF-prepare did not promote record+8"
  elif is_zero "$P_NODE8"; then
    RUNG_VERDICT="rung 3 FAILED: NRLib prepared but +0x1c resolver node+8=0 — node not linked/bodied into the resolver store"
  elif [ "$P_ABE9" = "0x5000e12e" ] || is_zero "$P_ABE9"; then
    RUNG_VERDICT="rung 4 FAILED: node+8 built but [0x1da4] still stub=$P_ABE9 (want 0x000c677c) — \$ABE9 RD not installed"
  elif [ "$P_PARK" = "0x68067ed4" ] || [ "$P_PARK" = "0x500047b0" ] || [ "$P_PARK" = "0x500047ae" ] || grep -qE '68067ed4' "$LOG"; then
    RUNG_VERDICT="rung 5 FAILED: park still present (parkPC=$P_PARK; 0x68067ed4 DR poll / 0x500047ae ROM Sad-Mac spin) — RD present but boot has not left the dsCoreErr park"
  else
    RUNG_VERDICT="all rungs cleared (descent=$P_DESCENT node+8=$P_NODE8 [0x1da4]=$P_ABE9 parkPC=$P_PARK)"
  fi
else
  RUNG_VERDICT="ladder line ABSENT — cannot attribute a rung (check NS_M18_CFM_PROGRESS + 8-gate boot)"
fi

# --- _PowerDispatch [0x67c] OS-TRAP-SLOT rung (2026-07-17, memory s327/s328) — a SEPARATE ROOT ---
# The dsCoreErr=12 the boot now parks on is NOT the NameRegistryLib $ABE9 wall above; it is the
# _PowerDispatch ($A09F) wall. [0x67c] is the guest-ABSOLUTE 68k OS-trap dispatch slot for OS trap
# 0x9F (0x400 + 0x9F*4 = 0x67c) — NOT KernelData+0x67c (a different NK cell). Boot-time the installer
# stub-fills every un-installed OS trap with 0x5000e12e (`moveq #$c,d0` = dsCoreErr 12 -> SysError).
# NativePowerMgrLib's own init (PMInitialize, the 0x50002090 (GSL+PMInitialize)/0x50198xxx band) is PREPARED but never
# RUNS on HEAVY, so [0x67c] stays the stub instead of the real handler 0x5019882e -> _PowerDispatch
# selector 0x22 returns dsCoreErr=12 and the boot parks. This rung reports whether [0x67c] holds the
# real handler. The DISCRIMINATOR is the VALUE (0x5019882e / 0x50198xxx code ptr vs the 0x5000e12e
# stub), NOT the writer pc: [0x67c] is a 68k OS-trap table, so BOTH the stub-fill AND a genuine
# install are done by 68k SetTrapAddress code running in the DR arena (MEASURED this run: the
# stub-fill writer pc=0x68091608, r24=0x5000e112 — a 0x680xxxxx arena PC, NOT 0x50198xxx). So the
# writer pc is reported for the record only; it is NOT a band-membership gate.
#
# Instrument: NS_JIT_WATCH_ADDR=67c (armed above). The edge-independent [WATCH-SAMPLE addr=0000067c
# value=..] line reads the settled cell even if it never changes off the stub; the [WATCH] pc=..
# addr=0000067c value=.. change-line (if any) carries the writer pc, reported below.
PD_STUB="5000e12e"                       # dsCoreErr-12 default-fill (RED)
PD_REAL="5019882e"                       # the real NativePowerMgr handler (ideal GREEN value)
# Latest settled value at 0x67c (last WATCH or WATCH-SAMPLE line, in file/chronological order):
V67C="$(grep -oE '(\[WATCH-SAMPLE addr=0000067c value=|\[WATCH\] pc=[0-9a-fA-F]+ addr=0000067c value=)[0-9a-fA-F]{8}' "$LOG" | tail -1 | grep -oE '[0-9a-fA-F]{8}$' || true)"
# Writer pc of the LAST change to 0x67c (reported for the record; NOT a green gate — see comment):
W67C_PC="$(grep -oE '\[WATCH\] pc=[0-9a-fA-F]+ addr=0000067c' "$LOG" | tail -1 | grep -oE 'pc=[0-9a-fA-F]+' | cut -d= -f2 || true)"
[ -n "${W67C_PC:-}" ] && W67C_NOTE="last writer pc=0x$W67C_PC" || W67C_NOTE="no change-line captured (cell settled before first sample)"

echo "===================== _PowerDispatch [0x67c] OS-trap-slot rung (SEPARATE root) ====================="
if [ -z "${V67C:-}" ]; then
  PD_VERDICT="RED: [0x67c] never sampled (watch did not fire — boot did not reach the trap-install phase,"
  PD_VERDICT="$PD_VERDICT or NS_JIT_TRACE_RING/WATCH_ADDR not armed)"
elif [ "$V67C" = "$PD_STUB" ]; then
  PD_VERDICT="RED: [0x67c]=0x$V67C = the dsCoreErr-12 STUB (moveq #\$c,d0) — NativePowerMgrLib PMInitialize"
  PD_VERDICT="$PD_VERDICT never ran; the real \$A09F _PowerDispatch handler (want 0x$PD_REAL) is NOT installed. [$W67C_NOTE]"
else
  case "$V67C" in
    50198*)
      PD_VERDICT="GREEN(value): [0x67c]=0x$V67C is a real handler in the NativePowerMgr 0x50198xxx band"
      [ "$V67C" = "$PD_REAL" ] && PD_VERDICT="$PD_VERDICT (== the expected 0x$PD_REAL)"
      PD_VERDICT="$PD_VERDICT — PMInitialize appears to have installed \$A09F _PowerDispatch. [$W67C_NOTE]" ;;
    *)
      PD_VERDICT="RED: [0x67c]=0x$V67C is not-yet-installed (uninit 0x0/0xffffffff or unexpected — not the"
      PD_VERDICT="$PD_VERDICT stub and not the 0x$PD_REAL-class handler). [$W67C_NOTE]" ;;
  esac
fi
echo "  $PD_VERDICT"
echo "  (REPORTING rung — additive: it does NOT change this gate's exit code, which the NameRegistryLib"
echo "   \$ABE9 contract above still owns. _PowerDispatch is a distinct root [s328: unification refuted].)"
echo "  POKE-IMMUNITY LEVEL: VALUE-ONLY — GREEN keys on the exact 0x50198xxx handler ptr, so a name/RD"
echo "   forge cannot green it, but a bare NS_SEED_MEM poke of 0x67c=0x$PD_REAL WOULD (writer pc is 68k"
echo "   arena for both real + poke, so it cannot discriminate). TODO (full mechanism poke-immunity):"
echo "   NS_M18_DECODE_TRACE the exact PMInitialize PPC block-entry PC (0x50002090 / 0x50198xxx band,"
echo "   needs disasm confirmation) so the rung asserts the LIB'S INIT RAN, not just that the cell settled."
echo "===================================================================================================="

# Fallback FAITHFUL signal: boot advanced PAST the 0x68067ed4 park — accepted ONLY with the
# forge poke OFF (NS_M18_CFM_CONNECT must not be in EXTRA_ENV), else it would institutionalize
# the forge. Park-still-present is detected by a HOT-PC/heartbeat mention of 68067ed4.
POKE_ON=0
printf '%s' "${EXTRA_ENV:-}" | grep -qE 'NS_M18_CFM_CONNECT=[^0]' && POKE_ON=1
PARK_PRESENT=0
grep -qE '68067ed4' "$LOG" && PARK_PRESENT=1

if [ -n "$NR_PREPARED" ] && [ "$S40_MECH_OK" = 1 ]; then
  echo "[cfm-contract-gate] GREEN: exact site hook observed AND NameRegistry resolver node has nonzero body:"
  echo "    $NR_PREPARED"
  echo "  These observations do not establish retirement, parcel identity or the full S40 causal chain."
  echo "  Log: $LOG"
  exit 0
elif [ "$REPLAY" = 0 ] && [ "$POKE_ON" = 0 ] && [ "$PARK_PRESENT" = 0 ] && [ "$S40_MECH_OK" = 1 ] && grep -qE 'program_max=8' "$LOG"; then
  echo "[cfm-contract-gate] GREEN (historical fallback): exact site hook observed, no park marker, program_max=8, forge flag absent."
  echo "  This is the retained fallback heuristic, not proof of import descent or complete boot. Log: $LOG"
  exit 0
elif [ "$REPLAY" = 1 ]; then
  echo "[cfm-contract-gate] UNMEASURED: no prepared node; replay cannot authorize the historical fallback without retained launch provenance. Log: $LOG"
  exit 2
else
  echo "[cfm-contract-gate] RED: exact site hook observed, but the retained CFM outcome criteria are not satisfied."
  echo "  LADDER VERDICT: $RUNG_VERDICT"
  echo "  This does not establish that import descent never ran. Log: $LOG"
  exit 1
fi
