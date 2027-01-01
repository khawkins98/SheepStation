"""The two-disc proof must distinguish the Apple CD desktop from the target desktop."""
from types import SimpleNamespace
from unittest.mock import Mock

import pytest

from run_os93_guest_install import verify_boot
from sse2e import session, uidump
from sse2e.process_census import Process

BOTH = """[ARCHITECTURE] architecture=coherent rom=v02.28
[NVRAM-NATIVE-WIRE] OWNER admitted generation=1
[UI-AUTH] AF0-LIVE t_ms=0 phase=0 from=none to=0000
[DISK-BOOTDEV] /chosen bootpath '/pci/mac-io/ata-3/atapi-disk@0:8'
[SYSV] osVersion=0x0922
[READY] desktop settled
"""
RESTART = f"""{session.CUDA_UNWIND_MARKER}
{session.NVRAM_RESTART_RETAINED_MARKER}
{session.RESTART_REBIND_MARKER}
[OF-BOOTDEV] /chosen bootpath from NVRAM common boot-device='target' -> '/pci/mac-io/ata-3/ata-disk@1:6'
[UI-AUTH] AF0-LIVE t_ms=30 phase=0 from=ffff to=0000
[SYSV] osVersion=0x0922
[READY] desktop settled
[ATAPI-MEDIA] guest-ejected
"""
STOP = session.POWERDOWN_ACK_MARKER


def test_portable_mac_has_its_own_reset_and_shutdown_controller():
    restart = RESTART.replace(session.CUDA_UNWIND_MARKER, session.PMU_UNWIND_MARKER)
    proof = verify_boot(BOTH + restart + session.PMU_POWERDOWN_ACK_MARKER, cold=False)
    assert proof["guest_resets"] == proof["powerdowns"] == 1


def test_install_and_media_free_boot_have_different_evidence():
    assert verify_boot(BOTH + RESTART + STOP, cold=False)["guest_resets"] == 1
    cold = BOTH.replace("atapi-disk@0:8", "ata-disk@0:6") + STOP
    assert verify_boot(cold, cold=True)["guest_resets"] == 0
    with pytest.raises(RuntimeError, match="standalone"):
        verify_boot(BOTH + STOP, cold=True)
    with pytest.raises(RuntimeError, match="standalone"):
        verify_boot(cold + "\n[DISK-CLASSIC] MOUNTED", cold=True)


@pytest.mark.parametrize("missing", [
    session.CUDA_UNWIND_MARKER, session.NVRAM_RESTART_RETAINED_MARKER, session.RESTART_REBIND_MARKER,
    "[SYSV]", "[READY]", "ata-disk@1:6", "[ATAPI-MEDIA] guest-ejected", "[UI-AUTH]",
])
def test_pre_restart_receipts_cannot_satisfy_restart(missing):
    with pytest.raises(RuntimeError):
        verify_boot(BOTH + RESTART.replace(missing, "") + STOP, cold=False)


def test_extra_boot_or_unhealthy_guest_is_rejected():
    with pytest.raises(RuntimeError, match="reset count"):
        verify_boot(BOTH + RESTART + RESTART + STOP, cold=False)
    with pytest.raises(RuntimeError, match="shutdown"):
        verify_boot(BOTH + RESTART, cold=False)
    with pytest.raises(RuntimeError, match="post-restart shutdown"):
        verify_boot(BOTH + STOP + "\n" + RESTART, cold=False)
    with pytest.raises(RuntimeError, match="unhealthy"):
        verify_boot(BOTH + RESTART + "[UI-AUTH] AF0-LIVE t_ms=8 phase=0 from=0000 to=000b\n" + STOP,
                    cold=False)


def test_occupied_requires_backend_and_no_redirect():
    from pathlib import Path
    cold = BOTH.replace("atapi-disk@0:8", "ata-disk@0:6") + STOP
    with pytest.raises(RuntimeError, match="occupied"):
        verify_boot(cold, cold=True, occupied=Path('/cd.iso'))
    occupied = cold + '\n[ATAPI] backend: /cd.iso (100 blocks x 2048 bytes, read-only)\n'
    assert verify_boot(occupied, cold=True, occupied=Path('/cd.iso'))
    with pytest.raises(RuntimeError, match="redirect"):
        verify_boot(occupied + "[OF-BOOTDEV] stale -> '/pci/mac-io/ata-3/atapi-disk@1:6'",
                    cold=True, occupied=Path('/cd.iso'))


def test_file_failure_cannot_print_pass(tmp_path, monkeypatch, capsys):
    import run_os93_guest_install as runner
    calls = []
    def verify(target, catalog):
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
    monkeypatch.setattr(runner, 'verify_install', lambda *args: calls.append(args) or {'forks': 'ok'})
    runner.write_json(tmp_path / 'boot-proof.json', {'dserr': {'status': 'clean'},
                                                 'guest_resets': 0, 'powerdowns': 1})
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
    monkeypatch.setattr(runner, 'verify_files', lambda path, *args: calls.append(('files', path.name)))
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
    guest = runner.Desktop(tmp_path, SimpleNamespace(identity=identity), None)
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
