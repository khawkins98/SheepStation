#!/usr/bin/env python3
"""instrument-guard-mutation.py -- mutation tests for ns_instrument_guard.h.

A guard that has never been shown to FAIL is not a guard.  This harness
reintroduces defects into COPIES of the header and its unit test, rebuilds from
scratch, and asserts the outcome of each.

FOUR OUTCOMES, NEVER TWO
------------------------
  NOCOMPILE   the compiler rejected it                -- for the STRUCTURAL
                                                         properties (a bare count
                                                         must be unprintable),
                                                         this is the intended kill
  KILLED      built, and the unit test failed         -- the guard's own tests bit
  SURVIVED    built, and the unit test passed         -- the guard MISSED it
  BROKEN      the harness itself failed               -- always a test failure

An EXPECT_SURVIVE case is a DOCUMENTED LIMIT, not a pass mark: it records a
defect this guard deliberately cannot catch, so the limit stays visible.

FORCED REBUILD.  Every case compiles into a fresh temp directory with no
pre-existing object or binary.  A mutation harness that does not force a rebuild
reports stale-binary noise that looks exactly like a test gap; that cost a lane
two passes on 2026-09-02.  The harness asserts the binary is absent before each
build and present after, so a silently-skipped build is BROKEN, never SURVIVED.

Run:  python3 SheepShaver/tools/instrument-guard-mutation.py
"""

import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
HEADER = os.path.normpath(os.path.join(HERE, "..", "src", "include",
                                       "ns_instrument_guard.h"))
TEST = os.path.normpath(os.path.join(HERE, "..", "src", "machine", "tests",
                                     "test_ns_instrument_guard.cpp"))
SHARED_INC = os.path.normpath(os.path.join(HERE, "..", "src", "include"))

NOCOMPILE, KILLED, SURVIVED, BROKEN = "NOCOMPILE", "KILLED", "SURVIVED", "BROKEN"

CXX = os.environ.get("CXX", "clang++")
CXXFLAGS = ["-std=c++11", "-Wall", "-g"]


def build_and_run(header_text, test_text):
    d = tempfile.mkdtemp(prefix="ns_iguard_mut_")
    try:
        with open(os.path.join(d, "ns_instrument_guard.h"), "w") as fh:
            fh.write(header_text)
        src = os.path.join(d, "t.cpp")
        with open(src, "w") as fh:
            fh.write(test_text)
        binary = os.path.join(d, "t")
        if os.path.exists(binary):
            return BROKEN, "a binary existed before the build -- not a clean rebuild"
        cmd = [CXX] + CXXFLAGS + ["-I" + d, "-I" + SHARED_INC,
                                  "-DMACHINE_PROFILE_STANDALONE_TEST",
                                  "-include", "cstdint", "-include", "cstring",
                                  "-include", "cstdlib", "-include", "cstdio",
                                  "-include", "cassert",
                                  "-o", binary, src]
        # Bounds (#3585, the #3541 failure shape): a fresh unsigned binary held at macOS
        # _dyld_start, or a stuck compiler, must end this CI driver instead of hanging it. A
        # timeout is the harness failing, so it is BROKEN (always a test failure), never a
        # KILLED that a hang could fake. subprocess.run kills and reaps only its direct child.
        try:
            cp = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
        except subprocess.TimeoutExpired:
            return BROKEN, "compiler exceeded 120 s"
        if cp.returncode != 0:
            if os.path.exists(binary):
                return BROKEN, "compiler failed but produced a binary"
            return NOCOMPILE, cp.stderr[-2000:]
        if not os.path.exists(binary):
            return BROKEN, "compiler succeeded but produced no binary"
        try:
            rp = subprocess.run([binary], capture_output=True, text=True, timeout=30)
        except subprocess.TimeoutExpired:
            return BROKEN, "test binary exceeded 30 s"
        if rp.returncode == 0:
            return SURVIVED, rp.stdout[-2000:]
        return KILLED, (rp.stdout + rp.stderr)[-2000:]
    finally:
        shutil.rmtree(d, ignore_errors=True)


# --------------------------------------------------------------------------
# mutations: (header, test) -> (header, test)
# --------------------------------------------------------------------------

def m_none(h, t):
    return h, t


def _sub(text, old, new, what):
    if text.count(old) != 1:
        raise AssertionError("anchor drifted for %s: %d matches" %
                             (what, text.count(old)))
    return text.replace(old, new, 1)


# ---- STRUCTURAL: the bare count must be unprintable ----------------------

def m_probe_hits_accessor(h, t):
    """Try to print the count directly.  THE property: `Measure` exposes no
    integer accessor for its count, so this must not compile.  If it ever does,
    the 'you cannot emit a bare count without a witness' claim is false."""
    t = _sub(t, "int main(void)\n{",
             "static void zz_probe(void) {\n"
             "    Measure m(\"X\", \"u\", \"w\");\n"
             "    printf(\"%llu\\n\", (unsigned long long)m.hits());\n"
             "}\n\nint main(void)\n{\n    zz_probe();",
             "hits accessor probe")
    return h, t


def m_probe_implicit_conversion(h, t):
    """The other way to launder a count out: an implicit conversion."""
    t = _sub(t, "int main(void)\n{",
             "static void zz_probe2(void) {\n"
             "    Measure m(\"X\", \"u\", \"w\");\n"
             "    unsigned long long n = m;\n"
             "    printf(\"%llu\\n\", n);\n"
             "}\n\nint main(void)\n{\n    zz_probe2();",
             "implicit conversion probe")
    return h, t


def m_probe_control_fires_is_not_the_count(h, t):
    """Control DOES publish its own fire count (a liveness quantity is
    self-proving, so that is deliberate).  This probe pins that it is the
    CONTROL's count, not the instrument's measured count -- i.e. the surface
    exists and compiles, which is why this case expects SURVIVED."""
    t = _sub(t, "int main(void)\n{",
             "static void zz_probe3(void) {\n"
             "    Control c(\"X\", \"w\");\n"
             "    (void)c.fires();\n"
             "}\n\nint main(void)\n{\n    zz_probe3();",
             "control fires probe")
    return h, t


# ---- BEHAVIOURAL defects ------------------------------------------------

def m_measure_prints_zero_without_witness(h, t):
    """Remove the zero rule from Measure: print the number regardless."""
    return _sub(h, "        if (witness_ == 0) {\n            snprintf(buf, n,",
                "        if (false) {\n            snprintf(buf, n,",
                "Measure witness gate"), t


def m_control_always_live(h, t):
    return _sub(h, "    bool live() const { return fires_ != 0; }",
                "    bool live() const { return true; }", "Control::live"), t


def m_coverage_always_complete(h, t):
    return _sub(h, "    bool complete() const { return structurally_excluded() == 0; }",
                "    bool complete() const { return true; }", "Coverage::complete"), t


def m_bipartition_never_degenerate(h, t):
    return _sub(h, "    bool degenerate() const { return seen_ != 0 && (low_ == 0 || high_ == 0); }",
                "    bool degenerate() const { return false; }",
                "Bipartition::degenerate"), t


def m_arming_unresolved_counts_as_usable(h, t):
    """The trap-4 defect, in the guard itself: treat 'never resolved' as fine."""
    return _sub(h,
                "        return state_ == ARM_ARMED || state_ == ARM_NOT_REQUESTED;",
                "        return state_ != ARM_REFUSED;",
                "Arming::usable_as_evidence"), t


def m_arming_sweep_undercounts(h, t):
    """The old bad>=1 assertion accepted this even when five receipts were unusable."""
    return _sub(h, "    return bad;", "    return bad ? 1u : 0u;",
                "Arming registry unusable count"), t


def m_view_none_returns_zero(h, t):
    """Make an unmapped view read back as 0 instead of refusing."""
    return _sub(h, "    if (!ppc_host && !emu_host) {\n        r.status = VIEW_NONE;",
                "    if (!ppc_host && !emu_host) {\n        r.status = VIEW_AGREE;",
                "read_u32_both refusal"), t


# ---- DOCUMENTED LIMITS --------------------------------------------------

def m_witness_derived_from_the_count(h, t):
    """THE LIMIT.  Make the witness a copy of the count, so it is no longer an
    independent liveness fact: a zero count now always renders NON-MEASUREMENT
    and a live instrument that genuinely saw nothing can never say so.

    Nothing in the guard can detect this, because the guard cannot know which
    events the caller considers 'could have seen something'.  Independence of
    the witness from the count is a REVIEW obligation, not a checkable one --
    the same class as the domain errors (trap 2/5/7) that no witness catches."""
    return _sub(h, "    void hit() { hits_++; }",
                "    void hit() { hits_++; witness_++; }", "Measure::hit"), t


CASES = [
    ("control-no-mutation", m_none, SURVIVED),
    # structural properties
    ("STRUCTURAL: Measure exposes no integer count accessor",
     m_probe_hits_accessor, NOCOMPILE),
    ("STRUCTURAL: Measure has no implicit conversion to a number",
     m_probe_implicit_conversion, NOCOMPILE),
    ("SURFACE: Control::fires() (the LIVENESS quantity) is publishable",
     m_probe_control_fires_is_not_the_count, SURVIVED),
    # behavioural defects the unit tests must bite
    ("Measure prints the count with a zero witness",
     m_measure_prints_zero_without_witness, KILLED),
    ("Control::live() always true", m_control_always_live, KILLED),
    ("Coverage::complete() always true", m_coverage_always_complete, KILLED),
    ("Bipartition never reports a degenerate threshold",
     m_bipartition_never_degenerate, KILLED),
    ("Arming treats an unresolved gate as usable evidence",
     m_arming_unresolved_counts_as_usable, KILLED),
    ("Arming sweep undercounts unusable registrations as one",
     m_arming_sweep_undercounts, KILLED),
    ("read_u32_both returns 0 for an unmapped EA instead of refusing",
     m_view_none_returns_zero, KILLED),
    # documented limits
    ("LIMIT: the witness is made a copy of the count (not independent)",
     m_witness_derived_from_the_count, SURVIVED),
]


def main():
    header = open(HEADER).read()
    test = open(TEST).read()
    print("instrument-guard mutation harness: %d cases against %s"
          % (len(CASES), os.path.basename(HEADER)))
    failures = 0
    for name, mut, expected in CASES:
        try:
            h, t = mut(header, test)
        except AssertionError as exc:
            print("  BROKEN   FAIL %s -- %s" % (name, exc))
            failures += 1
            continue
        got, detail = build_and_run(h, t)
        ok = (got == expected)
        print("  %-9s %s   %s" % (got, "OK  " if ok else "FAIL", name))
        if not ok:
            failures += 1
            print("      expected %s; first 400 chars of output:\n      %s"
                  % (expected, detail[:400].replace("\n", "\n      ")))
    if failures:
        print("%d of %d mutation cases did NOT behave as declared" %
              (failures, len(CASES)))
        return 1
    print("all %d mutation cases behaved as declared" % len(CASES))
    return 0


if __name__ == "__main__":
    sys.exit(main())
