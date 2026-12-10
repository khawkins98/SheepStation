#!/usr/bin/env python3
"""Offline unit tests for jit-test/conformance_pool.py and run-merge-unpack-alias.py."""

import contextlib
import importlib.util
import io
import json
import os
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
JIT_TEST = ROOT / "SheepShaver/jit-test"
if str(JIT_TEST) not in sys.path:
    sys.path.insert(0, str(JIT_TEST))

import conformance_pool  # noqa: E402


def load_module(path, name):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


class ResolveJobsTest(unittest.TestCase):
    def test_default_capped_at_four(self):
        with mock.patch.dict(os.environ, {}, clear=True):
            os.environ.pop("NS_JIT_TEST_JOBS", None)
            with mock.patch.object(os, "cpu_count", return_value=16):
                self.assertEqual(conformance_pool.resolve_jobs(), 4)
            with mock.patch.object(os, "cpu_count", return_value=2):
                self.assertEqual(conformance_pool.resolve_jobs(), 2)
            with mock.patch.object(os, "cpu_count", return_value=None):
                self.assertEqual(conformance_pool.resolve_jobs(), 1)

    def test_blank_env_falls_back_to_default_or_cpu(self):
        for value in ("", "   "):
            with mock.patch.dict(os.environ, {"NS_JIT_TEST_JOBS": value}):
                with mock.patch.object(os, "cpu_count", return_value=8):
                    self.assertEqual(conformance_pool.resolve_jobs(), 4)
                    self.assertEqual(conformance_pool.resolve_jobs(default=1), 1)

    def test_explicit_env_overrides_default(self):
        for raw, expected in (("1", 1), ("3", 3), (" 2 ", 2)):
            with mock.patch.dict(os.environ, {"NS_JIT_TEST_JOBS": raw}):
                self.assertEqual(conformance_pool.resolve_jobs(default=1), expected)

    def test_invalid_env_raises_value_error(self):
        for bad in ("0", "-2", "foo", "1.5"):
            with self.subTest(value=bad):
                with mock.patch.dict(os.environ, {"NS_JIT_TEST_JOBS": bad}):
                    with self.assertRaises(ValueError):
                        conformance_pool.resolve_jobs()


class WorkerHomePoolAndRunOrderedTest(unittest.TestCase):
    def test_run_ordered_preserves_input_order_under_variable_sleep(self):
        def worker(item):
            # Earlier items sleep longer so worker threads complete out of order.
            time.sleep(0.012 if item % 3 == 0 else 0.001)
            return item * 10 + 1

        items = list(range(24))
        got = list(conformance_pool.run_ordered(items, worker, jobs=4))
        self.assertEqual(got, [(i, i * 10 + 1) for i in items])

    def test_worker_home_mutual_exclusion_across_threads(self):
        with tempfile.TemporaryDirectory() as tmp:
            pool = conformance_pool.WorkerHomePool(tmp, jobs=4)
            expected_names = {f"worker-home-{i}" for i in range(4)}
            self.assertEqual({p.name for p in Path(tmp).iterdir() if p.is_dir()}, expected_names)

            lock = threading.Lock()
            active = set()
            collisions = []
            max_active = 0
            barrier = threading.Barrier(2, timeout=5)

            def worker(item):
                nonlocal max_active
                with pool.acquire() as home:
                    with lock:
                        if home in active:
                            collisions.append((item, home))
                        active.add(home)
                        max_active = max(max_active, len(active))
                    if item < 2:
                        barrier.wait(timeout=5)
                    time.sleep(0.004)
                    with lock:
                        active.remove(home)
                    return home.name

            results = list(conformance_pool.run_ordered(range(20), worker, jobs=4))
            self.assertEqual(collisions, [])
            self.assertGreaterEqual(max_active, 2)
            self.assertTrue(all(name in expected_names for _, name in results))
            self.assertEqual(active, set())

    def test_home_released_on_exception(self):
        with tempfile.TemporaryDirectory() as tmp:
            pool = conformance_pool.WorkerHomePool(tmp, jobs=1)
            with self.assertRaises(RuntimeError):
                with pool.acquire():
                    raise RuntimeError("boom")
            with pool.acquire() as home:
                self.assertEqual(home.name, "worker-home-0")

    def test_jobs_one_executes_inline_and_honors_stop_event(self):
        caller_tid = threading.get_ident()
        stop = threading.Event()
        seen = []

        def worker(item):
            seen.append((item, threading.get_ident()))
            if item == 2:
                stop.set()
            return item

        got = list(conformance_pool.run_ordered(range(10), worker, jobs=1, stop_event=stop))
        self.assertEqual(got, [(0, 0), (1, 1), (2, 2)])
        self.assertEqual(seen, [(0, caller_tid), (1, caller_tid), (2, caller_tid)])

    def test_stop_event_stops_scheduling_new_items_in_pool(self):
        stop = threading.Event()
        lock = threading.Lock()
        started = []

        def worker(item):
            with lock:
                started.append(item)
            time.sleep(0.005)
            if item == 2:
                stop.set()
            return item

        got = list(conformance_pool.run_ordered(range(60), worker, jobs=4, stop_event=stop))
        got_items = [item for item, _ in got]
        self.assertIn(2, got_items)
        self.assertLess(len(got_items), 60)
        self.assertLess(len(started), 60)
        self.assertEqual(got_items, sorted(got_items))

    def test_consumer_stop_event_without_break_exits_cleanly(self):
        stop = threading.Event()
        lock = threading.Lock()
        started = []

        def worker(item):
            with lock:
                started.append(item)
            time.sleep(0.005)
            return item

        got_items = []
        for item, _ in conformance_pool.run_ordered(range(60), worker, jobs=4, stop_event=stop):
            got_items.append(item)
            if item == 1:
                stop.set()

        self.assertLess(len(got_items), 60)
        self.assertLess(len(started), 60)
        self.assertEqual(got_items, sorted(got_items))

    def test_preset_stop_event_yields_nothing(self):
        for jobs in (1, 4):
            stop = threading.Event()
            stop.set()
            called = []
            got = list(conformance_pool.run_ordered(range(5), called.append, jobs=jobs, stop_event=stop))
            self.assertEqual(got, [])
            self.assertEqual(called, [])

    def test_run_ordered_propagates_worker_exception(self):
        def worker(item):
            time.sleep(0.002)
            if item == 3:
                raise RuntimeError("worker boom")
            return item

        with self.assertRaisesRegex(RuntimeError, "worker boom"):
            list(conformance_pool.run_ordered(range(12), worker, jobs=4))


class RunMergeUnpackAliasMockedTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.cases = runpy.run_path(str(JIT_TEST / "gen-altivec-vectors.py"))["MERGE_UNPACK_CASES"]
        cls.by_hex = {case["hex"]: case for case in cls.cases}

    def _run_mocked(self, argv, jobs, *, timeout_hex=None):
        runner = load_module(JIT_TEST / "run-merge-unpack-alias.py", "run_merge_unpack_alias")
        lock = threading.Lock()
        active_homes = set()
        collisions = []
        observed_homes = set()

        def fake_run(cmd, env=None, capture_output=False, text=False, timeout=None, **_kwargs):
            home = Path(env["HOME"])
            self.assertTrue(home.is_dir(), f"missing HOME dir {home}")
            self.assertRegex(home.name, r"^worker-home-\d+$")
            with lock:
                if home in active_homes:
                    collisions.append(home)
                active_homes.add(home)
                observed_homes.add(home.name)
            try:
                case = self.by_hex[env["NS_TEST_HEX"]]
                is_jit = env.get("NS_TEST_JIT") == "1"
                # Stagger interpreter vs JIT delays to exercise out-of-order completion.
                time.sleep(0.0002 if is_jit else 0.0015)
                if timeout_hex is not None and env["NS_TEST_HEX"] == timeout_hex and is_jit:
                    raise subprocess.TimeoutExpired(cmd, timeout or 30, output="", stderr="")
                gprs = " ".join(
                    f"GPR{reg}={case['expected'].get(reg, reg * 0x01010101):08x}"
                    for reg in range(32)
                )
                lines = [f"REGDUMP: {gprs}"]
                if is_jit:
                    pc = f"{case['target_pc']:08x}"
                    word = f"{case['target']:08x}"
                    lines.append(f"JIT-DBG {pc}: source +0 op={word}")
                    skip_env = case["skip_env"]
                    forced = skip_env in env
                    if case["default_bridge"] or forced:
                        lines.append(f"JIT-DBG {pc}: compile_one FALLBACK->inline-interp at +0 op={word}")
                    lines.append(f"JIT-DBG {pc}: compiled n=1 complete=1")
                    lines.append("NS_TEST_JIT: native blocks executed=1 reached_sentinel=1")
                    if forced:
                        lines.append(f"[JIT] {skip_env}: AltiVec sub-opcodes {case['skip_value']} skipped")
                stderr = "\n".join(lines) + "\n"
                stdout = f"mocked {case['name']}\n"
                return subprocess.CompletedProcess(cmd, 0, stdout=stdout, stderr=stderr)
            finally:
                with lock:
                    active_homes.remove(home)

        buf = io.StringIO()
        with mock.patch.dict(os.environ, {"NS_JIT_TEST_JOBS": str(jobs)}), \
                mock.patch.object(sys, "argv", argv), \
                mock.patch.object(subprocess, "check_output", return_value="0" * 40 + "\n"), \
                mock.patch.object(subprocess, "run", side_effect=fake_run), \
                contextlib.redirect_stdout(buf):
            rc = runner.main()
        self.assertEqual(collisions, [])
        return rc, buf.getvalue(), observed_homes

    def test_serial_vs_parallel_parity_and_corrupt_oracle(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            fake_bin = root / "SheepShaver"
            fake_bin.write_text("#!/bin/sh\nexit 0\n")
            fake_bin.chmod(0o755)

            out1 = root / "out1"
            out4 = root / "out4"
            out_corrupt = root / "out_corrupt"
            out_timeout = root / "out_timeout"

            rc1, log1, homes1 = self._run_mocked(
                ["run-merge-unpack-alias.py", "--binary", str(fake_bin), "--output", str(out1)],
                jobs=1,
            )
            rc4, log4, homes4 = self._run_mocked(
                ["run-merge-unpack-alias.py", "--binary", str(fake_bin), "--output", str(out4)],
                jobs=4,
            )
            self.assertFalse(rc1)
            self.assertFalse(rc4)
            self.assertEqual(homes1, {"worker-home-0"})
            self.assertTrue(homes4 <= {f"worker-home-{i}" for i in range(4)})
            self.assertGreaterEqual(len(homes4), 2)

            expected_runs = sum(2 if c["default_bridge"] else 3 for c in self.cases)
            m1 = json.loads((out1 / "results.json").read_text())
            m4 = json.loads((out4 / "results.json").read_text())
            self.assertEqual(m1["failures"], 0)
            self.assertEqual(m1["control_rejections"], expected_runs)
            self.assertEqual(len(m1["results"]), expected_runs)
            self.assertEqual(
                (out1 / "results.json").read_text().replace(str(out1), "<OUT>"),
                (out4 / "results.json").read_text().replace(str(out4), "<OUT>"),
            )

            norm1 = log1.replace(str(out1), "<OUT>")
            norm4 = log4.replace(str(out4), "<OUT>")
            self.assertEqual(norm1, norm4)

            for path1 in sorted(out1.glob("*.std*")):
                path4 = out4 / path1.name
                self.assertTrue(path4.exists(), f"missing {path4.name}")
                self.assertEqual(path1.read_text(), path4.read_text())

            # Negative control: --corrupt-oracle must fail case_index == 0 routes.
            rc_c, _, _ = self._run_mocked(
                ["run-merge-unpack-alias.py", "--binary", str(fake_bin),
                 "--output", str(out_corrupt), "--corrupt-oracle"],
                jobs=4,
            )
            self.assertTrue(rc_c)
            mc = json.loads((out_corrupt / "results.json").read_text())
            first_routes = 2 if self.cases[0]["default_bridge"] else 3
            self.assertEqual(mc["failures"], first_routes)
            self.assertEqual(mc["control_rejections"], expected_runs)
            self.assertEqual([r["passed"] for r in mc["results"][:first_routes + 1]],
                             [False] * first_routes + [True])

            # Early stop: FATAL-HARNESS timeout stops at exact (case_index=2, jit) row.
            rc_t, _, _ = self._run_mocked(
                ["run-merge-unpack-alias.py", "--binary", str(fake_bin), "--output", str(out_timeout)],
                jobs=4,
                timeout_hex=self.cases[2]["hex"],
            )
            self.assertTrue(rc_t)
            mt = json.loads((out_timeout / "results.json").read_text())
            expected_prefix = sum(2 if c["default_bridge"] else 3 for c in self.cases[:2]) + 2
            self.assertEqual(len(mt["results"]), expected_prefix)
            self.assertEqual(mt["results"][-1]["name"], self.cases[2]["name"])
            self.assertEqual(mt["results"][-1]["route"], "jit")
            self.assertIn("FATAL-HARNESS: child timed out after 30 seconds",
                          mt["results"][-1]["infrastructure_errors"])


class RunVectorsPoolTest(unittest.TestCase):
    def test_parallel_and_serial_output_parity_and_isolation(self):
        pool_mod = load_module(JIT_TEST / "run_vectors_pool.py", "run_vectors_pool")
        vectors = [("vec_a", "38600001"), ("vec_b", "38600002"), ("vec_c", "38600003")]

        def run_case(mode: str, jobs: int, root: Path):
            tsv = root / "vectors.tsv"
            tsv.write_text("".join(f"{n}\t{h}\n" for n, h in vectors), encoding="utf-8")
            run_dir = root / f"run-{mode}-{jobs}"
            run_dir.mkdir()
            lock = threading.Lock()
            active_homes = set()
            collisions = []
            seen_envs = {}

            def fake_run(cmd, env=None, stdout=None, stderr=None, timeout=None, check=False):
                self.assertEqual(timeout, pool_mod.PER_SPAWN_TIMEOUT_S)
                home = Path(env["HOME"])
                self.assertTrue(home.is_dir())
                self.assertTrue((home / "prefs").is_file())
                with lock:
                    if home in active_homes:
                        collisions.append(home)
                    active_homes.add(home)
                try:
                    time.sleep(0.002 if env["NS_TEST_JIT"] else 0.005)
                    if env["NS_TEST_HEX"] == "38600003" and env["NS_TEST_JIT"] == "1":
                        raise subprocess.TimeoutExpired(cmd, timeout)
                    stdout.write(
                        f"banner\nREGDUMP: GPR3={env['NS_TEST_HEX']} JIT={env['NS_TEST_JIT']}\n".encode()
                    )
                    stdout.flush()
                    with lock:
                        seen_envs[home.name] = (
                            env["NS_TEST_HEX"],
                            env["NS_TEST_JIT"],
                            env["NS_TEST_REQUIRE_FPU_EXCEPTIONS"],
                        )
                    return subprocess.CompletedProcess(cmd, 0)
                finally:
                    with lock:
                        active_homes.remove(home)

            with mock.patch.dict(os.environ, {"NS_JIT_TEST_JOBS": str(jobs)}), \
                    mock.patch.object(pool_mod.subprocess, "run", side_effect=fake_run):
                rc = pool_mod.main([
                    "--bin", "/fake/SheepShaver",
                    "--run-dir", str(run_dir),
                    "--mode", mode,
                    "--vectors", str(tsv),
                    "--fpu-exceptions", "1",
                ])
            self.assertEqual(rc, 0)
            self.assertEqual(collisions, [])
            return run_dir, seen_envs

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            d1, e1 = run_case("jit", 1, root)
            d4, e4 = run_case("jit", 4, root)
            self.assertEqual(e1, e4)
            for name, _ in vectors:
                for suffix in ("-run1.txt", "-run2.txt"):
                    self.assertEqual(
                        (d1 / f"{name}{suffix}").read_bytes(),
                        (d4 / f"{name}{suffix}").read_bytes(),
                    )
            # Timed-out arm still produces empty regdump file without crashing pool.
            self.assertEqual((d4 / "vec_c-run2.txt").read_bytes(), b"")
            self.assertIn("test-vec_a", e4)
            self.assertIn("test-vec_a_jit", e4)
            self.assertEqual(e4["test-vec_a_jit"], ("38600001", "1", "1"))

            di, ei = run_case("interp", 2, root)
            self.assertIn("test-vec_a_r2", ei)
            self.assertEqual(ei["test-vec_a_r2"], ("38600001", "", "1"))
            self.assertIn(b"REGDUMP:", (di / "vec_c-run2.txt").read_bytes())

            # Invalid NS_JIT_TEST_JOBS exits 2 cleanly.
            tsv = root / "vectors.tsv"
            with mock.patch.dict(os.environ, {"NS_JIT_TEST_JOBS": "0"}):
                rc = pool_mod.main([
                    "--bin", "/fake/SheepShaver",
                    "--run-dir", str(di),
                    "--mode", "jit",
                    "--vectors", str(tsv),
                ])
            self.assertEqual(rc, 2)


if __name__ == "__main__":
    unittest.main()
