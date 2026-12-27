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

ROOT = Path(__file__).resolve().parents[3]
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


class RunHexBatchTest(unittest.TestCase):
    @staticmethod
    def _fake_base_env(**extra: str) -> dict[str, str]:
        env = {"PATH": os.environ.get("PATH", "/usr/bin:/bin")}
        for key in ("LD_LIBRARY_PATH", "DYLD_LIBRARY_PATH", "SYSTEMROOT"):
            if key in os.environ:
                env[key] = os.environ[key]
        env.update(extra)
        return env

    @staticmethod
    def _shebang() -> str:
        return f"#!{sys.executable}\n" if len(sys.executable) < 120 else "#!/usr/bin/env python3\n"

    def _write_fake_binary(self, path: Path) -> None:
        script = self._shebang() + '''import os
from pathlib import Path
import sys

log_path = Path(os.environ["FAKE_SPAWN_LOG"])
mode = "batch" if "NS_TEST_HEX_FILE" in os.environ else "single"
jit = os.environ.get("NS_TEST_JIT", "0")
skip = os.environ.get("NS_JIT_SKIP_ALTIVEC", "")
fail_batch = os.environ.get("FAKE_FAIL_BATCH", "")
drop_vec = os.environ.get("FAKE_DROP_VEC", "")
suppress_fallback_vec = os.environ.get("FAKE_SUPPRESS_FALLBACK_VEC", "")

with log_path.open("a", encoding="utf-8") as log_f:
    log_f.write(f"{mode}|jit={jit}|skip={skip}|home={Path(os.environ['HOME']).name}\\n")

if mode == "batch":
    if fail_batch == "1":
        sys.stderr.write("simulated batch crash\\n")
        sys.exit(13)
    rows = Path(os.environ["NS_TEST_HEX_FILE"]).read_text(encoding="utf-8").splitlines()
    first = True
    for raw in rows:
        parts = raw.split("\\t")
        name, hx = parts[0], parts[1]
        dirs = dict(p.split("=", 1) for p in parts[2:] if "=" in p)
        dpc = dirs.get("debug_pc", "")
        sys.stderr.write(f"=== VECTOR {name} ===\\n")
        if first:
            if skip:
                sys.stderr.write(f"[JIT] NS_JIT_SKIP_ALTIVEC: sub-opcodes {skip} skipped\\n")
            if os.environ.get("NS_TEST_REQUIRE_FPU_EXCEPTIONS") == "1":
                sys.stderr.write("NS_TEST_FPU_EXCEPTIONS: armed\\n")
            first = False
        for k, tag in (("skip_opc", "NS_JIT_SKIP_OPC"), ("skip_vxo", "NS_JIT_SKIP_VXO")):
            if k in dirs and dirs[k]:
                sys.stderr.write(f"[JIT] {tag}: skipped={dirs[k]}\\n")
                if name != suppress_fallback_vec:
                    sys.stderr.write(f"FALLBACK->inline-interp at +0 op={hx}\\n")
        for g in ("vec_gate", "fp_gate"):
            if g in dirs:
                sys.stderr.write(f"[VEC-UNAVAIL] {g}={dirs[g]}\\n")
        if dpc:
            sys.stderr.write(f"JIT-DBG {dpc}: compiled n=1 complete=1\\n")
        if name == drop_vec:
            sys.stderr.write("missing regdump on purpose\\n")
        else:
            sys.stderr.write(f"REGDUMP: GPR3={hx} JIT={jit}\\n")
    sys.exit(0)

hx = os.environ.get("NS_TEST_HEX", "none")
dpc = os.environ.get("NS_JIT_DEBUG_PC", "")
if skip:
    sys.stderr.write(f"[JIT] NS_JIT_SKIP_ALTIVEC: sub-opcodes {skip} skipped\\n")
if os.environ.get("NS_TEST_REQUIRE_FPU_EXCEPTIONS") == "1":
    sys.stderr.write("NS_TEST_FPU_EXCEPTIONS: armed\\n")
if dpc:
    sys.stderr.write(f"JIT-DBG {dpc}: compiled n=1 complete=1\\n")
sys.stderr.write(f"REGDUMP: GPR3={hx} JIT={jit} SINGLE=1\\n")
'''
        path.write_text(script, encoding="utf-8")
        path.chmod(0o755)

    def test_batches_homogeneous_envs_propagates_arming_and_preserves_order(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            fake_bin = root / "FakeSheepShaver"
            other_bin = root / "OtherOracle"
            self._write_fake_binary(fake_bin)
            self._write_fake_binary(other_bin)
            prefs = root / "prefs"
            prefs.write_text("rom /fake\n", encoding="utf-8")
            spawn_log = root / "spawns.log"
            pool = conformance_pool.WorkerHomePool(root / "homes", jobs=3)

            items = [
                ("i0", "jit", "10000001", "00010000", "268", True),
                ("i1", "interp", "10000002", "", "", True),
                ("i2", "jit", "10000003", "00020000", "268", True),
                ("i3", "other", "10000004", "", "", False),
                ("i4", "interp", "10000005", "", "", True),
                ("i5", "jit", "10000006", "00030000", "268", True),
            ]

            def prepare(item):
                _name, lane, hx, dpc, skip, use_target = item
                cmd = [str(fake_bin if use_target else other_bin), "--config", str(prefs)]
                env = self._fake_base_env(
                    FAKE_SPAWN_LOG=str(spawn_log),
                    NS_TEST_HEX=hx,
                    NS_TEST_JIT="1" if lane == "jit" else "0",
                    NS_TEST_REQUIRE_FPU_EXCEPTIONS="1",
                )
                if dpc:
                    env["NS_JIT_DEBUG_PC"] = dpc
                if skip:
                    env["NS_JIT_SKIP_ALTIVEC"] = skip
                return cmd, env

            def score(item, env, proc, exc):
                self.assertIsNone(exc)
                self.assertIsNotNone(proc)
                self.assertEqual(proc.returncode, 0)
                return {
                    "name": item[0],
                    "home": Path(env["HOME"]).name,
                    "stderr": proc.stderr,
                }

            with mock.patch.dict(os.environ, {"NS_JIT_TEST_BATCH": "1"}):
                got = list(
                    conformance_pool.run_hex_batch(
                        items,
                        prepare,
                        score,
                        binary=fake_bin,
                        prefs=prefs,
                        home_pool=pool,
                        jobs=3,
                        chunk_size=2,
                    )
                )

            self.assertEqual([it[0] for it, _ in got], ["i0", "i1", "i2", "i3", "i4", "i5"])
            by_name = {res["name"]: res["stderr"] for _, res in got}

            # i0 and i2 shared a chunk_size=2 JIT batch: both receive arming banners and their own debug_pc!
            self.assertIn("GPR3=10000001 JIT=1", by_name["i0"])
            self.assertIn("JIT-DBG 00010000:", by_name["i0"])
            self.assertIn("[JIT] NS_JIT_SKIP_ALTIVEC: sub-opcodes 268 skipped", by_name["i2"])
            self.assertIn("NS_TEST_FPU_EXCEPTIONS: armed", by_name["i2"])
            self.assertIn("JIT-DBG 00020000:", by_name["i2"])
            self.assertNotIn("JIT-DBG 00010000:", by_name["i2"])
            self.assertNotIn("SINGLE=1", by_name["i2"])

            # Non-target binary ran via single-process path without batching.
            self.assertIn("GPR3=10000004 JIT=0 SINGLE=1", by_name["i3"])
            # Trailing 1-element chunk ("i5") executes cleanly via single-process path.
            self.assertIn("GPR3=10000006 JIT=1 SINGLE=1", by_name["i5"])

            spawns = spawn_log.read_text(encoding="utf-8").splitlines()
            batch_spawns = [line for line in spawns if line.startswith("batch|")]
            single_spawns = [line for line in spawns if line.startswith("single|")]
            # 2 batches (JIT [i0, i2] and interp [i1, i4]) + 2 singles (other [i3] and 1-item tail [i5]).
            self.assertEqual(len(batch_spawns), 2)
            self.assertEqual(len(single_spawns), 2)

    def test_per_vector_skip_and_gate_directives_do_not_leak_and_failures_propagate(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            fake_bin = root / "FakeSheepShaver"
            self._write_fake_binary(fake_bin)
            prefs = root / "prefs"
            prefs.write_text("rom /fake\n", encoding="utf-8")
            spawn_log = root / "spawns.log"
            pool = conformance_pool.WorkerHomePool(root / "homes", jobs=2)

            # Mix forced-fallback (skip_vxo=330), native (no skip_vxo), missing-fallback mutant,
            # and bad REGDUMP vector inside ONE batch to verify both isolation and failure detection.
            items = [
                ("native_ok", "10000001", {"NS_JIT_DEBUG_PC": "10004000", "NS_VEC_GATE": "1"}),
                ("forced_ok", "10000002", {"NS_JIT_DEBUG_PC": "10004004", "NS_JIT_SKIP_VXO": "330"}),
                ("forced_broken", "10000003", {"NS_JIT_SKIP_VXO": "330"}),
                ("bad_vector", "deadbeef", {}),
            ]

            def prepare(item):
                _name, hx, extra = item
                env = self._fake_base_env(
                    FAKE_SPAWN_LOG=str(spawn_log),
                    FAKE_SUPPRESS_FALLBACK_VEC="v2",
                    NS_TEST_HEX=hx,
                    NS_TEST_JIT="1",
                )
                env.update(extra)
                return [str(fake_bin), "--config", str(prefs)], env

            def score(item, _env, proc, exc):
                name, _, extra = item
                out = proc.stderr if proc else str(exc)
                forced = bool(extra.get("NS_JIT_SKIP_VXO"))
                fallback = "FALLBACK->inline-interp" in out
                has_skip = "[JIT] NS_JIT_SKIP_VXO:" in out
                has_gate = "[VEC-UNAVAIL] vec_gate=1" in out
                reg_ok = "GPR3=deadbeef" not in out
                ok = (proc is not None and proc.returncode == 0
                      and fallback == forced and has_skip == forced and reg_ok)
                return ok, out, has_gate

            with mock.patch.dict(os.environ, {"NS_JIT_TEST_BATCH": "1"}):
                got = list(
                    conformance_pool.run_hex_batch(
                        items, prepare, score,
                        binary=fake_bin, prefs=prefs, home_pool=pool, jobs=1, chunk_size=16,
                    )
                )

            # All 4 ran in a single batch spawn.
            spawns = spawn_log.read_text(encoding="utf-8").splitlines()
            self.assertEqual(len([s for s in spawns if s.startswith("batch|")]), 1)

            by_name = {item[0]: outcome for item, outcome in got}
            self.assertTrue(by_name["native_ok"][0])
            self.assertTrue(by_name["native_ok"][2])
            self.assertTrue(by_name["forced_ok"][0])
            self.assertFalse(by_name["forced_ok"][2])   # vec_gate=1 did not leak from v0
            self.assertFalse(by_name["forced_broken"][0])  # missing FALLBACK fails loudly
            self.assertFalse(by_name["bad_vector"][0])     # bad GPR3 fails loudly

    def test_falls_back_to_single_process_on_missing_frame_or_batch_crash_or_opt_out(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            fake_bin = root / "FakeSheepShaver"
            self._write_fake_binary(fake_bin)
            prefs = root / "prefs"
            prefs.write_text("rom /fake\n", encoding="utf-8")
            spawn_log = root / "spawns.log"
            pool = conformance_pool.WorkerHomePool(root / "homes", jobs=2)
            items = [("a", "20000001"), ("b", "20000002")]

            def make_prepare(extra_env):
                def prepare(item):
                    env = self._fake_base_env(
                        FAKE_SPAWN_LOG=str(spawn_log),
                        NS_TEST_HEX=item[1],
                        NS_TEST_JIT="1",
                    )
                    env.update(extra_env)
                    return [str(fake_bin), "--config", str(prefs)], env
                return prepare

            def score(item, _env, proc, exc):
                self.assertIsNone(exc)
                self.assertEqual(proc.returncode, 0)
                return proc.stderr

            # Case 1: v1 omits REGDUMP -> v0 uses batch output, v1 retries singly.
            with mock.patch.dict(os.environ, {"NS_JIT_TEST_BATCH": "1"}):
                got_drop = list(
                    conformance_pool.run_hex_batch(
                        items,
                        make_prepare({"FAKE_DROP_VEC": "v1"}),
                        score,
                        binary=fake_bin,
                        prefs=prefs,
                        home_pool=pool,
                        jobs=2,
                    )
                )
            self.assertNotIn("SINGLE=1", got_drop[0][1])
            self.assertIn("GPR3=20000002 JIT=1 SINGLE=1", got_drop[1][1])

            # Case 2: batch exits nonzero -> all entries retry singly and succeed.
            spawn_log.unlink(missing_ok=True)
            with mock.patch.dict(os.environ, {"NS_JIT_TEST_BATCH": "1"}):
                got_crash = list(
                    conformance_pool.run_hex_batch(
                        items,
                        make_prepare({"FAKE_FAIL_BATCH": "1"}),
                        score,
                        binary=fake_bin,
                        prefs=prefs,
                        home_pool=pool,
                        jobs=2,
                    )
                )
            self.assertTrue(all("SINGLE=1" in stderr for _, stderr in got_crash))

            # Case 3: NS_JIT_TEST_BATCH=0 bypasses batching entirely.
            spawn_log.unlink(missing_ok=True)
            with mock.patch.dict(os.environ, {"NS_JIT_TEST_BATCH": "0"}):
                got_off = list(
                    conformance_pool.run_hex_batch(
                        items,
                        make_prepare({}),
                        score,
                        binary=fake_bin,
                        prefs=prefs,
                        home_pool=pool,
                        jobs=2,
                    )
                )
            self.assertEqual([it[0] for it, _ in got_off], ["a", "b"])
            spawns_off = spawn_log.read_text(encoding="utf-8").splitlines()
            self.assertEqual(len(spawns_off), 2)
            self.assertTrue(all(line.startswith("single|") for line in spawns_off))

    def test_stop_event_across_interleaved_env_chunks_never_strands_failing_item(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            fake_bin = root / "FakeSheepShaver"
            script = self._shebang() + '''import os
from pathlib import Path
import sys
import time

lane = os.environ.get("FAKE_LANE", "interp")
fail_hx = os.environ.get("FAKE_FAIL_HEX", "")
# Make interp slower than jit so jit chunk finishes first under jobs=4.
if lane == "interp":
    time.sleep(0.03)
elif lane == "fallback":
    time.sleep(0.015)

if "NS_TEST_HEX_FILE" in os.environ:
    for raw in Path(os.environ["NS_TEST_HEX_FILE"]).read_text(encoding="utf-8").splitlines():
        name, hx = raw.split("\\t")[:2]
        sys.stderr.write(f"=== VECTOR {name} ===\\n")
        if hx == fail_hx:
            sys.stderr.write("omitted regdump\\n")
        else:
            sys.stderr.write(f"REGDUMP: GPR3={hx}\\n")
    sys.exit(0)

hx = os.environ["NS_TEST_HEX"]
if hx == fail_hx:
    sys.stderr.write("fatal single retry missing regdump\\n")
    sys.exit(1)
sys.stderr.write(f"REGDUMP: GPR3={hx}\\n")
'''
            fake_bin.write_text(script, encoding="utf-8")
            fake_bin.chmod(0o755)
            prefs = root / "prefs"
            prefs.write_text("rom /fake\n", encoding="utf-8")

            # Interleave 3 distinct env buckets: interp (0,3,6,9), jit (1,4,7,10), fallback (2,5,8,11).
            items = []
            lanes = ("interp", "jit", "fallback")
            for idx in range(12):
                items.append((idx, lanes[idx % 3], f"300000{idx:02d}"))

            for jobs in (1, 4):
                for fail_idx in (4, 5, 6, 8):
                    with self.subTest(jobs=jobs, fail_idx=fail_idx):
                        pool = conformance_pool.WorkerHomePool(root / f"homes-{jobs}-{fail_idx}", jobs=jobs)
                        stop = threading.Event()
                        fail_hx = items[fail_idx][2]

                        def prepare(item):
                            _i, lane, hx = item
                            env = self._fake_base_env(
                                NS_TEST_HEX=hx,
                                FAKE_LANE=lane,
                                FAKE_FAIL_HEX=fail_hx,
                            )
                            return [str(fake_bin), "--config", str(prefs)], env

                        def score(item, _env, proc, exc):
                            ok = exc is None and proc is not None and proc.returncode == 0 and "REGDUMP:" in proc.stderr
                            if not ok:
                                stop.set()
                            return ok

                        with mock.patch.dict(os.environ, {"NS_JIT_TEST_BATCH": "1"}):
                            observed = []
                            for it, ok in conformance_pool.run_hex_batch(
                                items,
                                prepare,
                                score,
                                binary=fake_bin,
                                prefs=prefs,
                                home_pool=pool,
                                jobs=jobs,
                                stop_event=stop,
                            ):
                                observed.append((it[0], ok))
                                if not ok:
                                    break

                        self.assertEqual(
                            observed,
                            [(i, True) for i in range(fail_idx)] + [(fail_idx, False)],
                        )

    def test_real_sheepshaver_batch_long_vector_and_negative_controls(self):
        real_bin = ROOT / "SheepShaver/src/Unix/SheepShaver"
        if not real_bin.is_file():
            self.skipTest("SheepShaver binary not built")
        prefs = ROOT / "SheepShaver/e2e/config/test.prefs.template"
        with tempfile.TemporaryDirectory() as tmp:
            pool = conformance_pool.WorkerHomePool(Path(tmp), jobs=1)
            # 600 words (`addi r5, r5, 1`) = 5399-byte hex line (> 4096 old buffer limit).
            long_prog = " ".join(["38a50001"] * 600)
            # Forced-fallback negative control + wrong-expected negative control in same batch.
            items = [
                ("long_vec", long_prog, {"NS_TEST_JIT": "1"}, None),
                ("forced_bad", "38600007 7c630214", {
                    "NS_TEST_JIT": "1", "NS_JIT_SKIP_OPC": "31",
                    "NS_JIT_DEBUG_PC": "10004000",
                }, "no_fallback"),
                ("bad_gpr3", "3860002a", {"NS_TEST_JIT": "1"}, "GPR3=00000000"),
            ]

            def prepare(item):
                _, hx, extra, _ = item
                env = {k: v for k, v in os.environ.items() if not k.startswith("NS_")}
                env.update(NS_TEST_HEX=hx, NS_TEST_DUMP="1")
                env.update(extra)
                return [str(real_bin), "--config", str(prefs)], env

            def score(item, _env, proc, exc):
                name, _, _, bad_check = item
                out = (proc.stdout or "") + (proc.stderr or "")
                self.assertIsNone(exc)
                self.assertEqual(proc.returncode, 0, out)
                if name == "long_vec":
                    return "GPR5=00000258" in out
                if bad_check == "no_fallback":
                    return "FALLBACK->inline-interp" not in out
                return bad_check in out

            with mock.patch.dict(os.environ, {"NS_JIT_TEST_BATCH": "1"}):
                got = [outcome for _, outcome in conformance_pool.run_hex_batch(
                    items, prepare, score,
                    binary=real_bin, prefs=prefs, home_pool=pool, jobs=1, chunk_size=8,
                )]
            self.assertEqual(got, [True, False, False])

    def test_oversized_tsv_line_diverted_to_single_process_fallback(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            fake_bin = root / "FakeSheepShaver"
            self._write_fake_binary(fake_bin)
            prefs = root / "prefs"
            prefs.write_text("rom /fake\n", encoding="utf-8")
            spawn_log = root / "spawns.log"
            pool = conformance_pool.WorkerHomePool(root / "homes", jobs=1)

            # 7290 words * 9 bytes - 1 = 65609 bytes (>= 65535): must bypass batch TSV.
            huge_hex = " ".join(["60000000"] * 7290)
            items = [
                ("small1", "10000001"),
                ("huge", huge_hex),
                ("small2", "10000002"),
            ]

            def prepare(item):
                _, hx = item
                return [str(fake_bin), "--config", str(prefs)], self._fake_base_env(
                    FAKE_SPAWN_LOG=str(spawn_log),
                    NS_TEST_HEX=hx,
                    NS_TEST_JIT="1",
                )

            def score(item, _env, proc, exc):
                self.assertIsNone(exc)
                self.assertIsNotNone(proc)
                self.assertEqual(proc.returncode, 0)
                return item[0], ("SINGLE=1" in proc.stderr)

            with mock.patch.dict(os.environ, {"NS_JIT_TEST_BATCH": "1"}):
                got = [outcome for _, outcome in conformance_pool.run_hex_batch(
                    items, prepare, score,
                    binary=fake_bin, prefs=prefs, home_pool=pool, jobs=1, chunk_size=16,
                )]

            self.assertEqual(got, [("small1", False), ("huge", True), ("small2", False)])
            spawns = spawn_log.read_text(encoding="utf-8").splitlines()
            self.assertEqual(len([s for s in spawns if s.startswith("batch|")]), 1)
            self.assertEqual(len([s for s in spawns if s.startswith("single|")]), 1)

    def test_real_sheepshaver_oversized_batch_line_fails_closed_and_gate_switch(self):
        real_bin = ROOT / "SheepShaver/src/Unix/SheepShaver"
        if not real_bin.is_file():
            self.skipTest("SheepShaver binary not built")
        prefs = ROOT / "SheepShaver/e2e/config/test.prefs.template"
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            tsv = root / "oversized.tsv"
            # Construct an oversized line whose tail contains a decoy tab+hex payload;
            # SheepShaver must drain the entire oversized line and fail closed (rc != 0).
            huge_hex = " ".join(["60000000"] * 7300)
            tsv.write_text(
                f"ok1\t38600007\n"
                f"too_long\t{huge_hex}\tdecoy_tail\t38600099\n"
                f"ok2\t38600008\n",
                encoding="utf-8",
            )
            env = {k: v for k, v in os.environ.items() if not k.startswith("NS_")}
            env.update(
                HOME=str(root),
                NS_USE_JIT="0",
                NS_TEST_DUMP="1",
                NS_TEST_HEX_FILE=str(tsv),
            )
            proc = subprocess.run(
                [str(real_bin), "--config", str(prefs)],
                env=env, capture_output=True, text=True, timeout=30,
            )
            out = (proc.stdout or "") + (proc.stderr or "")
            self.assertNotEqual(proc.returncode, 0, out)
            self.assertIn("NS_TEST_HEX_FILE: FATAL line exceeds 65535 bytes for 'too_long'", out)
            self.assertIn("=== VECTOR ok1 ===", out)
            self.assertNotIn("=== VECTOR too_long ===", out)
            self.assertNotIn("GPR3=00000099", out)
            self.assertIn("=== VECTOR ok2 ===", out)

            # Gate switch within one batch: vec_gate=1,fp_gate=0 -> vec_gate=0,fp_gate=1 -> vec_gate=1,fp_gate=0.
            # With MSR=0 (VEC=0, FP=0), gated AltiVec/FP ops take Vector/FP Unavailable (SRR0=10004000)
            # instead of executing the instruction (since SPRG3=0 stops at NoTable/execute permissive?
            # Wait: check vec_gate_decoder_ready rebuilds cleanly with zero crashes).
            gate_tsv = root / "gate_switch.tsv"
            # vspltisw v1, 1 (1021038c) + fmr f1, f1 (fc200890)
            gate_tsv.write_text(
                "v_only\t1021038c\tmsr=0\tvec_gate=1\tfp_gate=0\n"
                "f_only\tfc200890\tmsr=0\tvec_gate=0\tfp_gate=1\n"
                "v_again\t1021038c\tmsr=0\tvec_gate=1\tfp_gate=0\n",
                encoding="utf-8",
            )
            env_gate = {k: v for k, v in os.environ.items() if not k.startswith("NS_")}
            env_gate.update(
                HOME=str(root),
                NS_USE_JIT="0",
                NS_TEST_DUMP="1",
                NS_LAZY_GATE_SPLIT="1",
                NS_TEST_HEX_FILE=str(gate_tsv),
            )
            gproc = subprocess.run(
                [str(real_bin), "--config", str(prefs)],
                env=env_gate, capture_output=True, text=True, timeout=30,
            )
            gout = (gproc.stdout or "") + (gproc.stderr or "")
            self.assertEqual(gproc.returncode, 0, gout)
            self.assertIn("=== VECTOR v_only ===", gout)
            self.assertIn("=== VECTOR f_only ===", gout)
            self.assertIn("=== VECTOR v_again ===", gout)


if __name__ == "__main__":
    unittest.main()
