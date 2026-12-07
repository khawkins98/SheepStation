#!/usr/bin/env python3
"""Offline refusal and progress tests for ss-shortboot.py (#1164)."""

import importlib.util
import json
import os
import signal
import subprocess
import sys
import time
from pathlib import Path
import tempfile
import unittest
from unittest import mock

SCRIPT = Path(__file__).resolve().parents[1] / "SheepShaver" / "tools" / "ss-shortboot.py"
spec = importlib.util.spec_from_file_location("shortboot", SCRIPT)
shortboot = importlib.util.module_from_spec(spec)
spec.loader.exec_module(shortboot)


class ShortBootTest(unittest.TestCase):
    def test_missing_vm_record_requires_distinct_default_arm(self):
        absent = {"vm_record": None, "vm_on": None,
                  "verdict": "NO RECORD -> guest default applies"}
        self.assertTrue(shortboot.vm_record_matches("default-on", absent))
        self.assertFalse(shortboot.vm_record_matches("on", absent))
        self.assertFalse(shortboot.vm_record_matches("off", absent))
        self.assertFalse(shortboot.vm_record_matches("default-on", {"vm_on": True}))

    def test_lease_requires_matching_live_owner_label_run_and_binary(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            slot = root / "slot0"
            rundir = slot / "runs" / "run"
            rundir.mkdir(parents=True)
            (slot / "lock").mkdir()
            (slot / "lock" / "wrapper_pid").write_text("42\n")
            (slot / "lease").write_text(
                f"slot=0\nwrapper_pid=42\nlabel=A\nstart=100\nrundir={rundir}\n"
                "binary=/bin/echo\nemu_pid=77\n")
            (rundir / "launch").write_text("dry_run=0\nlabel=A\nbinary=/bin/echo\n")
            with mock.patch.object(shortboot.os, "kill") as kill:
                self.assertIsNotNone(shortboot.live_lease(root, 42, "A", 100))
                kill.assert_called_with(77, 0)
                self.assertIsNone(shortboot.live_lease(root, 42, "B", 100))
                self.assertIsNone(shortboot.live_lease(root, 42, "A", 101))
                (slot / "lock" / "wrapper_pid").write_text("43\n")
                self.assertIsNone(shortboot.live_lease(root, 42, "A", 100))
                (slot / "lock" / "wrapper_pid").write_text("42\n")
                (rundir / "launch").write_text("dry_run=1\nlabel=A\nbinary=/bin/echo\n")
                self.assertIsNone(shortboot.live_lease(root, 42, "A", 100))

    def test_lease_refuses_missing_or_dead_emulator_pid(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            slot = root / "slot0"
            rundir = slot / "runs" / "run"
            rundir.mkdir(parents=True)
            (slot / "lock").mkdir()
            (slot / "lock" / "wrapper_pid").write_text("42\n")
            (rundir / "launch").write_text("dry_run=0\nlabel=A\nbinary=/bin/echo\n")
            base = f"slot=0\nwrapper_pid=42\nlabel=A\nstart=100\nrundir={rundir}\nbinary=/bin/echo\n"
            (slot / "lease").write_text(base)
            self.assertIsNone(shortboot.live_lease(root, 42, "A", 100))
            (slot / "lease").write_text(base + "emu_pid=77\n")
            with mock.patch.object(shortboot.os, "kill", side_effect=ProcessLookupError):
                self.assertIsNone(shortboot.live_lease(root, 42, "A", 100))

    def test_landmarks_are_guest_records_not_counter_lines(self):
        with tempfile.TemporaryDirectory() as temp:
            log = Path(temp) / "boot.log"
            log.write_text("[IJIT-ROUTE] cache_hits=999\n"
                           "[NW-VM-SHADOW] INSTALLED selector=56\n"
                           "[SYSV] osVersion=0x0922 (9.2.2)\n"
                           "[READY] desktop settled partial")
            seen, observations = {}, []
            offset, published = shortboot.scan_log(log, 0, seen, observations, 12.0)
            self.assertTrue(published)
            self.assertEqual(list(seen), ["vm_shadow", "sysv"])
            self.assertLess(offset, log.stat().st_size)
            self.assertEqual(observations[-1]["observed_s"], 12.0)
            with log.open("a") as stream:
                stream.write("\n")
            offset, _ = shortboot.scan_log(log, offset, seen, observations, 13.0)
            self.assertEqual(offset, log.stat().st_size)
            self.assertEqual(list(seen), ["vm_shadow", "sysv", "ready"])

    def test_boot_phase_signal_is_one_shot_and_censored_at_timeout(self):
        with tempfile.TemporaryDirectory() as temp:
            log = Path(temp) / "boot.log"
            log.write_text("[NW-PROG nk-stage] program_max=8\n"
                           "[BOOT-PHASE] name=dr68k_first_instruction monotonic_ns=100\n"
                           "[BOOT-PHASE] name=boot_volume_read_request monotonic_ns=200\n")
            phases = {"seen": set(), "events": [], "errors": []}
            shortboot.scan_log(log, 0, {}, [], 120, phases)
            progress = {"events": phases["events"], "errors": phases["errors"]}
            shortboot.finalize_phase_progress(progress, "RECORDED", "0 (timed out)", 122.5)
            self.assertEqual([event["name"] for event in progress["events"]],
                             ["dr68k_first_instruction", "boot_volume_read_request"])
            self.assertEqual(progress["status"], "CENSORED_AT_DEADLINE")
            self.assertEqual(progress["last"], "boot_volume_read_request")
            self.assertEqual(progress["censored_at_s"], 122.5)

    def test_phase_refuses_no_witness_duplicate_or_early_stop(self):
        with tempfile.TemporaryDirectory() as temp:
            log = Path(temp) / "boot.log"
            phases = {"seen": set(), "events": [], "errors": []}
            log.write_text("[BOOT-PHASE] name=dr68k_first_instruction monotonic_ns=100\n"
                           "[BOOT-PHASE] name=dr68k_first_instruction monotonic_ns=101\n")
            shortboot.scan_log(log, 0, {}, [], 10, phases)
            progress = {"events": phases["events"], "errors": phases["errors"]}
            shortboot.finalize_phase_progress(progress, "RECORDED", "0 (timed out)", 120)
            self.assertEqual(progress["status"], "UNMEASURED_PHASE_WITNESS")
            empty = {"events": [], "errors": []}
            shortboot.finalize_phase_progress(empty, "RECORDED", "0 (timed out)", 120)
            self.assertEqual(empty["status"], "UNMEASURED_PHASE_WITNESS")
            one = {"events": phases["events"], "errors": []}
            shortboot.finalize_phase_progress(one, "RECORDED", "1", 30)
            self.assertEqual(one["status"], "STOPPED_BEFORE_FINDER")


class ShortBootAdmissionTest(unittest.TestCase):
    """Real helper + controller, private lock roots, executable no-guest wrapper."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name).resolve()
        self.env = {**os.environ, "NS_BOOT_ADMITTED": "",
                    "NS_BOOT_LOCK_ROOT": str(self.root / "lock"),
                    "NS_BOOT_SHARED_ROOT": str(self.root / "shared"),
                    "NS_HOST_EXCLUSIVE_ROOT": str(self.root / "hostx"),
                    "NS_BOOT_LOCK_RECLAIMS": str(self.root / "reclaims"),
                    "NS_BOOT_LOCK_GRACE_S": "0", "NS_BOOT_LOCK_POLL_S": "0.05",
                    "NS_SLOTS_ROOT": str(self.root / "slots")}
        self.procs = []
        self.wrapper = self.root / "wrapper.py"
        self.wrapper.write_text("#!" + sys.executable + "\n" + r'''
import json, os, pathlib, sys, time
root = pathlib.Path(__file__).parent
(root / "started").write_text(str(os.getpid()))
assert os.environ["NS_BOOT_ADMITTED"] == "exclusive"
if any(a.startswith("--dry-run=") for a in sys.argv):
    out = pathlib.Path(next(a.split("=", 1)[1] for a in sys.argv if a.startswith("--dry-run=")))
    out.mkdir(); (out / "launch").write_text("dry_run=1\n")
    sys.exit(0)
slot = root / "slots" / "slot0"
run = slot / "runs" / "fixture"
run.mkdir(parents=True); (slot / "lock").mkdir()
pid = os.getpid()
(slot / "lock" / "wrapper_pid").write_text(str(pid))
binary = sys.argv[sys.argv.index("--binary") + 1]
label = sys.argv[sys.argv.index("--label") + 1]
clone = run / "clone"; clone.write_text("private fixture")
lease = f"slot=0\nwrapper_pid={pid}\nemu_pid={pid}\nlabel={label}\nstart={int(time.time())}\nrundir={run}\nbinary={binary}\nata_clone_source={root / 'ata'}\nata_clone_path={clone}\n"
(slot / "lease").write_text(lease)
(run / "launch").write_text(f"label={label}\ndry_run=0\nbinary={binary}\ngit_head=fixture\n")
(run / "boot.log").write_text("[NW-VM-SHADOW] INSTALLED fixture\n[SYSV] osVersion=0x0922\n")
end = time.monotonic() + 12
while not (root / "release").exists() and time.monotonic() < end:
    time.sleep(.05)
(slot / "lease").write_text(lease + "exit_status=0 (timed out)\n")
(root / "finished").write_text("done")
''')
        self.wrapper.chmod(0o755)
        (self.root / "ata").write_text("fixture")
        vm = self.root / "vm.py"
        vm.write_text("print(" + repr(json.dumps({"vm_on": True, "verdict": "fixture"})) + ")\n")
        load = self.root / "load.sh"
        load.write_text('#!/bin/sh\nif [ "$1" = monitor ]; then exec sleep 15; fi\nexit 0\n')
        load.chmod(0o755)
        self.entry = self.root / "entry.py"
        self.entry.write_text(
            f"import importlib.util, pathlib\ns = importlib.util.spec_from_file_location('runner', {str(SCRIPT)!r})\n"
            "m = importlib.util.module_from_spec(s); s.loader.exec_module(m)\n"
            f"m.SLOT_BOOT = pathlib.Path({str(self.wrapper)!r})\n"
            f"m.VM_RECORD = pathlib.Path({str(vm)!r})\n"
            f"m.LOADGATE = pathlib.Path({str(load)!r})\n"
            "original_scan = m.scan_log\n"
            "def scan(*a, **k):\n"
            "    result = original_scan(*a, **k)\n"
            f"    pathlib.Path({str(self.root / 'observed')!r}).touch()\n"
            "    return result\n"
            "m.scan_log = scan\n"
            "import os\n"
            "if os.environ.get('FIXTURE_OBSERVER_ERROR'):\n"
            "    def fail(*a): raise RuntimeError('fixture observer failure')\n"
            "    m.live_lease = fail\n"
            "import sys\nsys.exit(m.main())\n")

    def tearDown(self):
        (self.root / "release").touch()
        for proc in self.procs:
            if proc.poll() is None:
                proc.terminate()
            proc.wait(timeout=20)
            for stream in (proc.stdin, proc.stdout, proc.stderr):
                if stream is not None:
                    stream.close()
        self.tmp.cleanup()

    def wait_for(self, predicate):
        end = time.monotonic() + 8
        while time.monotonic() < end:
            if predicate():
                return
            time.sleep(.03)
        self.fail("fixture boundary not reached")

    def start(self, wait=5, extra=()):
        proc = subprocess.Popen(
            [sys.executable, str(self.entry), "--binary", str(self.wrapper),
             "--ata-image", str(self.root / "ata"), "--expected-vm", "on",
             "--out", str(self.root / "out"), "--label", "fixture",
             "--timeout", "2", "--boot-wait", str(wait), *extra],
            env=self.env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        self.procs.append(proc)
        return proc

    def owner(self, directory, live=True):
        directory.mkdir(parents=True)
        # A sibling owner cannot be mistaken for inherited ancestor admission.
        proc = subprocess.Popen(["sleep", "30"])
        self.procs.append(proc)
        if not live:
            proc.terminate(); proc.wait(timeout=30)
        text = f"pid={proc.pid}\nmode=exclusive\npurpose=foreign\n"
        (directory / "owner").write_text(text)
        return proc, text

    def result(self):
        return json.loads((self.root / "out" / "shortboot.json").read_text())

    def test_live_exclusive_queues_then_records_exact_run(self):
        owner, text = self.owner(self.root / "lock")
        proc = self.start()
        log = self.root / "out" / "admission.log"
        self.wait_for(lambda: log.exists() and "waiting for" in log.read_text())
        self.assertFalse((self.root / "started").exists())
        self.assertEqual((self.root / "lock" / "owner").read_text(), text)
        owner.terminate(); owner.wait(timeout=30)
        self.wait_for(lambda: (self.root / "started").exists())
        self.wait_for(lambda: (self.root / "observed").exists())
        (self.root / "release").touch()
        self.assertEqual(proc.wait(10), 0, proc.stderr.read())
        result = self.result()
        self.assertEqual(result["status"], "RECORDED")
        self.assertEqual(result["lease"]["wrapper_pid"], (self.root / "started").read_text())
        self.assertEqual(result["landmarks"].keys(), {"vm_shadow", "sysv"})
        self.assertEqual(result["arm"]["binary_sha256"], result["binary_sha256_end"])
        self.assertEqual(result["load_pre_rc"], 0)
        self.assertEqual(result["load_report_rc"], 0)
        self.assertFalse((self.root / "lock").exists())

    def test_live_owner_timeout_never_launches_or_steals(self):
        _, text = self.owner(self.root / "lock")
        proc = self.start(wait=0)
        self.assertEqual(proc.wait(8), 3)
        self.assertFalse((self.root / "started").exists())
        self.assertEqual((self.root / "lock" / "owner").read_text(), text)
        self.assertIn("helper rc=3", self.result()["error"])

    def test_shared_token_drains_before_wrapper_start(self):
        owner, text = self.owner(self.root / "shared" / "token0")
        proc = self.start()
        log = self.root / "out" / "admission.log"
        self.wait_for(lambda: log.exists() and "draining" in log.read_text())
        self.assertFalse((self.root / "started").exists())
        self.assertEqual((self.root / "shared" / "token0" / "owner").read_text(), text)
        owner.terminate(); owner.wait(timeout=30)
        self.wait_for(lambda: (self.root / "started").exists())
        (self.root / "release").touch()
        proc.wait(10)
        self.assertFalse((self.root / "lock").exists())

    def test_dead_owner_reclaimed_by_helper(self):
        self.owner(self.root / "lock", live=False)
        proc = self.start()
        self.wait_for(lambda: (self.root / "started").exists())
        self.assertIn("state=DEAD", (self.root / "reclaims").read_text())
        (self.root / "release").touch(); proc.wait(10)
        self.assertFalse((self.root / "lock").exists())

    def test_fresh_ownerless_refused_and_old_ownerless_reclaimed(self):
        lock = self.root / "lock"; lock.mkdir()
        proc = self.start(wait=0)
        self.assertEqual(proc.wait(8), 3)
        self.assertTrue(lock.exists())
        self.assertFalse((self.root / "started").exists())
        import shutil
        shutil.rmtree(self.root / "out")
        os.utime(lock, (1, 1))
        proc = self.start()
        self.wait_for(lambda: (self.root / "started").exists())
        self.assertIn("state=UNATTRIBUTED-OLD", (self.root / "reclaims").read_text())
        (self.root / "release").touch(); proc.wait(10)

    def test_sigterm_retains_admission_until_wrapper_finishes(self):
        proc = self.start()
        self.wait_for(lambda: (self.root / "started").exists())
        self.wait_for(lambda: (self.root / "lock" / "owner").exists())
        owner = (self.root / "lock" / "owner").read_text()
        proc.send_signal(signal.SIGTERM)
        time.sleep(.3)
        proc.send_signal(signal.SIGTERM)
        self.assertIsNone(proc.poll())
        self.assertEqual((self.root / "lock" / "owner").read_text(), owner)
        self.assertFalse((self.root / "finished").exists())
        (self.root / "release").touch()
        self.assertEqual(proc.wait(10), 3)
        self.assertTrue((self.root / "finished").exists())
        self.assertFalse((self.root / "lock").exists())
        self.assertIn("interrupted", self.result()["error"])

    def test_controller_sigkill_does_not_unlock_live_wrapper(self):
        proc = self.start()
        self.wait_for(lambda: (self.root / "started").exists())
        owner = shortboot.record(self.root / "lock" / "owner")
        proc.kill(); proc.wait(timeout=30)
        os.kill(int(owner["pid"]), 0)
        self.assertTrue((self.root / "lock").exists())
        self.assertFalse((self.root / "finished").exists())
        (self.root / "release").touch()
        self.wait_for(lambda: (self.root / "finished").exists())
        self.wait_for(lambda: not (self.root / "lock").exists())
        # SIGKILL cannot run controller finally or guarantee a JSON receipt.
        self.assertFalse((self.root / "out" / "shortboot.json").exists())

    def test_observer_error_waits_for_owned_wrapper(self):
        self.env["FIXTURE_OBSERVER_ERROR"] = "1"
        proc = self.start()
        self.wait_for(lambda: (self.root / "started").exists())
        time.sleep(.3)
        self.assertIsNone(proc.poll())
        self.assertTrue((self.root / "lock").exists())
        (self.root / "release").touch()
        self.assertEqual(proc.wait(10), 3)
        self.assertIn("fixture observer failure", self.result()["error"])
        self.assertTrue((self.root / "finished").exists())
        self.assertFalse((self.root / "lock").exists())

    def test_interrupted_queue_preserves_foreign_owner(self):
        _, text = self.owner(self.root / "lock")
        proc = self.start()
        log = self.root / "out" / "admission.log"
        self.wait_for(lambda: log.exists() and "waiting for" in log.read_text())
        proc.send_signal(signal.SIGINT)
        self.assertEqual(proc.wait(8), 3)
        self.assertEqual((self.root / "lock" / "owner").read_text(), text)
        self.assertFalse((self.root / "started").exists())

    def test_live_benchmark_lease_blocks_without_child(self):
        owner = subprocess.Popen(["sleep", "30"]); self.procs.append(owner)
        lock = self.root / "hostx" / "lock"; lock.mkdir(parents=True)
        (lock / "owner_pid").write_text(str(owner.pid))
        proc = self.start(wait=0)
        self.assertEqual(proc.wait(8), 3)
        self.assertEqual((lock / "owner_pid").read_text(), str(owner.pid))
        self.assertFalse((self.root / "started").exists())
        self.assertFalse((self.root / "lock").exists())

    def test_shared_drain_timeout_releases_only_own_claim(self):
        _, text = self.owner(self.root / "shared" / "token0")
        proc = self.start(wait=0)
        self.assertEqual(proc.wait(8), 3)
        self.assertFalse((self.root / "started").exists())
        self.assertFalse((self.root / "lock").exists())
        self.assertEqual((self.root / "shared" / "token0" / "owner").read_text(), text)

    def test_launch_error_releases_admission(self):
        self.entry.write_text(self.entry.read_text().replace(
            "import sys\nsys.exit(m.main())", "m.SLOT_BOOT = pathlib.Path('/no-such-shortboot-fixture')\nimport sys\nsys.exit(m.main())"))
        proc = self.start()
        self.assertEqual(proc.wait(8), 3)
        self.assertIn("FileNotFoundError", self.result()["error"])
        self.assertFalse((self.root / "started").exists())
        self.assertFalse((self.root / "lock").exists())

    def test_shared_parent_refuses_exclusive_escalation(self):
        self.env["NS_BOOT_ADMITTED"] = "shared"
        proc = self.start()
        self.assertEqual(proc.wait(8), 3)
        self.assertIn("helper rc=2", self.result()["error"])
        self.assertFalse((self.root / "started").exists())
        self.assertFalse((self.root / "lock").exists())

    def test_dry_run_never_requests_admission(self):
        _, text = self.owner(self.root / "lock")
        # Dry-run intentionally does not carry an admission claim to the wrapper.
        self.wrapper.write_text(self.wrapper.read_text().replace(
            'assert os.environ["NS_BOOT_ADMITTED"] == "exclusive"', 'pass'))
        proc = self.start(wait=0, extra=("--dry-run",))
        self.assertEqual(proc.wait(8), 0, proc.stderr.read())
        self.assertEqual((self.root / "lock" / "owner").read_text(), text)
        self.assertFalse((self.root / "out" / "admission.log").exists())
        self.assertTrue((self.root / "out" / "dry-run" / "launch").exists())


if __name__ == "__main__":
    unittest.main()
