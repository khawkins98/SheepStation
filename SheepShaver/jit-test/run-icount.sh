#!/bin/bash
# #1951 NS_ICOUNT_EXACT cross-lane gate: the JIT<->interpreter opcode harness (run.sh,
# batch mode) with the exact instruction count armed in BOTH arms.
#
# WHY: armed, every REGDUMP line ends in " ICOUNT=<n>", this vector's executed-instruction
# count (sheepshaver_glue.cpp ns_run_one_vector).  run.sh requires the interpreter REGDUMP and
# the JIT REGDUMP to be identical, so an armed run also requires the JIT's compile-time exit
# charges to equal the interpreter's per-handler count, vector by vector: branches taken and
# not taken, backward loops, blr/bclr, inline-interpreter fallbacks and the truncation
# epilogue all appear in the corpus.  It also runs the armed codegen (forward intra-block
# branches off) through the full register-state diff.
#
# ONE DECLARED EXCLUSION.  When a vector raises an exception that leaves an spcflag pending
# (FP/AltiVec unavailable, twi), the interpreter arm returns from execute() after that
# instruction, while the JIT arm's driver re-dispatches the same PC until its 100000-call
# guard (every call bounces at the entry poll and is charged 0) and then hands the rest to
# cpu->execute(), which executes one more instruction before it polls.  The two arms then ran
# DIFFERENT instruction streams, so their counts legitimately differ.  Such a vector is
# EXCLUDED only if (a) the JIT arm's own log says reached_sentinel=0 for it and (b) its two
# REGDUMPs are identical once the ICOUNT field is removed.  Anything else is a FAIL.
#
# THE WITNESS: a pass is only a pass if the field was printed.  The script REFUSES (exit 3)
# unless every per-vector REGDUMP file in both arms carries ICOUNT=, so an unarmed binary
# cannot pass by comparing lines that never had the field.
#
# NOT COVERED: the canonical ijit lane (VM-on only), block chaining (the driver calls one
# block at a time), and the DR/arena ranges (no ROM here).  Those rest on the shared exit
# emitters and on the boot-time NS_ICOUNT_EXACT=verify oracle.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
cd "$SCRIPT_DIR"

log="$(mktemp -t ss-jit-icount.XXXXXX)"
rundir=""
cleanup() { rm -f "$log"; if [ -n "$rundir" ] && [ -z "${NS_ICOUNT_GATE_KEEP:-}" ]; then rm -rf "$rundir"; fi; }
trap cleanup EXIT

status=0
NS_ICOUNT_EXACT=1 NS_HARNESS_MODE=jit NS_HARNESS_BATCH=1 NS_HARNESS_KEEP=1 \
    bash run.sh >"$log" 2>&1 || status=$?

grep -E "HARNESS mode=|METRIC (pass|fail|total|score)=|METRIC quarantine_(total|xfail|xpass)=|QUARANTINE-XPASS" "$log" | sed "s/^/icount-harness: /" || true

rundir="$(sed -n 's/^HARNESS kept run dir: //p' "$log" | tail -1)"
if [ -z "$rundir" ] || [ ! -d "$rundir" ]; then
    echo "ICOUNT-GATE REFUSE: run dir not reported (harness exit=$status)"
    tail -20 "$log"
    exit 3
fi

python3 - "$rundir" "$log" "$status" <<'PY'
import glob, os, re, sys
rundir, log, status = sys.argv[1], sys.argv[2], int(sys.argv[3])
arms = {a: os.path.join(rundir, a) for a in ("batch-interp-out", "batch-jit-out")}
field = re.compile(r" ICOUNT=([0-9]+)$")
for arm, d in arms.items():
    files = glob.glob(os.path.join(d, "*.txt"))
    with_field = [f for f in files if field.search(open(f).read().rstrip("\n"))]
    print(f"METRIC icount_{arm}_files={len(files)} icount_{arm}_with_field={len(with_field)}")
    if not files or len(with_field) != len(files):
        print("ICOUNT-GATE REFUSE: ICOUNT= missing from some REGDUMP files (not armed?)")
        sys.exit(3)
text = open(log, errors="replace").read()
diffs = re.findall(r"^  DIFF for (\S+):$", text, re.M)
m = re.search(r"^METRIC fail=(\d+)$", text, re.M)
fails = int(m.group(1)) if m else -1
# Per-vector reached_sentinel from the JIT arm's batch log (framed by "=== VECTOR n ===").
sentinel = {}
for emu in glob.glob(os.path.join(rundir, "batch-jit-*", "emu.log")):
    cur = None
    for line in open(emu, errors="replace"):
        v = re.match(r"^=== VECTOR (\S+) ===", line)
        if v:
            cur = v.group(1)
            continue
        r = re.search(r"reached_sentinel=(\d)", line)
        if r and cur:
            sentinel[cur] = int(r.group(1))
def strip(path):
    return field.sub("", open(path).read().rstrip("\n"))
excluded, bad = [], []
for name in diffs:
    a = os.path.join(arms["batch-interp-out"], name + ".txt")
    b = os.path.join(arms["batch-jit-out"], name + ".txt")
    ok = (os.path.exists(a) and os.path.exists(b) and strip(a) == strip(b)
          and sentinel.get(name) == 0)
    (excluded if ok else bad).append(name)
print(f"METRIC icount_diffs={len(diffs)} icount_excluded_stream_differs={len(excluded)} "
      f"icount_bad={len(bad)} harness_fail={fails}")
for n in excluded:
    print(f"  EXCLUDED {n}: JIT arm reached_sentinel=0 (arms ran different streams); "
          "registers identical")
for n in bad:
    print(f"  FAIL {n}: count or register difference not explained by the declared exclusion")
if bad or fails != len(diffs) or (status != 0 and not diffs):
    print(f"ICOUNT-GATE FAIL: harness exit={status}")
    sys.exit(1)
print(f"ICOUNT-GATE PASS: interpreter and JIT counts agree on every compared vector "
      f"({len(excluded)} declared exclusions)")
PY
