import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

SCRIPT = Path(__file__).with_name("golden_path_receipt.py")


class GoldenPathReceiptTests(unittest.TestCase):
    def test_sanitize_whitelists_only_public_fields(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            source = root / "source.json"
            destination = root / "safe" / "receipt.json"
            source.write_text(json.dumps({
                "verdict": "PASS", "totalSeconds": 12.3,
                "library": "/Users/runner/private/VMs",
                "futureField": "/Users/runner/private/new-field",
                "stages": [{"stage": "install", "seconds": 12.3, "verdict": "PASS",
                            "artifact": "/Users/runner/private/image.png"}],
            }))
            subprocess.run([sys.executable, str(SCRIPT), "sanitize", "--source", str(source),
                            "--destination", str(destination)], check=True, timeout=120)
            data = json.loads(destination.read_text())
            self.assertEqual(data, {"verdict": "PASS", "totalSeconds": 12.3,
                                    "stages": [{"stage": "install", "seconds": 12.3,
                                                "verdict": "PASS"}]})

    def test_missing_receipt_is_explicitly_unmeasured(self):
        with tempfile.TemporaryDirectory() as temp:
            result = subprocess.run([sys.executable, str(SCRIPT), "report", "--root", temp],
                                    text=True, capture_output=True, check=True, timeout=120)
            self.assertIn("UNMEASURED", result.stdout)
            self.assertIn("no main PASS recorded", result.stdout)

    def test_reports_commits_since_recorded_pass(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            def git(*args):
                return subprocess.check_output(["git", "-C", temp, *args], text=True, timeout=60).strip()
            git("init", "-b", "main")
            git("config", "user.name", "Receipt Test")
            git("config", "user.email", "receipt@example.invalid")
            marker = root / "tracked"
            marker.write_text("base\n")
            git("add", "tracked")
            git("commit", "-m", "base")
            passed_sha = git("rev-parse", "HEAD")
            receipt = root / "docs" / "dev" / "GOLDEN-PATH-LAST-PASS.json"
            receipt.parent.mkdir(parents=True)
            receipt.write_text(json.dumps({"status": "PASS", "sha": passed_sha,
                                           "date": "2026-09-26", "artifact": "/private/result"}))
            marker.write_text("advanced\n")
            git("commit", "-am", "advance main")
            git("update-ref", "refs/remotes/origin/main", "HEAD")
            result = subprocess.run([sys.executable, str(SCRIPT), "report", "--root", temp],
                                    text=True, capture_output=True, check=True, timeout=120)
            self.assertIn("1 origin/main commit(s) since last PASS", result.stdout)
            self.assertIn(passed_sha, result.stdout)
            # A record without "source" is the workflow's form and reads as scheduled.
            self.assertIn("scheduled workflow run", result.stdout)

    def _repo(self, temp):
        def git(*args):
            return subprocess.check_output(["git", "-C", temp, *args], text=True, timeout=60).strip()
        git("init", "-b", "main")
        git("config", "user.name", "Receipt Test")
        git("config", "user.email", "receipt@example.invalid")
        (Path(temp) / "tracked").write_text("base\n")
        git("add", "tracked")
        git("commit", "-m", "base")
        (Path(temp) / "docs" / "dev").mkdir(parents=True)
        return git

    def test_manual_local_record_is_labelled(self):
        with tempfile.TemporaryDirectory() as temp:
            git = self._repo(temp)
            sha = git("rev-parse", "HEAD")
            git("update-ref", "refs/remotes/origin/main", "HEAD")
            subprocess.run([sys.executable, str(SCRIPT), "record", "--root", temp, "--sha", sha,
                            "--date", "2026-10-18", "--artifact", "/private/evidence",
                            "--source", "manual-local"], check=True, capture_output=True, timeout=120)
            data = json.loads((Path(temp) / "docs" / "dev" / "GOLDEN-PATH-LAST-PASS.json").read_text())
            self.assertEqual(data["source"], "manual-local")
            result = subprocess.run([sys.executable, str(SCRIPT), "report", "--root", temp],
                                    text=True, capture_output=True, check=True, timeout=120)
            self.assertIn("manual local run", result.stdout)
            self.assertIn("0 origin/main commit(s) since last PASS", result.stdout)

    def test_manual_local_refuses_commit_not_on_main(self):
        with tempfile.TemporaryDirectory() as temp:
            git = self._repo(temp)
            git("update-ref", "refs/remotes/origin/main", "HEAD")
            git("checkout", "-q", "-b", "side")
            (Path(temp) / "tracked").write_text("side\n")
            git("commit", "-qam", "side")
            side = git("rev-parse", "HEAD")
            result = subprocess.run([sys.executable, str(SCRIPT), "record", "--root", temp,
                                     "--sha", side, "--date", "2026-10-18", "--artifact", "x",
                                     "--source", "manual-local"], text=True, capture_output=True, timeout=120)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("requires", result.stderr)
            self.assertFalse((Path(temp) / "docs" / "dev" / "GOLDEN-PATH-LAST-PASS.json").exists())


class GoldenPathTimeoutTests(unittest.TestCase):
    @staticmethod
    def _load_module():
        import importlib.util
        spec = importlib.util.spec_from_file_location("golden_path_receipt", SCRIPT)
        mod = importlib.util.module_from_spec(spec)
        assert spec.loader is not None
        spec.loader.exec_module(mod)
        return mod

    def test_report_rev_parse_timeout_prints_unmeasured(self):
        import contextlib, io
        from unittest.mock import patch
        mod = self._load_module()
        with tempfile.TemporaryDirectory() as temp:
            docs = Path(temp) / "docs" / "dev"
            docs.mkdir(parents=True)
            (docs / "GOLDEN-PATH-LAST-PASS.json").write_text(
                json.dumps({"status": "PASS", "sha": "abc1234", "date": "2026-10-18",
                            "artifact": "x", "source": "manual-local"}),
                encoding="utf-8",
            )
            buf = io.StringIO()
            with patch.object(sys, "argv", [str(SCRIPT), "report", "--root", temp]), \
                 patch.object(mod.subprocess, "run", side_effect=subprocess.TimeoutExpired(["git"], 60)) as run_mock, \
                 contextlib.redirect_stdout(buf):
                rc = mod.main()
        self.assertEqual(rc, 0)
        self.assertIn("UNMEASURED (timed out resolving origin/main)", buf.getvalue())
        self.assertEqual(run_mock.call_args.kwargs.get("timeout"), 60)

    def test_report_rev_list_timeout_prints_unmeasured(self):
        import contextlib, io
        from types import SimpleNamespace
        from unittest.mock import patch
        mod = self._load_module()
        with tempfile.TemporaryDirectory() as temp:
            docs = Path(temp) / "docs" / "dev"
            docs.mkdir(parents=True)
            (docs / "GOLDEN-PATH-LAST-PASS.json").write_text(
                json.dumps({"status": "PASS", "sha": "abc1234", "date": "2026-10-18",
                            "artifact": "x", "source": "manual-local"}),
                encoding="utf-8",
            )
            buf = io.StringIO()
            with patch.object(sys, "argv", [str(SCRIPT), "report", "--root", temp]), \
                 patch.object(mod.subprocess, "run", return_value=SimpleNamespace(returncode=0)), \
                 patch.object(mod.subprocess, "check_output", side_effect=subprocess.TimeoutExpired(["git"], 60)) as co_mock, \
                 contextlib.redirect_stdout(buf):
                rc = mod.main()
        self.assertEqual(rc, 0)
        self.assertIn("UNMEASURED (cannot compare abc1234 to origin/main)", buf.getvalue())
        self.assertEqual(co_mock.call_args.kwargs.get("timeout"), 60)


if __name__ == "__main__":
    unittest.main()
