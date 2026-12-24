#!/usr/bin/env python3
# ss-converge.py -- closed-loop hypothesis driver for Operation NewSheep HEAVY boots.
#
# The automated form of INTERVENTION-OVER-INFERENCE (cf. DoVer, arXiv 2512.06749):
# take a small hypothesis space of gate-sets, RUN them (via fleet-boot.py), RANK by
# furthest-reached, then SHRINK the winner to its minimal launch delta
# (via fleet-boot.py --ddmin), and emit a converged agent-first --json verdict: the
# minimal delta that advances furthest + the measured terminal signature and policy.
#
# It ORCHESTRATES fleet-boot.py -- it does NOT reimplement the boot/score/rank/ddmin
# machinery. Every number in the verdict comes from fleet-boot's measured output
# (boot-progress.sh rung + grep'd terminal/segv/park signals), never inference.
#
# READ-ONLY w.r.t. the guest: it only forwards existing gate env vars to fleet-boot,
# which forwards them to ss-slot-boot.sh. No NS_SEED_MEM, no stack-cell seeds, never
# global-pkill, never touches ~/.sheepshaver_prefs.
#
# Usage:
#   ss-converge.py [--matrix FILE] [--target-rung R | --target-terminal PC]
#                  [--no-ddmin] [--max-boots N] [--timeout N] [--max-slots N]
#                  [--binary PATH] [--json] [--json-out FILE] [--reap-when-done] [-v]
#
#   --matrix FILE     Hypothesis space: {"configs":[{label,env},...]} (same shape as
#                     fleet-boot). Omit for the built-in #165 A/B (8-gate +/- finalize).
#   --target-rung R   ddmin target predicate 'reaches rung >= R'. Default: the WINNER's
#                     own achieved rung (shrink to the minimal set that still gets there).
#   --target-terminal PC   Alternative ddmin target: terminal PC contains this hex.
#   --no-ddmin        Rank only; skip the minimize step (cheap: just the matrix boots).
#   --max-boots N     ddmin boot budget (default 10). Each boot ~= --timeout seconds.
#   (other flags forwarded to fleet-boot verbatim)
#
# Exit: 0 on a scored verdict; 1 on setup/orchestration error.
#
# See README-fleet-boot.md and DEBUG-TOOLING-LEVELS.md "Cheap secondaries".

import argparse
import json
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
FLEET = os.path.join(HERE, "diagnostics/fleet-boot.py")

HEAVY_8GATE = ("NS_M18_TRAMPOLINE=1 NS_M18_NK_SUPERVISOR=1 NS_M18_PAGED_MMU=1 "
               "NS_M18_LIVE_KDP=1 NS_NW_PIC=1 NS_NW_HOST_IRQ=1 "
               "NS_NW_IRQ_CONSUME=1 NS_M18_HEAVY_68K=1")

# Built-in #165 hypothesis space: HEAVY 8-gate park baseline vs +NRLIB_PEF_FINALIZE.
DEFAULT_MATRIX = {
    "configs": [
        {"label": "heavy-8gate-baseline", "env": HEAVY_8GATE},
        {"label": "heavy-8gate+nrlib-pef-finalize",
         "env": HEAVY_8GATE + " NS_M18_NRLIB_PEF_FINALIZE=1"},
    ]
}


def run_fleet(args, capture_json=True):
    """Shell out to fleet-boot.py. Returns (parsed_json_or_None, returncode). The
    human table goes to fleet-boot's stderr (streamed through to ours); --json puts
    the machine verdict on its stdout, which we capture and parse."""
    cmd = [sys.executable, FLEET] + args
    proc = subprocess.run(cmd, capture_output=True, text=True)
    sys.stderr.write(proc.stderr)
    if not capture_json:
        return None, proc.returncode
    out = proc.stdout.strip()
    if not out:
        return None, proc.returncode
    try:
        return json.loads(out), proc.returncode
    except json.JSONDecodeError:
        # fleet may have printed a plan or diagnostic; surface the raw tail.
        sys.stderr.write("ss-converge: fleet-boot stdout was not JSON:\n" + out[-400:] + "\n")
        return None, proc.returncode


def forward_flags(opts):
    """Flags common to both fleet-boot invocations."""
    fwd = ["--timeout", str(opts.timeout), "--max-slots", str(opts.max_slots)]
    if opts.binary:
        fwd += ["--binary", opts.binary]
    if opts.slot_boot:
        fwd += ["--slot-boot", opts.slot_boot]
    if opts.verbose:
        fwd += ["-v"]
    return fwd


def main():
    ap = argparse.ArgumentParser(
        description="Closed-loop hypothesis driver: run -> rank -> ddmin-shrink -> converge.")
    ap.add_argument("--matrix")
    ap.add_argument("--target-rung", type=int)
    ap.add_argument("--target-terminal")
    ap.add_argument("--target-signature",
                    help="Same-reason terminal_kind the minimal subset must reproduce "
                         "(default: the winner's own measured terminal signature).")
    ap.add_argument("--no-ddmin", action="store_true")
    # Budget is a SAFETY cap only -- rounds boot in parallel, so a real 8-gate converge
    # is cheap. Default high enough to converge the #165 case; cap flags best-effort.
    ap.add_argument("--max-boots", type=int, default=64)
    ap.add_argument("--timeout", type=int, default=45)
    ap.add_argument("--max-slots", type=int, default=3)
    ap.add_argument("--binary")
    ap.add_argument("--slot-boot")
    ap.add_argument("--json", action="store_true")
    ap.add_argument("--json-out")
    ap.add_argument("--reap-when-done", action="store_true")
    ap.add_argument("-v", "--verbose", action="store_true")
    opts = ap.parse_args()

    if not os.path.exists(FLEET):
        sys.exit(f"ss-converge: fleet-boot.py not found at {FLEET}")

    # Load / materialize the hypothesis space.
    if opts.matrix:
        with open(opts.matrix) as f:
            matrix = json.load(f)
        matrix_path = opts.matrix
        tmp_matrix = None
    else:
        matrix = DEFAULT_MATRIX
        tmp_matrix = tempfile.NamedTemporaryFile("w", suffix=".json", delete=False)
        json.dump(matrix, tmp_matrix)
        tmp_matrix.close()
        matrix_path = tmp_matrix.name

    # ---- Step 1: RUN + RANK the hypothesis space -------------------------------
    print(f"ss-converge: ranking {len(matrix['configs'])} hypothesis config(s)...",
          file=sys.stderr)
    verdict, rc = run_fleet(["--matrix", matrix_path, "--json"] + forward_flags(opts))
    if verdict is None:
        if tmp_matrix:
            os.unlink(matrix_path)
        sys.exit("ss-converge: fleet-boot ranking produced no verdict (setup error?)")

    scored = [c for c in verdict["configs"]
              if c.get("ok") and c.get("config_verified")]
    if not scored:
        if tmp_matrix:
            os.unlink(matrix_path)
        sys.exit("ss-converge: no config scored (all boots failed to acquire a slot?)")

    winner = scored[0]  # fleet-boot ranks furthest-reached first
    # Truth-protocol summary: rung + ACTUAL terminal signature, crash flagged distinctly.
    crashed = bool(winner.get("segv"))
    win_summary = (f"L{winner['rung']} / {winner['terminal_kind']}"
                   + (" (FURTHEST but CRASHED past the park)" if crashed else ""))
    print(f"ss-converge: winner = '{winner['label']}' -> {win_summary}", file=sys.stderr)

    out = {
        "mode": "converge",
        "hypothesis_space": [c["label"] for c in matrix["configs"]],
        "initial_ranking": [
            {"label": c["label"], "rung": c.get("rung"),
             "terminal_kind": c.get("terminal_kind"), "segv": c.get("segv"),
             "program_max": c.get("program_max"), "ok": c.get("ok"),
             "config_verified": c.get("config_verified"),
             "resolved_policy": c.get("resolved_policy")}
            for c in verdict["configs"]],
        "winner": winner["label"],
        "winner_env": winner["env"],
        "winner_rung": winner["rung"],
        "winner_terminal": winner["terminal_kind"],
        "winner_crashed": crashed,
        "winner_config_fp": winner.get("config_fp"),
        "winner_resolved_policy": winner.get("resolved_policy"),
        "minimal_gate_set": None,
        "minimal_env": None,
        "ddmin_boots": 0,
        "ddmin_note": "skipped (--no-ddmin)" if opts.no_ddmin else None,
    }

    # ---- Step 2: SHRINK the winner to the minimal jointly-sufficient set -------
    if not opts.no_ddmin:
        target_rung = opts.target_rung if opts.target_rung is not None else winner["rung"]
        # Feed the winner's gate-set as the FIRST config -> fleet-boot ddmin minimizes it.
        wm = tempfile.NamedTemporaryFile("w", suffix=".json", delete=False)
        json.dump({"configs": [{"label": winner["label"], "env": winner["env"]}]}, wm)
        wm.close()
        dd_args = ["--matrix", wm.name, "--ddmin", "--max-boots", str(opts.max_boots),
                   "--json"] + forward_flags(opts)
        # Same-reason key: pin the winner's measured terminal signature so a minimized
        # delta must reproduce the winner's ACTUAL terminal (e.g. the L4-SEGV), not
        # merely its rung number. fleet-boot also requires and reports each emulator-
        # produced resolved CONFIG-FP; deleting a NewWorld-default token does not mean
        # its selector is off.
        same_reason = opts.target_signature or winner.get("terminal_kind")
        dd_args += ["--target-rung", str(target_rung)]
        if opts.target_terminal:
            dd_args += ["--target-terminal", opts.target_terminal]
        if same_reason:
            dd_args += ["--target-signature", same_reason]
        print(f"ss-converge: minimizing winner toward rung>={target_rung} "
              f"same-reason='{same_reason}' (budget {opts.max_boots} boots, parallel)...",
              file=sys.stderr)
        dd, _ = run_fleet(dd_args)
        os.unlink(wm.name)
        if dd and dd.get("mode") == "ddmin":
            out["minimal_gate_set"] = dd["minimal_gate_set"]
            out["minimal_env"] = dd["minimal_env"]
            out["dropped_gates"] = dd["dropped_gates"]
            out["ddmin_boots"] = dd["boots_used"]
            out["ddmin_note"] = dd["note"]
            out["ddmin_converged"] = dd.get("converged", False)
            out["reference_signature"] = dd.get("reference_signature")
            out["base_env"] = dd.get("base_env")
            out["minimal_is_delta_over_base"] = dd.get("minimal_is_delta_over_base")
            out["candidate_semantics"] = dd.get("candidate_semantics")
            out["reference_resolved_policy"] = dd.get("reference_resolved_policy")
            out["minimal_resolved_policy"] = dd.get("minimal_resolved_policy")
        else:
            out["ddmin_note"] = "ddmin produced no verdict"
            out["ddmin_converged"] = False

    # ---- Converged verdict -----------------------------------------------------
    minimal = out["minimal_gate_set"]
    if minimal is not None:
        converged = out.get("ddmin_converged", False)
        # Truth protocol: only a CONVERGED (budget not exhausted) ddmin may claim a
        # minimal jointly-sufficient set. A budget-limited run is best-effort only.
        if converged:
            set_label = (f"minimal jointly-sufficient gate set (DELTA over slot base) "
                         f"= {len(minimal)} gate(s)")
        else:
            set_label = (f"UNVERIFIED best-effort (budget-limited) set = {len(minimal)} "
                         f"gate(s) -- NOT a proven minimal set (raise --max-boots)")
        base = out.get("base_env")
        base_note = (f" [same-reason='{out['winner_terminal']}'; over slot base "
                     f"'{base}']") if base else ""
        out["verdict_text"] = (
            f"Furthest-reaching hypothesis '{out['winner']}' reaches L{out['winner_rung']} "
            f"({out['winner_terminal']}"
            + (", crash past park" if crashed else "")
            + f"); {set_label}: "
            + (" ".join(minimal) or "(empty)")
            + base_note)
    else:
        out["verdict_text"] = (
            f"Furthest-reaching hypothesis '{out['winner']}' reaches L{out['winner_rung']} "
            f"({out['winner_terminal']}"
            + (", crash past park" if crashed else "") + "); ddmin skipped.")

    print("\nCONVERGED VERDICT:\n  " + out["verdict_text"], file=sys.stderr)

    if opts.json:
        print(json.dumps(out, indent=2))
    if opts.json_out:
        with open(opts.json_out, "w") as f:
            json.dump(out, f, indent=2)
        print(f"ss-converge: JSON verdict -> {opts.json_out}", file=sys.stderr)

    if opts.reap_when_done:
        reap = os.path.join(HERE, "core/ss-reap.sh")
        if os.path.exists(reap):
            subprocess.run([reap], check=False)

    if tmp_matrix:
        os.unlink(matrix_path)
    return 0


if __name__ == "__main__":
    sys.exit(main())
