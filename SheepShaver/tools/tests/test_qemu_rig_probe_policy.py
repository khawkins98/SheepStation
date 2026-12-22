#!/usr/bin/env python3
"""Offline contracts for ``qemu-rig.sh``'s probe policy and log cap (#1231).

Two defects motivated these tests.  ``--ladder ''`` bounds stage *timing* only --
TIMEOUT is appended unconditionally, so an empty ladder still ran the full
terminal probe set (``info qtree``/``info mtree``, nine ``x /Nwx`` reads plus a
disassembly, and a ``screendump``) with no flag to suppress any of it.  And the
log sink was a plain ``>>`` append to a regular file with no consumer and no cap,
so nothing in the rig could bound what QEMU wrote.

These tests are deliberately *behavioural*, not a dry-run report: they run the
real ladder loop and the real launch line against a stub QEMU that (a) serves a
usable HMP monitor socket, so ``capture_device_tree`` and ``run_probe_stage``
genuinely execute and leave their artifacts behind, and (b) can spew an
unbounded byte stream, so the cap has something to actually stop.  A test that
only asserted on a printed plan could pass while the loop still probed.

No QEMU is launched: ``QEMU_BIN`` points at the stub, whose recorded argv is also
how "QEMU never started" is asserted. Positive policy tests use one checked
fixture-only insertion in a copied rig to establish a usable monitor before
stage processing; this is controlled scheduling, not authentic startup evidence.
The absent-monitor control exercises the original omission behavior explicitly.

Rig-case assertion failures retain bounded text/source artifacts under
``NS_QEMU_FIXTURE_FAILURE_DIR`` (default: the host temporary directory). The path,
key diagnostics and truncation limits appear in test stderr, so temporary host
storage is not the sole evidence in a CI log. Set the directory to durable storage
when collecting a local failure. Original historical failures remain undiagnosed
where their actual monitor outputs were deleted (#1424).
"""

import os
import signal
import contextlib
import io
import shutil
import stat
import types
import hashlib
import importlib.util
import json
from unittest import mock
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path


TOOLS = Path(__file__).resolve().parents[1]
RIG = TOOLS / "qemu_oracle/qemu-rig.sh"

sys.path.insert(0, str(TOOLS))
from test_qemu_rig_derive import _await_argv, _reap_detached_qemu  # noqa: E402

# WAS: BSD_STAT = sys.platform == "darwin", guarding the rig's self-reported
# `log_bytes` / `cap_held` fields because the rig read sizes with BSD
# `stat -f '%z'` only.  #1326 made the rig pick BSD or GNU stat by measuring the
# tool, so those fields are produced on both platforms and are now asserted on
# both.  Removing the carve-out is the point: the skip was hiding a real Linux
# defect (`stat -f` is --file-system on GNU, so the rig died on an arithmetic
# error mid-write rather than refusing), and a platform skip that grows to cover
# the bug it should have caught is not coverage.

# The stub answers --version without recording (the rig legitimately queries it
# while composing provenance; a version query is not a launch).  Otherwise it
# records argv, stands up a fake HMP monitor on the socket path the rig asked
# for and optionally spews QEMU_STUB_SPEW_BYTES bytes to stdout. The fixture
# owner terminates it after the rig returns; a fixed lifetime could expire
# before a slow probe stage and erase the monitor prerequisite.
STUB = r"""#!/bin/bash
if [[ "$1" == "--version" ]]; then
    echo "QEMU emulator version 0.0.0 (qemu-rig-probe-policy-stub)"
    exit 0
fi
# Write-then-rename (#1336): the reader polls for EXISTENCE, so a plain `>`
# redirect can be observed empty and read as "launched with no arguments".
printf '%s\n' "$@" > "$QEMU_ARGV_LOG.partial"
mv -f "$QEMU_ARGV_LOG.partial" "$QEMU_ARGV_LOG"
exec python3 - "$@" <<'PYEOF'
import os
import socket
import sys
import threading
import time
import json
import signal

sock_path = None
previous = None
for argument in sys.argv[1:]:
    if previous == "-monitor" and argument.startswith("unix:"):
        sock_path = argument[len("unix:"):].split(",", 1)[0]
        break
    previous = argument

# A monitor that answers is what makes the probe path observable offline: with a
# socket that accepts but never replies, qemu-mon.py still "runs" but every probe
# costs its full timeout, and the test would be measuring patience, not policy.
def serve(path):
    server = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    try:
        os.unlink(path)
    except FileNotFoundError:
        pass
    # Publication is released by the fixture barrier, not a lucky startup race.
    gate = os.environ.get("QEMU_STUB_MONITOR_GATE")
    while gate and not os.path.exists(gate):
        time.sleep(.01)
    server.bind(path)
    server.listen(16)
    ready = os.environ.get("QEMU_STUB_MONITOR_READY")
    if ready:
        with open(ready + ".partial", "w") as receipt:
            json.dump({"pid": os.getpid(), "socket": path, "state": "listening"}, receipt)
        os.replace(ready + ".partial", ready)
    while True:
        try:
            conn, _ = server.accept()
        except OSError:
            return
        threading.Thread(target=session, args=(conn,), daemon=True).start()

def session(conn):
    conn.sendall(b"QEMU 0.0.0 monitor - type 'help'\r\n(qemu) ")
    conn.settimeout(5)
    try:
        while True:
            data = conn.recv(4096)
            if not data:
                return
            if b"quit" in data.splitlines():
                # Match QEMU's owner-requested shutdown. The selectable terminal
                # modes exercise the rig's owned `wait` receipt, not QEMU.
                mode = os.environ.get("QEMU_STUB_FINAL_MODE", "0")
                if mode == "signal-term":
                    os.kill(os.getpid(), signal.SIGTERM)
                os._exit(int(mode))
            # Echo (the real monitor echoes the command line) then a plausible
            # single-word dump plus the prompt qemu-mon.py breaks on.
            conn.sendall(data.replace(b"\n", b"\r\n"))
            conn.sendall(b"00000064: 0x5000ec50\r\n(qemu) ")
    except OSError:
        return
    finally:
        conn.close()

if sock_path and os.environ.get("QEMU_STUB_MONITOR_MODE") != "absent":
    threading.Thread(target=serve, args=(sock_path,), daemon=True).start()

spew = int(os.environ.get("QEMU_STUB_SPEW_BYTES", "0"))
if spew:
    # 64-byte lines so the stream looks like log output rather than one blob.
    line = (b"x" * 63) + b"\n"
    written = 0
    try:
        while written < spew:
            sys.stdout.buffer.write(line)
            sys.stdout.buffer.flush()
            written += len(line)
    except (BrokenPipeError, OSError):
        # The cap fired. That is the mechanism working, not a stub failure.
        pass

early_exit = os.environ.get("QEMU_STUB_SELF_EXIT_AFTER")
if early_exit is not None:
    # The parent must observe the monitor before this fixture exits. Otherwise
    # a short lifetime can erase the positive prerequisite during scheduling,
    # failing at readiness instead of testing the rig's exited-child policy.
    # This handshake controls only the stub; it proves no real QEMU startup.
    exit_gate = os.environ.get("QEMU_STUB_SELF_EXIT_GATE")
    while exit_gate and not os.path.exists(exit_gate):
        time.sleep(.01)
    time.sleep(float(early_exit))
    os._exit(int(os.environ.get("QEMU_STUB_SELF_EXIT_CODE", "0")))

while True:
    time.sleep(3600) # owner reaps this stub in _run finally; no timed expiry
PYEOF
"""


_spec = importlib.util.spec_from_file_location("qemu_executable_receipt", TOOLS / "qemu_oracle/qemu-executable-receipt.py")
EXEC_RECEIPT = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(EXEC_RECEIPT)


class ExecutableReceiptTests(unittest.TestCase):
    def executable(self, root, body="echo same-version\n", name="qemu"):
        path = root / name
        path.write_text("#!/bin/sh\n" + body)
        path.chmod(0o755)
        return path

    def test_same_version_different_bytes_have_different_hashes(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            first = self.executable(root)
            second = self.executable(root, "# different bytes\necho same-version\n", "second")
            a, b = [EXEC_RECEIPT.observe(str(p), []) for p in (first, second)]
            self.assertEqual(a["version"]["stdout"], b["version"]["stdout"])
            self.assertNotEqual(a["sha256"], b["sha256"])
            self.assertEqual(a["identity_status"], "AVAILABLE")
            self.assertEqual(a["sha256"], hashlib.sha256(first.read_bytes()).hexdigest())

    def test_path_symlink_and_argument_boundaries(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            target = self.executable(root, name="real qemu")
            (root / "qemu-link").symlink_to(target)
            with mock.patch.dict(os.environ, {"PATH": str(root)}):
                rec = EXEC_RECEIPT.observe("qemu-link", ["two words", "", "a=b"])
            self.assertEqual(rec["requested_path"], "qemu-link")
            self.assertEqual(rec["resolved_path"], str(target.resolve()))
            self.assertEqual(rec["argv"], [str(target.resolve()), "two words", "", "a=b"])

    def test_failed_or_empty_version_does_not_certify_identity(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for body, code in (("echo partial; echo error >&2; exit 7\n", 7), ("exit 0\n", 0)):
                with self.subTest(code=code):
                    path = self.executable(root, body)
                    rec = EXEC_RECEIPT.observe(str(path), [])
                    self.assertEqual(rec["identity_status"], "UNAVAILABLE")
                    self.assertEqual(rec["version"]["returncode"], code)
                    self.assertEqual(rec["sha256_status"], "AVAILABLE")
                    if code:
                        self.assertEqual(rec["version"]["stdout"], "partial\n")
                        self.assertEqual(rec["version"]["stderr"], "error\n")

    def test_missing_nonexecutable_and_unreadable_are_distinct(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            missing = EXEC_RECEIPT.observe(str(root / "absent"), [])
            self.assertIsNone(missing["resolved_path"])
            self.assertEqual(missing["sha256_status"], "UNAVAILABLE")
            path = self.executable(root)
            path.chmod(0o644)
            rec = EXEC_RECEIPT.observe(str(path), [])
            self.assertEqual(rec["sha256_status"], "AVAILABLE")
            self.assertFalse(rec["executable"])
            self.assertEqual(rec["version"]["status"], "UNAVAILABLE")
            path.chmod(0o755)
            # Root can read chmod000 files: inject the actual hash-open error,
            # without pretending mode bits establish unreadability everywhere.
            with mock.patch.object(EXEC_RECEIPT, "open", side_effect=PermissionError("fixture denied"), create=True):
                denied = EXEC_RECEIPT.observe(str(path), [])
            self.assertEqual(denied["sha256_status"], "UNAVAILABLE")
            self.assertEqual(denied["version"]["status"], "AVAILABLE")
            self.assertEqual(denied["identity_status"], "UNAVAILABLE")

    def test_version_timeout_is_unavailable_and_query_is_reaped(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = self.executable(Path(tmp), "echo before-wait; sleep 30\n")
            with mock.patch.object(EXEC_RECEIPT, "VERSION_TIMEOUT", 0.2):
                rec = EXEC_RECEIPT.observe(str(path), [])
            self.assertTrue(rec["version"]["timed_out"])
            self.assertNotEqual(rec["version"]["returncode"], 0)
            self.assertEqual(rec["identity_status"], "UNAVAILABLE")

    @staticmethod
    def close_owned_query(process):
        # Only called for fixture Popen(..., start_new_session=True) below.
        # Open capture pipes mean the owned child may still be holding them.
        if any(stream and not stream.closed for stream in (process.stdout, process.stderr)):
            try:
                os.killpg(process.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            process.communicate(timeout=30)

    def parent_exited_popen(self, real_popen, owned, *args, **kwargs):
        self.assertTrue(kwargs.get('start_new_session'), 'fixture must own the query group')
        process = real_popen(*args, **kwargs)
        owned.append(process)
        try:
            # This watchdog protects liveness only. The observed exit, not a
            # startup delay, establishes the premise of the pipe-timeout test.
            self.assertEqual(process.wait(timeout=10), 0, 'query parent prerequisite: exit0')
        except BaseException:
            self.close_owned_query(process)
            raise
        return process

    def test_exited_parent_with_inherited_pipe_timeout_stays_unavailable(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "qemu"
            path.write_text("#!" + sys.executable + "\nimport os, time\n"
                            "if os.fork() == 0:\n    time.sleep(30)\n    os._exit(0)\n"
                            "print('same-version', flush=True)\nos._exit(0)\n")
            path.chmod(0o755)
            owned = []
            real_popen = subprocess.Popen
            def exited_parent(*args, **kwargs):
                return self.parent_exited_popen(real_popen, owned, *args, **kwargs)
            try:
                # Return a REAL process with exit0 already observed, while its
                # REAL descendant still owns the inherited pipe. This prevents
                # startup scheduling from substituting a killed-parent case.
                with mock.patch.object(EXEC_RECEIPT.subprocess, 'Popen', side_effect=exited_parent), mock.patch.object(EXEC_RECEIPT, "VERSION_TIMEOUT", 1):
                    rec = EXEC_RECEIPT.observe(str(path), [])
                self.assertEqual(len(owned), 1)
                self.assertTrue(rec["version"]["timed_out"])
                self.assertEqual(rec["version"]["returncode"], 0)
                self.assertEqual(rec["version"]["stdout"], "same-version\n")
                self.assertEqual(rec["version"]["status"], "UNAVAILABLE")
                self.assertEqual(rec["identity_status"], "UNAVAILABLE")
            finally:
                for process in owned:
                    self.close_owned_query(process)

    def test_failed_parent_prerequisite_closes_owned_child_pipes(self):
        owned = []
        command = [sys.executable, '-c',
                   'import os,time; child=os.fork(); time.sleep(30) if child==0 else os._exit(7)']
        try:
            with self.assertRaisesRegex(AssertionError, 'query parent prerequisite'):
                self.parent_exited_popen(subprocess.Popen, owned, command,
                                         stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                         start_new_session=True)
            self.assertEqual(len(owned), 1)
            self.assertEqual(owned[0].returncode, 7)
            self.assertTrue(owned[0].stdout.closed)
            self.assertTrue(owned[0].stderr.closed)
        finally:
            for process in owned:
                self.close_owned_query(process)


# The copied rig changes scheduling only for this offline fixture. It does not
# measure authentic QEMU startup. The exact insertion is checked, and omission
# leaves the monitor withheld so positive row assertions deterministically fail.
READY_ANCHOR = '_publish_closed_receipt "$QEMU_PID_TEMP" "$RUNDIR/qemu.pid"'
READY_BARRIER = r'''
# FIXTURE ONLY: establish monitor precondition before the real stage loop.
python3 - "$RUNDIR" "$QPID" <<'FIXTURE_READY'
import json, pathlib, socket, stat, sys, time
root = pathlib.Path(sys.argv[1]); pid = int(sys.argv[2])
(root / 'fixture-monitor-release').touch()
end = time.monotonic() + 10
while True:
    try:
        ready = json.loads((root / 'fixture-monitor-ready.json').read_text())
        if ready['pid'] == pid and ready['state'] == 'listening' and ready['socket'] == str(root / 'mon.sock') and stat.S_ISSOCK((root / 'mon.sock').stat().st_mode):
            with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as client:
                client.settimeout(.2)
                client.connect(str(root / 'mon.sock'))
                greeting = client.recv(4096)
            if b'(qemu)' in greeting:
                (root / 'fixture-barrier.json').write_text(json.dumps({'pid': pid, 'ready': True, 'scope': 'fixture scheduling only', 'greeting': greeting.decode()}))
                break
    except (OSError, ValueError, KeyError):
        pass
    if time.monotonic() >= end:
        raise SystemExit('fixture monitor never became ready; no screen contract measured')
    time.sleep(.01)
FIXTURE_READY
'''


def fixture_rig(root, source_path, barrier=True):
    source = source_path.read_text()
    if source.count(READY_ANCHOR) != 1:
        raise AssertionError('fixture readiness anchor missing or duplicated')
    directory = root / 'fixture-tools'
    directory.mkdir(exist_ok=True)
    (directory / 'qemu_oracle').mkdir(exist_ok=True)
    for name in ('qemu-mon.py', 'qemu-executable-receipt.py'):
        shutil.copy2(TOOLS / 'qemu_oracle' / name, directory / 'qemu_oracle' / name)
    path = directory / 'qemu_oracle/qemu-rig.sh'
    path.write_text(source.replace(READY_ANCHOR, READY_ANCHOR + READY_BARRIER) if barrier else source)
    path.chmod(0o755)
    return path


def retain_failure(root, name):
    base = Path(os.environ.get('NS_QEMU_FIXTURE_FAILURE_DIR', tempfile.gettempdir()))
    base.mkdir(parents=True, exist_ok=True)
    saved = Path(tempfile.mkdtemp(prefix='qemu-fixture-failure-', dir=base))
    entries = []
    remaining = 4 * 1024 * 1024
    # Preserve evidence, not fixture media, sockets, or unbounded log output.
    for path in sorted(root.rglob('*')):
        if path.is_symlink() or not stat.S_ISREG(path.stat().st_mode):
            continue
        if path.suffix not in ('.json', '.jsonl', '.txt', '.log', '.sh', '.py') and path.name != 'fake-qemu':
            continue
        if len(entries) == 64 or remaining == 0:
            break
        size = path.stat().st_size
        limit = min(256 * 1024, remaining)
        with path.open('rb') as source:
            data = source.read(limit)
        relative = path.relative_to(root)
        target = saved / relative
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(data)
        entries.append({'path': str(relative), 'size': size, 'retained_bytes': len(data), 'truncated': size > len(data)})
        remaining -= len(data)
    (saved / 'retention.json').write_text(json.dumps({'test': name, 'limit_bytes': 4 * 1024 * 1024, 'limit_files': 64, 'per_file_bytes': 256 * 1024, 'selection_limit_reached': len(entries) == 64 or remaining == 0, 'selection': 'regular text/source files only; fixture media and sockets excluded', 'files': entries}, indent=2))
    print(f'QEMU fixture failure artifacts: {saved} (bounded; retention.json declares truncation)', file=sys.stderr)
    # These summaries survive even when a CI worker's filesystem later vanishes.
    for path in sorted(root.glob('*/fixture-result.json')):
        with path.open(errors='replace') as source:
            print(source.read(16384), file=sys.stderr)
    for pattern in ('*/fixture-stdout.log', '*/fixture-stderr.log', '*/screendumps.txt', '*/fixture-barrier.json', '*/fixture-monitor-ready.json'):
        for path in sorted(root.glob(pattern)):
            with path.open(errors='replace') as source:
                print(f'--- {path.relative_to(root)} (first 8192 characters) ---\n{source.read(8192)}', file=sys.stderr)
    return saved


class QemuRigProbePolicyCase(unittest.TestCase):
    def _stub(self, root: Path) -> Path:
        stub = root / "fake-qemu"
        stub.write_text(STUB, encoding="utf-8")
        stub.chmod(0o755)
        return stub

    @contextlib.contextmanager
    def fixture_directory(self):
        with tempfile.TemporaryDirectory() as tmp:
            try:
                yield tmp
            except BaseException:
                try:
                    retain_failure(Path(tmp), self.id())
                except OSError as exc:
                    print(f'QEMU fixture artifact retention UNAVAILABLE: {exc}', file=sys.stderr)
                raise

    def _run(self, root: Path, *, args=(), env_extra=None, timeout_secs="2",
             rundir="run", monitor="ready", barrier=True, quit_at_end=True):
        argv_log = root / "argv.log"
        run_path = root / rundir
        env = {
            **os.environ,
            "QEMU_BIN": str(self._stub(root)),
            "QEMU_ARGV_LOG": str(argv_log),
            "NS_QEMU_ASSETS_DIR": str(root / "assets"),
            "QEMU_STUB_MONITOR_MODE": monitor,
            "QEMU_STUB_MONITOR_GATE": str(run_path / "fixture-monitor-release"),
            "QEMU_STUB_MONITOR_READY": str(run_path / "fixture-monitor-ready.json"),
        }
        if barrier and monitor == "ready":
            env["QEMU_STUB_SELF_EXIT_GATE"] = str(run_path / "fixture-barrier.json")
        env.update(env_extra or {})
        image = root / "apm.dsk"
        if not image.exists():
            image.write_bytes(b"APM-fixture-image\n" * 64)
        env.setdefault("QEMU_DISK_IMAGE", str(image))
        rig = fixture_rig(root, RIG, barrier=barrier and monitor == "ready")
        command = [str(rig), "--rundir", str(run_path), "--timeout", timeout_secs,
                   "--ladder", "", "--no-vnc"]
        if quit_at_end:
            command.append("--quit")
        command.extend(args)
        source_hashes = {'source_path': str(RIG), 'source_sha256': hashlib.sha256(RIG.read_bytes()).hexdigest(),
                         'fixture_source_sha256': hashlib.sha256(rig.read_bytes()).hexdigest()}
        result = None
        try:
            result = subprocess.run(command, text=True, capture_output=True,
                                    check=False, env=env, timeout=300)
            run_path.mkdir(exist_ok=True)
            (run_path / 'fixture-stdout.log').write_text(result.stdout)
            (run_path / 'fixture-stderr.log').write_text(result.stderr)
            (run_path / 'fixture-result.json').write_text(json.dumps({
                'argv': command, 'returncode': result.returncode, 'monitor': monitor,
                'barrier_requested': barrier, **source_hashes, 'scope': 'offline fixture scheduling, not authentic startup'}, indent=2))
            argv = _await_argv(result, argv_log)
            return result, run_path, argv
        except subprocess.TimeoutExpired as exc:
            run_path.mkdir(exist_ok=True)
            (run_path / 'fixture-stdout.log').write_text((exc.stdout or b'').decode(errors='replace') if isinstance(exc.stdout, bytes) else (exc.stdout or ''))
            (run_path / 'fixture-stderr.log').write_text((exc.stderr or b'').decode(errors='replace') if isinstance(exc.stderr, bytes) else (exc.stderr or ''))
            (run_path / 'fixture-result.json').write_text(json.dumps({'argv': command, 'returncode': None, 'status': 'TIMEOUT', 'timeout': exc.timeout, 'monitor': monitor, **source_hashes}))
            raise
        except Exception as exc:
            run_path.mkdir(exist_ok=True)
            (run_path / 'fixture-result.json').write_text(json.dumps({'argv': command, 'returncode': result.returncode if result else None, 'status': 'ERROR', 'error': str(exc), **source_hashes}))
            raise
        finally:
            # Assertion/error paths must not leave the owner-controlled stub
            # alive while evidence is copied or its directory is removed.
            _reap_detached_qemu(result or types.SimpleNamespace(stdout=''), run_path)

    @staticmethod
    def _shot_rows(rundir: Path) -> list:
        """Parse screendumps.txt into rows, ignoring the schema/comment header."""
        path = rundir / "screendumps.txt"
        if not path.exists():
            return []
        return [ln.split() for ln in path.read_text(encoding="utf-8").splitlines()
                if ln and not ln.startswith(("#", "schema="))]

    @staticmethod
    def _policy(rundir: Path) -> dict:
        raw = (rundir / "run-policy.txt").read_text(encoding="utf-8")
        return dict(ln.split("=", 1) for ln in raw.splitlines() if "=" in ln)

    def test_executable_receipt_matches_actual_ordinary_and_capped_argv(self):
        for capped in (False, True):
            with self.subTest(capped=capped), self.fixture_directory() as tmp:
                root = Path(tmp)
                target = self._stub(root)
                link = root / "qemu link"
                link.symlink_to(target)
                args = ("--no-probes", "--log-cap", "20000") if capped else ("--no-probes",)
                result, rundir, argv = self._run(root, args=args, timeout_secs="0", env_extra={"QEMU_BIN": str(link)})
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIsNotNone(argv)
                rec = json.loads((rundir / "qemu-executable.json").read_text())
                self.assertEqual(rec["requested_path"], str(link))
                self.assertEqual(rec["resolved_path"], str(target.resolve()))
                self.assertEqual(rec["argv"], [str(target.resolve()), *argv])
                self.assertEqual(rec["sha256"], hashlib.sha256(target.read_bytes()).hexdigest())
                self.assertEqual(rec["record_phase"], "pre-launch")
                self.assertEqual(self._policy(rundir)["qemu_executable_receipt"], "qemu-executable.json")

    def test_required_receipt_write_failure_prevents_launch(self):
        with self.fixture_directory() as tmp:
            root = Path(tmp)
            (root / "run/qemu-executable.json").mkdir(parents=True)
            result, rundir, argv = self._run(root, args=("--no-probes",), timeout_secs="0")
            self.assertNotEqual(result.returncode, 0)
            self.assertIsNone(argv)
            self.assertIn("receipt could not be written", result.stderr)
            self.assertFalse((rundir / "qemu.pid").exists())

    def test_missing_executable_attempt_retains_unavailable_identity(self):
        with self.fixture_directory() as tmp:
            root = Path(tmp)
            result, rundir, argv = self._run(root, args=("--no-probes",), timeout_secs="0",
                                             env_extra={"QEMU_BIN": str(root / "absent")}, barrier=False)
            self.assertIsNone(argv)
            rec = json.loads((rundir / "qemu-executable.json").read_text())
            self.assertEqual(rec["identity_status"], "UNAVAILABLE")
            self.assertEqual(rec["argv"][0], str(root / "absent"))
            self.assertIsNone(rec["resolved_path"])

    def test_default_no_quit_leaves_no_finalization_receipt(self):
        # Default mode keeps QEMU running. Fixture cleanup owns the fake child;
        # the rig must not fabricate a finalization/wait observation first.
        with self.fixture_directory() as tmp:
            result, rundir, argv = self._run(
                Path(tmp), timeout_secs="0", quit_at_end=False)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIsNotNone(argv)
            self.assertFalse((rundir / "qemu-finalization.txt").exists())
            self.assertIn("still running", result.stdout)

    def test_quit_finalization_records_raw_owned_wait_status(self):
        # `wait` owns a raw shell status, not a semantic exit/signal verdict:
        # explicit exit 143 and SIGTERM both yield 143 under Bash.
        for mode, expected in (("0", "0"), ("7", "7"), ("143", "143"),
                               ("signal-term", "143")):
            with self.subTest(mode=mode), self.fixture_directory() as tmp:
                result, rundir, argv = self._run(
                    Path(tmp), timeout_secs="0",
                    env_extra={"QEMU_STUB_FINAL_MODE": mode})
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIsNotNone(argv)
                final = dict(
                    line.split("=", 1)
                    for line in (rundir / "qemu-finalization.txt").read_text().splitlines()
                    if "=" in line)
                self.assertEqual(final["process_reaped"], "yes")
                self.assertEqual(final["wait_status"], expected)
                self.assertEqual(final["wait_diagnostic"], "none")
                self.assertFalse((rundir / "qemu-finalization-wait.stderr").exists())
                self.assertEqual(final["wait_status_meaning"],
                                 "raw-bash-wait-status;signal-vs-exit-ambiguous")

    def test_fixture_barrier_is_one_checked_source_insertion(self):
        with self.fixture_directory() as tmp:
            root = Path(tmp)
            copied = fixture_rig(root, RIG).read_text()
            self.assertEqual(copied.replace(READY_ANCHOR + READY_BARRIER, READY_ANCHOR), RIG.read_text())
            for content in ('no anchor', READY_ANCHOR + '\n' + READY_ANCHOR):
                source = root / 'bad-rig.sh'
                source.write_text(content)
                with self.assertRaisesRegex(AssertionError, 'missing or duplicated'):
                    fixture_rig(root, source)

    def test_absent_monitor_is_explicit_and_has_no_fabricated_rows(self):
        with self.fixture_directory() as tmp:
            result, rundir, argv = self._run(Path(tmp), monitor='absent', timeout_secs='0')
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIsNotNone(argv)
            self.assertIn('monitor not ready at 0s', result.stdout)
            self.assertEqual(self._shot_rows(rundir), [])
            self.assertFalse((rundir / 'fixture-monitor-ready.json').exists())
            self.assertFalse((rundir / 'fixture-barrier.json').exists())

    def test_omitted_barrier_deterministically_withholds_monitor(self):
        with self.fixture_directory() as tmp:
            result, rundir, argv = self._run(Path(tmp), barrier=False, timeout_secs='0')
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIsNotNone(argv)
            self.assertFalse((rundir / 'fixture-monitor-release').exists())
            self.assertIn('monitor not ready at 0s', result.stdout)
            self.assertEqual(self._shot_rows(rundir), [])

    def test_launch_exception_still_calls_owned_stub_cleanup(self):
        with self.fixture_directory() as tmp:
            with mock.patch.object(subprocess, 'run', side_effect=RuntimeError('injected launch error')), mock.patch(__name__ + '._reap_detached_qemu') as cleanup:
                with self.assertRaisesRegex(RuntimeError, 'injected launch error'):
                    self._run(Path(tmp))
                cleanup.assert_called_once()
                self.assertEqual(cleanup.call_args.args[1], Path(tmp) / 'run')
                receipt = json.loads((Path(tmp) / 'run/fixture-result.json').read_text())
                self.assertEqual(receipt['status'], 'ERROR')
                self.assertEqual(len(receipt['source_sha256']), 64)
                self.assertEqual(len(receipt['fixture_source_sha256']), 64)

    def test_timeout_records_available_output_and_source_hashes(self):
        with self.fixture_directory() as tmp:
            timeout = subprocess.TimeoutExpired(['fixture'], 1, output=b'partial stdout', stderr=b'partial stderr')
            with mock.patch.object(subprocess, 'run', side_effect=timeout), mock.patch(__name__ + '._reap_detached_qemu') as cleanup:
                with self.assertRaises(subprocess.TimeoutExpired):
                    self._run(Path(tmp))
                cleanup.assert_called_once()
                run = Path(tmp) / 'run'
                receipt = json.loads((run / 'fixture-result.json').read_text())
                self.assertEqual(receipt['status'], 'TIMEOUT')
                self.assertEqual(len(receipt['source_sha256']), 64)
                self.assertEqual(len(receipt['fixture_source_sha256']), 64)
                self.assertEqual((run / 'fixture-stdout.log').read_text(), 'partial stdout')
                self.assertEqual((run / 'fixture-stderr.log').read_text(), 'partial stderr')

    def test_failure_after_run_retains_bounded_original_artifacts(self):
        with tempfile.TemporaryDirectory() as archive:
            output = io.StringIO()
            with mock.patch.dict(os.environ, {'NS_QEMU_FIXTURE_FAILURE_DIR': archive}), contextlib.redirect_stderr(output):
                with self.assertRaisesRegex(AssertionError, 'injected row failure'):
                    with self.fixture_directory() as tmp:
                        root = Path(tmp)
                        result, rundir, argv = self._run(root, timeout_secs='0')
                        self.assertEqual(result.returncode, 0, result.stderr)
                        final = (rundir / 'qemu-finalization.txt').read_text()
                        self.assertIn('method=monitor-quit', final)
                        self.assertIn('reaped=yes', final)
                        self.assertEqual([row[0] for row in self._shot_rows(rundir)], ['finder.ppm'])
                        (rundir / 'large.log').write_bytes(b'x' * (300 * 1024))
                        self.fail('injected row failure after _run returns')
            saved_dirs = list(Path(archive).iterdir())
            self.assertEqual(len(saved_dirs), 1, 'failure artifacts were not retained')
            saved = saved_dirs[0]
            manifest = json.loads((saved / 'retention.json').read_text())
            self.assertIn('QEMU fixture failure artifacts:', output.getvalue())
            self.assertIn('fixture-barrier.json', output.getvalue())
            for name in ('fixture-result.json', 'fixture-stdout.log', 'fixture-stderr.log', 'fixture-barrier.json', 'fixture-monitor-ready.json', 'run-policy.txt', 'probes.txt', 'screendumps.txt'):
                self.assertTrue((saved / 'run' / name).exists(), name)
            self.assertTrue((saved / 'fixture-tools/qemu_oracle/qemu-rig.sh').exists())
            self.assertFalse((saved / 'apm.dsk').exists())
            large = next(row for row in manifest['files'] if row['path'] == 'run/large.log')
            self.assertTrue(large['truncated'])
            self.assertEqual(large['retained_bytes'], 256 * 1024)
            self.assertLessEqual(sum(row['retained_bytes'] for row in manifest['files']), manifest['limit_bytes'])

    # ------------------------------------------------------------- baseline

    def test_empty_ladder_alone_still_probes(self):
        """#1231's premise: `--ladder ''` suppresses nothing.

        This is the control. If it ever stops probing, the suppression test
        below has become vacuous and must be re-derived.
        """
        with self.fixture_directory() as tmp:
            root = Path(tmp)
            result, rundir, argv = self._run(root)
            self.assertIsNotNone(argv, f"QEMU not launched:\n{result.stderr}")
            self.assertTrue((rundir / "device-tree.txt").exists(),
                            "device tree capture did not run")
            probes = (rundir / "probes.txt").read_text(encoding="utf-8")
            self.assertIn("Probes at 2s after launch", probes)
            self.assertIn("Level-1 interrupt vector", probes)
            policy = self._policy(rundir)
            self.assertEqual(policy["final_probes"], "performed")

    # ---------------------------------------------------------- suppression

    def test_no_probes_skips_device_tree_stage_probes_and_screendump(self):
        with self.fixture_directory() as tmp:
            root = Path(tmp)
            result, rundir, argv = self._run(root, args=("--no-probes",))
            self.assertIsNotNone(argv, f"QEMU not launched:\n{result.stderr}")
            self.assertFalse((rundir / "device-tree.txt").exists(),
                             "capture_device_tree ran despite --no-probes")
            self.assertFalse((rundir / "finder.ppm").exists(),
                             "screendump ran despite --no-probes")
            probes = (rundir / "probes.txt").read_text(encoding="utf-8")
            self.assertNotIn("Probes at", probes)
            self.assertNotIn("Level-1 interrupt vector", probes)

    def test_no_probes_is_recorded_not_merely_absent(self):
        """A receipt must be able to say "suppressed", not infer it from a gap."""
        with self.fixture_directory() as tmp:
            root = Path(tmp)
            _, rundir, _ = self._run(root, args=("--no-probes",))
            policy = self._policy(rundir)
            self.assertEqual(policy["final_probes"], "suppressed")
            self.assertEqual(policy["probe_suppression_flag"], "--no-probes")
            self.assertEqual(policy["probes_suppressed"],
                             "device-tree,ladder-stage-probes,screendump")
            self.assertIn("SUPPRESSED",
                          (rundir / "probes.txt").read_text(encoding="utf-8"))

    def test_no_final_probes_alias_is_accepted(self):
        with self.fixture_directory() as tmp:
            root = Path(tmp)
            _, rundir, _ = self._run(root, args=("--no-final-probes",))
            self.assertEqual(self._policy(rundir)["final_probes"], "suppressed")

    def test_no_probes_does_not_shorten_the_observation_window(self):
        """A live child retains the complete window despite probe suppression.

        Callers time other observations against the rig's window, so a run that
        finished early because it skipped probes would silently change what a
        concurrent capture covers.
        """
        with self.fixture_directory() as tmp:
            root = Path(tmp)
            started = time.monotonic()
            self._run(root, args=("--no-probes",), timeout_secs="3")
            self.assertGreaterEqual(time.monotonic() - started, 3.0)

    def test_no_probes_quit_finalizes_exited_exact_child_before_cap(self):
        # An exited child remains a zombie until this shell's wait. The rig must
        # recognize that exact state without deriving guest agency from it.
        for code in (0, 7):
            with self.subTest(code=code), self.fixture_directory() as tmp:
                result, rundir, argv = self._run(
                    Path(tmp), args=("--no-probes",), timeout_secs="8",
                    env_extra={"QEMU_STUB_SELF_EXIT_AFTER": "0.2",
                               "QEMU_STUB_SELF_EXIT_CODE": str(code)})
                finished_epoch = time.time()
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIsNotNone(argv)
                self._assert_finalized_before_launch_cap(rundir, finished_epoch)
                final = dict(line.split("=", 1) for line in
                             (rundir / "qemu-finalization.txt").read_text().splitlines())
                self.assertEqual(final["method"], "already-exited")
                self.assertEqual(final["process_reaped"], "yes")
                self.assertEqual(final["wait_status"], str(code))
                self.assertEqual(final["wait_diagnostic"], "none")
                self.assertEqual(self._policy(rundir)["log_bytes_phase"], "final")
                self.assertIn("finalizing early", result.stdout)
                self.assertIn("guest agency unmeasured", result.stdout)
                self.assertNotIn("Sending 'quit'", result.stdout)
                self.assertFalse((rundir / "finder.ppm").exists())

    def test_self_exit_waits_for_fixture_monitor_handshake(self):
        # Delay the parent's release beyond the old 0.2-second child lifetime.
        # This distinguishes a readiness handshake from a lucky startup race;
        # it changes only the copied fixture, never the production launch clock.
        original = fixture_rig
        with self.fixture_directory() as tmp:
            def delayed_release(root, source_path, barrier=True):
                path = original(root, source_path, barrier)
                source = path.read_text()
                anchor = "(root / 'fixture-monitor-release').touch()"
                self.assertEqual(source.count(anchor), 1)
                path.write_text(source.replace(anchor, "time.sleep(.5)\n" + anchor))
                return path
            with mock.patch(__name__ + ".fixture_rig", side_effect=delayed_release):
                result, rundir, _ = self._run(
                    Path(tmp), args=("--no-probes",), timeout_secs="8",
                    env_extra={"QEMU_STUB_SELF_EXIT_AFTER": "0.2"})
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertTrue(json.loads((rundir / "fixture-barrier.json").read_text())["ready"])
            final = dict(line.split("=", 1) for line in
                         (rundir / "qemu-finalization.txt").read_text().splitlines())
            self.assertEqual(final["method"], "already-exited")
            self.assertEqual(final["wait_status"], "0")
            self.assertEqual(final["process_reaped"], "yes")
            self._assert_finalized_before_launch_cap(rundir, time.time())

    def _assert_finalized_before_launch_cap(self, rundir, finished_epoch):
        # Setup precedes launch: invocation elapsed is not the stage clock.
        # Waiting to the actual cap must still fail this early-exit contract.
        self.assertLess(finished_epoch, int(self._policy(rundir)["t0_epoch"]) + 8,
                        "rig waited for the recorded launch cap")

    def test_early_finalization_clock_setup_and_cap_wait_mutant(self):
        original = fixture_rig
        for mutant in (False, True):
            with self.subTest(cap_wait_mutant=mutant), self.fixture_directory() as tmp:
                def changed_fixture(root, source_path, barrier=True):
                    path = original(root, source_path, barrier)
                    source = path.read_text()
                    if mutant:
                        anchor = "qemu_process_live || break"
                        replacement = ": # fixture mutant ignores exited child"
                    else:
                        anchor = 'RIG_INVOKED_EPOCH="$(date +%s)"'
                        replacement = anchor + "\nsleep 6"
                    self.assertEqual(source.count(anchor), 1)
                    path.write_text(source.replace(anchor, replacement))
                    return path
                with mock.patch(__name__ + ".fixture_rig", side_effect=changed_fixture):
                    result, rundir, argv = self._run(
                        Path(tmp), args=("--no-probes",), timeout_secs="8",
                        env_extra={"QEMU_STUB_SELF_EXIT_AFTER": "0.2"})
                finished_epoch = time.time()
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIsNotNone(argv)
                final = dict(line.split("=", 1) for line in
                             (rundir / "qemu-finalization.txt").read_text().splitlines())
                self.assertEqual(final["method"], "already-exited")
                self.assertEqual(final["process_reaped"], "yes")
                self.assertEqual(final["wait_status"], "0")
                self.assertEqual(final["wait_diagnostic"], "none")
                self.assertEqual(self._policy(rundir)["log_bytes_phase"], "final")
                self.assertIn("finalizing early", result.stdout)
                self.assertIn("guest agency unmeasured", result.stdout)
                self.assertNotIn("Sending 'quit'", result.stdout)
                self.assertFalse((rundir / "finder.ppm").exists())
                if mutant:
                    with self.assertRaisesRegex(AssertionError, "recorded launch cap"):
                        self._assert_finalized_before_launch_cap(rundir, finished_epoch)
                else:
                    self.assertGreaterEqual(int(self._policy(rundir)["prelaunch_setup_secs"]), 6)
                    self._assert_finalized_before_launch_cap(rundir, finished_epoch)

    def test_no_quit_keeps_cap_even_if_exact_child_exits(self):
        # Without --quit the rig's timing contract is unchanged, even for a
        # fixture child that exits itself before the terminal deadline.
        with self.fixture_directory() as tmp:
            result, rundir, _ = self._run(
                Path(tmp), args=("--no-probes",), timeout_secs="2",
                quit_at_end=False,
                env_extra={"QEMU_STUB_SELF_EXIT_AFTER": "0.2"})
            finished_epoch = time.time()
            self.assertEqual(result.returncode, 0, result.stderr)
            # The rig anchors the deadline to integer t0_epoch. An invocation
            # started just before the next second boundary can correctly wait
            # only ~1 second of monotonic time for a 2-second absolute stage.
            # Compare to that recorded deadline, not invocation elapsed time.
            self.assertGreaterEqual(
                finished_epoch, int(self._policy(rundir)["t0_epoch"]) + 2)
            self.assertFalse((rundir / "qemu-finalization.txt").exists())

    # ------------------------------------------------------------- log cap

    def test_uncapped_log_is_unbounded_by_the_rig(self):
        """The control for the cap: without --log-cap the rig bounds nothing."""
        with self.fixture_directory() as tmp:
            root = Path(tmp)
            _, rundir, _ = self._run(
                root, args=("--no-probes",),
                env_extra={"QEMU_STUB_SPEW_BYTES": "200000"})
            self.assertGreater((rundir / "qemu.log").stat().st_size, 100000)
            self.assertEqual(self._policy(rundir)["log_cap_bytes"], "none")

    def test_log_cap_bounds_the_file(self):
        with self.fixture_directory() as tmp:
            root = Path(tmp)
            _, rundir, _ = self._run(
                root, args=("--no-probes", "--log-cap", "4096"),
                env_extra={"QEMU_STUB_SPEW_BYTES": "200000"})
            size = (rundir / "qemu.log").stat().st_size
            self.assertLessEqual(size, 4096,
                                 f"qemu.log grew to {size} past the 4096 cap")
            policy = self._policy(rundir)
            self.assertEqual(policy["log_cap_bytes"], "4096")
            self.assertEqual(policy["log_cap_enforcer"], "head-c-on-fifo")
            self.assertEqual(policy["cap_held"], "yes")
            self.assertEqual(policy["log_bytes_phase"], "final")
            # The cap is on the whole file, so the consumer's budget is the cap
            # minus the rig's own pre-launch provenance preamble.
            self.assertEqual(
                int(policy["log_cap_preamble_bytes"])
                + int(policy["log_cap_qemu_budget_bytes"]), 4096)

    def test_log_cap_smaller_than_the_preamble_is_refused(self):
        """A cap the file already exceeds must fail closed, not overshoot."""
        with self.fixture_directory() as tmp:
            root = Path(tmp)
            result, rundir, argv = self._run(
                root, args=("--no-probes", "--log-cap", "8"))
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("provenance preamble", result.stderr)
            self.assertIsNone(argv, "QEMU launched under an unholdable cap")

    def test_log_cap_leaves_no_fifo_behind(self):
        with self.fixture_directory() as tmp:
            root = Path(tmp)
            _, rundir, _ = self._run(
                root, args=("--no-probes", "--log-cap", "4096"),
                env_extra={"QEMU_STUB_SPEW_BYTES": "200000"})
            self.assertFalse((rundir / "qemu.log.fifo").exists())

    def test_malformed_log_cap_refuses_instead_of_running_uncapped(self):
        """A cap reinterpreted as "no cap" is exactly #1231's failure mode."""
        for bad in ("16M", "0", "-1", "abc"):
            with self.subTest(cap=bad), self.fixture_directory() as tmp:
                root = Path(tmp)
                result, _, argv = self._run(root, args=("--log-cap", bad))
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("--log-cap", result.stderr)
                self.assertIsNone(argv, "QEMU was launched despite a bad cap")

    # -------------------------------------------------- defaults unchanged

    def test_default_invocation_records_performed_and_no_cap(self):
        with self.fixture_directory() as tmp:
            root = Path(tmp)
            _, rundir, _ = self._run(root)
            policy = self._policy(rundir)
            self.assertEqual(policy["final_probes"], "performed")
            self.assertEqual(policy["log_cap_bytes"], "none")
            self.assertEqual(policy["log_cap_enforcer"], "none")
            self.assertEqual(policy["cap_held"],
                             "not-applicable-no-cap-requested")
            self.assertFalse((rundir / "qemu.log.fifo").exists())

    def test_policy_names_the_ulimit_disqualification(self):
        """Recorded in the run's own output so it is not re-proposed (#1231)."""
        with self.fixture_directory() as tmp:
            root = Path(tmp)
            _, rundir, _ = self._run(root, args=("--no-probes",))
            self.assertIn("ulimit-f",
                          self._policy(rundir)["log_cap_disqualified"])

    # ------------------------------------------- t0 anchor + screendump series

    def test_t0_anchor_is_emitted_on_stdout_and_in_the_policy(self):
        """#1349: a side-poller's t=33 is not the plugin's t_ms=33000.

        The rig does unbounded pre-launch work (media resolution, and on a derive
        run a multi-GB clone + SHA-256), so the only usable anchor is the LAUNCH
        instant. An agent recovered it by hand off the `QEMU PID:` line; it is
        now stated, both to stdout and in the run's own receipt.
        """
        with self.fixture_directory() as tmp:
            root = Path(tmp)
            result, rundir, argv = self._run(root)
            self.assertIsNotNone(argv, f"QEMU not launched:\n{result.stderr}")
            self.assertIn("QEMU t0:", result.stdout)
            policy = self._policy(rundir)
            t0 = int(policy["t0_epoch"])
            invoked = int(policy["rig_invoked_epoch"])
            setup = int(policy["prelaunch_setup_secs"])
            self.assertGreaterEqual(t0, invoked)
            self.assertEqual(setup, t0 - invoked)
            self.assertIn("QEMU launch", policy["t0_meaning"])
            # The printed epoch must be the recorded one: two anchors that can
            # disagree are worse than one.
            self.assertIn(f"epoch={t0}", result.stdout)

    def test_default_run_takes_exactly_one_screendump_and_says_so(self):
        """The rig's single most misread property (#1349 item 3)."""
        with self.fixture_directory() as tmp:
            root = Path(tmp)
            _, rundir, _ = self._run(root)
            policy = self._policy(rundir)
            self.assertEqual(policy["screendump_at_requested"], "none")
            rows = self._shot_rows(rundir)
            self.assertEqual([r[0] for r in rows], ["finder.ppm"], rows)

    def test_screendump_at_produces_one_indexed_row_per_requested_second(self):
        with self.fixture_directory() as tmp:
            root = Path(tmp)
            result, rundir, argv = self._run(
                root, args=("--screendump-at", "1,2"), timeout_secs="3")
            self.assertIsNotNone(argv, f"QEMU not launched:\n{result.stderr}")
            rows = self._shot_rows(rundir)
            self.assertEqual([r[0] for r in rows],
                             ["screen-t001.ppm", "screen-t002.ppm", "finder.ppm"],
                             rows)
            # Anchored on t0, and ordered: the whole point of the index.
            rel = [int(r[2]) for r in rows]
            self.assertEqual(rel, sorted(rel), rows)
            # The stub monitor accepts `screendump` but writes no file. The index
            # must SAY so rather than imply a frame that does not exist.
            self.assertEqual([r[4] for r in rows], ["no", "no", "no"], rows)
            self.assertEqual(self._policy(rundir)["screendump_at_requested"], "1,2")

    def test_screendump_at_does_not_change_the_ladder_stages(self):
        """A shot must not become a probe stage, nor move one."""
        with self.fixture_directory() as tmp:
            root = Path(tmp)
            _, rundir, _ = self._run(
                root, args=("--screendump-at", "1"), timeout_secs="3")
            probes = (rundir / "probes.txt").read_text(encoding="utf-8")
            self.assertIn("Probes at 3s after launch", probes)
            self.assertNotIn("Probes at 1s after launch", probes)

    def test_screendump_at_past_the_timeout_is_refused_not_silently_late(self):
        with self.fixture_directory() as tmp:
            root = Path(tmp)
            result, rundir, _ = self._run(
                root, args=("--screendump-at", "1,99"), timeout_secs="2")
            self.assertIn("ignoring '99'", result.stdout)
            self.assertEqual([r[0] for r in self._shot_rows(rundir)],
                             ["screen-t001.ppm", "finder.ppm"])

    def test_no_probes_suppresses_the_series_and_its_index(self):
        with self.fixture_directory() as tmp:
            root = Path(tmp)
            _, rundir, _ = self._run(
                root, args=("--no-probes", "--screendump-at", "1"),
                timeout_secs="2")
            self.assertFalse((rundir / "screendumps.txt").exists())
            self.assertFalse((rundir / "screen-t001.ppm").exists())

    def test_probe_block_records_the_measured_time_not_only_the_request(self):
        """Stages are deadlines against t0; the block says when it actually ran.

        Before #1349 the loop summed stage-to-stage sleeps, so a slow stage
        pushed every later one back and nothing in the output said so. A reader
        lining a probe block up against an external clock needs the measured
        second, not the requested one.
        """
        with self.fixture_directory() as tmp:
            root = Path(tmp)
            _, rundir, _ = self._run(root, timeout_secs="2")
            probes = (rundir / "probes.txt").read_text(encoding="utf-8")
            self.assertIn("Probes at 2s after launch", probes)
            self.assertRegex(probes, r"\(actual: t0\+\d+s, t0=\d+\)")

    def test_help_mentions_the_new_flags(self):
        """--help that omits them is how the --ladder '' misreading recurs."""
        result = subprocess.run([str(RIG), "--help"], text=True,
                                capture_output=True, check=False, timeout=120)
        self.assertEqual(result.returncode, 0, result.stderr)
        out = result.stdout
        self.assertIn("--no-probes", out)
        self.assertIn("--log-cap", out)
        self.assertIn("--ram-mib 256|512", out)
        self.assertIn("BOUNDS STAGE TIMING ONLY", out)
        # #1349: both facts a cold reader needs before timing anything.
        self.assertIn("--screendump-at", out)
        self.assertIn("TIME BASE", out)
        self.assertIn("EXACTLY ONE, at --timeout", out)
        self.assertIn("qemu-executable.json", out)
        self.assertIn("old runs remain unknown", out)
        self.assertIn("Receipt write failure refuses launch", out)

    def test_help_does_not_need_the_proprietary_media(self):
        """#1326: --help used to be parsed AFTER the CD-image preflight.

        With no 9.2.1 ISO present the rig tried to BUILD one, wrote nothing to
        stdout and exited 1 -- on every CI runner and every fresh clone. It
        passed on the maintainer's Mac only because a 671 MB cached ISO from an
        earlier run happened to be in /tmp, which is exactly the shape of an
        environment-dependent green. Point the rig at media that cannot exist
        and require help anyway; this fails on any machine if the ordering
        regresses, not only on one without assets.
        """
        with self.fixture_directory() as tmp:
            env = {**os.environ,
                   "CD_IMAGE": os.path.join(tmp, "absent.iso"),
                   "SRC_ISO": os.path.join(tmp, "absent-src.iso"),
                   "NS_QEMU_ASSETS_DIR": os.path.join(tmp, "no-assets")}
            result = subprocess.run([str(RIG), "--help"], text=True,
                                    capture_output=True, check=False, env=env, timeout=120)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn("BOUNDS STAGE TIMING ONLY", result.stdout)
            self.assertNotIn("Building test ISO", result.stderr)


if __name__ == "__main__":
    unittest.main()
