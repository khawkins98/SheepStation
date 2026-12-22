"""Anti-divergence gate: ONE doctor, one producer per readiness fact.

HISTORY. Two tools once answered "am I ready?" -- `sheep doctor` (tools/sheep) and `make e2e-setup`
(SheepShaver/e2e/doctor.py). They computed the same facts separately (each ran its own `otool`, its
own `launchctl managername`, its own "is the tree configured" probe), so they could report DIFFERENT
verdicts about one machine. #854 gave them one shared producer, `sheeplib.readiness`. This change
went further: `e2e/doctor.py` is GONE, and `make e2e-setup` is `sheep doctor --fix --require e2e` --
the same code path, in setup mode.

That removes the divergence RISK between front ends, but not the two risks these tests were really
about, so both survive against the two invocation MODES (`doctor` and `doctor --require e2e`, which
is what `make e2e-setup` runs):

  * test_shared_fact_flows_to_every_mode -- with a shared function REPLACED by a sentinel, the
    sentinel's text appears in the output of BOTH modes. A mode that re-derived the fact locally,
    or quietly stopped rendering it, would fail here. Causal, not "call it and hope".
  * test_same_verdict_for_shared_facts_on_this_machine -- unpatched, both modes render the same
    detail text for each shared fact on this machine.
  * test_front_end_does_not_reimplement_the_measurements -- `tools/sheep` contains none of the raw
    probes (otool / launchctl / config.status / check-build-fresh), which catches a NEW
    independently-derived check being added alongside the shared ones.

STRENGTHENED here, because deleting a front end must not quietly delete its coverage:

  * test_e2e_scope_coverage_survived_the_merge -- the doctor still reports EVERY fact the deleted
    e2e/doctor.py owned (venv, its own assets/ slots, hfsutils). Without this, the sentinel tests
    above would still pass while the tool silently checked less.
  * test_make_e2e_setup_invokes_the_one_doctor -- the Makefile target routes to `sheep doctor`,
    not to a second program. This is what makes "one entry point" a checked property.
  * test_e2e_findings_do_not_gate_boot_scope / test_require_e2e_gates_on_e2e_findings -- the
    exit-code model itself: an e2e-only blocker is REPORTED but never fatal for `sheep doctor`,
    and IS fatal under `--require e2e`.
  * test_boot_scope_warning_does_not_fail -- the standing rule from tools/sheep: a warn-level
    finding must not make doctor exit 1 when the boot it advertises would work.

WHAT THIS STILL DOES NOT PROVE
  * Not that the shared verdicts are CORRECT -- only that there is one producer of each. A bug in
    `readiness.py` is a bug everywhere at once (the trade we chose: one wrong answer beats two
    contradictory ones).
  * Nothing about the top-level ASSET lines vs the e2e ones. Those are deliberately different:
    `assets.toml` pins specific files by size/md5; `e2e/assets/` are the harness's own slots. Both
    are reported, under different scopes -- a difference there is not a disagreement.
"""
from __future__ import annotations

import argparse
import importlib.machinery
import importlib.util
import io
import os
import sys
import types
from contextlib import redirect_stdout
from pathlib import Path

import pytest

E2E_DIR = Path(__file__).resolve().parents[1]
SHEEPSHAVER_DIR = E2E_DIR.parent
TOOLS_DIR = SHEEPSHAVER_DIR / "tools"
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

from sheeplib import readiness, readiness_e2e  # noqa: E402
from sheeplib.preflight import FAIL, OK, SCOPE_BOOT, SCOPE_BUILD, WARN, Check  # noqa: E402
from sse2e.makefile_text import read_makefile_text  # noqa: E402


def _load_sheep():
    """`tools/sheep` is an extensionless script, so import it by path (no side effects at import:
    everything is behind main()/argparse)."""
    loader = importlib.machinery.SourceFileLoader("sheep_cli", str(TOOLS_DIR / "sheep"))
    spec = importlib.util.spec_from_loader("sheep_cli", loader)
    module = importlib.util.module_from_spec(spec)
    loader.exec_module(module)
    return module


SHEEP = _load_sheep()

# The two ways a human reaches the doctor: `sheep doctor` / `make doctor`, and `make e2e-setup`
# (which is `sheep doctor --fix --require e2e`; --fix is off here so nothing prompts or mutates).
MODES = {
    "sheep doctor": dict(deep=False, fix=False, require=SCOPE_BOOT),
    "make e2e-setup": dict(deep=False, fix=False, require=readiness_e2e.SCOPE),
}


def _run_doctor(monkeypatch, *, manifest: dict | None = None, product: list | None = None,
                **kw) -> tuple[str, int]:
    # The pinned-manifest assets are not a shared fact (see module docstring); stub them so this
    # test is hermetic and cannot fail on a machine that happens to be missing an Apple ROM.
    # `manifest` lets a test supply a FAILING one on purpose (see the scope tests).
    monkeypatch.setattr(SHEEP.assets_mod, "resolve_all", lambda **k: manifest or {})
    # The e2e scope's product-asset lines (#2527) resolve the same manifest; stub them OK unless
    # a test supplies its own, for the same hermeticity reason.
    monkeypatch.setattr(readiness_e2e, "check_product_assets", lambda: product if product is not None
                        else [Check(f"e2e-product-asset:{n}", OK, "stub", scope="e2e")
                              for n in readiness_e2e.PRODUCT_E2E_ASSETS])
    # The creator check reads a real build output that CI and most worktrees lack; stub it OK
    # unless a test supplies its own (`creator=`), for the same hermeticity reason.
    creator = kw.pop("creator", None)
    monkeypatch.setattr(readiness_e2e, "check_nvram_creator", lambda: creator if creator is not None
                        else Check("nvram-creator", OK, "stub", scope="e2e"))
    args = argparse.Namespace(**{**dict(deep=False, fix=False, require=SCOPE_BOOT), **kw})
    buf = io.StringIO()
    with redirect_stdout(buf):
        rc = SHEEP.cmd_doctor(args)
    return buf.getvalue(), rc


def _run_all_modes(monkeypatch) -> dict[str, str]:
    return {name: _run_doctor(monkeypatch, **kw)[0] for name, kw in MODES.items()}


# name of the shared function -> a replacement returning a sentinel-bearing verdict
_SENTINEL_FACTS = {
    "check_configured": lambda m: (lambda *a, **k: Check("configured", OK, m)),
    "check_binary": lambda m: (lambda *a, **k: [Check("binary", OK, m)]),
    "check_dylibs": lambda m: (lambda *a, **k: [Check("dylibs", OK, m)]),
    "check_sheepssl": lambda m: (lambda *a, **k: Check("sheepssl", OK, m)),
    "check_gui_session": lambda m: (lambda *a, **k: Check("gui-session", OK, m)),
}


@pytest.mark.parametrize("fn_name", sorted(_SENTINEL_FACTS))
def test_shared_fact_flows_to_every_mode(monkeypatch, fn_name):
    """Replace one shared check with a sentinel; EVERY doctor mode must print the sentinel.

    A mode that computed this fact itself, or stopped rendering it, would fail here."""
    marker = f"SENTINEL-{fn_name}-do-not-re-derive"
    monkeypatch.setattr(readiness, fn_name, _SENTINEL_FACTS[fn_name](marker))

    for mode, out in _run_all_modes(monkeypatch).items():
        assert marker in out, f"`{mode}` does not render readiness.{fn_name}"


def test_same_verdict_for_shared_facts_on_this_machine(monkeypatch):
    """Unpatched: every mode shows the same detail text for each shared fact, here and now."""
    outs = _run_all_modes(monkeypatch)

    details = [readiness.check_configured().detail, readiness.check_sheepssl().detail,
               readiness.check_gui_session().detail]
    details += [c.detail for c in readiness.check_binary(require_fresh=True)]
    details += [c.detail for c in readiness.check_dylibs()]

    for detail in details:
        assert detail, "a shared check produced an empty detail — nothing to compare"
        for mode, out in outs.items():
            assert detail in out, f"`{mode}` omits the shared verdict: {detail!r}"


# The raw measurements behind the shared facts. If one of these strings comes back in the front
# end, someone is deriving a readiness fact outside sheeplib/ again.
_RAW_PROBES = ("launchctl", "otool", "config.status", "check-build-fresh")


def test_front_end_does_not_reimplement_the_measurements():
    text = (TOOLS_DIR / "sheep").read_text()
    for probe in _RAW_PROBES:
        assert probe not in text, (
            f"tools/sheep contains the raw probe {probe!r} — readiness facts belong in "
            "sheeplib/readiness.py so there is exactly one producer of each")


def test_the_second_doctor_is_gone():
    """One entry point means one program. A reappearing e2e/doctor.py is the divergence coming
    back -- if some future need really wants a second front end, it has to argue with this test."""
    assert not (E2E_DIR / "doctor.py").exists(), (
        "SheepShaver/e2e/doctor.py is back — readiness has ONE entry point, `sheep doctor`; its "
        "setup mode is `sheep doctor --fix --require e2e` (that is what `make e2e-setup` runs)")


def test_make_e2e_setup_invokes_the_one_doctor():
    """`make e2e-setup` must route to `sheep doctor`, not to a second program."""
    recipe = [ln for ln in read_makefile_text(SHEEPSHAVER_DIR / "Makefile").splitlines()]
    start = next(i for i, ln in enumerate(recipe) if ln.startswith("e2e-setup:"))
    end = next(i for i in range(start + 1, len(recipe)) if not recipe[i].startswith("\t"))
    body = "\n".join(recipe[start:end])
    assert "sheep doctor" in body, f"`make e2e-setup` no longer runs `sheep doctor`:\n{body}"
    assert "--require e2e" in body, "`make e2e-setup` must gate on the e2e scope"


# ─────────────────────────────────────────── coverage the deleted front end used to own

# Fact the old e2e/doctor.py reported -> a substring that must still appear in the report. Deleting
# a tool must not delete its checks; without this, every test above would still pass while the
# doctor silently checked less than the pair it replaced.
_E2E_FACTS_IT_OWNED = ("e2e-venv", "e2e-asset:rom", "e2e-asset:iso", "e2e-asset:disk",
                       "e2e-hfsutils", "e2e-product-asset:iso-922",
                       "e2e-product-asset:rom-newworld-922")


@pytest.mark.parametrize("fact", _E2E_FACTS_IT_OWNED)
def test_e2e_scope_coverage_survived_the_merge(monkeypatch, fact):
    out, _ = _run_doctor(monkeypatch)
    assert fact in out, (
        f"`sheep doctor` no longer reports {fact!r}, which the deleted e2e/doctor.py checked")


def test_e2e_findings_are_scope_tagged():
    """The tag is what lets a reader see which findings block the thing THEY want to do."""
    for ch in readiness_e2e.all_checks():
        assert ch.scope == "e2e", f"{ch.name} is not tagged with its scope"


# ─────────────────────────────────────────────────────────── the exit-code model

def _force_e2e_blocker(monkeypatch):
    monkeypatch.setattr(readiness_e2e, "all_checks",
                        lambda: [Check("e2e-venv", FAIL, "forced", "remedy", scope="e2e")])


def test_e2e_findings_do_not_gate_boot_scope(monkeypatch):
    """A broken e2e harness is REPORTED but must not make `sheep doctor` exit 1: the exit code
    answers "can this tree boot", and most developers never run that harness."""
    _force_e2e_blocker(monkeypatch)
    monkeypatch.setattr(readiness, "check_configured", lambda *a, **k: Check("configured", OK, "x"))
    monkeypatch.setattr(readiness, "check_binary", lambda *a, **k: [Check("binary", OK, "x")])
    monkeypatch.setattr(readiness, "check_dylibs", lambda *a, **k: [Check("dylibs", OK, "x")])
    out, rc = _run_doctor(monkeypatch)
    assert rc == 0, "an e2e-only blocker must not fail `sheep doctor`"
    assert "e2e-venv" in out and "Not ready for the e2e harness" in out, (
        "it must still be reported loudly — silence would be worse than today, where "
        "`sheep doctor` cannot tell you the harness is unusable at all")


def test_require_e2e_gates_on_e2e_findings(monkeypatch):
    """...but `make e2e-setup` DOES fail on it: there the harness is what you are setting up."""
    _force_e2e_blocker(monkeypatch)
    _, rc = _run_doctor(monkeypatch, require="e2e")
    assert rc == 1, "`sheep doctor --require e2e` must fail on an e2e blocker"


def test_boot_scope_warning_does_not_fail(monkeypatch):
    """Standing rule (tools/sheep:`check_prefs`): a WARN must not make doctor exit 1 when the boot
    it advertises would actually work. Review caught exactly that regression once."""
    monkeypatch.setattr(readiness, "check_configured", lambda *a, **k: Check("configured", OK, "x"))
    monkeypatch.setattr(readiness, "check_binary", lambda *a, **k: [Check("binary", OK, "x")])
    monkeypatch.setattr(readiness, "check_dylibs",
                        lambda *a, **k: [Check("lib:libvncserver", WARN, "not linked")])
    monkeypatch.setattr(readiness_e2e, "all_checks", lambda: [])
    _, rc = _run_doctor(monkeypatch)
    assert rc == 0, "a warn-level boot finding must not make doctor exit 1"


# ─────────────────────────── WHICH REAL facts gate: the severity model, not just its shape
#
# Everything above proves the exit-code PLUMBING with an injected fake `Check(..., FAIL, ...)`.
# That is blind to the choice this tool actually makes -- which real fact is FAIL and which is
# WARN -- and a red-team mutation showed it: setting `REQUIRED_ASSET_KINDS = ()` (so `make
# e2e-setup` greens a tree with no ROM, ISO or disk at all) and flipping `check_venv` FAIL->WARN
# both left the suite fully green. These tests pin the severities themselves, so each mutation
# turns them red.


def _build_is_fine(monkeypatch):
    """Isolate the fact under test: nothing in [build] is allowed to be the thing that fails."""
    monkeypatch.setattr(readiness, "check_configured",
                        lambda *a, **k: Check("configured", OK, "x", scope=SCOPE_BUILD))
    monkeypatch.setattr(readiness, "check_binary",
                        lambda *a, **k: [Check("binary", OK, "x", scope=SCOPE_BUILD)])
    monkeypatch.setattr(readiness, "check_dylibs",
                        lambda *a, **k: [Check("dylibs-present", OK, "x", scope=SCOPE_BUILD)])
    monkeypatch.setattr(readiness, "check_gui_session",
                        lambda *a, **k: Check("gui-session", OK, "Aqua session present"))


def _e2e_assets_resolve_to_nothing(monkeypatch):
    monkeypatch.setattr(readiness_e2e, "resolve_raw", lambda kind: (None, None))


# #2527 moved the line. `make e2e` boots Mac OS 9.2.2 from the pinned manifest assets, so the
# classic slots (ROM 1.1, the 8.6 ISO, the Speedometer disk) are OPTIONAL -- only `make
# e2e-oldworld` / `make e2e-bench` read them -- and the blocking facts are the product assets.
# The red-team mutation above must still turn something red: dropping check_product_assets from
# all_checks, or making a missing product asset WARN, now fails the tests below.

# Named literally, NOT read from CLASSIC_SLOT_TIERS: a test parametrised over the constant under
# test vanishes with it.
@pytest.mark.parametrize("kind", ["rom", "iso", "disk"])
def test_a_missing_classic_slot_is_an_optional_warning(monkeypatch, kind):
    """A newcomer with only the 9.2.2 installer must be able to finish `make e2e-setup`."""
    _e2e_assets_resolve_to_nothing(monkeypatch)
    by_name = {ch.name: ch for ch in readiness_e2e.check_assets()}
    ch = by_name[f"e2e-asset:{kind}"]
    assert ch.status == WARN, f"a missing classic {kind} must not block `make e2e-setup`"
    assert "optional" in ch.detail and "e2e-" in ch.detail, (
        "the warning must say which optional tier loses the slot")
    assert ch.remedy


def _missing_product(names=None):
    from sheeplib import assets
    specs, _ = assets.load_manifest()

    def resolve_all(names):
        return {n: assets.Resolution(spec=specs[n]) for n in names}
    return readiness_e2e.check_product_assets(resolve_all=resolve_all)


def test_a_missing_product_asset_is_a_failure():
    """iso-922 / rom-newworld-922 are what `make e2e` boots. Absent, they must be FAIL -- not WARN,
    which would let `make e2e-setup` report READY for a tree that cannot run `make e2e`."""
    checks = {ch.name: ch for ch in _missing_product()}
    for name in ("iso-922", "rom-newworld-922"):
        ch = checks[f"e2e-product-asset:{name}"]
        assert ch.status == FAIL and ch.scope == "e2e"
        assert ch.remedy, "a blocking finding without a remedy is the part users cannot act on"


def test_product_assets_follow_the_make_e2e_profile():
    """PRODUCT_E2E_ASSETS is a copy of the profile's ASSETS= line; it must not drift."""
    from sheeplib import profiles
    resolved = profiles.resolve_profile(readiness_e2e.PRODUCT_E2E_PROFILE)
    assert sorted(resolved.assets) == sorted(readiness_e2e.PRODUCT_E2E_ASSETS)
    makefile = read_makefile_text(SHEEPSHAVER_DIR / "Makefile")
    assert f"--profile {readiness_e2e.PRODUCT_E2E_PROFILE}" in makefile


def test_product_check_reports_a_derived_source():
    """`sheep doctor` must say where a derived ROM came from (#2527)."""
    from sheeplib import assets
    specs, _ = assets.load_manifest()

    def resolve_all(names):
        return {n: assets.Resolution(spec=specs[n], path=Path(f"/x/{n}"),
                                     source=assets.SOURCE_DERIVED_PREFIX + "iso-922")
                for n in names}
    checks = readiness_e2e.check_product_assets(resolve_all=resolve_all)
    assert all(ch.status == OK and "[derived from iso-922]" in ch.detail for ch in checks)


def test_all_checks_includes_the_product_assets(monkeypatch):
    sentinel = Check("e2e-product-asset:SENTINEL", OK, "x", scope="e2e")
    monkeypatch.setattr(readiness_e2e, "check_product_assets", lambda: [sentinel])
    assert sentinel in readiness_e2e.all_checks()


def test_require_e2e_gates_on_a_really_missing_product_asset(monkeypatch):
    """...and that severity really reaches the exit code, through the real check."""
    _build_is_fine(monkeypatch)
    _e2e_assets_resolve_to_nothing(monkeypatch)
    monkeypatch.setattr(readiness_e2e, "check_venv",
                        lambda: Check("e2e-venv", OK, "x", scope="e2e"))
    out, rc = _run_doctor(monkeypatch, require="e2e", product=_missing_product())
    assert rc == 1, "`make e2e-setup` must fail when `make e2e` has no 9.2.2 media"
    assert "e2e-product-asset:iso-922" in out


def test_require_e2e_passes_without_any_classic_slot(monkeypatch):
    """The point of #2527: no ROM 1.1 / 8.6 / bench disk, 9.2.2 present -> setup succeeds."""
    _build_is_fine(monkeypatch)
    _e2e_assets_resolve_to_nothing(monkeypatch)
    monkeypatch.setattr(readiness_e2e, "check_venv",
                        lambda: Check("e2e-venv", OK, "x", scope="e2e"))
    out, rc = _run_doctor(monkeypatch, require="e2e")
    assert rc == 0, out


def test_a_missing_venv_is_a_failure_that_gates(monkeypatch, tmp_path):
    """The harness cannot start without its venv, so this is FAIL, and `--require e2e` acts on it."""
    monkeypatch.setattr(readiness_e2e, "VENV_PYTHON", tmp_path / "definitely-not-here" / "python")
    assert readiness_e2e.check_venv().status == FAIL

    _build_is_fine(monkeypatch)
    monkeypatch.setattr(readiness_e2e, "check_assets", lambda: [])
    out, rc = _run_doctor(monkeypatch, require="e2e")
    assert rc == 1 and "e2e-venv" in out


def test_hfsutils_missing_is_informational_and_never_gates(monkeypatch):
    """Optional by design: without it the smoke and the benchmark both still run, they just save
    no history. A FAIL here would block a setup that works."""
    config, _ = readiness_e2e._sse2e()
    monkeypatch.setattr(readiness_e2e, "_sse2e",
                        lambda: (config, types.SimpleNamespace(hfsutils_available=lambda: False)))
    assert readiness_e2e.check_hfsutils().status == WARN

    _build_is_fine(monkeypatch)
    monkeypatch.setattr(readiness_e2e, "check_assets", lambda: [])
    monkeypatch.setattr(readiness_e2e, "check_venv",
                        lambda: Check("e2e-venv", OK, "x", scope="e2e"))
    _, rc = _run_doctor(monkeypatch, require="e2e")
    assert rc == 0, "a missing hfsutils must not block `make e2e-setup`"


def test_gui_session_is_informational_and_never_gates(monkeypatch):
    """Conservative measurement (readiness.check_gui_session): uncertainty must never block a
    legitimate run, in either mode."""
    monkeypatch.setattr(readiness, "check_gui_session",
                        lambda *a, **k: Check("gui-session", WARN, "not an Aqua session"))
    monkeypatch.setattr(readiness, "check_configured",
                        lambda *a, **k: Check("configured", OK, "x", scope=SCOPE_BUILD))
    monkeypatch.setattr(readiness, "check_binary",
                        lambda *a, **k: [Check("binary", OK, "x", scope=SCOPE_BUILD)])
    monkeypatch.setattr(readiness, "check_dylibs",
                        lambda *a, **k: [Check("dylibs-present", OK, "x", scope=SCOPE_BUILD)])
    monkeypatch.setattr(readiness_e2e, "all_checks", lambda: [])
    for mode in (SCOPE_BOOT, "e2e"):
        _, rc = _run_doctor(monkeypatch, require=mode)
        assert rc == 0, f"a warn-level gui-session must not fail `--require {mode}`"


# ───────────────────────────────────── which SCOPE gates: `--require e2e` narrows, never widens

def _failing_manifest_entry(name: str, tier: str = "supported"):
    """One pinned assets.toml entry that does not resolve, shaped like `assets.resolve_all`'s."""
    return {name: types.SimpleNamespace(
        ok=False, found=False, problems=[], path=None, source=None, md5_checked=False,
        spec=types.SimpleNamespace(tier=tier, optional=False),
        describe_remedy=lambda: "MANIFEST-REMEDY: extract a Mac OS ROM from a Power Mac")}


def test_pinned_boot_assets_do_not_gate_make_e2e_setup(monkeypatch):
    """THE regression this scope model exists for: `make e2e-setup` must not exit 1 because a
    proprietary boot asset is missing. The e2e harness never opens assets.toml -- it resolves its
    own slots via sse2e.config -- so blocking here hands an e2e user an unactionable remedy."""
    _build_is_fine(monkeypatch)
    monkeypatch.setattr(readiness_e2e, "all_checks", lambda: [])
    out, rc = _run_doctor(monkeypatch, require="e2e",
                          manifest=_failing_manifest_entry("iso-922"))
    assert rc == 0, "a missing pinned boot asset must not block the e2e harness setup here"
    assert "iso-922" in out, "...but it must still be REPORTED"
    assert "MANIFEST-REMEDY" in out, "a reported failure without its remedy is not actionable"


def test_pinned_boot_assets_still_gate_plain_doctor(monkeypatch):
    """The narrowing must not leak the other way: `sheep doctor` still answers "can this boot"."""
    _build_is_fine(monkeypatch)
    monkeypatch.setattr(readiness_e2e, "all_checks", lambda: [])
    _, rc = _run_doctor(monkeypatch, manifest=_failing_manifest_entry("iso-922"))
    assert rc == 1


def test_advanced_assets_are_optional_for_plain_doctor(monkeypatch):
    """#2532: with only the 9.2.2 installer, research/maintainer assets must not make doctor say
    NOT READY. They are still reported, labelled optional, with what to do."""
    _build_is_fine(monkeypatch)
    monkeypatch.setattr(readiness_e2e, "all_checks", lambda: [])
    out, rc = _run_doctor(monkeypatch,
                          manifest=_failing_manifest_entry("disk-copland-753", tier="advanced"))
    assert rc == 0, out
    assert "[advanced] disk-copland-753" in out and "optional" in out
    assert "sheep resolve NAME" in out, "an optional finding still needs a remedy"
    assert "NOT READY" not in out


def test_every_warning_prints_a_remedy(monkeypatch):
    """#2532: [warn] findings used to print no remedy anywhere."""
    _build_is_fine(monkeypatch)
    monkeypatch.setattr(readiness_e2e, "all_checks", lambda: [
        Check("e2e-hfsutils", WARN, "missing", "brew install hfsutils", scope="e2e")])
    out, _ = _run_doctor(monkeypatch)
    assert "What the warnings mean" in out
    assert "e2e-hfsutils: brew install hfsutils" in out


def test_real_manifest_marks_only_the_922_path_supported():
    from sheeplib import assets
    specs, _ = assets.load_manifest()
    supported = sorted(n for n, s in specs.items() if s.tier == assets.TIER_SUPPORTED)
    assert supported == ["iso-922", "rom-newworld-922"]
    assert "docs/INSTALLER-MEDIA.md" in specs["iso-922"].acquire


def test_build_failures_gate_both_modes(monkeypatch):
    """An unbuildable tree is not "ready for the harness" either -- [build] gates in every mode."""
    monkeypatch.setattr(readiness, "check_configured",
                        lambda *a, **k: Check("configured", FAIL, "no Makefile", "run configure",
                                              scope=SCOPE_BUILD))
    monkeypatch.setattr(readiness, "check_binary",
                        lambda *a, **k: [Check("binary", OK, "x", scope=SCOPE_BUILD)])
    monkeypatch.setattr(readiness, "check_dylibs",
                        lambda *a, **k: [Check("dylibs-present", OK, "x", scope=SCOPE_BUILD)])
    monkeypatch.setattr(readiness_e2e, "all_checks", lambda: [])
    for mode in (SCOPE_BOOT, "e2e"):
        _, rc = _run_doctor(monkeypatch, require=mode)
        assert rc == 1, f"`--require {mode}` must fail on an unconfigured tree"


def test_deferred_findings_keep_their_remedy_when_something_else_blocks(monkeypatch):
    """The remedy is the part a user acts on, and the commonest state (a fresh clone) has BOTH a
    boot blocker and an e2e one. Printing the e2e failure with no remedy is the worst of both."""
    monkeypatch.setattr(readiness, "check_configured",
                        lambda *a, **k: Check("configured", FAIL, "no Makefile", "run configure",
                                              scope=SCOPE_BUILD))
    monkeypatch.setattr(readiness, "check_binary",
                        lambda *a, **k: [Check("binary", OK, "x", scope=SCOPE_BUILD)])
    monkeypatch.setattr(readiness, "check_dylibs",
                        lambda *a, **k: [Check("dylibs-present", OK, "x", scope=SCOPE_BUILD)])
    monkeypatch.setattr(readiness_e2e, "all_checks",
                        lambda: [Check("e2e-venv", FAIL, "gone", "REMEDY-SENTINEL", scope="e2e")])
    out, rc = _run_doctor(monkeypatch)
    assert rc == 1
    assert "e2e-venv" in out and "REMEDY-SENTINEL" in out


def test_e2e_verdict_does_not_promise_what_it_cannot_check(monkeypatch):
    """`make e2e` drives over SHM + RPC without requiring libvncserver, while the Aqua GUI
    session remains a WARN-level soft prereq so the verdict must not claim READY while degraded."""
    _build_is_fine(monkeypatch)
    monkeypatch.setattr(readiness, "check_dylibs",
                        lambda *a, **k: [Check("lib:libvncserver", WARN, "not linked",
                                               scope=SCOPE_BUILD)])
    monkeypatch.setattr(readiness_e2e, "all_checks", lambda: [])
    out, rc = _run_doctor(monkeypatch, require="e2e")
    assert rc == 0, "a WARN must not fail the check"
    assert "READY — boot and the e2e harness" in out, (
        "a --without-vnc build must still report e2e readiness over SHM + RPC")

    monkeypatch.setattr(readiness, "check_gui_session",
                        lambda *a, **k: Check("gui-session", WARN, "not Aqua",
                                              scope=SCOPE_BUILD))
    out, rc = _run_doctor(monkeypatch, require="e2e")
    assert rc == 0, "a WARN must not fail the check"
    assert "READY — boot and the e2e harness" not in out, (
        "claimed the harness is ready while the GUI session it needs is absent")
    assert "gui-session" in out


# ──────────────────────────────────── --fix: the interactive remediation, preserved

class _Tty:
    """stdin stand-in; `interactive` decides whether a prompt is even offered."""

    def __init__(self, interactive: bool):
        self._interactive = interactive

    def isatty(self) -> bool:
        return self._interactive


@pytest.fixture
def fix_env(monkeypatch):
    """One missing asset with one discoverable candidate, and a recording link_asset."""
    linked: list[tuple[str, Path]] = []
    monkeypatch.setattr(readiness_e2e, "asset_slots",
                        lambda: [("rom", "NS_E2E_ROM", "rom.rom", "*.rom")])
    monkeypatch.setattr(readiness_e2e, "asset_candidates", lambda glob: [Path("/tmp/candidate.rom")])
    monkeypatch.setattr(readiness_e2e, "link_asset",
                        lambda kind, src: linked.append((kind, src)) or Path("/linked"))
    monkeypatch.setattr(readiness_e2e, "check_assets", lambda: [])
    return linked


_MISSING = [Check("e2e-asset:rom", FAIL, "not found", "remedy", scope="e2e")]


def test_fix_skips_the_prompt_without_a_tty(monkeypatch, fix_env, capsys):
    """CI must never hang on the prompt — and must never link anything unasked."""
    monkeypatch.setattr(sys, "stdin", _Tty(False))
    monkeypatch.setattr("builtins.input", lambda *_: pytest.fail("prompted with no tty"))
    SHEEP.fix_e2e_assets(_MISSING)
    assert fix_env == [], "linked an asset without consent"
    assert "not a terminal" in capsys.readouterr().out


def test_fix_links_only_what_the_human_picked(monkeypatch, fix_env):
    monkeypatch.setattr(sys, "stdin", _Tty(True))
    monkeypatch.setattr("builtins.input", lambda *_: "0")
    SHEEP.fix_e2e_assets(_MISSING)
    assert fix_env == [("rom", Path("/tmp/candidate.rom"))]


@pytest.mark.parametrize("answer", ["", "  ", "n", "9"])
def test_fix_never_acts_without_consent(monkeypatch, fix_env, answer):
    """Enter, junk, and an out-of-range index all mean NO."""
    monkeypatch.setattr(sys, "stdin", _Tty(True))
    monkeypatch.setattr("builtins.input", lambda *_: answer)
    SHEEP.fix_e2e_assets(_MISSING)
    assert fix_env == [], f"answer {answer!r} must not link anything"


def test_doctor_without_fix_never_prompts(monkeypatch):
    """The read-only mode is read-only: no prompt, no mutation, ever."""
    monkeypatch.setattr(sys, "stdin", _Tty(True))
    monkeypatch.setattr("builtins.input", lambda *_: pytest.fail("`sheep doctor` prompted"))
    monkeypatch.setattr(SHEEP, "fix_e2e_assets",
                        lambda checks: pytest.fail("`sheep doctor` tried to remediate"))
    _run_doctor(monkeypatch)


def test_optin_e2e_assets_are_not_reported_as_failures():
    """appsdisk / finderdisk are opt-in by construction (empty legacy default in sse2e.config), so
    an absent one means "that scenario cannot run here", not "the harness is broken".

    (The old tool did not FAIL on these either -- it did something worse: `_resolve_one` returns
    "", `Path("")` is `Path(".")`, and `.exists()` is True, so it printed a GREEN TICK for an asset
    nobody had. WARN is the honest middle, and `resolve_asset` guards the empty path explicitly.)"""
    optional = [ch for ch in readiness_e2e.check_assets()
                if ch.name.split(":")[-1] in ("appsdisk", "finderdisk")]
    assert optional, "the opt-in slots vanished from the report"
    assert all(ch.status != FAIL for ch in optional)


def test_gui_session_never_fails():
    """Deliberately conservative measurement: uncertainty must never block a legitimate run."""
    assert readiness.check_gui_session().status != FAIL


# ─────────────────────────────────── --fix must never destroy data, and never link junk
#
# These slots hold multi-GB images a user may not be able to re-download, and a COPY (not a
# symlink) is a documented way to stage one. The old code unlinked whatever was there. Worse, the
# state that makes it reachable -- a stale `$NS_E2E_*` override -- is one the link cannot fix,
# because the env var still wins resolution: it destroyed data for a fix that provably failed.


@pytest.fixture
def slot(tmp_path, monkeypatch):
    """A fake assets/ dir plus a plausible source image, with the harness config stubbed out."""
    assets = tmp_path / "assets"
    assets.mkdir()
    config = types.SimpleNamespace(
        ASSETS_DIR=str(assets),
        _SPECS={"rom": ("NS_E2E_ROM", "rom.rom", "*.rom", "")})
    monkeypatch.setattr(readiness_e2e, "_sse2e", lambda: (config, None))
    source = tmp_path / "source.rom"
    source.write_bytes(b"\0" * (readiness_e2e.MIN_ASSET_BYTES + 1))
    return types.SimpleNamespace(dir=assets, dst=assets / "rom.rom", source=source)


def test_link_refuses_to_delete_a_real_file(slot):
    """The user copied a real image in. It must survive."""
    slot.dst.write_bytes(b"REAL-IMAGE" * 10)
    with pytest.raises(readiness_e2e.AssetSlotOccupied):
        readiness_e2e.link_asset("rom", slot.source)
    assert slot.dst.read_bytes().startswith(b"REAL-IMAGE"), "the user's file was destroyed"
    assert not slot.dst.is_symlink()


def test_link_refuses_a_directory_without_crashing(slot):
    """`unlink()` on a directory raises PermissionError out of the whole doctor, so `make
    e2e-setup` died with a traceback before printing any verdict."""
    slot.dst.mkdir()
    with pytest.raises(readiness_e2e.AssetSlotOccupied):
        readiness_e2e.link_asset("rom", slot.source)
    assert slot.dst.is_dir()


def test_link_replaces_our_own_symlink(slot):
    """Re-pointing a symlink loses nothing, so that case stays allowed -- otherwise `--fix` could
    never correct a stale link."""
    slot.dst.symlink_to(slot.source.parent / "old.rom")
    dst = readiness_e2e.link_asset("rom", slot.source)
    assert dst.is_symlink() and dst.readlink() == slot.source


def test_link_refuses_a_source_that_is_not_an_image(slot, tmp_path):
    empty = tmp_path / "empty.rom"
    empty.touch()
    with pytest.raises(ValueError):
        readiness_e2e.link_asset("rom", empty)
    assert not slot.dst.exists()


@pytest.mark.parametrize("junk", ["a directory", "an empty file"])
def test_candidates_exclude_things_that_are_not_images(tmp_path, monkeypatch, junk):
    """`.exists()` standing in for identity is how a 0-byte file linked and then rendered as a
    GREEN TICK -- the same class as the `Path("")` bug. `sheep setup` size-validates its own
    candidates; these must too."""
    if junk == "a directory":
        (tmp_path / "bundle.rom").mkdir()
    else:
        (tmp_path / "bundle.rom").touch()
    monkeypatch.setattr(readiness_e2e, "CANDIDATE_DIRS", (tmp_path,))
    assert readiness_e2e.asset_candidates("*.rom") == []

    real = tmp_path / "real.rom"
    real.write_bytes(b"\0" * (readiness_e2e.MIN_ASSET_BYTES + 1))
    assert readiness_e2e.asset_candidates("*.rom") == [real], "a real image must still be offered"


def test_a_bogus_staged_asset_is_not_a_green_tick(monkeypatch, tmp_path):
    """A directory or an empty placeholder in the slot resolves, and used to report `ok`."""
    empty = tmp_path / "rom.rom"
    empty.touch()
    config, _ = readiness_e2e._sse2e()
    monkeypatch.setattr(config, "_resolve_one",
                        lambda kind: str(empty) if kind == "rom" else "")
    ch = {c.name: c for c in readiness_e2e.check_assets()}["e2e-asset:rom"]
    # WARN since #2527 (the classic slot is optional), but never OK.
    assert ch.status == WARN and "bytes" in ch.detail


# ────────────────────────────────────────────────── --fix: reading the human's answer safely

def test_fix_survives_end_of_input_on_a_tty(monkeypatch, fix_env, capsys):
    """isatty() is True for a pty whose writer has closed (agent harnesses, `script`, Ctrl-D), so
    the "no tty means skip" contract never covered it: `input()` raised EOFError out of the whole
    doctor, exit 1, no verdict."""
    monkeypatch.setattr(sys, "stdin", _Tty(True))

    def _eof(*_):
        raise EOFError

    monkeypatch.setattr("builtins.input", _eof)
    SHEEP.fix_e2e_assets(_MISSING)
    assert fix_env == [], "linked something without an answer"
    assert "skipped" in capsys.readouterr().out


@pytest.mark.parametrize("answer", ["٠", "²"])
def test_fix_rejects_non_ascii_digits(monkeypatch, fix_env, answer):
    """`isdigit()` is not `int()`-safe: '²' raises (traceback, exit 1) and '٠' is accepted as 0 --
    an Arabic-Indic zero used to WRITE."""
    monkeypatch.setattr(sys, "stdin", _Tty(True))
    monkeypatch.setattr("builtins.input", lambda *_: answer)
    SHEEP.fix_e2e_assets(_MISSING)
    assert fix_env == [], f"answer {answer!r} must not link anything"


def test_fix_does_not_offer_a_link_a_stale_env_override_would_defeat(monkeypatch, fix_env, capsys):
    """When $NS_E2E_ROM is what fails the check, linking into assets/ cannot fix it -- the env var
    still wins resolution. Offering the link writes to the filesystem for a provably useless fix."""
    monkeypatch.setenv("NS_E2E_ROM", "/Volumes/Unmounted/rom.rom")
    monkeypatch.setattr(sys, "stdin", _Tty(True))
    monkeypatch.setattr("builtins.input", lambda *_: pytest.fail("prompted for a useless link"))
    SHEEP.fix_e2e_assets(_MISSING)
    assert fix_env == []
    assert "NS_E2E_ROM" in capsys.readouterr().out


# ───────────────────────────────────────── #3422: the native NVRAM creator the 9.2.2 lanes need
#
# Four states: creator missing, creator stale, creator OK, toolchain absent. Each builds a fake
# SheepStation/src-tauri under tmp_path and points sse2e.native_nvram at it, so the doctor check
# exercises the SAME freshness rule the lanes refuse on (creator_state), not a copy of it.

def _native():
    return readiness_e2e._native_nvram()


@pytest.fixture
def fake_creator_tree(tmp_path, monkeypatch):
    """(binary, source) under a fake src-tauri; binary absent until a test writes it."""
    native = _native()
    sources = tmp_path / "src-tauri"
    source = sources / "src" / "nvram_cli.rs"
    source.parent.mkdir(parents=True)
    source.write_text("// fake\n")
    binary = sources / "target" / "release" / "silicon-sheep"
    monkeypatch.setattr(native, "DEFAULT_CREATOR", binary)
    monkeypatch.setattr(native, "CREATOR_SOURCES", sources)
    monkeypatch.delenv(native.CREATOR_ENV, raising=False)
    monkeypatch.delenv("NATIVE_NVRAM", raising=False)
    # Toolchain present by default; the toolchain-absent case overrides this.
    monkeypatch.setattr(readiness_e2e.shutil, "which", lambda tool: f"/fake/bin/{tool}")
    return binary, source


def _build(binary, mtime):
    binary.parent.mkdir(parents=True, exist_ok=True)
    binary.write_text("#!/bin/sh\n")
    binary.chmod(0o755)
    os.utime(binary, (mtime, mtime))


def test_creator_missing_fails_in_e2e_scope_with_build_remedy(fake_creator_tree):
    ch = readiness_e2e.check_nvram_creator()
    assert (ch.name, ch.status, ch.scope) == ("nvram-creator", FAIL, "e2e")
    assert "is missing" in ch.detail
    assert "pnpm install --frozen-lockfile" in ch.remedy
    assert "make -C SheepShaver nvram-creator" in ch.remedy
    assert "UNMEASURED" in ch.remedy and "e2e-simpletext-922" in ch.remedy


def test_creator_stale_fails_naming_the_newer_source(fake_creator_tree):
    binary, source = fake_creator_tree
    _build(binary, 1000)
    os.utime(source, (2000, 2000))
    ch = readiness_e2e.check_nvram_creator()
    assert ch.status == FAIL
    assert "older than nvram_cli.rs" in ch.detail
    # Same verdict as the lane's own refusal, from the same function.
    with pytest.raises(_native().Unavailable, match="older than nvram_cli.rs"):
        _native().creator_path()


def test_creator_fresh_is_ok(fake_creator_tree):
    binary, source = fake_creator_tree
    os.utime(source, (1000, 1000))
    _build(binary, 2000)
    ch = readiness_e2e.check_nvram_creator()
    assert ch.status == OK, ch
    assert str(binary) in ch.detail and "newer than its Rust sources" in ch.detail
    assert _native().creator_path() == binary


def test_creator_toolchain_absent_names_the_missing_tools(fake_creator_tree, monkeypatch):
    monkeypatch.setattr(readiness_e2e.shutil, "which",
                        lambda tool: None if tool in ("pnpm", "cargo") else f"/fake/{tool}")
    ch = readiness_e2e.check_nvram_creator()
    assert ch.status == FAIL
    assert "pnpm, cargo missing" in ch.detail
    assert "pnpm and cargo not on PATH" in ch.remedy and "rustup" in ch.remedy
    assert "UNMEASURED" in ch.remedy


def test_creator_not_needed_when_native_nvram_off(fake_creator_tree, monkeypatch):
    """`make e2e-setup NATIVE_NVRAM=off` passes the arm through: the lanes skip the creator."""
    monkeypatch.setenv("NATIVE_NVRAM", "off")
    ch = readiness_e2e.check_nvram_creator()
    assert ch.status == WARN and "NATIVE_NVRAM=off" in ch.detail


def test_creator_override_is_trusted_but_said(fake_creator_tree, monkeypatch, tmp_path):
    binary, source = fake_creator_tree
    other = tmp_path / "elsewhere" / "silicon-sheep"
    _build(other, 1)
    monkeypatch.setenv(_native().CREATOR_ENV, str(other))
    ch = readiness_e2e.check_nvram_creator()
    assert ch.status == OK and "freshness not checked" in ch.detail


def test_all_checks_includes_the_creator(monkeypatch):
    sentinel = Check("nvram-creator", OK, "x", scope="e2e")
    monkeypatch.setattr(readiness_e2e, "check_nvram_creator", lambda: sentinel)
    assert sentinel in readiness_e2e.all_checks()


def test_native_nvram_lanes_match_the_makefile():
    """Every target with $(NS_NVRAM_CREATOR_PREREQ) is named in the remedy, and nothing else."""
    import re
    text = read_makefile_text(SHEEPSHAVER_DIR / "Makefile")
    targets = re.findall(r"^([\w.-]+):[^=\n]*\$\(NS_NVRAM_CREATOR_PREREQ\)", text, re.M)
    assert targets, "no Makefile target lists $(NS_NVRAM_CREATOR_PREREQ) any more"
    assert sorted(targets) == sorted(readiness_e2e.NATIVE_NVRAM_LANES)


def _tier_line(checks, tier):
    buf = io.StringIO()
    with redirect_stdout(buf):
        SHEEP.report_test_tiers(checks)
    return next(ln for ln in buf.getvalue().splitlines() if f"] {tier} " in ln)


def test_e2e_tier_needs_the_creator():
    reqs = next(r for name, _, r in SHEEP.TEST_TIERS if name == "e2e")
    assert "nvram-creator" in reqs
    # The golden path drives its own packaged app (pnpm build:ui-test), not this binary.
    golden = next(r for name, _, r in SHEEP.TEST_TIERS if name == "golden path")
    assert "nvram-creator" not in golden
    ok = [Check(name, OK, "x", scope="e2e") for name in reqs]
    assert "needs" not in _tier_line(ok, "e2e")
    missing = [c if c.name != "nvram-creator" else Check(c.name, FAIL, "missing", scope="e2e")
               for c in ok]
    assert "needs nvram-creator" in _tier_line(missing, "e2e")


def test_missing_creator_reported_by_doctor_and_gates_e2e_setup(monkeypatch):
    missing = Check("nvram-creator", FAIL, "native NVRAM creator X is missing", "build it",
                    scope="e2e")
    for name in ("check_configured",):
        monkeypatch.setattr(readiness, name, lambda *a, **k: Check("configured", OK, "x"))
    monkeypatch.setattr(readiness, "check_binary", lambda *a, **k: [Check("binary", OK, "x")])
    monkeypatch.setattr(readiness, "check_dylibs", lambda *a, **k: [Check("dylibs", OK, "x")])
    out, rc = _run_doctor(monkeypatch, creator=missing)
    assert rc == 0, "an e2e-scope finding must not fail plain `sheep doctor`"
    assert "e2e — needs nvram-creator" in out
    assert "nvram-creator [e2e]" in out and "build it" in out
    _, rc = _run_doctor(monkeypatch, creator=missing, require="e2e")
    assert rc == 1, "`make e2e-setup` must not claim READY without the creator"


def test_fix_creator_skips_without_toolchain_or_tty(monkeypatch, capsys):
    stale = [Check("nvram-creator", FAIL, "stale", scope="e2e")]
    ran = []
    monkeypatch.setattr(SHEEP.subprocess, "run", lambda *a, **k: ran.append(a))
    monkeypatch.setattr(readiness_e2e, "missing_creator_tools", lambda: ["cargo"])
    assert SHEEP.fix_nvram_creator(stale) is None
    monkeypatch.setattr(readiness_e2e, "missing_creator_tools", lambda: [])
    monkeypatch.setattr(sys, "stdin", _Tty(False))
    assert SHEEP.fix_nvram_creator(stale) is None
    assert "not a terminal" in capsys.readouterr().out
    assert ran == [], "built without an answer"
    assert SHEEP.fix_nvram_creator([Check("nvram-creator", OK, "x", scope="e2e")]) is None


def test_fix_creator_builds_only_on_yes(monkeypatch):
    stale = [Check("nvram-creator", FAIL, "stale", scope="e2e")]
    ran = []
    monkeypatch.setattr(readiness_e2e, "missing_creator_tools", lambda: [])
    monkeypatch.setattr(sys, "stdin", _Tty(True))
    monkeypatch.setattr(SHEEP.subprocess, "run",
                        lambda argv, **k: ran.append(argv) or types.SimpleNamespace(returncode=0))
    rechecked = Check("nvram-creator", OK, "rebuilt", scope="e2e")
    monkeypatch.setattr(readiness_e2e, "check_nvram_creator", lambda: rechecked)
    monkeypatch.setattr("builtins.input", lambda *_: "n")
    assert SHEEP.fix_nvram_creator(stale) is None and ran == []
    monkeypatch.setattr("builtins.input", lambda *_: "y")
    assert SHEEP.fix_nvram_creator(stale) is rechecked
    assert ran == [["pnpm", "install", "--frozen-lockfile"],
                   ["make", "-C", "SheepShaver", "nvram-creator"]]
