"""Host-only launch fixtures: no app, guest, media, or shared slot is started."""
import json
import os
from pathlib import Path
import signal
import subprocess
import sys
import time
from types import SimpleNamespace

import pytest

import run_newworld
from sse2e.launch_custody import TERM_GRACE, LaunchCustody
from sse2e.nvram_lane import Monitor


def eventually(predicate, seconds=5):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        if predicate():
            return
        time.sleep(.02)
    assert predicate()


def running(pid):
    row = run_newworld._host_processes().get(pid)
    return row is not None and not run_newworld._is_lease_exiting(row)


def fixture_command(tmp_path, *, parent_exits=False):
    helper = tmp_path / 'helper.py'
    helper.write_text('import signal,time\nsignal.signal(signal.SIGTERM, signal.SIG_IGN)\ntime.sleep(60)\n')
    parent = tmp_path / 'backend.py'
    # Consumers treat existence as readiness. Direct write_text exposes an empty
    # final file between open and write; publish only the complete PID token.
    # This does not establish ownership or that the helper installed its handler.
    parent.write_text('import subprocess,sys,time\nfrom pathlib import Path\n'
                      f'p=subprocess.Popen([sys.executable, {str(helper)!r}])\n'
                      f'pid_file=Path({str(tmp_path / "helper.pid")!r})\n'
                      'pending=pid_file.with_name(pid_file.name+".tmp")\n'
                      'pending.write_text(str(p.pid))\n'
                      'pending.replace(pid_file)\n'
                      + ('' if parent_exits else 'time.sleep(60)\n'))
    return [sys.executable, str(parent)]


def test_fixture_pid_is_visible_only_after_complete_publication(tmp_path, monkeypatch):
    command = fixture_command(tmp_path, parent_exits=True)
    backend = Path(command[1])
    source = compile(backend.read_text(), str(backend), 'exec')
    pid_file = tmp_path / 'helper.pid'
    incomplete_write_seen = []
    real_open = Path.open

    def staged_open(path, *args, **kwargs):
        stream = real_open(path, *args, **kwargs)
        try:
            mode = kwargs.get('mode', args[0] if args else 'r')
            if path.name in ('helper.pid', 'helper.pid.tmp') and mode == 'w':
                # Actual open has created the write target, but write_text has
                # not written its payload. Check synchronously so no writer can
                # outlive the synthetic process-creation patch on failure.
                incomplete_write_seen.append(True)
                assert not pid_file.exists(), 'incomplete PID became a readiness receipt'
            return stream
        except BaseException:
            stream.close()
            raise

    # A synthetic token, never process identity or signal authority. Execute the
    # actual generated backend with only its process creation replaced.
    monkeypatch.setattr(subprocess, 'Popen', lambda *a, **kw: SimpleNamespace(pid=12345))
    monkeypatch.setattr(Path, 'open', staged_open)
    exec(source, {'__name__': '__main__'})
    assert incomplete_write_seen, 'generated fixture did not reach its PID write'
    assert pid_file.read_text() == '12345'
    assert int(pid_file.read_text()) == 12345
    assert not pid_file.with_name(pid_file.name + '.tmp').exists()


@pytest.mark.parametrize('parent_exits', [False, True])
def test_pending_cleanup_stops_helper_even_after_backend_parent_exit(tmp_path, parent_exits):
    foreign = subprocess.Popen([sys.executable, '-c', 'import time;time.sleep(60)'])
    helper, proc = None, None
    try:
        with Monitor(tmp_path / 'monitor', Path(sys.executable)) as monitor:
            proc = monitor.launch(fixture_command(tmp_path, parent_exits=parent_exits),
                                  stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            eventually(lambda: (tmp_path / 'helper.pid').exists())
            helper = int((tmp_path / 'helper.pid').read_text())
            if parent_exits:
                assert proc.wait(timeout=5) == 0
                assert proc.owner.returncode is None  # group custody survives app exit/poll
            assert running(helper)
        eventually(lambda: not running(helper))
        assert foreign.poll() is None
        assert not monitor.rows  # cleanup cannot depend on a published lease
        assert proc.owner.returncode is not None
    finally:
        if proc is not None:
            proc.close()
        foreign.terminate()
        foreign.wait(timeout=5)
        if helper and running(helper):
            os.kill(helper, signal.SIGKILL)


def test_control_eof_cleans_up_when_harness_parent_exits(tmp_path):
    command = fixture_command(tmp_path)
    harness = tmp_path / 'harness.py'
    harness.write_text('import sys,time\nfrom pathlib import Path\n'
                      f'sys.path.insert(0,{str(Path(__file__).resolve().parents[1])!r})\n'
                      'from sse2e.launch_custody import LaunchCustody\n'
                      f'p=LaunchCustody({command!r},directory=Path({str(tmp_path / "custody")!r}))\n'
                      f'while not Path({str(tmp_path / "helper.pid")!r}).exists(): time.sleep(.02)\n')
    subprocess.run([sys.executable, str(harness)], check=True, timeout=5)
    helper = int((tmp_path / 'helper.pid').read_text())
    try:
        eventually(lambda: not running(helper))
    finally:
        if running(helper):
            os.kill(helper, signal.SIGKILL)


class Clock:
    now = 0
    def monotonic(self):
        return self.now
    def sleep(self, value):
        self.now += value


class Guard:
    def __init__(self, identity, *args):
        self.identity = identity
    def verify(self):
        return None


def binding_fixture(tmp_path, monkeypatch, *, published=16, previous=None, invalid=None):
    slots = tmp_path / 'slots/slot0'
    slots.mkdir(parents=True)
    (slots / 'lease').touch()
    monkeypatch.setenv('NS_SLOTS_ROOT', str(slots.parent))
    monitor = Monitor(tmp_path / 'monitor', Path(sys.executable))
    clock = Clock()
    monkeypatch.setattr('sse2e.nvram_lane.time', clock)
    monkeypatch.setattr(run_newworld, '_host_processes', lambda: {})
    identity = SimpleNamespace(run_dir=Path('/successor'), to_dict=lambda: {})
    proc = SimpleNamespace(pid=123, poll=lambda: None, close=lambda: None,
                           binding_deadline=lambda timeout: clock.monotonic() + timeout,
                           bound=lambda: None)
    seen = []
    def discover(path, **kwargs):
        seen.append(kwargs)
        if invalid:
            raise run_newworld.LifecycleLeaseError(invalid)
        if clock.now < published:
            raise run_newworld.LifecycleLeaseNotPublished('fixture not yet published')
        if previous and clock.now < published + 1:
            return SimpleNamespace(run_dir=previous)
        return identity
    monkeypatch.setattr(run_newworld, 'lifecycle_lease_identity', discover)
    monkeypatch.setattr(run_newworld, 'LifecycleLeaseGuard', Guard)
    return monitor, clock, proc, seen


def test_delayed_publication_retries_past_first_fifteen_seconds(tmp_path, monkeypatch):
    monitor, clock, proc, seen = binding_fixture(tmp_path, monkeypatch)
    guard = monitor.bind(proc, 'expected-label', 1234, timeout=20)
    assert guard.identity.run_dir == Path('/successor')
    assert 16 <= clock.now < 20
    assert all(row['invocation_pid'] == proc.pid and row['invocation_start'] == 1234
               and row['expected_label'] == 'expected-label'
               and row['expected_binary'] == monitor.binary for row in seen)


def test_restart_does_not_rebind_previous_generation(tmp_path, monkeypatch):
    previous = Path('/previous')
    monitor, clock, proc, _ = binding_fixture(tmp_path, monkeypatch, previous=previous)
    assert monitor.bind(proc, 'label', 1234, previous, timeout=20).identity.run_dir != previous
    assert clock.now >= 17


@pytest.mark.parametrize('invalid', ['foreign ancestry', 'stale start', 'wrong label',
                                    'wrong binary', 'reused PID', 'vanished PID'])
def test_invalid_identity_never_adopted_and_pending_launch_canceled(tmp_path, monkeypatch, invalid):
    monitor, clock, proc, _ = binding_fixture(tmp_path, monkeypatch, invalid=invalid)
    closed = []
    proc.close = lambda: closed.append(True)
    monitor.pending.append(proc)
    with pytest.raises(run_newworld.LifecycleLeaseNotPublished):
        monitor.bind(proc, 'label', 1234, timeout=2)
    assert closed == [True]
    assert not monitor.rows
    assert 2 <= clock.now < 2.1


@pytest.mark.parametrize('published', [.99, 1.01])
def test_cancellation_covers_publication_boundary(tmp_path, monkeypatch, published):
    monitor, clock, proc, _ = binding_fixture(tmp_path, monkeypatch, published=published)
    closed = []
    proc.close = lambda: closed.append(True)
    monitor.pending.append(proc)
    # Verification refusal immediately after discovery must cancel as surely as
    # deadline expiry immediately before publication.
    monkeypatch.setattr(Guard, 'verify', lambda self: (_ for _ in ()).throw(
        run_newworld.LifecycleLeaseError('identity changed before binding')))
    with pytest.raises(run_newworld.LifecycleLeaseError):
        monitor.bind(proc, 'label', 1234, timeout=1)
    assert closed == [True]
    assert not monitor.rows


def _fixture_start_seconds(tmp_path):
    """Wall time for this host to bring the fixture to a published helper PID.

    The custody clock starts when the backend is spawned, so the pending window
    must outlast two interpreter start-ups plus the PID publication (#3645).
    Measured outside custody on the same fixture shape; the helper is killed here.
    """
    probe = tmp_path / 'probe'
    probe.mkdir()
    started = time.monotonic()
    backend = subprocess.Popen(fixture_command(probe, parent_exits=True))
    try:
        eventually(lambda: (probe / 'helper.pid').exists(), seconds=60)
        elapsed = time.monotonic() - started
        os.kill(int((probe / 'helper.pid').read_text()), signal.SIGKILL)
    finally:
        backend.wait(timeout=60)
    return elapsed


def test_unpublished_launch_has_independent_finite_exposure(tmp_path):
    # A fixed .4 s window raced fixture start-up on a loaded Linux runner: custody
    # tore the group down before the helper existed, so helper.pid never appeared
    # (#3645). Size the window from this host's measured start-up instead. This
    # keeps the property under test (an unpublished launch is torn down by its own
    # deadline, TERM-ignoring helper included, with nobody polling) and does not
    # establish anything about the production 355 s window.
    start = _fixture_start_seconds(tmp_path)
    # A >10 s start-up is a broken host, not a slow one; past ~15 s the helper's
    # own 60 s sleep could satisfy the liveness wait below, so refuse it here.
    assert start < 10, f"fixture start-up took {start:.1f}s; host too slow to measure custody"
    pending = max(.4, 4 * start)
    proc = LaunchCustody(fixture_command(tmp_path), directory=tmp_path / 'custody',
                         pending_limit=pending, stdout=subprocess.PIPE, text=True)
    try:
        eventually(lambda: (tmp_path / 'helper.pid').exists(), seconds=pending + 5)
        helper = int((tmp_path / 'helper.pid').read_text())
        # Teardown is bounded by the deadline plus TERM grace (then KILL); keep the
        # same tight upper bound the fixed-window test had, scaled with `pending`.
        eventually(lambda: not running(helper), seconds=pending + TERM_GRACE + 3)
        assert proc.owner.returncode is None  # nobody polled/reaped group custody
        # The teardown was the pending deadline, not a backend exit or control EOF.
        stop = tmp_path / 'custody' / 'stop.json'
        eventually(stop.exists, seconds=10)
        assert json.loads(stop.read_text())['reason'] == 'pending-deadline'
    finally:
        proc.close()


def test_pending_deadline_is_not_renewed_by_repeated_wait(tmp_path, monkeypatch):
    proc = LaunchCustody([sys.executable, '-c', 'import time;time.sleep(60)'],
                         directory=tmp_path / 'custody')
    try:
        first = proc.binding_deadline(900)
        second = proc.binding_deadline(900)
        assert abs(second-first) < .01
        assert first <= proc.launched_at + 355.01
        proc.bound()
        successor = proc.binding_deadline(900)
        assert successor <= time.monotonic() + 355.01
    finally:
        proc.close()


def test_cancellation_does_not_signal_detached_foreign_group(tmp_path):
    foreign = subprocess.Popen([sys.executable, '-c', 'import time;time.sleep(60)'],
                               start_new_session=True)
    proc = LaunchCustody([sys.executable, '-c', 'import time;time.sleep(60)'],
                         directory=tmp_path / 'custody')
    try:
        proc.close()
        assert foreign.poll() is None
    finally:
        proc.close()
        foreign.terminate()
        foreign.wait(timeout=5)


def test_custody_preserves_handoff_fd_environment_and_exit_receipt(tmp_path):
    read_fd, write_fd = os.pipe()
    try:
        proc = LaunchCustody([sys.executable, '-c',
            'import os,sys;os.write(int(sys.argv[1]),os.environ["CUSTODY_FIXTURE"].encode());'
            'print("host-only-output",flush=True);sys.exit(7)', str(write_fd)],
            directory=tmp_path / 'custody', env={**os.environ, 'CUSTODY_FIXTURE': 'handoff'},
            pass_fds=(write_fd,), stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        os.close(write_fd)
        write_fd = None
        try:
            output, _ = proc.communicate(timeout=5)
            assert output == 'host-only-output\n'
            assert os.read(read_fd, 20) == b'handoff'
            assert proc.returncode == 7
            assert proc.owner.returncode is None
        finally:
            proc.close()
    finally:
        os.close(read_fd)
        if write_fd is not None:
            os.close(write_fd)


def test_backend_spawn_error_is_terminal_without_abandoning_custody(tmp_path):
    proc = LaunchCustody([str(tmp_path / 'absent-command')], directory=tmp_path / 'custody')
    try:
        assert proc.wait(timeout=5) == 127
        assert 'FileNotFoundError' in json.loads(proc.status.read_text())['error']
    finally:
        proc.close()


@pytest.mark.parametrize('fault', [None, 'stale', 'label', 'binary', 'foreign', 'reused', 'vanished'])
def test_monitor_uses_production_identity_checks(tmp_path, monkeypatch, fault):
    from test_newworld import _lease_fixture
    root, _, binary, values, processes, write = _lease_fixture(tmp_path)
    monkeypatch.setenv('NS_SLOTS_ROOT', str(root))
    monkeypatch.setattr(run_newworld, '_host_processes', lambda: processes)
    monkeypatch.setattr(run_newworld.HostExclusiveLease, '_pid_alive', lambda pid: pid in processes)
    clock = Clock()
    monkeypatch.setattr('sse2e.nvram_lane.time', clock)
    monitor = Monitor(tmp_path / 'monitor', binary)
    if fault == 'stale':
        values['start'] = '999'
    elif fault == 'label':
        values['label'] = 'foreign-label'
    elif fault == 'binary':
        values['binary'] = str(tmp_path / 'foreign-binary')
    elif fault == 'foreign':
        processes[100]['ppid'] = 999
    elif fault == 'reused':
        processes[101]['command'] = '/foreign/reused-pid'
    elif fault == 'vanished':
        del processes[101]
    write()
    closed = []
    proc = SimpleNamespace(pid=50, poll=lambda: None, close=lambda: closed.append(True),
                           binding_deadline=lambda timeout: clock.monotonic() + timeout,
                           bound=lambda: None)
    monitor.pending.append(proc)
    if fault:
        with pytest.raises(run_newworld.LifecycleLeaseNotPublished):
            monitor.bind(proc, 'diag', 1000, timeout=1)
        assert closed == [True]
        assert not monitor.rows
    else:
        assert monitor.bind(proc, 'diag', 1000, timeout=1).identity.emulator_pid == 101
        assert closed == []


def test_bind_refusal_cancels_before_a_delayed_helper_can_spawn(tmp_path, monkeypatch):
    slots = tmp_path / 'slots'
    slots.mkdir()
    monkeypatch.setenv('NS_SLOTS_ROOT', str(slots))
    backend = tmp_path / 'late-backend.py'
    marker = tmp_path / 'late-spawn'
    backend.write_text('import time\nfrom pathlib import Path\ntime.sleep(2)\n'
                       f'Path({str(marker)!r}).write_text("late child would spawn here")\n'
                       'time.sleep(60)\n')
    with Monitor(tmp_path / 'monitor', Path(sys.executable)) as monitor:
        proc = monitor.launch([sys.executable, str(backend)],
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        with pytest.raises(run_newworld.LifecycleLeaseNotPublished):
            monitor.bind(proc, 'no-lease', int(time.time()), timeout=.15)
        assert proc.closed
        assert proc.owner.returncode is not None
        assert not marker.exists()
        assert not monitor.rows


def test_unreaped_group_custody_survives_custodian_death(tmp_path):
    proc = LaunchCustody(fixture_command(tmp_path), directory=tmp_path / 'custody',
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    helper = None
    try:
        eventually(lambda: (tmp_path / 'helper.pid').exists())
        helper = int((tmp_path / 'helper.pid').read_text())
        proc.owner.kill()  # do not reap; PID/group custody remains reserved
        assert proc.owner.returncode is None
        proc.close()
        assert not running(helper)
        assert proc.closed
    finally:
        proc.close()
        if helper and running(helper):
            os.kill(helper, signal.SIGKILL)


def test_reaped_group_token_never_authorizes_fallback_signal(monkeypatch):
    import sse2e.launch_custody as custody
    proc = object.__new__(LaunchCustody)
    proc.closed, proc.control, proc.pid = False, None, 999999
    proc.owner = SimpleNamespace(returncode=-9)
    proc._group_live = lambda: True
    clock = Clock()
    monkeypatch.setattr(custody, 'time', clock)
    signals = []
    monkeypatch.setattr(custody.os, 'killpg', lambda *args: signals.append(args))
    with pytest.raises(RuntimeError, match='prematurely reaped'):
        proc.close()
    assert signals == []
