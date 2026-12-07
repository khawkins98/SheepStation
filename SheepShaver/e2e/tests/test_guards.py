"""Offline unit tests for sse2e/guards.py (all 5 detectors, pipeline, & bundle capture)."""
from __future__ import annotations

import ast
import json
from pathlib import Path
from types import SimpleNamespace

import pytest
from PIL import Image

from sse2e import guards, guest_software_update as gsu, modal_alert, repair, uidump

FIX = Path(__file__).parent / "fixtures"
E2E = Path(__file__).resolve().parents[1]


def _load_snap(name: str) -> uidump.Snapshot:
    return uidump.Snapshot(json.loads((FIX / name).read_text()))


def _repair_snapshot(*, completed: bool) -> uidump.Snapshot:
    return uidump.Snapshot({
        "backend": "A",
        "modalActive": True,
        "frontWindowIndex": 0,
        "windows": [{
            "index": 0,
            "title": "",
            "windowClass": "dialog",
            "isDialog": True,
            "active": True,
            "visible": True,
            "collapsed": False,
            "contentBounds": {"left": 88, "top": 45, "right": 550, "bottom": 300},
            "structBounds": {"left": 88, "top": 45, "right": 550, "bottom": 300},
            "items": [
                {
                    "index": 1,
                    "type": "staticText",
                    "text": "Your computer was not shut down properly. Disk First Aid is checking your hard disk.",
                    "rect": {"left": 166, "top": 84, "right": 520, "bottom": 112},
                },
                {
                    "index": 2,
                    "type": "button",
                    "text": "Done" if completed else "Stop",
                    "default": True,
                    "enabled": True,
                    "actionable": True,
                    "rect": {"left": 468, "top": 250, "right": 532, "bottom": 277},
                },
            ],
        }],
    })


def test_layer2_modules_respect_downward_import_boundary():
    """Layer 2 modules must never import run_* scripts or Layer 3/4 modules."""
    forbidden_prefixes = ("run_",)
    forbidden_sse2e = {"session", "driver", "menus", "finder", "file_dialog", "journey"}
    for mod_name in ("failure_bundle.py", "guards.py", "waits.py"):
        tree = ast.parse((E2E / "sse2e" / mod_name).read_text())
        for node in ast.walk(tree):
            if isinstance(node, ast.Import):
                for alias in node.names:
                    assert not alias.name.startswith(forbidden_prefixes), (mod_name, alias.name)
            elif isinstance(node, ast.ImportFrom):
                mod = node.module or ""
                assert not mod.startswith(forbidden_prefixes), (mod_name, mod)
                for alias in node.names:
                    assert alias.name not in forbidden_sse2e, (mod_name, alias.name)


# ---- 1. DSErrCode [$AF0] guard --------------------------------------------

def test_dserr_guard_ignores_0000_to_ffff_init_and_fails_on_nonzero_codes():
    init_log = (
        "[UI-AUTH] AF0-LIVE t_ms=0 phase=0 from=none to=0000\n"
        "[UI-AUTH] AF0-LIVE t_ms=3500 phase=0 from=0000 to=ffff\n"
        "[UI-AUTH] AF0-LIVE HOLD t_ms=6000 phase=0 value=ffff samples=100\n"
        "[UI-AUTH] AF0-LIVE t_ms=21000 phase=0 from=ffff to=0000\n"
    )
    assert guards.check_dserr(guards.GuardContext(log_text=init_log)) == []

    for code, name in [
        ("0002", "dsAddressErr"),
        ("0003", "dsIllInstErr"),
        ("000a", "dsLineFErr"),
        ("000b", "dsMiscErr"),
    ]:
        bad_log = init_log + f"[UI-AUTH] AF0-LIVE t_ms=25000 phase=1 from=0000 to={code}\n"
        findings = guards.check_dserr(guards.GuardContext(log_text=bad_log))
        assert len(findings) == 1
        assert findings[0].severity == "fatal"
        assert findings[0].verdict_class == "FAIL"
        assert findings[0].code == "dserr-nonzero"
        assert code in findings[0].details["codes"]
        assert name in findings[0].message


def test_dserr_guard_reads_bytes_receipt_and_require_measured():
    bytes_err = "[UI-AUTH] BYTES field=candidate_AF0 address=00000af0 length=2 status=1 domain=1 hex=000a\n"
    findings = guards.check_dserr(guards.GuardContext(log_text=bytes_err))
    assert len(findings) == 1 and findings[0].details["codes"] == ["000a"]

    unmeasured = guards.check_dserr(guards.GuardContext(log_text=""), require_measured=True)
    assert len(unmeasured) == 1
    assert unmeasured[0].severity == "refusal"
    assert unmeasured[0].verdict_class == "UNMEASURED"


# ---- 2. Blocking modal alert guard ----------------------------------------

def test_modal_alert_guard_catches_modeless_wdef_stop_alert_and_passes_idle():
    # Fixture has modality="modeless", modalActive=False, yet isDialog=True + OK button.
    stop_snap = _load_snap("uidump-vm-not-enough-alert.json")
    findings = guards.check_modal_alert(guards.GuardContext(snapshot=stop_snap))
    assert len(findings) == 1
    assert findings[0].guard == "modal_alert"
    assert findings[0].severity == "fatal"
    assert findings[0].code == "modal-awaiting-input"
    assert "Virtual Memory" in findings[0].message

    idle_snap = _load_snap("uidump-finder-desktop-idle.json")
    assert guards.check_modal_alert(guards.GuardContext(snapshot=idle_snap)) == []


def test_modal_alert_guard_honors_known_modal_rules():
    stop_snap = _load_snap("uidump-vm-not-enough-alert.json")
    rule = modal_alert.KnownModal(
        name="vm-not-enough",
        button="OK",
        text_contains=("not enough Virtual Memory",),
    )
    assert guards.check_modal_alert(
        guards.GuardContext(snapshot=stop_snap), known_rules=(rule,), ignore_known=True
    ) == []

    # Live dismissal path: raises ModalUnmeasured when dismissal cannot confirm closure -> refusal.
    class UnclosingVnc:
        def set_guest_geometry(self, _w, _h):
            pass

        def held_click(self, _x, _y, settle=1.0):
            pass

    from unittest.mock import patch

    with patch.object(modal_alert, "dismiss_known", side_effect=modal_alert.ModalUnmeasured("still open")):
        unclosed = guards.check_modal_alert(
            guards.GuardContext(snapshot=stop_snap, vnc=UnclosingVnc(), dump_dir=Path("/unused")),
            known_rules=(rule,),
            dismiss_known=True,
        )
    assert len(unclosed) == 1
    assert unclosed[0].severity == "refusal"
    assert unclosed[0].verdict_class == "UNMEASURED"
    assert unclosed[0].code == "modal-dismiss-failed"


# ---- 3. System / Notification Manager alert guard -------------------------

def test_system_alert_guard_composes_nm_trace_queue_log_and_snapshot():
    on_log = (FIX / "boot-922-native-on-nm-trace-excerpt.txt").read_text()
    off_log = (FIX / "boot-922-native-off-nm-trace-excerpt.txt").read_text()

    hit = guards.check_system_alert(
        guards.GuardContext(log_text=on_log, phase="shutdown"),
        nm_reader="trace",
    )
    assert len(hit) == 1
    assert hit[0].severity == "fatal"
    assert hit[0].verdict_class == "FAIL"
    assert "AppleTalk connection" in hit[0].message

    # Same log in report mode is non-blocking warning; in off mode it is empty.
    rep = guards.check_system_alert(
        guards.GuardContext(log_text=on_log, phase="shutdown"),
        mode="report",
        nm_reader="trace",
    )
    assert len(rep) == 1 and not rep[0].is_blocking and rep[0].verdict_class == "WARNING"
    assert guards.check_system_alert(
        guards.GuardContext(log_text=on_log, phase="shutdown"),
        mode="off",
        nm_reader="trace",
    ) == []

    # Clean boot with live NM trace witness passes.
    assert guards.check_system_alert(
        guards.GuardContext(log_text=off_log, phase="shutdown"),
        nm_reader="trace",
    ) == []

    # Snapshot dialog with NO buttons (modal_alert misses it, system_alert catches it).
    buttonless = uidump.Snapshot({
        "backend": "A",
        "frontWindowIndex": 0,
        "windows": [{
            "index": 0,
            "title": "Background Notice",
            "windowClass": "dialog",
            "isDialog": True,
            "active": True,
            "visible": True,
            "contentBounds": {"left": 10, "top": 10, "right": 200, "bottom": 100},
            "structBounds": {"left": 10, "top": 10, "right": 200, "bottom": 100},
            "items": [],
        }],
    })
    assert guards.check_modal_alert(guards.GuardContext(snapshot=buttonless)) == []
    snap_hit = guards.check_system_alert(guards.GuardContext(snapshot=buttonless))
    assert len(snap_hit) == 1 and snap_hit[0].code == "system-alert"
    # Allow title clears it.
    assert guards.check_system_alert(
        guards.GuardContext(snapshot=buttonless), allow_titles=("Background Notice",)
    ) == []


def test_system_alert_guard_honors_allowlist_and_nm_queue():
    ready = "[READY] desktop settled frontApp='Finder' menubar=20 modal=0 ticks=906 (15.1s)"
    pre = "[APP] frontApp='Finder' modal=0 win=0x9e0190 title='Mac OS 9.2.2' ticks=782"
    assistant = "[APP] frontApp='Mac OS Setup Assistant' modal=1 win=0x1 title='' ticks=5000"
    stop = "[BOOT] host shutdown requested — ADB Power key down"
    log_ok = "\n".join([
        "[NM-QUEUE] identity=verified handler=0020be90 routine=0020bd94 hdr=00085700",
        pre, ready, assistant,
        "[NM-QUEUE] request polls=10 records=0 alerts=0 seen=1",
        stop,
    ])
    assert guards.check_system_alert(
        guards.GuardContext(log_text=log_ok, phase="shutdown", profile="newworld-e2e-v0228")
    ) == []


# ---- 4. Disk First Aid completed repair guard -----------------------------

def test_disk_repair_guard_detects_structural_and_visual_fallback_and_stuck(tmp_path, monkeypatch):
    completed = _repair_snapshot(completed=True)
    active = _repair_snapshot(completed=False)

    assert guards.check_disk_repair(guards.GuardContext(snapshot=active)) == []
    findings = guards.check_disk_repair(guards.GuardContext(snapshot=completed))
    assert len(findings) == 1
    assert findings[0].code == "disk-repair-completed"
    assert "NS_AUTO_CONFIRM_REPAIR" in findings[0].message

    # Visual 640x480 pHash fallback when UIDUMP is unavailable.
    frame = tmp_path / "repair.png"
    Image.new("RGB", (640, 480), (200, 200, 200)).save(frame)
    monkeypatch.setattr(repair, "is_completed_disk_repair_frame", lambda p, **_kw: p == frame)
    vis = guards.check_disk_repair(guards.GuardContext(screenshot_path=frame))
    assert len(vis) == 1 and vis[0].details["source"] == "visual-640x480"

    # auto_dismiss delegates to repair.check_and_dismiss and escalates DiskRepairStuckError.
    monkeypatch.setattr(repair.uidump, "snapshot", lambda *_a, **_k: completed)

    class FakeVnc:
        def capture(self, p):
            Image.new("RGB", (640, 480), (200, 200, 200)).save(p)

        def key(self, _name):
            pass

        def held_click(self, _x, _y):
            pass

    runner = SimpleNamespace(dump_dir=tmp_path)
    ctx = guards.GuardContext(
        snapshot=None,
        runner=runner,
        vnc=FakeVnc(),
        artifacts_dir=tmp_path,
    )
    for _ in range(repair.MAX_DISMISS_ATTEMPTS):
        dismissed = guards.check_disk_repair(ctx, auto_dismiss=True)
        assert len(dismissed) == 1
        assert dismissed[0].code == "disk-repair-host-dismissed"
        assert "NS_AUTO_CONFIRM_REPAIR" in dismissed[0].message

    stuck = guards.check_disk_repair(ctx, auto_dismiss=True)
    assert len(stuck) == 1
    assert stuck[0].severity == "fatal"
    assert stuck[0].code == "disk-repair-stuck"


# ---- 5. Scheduled Software Update stall guard -----------------------------

def test_software_update_guard_classifies_stall_as_unmeasured_and_refuses_dserr():
    stall_log = "\n".join([
        "[READY] desktop settled frontApp='Finder' menubar=20 modal=0 ticks=2042 (34.0s)",
        f"[APP] frontApp='{gsu.ENGINE}' modal=0 win=0xec4d000 title='' ticks=3786",
        "[BOOT] host shutdown requested — ADB Power key down",
        "[POWER-RECEIPT] when=request kind=shutdown t=+0.0s phase=6 KeyMap=00 mods=none AF0=0000 verdict=none fw=0ec4d000 app='Finder'",
        "[BOOT] dialog cleared; awaiting guest OP_POWEROFF",
        f"[POWER-RECEIPT] when=confirmed+20s kind=shutdown t=+20.0s phase=6 KeyMap=00 mods=none AF0=0000 verdict=none fw=0ec4d000 app='{gsu.ENGINE}'",
    ])
    findings = guards.check_software_update(
        guards.GuardContext(log_text=stall_log, timed_out=True, exit_code=None)
    )
    assert len(findings) == 1
    assert findings[0].severity == "refusal"
    assert findings[0].verdict_class == "UNMEASURED"
    assert findings[0].code == "UNMEASURED(guest-software-update-running)"

    # Nonzero $AF0 vetoes the Software Update excuse.
    err_log = stall_log.replace("AF0=0000", "AF0=000a")
    assert guards.check_software_update(
        guards.GuardContext(log_text=err_log, timed_out=True, exit_code=None)
    ) == []


# ---- Pipeline composition & failure-bundle capture on trip ----------------

def test_pipeline_enforce_captures_failure_bundle_before_raising(tmp_path):
    pipeline = guards.default_pipeline()
    stop_snap = _load_snap("uidump-vm-not-enough-alert.json")
    bad_log = (
        "[READY] desktop settled frontApp='Finder' menubar=20 modal=0 ticks=900 (15.0s)\n"
        "[UI-AUTH] AF0-LIVE t_ms=100 phase=0 from=0000 to=ffff\n"
        "[UI-AUTH] AF0-LIVE t_ms=500 phase=0 from=ffff to=0000\n"
        "[UI-AUTH] AF0-LIVE t_ms=9000 phase=1 from=0000 to=000a\n"
    )
    ctx = guards.GuardContext(
        step="boot_to_desktop",
        snapshot=stop_snap,
        log_text=bad_log,
        artifacts_dir=tmp_path,
        lease={"emu_pid": 4242, "start": "1732946400", "rundir": "/tmp/ss-slot-2/runs/r1"},
    )

    with pytest.raises(guards.GuardTrippedError) as caught:
        pipeline.enforce(ctx)

    exc = caught.value
    assert exc.verdict_class == "FAIL"
    assert exc.primary.guard == "dserr"
    assert any(f.guard == "modal_alert" for f in exc.findings)
    assert exc.bundle is not None
    assert exc.bundle.bundle_json_path.is_file()
    meta = json.loads(exc.bundle.bundle_json_path.read_text())
    assert meta["dserr"] == {"status": "error", "codes": ["000a"]}
    assert meta["lease"]["emu_pid"] == 4242
    assert meta["artifacts"]["uidump_text"]["present"] is True
    assert meta["artifacts"]["log_slice"]["present"] is True


def test_pipeline_enforce_passes_clean_state_without_writing_bundle(tmp_path):
    pipeline = guards.default_pipeline()
    idle_snap = _load_snap("uidump-finder-desktop-idle.json")
    clean_log = (
        "[READY] desktop settled frontApp='Finder' menubar=20 modal=0 ticks=900 (15.0s)\n"
        "[APP] frontApp='Finder' modal=0 win=0x10 title='Desktop' ticks=901\n"
        "[UI-AUTH] AF0-LIVE t_ms=100 phase=0 from=0000 to=ffff\n"
        "[UI-AUTH] AF0-LIVE t_ms=500 phase=0 from=ffff to=0000\n"
    )
    findings = pipeline.enforce(
        guards.GuardContext(
            step="idle_check",
            snapshot=idle_snap,
            log_text=clean_log,
            artifacts_dir=tmp_path,
        )
    )
    assert findings == []
    assert not (tmp_path / "failure-bundles").exists()


def test_system_alert_allows_transient_empty_windows_live_but_refuses_shutdown():
    empty_snap = uidump.Snapshot({"backend": "A", "windows": []})
    assert guards.check_system_alert(guards.GuardContext(snapshot=empty_snap, phase="live")) == []

    # Explicit require_snapshot=True still refuses empty windows even during live phase.
    req = guards.check_system_alert(
        guards.GuardContext(snapshot=empty_snap, phase="live"),
        require_snapshot=True,
    )
    assert len(req) == 1
    assert req[0].verdict_class == "UNMEASURED"
    assert req[0].code == "system-alert-unmeasured"

    # Shutdown phase refuses empty windows as UNMEASURED.
    shutdown_log = (
        "[NM-QUEUE] identity=verified handler=0020be90 routine=0020bd94 hdr=00085700\n"
        "[READY] desktop settled frontApp='Finder' menubar=20 modal=0 ticks=906 (15.1s)\n"
        "[APP] frontApp='Finder' modal=0 win=0x1 title='Desktop' ticks=910\n"
        "[NM-QUEUE] request polls=1 records=0 alerts=0 seen=0\n"
        "[BOOT] host shutdown requested\n"
    )
    shut = guards.check_system_alert(
        guards.GuardContext(
            snapshot=empty_snap,
            log_text=shutdown_log,
            phase="shutdown",
            profile="newworld-e2e-v0228",
        )
    )
    assert len(shut) == 1
    assert shut[0].verdict_class == "UNMEASURED"
    assert shut[0].code == "system-alert-unmeasured"


def test_system_alert_and_default_pipeline_honor_allow_allow_titles_and_since_line():
    from sse2e import system_alert

    idle_snap = _load_snap("uidump-finder-desktop-idle.json")
    log_with_prior_modal = "\n".join([
        "[APP] frontApp='Finder' modal=0 win=0x1 title='Desktop' ticks=100",
        "[READY] desktop settled frontApp='Finder' menubar=20 modal=0 ticks=900 (15.0s)",
        "[APP] frontApp='SimpleText' modal=1 win=0x2 title='Save' ticks=950",
        "[APP] frontApp='Finder' modal=0 win=0x1 title='Desktop' ticks=960",
    ])

    # Without since_line or allow, the prior modal trips default_pipeline().
    with pytest.raises(guards.GuardTrippedError) as tripped:
        guards.default_pipeline().enforce(
            guards.GuardContext(snapshot=idle_snap, log_text=log_with_prior_modal)
        )
    assert tripped.value.primary.guard == "system_alert"

    # With since_line past the prior modal, subsequent waits pass cleanly.
    assert guards.default_pipeline(since_line=3).enforce(
        guards.GuardContext(snapshot=idle_snap, log_text=log_with_prior_modal)
    ) == []
    assert guards.default_pipeline().enforce(
        guards.GuardContext(snapshot=idle_snap, log_text=log_with_prior_modal, since_line=3)
    ) == []

    # A new modal at or after since_line still trips.
    with_new_modal = (
        log_with_prior_modal
        + "\n[APP] frontApp='SimpleText' modal=1 win=0x3 title='Error' ticks=990"
    )
    with pytest.raises(guards.GuardTrippedError):
        guards.default_pipeline(since_line=3).enforce(
            guards.GuardContext(snapshot=idle_snap, log_text=with_new_modal)
        )

    # allow and allow_titles on default_pipeline() clear matching modals in log & snapshot.
    assert guards.default_pipeline(
        allow=(*system_alert.ALLOWLIST, system_alert.Allowed("SimpleText", "Save", "expected"))
    ).enforce(guards.GuardContext(snapshot=idle_snap, log_text=log_with_prior_modal)) == []

    assert guards.default_pipeline(allow_titles=("Save",)).enforce(
        guards.GuardContext(snapshot=idle_snap, log_text=log_with_prior_modal)
    ) == []


def test_modal_and_disk_repair_fallback_to_session_and_skip_stale_snapshot_in_enforce(
    tmp_path, monkeypatch
):
    stop_snap = _load_snap("uidump-vm-not-enough-alert.json")
    rule = modal_alert.KnownModal(
        name="vm-not-enough",
        button="OK",
        text_contains=("not enough Virtual Memory",),
    )

    class FakeVnc:
        def capture(self, p):
            Image.new("RGB", (640, 480), (200, 200, 200)).save(p)

        def key(self, _name):
            pass

        def held_click(self, _x, _y, settle=1.0):
            pass

    seen_args = []

    def fake_dismiss(vnc, dump_dir, rules, snap=None):
        seen_args.append((vnc, dump_dir, rules, snap))
        return modal_alert.Dismissal(rule, modal_alert.classify(snap), (300, 200), 2)

    monkeypatch.setattr(modal_alert, "dismiss_known", fake_dismiss)
    session = SimpleNamespace(vnc=FakeVnc(), dump_dir=tmp_path)
    modal_findings = guards.check_modal_alert(
        guards.GuardContext(snapshot=stop_snap, session=session),
        known_rules=(rule,),
        dismiss_known=True,
    )
    assert len(modal_findings) == 1
    assert modal_findings[0].code == "modal-known-dismissed"
    assert seen_args[0][0] is session.vnc
    assert seen_args[0][1] == tmp_path

    # DiskRepairGuard(auto_dismiss=True) resolves runner/vnc from session and prevents
    # downstream ModalAlertGuard/SystemAlertGuard from tripping FAIL on stale snapshot.
    completed = _repair_snapshot(completed=True)
    monkeypatch.setattr(repair.uidump, "snapshot", lambda *_a, **_k: completed)
    pipeline = guards.default_pipeline(auto_dismiss_repair=True)
    findings = pipeline.enforce(
        guards.GuardContext(
            step="boot_repair",
            snapshot=completed,
            session=session,
            artifacts_dir=tmp_path,
        )
    )
    assert [f.code for f in findings] == ["disk-repair-host-dismissed"]
    assert not findings[0].is_blocking
    assert not (tmp_path / "failure-bundles").exists()
