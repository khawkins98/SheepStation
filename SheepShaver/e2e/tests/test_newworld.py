import csv
import errno
import json
import os
import re
import subprocess
import threading
from argparse import Namespace
from pathlib import Path

import pytest
from PIL import Image, ImageDraw

from sse2e.harness_boot import TEST_BOOT_ARG
from sse2e import newworld
import run_newworld


def test_launch_log_parser_accepts_slot_line():
    line = "ss-slot-boot: launching (timeout=240s label=newworld-e2e) -> /tmp/ss-slots/slot2/runs/x/boot.log"
    assert newworld.launch_log_from_line(line) == Path("/tmp/ss-slots/slot2/runs/x/boot.log")


def test_launch_log_parser_ignores_unrelated_path():
    assert newworld.launch_log_from_line("LOG=/tmp/x/boot.log") is None


class _RunningProc:
    def __init__(self, code=None):
        self.code = code

    def poll(self):
        return self.code


class _LeaseProc(_RunningProc):
    pid = 50


def _lease_fixture(tmp_path):
    root = tmp_path / "slots"
    slot = root / "slot0"
    run_dir = slot / "runs" / "run-a"
    run_dir.mkdir(parents=True)
    binary = tmp_path / "SheepShaver"
    binary.touch()
    lease_path = slot / "lease"
    values = {
        "wrapper_pid": "100", "emu_pid": "101", "start": "1000",
        "rundir": str(run_dir), "label": "diag", "binary": str(binary),
    }
    processes = {
        50: {"pid": 50, "ppid": 1, "command": "/usr/bin/python runner.py"},
        100: {"pid": 100, "ppid": 50, "command": "/bin/sh ss-slot-boot.sh"},
        101: {"pid": 101, "ppid": 100, "command": f"{binary} --config prefs"},
    }

    def write():
        lease_path.write_text("".join(f"{key}={value}\n" for key, value in values.items()))

    write()
    return root, lease_path, binary, values, processes, write


def _aliased_lease_fixture(tmp_path):
    root, lease_path, binary, values, processes, write = _lease_fixture(tmp_path)
    alias_root = tmp_path / "slots-alias"
    alias_root.symlink_to(root, target_is_directory=True)
    alias_run_dir = alias_root / "slot0" / "runs" / "run-a"
    values["rundir"] = str(alias_run_dir)
    write()
    return root, alias_root, lease_path, binary, values, processes, write


def test_lifecycle_lease_admits_only_owned_authoritative_identity(tmp_path, monkeypatch):
    _, lease_path, binary, _, processes, _ = _lease_fixture(tmp_path)
    monkeypatch.setattr(run_newworld.HostExclusiveLease, "_pid_alive", lambda pid: pid in processes)
    identity = run_newworld.lifecycle_lease_identity(
        lease_path, invocation_pid=50, invocation_start=1000, expected_binary=binary,
        expected_label="diag", processes=processes)
    assert identity.run_dir == lease_path.parent / "runs" / "run-a"
    assert identity.emulator_pid == 101


def test_lifecycle_lease_discovery_admits_alias_but_retains_literal_rundir(
        tmp_path, monkeypatch):
    root, alias_root, lease_path, binary, values, processes, _ = _aliased_lease_fixture(tmp_path)
    literal_run_dir = Path(values["rundir"])
    # This is the previous raw comparison: discovery resolves the root while
    # the wrapper deliberately retains its literal alias in the lease.
    assert literal_run_dir.parents[1] != lease_path.parent
    assert literal_run_dir.parents[1].samefile(lease_path.parent)
    monkeypatch.setattr(run_newworld, "_host_processes", lambda: processes)
    monkeypatch.setattr(run_newworld.HostExclusiveLease, "_pid_alive", lambda pid: pid in processes)

    identity = run_newworld.wait_for_lifecycle_lease(
        _LeaseProc(), invocation_start=1000, expected_binary=binary,
        expected_label="diag", timeout=0.2, slots_root=alias_root)

    assert identity.lease_path == lease_path
    assert str(identity.run_dir) == str(literal_run_dir)
    assert identity.snapshot()[0] == str(literal_run_dir)


@pytest.mark.parametrize("field,value,needle", [
    ("wrapper_pid", "", "wrapper_pid"),
    ("emu_pid", "x", "emu_pid"),
    ("start", "999", "predates"),
    ("rundir", "/foreign/run", "rundir"),
    ("label", "other", "label"),
    ("binary", "/foreign/SheepShaver", "binary"),
])
def test_lifecycle_lease_refuses_each_malformed_or_foreign_field(
        tmp_path, field, value, needle):
    _, lease_path, binary, values, processes, write = _lease_fixture(tmp_path)
    values[field] = value
    write()
    with pytest.raises(run_newworld.LifecycleLeaseError, match=needle):
        run_newworld.lifecycle_lease_identity(
            lease_path, invocation_pid=50, invocation_start=1000, expected_binary=binary,
            expected_label="diag", processes=processes, require_live=False)


@pytest.mark.parametrize("kind", ["relative", "non_runs", "traversal", "missing"])
def test_lifecycle_lease_refuses_malformed_or_missing_aliased_rundir(tmp_path, kind):
    root, alias_root, lease_path, binary, values, processes, write = _aliased_lease_fixture(tmp_path)
    if kind == "relative":
        values["rundir"] = "slot0/runs/run-a"
    elif kind == "non_runs":
        malformed = alias_root / "slot0" / "other" / "run-a"
        malformed.mkdir(parents=True)
        values["rundir"] = str(malformed)
    elif kind == "traversal":
        values["rundir"] = str(alias_root / "slot0" / ".." / "slot0" / "runs" / "run-a")
    else:
        values["rundir"] = str(alias_root / "slot0" / "runs" / "missing")
    write()

    with pytest.raises(run_newworld.LifecycleLeaseError, match="rundir"):
        run_newworld.lifecycle_lease_identity(
            lease_path, invocation_pid=50, invocation_start=1000, expected_binary=binary,
            expected_label="diag", processes=processes, require_live=False)


def test_lifecycle_lease_refuses_foreign_slot_even_through_alias(tmp_path):
    root, alias_root, lease_path, binary, values, processes, write = _aliased_lease_fixture(tmp_path)
    foreign_run_dir = root / "slot1" / "runs" / "run-b"
    foreign_run_dir.mkdir(parents=True)
    values["rundir"] = str(alias_root / "slot1" / "runs" / "run-b")
    write()

    with pytest.raises(run_newworld.LifecycleLeaseError, match="rundir"):
        run_newworld.lifecycle_lease_identity(
            lease_path, invocation_pid=50, invocation_start=1000, expected_binary=binary,
            expected_label="diag", processes=processes, require_live=False)


def test_lifecycle_lease_refuses_wrong_process_tree_and_binary(tmp_path):
    _, lease_path, binary, _, processes, _ = _lease_fixture(tmp_path)
    processes[100]["ppid"] = 999
    with pytest.raises(run_newworld.LifecycleLeaseError, match="wrapper"):
        run_newworld.lifecycle_lease_identity(
            lease_path, invocation_pid=50, invocation_start=1000, expected_binary=binary,
            expected_label="diag", processes=processes, require_live=False)
    processes[100]["ppid"] = 50
    processes[101]["command"] = "/foreign/SheepShaver --config prefs"
    with pytest.raises(run_newworld.LifecycleLeaseError, match="command"):
        run_newworld.lifecycle_lease_identity(
            lease_path, invocation_pid=50, invocation_start=1000, expected_binary=binary,
            expected_label="diag", processes=processes, require_live=False)


@pytest.mark.parametrize("state", ["?E", "SE", "S+E"])
def test_lifecycle_lease_exiting_emulator_refuses_live_but_settles_owned_pair(
        tmp_path, monkeypatch, state):
    _, lease_path, binary, _, processes, _ = _lease_fixture(tmp_path)
    # macOS may replace the command during its E teardown window. The original
    # campaign's ps row was not saved; ?E/(sleep) is a harmless-child witness.
    processes[101].update(stat=state, command="(sleep)")
    monkeypatch.setattr(run_newworld.HostExclusiveLease, "_pid_alive", lambda _pid: True)
    with pytest.raises(run_newworld.LifecycleLeaseExited):
        run_newworld.lifecycle_lease_identity(
            lease_path, invocation_pid=50, invocation_start=1000,
            expected_binary=binary, expected_label="diag", processes=processes)
    with pytest.raises(run_newworld.LifecycleLeaseExited):
        run_newworld.lifecycle_lease_identity(
            lease_path, invocation_pid=50, invocation_start=1000,
            expected_binary=binary, expected_label="diag", processes=processes,
            require_live=False)
    processes[100].update(stat="?E", command="(sh)")
    identity = run_newworld.lifecycle_lease_identity(
        lease_path, invocation_pid=50, invocation_start=1000,
        expected_binary=binary, expected_label="diag", processes=processes,
        require_live=False)
    assert identity.emulator_pid == 101


@pytest.mark.parametrize("kind", ["foreign-live", "foreign-exiting-parent",
                                  "foreign-exiting-wrapper",
                                  "bare-e", "wrong-start", "wrong-label"])
def test_lifecycle_lease_exiting_exception_does_not_admit_foreign_identity(
        tmp_path, kind):
    _, lease_path, binary, values, processes, write = _lease_fixture(tmp_path)
    processes[101].update(stat="?E", command="(sleep)")
    if kind == "foreign-live":
        processes[101]["stat"] = "S"
    elif kind == "foreign-exiting-parent":
        processes[101]["ppid"] = 999
    elif kind == "foreign-exiting-wrapper":
        processes[100].update(stat="?E", command="(sh)", ppid=999)
    elif kind == "bare-e":
        processes[101]["stat"] = "E"
    elif kind == "wrong-start":
        values["start"] = "999"
        write()
    else:
        values["label"] = "other"
        write()
    with pytest.raises(run_newworld.LifecycleLeaseError):
        run_newworld.lifecycle_lease_identity(
            lease_path, invocation_pid=50, invocation_start=1000,
            expected_binary=binary, expected_label="diag", processes=processes,
            require_live=False)


def test_lifecycle_lease_refuses_dead_emulator_before_any_action(tmp_path, monkeypatch):
    _, lease_path, binary, _, processes, _ = _lease_fixture(tmp_path)
    monkeypatch.setattr(run_newworld.HostExclusiveLease, "_pid_alive", lambda pid: pid == 100)
    with pytest.raises(run_newworld.LifecycleLeaseError, match="exited"):
        run_newworld.lifecycle_lease_identity(
            lease_path, invocation_pid=50, invocation_start=1000, expected_binary=binary,
            expected_label="diag", processes=processes)


def test_lifecycle_lease_refuses_rollover_but_keeps_normal_exit_observable(tmp_path, monkeypatch):
    _, lease_path, binary, values, processes, write = _lease_fixture(tmp_path)
    identity = run_newworld.lifecycle_lease_identity(
        lease_path, invocation_pid=50, invocation_start=1000, expected_binary=binary,
        expected_label="diag", processes=processes, require_live=False)
    monkeypatch.setattr(run_newworld, "_host_processes", lambda: {})
    # A fully exited pair is the normal owned result, not a reason to erase it.
    run_newworld.revalidate_lifecycle_lease(
        identity, invocation_pid=50, invocation_start=1000, expected_binary=binary,
        expected_label="diag", require_live=False)
    replacement = lease_path.parent / "runs" / "run-b"
    replacement.mkdir()
    values["rundir"] = str(replacement)
    write()
    monkeypatch.setattr(run_newworld, "_host_processes", lambda: processes)
    monkeypatch.setattr(run_newworld.HostExclusiveLease, "_pid_alive", lambda pid: pid in processes)
    with pytest.raises(run_newworld.LifecycleLeaseError, match="rolled over"):
        run_newworld.revalidate_lifecycle_lease(
            identity, invocation_pid=50, invocation_start=1000, expected_binary=binary,
            expected_label="diag", require_live=False)


def test_lifecycle_lease_refuses_alias_retarget_and_raw_spelling_rewrite(tmp_path, monkeypatch):
    root, alias_root, lease_path, binary, values, processes, write = _aliased_lease_fixture(tmp_path)
    monkeypatch.setattr(run_newworld, "_host_processes", lambda: processes)
    monkeypatch.setattr(run_newworld.HostExclusiveLease, "_pid_alive", lambda pid: pid in processes)
    identity = run_newworld.lifecycle_lease_identity(
        lease_path, invocation_pid=50, invocation_start=1000, expected_binary=binary,
        expected_label="diag", processes=processes, require_live=False)

    # A spelling rewrite identifies a new lease generation even when its two
    # spellings name the same directory; identity never normalizes it away.
    values["rundir"] = str(root / "slot0" / "runs" / "run-a")
    write()
    with pytest.raises(run_newworld.LifecycleLeaseError, match="rolled over"):
        run_newworld.revalidate_lifecycle_lease(
            identity, invocation_pid=50, invocation_start=1000, expected_binary=binary,
            expected_label="diag", require_live=False)

    # Restore the literal lease, then retarget its alias.  The guard must reject
    # before a replacement slot's files can be read or acted upon.
    values["rundir"] = str(alias_root / "slot0" / "runs" / "run-a")
    write()
    other_root = tmp_path / "other-slots"
    (other_root / "slot0" / "runs" / "run-a").mkdir(parents=True)
    alias_root.unlink()
    alias_root.symlink_to(other_root, target_is_directory=True)
    guard = run_newworld.LifecycleLeaseGuard(identity, 50, 1000, binary, "diag")
    with pytest.raises(run_newworld.LifecycleLeaseError, match="rundir"):
        guard.verify(require_live=False)


def test_lifecycle_lease_refuses_symlinked_run_leaf_at_discovery_and_revalidation(
        tmp_path, monkeypatch):
    root, alias_root, lease_path, binary, values, processes, write = _aliased_lease_fixture(tmp_path)
    literal_run_dir = Path(values["rundir"])
    foreign_run_dir = tmp_path / "foreign" / "run-a"
    foreign_run_dir.mkdir(parents=True)
    monkeypatch.setattr(run_newworld, "_host_processes", lambda: processes)
    monkeypatch.setattr(run_newworld.HostExclusiveLease, "_pid_alive", lambda pid: pid in processes)

    # A symlinked leaf is not a slot run, even when its ancestors are the
    # legitimate /tmp-style alias and its target is an existing directory.
    literal_run_dir.rmdir()
    literal_run_dir.symlink_to(foreign_run_dir, target_is_directory=True)
    with pytest.raises(run_newworld.LifecycleLeaseError, match="rundir"):
        run_newworld.wait_for_lifecycle_lease(
            _LeaseProc(), invocation_start=1000, expected_binary=binary,
            expected_label="diag", timeout=0.05, slots_root=alias_root)

    # Restore a physical leaf for the initial admission, then replace just
    # that leaf.  The literal lease fields do not change, so this proves
    # revalidation independently refuses the retarget before a guarded read.
    literal_run_dir.unlink()
    literal_run_dir.mkdir()
    identity = run_newworld.lifecycle_lease_identity(
        lease_path, invocation_pid=50, invocation_start=1000, expected_binary=binary,
        expected_label="diag", processes=processes, require_live=False)
    literal_run_dir.rmdir()
    literal_run_dir.symlink_to(foreign_run_dir, target_is_directory=True)
    with pytest.raises(run_newworld.LifecycleLeaseError, match="rundir"):
        run_newworld.revalidate_lifecycle_lease(
            identity, invocation_pid=50, invocation_start=1000, expected_binary=binary,
            expected_label="diag", require_live=False)


def test_lifecycle_lease_refuses_symlinked_lease_at_discovery_and_revalidation(
        tmp_path, monkeypatch):
    _, alias_root, lease_path, binary, _, processes, write = _aliased_lease_fixture(tmp_path)
    foreign_lease = tmp_path / "foreign-lease"
    foreign_lease.write_text(lease_path.read_text())
    parsed = []
    parse_lease = newworld.key_value_file

    def observe_parse(path):
        parsed.append(path)
        return parse_lease(path)

    monkeypatch.setattr(run_newworld, "_host_processes", lambda: processes)
    monkeypatch.setattr(run_newworld.HostExclusiveLease, "_pid_alive", lambda pid: pid in processes)
    monkeypatch.setattr(newworld, "key_value_file", observe_parse)

    # A lease leaf is the authority itself, so a symlink to otherwise-valid
    # foreign bytes is not a slot lease.  The ancestor alias remains valid.
    lease_path.unlink()
    lease_path.symlink_to(foreign_lease)
    with pytest.raises(run_newworld.LifecycleLeaseError, match="regular lease"):
        run_newworld.wait_for_lifecycle_lease(
            _LeaseProc(), invocation_start=1000, expected_binary=binary,
            expected_label="diag", timeout=0.05, slots_root=alias_root)
    assert parsed == []

    # Bind a real lease first, then replace only its leaf with equivalent
    # foreign content.  Snapshot equality cannot make that replacement safe.
    lease_path.unlink()
    write()
    identity = run_newworld.lifecycle_lease_identity(
        lease_path, invocation_pid=50, invocation_start=1000, expected_binary=binary,
        expected_label="diag", processes=processes, require_live=False)
    parsed.clear()
    lease_path.unlink()
    lease_path.symlink_to(foreign_lease)
    with pytest.raises(run_newworld.LifecycleLeaseError, match="regular lease"):
        run_newworld.revalidate_lifecycle_lease(
            identity, invocation_pid=50, invocation_start=1000, expected_binary=binary,
            expected_label="diag", require_live=False)
    assert parsed == []


@pytest.mark.parametrize("rewrite", ["dot", "repeated_separator", "trailing_separator"])
def test_lifecycle_lease_refuses_raw_rundir_spelling_rewrites(tmp_path, monkeypatch, rewrite):
    _, lease_path, binary, values, processes, write = _lease_fixture(tmp_path)
    original_rundir = values["rundir"]
    monkeypatch.setattr(run_newworld, "_host_processes", lambda: processes)
    identity = run_newworld.lifecycle_lease_identity(
        lease_path, invocation_pid=50, invocation_start=1000, expected_binary=binary,
        expected_label="diag", processes=processes, require_live=False)
    if rewrite == "dot":
        values["rundir"] = f"{Path(original_rundir).parent}/./run-a"
    elif rewrite == "repeated_separator":
        values["rundir"] = original_rundir.replace("/runs/", "//runs/")
    else:
        values["rundir"] = f"{original_rundir}/"
    write()

    # Path is used only to validate the physical slot shape.  The separately
    # retained raw text makes these same-directory lease rewrites rollovers.
    assert str(Path(values["rundir"])) == original_rundir
    with pytest.raises(run_newworld.LifecycleLeaseError, match="rolled over"):
        run_newworld.revalidate_lifecycle_lease(
            identity, invocation_pid=50, invocation_start=1000, expected_binary=binary,
            expected_label="diag", require_live=False)


def test_lifecycle_lease_waits_for_delayed_complete_publication(tmp_path, monkeypatch):
    root, lease_path, binary, values, processes, write = _lease_fixture(tmp_path)
    values.pop("emu_pid")
    write()
    monkeypatch.setattr(run_newworld, "_host_processes", lambda: processes)
    monkeypatch.setattr(run_newworld.HostExclusiveLease, "_pid_alive", lambda pid: pid in processes)
    publisher = threading.Timer(0.03, lambda: (values.update(emu_pid="101"), write()))
    publisher.start()
    try:
        identity = run_newworld.wait_for_lifecycle_lease(
            _LeaseProc(), invocation_start=1000, expected_binary=binary,
            expected_label="diag", timeout=0.5, slots_root=root)
    finally:
        publisher.cancel()
    assert identity.emulator_pid == 101


def _guard_for_test(tmp_path):
    run_dir = tmp_path / "run"
    identity = run_newworld.LifecycleLeaseIdentity(
        lease_path=tmp_path / "lease", run_dir=run_dir, rundir_text=str(run_dir), wrapper_pid=100,
        emulator_pid=101, start=1000, label="diag", binary=tmp_path / "SheepShaver")
    return run_newworld.LifecycleLeaseGuard(identity, 50, 1000, identity.binary, "diag")


def test_lease_guard_refuses_rollover_before_poll_reads_or_actions(tmp_path, monkeypatch):
    guard = _guard_for_test(tmp_path)
    reads, actions = [], []

    class SpyLog:
        def exists(self):
            return True

        def read_text(self, **_kwargs):
            reads.append("read")
            return "[READY] desktop settled"

    monkeypatch.setattr(run_newworld, "revalidate_lifecycle_lease",
                        lambda *_args, **_kwargs: (_ for _ in ()).throw(
                            run_newworld.LifecycleLeaseError("rolled over")))
    with pytest.raises(run_newworld.LifecycleLeaseError, match="rolled over"):
        run_newworld.wait_for_text(SpyLog(), "[READY]", 0.1, _RunningProc(), guard)
    with pytest.raises(run_newworld.LifecycleLeaseError, match="rolled over"):
        guard.action(lambda: actions.append("sample-or-guest-action"))
    assert reads == []
    assert actions == []


def test_lease_guard_rechecks_after_log_read_before_its_result_can_score(tmp_path, monkeypatch):
    guard = _guard_for_test(tmp_path)
    checks = []

    class RolloverLog:
        def exists(self):
            return True

        def read_text(self, **_kwargs):
            return "[READY] desktop settled"

    def validate(*_args, **_kwargs):
        checks.append("check")
        if len(checks) == 2:
            raise run_newworld.LifecycleLeaseError("rolled over during read")

    monkeypatch.setattr(run_newworld, "revalidate_lifecycle_lease", validate)
    with pytest.raises(run_newworld.LifecycleLeaseError, match="during read"):
        run_newworld.wait_for_text(RolloverLog(), "[READY]", 0.1, _RunningProc(), guard)
    assert checks == ["check", "check"]


def test_lease_guard_refuses_relay_termination_after_rollover(tmp_path, monkeypatch):
    guard = _guard_for_test(tmp_path)

    class Relay:
        terminated = 0
        killed = 0

        def terminate(self):
            self.terminated += 1

        def kill(self):
            self.killed += 1

        def wait(self, **_kwargs):
            return 0

    monkeypatch.setattr(run_newworld, "revalidate_lifecycle_lease",
                        lambda *_args, **_kwargs: (_ for _ in ()).throw(
                            run_newworld.LifecycleLeaseError("rolled over")))
    relay = Relay()
    with pytest.raises(run_newworld.LifecycleLeaseError, match="rolled over"):
        guard.terminate_relay(relay, type("Reader", (), {
            "thread": type("Thread", (), {"join": lambda *_args, **_kwargs: None})(),
        })())
    assert (relay.terminated, relay.killed) == (0, 0)


def test_shutdown_action_accepts_only_the_pinned_clean_owned_exit(tmp_path, monkeypatch):
    guard = _guard_for_test(tmp_path)
    checks = []

    def validate(*_args, require_live=True, **_kwargs):
        checks.append(require_live)

    monkeypatch.setattr(run_newworld, "revalidate_lifecycle_lease", validate)
    assert guard.action(lambda: "SIGUSR1 delivered", allow_clean_exit=True) == "SIGUSR1 delivered"
    # The first check is live before signal delivery.  The second is the
    # pinned non-live check that accepts only a wholly exited same lease.
    assert checks == [True, False]


def test_pointer_sweep_propagates_lease_refusal_not_partial_delivery():
    moved = []

    class Vnc:
        def move(self, x, y, **_kwargs):
            moved.append((x, y))

    def refused(_callback):
        raise run_newworld.LifecycleLeaseError("rolled over")

    with pytest.raises(run_newworld.LifecycleLeaseError, match="rolled over"):
        run_newworld.sweep_pointer(Vnc(), targets=((1, 2),), action=refused)
    assert moved == []


def test_final_artifact_second_validation_is_typed_refusal_without_publication():
    published = []

    class Guard:
        def verify(self, *, require_live):
            assert require_live is False
            raise run_newworld.LifecycleLeaseError("rolled over before artifact collection")

    def collect():
        published.extend(("artifact", "log-derived-score", "history"))

    # This models finish's first final validation having passed, followed by a
    # rollover at the second validation that guards artifact collection.
    outcome = run_newworld.final_artifact_refusal(Guard(), collect)
    assert outcome is not None
    verdict, reason, code = outcome
    assert (verdict, code) == ("INCONCLUSIVE", 4)
    assert "final artifacts" in reason
    assert published == []


@pytest.mark.parametrize(("failure", "verdict", "status", "reason"), [
    ("final rollover", "INCONCLUSIVE", 4, "final artifacts"),
    ("guest exit", "FAIL", 1, "guest exited during the run"),
    ("guest exit publication standalone", "FAIL", 1, "guest exited during the run"),
    ("guest exit publication exclusive", "FAIL", 1, "guest exited during the run"),
    ("guest exit publication fresh standalone", "FAIL", 1, "guest exited during the run"),
    ("guest exit publication fresh exclusive", "FAIL", 1, "guest exited during the run"),
    ("guest exit control exclusive", "FAIL", 1, "guest exited during the run"),
    ("late rollover", "FAIL", 1, "guest exited during the run"),
    ("pre-proof rollover", "INCONCLUSIVE", 4, "revalidation failed"),
    ("relay already exited", "FAIL", 1, "guest exited during the run"),
    ("sample start exit", "FAIL", 1, "guest exited during the run"),
    ("sample stop exit", "FAIL", 1, "guest exited during the run"),
    ("sample identity drain", "FAIL", 1, "guest exited during the run"),
    ("sample pre-signal drain", "FAIL", 1, "guest exited during the run"),
    ("sample post-signal exit", "INCONCLUSIVE", 4, "during relay termination"),
    ("sample unmeasured", "INCONCLUSIVE", 4, "host sample start phase"),
    ("clean early exit", "FAIL", 3, "did not reach settled Finder"),
    ("live rollover", "INCONCLUSIVE", 4, "lifecycle lease refusal"),
    ("unverified exit", "INCONCLUSIVE", 4, "lifecycle lease refusal"),
])
def test_main_classifies_lease_failure(
        tmp_path, monkeypatch, capsys, fail_batch_summary_write, failure, verdict, status, reason):
    """Exercise production main()/nested finish(), not only the helper boundary."""
    media = tmp_path / "media.iso"
    media.write_bytes(b"media")
    binary = tmp_path / "SheepShaver"
    binary.write_bytes(b"binary")
    run_dir = tmp_path / "slots" / "slot0" / "runs" / "admitted"
    run_dir.mkdir(parents=True)
    identity = run_newworld.LifecycleLeaseIdentity(
        lease_path=run_dir.parents[1] / "lease", run_dir=run_dir,
        rundir_text=str(run_dir),
        wrapper_pid=100, emulator_pid=101, start=1000,
        label="newworld-e2e", binary=binary)
    slot_exit = 0 if failure in ("clean early exit", "final rollover", "sample unmeasured") else 139
    identity.lease_path.write_text(f"exit_status={slot_exit}\n")
    (run_dir / "launch").write_text(f"binary={binary}\n")
    manifest = tmp_path / "baseline.json"
    manifest.write_text("{}")
    relay_signals = []
    sample_wait = failure.startswith("sample ")
    relay_running = failure in (
        "sample stop exit", "sample identity drain", "sample pre-signal drain",
        "sample post-signal exit")
    emulator_exited = False

    class Proc:
        pid = 50
        stdout = None

        def poll(self):
            if relay_running:
                return None
            return 3 if slot_exit else 0  # settled relay, no signal is needed

        def wait(self, **_kwargs):
            nonlocal relay_running
            if failure == "sample post-signal exit":
                raise subprocess.TimeoutExpired("relay", 15)
            relay_running = False
            return self.poll()

        def terminate(self):
            relay_signals.append("TERM")

        def kill(self):
            relay_signals.append("KILL")

    class Reader:
        def __init__(self, _proc):
            self.thread = type("Thread", (), {"join": lambda *_args, **_kwargs: None})()

        def text(self):
            if failure != "unverified exit":
                return (f"SLOT=0 RUNDIR={run_dir} EXIT={slot_exit} "
                        f"TIMED_OUT=0 LOG={run_dir}/boot.log\n")
            return ""

    nonlive_checks = []
    live_checks = 0

    def revalidate(*_args, require_live=True, **_kwargs):
        nonlocal live_checks
        if require_live:
            live_checks += 1
            if (emulator_exited or (failure == "sample pre-signal drain" and live_checks == 3)
                    or (failure == "sample post-signal exit" and live_checks >= 4)):
                raise run_newworld.LifecycleLeaseExited("slot lease names an exited emulator")
        if not require_live:
            nonlive_checks.append("final")
            if failure == "final rollover" and len(nonlive_checks) == 4:
                raise run_newworld.LifecycleLeaseError("rolled over at final artifacts")
            if ((failure == "pre-proof rollover" and len(nonlive_checks) >= 3)
                    or (failure == "late rollover" and len(nonlive_checks) >= 4)):
                raise run_newworld.LifecycleLeaseError("rolled over to a successor")

    def wait_for_ready(*_args, **_kwargs):
        if failure.startswith("guest exit") or failure in (
                "unverified exit", "late rollover", "pre-proof rollover"):
            raise run_newworld.LifecycleLeaseExited("slot lease names an exited emulator")
        if failure == "live rollover":
            raise run_newworld.LifecycleLeaseError("slot lease rolled over")
        return "", None

    monkeypatch.setattr(run_newworld, "prepare_baseline_manifest",
                        lambda *_args, **_kwargs: (manifest, {"baseline": {"id": "test"}}))
    monkeypatch.setattr(run_newworld, "scenario_and_binary_for", lambda *_args, **_kwargs: (
        {"key": "scenario"}, binary, f"profile=newworld-e2e\nlabel=newworld-e2e\n"))
    monkeypatch.setattr(run_newworld, "boot_command", lambda *_args, **_kwargs: ["fake-boot"])
    monkeypatch.setattr(run_newworld.subprocess, "Popen", lambda *_args, **_kwargs: Proc())
    monkeypatch.setattr(run_newworld, "OutputReader", Reader)
    monkeypatch.setattr(run_newworld, "wait_for_lifecycle_lease",
                        lambda *_args, **_kwargs: identity)
    monkeypatch.setattr(run_newworld, "revalidate_lifecycle_lease", revalidate)
    if failure not in ("relay already exited", "clean early exit") and not sample_wait:
        monkeypatch.setattr(run_newworld, "wait_for_text", wait_for_ready)
    if sample_wait:
        def validate_sample_pid(*_args):
            nonlocal emulator_exited
            if failure == "sample identity drain":
                emulator_exited = True
            if failure in ("sample identity drain", "sample pre-signal drain",
                           "sample post-signal exit"):
                raise RuntimeError("emulator PID exited")
            return str(binary)

        monkeypatch.setattr(run_newworld.phase_profile, "validate_emulator_pid",
                            validate_sample_pid)
    if failure == "sample stop exit":
        (run_dir / "boot.log").write_text("[BOOT-PHASE] name=boot_volume_mount_continuation t=1\n")

        class Sample:
            @staticmethod
            def terminate():
                raise subprocess.TimeoutExpired("sample", 2)

        def start_sample(*_):
            nonlocal relay_running
            relay_running = False
            return Sample()

        monkeypatch.setattr(run_newworld.phase_profile.HostSample, "start", start_sample)
    monkeypatch.setattr(run_newworld, "validate_launch_provenance", lambda *_a: "")
    monkeypatch.setattr(run_newworld.newworld, "append_timing_history",
                        lambda *_args, **_kwargs: pytest.fail("refusal must not publish history"))

    artifact_dir = tmp_path / "artifacts"
    exclusive = failure.endswith("exclusive")
    if exclusive:
        class Lease:
            def __init__(self, **_kwargs):
                self.evidence = {"released_at": "this invocation"}

            def __enter__(self):
                return self

            def __exit__(self, *_args):
                pass

        monkeypatch.setattr(run_newworld, "HostExclusiveLease", Lease)
    if "publication" in failure:
        prior = None
        if "fresh" not in failure:
            run_newworld.write_result(artifact_dir, {"verdict": "PASS", "prior_invocation": True})
            prior = (artifact_dir / "timing.json").read_bytes()
        short_writes = fail_batch_summary_write(artifact_dir, once=True)
    code = run_newworld.main([
        "--media", str(media), "--binary", str(binary), "--runs", "1",
        "--artifact-dir", str(artifact_dir), "--native-nvram", "off",
        "--result-nonce", "current-child",
        *(["--boot-phase-sample"] if sample_wait else []),
        *(["--host-exclusive"] if exclusive else []),
    ])

    assert code == status
    if "publication" in failure:
        assert short_writes == [7]
        logs = capsys.readouterr()
        assert f"FAIL: {reason}" in logs.out
        assert "could not publish timing result for this run" in logs.err
        assert "timing:" not in logs.out
        timing = artifact_dir / "timing.json"
        if exclusive:
            published = json.loads(timing.read_text())
            assert published["verdict"] == "FAIL"
            assert "prior_invocation" not in published
            assert "for this invocation" in published["artifact_refusal"]
            assert published["host_exclusive"]["released_at"] == "this invocation"
        elif prior is None:
            assert not timing.exists()
        else:
            assert timing.read_bytes() == prior
        assert relay_signals == []
        return
    result = json.loads((artifact_dir / "timing.json").read_text())
    assert result["verdict"] == verdict
    assert result["result_nonce"] == "current-child"
    assert reason in result["reason"]
    if status == 1:
        assert result["slot_outcome"] == {
            "exit": 139, "timed_out": False, "relay_exit": 3, "lease_exit_status": "139"}
    else:
        assert "slot_outcome" not in result
    if failure == "unverified exit":
        assert "no slot EXIT= line" in result["lease_refusal"]["guest_exit_refusal"]
    if failure != "sample stop exit":
        assert "telemetry" not in result and "guest_clock" not in result
    if failure == "sample start exit":
        assert result["lifecycle_failure"] == "host sample start phase was not observed"
    if failure == "sample stop exit":
        assert result["lifecycle_failure"] == "host sample stop phase was not observed"
        assert "sample" in result["host_sample_cleanup_error"]
    if failure in ("sample identity drain", "sample pre-signal drain"):
        assert result["lifecycle_failure"] == "host sample identity failed: emulator PID exited"
    if failure == "sample pre-signal drain":
        assert live_checks == 3
    assert "history" not in result
    assert relay_signals == (["TERM"] if failure == "sample post-signal exit" else [])
    if failure == "final rollover":
        assert len(nonlive_checks) == 4
        assert not (artifact_dir / "launch").exists()
    if failure == "late rollover":
        assert len(nonlive_checks) == 4
        assert "rolled over to a successor" in result["artifact_refusal"]
        assert not (artifact_dir / "launch").exists()
    if failure == "pre-proof rollover":
        assert result["lease_refusal"]["guest_exit_refusal"] == "rolled over to a successor"


@pytest.fixture
def fail_batch_summary_write(monkeypatch):
    original_write = Path.write_text

    def inject(artifact_dir, *, once=False):
        writes = []

        def partial_write(path, data, *args, **kwargs):
            staged = path.parent.name.startswith(".timing-") and path.parent.parent == artifact_dir
            if (path.name == "timing.json" and (path.parent == artifact_dir or staged)
                    and (not once or not writes)):
                writes.append(original_write(path, data[:7], *args, **kwargs))
                raise OSError(errno.ENOSPC, "disk full after partial write", str(path))
            return original_write(path, data, *args, **kwargs)

        monkeypatch.setattr(Path, "write_text", partial_write)
        return writes

    return inject


@pytest.mark.parametrize("mode", ["repeat", "ab"])
@pytest.mark.parametrize(("child_status", "child_verdict", "artifact", "status", "verdict"), [
    (1, "FAIL", "fresh", 1, "FAIL"),
    (3, "FAIL", "fresh", 3, "FAIL"),
    (1, "FAIL", "stale", 4, "INCONCLUSIVE"),
    (1, "FAIL", "stale replaced after read", 4, "INCONCLUSIVE"),
    (1, "INCONCLUSIVE", "fresh", 4, "INCONCLUSIVE"),
    (4, "INCONCLUSIVE", "fresh", 4, "INCONCLUSIVE"),
    (1, "FAIL", "truncated second", 1, "FAIL"),
    (4, "INCONCLUSIVE", "truncated second", 4, "INCONCLUSIVE"),
    (1, "FAIL", "summary ENOSPC", 1, "FAIL"),
    (3, "FAIL", "summary ENOSPC", 3, "FAIL"),
    (0, "PASS", "summary ENOSPC", 4, "INCONCLUSIVE"),
    (3, "FAIL", "exclusive fresh", 3, "FAIL"),
    (3, "FAIL", "exclusive reused", 3, "FAIL"),
    (1, "FAIL", "exclusive reused", 1, "FAIL"),
    (0, "PASS", "exclusive reused", 4, "INCONCLUSIVE"),
])
def test_main_batch_preserves_child_failure(
        tmp_path, monkeypatch, capsys, fail_batch_summary_write,
        mode, child_status, child_verdict, artifact, status, verdict):
    media = tmp_path / "media.iso"
    media.write_bytes(b"media")
    binary = tmp_path / "SheepShaver"
    binary.write_bytes(b"binary")
    identity = run_newworld.file_sha256(binary)
    manifest = tmp_path / "baseline.json"
    scenario = {"key": "scenario"}
    artifact_dir = tmp_path / "artifacts"
    second_status = 4 if artifact == "truncated second" else 0
    codes = iter(enumerate((child_status, second_status)))

    def child_record(code, nonce):
        child = {
            "verdict": child_verdict if code else "PASS",
            "scenario": scenario,
            "binary_identity": identity,
            "result_nonce": nonce,
            "host_seconds": {"launch_to_ready": 1.0, "launch_to_exit": 2.0},
            "guest": {"ready_seconds": 1.0},
        }
        if code == 1 and child_verdict == "FAIL":
            child["slot_outcome"] = {"exit": 139, "timed_out": False}
        return child

    first_dir = artifact_dir / ("run-01" if mode == "repeat" else "run-01-off")
    if artifact.startswith("exclusive"):
        if artifact == "exclusive reused":
            run_newworld.write_result(artifact_dir, {
                "verdict": "PASS", "reason": "prior result",
                "prior_invocation": True, "observer_perturbation_claim": True,
            })
        short_writes = fail_batch_summary_write(artifact_dir, once=True)

        class Lease:
            def __init__(self, **_kwargs):
                self.evidence = {"released_at": "this invocation"}

            def __enter__(self):
                return self

            def __exit__(self, *_args):
                if child_status == 3 and artifact == "exclusive reused":
                    self.evidence["evidence_error"] = "release census unavailable"

        monkeypatch.setattr(run_newworld, "HostExclusiveLease", Lease)
    if artifact == "summary ENOSPC":
        short_writes = fail_batch_summary_write(artifact_dir)
    if artifact.startswith("stale"):
        run_newworld.write_result(first_dir, child_record(1, "previous-child"))
    if artifact == "stale replaced after read":
        original_read = Path.read_text
        replaced = []

        def read_then_replace(path, *args, **kwargs):
            text = original_read(path, *args, **kwargs)
            if path == first_dir / "timing.json" and not replaced:
                replaced.append(True)
                run_newworld.write_result(first_dir, child_record(0, "another-child"))
            return text

        monkeypatch.setattr(Path, "read_text", read_then_replace)

    def run_child(command, **_kwargs):
        run_dir = Path(command[command.index("--artifact-dir") + 1])
        nonce = command[command.index("--result-nonce") + 1]
        index, code = next(codes)
        if artifact == "truncated second" and index == 1:
            run_dir.mkdir(parents=True)
            (run_dir / "timing.json").write_text("{")
        elif not (artifact.startswith("stale") and index == 0):
            run_newworld.write_result(run_dir, child_record(code, nonce))
        return subprocess.CompletedProcess(command, code)

    monkeypatch.setattr(run_newworld, "prepare_baseline_manifest",
                        lambda *_a, **_kw: (manifest, {}))
    monkeypatch.setattr(run_newworld, "scenario_and_binary_for",
                        lambda *_a, **_kw: (scenario, binary, "profile=newworld-e2e\n"))
    monkeypatch.setattr(run_newworld.subprocess, "run", run_child)
    flags = (["--runs", "2"] if mode == "repeat" else
             ["--runs", "1", "--ab-env", "NS_TEST_GATE", "--ab-kind", "control"])
    if artifact.startswith("exclusive"):
        flags.append("--host-exclusive")

    assert run_newworld.main([
        "--media", str(media), "--binary", str(binary),
        "--artifact-dir", str(artifact_dir), "--native-nvram", "off", *flags,
    ]) == status
    if artifact == "summary ENOSPC":
        logs = capsys.readouterr()
        assert short_writes == [7]
        assert f"{verdict}: " in logs.out
        assert "summary:" not in logs.out
        assert "could not publish batch summary for this run" in logs.err
        assert "disk full after partial write" in logs.err
        assert not (artifact_dir / "timing.json").exists()
        child = json.loads((first_dir / "timing.json").read_text())
        assert child["verdict"] == child_verdict
        if child_status == 1:
            assert child["slot_outcome"]["exit"] == 139
        return
    summary = json.loads((artifact_dir / "timing.json").read_text())
    assert summary["verdict"] == verdict
    if artifact.startswith("exclusive"):
        assert short_writes == [7]
        assert "could not publish batch summary for this run" in capsys.readouterr().err
        assert summary["host_exclusive"]["released_at"] == "this invocation"
        assert "for this invocation" in summary["artifact_refusal"]
        assert "prior_invocation" not in summary
        assert "observer_perturbation_claim" not in summary
        if child_status == 3 and artifact == "exclusive reused":
            assert "isolation evidence was unreadable" in summary["host_exclusive_refusal"]
        assert json.loads((first_dir / "timing.json").read_text())["verdict"] == child_verdict
        return
    if artifact == "stale replaced after read":
        assert replaced == [True]
        assert json.loads((first_dir / "timing.json").read_text())["verdict"] == "PASS"
    if mode == "repeat":
        assert summary["run_exit_codes"] == [child_status, second_status]
        if artifact == "truncated second":
            assert str(artifact_dir / "run-02" / "timing.json") in summary["timing_refusals"]
    else:
        assert summary["arms"]["off"]["run_exit_codes"] == [child_status]
        assert summary["arms"]["on"]["run_exit_codes"] == [second_status]
        if artifact == "truncated second":
            assert "could not read A/B run 2" in summary["comparison_refusal"]


@pytest.mark.parametrize("stage", ["aa", "ab"])
@pytest.mark.parametrize(("batch_status", "publication_kind", "status"), [
    (1, "current", 1),
    (1, "truncated", 1),
    (4, "truncated", 4),
    (1, "reused", 1),
    (3, "reused", 3),
    (4, "reused", 4),
])
def test_observer_campaign_retains_owned_exit(
        tmp_path, monkeypatch, fail_batch_summary_write, stage, batch_status,
        publication_kind, status):
    artifact_dir = tmp_path / "campaign"
    calls = []
    if publication_kind == "reused":
        run_newworld.write_result(artifact_dir / stage, {
            "verdict": "PASS", "reason": "prior result", "prior_invocation": True,
        })
        short_writes = fail_batch_summary_write(artifact_dir / stage)

    def run_batch(args):
        batch = "aa" if args.aa_calibration else "ab"
        calls.append(batch)
        if batch != stage:
            run_newworld.write_result(args.artifact_dir, {
                "verdict": "PASS",
                "aa_calibration": {"max_absolute_difference_percent": 1.0},
                "host_load_pairs": {"max_absolute_median_difference_cpu_points": 2.0},
            })
            return 0
        if publication_kind == "truncated":
            args.artifact_dir.mkdir(parents=True)
            (args.artifact_dir / "timing.json").write_text("{")
        elif publication_kind == "reused":
            verdict = "FAIL" if batch_status in (1, 3) else "INCONCLUSIVE"
            return run_newworld.publish_timing_result(args.artifact_dir, {
                "verdict": verdict, "reason": "current result",
            }, batch_status)
        else:
            run_newworld.write_result(args.artifact_dir, {"verdict": "FAIL"})
        return batch_status

    monkeypatch.setattr(run_newworld.runner, "binary_freshness_error", lambda _: None)
    monkeypatch.setattr(run_newworld, "run_ab", run_batch)
    assert run_newworld.main([
        "--observer-campaign", "--host-exclusive", "--host-exclusive-child",
        "--runs", "4", "--ab-kind", "observer", "--ab-env", "NS_JIT_PROFILE",
        "--binary", str(tmp_path / "SheepShaver"), "--artifact-dir", str(artifact_dir),
    ]) == status
    result = json.loads((artifact_dir / "timing.json").read_text())
    assert result["verdict"] == ("FAIL" if status in (1, 3) else "INCONCLUSIVE")
    assert result["observer_perturbation_claim"] is False
    assert calls == (["aa"] if stage == "aa" else ["aa", "ab"])
    if status in (1, 3):
        assert ("artifact_refusal" in result) == (publication_kind != "current")
    if publication_kind == "reused":
        assert short_writes == [7]
        assert stage not in result.get("raw_batches", {})
        assert json.loads((artifact_dir / stage / "timing.json").read_text())["prior_invocation"]


@pytest.mark.parametrize("phase", ["calibration", "comparison"])
def test_observer_campaign_keeps_failure_when_summary_write_fails(
        tmp_path, monkeypatch, capsys, fail_batch_summary_write, phase):
    artifact_dir = tmp_path / "campaign"
    short_writes = fail_batch_summary_write(artifact_dir)
    calls = []

    def run_batch(args):
        stage = "calibration" if args.aa_calibration else "comparison"
        calls.append(stage)
        if stage == phase:
            run_newworld.write_result(args.artifact_dir, {"verdict": "FAIL", "reason": "owned exit"})
            return 1
        run_newworld.write_result(args.artifact_dir, {
            "verdict": "PASS",
            "aa_calibration": {"max_absolute_difference_percent": 1.0},
            "host_load_pairs": {"max_absolute_median_difference_cpu_points": 2.0},
        })
        return 0

    monkeypatch.setattr(run_newworld.runner, "binary_freshness_error", lambda _: None)
    monkeypatch.setattr(run_newworld, "run_ab", run_batch)
    assert run_newworld.main([
        "--observer-campaign", "--host-exclusive", "--host-exclusive-child",
        "--runs", "4", "--ab-kind", "observer", "--ab-env", "NS_JIT_PROFILE",
        "--binary", str(tmp_path / "SheepShaver"), "--artifact-dir", str(artifact_dir),
    ]) == 1
    logs = capsys.readouterr()
    assert short_writes == [7]
    assert "FAIL: a guest exited during the observer" in logs.out
    assert "summary:" not in logs.out
    assert "could not publish batch summary for this run" in logs.err
    assert not (artifact_dir / "timing.json").exists()
    failed_dir = "aa" if phase == "calibration" else "ab"
    assert json.loads((artifact_dir / failed_dir / "timing.json").read_text())["verdict"] == "FAIL"
    assert calls[-1] == phase


@pytest.mark.parametrize(("inner_status", "release_fails", "status"), [
    (1, True, 1),
    (1, False, 1),
    (4, False, 4),
    (0, False, 4),
])
def test_exclusive_wrapper_retains_exit_if_timing_is_unreadable(
        tmp_path, monkeypatch, inner_status, release_fails, status):
    artifact_dir = tmp_path / "exclusive"

    class Lease:
        def __init__(self, **_kwargs):
            self.evidence = {"sustained_other_cpu": True}

        def __enter__(self):
            return self

        def __exit__(self, *_args):
            if release_fails:
                raise run_newworld.HostExclusiveError("could not finish the isolation census")

    def run_batch(args):
        args.artifact_dir.mkdir(parents=True)
        (args.artifact_dir / "timing.json").write_text("{")
        return inner_status

    monkeypatch.setattr(run_newworld, "HostExclusiveLease", Lease)
    monkeypatch.setattr(run_newworld, "run_repeated", run_batch)
    assert run_newworld.main([
        "--host-exclusive", "--runs", "2", "--artifact-dir", str(artifact_dir),
    ]) == status
    result = json.loads((artifact_dir / "timing.json").read_text())
    assert result["verdict"] == ("FAIL" if status == 1 else "INCONCLUSIVE")
    assert "artifact_refusal" in result
    assert ("host_exclusive_release_refusal" in result) == release_fails
    if status == 1:
        assert "host_exclusive_refusal" in result


def test_exclusive_wrapper_preserves_inner_timing_on_partial_write(tmp_path, monkeypatch, capsys):
    artifact_dir = tmp_path / "exclusive"
    timing = artifact_dir / "timing.json"
    inner_result = {"verdict": "FAIL", "reason": "owned exit", "slot_outcome": {"exit": 139}}
    inner_bytes = []
    short_writes = []
    original_write = Path.write_text

    class Lease:
        def __init__(self, **_kwargs):
            self.evidence = {"sustained_other_cpu": True}

        def __enter__(self):
            return self

        def __exit__(self, *_args):
            pass

    def run_batch(args):
        run_newworld.write_result(args.artifact_dir, inner_result)
        inner_bytes.append(timing.read_bytes())
        return 1

    def partial_write(path, data, *args, **kwargs):
        if inner_bytes and path.name == "timing.json":
            short_writes.append(original_write(path, data[:8], *args, **kwargs))
            raise OSError(errno.ENOSPC, "disk full after partial write", str(path))
        return original_write(path, data, *args, **kwargs)

    monkeypatch.setattr(run_newworld, "HostExclusiveLease", Lease)
    monkeypatch.setattr(run_newworld, "run_repeated", run_batch)
    monkeypatch.setattr(Path, "write_text", partial_write)
    assert run_newworld.main([
        "--host-exclusive", "--runs", "2", "--artifact-dir", str(artifact_dir),
    ]) == 1
    assert short_writes == [8]
    assert timing.read_bytes() == inner_bytes[0]
    assert json.loads(timing.read_text()) == inner_result
    assert not list(artifact_dir.glob(".timing-*"))
    assert "disk full after partial write" in capsys.readouterr().err


def _clock_line(second, ticks):
    return (f"[GUEST-CLOCK] host_us={second * 1_000_000} ticks={ticks} "
            f"unix60=10 mode68k=20 guest60={ticks} owner=guest dec={second}")


def test_clock_wait_accepts_existing_ten_second_interval(tmp_path):
    log = tmp_path / "boot.log"
    log.write_text("\n".join([
        "CONFIG-FP: gates=x engine=jit timescale=1",
        _clock_line(0, 0), _clock_line(5, 301), _clock_line(10, 602),
    ]))
    clock, observed = run_newworld.wait_for_qualified_guest_clock(
        log, _RunningProc(), timeout=0,
    )
    assert clock.valid and observed is not None


def test_clock_wait_fails_closed_if_process_exits_with_short_interval(tmp_path):
    log = tmp_path / "boot.log"
    log.write_text("\n".join([
        "CONFIG-FP: gates=x engine=jit timescale=1",
        _clock_line(0, 0), _clock_line(5, 301),
    ]))
    clock, observed = run_newworld.wait_for_qualified_guest_clock(
        log, _RunningProc(0), timeout=20,
    )
    assert not clock.valid and observed is None
    assert "shorter" in clock.reason


def test_frame_assessment_rejects_black(tmp_path):
    path = tmp_path / "black.png"
    Image.new("RGB", (640, 480), "black").save(path)
    result = newworld.assess_frame(path)
    assert result.ok is False
    assert result.non_black_fraction == 0


def test_frame_assessment_accepts_structured_desktop(tmp_path):
    path = tmp_path / "desktop.png"
    image = Image.new("RGB", (640, 480), (170, 190, 210))
    draw = ImageDraw.Draw(image)
    draw.rectangle((0, 0, 639, 20), fill="white")
    draw.rectangle((40, 50, 400, 300), fill=(235, 235, 235), outline="black", width=3)
    for x in range(60, 380, 20):
        draw.rectangle((x, 80, x + 20, 110), fill=(x % 255, 40, 180))
    image.save(path)
    assert newworld.assess_frame(path).ok is True


def test_stable_distance_masks_clock_corner(tmp_path):
    first, second = tmp_path / "first.png", tmp_path / "second.png"
    base = Image.new("RGB", (640, 480), (170, 190, 210))
    ImageDraw.Draw(base).rectangle((20, 40, 420, 300), fill="white", outline="black", width=3)
    base.save(first)
    changed = base.copy()
    ImageDraw.Draw(changed).rectangle((520, 0, 639, 20), fill="black")
    changed.save(second)
    assert newworld.stable_frame_distance(first, second) == 0


def test_timing_history_appends_and_returns_previous(tmp_path):
    history = tmp_path / "history.csv"
    result = {
        "started_at": "2026-07-26T00:00:00Z",
        "git_head": "abc",
        "boot_sig": "sig",
        "host_seconds": {"launch_to_ready": 19.4, "shutdown_request_to_exit": 0.9,
                         "launch_to_exit": 21.8},
        "guest": {"ready_seconds": 51.7},
        "visual": {"stable_phash_distance": 0},
    }
    assert newworld.append_timing_history(history, result) is None
    previous = newworld.append_timing_history(history, result)
    assert previous is not None and previous["launch_to_ready"] == "19.4"
    with history.open(newline="") as source:
        assert len(list(csv.DictReader(source))) == 2


def test_scenario_identity_ignores_paths_and_binary_location(tmp_path):
    media_a = tmp_path / "first.iso"
    media_b = tmp_path / "moved.iso"
    media_a.write_bytes(b"media" * 1000)
    media_b.write_bytes(media_a.read_bytes())
    prefs = tmp_path / "prefs"
    prefs.write_text("machine newworld\nscreen win/640/480\n")
    first = newworld.scenario_identity(
        "newworld-e2e", media_a,
        "profile=newworld-e2e\nbinary=/tmp/a/SheepShaver\nenv=NS_TIME_SCALE=1\n",
        prefs,
    )
    second = newworld.scenario_identity(
        "newworld-e2e", media_b,
        "profile=newworld-e2e\nbinary=/tmp/b/SheepShaver\nenv=NS_TIME_SCALE=1\n",
        prefs,
    )
    assert first["key"] == second["key"]


def test_scenario_identity_changes_with_media_content(tmp_path):
    first = tmp_path / "first.iso"
    second = tmp_path / "second.iso"
    first.write_bytes(b"a" * 4096)
    second.write_bytes(b"b" * 4096)
    prefs = tmp_path / "prefs"
    prefs.write_text("machine newworld\n")
    profile = "profile=newworld-e2e\nenv=NS_TIME_SCALE=1\n"
    assert (newworld.scenario_identity("newworld-e2e", first, profile, prefs)["key"] !=
            newworld.scenario_identity("newworld-e2e", second, profile, prefs)["key"])


def test_repeat_summary_reports_median_mad_and_range():
    results = [
        {
            "scenario": {"key": "stable"},
            "host_seconds": {"launch_to_ready": ready, "launch_to_exit": ready + 2},
            "guest": {"ready_seconds": guest},
        }
        for ready, guest in ((18.0, 50.0), (30.0, 51.0), (20.0, 52.0))
    ]
    summary = newworld.summarize_timings(results)
    assert summary["runs"] == 3
    assert summary["timings"]["host_launch_to_ready"] == {
        "median": 20.0, "mad": 2.0, "min": 18.0, "max": 30.0,
    }


def test_timing_history_migrates_and_matches_same_scenario(tmp_path):
    history = tmp_path / "history.csv"
    history.write_text("started_at,git_head,boot_sig,launch_to_ready\nold,abc,sig,99\n")
    result = {
        "started_at": "new",
        "scenario": {"key": "scenario-a"},
        "git_head": "def",
        "boot_sig": "sig2",
        "host_seconds": {"launch_to_ready": 20.0, "shutdown_request_to_exit": 1.0,
                         "launch_to_exit": 22.0},
        "guest": {"ready_seconds": 50.0},
        "visual": {"stable_phash_distance": 0},
    }
    assert newworld.append_timing_history(history, result) is None
    previous = newworld.append_timing_history(history, result)
    assert previous is not None and previous["scenario_key"] == "scenario-a"
    with history.open(newline="") as source:
        reader = csv.DictReader(source)
        assert tuple(reader.fieldnames or ()) == newworld.HISTORY_COLUMNS
        assert len(list(reader)) == 3


def test_repeat_child_remeasures_exact_launch_identity_before_reuse(tmp_path, monkeypatch):
    manifest = tmp_path / "baseline-manifest.json"
    expected = {"schema_version": 1, "baseline": {"id": "test"}}
    manifest.write_text(json.dumps(expected))

    monkeypatch.setattr(run_newworld.baseline_mod, "load_contract",
                        lambda _path=None: type("Contract", (), {
                            "id": "test", "profile": "newworld-e2e",
                            "guest_os": "Mac OS 9.2.1",
                            "source_media_asset": "iso-921"})())
    measured = {}

    def validate(evidence, contract, **kwargs):
        measured.update(kwargs)

    monkeypatch.setattr(run_newworld.baseline_mod, "validate_evidence", validate)
    media = tmp_path / "unused.iso"
    media.write_bytes(b"media")
    manifest.write_text(json.dumps(expected))
    binary = tmp_path / "SheepShaver"
    binary.write_bytes(b"binary")
    path, evidence = run_newworld.prepare_baseline_manifest(
        tmp_path / "unused.json", media, "newworld-e2e", manifest, binary)
    assert path == manifest.resolve()
    assert evidence == expected
    assert measured["source_media_path"] == media
    assert measured["binary_path"] == binary.resolve()


def test_invalid_parent_baseline_manifest_is_inconclusive_input(tmp_path):
    manifest = tmp_path / "baseline-manifest.json"
    manifest.write_text('{"schema_version": 99}')
    try:
        run_newworld.prepare_baseline_manifest(
            tmp_path / "unused.json", tmp_path / "unused.iso", "newworld-e2e", manifest)
    except run_newworld.baseline_mod.BaselineError as exc:
        assert "unsupported baseline evidence schema" in str(exc)
    else:
        raise AssertionError("invalid parent evidence must not be accepted")


def test_resolve_launch_binary_honors_relative_override(tmp_path):
    expected = (run_newworld.REPO / "build/AlternateSheepShaver").resolve()
    assert run_newworld.resolve_launch_binary({
        "NS_SLOT_BINARY": "build/AlternateSheepShaver",
    }) == expected


def test_baseline_environment_strips_only_live_consistent_host_lease_tuple(
        tmp_path, monkeypatch):
    root = tmp_path / "lease"
    lock = root / "lock"
    lock.mkdir(parents=True)
    (lock / "owner_pid").write_text(f"{os.getpid()}\n")
    token = f"{os.getpid()}-owner-token"
    (lock / "token").write_text(f"{token}\n")
    (lock / "evidence.json").write_text("{}")
    lease = {
        "NS_HOST_EXCLUSIVE_ROOT": str(root),
        "NS_HOST_EXCLUSIVE_TOKEN": token,
        "NS_HOST_EXCLUSIVE_EVIDENCE": str(lock / "evidence.json"),
    }
    assert run_newworld.baseline_environment({
        **lease, "NS_SLOT_BINARY": "/tmp/SheepShaver",
    }) == {"NS_SLOT_BINARY": "/tmp/SheepShaver"}

    partial = dict(lease)
    partial.pop("NS_HOST_EXCLUSIVE_EVIDENCE")
    assert run_newworld.baseline_environment(partial) == partial

    forged_cases = [
        {**lease, "NS_HOST_EXCLUSIVE_TOKEN": f"{os.getpid()}-forged-token"},
        {**lease, "NS_HOST_EXCLUSIVE_EVIDENCE": str(root / "forged.json")},
    ]
    for forged in forged_cases:
        assert run_newworld.baseline_environment(forged) == forged
        with pytest.raises(run_newworld.baseline_mod.BaselineError):
            run_newworld.baseline_mod.validate_release_environment(
                run_newworld.baseline_environment(forged))

    (lock / "token").write_text("malformed-token\n")
    malformed = {**lease, "NS_HOST_EXCLUSIVE_TOKEN": "malformed-token"}
    assert run_newworld.baseline_environment(malformed) == malformed
    (lock / "token").write_text(f"{token}\n")

    other_owner = os.getpid() + 1
    other_token = f"{other_owner}-owner-token"
    (lock / "owner_pid").write_text(f"{other_owner}\n")
    (lock / "token").write_text(f"{other_token}\n")
    borrowed = {**lease, "NS_HOST_EXCLUSIVE_TOKEN": other_token}
    monkeypatch.setattr(run_newworld.HostExclusiveLease, "_pid_alive",
                        staticmethod(lambda _pid: True))
    monkeypatch.setattr(run_newworld, "_host_processes", lambda: {
        os.getpid(): {"pid": os.getpid(), "ppid": 1},
        other_owner: {"pid": other_owner, "ppid": 1},
    })
    assert run_newworld.baseline_environment(borrowed) == borrowed

    (lock / "owner_pid").write_text(f"{os.getpid()}\n")
    (lock / "token").write_text(f"{token}\n")
    monkeypatch.setattr(run_newworld.HostExclusiveLease, "_pid_alive",
                        staticmethod(lambda _pid: False))
    assert run_newworld.baseline_environment(lease) == lease
    with pytest.raises(run_newworld.baseline_mod.BaselineError):
        run_newworld.baseline_mod.validate_release_environment(
            run_newworld.baseline_environment(lease))


def test_baseline_environment_consumes_only_the_hide_request(monkeypatch):
    # #3672: the baseline view drops the consumed presentation request (PK-14 parity) while
    # the validator itself stays strict: an unconsumed request is still refused.
    hide = {"NS_E2E_HIDE_WINDOW": "1"}
    with pytest.raises(run_newworld.baseline_mod.BaselineError, match="NS_E2E_HIDE_WINDOW"):
        run_newworld.baseline_mod.validate_release_environment(hide)
    assert run_newworld.baseline_environment(hide) == {}
    assert run_newworld.baseline_mod.validate_release_environment(
        run_newworld.baseline_environment(hide)) == {}
    other = {**hide, "NS_JIT_PROFILE": "1"}
    assert run_newworld.baseline_environment(other) == {"NS_JIT_PROFILE": "1"}
    with pytest.raises(run_newworld.baseline_mod.BaselineError, match="NS_JIT_PROFILE"):
        run_newworld.baseline_mod.validate_release_environment(
            run_newworld.baseline_environment(other))
    monkeypatch.setenv("NS_E2E_HIDE_WINDOW", "1")
    assert "NS_E2E_HIDE_WINDOW" not in run_newworld.baseline_environment()


def _hide_args(**overrides):
    values = {"env": [], "ab_env": None, "ab_pref": None, "observer_campaign": False,
              "aa_calibration": False, "host_exclusive": False, "arm_label": None,
              "measurement_kind": None}
    values.update(overrides)
    return Namespace(**values)


def test_consume_hide_window_adds_one_overlay_on_a_functional_run(monkeypatch):
    monkeypatch.delenv("NS_E2E_HIDE_WINDOW", raising=False)
    args = _hide_args()
    run_newworld.consume_hide_window(args)
    assert args.env == []                                   # default unchanged
    monkeypatch.setenv("NS_E2E_HIDE_WINDOW", "1")
    run_newworld.consume_hide_window(args)
    run_newworld.consume_hide_window(args)                  # repeated/wrapped child
    assert args.env == ["NS_SDL_HIDE_WINDOW=1"]
    conflicting = _hide_args(env=["NS_SDL_HIDE_WINDOW=0"])
    with pytest.raises(RuntimeError, match="conflicts with caller NS_SDL_HIDE_WINDOW=0"):
        run_newworld.consume_hide_window(conflicting)
    monkeypatch.setenv("NS_E2E_HIDE_WINDOW", "yes")
    with pytest.raises(RuntimeError, match="must be 1 or unset"):
        run_newworld.consume_hide_window(_hide_args())


@pytest.mark.parametrize("measured", [
    {"measurement_kind": "timing", "arm_label": "on"},
    {"ab_env": "NS_TEST_GATE"},
    {"host_exclusive": True},
    {"aa_calibration": True},
    {"observer_campaign": True},
])
def test_consume_hide_window_refuses_a_measured_run(monkeypatch, measured):
    # #3658 is unchanged: stripping the request must never let a measured run hide.
    monkeypatch.setenv("NS_E2E_HIDE_WINDOW", "1")
    args = _hide_args(**measured)
    with pytest.raises(RuntimeError, match="not allowed on a measured launch"):
        run_newworld.consume_hide_window(args)
    assert args.env == []


def test_main_refuses_hide_on_a_measured_run_before_launch(monkeypatch, capsys):
    monkeypatch.setenv("NS_E2E_HIDE_WINDOW", "1")
    monkeypatch.setattr(run_newworld.subprocess, "Popen",
                        lambda *_a, **_kw: pytest.fail("measured hide must refuse before launch"))
    with pytest.raises(SystemExit) as exc:
        run_newworld.main(["--profile", "newworld-e2e-v0228", "--native-nvram", "off",
                           "--arm-label", "on", "--measurement-kind", "timing"])
    assert exc.value.code == 2
    assert "not allowed on a measured launch" in capsys.readouterr().err


def test_baseline_environment_accepts_verified_lease_owner_descendant(
        tmp_path, monkeypatch):
    owner = 700
    child = 702
    root = tmp_path / "lease"
    lock = root / "lock"
    lock.mkdir(parents=True)
    token = f"{owner}-owner-token"
    (lock / "owner_pid").write_text(f"{owner}\n")
    (lock / "token").write_text(f"{token}\n")
    (lock / "evidence.json").write_text("{}")
    lease = {
        "NS_HOST_EXCLUSIVE_ROOT": str(root),
        "NS_HOST_EXCLUSIVE_TOKEN": token,
        "NS_HOST_EXCLUSIVE_EVIDENCE": str(lock / "evidence.json"),
    }
    monkeypatch.setattr(run_newworld.os, "getpid", lambda: child)
    monkeypatch.setattr(run_newworld.HostExclusiveLease, "_pid_alive",
                        staticmethod(lambda pid: pid == owner))
    monkeypatch.setattr(run_newworld, "_host_processes", lambda: {
        child: {"pid": child, "ppid": 701},
        701: {"pid": 701, "ppid": owner},
        owner: {"pid": owner, "ppid": 1},
    })

    assert run_newworld.baseline_environment(lease) == {}


def test_prepare_baseline_omits_active_host_lease_from_release_environment(
        tmp_path, monkeypatch):
    media = tmp_path / "media.iso"
    media.write_bytes(b"media")
    binary = tmp_path / "SheepShaver"
    binary.write_bytes(b"binary")
    captured = {}
    contract = type("Contract", (), {
        "id": "test", "profile": "newworld-e2e", "guest_os": "Mac OS 9.2.1",
        "source_media_asset": "iso-921",
    })()
    monkeypatch.setattr(run_newworld.baseline_mod, "load_contract",
                        lambda _path=None: contract)
    monkeypatch.setattr(
        run_newworld.baseline_mod, "generate_evidence",
        lambda _contract, **kwargs: captured.update(kwargs) or {
            "schema_version": 1, "baseline": {"id": "test"},
        },
    )
    monkeypatch.setattr(run_newworld.baseline_mod, "write_evidence",
                        lambda path, evidence: path.write_text(json.dumps(evidence)))
    root = tmp_path / "lease"
    lock = root / "lock"
    lock.mkdir(parents=True)
    token = f"{os.getpid()}-owner-token"
    (lock / "owner_pid").write_text(f"{os.getpid()}\n")
    (lock / "token").write_text(f"{token}\n")
    (lock / "evidence.json").write_text("{}")
    for name, value in {
        "NS_HOST_EXCLUSIVE_ROOT": str(root),
        "NS_HOST_EXCLUSIVE_TOKEN": token,
        "NS_HOST_EXCLUSIVE_EVIDENCE": str(lock / "evidence.json"),
    }.items():
        monkeypatch.setenv(name, value)

    run_newworld.prepare_baseline_manifest(
        tmp_path / "baseline.json", media, "newworld-e2e", binary=binary)

    measured = captured["ambient_env"]
    assert not (run_newworld.HOST_EXCLUSIVE_PLUMBING_ENV & measured.keys())


def test_contract_lifecycle_markers_drive_completed_observation_check():
    evidence = {"baseline": {"lifecycle_markers": ["READY", "POWERDOWN", "DUMP-DONE"]}}
    assert run_newworld.missing_lifecycle_markers(
        evidence, "guest READY then POWERDOWN", "wrapper DUMP-DONE") == []
    assert run_newworld.missing_lifecycle_markers(evidence, "guest READY") == [
        "POWERDOWN", "DUMP-DONE",
    ]
    assert run_newworld.missing_lifecycle_markers(
        evidence, "guest READY", excluded=frozenset({"POWERDOWN"})) == ["DUMP-DONE"]


def test_restart_cycle_contract_requires_repeated_authentic_lifecycle():
    one = "\n".join(("[SYSV] osVersion=0x0921", "[BOOT] idle", "[READY] desktop settled",
                      "[CUDA] authentic guest RESET acknowledged; unwinding CPU"))
    assert run_newworld.restart_cycle_contract_error(one) is not None
    two = "\n".join((one, "[SYSV] osVersion=0x0921", "[BOOT] idle", "[READY] desktop settled",
                      "[CUDA] authentic guest RESET acknowledged; unwinding CPU",
                      "[CUDA] authentic guest POWERDOWN acknowledged; Shutdown complete.",
                      "[DUMP-DONE] atexit dumps complete", "TIMED_OUT=0"))
    assert run_newworld.restart_cycle_contract_error(two) is None


def test_restart_gate_contract_rejects_default_off_and_oldworld_acceptance():
    accepted = "[CUDA] authentic guest RESET acknowledged; unwinding CPU"
    assert run_newworld.restart_gate_refusal_error(accepted, "newworld", False) is not None
    assert run_newworld.restart_gate_refusal_error(accepted, "oldworld", True) is not None
    assert run_newworld.restart_gate_refusal_error("[CUDA] RESET ignored", "oldworld", False) is None


# The four per-profile tables run_newworld.py carried before #974, frozen here as the
# migration's positive control. The harness now DERIVES each of these from a declaration
# that already existed (the profile's EXPECT=, the baseline contract's own fields); the
# tests below prove the derivation reproduces these exact values, i.e. that no supported
# profile's acceptance changed. They are deliberately NOT imported from run_newworld --
# a frozen copy is what makes them evidence.
HISTORICAL_PINNED_CUTOVER_RECORD = (
    "[ROM-COMPAT-CUTOVER] COMMITTED: sealed plan 87/87, writes=1636, "
    "runtime publications=9, legacy-mutators=skipped, identity=ec86128e, "
    "adb=502fd750/500098a2, ticks-r24=5000bbd2, "
    "exc=1:50315624-50315640/503244e4-50324528, sony=00000000"
)
HISTORICAL_ROM_CUTOVER_RECORDS = {
    "newworld-e2e": HISTORICAL_PINNED_CUTOVER_RECORD,
    "newworld-e2e-idlewait-off": HISTORICAL_PINNED_CUTOVER_RECORD,
    "newworld-e2e-v0221": (
        "[ROM-COMPAT-CUTOVER] COMMITTED: sealed plan 87/87, writes=1811, "
        "runtime publications=9, legacy-mutators=skipped, identity=e20aa0d0, "
        "adb=502fd750/5000a512, ticks-r24=5000c7a2, "
        "exc=1:503150c4-503150e0/503228ac-503228f0, sony=00000000"
    ),
    "newworld-e2e-v0224": (
        "[ROM-COMPAT-CUTOVER] COMMITTED: sealed plan 87/87, writes=1636, "
        "runtime publications=9, legacy-mutators=skipped, identity=ed26a1ef, "
        "adb=502fd750/500097e2, ticks-r24=5000bb02, "
        "exc=1:50315604-50315620/50323638-5032367c, sony=00000000"
    ),
    "newworld-e2e-v0228": (
        "[ROM-COMPAT-CUTOVER] COMMITTED: sealed plan 87/87, writes=1636, "
        "runtime publications=9, legacy-mutators=skipped, identity=ecc6f29a, "
        "adb=502fd750/500098a2, ticks-r24=5000bbd2, "
        "exc=1:50315624-50315640/503244e4-50324528, sony=00000000"
    ),
}
# Retain the frozen #974 evidence above. The appended mount reservation adds
# one site/write to each current family contract; guest-OS/media rules stay fixed.
CURRENT_ROM_CUTOVER_RECORDS = {
    profile: record.replace("sealed plan 87/87", "sealed plan 88/88")
        .replace("writes=1636", "writes=1637")
        .replace("writes=1811", "writes=1812")
    for profile, record in HISTORICAL_ROM_CUTOVER_RECORDS.items()
}
CURRENT_PINNED_CUTOVER_RECORD = CURRENT_ROM_CUTOVER_RECORDS["newworld-e2e"]

HISTORICAL_PROFILE_SYSV_MARKERS = {
    "newworld-e2e": "[SYSV] osVersion=0x0921",
    "newworld-e2e-idlewait-off": "[SYSV] osVersion=0x0921",
    "newworld-e2e-v0221": "[SYSV] osVersion=0x0910",
    "newworld-e2e-v0224": "[SYSV] osVersion=0x0921",
    "newworld-e2e-v0228": "[SYSV] osVersion=0x0922",
}
HISTORICAL_PROFILE_MEDIA_ASSETS = {
    "newworld-e2e": "iso-921",
    "newworld-e2e-idlewait-off": "iso-921",
    "newworld-e2e-v0213": "iso-921",
    "newworld-e2e-v0221": "iso-91",
    "newworld-e2e-v0224": "iso-921",
    "newworld-e2e-v0228": "iso-922",
}
HISTORICAL_PROFILE_CONTRACTS = {
    "newworld-e2e-v0213": "newworld-921-v0213.toml",
    "newworld-e2e-v0221": "newworld-91-v0221.toml",
    "newworld-e2e-v0224": "newworld-921-v0224.toml",
    "newworld-e2e-v0228": "newworld-922-v0228.toml",
}


def test_profile_derivation_preserves_guest_os_and_current_cutover_contracts():
    """Preserve #974 OS/media rules while asserting the current catalog postimage."""
    for profile, marker in HISTORICAL_PROFILE_SYSV_MARKERS.items():
        lifecycle = run_newworld.profile_lifecycle(profile)
        assert lifecycle is not None
        assert lifecycle.sysv_marker == marker
        assert lifecycle.cutover_record == CURRENT_ROM_CUTOVER_RECORDS[profile]
    for profile, asset in HISTORICAL_PROFILE_MEDIA_ASSETS.items():
        assert run_newworld.media_asset_for(profile) == asset
    for profile, filename in HISTORICAL_PROFILE_CONTRACTS.items():
        path = run_newworld.contract_path_for(profile)
        assert path is not None and path.name == filename
    # The pinned release profile's contract is still the default one it used implicitly.
    assert run_newworld.contract_path_for("newworld-e2e").name == "newworld-921.toml"
    # A profile with no lifecycle declaration derives nothing -- it is refused, not defaulted.
    assert run_newworld.profile_lifecycle("heavy-baseline") is None
    assert run_newworld.media_asset_for("no-such-profile-974") is None


def test_harness_can_express_a_non_921_pass():
    """#974: the committed 9.0.4 pair states what a pass would look like, and it is 9.0.4."""
    lifecycle = run_newworld.profile_lifecycle("heavy-ata-aim-addbus-v0213-904")
    assert lifecycle is not None
    assert lifecycle.sysv_marker == "[SYSV] osVersion=0x0904"
    assert lifecycle.guest_os == "Mac OS 9.0.4"
    ready = "[READY] desktop settled"
    boot = "\n".join(("[SYSV] osVersion=0x0904", ready))
    assert run_newworld.ready_sysv_error(boot, "heavy-ata-aim-addbus-v0213-904") is None
    # NEGATIVE: the 9.2.1 System that used to be the ONLY acceptable one now fails here.
    wrong = "\n".join(("[SYSV] osVersion=0x0921", ready))
    assert run_newworld.ready_sysv_error(wrong, "heavy-ata-aim-addbus-v0213-904") is not None


def test_audio_profile_requires_its_922_workload_system():
    ready = "[READY] desktop settled"
    assert run_newworld.ready_sysv_error(
        "[SYSV] osVersion=0x0922\n" + ready, "newworld-audio") is None
    assert run_newworld.ready_sysv_error(
        "[SYSV] osVersion=0x0921\n" + ready, "newworld-audio") is not None
    assert run_newworld.ready_sysv_error(ready, "newworld-audio") is not None


def test_ready_requires_the_profiles_exact_system_and_refuses_the_undeclared():
    ready = "[READY] desktop settled"
    assert run_newworld.ready_sysv_error(
        "\n".join(("[SYSV] osVersion=0x0921", ready)), "newworld-e2e") is None
    # NEGATIVE: a wrong-version [SYSV] still fails, in both directions.
    assert run_newworld.ready_sysv_error(
        "\n".join(("[SYSV] osVersion=0x0922", ready)), "newworld-e2e") is not None
    assert run_newworld.ready_sysv_error(
        "\n".join(("[SYSV] osVersion=0x0921", ready)), "newworld-e2e-v0228") is not None
    # NEGATIVE: no [SYSV] at all, and a profile that declares no System, both fail.
    assert run_newworld.ready_sysv_error(ready, "newworld-e2e") is not None
    assert run_newworld.ready_sysv_error(
        "\n".join(("[SYSV] osVersion=0x0921", ready)), "heavy-baseline") is not None
    assert run_newworld.ready_sysv_error(
        "\n".join(("[SYSV] osVersion=0x0921", ready)), "unknown-profile") is not None


def test_baseline_guest_os_must_agree_with_the_profiles_declared_system():
    from sheeplib import baseline as baseline_mod
    for profile in ("newworld-e2e", "newworld-e2e-v0221",
                    "newworld-e2e-v0224", "newworld-e2e-v0228"):
        contract = baseline_mod.load_contract(run_newworld.contract_path_for(profile))
        assert run_newworld.baseline_guest_os_error(profile, contract) is None
    # NEGATIVE: a 9.2.2 baseline attached to the 9.2.1 profile is caught by the rule.
    v28 = baseline_mod.load_contract(run_newworld.contract_path_for("newworld-e2e-v0228"))
    assert run_newworld.baseline_guest_os_error("newworld-e2e", v28) is not None


def test_rom_cutover_contract_requires_one_ordered_exclusive_commit():
    # The pinned record and 0x0921 marker are the 9.2.1 `newworld-e2e` contract; name it,
    # because run_newworld.PROFILE now defaults to the 9.2.2 product profile.
    def cutover_error(text):
        return run_newworld.rom_cutover_contract_error(text, "newworld-e2e")

    committed = CURRENT_PINNED_CUTOVER_RECORD
    sysv = "[SYSV] osVersion=0x0921"
    ready = "[READY] desktop settled"
    assert cutover_error(
        "\n".join((committed, sysv, ready))) is None
    assert cutover_error(
        "\n".join((sysv, committed, ready))) is not None
    assert cutover_error(
        "\n".join((committed, committed, sysv, ready))) is not None
    assert cutover_error(
        "\n".join((committed.replace("writes=1637", "writes=1"), sysv, ready))) is not None
    assert cutover_error(
        "\n".join((committed.replace("identity=ec86128e", "identity=00000000"),
                    sysv, ready))) is not None
    assert cutover_error(
        "\n".join((committed.replace("ticks-r24=5000bbd2", "ticks-r24=00000000"),
                    sysv, ready))) is not None
    assert cutover_error(
        "\n".join(("[ROM-COMPAT-CUTOVER] COMMITTED: forged", sysv, ready))) is not None
    assert cutover_error(
        "\n".join((committed, "[ROM-COMPAT-PARITY] ARMED:", sysv, ready))) is not None
    assert cutover_error(
        "\n".join(("[ROM-COMPAT-CUTOVER] REFUSED: test", sysv, ready))) is not None


def test_each_admitted_profile_has_an_exact_ordered_cutover_contract():
    ready = "[READY] desktop settled"
    for profile, committed in CURRENT_ROM_CUTOVER_RECORDS.items():
        sysv = HISTORICAL_PROFILE_SYSV_MARKERS[profile]
        assert run_newworld.rom_cutover_contract_error(
            "\n".join((committed, sysv, ready)), profile) is None
        assert run_newworld.rom_cutover_contract_error(
            "\n".join((committed, sysv, ready)), "unknown-profile") is not None
        # A profile that declares no cutover record cannot be passed by another's.
        assert run_newworld.rom_cutover_contract_error(
            "\n".join((committed, sysv, ready)), "heavy-baseline") is not None
    v24 = CURRENT_ROM_CUTOVER_RECORDS["newworld-e2e-v0224"]
    v28 = CURRENT_ROM_CUTOVER_RECORDS["newworld-e2e-v0228"]
    assert run_newworld.rom_cutover_contract_error(
        "\n".join((v28, "[SYSV] osVersion=0x0922", ready)),
        "newworld-e2e-v0224") is not None
    assert "ticks-r24=5000bb02" in v24
    assert (CURRENT_ROM_CUTOVER_RECORDS["newworld-e2e-idlewait-off"] ==
            CURRENT_PINNED_CUTOVER_RECORD)
    assert run_newworld.media_asset_for("newworld-e2e-idlewait-off") == "iso-921"


def test_newclassic_iso_922_cutover_bypass_contract():
    arch = "[ARCHITECTURE] architecture=newclassic source=pref"
    bypassed = "[ROM-COMPAT-CUTOVER] BYPASSED profile=newclassic identity=v02.28"
    sysv = "[SYSV] osVersion=0x0922"
    pk_sysv = "[PK-SYSV] DSErr[$AF0]=0000 clean t=5.3s"
    ready = "[READY] desktop settled"

    assert run_newworld.rom_cutover_contract_error(
        "\n".join((arch, bypassed, sysv, pk_sysv, ready)), "newclassic-iso-922") is None
    assert run_newworld.rom_cutover_contract_error(
        "\n".join((arch, sysv, pk_sysv, ready)), "newclassic-iso-922") is None
    assert run_newworld.rom_cutover_contract_error(
        "\n".join((arch, bypassed, sysv, ready)), "newclassic-iso-922") is not None
    assert run_newworld.rom_cutover_contract_error(
        "\n".join((bypassed, sysv, pk_sysv, ready)), "newclassic-iso-922") is not None
    assert run_newworld.rom_cutover_contract_error(
        "\n".join((arch, pk_sysv, sysv, ready)), "newclassic-iso-922") is not None
    assert run_newworld.rom_cutover_contract_error(
        "\n".join((arch, "[ROM-COMPAT-CUTOVER] COMMITTED: forged", sysv, pk_sysv, ready)),
        "newclassic-iso-922") is not None
    assert run_newworld.rom_cutover_contract_error(
        "\n".join((arch, "[ROM-COMPAT-PARITY] ARMED:", sysv, pk_sysv, ready)),
        "newclassic-iso-922") is not None
    # Unrelated profiles with no cutover contract remain fail-closed.
    assert run_newworld.rom_cutover_contract_error(
        "\n".join((arch, bypassed, sysv, pk_sysv, ready)), "heavy-baseline") is not None


@pytest.mark.parametrize("profile,expected_status", [
    ("newclassic-iso-922", 0),
    ("newworld-e2e-v0228", 3),
])
def test_newclassic_iso_922_guest_clock_na_and_non_newclassic_fail_closed(
        tmp_path, monkeypatch, profile, expected_status):
    assert run_newworld.profile_requires_guest_clock_qualification("newclassic-iso-922") is False
    for other in ("newworld-e2e-v0228", "newworld-e2e", "heavy-baseline", "unknown-profile"):
        assert run_newworld.profile_requires_guest_clock_qualification(other) is True

    media = tmp_path / "media.iso"
    media.write_bytes(b"media")
    binary = tmp_path / "SheepShaver"
    binary.write_bytes(b"binary")
    run_dir = tmp_path / "slots" / "slot0" / "runs" / "admitted"
    run_dir.mkdir(parents=True)
    identity = run_newworld.LifecycleLeaseIdentity(
        lease_path=run_dir.parents[1] / "lease", run_dir=run_dir,
        rundir_text=str(run_dir),
        wrapper_pid=100, emulator_pid=101, start=1000,
        label=profile, binary=binary)
    identity.lease_path.write_text("exit_status=0\n")
    (run_dir / "launch").write_text(f"binary={binary}\n")
    (run_dir / "prefs").write_text("vncport 5900\n")

    boot_log_lines = [
        "[ARCHITECTURE] architecture=newclassic source=pref"
        if profile == "newclassic-iso-922"
        else CURRENT_ROM_CUTOVER_RECORDS["newworld-e2e-v0228"],
        "[SYSV] osVersion=0x0922",
        "[PK-SYSV] DSErr[$AF0]=0000 clean t=5.0s",
        "[READY] desktop settled frontApp='Finder' menubar=20 modal=0 ticks=500 (8.3s)",
        "[HLE-GUEST-SPAN] REPORT site=test calls=1 served=1 translated=0 refused=0 ",
        "[CUDA] authentic guest POWERDOWN acknowledged; Shutdown complete.",
        "[DUMP-DONE] atexit dumps complete",
    ]
    (run_dir / "boot.log").write_text("\n".join(boot_log_lines) + "\n")
    manifest = tmp_path / "baseline.json"
    manifest.write_text("{}")

    class Proc:
        pid = 50
        stdout = None
        exited = False

        def poll(self):
            return 0 if self.exited else None

        def wait(self, **_kwargs):
            self.exited = True
            return 0

        def terminate(self):
            self.exited = True

        def kill(self):
            self.exited = True

    proc = Proc()

    class Reader:
        def __init__(self, _proc):
            self.thread = type("Thread", (), {"join": lambda *_a, **_kw: None})()

        def text(self):
            return f"SLOT=0 RUNDIR={run_dir} EXIT=0 TIMED_OUT=0 LOG={run_dir}/boot.log\nBOOT-VERDICT: PASS\n"

    class FakeVnc:
        def __init__(self, **_kwargs):
            pass

        def capture(self, path):
            Image.new("RGB", (640, 480), "white").save(path)

        def close(self):
            pass

    monkeypatch.setattr(run_newworld, "prepare_baseline_manifest", lambda *_a, **_kw: (
        manifest, {"baseline": {"id": "test", "lifecycle_markers": ["[READY] desktop settled"]}}))
    monkeypatch.setattr(run_newworld, "scenario_and_binary_for", lambda *_a, **_kw: (
        {"key": "scenario"}, binary, f"profile={profile}\nlabel={profile}\n"))
    monkeypatch.setattr(run_newworld, "boot_command", lambda *_a, **_kw: ["fake-boot"])
    monkeypatch.setattr(run_newworld.subprocess, "Popen", lambda *_a, **_kw: proc)
    monkeypatch.setattr(run_newworld, "OutputReader", Reader)
    monkeypatch.setattr(run_newworld, "wait_for_lifecycle_lease", lambda *_a, **_kw: identity)
    monkeypatch.setattr(run_newworld, "revalidate_lifecycle_lease", lambda *_a, **_kw: None)
    def fake_wait_for_text(_path, _needle, *_a, **_kw):
        return "\n".join(boot_log_lines) + "\n", 1.0

    monkeypatch.setattr(run_newworld, "wait_for_text", fake_wait_for_text)
    monkeypatch.setattr(run_newworld, "wait_for_socket", lambda *_a, **_kw: True)
    monkeypatch.setattr(run_newworld, "Vnc", FakeVnc)
    monkeypatch.setattr(run_newworld.newworld, "assess_frame", lambda _p: type("F", (), {
        "ok": True, "to_dict": lambda self: {"ok": True}})())
    monkeypatch.setattr(run_newworld.newworld, "stable_frame_distance", lambda *_a: 0)
    monkeypatch.setattr(run_newworld.os, "kill", lambda *_a: None)
    def fake_wait_for_shutdown(**_kw):
        proc.exited = True
        return type("W", (), {
            "timed_out": False, "exit_code": 0,
            "to_dict": lambda self: {"outcome": "exited", "verdict": "EXITED"},
        })()

    monkeypatch.setattr(run_newworld.shutdown_wait, "wait_for_shutdown", fake_wait_for_shutdown)
    monkeypatch.setattr(run_newworld, "validate_launch_provenance", lambda *_a: "")
    monkeypatch.setattr(run_newworld.newworld, "append_timing_history", lambda *_a, **_kw: None)
    monkeypatch.setattr(run_newworld, "wait_for_qualified_guest_clock",
                        lambda *_a, **_kw: (pytest.fail("newclassic must skip wait")
                                            if profile == "newclassic-iso-922"
                                            else (run_newworld.guest_clock.qualify(
                                                "", require_guest_owner=True,
                                                require_timescale_one=True), None)))

    artifact_dir = tmp_path / "artifacts"
    code = run_newworld.main([
        "--profile", profile, "--media", str(media), "--binary", str(binary),
        "--runs", "1", "--artifact-dir", str(artifact_dir), "--native-nvram", "off",
        "--skip-mouse-capture-rpc", "--system-alert", "off",
    ])
    assert code == expected_status
    result = json.loads((artifact_dir / "timing.json").read_text())
    if profile == "newclassic-iso-922":
        assert result["verdict"] == "PASS"
        assert result["pre_shutdown_guest_clock"] == run_newworld.NEWCLASSIC_GUEST_CLOCK_NA
        assert result["guest_clock"] == run_newworld.NEWCLASSIC_GUEST_CLOCK_NA
    else:
        assert result["verdict"] == "FAIL"
        assert "no paired guest-clock samples" in result["reason"]


def test_child_run_pins_parent_manifest_and_binary(tmp_path):
    args = Namespace(profile="newworld-e2e", boot_timeout=120.0,
                     shutdown_timeout=90.0, ab_kind="timing")
    manifest = tmp_path / "baseline-manifest.json"
    binary = tmp_path / "SheepShaver"
    command = run_newworld.child_run_command(
        args, "/tmp/media.iso", tmp_path / "run", ["NS_TEST_GATE=1"], "on",
        manifest, binary)
    assert command[command.index("--baseline-manifest") + 1] == str(manifest)
    assert command[command.index("--binary") + 1] == str(binary)
    assert command[command.index("--env") + 1] == "NS_TEST_GATE=1"
    assert command[-4:] == ["--arm-label", "on", "--measurement-kind", "timing"]


def _boot_command_args(**overrides):
    values = {
        "profile": "newworld-e2e", "boot_timeout": 120.0,
        "shutdown_timeout": 90.0, "env": ["NS_TEST_OVERLAY=1"],
        "verify_pointer": False, "host_exclusive": False,
        "arm_label": None, "measurement_kind": None, "pref": [],
    }
    values.update(overrides)
    return Namespace(**values)


def test_repeat_children_keep_requested_settle_and_pointer_checks(tmp_path):
    args = _boot_command_args(pre_shutdown_settle=60.0, verify_pointer=True)
    command = run_newworld.child_run_command(args, "/tmp/media.iso", tmp_path, [])
    assert command[command.index("--pre-shutdown-settle") + 1] == "60.0"
    assert command.count("--verify-pointer") == 1
    ordinary = run_newworld.child_run_command(_boot_command_args(), "/tmp/media.iso", tmp_path, [])
    assert "--pre-shutdown-settle" not in ordinary
    assert "--verify-pointer" not in ordinary


def _slot_tail(command):
    return command[command.index("--") + 1:]


def _assert_exclusive_slot_tail(command):
    outer = command.index("--")
    assert command.count("--") >= 1
    assert outer + 1 < len(command)
    # #3741: the harness marker opens the slot-wrapper segment; ownership follows it.
    assert command[outer + 1:outer + 3] == [TEST_BOOT_ARG, "--exclusive"]
    assert command[outer + 1:].count("--exclusive") == 1


def test_boot_command_forwards_one_exclusive_for_benchmark_ownership():
    exclusive = run_newworld.boot_command(
        _boot_command_args(host_exclusive=True), Path("/tmp/media.iso"))
    _assert_exclusive_slot_tail(exclusive)
    assert _slot_tail(exclusive) == [TEST_BOOT_ARG, "--exclusive"]
    assert exclusive[exclusive.index("--media") + 1] == "/tmp/media.iso"
    assert exclusive[exclusive.index("--env") + 1] == "NS_TEST_OVERLAY=1"

    ordinary = run_newworld.boot_command(
        _boot_command_args(host_exclusive=False), Path("/tmp/media.iso"))
    assert "--exclusive" not in ordinary
    assert _slot_tail(ordinary) == [TEST_BOOT_ARG]


def test_functional_slot_exclusive_forwards_ownership_without_benchmark():
    args = _boot_command_args(slot_exclusive=True)
    command = run_newworld.boot_command(args, Path("/tmp/media.iso"))
    _assert_exclusive_slot_tail(command)
    assert not args.host_exclusive
    child = run_newworld.child_run_command(args, "/tmp/media.iso", Path("/tmp/run"), [])
    assert "--slot-exclusive" in child
    assert "--host-exclusive" not in child
    assert not run_newworld.host_exclusive_claim_qualified({}, 0)


@pytest.mark.parametrize("extra", [
    ["--host-exclusive"], ["--ab-kind", "timing"], ["--ab-kind", "observer"],
    ["--observer-campaign"], ["--aa-calibration"],
    ["--measurement-kind", "timing"], ["--measurement-kind", "observer"],
])
def test_functional_ownership_refuses_performance_options(extra, capsys):
    with pytest.raises(SystemExit) as exc:
        run_newworld.main(["--slot-exclusive", *extra])
    assert exc.value.code == 2
    assert "functional-only" in capsys.readouterr().err


def test_functional_cli_does_not_enter_benchmark_cpu_admission(monkeypatch, tmp_path):
    def forbidden(**kwargs):
        pytest.fail("functional ownership entered benchmark CPU admission")
    monkeypatch.setattr(run_newworld, "HostExclusiveLease", forbidden)
    seen = []
    monkeypatch.setattr(run_newworld, "run_repeated", lambda args: seen.append(args) or 0)
    assert run_newworld.main(["--slot-exclusive", "--runs", "2",
                              "--artifact-dir", str(tmp_path)]) == 0
    assert seen[0].slot_exclusive and not seen[0].host_exclusive


@pytest.mark.parametrize("receipt,accepted", [("acquired", True), ("inherited", True), ("off", False), ("", False)])
def test_functional_provenance_requires_real_exclusive_receipt(receipt, accepted):
    args = _boot_command_args(slot_exclusive=True, env=[])
    launch = {"binary": "/tmp/SheepShaver", "args": "", "host_exclusive": receipt}
    error = run_newworld.validate_launch_provenance(launch, args, Path("/tmp/SheepShaver"))
    assert (error == "") is accepted


@pytest.mark.parametrize("args,expected_tail", [
    (_boot_command_args(host_exclusive=True, arm_label="on", measurement_kind="timing"),
     [TEST_BOOT_ARG, "--exclusive", "--label", "newworld-ab-timing-on"]),
    (_boot_command_args(host_exclusive=True, pref=["screen=win/640/480"]),
     [TEST_BOOT_ARG, "--exclusive", "--", "--screen", "win/640/480"]),
    (_boot_command_args(host_exclusive=True, arm_label="off", measurement_kind="observer",
                        pref=["jit=true"]),
     [TEST_BOOT_ARG, "--exclusive", "--label", "newworld-ab-observer-off", "--", "--jit", "true"]),
])
def test_boot_command_preserves_slot_argument_order(args, expected_tail):
    command = run_newworld.boot_command(args, Path("/tmp/media.iso"))
    _assert_exclusive_slot_tail(command)
    assert _slot_tail(command) == expected_tail


def test_removing_exclusive_from_the_production_command_kills_contract():
    command = run_newworld.boot_command(
        _boot_command_args(host_exclusive=True), Path("/tmp/media.iso"))
    mutant = [argument for argument in command if argument != "--exclusive"]
    with pytest.raises(AssertionError):
        _assert_exclusive_slot_tail(mutant)


def _slot_record(path):
    return dict(line.split("=", 1) for line in path.read_text().splitlines() if "=" in line)


def _isolated_slot_fixture(tmp_path, producer="runner"):
    host_root = tmp_path / "host-exclusive"
    lock = host_root / "lock"
    lock.mkdir(parents=True)
    if producer == "runner":
        token = f"{os.getpid()}-parent-token"
    else:
        assert producer == "slot-boot"
        token = f"slot-boot-{os.getpid()}-parent-token"
    (lock / "owner_pid").write_text(f"{os.getpid()}\n")
    (lock / "token").write_text(f"{token}\n")
    evidence = lock / "evidence.json"
    evidence.write_text("{}\n")
    marker = tmp_path / "stub-ran"
    binary = tmp_path / "stub-emulator"
    binary.write_text(
        f"#!/bin/sh\nprintf ran > {marker}\n"
        "echo PowerPC CPU emulator by i1816-slot-fixture\n")
    binary.chmod(0o755)
    return host_root, lock, token, evidence, binary, marker


def _run_slot_tail(tmp_path, tail, token=None, producer="runner", evidence=True,
                   remove_owner=False):
    host_root, lock, parent_token, evidence_path, binary, marker = _isolated_slot_fixture(
        tmp_path, producer)
    env = dict(os.environ,
               NS_SLOTS_ROOT=str(tmp_path / "slots"),
               NS_HOST_EXCLUSIVE_ROOT=str(host_root),
               NS_HOST_EXCLUSIVE_PGREP_NAME=f"i1816-{os.getpid()}-never",
               NS_HOST_EXCLUSIVE_PGREP_QEMU=f"i1816-qemu-{os.getpid()}-never",
               NS_HOST_EXCLUSIVE_WAIT_SECONDS="1")
    if evidence:
        env["NS_HOST_EXCLUSIVE_EVIDENCE"] = str(evidence_path)
    if remove_owner:
        (lock / "owner_pid").unlink()
    if token == "parent":
        token = parent_token
    if token is not None:
        env["NS_HOST_EXCLUSIVE_TOKEN"] = token
    command = [str(run_newworld.SHEEP), "boot"]
    # Use the actual slot wrapper with a private stub rather than sheep preflight:
    # the tail below is byte-for-byte the production post-outer-- argument list.
    command = [str(run_newworld.SHEEP.parent / "ss-slot-boot.sh"), "--timeout", "0",
               "--binary", str(binary), *tail]
    result = subprocess.run(command, text=True, capture_output=True, env=env, timeout=15)
    return result, lock, parent_token, marker


def test_production_exclusive_tail_reaches_inherited_slot_lease(tmp_path):
    tail = _slot_tail(run_newworld.boot_command(
        _boot_command_args(host_exclusive=True), Path("/tmp/media.iso")))
    host_root, lock, token, evidence, binary, marker = _isolated_slot_fixture(tmp_path)
    env = dict(os.environ,
               NS_SLOTS_ROOT=str(tmp_path / "slots"),
               NS_HOST_EXCLUSIVE_ROOT=str(host_root),
               NS_HOST_EXCLUSIVE_TOKEN=token,
               NS_HOST_EXCLUSIVE_EVIDENCE=str(evidence),
               NS_HOST_EXCLUSIVE_PGREP_NAME=f"i1816-{os.getpid()}-never",
               NS_HOST_EXCLUSIVE_PGREP_QEMU=f"i1816-qemu-{os.getpid()}-never")
    result = subprocess.run(
        [str(run_newworld.SHEEP.parent / "ss-slot-boot.sh"), "--timeout", "0",
         "--binary", str(binary), *tail], text=True, capture_output=True, env=env, timeout=15)
    assert result.returncode == 0, result.stderr
    rundir = Path(re.search(r"RUNDIR=(\S+)", result.stdout).group(1))
    assert _slot_record(rundir / "launch")["host_exclusive"] == "inherited"
    assert marker.exists(), "the stub is the in-band control that the slot actually launched"
    assert (lock / "token").read_text() == f"{token}\n"


def test_production_exclusive_tail_reaches_wrapper_owned_inherited_lease(tmp_path):
    tail = _slot_tail(run_newworld.boot_command(
        _boot_command_args(host_exclusive=True), Path("/tmp/media.iso")))
    host_root, lock, token, evidence, binary, marker = _isolated_slot_fixture(
        tmp_path, producer="slot-boot")
    env = dict(os.environ,
               NS_SLOTS_ROOT=str(tmp_path / "slots"),
               NS_HOST_EXCLUSIVE_ROOT=str(host_root),
               NS_HOST_EXCLUSIVE_TOKEN=token,
               NS_HOST_EXCLUSIVE_PGREP_NAME=f"i1816-{os.getpid()}-never",
               NS_HOST_EXCLUSIVE_PGREP_QEMU=f"i1816-qemu-{os.getpid()}-never")
    result = subprocess.run(
        [str(run_newworld.SHEEP.parent / "ss-slot-boot.sh"), "--timeout", "0",
         "--binary", str(binary), *tail], text=True, capture_output=True, env=env, timeout=15)
    assert result.returncode == 0, result.stderr
    rundir = Path(re.search(r"RUNDIR=(\S+)", result.stdout).group(1))
    assert _slot_record(rundir / "launch")["host_exclusive"] == "inherited"
    assert marker.exists(), "a wrapper-owned parent must retain descendant inheritance"
    assert (lock / "token").read_text() == f"{token}\n"


@pytest.mark.parametrize("token,remove_owner,evidence,producer", [
    (None, False, True, "runner"), ("foreign-token", False, True, "runner"),
    ("parent", True, True, "runner"),
    ("parent", False, False, "runner"),
    ("parent", False, True, "slot-boot"),
])
def test_production_exclusive_tail_refuses_partial_or_foreign_parent_token(
        tmp_path, token, remove_owner, evidence, producer):
    tail = _slot_tail(run_newworld.boot_command(
        _boot_command_args(host_exclusive=True), Path("/tmp/media.iso")))
    result, lock, parent_token, marker = _run_slot_tail(
        tmp_path, tail, token=token, evidence=evidence, producer=producer,
        remove_owner=remove_owner)
    assert result.returncode == 2
    assert not marker.exists(), "untrusted parent binding must not launch the stub"
    assert (lock / "token").read_text() == f"{parent_token}\n"


def test_scenario_preflight_pins_binary_override(tmp_path, monkeypatch):
    prefs = tmp_path / "prefs"
    binary = tmp_path / "SheepShaver"
    media = tmp_path / "media.iso"
    prefs.write_text("machine newworld\n")
    binary.write_bytes(b"binary")
    media.write_bytes(b"media")
    seen = {}

    def fake_run(command, **kwargs):
        seen["command"] = command
        return type("Result", (), {
            "returncode": 0,
            "stdout": (f"prefs={prefs}\n"
                       f"binary={binary}\n"
                       "profile=newworld-e2e\n"
                       "assets=rom-newworld trampoline-elf iso-921\n"
                       "env=NS_TEST_GATE=1\n"),
        })()

    monkeypatch.setattr(run_newworld.subprocess, "run", fake_run)
    monkeypatch.setattr(run_newworld, "resolve_asset", lambda name: None)
    monkeypatch.setattr(run_newworld.newworld, "scenario_identity",
                        lambda *args, **kwargs: {"key": "scenario"})
    scenario, resolved_binary, _ = run_newworld.scenario_and_binary_for(
        "newworld-e2e", media, ["NS_TEST_GATE=1"], binary)
    assert seen["command"][-2:] == ["--binary", str(binary.resolve())]
    assert scenario == {"key": "scenario"}
    assert resolved_binary == binary.resolve()


def test_explicit_overlays_are_non_qualifying_baseline_deviations():
    assert run_newworld.baseline_qualification([]) == {
        "baseline_qualification": "qualified", "baseline_deviations": {},
    }
    assert run_newworld.baseline_qualification(["NS_TEST_GATE=1"]) == {
        "baseline_qualification": "non_qualifying",
        "baseline_deviations": {"explicit_env_overlays": ["NS_TEST_GATE=1"]},
    }


def test_measured_runs_pin_the_hybrid_vm_policy_and_functional_runs_do_not():
    """#3451: timing/A-B/observer runs pin NS_M18_GUEST_VM_OFF=1; functional runs follow the
    default; a declared VM arm or explicit overlay is never overridden."""
    from types import SimpleNamespace

    def args(**kw):
        base = dict(ab_env=None, ab_pref=None, observer_campaign=False, aa_calibration=False,
                    host_exclusive=False, arm_label=None, measurement_kind=None, env=[])
        base.update(kw)
        return SimpleNamespace(**base)

    functional = args()
    run_newworld.pin_measured_vm(functional)
    assert functional.env == []
    for measured in (args(ab_env="NS_JIT_PROFILE"), args(host_exclusive=True),
                     args(measurement_kind="timing"), args(observer_campaign=True)):
        run_newworld.pin_measured_vm(measured)
        assert measured.env == ["NS_M18_GUEST_VM_OFF=1"]
    declared = args(ab_env="NS_M18_GUEST_VM_OFF")
    run_newworld.pin_measured_vm(declared)
    assert declared.env == []
    explicit = args(host_exclusive=True, env=["NS_M18_GUEST_VM_OFF=0"])
    run_newworld.pin_measured_vm(explicit)
    assert explicit.env == ["NS_M18_GUEST_VM_OFF=0"]
    # The pin reproduces the pre-#3451 default, so it does not disqualify a baseline.
    assert run_newworld.baseline_qualification(["NS_M18_GUEST_VM_OFF=1"])[
        "baseline_qualification"] == "qualified"
    assert run_newworld.baseline_qualification(["NS_M18_GUEST_VM_OFF=0"])[
        "baseline_qualification"] == "non_qualifying"
