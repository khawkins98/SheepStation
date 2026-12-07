"""tools/unittest_fanout.py: same modules, one process each, output in list order, failures kept."""
import os
import re
import subprocess
import sys
import tempfile
import textwrap
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import unittest_fanout as fanout  # noqa: E402

RUNNER = Path(__file__).resolve().parent / "unittest_fanout.py"


class SplitCommand(unittest.TestCase):
    def test_recognises_env_free_unittest_commands(self):
        self.assertEqual(fanout.split_command(["python3", "-m", "unittest", "-v", "a", "b"]),
                         (["python3", "-m", "unittest"], ["-v"], ["a", "b"]))
        self.assertEqual(fanout.split_command(["python3", "-W", "error", "-m", "unittest", "x.y"]),
                         (["python3", "-W", "error", "-m", "unittest"], [], ["x.y"]))

    def test_refuses_what_it_cannot_split_faithfully(self):
        for cmd in (["python3", "x.py"], ["python3", "-m", "unittest"],
                    ["python3", "-m", "unittest", "-k", "pat", "a"],      # option with a value
                    ["python3", "-m", "unittest", "a", "a"],              # duplicate module
                    ["python3", "-m", "unittest", "discover", "-s", "t"]):
            self.assertIsNone(fanout.split_command(cmd), cmd)


class ShardParsingAndPartition(unittest.TestCase):
    def test_parse_shards_accepts_comma_and_repeated_specs(self):
        self.assertEqual(
            fanout.parse_shards(["mod_a:4,mod_b:2", "mod_c:1"], {"mod_serial"}),
            {"mod_a": 4, "mod_b": 2, "mod_c": 1},
        )

    def test_parse_shards_rejects_malformed_duplicate_and_serial_overlap(self):
        for bad, serial in (
            (["mod_a"], set()),
            (["mod_a:0"], set()),
            (["mod_a:-2"], set()),
            (["mod_a:abc"], set()),
            ([":3"], set()),
            (["mod a:2"], set()),
            (["mod_a:2", "mod_a:3"], set()),
            (["mod_a:2"], {"mod_a"}),
        ):
            with self.subTest(bad=bad, serial=serial):
                with self.assertRaises(ValueError):
                    fanout.parse_shards(bad, serial)

    def test_partition_test_ids_preserves_exact_set_and_clamps_to_nonempty(self):
        ids = [f"m.T.test_{i}" for i in range(5)]
        shards = fanout.partition_test_ids(ids, 3)
        self.assertEqual(len(shards), 3)
        self.assertEqual([tid for s in shards for tid in s],
                         ["m.T.test_0", "m.T.test_3", "m.T.test_1", "m.T.test_4", "m.T.test_2"])
        self.assertEqual(set(tid for s in shards for tid in s), set(ids))
        # Requesting more shards than tests clamps so no shard is ever empty.
        clamped = fanout.partition_test_ids(ids[:2], 5)
        self.assertEqual(clamped, [["m.T.test_0"], ["m.T.test_1"]])


class FanOutRun(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = Path(self.tmp.name)
        mods = {
            # Slowest first in the list so a completion-order printer would reorder it.
            "test_slow": "import time\nclass T(unittest.TestCase):\n    def test_one(self):\n        time.sleep(1.0)\n",
            "test_bad": "class T(unittest.TestCase):\n    def test_fails(self):\n        self.assertEqual(1, 2)\n",
            "test_good": ("import os\nclass T(unittest.TestCase):\n    def test_env(self):\n"
                          "        self.assertEqual(os.environ.get('FANOUT_PROBE'), 'kept')\n"
                          "    def test_two(self):\n        pass\n"),
        }
        for name, body in mods.items():
            (self.dir / f"{name}.py").write_text("import unittest\n" + body)

    def tearDown(self):
        self.tmp.cleanup()

    def run_fanout(self, *mods, jobs="3", extra_args=()):
        env = {**os.environ, "FANOUT_PROBE": "kept"}
        return subprocess.run([sys.executable, str(RUNNER), "-j", jobs, "--durations",
                               str(self.dir / "dur.json"), *extra_args, "--",
                               sys.executable, "-m", "unittest", "-v", *mods],
                              cwd=self.dir, env=env, text=True, capture_output=True, timeout=120)

    def test_output_is_contiguous_in_list_order_and_failure_is_kept(self):
        result = self.run_fanout("test_slow", "test_bad", "test_good")
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        out = result.stdout
        order = re.findall(r"^UNITTEST-FANOUT module=(\S+) rc=(\d+)", out, re.M)
        self.assertEqual(order, [("test_slow", "0"), ("test_bad", "1"), ("test_good", "0")])
        # Each module's rows sit in its own block, closed by its own Ran/verdict.
        blocks = re.split(r"^UNITTEST-FANOUT module=\S+ rc=\d+ secs=\S+$", out, flags=re.M)
        self.assertIn("test_one (test_slow.T.test_one)", blocks[0])
        self.assertRegex(blocks[1], r"(?m)^FAILED \(failures=1\)$")
        self.assertRegex(blocks[2], r"(?m)^Ran 2 tests in ")
        self.assertIn("failed=1 (test_bad)", out)
        self.assertTrue((self.dir / "dur.json").exists())

    def test_serial_modules_run_alone_after_the_pool(self):
        # The probe passes only if every pooled module has already finished.
        (self.dir / "test_marker.py").write_text(
            "import time, unittest\nfrom pathlib import Path\nclass T(unittest.TestCase):\n"
            "    def test_mark(self):\n        time.sleep(1.0)\n        Path('marker').write_text('done')\n")
        (self.dir / "test_probe.py").write_text(
            "import unittest\nfrom pathlib import Path\nclass T(unittest.TestCase):\n"
            "    def test_after(self):\n        self.assertTrue(Path('marker').exists())\n")
        env = {**os.environ, "FANOUT_PROBE": "kept"}
        result = subprocess.run([sys.executable, str(RUNNER), "-j", "4", "--serial", "test_probe",
                                 "--durations", str(self.dir / "dur.json"), "--", sys.executable, "-m",
                                 "unittest", "-v", "test_probe", "test_marker", "test_good"],
                                cwd=self.dir, env=env, text=True, capture_output=True, timeout=120)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        order = re.findall(r"^UNITTEST-FANOUT module=(\S+) rc=", result.stdout, re.M)
        self.assertEqual(order, ["test_probe", "test_marker", "test_good"])   # list order kept
        self.assertIn("serial-after=1", result.stdout)

    def test_launch_failure_reports_nonzero_without_hanging(self):
        result = subprocess.run(
            [sys.executable, str(RUNNER), "-j", "2", "--durations",
             str(self.dir / "dur.json"), "--serial", "test_good", "--",
             str(self.dir / "missing-python"), "-m", "unittest", "test_slow", "test_good"],
            text=True, capture_output=True, timeout=10)
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn("launch failed", result.stdout)
        self.assertIn("failed=2", result.stdout)

    def test_all_pass_exits_zero(self):
        result = self.run_fanout("test_good", "test_slow")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("failed=0", result.stdout)

    def test_unrecognised_command_runs_unchanged(self):
        result = subprocess.run([sys.executable, str(RUNNER), "-j", "4", "--", sys.executable, "-c",
                                 "print('ran as-is')"], text=True, capture_output=True, timeout=60)
        self.assertEqual(result.returncode, 0)
        self.assertIn("UNITTEST-FANOUT serial", result.stdout)
        self.assertIn("ran as-is", result.stdout)

    def test_gate_scorer_accepts_fanout_output(self):
        # The observer-tools scorer in gates.sh must read a fan-out log like a serial one.
        result = self.run_fanout("test_good", "test_slow")
        log, plan = self.dir / "log", self.dir / "plan"
        log.write_text(result.stdout)
        plan.write_text("python3 -m unittest -v test_good test_slow\n")
        gates = Path(__file__).resolve().parent / "gates.sh"
        score = subprocess.run(["bash", "-c", 'source "$1"; gates_score_observer observer-tools "$2" 0 "$3"',
                                "s", str(gates), str(log), str(plan)],
                               env={**os.environ, "GATES_LIB_ONLY": "1"}, text=True, capture_output=True, timeout=120)
        self.assertEqual(score.returncode, 0, score.stdout + score.stderr)
        self.assertIn("3 executed tests", score.stdout)

    def test_sharded_module_runs_every_test_once_in_order_and_passes_gate_scorer(self):
        (self.dir / "test_sharded.py").write_text(textwrap.dedent("""
            import os, unittest
            from pathlib import Path
            class Alpha(unittest.TestCase):
                def test_a1(self):
                    Path("seen_a1").write_text(str(os.getpid()))
                def test_a2(self):
                    Path("seen_a2").write_text(str(os.getpid()))
                @unittest.skip("expected skip")
                def test_a3_skip(self):
                    pass
            class Beta(unittest.TestCase):
                def test_b1(self):
                    Path("seen_b1").write_text(str(os.getpid()))
                def test_b2(self):
                    Path("seen_b2").write_text(str(os.getpid()))
        """))
        result = self.run_fanout("test_sharded", "test_good", jobs="3",
                                 extra_args=("--shard", "test_sharded:3"))
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("sharded=test_sharded:3", result.stdout)
        # All 4 non-skipped tests ran, and across multiple shard processes.
        pids = {(self.dir / name).read_text() for name in ("seen_a1", "seen_a2", "seen_b1", "seen_b2")}
        self.assertGreaterEqual(len(pids), 2)
        order = re.findall(r"^UNITTEST-FANOUT module=(\S+) rc=(\d+)", result.stdout, re.M)
        self.assertEqual(order, [("test_sharded", "0"), ("test_good", "0")])
        # gates_score_observer must count all 7 tests (6 executed + 1 skipped) across shard blocks.
        log, plan = self.dir / "shard.log", self.dir / "shard.plan"
        log.write_text(result.stdout)
        plan.write_text("python3 -m unittest -v test_sharded test_good\n")
        gates = Path(__file__).resolve().parent / "gates.sh"
        score = subprocess.run(["bash", "-c", 'source "$1"; gates_score_observer observer-tools "$2" 0 "$3"',
                                "s", str(gates), str(log), str(plan)],
                               env={**os.environ, "GATES_LIB_ONLY": "1"}, text=True, capture_output=True, timeout=120)
        self.assertEqual(score.returncode, 0, score.stdout + score.stderr)
        self.assertIn("6 executed tests; 1 skipped subcases", score.stdout)

    def test_sharded_module_propagates_single_shard_failure(self):
        (self.dir / "test_shard_fail.py").write_text(textwrap.dedent("""
            import unittest
            class T(unittest.TestCase):
                def test_ok1(self): pass
                def test_ok2(self): pass
                def test_boom(self): self.assertEqual(1, 2)
                def test_ok3(self): pass
        """))
        result = self.run_fanout("test_shard_fail", "test_good", jobs="2",
                                 extra_args=("--shard", "test_shard_fail:2"))
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        order = re.findall(r"^UNITTEST-FANOUT module=(\S+) rc=(\d+)", result.stdout, re.M)
        self.assertEqual(order, [("test_shard_fail", "1"), ("test_good", "0")])
        self.assertIn("failed=1 (test_shard_fail)", result.stdout)

    def test_sharding_falls_back_safely_when_module_or_class_hooks_exist(self):
        (self.dir / "test_mod_hook.py").write_text(textwrap.dedent("""
            import unittest
            STATE = []
            def setUpModule():
                STATE.append("setup")
            class T(unittest.TestCase):
                def test_one(self): self.assertEqual(STATE, ["setup"])
                def test_two(self): self.assertEqual(STATE, ["setup"])
        """))
        (self.dir / "test_cls_hook.py").write_text(textwrap.dedent("""
            import unittest
            class T(unittest.TestCase):
                @classmethod
                def setUpClass(cls):
                    cls.shared = 42
                def test_one(self): self.assertEqual(self.shared, 42)
                def test_two(self): self.assertEqual(self.shared, 42)
        """))
        result = self.run_fanout("test_mod_hook", "test_cls_hook", jobs="2",
                                 extra_args=("--shard", "test_mod_hook:2,test_cls_hook:2"))
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("shard-fallback module=test_mod_hook", result.stdout)
        self.assertIn("shard-fallback module=test_cls_hook", result.stdout)
        self.assertNotIn("sharded=", result.stdout)

    def test_workers_get_isolated_tmpdirs_cleaned_after_exit(self):
        (self.dir / "test_tmp_a.py").write_text(textwrap.dedent("""
            import os, unittest
            from pathlib import Path
            class T(unittest.TestCase):
                def test_tmp(self):
                    td = os.environ["TMPDIR"]
                    self.assertTrue(Path(td).is_dir())
                    Path("tmp_a").write_text(td)
        """))
        (self.dir / "test_tmp_b.py").write_text(textwrap.dedent("""
            import os, unittest
            from pathlib import Path
            class T(unittest.TestCase):
                def test_tmp(self):
                    td = os.environ["TMPDIR"]
                    self.assertTrue(Path(td).is_dir())
                    Path("tmp_b").write_text(td)
        """))
        result = self.run_fanout("test_tmp_a", "test_tmp_b", jobs="2")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        td_a = (self.dir / "tmp_a").read_text()
        td_b = (self.dir / "tmp_b").read_text()
        self.assertNotEqual(td_a, td_b)
        self.assertFalse(Path(td_a).exists())
        self.assertFalse(Path(td_b).exists())

    def test_task_timeout_validation_and_env_parsing(self):
        self.assertEqual(fanout.parse_task_timeout(None, None), fanout.DEFAULT_TASK_TIMEOUT)
        self.assertEqual(fanout.parse_task_timeout(None, ""), fanout.DEFAULT_TASK_TIMEOUT)
        self.assertIsNone(fanout.parse_task_timeout("0", None))
        self.assertIsNone(fanout.parse_task_timeout(None, "0.0"))
        self.assertEqual(fanout.parse_task_timeout("12.5", "30"), 12.5)
        self.assertEqual(fanout.parse_task_timeout(None, "45"), 45.0)
        for bad in ("-1", "-0.1", "nan", "inf", "-inf", "abc", "", "   "):
            with self.subTest(bad=bad):
                with self.assertRaises(ValueError):
                    fanout.parse_task_timeout(bad, None)
        for args, env in (
            (["--task-timeout", "-5"], {}),
            (["--task-timeout", "nan"], {}),
            ([], {"NS_UNITTEST_FANOUT_TIMEOUT": "not-a-number"}),
        ):
            with self.subTest(args=args, env=env):
                res = subprocess.run(
                    [sys.executable, str(RUNNER), *args, "--", sys.executable, "-m", "unittest", "test_good"],
                    cwd=self.dir, env={**os.environ, **env}, text=True, capture_output=True, timeout=30,
                )
                self.assertEqual(res.returncode, 2, res.stdout + res.stderr)

    def test_hung_task_kills_process_group_reports_124_and_fails_gate_scorer(self):
        import signal
        import time
        pid_file = self.dir / "grandchild.pid"
        (self.dir / "test_hang.py").write_text(textwrap.dedent(f"""
            import signal, subprocess, sys, time, unittest
            from pathlib import Path
            class T(unittest.TestCase):
                def test_stuck(self):
                    signal.signal(signal.SIGTERM, signal.SIG_IGN)
                    grand = subprocess.Popen(
                        [sys.executable, "-c", "import signal, time; signal.signal(signal.SIGTERM, signal.SIG_IGN); time.sleep(60)"]
                    )
                    Path({str(pid_file)!r}).write_text(str(grand.pid))
                    print("hang-started", flush=True)
                    time.sleep(60)
        """))
        started = time.monotonic()
        try:
            result = self.run_fanout("test_hang", "test_good", jobs="2",
                                     extra_args=("--task-timeout", "1.5"))
            elapsed = time.monotonic() - started
            self.assertLess(elapsed, 20.0)
            self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
            self.assertIn("UNITTEST-FANOUT task timed out after 1.5s: test_hang", result.stdout)
            order = re.findall(r"^UNITTEST-FANOUT module=(\S+) rc=(\d+)", result.stdout, re.M)
            self.assertEqual(order, [("test_hang", "124"), ("test_good", "0")])
            self.assertIn("failed=1 (test_hang)", result.stdout)
            # Grandchild inherited stdout and ignored SIGTERM; SIGKILL on the pgid must have ended it.
            grand_pid = int(pid_file.read_text().strip())
            deadline = time.monotonic() + 5.0
            alive = True
            while time.monotonic() < deadline:
                stat = subprocess.run(["ps", "-o", "stat=", "-p", str(grand_pid)],
                                      text=True, capture_output=True, timeout=15).stdout.strip()
                if not stat or stat.startswith("Z"):
                    alive = False
                    break
                time.sleep(0.05)
            self.assertFalse(alive, f"grandchild {grand_pid} survived task timeout")
            # Gate scorer must fail rather than treat the truncated log as PASS.
            log, plan = self.dir / "timeout.log", self.dir / "timeout.plan"
            log.write_text(result.stdout)
            plan.write_text("python3 -m unittest -v test_hang test_good\n")
            gates = Path(__file__).resolve().parent / "gates.sh"
            score = subprocess.run(["bash", "-c", 'source "$1"; gates_score_observer observer-tools "$2" 1 "$3"',
                                    "s", str(gates), str(log), str(plan)],
                                   env={**os.environ, "GATES_LIB_ONLY": "1"},
                                   text=True, capture_output=True, timeout=60)
            self.assertNotEqual(score.returncode, 0, score.stdout + score.stderr)
        finally:
            if pid_file.exists():
                try:
                    os.kill(int(pid_file.read_text().strip()), signal.SIGKILL)
                except (OSError, ValueError):
                    pass

    def test_zero_task_timeout_disables_and_env_default_bounds(self):
        (self.dir / "test_brief.py").write_text(textwrap.dedent("""
            import time, unittest
            class T(unittest.TestCase):
                def test_sleep(self):
                    time.sleep(0.6)
        """))
        ok = self.run_fanout("test_brief", jobs="2", extra_args=("--task-timeout", "0"))
        self.assertEqual(ok.returncode, 0, ok.stdout + ok.stderr)
        self.assertIn("UNITTEST-FANOUT module=test_brief rc=0", ok.stdout)

        env = {**os.environ, "FANOUT_PROBE": "kept", "NS_UNITTEST_FANOUT_TIMEOUT": "0.2"}
        timed_out = subprocess.run(
            [sys.executable, str(RUNNER), "-j", "2", "--durations", str(self.dir / "dur.json"),
             "--", sys.executable, "-m", "unittest", "-v", "test_brief"],
            cwd=self.dir, env=env, text=True, capture_output=True, timeout=30,
        )
        self.assertEqual(timed_out.returncode, 1, timed_out.stdout + timed_out.stderr)
        self.assertIn("UNITTEST-FANOUT task timed out after 0.2s: test_brief", timed_out.stdout)


if __name__ == "__main__":
    unittest.main()
