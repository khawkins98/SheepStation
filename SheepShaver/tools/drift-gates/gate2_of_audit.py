#!/usr/bin/env python3
"""gate2_of_audit.py — OF-CI completeness/faithfulness regression gate (drift-gates).

`tools/qemu_oracle/of-diff.py` (run via `make of-audit`) already reports OF-CI device-tree fidelity vs
the TIER-0 real PowerMac3,1 reference, but it ALWAYS exits 0 — a new HIGH-impact gap or a
new faithfulness mismatch would slip through unnoticed. This gate turns of-diff's HEADLINE
into a pass/fail check against a committed baseline count, so any NEW regression fails CI.

It parses the of-diff HEADLINE line:
    HEADLINE: 46 completeness gaps (0 HIGH-impact), 2 faithfulness mismatches to review.
and fails if either the HIGH-impact completeness count or the faithfulness-mismatch count
EXCEEDS the committed baseline (gate2_baseline.json). Total (LOW/MED) completeness gaps are
reported but not gated — the boot doesn't feel them; only HIGH gaps and value-mismatches are.

OFFLINE + CI-able: of-diff runs against the committed heavy-of-*.sample captures — no
emulator, asset, or GUI needed.

USAGE
  gate2_of_audit.py            # run of-diff, compare to baseline, exit 1 on new HIGH/mismatch
  gate2_of_audit.py --bless    # re-record the baseline from the current of-diff output
"""
import argparse, json, os, re, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
SS_DIR = os.path.dirname(os.path.dirname(HERE))
OF_DIFF = os.path.join(SS_DIR, "tools", "qemu_oracle", "of-diff.py")
BASELINE = os.path.join(HERE, "gate2_baseline.json")


def run_of_diff():
    out = subprocess.run([sys.executable, OF_DIFF], capture_output=True, text=True,
                         cwd=SS_DIR, timeout=60)
    text = out.stdout + out.stderr
    m = re.search(r"HEADLINE:\s*(\d+)\s+completeness gaps\s*\((\d+)\s*HIGH-impact\),\s*"
                  r"(\d+)\s+faithfulness mismatches", text)
    if not m:
        sys.exit("!! could not parse of-diff HEADLINE:\n" + text[-800:])
    return {"completeness_total": int(m.group(1)),
            "completeness_high": int(m.group(2)),
            "faithfulness_review": int(m.group(3))}, text


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bless", action="store_true")
    a = ap.parse_args()

    cur, _ = run_of_diff()
    print(f"[gate2] of-audit: {cur['completeness_total']} completeness gaps "
          f"({cur['completeness_high']} HIGH), {cur['faithfulness_review']} faithfulness "
          f"mismatches to review")

    if a.bless:
        with open(BASELINE, "w") as f:
            json.dump(cur, f, indent=2); f.write("\n")
        print(f"[gate2] blessed baseline: {cur}")
        return

    if not os.path.exists(BASELINE):
        sys.exit(f"!! no baseline at {BASELINE} — run --bless first")
    base = json.load(open(BASELINE))
    fails = []
    if cur["completeness_high"] > base["completeness_high"]:
        fails.append(f"NEW HIGH-impact completeness gap(s): {base['completeness_high']} "
                     f"-> {cur['completeness_high']}")
    if cur["faithfulness_review"] > base["faithfulness_review"]:
        fails.append(f"NEW faithfulness mismatch(es): {base['faithfulness_review']} "
                     f"-> {cur['faithfulness_review']}")
    # An improvement (counts dropped) is worth surfacing so the baseline gets re-blessed.
    if (cur["completeness_high"] < base["completeness_high"] or
            cur["faithfulness_review"] < base["faithfulness_review"]):
        print(f"[gate2] NOTE: counts IMPROVED vs baseline {base} — re-bless to lock the gain: "
              "gate2_of_audit.py --bless")
    if fails:
        print(f"\n[gate2] FAIL — OF-CI regressed vs baseline {base}:")
        for f in fails:
            print("   " + f)
        print("\nRun `make of-audit` for the full ranked report.")
        sys.exit(1)
    print(f"[gate2] PASS — no new HIGH gaps or faithfulness mismatches (baseline {base})")


if __name__ == "__main__":
    main()
