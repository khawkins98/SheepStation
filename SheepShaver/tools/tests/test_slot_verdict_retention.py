#!/usr/bin/env python3
"""Offline contracts for ``ss-slot-boot.sh`` verdict retention.

The wrapper's adjudication (``EXPECT:``/``BOOT-VERDICT:``) has always gone to
stdout only.  A caller who did not capture the terminal could not later prove
what the wrapper decided, so #1158's evidence had to re-derive both verdicts
from ``boot.log`` by hand.  These tests pin the retained ``<RUNDIR>/verdict``
file and, just as importantly, pin that retention stayed *telemetry*: stdout and
every exit status must be exactly what they were before.

No emulator is launched.  A fake binary prints the CPU-emulator banner (#839)
plus whatever markers a case needs, so the whole matrix runs offline.
"""

import os
import stat
import subprocess
import tempfile
import unittest
from pathlib import Path


TOOLS = Path(__file__).resolve().parents[1]
SLOT_BOOT = TOOLS / "core/ss-slot-boot.sh"

# HANG BOUND, not an assertion: only turns a stuck child into a failure instead of a hung
# suite (a fixed 20 s failed at load5 120-190 with nothing wrong). No test here claims
# anything is fast; the one deliberate wrapper timeout (timeout="4") is a fixture input.
HANG_S = 120

# Printed unconditionally right before emulation begins; without it the wrapper
# reports exit 5 (#839) and never reaches adjudication.
BANNER = "PowerPC CPU emulator by verdict-fixture"


class VerdictRetentionCase(unittest.TestCase):
    def _emulator(self, root: Path, body: str) -> Path:
        emulator = root / "fake-emulator"
        emulator.write_text(
            "#!/bin/bash\n"
            f"echo '{BANNER}'\n"
            f"{body}\n",
            encoding="utf-8",
        )
        emulator.chmod(0o755)
        return emulator

    def _run(self, root: Path, *, body: str = "", args=(), timeout="0"):
        template = root / "t.prefs"
        if not template.exists():
            template.write_text("machine newworld\n", encoding="utf-8")
        emulator = self._emulator(root, body)
        result = subprocess.run(
            [str(SLOT_BOOT), "--slot", "0", "--timeout", timeout,
             "--binary", str(emulator), "--prefs", str(template), *args],
            text=True, capture_output=True, check=False,
            # A private host-lease root: ss-slot-boot.sh waits on $NS_HOST_EXCLUSIVE_ROOT/lock
            # (default /tmp/ss-host-exclusive) on every real launch, so without this a
            # case queues behind another agent's --exclusive boot (#2953's class).
            env={**os.environ, "NS_SLOTS_ROOT": str(root / "slots"),
                 "NS_HOST_EXCLUSIVE_ROOT": str(root / "host-exclusive"),
                 "NS_HOST_EXCLUSIVE_TOKEN": ""},
            timeout=HANG_S,
        )
        provenance = [ln for ln in result.stdout.splitlines()
                      if ln.startswith("SLOT=")]
        self.assertTrue(provenance, f"no SLOT= line (exit={result.returncode}):\n{result.stdout}\n{result.stderr}")
        fields = dict(part.split("=", 1) for part in provenance[-1].split())
        return result, Path(fields["RUNDIR"])

    @staticmethod
    def _parse(rundir: Path):
        """Return (list_of_(key,value), raw_text) for the retained verdict."""
        raw = (rundir / "verdict").read_text(encoding="utf-8")
        pairs = [tuple(ln.split("=", 1)) for ln in raw.splitlines() if "=" in ln]
        return pairs, raw

    def _value(self, rundir: Path, key: str) -> str:
        pairs, _ = self._parse(rundir)
        values = [v for k, v in pairs if k == key]
        self.assertEqual(len(values), 1, f"expected exactly one {key}= line")
        return values[0]

    def _values(self, rundir: Path, key: str):
        pairs, _ = self._parse(rundir)
        return [v for k, v in pairs if k == key]

    # ---------------------------------------------------------------- verdicts

    def test_pass_is_retained_with_exit_zero(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            result, rundir = self._run(
                root, body="echo '[READY] settled'",
                args=["--expect", "[READY] settled"])
            self.assertEqual(result.returncode, 0)
            self.assertEqual(self._value(rundir, "verdict"), "PASS")
            self.assertEqual(self._value(rundir, "exit"), "0")
            self.assertEqual(self._value(rundir, "expect_total"), "1")
            self.assertEqual(self._value(rundir, "expect_hit"), "1")

    def test_fail_is_retained_with_exit_three(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            result, rundir = self._run(
                root, args=["--expect", "[READY] settled"])
            self.assertEqual(result.returncode, 3)
            self.assertEqual(self._value(rundir, "verdict"), "FAIL")
            self.assertEqual(self._value(rundir, "exit"), "3")
            self.assertEqual(self._value(rundir, "expect_hit"), "0")
            self.assertIn("line=EXPECT-MISS: [READY] settled",
                          self._parse(rundir)[1])

    def test_inconclusive_when_absent_has_no_liveness_control(self):
        """--absent with no --reached is the vacuous-pass trap TRUTH-PROTOCOL
        Mechanism 1 exists to catch; the retained file must say so."""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            result, rundir = self._run(root, args=["--absent", "[FATAL]"])
            self.assertEqual(result.returncode, 4)
            self.assertEqual(self._value(rundir, "verdict"), "INCONCLUSIVE")
            self.assertEqual(self._value(rundir, "exit"), "4")
            self.assertEqual(self._value(rundir, "reached_total"), "0")
            self.assertIn("INCONCLUSIVE-CAUSE", self._parse(rundir)[1])

    def test_inconclusive_when_liveness_control_was_not_reached(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            result, rundir = self._run(
                root,
                args=["--absent", "[FATAL]", "--reached", "[DR68K] first"])
            self.assertEqual(result.returncode, 4)
            self.assertEqual(self._value(rundir, "verdict"), "INCONCLUSIVE")
            self.assertEqual(self._value(rundir, "reached_total"), "1")
            self.assertEqual(self._value(rundir, "reached_hit"), "0")
            self.assertIn("line=REACHED-MISS: [DR68K] first",
                          self._parse(rundir)[1])

    def test_timed_out_run_with_markers_still_retains_pass(self):
        """A timed-out diagnostic boot whose log has the markers is a PASS; the
        retained exit must be the verdict's 0, not the timeout's status."""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            # The timeout must FIRE here (that is the case under test), so the run
            # lasts the whole window. 1 s was not enough on a loaded shared host: the
            # stub had not echoed the marker before the kill, and the run read FAIL
            # (rc 3). Flaked twice in `tools` gates and 2/5 on clean main,
            # 2026-09-30. 4 s keeps the case, at +3 s of test time.
            result, rundir = self._run(
                root, body="echo '[READY] settled'; sleep 30",
                args=["--expect", "[READY] settled"], timeout="4")
            self.assertEqual(result.returncode, 0)
            self.assertIn("TIMED_OUT=1", result.stdout)
            self.assertEqual(self._value(rundir, "verdict"), "PASS")
            self.assertEqual(self._value(rundir, "exit"), "0")

    def test_no_assertions_retains_verdict_none(self):
        """Absent a verdict file a reader cannot tell 'nothing was asserted'
        from 'retention broke'.  NONE is that distinction."""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            result, rundir = self._run(root)
            self.assertEqual(result.returncode, 0)
            self.assertEqual(self._value(rundir, "verdict"), "NONE")
            self.assertEqual(self._value(rundir, "exit"), "0")
            # Nothing was adjudicated, so no adjudication line may be invented.
            self.assertEqual(self._values(rundir, "line"), [])
            self.assertNotIn("BOOT-VERDICT", self._parse(rundir)[1])

    # ------------------------------------------------------------- properties

    def test_retained_lines_match_stdout_byte_for_byte(self):
        """Retention must copy the adjudication, never paraphrase it -- and must
        not capture the SLOT=/EXIT= provenance line or emulator output."""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            result, rundir = self._run(
                root, body="echo '[READY] settled'",
                args=["--expect", "[READY] settled;;[MISSING] marker"])
            stdout_adjudication = [
                ln for ln in result.stdout.splitlines()
                if ln.startswith(("EXPECT:", "EXPECT-MISS:", "ABSENT-HIT:",
                                  "REACHED-MISS:", "BOOT-VERDICT:",
                                  "INCONCLUSIVE-CAUSE:"))
            ]
            self.assertEqual(self._values(rundir, "line"), stdout_adjudication)
            raw = self._parse(rundir)[1]
            self.assertNotIn("SLOT=", raw)
            self.assertNotIn(BANNER, raw)

    def test_every_adjudicated_pattern_is_persisted_verbatim(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _, rundir = self._run(
                root, body="echo '[DR68K] first'; echo '[FATAL] boom'",
                args=["--expect", "[SYSV] osVersion=0x09;;[READY]",
                      "--absent", "[FATAL] boom",
                      "--reached", "[DR68K] first"])
            self.assertEqual(self._values(rundir, "expect_pattern"),
                             ["[SYSV] osVersion=0x09", "[READY]"])
            self.assertEqual(self._values(rundir, "absent_pattern"),
                             ["[FATAL] boom"])
            self.assertEqual(self._values(rundir, "reached_pattern"),
                             ["[DR68K] first"])

    def test_verdict_file_is_written_exactly_once(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _, rundir = self._run(
                root, body="echo '[READY] settled'",
                args=["--expect", "[READY] settled"])
            pairs, _ = self._parse(rundir)
            self.assertEqual([k for k, _ in pairs].count("schema"), 1)
            self.assertEqual([k for k, _ in pairs].count("verdict"), 1)
            self.assertEqual([k for k, _ in pairs].count("exit"), 1)
            # The rename is atomic, so no partial temp file may survive.
            self.assertEqual(sorted(p.name for p in rundir.glob(".verdict.*")), [])

    def test_unwritable_rundir_never_changes_stdout_or_exit(self):
        """Telemetry must fail soft.  The fake emulator drops write permission on
        its own run directory (delivered as HOME) after the markers are logged,
        so the verdict write fails while everything before it succeeded."""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            result, rundir = self._run(
                root,
                body="echo '[READY] settled'\nchmod 500 \"$HOME\"",
                args=["--expect", "[READY] settled"])
            try:
                self.assertEqual(result.returncode, 0,
                                 f"stderr:\n{result.stderr}")
                self.assertIn("BOOT-VERDICT: PASS", result.stdout)
                self.assertFalse((rundir / "verdict").exists())
                self.assertEqual(sorted(rundir.glob(".verdict.*")), [])
                # A soft failure must not add stderr a caller might parse.
                self.assertNotIn("verdict", result.stderr.lower())
            finally:
                rundir.chmod(stat.S_IRWXU)


class LeaseSnapshotCase(unittest.TestCase):
    """Completed lease custody is independent of the later boot adjudication."""

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.slots = self.root / "slots"
        self.lease = self.slots / "slot0" / "lease"
        self.prefs = self.root / "template.prefs"
        self.prefs.write_text("machine newworld\n", encoding="utf-8")
        self.env = {
            **os.environ,
            "NS_SLOTS_ROOT": str(self.slots),
            "NS_HOST_EXCLUSIVE_ROOT": str(self.root / "host-exclusive"),
            "NS_HOST_EXCLUSIVE_TOKEN": "",
            "NS_BOOT_LOCK_ROOT": str(self.root / "boot-lock"),
        }
        self.fake = self.root / "fake-emulator"
        self.fake.write_text(
            "#!/bin/bash\necho 'PowerPC CPU emulator by lease-fixture'\n",
            encoding="utf-8",
        )
        self.fake.chmod(0o755)

    def command(self, *args):
        return [str(SLOT_BOOT), "--slot", "0", "--timeout", "0",
                "--binary", str(self.fake), "--prefs", str(self.prefs), *args]

    def run_wrapper(self, *args):
        return subprocess.run(self.command(*args), text=True, capture_output=True,
                              env=self.env, timeout=HANG_S)

    @staticmethod
    def fields(path):
        return dict(line.split("=", 1) for line in path.read_text().splitlines())

    def assert_snapshot(self, status, *, launched):
        live = self.fields(self.lease)
        run = Path(live["rundir"])
        snapshot = run / "lease.snapshot"
        self.assertEqual(snapshot.read_bytes(), self.lease.read_bytes())
        self.assertEqual(live["exit_status"], status)
        self.assertGreaterEqual(int(live["end"]), int(live["start"]))
        self.assertTrue(live["wrapper_pid"].isdigit())
        self.assertEqual(live["rundir"], str(run))
        self.assertEqual("emu_pid" in live, launched)
        self.assertFalse((self.lease.parent / "lock").exists())
        self.assertEqual(list(run.glob(".lease.snapshot.*")), [])
        return snapshot

    def test_completed_snapshot_precedes_unlock_and_survives_slot_reuse(self):
        # Observe the actual unlock syscall boundary without adding a production
        # hook. A missing/partial snapshot fails the shim's explicit receipt.
        bin_dir = self.root / "bin"
        bin_dir.mkdir()
        receipt = self.root / "unlock-observed"
        shim = bin_dir / "rmdir"
        shim.write_text(
            "#!/bin/bash\n"
            f"lease='{self.lease}'\n"
            'run=$(sed -n "s/^rundir=//p" "$lease")\n'
            'cmp "$lease" "$run/lease.snapshot" && '
            f"echo completed >> '{receipt}'\n"
            'exec /bin/rmdir "$@"\n', encoding="utf-8")
        shim.chmod(0o755)
        self.env["PATH"] = str(bin_dir) + os.pathsep + os.environ["PATH"]
        first = self.run_wrapper("--label", "first", "--retain-to", str(self.root / "retained"))
        self.assertEqual(first.returncode, 0, first.stderr)
        snapshot = self.assert_snapshot("0", launched=True)
        original = snapshot.read_bytes()
        self.assertEqual(self.fields(snapshot)["label"], "first")
        self.assertEqual((self.root / "retained" / snapshot.parent.name /
                          "lease.snapshot").read_bytes(), original)
        second = self.run_wrapper("--label", "second")
        self.assertEqual(second.returncode, 0, second.stderr)
        self.assert_snapshot("0", launched=True)
        self.assertEqual(self.fields(self.lease)["label"], "second")
        self.assertNotEqual(self.fields(self.lease)["rundir"], str(snapshot.parent))
        self.assertEqual(snapshot.read_bytes(), original)
        self.assertEqual(receipt.read_text().splitlines(), ["completed", "completed"])

    def test_preexec_refusal_retains_status_without_emulator_identity(self):
        result = self.run_wrapper("--chrp-transition-pre-identity", str(self.root / "pre.json"),
                                  "--chrp-transition-elf", str(self.root / "absent.elf"))
        self.assertEqual(result.returncode, 2, result.stderr)
        snapshot = self.assert_snapshot("preexec-identity-failed", launched=False)
        self.assertFalse((snapshot.parent / "verdict").exists())
        self.assertFalse((snapshot.parent / "boot.log").exists())

    def test_interruption_retains_interrupted_not_success(self):
        import time
        self.fake.write_text(
            "#!/bin/bash\ntrap 'exit 0' TERM\n"
            "echo 'PowerPC CPU emulator by lease-fixture'\n"
            "while :; do sleep 0.1; done\n", encoding="utf-8")
        self.env["NS_SLOT_DUMP_GRACE"] = "1"
        process = subprocess.Popen(self.command("--grace", "1"),
                                   text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                   env=self.env)
        try:
            deadline = time.monotonic() + HANG_S
            while time.monotonic() < deadline:
                if self.lease.exists() and "emu_pid" in self.fields(self.lease):
                    run = Path(self.fields(self.lease)["rundir"])
                    if (run / "boot.log").exists() and BANNER.split(" by")[0] in (run / "boot.log").read_text():
                        break
                time.sleep(0.02)
            else:
                self.fail("exact lease/child liveness was not published")
            process.terminate()
            _, stderr = process.communicate(timeout=HANG_S)
            self.assertEqual(process.returncode, 130, stderr)
            snapshot = self.assert_snapshot("interrupted", launched=True)
            self.assertFalse((snapshot.parent / "verdict").exists())
        finally:
            if process.poll() is None:
                process.terminate()
                process.communicate(timeout=HANG_S)

    def test_dry_run_has_no_completed_snapshot_or_shared_lease(self):
        run = self.root / "dry"
        result = self.run_wrapper("--dry-run=" + str(run))
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(self.fields(run / "lease")["dry_run"], "1")
        self.assertNotIn("end", self.fields(run / "lease"))
        self.assertFalse((run / "lease.snapshot").exists())
        self.assertFalse(self.slots.exists())

    def test_changed_lock_or_run_identity_is_never_completed_or_adopted(self):
        # The fake child substitutes one field at a time, then saves the exact
        # foreign bytes. Cleanup must neither append status nor snapshot them.
        for key in ("lock-owner", "wrapper_pid", "start", "rundir", "emu_pid"):
            with self.subTest(key=key):
                saved = self.root / "foreign-lease"
                observed_run = self.root / "observed-run"
                self.fake.write_text(
                    "#!/usr/bin/env python3\n"
                    "import os, time\nfrom pathlib import Path\n"
                    "print('PowerPC CPU emulator by lease-fixture', flush=True)\n"
                    "run = Path(os.environ['HOME'])\n"
                    f"Path({str(observed_run)!r}).write_text(str(run))\n"
                    "lease = run.parent.parent / 'lease'\n"
                    f"deadline = time.monotonic() + {HANG_S}\n"
                    "while True:\n"
                    "    fields = dict(line.split('=', 1) for line in lease.read_text().splitlines())\n"
                    "    if fields.get('emu_pid') == str(os.getpid()) and fields.get('emu_start'):\n"
                    "        break\n"
                    "    if time.monotonic() >= deadline:\n"
                    "        raise RuntimeError('exact child identity not published')\n"
                    "    time.sleep(0.01)\n"
                    f"key = {key!r}\n"
                    "if key == 'lock-owner':\n"
                    "    (lease.parent / 'lock' / 'wrapper_pid').write_text('99999999\\n')\n"
                    "else:\n"
                    "    lines = lease.read_text().splitlines()\n"
                    "    lease.write_text('\\n'.join(key + '=successor' if line.startswith(key + '=') "
                    "else line for line in lines) + '\\n')\n"
                    f"Path({str(saved)!r}).write_bytes(lease.read_bytes())\n",
                    encoding="utf-8")
                result = self.run_wrapper()
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(self.lease.read_bytes(), saved.read_bytes())
                run = Path(observed_run.read_text())
                self.assertFalse((run / "lease.snapshot").exists())
                if key == "lock-owner":
                    self.assertEqual((self.lease.parent / "lock" / "wrapper_pid").read_text(),
                                     "99999999\n")
                    (self.lease.parent / "lock" / "wrapper_pid").unlink()
                    (self.lease.parent / "lock").rmdir()

    def test_foreign_private_copy_is_refused_before_snapshot_publication(self):
        bin_dir = self.root / "bin"
        bin_dir.mkdir()
        receipt = self.root / "copy-tampered"
        shim = bin_dir / "cp"
        shim.write_text(
            "#!/bin/bash\n/bin/cp \"$@\" || exit $?\n"
            'last="${!#}"\n'
            'case "$last" in */.lease.snapshot.*.tmp)\n'
            '    sed "s/^wrapper_pid=.*/wrapper_pid=successor/" "$last" > "$last.changed"\n'
            '    /bin/mv "$last.changed" "$last"\n'
            f"    echo tampered > '{receipt}' ;;\n"
            'esac\n', encoding="utf-8")
        shim.chmod(0o755)
        self.env["PATH"] = str(bin_dir) + os.pathsep + os.environ["PATH"]
        result = self.run_wrapper()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(receipt.read_text(), "tampered\n")
        record = self.fields(self.lease)
        self.assertEqual(record["exit_status"], "0")
        run = Path(record["rundir"])
        self.assertFalse((run / "lease.snapshot").exists())
        self.assertEqual(list(run.glob(".lease.snapshot.*")), [])
        self.assertFalse((self.lease.parent / "lock").exists())

    def test_snapshot_write_failure_preserves_exit_and_live_lease_completion(self):
        self.fake.write_text(
            "#!/bin/bash\necho 'PowerPC CPU emulator by lease-fixture'\n"
            'mkdir "$HOME/lease.snapshot"\nchmod 500 "$HOME"\n', encoding="utf-8")
        result = self.run_wrapper()
        try:
            self.assertEqual(result.returncode, 0, result.stderr)
            record = self.fields(self.lease)
            self.assertEqual(record["exit_status"], "0")
            self.assertIn("end", record)
            run = Path(record["rundir"])
            self.assertFalse((run / "lease.snapshot").is_file())
            self.assertFalse((self.lease.parent / "lock").exists())
            self.assertEqual(list(run.glob(".lease.snapshot.*")), [])
        finally:
            Path(self.fields(self.lease)["rundir"]).chmod(0o700)
        self.fake.write_text("#!/bin/bash\necho 'PowerPC CPU emulator by lease-fixture'\n",
                             encoding="utf-8")
        recovered = self.run_wrapper()
        self.assertEqual(recovered.returncode, 0, recovered.stderr)
        self.assert_snapshot("0", launched=True)

    def test_argument_refusal_creates_no_run_receipt(self):
        result = self.run_wrapper("--chrp-transition-pre-identity", str(self.root / "pre.json"))
        self.assertEqual(result.returncode, 2, result.stderr)
        self.assertFalse(self.slots.exists())


if __name__ == "__main__":
    unittest.main()
