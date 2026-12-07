#!/usr/bin/env python3
import json
import os
from pathlib import Path
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import unittest

TOOL = Path(__file__).resolve().parents[2] / "tools" / "external_control_receipt.py"


class ExternalControlReceiptTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.base = Path(self.temporary.name)
        self.repo = self.base / "repo"
        self.repo.mkdir()
        subprocess.run(["git", "init", "-q", str(self.repo)], check=True, timeout=60)
        subprocess.run(["git", "-C", str(self.repo), "config", "user.email", "fixture@example.invalid"], check=True, timeout=60)
        subprocess.run(["git", "-C", str(self.repo), "config", "user.name", "Fixture"], check=True, timeout=60)
        (self.repo / "source.cpp").write_text("baseline\n")
        (self.repo / ".gitignore").write_text("binary\n")
        (self.repo / "binary").write_bytes(b"old")
        subprocess.run(["git", "-C", str(self.repo), "add", "."], check=True, timeout=60)
        subprocess.run(["git", "-C", str(self.repo), "commit", "-qm", "fixture"], check=True, timeout=60)

    def tearDown(self):
        self.temporary.cleanup()

    def invoke(self, *args):
        return subprocess.run([sys.executable, str(TOOL), *args], text=True,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=120)

    def recorded_packet(self, name="packet", build=True):
        packet = self.base / name
        args = ["run", "--root", str(self.repo), "--output", str(packet),
                "--source", "source.cpp", "--binary", "binary"]
        if build:
            args += ["--build-argv", json.dumps([
                sys.executable, "-c", "from pathlib import Path; Path('binary').write_bytes(b'new')"])]
        args += ["--run-argv", json.dumps([sys.executable, "-c", "raise SystemExit(7)"]),
                 "--expected-run-exit", "7"]
        result = self.invoke(*args)
        self.assertEqual(result.returncode, 0, result.stderr)
        return packet

    def test_records_nonzero_control_and_joins_build_to_run(self):
        packet = self.recorded_packet()
        manifest = json.loads((packet / "manifest.json").read_text())
        self.assertTrue(manifest["complete"])
        self.assertEqual([p["exit_status"] for p in manifest["phases"]], [0, 7])
        self.assertTrue(manifest["expected_control_outcome"]["observed_match"])
        self.assertEqual(manifest["phases"][0]["binary_after"], manifest["phases"][1]["binary_before"])
        self.assertIn("not a scientific verdict", manifest["expected_control_outcome"]["role"])
        self.assertEqual(self.invoke("validate", str(packet)).returncode, 0)

    def test_unchanged_binary_is_valid(self):
        packet = self.recorded_packet(build=False)
        manifest = json.loads((packet / "manifest.json").read_text())
        phase = manifest["phases"][0]
        self.assertEqual(phase["binary_before"]["sha256"], phase["binary_after"]["sha256"])
        self.assertEqual(self.invoke("validate", str(packet)).returncode, 0)

    def test_validator_rejects_edited_log_diff_and_status(self):
        for case in ("log", "diff", "status", "log_descriptor"):
            with self.subTest(case=case):
                packet = self.recorded_packet(case)
                if case == "log":
                    (packet / "run.stderr").write_text("swapped\n")
                elif case == "diff":
                    (packet / "source.diff").write_text("wrong mutation\n")
                else:
                    manifest = json.loads((packet / "manifest.json").read_text())
                    if case == "status":
                        manifest["phases"][-1].pop("exit_status")
                    else:
                        descriptor = manifest["phases"][-1].pop("stderr")
                        manifest["artifacts"] = [item for item in manifest["artifacts"]
                                                 if item["path"] != descriptor["path"]]
                    (packet / "manifest.json").write_text(json.dumps(manifest))
                self.assertEqual(self.invoke("validate", str(packet)).returncode, 1)

    def test_source_drift_marks_packet_incomplete(self):
        packet = self.base / "drift"
        result = self.invoke(
            "run", "--root", str(self.repo), "--output", str(packet), "--source", "source.cpp",
            "--run-argv", json.dumps([sys.executable, "-c", "from pathlib import Path; Path('source.cpp').write_text('changed\\n')"]),
        )
        self.assertEqual(result.returncode, 2)
        manifest = json.loads((packet / "manifest.json").read_text())
        self.assertFalse(manifest["complete"])
        self.assertEqual(manifest["status"], "INCOMPLETE")
        self.assertIn("source changed", manifest["reason"])
        self.assertEqual(self.invoke("validate", str(packet)).returncode, 1)

    def test_interruption_is_retained_as_incomplete(self):
        packet = self.base / "interrupted"
        child_pid = self.base / "child.pid"
        grandchild_pid = self.base / "grandchild.pid"
        late_marker = self.base / "child-finished"
        grandchild_code = ("import os,signal,time; from pathlib import Path; "
                           "signal.signal(signal.SIGTERM, signal.SIG_IGN); "
                           f"Path({str(grandchild_pid)!r}).write_text(str(os.getpid())); "
                           f"time.sleep(30); Path({str(late_marker)!r}).write_text('leaked')")
        child_code = ("import os,subprocess,sys,time; from pathlib import Path; "
                      f"Path({str(child_pid)!r}).write_text(str(os.getpid())); "
                      f"subprocess.Popen([sys.executable, '-c', {grandchild_code!r}]); "
                      "time.sleep(30)")
        process = subprocess.Popen([
            sys.executable, str(TOOL), "run", "--root", str(self.repo), "--output", str(packet),
            "--source", "source.cpp", "--run-argv",
            json.dumps([sys.executable, "-c", child_code]),
        ], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        for _ in range(100):
            if child_pid.exists() and grandchild_pid.exists():
                break
            time.sleep(0.02)
        self.assertTrue(child_pid.exists(), "child never reached its positive-control marker")
        self.assertTrue(grandchild_pid.exists(), "grandchild never reached its positive-control marker")
        process.send_signal(signal.SIGTERM)
        process.communicate(timeout=5)
        manifest = json.loads((packet / "manifest.json").read_text())
        self.assertFalse(manifest["complete"])
        self.assertEqual(manifest["status"], "INTERRUPTED")
        for pid_file in (child_pid, grandchild_pid):
            pid = int(pid_file.read_text())
            for _ in range(100):
                try:
                    os.kill(pid, 0)
                except ProcessLookupError:
                    break
                time.sleep(0.01)
            else:
                self.fail(f"phase process survived interruption: {pid}")
        time.sleep(0.1)
        self.assertFalse(late_marker.exists())


if __name__ == "__main__":
    unittest.main()
