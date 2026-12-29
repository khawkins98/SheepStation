"""Inject focus loss and missing Finder targets at consumer boundaries (#309).

Drive the consumer and real Finder checks with scripted snapshots and a
recording console. Stub boot, navigation setup, capture and cleanup as needed.
These offline checks cannot establish whether a guest received the keys.
"""
from types import SimpleNamespace
import time

import pytest

import run_apps_922 as apps
import run_input_ux_922 as ux
import run_mixedmode_live_922 as mixed
import run_native_gestures_922 as gestures
import run_net_vde_922 as vde
import run_net_vde_recovery_922 as recovery
import run_powerbook_battery_check as battery
import run_sheepssl_922 as sheepssl
from sse2e import finder, hilite, uidump, waits
from test_finder import FakeClock, FakeDriver, FakeVnc, _owner, _snap, _win


@pytest.fixture(autouse=True)
def _poll_clock(monkeypatch):
    # Share a deadline between callers and their nested UIDump waits while
    # leaving pytest and unrelated modules on the host clock.
    clock = FakeClock()
    timer = SimpleNamespace(monotonic=clock, sleep=clock.sleep, time=time.time)
    for module in (uidump, finder, waits, hilite, ux, gestures, recovery, apps, sheepssl.nf):
        monkeypatch.setattr(module, "time", timer)


def _modal():
    return _snap([_win("Unexpected", is_dialog=True)], modal=True, front_dialog_record=True,
                 owner=_owner("Other"), ticks=20)


@pytest.mark.parametrize("target,parent", [
    ("InputUx", "TestOut"),
    ("BgDialog", "TestOut"),
    ("GuestGesture", "TestOut"),
    ("OtNet", "TestOut"),
    (mixed.APP_NAME, "TestOut"),
    ("Sound", "Control Panels"),
    ("AppleTalk", "Control Panels"),
    ("Energy Saver", "Control Panels"),
    ("Netscape Communicator", sheepssl.BROWSERS["navigator"][0][-1]),
])
def test_modal_after_selection_blocks_launch(monkeypatch, tmp_path, target, parent):
    before = _snap([_win(parent)], ticks=1)
    before.raw["sysVersion"] = "9.2.2"
    driver = FakeDriver([before, _modal()], clock=FakeClock())
    console = driver.vnc
    guest = SimpleNamespace(
        runner=SimpleNamespace(is_running=lambda: True, verify=lambda: None),
        snapshot=lambda **kw: before, snapshot_transport=None, dump_dir=tmp_path,
        log_text=lambda: "", guarded_client=lambda c: c,
    )
    for module in (ux, gestures, recovery, apps):
        monkeypatch.setattr(module, "UiDriver", lambda **kw: driver)
    monkeypatch.setattr(finder, "close_to_desktop", lambda *a, **kw: None)
    monkeypatch.setattr(finder, "open_path", lambda *a, **kw: before)

    with pytest.raises(finder.FinderOpenError, match="stale or changed focus"):
        if target in ("InputUx", "BgDialog"):
            ux._launch_app_from_testout(guest, console, tmp_path, target, "launch")
        elif target == "GuestGesture":
            gestures._launch_probe(guest, console, tmp_path)
        elif target == "OtNet":
            recovery._launch_probe_from_finder(guest, console, tmp_path, "launch")
        elif target == mixed.APP_NAME:
            mixed._drive_probe(guest, driver)
        elif target == "Sound":
            monkeypatch.setattr(apps, "_boot", lambda *a, **kw: (guest, None, None))
            monkeypatch.setattr(apps, "_ready", lambda *a, **kw: console)
            monkeypatch.setattr(apps, "_open_finder_path", lambda *a, **kw: before)
            monkeypatch.setattr(apps, "_capture", lambda *a, **kw: None)
            apps.run_sound_panel(tmp_path, {}, {"native": True, "su_mode": "off"})
        elif target == "AppleTalk":
            monkeypatch.setattr(vde, "finder", lambda _: before)
            driver.current_log_slice = guest.log_text
            driver.runner = guest.runner
            vde.panel_open(driver, console, "System", tmp_path)
        elif target == "Energy Saver":
            battery._inspect_panels(driver, tmp_path, "System")
        elif target == "Netscape Communicator":
            monkeypatch.setattr(sheepssl.nf, "finder_navigation_driver", lambda *a, **kw: driver)
            monkeypatch.setattr(finder, "open_item", lambda *a, **kw: before)
            sheepssl._launch_browser(guest, console, driver, tmp_path, "navigator", None)
    prefix = [] if target in (mixed.APP_NAME, "Netscape Communicator") else [("key", "esc")]
    assert [event[:2] for event in console.events] == prefix + [("type", target)]


@pytest.mark.parametrize("route", ["exchange-volume", "exchange-document", "unix", "unix-document"])
@pytest.mark.parametrize("before_typing", [True, False])
def test_qualified_packaged_open_loses_owner(monkeypatch, tmp_path, route, before_typing):
    import run_siliconsheep_exchange_disk as exchange
    import run_siliconsheep_shared_folder as shared

    console = FakeVnc()
    proc = SimpleNamespace(poll=lambda: None)
    parent, target = {
        "exchange-volume": ("Desktop", "NewSheep Exchange"),
        "exchange-document": ("NewSheep Exchange", exchange.SOURCE_NAME),
        "unix": ("Desktop", "Unix"),
        "unix-document": ("Unix", shared.SOURCE_NAME),
    }[route]
    before = _snap([_win(parent)], ticks=1)
    # The shared document caller makes a separate Unix-owner precheck.
    samples = ([before] if route == "unix-document" else []) + ([] if before_typing else [before]) + [_modal()]
    monkeypatch.setattr(uidump, "snapshot", lambda *a, **kw: samples.pop(0))
    reason = "keyboard owner" if before_typing else "changed keyboard context"

    def launch(argv):
        if route == "unix-document":
            shared.open_journey_document(
                shared.OpenLedger(tmp_path), console, tmp_path, proc, tmp_path, target, site="open")
        elif route == "unix":
            shared.OpenLedger(tmp_path).open(console, tmp_path, proc, target, site="open",
                                             container_reissue=shared.UNIX_REISSUES)
        else:
            exchange.installer.finder_open_and_wait(
                console, tmp_path, proc, target, window_title=target if route == "exchange-document" else None)

    # Enter the real foreground scope from each product entry point.
    module = shared if route.startswith("unix") else exchange
    monkeypatch.setattr(module, "_main", launch)
    with pytest.raises(AssertionError, match=reason):
        module.main([])
    assert not samples
    assert [event[:2] for event in console.events] == ([] if before_typing else [("type", target)])


@pytest.mark.parametrize("route,target", [
    ("volume", "Missing Volume"),
    ("document", "Missing.txt"),
    ("installer-volume", "Mac OS 9.2.2"),
    ("optical", "Mac OS Install"),
    ("atapi", "Utilities"),
    ("atapi", "Drive Setup"),
    ("appearance", "Appearance"),
])
def test_plain_uidump_missing_target_exhausts_budget(monkeypatch, tmp_path, route, target):
    """Plain readers lack an owner check. Require failure even after their retries."""
    import run_newworld_persistence as persistence
    import run_siliconsheep_install as installer

    console = FakeVnc()
    parent = {
        "document": "Work", "appearance": "Control Panels",
        "atapi": "Utilities" if target == "Drive Setup" else "Mac OS 9.2.2",
    }.get(route, "Desktop")
    before = _snap([_win(parent)])
    before.foreground_process = None
    before.raw["sysVersion"] = "9.2.2"
    monkeypatch.setattr(uidump, "snapshot", lambda *a, **kw: before)
    if route == "appearance":
        run = SimpleNamespace(vnc=console, ui=tmp_path, alive=lambda: True, snapshot=lambda **kw: before)
        with pytest.raises(hilite.GuestFailure, match="could not open"):
            hilite.Run.open_step(run, target, parent, timeout=15)
    elif route in {"volume", "document"}:
        with pytest.raises(uidump.FinderOpenTimeout, match=target):
            if route == "volume":
                persistence.finder_open_volume(console, tmp_path, target)
            else:
                persistence.finder_open_document(console, tmp_path, parent, target)
    else:
        with pytest.raises(installer.siliconsheep.AcceptanceError) as failure:
            installer.finder_open_and_wait(
                console, tmp_path, SimpleNamespace(poll=lambda: None), target,
                window_title="Install Macintosh Software" if route == "optical" else None)
        assert isinstance(failure.value.__cause__, uidump.FinderOpenTimeout)
    typed = "".join(event[1] for event in console.events if event[0] == "type")
    attempts = 1 if route == "appearance" else 3
    assert typed == target * attempts
    assert console.events.count(("key", "super-o")) == attempts
    assert ("key", "super-w") not in console.events


@pytest.mark.parametrize("qualified", [True, False])
def test_simpletext_refuses_modal(monkeypatch, tmp_path, qualified):
    clock = FakeClock()
    parent = "Applications (Mac OS 9)"
    before = _snap([_win(parent)], ticks=1)
    driver = FakeDriver([before, _modal()], clock=clock)
    runner = SimpleNamespace(dump_dir=tmp_path, verify=lambda: None, log_text=lambda: "",
                             action_with_log=lambda dispatch: dispatch(""))
    monkeypatch.setattr(apps, "UiDriver", lambda **kw: driver)
    monkeypatch.setattr(apps, "_capture", lambda *a, **kw: None)
    monkeypatch.setattr(apps, "_open_finder_path", lambda *a, **kw: (parent, 0x1000))
    monkeypatch.setattr(uidump, "snapshot", lambda *a, **kw: driver.snapshot())
    reason = "fresh actionable Finder receipt" if qualified else "SimpleText did not launch"
    with pytest.raises(RuntimeError, match=reason) as failure:
        apps._launch_simpletext(runner, driver.vnc, tmp_path, qualified=qualified)
    if not qualified:
        assert isinstance(failure.value.__cause__, finder.FinderOpenError)
    assert [event[:2] for event in driver.vnc.events] == [("type", "SimpleText")]


def test_ie5_refuses_replaced_window(monkeypatch, tmp_path):
    title = sheepssl.BROWSERS["ie5"][0][-1]
    owner = _owner()
    driver = FakeDriver([_snap([_win(title)], ticks=1, owner=owner),
                         _snap([_win(title, ptr="0x2000")], ticks=2, owner=owner)], clock=FakeClock())
    monkeypatch.setattr(sheepssl.nf, "open_browser_folders", lambda *a: None)
    with pytest.raises(sheepssl.nf.ObservationUnavailable, match="window changed"):
        sheepssl._launch_browser(None, driver.vnc, driver, tmp_path, "ie5", None)
    assert [event[:2] for event in driver.vnc.events] == [("type", "Internet Explorer")]


def test_vde_desktop_requires_consecutive_finder_samples(monkeypatch):
    import vde_guest_ui as ui

    def desktop(**kwargs):
        return _snap([_win("Desktop")], screen=(800, 600), **kwargs)

    samples = [desktop(), desktop(), _modal(), desktop(), desktop(),
               _snap([_win("Desktop")]), desktop(), desktop(), desktop(menus=None),
               desktop(), desktop(), desktop()]
    for snap in samples:
        snap.foreground_process = None
    samples.insert(-1, TimeoutError())
    samples.extend([desktop(), desktop()])

    def sample(*args, **kwargs):
        snap = samples.pop(0)
        if isinstance(snap, Exception):
            raise snap
        return snap

    monkeypatch.setattr(uidump, "snapshot", sample)
    ui._wait_for_desktop("unused")
    assert not samples


@pytest.mark.parametrize("pid", ["", "0", "unknown"])
def test_vde_guest_ui_requires_emulator_identity(monkeypatch, tmp_path, pid):
    import vde_guest_ui as ui

    info = tmp_path / "boot.info"
    info.write_text(f"boot_log={tmp_path}/boot.log\nemu_pid={pid}\n")
    monkeypatch.setattr(ui.session, "open_console_for_log", lambda *a, **kw: pytest.fail("attached"))
    monkeypatch.setattr("sys.argv", [
        "vde_guest_ui", "--dump-dir", str(tmp_path), "--boot-info", str(info),
        "--ready-file", str(tmp_path / "ready"), "--first-trigger", "first", "--post-trigger", "post",
    ])
    with pytest.raises(RuntimeError, match="Missing VDE guest PID"):
        ui.main()


def test_vde_guest_ui_stops_before_popup(monkeypatch, tmp_path):
    import vde_guest_ui as ui

    console = FakeVnc()
    console.close = lambda: None
    monkeypatch.setattr(ui.session, "open_console_for_log", lambda *a, **kw: console)
    monkeypatch.setattr("sys.argv", [
        "vde_guest_ui", "--dump-dir", str(tmp_path), "--boot-log", str(tmp_path / "boot.log"),
        "--ready-file", str(tmp_path / "ready"), "--first-trigger", "first", "--post-trigger", "post",
    ])
    samples = [_snap([_win("Desktop")], screen=(800, 600)) for _ in range(3)]
    samples += [_snap([_win(title)], ticks=i) for i, title in enumerate(
        ["emu  mac", "System Folder", "Control Panels", "Control Panels"])]
    samples.append(_modal())
    for snap in samples:
        snap.foreground_process = None
    monkeypatch.setattr(uidump, "snapshot", lambda *a, **kw: samples.pop(0))
    with pytest.raises(finder.FinderOpenError, match="stale or changed focus"):
        ui.main()
    assert [event[:2] for event in console.events] == [
        ("type", "emu  mac"), ("key", "super-o"), ("type", "System Folder"),
        ("key", "super-o"), ("type", "Control Panels"), ("key", "super-o"), ("type", "AppleTalk"),
    ]
    assert not (tmp_path / "ready").exists()


@pytest.mark.parametrize("stage", ["folder", "app"])
def test_appleworks_smoke_stops_at_unrelated_modal(monkeypatch, tmp_path, stage):
    import run_appleworks_smoke as smoke

    # Exercise the actual folder/app launch sequence without starting a slot.
    # No app event, document or successful measurement may be produced.
    clock = FakeClock()
    samples = [_snap([_win("Applications (Mac OS 9)")], ticks=1)]
    if stage == "app":
        samples.extend([_snap([_win("Applications (Mac OS 9)")], ticks=2),
                        _snap([_win("AppleWorks 6")], ticks=3)])
    samples.append(_modal())
    driver = FakeDriver(samples, clock=clock)
    driver.wait_for_region_settle = lambda *a, **kw: None
    driver.vnc.close = lambda: None
    source = tmp_path / "source"
    source.touch()
    monkeypatch.setenv("NS_E2E_APPLEWORKS_DISK", str(source))
    monkeypatch.setenv("NS_E2E_APPLEWORKS_ARTIFACT_DIR", str(tmp_path / "art"))
    for name in ("NS_E2E_JIT_NATIVE_MAP", "NS_E2E_WORK_AB", "NS_E2E_APPLEWORKS_PROFILE"):
        monkeypatch.delenv(name, raising=False)
    runner = SimpleNamespace(start=lambda: None, terminate=lambda: None,
                             attach_console=lambda **kw: driver.vnc, log_text=lambda: "")
    monkeypatch.setattr(smoke, "time", finder.time)
    monkeypatch.setattr(smoke, "SlotRunner", lambda *a, **kw: runner)
    monkeypatch.setattr(smoke, "_validate_provenance", lambda r: (None, {}, {}))
    monkeypatch.setattr(smoke, "UiDriver", lambda **kw: driver)
    monkeypatch.setattr(smoke.drive, "_await_ready", lambda *a, **kw: True)
    monkeypatch.setattr(smoke.waits, "restore_settle", lambda *a, **kw: None)
    for name in ("_clone_disk", "_await_window_restoration", "_await_finder_answers",
                 "_capture", "_open_finder_path", "_refresh_failure", "_record_failure_key_summary"):
        monkeypatch.setattr(smoke, name, lambda *a, **kw: None)
    for name in ("journey_receipts", "publish_journey_receipts"):
        monkeypatch.setattr(smoke.fast_path, name, lambda *a, **kw: None)

    def report(runner, artifacts, result, exc, **kwargs):
        raise exc

    monkeypatch.setattr(smoke, "_report_failure", report)
    with pytest.raises(finder.FinderOpenError, match="stale or changed focus"):
        smoke._run_smoke({}, shared_slot=False)
    events = [("key", "esc"), ("type", "AppleWorks 6")]
    if stage == "app":
        events += [("key", "super-o"), ("key", "esc"), ("type", "AppleWorks 6.app")]
    assert [event[:2] for event in driver.vnc.events] == events


def test_profiler_modal_after_energy_saver(monkeypatch, tmp_path):
    panels = _snap([_win("Control Panels")], ticks=1)
    items = _snap([_win("Apple Menu Items")], ticks=7)
    driver = FakeDriver([
        panels, _snap([_win("Control Panels")], ticks=2),
        _snap([_win("Energy Saver")], owner=_owner("Energy Saver"), ticks=3),
        _snap([_win("Energy Saver")], owner=_owner("Energy Saver"), ticks=4),
        _snap([_win("Control Panels")], ticks=5), _snap([_win("System Folder")], ticks=6),
        items, _modal(),
    ], clock=FakeClock())
    driver.key = driver.vnc.key
    monkeypatch.setattr(finder, "open_path", lambda *a, **kw: panels)
    monkeypatch.setattr(finder, "open_folder", lambda *a, **kw: items)
    with pytest.raises(finder.FinderOpenError, match="stale or changed focus"):
        battery._inspect_panels(driver, tmp_path, "System")
    assert [event[:2] for event in driver.vnc.events] == [
        ("key", "esc"), ("type", "Energy Saver"), ("key", "super-o"),
        ("key", "super-w"), ("key", "super-w"), ("key", "esc"), ("type", "Apple System Profiler"),
    ]


def test_coexistence_modal_blocks_desktop_selection(monkeypatch, tmp_path):
    import run_newworld_922_coexistence as coexistence

    clock = FakeClock()
    driver = FakeDriver([_snap([_win("Desktop")], ticks=1), _modal()], clock=clock)
    monkeypatch.setattr(coexistence, "time", finder.time)
    monkeypatch.setattr(finder, "close_to_desktop", lambda *a, **kw: None)
    with pytest.raises(coexistence.waits.WaitTimeoutError, match="desktop_select_WorkDisk1"):
        coexistence._select_desktop_volume(
            "WorkDisk1", vnc_conn=driver.vnc, ui_dir=tmp_path, arm_dir=tmp_path,
            target_snap=driver.snapshot, alive=lambda: True)
    assert [event[:2] for event in driver.vnc.events] == [("key", "esc"), ("type", "WorkDisk1")]


def test_isa_modal_after_testout_selection(monkeypatch):
    import run_isa_conformance as isa

    before = _snap([_win("TestOut")], ticks=1)
    driver = FakeDriver([before, before, before, _modal()], clock=FakeClock())
    monkeypatch.setattr(finder, "open_path", lambda *a, **kw: before)
    with pytest.raises(finder.FinderOpenError, match="stale or changed focus"):
        isa._launch_probe(driver)
    assert [event[:2] for event in driver.vnc.events] == [("type", "IsaConformancePef")]


@pytest.mark.parametrize("stage", ["image", "installer"])
def test_carbonlib_modal_before_open(monkeypatch, tmp_path, stage):
    import run_carbonlib_install as carbon

    apps_volume = _snap([_win("E2E Apps")], ticks=1)
    mounted = _snap([_win("CarbonLib")], ticks=3)
    samples = [apps_volume]
    if stage == "installer":
        samples += [_snap([_win("E2E Apps")], ticks=2), mounted]
    driver = FakeDriver([*samples, _modal()], clock=FakeClock())
    console = driver.vnc
    emulator = SimpleNamespace(
        start=lambda: None, terminate=lambda: None, attach_console=lambda **kw: console,
        is_running=lambda: True, log_text=lambda: "",
    )
    monkeypatch.setattr(carbon, "time", finder.time)
    monkeypatch.setattr(carbon, "HERE", tmp_path)
    monkeypatch.setattr(carbon, "tempfile", SimpleNamespace(mkdtemp=lambda **kw: tmp_path))
    monkeypatch.setenv("NS_UI_DUMP_DIR", str(tmp_path / "ui"))
    monkeypatch.setattr(carbon.harness, "check_preconditions", lambda: SimpleNamespace(rom=None))
    monkeypatch.setattr(carbon.disk, "render_prefs", lambda *a, **kw: tmp_path / "prefs")
    monkeypatch.setattr(carbon.disk, "appsdisk_line", lambda _: "")
    monkeypatch.setattr(carbon.runner, "preflight", lambda *a: None)
    monkeypatch.setattr(carbon.runner, "Runner", lambda **kw: emulator)
    monkeypatch.setattr(carbon.scenario, "_await_boot_ready", lambda *a: True)
    monkeypatch.setattr(carbon.scenario, "_await_ready", lambda *a: None)
    monkeypatch.setattr(carbon, "UiDriver", lambda **kw: driver)
    monkeypatch.setattr(carbon, "_snap", lambda *a, **kw: apps_volume)
    monkeypatch.setattr(finder, "open_volume", lambda _, name, **kw: mounted if name == "CarbonLib" else apps_volume)
    if stage == "installer":
        # Skip the SMI license interaction to reach the second launch.
        agree = SimpleNamespace(text="Agree", type="button", enabled=True, actionable=True)
        monkeypatch.setattr(carbon, "_owned_panel", lambda *a: SimpleNamespace(items=[agree]))
        monkeypatch.setattr(uidump, "click_item", lambda *a, **kw: None)

    with pytest.raises(finder.FinderOpenError, match="stale or changed focus"):
        carbon.main()
    inputs = [event[:2] for event in console.events]
    expected = [("click", 320), ("key", "esc"), ("type", "CarbonLib")]
    if stage == "installer":
        expected += [("key", "super-o"), ("click", 320), ("key", "esc"), ("type", "Apple")]
    assert inputs == expected
