"""sse2e/fast_path.py: the shared `[JIT-FASTPATH]` receipt every e2e runner records (#3175).

Lines are real: LIVE from the 2026-11-19 installed-target default run (#3194 F4, 9.2.2, v02.28,
queue reader), OFF from the 2026-11-20 `make e2e` positive-control run with NS_NM_TRACE armed
(/Users/Shared/macemu/dumps/standard-install-baseline-3110/e2e-fastpath-3175-r1/).
"""
import ast
from pathlib import Path

from sse2e import fast_path

E2E_DIR = Path(__file__).resolve().parents[1]

# Runners that do not directly execute/observe a SheepShaver boot log: either
# QEMU-only oracle harnesses, a generic subprocess wrapper, or pure orchestrators
# whose child runners already record `[JIT-FASTPATH]` via `sse2e.fast_path`.
EXCLUDED_RUNNERS: dict[str, str] = {
    "run_appleworks_ab.py": "Delegates every boot to run_appleworks_smoke.py",
    "run_audio_922.py": "Delegates every boot to run_newworld.py",
    "run_golden_path.py": "Delegates every step to child SheepShaver runners",
    "run_installer_canary.py": "Delegates every boot to run_native_atapi_install.py",
    "run_phase_attempt.py": "Generic subprocess wrapper around an arbitrary target command",
    "run_photoshop_ab.py": "Delegates every boot to run_photoshop_smoke.py",
    "run_qemu_922_visual_route.py": "QEMU mac99 oracle runner (no SheepShaver binary)",
    "run_qemu_memory_persistence.py": "QEMU mac99 oracle runner (no SheepShaver binary)",
    "run_qemu_q1a_feasibility.py": "QEMU mac99 oracle runner (no SheepShaver binary)",
    "run_siliconsheep_webview.py": "Delegates every boot to SheepStation child runners",
    "run_uidump_live_items.py": "Delegates every boot to run_native_atapi_install.py",
    "run_webview_variation.py": "Runs pnpm exec wdio run test/webview/wdio.conf.ts directly",
}


def _fast_path_wiring(path: Path) -> tuple[bool, bool, bool]:
    """Return (imports_fast_path, calls_receipts, has_private_exit_prefix) via AST.

    Also recognizes runners that delegate lifecycle + receipts to ``sse2e.app_runner``
    (calling ``run_app_workload`` or ``run_app_cli``), provided ``sse2e/app_runner.py``
    itself directly wires ``fast_path.receipts(..., runner=...)``.
    """
    tree = ast.parse(path.read_text(encoding="utf-8"), filename=str(path))
    aliases: set[str] = set()
    dotted_imported = False
    app_runner_aliases: set[str] = set()
    app_runner_dotted = False
    app_runner_fn_aliases: set[str] = set()
    in_sse2e = path.parent.name == "sse2e"
    for node in ast.walk(tree):
        if isinstance(node, ast.ImportFrom) and (
            node.module == "sse2e" or (in_sse2e and node.level == 1 and node.module is None)
        ):
            for alias in node.names:
                if alias.name == "fast_path":
                    aliases.add(alias.asname or alias.name)
                elif alias.name == "app_runner":
                    app_runner_aliases.add(alias.asname or alias.name)
        elif isinstance(node, ast.ImportFrom) and node.module == "sse2e.app_runner":
            for alias in node.names:
                if alias.name in ("run_app_workload", "run_app_cli"):
                    app_runner_fn_aliases.add(alias.asname or alias.name)
        elif isinstance(node, ast.Import):
            for alias in node.names:
                if alias.name == "sse2e.fast_path":
                    if alias.asname:
                        aliases.add(alias.asname)
                    else:
                        dotted_imported = True
                elif alias.name == "sse2e.app_runner":
                    if alias.asname:
                        app_runner_aliases.add(alias.asname)
                    else:
                        app_runner_dotted = True

    receipts_calls = 0
    receipts_with_runner = 0
    delegated_calls = 0
    has_private_prefix = False
    for node in ast.walk(tree):
        if isinstance(node, ast.Call):
            if isinstance(node.func, ast.Attribute):
                value = node.func.value
                if node.func.attr == "receipts":
                    is_fast_path_call = (
                        (isinstance(value, ast.Name) and value.id in aliases)
                        or (dotted_imported and isinstance(value, ast.Attribute)
                            and value.attr == "fast_path"
                            and isinstance(value.value, ast.Name)
                            and value.value.id == "sse2e")
                    )
                    if is_fast_path_call:
                        receipts_calls += 1
                        if any(kw.arg == "runner" for kw in node.keywords):
                            receipts_with_runner += 1
                elif node.func.attr in ("run_app_workload", "run_app_cli"):
                    is_app_runner_call = (
                        (isinstance(value, ast.Name) and value.id in app_runner_aliases)
                        or (app_runner_dotted and isinstance(value, ast.Attribute)
                            and value.attr == "app_runner"
                            and isinstance(value.value, ast.Name)
                            and value.value.id == "sse2e")
                    )
                    if is_app_runner_call:
                        delegated_calls += 1
            elif isinstance(node.func, ast.Name) and node.func.id in app_runner_fn_aliases:
                delegated_calls += 1
        elif (isinstance(node, ast.Constant) and isinstance(node.value, str)
              and fast_path.EXIT_PREFIX in node.value):
            has_private_prefix = True

    direct_imported = bool(aliases) or dotted_imported
    direct_called = receipts_calls > 0 and receipts_with_runner == receipts_calls
    delegated_imported = bool(app_runner_aliases) or app_runner_dotted or bool(app_runner_fn_aliases)
    delegated_called = delegated_calls > 0
    return (
        direct_imported or delegated_imported,
        direct_called or delegated_called,
        has_private_prefix,
    )


LIVE = ("[JIT-FASTPATH] when=exit state=LIVE probe_hits=351526272 probe_miss_mask=9087886 "
        "mask_miss_pct=2.5 held_now=none held_while_off=none off_checks=0")
OFF = ("[JIT-FASTPATH] when=exit state=OFF probe_hits=0 probe_miss_mask=143897365 "
       "mask_miss_pct=100.0 held_now=NM_TRACE held_while_off=NM_TRACE off_checks=6: a dispatch "
       "observer is armed, so every JIT block returns to the C dispatcher and the inline jump "
       "cache cannot hit; the guest runs slower than the product does.  Do not use this run as a "
       "speed baseline.  Bit names: ns_dispatch_observe.h; see SheepShaver/docs/DIAGNOSTICS.md "
       '"JIT fast path"')
HB_WARN = ("[JIT-FASTPATH] WARN state=OFF when=hb held=NM_TRACE probe_hits=0 "
           "probe_miss_mask=1000")


def test_live_run_is_recorded_and_silent(capsys):
    record = fast_path.receipts("[READY] desktop settled\n" + LIVE + "\n", runner="make e2e")
    assert record == {"jitFastPathLine": LIVE, "jitFastPathState": "LIVE", "jitFastPathHeld": []}
    assert capsys.readouterr().err == ""


def test_off_run_names_the_held_bit_and_says_so_on_stderr(capsys):
    record = fast_path.receipts(HB_WARN + "\n" + OFF + "\n", runner="make e2e")
    assert record["jitFastPathState"] == "OFF"
    assert record["jitFastPathHeld"] == ["NM_TRACE"]
    assert record["jitFastPathLine"] == OFF        # the exit line, never the heartbeat WARN
    err = capsys.readouterr().err
    assert err.startswith("make e2e JIT fast path was OFF for this run:")
    assert "not a speed baseline" in err and "held_now=NM_TRACE" in err


def test_off_by_design_is_recorded_and_still_printed(capsys):
    record = fast_path.receipts(OFF, runner="WP3 stage 1", expected_off="NS_NM_TRACE: reason")
    assert record["jitFastPathOffByDesign"] == "NS_NM_TRACE: reason"
    assert "OFF for this run by design (NS_NM_TRACE: reason)" in capsys.readouterr().err


def test_missing_line_is_none_never_live(capsys):
    """A binary that predates the line, or a process killed before exit, is not 'live'."""
    for text in ("", "[READY] desktop settled\n", HB_WARN + "\n"):
        record = fast_path.receipts(text, runner="x")
        assert record == {"jitFastPathLine": None, "jitFastPathState": None,
                          "jitFastPathHeld": None}
    assert capsys.readouterr().err == ""


def test_last_exit_line_wins_and_other_prefixes_are_ignored():
    text = "\n".join([LIVE, "[OTHER] [JIT-FASTPATH] when=exit state=LIVE", OFF])
    assert fast_path.exit_line(text) == OFF
    assert fast_path.exit_line("  " + LIVE) is None


def test_fast_path_wiring_checker_distinguishes_valid_and_broken_runners(tmp_path):
    good = tmp_path / "run_good.py"
    good.write_text("from sse2e import fast_path\nfast_path.receipts('x', runner='good')\n")
    assert _fast_path_wiring(good) == (True, True, False)

    missing_call = tmp_path / "run_missing_call.py"
    missing_call.write_text("from sse2e import fast_path\n")
    assert _fast_path_wiring(missing_call) == (True, False, False)

    missing_runner = tmp_path / "run_missing_runner.py"
    missing_runner.write_text("from sse2e import fast_path\nfast_path.receipts('x')\n")
    assert _fast_path_wiring(missing_runner) == (True, False, False)

    private_parser = tmp_path / "run_private.py"
    private_parser.write_text(
        "from sse2e import fast_path\n"
        "MARKER = '[JIT-FASTPATH] when=exit '\n"
        "fast_path.receipts('x', runner='p')\n"
    )
    assert _fast_path_wiring(private_parser) == (True, True, True)

    delegated = tmp_path / "run_delegated.py"
    delegated.write_text("from sse2e import app_runner\napp_runner.run_app_workload(spec, art)\n")
    assert _fast_path_wiring(delegated) == (True, True, False)

    delegated_unused = tmp_path / "run_delegated_unused.py"
    delegated_unused.write_text("from sse2e import app_runner\n")
    assert _fast_path_wiring(delegated_unused) == (True, False, False)


def test_all_e2e_runners_wire_fast_path_or_are_explicitly_excluded():
    """Every SheepShaver e2e runner records [JIT-FASTPATH] via sse2e.fast_path (#3221)."""
    assert _fast_path_wiring(E2E_DIR / "sse2e" / "app_runner.py") == (True, True, False)

    runners = sorted(E2E_DIR.glob("run_*.py"))
    names = {path.name for path in runners}

    stale = sorted(set(EXCLUDED_RUNNERS) - names)
    assert not stale, f"EXCLUDED_RUNNERS lists nonexistent files: {stale}"
    assert all(reason.strip() for reason in EXCLUDED_RUNNERS.values())

    unwired: list[str] = []
    private_parsers: list[str] = []
    misclassified_excluded: list[str] = []
    for path in runners:
        imported, called, private = _fast_path_wiring(path)
        if private:
            private_parsers.append(path.name)
        if path.name in EXCLUDED_RUNNERS:
            if imported or called:
                misclassified_excluded.append(path.name)
        else:
            if not (imported and called):
                unwired.append(f"{path.name} (import={imported}, call={called})")

    assert not unwired, f"Eligible runners missing sse2e.fast_path.receipts(): {unwired}"
    assert not private_parsers, f"Runners with private [JIT-FASTPATH] parser: {private_parsers}"
    assert not misclassified_excluded, (
        f"Excluded runners unexpectedly reference sse2e.fast_path: {misclassified_excluded}"
    )
