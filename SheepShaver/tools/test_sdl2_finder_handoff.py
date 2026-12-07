#!/usr/bin/env python3
"""Exercise #1221's SDL2 Finder wrapper-to-runner environment handoff.

The real lifecycle runner deliberately refuses arbitrary ambient ``NS_*``
controls.  ``NS_SDL2_FINDER_ARTIFACT_DIR`` is the one exception in this wrapper:
it is consumed to choose the CLI artifact location, then must not reach the
runner.  These tests use a temporary, executable copy of the wrapper and a
stub runner; they never configure or launch SheepShaver.
"""

import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest


TOOLS = Path(__file__).resolve().parent
WRAPPER = TOOLS / "test-sdl2-finder-presentation.sh"
RUNNER = TOOLS.parent / "e2e" / "run_newworld.py"


class SDL2FinderHandoffCase(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.root = Path(self.temporary.name) / "repo"
        self.sheep = self.root / "SheepShaver"
        self.tools = self.sheep / "tools"
        self.unix = self.sheep / "src" / "Unix"
        self.runner = self.sheep / "e2e" / ".venv" / "bin" / "python"
        self.record = self.root / "handoff.json"
        self._write_fixture()

    def tearDown(self):
        self.temporary.cleanup()

    @staticmethod
    def _write_executable(path: Path, text: str) -> None:
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8")
        path.chmod(0o755)

    def _write_fixture(self):
        self.tools.mkdir(parents=True)
        shutil.copy2(WRAPPER, self.tools / WRAPPER.name)
        (self.tools / WRAPPER.name).chmod(0o755)
        self._write_executable(self.unix / "autogen.sh", "#!/usr/bin/env bash\nexit 0\n")
        self._write_executable(self.unix / "configure", "#!/usr/bin/env bash\nexit 0\n")
        (self.sheep / "Makefile").write_text(
            "clean:\n\t@:\n"
            "build-ss:\n\t@touch src/Unix/SheepShaver\n\t@chmod +x src/Unix/SheepShaver\n",
            encoding="utf-8",
        )
        self._write_executable(
            self.runner,
            "#!/usr/bin/env python3\n"
            "import json, os, sys\n"
            "from pathlib import Path\n"
            "Path(os.environ['HANDOFF_RECORD']).write_text(json.dumps({\n"
            "  'argv': sys.argv[1:],\n"
            "  'artifact_control': os.getenv('NS_SDL2_FINDER_ARTIFACT_DIR'),\n"
            "  'unrelated_control': os.getenv('NS_UNRELATED_FORBIDDEN'),\n"
            "}), encoding='utf-8')\n"
            "if os.getenv('NS_UNRELATED_FORBIDDEN'):\n"
            "  print('baseline evidence failed: ambient NS_UNRELATED_FORBIDDEN')\n"
            "  raise SystemExit(4)\n",
        )
        subprocess.run(["git", "init", "-q"], cwd=self.root, check=True, timeout=60)
        subprocess.run(["git", "add", "."], cwd=self.root, check=True, timeout=60)
        subprocess.run([
            "git", "-c", "user.name=SDL2 test", "-c", "user.email=sdl2@test.invalid",
            "commit", "-qm", "fixture",
        ], cwd=self.root, check=True, timeout=60)

    def _run_wrapper(self, artifact: Path, extra_env=None, args=()):
        environment = os.environ.copy()
        environment.update({
            "HANDOFF_RECORD": str(self.record),
            "NS_SDL2_FINDER_ARTIFACT_DIR": str(artifact),
        })
        if extra_env:
            environment.update(extra_env)
        return subprocess.run(
            [str(self.tools / WRAPPER.name), *args], cwd=self.root, env=environment,
            text=True, capture_output=True, timeout=120,
        )

    def test_consumed_artifact_control_becomes_only_a_cli_argument(self):
        artifact = self.root / "chosen-artifacts"
        completed = self._run_wrapper(artifact)
        self.assertEqual(completed.returncode, 0, completed.stderr)
        handoff = json.loads(self.record.read_text(encoding="utf-8"))
        self.assertIsNone(handoff["artifact_control"])
        self.assertEqual(
            handoff["argv"][handoff["argv"].index("--artifact-dir") + 1],
            str(artifact),
        )

    def test_unrelated_ambient_ns_control_reaches_and_is_refused_by_runner(self):
        completed = self._run_wrapper(
            self.root / "chosen-artifacts",
            {"NS_UNRELATED_FORBIDDEN": "1"},
        )
        self.assertEqual(completed.returncode, 4)
        self.assertIn("baseline evidence failed", completed.stdout)
        handoff = json.loads(self.record.read_text(encoding="utf-8"))
        self.assertIsNone(handoff["artifact_control"])
        self.assertEqual(handoff["unrelated_control"], "1")

    def test_normal_runner_options_still_forward(self):
        completed = self._run_wrapper(
            self.root / "chosen-artifacts", args=("--boot-timeout", "17"),
        )
        self.assertEqual(completed.returncode, 0, completed.stderr)
        handoff = json.loads(self.record.read_text(encoding="utf-8"))
        self.assertEqual(handoff["argv"][-2:], ["--boot-timeout", "17"])

    def test_conflicting_separate_artifact_option_is_refused_before_handoff(self):
        other = self.root / "other-artifacts"
        completed = self._run_wrapper(
            self.root / "chosen-artifacts", args=("--artifact-dir", str(other)),
        )
        self.assertEqual(completed.returncode, 4)
        self.assertIn("use NS_SDL2_FINDER_ARTIFACT_DIR", completed.stderr)
        self.assertFalse(self.record.exists(), "runner must not select a second destination")
        self.assertFalse(other.exists())

    def test_conflicting_equals_artifact_option_is_refused_before_handoff(self):
        other = self.root / "other-artifacts"
        completed = self._run_wrapper(
            self.root / "chosen-artifacts", args=(f"--artifact-dir={other}",),
        )
        self.assertEqual(completed.returncode, 4)
        self.assertIn("use NS_SDL2_FINDER_ARTIFACT_DIR", completed.stderr)
        self.assertFalse(self.record.exists(), "runner must not select a second destination")
        self.assertFalse(other.exists())

    def test_every_actual_argparse_artifact_prefix_is_refused_before_handoff(self):
        # This queries the production parser with --help, which exits during
        # argument parsing and cannot launch a guest.  Do not infer its accepted
        # abbreviation set from the stub runner: argparse accepts all currently
        # unambiguous prefixes of --artifact-dir.
        option = "--artifact-dir"
        candidates = [option[:length] for length in range(len("--art"), len(option) + 1)]
        accepted, accepted_equals = [], []
        for candidate in candidates:
            parsed = subprocess.run(
                [sys.executable, str(RUNNER), candidate, "/tmp/ignored", "--help"],
                text=True, capture_output=True, timeout=120,
            )
            if parsed.returncode == 0:
                accepted.append(candidate)
            else:
                self.fail(
                    f"production parser command {sys.executable} {RUNNER} "
                    f"{candidate} /tmp/ignored --help could not classify {candidate!r} "
                    f"(exit={parsed.returncode})\nstdout:\n{parsed.stdout}"
                    f"\nstderr:\n{parsed.stderr}"
                )
            parsed_equals = subprocess.run(
                [sys.executable, str(RUNNER), f"{candidate}=/tmp/ignored", "--help"],
                text=True, capture_output=True, timeout=120,
            )
            if parsed_equals.returncode == 0:
                accepted_equals.append(candidate)
            else:
                self.fail(
                    f"production parser command {sys.executable} {RUNNER} "
                    f"{candidate}=/tmp/ignored --help could not classify {candidate!r}=VALUE "
                    f"(exit={parsed_equals.returncode})\nstdout:\n{parsed_equals.stdout}"
                    f"\nstderr:\n{parsed_equals.stderr}"
                )
        # A real parser acceptance is the positive control.  Without it an
        # import/bootstrap failure would make every candidate look like an
        # unrecognized option and leave the wrapper loop vacuous.
        self.assertIn(option, accepted, "production parser did not accept its artifact option")
        self.assertEqual(accepted_equals, accepted)
        for candidate in accepted:
            for supplied in ((candidate, str(self.root / f"other-{len(candidate)}")),
                             (f"{candidate}={self.root / f'other-equals-{len(candidate)}'}",)):
                with self.subTest(option=supplied[0]):
                    other = Path(supplied[-1].split("=", 1)[-1])
                    self.record.unlink(missing_ok=True)
                    completed = self._run_wrapper(
                        self.root / "chosen-artifacts", args=supplied,
                    )
                    self.assertEqual(completed.returncode, 4)
                    self.assertIn("use NS_SDL2_FINDER_ARTIFACT_DIR", completed.stderr)
                    self.assertFalse(self.record.exists(), "runner must not select a second destination")
                    self.assertFalse(other.exists())


if __name__ == "__main__":
    unittest.main()
