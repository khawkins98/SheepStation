"""#3011: guest Software Update schedule reader/editor and Shut Down stall classifier."""
from __future__ import annotations

import datetime as dt
import struct
import sys
from pathlib import Path

import pytest

E2E = Path(__file__).resolve().parents[1]
if str(E2E) not in sys.path:
    sys.path.insert(0, str(E2E))

import run_apps_922  # noqa: E402
from sse2e import guest_software_update as gsu  # noqa: E402

# Byte-exact records read from real disks (2026-11-15, offline, clones only).
APPS = bytes.fromhex("0000c000002007ea0007001e00120007000c0005")   # Thu 2026-07-30 18:07:12
G1 = bytes.fromhex("0000c000004007ea000b00060012002900180006")     # Fri 2026-11-06 18:41:24

READY = "[READY] desktop settled frontApp='Finder' menubar=20 modal=0 ticks=2042 (34.0s)"
REQUEST = "[BOOT] host shutdown requested — ADB Power key down"
CLEARED = "[BOOT] dialog cleared; awaiting guest OP_POWEROFF"


def app(name: str, ticks: int = 3000) -> str:
    return f"[APP] frontApp='{name}' modal=0 win=0xec4d000 title='' ticks={ticks}"


def receipt(when: str, name: str, af0: str = "0000") -> str:
    return (f"[POWER-RECEIPT] when={when} kind=shutdown t=+0.0s phase=6 KeyMap=00 mods=none "
            f"AF0={af0} verdict=none fw=0ec4d000 app='{name}'")


def stalled_with_engine() -> str:
    """A stall whose Engine was still being scheduled after the request (every recorded stall)."""
    return "\n".join([app(gsu.ENGINE, 100), READY, app(gsu.SCHEDULER, 3242),
                      app(gsu.ENGINE, 3786), app("Finder", 3788), REQUEST,
                      receipt("request", "Control Strip Extension"), CLEARED,
                      receipt("confirmed+20s", gsu.ENGINE)])


FIXTURES = E2E / "testdata" / "guest_software_update"


def excused(log: str, *, code=None, timed_out: bool = True, dserr=None):
    """The shared predicate's answer as the lanes use it: OUTCOME or None (lane FAIL stands)."""
    ex = gsu.stall_excuse(log, timed_out=timed_out, exit_code=code, dserr_status=dserr)
    return gsu.OUTCOME if ex.granted else None


def fixture(name: str) -> str:
    return (FIXTURES / f"{name}.txt").read_text()  # .txt: the repo ignores *.log


# ----------------------------------------------------------------------- schedule decode


def test_record_decodes_the_measured_rule():
    apps, g1 = gsu.parse_record(APPS), gsu.parse_record(G1)
    assert apps.days == ["Sat"] and apps.stamp == dt.datetime(2026, 7, 30, 18, 7, 12)
    assert g1.days == ["Sun"]
    # Measured on the productivity disk (#3011): fires Sat 18:30, not Thu 20:00, not Sat 18:00,
    # not Sun 20:00; and on 2026-11-14 at 19:47 but not 15:06 or 12:00.
    assert apps.fires_at(dt.datetime(2026, 11, 14, 18, 30))
    assert apps.fires_at(dt.datetime(2026, 11, 14, 19, 47))
    for no in [(2026, 11, 12, 20), (2026, 11, 14, 18), (2026, 11, 15, 20), (2026, 11, 14, 12),
               (2026, 11, 14, 15, 6)]:
        assert not apps.fires_at(dt.datetime(*no))
    assert not g1.fires_at(dt.datetime(2026, 11, 14, 21))   # 3/3 installed-target passes 11-14
    assert g1.fires_at(dt.datetime(2026, 11, 15, 20))


# First-boot weekday (DateTimeRec.dayOfWeek, Sunday = 1) -> stored mask -> firing day by the
# inferred rule (two weekdays later). Only Thu->Sat and Fri->Sun are VERIFIED by boots; the
# Saturday row is the wrap (bit 7 -> Monday) and the one a strict bits-0..6 check used to refuse.
WEEKDAY_TABLE = [
    (1, "Sun", 0x0002, "Tue"), (2, "Mon", 0x0004, "Wed"), (3, "Tue", 0x0008, "Thu"),
    (4, "Wed", 0x0010, "Fri"), (5, "Thu", 0x0020, "Sat"), (6, "Fri", 0x0040, "Sun"),
    (7, "Sat", 0x0080, "Mon"),
]


@pytest.mark.parametrize("dow,first,mask,fires", WEEKDAY_TABLE)
def test_every_first_boot_weekday_decodes(dow, first, mask, fires):
    # A real first boot on that weekday of the week of 2026-11-15 (Sunday).
    day = dt.date(2026, 11, 15) + dt.timedelta(days=dow - 1)
    assert day.strftime("%a") == first
    raw = struct.pack(">IH7H", 0xc000, mask, day.year, day.month, day.day, 18, 7, 12, dow)
    sched = gsu.parse_record(raw)
    assert sched.days == [fires]
    firing = next(day + dt.timedelta(days=k) for k in range(1, 8)
                  if (day + dt.timedelta(days=k)).strftime("%a") == fires)
    assert sched.fires_at(dt.datetime.combine(firing, dt.time(18, 30)))
    assert not sched.fires_at(dt.datetime.combine(firing, dt.time(18, 0)))
    assert not sched.fires_at(dt.datetime.combine(day, dt.time(20, 0)))


def test_saturday_first_boot_disk_is_editable(tmp_path, monkeypatch):
    sat = struct.pack(">IH7H", 0xc000, 0x0080, 2026, 11, 21, 9, 0, 0, 7)
    image = tmp_path / "clone.dsk"
    image.write_bytes(b"\0" * 64 + sat + b"\0" * 64)
    monkeypatch.setattr(gsu, "_locate", lambda p: (Path(p).read_bytes()[64:84],
                                                   [{"start": 64, "end": 84}]))
    edit = gsu.disable_schedule(image, source=tmp_path / "src.dsk")
    assert edit["changed"] and gsu.parse_record(image.read_bytes()[64:84]).mask == 0


def test_cleared_mask_never_fires():
    off = gsu.parse_record(APPS[:4] + b"\0\0" + APPS[6:])
    assert off.days == [] and not off.fires_at(dt.datetime(2026, 11, 14, 20))


@pytest.mark.parametrize("raw", [APPS[:19], APPS[:4] + b"\x01\x00" + APPS[6:],
                                 APPS[:6] + b"\x00\x00" + APPS[8:]])
def test_malformed_record_is_refused(raw):
    with pytest.raises(gsu.ScheduleError):
        gsu.parse_record(raw)


def _fork(record: bytes) -> bytes:
    """A minimal resource fork holding 'scpp' 1756 = record (same map layout as the real file)."""
    data = struct.pack(">I", len(record)) + record
    doff = 256
    types = struct.pack(">H", 0) + b"scpp" + struct.pack(">HH", 0, 10)
    refs = struct.pack(">hHI", 1756, 0xFFFF, 0) + b"\0\0\0\0"
    rmap = bytearray(28) + types + refs
    struct.pack_into(">HH", rmap, 24, 28, len(rmap))
    moff = doff + len(data)
    head = struct.pack(">IIII", doff, moff, len(data), len(rmap))
    return head + bytes(doff - 16) + data + bytes(rmap)


def test_resource_offset_finds_the_record():
    fork = _fork(APPS)
    offset, length = gsu._resource_offset(fork)
    assert fork[offset:offset + length] == APPS


def test_resource_without_scpp_is_named():
    fork = bytearray(_fork(APPS))
    fork[fork.index(b"scpp")] = ord("x")
    with pytest.raises(gsu.ScheduleError, match="no 'scpp' 1756"):
        gsu._resource_offset(bytes(fork))


def test_disable_refuses_the_source_itself(tmp_path):
    image = tmp_path / "system.dsk"
    image.write_bytes(b"")
    with pytest.raises(gsu.ScheduleError, match="source image"):
        gsu.disable_schedule(image, source=image)


def test_disable_writes_only_the_mask_through_the_located_span(tmp_path, monkeypatch):
    image = tmp_path / "clone.dsk"
    body = bytearray(b"\xAA" * 4096)
    body[1000:1020] = APPS
    image.write_bytes(bytes(body))

    def fake_locate(path):
        raw = Path(path).read_bytes()[1000:1020]
        return raw, [{"start": 1000, "end": 1010}, {"start": 1010, "end": 1020}]

    monkeypatch.setattr(gsu, "_locate", fake_locate)
    edit = gsu.disable_schedule(image, source=tmp_path / "source.dsk")
    after = image.read_bytes()
    assert after[:1000] == body[:1000] and after[1020:] == body[1020:]
    assert after[1000:1020] == APPS[:4] + b"\0\0" + APPS[6:]
    assert edit["changed"] and edit["before"] == APPS.hex()
    assert gsu.summary_token(edit).startswith("su_schedule=disabled-on-clone(sha=")
    # Idempotent: a second pass changes nothing and says so.
    again = gsu.disable_schedule(image, source=tmp_path / "source.dsk")
    assert not again["changed"]
    assert gsu.summary_token(again).startswith("su_schedule=already-off")


# ----------------------------------------------------------------------- stall classifier


def test_stall_with_signature_is_unmeasured_never_pass():
    rep = gsu.scan(stalled_with_engine())
    assert rep.signature and rep.engine_before_request == 1  # the pre-READY sample is ignored
    assert excused(stalled_with_engine()) == gsu.OUTCOME
    assert "PASS" not in gsu.OUTCOME
    assert gsu.OUTCOME.startswith("UNMEASURED(")
    assert gsu.GREP in gsu.explain(rep)


def test_clean_shutdown_keeps_the_lane_verdict_even_with_engine_seen():
    assert excused(stalled_with_engine(), code=0, timed_out=False) is None


def test_stall_without_engine_stays_fail():
    log = "\n".join([READY, app("Finder"), REQUEST, CLEARED])
    rep = gsu.scan(log)
    assert not rep.signature and excused(log) is None
    assert rep.token() == "guest_su=not-seen"


def test_engine_before_ready_only_is_not_the_signature():
    log = "\n".join([app(gsu.ENGINE, 10), READY, REQUEST, CLEARED])
    assert excused(log) is None


def test_stall_before_the_dialog_cleared_stays_fail():
    # Engine running at the request, but the dialog was never confirmed/cleared.
    log = "\n".join([READY, app(gsu.ENGINE), REQUEST, receipt("request", gsu.ENGINE)])
    rep = gsu.scan(log)
    assert rep.engine_after_request == 1 and not rep.dialog_cleared
    assert excused(log) is None


def test_panel_sighting_never_excuses_a_stall():
    # The panel app is not proof the check ended, so it is used only to refuse the excuse.
    log = "\n".join([READY, app(gsu.ENGINE), app(gsu.UI_APP), REQUEST, CLEARED,
                     receipt("confirmed+20s", gsu.ENGINE)])
    rep = gsu.scan(log)
    assert rep.panel_seen_before_request and excused(log) is None
    assert rep.token().startswith("guest_su=panel-seen(")


def test_engine_only_before_the_request_does_not_excuse_a_stall():
    log = "\n".join([READY, app(gsu.ENGINE), app(gsu.ENGINE), REQUEST, CLEARED,
                     receipt("confirmed+20s", "Finder")])
    rep = gsu.scan(log)
    assert rep.engine_before_request == 2 and rep.engine_after_request == 0
    assert not rep.signature and excused(log) is None


@pytest.mark.parametrize("name,expected", [
    # #3012 review constructions: A1 a real stall with every after-request Engine sighting
    # removed; A2 a finished check with its panel sighting removed, then a stall; A3 a finished
    # check (panel seen) then a stall. None may be excused.
    ("A1-engine-early-only", None), ("A2-engine-finished-noui-stall", None),
    ("A3-finished-then-stall", None),
    # Positive controls trimmed from real stalls on this branch (2026-11-15).
    ("st-stall-real", gsu.OUTCOME), ("it-g1-stall-real", gsu.OUTCOME),
])
def test_review_and_real_fixtures(name, expected):
    rep = gsu.scan(fixture(name))
    assert rep.requested and rep.dialog_cleared
    assert excused(fixture(name)) == expected


def test_real_panel_seen_run_powered_off_and_is_labelled():
    rep = gsu.scan(fixture("st-panel-seen-pass"))
    assert rep.token().startswith("guest_su=panel-seen(")
    assert excused(fixture("st-panel-seen-pass"), code=0, timed_out=False) is None


def test_power_receipt_counts_as_after_request_observation():
    log = "\n".join([READY, REQUEST, CLEARED, receipt("confirmed+20s", gsu.ENGINE)])
    rep = gsu.scan(log)
    assert rep.engine_after_request == 1 and rep.signature


def test_presence_receipt_follows_the_log_both_ways():
    # Guards against a receipt that is constantly true or constantly false.
    assert gsu.scan(stalled_with_engine()).engine_seen is True
    assert gsu.scan("\n".join([READY, app("Finder"), REQUEST])).engine_seen is False
    assert gsu.scan(stalled_with_engine()).token().startswith("guest_su=running(engine=1+1")


# ----------------------------------------------------------------------- lane wiring


def test_as_installed_lane_never_edits_the_clone(monkeypatch, tmp_path):
    calls = []
    monkeypatch.setattr(gsu, "disable_schedule", lambda *a, **k: calls.append(a))
    result: dict = {}
    run_apps_922._apply_su_schedule("as-installed", tmp_path / "s", tmp_path / "c", result)
    assert calls == [] and result["su_schedule_edit"] is None
    result["guest_su"] = gsu.scan(stalled_with_engine()).to_dict()
    assert run_apps_922.su_tokens(result).startswith("su_schedule=as-installed guest_su=running")


def test_off_lane_names_the_edit_in_the_verdict_tokens(monkeypatch, tmp_path):
    edit = gsu.receipt(gsu.parse_record(APPS), gsu.parse_record(APPS[:4] + b"\0\0" + APPS[6:]))
    monkeypatch.setattr(gsu, "disable_schedule", lambda clone, *, source: edit)
    result: dict = {}
    run_apps_922._apply_su_schedule("off", tmp_path / "s", tmp_path / "c", result)
    result["guest_su"] = gsu.scan("\n".join([READY, REQUEST])).to_dict()
    assert run_apps_922.su_tokens(result) == (
        f"su_schedule=disabled-on-clone(sha={edit['after_sha256']}) guest_su=not-seen")


def test_off_lane_without_a_receipt_says_not_applied():
    assert run_apps_922.su_tokens({"guest_su_schedule": "off"}).startswith(
        "su_schedule=off-not-applied")


def test_default_mode_is_declared_off():
    ap_default = [a for a in run_apps_922.SU_MODES]
    assert ap_default[0] == "off"


def test_shutdown_stall_with_signature_raises_the_distinct_outcome(monkeypatch, tmp_path):
    class Runner:
        boot_log = tmp_path / "boot.log"
        native = None

        def request_shutdown(self):
            pass

        def wait(self, timeout):
            return None

        def log_text(self):
            return stalled_with_engine()

    class V:
        def close(self):
            pass

    result: dict = {}
    with pytest.raises(run_apps_922.GuestSoftwareUpdateStall, match="guest-software-update"):
        run_apps_922._shutdown(Runner(), V(), tmp_path, result)
    assert result["guest_su"]["signature"] is True

    class Plain(Runner):
        def log_text(self):
            return "\n".join([READY, REQUEST, CLEARED])

    with pytest.raises(RuntimeError, match="did not shut down cleanly") as exc:
        run_apps_922._shutdown(Plain(), V(), tmp_path, {})
    assert not isinstance(exc.value, run_apps_922.GuestSoftwareUpdateStall)


# ----------------------------------------------------------------------- installed-target


def _timeout_record() -> dict:
    return {"outcome": "timeout", "verdict": "FAIL", "reason": "no progress", "elapsedS": 90.0}


def test_installed_target_timeout_with_signature_is_unmeasured():
    import run_installed_target_check as itc
    rep = gsu.scan(stalled_with_engine())
    ex = gsu.stall_excuse(stalled_with_engine(), timed_out=True, exit_code=None)
    verdict, reason = itc.shutdown_finding(_timeout_record(), ex)
    assert verdict == "UNMEASURED" and gsu.OUTCOME in reason
    result = {"dserr": {"status": "clean"}, "shutdown": _timeout_record(),
              "guest_su": rep.to_dict(), "guest_su_excuse": {"granted": ex.granted}}
    summary = itc.phase_summary(result)
    assert "shutdown=UNMEASURED(guest-software-update-running)" in summary
    assert "guest_su=running(" in summary


def test_installed_target_timeout_without_signature_stays_fail():
    import run_installed_target_check as itc
    ex = gsu.stall_excuse("\n".join([READY, REQUEST, CLEARED]), timed_out=True, exit_code=None)
    assert itc.shutdown_finding(_timeout_record(), ex)[0] == "FAIL"
    assert itc.shutdown_finding(_timeout_record(), None)[0] == "FAIL"


def test_installed_target_summary_names_the_declared_step():
    import run_installed_target_check as itc
    base = {"dserr": {"status": "clean"}, "shutdown": {"outcome": "exited", "exitCode": 0},
            "guest_su": gsu.scan("\n".join([READY, REQUEST])).to_dict()}
    # A caller that never declared a step (run_nvram reuses the judge) reads as before.
    assert itc.phase_summary(base) == "shutdown=exited dserr=clean"
    off = dict(base, guest_su_schedule="off",
               su_schedule_edit={"changed": True, "after_sha256": "abc"})
    assert itc.phase_summary(off) == ("shutdown=exited dserr=clean "
                                      "su_schedule=disabled-on-clone(sha=abc)")
    asis = dict(base, guest_su_schedule="as-installed")
    assert itc.phase_summary(asis) == "shutdown=exited dserr=clean su_schedule=as-installed"
    granted = gsu.stall_excuse(stalled_with_engine(), timed_out=True, exit_code=None)
    assert granted.granted and itc.shutdown_finding(base["shutdown"], granted) is None


def test_installed_target_defaults_to_the_schedule_off_clone(tmp_path, monkeypatch):
    import argparse
    import run_installed_target_check as itc
    seen = {}
    original = argparse.ArgumentParser.parse_args

    class Stop(Exception):
        pass

    def capture(self, args=None, namespace=None):
        seen["mode"] = original(self, args, namespace).guest_su_schedule
        raise Stop

    monkeypatch.setattr(argparse.ArgumentParser, "parse_args", capture)
    with pytest.raises(Stop):
        itc.main(["--system", str(tmp_path / "x.dsk")])
    assert seen["mode"] == "off"


# ----------------------------------------------------------------------- packaged lanes


def test_webview_as_installed_imports_the_source_itself(monkeypatch, tmp_path):
    import run_webview_variation as wv
    monkeypatch.setattr(gsu, "disable_schedule", lambda *a, **k: pytest.fail("edited"))
    source = tmp_path / "source.dsk"
    source.write_bytes(b"x")
    assert wv.su_import_source(source, tmp_path, "as-installed") == (source, None)
    assert wv.su_schedule_token("as-installed", None) == "su_schedule=as-installed"
    assert wv.su_schedule_token("off", None) == "su_schedule=off-not-applied"


def test_webview_off_edits_a_clone_never_the_source(monkeypatch, tmp_path):
    import run_webview_variation as wv
    seen = {}

    def fake_disable(clone, *, source):
        seen.update(clone=clone, source=source)
        return {"changed": True, "after_sha256": "abc"}

    monkeypatch.setattr(gsu, "disable_schedule", fake_disable)
    source = tmp_path / "source.dsk"
    source.write_bytes(b"source-bytes")
    work = tmp_path / "work"
    work.mkdir()
    imported, edit = wv.su_import_source(source, work, "off")
    assert imported != source and imported.parent == work
    assert seen == {"clone": imported, "source": source}
    assert source.read_bytes() == b"source-bytes"
    assert wv.su_schedule_token("off", edit) == "su_schedule=disabled-on-clone(sha=abc)"


def test_packaged_stall_class_still_fails_existing_handlers():
    import run_siliconsheep_install as installer
    from sse2e import siliconsheep
    assert issubclass(installer.GuestSoftwareUpdateStall, installer.ShutdownTimeout)
    assert issubclass(installer.GuestSoftwareUpdateStall, siliconsheep.AcceptanceError)


def test_off_on_an_unreadable_image_is_unmeasured_not_a_silent_skip(tmp_path):
    source = tmp_path / "source.dsk"
    clone = tmp_path / "clone.dsk"
    source.write_bytes(b"not an HFS+ image")
    clone.write_bytes(b"not an HFS+ image")
    result: dict = {}
    with pytest.raises(run_apps_922.MissingMedia, match="cannot apply --guest-su-schedule off"):
        run_apps_922._apply_su_schedule("off", source, clone, result)
    assert clone.read_bytes() == b"not an HFS+ image"


def test_admission_wait_phase_boots_a_guest_so_it_gets_the_schedule_off_copy():
    import run_webview_variation as wv
    # Every guest phase, including #2996's admission-wait, imports via su_import_source.
    assert wv.VARIATIONS["admission-wait"].needs_guest
    assert all(v.needs_guest for k, v in wv.VARIATIONS.items() if k != "ati-settings")


# ----------------------------------------------------------------------- review round 2


@pytest.fixture(autouse=True)
def _portable_clone(monkeypatch):
    """`cp -c` is macOS-only; CI runs this file on Linux. Simulate a successful clone there so
    the tests exercise the lanes' logic, not the host's cp."""
    import shutil
    import subprocess
    import run_webview_variation as wv
    real = subprocess.run

    def run(cmd, *a, **k):
        if list(cmd[:2]) == ["cp", "-c"]:
            shutil.copyfile(cmd[2], cmd[3])
            return subprocess.CompletedProcess(cmd, 0, "", "")
        return real(cmd, *a, **k)
    monkeypatch.setattr(wv.subprocess, "run", run)
    monkeypatch.setattr(run_apps_922, "_clone_disk", lambda src, out: shutil.copyfile(src, out))


def test_webview_refuses_without_an_apfs_clone(monkeypatch, tmp_path):
    import subprocess
    import run_webview_variation as wv
    monkeypatch.setattr(wv.subprocess, "run",
                        lambda cmd, *a, **k: subprocess.CompletedProcess(cmd, 1, "", "no clone"))
    source = tmp_path / "s.dsk"
    source.write_bytes(b"x")
    work = tmp_path / "w"
    work.mkdir()
    with pytest.raises(wv.VariationError, match="APFS clone"):
        wv.su_import_source(source, work, "off")
    assert list(work.iterdir()) == []


def _source_and_clone(tmp_path):
    source = tmp_path / "source.dsk"
    source.write_bytes(b"canonical-source-bytes")
    stat = source.stat()
    clone = tmp_path / "clone.dsk"
    clone.write_bytes(source.read_bytes())
    return source, clone, (source.read_bytes(), stat.st_mtime_ns)


def _recording_editor(seen):
    def edit(path, *, source=None):
        # Writes to whatever it is handed, like the real editor would.
        seen.append((Path(path), source))
        Path(path).write_bytes(b"edited")
        return {"changed": True, "after_sha256": "rec"}
    return edit


def test_apps_lane_edits_only_the_clone(monkeypatch, tmp_path):
    source, clone, before = _source_and_clone(tmp_path)
    seen = []
    monkeypatch.setattr(gsu, "disable_schedule", _recording_editor(seen))
    run_apps_922._apply_su_schedule("off", source, clone, {})
    assert seen == [(clone, source)]
    assert (source.read_bytes(), source.stat().st_mtime_ns) == before


def test_installed_target_lane_edits_only_the_clone(monkeypatch, tmp_path):
    import run_installed_target_check as itc
    source, _clone, before = _source_and_clone(tmp_path)
    seen = []
    monkeypatch.setattr(gsu, "disable_schedule", _recording_editor(seen))

    class Stop(Exception):
        pass

    def stop_after_edit(*a, **k):
        raise Stop
    monkeypatch.setattr(itc, "selected_profile", stop_after_edit)
    real_mkdtemp = itc.tempfile.mkdtemp
    # Keep the runner's scratch inside tmp_path: Stop skips its own cleanup.
    monkeypatch.setattr(itc.tempfile, "mkdtemp", lambda **kw: real_mkdtemp(dir=tmp_path, **kw))
    monkeypatch.setattr(itc.native_nvram, "wrapped", lambda: True)
    monkeypatch.setattr(itc.native_nvram, "launch_inputs",
                        lambda mode: itc.native_nvram.LaunchInputs("off"))
    with pytest.raises(Stop):
        itc.main(["--system", str(source), "--artifacts", str(tmp_path / "ev"),
                  "--native-nvram", "off"])
    assert len(seen) == 1 and seen[0][0] != source and seen[0][0].name == "target.dsk"
    assert seen[0][1] == source.resolve()
    assert (source.read_bytes(), source.stat().st_mtime_ns) == before


def test_webview_lane_edits_only_its_clone(monkeypatch, tmp_path):
    import run_webview_variation as wv
    source, _clone, before = _source_and_clone(tmp_path)
    seen = []
    monkeypatch.setattr(gsu, "disable_schedule", _recording_editor(seen))
    work = tmp_path / "work"
    work.mkdir()
    imported, _edit = wv.su_import_source(source, work, "off")
    assert seen == [(imported, source)] and imported != source
    assert (source.read_bytes(), source.stat().st_mtime_ns) == before


@pytest.mark.parametrize("needs_guest,mode,edit,token", [
    (True, "off", {"changed": True, "after_sha256": "abc"}, "su_schedule=disabled-on-clone(sha=abc)"),
    (True, "off", {"changed": False, "absent": "no-prefs-file"}, "su_schedule=absent(no-prefs-file)"),
    (True, "off", None, "su_schedule=off-not-applied"),
    (True, "as-installed", None, "su_schedule=as-installed"),
    (False, "off", None, "su_schedule=no-guest"),
])
def test_every_webview_pass_line_names_the_step(needs_guest, mode, edit, token):
    import run_webview_variation as wv
    line = wv.pass_line("standard-resize", 12.0, needs_guest, mode, edit)
    assert line.startswith("PASS: WebView variation standard-resize (12.0s) ")
    assert line.endswith(" " + token)


def test_webview_main_prints_the_pass_line_helper():
    import inspect
    import run_webview_variation as wv
    src = inspect.getsource(wv.main)
    assert "print(pass_line(" in src and 'print(f"PASS:' not in src


def test_absent_schedule_is_labelled_the_same_in_every_lane(monkeypatch, tmp_path):
    import run_installed_target_check as itc

    def absent(clone, *, source):
        raise gsu.ScheduleAbsent("prefs missing", "no-prefs-file")
    monkeypatch.setattr(gsu, "disable_schedule", absent)
    result: dict = {}
    run_apps_922._apply_su_schedule("off", tmp_path / "s", tmp_path / "c", result)
    assert run_apps_922.su_tokens(result).startswith("su_schedule=absent(no-prefs-file) ")
    summary = itc.phase_summary({"dserr": {"status": "clean"},
                                 "shutdown": {"outcome": "exited", "exitCode": 0},
                                 "guest_su_schedule": "off",
                                 "su_schedule_edit": gsu.apply_off(tmp_path / "c",
                                                                   source=tmp_path / "s")})
    assert summary.endswith("su_schedule=absent(no-prefs-file)")
    import run_webview_variation as wv
    source = tmp_path / "src.dsk"
    source.write_bytes(b"x")
    (tmp_path / "w").mkdir()
    _imp, edit = wv.su_import_source(source, tmp_path / "w", "off")
    assert wv.su_schedule_token("off", edit) == "su_schedule=absent(no-prefs-file)"


def test_apps_lane_removes_its_clone_when_the_step_is_refused(monkeypatch, tmp_path):
    source = tmp_path / "source.dsk"
    source.write_bytes(b"not an HFS+ image")

    class Resolved:
        ok = True
        path = source
    monkeypatch.setattr(run_apps_922.sheep_assets, "resolve", lambda name: Resolved())
    made = []
    real_mkdtemp = run_apps_922.tempfile.mkdtemp

    def mkdtemp(**kw):
        made.append(Path(real_mkdtemp(dir=tmp_path, **kw)))
        return str(made[-1])
    monkeypatch.setattr(run_apps_922.tempfile, "mkdtemp", mkdtemp)
    monkeypatch.setattr(run_apps_922, "SlotRunner", lambda *a, **k: pytest.fail("no boot"))
    with pytest.raises(run_apps_922.MissingMedia):
        run_apps_922._boot("simpletext", tmp_path, {}, {}, su_mode="off")
    assert made and not made[0].exists()


def test_nvram_lane_declares_as_installed_for_its_health_stage(tmp_path):
    import inspect
    import run_nvram
    src = inspect.getsource(run_nvram.worker)
    assert '"--guest-su-schedule", "as-installed"' in src
    # Default mode stays as-installed (summary_token(None) -> su_schedule=as-installed).
    assert run_nvram.prepare_su_system(tmp_path / "src.dsk", tmp_path, "as-installed") == (
        tmp_path / "src.dsk", None
    )
    assert gsu.summary_token(None) == "su_schedule=as-installed"


def test_panel_only_sighting_is_still_reported():
    # r3-it-asis (2026-11-15): the check fired and its panel came forward, no Engine sample, and
    # the guest powered off. The verdict line must still say Software Update ran.
    import run_installed_target_check as itc
    rep = gsu.scan("\n".join([READY, app(gsu.UI_APP), REQUEST, CLEARED]))
    assert rep.token() == "guest_su=panel-seen(engine=0+0 ui=1)"
    summary = itc.phase_summary({"dserr": {"status": "clean"},
                                 "shutdown": {"outcome": "exited", "exitCode": 0},
                                 "guest_su": rep.to_dict(), "guest_su_schedule": "as-installed"})
    assert "guest_su=panel-seen(engine=0+0 ui=1)" in summary


# ----------------------------------------------------------------------- review round 3 (B)

def _b_logs():
    """The reviewer's B constructions (testdata B*.txt, built on the real stall st-stall-real;
    B-cases.json gives each one's exit): name -> (timed_out, exit_code, log)."""
    import json
    meta = json.loads((FIXTURES / "B-cases.json").read_text())
    out = {name: (m["timed_out"], m["exit_code"], fixture(name)) for name, m in meta.items()}
    stall = fixture("st-stall-real")
    head = stall[:stall.index("[POWER-RECEIPT] when=confirmed+20s")]
    out["real-stall-timeout"] = (True, None, head + receipt("confirmed+20s", gsu.ENGINE) + "\n")
    return out


@pytest.mark.parametrize("name", list(_b_logs()))
def test_shared_predicate_on_every_b_case(name):
    timed_out, code, log = _b_logs()[name]
    ex = gsu.stall_excuse(log, timed_out=timed_out, exit_code=code)
    assert ex.granted is (name == "real-stall-timeout"), ex.reason


def test_dserr_error_reading_refuses_even_with_clean_receipts():
    log = _b_logs()["real-stall-timeout"][2]
    assert not gsu.stall_excuse(log, timed_out=True, exit_code=None, dserr_status="error").granted


class _V:
    def close(self):
        pass


def _apps_runner(code, log, tmp_path):
    # #3451: _shutdown now scores the published VM policy receipt, which these pre-#3451
    # recorded logs predate. Their policy was the then-default hybrid; add that one line in
    # memory so the Software Update cases keep testing what they test. Fixtures stay as recorded.
    log = "[VM-STATE] policy=hybrid source=default(pre-#3451 binary) (#1897, #3451)\n" + log

    class Runner:
        boot_log = tmp_path / "boot.log"
        native = None

        def request_shutdown(self):
            pass

        def wait(self, timeout):
            return code

        def log_text(self):
            return log
    Runner.boot_log.write_text(log)
    return Runner()


@pytest.mark.parametrize("name", list(_b_logs()))
def test_apps_lanes_score_every_b_case(name, tmp_path, monkeypatch):
    # SimpleText and sound-panel share _shutdown (asserted below), so one call covers both.
    timed_out, code, log = _b_logs()[name]
    monkeypatch.setattr(run_apps_922.drive, "clean_shutdown",
                        lambda c, text: c == 0 and "POWERDOWN" in text)
    result: dict = {}
    if name == "B1-late-clean-poweroff":
        run_apps_922._shutdown(_apps_runner(code, log, tmp_path), _V(), tmp_path, result)
        return
    expected = (run_apps_922.GuestSoftwareUpdateStall if name == "real-stall-timeout"
                else RuntimeError)
    with pytest.raises(RuntimeError) as exc:
        run_apps_922._shutdown(_apps_runner(code, log, tmp_path), _V(), tmp_path, result)
    assert type(exc.value) is expected, result.get("guest_su_excuse")


def test_both_apps_lanes_use_the_shared_shutdown():
    import inspect
    for lane in (run_apps_922.run_simpletext, run_apps_922.run_sound_panel):
        assert "_shutdown(runner, vnc, artifacts, result)" in inspect.getsource(lane)
    assert "gsu.stall_excuse(" in inspect.getsource(run_apps_922._shutdown)


@pytest.mark.parametrize("name", [n for n in _b_logs() if _b_logs()[n][0]])
def test_webview_stop_scores_every_timeout_b_case(name, tmp_path, monkeypatch):
    import run_siliconsheep_install as installer
    _t, _c, log = _b_logs()[name]
    boot = tmp_path / "boot.log"
    boot.write_text(log)
    monkeypatch.setattr(installer, "managed_emulator_lease", lambda home: (4242, tmp_path))
    monkeypatch.setattr(installer.os, "kill", lambda pid, sig: None)

    class Waited:
        timed_out = True
        exit_code = None

        def error_text(self):
            return "authentic guest shutdown timed out"
    monkeypatch.setattr(installer.shutdown_wait, "wait_for_shutdown", lambda **k: Waited())
    with pytest.raises(installer.ShutdownTimeout) as exc:
        installer.stop_authentically(tmp_path, None, boot_log=boot)
    granted = isinstance(exc.value, installer.GuestSoftwareUpdateStall)
    assert granted is (name == "real-stall-timeout")


@pytest.mark.parametrize("name", list(_b_logs()))
def test_installed_target_scores_every_b_case(name):
    import run_installed_target_check as itc
    timed_out, code, log = _b_logs()[name]
    record = ({"outcome": "timeout", "verdict": "FAIL", "reason": "no progress"}
              if timed_out else {"outcome": "exited", "exitCode": code})
    ex = gsu.stall_excuse(log, timed_out=record["outcome"] == "timeout",
                          exit_code=record.get("exitCode"))
    finding = itc.shutdown_finding(record, ex)
    if name == "B1-late-clean-poweroff":
        assert finding is None
    elif name == "real-stall-timeout":
        assert finding[0] == "UNMEASURED"
    else:
        assert finding is not None and finding[0] == "FAIL", (name, finding)


def test_installed_target_full_copy_is_bounded_and_cleaned(tmp_path, monkeypatch):
    import subprocess
    import run_installed_target_check as itc
    source = tmp_path / "s.dsk"
    source.write_bytes(b"x" * 1024)
    dest = tmp_path / "d.dsk"
    monkeypatch.setattr(itc.subprocess, "run",
                        lambda cmd, **k: subprocess.CompletedProcess(cmd, 1, b"", b""))
    monkeypatch.setattr(itc.shutil, "disk_usage", lambda p: type("U", (), {"free": 1 << 30})())
    with pytest.raises(itc.CloneRefused, match="8 GiB"):
        itc.clone_disk(source, dest)
    assert not dest.exists()
    monkeypatch.setattr(itc.shutil, "disk_usage", lambda p: type("U", (), {"free": 64 << 30})())

    def broken(src, dst):
        Path(dst).write_bytes(b"partial")
        raise OSError("disk full")
    monkeypatch.setattr(itc.shutil, "copyfile", broken)
    with pytest.raises(OSError):
        itc.clone_disk(source, dest)
    assert not dest.exists()


# ----------------------------------------------------------------------- product entry (#3013)


def _image_with_record(tmp_path, record: bytes, at: int = 1000):
    image = tmp_path / "mac.dsk"
    body = bytearray(b"\xAA" * 4096)
    body[at:at + 20] = record
    image.write_bytes(bytes(body))
    return image, bytes(body)


def _locate_at(at: int, spans=None):
    def fake(path):
        raw = Path(path).read_bytes()[at:at + 20]
        return raw, spans or [{"start": at, "end": at + 20}]
    return fake


def test_product_edit_writes_exactly_one_byte(tmp_path, monkeypatch):
    image, body = _image_with_record(tmp_path, G1)
    monkeypatch.setattr(gsu, "_locate", _locate_at(1000, [{"start": 1000, "end": 1003},
                                                          {"start": 1003, "end": 1020}]))
    edit = gsu.disable_schedule(image)
    after = image.read_bytes()
    diff = [i for i in range(len(body)) if body[i] != after[i]]
    assert diff == [1005] and after[1005] == 0 and body[1005] == 0x40
    assert edit["before"] == G1.hex() and edit["changed"]


def test_unknown_flags_are_refused_and_nothing_is_written(tmp_path, monkeypatch):
    odd = b"\x00\x00\xc0\x01" + G1[4:]
    image, body = _image_with_record(tmp_path, odd)
    monkeypatch.setattr(gsu, "_locate", _locate_at(1000))
    with pytest.raises(gsu.ScheduleError, match="flags"):
        gsu.disable_schedule(image)
    assert image.read_bytes() == body


def test_a_location_that_is_not_the_record_is_refused(tmp_path, monkeypatch):
    # The reader says the record is at 1000, but the image byte there is not the record's.
    image, body = _image_with_record(tmp_path, G1)
    monkeypatch.setattr(gsu, "_locate", lambda p: (G1, [{"start": 2000, "end": 2020}]))
    with pytest.raises(gsu.ScheduleError, match="not the record"):
        gsu.disable_schedule(image)
    assert image.read_bytes() == body


def test_spans_that_do_not_cover_the_record_are_refused(tmp_path, monkeypatch):
    image, body = _image_with_record(tmp_path, G1)
    monkeypatch.setattr(gsu, "_locate", lambda p: (G1, [{"start": 1000, "end": 1010}]))
    with pytest.raises(gsu.ScheduleError, match="cover exactly"):
        gsu.disable_schedule(image)
    assert image.read_bytes() == body


def test_cli_disable_then_read_report_json(tmp_path, monkeypatch, capsys):
    import json
    image, _ = _image_with_record(tmp_path, G1)
    monkeypatch.setattr(gsu, "_locate", _locate_at(1000))
    assert gsu.main(["read", "--image", str(image)]) == 0
    read = json.loads(capsys.readouterr().out)
    assert read["ok"] and read["schedule"]["on"] and read["schedule"]["days"] == ["Sun"]
    assert read["schedule"]["record"] == G1.hex() and read["schedule"]["from"] == "18:41"
    assert gsu.main(["disable", "--image", str(image)]) == 0
    out = json.loads(capsys.readouterr().out)
    assert out["ok"] and out["receipt"]["changed"] and out["receipt"]["before"] == G1.hex()
    assert gsu.main(["disable", "--image", str(image)]) == 0
    again = json.loads(capsys.readouterr().out)
    assert again["ok"] and not again["receipt"]["changed"]
    assert gsu.main(["read", "--image", str(image)]) == 0
    assert json.loads(capsys.readouterr().out)["schedule"]["on"] is False


def test_cli_absent_and_refused(tmp_path, monkeypatch, capsys):
    import json

    def absent(path):
        raise gsu.ScheduleAbsent("no prefs", "no-prefs-file")
    monkeypatch.setattr(gsu, "_locate", absent)
    assert gsu.main(["disable", "--image", str(tmp_path / "x.dsk")]) == 0
    assert json.loads(capsys.readouterr().out) == {"absent": "no-prefs-file", "ok": True,
                                                   "reason": "no prefs"}

    def refused(path):
        raise gsu.ScheduleError("not a readable HFS+ image: x")
    monkeypatch.setattr(gsu, "_locate", refused)
    assert gsu.main(["disable", "--image", str(tmp_path / "x.dsk")]) == 2
    assert json.loads(capsys.readouterr().out)["ok"] is False


def test_bundled_style_invocation_runs_standalone(tmp_path):
    """The app runs the file as `python3 -I <file>` from the bundle, not as a package import."""
    import json
    import subprocess
    script = E2E / "sse2e" / "guest_software_update.py"
    junk = tmp_path / "not-hfs.dsk"
    junk.write_bytes(b"\0" * 8192)
    done = subprocess.run([sys.executable, "-I", str(script), "disable", "--image", str(junk)],
                          capture_output=True, text=True, cwd=tmp_path, timeout=60)
    assert done.returncode == 2, done.stderr
    assert json.loads(done.stdout)["ok"] is False
    assert junk.read_bytes() == b"\0" * 8192


REAL_COPY = __import__("os").environ.get("NS_SU_REAL_DISK_COPY")


@pytest.mark.skipif(not REAL_COPY, reason="set NS_SU_REAL_DISK_COPY to a COPY of an installed disk")
def test_real_disk_copy_edit_changes_one_byte_found_by_cmp(tmp_path):
    """Local only: on an APFS clone of a COPY of a real installed 9.2.2 disk (never the original),
    the edit changes exactly one byte, and `cmp` (independent of the HFS+ reader) finds it inside
    the 20 bytes that equal the record read before the edit."""
    import subprocess
    src = Path(REAL_COPY)
    work = tmp_path / "clone.dsk"
    subprocess.run(["cp", "-c", str(src), str(work)], check=True, timeout=30)
    before = gsu.read_schedule(work)
    if not before.mask:
        pytest.skip("this copy's schedule is already off")
    edit = gsu.disable_schedule(work)
    assert edit["changed"] and gsu.read_schedule(work).mask == 0
    # cmp scans both full disk images to rule out any other changed bytes.
    cmp = subprocess.run(["cmp", "-l", str(src), str(work)], capture_output=True,
                         text=True, timeout=120)
    lines = cmp.stdout.split()
    assert len(lines) == 3, cmp.stdout[:400]  # one differing byte: position, old, new (octal)
    pos = int(lines[0]) - 1
    assert int(lines[1], 8) == before.mask & 0xFF and int(lines[2], 8) == 0
    with open(src, "rb") as fh:
        fh.seek(pos - 5)
        assert fh.read(20) == before.raw


# ----------------------------------------------------------------------- journey witness (#3013)


def _native_runner():
    import run_native_atapi_install  # noqa: PLC0415  (PIL import; only these tests need it)
    return run_native_atapi_install


@pytest.mark.parametrize("state,record,ok", [
    ("disabled", G1[:4] + b"\0\0" + G1[6:], True),
    ("disabled", G1, False),            # receipt claims it, disk disagrees
    ("absent", G1[:4] + b"\0\0" + G1[6:], False),
    ("refused", G1, False),
    ("pending", G1, False),
    (None, G1[:4] + b"\0\0" + G1[6:], False),  # an app without the step reports no state
])
def test_journey_witness_needs_both_the_receipt_and_the_disk(monkeypatch, tmp_path, state, record, ok):
    runner = _native_runner()
    monkeypatch.setattr(runner.guest_software_update, "read_schedule",
                        lambda p: gsu.parse_record(record))
    events = [{"event": "launched"}, {"event": "stopped", "code": 0, "softwareUpdateSchedule": state}]
    if ok:
        w = runner.journey_schedule_off_witness(events, tmp_path / "t.dsk")
        assert w["mask"] == 0 and w["receiptState"] == "disabled"
    else:
        with pytest.raises(runner.JourneyError, match="Software Update"):
            runner.journey_schedule_off_witness(events, tmp_path / "t.dsk")


def test_journey_witness_without_a_stopped_event_fails(tmp_path):
    runner = _native_runner()
    with pytest.raises(runner.JourneyError, match="stopped"):
        runner.journey_schedule_off_witness([{"event": "launched"}], tmp_path / "t.dsk")

# ----------------------------------------------------------------------- durable product plan

def _transaction_image(path, record=G1):
    from gsu_transaction_fixture import write_image
    return write_image(path, record)


def test_transaction_prepares_full_bound_before_image_and_one_byte_edit(tmp_path):
    image = tmp_path / "Mac.dsk"
    offset = _transaction_image(image)
    original = image.read_bytes()
    plan = gsu.transaction(image, "prepare")["plan"]
    assert image.read_bytes() == original
    assert plan["before"] == G1.hex() and plan["binding"]["cnid"] == 100
    # Exercise JSON transport as the app actually stores and returns it.
    import json
    plan = json.loads(json.dumps(plan))
    assert gsu.transaction(image, "apply", plan) == {"state": "disabled"}
    assert [i for i, (a, b) in enumerate(zip(original, image.read_bytes())) if a != b] == [offset + 5]
    assert gsu.transaction(image, "recover", plan) == {"state": "disabled"}
    assert plan["before"] == G1.hex()


def test_transaction_recovery_does_not_apply_an_unstarted_edit(tmp_path):
    image = tmp_path / "Mac.dsk"
    _transaction_image(image)
    original = image.read_bytes()
    plan = gsu.transaction(image, "prepare")["plan"]
    assert gsu.transaction(image, "recover", plan) == {"state": "not-applied"}
    assert image.read_bytes() == original


def test_transaction_already_off_is_not_a_saved_enabled_before_image(tmp_path):
    image = tmp_path / "Mac.dsk"
    off = G1[:4] + b"\0\0" + G1[6:]
    _transaction_image(image, off)
    original = image.read_bytes()
    plan = gsu.transaction(image, "prepare")["plan"]
    assert plan["before"] == plan["after"] == off.hex()
    assert gsu.transaction(image, "apply", plan) == {"state": "already-off"}
    assert gsu.transaction(image, "recover", plan) == {"state": "already-off"}
    assert image.read_bytes() == original


@pytest.mark.parametrize("replacement", ["inode", "full-record", "plan-after", "resource"])
def test_transaction_refuses_replacement_or_changed_complete_record(tmp_path, replacement):
    image = tmp_path / "Mac.dsk"
    offset = _transaction_image(image)
    plan = gsu.transaction(image, "prepare")["plan"]
    if replacement == "inode":
        other = tmp_path / "other.dsk"
        other.write_bytes(image.read_bytes())
        other.replace(image)
    elif replacement == "full-record":
        data = bytearray(image.read_bytes()); data[offset + 19] ^= 1; image.write_bytes(data)
    elif replacement == "plan-after":
        plan["after"] = plan["before"]
    else:
        plan["binding"]["cnid"] += 1
    original = image.read_bytes()
    with pytest.raises(gsu.ScheduleError):
        gsu.transaction(image, "apply", plan)
    assert image.read_bytes() == original


def test_transaction_path_swapped_after_open_does_not_write_either_inode(tmp_path, monkeypatch):
    image = tmp_path / "Mac.dsk"
    _transaction_image(image)
    plan = gsu.transaction(image, "prepare")["plan"]
    original = image.read_bytes()
    locate = gsu._locate_reader
    saved = tmp_path / "old.dsk"
    def swap(reader, hfs):
        out = locate(reader, hfs)
        image.rename(saved)
        image.write_bytes(original)
        return out
    monkeypatch.setattr(gsu, "_locate_reader", swap)
    with pytest.raises(gsu.ScheduleError, match="path changed"):
        gsu.transaction(image, "apply", plan)
    assert saved.read_bytes() == image.read_bytes() == original


def test_transaction_postwrite_fsync_failure_is_recoverable_not_unchanged(tmp_path, monkeypatch):
    image = tmp_path / "Mac.dsk"
    offset = _transaction_image(image)
    original = image.read_bytes()
    plan = gsu.transaction(image, "prepare")["plan"]
    import os
    sync = os.fsync
    monkeypatch.setattr(os, "fsync", lambda fd: (_ for _ in ()).throw(OSError("injected fsync")))
    with pytest.raises(OSError, match="injected"):
        gsu.transaction(image, "apply", plan)
    assert image.read_bytes()[offset + 5] == 0
    assert image.read_bytes() != original
    assert plan["before"] == G1.hex()
    monkeypatch.setattr(os, "fsync", sync)
    assert gsu.transaction(image, "recover", plan) == {"state": "disabled"}


def test_transaction_cli_requires_actual_inherited_lease(tmp_path, capsys):
    image = tmp_path / "Mac.dsk"
    _transaction_image(image)
    original = image.read_bytes()
    assert gsu.main(["prepare", "--image", str(image)]) == 2
    assert '"ok": false' in capsys.readouterr().out
    assert image.read_bytes() == original
