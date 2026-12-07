"""Exercise parent argv through real consumer parsers; intercept before any launch."""
from contextlib import nullcontext
from pathlib import Path
import shutil
from types import SimpleNamespace

import pytest

import run_nvram as lane


class ReachedLaunch(BaseException):
    """Escape the runner's guest-error handling at the host-only launch boundary."""


@pytest.fixture
def consumer_launch(tmp_path, monkeypatch):
    # A synthetic byte fixture, never a guest image. Neither consumer may edit its
    # schedule or other preferences while exercising this lane's as-installed arm.
    original = bytes.fromhex('0000c000002007ea0007001e00120007000c0005') + b'fixture-disk-bytes'
    disk = tmp_path / 'source.dsk'
    disk.write_bytes(original)
    clones, launches = [], []
    def clone(source, target):
        shutil.copyfile(source, target)
        clones.append(target)
    def schedule_edit(*args, **kwargs):
        pytest.fail('NVRAM as-installed consumer attempted to edit guest preferences')
    def launch(command, **kwargs):
        clone_path = Path(command[command.index('--system') + 1])
        assert clone_path.read_bytes() == original
        launches.append(list(command))
        raise ReachedLaunch
    original_mkdtemp = lane.health.tempfile.mkdtemp
    monkeypatch.setattr(lane.health.tempfile, 'mkdtemp',
                        lambda **kwargs: original_mkdtemp(**{**kwargs, 'dir': tmp_path}))
    monkeypatch.setattr(lane.health, 'clone_disk', clone)
    monkeypatch.setattr(lane.health, 'selected_profile', lambda disk: 'newworld-native-product-v0228')
    monkeypatch.setattr(lane.health.gsu, 'apply_off', schedule_edit)
    monkeypatch.setattr(lane.health.subprocess, 'Popen', launch)
    monkeypatch.setattr(lane.hilite, 'free_gib', lambda path: 100)
    monkeypatch.setattr(lane.hilite.vnc_driver, 'shutdown', lambda: None)
    # The custody-aware consumers launch through the monitor. Keep the same
    # intercepted boundary for both that route and the older direct Popen route.
    monkeypatch.setattr(lane, 'Monitor',
                        lambda *args: nullcontext(SimpleNamespace(errors=[], launch=launch)))
    monkeypatch.setattr(lane, 'handoff', lambda: {'engine_args': ['--nvram-id', 'a' * 32],
                                                'bundle': str(tmp_path / 'bundle'),
                                                'device': 'a' * 32})
    return disk, original, clones, launches


@pytest.mark.parametrize('stage,phase', [
    ('health', None), ('green', None), ('black', None), ('crash', None),
    ('one-bank', None), ('legacy-no-import', 'legacy'),
    ('legacy-no-import', 'native'), ('wire-off', None),
])
def test_worker_arguments_reach_each_real_consumer_launch(tmp_path, consumer_launch, stage, phase):
    disk, original, clones, launches = consumer_launch
    artifacts = tmp_path / 'artifacts'
    artifacts.mkdir()
    legacy_home = tmp_path / 'legacy-home'
    legacy_home.mkdir()
    legacy_bytes = b'legacy-fixture'
    (legacy_home / '.sheepshaver_nvram').write_bytes(legacy_bytes)
    legacy_receipt = tmp_path / 'legacy-contrast.json'
    legacy_receipt.write_text(lane.json.dumps({
        'schema': 1,
        'hiliteRGB': lane.GREEN,
        'legacy_sha256': lane.storage.sha(legacy_bytes),
        'legacy_size': len(legacy_bytes),
    }))
    args = SimpleNamespace(stage=stage, phase=phase, system=disk,
                           artifacts=artifacts, legacy_home=legacy_home,
                           legacy_receipt=legacy_receipt)
    with pytest.raises(ReachedLaunch):
        lane.worker(args)
    assert len(launches) == 1
    assert len(clones) == 1
    assert disk.read_bytes() == original
    retained = artifacts / 'kept/target.dsk'
    assert (retained if retained.exists() else clones[0]).read_bytes() == original
    if stage == 'wire-off' or phase == 'legacy':
        assert '--nvram-id' not in launches[0]
    else:
        assert launches[0][-2:] == ['--nvram-id', 'a' * 32]


@pytest.mark.parametrize('consumer', [lane.health, lane.hilite])
def test_consumers_still_reject_unknown_arguments(consumer_launch, consumer):
    disk, _, clones, launches = consumer_launch
    with pytest.raises(SystemExit) as exc:
        consumer.main(['--system', str(disk), '--unknown-nvram-fixture-flag'])
    assert exc.value.code == 2
    assert clones == launches == []


def test_hilite_still_rejects_the_health_only_schedule_flag(consumer_launch):
    disk, _, clones, launches = consumer_launch
    with pytest.raises(SystemExit) as exc:
        lane.hilite.main(['--system', str(disk), '--guest-su-schedule', 'as-installed'])
    assert exc.value.code == 2
    assert clones == launches == []
