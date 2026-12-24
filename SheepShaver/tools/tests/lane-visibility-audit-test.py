#!/usr/bin/env python3
"""lane-visibility-audit-test.py -- mutation tests for lane-visibility-audit.py.

A guard that has never been shown to FAIL is not a guard.  This harness
reintroduces known-historical (and adjacent) errors into copies of the source
and the manifest, runs the audit against the copies, and asserts the outcome.

THREE OUTCOMES, NEVER TWO
-------------------------
A mutation that merely breaks the script is NOT a caught error, so the harness
classifies every run into one of four buckets and each case declares which it
expects:

  KILLED      exit 1, a DRIFT *or* RATCHET FAIL line,      -- the guard bit
              no traceback
  SURVIVED    exit 0                                       -- the guard MISSED it
  STRUCTURAL  exit 2, "STRUCTURAL FAILURE"                 -- the model refused to
                                                              audit; loud, honest,
                                                              but NOT a detection
                                                              of the seeded error
  BROKEN      traceback / any other exit                   -- the tool crashed;
                                                              always a test failure

An EXPECT_SURVIVE case is a DOCUMENTED LIMIT, not a pass mark: it records a
mutation the audit deliberately does not catch, so the limit stays visible.

WHY "KILLED" HAS TWO SHAPES (#1326).  lane-visibility-audit.py has two
independent verdicts and `main` returns 1 for either: DECLARATION DRIFT (a
declaration that no longer matches the derived source) and the BACKLOG RATCHET
added by #1315 (a `unreviewed` / `domain_deferred` bucket that grew).  This
classifier originally recognised only the DRIFT shape, so a mutation the audit
caught *via the ratchet* fell through to the catch-all and was reported BROKEN
-- the tool crashed.  It had not crashed; it had bitten.  Conflating "the guard
failed the run" with "the guard blew up" is the exact confusion the four-bucket
split exists to prevent, so the ratchet shape is named here explicitly rather
than absorbed by a looser predicate.

Run:  python3 SheepShaver/tools/lane-visibility-audit-test.py
"""

import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
AUDIT = os.path.join(HERE, "diagnostics/lane-visibility-audit.py")
SRC = os.path.normpath(os.path.join(
    HERE, "..", "src", "kpx_cpu", "src", "cpu", "ppc", "ppc-cpu.cpp"))
MANIFEST = os.path.join(HERE, "diagnostics/lane-visibility.json")

KILLED, SURVIVED, STRUCTURAL, BROKEN = "KILLED", "SURVIVED", "STRUCTURAL", "BROKEN"


def run_audit(src, manifest):
    p = subprocess.run([sys.executable, AUDIT, "--source", src,
                        "--manifest", manifest],
                       capture_output=True, text=True, timeout=120)
    out = p.stdout + p.stderr
    if "Traceback (most recent call last)" in out:
        return BROKEN, out
    if p.returncode == 2 and "STRUCTURAL FAILURE" in out:
        return STRUCTURAL, out
    # Either verdict is a bite. See "WHY KILLED HAS TWO SHAPES" above: the
    # ratchet failure carries no DRIFT line, and matching only DRIFT reported
    # a real detection as a crash.
    if p.returncode == 1 and ("DRIFT" in out or "RATCHET FAIL" in out):
        return KILLED, out
    if p.returncode == 0:
        return SURVIVED, out
    return BROKEN, "exit=%d\n%s" % (p.returncode, out)


# --------------------------------------------------------------------------
# mutations: each takes (src_text, manifest_dict) and returns them mutated
# --------------------------------------------------------------------------

def m_none(src, man):
    return src, man


def m_mishost_systraj(src, man):
    """THE HISTORICAL BUG (fixed by cedfb642f): ns_systraj_record declared as
    hosted by probe68k_state and inside the observers bank.  Both wrong."""
    d = man["instruments"]["ns_systraj_record"]
    d["hosted_by"] = ["probe68k_state"]
    d["block_observers_gated"] = True
    d["sites"] = [{"lane": "legacy-jit", "via": ["probe68k_state"], "gated": True}]
    return src, man


def m_mishost_systraj_name_only(src, man):
    """The same lie told ONLY in hosted_by, with correct per-site records.
    v1 had no other field to disagree with, so this is the minimal form."""
    man["instruments"]["ns_systraj_record"]["hosted_by"] = ["probe68k_state"]
    return src, man


def m_delete_r24stream(src, man):
    """THE OTHER HISTORICAL BUG: r24stream_emit entirely undeclared.  v1's
    name-prefix discovery predicate could not see it."""
    del man["instruments"]["r24stream_emit"]
    return src, man


def m_delete_r24stream_but_park(src, man):
    """Same deletion, but triaged into the acknowledged backlog.  This is a
    move under the pre-#1315 model (it downgraded the row to 'not lane-audited'
    and the honesty came from the backlog being counted out loud).  The #1315
    backlog ratchet closed that: `unreviewed` may shrink but never grow, so the
    park is now caught as RATCHET FAIL rather than silently tolerated."""
    del man["instruments"]["r24stream_emit"]
    man["unreviewed"] = sorted(set(man["unreviewed"]) | {"r24stream_emit"})
    return src, man


def m_flip_gating(src, man):
    man["instruments"]["r24ring_record"]["block_observers_gated"] = False
    man["instruments"]["r24ring_record"]["sites"] = [
        {"lane": "legacy-jit", "via": [], "gated": False}]
    return src, man


def m_flip_gating_field_only(src, man):
    """Flip ONLY the aggregate boolean, leaving the per-site records correct.
    The per-site check passes, so this exercises the separate gating check --
    without it the gating assertion would be dead code hidden behind `sites`."""
    man["instruments"]["r24ring_record"]["block_observers_gated"] = False
    return src, man


def m_drop_a_site(src, man):
    """Claim r24stream_emit has only its blind legacy-JIT site -- i.e. hide the
    one path that survives the VM publish."""
    man["instruments"]["r24stream_emit"]["sites"] = [
        {"lane": "legacy-jit", "via": ["r24ring_record"], "gated": True}]
    return src, man


def m_bogus_lane_condition(src, man):
    man["instruments"]["reach_latch_record"]["lane_conditions"]["interp"] = \
        "some_guard_that_moved"
    return src, man


def m_false_unverified(src, man):
    """Claim a fully-derived row is unverifiable.  Overclaiming in either
    direction corrupts the headline count, so both directions must fail."""
    man["instruments"]["a7trace_record"]["unverified"] = "pretend we cannot see this"
    return src, man


def m_stale_opt_out(src, man):
    man["not_instruments"]["zz_symbol_that_does_not_exist"] = (
        "a plausible-looking reason for a symbol that is not in the source")
    return src, man


def m_stale_backlog(src, man):
    man["unreviewed"] = sorted(set(man["unreviewed"]) |
                               {"zz_backlog_symbol_that_does_not_exist"})
    return src, man


def m_new_undeclared_instrument(src, man):
    """A brand-new void observer wired into the interp lane and declared
    nowhere -- the r24stream_emit CLASS, not the individual symbol."""
    src = src.replace(
        "void powerpc_cpu::execute(uint32 entry)",
        "static void zz_new_observer(uint32_t v) { fprintf(stderr, "
        "\"[ZZNEW] %u\\n\", v); }\n\nvoid powerpc_cpu::execute(uint32 entry)", 1)
    src = re.sub(r"^(\s*do_interpret:)", r"\1\n\tzz_new_observer(0);",
                 src, count=1, flags=re.M)
    return src, man


def m_move_site_into_bank(src, man):
    """Wrap r24stream_emit's surviving interp-lane call in the observers bank.
    The declaration still says that site is ungated; the audit must notice the
    instrument just went blind post-publish."""
    call = "r24stream_emit((uint32)gpr(24), (uint32)gpr(27), (uint32)pc());"
    assert src.count(call) == 1, "anchor for m_move_site_into_bank drifted"
    return src.replace(
        call, "if (ns_m18_block_observers_armed()) { %s }" % call), man


def m_rename_observer_guard(src, man):
    """Refactor the gate out from under the tool.  Expected STRUCTURAL: the
    audit must refuse to report, not quietly decide nothing is gated."""
    return src.replace("ns_m18_block_observers_armed",
                       "ns_m18_block_watchers_armed"), man


def m_remove_lane_anchor(src, man):
    return re.sub(r"^\s*do_interpret:", "  do_interpret_renamed:", src,
                  count=1, flags=re.M), man


def m_unbalanced_brace(src, man):
    return src.replace("void powerpc_cpu::execute(uint32 entry)\n{",
                       "void powerpc_cpu::execute(uint32 entry)\n{ {", 1), man


# ---- DOMAIN mutations (schema 3) -----------------------------------------
# Traps 2/5/7 of the #1151 set are DOMAIN errors, which no runtime liveness
# witness can catch.  These cases prove the declaration is actually checked.

def m_domain_wrong_granularity(src, man):
    """THE NS_PROBE_PC TRAP, told as a declaration: an instrument whose only
    sites are JIT block-entry banks claims it counts instruction executions.
    NS_PROBE_PC read 0 on an address whose enclosing function returned 62,813
    times, because a dispatched block entry is not an execution."""
    man["instruments"]["probe68k_check"]["domain"]["granularity"] = \
        ["interpreted-instruction"]
    return src, man


def m_domain_unarmable_gate(src, man):
    """THE MachineFrontierGate TRAP: a declared gate nothing reads.  The real
    gate is NS_M18_PROGRESS_HWM; NS_PROGRESS_HWM is the plausible near-miss."""
    man["instruments"]["ns_progress_hwm_record"]["domain"]["arming"]["env"] = \
        ["NS_PROGRESS_HWM"]
    return src, man


def m_domain_gate_only_in_a_comment(src, man):
    """A gate that exists only as prose.  strip_comments() is the whole point:
    a name mentioned in a comment is not a name anything reads."""
    src = src.replace('getenv("NS_M18_REACH")', 'getenv("NS_M18_REACH_RENAMED")', 1)
    return src, man


def m_domain_missing_block(src, man):
    """Drop a domain without deferring it.  Silence must not be a pass."""
    del man["instruments"]["fw_record"]["domain"]
    return src, man


def m_domain_deferred_legitimately(src, man):
    """Drop a domain AND name it in the deferral backlog.  A legitimate
    downgrade under the pre-#1315 model -- the row lost its domain claim and
    the deferral count said so out loud.  The #1315 backlog ratchet closed
    that escape: `domain_deferred` may shrink but never grow, so this is now
    caught as RATCHET FAIL."""
    del man["instruments"]["fw_record"]["domain"]
    man["domain_deferred"] = sorted(set(man.get("domain_deferred", [])) |
                                    {"fw_record"})
    return src, man


def m_domain_stale_deferral(src, man):
    man["domain_deferred"] = sorted(set(man.get("domain_deferred", [])) |
                                    {"zz_not_an_instrument"})
    return src, man


def m_domain_empty_prose(src, man):
    """A domain whose prose fields are empty reads as a complete declaration in
    a diff.  It must not."""
    man["instruments"]["fw_record"]["domain"]["arming"]["precondition"] = "n/a"
    return src, man


def m_domain_site_moves_lane(src, man):
    """Move a site into another lane WITHOUT touching the manifest: the derived
    granularity changes under a declaration that no longer matches.  This is the
    real-world shape -- code moves, the doc does not."""
    call = "r24stream_emit((uint32)gpr(24), (uint32)gpr(27), (uint32)pc());"
    assert src.count(call) == 1, "anchor for m_domain_site_moves_lane drifted"
    return src.replace(call, ""), man


def m_relocated_entry_remove_cached(src, man):
    """Remove the #1523 cached-interpreter call from the real dispatcher."""
    call = """ns_chrp_relocated_entry_observe((uint32_t)bi->pc,
				        (uint32_t)gpr(4), (uint32_t)gpr(9),
				        NS_CHRP_RELOCATED_CACHED_INTERPRETER);"""
    assert src.count(call) == 1, "#1523 cached dispatcher anchor drifted"
    return src.replace(call, ""), man


CASES = [
    # (name, mutation, expected outcome, substring that must appear when KILLED)
    ("control-no-mutation", m_none, SURVIVED, None),
    ("HISTORICAL(domain): block-entry instrument claims instruction granularity",
     m_domain_wrong_granularity, KILLED, "granularity"),
    ("HISTORICAL(domain): declared gate nothing reads (unarmable)",
     m_domain_unarmable_gate, KILLED, "UNARMABLE"),
    ("domain: gate renamed in source, still declared",
     m_domain_gate_only_in_a_comment, KILLED, "NS_M18_REACH"),
    ("domain: block dropped with no deferral", m_domain_missing_block, KILLED,
     "domain_deferred"),
    # WAS a documented LIMIT (expected SURVIVED) until #1315 added the backlog
    # ratchet. Parking a symbol in a shrink-only bucket now grows that bucket,
    # and the audit fails on the growth -- so the escape hatch these two cases
    # recorded is closed. They are kept (not deleted) because they are the only
    # coverage the ratchet has: without them, deleting the ratchet would not
    # turn any mutation case red.
    ("CLOSED-LIMIT(domain): dropped block, explicitly deferred",
     m_domain_deferred_legitimately, KILLED, "RATCHET FAIL domain_deferred"),
    ("domain: stale deferral entry", m_domain_stale_deferral, KILLED, "stale"),
    ("domain: precondition prose too short to say anything",
     m_domain_empty_prose, KILLED, "precondition"),
    ("domain: a site moves lane and the declaration does not",
     m_domain_site_moves_lane, KILLED, "sites"),
    ("#1523: cached relocated-entry dispatch call removed",
     m_relocated_entry_remove_cached, KILLED, "ns_chrp_relocated_entry_observe"),
    ("HISTORICAL: ns_systraj_record mis-hosted to probe68k_state",
     m_mishost_systraj, KILLED, "probe68k_check"),
    ("HISTORICAL(minimal): wrong hosted_by name only",
     m_mishost_systraj_name_only, KILLED, "hosted_by"),
    ("HISTORICAL: r24stream_emit declaration deleted",
     m_delete_r24stream, KILLED, "r24stream_emit"),
    ("CLOSED-LIMIT: deleted r24stream_emit parked in unreviewed",
     m_delete_r24stream_but_park, KILLED, "RATCHET FAIL unreviewed"),
    ("gating flipped in sites + aggregate", m_flip_gating, KILLED, "GATED"),
    ("gating flipped in the aggregate only", m_flip_gating_field_only, KILLED,
     "block_observers_gated"),
    ("surviving site hidden", m_drop_a_site, KILLED, "sites"),
    ("lane_condition renamed away", m_bogus_lane_condition, KILLED,
     "precondition"),
    ("false 'unverified' claim", m_false_unverified, KILLED, "unverified"),
    ("stale not_instruments entry", m_stale_opt_out, KILLED, "stale opt-out"),
    ("stale unreviewed entry", m_stale_backlog, KILLED, "no longer matches"),
    ("SOURCE: new undeclared void observer in interp lane",
     m_new_undeclared_instrument, KILLED, "zz_new_observer"),
    ("SOURCE: surviving site moved into the observers bank",
     m_move_site_into_bank, KILLED, "r24stream_emit"),
    ("SOURCE: observers guard renamed", m_rename_observer_guard, STRUCTURAL, None),
    ("SOURCE: lane anchor removed", m_remove_lane_anchor, STRUCTURAL, None),
    ("SOURCE: unbalanced brace", m_unbalanced_brace, STRUCTURAL, None),
]


def main():
    with open(SRC, errors="replace") as fh:
        base_src = fh.read()
    obs_src_path = os.path.join(os.path.dirname(SRC), "ppc-cpu-observers.cpp")
    with open(obs_src_path, errors="replace") as fh:
        base_obs = fh.read()
    with open(MANIFEST) as fh:
        base_man = fh.read()
    tmp = tempfile.mkdtemp(prefix="lane-vis-mut-")
    failures = []
    print("mutation harness: %d cases against %s" % (len(CASES),
                                                     os.path.basename(SRC)))
    try:
        for name, fn, expect, needle in CASES:
            src, man = fn(base_src, json.loads(base_man))
            obs = base_obs
            if fn is m_domain_gate_only_in_a_comment and 'getenv("NS_M18_REACH")' not in base_src:
                obs = obs.replace('getenv("NS_M18_REACH")', 'getenv("NS_M18_REACH_RENAMED")', 1)
            sp = os.path.join(tmp, "ppc-cpu.cpp")
            op = os.path.join(tmp, "ppc-cpu-observers.cpp")
            mp = os.path.join(tmp, "manifest.json")
            with open(sp, "w") as fh:
                fh.write(src)
            with open(op, "w") as fh:
                fh.write(obs)
            with open(mp, "w") as fh:
                json.dump(man, fh)
            got, out = run_audit(sp, mp)
            ok = (got == expect)
            if ok and expect == KILLED and needle and needle not in out:
                ok = False
                got = "%s(but message never mentions %r)" % (KILLED, needle)
            print("  %-8s %s %s" % (got, "OK  " if ok else "FAIL", name))
            if not ok:
                failures.append((name, expect, got, out[-1200:]))
    finally:
        shutil.rmtree(tmp, ignore_errors=True)

    if failures:
        print("\n%d MUTATION TEST FAILURE(S)" % len(failures))
        for name, expect, got, out in failures:
            print("\n--- %s\n    expected %s, got %s\n%s" % (name, expect, got, out))
        return 1
    print("all %d mutation cases behaved as declared" % len(CASES))
    return 0


if __name__ == "__main__":
    sys.exit(main())
