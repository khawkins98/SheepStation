"""The two-disc proof must distinguish the Apple CD desktop from the target desktop."""
from pathlib import Path
import runpy
import sys
from types import SimpleNamespace
from unittest.mock import Mock

import pytest

from run_os93_guest_install import boot_media, target_partition, verify_boot
from sse2e import session, uidump
from sse2e.process_census import Process
import apm  # tools/core is on sys.path via sse2e.session

BOTH = """[ARCHITECTURE] architecture=coherent rom=v02.28
[NVRAM-NATIVE-WIRE] OWNER admitted generation=1
[UI-AUTH] AF0-LIVE t_ms=0 phase=0 from=none to=0000
[DISK-BOOTDEV] /chosen bootpath '/pci/mac-io/ata-3/atapi-disk@1:8'
[SYSV] osVersion=0x0922
[READY] desktop settled
[OS93] System file drive=4 generation=1
"""
REDIRECT = ("[OF-BOOTDEV] /chosen bootpath from NVRAM common boot-device='target' "
            "-> '/pci/mac-io/ata-3/ata-disk@0:6'")
RESTART = f"""{session.CUDA_UNWIND_MARKER}
{session.NVRAM_RESTART_RETAINED_MARKER}
{session.RESTART_REBIND_MARKER}
{REDIRECT}
[UI-AUTH] AF0-LIVE t_ms=30 phase=0 from=ffff to=0000
[SYSV] osVersion=0x0922
[READY] desktop settled
[OS93] System file drive=8 generation=2
[ATAPI-MEDIA] guest-ejected
[OS93] Apple CD eject drive=4 result=0
"""
STOP = session.POWERDOWN_ACK_MARKER
EMPTY = "[ATAPI] empty removable drive at device 1"
COLD = EMPTY + "\n" + BOTH.replace("atapi-disk@1:8", "ata-disk@0:6").replace("[SYSV]", REDIRECT + "\n[SYSV]") + STOP


def test_portable_mac_has_its_own_reset_and_shutdown_controller():
    restart = RESTART.replace(session.CUDA_UNWIND_MARKER, session.PMU_UNWIND_MARKER)
    proof = verify_boot(BOTH + restart + session.PMU_POWERDOWN_ACK_MARKER, cold=False, partition=6)
    assert proof["guest_resets"] == proof["powerdowns"] == 1


@pytest.mark.parametrize("partition", [6, 8])
def test_install_and_media_free_boot_have_different_evidence(partition):
    restart = RESTART.replace("ata-disk@0:6", f"ata-disk@0:{partition}")
    assert verify_boot(BOTH + restart + STOP, cold=False, partition=partition)["guest_resets"] == 1
    cold = COLD.replace("ata-disk@0:6", f"ata-disk@0:{partition}")
    assert verify_boot(cold, cold=True, partition=partition)["guest_resets"] == 0
    with pytest.raises(RuntimeError, match="standalone"):
        verify_boot(BOTH + STOP, cold=True, partition=partition)
    with pytest.raises(RuntimeError, match="standalone"):
        verify_boot(cold + "\n[DISK-CLASSIC] MOUNTED", cold=True, partition=partition)


@pytest.mark.parametrize("missing", [
    session.CUDA_UNWIND_MARKER, session.NVRAM_RESTART_RETAINED_MARKER, session.RESTART_REBIND_MARKER,
    "[SYSV]", "[READY]", "ata-disk@0:6", "[ATAPI-MEDIA] guest-ejected", "[UI-AUTH]",
    "[OS93] Apple CD eject drive=4 result=0", "[OS93] System file drive=8 generation=2",
])
def test_pre_restart_receipts_cannot_satisfy_restart(missing):
    with pytest.raises(RuntimeError):
        verify_boot(BOTH + RESTART.replace(missing, "") + STOP, cold=False, partition=6)


@pytest.mark.parametrize("actual", ["drive=4 generation=2", "drive=8 generation=1"])
def test_firmware_selection_is_not_the_running_system(actual):
    restart = RESTART.replace("drive=8 generation=2", actual)
    with pytest.raises(RuntimeError, match="running System"):
        verify_boot(BOTH + restart + STOP, cold=False, partition=6)


def test_only_successful_automatic_eject_after_target_finder_counts():
    event = "[OS93] Apple CD eject drive=4 result=0"
    early = RESTART.replace(event, "").replace("[READY]", event + "\n[READY]")
    for restart in (RESTART.replace(event, event + "1"), early):
        with pytest.raises(RuntimeError, match="automatic Apple CD eject"):
            verify_boot(BOTH + restart + STOP, cold=False, partition=6)


def test_extra_boot_or_unhealthy_guest_is_rejected():
    with pytest.raises(RuntimeError, match="reset count"):
        verify_boot(BOTH + RESTART + RESTART + STOP, cold=False, partition=6)
    with pytest.raises(RuntimeError, match="shutdown"):
        verify_boot(BOTH + RESTART, cold=False, partition=6)
    with pytest.raises(RuntimeError, match="post-restart shutdown"):
        verify_boot(BOTH + STOP + "\n" + RESTART, cold=False, partition=6)
    with pytest.raises(RuntimeError, match="unhealthy"):
        verify_boot(BOTH + RESTART + "[UI-AUTH] AF0-LIVE t_ms=8 phase=0 from=0000 to=000b\n" + STOP,
                    cold=False, partition=6)


def test_occupied_requires_backend_and_expected_ata_redirect():
    with pytest.raises(RuntimeError, match="occupied"):
        verify_boot(COLD, cold=True, partition=6, occupied=Path('/cd.iso'))
    occupied = COLD.replace(EMPTY, "[ATAPI] backend: /cd.iso (100 blocks x 2048 bytes, read-only)") + "\n"
    assert verify_boot(occupied, cold=True, partition=6, occupied=Path('/cd.iso'))
    with pytest.raises(RuntimeError, match="empty optical"):
        verify_boot(occupied, cold=True, partition=6)
    with pytest.raises(RuntimeError, match="redirect"):
        verify_boot(occupied + REDIRECT.replace("ata-disk@0:6", "atapi-disk@1:8"),
                    cold=True, partition=6, occupied=Path('/cd.iso'))


@pytest.mark.parametrize("destination", ["atapi-disk@1:8", "ata-disk@1:8", "ata-disk@0:6", "ata-disk@0:80", None])
def test_static_path_cannot_certify_a_missing_or_wrong_redirect(destination):
    redirect = REDIRECT.replace("ata-disk@0:6", destination) if destination else ""
    with pytest.raises(RuntimeError, match="installed ATA partition"):
        verify_boot(BOTH + RESTART.replace(REDIRECT, redirect) + STOP, cold=False, partition=8)
    cold = COLD.replace("ata-disk@0:6", "ata-disk@0:8", 1).replace(REDIRECT, redirect)
    with pytest.raises(RuntimeError, match="redirect"):
        verify_boot(cold, cold=True, partition=8)


def test_cold_setup_must_keep_the_cd_on_unit_one_until_restart():
    for before in (BOTH.replace("atapi-disk@1", "atapi-disk@0"), BOTH + REDIRECT + "\n"):
        with pytest.raises(RuntimeError, match="CD boot"):
            verify_boot(before + RESTART + STOP, cold=False, partition=6)


def media_fixture(path, partition, *, optical=False):
    # Only the map and classic wrapper signatures exist, with no System
    # Folder. This exercises the geometry required before Apple installs.
    disk = bytearray(32 * apm.BS)
    apm.set_drivers(disk, [], blk_count=32)
    apm._set_pm_entry(disk, 1, partition, 1, partition, "Apple", "Apple_partition_map", 0)
    driver = "Apple_Driver_ATAPI" if optical else "Apple_Driver_ATA"
    apm._set_pm_entry(disk, 2, partition, 9, 1, "Driver", driver, 0)
    for i in range(3, partition):
        apm._set_pm_entry(disk, i, partition, i + 7, 1, "Free", "Apple_Free", 0)
    apm._set_pm_entry(disk, partition, partition, 16, 16, "Mac", "Apple_HFS",
                      apm.STATUS_LOCKED if optical else apm.STATUS_WRITABLE)
    disk[16 * apm.BS:16 * apm.BS + 2] = b"LK"
    disk[18 * apm.BS:18 * apm.BS + 2] = b"BD"
    path.write_bytes(disk)
    return path


@pytest.mark.parametrize("partition", [6, 8])
def test_sheep_places_the_same_private_target_at_ata0_for_all_boots(tmp_path, monkeypatch, partition):
    monkeypatch.setattr(sys, "path", sys.path.copy())
    cli = runpy.run_path(str(session.SHEEP), run_name="os93_media_test")
    target = media_fixture(tmp_path / "private target.dsk", partition)
    cd = media_fixture(tmp_path / "apple.iso", 8, optical=True)
    assert target_partition(target) == partition
    profile = SimpleNamespace(name="newworld-native-product-v0228", env_map={})
    for options in (dict(iso=cd, image=tmp_path / "companion.img"), {}, dict(occupied=cd)):
        media, env = boot_media(target, partition, **options)
        assert media == ["--system", str(target)] + (["--optical", str(cd)] if options else [])
        args = SimpleNamespace(profile=profile.name, system=media[1], optical=media[3] if options else None,
                               timeout=1200, passthrough=[], env=[f"{k}={v}" for k, v in env.items()])
        cmd, _, _ = cli["build_boot_command"](profile, SimpleNamespace(resolved={}), args)
        settings = dict(cmd[i + 1].split("=", 1) for i, opt in enumerate(cmd) if opt == "--setenv")
        assert settings["NS_M18_ATA_IMAGE"] == str(target.resolve())
        assert "NS_M18_ATA_SLAVE_IMAGE" not in settings
        assert settings["NS_M18_ATAPI_DEVICE"] == "1"
        assert settings.get("NS_M18_ATAPI_IMAGE") == (str(cd.resolve()) if options else None)
        if "iso" in options:
            assert settings["NS_OS93_STARTUP"] == "installer"
            assert settings["NS_M18_OFCI_BOOTPATH"] == "/pci/mac-io/ata-3/atapi-disk@1:8"
            assert settings["NS_M18_DISK_CLASSIC_RO"] == "1"
        else:
            assert "NS_OS93_STARTUP" not in settings
            assert "NS_M18_DISK_CLASSIC_IMAGE" not in settings
            assert settings["NS_M18_OFCI_BOOTPATH"] == f"/pci/mac-io/ata-3/ata-disk@0:{partition}"


def test_wrong_stopped_partition_cannot_print_pass(tmp_path, monkeypatch, capsys):
    import run_os93_guest_install as runner
    monkeypatch.setattr(runner, "verify_install", lambda *args, **kwargs: {"partition": 6})
    runner.write_json(tmp_path / "boot-proof.json", {"partition": 8})
    with pytest.raises(RuntimeError, match="different partition"):
        runner.verify_files(tmp_path, "target", "catalog")
    assert "PASS" not in capsys.readouterr().out
    assert not (tmp_path / 'files.json').exists()


def test_file_failure_cannot_print_pass(tmp_path, monkeypatch, capsys):
    import run_os93_guest_install as runner
    calls = []
    def verify(target, catalog, **_kwargs):
        calls.append((target, catalog))
        raise ValueError('bad resource fork')
    monkeypatch.setattr(runner, 'verify_install', verify)
    with pytest.raises(ValueError, match='resource fork'):
        runner.verify_files(tmp_path, 'target', 'catalog')
    assert calls == [('target', 'catalog')]
    assert 'PASS' not in capsys.readouterr().out
    assert not (tmp_path / 'files.json').exists()


def test_file_success_precedes_pass(tmp_path, monkeypatch, capsys):
    import run_os93_guest_install as runner
    calls = []
    monkeypatch.setattr(runner, 'verify_install', lambda *args, **kwargs: calls.append(args) or {'forks': 'ok', 'partition': 6})
    runner.write_json(tmp_path / 'boot-proof.json', {'dserr': {'status': 'clean'},
                                                 'guest_resets': 0, 'powerdowns': 1, 'partition': 6})
    runner.verify_files(tmp_path, 'target', 'catalog')
    assert calls == [('target', 'catalog')]
    assert '"forks": "ok"' in (tmp_path / 'files.json').read_text()
    assert 'verdict=PASS' in capsys.readouterr().out


def test_extra_cold_boots_share_nvram_and_verify_each_stopped_disk(tmp_path, monkeypatch):
    from contextlib import contextmanager
    import run_os93_guest_install as runner
    calls = []
    class Guest:
        def desktop(self, name): calls.append(('finder', name))
        def run_app(self, name): calls.append(('app', name))
    @contextmanager
    def boot(path, native, target, **kwargs):
        calls.append(('boot', path.name, native, target, kwargs))
        yield Guest()
        calls.append(('stopped', path.name))
    monkeypatch.setattr(runner, 'boot', boot)
    monkeypatch.setattr(runner, 'verify_files', lambda path, *args, **kwargs: calls.append(('files', path.name)))
    runner.verify_cold_starts(tmp_path, 'same-nvram', 'target', 'cd', 'catalog', 'Mac HD', 'rage128')
    assert calls == [
        ('boot', 'cold', 'same-nvram', 'target', {'occupied': None, 'display': 'rage128'}),
        ('finder', 'Mac HD'), ('app', 'Mac HD'), ('stopped', 'cold'), ('files', 'cold'),
        ('boot', 'occupied', 'same-nvram', 'target', {'occupied': 'cd', 'display': 'rage128'}),
        ('finder', 'Mac HD'), ('app', 'Mac HD'), ('stopped', 'occupied'), ('files', 'occupied')]


def finder_snapshot(title=None, *, hidden=False, ptr="0x1000"):
    bounds = dict(left=0, top=0, right=0, bottom=0)
    document = dict(windowClass="document", structBounds=bounds, contentBounds=bounds)
    windows = []
    if title:
        windows.append(dict(document, index=0, ptr=ptr, title=title, active=not hidden, visible=not hidden))
    windows.append(dict(document, index=len(windows), ptr="0x2000", role="desktop", title="Desktop",
                        active=not title or hidden, visible=True))
    snap = uidump.Snapshot(dict(windows=windows, frontWindowIndex=int(hidden),
                                modalActive=False, frontWindowIsDialogRecord=False))
    name = b"Finder".hex()
    snap.foreground_process = Process((0, 1), name, "464e4452", "4d414353", 0, 1, 2, name)
    return snap


@pytest.fixture
def desktop(monkeypatch, tmp_path):
    import run_os93_guest_install as runner
    monkeypatch.setattr(runner.time, "sleep", lambda _: None)
    identity = SimpleNamespace(emulator_pid=1, run_dir=tmp_path)
    guest = runner.Desktop(tmp_path, SimpleNamespace(identity=identity), None, partition=6)
    guest.console = Mock()
    guest.snapshot = Mock()
    return guest


def test_close_waits_for_hidden_target_to_disappear_without_more_keys(desktop):
    closing = finder_snapshot("Mac HD", hidden=True)
    done = finder_snapshot()
    desktop.snapshot.side_effect = [finder_snapshot("Mac HD"), closing, closing, done]
    assert desktop.close_windows("Mac HD") is done
    desktop.console.key.assert_called_once_with("super-w")


@pytest.mark.parametrize("initial", [
    finder_snapshot("Unknown"),
    finder_snapshot("Mac HD", hidden=True),
])
def test_close_refuses_unknown_or_already_hidden_window(desktop, initial):
    desktop.snapshot.side_effect = [initial, finder_snapshot()]
    with pytest.raises(RuntimeError, match="unexpected Finder window"):
        desktop.close_windows("Mac HD")
    desktop.console.key.assert_not_called()


@pytest.mark.parametrize("unexpected", [
    finder_snapshot("Unknown", hidden=True),
    finder_snapshot("Mac HD", hidden=True, ptr="0x3000"),
    finder_snapshot("Mac HD"),
])
def test_close_refuses_unknown_or_reopened_window_during_wait(desktop, unexpected):
    desktop.snapshot.side_effect = [finder_snapshot("Mac HD"), finder_snapshot("Mac HD", hidden=True),
                                    unexpected, finder_snapshot()]
    with pytest.raises(RuntimeError, match="unexpected Finder window"):
        desktop.close_windows("Mac HD")
    desktop.console.key.assert_called_once_with("super-w")


def test_close_rechecks_finder_ownership_while_waiting(desktop):
    lost = finder_snapshot()
    lost.foreground_process = None
    desktop.snapshot.side_effect = [finder_snapshot("Mac HD"), finder_snapshot("Mac HD", hidden=True), lost]
    with pytest.raises(RuntimeError, match="^expected Finder"):
        desktop.close_windows("Mac HD")
    desktop.console.key.assert_called_once_with("super-w")


def test_close_stuck_hidden_target_times_out_without_more_keys(desktop):
    desktop.snapshot.side_effect = [finder_snapshot("Mac HD")] + [finder_snapshot("Mac HD", hidden=True)] * 20
    with pytest.raises(RuntimeError, match="could not reach the Finder desktop"):
        desktop.close_windows("Mac HD")
    desktop.console.key.assert_called_once_with("super-w")


def test_install_apple_reopens_installer_cd_when_sheepstation_auto_opened(desktop, monkeypatch):
    import run_os93_guest_install as runner

    desktop.guard = SimpleNamespace(action=lambda fn: fn())
    desktop.pid = 42
    desktop.boot = desktop.path / "boot.log"
    desktop.log = lambda: ""

    events = []
    desktop.finder = Mock(side_effect=[
        finder_snapshot(runner.DISC),
        finder_snapshot(runner.CD),
    ])
    desktop.close_windows = lambda target: events.append(("close_windows", target))
    desktop.open_item = lambda name: events.append(("open_item", name))
    desktop.capture = lambda name: events.append(("capture", name))

    monkeypatch.setattr(runner.uidump, "sync_guest_geometry", lambda c, s: None)
    monkeypatch.setattr(runner.apple, "finder_open_and_wait", lambda *a, **kw: events.append(("open_apple", a[3])))
    monkeypatch.setattr(runner.apple, "drive_installer", lambda *a, **kw: {"quitFinderUtc": "ok"})

    desktop.install_apple("OS 9.3 Product Acceptance")
    assert events == [
        ("close_windows", "OS 9.3 Product Acceptance"),
        ("open_item", runner.CD),
        ("open_apple", "Mac OS Install"),
        ("capture", "apple-welcome"),
        ("capture", "apple-quit"),
    ]

    # Unknown front window or target=None without CD in front still fails closed.
    desktop.finder = Mock(return_value=finder_snapshot("Unknown"))
    with pytest.raises(RuntimeError, match="installer CD not in front"):
        desktop.install_apple("OS 9.3 Product Acceptance")

    desktop.finder = Mock(return_value=finder_snapshot(runner.DISC))
    with pytest.raises(RuntimeError, match="installer CD not in front"):
        desktop.install_apple()
