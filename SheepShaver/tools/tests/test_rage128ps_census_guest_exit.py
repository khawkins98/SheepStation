#!/usr/bin/env python3
"""#1881: ss-rage128ps-game-census.py records a verdict when its guest exits first.

The census drives a real slot run through the shared ``SlotRunner``.  Before
#1881 its ``main()`` had ``try``/``finally`` and no ``except``: a live action
(``request_shutdown``/``_emulator_pid``) on a guest that had already exited
raised ``LifecycleLeaseExited``, and any gate failure raised its own error, so
the run ended in a Python traceback with no verdict (the #1876 class, outside
``SheepShaver/e2e/``).

These tests drive the REAL ``SlotRunner`` and lease guard against a controlled
process table and lease file, in the style of the #1877 ``owned_slot`` fixture
in ``SheepShaver/e2e/tests/test_newworld_benchmark.py``.  Only process
discovery, the relay ``Popen`` and the guest-facing I/O (VNC, readiness) are
faked; identity checks are the production code.

#1890 adds the ownership half: identity loss raised inside an inner handler
must reach the verdict path (``FATAL-HARNESS``), never be relabelled as a gate
or telemetry failure; the census's own VNC/RPC clients re-prove the lease on
every call and send nothing to a successor; and the private games clone is
removed only once our wrapper and emulator are proved gone.

Deliberate limits: this proves the census's failure classification and wiring,
not any guest behaviour, and not the settle bound itself (#1877 owns that).
"""

from __future__ import annotations

import contextlib
import importlib.util
import io
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock


HERE = Path(__file__).resolve().parents[1]
CENSUS_PATH = HERE / "diagnostics/ss-rage128ps-game-census.py"


def _load_census():
    spec = importlib.util.spec_from_file_location("rage128ps_game_census_1881", CENSUS_PATH)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)  # inserts SheepShaver/e2e on sys.path
    return module


census = _load_census()
import run_newworld as lifecycle  # noqa: E402  (path set by the census import)
import run_newworld_benchmark as benchmark  # noqa: E402


class _Relay:
    """The `sheep boot` relay: fails the test on any wait nobody planned."""

    pid = 101

    def __init__(self):
        self.stdout = iter([])
        self.code = None
        self.on_wait = None
        self.on_terminate = None
        self.terminated = False

    def poll(self):
        return self.code

    def wait(self, timeout=None):
        if self.terminated:
            return self.code
        if self.on_wait is None:
            raise AssertionError(f"unexpected relay wait (timeout={timeout})")
        return self.on_wait(timeout)

    def terminate(self):
        # SlotRunner.terminate() re-proves the live lease before calling this;
        # tests that lose identity assert it was never reached.
        self.terminated = True
        self.code = -15
        if self.on_terminate is not None:
            self.on_terminate()

    def kill(self):
        raise AssertionError("relay ignored terminate")


class OwnedSlotCase(unittest.TestCase):
    """A slot-3 run whose lease, process table and relay the test controls."""

    def setUp(self):
        # Resolved: main() prints resolved artifact paths (/var -> /private/var).
        self.tmp = Path(tempfile.mkdtemp(prefix="census-1881-")).resolve()
        self.addCleanup(shutil.rmtree, self.tmp, True)
        self.run_dir = self.tmp / "slots" / "slot3" / "runs" / "owned"
        self.run_dir.mkdir(parents=True)
        self.lease = self.run_dir.parents[1] / "lease"
        (self.run_dir / "boot.log").write_text("owned log\n")
        (self.run_dir / "prefs").write_text("vncport 5903\n")
        (self.run_dir / "launch").write_text("binary=owned\n")
        self.relay = _Relay()
        self.processes = {
            101: {"ppid": 1, "command": "sheep"},
            102: {"ppid": 101, "command": "slot-wrapper"},
            103: {"ppid": 102, "command": str(benchmark.EMULATOR)},
        }
        # The real relay forwards TERM; its wrapper then tears the emulator
        # down and exits before the relay does (sheep's run_child).
        self.relay.on_terminate = lambda: [self.processes.pop(pid, None)
                                           for pid in (101, 102, 103)]
        self.fields = None
        self.foreign_label = None   # set to make the only lease someone else's
        self.kills = []
        patches = [
            mock.patch.dict(os.environ, {"NS_SLOTS_ROOT": str(self.tmp / "slots")}),
            mock.patch.object(benchmark.time, "time", lambda: 100),
            mock.patch.object(benchmark.subprocess, "Popen", self._popen),
            mock.patch.object(lifecycle, "_host_processes", lambda: self.processes),
            mock.patch.object(lifecycle.HostExclusiveLease, "_pid_alive",
                              lambda pid: pid in self.processes),
            mock.patch.object(benchmark.os, "kill", lambda *args: self.kills.append(args)),
        ]
        for patch in patches:
            patch.start()
            self.addCleanup(patch.stop)
        # Restored by the patch.dict above; unset so no optional arm engages.
        for name in ("NS_M18_RAGE128PS_FRAME_LIFECYCLE", "NS_JIT_PROFILE", "NS_SLOT_BINARY"):
            os.environ.pop(name, None)

    # -- lease + process table -------------------------------------------------
    def _popen(self, command, **_kwargs):
        # The census builds SlotRunner itself, so the lease names its label here.
        label = self.foreign_label or command[command.index("--label") + 1]
        self.fields = dict(wrapper_pid="102", emu_pid="103", start="100",
                           rundir=str(self.run_dir), label=label,
                           binary=str(benchmark.EMULATOR))
        self.publish()
        return self.relay

    def publish(self):
        self.lease.write_text("".join(f"{k}={v}\n" for k, v in self.fields.items()))

    def started_runner(self):
        runner = benchmark.SlotRunner(self.tmp / "media", self.tmp / "ui", 3)
        runner.start()
        return runner

    def rollover(self):
        """A successor generation takes our slot's lease."""
        self.fields["start"] = "101"
        self.publish()

    def guest_exits(self):
        """Only the emulator is gone: the #1876 half-live teardown window."""
        self.processes.pop(103)

    def wrapper_finishes(self, runner, *, code=70, timed_out=0):
        """What ss-slot-boot.sh leaves behind when its teardown ends."""
        def finish(_timeout):
            self.processes.pop(102, None)
            self.processes.pop(101, None)
            note = f"{code} (timed out)" if timed_out else str(code)
            self.lease.write_text(self.lease.read_text() + f"exit_status={note}\nend=200\n")
            run = self.fields["rundir"]
            runner._lines.append(
                f"SLOT=3 RUNDIR={run} EXIT={code} TIMED_OUT={timed_out} "
                f"LOG={run}/boot.log DIAG={run}/jit_diag.log\n")
            self.relay.code = code
            return code
        return finish


class RecordRunFailureTest(OwnedSlotCase):
    """The classification helper, fed exceptions produced by the real guard."""

    def artifacts(self):
        path = self.tmp / "artifacts"
        path.mkdir(exist_ok=True)
        return path

    def test_action_on_exited_guest_is_fail_with_slot_exit(self):
        runner = self.started_runner()
        self.guest_exits()
        waits = []
        finish = self.wrapper_finishes(runner, code=70)
        self.relay.on_wait = lambda timeout: (waits.append(timeout), finish(timeout))[1]
        # The census's own end-of-run action on a guest that already exited.
        with self.assertRaises(lifecycle.LifecycleLeaseExited) as caught:
            runner.request_shutdown()
        self.assertEqual(self.kills, [], "signalled an exited run")
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            code, failure = census.record_run_failure(runner, caught.exception, self.artifacts())
        self.assertEqual(code, 1)
        self.assertEqual(failure["verdict"], "FAIL")
        self.assertEqual(failure["slot_outcome"]["exit"], 70)
        self.assertFalse(failure["slot_outcome"]["timed_out"])
        self.assertEqual(waits, [runner.settle_timeout])
        text = out.getvalue()
        self.assertIn("RAGE128PS_RUN_VERDICT verdict=FAIL slot_exit=70 slot_timed_out=0 ", text)
        self.assertIn("error_type=LifecycleLeaseExited", text)
        self.assertIn(f"EXIT=70", text)
        self.assertNotIn("Traceback", text)
        # The traceback is retained as evidence, not printed.
        retained = (self.artifacts() / census.RUN_EXCEPTION_FILE).read_text()
        self.assertIn("LifecycleLeaseExited", retained)

    def test_timed_out_slot_outcome_is_reported(self):
        runner = self.started_runner()
        self.guest_exits()
        self.relay.on_wait = self.wrapper_finishes(runner, code=124, timed_out=1)
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            code, failure = census.record_run_failure(
                runner, RuntimeError("Ps Finder did not emit the settled positive control"),
                self.artifacts())
        self.assertEqual(code, 1)
        self.assertEqual(failure["verdict"], "FAIL")
        self.assertIn("slot_exit=124 slot_timed_out=1", out.getvalue())

    def test_wrapper_that_never_settles_is_fatal_harness(self):
        runner = self.started_runner()
        self.guest_exits()

        def never(timeout):
            raise subprocess.TimeoutExpired("sheep", timeout)
        self.relay.on_wait = never
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            code, failure = census.record_run_failure(
                runner, RuntimeError("gate failed"), self.artifacts())
        self.assertEqual(code, 4)
        self.assertEqual(failure["verdict"], "FATAL-HARNESS")
        self.assertNotIn("slot_outcome", failure)
        self.assertIn("did not exit within", failure["reason"])
        self.assertIn("RAGE128PS_RUN_VERDICT verdict=FATAL-HARNESS ", out.getvalue())

    def test_live_rollover_is_fatal_harness_without_reading_or_waiting(self):
        runner = self.started_runner()
        self.fields["start"] = "101"   # a successor generation in our slot
        self.publish()
        with self.assertRaises(lifecycle.LifecycleLeaseError) as caught:
            runner.request_shutdown()
        self.assertNotIsInstance(caught.exception, lifecycle.LifecycleLeaseExited)
        opened = []
        real_read_text = Path.read_text

        def spy(path, *args, **kwargs):
            opened.append(path)
            return real_read_text(path, *args, **kwargs)
        out = io.StringIO()
        # The relay fixture fails the test if this waits; the spy proves the
        # refusal is decided without opening the run's evidence.
        with mock.patch.object(Path, "read_text", spy), contextlib.redirect_stdout(out):
            code, failure = census.record_run_failure(
                runner, caught.exception, self.artifacts())
        self.assertEqual(code, 4)
        self.assertEqual(failure["verdict"], "FATAL-HARNESS")
        self.assertIn("rolled over", failure["reason"])
        self.assertEqual([p for p in opened if self.run_dir in (p, *p.parents)], [])
        self.assertEqual(self.kills, [])
        self.assertIn("EXIT=UNMEASURED", out.getvalue())

    def test_gate_failure_with_live_guest_is_fail_and_outcome_unmeasured(self):
        runner = self.started_runner()
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            code, failure = census.record_run_failure(
                runner, RuntimeError("Finder did not close its persisted windows"),
                self.artifacts())
        self.assertEqual(code, 1)
        self.assertEqual(failure["verdict"], "FAIL")
        self.assertNotIn("slot_outcome", failure)  # never inferred
        self.assertIn("slot_exit=UNMEASURED slot_timed_out=UNMEASURED", out.getvalue())

    def test_unbound_lease_at_start_is_fatal_harness_not_fail(self):
        # The only lease names another run's label, so start() never binds.
        # With no guard, report_log would read wrapper stdout and "succeed";
        # the refusal itself must decide the verdict, not that fallback.
        self.foreign_label = "someone-else"
        self.relay.code = 1   # one discovery pass, no 25 s wait
        runner = benchmark.SlotRunner(self.tmp / "media", self.tmp / "ui", 3)
        with self.assertRaises(lifecycle.LifecycleLeaseError) as caught:
            runner.start()
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            code, failure = census.record_run_failure(
                runner, caught.exception, self.artifacts())
        self.assertEqual(code, 4)
        self.assertEqual(failure["verdict"], "FATAL-HARNESS")
        self.assertTrue(failure["reason"].startswith("lifecycle lease refusal: "))


class _FakeVnc:
    instances = []

    def __init__(self, **_kwargs):
        self.captures = []
        _FakeVnc.instances.append(self)

    def capture(self, path):
        self.captures.append(path)

    def close(self):
        pass


class CensusMainCase(OwnedSlotCase):
    """census.main() end to end, with only setup media and guest I/O faked."""

    def setUp(self):
        super().setUp()
        _FakeVnc.instances = []
        disk = self.tmp / "games.dsk"
        ndrv = self.tmp / "ps.ndrv"
        optical = self.tmp / "deus-ex.iso"
        for path in (disk, ndrv, optical):
            path.write_bytes(b"x")
        self.artifact_dir = self.tmp / "artifacts"
        work = self.tmp / "work"
        work.mkdir()
        assets = census.rage128ps_assets

        def clone(argv, check):
            Path(argv[-1]).write_bytes(Path(argv[-2]).read_bytes())
            return subprocess.CompletedProcess(argv, 0)
        patches = [
            mock.patch.object(sys, "argv", [
                "ss-rage128ps-game-census.py", "deus-ex", "--slot", "3",
                "--disk", str(disk), "--ndrv", str(ndrv),
                "--artifact-dir", str(self.artifact_dir)]),
            mock.patch.object(assets, "ensure_ndrv", lambda path, _disk: path),
            mock.patch.object(assets, "resolved_optical", lambda _game: optical),
            mock.patch.object(census.tempfile, "mkdtemp", lambda prefix: str(work)),
            mock.patch.object(census.subprocess, "run", clone),
            mock.patch.object(census, "seed_deus_ex_rave", lambda *_args: None),
            mock.patch.object(census, "wait_for_port", lambda *_a, **_k: True),
            mock.patch.object(census, "Vnc", _FakeVnc),
            mock.patch.object(census.drive, "reactor_shutdown", lambda: None),
            # atexit cleanup of the run root would outlive the test's tmp dir.
            mock.patch.dict(os.environ, {"NS_E2E_CONSOLE_TRANSPORT": "vnc"}),
            mock.patch("atexit.register", lambda *_a, **_k: None),
        ]
        for patch in patches:
            patch.start()
            self.addCleanup(patch.stop)

    def readiness(self, behaviour):
        def fake(runner, timeout, **_kwargs):
            self.runner = runner
            return behaviour(runner)
        return mock.patch.object(census.drive, "_await_ready", fake)

    def run_main(self):
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            code = census.main()
        return code, out.getvalue()


class CensusMainTest(CensusMainCase):
    def test_guest_exit_first_records_fail_with_slot_exit(self):
        def guest_exits_during_readiness(runner):
            self.guest_exits()
            self.relay.on_wait = self.wrapper_finishes(runner, code=70)
            runner.log_text()   # the real read settles through the teardown
            return False
        with self.readiness(guest_exits_during_readiness):
            # origin/main: RuntimeError("Ps Finder did not emit ...") escapes main().
            code, text = self.run_main()
        self.assertEqual(code, 1)
        self.assertIn("RAGE128PS_RUN_VERDICT verdict=FAIL slot_exit=70 slot_timed_out=0 ", text)
        self.assertIn("Ps Finder did not emit the settled positive control", text)
        self.assertIn(f"ARTIFACTS={self.artifact_dir} EXIT=70", text)
        self.assertTrue((self.artifact_dir / census.RUN_EXCEPTION_FILE).is_file())
        # Our run has exited; anything answering on its VNC port now is not ours.
        self.assertEqual(_FakeVnc.instances[0].captures, [])
        self.assertIn("RAGE128PS_FINAL_SCREEN skipped", text)
        self.assertEqual(self.kills, [])

    def test_lease_refusal_is_fatal_harness_not_traceback(self):
        def successor_rolls_over(runner):
            self.fields["start"] = "101"
            self.publish()
            runner.log_text()   # the real guard refuses (rolled over)
            raise AssertionError("unreachable: the guard must refuse")
        with self.readiness(successor_rolls_over):
            # origin/main: LifecycleLeaseError escapes main() as a traceback.
            code, text = self.run_main()
        self.assertEqual(code, 4)
        self.assertIn("RAGE128PS_RUN_VERDICT verdict=FATAL-HARNESS ", text)
        self.assertIn("rolled over", text)
        self.assertIn("EXIT=UNMEASURED", text)
        self.assertEqual(_FakeVnc.instances[0].captures, [])
        self.assertEqual(self.kills, [])
        self.assertFalse(self.relay.terminated, "signalled a relay whose lease was lost")

    def test_gate_failure_on_live_guest_keeps_final_screen(self):
        def not_ready(runner):
            return False
        with self.readiness(not_ready):
            code, text = self.run_main()
        self.assertEqual(code, 1)
        self.assertIn("RAGE128PS_RUN_VERDICT verdict=FAIL slot_exit=UNMEASURED ", text)
        # Unchanged failure evidence: the live guest's final frame is still taken.
        self.assertEqual(len(_FakeVnc.instances[0].captures), 1)
        self.assertIn("RAGE128PS_FINAL_SCREEN file=99-final-state.png", text)


# -- #1890: the census never acts on or scores a run it cannot prove it owns ----

class _GuestClient:
    """A guest-facing VNC or RPC fake that records every call reaching it.

    Wrapped by the REAL ``runner.guarded_client``; a call recorded here is a
    call that was actually sent to whatever guest owns the slot.
    """

    joined_capture_enabled = False

    def __init__(self, *, fail_with: BaseException | None = None, reply: str = "{}"):
        self.calls = []
        self.closed = False
        self.fail_with = fail_with
        self.reply = reply
        self.shade = 0

    def capture(self, path):
        self.calls.append(("capture", path))
        if self.fail_with is not None:
            raise self.fail_with
        # A distinct frame per capture, so crop-change gates see a change.
        self.shade = (self.shade + 40) % 256
        census.Image.new("RGB", (640, 480), (self.shade, 0, 0)).save(path)

    def invoke_get_string(self, method):
        self.calls.append(("invoke_get_string", method))
        if self.fail_with is not None:
            raise self.fail_with
        return self.reply

    def close(self):
        self.closed = True

    def __getattr__(self, name):
        if name.startswith("__"):
            raise AttributeError(name)

        def call(*args, **_kwargs):
            self.calls.append((name, args))
        return call


class LeaseCase(OwnedSlotCase):
    def artifacts(self):
        path = self.tmp / "artifacts"
        path.mkdir(exist_ok=True)
        return path

    def assert_identity_loss_is_fatal_harness(self, runner, exc):
        """What main() does with the refusal once a handler lets it through."""
        self.assertIsInstance(exc, lifecycle.LifecycleLeaseError)
        self.assertNotIsInstance(exc, lifecycle.LifecycleLeaseExited)
        with contextlib.redirect_stdout(io.StringIO()) as out:
            # The relay fixture fails the test if classification waits.
            code, failure = census.record_run_failure(runner, exc, self.artifacts())
        self.assertEqual(code, 4)
        self.assertEqual(failure["verdict"], "FATAL-HARNESS")
        self.assertIn("rolled over", failure["reason"])
        self.assertIn("RAGE128PS_RUN_VERDICT verdict=FATAL-HARNESS ", out.getvalue())

    def assert_guest_exit_is_fail(self, runner, exc):
        self.assertIsInstance(exc, lifecycle.LifecycleLeaseExited)
        with contextlib.redirect_stdout(io.StringIO()) as out:
            code, failure = census.record_run_failure(runner, exc, self.artifacts())
        self.assertEqual(code, 1)
        self.assertEqual(failure["verdict"], "FAIL")
        self.assertEqual(failure["slot_outcome"]["exit"], 70)
        self.assertIn("verdict=FAIL slot_exit=70 slot_timed_out=0 ", out.getvalue())

    def guest_exits_and_wrapper_finishes(self, runner):
        self.guest_exits()
        self.relay.on_wait = self.wrapper_finishes(runner, code=70)


class InnerHandlerLeaseTest(LeaseCase):
    """Gap 1: every census handler that can see a refusal lets it through."""

    def setUp(self):
        super().setUp()
        sleep = mock.patch.object(census.time, "sleep", lambda _s: None)
        sleep.start()
        self.addCleanup(sleep.stop)

    # capture_burst_frame: `except Exception` best-effort telemetry.
    def test_burst_frame_does_not_swallow_identity_loss(self):
        runner = self.started_runner()
        client = _GuestClient()
        vnc = runner.guarded_client(client)
        self.rollover()
        with contextlib.redirect_stdout(io.StringIO()) as out, \
                self.assertRaises(lifecycle.LifecycleLeaseError) as caught:
            census.capture_burst_frame(vnc, self.tmp / "burst.png", 1, 0.0)
        self.assertEqual(client.calls, [], "a capture reached the successor")
        self.assertNotIn("RAGE128PS_GAME_FRAME", out.getvalue())
        self.assert_identity_loss_is_fatal_harness(runner, caught.exception)

    def test_burst_frame_still_tolerates_an_ordinary_capture_failure(self):
        # Negative control: the best-effort contract is unchanged for a live run.
        runner = self.started_runner()
        client = _GuestClient(fail_with=RuntimeError("rfb timeout"))
        with contextlib.redirect_stdout(io.StringIO()) as out:
            receipt = census.capture_burst_frame(
                runner.guarded_client(client), self.tmp / "burst.png", 1, 0.0)
        self.assertIsNone(receipt)
        self.assertIn("error=RuntimeError:rfb timeout", out.getvalue())

    # quit_deus_ex_from_menu: `except Exception` around the optional SFX arm.
    def test_sfx_arm_does_not_swallow_identity_loss(self):
        runner = self.started_runner()
        vnc_client, rpc_client = _GuestClient(), _GuestClient()
        final = self.tmp / "03-deus-ex-final.png"
        census.Image.new("RGB", (640, 480)).save(final)

        def modal_then_successor(_path):
            self.rollover()   # after the last guarded VNC call returned
            return True
        with mock.patch.object(census, "deus_ex_exit_control_present", lambda _p: True), \
                mock.patch.object(census, "deus_ex_modal_bracket_present",
                                  modal_then_successor), \
                contextlib.redirect_stdout(io.StringIO()) as out, \
                self.assertRaises(lifecycle.LifecycleLeaseError) as caught:
            census.quit_deus_ex_from_menu(
                runner, runner.guarded_client(vnc_client), final,
                runner.guarded_client(rpc_client))
        self.assertEqual(rpc_client.calls, [], "an RPC reached the successor")
        self.assertNotIn("arm unavailable", out.getvalue())
        # The affirmative Enter that follows the arm was never sent.
        self.assertNotIn(("key_down", ("enter",)), vnc_client.calls)
        self.assertEqual(vnc_client.calls[-1][0], "capture")
        self.assert_identity_loss_is_fatal_harness(runner, caught.exception)

    # main()'s viewport retry: `except RuntimeError`.
    def test_viewport_retry_does_not_swallow_identity_loss(self):
        runner = self.started_runner()
        client = _GuestClient()
        artifacts = self.artifacts()
        gate = artifacts / "03-deus-ex-viewport-gate.png"
        gate.write_bytes(b"attempt-1 evidence")
        quits = []
        self.rollover()
        with mock.patch.object(census.drive, "quit_app", lambda *a: quits.append(a)), \
                self.assertRaises(lifecycle.LifecycleLeaseError) as caught:
            census.await_deus_ex_viewport_or_retry(
                runner, runner.guarded_client(client), self.tmp / "ui", artifacts,
                app="Deus Ex", folder="Deus Ex", timeout_scale=1.0,
                launch_stage=lambda _name: None)
        self.assertEqual(client.calls, [])
        self.assertEqual(quits, [])
        # The retry path was not entered: no evidence was relabelled.
        self.assertTrue(gate.is_file())
        self.assertFalse((artifacts / "03-deus-ex-viewport-attempt-1-failed.png").exists())
        self.assert_identity_loss_is_fatal_harness(runner, caught.exception)

    def test_viewport_retry_guest_exit_reaches_the_classifier(self):
        runner = self.started_runner()
        client = _GuestClient()
        quits = []
        self.guest_exits_and_wrapper_finishes(runner)
        with mock.patch.object(census.drive, "quit_app", lambda *a: quits.append(a)), \
                self.assertRaises(lifecycle.LifecycleLeaseExited) as caught:
            census.await_deus_ex_viewport_or_retry(
                runner, runner.guarded_client(client), self.tmp / "ui", self.artifacts(),
                app="Deus Ex", folder="Deus Ex", timeout_scale=1.0,
                launch_stage=lambda _name: None)
        # Without the re-raise the settled log read succeeds and Cmd-Q is sent.
        self.assertEqual(quits, [])
        self.assertEqual(client.calls, [])
        self.assert_guest_exit_is_fail(runner, caught.exception)

    # main()'s failed-quit forensic freeze: `except Exception`.
    def test_sfx_postmortem_does_not_swallow_identity_loss(self):
        runner = self.started_runner()
        client = _GuestClient()
        self.rollover()
        with contextlib.redirect_stdout(io.StringIO()) as out, \
                self.assertRaises(lifecycle.LifecycleLeaseError) as caught:
            census.freeze_deus_ex_sfx_postmortem(
                runner.guarded_client(client), self.artifacts())
        self.assertEqual(client.calls, [])
        self.assertNotIn("unavailable", out.getvalue())
        self.assert_identity_loss_is_fatal_harness(runner, caught.exception)

    def test_sfx_postmortem_still_tolerates_an_unarmed_capsule(self):
        runner = self.started_runner()
        client = _GuestClient(fail_with=census.RpcError("expected ACK, got -3004"))
        with contextlib.redirect_stdout(io.StringIO()) as out:
            census.freeze_deus_ex_sfx_postmortem(
                runner.guarded_client(client), self.artifacts())
        self.assertIn("RAGE128PS_DEUS_EX_SFX_CAPSULE unavailable: expected ACK",
                      out.getvalue())

    # main()'s relaunch leg: `except RuntimeError`.  Reachable on origin/main
    # too: drive._await_since/_nlines are owned log reads, which refuse.
    def test_relaunch_does_not_swallow_identity_loss(self):
        runner = self.started_runner()
        client = _GuestClient()
        self.rollover()
        with contextlib.redirect_stdout(io.StringIO()) as out, \
                self.assertRaises(lifecycle.LifecycleLeaseError) as caught:
            census.relaunch_game(
                runner, runner.guarded_client(client), self.tmp / "ui",
                self.artifacts(), app="Deus Ex", folder="Deus Ex",
                game="deus-ex", timeout_scale=1.0)
        self.assertNotIn("RAGE128PS_RELAUNCH", out.getvalue())
        self.assertEqual(client.calls, [])
        self.assert_identity_loss_is_fatal_harness(runner, caught.exception)

    def test_relaunch_guest_exit_reaches_the_classifier(self):
        runner = self.started_runner()
        client = _GuestClient()
        self.guest_exits_and_wrapper_finishes(runner)
        with mock.patch.object(census, "await_finder_window_identity",
                               lambda *_a, **_k: None), \
                contextlib.redirect_stdout(io.StringIO()) as out, \
                self.assertRaises(lifecycle.LifecycleLeaseExited) as caught:
            census.relaunch_game(
                runner, runner.guarded_client(client), self.tmp / "ui",
                self.artifacts(), app="Deus Ex", folder="Deus Ex",
                game="deus-ex", timeout_scale=1.0)
        # The typed app name is the first guest-visible call; it refused.
        self.assertEqual(client.calls, [])
        self.assertNotIn("gate failed", out.getvalue())
        self.assert_guest_exit_is_fail(runner, caught.exception)

    def test_relaunch_gate_failure_is_still_recorded(self):
        # Negative control: an ordinary gate failure keeps its old output.
        runner = self.started_runner()
        client = _GuestClient()

        def not_opened(*_a, **_k):
            raise RuntimeError("Finder did not open 'Deus Ex'")
        with mock.patch.object(census, "open_selected", not_opened), \
                contextlib.redirect_stdout(io.StringIO()) as out:
            ok = census.relaunch_game(
                runner, runner.guarded_client(client), self.tmp / "ui",
                self.artifacts(), app="Deus Ex", folder="Deus Ex",
                game="deus-ex", timeout_scale=1.0)
        self.assertFalse(ok)
        self.assertIn("RAGE128PS_RELAUNCH gate failed: Finder did not open", out.getvalue())
        self.assertIn("RAGE128PS_RELAUNCH requested=1 ok=0", out.getvalue())
        self.assertEqual([call[0] for call in client.calls], ["capture"])


class GuardedClientTest(LeaseCase):
    """Gap 2: the census's own VNC and RPC clients re-prove the lease per call."""

    STATS = " ".join(f"{name}=1" for name in census.IO_COUNTER_NAMES)

    def connect_patch(self, client, connects):
        def connect(endpoint):
            connects.append(endpoint)
            return client
        return mock.patch.object(census.RpcClient, "connect", connect)

    def test_rpc_sampler_after_rollover_refuses_and_sends_nothing(self):
        runner = self.started_runner()
        client, connects = _GuestClient(reply=self.STATS), []
        with self.connect_patch(client, connects):
            sampler = census.Rage128PsIoSampler(self.tmp / "rpc.sock", runner)
        with contextlib.redirect_stdout(io.StringIO()):
            sampler.sample("finder")   # live control: one call reaches the guest
        self.assertEqual(len(client.calls), 1)
        self.rollover()
        with self.assertRaises(lifecycle.LifecycleLeaseError):
            sampler.sample("pre-game-viewport")
        self.assertEqual(len(client.calls), 1, "an RPC reached the successor")

    def test_rpc_sampler_never_connects_to_a_successor(self):
        runner = self.started_runner()
        client, connects = _GuestClient(reply=self.STATS), []
        self.rollover()
        with self.connect_patch(client, connects), \
                self.assertRaises(lifecycle.LifecycleLeaseError):
            census.Rage128PsIoSampler(self.tmp / "rpc.sock", runner)
        self.assertEqual(connects, [])

    def test_closing_clients_after_guest_exit_stays_safe(self):
        runner = self.started_runner()
        rpc_client, connects = _GuestClient(reply=self.STATS), []
        with self.connect_patch(rpc_client, connects):
            sampler = census.Rage128PsIoSampler(self.tmp / "rpc.sock", runner)
        vnc_client = _GuestClient()
        vnc = runner.guarded_client(vnc_client)
        self.guest_exits()
        with self.assertRaises(lifecycle.LifecycleLeaseExited):
            vnc.capture(str(self.tmp / "late.png"))
        sampler.close()
        vnc.close()
        self.assertTrue(rpc_client.closed)
        self.assertTrue(vnc_client.closed)
        self.assertEqual(vnc_client.calls, [])


class OwnedMediaReleaseTest(LeaseCase):
    """Gap 3: the private clone is removed only once our run is proved gone."""

    def test_relay_still_running_keeps_the_clone(self):
        runner = self.started_runner()
        self.assertEqual(census.owned_media_released(runner),
                         (False, "relay-still-running"))

    def test_relay_killed_with_pinned_emulator_alive_keeps_the_clone(self):
        # terminate()'s SIGKILL fallback: the relay is gone, its orphaned
        # wrapper may still be tearing down an emulator on the clone.
        runner = self.started_runner()
        self.relay.code = -9
        self.processes.pop(101)
        self.processes.pop(102)
        self.assertEqual(census.owned_media_released(runner),
                         (False, "pinned-emulator=103-present"))

    def test_proven_exit_removes_even_after_rollover(self):
        runner = self.started_runner()
        self.relay.code = 0
        for pid in (101, 102, 103):
            self.processes.pop(pid)
        self.rollover()   # a successor later took the slot; our PIDs are gone
        self.assertEqual(census.owned_media_released(runner), (True, "pinned-run-exited"))

    def test_zombie_emulator_counts_as_exited(self):
        runner = self.started_runner()
        self.relay.code = 0
        self.processes.pop(102)
        self.processes[103] = {"ppid": 1, "command": "<defunct>", "stat": "Z"}
        self.assertEqual(census.owned_media_released(runner)[0], True)

    def test_unbound_lease_needs_the_relays_own_exit(self):
        runner = benchmark.SlotRunner(self.tmp / "media", self.tmp / "ui", 3)
        runner.proc = self.relay
        self.relay.code = 1
        self.assertEqual(census.owned_media_released(runner),
                         (True, "relay-exited-unbound"))
        self.relay.code = -9
        self.assertEqual(census.owned_media_released(runner),
                         (False, "relay-signalled-9-lease-unbound"))

    def test_never_started_relay_removes(self):
        runner = benchmark.SlotRunner(self.tmp / "media", self.tmp / "ui", 3)
        self.assertEqual(census.owned_media_released(runner), (True, "no-relay-started"))

    def test_unreadable_process_table_keeps_the_clone(self):
        runner = self.started_runner()
        self.relay.code = 0

        def broken():
            raise OSError("ps failed")
        with mock.patch.object(lifecycle, "_host_processes", broken):
            self.assertEqual(census.owned_media_released(runner),
                             (False, "process-table-unreadable-OSError"))


class CensusMainLeaseTest(CensusMainCase):
    """Gaps 2 and 3 through census.main()."""

    def setUp(self):
        super().setUp()
        self.work = self.tmp / "work"
        self.unregistered = []
        patches = [
            mock.patch("atexit.unregister", lambda func: self.unregistered.append(func)),
            mock.patch.object(census.time, "sleep", lambda _s: None),
        ]
        for patch in patches:
            patch.start()
            self.addCleanup(patch.stop)

    def test_vnc_is_never_opened_to_a_successor(self):
        def successor_before_connect(*_a, **_k):
            self.rollover()
            return True
        with mock.patch.object(census, "wait_for_port", successor_before_connect), \
                self.readiness(lambda _runner: self.fail("readiness ran")):
            code, text = self.run_main()
        self.assertEqual(code, 4)
        self.assertIn("RAGE128PS_RUN_VERDICT verdict=FATAL-HARNESS ", text)
        self.assertEqual(_FakeVnc.instances, [], "connected to the successor's VNC")

    def test_vnc_call_after_rollover_refuses_and_sends_nothing(self):
        def ready_then_successor(_runner):
            self.rollover()
            return True
        with self.readiness(ready_then_successor):
            code, text = self.run_main()
        self.assertEqual(code, 4)
        self.assertIn("RAGE128PS_RUN_VERDICT verdict=FATAL-HARNESS ", text)
        self.assertIn("rolled over", text)
        # The Finder control capture is the next guest call; it never went out.
        self.assertEqual(_FakeVnc.instances[0].captures, [])

    def test_unproved_run_keeps_the_clone_and_says_why(self):
        def successor_rolls_over(runner):
            self.rollover()
            runner.log_text()
        with self.readiness(successor_rolls_over):
            code, text = self.run_main()
        self.assertEqual(code, 4)
        self.assertFalse(self.relay.terminated)
        self.assertTrue((self.work / "games-clone.dsk").is_file(),
                        "deleted the clone under a relay that was never stopped")
        self.assertIn(f"RAGE128PS_WORK_RETAINED path={self.work} "
                      "reason=owned-run-not-proved-exited detail=relay-still-running", text)
        # The setup-failure atexit hook for this directory is withdrawn.
        self.assertEqual([f.args for f in self.unregistered], [(self.work,)])

    def test_proved_guest_exit_removes_the_clone(self):
        def guest_exits(runner):
            self.guest_exits()
            self.relay.on_wait = self.wrapper_finishes(runner, code=70)
            runner.log_text()
            return False
        with self.readiness(guest_exits):
            code, text = self.run_main()
        self.assertEqual(code, 1)
        self.assertFalse(self.work.exists())
        self.assertNotIn("RAGE128PS_WORK_RETAINED", text)
        self.assertEqual(self.unregistered, [])

    def test_terminated_live_run_removes_the_clone(self):
        with self.readiness(lambda _runner: False):
            code, text = self.run_main()
        self.assertEqual(code, 1)
        self.assertTrue(self.relay.terminated)
        self.assertFalse(self.work.exists())
        self.assertNotIn("RAGE128PS_WORK_RETAINED", text)


class CensusDispatchTest(unittest.TestCase):
    """Drive the production APP parser, timeouts and WindowPtr checks offline."""

    def setUp(self):
        self.now = 0.0
        self.delays = []
        self.rows = []
        self.runner = mock.Mock(log_text=lambda: "\n".join(self.rows))
        self.console = mock.Mock()
        self.window("Sacrifice", 0x1234)
        for obj, attr, value in (
                (census.time, "monotonic", lambda: self.now),
                (census.time, "sleep", self.advance),
                (census.uidump, "snapshot", lambda *_a, **_kw: self.snapshot)):
            patch = mock.patch.object(obj, attr, value)
            patch.start()
            self.addCleanup(patch.stop)

    def advance(self, seconds):
        self.delays.append(seconds)
        self.now += seconds

    def window(self, name, ptr):
        front = mock.Mock(title=name, _d={"ptr": f"0x{ptr:08x}"}, active=True,
                          visible=True, is_dialog=False, collapsed=False, suspect=False)
        self.snapshot = mock.Mock(modal_active=False, windows=[front], front_window=lambda: front)

    def event(self, app, name, ptr):
        self.rows.append(f"[APP] frontApp='{app}' modal=0 win=0x{ptr:x} title='{name}' ticks=42")

    def launch(self):
        return census.open_selected(
            self.runner, self.console, Path("ui"), "Sacrifice", expect_finder=False,
            parent_title="Sacrifice", parent_window_ptr="0x00001234", timeout_scale=3.0)

    def test_retained_parent_and_scaled_pacing(self):
        self.console.type_text.side_effect = lambda *a, **k: self.event("Sacrifice", "", 0x9876)
        self.console.key.side_effect = lambda key: self.event("Sacrifice", "", 0x5555)
        self.assertEqual(self.launch(), 1)
        self.assertEqual(self.delays, [6.0, 2.0])
        self.console.type_text.assert_called_once_with("Sacrifice", delay=0.06)
        self.console.key.assert_called_once_with("super-o")
        self.console.key_up.assert_called_once_with("meta")

    def test_optical_namesake_or_displaced_parent_during_typing_refuses_open(self):
        for title in ("Sacrifice", "E2E Games"):
            with self.subTest(title=title):
                self.window("Sacrifice", 0x1234)
                self.console.type_text.side_effect = lambda *a, **k: self.window(title, 0xABCD)
                with self.assertRaisesRegex(RuntimeError, "window identity"):
                    self.launch()
                self.console.key.assert_not_called()

    def test_interrupted_chord_releases_meta(self):
        self.console.key.side_effect = OSError("interrupted")
        with self.assertRaises(OSError):
            self.launch()
        self.console.key_up.assert_called_once_with("meta")

    def test_folder_requires_post_open_event_and_same_pointer(self):
        for when, ptr, succeeds in (("open", 0x9876, True), ("typing", 0x9876, False),
                                    ("open", 0xBBBB, False)):
            with self.subTest(when=when, ptr=ptr):
                self.window("E2E Games", 0x1234)
                def typing(*args, **kwargs):
                    if when == "typing":
                        self.event("Finder", "Sacrifice", ptr)
                def key(chord):
                    self.assertEqual(chord, "super-o")
                    if when == "open":
                        self.event("Finder", "Sacrifice", ptr)
                    self.window("Sacrifice", 0x9876)
                self.console.type_text.side_effect = typing
                self.console.key.side_effect = key
                def open_folder():
                    return census.open_selected(
                        self.runner, self.console, Path("ui"), "Sacrifice",
                        parent_title="E2E Games", parent_window_ptr="0x00001234")
                # A retry cannot contribute fresh evidence in this single-dispatch control.
                with mock.patch.object(census, "recover_finder_parent",
                                       side_effect=RuntimeError("retry")):
                    if succeeds:
                        self.assertIs(open_folder(), self.snapshot)
                    else:
                        with self.assertRaisesRegex(RuntimeError, "retry"):
                            open_folder()

    def test_viewport_retry_also_requires_fresh_front_app(self):
        self.window("Deus Ex", 0x1234)
        self.console.type_text.side_effect = lambda *a, **k: self.event("Deus Ex", "", 0x4321)
        for delivered in (False, True):
            with (self.subTest(delivered=delivered), tempfile.TemporaryDirectory() as work,
                  mock.patch.object(census.drive, "quit_app"),
                  mock.patch.object(census.drive, "_await_front_app", return_value=0.0),
                  mock.patch.object(census, "await_deus_ex_viewport",
                                    side_effect=[RuntimeError("no viewport"), None])):
                self.console.key.side_effect = (
                    (lambda key: self.event("Deus Ex", "", 0x4321)) if delivered else None)

                def retry():
                    return census.await_deus_ex_viewport_or_retry(
                        self.runner, self.console, Path("ui"), Path(work), app="Deus Ex",
                        folder="Deus Ex", timeout_scale=1.0, launch_stage=mock.Mock(),
                        parent_window_ptr="0x00001234")

                if delivered:
                    self.assertIsInstance(retry(), float)
                else:
                    with self.assertRaisesRegex(RuntimeError, "retry did not become frontmost"):
                        retry()

    def test_relaunch_cannot_reuse_matching_event_from_typing(self):
        self.console.type_text.side_effect = lambda *a, **k: self.event("Sacrifice", "", 0x4321)
        for delivered in (False, True):
            with self.subTest(delivered=delivered):
                self.console.key.side_effect = (
                    (lambda key: self.event("Sacrifice", "", 0x4321)) if delivered else None)
                self.assertEqual(census.relaunch_game(
                    self.runner, self.console, Path("ui"), Path("artifacts"),
                    app="Sacrifice", folder="Sacrifice", game="sacrifice",
                    parent_window_ptr="0x00001234", timeout_scale=1.0), delivered)


if __name__ == "__main__":
    unittest.main()
