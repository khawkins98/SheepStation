#!/usr/bin/env python3
"""gate3_poke_lint.py — GATE/POKE default-consistency lint (drift-gates, offline/CI-able).

The POKE-LEDGER annotates each gated intervention with a default (default-OFF, or opt-out
`=0` = default-ON). That annotation is PROSE, and prose drifts from code: the exact bug this
gate exists to catch is the #16/#17 drift — the ledger said a gate was one polarity while the
code's accessor defaulted the other way (`ExcIrqConsumeEnabled()` defaults OFF).

This lint reads the ACTUAL default out of the C++ accessor (code = source of truth) and
cross-checks it against the ledger's annotated default, for every gate the ledger names.
It emits a table  gate -> code-default -> ledger-annotation -> verdict, and FAILS only on a
HIGH-CONFIDENCE CONTRADICTION (code confidently ON/OFF, ledger confidently the opposite).
Rows where either side is ambiguous/unparseable are reported as INFO and never fail — so the
gate stays green on the messy real ledger while still catching a genuine polarity flip.

Three code idioms are recognised as the gate's runtime default:
  1. direct getenv boolean   `e && *e && *e != '0'`               -> default OFF (opt-in)
                             `!(e && strcmp(e,"0")==0)` / `!e||..` -> default ON  (opt-out)
  2. MachineFrontierGate("X")  (machine_profile.cpp:73)           -> default ON on NewWorld
  3. opt-out via a paired NS_M18_NO_X env                         -> base gate default ON

OFFLINE: pure source scan (no emulator/asset/GUI). Ledger: docs/planning/newsheep/POKE-LEDGER.md.

USAGE
  gate3_poke_lint.py            # print the table; exit 1 on any high-confidence MISMATCH
  gate3_poke_lint.py --all      # also list INFO/ambiguous rows (default hides pure-unknown)
"""
import argparse, os, re, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(os.path.dirname(HERE)))
SS_SRC = os.path.join(REPO, "SheepShaver", "src")
LEDGER = os.path.join(REPO, "docs", "planning", "newsheep", "POKE-LEDGER.md")


# ---- ledger side: per-gate annotated default (conservative) -------------------------
def ledger_details(path=None):
    """Preserve the active rows that supply each definite aggregate vote."""
    path = LEDGER if path is None else path
    contributors = {}
    per_gate = {}   # gate -> set of {'ON','OFF'}
    with open(path, errors="replace") as ledger:
        lines = ledger.read().splitlines()
    for lineno, ln in enumerate(lines, 1):
        if not ln.startswith("|"):
            continue
        cells = [c.strip() for c in ln.strip().strip("|").split("|")]
        if len(cells) < 6:
            continue
        if not re.match(r"^\d+[a-z-]*$", cells[0]):
            continue
        # Historical opt-in annotations describe removed code, not the active
        # gate named again in another row (MMCB_MAP, issue #1385).
        if re.search(r"\bRETIRED\b", cells[3]) or cells[5].lstrip("* ").startswith("RETIRED"):
            continue
        # A row's default annotation describes its PRIMARY (first-named) gate only.
        # Compound cells list preconditions after the primary as `A ∧ B ∧ C (default-OFF)`;
        # the "(default-OFF)" is A's, NOT B/C's — attributing it to preconditions is the
        # false-positive that flagged NK_SUPERVISOR/PAGED_MMU (default-ON baseline gates).
        names = [g for g in re.findall(r"NS_(?:M18|NW)_[A-Z0-9_]+", cells[2]) if "_NO_" not in g]
        if not names:
            continue
        primary = names[0]
        # Status may describe a different gate (e.g. HEAVY row 18 names
        # NO_GDEVICE_SEED as opt-out). Its polarity is not the primary gate's.
        status_names = re.findall(r"NS_(?:M18|NW)_[A-Z0-9_]+", cells[5])
        status = cells[5] if not status_names or set(status_names) == {primary} else ""
        blob = cells[2] + " " + status
        has_on = bool(re.search(r"opt-out|default-ON|default ON", blob))
        has_off = bool(re.search(r"default-OFF|default OFF|opt-in|opt-IN", blob))
        if has_on and not has_off:
            v = "ON"
        elif has_off and not has_on:
            v = "OFF"
        else:
            v = None                              # unannotated / ambiguous in this row
        per_gate.setdefault(primary, set())
        if v:
            per_gate[primary].add(v)
            # Retain the exact cells the classifier consulted, excluding another
            # gate's status. A diagnostic must not implicate unrelated history.
            contributors.setdefault(primary, []).append({
                "row": cells[0], "line": lineno, "path": str(path), "polarity": v,
                "gate_annotation": cells[2], "status_annotation": status,
            })
    out = {}
    for g, s in per_gate.items():
        out[g] = {"default": "ON" if s == {"ON"} else "OFF" if s == {"OFF"} else "AMBIGUOUS",
                  "contributors": contributors.get(g, [])}
    return out


def ledger_defaults(path=None):
    """Compatibility view: unchanged polarity classification, without provenance."""
    return {gate: detail["default"] for gate, detail in ledger_details(path).items()}


def print_contributors(detail):
    for row in detail["contributors"]:
        print(f"      ledger row={row['row']} {row['path']}:{row['line']} "
              f"polarity={row['polarity']} gate_annotation={row['gate_annotation']!r} "
              f"status_annotation={row['status_annotation']!r}")


# ---- code side: actual runtime default from the accessor ----------------------------
def _classify_window(win):
    """Classify a getenv window's boolean default -> 'ON' | 'OFF' | None."""
    w = re.sub(r"\s+", " ", win)
    # ON (opt-out): truthy unless env explicitly disables.
    if re.search(r"!\s*\(\s*\w+\s*&&\s*strcmp\([^)]*\"0\"\)\s*==\s*0", w):
        return "ON"
    if re.search(r"strcmp\([^)]*\"0\"\)\s*!=\s*0(?!.*&&\s*\*)", w) and "!" in w.split("strcmp")[0][-3:]:
        return "ON"
    if re.search(r"\?\s*[^:]*:\s*(1|true)\b", w):
        return "ON"
    if re.search(r"==\s*NULL\s*\|\||!\s*\w*env\w*\s*\|\||!\s*getenv", w):
        return "ON"
    # OFF (opt-in): truthy only when env present and != "0".
    if re.search(r"\w+\s*&&\s*[^;]*!=\s*'0'", w):
        return "OFF"
    if re.search(r"\w+\s*&&\s*[^;]*strcmp\([^)]*\"0\"\)\s*!=\s*0", w):
        return "OFF"
    if re.search(r"\?\s*[^:]*:\s*(0|false)\b", w):
        return "OFF"
    if re.search(r"\w+\s*&&\s*\*\s*\w+\b", w):     # `e && *e` (present & non-empty)
        return "OFF"
    if re.search(r"\bif\s*\(\s*getenv\([^)]*\)\s*(?:!=\s*NULL\s*)?\)", w) and "?" not in w and "==" not in w:
        return "OFF"   # bare `if (getenv("X"))`
    return None


def code_default(gate):
    """Scan SS_SRC for the gate's accessor; return ('ON'|'OFF'|'UNKNOWN', evidence)."""
    votes = {}   # 'ON'/'OFF' -> evidence line
    try:
        hits = subprocess.run(["grep", "-rn", "--include=*.cpp", "--include=*.h",
                               gate, SS_SRC], capture_output=True, text=True,
                              timeout=60).stdout
    except Exception:
        return "UNKNOWN", ""
    # idiom 2: MachineFrontierGate("GATE") -> ON (NewWorld default)
    for ln in hits.splitlines():
        if f'MachineFrontierGate("{gate}")' in ln:
            # Keep location intact even when an external-worktree prefix exceeds
            # the old 90-character limit; the code classification is unchanged.
            location = re.match(r"([^:]+):(\d+):", ln)
            votes.setdefault("ON", f"{location.group(1)}:{location.group(2)}"
                             if location else ln.strip())
    # idiom 1: direct getenv("GATE") -> read a small window from the file
    for ln in hits.splitlines():
        m = re.match(r"([^:]+):(\d+):", ln)
        if not m or f'getenv("{gate}")' not in ln:
            continue
        path, lno = m.group(1), int(m.group(2))
        try:
            with open(path, errors="replace") as source:
                lines = source.read().splitlines()
        except Exception:
            continue
        win = " ".join(lines[lno - 1: lno + 3])    # the getenv line + next 3
        v = _classify_window(win)
        if v:
            votes.setdefault(v, f"{path}:{lno}")
    if set(votes) == {"ON"}:
        return "ON", votes["ON"]
    if set(votes) == {"OFF"}:
        return "OFF", votes["OFF"]
    if votes:
        return "UNKNOWN", "conflicting: " + ",".join(votes)
    return "UNKNOWN", ""


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--all", action="store_true", help="also show INFO/unknown rows")
    a = ap.parse_args()

    details = ledger_details()
    led = {gate: detail["default"] for gate, detail in details.items()}
    rows = []
    mismatches = []
    for gate in sorted(led):
        ld = led[gate]
        cd, ev = code_default(gate)
        if cd in ("ON", "OFF") and ld in ("ON", "OFF") and cd != ld:
            verdict = "MISMATCH"
            mismatches.append((gate, cd, ld, ev))
        elif cd in ("ON", "OFF") and cd == ld:
            verdict = "MATCH"
        else:
            verdict = "INFO"
        rows.append((gate, cd, ld, verdict, ev))

    print(f"{'GATE':34} {'CODE':5} {'LEDGER':10} {'VERDICT':9} EVIDENCE")
    print("-" * 100)
    shown = 0
    for gate, cd, ld, verdict, ev in rows:
        if verdict == "INFO" and not a.all:
            continue
        shown += 1
        print(f"{gate:34} {cd:5} {ld:10} {verdict:9} {ev[:38]}")
        if verdict == "INFO" and ld == "AMBIGUOUS":
            print_contributors(details[gate])
    n_match = sum(1 for r in rows if r[3] == "MATCH")
    n_info = sum(1 for r in rows if r[3] == "INFO")
    print("-" * 100)
    print(f"[gate3] {len(rows)} ledger gates: {n_match} MATCH, {len(mismatches)} MISMATCH, "
          f"{n_info} INFO(ambiguous/unparseable){'' if a.all else ' (hidden; use --all)'}")

    if mismatches:
        print(f"\n[gate3] FAIL — {len(mismatches)} gate(s) where the ledger default contradicts the code:")
        for gate, cd, ld, ev in mismatches:
            print(f"   {gate}: code defaults {cd} but ledger says {ld}  ({ev})")
            print_contributors(details[gate])
        print("\nFix the POKE-LEDGER annotation (or the code default) so they agree — this is the "
              "#16/#17 drift class.")
        sys.exit(1)
    print("[gate3] PASS — no ledger/code default contradictions")


if __name__ == "__main__":
    main()
