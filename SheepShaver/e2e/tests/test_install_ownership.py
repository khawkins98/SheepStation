"""Existing installer admission and launch-generation refusal controls (#3280)."""
import fcntl
import json
import os
import signal
import subprocess
import sys
import time
from contextlib import ExitStack
from pathlib import Path

import pytest

from sse2e.install_ownership import ClaimedAcceptance, ExistingInstall, InstallProcess
from sse2e.siliconsheep import AcceptanceError


def library_vm(library, disk_target=None):
    vm_id = "install.sheepvm"
    home = library / vm_id
    home.mkdir(parents=True)
    disk = home / "Mac OS 9 Test.dsk"
    if disk_target is None:
        disk.write_bytes(b"test disk")
    else:
        os.link(disk_target, disk)
    (library / "vms.json").write_text(json.dumps([{"id": vm_id, "system_disk": str(disk)}]))
    return vm_id, home, disk


def assert_writer_excluded(disk):
    with disk.open("r+b") as writer, pytest.raises(BlockingIOError):
        fcntl.flock(writer, fcntl.LOCK_EX | fcntl.LOCK_NB)


def test_engine_owns_private_image_only_while_running(tmp_path):
    library = tmp_path.resolve() / "VMs"
    vm_id, home, disk = library_vm(library)
    binary = tmp_path / "engine"
    binary.write_text(f"#!{sys.executable}\n" + """
import fcntl, os, time
from pathlib import Path
home_fd, pin = map(int, os.environ["NS_E2E_INSTALL_CLAIM_FDS"].split(","))
disk = Path(os.environ["NS_E2E_INSTALL_CLAIM_DISK"])
assert os.path.samestat(disk.parent.stat(), os.fstat(home_fd))
with disk.open("r+b") as writer:
    assert os.path.samestat(os.fstat(writer.fileno()), os.fstat(pin))
    fcntl.flock(writer, fcntl.LOCK_EX | fcntl.LOCK_NB)
    print("holding", flush=True)
    deadline = time.monotonic() + 10
    while not (disk.parent / "finish").exists():
        assert time.monotonic() < deadline
        time.sleep(0.01)
""")
    binary.chmod(0o700)
    with ExitStack() as active:
        claim = ExistingInstall(library, vm_id, active)
        adapter = ClaimedAcceptance(binary, claim, emulator=binary)
        active.callback(adapter.cleanup)
        for _ in range(2):
            assert_writer_excluded(disk)
            proc = adapter.launch(vm_id, {})
            assert proc.stdout.readline().strip() == "holding"
            assert_writer_excluded(disk)
            with pytest.raises(AcceptanceError, match="already owns"), ExitStack() as other:
                ExistingInstall(library, vm_id, other)
            with pytest.raises(AcceptanceError, match="stopped disk"):
                adapter.launch(vm_id, {})
            with pytest.raises(AcceptanceError, match="stopped disk"):
                adapter.restore(vm_id, "unsafe")
            (home / "finish").touch()
            assert proc.wait(timeout=5) == proc.wait(timeout=0) == 0
            (home / "finish").unlink()
            assert_writer_excluded(disk)
    with disk.open("r+b") as writer:
        fcntl.flock(writer, fcntl.LOCK_EX | fcntl.LOCK_NB)


def test_stopped_claim_rejects_competing_writer_and_replacement(tmp_path):
    library = tmp_path.resolve() / "VMs"
    vm_id, _, disk = library_vm(library)
    with ExitStack() as active:
        claim = ExistingInstall(library, vm_id, active)
        claim.hand_off_to_engine()
        with disk.open("r+b") as writer:
            fcntl.flock(writer, fcntl.LOCK_EX | fcntl.LOCK_NB)
            with pytest.raises(AcceptanceError, match="already owns"):
                claim.claim_stopped_disk()
            with pytest.raises(AcceptanceError, match="stopped disk"):
                claim.require_stopped()
            assert_writer_excluded(disk)
        claim.claim_stopped_disk()
        assert_writer_excluded(disk)
        claim.hand_off_to_engine()
        disk.unlink()
        disk.write_bytes(b"replacement")
        with pytest.raises(AcceptanceError, match="claim changed"):
            claim.claim_stopped_disk()


def test_spawn_failure_reclaims_offline_lock(tmp_path):
    library = tmp_path.resolve() / "VMs"
    vm_id, _, disk = library_vm(library)
    binary = tmp_path / "missing"
    binary.touch()
    with ExitStack() as active:
        claim = ExistingInstall(library, vm_id, active)
        adapter = ClaimedAcceptance(binary, claim, emulator=binary)
        binary.unlink()
        with pytest.raises(FileNotFoundError):
            adapter.launch(vm_id, {})
        assert_writer_excluded(disk)


def test_rejects_canonical_bundle_and_aliased_disk_without_mutating(tmp_path):
    tmp_path = tmp_path.resolve()
    library = tmp_path / "primary"
    vm_id, home, disk = library_vm(library)
    alternate = tmp_path / "alternate"
    alternate.symlink_to(library, target_is_directory=True)
    other = tmp_path / "independent"
    library_vm(other)
    with ExitStack() as active:
        first = ExistingInstall(library, vm_id, active)
        with pytest.raises(AcceptanceError, match="already owns"), ExitStack() as contender:
            ExistingInstall(alternate, vm_id, contender)
        alias = tmp_path / "alias"
        _, alias_home, alias_disk = library_vm(alias, disk)
        manifest = (alias / "vms.json").read_bytes()
        with pytest.raises(AcceptanceError, match="private regular file"), ExitStack() as contender:
            ExistingInstall(alias, vm_id, contender)
        assert (alias / "vms.json").read_bytes() == manifest
        assert list(alias_home.iterdir()) == [alias_disk]
        alias_disk.unlink()
        alias_disk.symlink_to(disk)
        with pytest.raises(AcceptanceError, match="or an alias"), ExitStack() as contender:
            ExistingInstall(alias, vm_id, contender)
        assert disk.read_bytes() == b"test disk"
        assert list(home.iterdir()) == [disk]
        second = ExistingInstall(other, vm_id, active)
        assert first.disk != second.disk


def test_child_retains_claim_after_caller_closes_it(tmp_path):
    library = tmp_path.resolve() / "VMs"
    vm_id, _, disk = library_vm(library)
    with ExitStack() as active:
        claim = ExistingInstall(library, vm_id, active)
        worker = subprocess.Popen(
            [sys.executable, "-c", "import sys; print('holding', flush=True); sys.stdin.read()"],
            pass_fds=claim.fds, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
        try:
            assert worker.stdout.readline().strip() == "holding"
            active.close()
            assert_writer_excluded(disk)
            with pytest.raises(AcceptanceError, match="already owns"), ExitStack() as contender:
                ExistingInstall(library, vm_id, contender)
        finally:
            worker.send_signal(signal.SIGTERM)
            worker.communicate(timeout=10)
    with ExitStack() as contender:
        assert ExistingInstall(library, vm_id, contender).disk == disk


def test_rebinds_replacement_disk_without_releasing_bundle(tmp_path):
    library = tmp_path.resolve() / "VMs"
    vm_id, home, disk = library_vm(library)
    with ExitStack() as active:
        claim = ExistingInstall(library, vm_id, active)
        disk.unlink()
        restored = home / "disks" / "restored.dsk"
        restored.parent.mkdir()
        restored.write_bytes(b"restored")
        claim.bind_disk(restored)
        claim.verify(restored)
        assert_writer_excluded(restored)
        with pytest.raises(AcceptanceError, match="already owns"), ExitStack() as contender:
            ExistingInstall(library, vm_id, contender)


@pytest.mark.parametrize("obstruction", ["foreign", "previous", "wrong_token"])
def test_boot_requires_own_fresh_claimed_slot(tmp_path, monkeypatch, obstruction):
    library = tmp_path.resolve() / "VMs"
    vm_id, home, _ = library_vm(library)
    root = tmp_path.resolve() / "slots"
    slot = root / "slot0"
    run = slot / "runs" / "first"
    run.mkdir(parents=True)
    (slot / "lock").mkdir()
    log = run / "boot.log"
    log.write_text("[READY] desktop settled")
    (home / "last_run.log").symlink_to(log)
    monkeypatch.setenv("NS_SLOTS_ROOT", str(root))
    binary = Path(sys.executable).resolve()
    now = int(time.time())
    token = "a" * 32

    class Proc:
        pid = 1001

        def poll(self):
            return None

    proc = Proc()
    census = {
        1002: {"ppid": 999 if obstruction == "foreign" else proc.pid, "stat": "S"},
        1003: {"ppid": 1002, "command": str(binary), "stat": "R"},
    }
    import run_newworld
    monkeypatch.setattr(run_newworld, "_host_processes", lambda: census)
    monkeypatch.setattr(run_newworld.HostExclusiveLease, "_pid_alive", lambda pid: pid in census)
    (slot / "lock" / "wrapper_pid").write_text("1002\n")

    def publish(claim_token):
        (slot / "lease").write_text(
            f"label=siliconsheep\nbinary={binary}\nstart={now}\nrundir={run}\n"
            f"wrapper_pid=1002\nemu_pid=1003\ninstall_claim={claim_token}\n")

    publish("b" * 32 if obstruction == "wrong_token" else token)
    with ExitStack() as custody:
        claim = ExistingInstall(library, vm_id, custody)
        adapter = ClaimedAcceptance(binary, claim, emulator=binary)
        adapter.started[proc] = now
        adapter.tokens[proc] = token
        previous = log if obstruction == "previous" else None
        with pytest.raises(AcceptanceError, match="no new live slot lease"):
            adapter.wait_for_boot(proc, previous, 0.01)
        census[1002]["ppid"] = proc.pid
        publish(token)
        assert adapter.wait_for_boot(proc, None, 1) == log
        assert adapter.emulator_pid(proc, log) == 1003
        # same-pid restart support in wait_for_boot:
        # Without reset marker, expected_generation=2 raises AcceptanceError.
        with pytest.raises(AcceptanceError, match="no new live slot lease"):
            adapter.wait_for_boot(proc, log, 0.01, expected_generation=2)
        # With reset marker, expected_generation=2 succeeds on the same boot log.
        log.write_text("[READY] desktop settled\n[RESTART] machine reset/rebind complete\n")
        assert adapter.wait_for_boot(proc, log, 1, expected_generation=2) == log
        publish("c" * 32)
        with pytest.raises(AcceptanceError, match="lacks the matching claim"):
            adapter.emulator_pid(proc, log)


@pytest.mark.parametrize("early_exit", [False, True])
def test_cleanup_keeps_claim_until_supervisor_group_drains(tmp_path, early_exit):
    library = tmp_path.resolve() / "VMs"
    vm_id, _, _ = library_vm(library)
    executable = Path(sys.executable).resolve()
    stopped = tmp_path / "stopped"
    worker = """
import signal, sys, time
from pathlib import Path
def stop(_sig, _frame):
    time.sleep(0.15)
    Path(sys.argv[1]).touch()
    sys.exit(0)
signal.signal(signal.SIGTERM, stop)
signal.signal(signal.SIGHUP, signal.SIG_IGN)
print("ready", flush=True)
while True:
    signal.pause()
"""
    supervisor = """
import subprocess, sys
worker = subprocess.Popen([sys.executable, "-c", sys.argv[1], sys.argv[2]], close_fds=False)
if sys.argv[3] == "wait":
    worker.wait()
"""
    with ExitStack() as custody:
        claim = ExistingInstall(library, vm_id, custody)
        adapter = ClaimedAcceptance(executable, claim, emulator=executable)
        proc = InstallProcess(
            [sys.executable, "-c", supervisor, worker, str(stopped),
             "exit" if early_exit else "wait"],
            pass_fds=claim.fds, stdout=subprocess.PIPE, text=True, start_new_session=True)
        adapter.started[proc] = int(time.time())
        custody.callback(adapter.cleanup)
        assert proc.stdout.readline().strip() == "ready"
        if early_exit:
            assert proc.wait(timeout=5) == 0
            assert proc.poll() == 0
            assert proc.returncode is None
    assert stopped.exists()
    assert proc.returncode == (0 if early_exit else -signal.SIGTERM)
    with ExitStack() as custody:
        ExistingInstall(library, vm_id, custody)


def test_cleanup_reaps_exited_group_without_signalling(tmp_path, monkeypatch):
    library = tmp_path.resolve() / "VMs"
    vm_id, _, _ = library_vm(library)
    executable = Path(sys.executable).resolve()

    def refuse_signal(*_args):
        pytest.fail("attempted to signal a drained process group")

    monkeypatch.setattr(os, "killpg", refuse_signal)
    with ExitStack() as custody:
        claim = ExistingInstall(library, vm_id, custody)
        adapter = ClaimedAcceptance(executable, claim, emulator=executable)
        proc = InstallProcess([sys.executable, "-c", "pass"],
                              pass_fds=claim.fds, start_new_session=True)
        adapter.started[proc] = int(time.time())
        custody.callback(adapter.cleanup)
        assert proc.wait(timeout=5) == 0
        assert proc.returncode is None
    assert proc.returncode == 0
    with ExitStack() as custody:
        ExistingInstall(library, vm_id, custody)


def test_signal_during_spawn_still_registers_supervisor(tmp_path, monkeypatch):
    library = tmp_path.resolve() / "VMs"
    vm_id, _, _ = library_vm(library)
    executable = Path(sys.executable).resolve()

    def spawn(*_args, **options):
        proc = InstallProcess(
            [sys.executable, "-c", "import time; time.sleep(30)"], **options)
        os.kill(os.getpid(), signal.SIGINT)
        return proc

    monkeypatch.setattr("sse2e.install_ownership.InstallProcess", spawn)
    with ExitStack() as custody:
        claim = ExistingInstall(library, vm_id, custody)
        adapter = ClaimedAcceptance(executable, claim, emulator=executable)
        custody.callback(adapter.cleanup)
        with pytest.raises(KeyboardInterrupt):
            adapter.launch(vm_id, {})
        proc, = adapter.started
    assert proc.returncode == -signal.SIGTERM


def test_direct_launcher_claim_receipt_acceptance_and_restart(tmp_path, monkeypatch):
    library = tmp_path.resolve() / "VMs"
    vm_id, home, _ = library_vm(library)
    logs_dir = home / "logs"
    logs_dir.mkdir()
    log = logs_dir / "1700000000.log"
    log.write_text("[READY] desktop settled\n")
    # Point NS_SLOTS_ROOT to a nonexistent tree so no slot lease can participate.
    monkeypatch.setenv("NS_SLOTS_ROOT", str(tmp_path / "no-slots"))
    binary = Path(sys.executable).resolve()
    now = int(time.time())
    token = "d" * 32

    class Proc:
        pid = 2001

        def poll(self):
            return None

    proc = Proc()
    census = {
        2001: {"ppid": 1, "stat": "S", "command": str(binary)},
        2002: {"ppid": 2001, "stat": "R", "command": str(binary)},
    }
    import run_newworld
    monkeypatch.setattr(run_newworld, "_host_processes", lambda: census)
    monkeypatch.setattr(run_newworld.HostExclusiveLease, "_pid_alive", lambda pid: pid in census)

    receipt = home / f".acceptance-install-claim-{token}.json"
    receipt.write_text(json.dumps({
        "token": token,
        "supervisor_pid": proc.pid,
        "emulator_pid": 2002,
        "log_path": str(log),
    }))

    with ExitStack() as custody:
        claim = ExistingInstall(library, vm_id, custody)
        adapter = ClaimedAcceptance(binary, claim, emulator=binary)
        adapter.started[proc] = now
        adapter.tokens[proc] = token
        assert adapter.wait_for_boot(proc, None, 1.0) == log
        assert adapter.emulator_pid(proc, log) == 2002
        assert adapter.pid_for_log(log) == 2002

        # Same-PID restart requires the restart marker for expected_generation=2.
        with pytest.raises(AcceptanceError, match="no new live slot lease"):
            adapter.wait_for_boot(proc, log, 0.01, expected_generation=2)
        log.write_text("[READY] desktop settled\n[RESTART] machine reset/rebind complete\n")
        assert adapter.wait_for_boot(proc, log, 1.0, expected_generation=2) == log
        assert adapter.emulator_pid(proc, log) == 2002
        assert adapter.pid_for_log(log) == 2002

        # Mutation after boot is rejected on revalidation.
        receipt.write_text(json.dumps({
            "token": "e" * 32,
            "supervisor_pid": proc.pid,
            "emulator_pid": 2002,
            "log_path": str(log),
        }))
        with pytest.raises(AcceptanceError, match="lacks the matching claim"):
            adapter.emulator_pid(proc, log)


@pytest.mark.parametrize(
    "obstruction",
    [
        "token_mismatch",
        "supervisor_mismatch",
        "log_symlink",
        "log_outside_logs",
        "emulator_not_descendant",
        "emulator_dead",
    ],
)
def test_direct_launcher_claim_receipt_refusals(tmp_path, monkeypatch, obstruction):
    library = tmp_path.resolve() / "VMs"
    vm_id, home, _ = library_vm(library)
    logs_dir = home / "logs"
    logs_dir.mkdir()
    real_log = logs_dir / "1700000000.log"
    real_log.write_text("[READY] desktop settled\n")
    outside_log = home / "outside.log"
    outside_log.write_text("[READY] desktop settled\n")
    symlink_log = logs_dir / "symlink.log"
    symlink_log.symlink_to(real_log)

    monkeypatch.setenv("NS_SLOTS_ROOT", str(tmp_path / "no-slots"))
    binary = Path(sys.executable).resolve()
    token = "f" * 32

    class Proc:
        pid = 3001

        def poll(self):
            return None

    proc = Proc()
    census = {
        3001: {"ppid": 1, "stat": "S", "command": str(binary)},
        3002: {
            "ppid": 9999 if obstruction == "emulator_not_descendant" else 3001,
            "stat": "R",
            "command": str(binary),
        },
    }
    if obstruction == "emulator_dead":
        census.pop(3002)

    import run_newworld
    monkeypatch.setattr(run_newworld, "_host_processes", lambda: census)
    monkeypatch.setattr(run_newworld.HostExclusiveLease, "_pid_alive", lambda pid: pid in census)

    claim_log = (
        symlink_log if obstruction == "log_symlink"
        else outside_log if obstruction == "log_outside_logs"
        else real_log
    )
    receipt = home / f".acceptance-install-claim-{token}.json"
    receipt.write_text(json.dumps({
        "token": "0" * 32 if obstruction == "token_mismatch" else token,
        "supervisor_pid": 9999 if obstruction == "supervisor_mismatch" else proc.pid,
        "emulator_pid": 3002,
        "log_path": str(claim_log),
    }))

    with ExitStack() as custody:
        claim = ExistingInstall(library, vm_id, custody)
        adapter = ClaimedAcceptance(binary, claim, emulator=binary)
        adapter.started[proc] = int(time.time())
        adapter.tokens[proc] = token
        with pytest.raises(AcceptanceError, match="no new live slot lease"):
            adapter.wait_for_boot(proc, None, 0.01)
        with pytest.raises(AcceptanceError):
            adapter._read_native_claim(proc, census)
