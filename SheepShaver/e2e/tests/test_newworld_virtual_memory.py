import json
from pathlib import Path
from types import SimpleNamespace

import pytest

from sse2e.harness_boot import TEST_BOOT_ARG
import run_newworld_virtual_memory as vm
from sse2e import native_nvram
from sse2e import siliconsheep
from sse2e import uidump
from sse2e.makefile_text import read_makefile_text


PASS_TERMINAL = (
    "[FILE-MAPPING-GESTALT] generation=0 samples=2 "
    "flmp_err_raw=0000 flmp_oserr=0 flmp_attrs=00000003 "
    "api_present=1 multiple_files_fix=1 vm_err_raw=0000 vm_oserr=0 vm_attrs=00000001 "
    "vm_present=1 file_mapping_on=0 stable=1 integrity=PASS"
)


def test_terminal_parser_accepts_one_complete_stable_off_observation():
    parsed = vm.parse_file_mapping_terminal("boot\n" + PASS_TERMINAL + "\n")
    assert parsed["status"] == "PASS"
    assert parsed["apiPresent"] is True
    assert parsed["fileMappingOn"] is False
    assert parsed["capabilityReady"] is False
    assert parsed["fields"]["samples"] == 2


def test_terminal_parser_preserves_a_qualified_on_observation():
    parsed = vm.parse_file_mapping_terminal(PASS_TERMINAL.replace(
        "vm_attrs=00000001", "vm_attrs=00000009").replace(
        "file_mapping_on=0", "file_mapping_on=1"))
    assert parsed["status"] == "PASS"
    assert parsed["fileMappingOn"] is True
    assert parsed["capabilityReady"] is True


def test_terminal_parser_can_select_same_pid_restart_generation():
    parsed = vm.parse_file_mapping_terminal(
        PASS_TERMINAL.replace("generation=0", "generation=1"),
        expected_generation=1,
    )
    assert parsed["status"] == "PASS"
    assert parsed["fields"]["generation"] == 1


def test_product_restart_join_requires_off_pending_event_same_log_and_on():
    on_gen1 = (
        PASS_TERMINAL.replace("generation=0", "generation=1")
        .replace("vm_attrs=00000001", "vm_attrs=00000009")
        .replace("file_mapping_on=0", "file_mapping_on=1")
    )
    joined = vm.qualify_product_restart_transition(
        PASS_TERMINAL + "\n[CUDA] authentic guest RESET acknowledged; unwinding CPU",
        on_gen1, '{"event":"vm-samepid-restarted","id":"vm-1"}\n',
        vm_id="vm-1", same_boot_log=True, pending_on_authenticated=True,
    )
    assert joined["status"] == "PASS"
    # Same-PID product Restart shares one boot.log with observer generation 0 -> 1.
    assert joined["before"]["fields"]["generation"] == 0
    assert joined["after"]["fields"]["generation"] == 1


@pytest.mark.parametrize("changes", [
    {"pending_on_authenticated": False},
    {"same_boot_log": False},
    {"supervisor_text": ""},
    {"supervisor_text": '{"event":"vm-samepid-restarted","id":"other"}\n'},
    {"supervisor_text": ('{"event":"vm-samepid-restarted","id":"vm-1"}\n'
                         '{"event":"vm-samepid-restarted","id":"vm-1"}\n')},
    {"after_text": PASS_TERMINAL.replace("generation=0", "generation=1")},
    {"after_text": PASS_TERMINAL.replace("vm_attrs=00000001", "vm_attrs=00000009").replace("file_mapping_on=0", "file_mapping_on=1")},
    {"before_text": PASS_TERMINAL},
])
def test_product_restart_join_fails_closed_when_any_lifecycle_link_is_missing(changes):
    on_gen1 = (
        PASS_TERMINAL.replace("generation=0", "generation=1")
        .replace("vm_attrs=00000001", "vm_attrs=00000009")
        .replace("file_mapping_on=0", "file_mapping_on=1")
    )
    args = {
        "before_text": (PASS_TERMINAL +
                         "\n[CUDA] authentic guest RESET acknowledged; unwinding CPU"),
        "after_text": on_gen1,
        "supervisor_text": '{"event":"vm-samepid-restarted","id":"vm-1"}\n',
        "vm_id": "vm-1",
        "same_boot_log": True,
        "pending_on_authenticated": True,
    }
    args.update(changes)
    assert vm.qualify_product_restart_transition(**args)["status"] == "INCONCLUSIVE"


@pytest.mark.parametrize("field", [
    "identity_unchanged_across_restart",
    "extfs_isolated_across_restart",
    "post_restart_shutdown_authenticated",
])
def test_product_restart_join_fails_closed_on_owner_extfs_or_shutdown_drift(field):
    on_gen1 = (
        PASS_TERMINAL.replace("generation=0", "generation=1")
        .replace("vm_attrs=00000001", "vm_attrs=00000009")
        .replace("file_mapping_on=0", "file_mapping_on=1")
    )
    args = {
        "before_text": (PASS_TERMINAL +
                         "\n[CUDA] authentic guest RESET acknowledged; unwinding CPU"),
        "after_text": on_gen1,
        "supervisor_text": '{"event":"vm-samepid-restarted","id":"vm-1"}\n',
        "vm_id": "vm-1", "same_boot_log": True,
        "pending_on_authenticated": True, field: False,
    }
    verdict = vm.qualify_product_restart_transition(**args)
    assert verdict["status"] == "INCONCLUSIVE"
    assert verdict[{"identity_unchanged_across_restart": "identityUnchangedAcrossRestart",
                    "extfs_isolated_across_restart": "extfsIsolatedAcrossRestart",
                    "post_restart_shutdown_authenticated":
                        "postRestartShutdownAuthenticated"}[field]] is False


def test_product_restart_preserves_inconclusive_when_vm_remains_inactive():
    verdict = vm.qualify_product_restart_transition(
        PASS_TERMINAL + "\n[CUDA] authentic guest RESET acknowledged; unwinding CPU",
        PASS_TERMINAL.replace("generation=0", "generation=1"),
        '{"event":"vm-samepid-restarted","id":"vm-1"}\n',
        vm_id="vm-1", same_boot_log=True, pending_on_authenticated=True,
    )
    assert verdict["status"] == "INCONCLUSIVE"
    assert verdict["reason"] == "pending-on-preserved-but-post-restart-capability-inactive"
    assert verdict["after"]["status"] == "PASS"
    assert verdict["after"]["fileMappingOn"] is False


@pytest.mark.parametrize("text", [
    "",
    PASS_TERMINAL + "\n" + PASS_TERMINAL,
    PASS_TERMINAL.replace("samples=2", "samples=1").replace(
        "stable=1 integrity=PASS", "stable=0 integrity=INCONCLUSIVE"),
    PASS_TERMINAL.replace("api_present=1", "api_present=0"),
    PASS_TERMINAL.replace("generation=0", "generation=1"),
])
def test_terminal_parser_fails_closed_on_absent_ambiguous_or_unqualified_rows(text):
    parsed = vm.parse_file_mapping_terminal(text)
    assert parsed["status"] == "INCONCLUSIVE"
    assert parsed["fileMappingOn"] is None


def test_terminal_parser_keeps_valid_negative_capability_separate_from_integrity():
    parsed = vm.parse_file_mapping_terminal(PASS_TERMINAL.replace(
        "flmp_err_raw=0000 flmp_oserr=0 flmp_attrs=00000003",
        "flmp_err_raw=ea51 flmp_oserr=-5551 flmp_attrs=00000000").replace(
        "api_present=1 multiple_files_fix=1", "api_present=0 multiple_files_fix=0"))
    assert parsed["status"] == "PASS"
    assert parsed["apiPresent"] is None
    assert parsed["fileMappingOn"] is False
    assert parsed["capabilityReady"] is False


def test_launch_configuration_explicitly_disables_every_ati_path(tmp_path):
    overlays = vm.launch_overlays(tmp_path / "ui")
    assert overlays["NS_FILE_MAPPING_GESTALT_OBSERVER"] == "1"
    assert overlays["NS_INPUT_LOCKOUT"] == "1"
    assert "NS_NEWWORLD_RESTART" not in overlays
    assert {key: overlays[key] for key in vm.ATI_ZERO_KEYS} == {
        key: "0" for key in vm.ATI_ZERO_KEYS
    }
    assert "NS_M18_ATAPI_IMAGE" not in overlays


def test_repeated_env_overlays_are_explicit_and_do_not_arm_dr_stack_by_default(tmp_path):
    extras = vm.parse_env_overlays(["NS_JIT_PROFILE=/tmp/profile", "NS_X=1"])
    overlays = vm.launch_overlays(tmp_path / "ui")
    overlays.update(extras)
    assert overlays["NS_JIT_PROFILE"] == "/tmp/profile"
    assert overlays["NS_X"] == "1"
    assert "NS_M18_DR_STACK_TRANSITIONS" not in overlays


@pytest.mark.parametrize("values", [["MISSING"], ["=x"], ["X="], ["X=1", "X=2"]])
def test_repeated_env_overlays_reject_malformed_or_duplicate_values(values):
    with pytest.raises(Exception, match="unique non-empty"):
        vm.parse_env_overlays(values)


def test_runner_persists_product_default_display_before_launch():
    source = Path(vm.__file__).read_text()
    assert 'adapter.set_graphics_adapter(vm_id, "default")' in source
    assert "adapter.disconnect_shared_folder(vm_id)" in source
    assert "require_extfs_disabled(vm_home / \"prefs\")" in source
    assert 'profile.get("ati_graphics")' in source
    assert '"[ATI-APER]" in text' in source
    assert "finder_shutdown(vnc, ui, proc, boot_log, vm_home," in source
    assert "shutdown = finder_shutdown_item(snap)" in source
    assert 'default=600.0' in source


def test_vm_gate_requires_one_explicit_extfs_disconnect(tmp_path):
    prefs = tmp_path / "prefs"
    prefs.write_text("nocdrom true\nextfs false\n")
    vm.require_extfs_disabled(prefs)

    for text in ("nocdrom true\n", "extfs /\n", "extfs false\nextfs /tmp/shared\n"):
        prefs.write_text(text)
        with pytest.raises(siliconsheep.AcceptanceError, match="explicitly disconnected"):
            vm.require_extfs_disabled(prefs)


@pytest.mark.parametrize("marker", [
    "[EXTFS-NEWWORLD] armed after guest idle",
    "[EXTFS-NEWWORLD] install begin",
    "[EXTFS] mounted drive=1 fsid=25185 volume='Unix'",
])
def test_vm_gate_rejects_extfs_markers_even_when_they_arrive_after_ready(marker):
    assert vm.extfs_isolated("[READY] desktop settled\n")
    assert not vm.extfs_isolated("[READY] desktop settled\n" + marker)


def test_shutdown_accepts_measured_live_922_finder_label_with_trailing_space():
    fixture = Path(vm.__file__).parent / "tests/fixtures/uidump-finder-with-background-alert.json"
    snap = uidump.Snapshot(json.loads(fixture.read_text()))
    item = vm.finder_shutdown_item(snap)
    assert item.enabled
    assert item.text == "Shut Down "
    assert vm.finder_shutdown_y(item) == 160


def test_shutdown_accepts_observe_7_ready_label_without_trailing_space():
    fixture = Path(vm.__file__).parent / "tests/fixtures/uidump-finder-with-background-alert.json"
    raw = json.loads(fixture.read_text())
    special = next(menu for menu in raw["menuBar"]["menus"] if menu["title"] == "Special")
    special["items"] = [item for item in special["items"] if item["text"] != "Sleep"]
    for item in special["items"]:
        if item["index"] > 7:
            item["index"] -= 1
    shutdown = next(item for item in special["items"] if item["text"] == "Shut Down ")
    shutdown["text"] = "Shut Down"
    item = vm.finder_shutdown_item(uidump.Snapshot(raw))
    assert item.enabled
    assert item.text == "Shut Down"
    assert vm.finder_shutdown_y(item) == 140


def test_shutdown_rejects_ambiguous_or_fuzzy_labels():
    fixture = Path(vm.__file__).parent / "tests/fixtures/uidump-finder-with-background-alert.json"
    raw = json.loads(fixture.read_text())
    special = next(menu for menu in raw["menuBar"]["menus"] if menu["title"] == "Special")
    shutdown = next(item for item in special["items"] if item["text"] == "Shut Down ")
    shutdown["text"] = "Shut  Down"
    with pytest.raises(AssertionError, match="expected one measured"):
        vm.finder_shutdown_item(uidump.Snapshot(raw))


# #2025: these two tests end on the event they check (confirm() turning true), not on a wall-clock
# budget. The timeout is a hang-only bound that a healthy run never approaches; a 0.2 s budget
# failed under `taskpolicy -b` because one descheduled 50 ms sleep could consume it. The selection
# count is exact regardless of scheduling because _finder_shutdown_select consults confirm() after
# every selection. A regression still fails: a selector that never reissues exhausts the hang
# bound and raises, and one that ignores confirm() reissues until the bound and raises.
_HANG_ONLY_TIMEOUT = 30.0


def test_shutdown_selection_reissues_a_dropped_drag_until_confirmed():
    class _Vnc:
        def __init__(self): self.selections = 0
        def menu_select(self, *args): self.selections += 1

    vnc = _Vnc()
    vm._finder_shutdown_select(
        vnc, item_y=160, confirm=lambda: vnc.selections >= 2,
        timeout=_HANG_ONLY_TIMEOUT, settle=0.01)
    assert vnc.selections == 2


def test_shutdown_selection_does_not_repeat_a_confirmed_drag():
    class _Vnc:
        def __init__(self): self.selections = 0
        def menu_select(self, *args): self.selections += 1

    vnc = _Vnc()
    vm._finder_shutdown_select(
        vnc, item_y=140, confirm=lambda: True, timeout=_HANG_ONLY_TIMEOUT, settle=0.01)
    assert vnc.selections == 1


def test_shutdown_selection_confirms_after_a_settle_window_lost_to_preemption(monkeypatch):
    # Deterministic model of the loaded-host case: the harness is descheduled for longer than the
    # settle window between any two clock reads, so the window has always expired by the time it
    # is checked. The drag took effect, so the selector must still consult confirm() and must not
    # issue a second Shut Down selection. The pre-#2025 selector, which only confirmed while
    # `now < settle_until`, reissued here until the deadline and raised.
    now = [0.0]

    def _preempted_clock():
        now[0] += 5.0  # longer than settle, well inside the deadline
        return now[0]

    monkeypatch.setattr(vm.time, "monotonic", _preempted_clock)
    monkeypatch.setattr(vm.time, "sleep", lambda s: None)

    class _Vnc:
        def __init__(self): self.selections = 0
        def menu_select(self, *args): self.selections += 1

    vnc = _Vnc()
    vm._finder_shutdown_select(
        vnc, item_y=160, confirm=lambda: vnc.selections >= 1, timeout=60.0, settle=1.0)
    assert vnc.selections == 1


def test_shutdown_selection_fails_closed_without_powerdown():
    class _Vnc:
        def menu_select(self, *args): pass

    with pytest.raises(siliconsheep.AcceptanceError, match="never took effect after"):
        vm._finder_shutdown_select(
            _Vnc(), item_y=160, confirm=lambda: False, timeout=0.03, settle=0.01)


def _profile(vm_home: Path, source: Path, digest: str) -> dict:
    disk = vm_home / "system.dsk"
    disk.write_bytes(b"managed")
    return {
        "storage_topology": "native-separate-v1",
        "installer_media": None,
        "system_disk": str(disk),
        "disk_paths": [str(disk.resolve())],
        "system_disk_import": {
            "source_path": str(source.resolve()), "source_sha256": digest,
        },
    }


def test_managed_clone_identity_binds_disk_and_nvram_to_private_vm_home(tmp_path):
    source = tmp_path / "source.dsk"
    source.write_bytes(b"source")
    home = tmp_path / "VMs" / "vm-1"
    home.mkdir(parents=True)
    identity = vm.validate_managed_clone(_profile(home, source, "abc"), home, source, "abc")
    assert identity["vmHome"] == str(home.resolve())
    assert identity["systemDisk"] == str((home / "system.dsk").resolve())
    assert identity["nvram"] == str(home.resolve() / vm.NVRAM_NAME)
    assert vm.identity_unchanged(identity)


@pytest.mark.parametrize("mutation", ["optical", "shared-source", "extra-disk", "wrong-provenance"])
def test_managed_clone_identity_rejects_ambiguous_or_nonprivate_config(tmp_path, mutation):
    source = tmp_path / "source.dsk"
    source.write_bytes(b"source")
    home = tmp_path / "VMs" / "vm-1"
    home.mkdir(parents=True)
    profile = _profile(home, source, "abc")
    if mutation == "optical":
        profile["installer_media"] = "/tmp/install.iso"
    elif mutation == "shared-source":
        profile["system_disk"] = str(source)
        profile["disk_paths"] = [str(source.resolve())]
    elif mutation == "extra-disk":
        profile["disk_paths"].append("/tmp/other.dsk")
    else:
        profile["system_disk_import"]["source_sha256"] = "wrong"
    with pytest.raises(siliconsheep.AcceptanceError):
        vm.validate_managed_clone(profile, home, source, "abc")


def test_optical_prefs_gate_requires_nocdrom_and_rejects_a_path(tmp_path):
    prefs = tmp_path / "prefs"
    prefs.write_text("nocdrom true\ndisk /tmp/system.dsk\n")
    vm.require_no_optical_prefs(prefs)
    prefs.write_text("nocdrom true\ncdrom /tmp/install.iso\n")
    with pytest.raises(siliconsheep.AcceptanceError):
        vm.require_no_optical_prefs(prefs)


def _snapshot(*, title: str, ptr: str, special: bool, extra_windows=(),
              ticks: int = 1, empty_menus: bool = False, items=(),
              is_dialog: bool = False) -> uidump.Snapshot:
    menus = ([] if empty_menus else
             ([{"id": 260, "title": "Special", "items": []}]
              if special else [{"id": 256, "title": "File", "items": []}]))
    windows = [{
        "index": 0, "ptr": ptr, "title": title, "windowClass": "document",
        "isDialog": is_dialog, "active": True, "visible": True, "collapsed": False,
        "role": "desktop" if title == "Desktop" else None,
        "contentBounds": {"left": 0, "top": 20, "right": 640, "bottom": 480},
        "structBounds": {"left": 0, "top": 20, "right": 640, "bottom": 480},
        "items": list(items),
    }, *extra_windows]
    return uidump.Snapshot({
        "schemaVersion": 1, "backend": "A", "sysVersion": "9.2.2", "ticks": ticks,
        "screen": {"width": 640, "height": 480}, "menuBar": {"menus": menus},
        "modalActive": False, "frontWindowIndex": 0, "windows": windows,
    })


def _memory_control(index: int, text: str, value: int) -> dict:
    bounds = {4: (144, 190, 181, 202), 5: (144, 204, 181, 216)}.get(
        index, (144, 180 + index * 14, 181, 192 + index * 14))
    return {
        "index": index, "type": "control", "text": text, "value": value,
        "enabled": True, "hilite": 0,
        "rect": dict(zip(("left", "top", "right", "bottom"), bounds)),
        "crect": dict(zip(("left", "top", "right", "bottom"), bounds)),
    }


def _virtual_memory_header() -> dict:
    return {
        "index": 2, "type": "staticText", "text": "Virtual Memory", "enabled": True,
        "rect": {"left": 144, "top": 170, "right": 249, "bottom": 182},
    }


def test_pending_on_receipt_requires_exact_live_titles_and_records_no_click():
    snap = _snapshot(
        title="Memory", ptr="memory", special=False, is_dialog=True,
        items=(_virtual_memory_header(), _memory_control(4, "On", 1),
               _memory_control(5, "Off", 0)),
    )
    receipt = vm.require_pending_on_receipt(snap)
    assert receipt["requestedOn"] is True
    assert receipt["on"]["value"] == 1
    assert receipt["off"]["value"] == 0
    assert receipt["paneClicked"] is False


@pytest.mark.parametrize("items", [
    (_virtual_memory_header(), _memory_control(4, "On", 1)),
    (_virtual_memory_header(), _memory_control(4, "On", 1), _memory_control(5, "Off", 0),
     _memory_control(5, "Off", 0)),
    (_virtual_memory_header(), _memory_control(4, "ON", 1), _memory_control(5, "Off", 0)),
])
def test_pending_on_receipt_rejects_missing_duplicate_or_nonexact_titles(items):
    snap = _snapshot(title="Memory", ptr="memory", special=False,
                     is_dialog=True, items=items)
    with pytest.raises(AssertionError, match="absent or duplicated|did not match"):
        vm.require_pending_on_receipt(snap)


@pytest.mark.parametrize("on,off", [(0, 1), (0, 0), (1, 1)])
def test_pending_on_receipt_does_not_click_to_manufacture_requested_state(on, off):
    snap = _snapshot(
        title="Memory", ptr="memory", special=False, is_dialog=True,
        items=(_virtual_memory_header(), _memory_control(4, "On", on),
               _memory_control(5, "Off", off)),
    )
    with pytest.raises(AssertionError, match="no pane click made"):
        vm.require_pending_on_receipt(snap)


def test_post_restart_recovery_closes_only_authenticated_finder_documents(
        monkeypatch, tmp_path):
    restored = _snapshot(title="Control Panels", ptr="panels", special=True)
    desktop = _snapshot(title="Desktop", ptr="desktop", special=True)
    snapshots = [restored, desktop]
    monkeypatch.setattr(vm.uidump, "snapshot", lambda *args, **kwargs: snapshots.pop(0))

    class Vnc:
        keys = []
        def key(self, key): self.keys.append(key)
    class Proc:
        @staticmethod
        def poll(): return None

    vnc = Vnc()
    result = vm.recover_finder_desktop(
        vnc, tmp_path / "ui", tmp_path, Proc(), sleep=lambda _: None)
    assert result.front_window().title == "Desktop"
    assert vnc.keys == ["super-w"]
    assert (tmp_path / "post-restart-restored-0.uidump.json").is_file()


def test_post_restart_recovery_rejects_modal_without_typing(monkeypatch, tmp_path):
    modal = _snapshot(title="Alert", ptr="alert", special=True, is_dialog=True)
    modal.raw["modalActive"] = True
    monkeypatch.setattr(vm.uidump, "snapshot", lambda *args, **kwargs: modal)

    class Vnc:
        keys = []
        def key(self, key): self.keys.append(key)
    class Proc:
        @staticmethod
        def poll(): return None

    vnc = Vnc()
    with pytest.raises(TimeoutError, match="modal blocked"):
        vm.recover_finder_desktop(
            vnc, tmp_path / "ui", tmp_path, Proc(), sleep=lambda _: None)
    assert vnc.keys == []
    assert (tmp_path / "post-restart-finder-modal.uidump.json").is_file()


def _control_strip_snapshot(*, ticks: int, ptr: str = "0x0f497ac0") -> uidump.Snapshot:
    """Exact shape of LC-T2's work/ui/ns_ui.A.json during a Control Strip idle tick (#3388)."""
    return uidump.Snapshot({
        "schemaVersion": 1, "backend": "A", "nonce": f"cs-{ticks}", "ticks": ticks,
        "sysVersion": "9.2.2", "coords": "global", "text": "utf-8",
        "screen": {"width": 640, "height": 480, "depth": 32},
        "menuBar": {"height": 20, "menus": []},
        "modalActive": False, "frontWindowIsDialogRecord": False,
        "frontWindowIndex": 0,
        "windows": [{
            "index": 0, "ptr": ptr, "title": "", "windowClass": "document",
            "modality": "none", "wdefVariant": -1, "isDialog": False,
            "active": True, "visible": True, "collapsed": False,
            "contentBounds": {"left": 0, "top": 0, "right": 0, "bottom": 0},
            "structBounds": {"left": 7, "top": 25, "right": 424, "bottom": 272},
            "items": [],
        }],
    })


def _lct2_alternation_log(*, cycles: int = 24) -> str:
    """Observed LC-T2 [APP] stream: Finder (1 tick) / Control Strip Extension (29 ticks)."""
    lines = [
        "[APP] frontApp='Finder' modal=0 win=0xc70430 title='Control Panels' ticks=4395",
        "[APP] frontApp='Control Strip Extension' modal=0 win=0xf497ac0 title='' ticks=4416",
    ]
    for idx in range(cycles):
        base = 4445 + idx * 30
        lines.append(
            f"[APP] frontApp='Finder' modal=0 win=0xc70430 title='Control Panels' ticks={base}")
        lines.append(
            f"[APP] frontApp='Control Strip Extension' modal=0 win=0xf497ac0 title='' ticks={base + 1}")
    return "\n".join(lines) + "\n"


def test_post_restart_recovery_replays_lct2_finder_control_strip_alternation(
        monkeypatch, tmp_path):
    boot_log = tmp_path / "boot.log"
    boot_log.write_text(_lct2_alternation_log(cycles=24))
    # 15 consecutive Control Strip snapshots (more than attempts=12), then Finder
    # 'Control Panels' (closed via super-w), then 5 more Control Strip snapshots, then Desktop.
    snapshots = [
        *(_control_strip_snapshot(ticks=4455 + idx * 30) for idx in range(15)),
        _snapshot(title="Control Panels", ptr="0x00c70430", special=True, ticks=4925),
        *(_control_strip_snapshot(ticks=4935 + idx * 30) for idx in range(5)),
        _snapshot(title="Desktop", ptr="0x00c70000", special=True, ticks=5135),
    ]
    monkeypatch.setattr(vm.uidump, "snapshot", lambda *args, **kwargs: snapshots.pop(0))

    class Vnc:
        def __init__(self): self.keys = []
        def key(self, key): self.keys.append(key)

    class Proc:
        @staticmethod
        def poll(): return None

    sleeps: list[float] = []
    clock = [0.0]

    def fake_sleep(dt: float) -> None:
        sleeps.append(dt)
        clock[0] += dt

    vnc = Vnc()
    result = vm.recover_finder_desktop(
        vnc, tmp_path / "ui", tmp_path, Proc(), attempts=12, boot_log=boot_log,
        timeout=30.0, monotonic=lambda: clock[0], sleep=fake_sleep,
        poll_interval=0.35, transient_sleep=0.13,
    )
    assert result.front_window().title == "Desktop"
    assert vnc.keys == ["super-w"]
    assert sleeps.count(0.13) == 20
    assert sleeps.count(0.35) == 1
    assert (tmp_path / "post-restart-restored-0.uidump.json").is_file()


def test_post_restart_recovery_fails_closed_on_stuck_control_strip_past_deadline(
        monkeypatch, tmp_path):
    boot_log = tmp_path / "boot.log"
    boot_log.write_text(_lct2_alternation_log(cycles=24))
    monkeypatch.setattr(
        vm.uidump, "snapshot",
        lambda *args, **kwargs: _control_strip_snapshot(ticks=5127),
    )

    class Vnc:
        def __init__(self): self.keys = []
        def key(self, key): self.keys.append(key)

    class Proc:
        @staticmethod
        def poll(): return None

    clock = [0.0]

    def fake_sleep(dt: float) -> None:
        clock[0] += dt

    vnc = Vnc()
    with pytest.raises(TimeoutError, match="transient Control Strip Extension"):
        vm.recover_finder_desktop(
            vnc, tmp_path / "ui", tmp_path, Proc(), attempts=12, boot_log=boot_log,
            timeout=1.5, monotonic=lambda: clock[0], sleep=fake_sleep,
            transient_sleep=0.15,
        )
    assert vnc.keys == []
    assert clock[0] >= 1.5


def test_post_restart_recovery_fails_closed_on_stale_control_strip_ticks(
        monkeypatch, tmp_path):
    boot_log = tmp_path / "boot.log"
    boot_log.write_text(
        "[APP] frontApp='Finder' modal=0 win=0xc70430 title='Control Panels' ticks=4445\n"
        "[APP] frontApp='Control Strip Extension' modal=0 win=0xf497ac0 title='' ticks=4446\n"
    )
    calls = []
    # 74 ticks after 4446 (>= 60): Control Strip has not yielded back to Finder.
    monkeypatch.setattr(
        vm.uidump, "snapshot",
        lambda *args, **kwargs: calls.append(1) or _control_strip_snapshot(ticks=4520),
    )

    class Vnc:
        def __init__(self): self.keys = []
        def key(self, key): self.keys.append(key)

    class Proc:
        @staticmethod
        def poll(): return None

    vnc = Vnc()
    with pytest.raises(TimeoutError, match="waiting out nonmodal background ownership"):
        vm.recover_finder_desktop(
            vnc, tmp_path / "ui", tmp_path, Proc(), attempts=3, boot_log=boot_log,
            sleep=lambda _: None,
        )
    assert len(calls) == 3
    assert vnc.keys == []


def test_post_restart_recovery_fails_closed_on_persistent_non_finder_app(
        monkeypatch, tmp_path):
    boot_log = tmp_path / "boot.log"
    boot_log.write_text(
        "[APP] frontApp='Finder' modal=0 win=0xc70430 title='Desktop' ticks=4445\n"
        "[APP] frontApp='SimpleText' modal=0 win=0x0f500000 title='Read Me' ticks=4446\n"
    )
    calls = []
    other_app = _snapshot(title="Read Me", ptr="0x0f500000", special=False, ticks=4450)
    monkeypatch.setattr(
        vm.uidump, "snapshot",
        lambda *args, **kwargs: calls.append(1) or other_app,
    )

    class Vnc:
        def __init__(self): self.keys = []
        def key(self, key): self.keys.append(key)

    class Proc:
        @staticmethod
        def poll(): return None

    vnc = Vnc()
    with pytest.raises(TimeoutError, match="waiting out nonmodal background ownership"):
        vm.recover_finder_desktop(
            vnc, tmp_path / "ui", tmp_path, Proc(), attempts=3, boot_log=boot_log,
            sleep=lambda _: None,
        )
    assert len(calls) == 3
    assert vnc.keys == []


def test_post_restart_recovery_fails_closed_on_modal_in_app_stream(
        monkeypatch, tmp_path):
    boot_log = tmp_path / "boot.log"
    boot_log.write_text(
        "[APP] frontApp='Finder' modal=0 win=0xc70430 title='Control Panels' ticks=4445\n"
        "[APP] frontApp='Control Strip Extension' modal=0 win=0xf497ac0 title='' ticks=4446\n"
        "[APP] frontApp='Memory' modal=1 win=0xf3e9450 title='Memory' ticks=4460\n"
    )
    calls = []
    monkeypatch.setattr(
        vm.uidump, "snapshot",
        lambda *args, **kwargs: calls.append(1) or _control_strip_snapshot(ticks=4450),
    )

    class Vnc:
        def __init__(self): self.keys = []
        def key(self, key): self.keys.append(key)

    class Proc:
        @staticmethod
        def poll(): return None

    vnc = Vnc()
    with pytest.raises(TimeoutError, match="waiting out nonmodal background ownership"):
        vm.recover_finder_desktop(
            vnc, tmp_path / "ui", tmp_path, Proc(), attempts=3, boot_log=boot_log,
            sleep=lambda _: None,
        )
    assert len(calls) == 3
    assert vnc.keys == []


def test_post_restart_recovery_fails_closed_on_emulator_exit(monkeypatch, tmp_path):
    boot_log = tmp_path / "boot.log"
    boot_log.write_text(_lct2_alternation_log(cycles=4))
    monkeypatch.setattr(
        vm.uidump, "snapshot",
        lambda *args, **kwargs: _control_strip_snapshot(ticks=4455),
    )

    class Vnc:
        def key(self, key): raise AssertionError("should not type")

    class Proc:
        def __init__(self): self.polls = 0
        def poll(self):
            self.polls += 1
            return None if self.polls <= 2 else 1

    with pytest.raises(RuntimeError, match="emulator exited while recovering Finder Desktop"):
        vm.recover_finder_desktop(
            Vnc(), tmp_path / "ui", tmp_path, Proc(), attempts=12, boot_log=boot_log,
            sleep=lambda _: None,
        )


def test_post_restart_recovery_same_pid_restart_ignores_prior_generation_ticks(
        monkeypatch, tmp_path):
    boot_log = tmp_path / "boot.log"
    boot_log.write_text(
        "[APP] frontApp='Finder' modal=0 win=0xc70430 title='Desktop' ticks=5000\n"
        "[CUDA] authentic guest RESET acknowledged; unwinding CPU\n"
        "[APP] frontApp='Finder' modal=0 win=0xc70430 title='Control Panels' ticks=400\n"
        "[APP] frontApp='Control Strip Extension' modal=0 win=0xf497ac0 title='' ticks=401\n"
        "[APP] frontApp='Finder' modal=0 win=0xc70430 title='Desktop' ticks=430\n"
    )
    snapshots = [
        _control_strip_snapshot(ticks=415),
        _control_strip_snapshot(ticks=420),
        _snapshot(title="Desktop", ptr="0x00c70000", special=True, ticks=430),
    ]
    monkeypatch.setattr(vm.uidump, "snapshot", lambda *args, **kwargs: snapshots.pop(0))

    class Vnc:
        def key(self, key): raise AssertionError("should not type")

    class Proc:
        @staticmethod
        def poll(): return None

    # attempts=1 proves the two generation-1 Control Strip snapshots did not burn attempt budget.
    result = vm.recover_finder_desktop(
        Vnc(), tmp_path / "ui", tmp_path, Proc(), attempts=1, boot_log=boot_log,
        sleep=lambda _: None,
    )
    assert result.front_window().title == "Desktop"


def test_post_restart_recovery_preserves_attempt_window_without_boot_log_or_timeout(
        monkeypatch, tmp_path):
    """Callers without boot_log/timeout (e.g. run_hilite_persistence.py) keep full attempts."""
    background = _snapshot(title="Background", ptr="0x0f500000", special=False, ticks=100)
    desktop = _snapshot(title="Desktop", ptr="0x00c70000", special=True, ticks=200)
    # 35 background snapshots at 1.5s each = 52.5s (> 30s), then Desktop on attempt 36 (< 40).
    snapshots = [background] * 35 + [desktop]
    snap_timeouts: list[float] = []

    def fake_snapshot(ui, *, timeout=5.0):
        snap_timeouts.append(timeout)
        return snapshots.pop(0)

    monkeypatch.setattr(vm.uidump, "snapshot", fake_snapshot)

    class Vnc:
        def key(self, key): raise AssertionError("should not type")

    class Proc:
        @staticmethod
        def poll(): return None

    clock = [0.0]

    def slow_sleep(_seconds: float) -> None:
        clock[0] += 1.5

    result = vm.recover_finder_desktop(
        Vnc(), tmp_path / "ui", tmp_path, Proc(),
        attempts=40, monotonic=lambda: clock[0], sleep=slow_sleep,
    )
    assert result.front_window().title == "Desktop"
    assert clock[0] == pytest.approx(52.5)
    assert snap_timeouts == [5.0] * 36


def _hidden_parent(ptr: str) -> dict:
    return {
        "index": 1, "ptr": ptr, "title": "System Folder",
        "windowClass": "document", "isDialog": False, "active": False,
        "visible": False, "collapsed": False,
        "contentBounds": {"left": -1, "top": -15, "right": -1, "bottom": -15},
        "structBounds": {"left": -1, "top": -15, "right": -1, "bottom": -15},
        "items": [],
    }


def test_named_control_panels_window_is_an_authenticated_finder_child():
    before = _snapshot(title="System Folder", ptr="0x10935890", special=True)
    after = _snapshot(title="Control Panels", ptr="0x10e66530", special=True,
                      extra_windows=(_hidden_parent("0x10935890"),))
    assert vm.finder_child_transition(before, after, expected_title="Control Panels")
    assert not vm.memory_panel_transition(before, after)


def test_finder_child_transition_accepts_visible_inactive_parent():
    before = _snapshot(title="System Folder", ptr="parent", special=True)
    visible_parent = _hidden_parent("parent")
    visible_parent["visible"] = True
    assert vm.finder_child_transition(
        before, _snapshot(title="Control Panels", ptr="child", special=True,
                          extra_windows=(visible_parent,)), expected_title="Control Panels")


def test_finder_child_transition_rejects_active_parent_stale_child_or_nonfinder():
    before = _snapshot(title="System Folder", ptr="parent", special=True)
    assert not vm.finder_child_transition(
        before, _snapshot(title="Control Panels", ptr="parent", special=True),
        expected_title="Control Panels")
    active_parent = _hidden_parent("parent")
    active_parent["visible"] = True
    active_parent["active"] = True
    assert not vm.finder_child_transition(
        before, _snapshot(title="Control Panels", ptr="child", special=True,
                          extra_windows=(active_parent,)), expected_title="Control Panels")
    stale_child = _hidden_parent("child")
    stale_child["title"] = "Control Panels"
    before_with_stale_child = _snapshot(
        title="System Folder", ptr="parent", special=True,
        extra_windows=(stale_child,))
    assert not vm.finder_child_transition(
        before_with_stale_child,
        _snapshot(title="Control Panels", ptr="child", special=True,
                  extra_windows=(_hidden_parent("parent"),)), expected_title="Control Panels")
    assert not vm.finder_child_transition(
        before, _snapshot(title="Control Panels", ptr="child", special=False),
        expected_title="Control Panels")
    assert not vm.finder_child_transition(
        before, _snapshot(title="untitled", ptr="child", special=True),
        expected_title="Control Panels")


def test_memory_panel_requires_named_new_window_and_finder_ownership_loss():
    before = _snapshot(title="untitled", ptr="control-panels", special=True)
    assert vm.memory_panel_transition(
        before, _snapshot(title="Memory", ptr="memory-cdev", special=False))
    assert not vm.memory_panel_transition(
        before, _snapshot(title="Memory", ptr="memory-cdev", special=True))
    assert not vm.memory_panel_transition(
        before, _snapshot(title="untitled", ptr="memory-cdev", special=False))


@pytest.mark.parametrize("arm,opens_memory", [("control", False), ("treatment", True)])
def test_panel_spin_arms_share_preopen_anchor_and_equal_dwell(
        monkeypatch, tmp_path, arm, opens_memory):
    desktop = _snapshot(title="Desktop", ptr="desktop", special=True)
    anchor = _snapshot(title="untitled", ptr="control-panels", special=True)
    memory = _snapshot(title="Memory", ptr="memory", special=False)
    opened = []
    monkeypatch.setattr(vm.uidump, "snapshot", lambda *args, **kwargs: desktop)
    monkeypatch.setattr(vm, "await_actionable_finder", lambda *args, **kwargs: [])
    monkeypatch.setattr(vm, "require_active_finder_parent", lambda *args, **kwargs: desktop)
    monkeypatch.setattr(vm.uidump, "finder_open_and_wait", lambda *args, **kwargs: None)
    monkeypatch.setattr(vm, "open_opaque_finder_child", lambda *args, **kwargs: anchor)
    monkeypatch.setattr(
        vm, "open_memory_panel",
        lambda *args, **kwargs: opened.append(True) or memory,
    )

    class Proc:
        @staticmethod
        def poll(): return None

    class Clock:
        now = 0.0
        def monotonic(self): return self.now
        def sleep(self, seconds): self.now += seconds

    clock = Clock()
    receipt = vm.localize_panel_spin(
        object(), tmp_path / "ui", tmp_path, Proc(), "untitled",
        arm=arm, dwell_seconds=2.0, panel_open_timeout=1.0,
        boot_log=tmp_path / "boot.log", ready_log_offset=0,
        monotonic=clock.monotonic, sleep=clock.sleep,
    )
    assert receipt["status"] == "PASS"
    assert receipt["preOpenAuthenticated"] is True
    assert receipt["memoryOpenAuthenticated"] is opens_memory
    assert bool(opened) is opens_memory
    assert receipt["dwellObservedSeconds"] == pytest.approx(2.0)
    assert receipt["actionWindowDurationSeconds"] == pytest.approx(1.0)
    assert Path(receipt["preOpenUidump"]).is_file()


def test_panel_spin_failed_memory_open_still_dwells_and_is_inconclusive(
        monkeypatch, tmp_path):
    desktop = _snapshot(title="Desktop", ptr="desktop", special=True)
    anchor = _snapshot(title="untitled", ptr="control-panels", special=True)
    monkeypatch.setattr(vm.uidump, "snapshot", lambda *args, **kwargs: desktop)
    monkeypatch.setattr(vm, "await_actionable_finder", lambda *args, **kwargs: [])
    monkeypatch.setattr(vm, "require_active_finder_parent", lambda *args, **kwargs: desktop)
    monkeypatch.setattr(vm.uidump, "finder_open_and_wait", lambda *args, **kwargs: None)
    monkeypatch.setattr(vm, "open_opaque_finder_child", lambda *args, **kwargs: anchor)
    monkeypatch.setattr(
        vm, "open_memory_panel",
        lambda *args, **kwargs: (_ for _ in ()).throw(TimeoutError("pane not authenticated")),
    )

    class Proc:
        @staticmethod
        def poll(): return None

    class Clock:
        now = 0.0
        def monotonic(self): return self.now
        def sleep(self, seconds): self.now += seconds

    clock = Clock()
    receipt = vm.localize_panel_spin(
        object(), tmp_path / "ui", tmp_path, Proc(), "untitled",
        arm="treatment", dwell_seconds=3.0, panel_open_timeout=2.0,
        boot_log=tmp_path / "boot.log", ready_log_offset=0,
        monotonic=clock.monotonic, sleep=clock.sleep,
    )
    assert receipt["status"] == "INCONCLUSIVE"
    assert receipt["actionAttempted"] is True
    assert receipt["memoryOpenAuthenticated"] is False
    assert receipt["actionFailureReason"] == "pane not authenticated"
    assert receipt["actionWindowDurationSeconds"] == pytest.approx(2.0)
    assert receipt["dwellObservedSeconds"] == pytest.approx(3.0)
    assert receipt["periodicUidumps"]


def test_preopen_stabilization_failure_records_state_and_still_dwells(
        monkeypatch, tmp_path):
    blocked = _snapshot(title="", ptr="dialog", special=True)
    monkeypatch.setattr(vm.uidump, "snapshot", lambda *args, **kwargs: blocked)
    monkeypatch.setattr(
        vm, "await_actionable_finder",
        lambda *args, **kwargs: (_ for _ in ()).throw(TimeoutError("caret-zero dialog")),
    )

    class Proc:
        @staticmethod
        def poll(): return None

    class Clock:
        now = 0.0
        def monotonic(self): return self.now
        def sleep(self, seconds): self.now += seconds

    clock = Clock()
    receipt = vm.localize_panel_spin(
        object(), tmp_path / "ui", tmp_path, Proc(), "untitled",
        arm="control", dwell_seconds=2.0, panel_open_timeout=1.0,
        boot_log=tmp_path / "boot.log", ready_log_offset=0,
        monotonic=clock.monotonic, sleep=clock.sleep,
    )
    assert receipt["status"] == "INCONCLUSIVE"
    assert receipt["finderStabilized"] is False
    assert receipt["reason"] == "caret-zero dialog"
    assert receipt["dwellObservedSeconds"] == pytest.approx(2.0)
    assert Path(receipt["preOpenFailureUidump"]).is_file()


def test_actionable_finder_requires_three_fresh_desktop_nonces(monkeypatch, tmp_path):
    snapshots = []
    for index in range(3):
        snap = _snapshot(title="Desktop", ptr="desktop", special=True, ticks=index + 1)
        snap.raw["nonce"] = f"nonce-{index}"
        snapshots.append(snap)
    monkeypatch.setattr(vm.uidump, "snapshot", lambda *args, **kwargs: snapshots.pop(0))

    class Vnc:
        keys = []
        def key(self, key): self.keys.append(key)
    class Proc:
        @staticmethod
        def poll(): return None
    class Clock:
        now = 0.0
        def monotonic(self): return self.now
        def sleep(self, seconds): self.now += seconds

    vnc, clock = Vnc(), Clock()
    boot_log = tmp_path / "boot.log"
    boot_log.write_text(
        "[READY] desktop settled\n"
        "[APP] frontApp='FBC Indexing Scheduler' title=''\n"
        "[APP] frontApp='Finder' title='Desktop'\n")
    paths = vm.await_actionable_finder(
        vnc, tmp_path / "ui", tmp_path, Proc(), arm="control", timeout=2.0,
        boot_log=boot_log, ready_log_offset=len("[READY] desktop settled\n"),
        monotonic=clock.monotonic, sleep=clock.sleep,
    )
    assert vnc.keys == ["esc"]
    assert len(paths) == 3
    assert all(Path(path).is_file() for path in paths)


def test_actionable_finder_retries_control_strip_and_resets_streak(
        monkeypatch, tmp_path):
    snapshots = []
    for nonce, ticks in (("before-0", 1), ("before-1", 2)):
        snap = _snapshot(title="Desktop", ptr="desktop", special=True, ticks=ticks)
        snap.raw["nonce"] = nonce
        snapshots.append(snap)
    transient = _snapshot(title="Control Strip", ptr="strip", special=False, ticks=3)
    transient.raw["nonce"] = "transient"
    snapshots.append(transient)
    for index, ticks in enumerate((4, 5, 6)):
        snap = _snapshot(title="Desktop", ptr="desktop", special=True, ticks=ticks)
        snap.raw["nonce"] = f"after-{index}"
        snapshots.append(snap)
    monkeypatch.setattr(vm.uidump, "snapshot", lambda *args, **kwargs: snapshots.pop(0))

    class Vnc:
        def key(self, key): pass
    class Proc:
        @staticmethod
        def poll(): return None
    class Clock:
        now = 0.0
        def monotonic(self): return self.now
        def sleep(self, seconds): self.now += seconds

    boot_log = tmp_path / "boot.log"
    boot_log.write_text(
        "[READY] desktop settled\n"
        "[APP] frontApp='FBC Indexing Scheduler' title=''\n"
        "[APP] frontApp='Finder' title='Desktop'\n")
    clock = Clock()
    paths = vm.await_actionable_finder(
        Vnc(), tmp_path / "ui", tmp_path, Proc(), arm="control", timeout=3.0,
        boot_log=boot_log, ready_log_offset=len("[READY] desktop settled\n"),
        monotonic=clock.monotonic, sleep=clock.sleep)
    assert len(paths) == 3
    assert json.loads(Path(paths[0]).read_text())["nonce"] == "after-0"


def test_actionable_finder_preserves_samples_across_suspect_background_frame(
        monkeypatch, tmp_path):
    snapshots = []
    for nonce, ticks in (("finder-0", 1), ("finder-1", 2)):
        snap = _snapshot(title="Desktop", ptr="desktop", special=True, ticks=ticks)
        snap.raw["nonce"] = nonce
        snapshots.append(snap)
    transient = _snapshot(title="", ptr="strip", special=False, ticks=3,
                          empty_menus=True)
    transient.front_window().suspect = True
    transient.raw["nonce"] = "background"
    snapshots.append(transient)
    final = _snapshot(title="Desktop", ptr="desktop", special=True, ticks=4)
    final.raw["nonce"] = "finder-2"
    snapshots.append(final)
    monkeypatch.setattr(vm.uidump, "snapshot", lambda *args, **kwargs: snapshots.pop(0))

    class Vnc:
        def key(self, key): pass
    class Proc:
        @staticmethod
        def poll(): return None
    class Clock:
        now = 0.0
        def monotonic(self): return self.now
        def sleep(self, seconds): self.now += seconds

    boot_log = tmp_path / "boot.log"
    boot_log.write_text(
        "[READY] desktop settled\n"
        "[APP] frontApp='FBC Indexing Scheduler' title=''\n"
        "[APP] frontApp='Finder' title='Desktop'\n")
    clock = Clock()
    paths = vm.await_actionable_finder(
        Vnc(), tmp_path / "ui", tmp_path, Proc(), arm="control", timeout=2.0,
        boot_log=boot_log, ready_log_offset=len("[READY] desktop settled\n"),
        monotonic=clock.monotonic, sleep=clock.sleep)
    assert [json.loads(Path(path).read_text())["nonce"] for path in paths] == [
        "finder-0", "finder-1", "finder-2",
    ]


def test_after_restart_stabilization_closes_late_restored_finder_document(
        monkeypatch, tmp_path):
    snapshots = []
    initial = _snapshot(title="Desktop", ptr="desktop", special=True, ticks=1)
    initial.raw["nonce"] = "early-desktop"
    snapshots.append(initial)
    restored = _snapshot(title="Control Panels", ptr="panels", special=True, ticks=2)
    restored.raw["nonce"] = "restored"
    snapshots.append(restored)
    for index, ticks in enumerate((3, 4, 5)):
        snap = _snapshot(title="Desktop", ptr="desktop", special=True, ticks=ticks)
        snap.raw["nonce"] = f"final-{index}"
        snapshots.append(snap)
    monkeypatch.setattr(vm.uidump, "snapshot", lambda *args, **kwargs: snapshots.pop(0))

    class Vnc:
        keys = []
        def key(self, key): self.keys.append(key)
    class Proc:
        @staticmethod
        def poll(): return None
    class Clock:
        now = 0.0
        def monotonic(self): return self.now
        def sleep(self, seconds): self.now += seconds

    boot_log = tmp_path / "boot.log"
    boot_log.write_text(
        "[READY] desktop settled\n"
        "[APP] frontApp='FBC Indexing Scheduler' title=''\n"
        "[APP] frontApp='Finder' title='Desktop'\n")
    vnc, clock = Vnc(), Clock()
    paths = vm.await_actionable_finder(
        vnc, tmp_path / "ui", tmp_path, Proc(), arm="after-restart", timeout=3.0,
        boot_log=boot_log, ready_log_offset=len("[READY] desktop settled\n"),
        close_restored_documents=True,
        monotonic=clock.monotonic, sleep=clock.sleep)
    assert vnc.keys == ["esc", "super-w"]
    assert json.loads(Path(paths[0]).read_text())["nonce"] == "final-0"
    assert (tmp_path / "panel-spin-after-restart-restored-0.uidump.json").is_file()


def test_named_suspect_window_resets_finder_samples(monkeypatch, tmp_path):
    snapshots = []
    first = _snapshot(title="Desktop", ptr="desktop", special=True, ticks=1)
    first.raw["nonce"] = "before"
    snapshots.append(first)
    transient = _snapshot(title="Another App", ptr="other", special=False, ticks=2)
    transient.front_window().suspect = True
    transient.raw["nonce"] = "other"
    snapshots.append(transient)
    for index, ticks in enumerate((3, 4, 5)):
        snap = _snapshot(title="Desktop", ptr="desktop", special=True, ticks=ticks)
        snap.raw["nonce"] = f"after-{index}"
        snapshots.append(snap)
    monkeypatch.setattr(vm.uidump, "snapshot", lambda *args, **kwargs: snapshots.pop(0))

    class Vnc:
        def key(self, key): pass
    class Proc:
        @staticmethod
        def poll(): return None
    class Clock:
        now = 0.0
        def monotonic(self): return self.now
        def sleep(self, seconds): self.now += seconds

    boot_log = tmp_path / "boot.log"
    boot_log.write_text(
        "[READY] desktop settled\n"
        "[APP] frontApp='FBC Indexing Scheduler' title=''\n"
        "[APP] frontApp='Finder' title='Desktop'\n")
    clock = Clock()
    paths = vm.await_actionable_finder(
        Vnc(), tmp_path / "ui", tmp_path, Proc(), arm="control", timeout=3.0,
        boot_log=boot_log, ready_log_offset=len("[READY] desktop settled\n"),
        monotonic=clock.monotonic, sleep=clock.sleep)
    assert json.loads(Path(paths[0]).read_text())["nonce"] == "after-0"


def test_actionable_finder_rejects_stable_snapshots_before_post_ready_fbc(
        monkeypatch, tmp_path):
    snapshots = []
    for index in range(3):
        snap = _snapshot(title="Desktop", ptr="desktop", special=True)
        snap.raw["nonce"] = f"nonce-{index}"
        snapshots.append(snap)
    snapshot_calls = []
    monkeypatch.setattr(
        vm.uidump, "snapshot",
        lambda *args, **kwargs: snapshot_calls.append(True) or snapshots.pop(0))
    prefix = (
        "[APP] frontApp='FBC Indexing Scheduler' title=''\n"
        "[APP] frontApp='Finder' title='Desktop'\n"
        "[READY] desktop settled\n")
    boot_log = tmp_path / "boot.log"
    boot_log.write_text(prefix)

    class Proc:
        @staticmethod
        def poll(): return None
    class Clock:
        now = 0.0
        def monotonic(self): return self.now
        def sleep(self, seconds): self.now += seconds

    clock = Clock()
    with pytest.raises(TimeoutError, match="post-READY FBC"):
        vm.await_actionable_finder(
            object(), tmp_path / "ui", tmp_path, Proc(), arm="control", timeout=1.0,
            boot_log=boot_log, ready_log_offset=len(prefix),
            monotonic=clock.monotonic, sleep=clock.sleep)
    assert snapshot_calls == []


def test_localization_finder_retry_reauthenticates_parent(monkeypatch, tmp_path):
    checks = []
    attempts = []
    monkeypatch.setattr(
        vm, "require_active_finder_parent",
        lambda ui, title: checks.append(title))

    def open_once(*args, **kwargs):
        attempts.append(True)
        if len(attempts) == 1:
            raise TimeoutError("transient")
        return _snapshot(title="System Folder", ptr="system", special=True)

    monkeypatch.setattr(vm.uidump, "finder_open_and_wait", open_once)
    proc = type("Proc", (), {"poll": lambda self: None})()
    vm.localization_finder_open_and_wait(
        object(), tmp_path / "ui", proc, "System Folder",
        parent_title="untitled", window_title="System Folder")
    assert checks == ["untitled", "untitled"]


def test_diagnostic_stop_is_exact_pid_and_never_authentic(monkeypatch, tmp_path):
    signals = []
    monkeypatch.setattr(vm.installer, "managed_emulator_pid", lambda home: 4242)
    monkeypatch.setattr(vm.os, "kill", lambda pid, sig: signals.append((pid, sig)))
    proc = type("Proc", (), {
        "poll": lambda self: None, "wait": lambda self, timeout: 143,
    })()
    receipt = vm.diagnostic_stop_for_profile(tmp_path, proc)
    assert signals == [(4242, vm.signal.SIGTERM)]
    assert receipt["authenticGuestShutdown"] is False
    assert receipt["supervisorCode"] == 143


def test_diagnostic_stop_does_not_signal_an_already_exited_process(monkeypatch, tmp_path):
    monkeypatch.setattr(
        vm.installer, "managed_emulator_pid",
        lambda home: pytest.fail("must not resolve a PID after supervisor exit"),
    )
    proc = type("Proc", (), {"poll": lambda self: 1})()
    receipt = vm.diagnostic_stop_for_profile(tmp_path, proc)
    assert receipt["requested"] is False
    assert receipt["processAlreadyExited"] is True
    assert receipt["authenticGuestShutdown"] is False


def test_boot_volume_name_uses_measured_hfs_catalog_not_profile_label(monkeypatch, tmp_path):
    verdict = type("Verdict", (), {
        "is_hfs": True, "system_version": "9.2.2", "volume_name": "untitled",
    })()
    monkeypatch.setattr(vm.bootvol, "classify_boot_volume", lambda path: verdict)
    assert vm.boot_volume_name(tmp_path / "system.dsk") == "untitled"


@pytest.mark.parametrize("is_hfs,version,name", [
    (False, "9.2.2", "untitled"), (True, "9.1", "untitled"),
    (True, "9.2.2", ""), (True, "9.2.2", "bad\x00name"),
])
def test_boot_volume_name_rejects_unqualified_catalog(monkeypatch, tmp_path,
                                                       is_hfs, version, name):
    verdict = type("Verdict", (), {
        "is_hfs": is_hfs, "system_version": version, "volume_name": name,
    })()
    monkeypatch.setattr(vm.bootvol, "classify_boot_volume", lambda path: verdict)
    with pytest.raises(siliconsheep.AcceptanceError):
        vm.boot_volume_name(tmp_path / "system.dsk")


COHERENT_VMON_ACTIVE_LOG = "\n".join([
    "[ARCHITECTURE] architecture=coherent source=default rom=v02.28 vm=on xlate=requested -- "
    "Coherent Memory (#2871): one software translation follows the guest's own page tables "
    "[WP3-K Stage 6]",
    "[WP3-EDP] ARMED route=aperture-redirect jit=xlate-cache-and-legacy-tail",
    "[WP3-EDP] ACTIVE live=0fe07000 forge_owned_changes=0",
    "[VM-STATE] state=guest-controlled source=env (#1897)",
    "[XLATE] VM-SHADOW DECLINED ea=00000000 pa=00000000 pages=0003ff00 -- Coherent VM-on",
    "[SYSV] osVersion=0x0922",
    "[READY] desktop settled",
    "[FILE-MAPPING-GESTALT] generation=0 samples=2 "
    "flmp_err_raw=0000 flmp_oserr=0 flmp_attrs=00000003 "
    "api_present=1 multiple_files_fix=1 vm_err_raw=0000 vm_oserr=0 vm_attrs=00000009 "
    "vm_present=1 file_mapping_on=1 stable=1 integrity=PASS",
    "[CUDA] authentic guest POWERDOWN acknowledged",
])

COHERENT_VMON_OFF_LOG = "\n".join([
    "[ARCHITECTURE] architecture=coherent source=default rom=v02.28 vm=on xlate=requested",
    "[WP3-EDP] ARMED route=aperture-redirect jit=xlate-cache-and-legacy-tail",
    "[WP3-EDP] ACTIVE live=0fe07000 forge_owned_changes=0",
    "[VM-STATE] state=guest-controlled source=env (#1897)",
    "[SYSV] osVersion=0x0922",
    "[READY] desktop settled",
    "[FILE-MAPPING-GESTALT] generation=0 samples=2 "
    "flmp_err_raw=0000 flmp_oserr=0 flmp_attrs=00000003 "
    "api_present=1 multiple_files_fix=1 vm_err_raw=0000 vm_oserr=0 vm_attrs=00000000 "
    "vm_present=0 file_mapping_on=0 stable=1 integrity=PASS",
    "[CUDA] authentic guest RESET acknowledged",
])


def test_coherent_vmon_boot_command_is_opt_in_and_sets_required_env_and_slot(tmp_path):
    cmd = vm.coherent_vmon_boot_command(
        tmp_path / "sys.dsk", tmp_path / "home", tmp_path / "ui",
        label="test-vmon", timeout=300, slot=3, admit=True,
    )
    assert str(vm.BOOT_LOCK) == cmd[0]
    assert "shared" in cmd
    assert "--relaunch-on-restart" not in cmd
    assert "NS_M18_GUEST_VM_OFF=0" in cmd
    assert not any(arg.startswith("NS_M18_COHERENT_VM_ON=") for arg in cmd)
    assert not any(arg.startswith("NS_WP3=") for arg in cmd)
    assert "NS_FILE_MAPPING_GESTALT_OBSERVER=1" in cmd
    assert not any(arg.startswith("NS_NEWWORLD_RESTART=") for arg in cmd)
    assert cmd[-4:] == ["--", TEST_BOOT_ARG, "--slot", "3"]

    no_slot = vm.coherent_vmon_boot_command(
        tmp_path / "sys.dsk", tmp_path / "home", tmp_path / "ui",
        label="test-same", timeout=300, slot=None, admit=False,
    )
    assert "--relaunch-on-restart" not in no_slot
    assert not any(arg.startswith("NS_NEWWORLD_RESTART=") for arg in no_slot)
    assert "--slot" not in no_slot

    with pytest.raises(ValueError, match="HOME"):
        vm.coherent_vmon_boot_command(
            tmp_path / "sys.dsk", tmp_path / "home", tmp_path / "ui",
            label="bad", timeout=300, extra_overlays={"HOME": "/tmp/other"},
        )


def _shifted_memory_snap(dx: int, dy: int, *, on_val: int = 1, off_val: int = 0,
                         on_enabled: bool = True) -> uidump.Snapshot:
    hdr = {
        "index": 2, "type": "staticText", "text": "Virtual Memory", "enabled": True,
        "rect": {"left": 144 + dx, "top": 170 + dy, "right": 249 + dx, "bottom": 182 + dy},
    }
    on_bounds = (144 + dx, 190 + dy, 181 + dx, 202 + dy)
    off_bounds = (144 + dx, 204 + dy, 181 + dx, 216 + dy)
    on_item = {
        "index": 4, "type": "control", "text": "On", "value": on_val,
        "enabled": on_enabled, "hilite": 0,
        "rect": dict(zip(("left", "top", "right", "bottom"), on_bounds)),
        "crect": dict(zip(("left", "top", "right", "bottom"), on_bounds)),
    }
    off_item = {
        "index": 5, "type": "control", "text": "Off", "value": off_val,
        "enabled": True, "hilite": 0,
        "rect": dict(zip(("left", "top", "right", "bottom"), off_bounds)),
        "crect": dict(zip(("left", "top", "right", "bottom"), off_bounds)),
    }
    return _snapshot(title="Memory", ptr="memory", special=False, is_dialog=True,
                     items=(hdr, on_item, off_item))


def test_memory_vm_controls_authenticates_shifted_origin_and_exposes_click_points():
    snap = _shifted_memory_snap(80, 40, on_val=1, off_val=0)
    ctrl = vm.memory_vm_controls(snap)
    assert ctrl["requestedOn"] is True
    assert ctrl["requestedOff"] is False
    assert ctrl["on"]["clickPoint"] == [242, 236]
    assert ctrl["off"]["clickPoint"] == [242, 250]

    disabled = _shifted_memory_snap(0, 0, on_enabled=False)
    with pytest.raises(AssertionError, match="not enabled"):
        vm.memory_vm_controls(disabled)


def test_toggle_memory_vm_converges_after_dropped_click(monkeypatch, tmp_path):
    snaps = [
        _shifted_memory_snap(80, 40, on_val=1, off_val=0),
        _shifted_memory_snap(80, 40, on_val=1, off_val=0),
        _shifted_memory_snap(80, 40, on_val=0, off_val=1),
    ]
    monkeypatch.setattr(vm.uidump, "snapshot", lambda *args, **kwargs: snaps.pop(0))

    class VncStub:
        def __init__(self):
            self.clicks = []
        def click_when_converged(self, x, y, settle=3.0):
            self.clicks.append((x, y))
    class ProcStub:
        @staticmethod
        def poll(): return None

    vnc = VncStub()
    receipt = vm.toggle_memory_vm(
        vnc, tmp_path / "ui", ProcStub(), target_on=False,
        artifacts=tmp_path, label="t1", attempts=4, settle=0.0, sleep=lambda _: None,
    )
    assert receipt["converged"] is True
    assert receipt["paneClicked"] is True
    assert receipt["attempts"] == 2
    assert vnc.clicks == [(242, 250), (242, 250)]
    assert receipt["after"]["requestedOff"] is True


def test_qualify_coherent_vmon_boot_passes_active_and_off_and_rejects_mutations():
    clean_dserr = {"status": "clean", "code": "0000"}
    active = vm.qualify_coherent_vmon_boot(
        COHERENT_VMON_ACTIVE_LOG, expect_vm_active=True,
        require_powerdown=True, dserr=clean_dserr,
    )
    assert active["status"] == "PASS"
    assert active["gestalt"]["fileMappingOn"] is True

    toggled_off = vm.qualify_coherent_vmon_boot(
        COHERENT_VMON_OFF_LOG, expect_vm_active=False,
        require_reset=True, require_dserr_clean=False, dserr={"status": "unmeasured"},
    )
    assert toggled_off["status"] == "PASS"
    assert toggled_off["gestalt"]["fileMappingOn"] is False

    for needle in (
        "architecture=coherent",
        "vm=on",
        "[WP3-EDP] ARMED",
        "[WP3-EDP] ACTIVE",
        "[VM-STATE] state=guest-controlled",
        "[XLATE] VM-SHADOW DECLINED",
        "[SYSV] osVersion=0x0922",
        "[READY] desktop settled",
        "[CUDA] authentic guest POWERDOWN acknowledged",
    ):
        mutated = COHERENT_VMON_ACTIVE_LOG.replace(needle, "MUTATED")
        res = vm.qualify_coherent_vmon_boot(
            mutated, expect_vm_active=True, require_powerdown=True, dserr=clean_dserr,
        )
        assert res["status"] == "FAIL", f"mutation removing {needle!r} unexpectedly passed"

    hybrid_mutated = COHERENT_VMON_ACTIVE_LOG + "\n[VM-STATE] decision=declined disk-asked-for-VM\n"
    assert vm.qualify_coherent_vmon_boot(
        hybrid_mutated, expect_vm_active=True, require_powerdown=True, dserr=clean_dserr,
    )["status"] == "FAIL"

    unexpected_shadow = COHERENT_VMON_OFF_LOG + "\n[XLATE] VM-SHADOW DECLINED ea=0 pa=0 pages=1\n"
    assert vm.qualify_coherent_vmon_boot(
        unexpected_shadow, expect_vm_active=False, require_reset=True,
        require_dserr_clean=False, dserr={"status": "unmeasured"},
    )["status"] == "FAIL"

    bomb = vm.qualify_coherent_vmon_boot(
        COHERENT_VMON_ACTIVE_LOG, expect_vm_active=True, require_powerdown=True,
        dserr={"status": "bomb", "code": "000a"},
    )
    assert bomb["status"] == "FAIL"


def test_split_same_pid_generations_isolates_three_cycles():
    gen0 = COHERENT_VMON_ACTIVE_LOG.replace(
        "[CUDA] authentic guest POWERDOWN acknowledged",
        "[CUDA] authentic guest RESET acknowledged",
    )
    gen1 = COHERENT_VMON_OFF_LOG.replace("generation=0", "generation=1")
    gen2 = COHERENT_VMON_ACTIVE_LOG.replace("generation=0", "generation=2").replace(
        "[XLATE] VM-SHADOW DECLINED ea=00000000 pa=00000000 pages=0003ff00 -- Coherent VM-on\n",
        "",
    )
    combined = "\n".join([gen0, gen1, gen2]) + "\n"
    segs = vm.split_same_pid_generations(combined)
    assert len(segs) == 3
    clean = {"status": "clean", "code": "0000"}
    assert vm.qualify_coherent_vmon_boot(
        segs[0], expect_vm_active=True, expected_generation=0, require_reset=True,
        require_dserr_clean=False, dserr={"status": "unmeasured"},
    )["status"] == "PASS"
    assert vm.qualify_coherent_vmon_boot(
        segs[1], expect_vm_active=False, expected_generation=1, require_reset=True,
        require_dserr_clean=False, startup_log=segs[0], dserr={"status": "unmeasured"},
    )["status"] == "PASS"
    assert vm.qualify_coherent_vmon_boot(
        segs[2], expect_vm_active=True, expected_generation=2, require_powerdown=True,
        startup_log=segs[0], dserr=clean,
    )["status"] == "PASS"
    assert vm.qualify_coherent_vmon_boot(
        segs[2] + "\n[NW-VM-SHADOW] INSTALLED\n", expect_vm_active=True,
        expected_generation=2, require_powerdown=True, startup_log=segs[0], dserr=clean,
    )["status"] == "FAIL"


def test_qualify_coherent_vmon_lifecycle_requires_legs_toggles_and_vm_storage():
    legs = [
        {"name": "initial-on", "expectVmActive": True, "status": "PASS", "failures": []},
        {"name": "toggled-off", "expectVmActive": False, "status": "PASS", "failures": []},
        {"name": "re-enabled-on", "expectVmActive": True, "status": "PASS", "failures": []},
        {"name": "persistence-relaunch", "expectVmActive": True, "status": "PASS", "failures": []},
    ]
    panels = {
        "toggleOff": {"converged": True, "paneClicked": True, "targetOn": False},
        "toggleOn": {"converged": True, "paneClicked": True, "targetOn": True},
        "reEnabledVerify": {"requestedOn": True},
    }
    vm_storage = {
        "initial": {"present": False, "record": None},
        "afterReEnable": {"present": True, "record": {"cnid": 2783, "size": 269484032}},
        "afterPersistenceRelaunch": {"present": True, "record": {"cnid": 2783, "size": 269484032}},
    }
    ok = vm.qualify_coherent_vmon_lifecycle(
        legs=legs, vm_storage_receipt=vm_storage, source_unchanged=True, panel_receipts=panels,
    )
    assert ok["status"] == "PASS"

    bad_cnid = {
        **vm_storage,
        "afterPersistenceRelaunch": {"present": True, "record": {"cnid": 9999, "size": 269484032}},
    }
    assert vm.qualify_coherent_vmon_lifecycle(
        legs=legs, vm_storage_receipt=bad_cnid, source_unchanged=True, panel_receipts=panels,
    )["status"] == "FAIL"

    assert vm.qualify_coherent_vmon_lifecycle(
        legs=legs, vm_storage_receipt=vm_storage, source_unchanged=False, panel_receipts=panels,
    )["status"] == "FAIL"


def test_makefile_coherent_vmon_target_uses_shared_admission_and_opt_in_flag():
    makefile = read_makefile_text(vm.SHEEPSHAVER / "Makefile")
    assert "e2e-newworld-coherent-vmon:" in makefile
    line = next(
        row for row in makefile.splitlines()
        if "--coherent-vmon-lifecycle" in row
    )
    assert "$(NS_E2E_ADMIT)" in line
    assert "--no-admit" in line
    assert "NS_M18_COHERENT_VM_ON=1" not in makefile


def test_clip_macosx64_has_no_bare_mac2hostaddr_calls():
    clip_src = (vm.REPO / "SheepShaver" / "src" / "MacOSX" / "clip_macosx64.mm").read_text()
    # Strip single-line comments before scanning for bare Mac2HostAddr calls.
    code_lines = [line.split("//", 1)[0] for line in clip_src.splitlines()]
    assert not any("Mac2HostAddr(" in line for line in code_lines)
    # #3741 removed the bridge's only guest -> host copy (the GetFontName result);
    # any copy that comes back must be page-aware like the writes below.
    if any("Mac2Host" in line for line in code_lines):
        assert "Mac2Host_memcpy(" in clip_src
    assert "Host2Mac_memcpy(" in clip_src


def test_wait_new_boot_log_excludes_all_prior_legs(tmp_path):
    log1 = tmp_path / "run1" / "boot.log"
    log2 = tmp_path / "run2" / "boot.log"
    log3 = tmp_path / "run3" / "boot.log"
    lines = [f"ss-slot-boot: launching (timeout=900s) → {log1}\n"]

    class ReaderStub:
        def text(self): return "".join(lines)
    class ProcStub:
        @staticmethod
        def poll(): return None

    seen = set()
    reader = ReaderStub()
    assert vm._coherent_wait_new_boot_log(reader, ProcStub(), seen, timeout=1.0) == log1
    lines.append(f"ss-slot-boot: launching (timeout=900s) → {log2}\n")
    assert vm._coherent_wait_new_boot_log(reader, ProcStub(), seen, timeout=1.0) == log2
    # Before log3 is published, must NOT match log1 again.
    with pytest.raises(siliconsheep.AcceptanceError, match="timed out"):
        vm._coherent_wait_new_boot_log(reader, ProcStub(), seen, timeout=0.05)
    lines.append(f"ss-slot-boot: launching (timeout=900s) → {log3}\n")
    assert vm._coherent_wait_new_boot_log(reader, ProcStub(), seen, timeout=1.0) == log3


# --- #3422 A: native NVRAM on the Coherent VM-on lifecycle ---

_OWNER = "[NVRAM-NATIVE-WIRE] OWNER admitted generation=1 raw-hardware carrier\n"
_LEGS = ("same-pid-all", "persistence-relaunch")


def _device(tmp_path):
    return native_nvram.LaunchInputs(
        "on", ["NS_NVRAM_NATIVE_WIRE=1"],
        ["--nvram-id", "d" * 32, "--nvram-transition-fd", "70"], (70,), "d" * 32,
        tmp_path / "vm.sheepvm")


def test_coherent_native_flag_defaults_on(monkeypatch):
    seen = {}
    monkeypatch.setattr(vm, "_coherent_native_entry",
                        lambda args, raw, overlays: seen.update(mode=args.native_nvram) or 0)
    assert vm.main(["--coherent-vmon-lifecycle"]) == 0
    assert seen["mode"] == "on"
    assert vm.main(["--coherent-vmon-lifecycle", "--native-nvram", "off"]) == 0
    assert seen["mode"] == "off"


def test_coherent_boot_command_off_is_byte_for_byte_unchanged(tmp_path):
    common = dict(label="t", timeout=300, slot=3, admit=True)
    legacy = vm.coherent_vmon_boot_command(tmp_path / "s", tmp_path / "h", tmp_path / "u", **common)
    for native in (None, native_nvram.LaunchInputs("off")):
        assert vm.coherent_vmon_boot_command(
            tmp_path / "s", tmp_path / "h", tmp_path / "u", native=native, **common) == legacy
    assert not any("NVRAM" in token for token in legacy)


def test_coherent_boot_command_on_carries_env_and_typed_handoff(tmp_path):
    device = _device(tmp_path)
    cmd = vm.coherent_vmon_boot_command(
        tmp_path / "s", tmp_path / "h", tmp_path / "u", label="t", timeout=300,
        slot=3, native=device)
    assert "NS_NVRAM_NATIVE_WIRE=1" in cmd
    assert "--relaunch-on-restart" not in cmd
    assert not any(arg.startswith("NS_NEWWORLD_RESTART=") for arg in cmd)
    assert cmd[cmd.index("--"):] == ["--", TEST_BOOT_ARG, "--slot", "3", "--", *device.trailing]
    no_slot = vm.coherent_vmon_boot_command(
        tmp_path / "s", tmp_path / "h", tmp_path / "u", label="t", timeout=300, native=device)
    assert no_slot[no_slot.index("--"):] == ["--", TEST_BOOT_ARG, "--", *device.trailing]

    with pytest.raises(ValueError, match="native-nvram"):
        vm.coherent_vmon_boot_command(
            tmp_path / "s", tmp_path / "h", tmp_path / "u", label="t", timeout=300,
            native=device, extra_overlays={"NS_NVRAM_NATIVE_WIRE": "0"})


def test_coherent_native_on_wraps_with_work_pinned(monkeypatch, tmp_path):
    monkeypatch.delenv(native_nvram.HANDOFF_ENV, raising=False)
    calls = []
    monkeypatch.setattr(native_nvram, "wrap",
                        lambda argv, script, root: calls.append((argv, script, root)) or 0)
    monkeypatch.setattr(vm, "run_coherent_vmon_lifecycle", lambda *a: pytest.fail("parent booted"))
    work = tmp_path / "work"
    assert vm.main(["--coherent-vmon-lifecycle", "--slot", "2", "--work", str(work)]) == 0
    argv, script, root = calls[0]
    assert argv[-2:] == ["--work", str(work.resolve())]
    assert script == Path(vm.__file__).resolve()
    assert root == work.resolve() / "native-nvram"


def test_coherent_native_unavailable_is_unmeasured(monkeypatch, tmp_path):
    monkeypatch.delenv(native_nvram.HANDOFF_ENV, raising=False)
    monkeypatch.setenv(native_nvram.CREATOR_ENV, str(tmp_path / "absent-silicon-sheep"))
    work = tmp_path / "work"
    assert vm.main(["--coherent-vmon-lifecycle", "--work", str(work)]) == 4
    evidence = json.loads((work / "artifacts" / "coherent-vmon-lifecycle.json").read_text())
    assert evidence["verdict"] == "UNMEASURED"
    assert native_nvram.REMEDY in evidence["error"]


def test_coherent_native_witness_needs_owner_on_every_leg(tmp_path):
    device = _device(tmp_path)
    good = [(name, "boot\n" + _OWNER) for name in _LEGS]
    record = vm.coherent_native_witness(device, good, _LEGS)
    assert "unproven" not in record
    record["store"] = {"ok": True, "readable": True}
    assert vm.coherent_native_verdict("PASS", record) == ("PASS", [])
    for missing in _LEGS:
        logs = [(name, text if name != missing else "boot\n") for name, text in good]
        record = vm.coherent_native_witness(device, logs, _LEGS)
        record["store"] = {"ok": True, "readable": True}
        verdict, reasons = vm.coherent_native_verdict("PASS", record)
        assert verdict == "UNMEASURED" and reasons[0].startswith(f"{missing}:")
    absent = vm.coherent_native_witness(device, good[:1], _LEGS)
    absent["store"] = {"ok": True, "readable": True}
    assert vm.coherent_native_verdict("PASS", absent)[0] == "UNMEASURED"
    # A guest FAIL stays FAIL; the arm can only refuse PASS.
    assert vm.coherent_native_verdict("FAIL", absent)[0] == "FAIL"


def test_coherent_native_verdict_store_and_off_arm(tmp_path):
    device = _device(tmp_path)
    good = [(name, _OWNER) for name in _LEGS]
    record = vm.coherent_native_witness(device, good, _LEGS)
    assert vm.coherent_native_verdict("PASS", record)[0] == "UNMEASURED"  # Store never read
    record["store"] = {"ok": False, "readable": True, "reason": "no valid selected bank"}
    assert vm.coherent_native_verdict("PASS", record)[0] == "FAIL"
    record["store"] = {"ok": False, "readable": False, "reason": "Store unreadable"}
    assert vm.coherent_native_verdict("PASS", record)[0] == "UNMEASURED"
    off = native_nvram.LaunchInputs("off")
    quiet = vm.coherent_native_witness(off, [(n, "boot\n") for n in _LEGS], _LEGS)
    assert vm.coherent_native_verdict("PASS", quiet) == ("PASS", [])
    noisy = vm.coherent_native_witness(off, good, _LEGS)
    assert vm.coherent_native_verdict("PASS", noisy)[0] == "UNMEASURED"


def _stub_lifecycle(monkeypatch, tmp_path, leg_texts):
    """Drive run_coherent_vmon_lifecycle with every guest/UI edge stubbed (no boot)."""
    launches = []
    logs = []
    for index, text in enumerate(leg_texts, start=1):
        path = tmp_path / f"leg{index}" / "boot.log"
        path.parent.mkdir()
        path.write_text(text)
        logs.append(path)
    log_iter = iter(logs)

    class Proc:
        def poll(self):
            return None

        def terminate(self):
            pass

        def wait(self, timeout=None):
            return 0

    def popen(command, **kwargs):
        launches.append((command, kwargs.get("pass_fds")))
        return Proc()

    class FakeVnc:
        def __init__(self, port):
            self.port = port

        def close(self, shutdown_reactor=True):
            pass

    storage = {"present": True, "record": {"size": 1, "cnid": 7}}
    monkeypatch.setattr(vm.subprocess, "Popen", popen)
    monkeypatch.setattr(vm.run_newworld, "OutputReader", lambda proc: SimpleNamespace())
    monkeypatch.setattr(vm, "_coherent_wait_new_boot_log", lambda *a, **k: next(log_iter))
    monkeypatch.setattr(vm, "_coherent_wait_ready_count", lambda *a, **k: "")
    monkeypatch.setattr(vm, "_coherent_vnc_port", lambda _log: 5900)
    monkeypatch.setattr(vm, "Vnc", FakeVnc)
    monkeypatch.setattr(vm.session, "open_console_for_log", lambda *a, **k: FakeVnc(5900))
    for name in ("_coherent_open_memory", "close_memory_to_finder", "recover_finder_desktop",
                 "_finder_shutdown_select"):
        monkeypatch.setattr(vm, name, lambda *a, **k: None)
    monkeypatch.setattr(vm, "toggle_memory_vm", lambda *a, target_on, **k: {
        "converged": True, "paneClicked": True, "targetOn": target_on})
    monkeypatch.setattr(vm, "_coherent_wait_special_y", lambda *a, **k: 10)
    monkeypatch.setattr(vm, "_await_memory_controls",
                        lambda *a, **k: (None, {"requestedOn": True}))
    monkeypatch.setattr(vm, "_coherent_shutdown", lambda *a, **k: {"how": "stub", "exitCode": 0})
    monkeypatch.setattr(vm, "inspect_vm_storage", lambda _clone: storage)
    monkeypatch.setattr(vm, "_clone_disk_private", lambda _s, dest: dest.write_bytes(b"c"))
    monkeypatch.setattr(vm, "boot_volume_name", lambda _clone: "untitled")
    monkeypatch.setattr(vm.imported, "sha256", lambda _p: "0" * 64)
    monkeypatch.setattr(vm.time, "sleep", lambda _s: None)
    monkeypatch.setattr(vm.fast_path, "receipts", lambda *a, **k: {})
    monkeypatch.setattr(vm, "qualify_coherent_vmon_boot", lambda raw, *, expect_vm_active, **k: {
        "status": "PASS", "expectVmActive": expect_vm_active, "failures": []})
    monkeypatch.setattr(native_nvram, "store_witness",
                        lambda _n: {"mode": "on", "ok": True, "readable": True})
    source = tmp_path / "source.dsk"
    source.write_bytes(b"disk")
    args = SimpleNamespace(
        source=source, work=tmp_path / "work", slot=3, admit=False,
        boot_timeout=300, ready_timeout=10.0, shutdown_timeout=10.0,
        skip_persistence_relaunch=False, keep_clone=True)
    return args, launches


def test_coherent_lifecycle_one_device_across_all_four_legs(monkeypatch, tmp_path):
    device = _device(tmp_path)
    same_pid_log = (
        "boot\n" + _OWNER
        + "[CUDA] authentic guest RESET acknowledged\n"
        + "gen1\n[CUDA] authentic guest RESET acknowledged\n"
        + "gen2\n"
    )
    args, launches = _stub_lifecycle(monkeypatch, tmp_path, [same_pid_log, "boot\n" + _OWNER])
    assert vm.run_coherent_vmon_lifecycle(args, {}, device) == 0
    # Legs 1-3 are one same-PID `sheep boot`; leg 4 is a fresh `sheep boot`.
    # Both carry the SAME handoff and FD, so every leg boots the same private device.
    assert len(launches) == 2
    for command, pass_fds in launches:
        assert command[-len(device.trailing):] == device.trailing
        assert "--relaunch-on-restart" not in command
        assert pass_fds == (70,)
    evidence = json.loads((args.work / "artifacts" / "coherent-vmon-lifecycle.json").read_text())
    assert evidence["verdict"] == "PASS"
    assert evidence["nativeNvram"]["device"] == "d" * 32
    assert set(evidence["nativeNvram"]["legs"]) == set(_LEGS)
    assert evidence["nativeNvram"]["store"]["ok"] is True
    assert evidence["arm"].endswith("x native NVRAM on")


def test_coherent_lifecycle_missing_owner_on_relaunch_leg_refuses_pass(monkeypatch, tmp_path):
    device = _device(tmp_path)
    same_pid_log = (
        "boot\n" + _OWNER
        + "[CUDA] authentic guest RESET acknowledged\n"
        + "gen1\n[CUDA] authentic guest RESET acknowledged\n"
        + "gen2\n"
    )
    texts = [same_pid_log, "boot\n"]
    args, _ = _stub_lifecycle(monkeypatch, tmp_path, texts)
    assert vm.run_coherent_vmon_lifecycle(args, {}, device) == 4
    evidence = json.loads((args.work / "artifacts" / "coherent-vmon-lifecycle.json").read_text())
    assert evidence["verdict"] == "UNMEASURED"
    assert evidence["nativeNvramReasons"][0].startswith("persistence-relaunch:")


def test_coherent_lifecycle_off_launches_without_handoff(monkeypatch, tmp_path):
    same_pid_log = (
        "boot\n[CUDA] authentic guest RESET acknowledged\n"
        "gen1\n[CUDA] authentic guest RESET acknowledged\n"
        "gen2\n"
    )
    args, launches = _stub_lifecycle(monkeypatch, tmp_path, [same_pid_log, "boot\n"])
    assert vm.run_coherent_vmon_lifecycle(args, {}, native_nvram.LaunchInputs("off")) == 0
    for command, pass_fds in launches:
        assert command[-4:] == ["--", TEST_BOOT_ARG, "--slot", "3"]
        assert pass_fds == ()
        assert not any("NVRAM" in token for token in command)


def test_makefile_coherent_vmon_target_builds_creator_and_forwards_native_mode():
    makefile = read_makefile_text(vm.SHEEPSHAVER / "Makefile")
    rule = next(row for row in makefile.splitlines()
                if row.startswith("e2e-newworld-coherent-vmon:"))
    assert "$(NS_NVRAM_CREATOR_PREREQ)" in rule
    recipe = next(row for row in makefile.splitlines() if "--coherent-vmon-lifecycle" in row)
    assert "--native-nvram $(NATIVE_NVRAM)" in recipe


def test_parse_pref_overlays_accepts_valid_pairs_and_rejects_malformed():
    assert vm.parse_pref_overlays([]) == {}
    assert vm.parse_pref_overlays(["extfs=/tmp/extfs-root", "nosound=false"]) == {
        "extfs": "/tmp/extfs-root",
        "nosound": "false",
    }
    for bad in (
        ["extfs"],
        ["=value"],
        ["extfs="],
        ["1bad=value"],
        ["--extfs=/tmp/extfs"],
        ["nvram-fd=3"],
        ["extfs=/tmp/has space"],
        ["extfs=/a", "extfs=/b"],
    ):
        with pytest.raises(vm.argparse.ArgumentTypeError):
            vm.parse_pref_overlays(bad)


def test_coherent_boot_command_forwards_pref_overlays_with_slot_and_native(tmp_path):
    common = dict(label="t", timeout=300, admit=False)
    base = vm.coherent_vmon_boot_command(
        tmp_path / "s", tmp_path / "h", tmp_path / "u", slot=2, **common)
    assert vm.coherent_vmon_boot_command(
        tmp_path / "s", tmp_path / "h", tmp_path / "u", slot=2, pref_overlays={}, **common) == base

    with_slot = vm.coherent_vmon_boot_command(
        tmp_path / "s", tmp_path / "h", tmp_path / "u", slot=2,
        pref_overlays={"extfs": "/tmp/extfs", "nosound": "false"}, **common)
    assert with_slot[with_slot.index("--"):] == [
        "--", TEST_BOOT_ARG, "--slot", "2", "--", "--extfs", "/tmp/extfs", "--nosound", "false",
    ]

    no_slot = vm.coherent_vmon_boot_command(
        tmp_path / "s", tmp_path / "h", tmp_path / "u", slot=None,
        pref_overlays={"extfs": "/tmp/extfs"}, **common)
    assert no_slot[no_slot.index("--"):] == ["--", TEST_BOOT_ARG, "--", "--extfs", "/tmp/extfs"]

    device = _device(tmp_path)
    with_native = vm.coherent_vmon_boot_command(
        tmp_path / "s", tmp_path / "h", tmp_path / "u", slot=2,
        pref_overlays={"extfs": "/tmp/extfs"}, native=device, **common)
    assert with_native[with_native.index("--"):] == [
        "--", TEST_BOOT_ARG, "--slot", "2", "--", "--extfs", "/tmp/extfs", *device.trailing,
    ]


def test_main_rejects_pref_outside_coherent_vmon_and_invalid_pref(capsys):
    with pytest.raises(SystemExit) as exc:
        vm.main(["--pref", "extfs=/tmp/extfs"])
    assert exc.value.code == 2
    assert "--pref requires --coherent-vmon-lifecycle" in capsys.readouterr().err

    with pytest.raises(SystemExit) as exc2:
        vm.main(["--coherent-vmon-lifecycle", "--pref", "extfs=/tmp/with space"])
    assert exc2.value.code == 2
    assert "--pref must be a unique NAME=VALUE without whitespace" in capsys.readouterr().err


def test_coherent_lifecycle_forwards_pref_to_all_legs_and_records_evidence(monkeypatch, tmp_path):
    same_pid_log = (
        "boot\n[CUDA] authentic guest RESET acknowledged\n"
        "gen1\n[CUDA] authentic guest RESET acknowledged\n"
        "gen2\n"
    )
    args, launches = _stub_lifecycle(monkeypatch, tmp_path, [same_pid_log, "boot\n"])
    args.pref = ["extfs=/tmp/extfs-dir"]
    assert vm.run_coherent_vmon_lifecycle(args, {}, native_nvram.LaunchInputs("off")) == 0
    assert len(launches) == 2
    for command, _ in launches:
        assert command[command.index("--"):] == [
            "--", TEST_BOOT_ARG, "--slot", "3", "--", "--extfs", "/tmp/extfs-dir",
        ]
    evidence = json.loads((args.work / "artifacts" / "coherent-vmon-lifecycle.json").read_text())
    assert evidence["prefs"] == {"extfs": "/tmp/extfs-dir"}
