#!/bin/bash
# gates.sh — run a gate tier and report ONE line per gate. See docs/HOW-WE-WORK.md.
#
# Usage:
#   tools/gates.sh <auto|docs|tools|host-cpp|e2e-offline|observer|observer-fast|observer-full|inner|task|task-observer|full|full-observer|product-smoke|golden|nvram> [--reason "why this tier"] [--base <ref>] [--print-only]
#
# Tiers:
#   auto   deterministically select (and run, or print with --print-only) the
#            narrowest sound gate tier from changed paths against --base <ref>
#            (default: origin/main) plus tools/observer-tier-surfaces.txt:
#            docs -> tools -> host-cpp -> e2e-offline -> product-smoke -> task -> task-observer.
#   docs   documentation-only change (~seconds, NO build, NO boot):
#            broken links + conflict markers. That is the whole list, on purpose
#            (2026-09 freeze): a gate that reddens on an ordinary source edit
#            polices documents, not the emulator, and teaches people to skip it.
#            REFUSES if committed, staged, unstaged, or untracked checkout state
#            touches non-doc files, or if that scope cannot be inspected (override:
#            GATES_DOCS_ALLOW_CODE=1 plus nonblank --reason, and carry that reason into the PR body).
#   tools  tooling-only change (NO emulator build, NO test-jit, NO boot): doc gates
#            + root tools/ unit tests + poke lint + runner inventory + CI
#            test-tools-ci. REFUSES unless every changed path (committed, staged,
#            unstaged, untracked) is documentation, tools/**, SheepShaver/mk/*.txt,
#            .github/workflows/*.yml (*.yaml), or SheepShaver/tools/** other than
#            the emulator build's own inputs;
#            REFUSES a registered observer surface (use task-observer). No override:
#            a change it refuses needs the tier it names.
#   e2e-offline  e2e harness + docs only (NO emulator build, NO test-jit, NO boot):
#            doc gates + offline harness tests (fast and host stages on macOS).
#            REFUSES unless every
#            changed path (committed, staged, unstaged, untracked) is under
#            SheepShaver/e2e/ or docs (excluding addresses.tsv), and REFUSES any
#            registered observer surface (use task-observer). Missing e2e/.venv
#            is UNMEASURED.
#   host-cpp  standalone host C++/tooling targets + docs (NO emulator build,
#            NO test-jit, NO boot): doc gates (incl. check_test_references.py)
#            + gate-poke-lint + env catalogue parity + sheepssl-unit-test
#            + printer, guest bridges, station disk, VDE policy and peer build,
#            and Guest Tools tests. REFUSES unless every changed path
#            (committed, staged, unstaged, untracked) is in the host-cpp
#            allowlist or docs (excluding addresses.tsv), and REFUSES any
#            registered observer surface (use task-observer).
#   observer / observer-full diagnostic-observer edits, before CI (NO emulator
#            build/boot): lane mutation + unit + audit + inventory + full
#            test-tools-ci. `observer` retains this historical full contract.
#   observer-fast the cheap pre-push observer route: prerequisites + lane
#            mutation/unit/audit + runner inventory. Policy edits escalate to
#            the full route; this is not whole-CI equivalence.
#   inner  per-commit (~1 min warm):
#            build-ss · NS_HARNESS_BATCH=1 test-jit · machine suite
#   task   per-task: inner WITHOUT batch test-jit + plain test-jit (or batch test-jit
#            when no CPU/JIT/MMU/ROM/ABI/build-config inputs changed;
#            NS_GATES_FULL_JIT=1 forces plain test-jit) + offline harness tests + poke lint
#            + rom-harness link. check-portable and the ROM planner are CI-certified
#            when the branch triggers machine-tests.yml, else run here (merge only
#            on all-pass CI; NS_GATES_RUN_CI_STEPS=1 always runs them here).
#            Policy: Ken 2026-11-07, docs/planning/2026-11-07-GATE-POLICY.md.
#   task-observer selected observer surfaces: observer-fast then task in one source transaction
#   full   risk-based: task + 9.2.2 `make e2e` + paravirtual `make e2e-oldworld`
#            (boots the emulator twice!). Without ROM 1.1 / 8.6 harness assets the
#            OldWorld gate is UNMEASURED (named in the verdict) and the rest runs.
#            + product-smoke
#   product-smoke  SheepStation product smoke (NO emulator build, NO guest):
#            splits offline checks/UI-test build (`make e2e-smoke-offline` under
#            a SHARED gate lock) and the packaged surface tour (`make e2e-smoke-tour`
#            under dedicated `/tmp/ns-gui-lock`). Needs `pnpm install` and a GUI session;
#            missing node_modules is UNMEASURED. Run it on any SheepStation/** change (#2087).
#   golden `make e2e-golden-path` after `sheep doctor --require golden`:
#            proprietary assets or GUI/build readiness missing = UNMEASURED;
#            the real multi-lifecycle journey runs only when doctor says READY.
#            A desktop measured locked mid-journey is UNMEASURED too (#2501).
#   full-observer selected observer surfaces: observer then full in one source transaction
#   nvram  native NVRAM regression, with NVRAM_SYSTEM=<installed 9.2.2 disk>:
#            make e2e-nvram; proprietary media missing = UNMEASURED.
#
# Output contract (what agents read INSTEAD of full gate logs):
#   GATE <name>: PASS|FAIL|UNMEASURED (<detail>, <N>s)        — one line per gate
#   ...on FAIL: the failing gate's last 20 log lines, then stop (fail-fast)
#   GATES <tier>: PASS|FAIL|UNMEASURED (<k>/<n> gates[, reason: ...])  — final verdict
#
# Exit status: 0 iff every gate in the tier passed. Per-gate logs are kept in
# $GATES_TMPDIR (default: a fresh mktemp dir, path printed at the end) for audit.
#
# Host gate lock (#39: #3021-hardened kernel flock via ns_flock.py):
#   - Lock-free offline tiers (`docs`, `observer-fast`, `host-cpp`, `tools`) and
#     `golden` (which takes shared boot admission + per-stage `/tmp/ns-gui-lock`)
#     do not acquire `/tmp/ns-gates-lock`.
#   - Shared gate tiers (`e2e-offline`, `observer`, `observer-full`, `inner`,
#     `task`, `task-observer`, `full`, `full-observer`, `nvram`, and the offline
#     phase of `product-smoke`) overlap up to `NS_GATES_SHARED_MAX` (default 3)
#     with `BUILD_JOBS=6` and `NS_E2E_PYTEST_JOBS=4` (scoped to `e2e-test` only).
#   - macOS desktop-focus tours (`e2e-smoke-tour`, `golden` WebView stages) take
#     dedicated `/tmp/ns-gui-lock` (`NS_GUI_LOCK_ROOT`), never blocking headless gates.
#   - Unclassified tiers default to exclusive, and `NS_GATES_LOCK_MODE=exclusive`
#     opts any tier into exclusive mode. Waiters queue in FIFO order bounded by
#     `NS_GATES_LOCK_WAIT` (default 7200s; still queued = UNMEASURED).
#   - The separate build/gate measurement hold (`ns-measurement-lease.sh`) was
#     retired in #39; timing benchmarks serialize via `ns-host-lease exclusive`.
# Before queueing, the build tiers (inner, task*, full*) check that the emulator tree
# is configured and its configure is not stale (#1197); either is a pre-lock
# UNMEASURED gate that took no lock and ran nothing. NS_GATES_PRELOCK_PREFLIGHT=0
# restores the old order (found by build-ss after the queue).
#
# Tool-unit fan-out: the `observer tool units` gate runs test-tools-ci's module list
# one process per module, NS_GATES_TOOL_JOBS at a time (default 4; 1 = the serial
# CI command), via tools/unittest_fanout.py.
# A crashed holder never wedges the queue: the kernel drops the flock when its
# holder process exits, and the holder exits when this runner does.
# Override: NS_GATES_SKIP_HOST_LOCK=1 (printed loudly; runs concurrently with
# the holder and contaminates BOTH runs' timings and any cost budget they score).
#
# Opt-in QoS: NS_GATES_QOS=utility|background re-executes this runner under
# `taskpolicy -c <class>` (macOS), so every build/test step inherits the clamp.
# Measured n=1 cost is recorded in README-slots; default is unclamped.
#
# NOTE on `full`: paravirtual `make e2e-oldworld` is REQUIRED only when the change touches
# code reachable on paravirtual. When every new line is structurally inside
# newworld/env gates, the inertness argument + a gated-off byte-identical A/B boot
# SUBSTITUTE for it — state which in the commit message.
# `make e2e` (9.2.2) and `make e2e-oldworld` boot an emulator — need a GUI session.

set -u

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
NS_DIR="$REPO_ROOT/SheepShaver"

# Sourcing with GATES_LIB_ONLY=1 defines the scoring helpers and stops, so the
# scorers are testable without a tier, a build, or an emulator.
if [[ -n "${GATES_LIB_ONLY:-}" ]]; then
    _gates_lib_only=1
else
    _gates_lib_only=0
fi

ORIG_ARGS=("$@")
TIER="${1:-}"
REASON=""
AUTO_BASE="origin/main"
AUTO_BASE_SET=0
AUTO_PRINT_ONLY=0
if [[ "$_gates_lib_only" == 0 ]]; then
    if [[ "$TIER" == "-h" || "$TIER" == "--help" ]]; then
        sed -n '2,/^# Output contract/p' "$0" | sed '$d' | sed 's/^# \{0,1\}//'
        exit 0
    fi
    shift 2>/dev/null || true
    while [[ $# -gt 0 ]]; do
        case "$1" in
            --reason) REASON="${2:-}"; shift 2 ;;
            --base)
                [[ -n "${2:-}" ]] || { echo "gates.sh: --base requires a ref" >&2; exit 2; }
                AUTO_BASE="$2"; AUTO_BASE_SET=1; shift 2 ;;
            --print-only|--dry-run) AUTO_PRINT_ONLY=1; shift ;;
            -h|--help) sed -n '2,/^# Output contract/p' "$0" | sed '$d' | sed 's/^# \{0,1\}//'; exit 0 ;;
            *) echo "gates.sh: unknown argument: $1" >&2; exit 2 ;;
        esac
    done

    case "$TIER" in
        auto|docs|tools|host-cpp|e2e-offline|observer|observer-fast|observer-full|inner|task|task-observer|full|full-observer|product-smoke|golden|nvram) ;;
        *) echo "usage: tools/gates.sh <auto|docs|tools|host-cpp|e2e-offline|observer|observer-fast|observer-full|inner|task|task-observer|full|full-observer|product-smoke|golden|nvram> [--reason \"...\"] [--base <ref>] [--print-only]" >&2; exit 2 ;;
    esac
    if [[ "$TIER" != "auto" && ( "$AUTO_BASE_SET" == 1 || "$AUTO_PRINT_ONLY" == 1 ) ]]; then
        echo "gates.sh: --base and --print-only are only valid with the 'auto' tier" >&2
        exit 2
    fi

    # Opt-in background QoS. Re-exec (rather than wrapping each step) because
    # several gates are shell functions that taskpolicy cannot exec; a clamp on
    # this process is inherited by every make/compiler/test child. It changes
    # scheduling only, never what a gate runs or how it is scored. It does NOT
    # make a concurrent gate harmless to a scored measurement -- the lease hold
    # below is what protects those; the clamp only lowers the interference.
    if [[ -n "${NS_GATES_QOS:-}" && ! ( "$TIER" == "auto" && "$AUTO_PRINT_ONLY" == 1 ) ]]; then
        case "$NS_GATES_QOS" in
            utility|background) ;;
            *) echo "gates.sh: NS_GATES_QOS must be 'utility' or 'background' (got '$NS_GATES_QOS')" >&2; exit 2 ;;
        esac
        if [[ "${_NS_GATES_QOS_APPLIED:-}" != "$NS_GATES_QOS" ]]; then
            command -v taskpolicy >/dev/null 2>&1 || {
                echo "gates.sh: NS_GATES_QOS=$NS_GATES_QOS needs macOS taskpolicy(8), which is not on PATH; refusing rather than running unclamped" >&2
                exit 2
            }
            exec env _NS_GATES_QOS_APPLIED="$NS_GATES_QOS" \
                taskpolicy -c "$NS_GATES_QOS" bash "${BASH_SOURCE[0]}" "${ORIG_ARGS[@]}"
        fi
        echo "gates.sh: QoS clamp '$NS_GATES_QOS' applied via 'taskpolicy -c $NS_GATES_QOS'; every gate step inherits it"
    fi
fi

PASSED=0
TOTAL=0
FAILED_GATE=""
FAILED_STATUS="FAIL"

# gates_score_machine <logfile> <cmd-rc> -- echoes the detail string, returns the
# verdict. Extracted from run_gate so SheepShaver/tools/test_gates_task_portable.py can exercise it
# against fixture logs without building the emulator.
#
# WHY THE VERDICT FOLLOWS THE EXIT STATUS: SheepShaver/src/machine's `test` target
# is a plain recipe of `./test_x` lines, so make stops at the first non-zero exit
# and propagates it. A log scan cannot observe a failure make did not already see.
#
# WHY THE SCAN IS ANCHORED: this gate used to run `grep -c 'FAIL'` and assign the
# verdict from it, discarding rc entirely. That made the gate red on EVERY branch
# (#1235): test_arena_alias deliberately prints
#     [C] FAIL -- mach_vm_remap of MAP_JIT region failed
#     C  MAP_JIT+vm_remap alias    : FAIL
# for an expected-unsupported probe -- kr=2 protection failure is correct macOS
# behaviour for remapping a MAP_JIT region -- and then reports ARENA-ALIAS SPIKE:
# PROVEN. A repository that writes negative controls, refutation receipts and
# expected-unsupported variants on purpose cannot key a gate on the substring.
# `^FAIL:` is retained because it is an assertion announcing its own failure, so a
# suite that reports failure while exiting 0 is still caught -- the original intent,
# without the false positive.
# gates_advisory_unmeasured <logfile> -- prints ", N ADVISORY UNMEASURED line(s)
# (see log)" when any test printed an `ADVISORY UNMEASURED:` line, else nothing.
# #2025: the machine suite's wall-clock cost budgets (test_ns_cost_verdict.h) exit 0
# when over bound on a loaded host, because a loaded host cannot tell a cost
# regression from preemption and one noisy microbenchmark must not leave plain
# test-jit unrun. That exit 0 is NOT a measured pass, so the count rides in the
# gate detail: the gate line then reads PASS for what was measured and names
# what was not. It never changes a verdict in either direction.
gates_advisory_unmeasured() {
    local n
    n=$(grep -c 'ADVISORY UNMEASURED:' "$1" 2>/dev/null)
    [[ "${n:-0}" -gt 0 ]] && printf ', %s ADVISORY UNMEASURED line(s) (see log)' "$n"
    return 0
}

gates_score_machine() {
    local logf="$1" rc="$2"
    local suites asserted advisory detail absent
    suites=$(grep -Ec '^(ALL PASS|.*ALL PASS)' "$logf")
    asserted=$(grep -cE '^[[:space:]]*FAIL:' "$logf")
    advisory=$(grep -c 'FAIL' "$logf")
    # Summary formats vary by binary; this is not a count of executed suites.
    detail="${suites} ALL PASS summary line(s)"
    if [[ "$rc" -ne 0 ]] && absent="$(gates_machine_asset_absent "$logf")"; then
        # Not a test verdict: the suite stopped at a missing proprietary input and
        # every recipe line after test_trampoline_loader never ran. Reporting FAIL
        # here sent agents hunting for a regression in their own PR (#1608).
        echo "machine asset absent: ${absent}; suites after test_trampoline_loader NOT RUN; NOT MEASURED"
        return 2
    elif [[ "$rc" -ne 0 ]]; then
        detail="suite exited ${rc}"
    elif [[ "$asserted" -gt 0 ]]; then
        detail="${asserted} asserted FAIL line(s) despite exit 0"
        rc=1
    elif [[ "$advisory" -gt 0 ]]; then
        # Not a verdict: kept visible so a genuine regression that only prints
        # an unanchored FAIL is not invisible just because it is not fatal.
        detail="${detail}, ${advisory} advisory FAIL line(s) (see log)"
    fi
    detail="${detail}$(gates_advisory_unmeasured "$logf")"
    echo "$detail"
    [[ "$rc" -eq 0 ]] && return 0
    return 1
}

# gates_machine_asset_absent <logfile> -- succeeds (printing which input) ONLY
# when the machine suite stopped because test_trampoline_loader could not find a
# proprietary input. Every clause is load-bearing; widening any of them lets a
# real regression read as UNMEASURED:
#   - the LAST recipe line make echoed is ./test_trampoline_loader, so the failing
#     command is that binary and not a later suite that happened to exit non-zero;
#   - one of its two "absent" [SKIP-LOUD] lines follows that echo (both `return 2`
#     before any check that needs the input);
#   - no `FAIL:` assertion appears anywhere. CHECK() prints `FAIL:` and aborts, so
#     a failed identity check on a PRESENT input is still FAIL.
# It does NOT establish that the checks which did run before the skip cover the
# asset-bound ones; they do not, which is why the verdict is UNMEASURED, not PASS.
gates_machine_asset_absent() {
    awk '
        /^[[:space:]]*FAIL:/ { failed = 1 }
        /^\.\/test_/ { last = $1; skip = "" }
        /^\[SKIP-LOUD\] exact ROM identity input absent/ { skip = "NS_TEST_TRAMP_ROM (rom-newworld, or rom-newworld-922 derived from iso-922)" }
        /^\[SKIP-LOUD\] staged asset .* absent/ { skip = "trampoline ELF (trampoline-elf / NS_M18_ASSET)" }
        END {
            if (failed || last != "./test_trampoline_loader" || skip == "") exit 1
            print skip
        }' "$1"
}

# gates_resolve_asset <sheep> <asset-name> -- prints the resolved path and
# succeeds only when `sheep resolve --deep` found the asset AND it matched its
# assets.toml size/md5. A found-but-mismatched file (sheep exit 1 with a path on
# stdout) is NOT used: handing the machine suite a wrong image would turn a
# missing input into a spurious identity FAIL.
gates_resolve_asset() {
    local sheep="$1" name="$2" out
    [[ -x "$sheep" ]] || return 1
    out="$("$sheep" resolve --deep "$name" 2>/dev/null)" || return 1
    out="$(printf '%s\n' "$out" | tail -1)"
    [[ -n "$out" && -f "$out" ]] || return 1
    printf '%s\n' "$out"
}

# The v02.28 manifest row's decoded-ROM header word (trampoline_loader.h
# TRAMP_ROM_CHECKSUM_V0228); test_trampoline_loader selects its row by it.
GATES_TRAMP_CHECKSUM_V0228=0xecc6f29a

# gates_extract_trampoline_v0228 <SheepShaver dir> <rom> <out dir> -- prints the
# path of the v02.28 Trampoline ELF extracted from <rom> into <out dir>. The
# extractor (tools/extract-trampoline-elf.py) mirrors the emulator's own and
# writes nothing unless the payload matches the pinned v02.28 size+FNV row, so a
# wrong ROM fails here rather than as a spurious loader FAIL. Writes only under
# <out dir> (the gates log dir).
gates_extract_trampoline_v0228() {
    local ns_dir="$1" rom="$2" out="$3/MacOS-v02.28.elf"
    python3 "$ns_dir/tools/core/extract-trampoline-elf.py" "$rom" --family v02.28 -o "$out" \
        >/dev/null 2>&1 || return 1
    [[ -s "$out" ]] || return 1
    printf '%s\n' "$out"
}

# gates_with_advisory <message> <command...> -- prints one `ADVISORY UNMEASURED:`
# line into the gate's log, then runs the command. gates_advisory_unmeasured
# counts that line into the GATE detail, so a partially measured gate cannot
# read as a plain PASS; it never changes the command's exit status.
gates_with_advisory() {
    local msg="$1"; shift
    echo "ADVISORY UNMEASURED: $msg"
    "$@"
}

# gates_oldworld_assets_missing -- prints the classic e2e harness slots that
# `make e2e-oldworld` needs and that do not resolve (ROM 1.1 + the 8.6 ISO, or
# the disk with NS_E2E_MEDIUM=disk), using the harness's own resolver via
# sheeplib.readiness_e2e. Succeeds (status 0) only when something is MISSING.
# Status 2 = could not ask (python/import failure): the caller must run the
# gate rather than guess, so an unmeasurable check can never hide the boot.
gates_oldworld_assets_missing() {
    local ns_dir="$1"
    python3 - "$ns_dir/tools" <<'PY'
import os, sys
sys.path.insert(0, sys.argv[1])
try:
    from sheeplib import readiness_e2e
except Exception as exc:  # noqa: BLE001 - any failure means "unknown"
    print(f"cannot check: {exc}")
    sys.exit(2)
medium = "disk" if os.environ.get("NS_E2E_MEDIUM", "iso") == "disk" else "iso"
missing = [k for k in ("rom", medium) if readiness_e2e.resolve_asset(k) is None]
if missing:
    print(" ".join(missing))
    sys.exit(0)
sys.exit(1)
PY
}

# check-portable's make status alone is insufficient: make maps both failed
# assertions and a recipe's exit 2 (nothing measured) to exit 2. Require the
# producer's complete receipt AND individual passing rows, not an ALL PASS grep.
# Return 2 means UNMEASURED; 1 means observed test failure; neither is success.
gates_score_portable() {
    local logf="$1" rc="$2" receipt ran expected rows unique
    if grep -qE '^check-portable: .*NOT A TEST RESULT' "$logf"; then
        echo "build/link or binary freshness failure; NOT A TEST RESULT"
        return 2
    fi
    if grep -qE '^check-portable: FAILURES above|^[[:space:]]+FAIL test_' "$logf"; then
        echo "portable test failure (see retained assertions)"
        return 1
    fi
    receipt=$(sed -n 's/^check-portable: all \([0-9]*\)\/\([0-9]*\) portable tests built, ran and passed$/\1 \2/p' "$logf")
    read -r ran expected <<<"$receipt"
    rows=$(grep -Ec '^[[:space:]]+PASS test_[A-Za-z0-9_]+$' "$logf")
    unique=$(sed -n 's/^[[:space:]]*PASS \(test_[A-Za-z0-9_]*\)$/\1/p' "$logf" | sort -u | wc -l | tr -d ' ')
    if [[ "$rc" -ne 0 || ! "$ran" =~ ^[1-9][0-9]*$ || ! "$expected" =~ ^[1-9][0-9]*$ ]] \
        || [[ "$ran" != "$expected" || "$rows" != "$expected" || "$unique" != "$expected" ]] \
        || [[ $(printf '%s\n' "$receipt" | wc -l | tr -d ' ') -ne 1 ]]; then
        echo "no complete portable run receipt (command exit $rc)"
        return 2
    fi
    echo "$ran/$expected portable tests built, ran and passed$(gates_advisory_unmeasured "$logf")"
}

# Observer tools keep their own test lists and verdicts. Check their actual
# completion receipts and verbose rows, not an arbitrary successful process.
# Missing tools/inputs/incomplete output are UNMEASURED; observed regressions FAIL.
gates_score_observer() {
    python3 - "$1" "$2" "$3" "${4:-}" <<'PY_SCORE'
import pathlib, re, sys
kind, path, rc, plan = sys.argv[1:]
text = pathlib.Path(path).read_text(errors="replace")
rc = int(rc)
def result(status, detail):
    print(detail)
    raise SystemExit(status)
if re.search(r"^FAILED \(|^lane-visibility-audit: [0-9]+ DECLARATION DRIFT|^  RATCHET FAIL|^[0-9]+ MUTATION TEST FAILURE", text, re.M):
    # #1675: a tool unit that shells out to ss-slot-boot.sh cannot run while a
    # foreign --exclusive boot holds the machine-wide lease; it times out, and
    # once that reaches this text it is indistinguishable from a regression (one
    # such case failed as a bare "0 != 1"). The FIX for that is upstream -- those
    # units no longer touch the real lease -- not here.
    #
    # An earlier draft of this scorer downgraded such a FAIL to NOT MEASURED. Do
    # not reinstate it. On the very gate run that introduced this code a boot took
    # the lease while two REAL failures were in flight (a Makefile edit here had
    # broken test_env_catalogue_parity), and the step reported "2 cases NOT
    # MEASURED ... re-run when the host is free" -- an accurate-sounding excuse for
    # a regression that had nothing to do with the lease. A step-global witness
    # cannot attribute a failure to a particular case, so it must not decide a
    # verdict for one.
    #
    # So the witness annotates and never adjudicates: the verdict stays FAIL, and
    # the confound is named so the receipt is not silent about it (#1675's actual
    # complaint). Naming a confound is free; excusing a failure is not.
    lease = re.search(r"^OBSERVER-HOST-LEASE held owner_pid=([0-9]+)$", text, re.M)
    caution = ""
    if kind == "observer-tools" and lease:
        caution = (f" -- CAUTION: machine-wide boot lease held by pid {lease[1]} "
                   f"during this step; a slot/boot TIMEOUT above may be contention, "
                   f"not code (#1675). Any other failure is real. Re-read the log.")
    result(1, "observed audit/test failure (see retained log)" + caution)
if rc:
    result(2, f"check did not complete (command exit {rc}); NOT MEASURED")
if kind == "runner-inventory":
    inventory = re.findall(r"^RUNNER-INVENTORY automatic=[0-9]+ manual_only=[0-9]+ \(CI gap\) other_only=[0-9]+$", text, re.M)
    completed = re.findall(r"^Ran ([1-9][0-9]*) tests? in .+$", text, re.M)
    if len(inventory) != 1 or len(completed) != 1 or not re.search(r"^OK$", text, re.M):
        result(2, "no complete runner-inventory classification receipt; NOT MEASURED")
    result(0, f"{completed[0]} inventory checks completed")
if kind == "lane-mutations":
    start = re.findall(r"^mutation harness: ([1-9][0-9]*) cases against ppc-cpu.cpp$", text, re.M)
    end = re.findall(r"^all ([1-9][0-9]*) mutation cases behaved as declared$", text, re.M)
    rows = re.findall(r"^  (?:KILLED|SURVIVED|STRUCTURAL) +OK +.*$", text, re.M)
    if len(start) != 1 or start != end or len(rows) != int(start[0]) or not re.search(r"^  SURVIVED +OK +control-no-mutation$", text, re.M):
        result(2, "no complete mutation receipt and surviving baseline; NOT MEASURED")
    result(0, f"{end[0]} mutation cases, baseline survived")
if kind == "lane-audit":
    matches = re.findall(r"^lane-visibility-audit: all ([1-9][0-9]*) declared instruments match their derived call sites, hosts and gating$", text, re.M)
    if len(matches) != 1:
        result(2, "no completed lane audit receipt; NOT MEASURED")
    result(0, f"{matches[0]} declarations checked; acknowledged backlog remains")
# unittest -v can put a test docstring on the next line. Count its test header,
# not a status substring; each run must close with Ran N plus OK. A make
# prerequisite can run another suite, so account for EVERY completed block.
rows = 0
modules = set()
ran = skipped = blocks = 0
lines = text.splitlines()
for i, line in enumerate(lines):
    header = re.match(r"^test_[^ ]+ \(([^)]+)\)", line)
    if header:
        rows += 1
        # unittest writes module.Class.method. The module itself can be
        # package-qualified (tools.test_claim_references), while the Make
        # plan names its basename. Strip exactly Class.method before taking
        # that basename: searching every test_* component could mistake a
        # test-named package or a method for a completed planned module.
        qualified = header[1].split(".")
        if len(qualified) >= 3:
            module = qualified[-3]
            if re.fullmatch(r"test_[A-Za-z0-9_]+", module):
                modules.add(module)
    summary = re.match(r"^Ran ([1-9][0-9]*) tests? in .+$", line)
    if not summary:
        continue
    n = int(summary[1])
    following = [x for x in lines[i+1:i+5] if x.strip()]
    if rows != n or not following or not re.fullmatch(r"OK(?: \(.*\))?", following[0]):
        result(2, "unittest rows/completion receipt disagree; NOT MEASURED")
    skip = re.search(r"skipped=([0-9]+)", following[0])
    skipped += int(skip[1]) if skip else 0
    ran += n
    blocks += 1
    rows = 0
if not blocks or rows or ran <= skipped:
    result(2, "no complete executed unittest run; NOT MEASURED")
if kind == "observer-tools":
    # make owns this list. Its expanded dry-run plan includes prerequisites;
    # checking module names prevents a prerequisite's OK from hiding an omitted
    # aggregate. New target formats without named test modules fail closed.
    expected = set(re.findall(r"\btest_[A-Za-z0-9_]+\b", pathlib.Path(plan).read_text()))
    if not expected or not expected.issubset(modules):
        result(2, "planned tool modules missing from completed runs: " + ", ".join(sorted(expected-modules)))
result(0, f"{ran-skipped} executed tests; {skipped} skipped subcases NOT MEASURED (see log)" if skipped else f"{ran} executed tests; no skipped subcases")
PY_SCORE
}

gates_observer_preflight() {
    local program input
    for program in python3 make cc c++; do
        command -v "$program" >/dev/null || { echo "missing required program: $program"; return 2; }
    done
    for input in tests/lane-visibility-audit-test.py tests/test_lane_visibility_audit.py diagnostics/lane-visibility-audit.py diagnostics/lane-visibility.json diagnostics/lane-visibility-ratchet.json; do
        [[ -f "$NS_DIR/tools/$input" ]] || { echo "missing required input: $NS_DIR/tools/$input"; return 2; }
    done
    [[ -f "$NS_DIR/Makefile" && -f "$NS_DIR/src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp" ]] || { echo "missing tool Makefile or dispatcher source"; return 2; }
    python3 -c 'import tomllib, PIL; print("Python/tool imports available; Pillow", PIL.__version__)' || return 2
}

# #1675 witness. Prints the PID holding the machine-wide boot lease, or fails.
# It annotates a failing tool-unit step; it never changes its verdict. Kept
# strict anyway, so the note means something when it appears:
#   - a lock directory with no live owner blocks no one, so it does not count;
#   - an owner_pid that is absent (the publication gap) does not count either --
#     it can stall a waiter for at most 5s, far short of any gate timeout.
gates_host_lease_owner() {
    local root="${NS_BOOT_FLOCK_ROOT:-${NS_BOOT_SHARED_ROOT:-${NS_HOST_EXCLUSIVE_ROOT:-/tmp/ns-boot-flock}}}" desc pid
    desc="$(python3 "$NS_DIR/tools/core/ns_flock.py" describe --root "$root" 2>/dev/null || true)"
    if [[ "$desc" =~ pid=([0-9]+) ]]; then
        pid="${BASH_REMATCH[1]}"
        kill -0 "$pid" 2>/dev/null || return 1
        printf '%s' "$pid"
        return 0
    fi
    return 1
}

gates_observer_tools() {
    # Retain the actual target expansion for module coverage scoring. This is a
    # dry run, not an executed test result; only the following real make counts.
    make -C "$NS_DIR" --no-print-directory -n test-tools-ci > "$TMPDIR_GATES/observer-tools-plan.log" 2>&1 || {
        cat "$TMPDIR_GATES/observer-tools-plan.log"; return 2;
    }
    # Sample the lease on BOTH edges. A boot that starts or finishes mid-step is
    # exactly the case that bit this session twice (#1675): sampling once before
    # would have missed the second occurrence entirely.
    local before after rc
    before="$(gates_host_lease_owner || true)"
    # Same module list, one process per module (tools/unittest_fanout.py; see the
    # TOOL_UNITTEST_RUNNER note above test-tools-ci). NS_GATES_TOOL_JOBS=1 runs the
    # exact serial CI command. Measured basis for the default: README-slots.
    local jobs="${NS_GATES_TOOL_JOBS:-$GATES_TOOL_JOBS_DEFAULT}"
    if [[ "$jobs" =~ ^[0-9]+$ && "$jobs" -gt 1 && -f "$REPO_ROOT/tools/unittest_fanout.py" ]]; then
        make -C "$NS_DIR" test-tools-ci \
            "TOOL_UNITTEST_RUNNER=python3 '$REPO_ROOT/tools/unittest_fanout.py' -j $jobs --serial $GATES_TOOL_SERIAL_MODULES --shard '$GATES_TOOL_SHARD_SPEC' --"
    else
        make -C "$NS_DIR" test-tools-ci
    fi
    rc=$?
    after="$(gates_host_lease_owner || true)"
    [[ -n "$before$after" ]] &&
        echo "OBSERVER-HOST-LEASE held owner_pid=${before:-$after}"
    return $rc
}

gates_observer_runner_inventory() {
    # This deliberately remains a narrow pre-CI ratchet: it catches a locally
    # named observer test with no automatic-runner classification, without
    # claiming observer-tier parity with unrelated CI jobs.
    make -C "$NS_DIR" --no-print-directory -n test-tool-runner-inventory > "$TMPDIR_GATES/observer-runner-inventory-plan.log" 2>&1 || {
        cat "$TMPDIR_GATES/observer-runner-inventory-plan.log"; return 2;
    }
    make -C "$NS_DIR" test-tool-runner-inventory
}

# Keep the fast sequence in one function so the explicit composite tier runs
# the same inexpensive checks in the same checkout before ordinary task gates.
# It does not certify the unrelated tool-unit aggregate; observer-full owns
# that claim. Do not replace either route with an external receipt: it could
# describe a different source transaction.
gates_run_observer_fast_gates() {
    run_gate "observer prerequisites" availability gates_observer_preflight \
     && run_gate "lane audit mutation controls" lane-mutations \
        python3 "$NS_DIR/tools/tests/lane-visibility-audit-test.py" \
     && run_gate "lane audit unit tests" observer-unit \
        python3 "$NS_DIR/tools/tests/test_lane_visibility_audit.py" \
     && run_gate "lane declarations" lane-audit \
        python3 "$NS_DIR/tools/diagnostics/lane-visibility-audit.py" \
     && run_gate "observer runner inventory" runner-inventory gates_observer_runner_inventory
}

gates_run_observer_full_gates() {
    gates_run_observer_fast_gates \
     && run_gate "observer tool units (CI test-tools-ci)" observer-tools gates_observer_tools
}

# The files below decide either which observer work executes or whether CI has
# a full witness. They are intentionally a literal, independently inspected
# set rather than entries read from observer-tier-surfaces.txt: deleting an
# entry from that registry must not let the selector validate its own deletion
# with the short route. A missing origin/main or an unreadable diff is likewise
# not permission to choose FAST.
gates_observer_select_mode() {
    local requested="$1" base committed staged unstaged untracked changed path selected=""
    OBSERVER_MODE=""
    if [[ "$requested" == "full" ]]; then
        OBSERVER_MODE="FULL (explicit full route)"
        printf 'observer mode: %s\n' "$OBSERVER_MODE"
        return 0
    fi
    git -C "$REPO_ROOT" rev-parse --verify -q origin/main >/dev/null \
        || { echo "origin/main is unavailable for observer mode selection"; return 2; }
    base="$(git -C "$REPO_ROOT" merge-base origin/main HEAD 2>/dev/null)" \
        || { echo "HEAD has no merge base with origin/main for observer mode selection"; return 2; }
    [[ -n "$base" ]] || { echo "HEAD has no merge base with origin/main for observer mode selection"; return 2; }
    # Do not let diff.renames collapse a protected source path into an
    # unprotected destination.  The old deletion must remain visible so a
    # policy-file rename takes FULL coverage rather than silently taking FAST.
    committed="$(git -C "$REPO_ROOT" diff --no-renames --name-only "$base"..HEAD -- .)" \
        || { echo "committed changes could not be inspected for observer mode selection"; return 2; }
    staged="$(git -C "$REPO_ROOT" diff --no-renames --cached --name-only -- .)" \
        || { echo "staged changes could not be inspected for observer mode selection"; return 2; }
    unstaged="$(git -C "$REPO_ROOT" diff --no-renames --name-only -- .)" \
        || { echo "unstaged changes could not be inspected for observer mode selection"; return 2; }
    untracked="$(git -C "$REPO_ROOT" ls-files --others --exclude-standard -- .)" \
        || { echo "untracked changes could not be inspected for observer mode selection"; return 2; }
    changed="$(printf '%s\n%s\n%s\n%s\n' "$committed" "$staged" "$unstaged" "$untracked")" \
        || { echo "changed policy paths could not be assembled"; return 2; }
    local gate_tests=""
    # #4 (Ken, 2026-11-07): an edit to the gate's own test module is a test edit, so
    # it takes FAST like a test-manifest addition, but that ONE module also runs here
    # (gates_run_observer_route), so the edit is still executed before CI. Any
    # other policy path in the same diff still escalates to FULL.
    if grep -qx 'SheepShaver/tools/tests/test_gates_task_portable.py' <<<"$changed"; then
        gate_tests=1
    fi
    for path in tools/gates.sh tools/observer-tier-surfaces.txt \
        SheepShaver/Makefile SheepShaver/mk/microtests.mk \
        .github/workflows/tool-tests.yml .github/workflows/machine-tests.yml \
        SheepShaver/tools/tests/lane-visibility-audit-test.py \
        SheepShaver/tools/tests/test_lane_visibility_audit.py \
        SheepShaver/tools/diagnostics/lane-visibility-audit.py \
        SheepShaver/tools/tests/test_tool_test_runner_inventory.py \
        tools/test_observer_registry.py; do
        local changed_path
        while IFS= read -r changed_path; do
            if [[ "$changed_path" == "$path" ]]; then
                selected+="${selected:+, }$path"
                break
            fi
        done <<<"$changed"
    done
    OBSERVER_GATE_TESTS=""
    if [[ -n "$selected" ]]; then
        OBSERVER_MODE="FULL (policy surface changed: $selected)"
    else
        OBSERVER_MODE="FAST (ordinary observer surface; tool-unit aggregate remains CI/full-only)"
    fi
    if [[ -z "$selected" && -n "$gate_tests" ]]; then
        OBSERVER_GATE_TESTS=1
        OBSERVER_MODE+=" + gate selector tests (test_gates_task_portable.py changed: test-only edit runs here)"
    fi
    printf 'observer mode: %s\n' "$OBSERVER_MODE"
}

# A mode receipt is a first-class gate so the single transaction says whether
# it exercised the quick route or escalated to the expensive full route.
gates_run_observer_route() {
    local requested="$1"
    run_gate "observer coverage mode" observer-mode gates_observer_select_mode "$requested" \
        || return 1
    if [[ "$OBSERVER_MODE" == FULL* ]]; then
        gates_run_observer_full_gates
    else
        gates_run_observer_fast_gates || return 1
        [[ "$OBSERVER_MODE" == *"gate selector tests"* ]] || return 0
        run_gate "gate selector tests (test_gates_task_portable)" observer-unit gates_gate_selector_tests
    fi
}

# The one module a test-only edit to the gate's tests needs, with per-run lease
# isolation so concurrent lock-free observer-fast runs never collide (#39, #1675).
gates_gate_selector_tests() {
    local iso rc=0
    iso="$(mktemp -d "${TMPDIR_GATES:-/tmp}/gate-selector-XXXXXX")" || return 2
    ( cd "$NS_DIR/tools/tests" \
        && PYTHONPATH="$NS_DIR/tools/tests:$NS_DIR/tools${PYTHONPATH:+:$PYTHONPATH}" \
           NS_HOST_EXCLUSIVE_ROOT="$iso/no-host-lease" NS_HOST_EXCLUSIVE_TOKEN= \
           NS_BOOT_FLOCK_ROOT="$iso/boot-flock" NS_GUI_LOCK_ROOT="$iso/gui-lock" \
           NS_BOOT_LOCK_ROOT="$iso/no-boot-lock" NS_BOOT_SHARED_ROOT="$iso/boot-shared" \
           NS_BOOT_SHARED_MAX=64 python3 -m unittest -v test_gates_task_portable ) || rc=$?
    rm -rf "$iso"
    return "$rc"
}

# The registry is data used to choose a validation route. Its absence, truncation
# or unreadability is an unknown route, never a clean "no observer work" answer.
gates_observer_registry_entries() {
    sed -e '/^[[:space:]]*#/d' -e '/^[[:space:]]*$/d' "$REPO_ROOT/tools/observer-tier-surfaces.txt"
}

gates_observer_registry_has_entry() {
    local want="$1" entry
    while IFS= read -r entry; do
        [[ "$entry" == "$want" ]] && return 0
    done
    return 1
}

gates_observer_registry_validate() {
    local registry entries required path
    registry="$REPO_ROOT/tools/observer-tier-surfaces.txt"
    [[ -f "$registry" && -r "$registry" ]] || { echo "observer surface registry is missing or unreadable: $registry"; return 2; }
    entries="$(gates_observer_registry_entries)" || { echo "observer surface registry could not be read: $registry"; return 2; }
    [[ -n "$entries" ]] || { echo "observer surface registry has no policy entries: $registry"; return 2; }
    # These anchors make a partially restored registry fail closed. They cover
    # the selector itself, its test, build Makefiles, lane route and compiled-driver class.
    for required in \
        tools/observer-tier-surfaces.txt tools/gates.sh \
        SheepShaver/Makefile SheepShaver/mk/microtests.mk \
        SheepShaver/tools/tests/test_gates_task_portable.py \
        SheepShaver/tools/diagnostics/lane-visibility-audit.py \
        SheepShaver/tools/tests/test_nk_dr_stack_transition_observer.py \
        SheepShaver/src/machine/nk_dr_boundary_observer.cpp; do
        gates_observer_registry_has_entry "$required" <<<"$entries" \
            || { echo "observer surface registry omits required policy entry: $required"; return 2; }
    done
    while IFS= read -r path; do
        [[ -e "$REPO_ROOT/$path" ]] || { echo "observer surface registry path is absent: $path"; return 2; }
    done <<<"$entries"
}

# Prints selected observer surfaces and returns: 0 selected, 1 not selected,
# 2 if the changed-content audit cannot be established. The finite, whole-file
# registry is conservative but not exhaustive: an unregistered semantic edit
# has UNMEASURED observer coverage, never an observer-cleared conclusion.
gates_task_observer_scope() {
    local base committed staged unstaged untracked changed selected path entries
    gates_observer_registry_validate || return 2
    entries="$(gates_observer_registry_entries)" || return 2
    git -C "$REPO_ROOT" rev-parse --verify -q origin/main >/dev/null \
        || { echo "origin/main is unavailable for observer coverage selection"; return 2; }
    base="$(git -C "$REPO_ROOT" merge-base origin/main HEAD 2>/dev/null)" \
        || { echo "HEAD has no merge base with origin/main for observer coverage selection"; return 2; }
    [[ -n "$base" ]] || { echo "HEAD has no merge base with origin/main for observer coverage selection"; return 2; }
    committed="$(git -C "$REPO_ROOT" diff --name-only "$base"..HEAD -- .)" \
        || { echo "committed changes could not be inspected"; return 2; }
    staged="$(git -C "$REPO_ROOT" diff --cached --name-only -- .)" \
        || { echo "staged changes could not be inspected"; return 2; }
    unstaged="$(git -C "$REPO_ROOT" diff --name-only -- .)" \
        || { echo "unstaged changes could not be inspected"; return 2; }
    untracked="$(git -C "$REPO_ROOT" ls-files --others --exclude-standard -- .)" \
        || { echo "untracked changes could not be inspected"; return 2; }
    # Duplicate names do not affect the literal nested comparison below, so do
    # not hide a failed external deduplicator behind a pipeline. Builtin printf
    # gives this source-set construction a checkable status of its own.
    changed="$(printf '%s\n%s\n%s\n%s\n' "$committed" "$staged" "$unstaged" "$untracked")" \
        || { echo "changed observer surface paths could not be assembled"; return 2; }
    selected=""
    local changed_path
    while IFS= read -r path; do
        while IFS= read -r changed_path; do
            if [[ "$changed_path" == "$path" ]]; then
                selected+="${selected:+$'\n'}$path"
                break
            fi
        done <<<"$changed"
    done <<<"$entries"
    if [[ -n "$selected" ]]; then
        printf '%s\n' "$selected"
        return 0
    fi
    return 1
}

# A plain task/full invocation reports the selector's limit in its own terminal
# log and receipt. It does not count as a task gate: the normal task verdict is
# still useful, but this record prevents "no registered match" from reading as
# observer coverage.
gates_record_observer_coverage_unmeasured() {
    local name="observer coverage scope" start end log
    name="observer coverage scope"
    log="$TMPDIR_GATES/observer_coverage_scope.log"
    start=$(date -u +%Y-%m-%dT%H:%M:%SZ)
    printf '%s\n' "registry entries inspected; matched=0" \
        "semantic observer coverage is UNMEASURED for unregistered edits; observer tier not run" > "$log"
    gate_started "$name" scope "$start" "$log" gates_task_observer_scope
    end=$(date -u +%Y-%m-%dT%H:%M:%SZ)
    gate_receipt "$name" scope "$start" "$end" 2 UNMEASURED "$log" gates_task_observer_scope
    echo "GATE $name: UNMEASURED (registry entries inspected; matched=0; semantic observer coverage is UNMEASURED; observer not run) — log: $log"
}

# gates_record_oldworld_unmeasured <missing slots> -- the `full` tier's optional
# OldWorld boot could not run because its classic e2e harness slots are absent
# (#2527). Records an UNMEASURED gate in the receipt and on stdout without
# counting it as passed; the caller continues with the remaining gates.
gates_record_oldworld_unmeasured() {
    local name="e2e-oldworld (paravirtual OldWorld smoke)" start end log
    log="$TMPDIR_GATES/e2e-oldworld_unmeasured.log"
    start=$(date -u +%Y-%m-%dT%H:%M:%SZ)
    printf '%s\n' "OldWorld e2e harness slots absent: $1" \
        "make e2e-oldworld NOT RUN; optional tier; NOT MEASURED (SheepShaver/e2e/assets/README.md)" > "$log"
    gate_started "$name" availability "$start" "$log" gates_oldworld_assets_missing
    end=$(date -u +%Y-%m-%dT%H:%M:%SZ)
    gate_receipt "$name" availability "$start" "$end" 2 UNMEASURED "$log" gates_oldworld_assets_missing
    echo "GATE $name: UNMEASURED (optional OldWorld tier: e2e harness slot(s) absent: $1; NOT RUN, NOT MEASURED) — log: $log"
}

gates_task_requires_observer() {
    local scope_rc selected
    selected="$(gates_task_observer_scope)"
    scope_rc=$?
    if [[ $scope_rc -eq 0 ]]; then
        echo "observer-covered surfaces changed:"
        printf '%s\n' "$selected" | sed 's/^/  /'
        printf "Run 'tools/gates.sh %s-observer --reason \"observer-covered change\"' so observer and %s gates share this source transaction.\n" "$1" "$1"
        return 2
    fi
    echo "observer coverage selection is UNMEASURED: $selected"
    return 2
}

# gates_measurement_lease_wait was retired in #39 (external benchmarks no longer
# stall developer builds/gates; ns-load-ab retains its compiler census).
gates_measurement_lease_wait() { return 0; }

# ---- host gate lock (#39: #3021-hardened kernel flock via ns_flock.py) --------
# Default cap for SHARED gate runs (NS_GATES_SHARED_MAX overrides).
# Measured-safe at cap 3 in README-slots (2.2x throughput; keeps headroom for
# boots and macOS syspolicyd). Fast offline tiers (docs, observer-fast, host-cpp,
# tools) run lock-free; macOS GUI focus journeys (e2e-smoke-tour, golden WebView
# stages) take dedicated /tmp/ns-gui-lock instead of stalling headless gates.
GATES_SHARED_MAX_DEFAULT=3
GATES_TOOL_JOBS_DEFAULT=4
GATES_TOOL_SERIAL_MODULES=test_boot_signature_provenance
GATES_TOOL_SHARD_SPEC="test_ns_boot_lock:4,test_qemu_rig_probe_policy:4,test_gates_task_portable:4,test_slot_boot_dry_run:2,test_slot_crash_report_retention:2"

# gates_tier_needs_host_lock <tier> -- returns 0 when <tier> acquires /tmp/ns-gates-lock.
# Fast collision-free offline tiers run lock-free; golden uses shared boot admission
# plus per-stage /tmp/ns-gui-lock; product-smoke manages its own shared+GUI lock split.
gates_tier_needs_host_lock() {
    case "${1:-}" in
        docs|observer-fast|host-cpp|tools|product-smoke|golden) return 1 ;;
        *) return 0 ;;
    esac
}

# gates_host_lock_mode <tier> -- prints `shared` or `exclusive`.
# Under #39 all /tmp/ns-gates-lock tiers run SHARED (up to NS_GATES_SHARED_MAX=3);
# macOS desktop-focus steps use dedicated /tmp/ns-gui-lock instead. Unclassified
# tiers default to exclusive, and NS_GATES_LOCK_MODE=exclusive opts in explicitly.
gates_host_lock_mode() {
    if [[ "${NS_GATES_LOCK_MODE:-}" == "exclusive" ]]; then echo exclusive; return 0; fi
    case "$1" in
        tools|host-cpp|e2e-offline|observer|observer-fast|observer-full|inner|task|task-observer|nvram|full|full-observer) echo shared ;;
        *) echo exclusive ;;
    esac
}

gates_host_lock_describe() {
    local root="${GATES_LOCK_ROOT:-${NS_GATES_LOCK_ROOT:-/tmp/ns-gates-lock}}"
    python3 -I -S "$NS_DIR/tools/core/ns_flock.py" describe --root "$root" 2>/dev/null || echo "no holder"
}

gates_host_lock_acquire() {
    local requested_mode="${1:-}"
    local max="${NS_GATES_LOCK_WAIT:-7200}" notice="${NS_GATES_LOCK_NOTICE:-300}"
    local status start now waited last_key="" key last_print=0 queued=0
    local cap="${NS_GATES_SHARED_MAX:-$GATES_SHARED_MAX_DEFAULT}"
    GATES_LOCK_ROOT="${NS_GATES_LOCK_ROOT:-/tmp/ns-gates-lock}"
    GATES_LOCK_HOLDER=""
    if [[ "${NS_GATES_LOCK_MODE:-}" == "exclusive" ]]; then
        GATES_LOCK_MODE="exclusive"
    else
        GATES_LOCK_MODE="${requested_mode:-$(gates_host_lock_mode "${TIER:-}")}"
        [[ "$GATES_LOCK_MODE" == "shared" || "$GATES_LOCK_MODE" == "exclusive" ]] || GATES_LOCK_MODE="exclusive"
    fi
    if [[ "${NS_GATES_SKIP_HOST_LOCK:-0}" == "1" ]]; then
        {
            echo "================================================================================"
            echo " gates.sh: NS_GATES_SKIP_HOST_LOCK=1 -- NOT taking the host gate lock."
            echo " This run executes CONCURRENTLY with whoever holds $GATES_LOCK_ROOT/lock:"
            echo "   $(gates_host_lock_describe)"
            echo " Results from this run may be contaminated."
            echo "================================================================================"
        } >&2
        return 0
    fi
    [[ "$max" =~ ^[0-9]+$ && "$notice" =~ ^[1-9][0-9]*$ ]] || {
        echo "gates.sh: NS_GATES_LOCK_WAIT/NS_GATES_LOCK_NOTICE must be whole seconds (notice > 0)"
        return 2
    }
    [[ "$cap" =~ ^[1-9][0-9]*$ ]] || {
        echo "gates.sh: NS_GATES_SHARED_MAX must be a whole number >= 1 (got '$cap')"
        return 2
    }
    command -v python3 >/dev/null 2>&1 || { echo "gates.sh: python3 is required for the host gate lock"; return 2; }
    status="$(mktemp "${TMPDIR:-/tmp}/gates-lock-status.XXXXXX")" || return 2
    python3 -I -S "$NS_DIR/tools/core/ns_flock.py" hold-for-parent \
        --root "$GATES_LOCK_ROOT" \
        --mode "$GATES_LOCK_MODE" \
        --cap "$cap" \
        --parent-pid "$$" \
        --status-file "$status" \
        --tier "${TIER:-?}" \
        --purpose "${REASON:-}" \
        --cwd "$PWD" \
        --wait "$max" \
        --poll 0.5 \
        --history &
    GATES_LOCK_HOLDER=$!
    start=$(date +%s)
    while :; do
        if [[ "$(cat "$status" 2>/dev/null)" == "acquired" ]]; then
            rm -f "$status"
            waited=$(( $(date +%s) - start ))
            [[ $queued -eq 1 ]] && echo "gates.sh: host gate lock acquired after ${waited}s in the queue"
            if [[ "$GATES_LOCK_MODE" == shared ]]; then
                echo "gates.sh: host gate lock held SHARED (tier $TIER; up to $cap shared gate runs overlap)"
                # Bound per-gate build and pytest workers under shared gates so
                # 3 concurrent runs do not spawn 30+ compiler/test workers (#39).
                # Keep GATES_E2E_PYTEST_JOBS non-exported so make e2e's release
                # baseline validator (baseline.py) never sees an ambient NS_* var.
                : "${BUILD_JOBS:=6}"
                export BUILD_JOBS
                GATES_E2E_PYTEST_JOBS="${NS_E2E_PYTEST_JOBS:-4}"
            fi
            return 0
        fi
        if ! kill -0 "$GATES_LOCK_HOLDER" 2>/dev/null; then
            local hrc=0
            wait "$GATES_LOCK_HOLDER" 2>/dev/null || hrc=$?
            rm -f "$status"
            GATES_LOCK_HOLDER=""
            if [[ $hrc -eq 3 ]]; then
                echo "gates.sh: gave up after $(( $(date +%s) - start ))s queued for the host gate lock; still held by: $(gates_host_lock_describe)"
                return 3
            fi
            echo "gates.sh: the host gate lock holder exited before acquiring $GATES_LOCK_ROOT/lock (rc=$hrc)"
            return 2
        fi
        now=$(date +%s)
        waited=$((now - start))
        if (( waited >= max + 5 )); then
            gates_host_lock_release
            rm -f "$status"
            echo "gates.sh: gave up after ${waited}s queued for the host gate lock; still held by: $(gates_host_lock_describe)"
            return 3
        fi
        if (( waited >= 2 )); then
            key="$(gates_host_lock_describe)"
            if [[ $queued -eq 0 || "$key" != "$last_key" ]] || (( now - last_print >= notice )); then
                echo "gates.sh: QUEUED for the host gate lock ($GATES_LOCK_ROOT/lock; ${waited}s of max ${max}s) held by: $key"
                [[ $queued -eq 0 ]] && echo "gates.sh: this run needs the lock $GATES_LOCK_MODE (shared tiers overlap up to $cap); override: NS_GATES_SKIP_HOST_LOCK=1"
                queued=1; last_key="$key"; last_print=$now
            fi
        fi
        sleep 1
    done
}

gates_host_lock_release() {
    if [[ -n "${GATES_LOCK_HOLDER:-}" ]]; then
        kill -TERM "$GATES_LOCK_HOLDER" 2>/dev/null || true
        wait "$GATES_LOCK_HOLDER" 2>/dev/null || true
        GATES_LOCK_HOLDER=""
    fi
    return 0
}

# Dedicated macOS desktop-focus lock (/tmp/ns-gui-lock) for WebView/GUI tours (#39).
# Serializes GUI tests against other GUI tests only — never against headless builds/gates.
gates_gui_lock_acquire() {
    local max="${NS_GATES_LOCK_WAIT:-${NS_HOST_WAIT:-7200}}" status start now waited queued=0
    GATES_GUI_LOCK_ROOT="${NS_GUI_LOCK_ROOT:-/tmp/ns-gui-lock}"
    GATES_GUI_LOCK_HOLDER=""
    if [[ "${NS_GATES_SKIP_HOST_LOCK:-0}" == "1" ]]; then
        return 0
    fi
    status="$(mktemp "${TMPDIR:-/tmp}/gates-gui-status.XXXXXX")" || return 2
    python3 -I -S "$NS_DIR/tools/core/ns_flock.py" hold-for-parent \
        --root "$GATES_GUI_LOCK_ROOT" \
        --mode exclusive \
        --cap 1 \
        --parent-pid "$$" \
        --status-file "$status" \
        --tier "${TIER:-?}" \
        --purpose "${REASON:-gui tour}" \
        --cwd "$PWD" \
        --wait "$max" \
        --poll 0.5 &
    GATES_GUI_LOCK_HOLDER=$!
    start=$(date +%s)
    while :; do
        if [[ "$(cat "$status" 2>/dev/null)" == "acquired" ]]; then
            rm -f "$status"
            waited=$(( $(date +%s) - start ))
            [[ $queued -eq 1 ]] && echo "gates.sh: GUI focus lock acquired after ${waited}s"
            return 0
        fi
        if ! kill -0 "$GATES_GUI_LOCK_HOLDER" 2>/dev/null; then
            local hrc=0
            wait "$GATES_GUI_LOCK_HOLDER" 2>/dev/null || hrc=$?
            rm -f "$status"
            GATES_GUI_LOCK_HOLDER=""
            [[ $hrc -eq 3 ]] && return 3
            return 2
        fi
        now=$(date +%s)
        waited=$((now - start))
        if (( waited >= 2 && queued == 0 )); then
            echo "gates.sh: QUEUED for GUI focus lock ($GATES_GUI_LOCK_ROOT/lock) held by: $(python3 -I -S "$NS_DIR/tools/core/ns_flock.py" describe --root "$GATES_GUI_LOCK_ROOT" 2>/dev/null || echo busy)"
            queued=1
        fi
        sleep 1
    done
}

gates_gui_lock_release() {
    if [[ -n "${GATES_GUI_LOCK_HOLDER:-}" ]]; then
        kill -TERM "$GATES_GUI_LOCK_HOLDER" 2>/dev/null || true
        wait "$GATES_GUI_LOCK_HOLDER" 2>/dev/null || true
        GATES_GUI_LOCK_HOLDER=""
    fi
    return 0
}

# ---- tools tier scope (2026-09-26) -------------------------------------------
# A tooling-only change cannot alter the emulator binary, the JIT harness or the
# machine suite, so it needs the tool tests CI runs, not the 15-120 min task tier.
# The allow-list is deliberately narrow and path-based, like the docs tier:
#   - documentation (*.md, docs/**, the issue-form config);
#   - repository tools/** and SheepShaver/tools/**;
# and it EXCLUDES the SheepShaver/tools files that `make build-ss` or `make test-jit`
# execute (GATES_TOOLS_BUILD_INPUTS: the generator, the lease helper, the ns-ccache
# compiler wrapper that a configure following `sheep doctor` names as CC/CXX (#2078), and test-jit's
# own recipe checks -- a change there needs the tier that runs them; the list was
# taken from a CONFIGURED tree's `make -n build-ss test-jit`, which
# test_gates_task_portable re-checks), and every registered observer surface, which
# keeps its task-observer requirement. It does NOT establish that a tool change
# is harmless to a boot: a boot-path tool (ss-slot-boot.sh, sheep) is covered by
# its offline unit tests here, not by a boot.
GATES_TOOLS_BUILD_INPUTS="SheepShaver/tools/core/gen_video_ndrv.py
    SheepShaver/tools/core/gen_ata_overlay.py SheepShaver/tools/core/apm.py SheepShaver/tools/core/ata_driver.py
    SheepShaver/tools/core/ns-ccache SheepShaver/tools/ns-ccache
    SheepShaver/tools/diagnostics/check_jit_codegen.py SheepShaver/tools/tests/test_xlate_leaf_nosimd.py
    SheepShaver/tools/diagnostics/jit_dispatch_profile_gate.py SheepShaver/tools/diagnostics/jit_indirect_profile_gate.py
    SheepShaver/tools/diagnostics/jit_gap_target_live_gate.py
    SheepShaver/tools/tests/test_bootstack_resource_coupling.py
    SheepShaver/tools/tests/test_bootstack_resource_runtime_mutations.py
    SheepShaver/tools/tests/test_jit_fast_dispatch_canonical_handoff.py
    SheepShaver/tools/tests/test_jit_sfx_queue_probe_codegen.py"

# gates_tools_scope -- prints the offending paths. Returns 0 eligible, 4 eligible
# because nothing changed, 1 a non-tool path changed, 3 a registered observer
# surface changed, 2 the scope could not be established (never eligible).
gates_tools_scope() {
    local base committed staged unstaged untracked changed path entries observer="" nontool="" input
    gates_observer_registry_validate || return 2
    entries="$(gates_observer_registry_entries)" || return 2
    git -C "$REPO_ROOT" rev-parse --verify -q origin/main >/dev/null \
        || { echo "origin/main is unavailable for tools-tier scope"; return 2; }
    base="$(git -C "$REPO_ROOT" merge-base origin/main HEAD 2>/dev/null)" \
        || { echo "HEAD has no merge base with origin/main for tools-tier scope"; return 2; }
    [[ -n "$base" ]] || { echo "HEAD has no merge base with origin/main for tools-tier scope"; return 2; }
    # Four independent sets, renames off: see the docs tier (#1476) for why a
    # worktree-vs-base diff or a collapsed rename could hide a source change.
    committed="$(git -C "$REPO_ROOT" diff --no-renames --name-only "$base"..HEAD -- .)" \
        || { echo "committed changes could not be inspected"; return 2; }
    staged="$(git -C "$REPO_ROOT" diff --no-renames --cached --name-only -- .)" \
        || { echo "staged changes could not be inspected"; return 2; }
    unstaged="$(git -C "$REPO_ROOT" diff --no-renames --name-only -- .)" \
        || { echo "unstaged changes could not be inspected"; return 2; }
    untracked="$(git -C "$REPO_ROOT" ls-files --others --exclude-standard -- .)" \
        || { echo "untracked changes could not be inspected"; return 2; }
    changed="$(printf '%s\n%s\n%s\n%s\n' "$committed" "$staged" "$unstaged" "$untracked")" \
        || { echo "changed paths could not be assembled"; return 2; }
    # Nothing changed at all (a baseline run on main): eligible, but distinct so
    # the task tier does not advertise the tools tier for a no-op diff.
    [[ -z "$(printf '%s' "$changed" | tr -d '[:space:]')" ]] && return 4
    while IFS= read -r path; do
        [[ -z "$path" ]] && continue
        if gates_observer_registry_has_entry "$path" <<<"$entries"; then
            observer+="${observer:+$'\n'}$path"
            continue
        fi
        case "$path" in
            *.md|docs/*|.github/ISSUE_TEMPLATE/config.yml|.github/workflows/*.yml|.github/workflows/*.yaml|tools/*|SheepShaver/mk/*.txt) continue ;;
            # Only host-cpp compiles this peer. The Python tool inventory cannot cover it.
            SheepShaver/tools/core/vde-guest-peer.cpp) ;;
            SheepShaver/tools/*)
                for input in $GATES_TOOLS_BUILD_INPUTS; do
                    [[ "$path" == "$input" ]] && { nontool+="${nontool:+$'\n'}$path (executed by build-ss/test-jit)"; continue 2; }
                done
                continue ;;
        esac
        nontool+="${nontool:+$'\n'}$path"
    done <<<"$changed"
    if [[ -n "$observer" ]]; then
        printf '%s\n' "$observer"
        return 3
    fi
    if [[ -n "$nontool" ]]; then
        printf '%s\n' "$nontool"
        return 1
    fi
    return 0
}

# Shared fail-closed scope checker for allowlist tiers (`e2e-offline`, `host-cpp`):
# validates observer registry, computes merge-base against origin/main, collects four
# independent path sets with --no-renames, and delegates path admission to <allow_fn>.
# Returns: 0 eligible, 4 eligible (nothing changed), 1 disallowed path changed,
# 3 registered observer surface changed, 5 addresses.tsv changed, 2 scope unreadable.
gates_allowlist_scope() {
    local label="$1" allow_fn="$2"
    local base committed staged unstaged untracked changed path entries observer="" disallowed="" address_changed=0
    gates_observer_registry_validate || return 2
    entries="$(gates_observer_registry_entries)" || return 2
    git -C "$REPO_ROOT" rev-parse --verify -q origin/main >/dev/null \
        || { echo "origin/main is unavailable for ${label}-tier scope"; return 2; }
    base="$(git -C "$REPO_ROOT" merge-base origin/main HEAD 2>/dev/null)" \
        || { echo "HEAD has no merge base with origin/main for ${label}-tier scope"; return 2; }
    [[ -n "$base" ]] || { echo "HEAD has no merge base with origin/main for ${label}-tier scope"; return 2; }
    # Keep these four sets independent with --no-renames so a rename or
    # unstaged revert cannot conceal an out-of-scope or observer-surface edit.
    committed="$(git -C "$REPO_ROOT" diff --no-renames --name-only "$base"..HEAD -- .)" \
        || { echo "committed changes could not be inspected"; return 2; }
    staged="$(git -C "$REPO_ROOT" diff --no-renames --cached --name-only -- .)" \
        || { echo "staged changes could not be inspected"; return 2; }
    unstaged="$(git -C "$REPO_ROOT" diff --no-renames --name-only -- .)" \
        || { echo "unstaged changes could not be inspected"; return 2; }
    untracked="$(git -C "$REPO_ROOT" ls-files --others --exclude-standard -- .)" \
        || { echo "untracked changes could not be inspected"; return 2; }
    changed="$(printf '%s\n%s\n%s\n%s\n' "$committed" "$staged" "$unstaged" "$untracked")" \
        || { echo "changed paths could not be assembled"; return 2; }
    [[ -z "$(printf '%s' "$changed" | tr -d '[:space:]')" ]] && return 4
    while IFS= read -r path; do
        [[ -z "$path" ]] && continue
        if gates_observer_registry_has_entry "$path" <<<"$entries"; then
            [[ $'\n'"$observer"$'\n' == *$'\n'"$path"$'\n'* ]] || observer+="${observer:+$'\n'}$path"
            continue
        fi
        if [[ "$path" == "docs/newworld-boot/addresses.tsv" ]]; then
            address_changed=1
            continue
        fi
        if "$allow_fn" "$path"; then
            continue
        fi
        [[ $'\n'"$disallowed"$'\n' == *$'\n'"$path"$'\n'* ]] || disallowed+="${disallowed:+$'\n'}$path"
    done <<<"$changed"
    if [[ -n "$observer" ]]; then
        printf '%s\n' "$observer"
        return 3
    fi
    if [[ "$address_changed" -eq 1 ]]; then
        echo "docs/newworld-boot/addresses.tsv"
        return 5
    fi
    if [[ -n "$disallowed" ]]; then
        printf '%s\n' "$disallowed"
        return 1
    fi
    return 0
}

# ---- e2e-offline tier scope --------------------------------------------------
# An offline e2e/docs change cannot alter the emulator binary, tools, or
# machine code, so it runs doc gates + the offline harness stages without
# building the emulator or running test-jit.
# Deliberate bounds: every changed path must be under SheepShaver/e2e/ or a
# valid docs-tier path (excluding docs/newworld-boot/addresses.tsv), and any
# path listed in tools/observer-tier-surfaces.txt (for example
# SheepShaver/e2e/tests/test_uidump_dialog_text.py or ui-dialog-text-schema.json)
# is refused and directed to `tools/gates.sh task-observer`.
_gates_is_e2e_offline_path() {
    [[ "$1" == "docs/newworld-boot/addresses.tsv" ]] && return 1
    case "$1" in
        SheepShaver/e2e/*|*.md|docs/*|.github/ISSUE_TEMPLATE/config.yml) return 0 ;;
    esac
    return 1
}

gates_e2e_offline_scope() {
    gates_allowlist_scope "e2e-offline" _gates_is_e2e_offline_path
}

# ---- host-cpp tier scope -----------------------------------------------------
# Standalone host C++/tooling targets and non-gate docs cannot alter emulator
# CPU/MMU/ROM/machine code, SheepStation, or SheepShaver/Makefile, so host-cpp
# validates doc/lint/catalogue/unit gates without building SheepShaver.
# Unix/configure.ac always includes SheepSSL policy and can build the bridge
# and patched dependencies. Only admit the unit script, its tests and fixtures
# so new production sources default to task. ether_unix.cpp likewise includes
# vde_reconnect.h, even though its standalone test is eligible here.
_gates_is_host_cpp_path() {
    [[ "$1" == "docs/newworld-boot/addresses.tsv" ]] && return 1
    case "$1" in
        SheepShaver/tools/test-vde-*/*) return 1 ;;
        SheepShaver/src/sheepssl/fixtures/*|\
        SheepShaver/src/sheepssl/sheepssl-unit-test.sh|\
        SheepShaver/src/sheepssl/sheepssl_test.cpp|\
        SheepShaver/src/sheepssl/sheepssl_css_test.cpp|\
        SheepShaver/src/sheepssl/sheepssl_html_test.cpp|\
        SheepShaver/src/sheepssl/sheepssl_http_test.cpp|\
        SheepShaver/src/sheepssl/sheepssl_image_test.cpp|\
        SheepShaver/src/sheepssl/sheepssl_simplify_test.cpp|\
        SheepShaver/src/Unix/vde_reconnect_test.cpp|\
        SheepShaver/tools/core/vde-guest-peer.cpp|\
        SheepShaver/tools/tests/test-vde-*.sh|\
        SheepShaver/tools/guest-tools-launcher/*|\
        SheepShaver/tools/core/make-guest-tools-disc.py|\
        SheepShaver/mk/host-tools.mk|\
        *.md|docs/*|.github/ISSUE_TEMPLATE/config.yml) return 0 ;;
    esac
    return 1
}

gates_host_cpp_scope() {
    gates_allowlist_scope "host-cpp" _gates_is_host_cpp_path
}

# ---- auto tier selection (#98 5D) --------------------------------------------
# Deterministically select the narrowest sound gate tier from changed paths
# against <base_ref> (default: origin/main) + tools/observer-tier-surfaces.txt:
#   docs -> tools -> host-cpp -> e2e-offline -> product-smoke -> task -> task-observer
# Fails closed (returns 2) if base_ref/merge-base/git state cannot be inspected
# or the observer surface registry fails validation.
gates_auto_select_tier() {
    local base_ref="${1:-origin/main}"
    local base committed staged unstaged untracked changed path entries input
    local has_observer=0 all_docs=1 all_tools=1 all_host_cpp=1 all_e2e_offline=1 all_product_smoke=1
    local is_doc is_tools is_host_cpp is_e2e_offline is_product_smoke
    gates_observer_registry_validate || return 2
    entries="$(gates_observer_registry_entries)" || return 2
    git -C "$REPO_ROOT" rev-parse --verify -q "$base_ref" >/dev/null \
        || { echo "base ref '$base_ref' is unavailable for auto tier selection" >&2; return 2; }
    base="$(git -C "$REPO_ROOT" merge-base "$base_ref" HEAD 2>/dev/null)" \
        || { echo "HEAD has no merge base with '$base_ref' for auto tier selection" >&2; return 2; }
    [[ -n "$base" ]] || { echo "HEAD has no merge base with '$base_ref' for auto tier selection" >&2; return 2; }
    committed="$(git -C "$REPO_ROOT" diff --no-renames --name-only "$base"..HEAD -- .)" \
        || { echo "committed changes could not be inspected for auto tier selection" >&2; return 2; }
    staged="$(git -C "$REPO_ROOT" diff --no-renames --cached --name-only -- .)" \
        || { echo "staged changes could not be inspected for auto tier selection" >&2; return 2; }
    unstaged="$(git -C "$REPO_ROOT" diff --no-renames --name-only -- .)" \
        || { echo "unstaged changes could not be inspected for auto tier selection" >&2; return 2; }
    untracked="$(git -C "$REPO_ROOT" ls-files --others --exclude-standard -- .)" \
        || { echo "untracked changes could not be inspected for auto tier selection" >&2; return 2; }
    changed="$(printf '%s\n%s\n%s\n%s\n' "$committed" "$staged" "$unstaged" "$untracked")" \
        || { echo "changed paths could not be assembled for auto tier selection" >&2; return 2; }
    if [[ -z "$(printf '%s' "$changed" | tr -d '[:space:]')" ]]; then
        printf 'docs\n'
        return 0
    fi
    while IFS= read -r path; do
        [[ -z "$path" ]] && continue
        if gates_observer_registry_has_entry "$path" <<<"$entries"; then
            has_observer=1
        fi
        is_doc=0
        case "$path" in
            *.md|docs/*|.github/ISSUE_TEMPLATE/config.yml)
                [[ "$path" != "docs/newworld-boot/addresses.tsv" ]] && is_doc=1 ;;
        esac
        is_tools=0
        case "$path" in
            *.md|docs/*|.github/ISSUE_TEMPLATE/config.yml|.github/workflows/*.yml|.github/workflows/*.yaml|tools/*|SheepShaver/mk/*.txt)
                is_tools=1 ;;
            SheepShaver/tools/core/vde-guest-peer.cpp) ;;
            SheepShaver/tools/*)
                is_tools=1
                for input in $GATES_TOOLS_BUILD_INPUTS; do
                    [[ "$path" == "$input" ]] && { is_tools=0; break; }
                done ;;
        esac
        is_host_cpp=0
        if [[ $is_doc -eq 1 ]] || _gates_is_host_cpp_path "$path"; then
            is_host_cpp=1
        fi
        is_e2e_offline=0
        if [[ $is_doc -eq 1 ]] || _gates_is_e2e_offline_path "$path"; then
            is_e2e_offline=1
        fi
        is_product_smoke=0
        if [[ $is_doc -eq 1 ]]; then
            is_product_smoke=1
        else
            case "$path" in
                SheepStation/*) is_product_smoke=1 ;;
            esac
        fi
        [[ $is_doc -eq 1 ]] || all_docs=0
        [[ $is_tools -eq 1 ]] || all_tools=0
        [[ $is_host_cpp -eq 1 ]] || all_host_cpp=0
        [[ $is_e2e_offline -eq 1 ]] || all_e2e_offline=0
        [[ $is_product_smoke -eq 1 ]] || all_product_smoke=0
    done <<<"$changed"
    if [[ $has_observer -eq 1 ]]; then
        printf 'task-observer\n'
    elif [[ $all_docs -eq 1 ]]; then
        printf 'docs\n'
    elif [[ $all_tools -eq 1 ]]; then
        printf 'tools\n'
    elif [[ $all_host_cpp -eq 1 ]]; then
        printf 'host-cpp\n'
    elif [[ $all_e2e_offline -eq 1 ]]; then
        printf 'e2e-offline\n'
    elif [[ $all_product_smoke -eq 1 ]]; then
        printf 'product-smoke\n'
    else
        printf 'task\n'
    fi
    return 0
}

# gates_history_gate <name> <status> <seconds> -- one `event=gate` line per gate in
# the lock's history.log, beside the acquire/release lines (#2133 asked for the
# wait distribution; this adds where the HOLD goes). Written only by a run that
# took the lock. Same single-append, never-blocking rule as the holder's lines; a
# write failure is ignored. Spaces are %20-encoded like cwd so `k=v` parsing holds.
gates_history_gate() {
    [[ -n "${GATES_LOCK_HOLDER:-}" && -n "${GATES_LOCK_ROOT:-}" ]] || return 0
    local name="${1// /%20}" cwd="${PWD// /%20}"
    printf 'event=gate at=%d tier=%s pid=%d name=%s status=%s secs=%d mode=%s cwd=%s\n' \
        "$(date +%s)" "${TIER:-?}" "$$" "$name" "$2" "$3" "${GATES_LOCK_MODE:-exclusive}" "$cwd" \
        >> "$GATES_LOCK_ROOT/history.log" 2>/dev/null || true
    return 0
}

# gates_machine_ci_triggered --
#   0 (prints the first matching path): branch's changed paths trigger
#     `.github/workflows/machine-tests.yml` on a pull request, so CI runs
#     check-portable and test-rom-compat-plan for this commit.
#   3 (prints why): origin/main, merge-base, all 4 diff sets, and workflow
#     parsing succeeded, changed has >= 1 non-empty path, and ZERO paths match
#     machine-tests.yml (non-machine change: CI-certified inputs untouched, so
#     local check-portable/test-rom-compat-plan can be skipped without CI-certified claim).
#   1 (prints why): fail-safe when origin/main/merge-base/diffs fail, the
#     workflow is missing/unreadable/unparseable, or changed is empty (baseline
#     run on main). Callers run both suites locally.
# The filter is read from the workflow file, so the two cannot drift apart;
# GitHub's order rule applies (the last matching pattern wins, `!` excludes).
gates_machine_ci_triggered() {
    local base changed
    git -C "$REPO_ROOT" rev-parse --verify -q origin/main >/dev/null || { echo "origin/main unavailable"; return 1; }
    base="$(git -C "$REPO_ROOT" merge-base origin/main HEAD 2>/dev/null)" || { echo "no merge base"; return 1; }
    [[ -n "$base" ]] || { echo "no merge base"; return 1; }
    changed="$( { git -C "$REPO_ROOT" diff --no-renames --name-only "$base"..HEAD -- . &&
                  git -C "$REPO_ROOT" diff --no-renames --cached --name-only -- . &&
                  git -C "$REPO_ROOT" diff --no-renames --name-only -- . &&
                  git -C "$REPO_ROOT" ls-files --others --exclude-standard -- . ; } )" \
        || { echo "changed paths could not be inspected"; return 1; }
    printf '%s\n' "$changed" | python3 -c '
import re, sys
wf, paths = sys.argv[1], [p for p in sys.stdin.read().splitlines() if p.strip()]
try:
    lines = open(wf).read().splitlines()
except OSError:
    print("machine-tests.yml unreadable"); sys.exit(1)
pats, state = [], 0
for line in lines:
    if re.match(r"^  pull_request:\s*$", line): state = 1; continue
    if state == 1 and re.match(r"^    paths:\s*$", line): state = 2; continue
    if state == 2:
        m = re.match(r"^      - \"([^\"]+)\"\s*$", line)
        if m: pats.append(m.group(1)); continue
        if not line.strip() or line.lstrip().startswith("#"): continue
        break
    if state == 1 and re.match(r"^  \S", line): break
if not pats or all(p.startswith("!") for p in pats):
    print("machine-tests.yml pull_request.paths not found"); sys.exit(1)
if not paths:
    print("no changed paths vs origin/main (baseline run)"); sys.exit(1)
def rx(glob):
    out, i = "", 0
    while i < len(glob):
        if glob.startswith("**/", i): out += "(?:.*/)?"; i += 3
        elif glob.startswith("**", i): out += ".*"; i += 2
        elif glob[i] == "*": out += "[^/]*"; i += 1
        else: out += re.escape(glob[i]); i += 1
    return re.compile(out + r"\Z")
compiled = [(p.startswith("!"), rx(p.lstrip("!"))) for p in pats]
for path in paths:
    hit = None
    for neg, r in compiled:
        if r.match(path): hit = not neg
    if hit:
        print("machine-tests.yml runs for " + path); sys.exit(0)
print("no changed path triggers machine-tests.yml (non-machine change)"); sys.exit(3)
' "$REPO_ROOT/.github/workflows/machine-tests.yml"
}

# gates_task_jit_full_needed --
#   0 (prints matching path or fail-safe reason): plain authoritative test-jit
#     (including all 32 AltiVec/scalar-FP conformance matrices) is required.
#   3 (prints why): origin/main, merge-base, and all 4 --no-renames diff sets
#     succeeded, changed has >= 1 non-empty path, and ZERO paths touch CPU/JIT/
#     MMU/ROM/machine/include/ABI/addressing/build-config inputs, so task and
#     task-observer can run fast `NS_HARNESS_BATCH=1` `test-jit (batch, non-CPU/JIT diff)`
#     unless NS_GATES_FULL_JIT=1 is set. `full` and `full-observer` always run plain test-jit.
gates_task_jit_full_needed() {
    local base committed staged unstaged untracked changed path input non_empty=0
    git -C "$REPO_ROOT" rev-parse --verify -q origin/main >/dev/null || { echo "origin/main unavailable"; return 0; }
    base="$(git -C "$REPO_ROOT" merge-base origin/main HEAD 2>/dev/null)" || { echo "no merge base"; return 0; }
    [[ -n "$base" ]] || { echo "no merge base"; return 0; }
    committed="$(git -C "$REPO_ROOT" diff --no-renames --name-only "$base"..HEAD -- .)" \
        || { echo "committed changes could not be inspected"; return 0; }
    staged="$(git -C "$REPO_ROOT" diff --no-renames --cached --name-only -- .)" \
        || { echo "staged changes could not be inspected"; return 0; }
    unstaged="$(git -C "$REPO_ROOT" diff --no-renames --name-only -- .)" \
        || { echo "unstaged changes could not be inspected"; return 0; }
    untracked="$(git -C "$REPO_ROOT" ls-files --others --exclude-standard -- .)" \
        || { echo "untracked changes could not be inspected"; return 0; }
    changed="$(printf '%s\n%s\n%s\n%s\n' "$committed" "$staged" "$unstaged" "$untracked")" \
        || { echo "changed paths could not be assembled"; return 0; }
    while IFS= read -r path; do
        [[ -z "$path" ]] && continue
        non_empty=1
        for input in $GATES_TOOLS_BUILD_INPUTS; do
            if [[ "$path" == "$input" ]]; then
                echo "build/test-jit tool input changed: $path"
                return 0
            fi
        done
        case "$path" in
            SheepShaver/src/kpx_cpu/*|\
            SheepShaver/jit-test/*|\
            SheepShaver/rom-harness/*|\
            SheepShaver/rom-inspect/*|\
            SheepShaver/src/machine/*|\
            SheepShaver/src/include/*|\
            SheepShaver/src/CrossPlatform/*|\
            SheepShaver/src/emul_ppc/*|\
            SheepShaver/src/opengl_spike/*|\
            SheepShaver/src/rom_patches.cpp|\
            SheepShaver/src/rsrc_patches.cpp|\
            SheepShaver/src/ptch420_vm_off.h|\
            SheepShaver/src/emul_op.cpp|\
            SheepShaver/src/thunks.cpp|\
            SheepShaver/src/macos_util.cpp|\
            SheepShaver/src/name_registry.cpp|\
            SheepShaver/src/main.cpp|\
            SheepShaver/src/ns_bootstack_resource_runtime.cpp|\
            SheepShaver/src/*.i|\
            SheepShaver/src/*_test.cpp|\
            SheepShaver/src/Unix/sysdeps.h|\
            SheepShaver/src/Unix/sigregs.h|\
            SheepShaver/src/Unix/interrupt_flag_atomics.h|\
            SheepShaver/src/Unix/phase_ledger_state.h|\
            SheepShaver/src/Unix/boot_ladder_state.h|\
            SheepShaver/src/Unix/main_unix.cpp|\
            SheepShaver/src/Unix/unix_lifecycle*|\
            SheepShaver/src/Unix/newworld_bus_wiring*|\
            SheepShaver/src/Unix/machine_restart*|\
            SheepShaver/src/Unix/vm_snapshot_runtime*|\
            SheepShaver/src/Unix/paranoia.cpp|\
            SheepShaver/src/Unix/ppc_asm*|\
            SheepShaver/src/Unix/Darwin/*|\
            SheepShaver/src/Unix/Linux/sheepthreads.c|\
            SheepShaver/src/Unix/ldscripts/*|\
            SheepShaver/src/Unix/config.guess|\
            SheepShaver/src/Unix/config.sub|\
            SheepShaver/src/Unix/Makefile.in|\
            SheepShaver/src/Unix/configure.ac|\
            SheepShaver/src/Unix/autogen.sh|\
            SheepShaver/src/Unix/m4/*|\
            SheepShaver/Makefile|\
            SheepShaver/mk/microtests.mk|\
            tools/gates.sh)
                echo "CPU/JIT/MMU/ROM/build input changed: $path"
                return 0 ;;
        esac
    done <<<"$changed"
    if [[ "$non_empty" -eq 0 ]]; then
        echo "no changed paths vs origin/main (baseline run)"
        return 0
    fi
    echo "no CPU/JIT/MMU/ROM/build inputs changed"
    return 3
}

# gates_build_config_preflight -- 0 when the configured emulator Makefile is present
# and not older than any prerequisite of its own `Makefile:` rule; 2 (first line names
# the problem, the rest the remedy) when it is absent or stale. Reads the rule from the
# CONFIGURED Makefile, the file make itself evaluates, so it cannot drift from the
# #1197 FATAL; `$(wildcard ...)` is the only make function that rule uses and is
# expanded as a glob. A missing or unparseable rule returns 0 (fail open): the make
# rule still guards the build, this only saves the queue in front of it.
# Timestamp resolution: WHOLE SECONDS, floored, compared explicitly (gates_stale_inputs). The
# /usr/bin/make 3.81 these gates run compares whole seconds (measured 2026-11-12: an
# input 0.999999999 s newer is "up to date"; 1 s newer FATALs), and `sheep doctor`
# (#2928, readiness.py) floors st_mtime_ns to seconds for the same reason. Not bash
# `-nt`: bash 3.2 compares seconds but bash 5 compares sub-second, so the answer would
# depend on which bash ran this (Homebrew bash first on PATH, or the Linux CI runner).
# A GNU make 4 earlier on PATH compares sub-second and can FATAL on a same-second edit
# this misses (fail open); whole-second newer implies newer at any resolution, so this
# never refuses a tree any make would build. doctor HARDCODES the same three inputs
# this parses from the rule; if the rule changes, update readiness.py too.
# Not `stat` either: uutils coreutils (the Rust coreutils Ubuntu ships as /usr/bin/stat
# since 25.10) ROUNDS `stat -c %Y` to the nearest second, and `%.9Y` too. Measured
# 2026-11-12 on the self-hosted CI runner (Ubuntu 26.04, uutils 0.10.0) and in
# ubuntu:25.10 (uutils 0.2.2): mtime 2000000000.999999999 prints 2000000001 (and
# 2000000001.000000000); GNU coreutils 9.7 prints 2000000000.
# A rounding reader made an input 0.5..0.999 s newer look a whole second newer, i.e. it
# refused a tree make 3.81 builds (CI tool-units, #2946). Plain terms: which `stat` is
# first on PATH must not decide the verdict. The floor is taken from the integer
# st_mtime_ns in one python3 call, the same arithmetic as doctor's readiness.py.
# Any return other than 0/2 (an unexpected error) is treated as pass by the caller.
# gates_stale_inputs <makefile> <input...> -- prints each input whose floored mtime is
# newer than the Makefile's; exits non-zero (the caller fails open) if it cannot tell.
gates_stale_inputs() {
    python3 -I -c 'import os, sys
built = os.stat(sys.argv[1]).st_mtime_ns // 10**9
for f in sys.argv[2:]:
    if os.stat(f).st_mtime_ns // 10**9 > built:
        print(f)' "$@"
}
gates_build_config_preflight() {
    local unix="$NS_DIR/src/Unix" rule tok f stale="" toks=() inputs=() out
    if [[ ! -f "$unix/Makefile" ]]; then
        echo "tree not configured: $unix/Makefile is missing"
        echo "Remedy: run the configure block in README.md (SheepShaver/tools/core/sheep doctor names it)."
        return 2
    fi
    rule="$(sed -n 's/^Makefile:[[:space:]]*//p' "$unix/Makefile" | head -1)"
    [[ -n "$rule" ]] || return 0
    rule="${rule//\$(wildcard /}"
    rule="${rule//)/}"
    # read -a splits without pathname expansion; `for tok in $rule` would glob m4/*.m4
    # against the caller's cwd instead of src/Unix. The glob is expanded below, anchored.
    read -r -a toks <<< "$rule"
    for tok in "${toks[@]}"; do
        [[ "$tok" == *'$'* ]] && return 0   # an unexpanded make construct: let make decide
        for f in "$unix"/$tok; do
            [[ -e "$f" ]] && inputs+=("$f")
        done
    done
    [[ ${#inputs[@]} -gt 0 ]] || return 0
    out="$(gates_stale_inputs "$unix/Makefile" "${inputs[@]}")" || return 0   # cannot tell: let make decide
    while IFS= read -r f; do
        [[ -n "$f" ]] && stale+="${stale:+ }${f#"$unix"/}"
    done <<< "$out"
    if [[ -n "$stale" ]]; then
        echo "stale configure: $stale newer than the configured SheepShaver/src/Unix/Makefile (#1197)"
        echo "Remedy: cd SheepShaver/src/Unix && rm -rf obj && NO_CONFIGURE=1 ./autogen.sh && ./configure <your flags>"
        echo "        (the README configure block; \`src/Unix/config.status --config\` prints the flags this tree used;"
        echo "        SheepShaver/tools/core/sheep doctor reports configure state)"
        return 2
    fi
    return 0
}

# Clear gates.sh's own runner knobs when invoking release-baseline e2e targets
# so forcing local CI parity (NS_GATES_RUN_CI_STEPS=1) or lock/QoS tuning
# does not trip sheeplib/baseline.py's ambient NS_* refusal (#1237).
# Deliberately leaves NS_BOOT_ADMITTED and NS_GATES_SKIP_HOST_LOCK untouched.
gates_run_clean_e2e_make() {
    env \
        -u NS_GATES_FULL_JIT \
        -u NS_GATES_RUN_CI_STEPS \
        -u NS_GATES_LOCK_MODE \
        -u NS_GATES_LOCK_NOTICE \
        -u NS_GATES_LOCK_ROOT \
        -u NS_GATES_LOCK_WAIT \
        -u NS_GATES_PRELOCK_PREFLIGHT \
        -u NS_GATES_QOS \
        -u NS_GATES_SHARED_MAX \
        -u NS_GATES_TOOL_JOBS \
        make -C "$NS_DIR" "$@"
}

# run_gate <name> <detail-extractor: metric|pytest|machine|portable|build|none> <cmd...>
run_gate() {
    local name="$1" extractor="$2"; shift 2
    local logf="$TMPDIR_GATES/$(echo "$name" | tr ' /' '__').log"
    local t0 t1 t0_epoch t1_epoch rc detail unmeasured=0
    TOTAL=$((TOTAL + 1))
    t0=$(date -u +%Y-%m-%dT%H:%M:%SZ); t0_epoch=$(date +%s)
    case "$name" in "test-jit"*) binary_receipt "before:$name" ;; esac
    gate_started "$name" "$extractor" "$t0" "$logf" "$@"
    if [[ "$extractor" == "build" && ! -f "$NS_DIR/src/Unix/Makefile" ]]; then
        echo "tree not configured; run the configure block in README.md" > "$logf"
        rc=2
        unmeasured=1
    elif [[ "$extractor" == "golden-journey" ]]; then
        # The installer can run for over half an hour. Stream its stage markers while
        # retaining the same full log and the child's exit status for the gate receipt.
        "$@" 2>&1 | tee "$logf"
        rc=${PIPESTATUS[0]}
    else
        "$@" > "$logf" 2>&1
        rc=$?
    fi
    t1=$(date -u +%Y-%m-%dT%H:%M:%SZ); t1_epoch=$(date +%s)
    if [[ "$extractor" == build && $rc -eq 0 ]]; then binary_receipt "after-build:$name"; fi
    # Only the JIT harness consumes the emulator executable. Machine, portable,
    # and offline-E2E gates run separate test programs; associating SheepShaver
    # with them would manufacture an artifact claim.
    case "$name" in "test-jit"*) binary_receipt "after:$name" ;; esac

    detail="ok"
    case "$extractor" in
        metric)
            # METRIC lines: "METRIC pass=N" / "METRIC fail=N" / "METRIC total=N" /
            # "METRIC score=N" (one field per line; take the last of each).
            local mp mf mt ms
            mp=$(sed -n 's/^METRIC pass=\([0-9]*\)$/\1/p'  "$logf" | tail -1)
            mf=$(sed -n 's/^METRIC fail=\([0-9]*\)$/\1/p'  "$logf" | tail -1)
            mt=$(sed -n 's/^METRIC total=\([0-9]*\)$/\1/p' "$logf" | tail -1)
            ms=$(sed -n 's/^METRIC score=\([0-9]*\)$/\1/p' "$logf" | tail -1)
            if [[ -n "$ms" ]]; then
                detail="pass=${mp:-?} fail=${mf:-?} total=${mt:-?} score=$ms"
                # A score below 100 is a FAIL even if make exited 0.
                [[ "$ms" == "100" ]] || rc=1
            else
                detail="no METRIC score line"; rc=1
            fi
            ;;
        build)
            [[ $unmeasured -eq 1 ]] && detail="$(cat "$logf")"
            ;;
        portable)
            detail=$(gates_score_portable "$logf" "$rc")
            rc=$?
            [[ $rc -eq 2 ]] && unmeasured=1
            ;;
        machine)
            detail=$(gates_score_machine "$logf" "$rc")
            rc=$?
            [[ $rc -eq 2 ]] && unmeasured=1
            ;;
        pytest|pytest-host)
            local p
            p=$(grep -Eo '[0-9]+ (passed|failed)[^"]*' "$logf" | tail -1)
            [[ -n "$p" ]] && detail="$p"
            grep -Eq '[0-9]+ failed' "$logf" && rc=1
            if [[ "$extractor" == "pytest-host" ]]; then
                if grep -q '^E2E-HOST: UNMEASURED' "$logf"; then
                    unmeasured=1
                    rc=2
                    detail="$(grep '^E2E-HOST: UNMEASURED' "$logf" | tail -1)"
                elif [[ $rc -eq 0 && -z "$p" ]]; then
                    rc=1
                    detail="no host pytest result"
                fi
            fi
            ;;
        availability)
            if [[ $rc -ne 0 ]]; then unmeasured=1; detail="required tools/inputs unavailable; NOT MEASURED"; fi
            ;;
        golden-readiness)
            if [[ $rc -ne 0 ]] && grep -qx 'GOLDEN-READINESS: UNMEASURED' "$logf"; then
                unmeasured=1
                detail="golden prerequisites unavailable; journey NOT RUN"
            elif [[ $rc -ne 0 ]]; then
                detail="doctor failed unexpectedly (rc=$rc)"
            fi
            ;;
        nvram-journey)
            if grep -q '^NVRAM-LANE: FAIL ' "$logf"; then
                rc=1; detail="native NVRAM stage failed"
            elif [[ $rc -eq 3 ]] || grep -q '^NVRAM-LANE: UNMEASURED' "$logf"; then
                unmeasured=1; detail="native NVRAM lane lacks required inputs or evidence"
            elif [[ $rc -eq 0 ]] && ! grep -q '^NVRAM-LANE: PASS ' "$logf"; then
                rc=1; detail="native NVRAM lane emitted no final PASS receipt"
            fi
            ;;
        observer-mode)
            detail="$(tr '\n' ' ' < "$logf")"
            ;;
        golden-journey)
            if [[ $rc -eq 75 ]]; then
                unmeasured=1
                detail="shared boot lock unavailable; journey NOT RUN"
            elif [[ $rc -ne 0 ]]; then
                # #2501: make folds the driver's exit status into 2, so read its final
                # `GOLDEN-PATH:` verdict line. Only the LAST one counts and only on a nonzero
                # exit: a measured locked desktop hid the window, so nothing about the guest
                # or the app was measured -- UNMEASURED, not a product FAIL. An unknown lock
                # state never prints this line, so it stays FAIL.
                local golden_verdict
                golden_verdict=$(grep -E '^GOLDEN-PATH: ' "$logf" | tail -1)
                if [[ "$golden_verdict" == "GOLDEN-PATH: UNMEASURED host-desktop-locked stage="* ]]; then
                    unmeasured=1
                    detail="host desktop locked (current-user console) at ${golden_verdict##* }; unlock and rerun; NOT MEASURED"
                elif [[ "$golden_verdict" == "GOLDEN-PATH: UNMEASURED load-confounded-shutdown stage="* ]]; then
                    # #2502: the guest was still making in-band shutdown progress at the
                    # wait's hard cap on a host above the load threshold. Not a PASS.
                    unmeasured=1
                    detail="load-confounded shutdown at ${golden_verdict##* } (guest still progressing at the cap, load5 above threshold); rerun on a quieter host; NOT MEASURED"
                elif [[ "$golden_verdict" == "GOLDEN-PATH: UNMEASURED native-nvram-witness stage="* ]]; then
                    unmeasured=1
                    detail="native NVRAM service/ownership witness unavailable; NOT MEASURED"
                fi
            fi
            ;;
        lane-mutations|lane-audit|observer-unit|observer-tools|runner-inventory)
            local observer_plan="$TMPDIR_GATES/observer-tools-plan.log"
            [[ "$name" == "observer runner inventory" ]] && observer_plan="$TMPDIR_GATES/observer-runner-inventory-plan.log"
            detail=$(gates_score_observer "$extractor" "$logf" "$rc" "$observer_plan")
            rc=$?
            [[ $rc -eq 2 ]] && unmeasured=1
            ;;
        none) ;;
    esac

    if [[ $rc -eq 0 ]]; then
        gates_history_gate "$name" PASS "$((t1_epoch - t0_epoch))"
        echo "GATE $name: PASS ($detail, $((t1_epoch - t0_epoch))s)"
        PASSED=$((PASSED + 1))
        gate_receipt "$name" "$extractor" "$t0" "$t1" "$rc" PASS "$logf" "$@"
        return 0
    else
        FAILED_STATUS="FAIL"
        [[ $unmeasured -eq 1 ]] && FAILED_STATUS="UNMEASURED"
        gates_history_gate "$name" "$FAILED_STATUS" "$((t1_epoch - t0_epoch))"
        echo "GATE $name: $FAILED_STATUS ($detail, $((t1_epoch - t0_epoch))s) — log: $logf"
        gate_receipt "$name" "$extractor" "$t0" "$t1" "$rc" "$FAILED_STATUS" "$logf" "$@"
        echo "---- last 20 lines of $name ----"
        tail -20 "$logf"
        echo "--------------------------------"
        FAILED_GATE="$name"
        return 1
    fi
}

verdict() {
    local status="$1" extra=""
    [[ "$status" == "FAIL" ]] && status="$FAILED_STATUS"
    [[ -n "$FAILED_GATE" ]] && extra=", failed: $FAILED_GATE"
    [[ -n "${OPTIONAL_UNMEASURED:-}" ]] && extra="$extra, optional UNMEASURED: $OPTIONAL_UNMEASURED"
    [[ -n "${CI_CERTIFIED:-}" ]] && extra="$extra, CI-certified: $CI_CERTIFIED"
    [[ -n "$REASON" ]] && extra="$extra, reason: $REASON"
    local finish_rc=0 requested_status="$status"
    finish_receipt "$([[ "$status" == PASS ]] && echo 0 || echo "${VERDICT_EXIT:-1}")" "$status" || finish_rc=$?
    if [[ "$requested_status" == PASS && $finish_rc -ne 0 ]]; then
        status="UNMEASURED"
    fi
    local receipt_path="UNMEASURED"
    if [[ -f "${GATES_RECEIPT:-}" ]]; then
        receipt_path="${GATES_RECEIPT}"
        [[ $receipt_ok -eq 0 ]] && receipt_path="INCOMPLETE/UNVERIFIED: ${GATES_RECEIPT}"
    fi
    echo "GATES $TIER: $status ($PASSED/$TOTAL gates$extra) [logs: $TMPDIR_GATES; receipt: $receipt_path]"
    [[ "$requested_status" == PASS && $finish_rc -ne 0 ]] && return 2
    return 0
}

# Sourced for its scorers only: stop here, before any tier does work.
[[ "$_gates_lib_only" == 1 ]] && return 0

if [[ "$TIER" == "auto" ]]; then
    _auto_tier="$(gates_auto_select_tier "$AUTO_BASE")" || exit $?
    echo "gates.sh: auto selected tier '$_auto_tier' (base: $AUTO_BASE)" >&2
    if [[ "$AUTO_PRINT_ONLY" == 1 ]]; then
        printf '%s\n' "$_auto_tier"
        exit 0
    fi
    if [[ -n "$REASON" ]]; then
        exec bash "${BASH_SOURCE[0]}" "$_auto_tier" --reason "$REASON"
    else
        exec bash "${BASH_SOURCE[0]}" "$_auto_tier"
    fi
fi

TMPDIR_GATES="${GATES_TMPDIR:-$(mktemp -d /tmp/gates.XXXXXX)}"
mkdir -p "$TMPDIR_GATES"
GATES_RECEIPT="$TMPDIR_GATES/invocation.json"
RECEIPT_HELPER="$REPO_ROOT/tools/gate_receipt.py"
receipt_ok=1
receipt_call() { python3 "$RECEIPT_HELPER" "$@" || { receipt_ok=0; echo "gates.sh: provenance receipt UNMEASURED: $*" >&2; }; }
receipt_call start "$GATES_RECEIPT" --tier "$TIER" --reason "$REASON" --root "$REPO_ROOT"
finish_receipt() {
    [[ $receipt_ok -eq 1 ]] || return 2
    python3 "$RECEIPT_HELPER" finish "$GATES_RECEIPT" --exit "$1" --status "$2"
    local rc=$?
    if [[ $rc -ne 0 ]]; then
        # Exit 2 is a complete UNMEASURED terminal receipt. Other failures may
        # have left only the earlier incomplete start snapshot.
        [[ $rc -ne 2 ]] && receipt_ok=0
        echo "gates.sh: finish provenance is UNMEASURED (exit $rc)" >&2
    fi
    return $rc
}
interrupted_receipt() { [[ $receipt_ok -eq 1 ]] && receipt_call finish "$GATES_RECEIPT" --exit "$1" --status INTERRUPTED; }
gate_receipt() {
    local name="$1" extractor="$2" start="$3" end="$4" rc="$5" status="$6" log="$7"; shift 7
    local kind=external-argv
    declare -F "$1" >/dev/null && kind=shell-function
    receipt_call gate "$GATES_RECEIPT" --name "$name" --extractor "$extractor" --start "$start" --end "$end" --exit "$rc" --status "$status" --log "$log" --kind "$kind" -- "$@"
}
gate_started() {
    local name="$1" extractor="$2" start="$3" log="$4"; shift 4
    local kind=external-argv; declare -F "$1" >/dev/null && kind=shell-function
    receipt_call gate-start "$GATES_RECEIPT" --name "$name" --extractor "$extractor" --start "$start" --log "$log" --kind "$kind" -- "$@"
}
binary_receipt() {
    receipt_call binary "$GATES_RECEIPT" --stage "$1" "$NS_DIR/src/Unix/SheepShaver"
}
trap 'interrupted_receipt 130; exit 130' INT
trap 'interrupted_receipt 143; exit 143' TERM
trap 'interrupted_receipt 129; exit 129' HUP
# The lock holder is a child that also watches this pid; releasing it here just
# frees the queue a second sooner on every exit route this shell can observe.
trap 'gates_host_lock_release; gates_gui_lock_release' EXIT

# ---- tools tier scope: refuse BEFORE queueing, so a refusal costs no wait -----
# No override on purpose: a change this refuses has a tier that covers it, and
# naming that tier is cheaper than auditing a bypass later.
if [[ "$TIER" == "tools" ]]; then
    _tools_scope="$(gates_tools_scope)"
    case $? in
        0|4) ;;
        3)
            echo "gates.sh: REFUSING the tools tier -- registered observer surfaces changed:" >&2
            printf '%s\n' "$_tools_scope" | sed 's/^/  /' >&2
            echo "They keep their contract: run 'tools/gates.sh task-observer' (CONTRIBUTING, Build and gate selection)." >&2
            exit 2 ;;
        1)
            echo "gates.sh: REFUSING the tools tier -- this checkout changes files outside tooling/docs:" >&2
            printf '%s\n' "$_tools_scope" | sed 's/^/  /' >&2
            echo "The tools tier builds no emulator and runs no test-jit/e2e. Run 'tools/gates.sh task'." >&2
            exit 2 ;;
        *)
            echo "gates.sh: UNMEASURED tools-tier scope -- $_tools_scope" >&2
            echo "Cannot certify that this checkout changes tooling/docs only." >&2
            exit 2 ;;
    esac
fi
if [[ "$TIER" == "e2e-offline" ]]; then
    _e2e_scope="$(gates_e2e_offline_scope)"
    case $? in
        0|4) ;;
        3)
            echo "gates.sh: REFUSING the e2e-offline tier -- registered observer surfaces changed:" >&2
            printf '%s\n' "$_e2e_scope" | sed 's/^/  /' >&2
            echo "They keep their contract: run 'tools/gates.sh task-observer' (CONTRIBUTING, Build and gate selection)." >&2
            exit 2 ;;
        5)
            echo "gates.sh: REFUSING the e2e-offline tier -- this checkout changes the active address catalogue:" >&2
            printf '%s\n' "$_e2e_scope" | sed 's/^/  /' >&2
            echo "Run 'make -C SheepShaver check-addresses-tsv' for its semantic/generated-view validator." >&2
            exit 2 ;;
        1)
            echo "gates.sh: REFUSING the e2e-offline tier -- this checkout changes files outside SheepShaver/e2e/ and docs:" >&2
            printf '%s\n' "$_e2e_scope" | sed 's/^/  /' >&2
            echo "The e2e-offline tier builds no emulator and runs no test-jit. Run 'tools/gates.sh task'." >&2
            exit 2 ;;
        *)
            echo "gates.sh: UNMEASURED e2e-offline-tier scope -- $_e2e_scope" >&2
            echo "Cannot certify that this checkout changes SheepShaver/e2e/ or docs only." >&2
            exit 2 ;;
    esac
fi
if [[ "$TIER" == "host-cpp" ]]; then
    _host_cpp_scope="$(gates_host_cpp_scope)"
    case $? in
        0|4) ;;
        3)
            echo "gates.sh: REFUSING the host-cpp tier -- registered observer surfaces changed:" >&2
            printf '%s\n' "$_host_cpp_scope" | sed 's/^/  /' >&2
            echo "They keep their contract: run 'tools/gates.sh task-observer' (CONTRIBUTING, Build and gate selection)." >&2
            exit 2 ;;
        5)
            echo "gates.sh: REFUSING the host-cpp tier -- this checkout changes the active address catalogue:" >&2
            printf '%s\n' "$_host_cpp_scope" | sed 's/^/  /' >&2
            echo "Run 'make -C SheepShaver check-addresses-tsv' for its semantic/generated-view validator." >&2
            exit 2 ;;
        1)
            echo "gates.sh: REFUSING the host-cpp tier -- this checkout changes files outside host-cpp/docs:" >&2
            printf '%s\n' "$_host_cpp_scope" | sed 's/^/  /' >&2
            echo "The host-cpp tier builds no emulator and runs no test-jit. Run 'tools/gates.sh task'." >&2
            exit 2 ;;
        *)
            echo "gates.sh: UNMEASURED host-cpp-tier scope -- $_host_cpp_scope" >&2
            echo "Cannot certify that this checkout changes host-cpp/docs only." >&2
            exit 2 ;;
    esac
fi
# Advertise the cheaper sufficient tier; never switch to it silently.
if [[ "$TIER" == "inner" || "$TIER" == "task" || "$TIER" == "full" ]]; then
    if gates_tools_scope >/dev/null 2>&1; then
        echo "gates.sh: NOTE every changed path is tooling/docs; 'tools/gates.sh tools' is sufficient here (no build, test-jit or e2e)"
    fi
fi

# ---- build configuration: refuse BEFORE queueing (2026-11-12) ---------------
# WHY (technical): src/Unix/Makefile.in's `Makefile:` rule FATALs when Makefile.in,
# configure.ac or m4/*.m4 is newer than the configured Makefile (#1197), but a tier
# only reaches that rule at `build-ss`, after the lock queue and, in task-observer,
# after the observer route. Plain terms: on 2026-11-12 a task-observer run spent 9 min
# in the tool-unit gate and then failed build-ss in 1 s on a stale configure
# (/tmp/gates.PyuCyH); nothing it measured could certify the tree. This check runs
# first, holds no lock and measures nothing, so a refusal costs seconds.
# WHAT IT DOES NOT ESTABLISH: that the build will succeed. The make rule remains the
# authority and still runs; this is the same timestamp test read from the configured
# Makefile's own rule, and it FAILS OPEN (proceeds) when it cannot read that rule.
# Fallback to the old order: NS_GATES_PRELOCK_PREFLIGHT=0.
case "$TIER" in
    inner|task|task-observer|full|full-observer)
        if [[ "${NS_GATES_PRELOCK_PREFLIGHT:-1}" != "0" ]]; then
            _cfg_msg="$(gates_build_config_preflight)"
            # Only 2 is a refusal. Any other non-zero is an unexpected error inside the
            # check (set -u, a missing tool): fail open, the make rule still guards build-ss.
            if [[ $? -eq 2 ]]; then
                _cfg_log="$TMPDIR_GATES/build_configuration.log"
                printf '%s\n' "$_cfg_msg" > "$_cfg_log"
                _cfg_t="$(date -u +%Y-%m-%dT%H:%M:%SZ)"
                TOTAL=$((TOTAL + 1))
                gate_started "build configuration (pre-lock)" availability "$_cfg_t" "$_cfg_log" gates_build_config_preflight
                gate_receipt "build configuration (pre-lock)" availability "$_cfg_t" "$_cfg_t" 2 UNMEASURED "$_cfg_log" gates_build_config_preflight
                echo "GATE build configuration (pre-lock): UNMEASURED (${_cfg_msg%%$'\n'*}; no lock taken, no gate ran) — log: $_cfg_log"
                sed 1d "$_cfg_log"
                FAILED_GATE="build configuration (pre-lock)"; FAILED_STATUS="UNMEASURED"
                VERDICT_EXIT=2   # the receipt's exit agrees with the process exit below
                verdict FAIL
                exit 2
            fi
        fi ;;
esac

# ---- observer scope: refuse BEFORE queueing (task/full) ---------------------
# WHY: a plain task/full invocation on a registered observer surface (or an
# unreadable observer scope) is unconditionally refused as UNMEASURED. Refusing
# pre-lock ensures those refusals cost 0s instead of waiting behind
# /tmp/ns-gates-lock or a scored measurement lease.
_observer_scope=""
_observer_scope_rc=1
if [[ "$TIER" == "task" || "$TIER" == "full" ]]; then
    _observer_scope="$(gates_task_observer_scope)"
    _observer_scope_rc=$?
    if [[ $_observer_scope_rc -ne 1 ]]; then
        _obs_log="$TMPDIR_GATES/observer_coverage_selection.log"
        _obs_t="$(date -u +%Y-%m-%dT%H:%M:%SZ)"
        TOTAL=$((TOTAL + 1))
        if [[ $_observer_scope_rc -eq 0 ]]; then
            gates_task_requires_observer "$TIER" > "$_obs_log" 2>&1
            _obs_cmd=(gates_task_requires_observer "$TIER")
            _obs_summary="observer-covered surfaces changed; no lock taken, no gate ran"
        else
            printf '%s\n' "$_observer_scope" > "$_obs_log"
            _obs_cmd=(gates_task_observer_scope)
            _obs_summary="observer coverage selection could not be established; no lock taken, no gate ran"
        fi
        gate_started "observer coverage selection" availability "$_obs_t" "$_obs_log" "${_obs_cmd[@]}"
        gate_receipt "observer coverage selection" availability "$_obs_t" "$_obs_t" 2 UNMEASURED "$_obs_log" "${_obs_cmd[@]}"
        echo "GATE observer coverage selection: UNMEASURED ($_obs_summary) — log: $_obs_log"
        cat "$_obs_log"
        FAILED_GATE="observer coverage selection"; FAILED_STATUS="UNMEASURED"
        VERDICT_EXIT=1
        verdict FAIL
        exit 1
    fi
fi

# ---- host gate lock: one heavy gates.sh at a time (docs builds nothing;
#      product-smoke takes shared around offline checks/build, exclusive around tour)
gates_require_host_lock() {
    local requested_mode="${1:-}" _lock_rc _lock_log _lock_t
    gates_host_lock_acquire "$requested_mode"
    _lock_rc=$?
    if [[ $_lock_rc -ne 0 ]]; then
        _lock_log="$TMPDIR_GATES/host_gate_lock.log"
        echo "host gate lock not acquired (rc=$_lock_rc); holder: $(gates_host_lock_describe)" > "$_lock_log"
        _lock_t="$(date -u +%Y-%m-%dT%H:%M:%SZ)"
        TOTAL=$((TOTAL + 1))
        gate_started "host gate lock" availability "$_lock_t" "$_lock_log" gates_host_lock_acquire ${requested_mode:+"$requested_mode"}
        gate_receipt "host gate lock" availability "$_lock_t" "$_lock_t" 2 UNMEASURED "$_lock_log" gates_host_lock_acquire ${requested_mode:+"$requested_mode"}
        echo "GATE host gate lock: UNMEASURED (not acquired, rc=$_lock_rc; no gate ran) — log: $_lock_log"
        FAILED_GATE="host gate lock"; FAILED_STATUS="UNMEASURED"
        verdict FAIL
        exit 2
    fi
}
if gates_tier_needs_host_lock "$TIER"; then
    gates_require_host_lock
fi

gates_run_doc_gates() {
    local check include_test_refs=0
    if [[ "${1:-}" == "--with-test-refs" ]]; then
        include_test_refs=1
    fi
    for check in \
        check_doc_links.py \
        check_no_conflict_markers.py \
        check_claim_references.py \
        check_handoff_freshness.py \
        check_recipes.py; do
        printf '== %s\n' "$check"
        python3 "$REPO_ROOT/tools/$check" || return $?
    done
    if [[ "$include_test_refs" -eq 1 ]]; then
        printf '== check_test_references.py\n'
        python3 "$REPO_ROOT/tools/check_test_references.py" || return $?
    fi
}

# ---- tools tier (tooling-only; NO emulator build, NO test-jit, NO boot) --------
# The doc checks plus what CI's tool-tests workflow runs offline. Scope was
# enforced above; this list is the whole contract of the tier.
if [[ "$TIER" == "tools" ]]; then
    run_gate "doc gates (links + conflicts + claim references)" none gates_run_doc_gates \
     && run_gate "root tool units (tools/test_*.py)" observer-unit \
        python3 -m unittest discover -v -s "$REPO_ROOT/tools" -p 'test_*.py' \
     && run_gate "gate-poke-lint" none \
        make -C "$NS_DIR" gate-poke-lint \
     && run_gate "observer runner inventory" runner-inventory gates_observer_runner_inventory \
     && run_gate "observer tool units (CI test-tools-ci)" observer-tools gates_observer_tools \
     || { verdict FAIL; exit 1; }
    verdict PASS || exit $?
    exit 0
fi

# ---- e2e-offline tier (e2e + docs; NO emulator build, NO test-jit, NO boot) ---
# Missing e2e/.venv must report UNMEASURED (nonzero) rather than silently
# passing or trying to bootstrap pip over the network inside make e2e-test.
gates_e2e_offline_prereqs() {
    [[ -x "$NS_DIR/e2e/.venv/bin/python" ]] || {
        echo "SheepShaver/e2e/.venv missing: run 'make -C SheepShaver e2e-setup'"; return 1; }
    [[ -f "$NS_DIR/e2e/.venv/.installed" ]] || {
        echo "SheepShaver/e2e/.venv/.installed missing: run 'make -C SheepShaver e2e-setup'"; return 1; }
    "$NS_DIR/e2e/.venv/bin/python" -c "import pytest, xdist" >/dev/null 2>&1 || {
        echo "pytest or xdist missing in SheepShaver/e2e/.venv: refresh the offline harness venv"; return 1; }
}

gates_run_e2e_tests() {
    # Pin a full lane selection and keep separate test-ID manifests. An ambient
    # PYTEST_ADDOPTS selector could otherwise turn a focused check into a gate pass.
    local pytest_jobs_arg=()
    [[ -n "${GATES_E2E_PYTEST_JOBS:-}" ]] && pytest_jobs_arg=("NS_E2E_PYTEST_JOBS=$GATES_E2E_PYTEST_JOBS")
    run_gate "e2e-test (offline)" pytest \
        env "${pytest_jobs_arg[@]}" "PYTEST_ADDOPTS=--junitxml=\"$TMPDIR_GATES/e2e-offline.xml\"" \
        make -C "$NS_DIR" e2e-test || return $?
    if [[ "$(uname -s)" == "Darwin" ]]; then
        # run_gate handles measurement admission before the command. The target
        # takes only the DiskImages lane lock, even under full's exclusive gate lock.
        run_gate "e2e-test (host integration)" pytest-host \
            env "${pytest_jobs_arg[@]}" "PYTEST_ADDOPTS=--junitxml=\"$TMPDIR_GATES/e2e-host.xml\"" \
            make -C "$NS_DIR" e2e-test-host-integration || return $?
    fi
}
if [[ "$TIER" == "e2e-offline" ]]; then
    run_gate "e2e-test prerequisites" availability gates_e2e_offline_prereqs \
     && run_gate "doc gates (links + conflicts + claim references)" none gates_run_doc_gates \
     && gates_run_e2e_tests \
     || { verdict FAIL; exit 1; }
    verdict PASS || exit $?
    exit 0
fi

# ---- host-cpp tier (standalone host C++/tooling targets; NO build-ss, NO boot) -
gates_host_cpp_guest_tools() {
    (cd "$NS_DIR/tools/tests" && python3 -m unittest -v test_make_guest_tools_disc test_guest_tools_host_guard)
}
gates_host_cpp_env_catalogue_parity() {
    (cd "$NS_DIR/tools/tests" && python3 -m unittest -v test_env_catalogue_parity)
}
if [[ "$TIER" == "host-cpp" ]]; then
    run_gate "doc gates (links + conflicts + claim references)" none gates_run_doc_gates --with-test-refs \
     && run_gate "gate-poke-lint" none \
        make -C "$NS_DIR" gate-poke-lint \
     && run_gate "env catalogue parity" observer-unit gates_host_cpp_env_catalogue_parity \
     && run_gate "sheepssl-unit-test" none \
        make -C "$NS_DIR" sheepssl-unit-test \
     && run_gate "vde-reconnect-policy-test" none \
        make -C "$NS_DIR" vde-reconnect-policy-test \
     && run_gate "host units and VDE peer build" none \
        make -C "$NS_DIR" printer-unit-test guest-settings-unit-test guest-agent-unit-test station-disk-unit-test build-vde-guest-peer \
     && run_gate "Guest Tools disc and host guard" none gates_host_cpp_guest_tools \
     || { verdict FAIL; exit 1; }
    verdict PASS || exit $?
    exit 0
fi

# These explicit diagnostic routes exit BEFORE asset resolution or emulator
# tiers. `observer` remains the historical full route so existing evidence is
# never weakened by a spelling-compatible command. Fast is for the local
# pre-push path; its policy self-check can still escalate it to full.
if [[ "$TIER" == "observer" || "$TIER" == "observer-full" ]]; then
    gates_run_observer_route full || { verdict FAIL; exit 1; }
    verdict PASS || exit $?
    exit 0
fi
if [[ "$TIER" == "observer-fast" ]]; then
    gates_run_observer_route fast || { verdict FAIL; exit 1; }
    verdict PASS || exit $?
    exit 0
fi

# ---- product-smoke tier (#2087) ---------------------------------------------
# WHY: `make e2e-smoke` sat in no gate, so a tour/vocabulary regression landed on
# main unnoticed (#2089). CI cannot carry it: the only automatic runner is Linux
# (contabo) and the tour drives the macOS WebKit WebView of the packaged app.
# It is an assets-free product check, so it needs no emulator build, test-jit,
# or asset resolution and exits before them. What it does NOT prove: any guest
# boot or emulator behaviour -- the golden path (#2090) is still separate.
gates_product_smoke_prereqs() {
    [[ -d "$REPO_ROOT/SheepStation/node_modules" ]] || {
        echo "SheepStation/node_modules missing: run 'pnpm install' in SheepStation/"; return 1; }
    command -v pnpm >/dev/null 2>&1 || { echo "pnpm not on PATH"; return 1; }
}
if [[ "$TIER" == "product-smoke" ]]; then
    run_gate "product smoke prerequisites" availability gates_product_smoke_prereqs \
     || { verdict FAIL; exit 1; }
    gates_require_host_lock shared
    _smoke_offline_rc=0
    run_gate "e2e-smoke-offline (SheepStation check + build)" none \
        make -C "$NS_DIR" e2e-smoke-offline || _smoke_offline_rc=$?
    gates_host_lock_release
    if [[ $_smoke_offline_rc -ne 0 ]]; then
        verdict FAIL
        exit 1
    fi
    gates_gui_lock_acquire || {
        echo "GATE gui focus lock: UNMEASURED (not acquired)"
        FAILED_GATE="gui focus lock"; FAILED_STATUS="UNMEASURED"
        verdict FAIL
        exit 2
    }
    run_gate "e2e-smoke-tour (SheepStation surface tour)" none \
        make -C "$NS_DIR" e2e-smoke-tour \
     || { gates_gui_lock_release; verdict FAIL; exit 1; }
    gates_gui_lock_release
    verdict PASS || exit $?
    exit 0
fi

# The proprietary SheepStation journey cannot run in hosted CI. Doctor selects
# only the golden path's actual prerequisites, so unrelated optional assets do
# not block it; a missing ROM/ISO/build/GUI is absence of a measurement, not a
# guest failure. The journey itself holds the shared boot lock for all stages.
if [[ "$TIER" == "nvram" ]]; then
    nvram_prerequisites() {
        [[ -n "${NVRAM_SYSTEM:-}" && -f "$NVRAM_SYSTEM" ]] || {
            echo "set NVRAM_SYSTEM to an installed universal Mac OS 9.2.2 disk"; return 1; }
        [[ -d "$REPO_ROOT/SheepStation/node_modules" ]] || {
            echo "run pnpm install in SheepStation/"; return 1; }
    }
    run_gate "native NVRAM prerequisites" availability nvram_prerequisites \
     && run_gate "e2e-nvram (native NVRAM product regression)" nvram-journey \
        make -C "$NS_DIR" e2e-nvram "SYSTEM=$NVRAM_SYSTEM" "NVRAM_ARGS=${NVRAM_ARGS:-}" \
     || { verdict FAIL; exit 1; }
    verdict PASS || exit $?
    exit 0
fi

if [[ "$TIER" == "golden" ]]; then
    run_gate "golden path readiness" golden-readiness \
        "$NS_DIR/tools/core/sheep" doctor --require golden \
     && run_gate "e2e-golden-path (SheepStation golden journey)" golden-journey \
        python3 "$NS_DIR/tools/core/golden_path_gate.py" -- \
            make -C "$NS_DIR" e2e-golden-path "GOLDEN_ARGS=${NS_GOLDEN_ARGS:-}" \
     || { verdict FAIL; exit 1; }
    verdict PASS || exit $?
    exit 0
fi

# A plain task/full command must not look complete when its changed files are
# explicitly registered observer surfaces. Registered/unreadable observer scope
# already refused pre-lock above; here (_observer_scope_rc == 1) we keep the
# post-lock receipt entry unchanged so passing task/full logs stay identical.
if [[ "$TIER" == "task" || "$TIER" == "full" ]]; then
    gates_record_observer_coverage_unmeasured
fi
if [[ "$TIER" == "task-observer" ]]; then
    gates_run_observer_route fast || { verdict FAIL; exit 1; }
fi
if [[ "$TIER" == "full-observer" ]]; then
    gates_run_observer_route full || { verdict FAIL; exit 1; }
fi

# ---- per-gate environment (#1237) -------------------------------------------
# test_trampoline_loader needs NS_TEST_TRAMP_ROM or it returns 2, and `test:` is a
# plain recipe of ./test_x lines, so make stops and the machine gate fails. The
# obvious fix -- export it before running gates.sh -- is WRONG: the offline e2e
# suite deliberately refuses ambient emulator/harness controls
# ("release baseline refuses ambient emulator/harness controls: NS_TEST_TRAMP_ROM"),
# so exporting it across the tier trades a red machine gate for a red e2e gate and
# the tier can never be green in one invocation.
#
# So resolve the assets through the project's own resolver and hand them ONLY to
# the gate that needs them. assets.toml is the single declaration of every
# proprietary input (#355) and `sheep resolve` honours its documented override
# order, so a machine that keeps the ROM elsewhere still works and nothing is
# hardcoded here.
#
# The trampoline ELF (#1608): the test otherwise reads only the compiled-in
# TRAMP_ASSET_DEFAULT_PATH under /tmp, which macOS purges, so the gate went red on
# every branch whenever the staged copy vanished. `sheep resolve trampoline-elf`
# reaches the permanent .rom.src copy first and --deep checks its md5; it is passed
# via the test's own NS_M18_ASSET override rather than copied into /tmp, so
# gates.sh writes nothing outside its log directory.
#
# Absent asset => not exported => test_trampoline_loader prints [SKIP-LOUD] and
# the machine gate reports UNMEASURED (gates_machine_asset_absent), not FAIL.
#
# #2527 -- merge gates need only the 9.2.2 media. test_trampoline_loader is
# ROM-family-parameterised: NS_TEST_TRAMP_ROM_CHECKSUM selects the manifest row
# (default v02.27), and every asset-bound check (exact container+decoded bind,
# prcl schema, Trampoline size/FNV/ELF layout/placement) is computed from that row.
# So when the 9.0.1 ROM is absent but rom-newworld-922 resolves (normally derived
# from iso-922), the same checks run against v02.28 with the Trampoline extracted
# from that ROM into this run's log dir. The v02.27-specific bind is then NOT
# measured, and the machine log says so in an ADVISORY UNMEASURED line, which the
# GATE line surfaces. Priority is unchanged: with the 9.0.1 ROM present (the
# maintainer machine) the suite runs exactly as before, v02.27, no fallback.
# What this does NOT establish: that v02.27 binding still works. A change that
# touches v02.27 identity code needs the 9.0.1 ROM to be measured.
MACHINE_ENV=()
_machine_assets=()
_machine_advisory=""
if [[ "$TIER" == "docs" ]]; then
    :  # the docs tier builds nothing and runs no machine suite
elif _tramp_rom="$(gates_resolve_asset "$NS_DIR/tools/core/sheep" rom-newworld)"; then
    _machine_assets+=("NS_TEST_TRAMP_ROM=$_tramp_rom")
    # Match an explicit sibling override (ROM 8.8.1 via NS_SHEEP_ROM_NEWWORLD) to its own checksum.
    _tramp_md5="$(python3 -c 'import hashlib,sys; print(hashlib.md5(open(sys.argv[1],"rb").read()).hexdigest())' "$_tramp_rom" 2>/dev/null || true)"
    if [[ "$_tramp_md5" == "fed4f785146d859d3c1b7fca42c07d9a" ]]; then
        _machine_assets+=("NS_TEST_TRAMP_ROM_CHECKSUM=0xec96aeb6")
    fi
    echo "gates.sh: machine suite asset NS_TEST_TRAMP_ROM <- sheep resolve rom-newworld: $_tramp_rom"
    if _tramp_elf="$(gates_resolve_asset "$NS_DIR/tools/core/sheep" trampoline-elf)"; then
        _machine_assets+=("NS_M18_ASSET=$_tramp_elf")
        echo "gates.sh: machine suite asset NS_M18_ASSET <- sheep resolve trampoline-elf (md5-checked): $_tramp_elf"
    else
        echo "gates.sh: machine suite asset trampoline-elf UNRESOLVED (sheep resolve --deep trampoline-elf); test falls back to the /tmp staged path"
    fi
elif _tramp_rom="$(gates_resolve_asset "$NS_DIR/tools/core/sheep" rom-newworld-922)" \
     && _tramp_elf="$(gates_extract_trampoline_v0228 "$NS_DIR" "$_tramp_rom" "$TMPDIR_GATES")"; then
    # The trampoline-elf asset is the v02.27 payload; never pair it with v02.28.
    _tramp_checksum="$GATES_TRAMP_CHECKSUM_V0228"
    _tramp_md5="$(python3 -c 'import hashlib,sys; print(hashlib.md5(open(sys.argv[1],"rb").read()).hexdigest())' "$_tramp_rom" 2>/dev/null || true)"
    if [[ "$_tramp_md5" == "9dfbd3d5e43706ae44dfde03dd4ad6a0" ]]; then
        _tramp_checksum="0xecb73ad5"
    fi
    _machine_assets+=("NS_TEST_TRAMP_ROM=$_tramp_rom" "NS_TEST_TRAMP_ROM_CHECKSUM=$_tramp_checksum"
                      "NS_M18_ASSET=$_tramp_elf")
    _machine_advisory="test_trampoline_loader: v02.27 exact-identity bind (rom-newworld, 9.0.1 ROM absent); asset-bound checks ran on v02.28 (rom-newworld-922) instead"
    echo "gates.sh: machine suite asset rom-newworld (v02.27) UNRESOLVED; rebased onto v02.28:"
    echo "gates.sh:   NS_TEST_TRAMP_ROM <- sheep resolve rom-newworld-922: $_tramp_rom"
    echo "gates.sh:   NS_M18_ASSET <- extract-trampoline-elf.py --family v02.28: $_tramp_elf"
    echo "gates.sh:   ADVISORY UNMEASURED: the v02.27 bind is not measured on this machine"
else
    echo "gates.sh: machine suite assets rom-newworld and rom-newworld-922 UNRESOLVED (sheep resolve --deep rom-newworld-922; it derives from iso-922); machine suite will be UNMEASURED"
fi
if [[ ${#_machine_assets[@]} -gt 0 ]]; then
    MACHINE_ENV=(env "${_machine_assets[@]}")
    [[ -n "$_machine_advisory" ]] && MACHINE_ENV=(gates_with_advisory "$_machine_advisory" "${MACHINE_ENV[@]}")
fi

# Do not silently mutate the caller's environment; say what will happen instead.
# An ambient value still reaches the e2e gate and that gate will still refuse it.
if [[ -n "${NS_TEST_TRAMP_ROM:-}" ]]; then
    echo "gates.sh: NOTE NS_TEST_TRAMP_ROM is set in your environment." >&2
    echo "          gates.sh scopes this asset to the machine gate by itself, and the" >&2
    echo "          offline e2e gate refuses ambient harness controls -- an exported" >&2
    echo "          value will fail it. Unset it and let gates.sh resolve the asset. (#1237)" >&2
fi

[[ -n "$REASON" ]] && echo "gates.sh: tier=$TIER reason: $REASON"

# ---- docs tier (documentation-only; runs NO build and NO boot) ---------------
# WHY THIS TIER EXISTS: the doc gates were reachable only through `task`/`full`,
# both of which build the emulator and run test-jit. A documentation-only change
# has no reason to pay that, so in practice its author ran nothing -- and on
# 2026-09-07 a docs PR landed three doc gates RED forty minutes after another PR
# had turned all eight green, reverting two router tags on the way. The gates
# were cheap and correct; there was simply no cheap way to ASK them. This is it.
# It deliberately stops before the inner tier: a docs change that also touches
# code is not a docs change, and should run `task`.
if [[ "$TIER" == "docs" ]]; then
    # ENFORCE the documentation-only precondition instead of asserting it. A tier a
    # code change can run and see PASS is a tier that under-tests silently -- the
    # same failure shape this tier was added to close. The escape hatch is named
    # and loud, so using it is a decision someone can see in a PR body.
    scope_error() {
        echo "gates.sh: UNMEASURED docs-tier scope -- $1" >&2
        echo "Cannot certify that this checkout changes documentation only." >&2
        exit 2
    }
    git -C "$REPO_ROOT" rev-parse --verify -q origin/main >/dev/null \
        || scope_error "origin/main is unavailable"
    base="$(git -C "$REPO_ROOT" merge-base origin/main HEAD 2>/dev/null)" \
        || scope_error "HEAD has no merge base with origin/main"
    [[ -n "$base" ]] || scope_error "HEAD has no merge base with origin/main"

    # Keep these four sets independent. Comparing the base directly with the
    # worktree would let an unstaged revert conceal code already committed on
    # the branch (#1476).  Do not let diff.renames collapse a non-doc source
    # into a docs destination: classification must see both sides, including
    # the active address catalogue. Ignored build products are deliberately
    # absent from the untracked set.
    committed="$(git -C "$REPO_ROOT" diff --no-renames --name-only "$base"..HEAD -- .)" \
        || scope_error "committed branch changes could not be inspected"
    staged="$(git -C "$REPO_ROOT" diff --no-renames --cached --name-only -- .)" \
        || scope_error "staged changes could not be inspected"
    unstaged="$(git -C "$REPO_ROOT" diff --no-renames --name-only -- .)" \
        || scope_error "unstaged tracked changes could not be inspected"
    untracked="$(git -C "$REPO_ROOT" ls-files --others --exclude-standard -- .)" \
        || scope_error "untracked files could not be inspected"
    assemble_changed_paths() {
        printf '%s\n' "$committed" "$staged" "$unstaged" "$untracked"
    }
    changed="$(assemble_changed_paths)" \
        || scope_error "changed paths could not be assembled"
    # This catalogue feeds the generated C++ symbolizer, so it is active data.
    # Its semantic refusal is independent of the code-scope override (#1588).
    address_changed=0
    while IFS= read -r path; do
        [[ "$path" == "docs/newworld-boot/addresses.tsv" ]] && address_changed=1
    done <<< "$changed"
    if [[ "$address_changed" == "1" ]]; then
        echo "gates.sh: REFUSING the docs tier -- this checkout changes the active address catalogue:" >&2
        echo "  docs/newworld-boot/addresses.tsv" >&2
        echo "The docs tier only checks links and conflict markers. Run" >&2
        echo "'make -C SheepShaver check-addresses-tsv' for its semantic/generated-view validator." >&2
        exit 2
    fi
    # GitHub contains both reader-facing issue forms and executable workflow
    # definitions. Keep the documented form configuration narrow.
    nondoc=""
    nondoc_count=0
    while IFS= read -r path; do
        [[ -z "$path" ]] && continue
        case "$path" in
            *.md|docs/*|.github/ISSUE_TEMPLATE/config.yml) continue ;;
        esac
        if [[ "$nondoc_count" -lt 20 ]]; then
            nondoc="${nondoc}${nondoc:+$'\n'}${path}"
        fi
        nondoc_count=$((nondoc_count + 1))
    done <<< "$changed"
    if [[ "${GATES_DOCS_ALLOW_CODE:-0}" == "1" ]]; then
        case "$REASON" in
            *[![:space:]]*) ;;
            *) echo "gates.sh: REFUSING docs-tier override -- pass a nonblank --reason." >&2; exit 2 ;;
        esac
        scope_log="$TMPDIR_GATES/docs-scope.log"
        printf 'override reason: %s\n' "$REASON" > "$scope_log"
        scope_t="$(date -u +%Y-%m-%dT%H:%M:%SZ)"
        TOTAL=$((TOTAL + 1))
        gate_started "docs scope" availability "$scope_t" "$scope_log" \
            env GATES_DOCS_ALLOW_CODE=1 tools/gates.sh docs --reason "$REASON"
        gate_receipt "docs scope" availability "$scope_t" "$scope_t" 2 UNMEASURED "$scope_log" \
            env GATES_DOCS_ALLOW_CODE=1 tools/gates.sh docs --reason "$REASON"
        echo "GATE docs scope: UNMEASURED (override reason: ${REASON})"
        docs_scope_unmeasured=1
    elif [[ -n "$nondoc" ]]; then
        echo "gates.sh: REFUSING the docs tier -- this checkout changes non-documentation files:" >&2
        echo "$nondoc" | sed 's/^/  /' >&2
        echo "The docs tier runs NO build and NO test-jit. Run 'tools/gates.sh task'." >&2
        echo "If the code tier ran separately, or the change cannot affect a build," >&2
        echo "set GATES_DOCS_ALLOW_CODE=1, pass a nonblank --reason, and carry it into the PR body." >&2
        exit 2
    fi
    run_gate "doc gates (links + conflicts + claim references)" none gates_run_doc_gates \
     || { verdict FAIL; exit 1; }
    if [[ "${docs_scope_unmeasured:-0}" == "1" ]]; then
        verdict UNMEASURED
        exit 2
    fi
    verdict PASS || exit $?
    exit 0
fi

# ---- inner tier (inner/task/full only) ------------------------------------
# Batch test-jit runs here in `inner`, and below in `task`/`task-observer` when
# zero CPU/JIT/MMU/ROM/ABI/build-config inputs changed (`gates_task_jit_full_needed`,
# `NS_GATES_FULL_JIT=1` forces plain test-jit). CPU/JIT/MMU/ROM/ABI/build edits and
# `full*` tiers run the plain, authoritative test-jit below, without paying both
# batch and plain in one run (saving ~130 s per task run, Ken 2026-11-07,
# docs/planning/2026-11-07-GATE-POLICY.md).
_batch_gate=(true)
if [[ "$TIER" == "inner" ]]; then
    _batch_gate=(run_gate "test-jit (batch)" metric env NS_HARNESS_BATCH=1 make -C "$NS_DIR" test-jit)
fi
run_gate "build-ss" build \
    make -C "$NS_DIR" build-ss \
 && "${_batch_gate[@]}" \
 && run_gate "machine suite" machine \
    ${MACHINE_ENV[@]+"${MACHINE_ENV[@]}"} make -C "$NS_DIR/src/machine" test \
 || { verdict FAIL; exit 1; }

# ---- task tier ---------------------------------------------------------------
# The two surviving doc gates run HERE as well as in `docs`, because
# automatic CI does not replace branch-tip local evidence. They are cheap
# (seconds, no build, no boot) and they check facts a source edit cannot move --
# a dead link and a leftover conflict marker.
if [[ "$TIER" == "task" || "$TIER" == "task-observer" || "$TIER" == "full" || "$TIER" == "full-observer" ]]; then
    # CI-CERTIFIED STEPS (Ken, 2026-11-07; docs/planning/2026-11-07-GATE-POLICY.md):
    # `check-portable` and `test-rom-compat-plan` run in CI (machine-tests.yml),
    # on Linux, ONLY for PRs whose paths match that workflow's filter.
    #   rc=0: branch triggers machine-tests.yml -> CI certifies both (merge only
    #     on all-pass CI, tools/pr_checks_green.py).
    #   rc=3: non-empty branch diff touches zero machine-tests.yml inputs -> skip
    #     both locally without a CI-certified claim.
    #   rc=1 (or any other rc, or NS_GATES_RUN_CI_STEPS=1): fail-safe/forced ->
    #     run both locally.
    _ci_portable=(true)
    _ci_romplan=(true)
    _ci_runs="$(gates_machine_ci_triggered)"
    _ci_runs_rc=$?
    if [[ "${NS_GATES_RUN_CI_STEPS:-0}" == "1" || ( $_ci_runs_rc -ne 0 && $_ci_runs_rc -ne 3 ) ]]; then
        [[ "${NS_GATES_RUN_CI_STEPS:-0}" == "1" ]] \
            || echo "gates.sh: running check-portable and test-rom-compat-plan locally: $_ci_runs"
        # Use CI's target, not a copied test list: TESTS_PORTABLE is owned by the
        # machine Makefile. The legacy inner `test` recipe does not run this set.
        _ci_portable=(run_gate "portable machine suite (CI check-portable)" portable
                      make -C "$NS_DIR/src/machine" check-portable)
        _ci_romplan=(run_gate "test-rom-compat-plan" none make -C "$NS_DIR" test-rom-compat-plan)
    elif [[ $_ci_runs_rc -eq 3 ]]; then
        echo "gates.sh: check-portable and test-rom-compat-plan skipped: no machine-tests.yml inputs changed ($_ci_runs; NS_GATES_RUN_CI_STEPS=1 forces local run)"
    else
        CI_CERTIFIED="check-portable, test-rom-compat-plan (merge only on all-pass CI)"
        echo "gates.sh: check-portable and test-rom-compat-plan are certified by CI on this commit, not run here ($_ci_runs; NS_GATES_RUN_CI_STEPS=1 runs them)"
    fi
    _jit_gate=(run_gate "test-jit (plain, authoritative)" metric make -C "$NS_DIR" test-jit)
    if [[ ( "$TIER" == "task" || "$TIER" == "task-observer" ) && "${NS_GATES_FULL_JIT:-0}" != "1" ]]; then
        _jit_why="$(gates_task_jit_full_needed)"
        if [[ $? -eq 3 ]]; then
            echo "gates.sh: using batch test-jit for non-CPU/JIT diff ($_jit_why; NS_GATES_FULL_JIT=1 forces plain test-jit)"
            _jit_gate=(run_gate "test-jit (batch, non-CPU/JIT diff)" metric env NS_HARNESS_BATCH=1 make -C "$NS_DIR" test-jit)
        fi
    fi
    "${_ci_portable[@]}" \
     && run_gate "doc gates (links + conflicts + claim references)" none gates_run_doc_gates \
     && run_gate "gate-poke-lint" none \
        make -C "$NS_DIR" gate-poke-lint \
     && "${_ci_romplan[@]}" \
     && run_gate "build-rom-harness (link)" none \
        make -C "$NS_DIR" build-rom-harness \
     && "${_jit_gate[@]}" \
     && gates_run_e2e_tests \
     || { verdict FAIL; exit 1; }
fi

# ---- full tier ---------------------------------------------------------------
if [[ "$TIER" == "full" || "$TIER" == "full-observer" ]]; then
    cat >&2 <<'EOF'
================================================================================
 `make e2e` boots the supported Mac OS 9.2.2 product lifecycle.
 REMINDER (risk-based): paravirtual `make e2e-oldworld` is
 REQUIRED only when the change touches code reachable on paravirtual.
 If every new line is structurally inside newworld/env gates, the structural-
 inertness argument + the gated-off byte-identical A/B boot SUBSTITUTE for this
 boot — state which evidence you used in the commit message.
 This gate BOOTS THE EMULATOR (needs a GUI session; shares the machine —
 check `pgrep -lx SheepShaver` etiquette).
================================================================================
EOF
    # #2527: OldWorld is an optional, softly deprecated tier. When its classic harness
    # slots (ROM 1.1 + the 8.6 ISO) do not resolve, record that gate as UNMEASURED
    # -- never PASS, never FAIL -- and continue with the 9.2.2 gates, so a
    # contributor with only the 9.2.2 media can complete `full`. The tier verdict
    # names the skipped gate. What this does NOT cover: a change reachable on the
    # paravirtual path still needs that boot (see the reminder above); without the
    # assets this tier has not certified it. With the assets present (the maintainer
    # machine) the gate runs exactly as before. If the check itself cannot run
    # (status 2), the gate runs and scores normally rather than being skipped.
    _oldworld_missing="$(gates_oldworld_assets_missing "$NS_DIR")"
    if [[ $? -eq 0 ]]; then
        _oldworld_gate=(true)
        OPTIONAL_UNMEASURED="e2e-oldworld (OldWorld assets absent: ${_oldworld_missing})"
    else
        _oldworld_gate=(run_gate "e2e-oldworld (paravirtual OldWorld smoke)" none
                        gates_run_clean_e2e_make e2e-oldworld)
    fi
    run_gate "e2e (Mac OS 9.2.2 NewWorld lifecycle)" none \
        gates_run_clean_e2e_make e2e \
     && { [[ -z "${OPTIONAL_UNMEASURED:-}" ]] || gates_record_oldworld_unmeasured "$_oldworld_missing"; } \
     && "${_oldworld_gate[@]}" \
     && run_gate "product smoke prerequisites" availability gates_product_smoke_prereqs \
     && run_gate "e2e-smoke-offline (SheepStation check + build)" none \
        make -C "$NS_DIR" e2e-smoke-offline \
     || { verdict FAIL; exit 1; }
    gates_host_lock_release
    gates_gui_lock_acquire || {
        echo "GATE gui focus lock: UNMEASURED (not acquired)"
        FAILED_GATE="gui focus lock"; FAILED_STATUS="UNMEASURED"
        verdict FAIL
        exit 2
    }
    run_gate "e2e-smoke-tour (SheepStation surface tour)" none \
        make -C "$NS_DIR" e2e-smoke-tour \
     || { gates_gui_lock_release; verdict FAIL; exit 1; }
    gates_gui_lock_release
fi

verdict PASS || exit $?
exit 0
