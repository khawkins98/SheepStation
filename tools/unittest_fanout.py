#!/usr/bin/env python3
"""Run a ``python3 -m unittest [-v] mod1 mod2 ...`` command in parallel worker processes.

Usage:
  unittest_fanout.py [-j N] [--serial MOD[,MOD]] [--shard MOD:K[,MOD2:M]] \
      [--task-timeout SECONDS] [--durations FILE] \
      -- python3 [opts] -m unittest [-v] mod ...

WHY (technical): ``make test-tools-ci`` runs ~170+ modules and ~2,500+ tests in ONE serial
interpreter. Nearly all of that wall time is subprocess, sleep, and compiler wait inside
independent modules, so it parallelises well across worker processes. Moreover, a handful of
I/O-bound modules (such as ``test_ns_boot_lock`` and ``test_qemu_rig_probe_policy``) each
exceed 300 s on CI, so module-level fanout alone leaves a multi-minute single-module tail;
explicit ``--shard MOD:K`` partitions those stateless modules into K round-robin test-ID
shards so all workers stay busy.
Plain terms: the same tests, in the same checkout, finish several times sooner without
dropping or weakening a single test.

WHAT IS UNCHANGED: the module list, the interpreter flags, the working directory and the
environment (except a private per-worker ``TMPDIR``/``TMP``/``TEMP`` cleaned up on exit) all
come from the wrapped command (the Makefile still owns the list). Each module's complete
``unittest -v`` output (across all of its shards, when sharded) is printed contiguously in
the ORIGINAL list order, so a log scorer that counts ``test_x (mod.Class.test_x)`` rows and
``Ran N tests`` / ``OK`` blocks reads it exactly like a serial log. Any module or shard
exiting nonzero makes this exit nonzero.

WHAT IT DOES NOT ESTABLISH: that the modules pass when run in one shared interpreter, in list
order, or (for sharded modules) that tests within a module do not depend on each other's
in-process state. Isolation removes cross-module and cross-shard state; an order dependency
that only a serial run would expose is not exercised here. Plain ``make -C SheepShaver
test-tools-ci`` and main-push CI stay serial; PR CI uses bounded fanout. Shared-interpreter
order coverage therefore remains on main and via manual serial dispatch, rather than in every
PR check. It also does not make a load-sensitive test less load-sensitive: running modules
concurrently raises host load during this step.

SERIAL MODULES: a module named in --serial runs only after every pooled module has finished,
alone, because it reads state that a concurrently running sibling can change. Measured
2026-11-07 (j8, load1 70): test_boot_signature_provenance's self-test hashes the LIVE checkout's
SheepShaver/src and shared twice and expects one src_tree_hash; it read two different hashes
while siblings ran, and passed in the same run at j4 and in every serial run.

SHARDING GUARDRAILS: ``--shard MOD:K`` only splits a module after a read-only discovery probe
confirms it defines no ``setUpModule``/``tearDownModule``/``load_tests`` hooks, no custom
``setUpClass``/``tearDownClass`` overrides, and at least two unique test IDs scoped to ``MOD``.
If discovery fails or any guardrail trips, the runner falls back cleanly to a single unsharded
module process so no test is ever silently skipped or lost.

Fail-safe: if the wrapped command is not recognisably ``... -m unittest [flags] modules``, it is
executed unchanged (serial), and the runner says so.
"""
from __future__ import annotations

import argparse
import json
import math
import os
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass

# Default per-task ceiling (seconds). Local unsharded modules reach ~340 s
# (`test_gates_task_portable`) and Contabo CI can exceed 1000 s unsharded; 1800 s
# leaves margin above legitimate runs while preventing a hung module from wedging
# `/tmp/ns-gates-lock` indefinitely (#3635). `0` disables the ceiling.
DEFAULT_TASK_TIMEOUT = 1800.0


# Read-only test discovery script executed in a child process using the wrapped
# command's exact interpreter so import paths and warning flags match the real run.
# Writes its JSON result to sys.argv[2] so any import-time stdout chatter in a test
# module cannot corrupt parsing.
_DISCOVER_SCRIPT = """
import importlib, json, sys, unittest

mod_name, out_path = sys.argv[1], sys.argv[2]
def emit(payload):
    with open(out_path, "w") as fh:
        json.dump(payload, fh)

try:
    mod = importlib.import_module(mod_name)
except Exception as exc:
    emit({"ok": False, "reason": f"import failed: {type(exc).__name__}"})
    sys.exit(0)

for hook in ("load_tests", "setUpModule", "tearDownModule"):
    if hasattr(mod, hook):
        emit({"ok": False, "reason": f"module defines {hook}"})
        sys.exit(0)

suite = unittest.defaultTestLoader.loadTestsFromModule(mod)
ids = []
classes = set()

def walk(node):
    for item in node:
        if isinstance(item, unittest.TestSuite):
            if not walk(item):
                return False
        elif isinstance(item, unittest.TestCase):
            if item.__class__.__module__ == "unittest.loader":
                return False
            classes.add(item.__class__)
            ids.append(item.id())
        else:
            return False
    return True

if not walk(suite):
    emit({"ok": False, "reason": "non-TestCase item or loader failure"})
    sys.exit(0)

for cls in classes:
    if (cls.setUpClass.__func__ is not unittest.TestCase.setUpClass.__func__
            or cls.tearDownClass.__func__ is not unittest.TestCase.tearDownClass.__func__):
        emit({"ok": False, "reason": f"{cls.__name__} overrides setUpClass/tearDownClass"})
        sys.exit(0)

prefix = mod_name + "."
if len(ids) != len(set(ids)) or any(not i.startswith(prefix) or "<locals>" in i for i in ids):
    emit({"ok": False, "reason": "non-unique or non-addressable test ids"})
    sys.exit(0)

emit({"ok": True, "ids": ids})
"""


@dataclass(frozen=True)
class _Task:
    task_id: int
    mod_idx: int
    shard_idx: int
    shard_total: int
    module: str
    key: str
    targets: tuple[str, ...]


def split_command(cmd: list[str]):
    """Return (prefix, flags, modules) for `<python> [opts] -m unittest [flags] modules`, else None.

    prefix ends with "unittest"; flags are the leading dash options after it (only flags that take
    no value are accepted, so a module can never be mistaken for an option argument).
    """
    for i in range(len(cmd) - 1):
        if cmd[i] == "-m" and cmd[i + 1] == "unittest":
            prefix, rest = cmd[: i + 2], cmd[i + 2:]
            flags = []
            while rest and rest[0].startswith("-"):
                if rest[0] not in ("-v", "--verbose", "-q", "--quiet", "-b", "--buffer",
                                   "-c", "--catch", "-f", "--failfast", "--locals"):
                    return None
                flags.append(rest.pop(0))
            if not rest or any(m.startswith("-") for m in rest) or len(set(rest)) != len(rest):
                return None
            return prefix, flags, rest
    return None


def parse_shards(raw_specs: list[str], serial: set[str]) -> dict[str, int]:
    """Parse ``--shard MOD:N`` specs into ``{module: shard_count}`` (rejecting invalid/conflicting specs)."""
    shards: dict[str, int] = {}
    for entry in raw_specs:
        for token in entry.split(","):
            token = token.strip()
            if not token:
                continue
            parts = token.split(":")
            if len(parts) != 2 or not parts[0] or any(ch.isspace() for ch in parts[0]):
                raise ValueError(f"invalid --shard entry {token!r}; expected MOD:N")
            mod, raw_count = parts
            try:
                count = int(raw_count)
            except ValueError as exc:
                raise ValueError(f"invalid shard count in --shard {token!r}: must be integer >= 1") from exc
            if count < 1:
                raise ValueError(f"invalid shard count in --shard {token!r}: must be >= 1")
            if mod in shards:
                raise ValueError(f"duplicate module {mod!r} in --shard")
            if mod in serial:
                raise ValueError(f"module {mod!r} cannot appear in both --serial and --shard")
            shards[mod] = count
    return shards


def partition_test_ids(test_ids: list[str], shard_count: int) -> list[list[str]]:
    """Round-robin partition ``test_ids`` into ``min(shard_count, len(test_ids))`` non-empty shards.

    WHY: slow tests in a module are often grouped inside one TestCase class; round-robin
    interleaving spreads every class evenly across shards without needing per-test timing data.
    Every returned shard is guaranteed non-empty so ``Ran N tests`` always has N >= 1 for log scorers.
    """
    if shard_count < 1:
        raise ValueError("shard_count must be >= 1")
    if not test_ids:
        return []
    actual = min(shard_count, len(test_ids))
    shards = [test_ids[k::actual] for k in range(actual)]
    # Exact-partition invariant: zero dropped tests, zero duplicated tests, zero empty shards.
    flat = [tid for shard in shards for tid in shard]
    if any(not shard for shard in shards) or len(flat) != len(test_ids) or set(flat) != set(test_ids):
        raise AssertionError("shard partition failed exact-coverage invariant")
    return shards


def discover_shardable_tests(prefix: list[str], module: str, timeout: float = 30.0) -> tuple[list[str] | None, str]:
    """Return ``(test_ids, '')`` if ``module`` is safe to shard, else ``(None, reason)``."""
    # prefix is [<python>, ...opts, "-m", "unittest"]; strip trailing "-m", "unittest".
    python_cmd = prefix[:-2]
    tmp_dir = tempfile.mkdtemp(prefix="uf-disc-")
    out_path = os.path.join(tmp_dir, "discover.json")
    try:
        proc = subprocess.run(
            python_cmd + ["-c", _DISCOVER_SCRIPT, module, out_path],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.PIPE,
            stdin=subprocess.DEVNULL,
            timeout=timeout,
            env={**os.environ, "TMPDIR": tmp_dir, "TMP": tmp_dir, "TEMP": tmp_dir},
            text=True,
        )
        if proc.returncode != 0 or not os.path.exists(out_path):
            return None, f"discovery exited {proc.returncode}"
        with open(out_path) as fh:
            payload = json.load(fh)
        if not isinstance(payload, dict) or not payload.get("ok"):
            reason = payload.get("reason", "ineligible") if isinstance(payload, dict) else "bad payload"
            return None, str(reason)
        ids = payload.get("ids")
        if not isinstance(ids, list) or not all(isinstance(x, str) for x in ids):
            return None, "malformed test id list"
        if len(ids) < 2:
            return None, f"only {len(ids)} test(s)"
        return ids, ""
    except (OSError, subprocess.TimeoutExpired, ValueError, json.JSONDecodeError) as exc:
        return None, f"discovery error ({type(exc).__name__})"
    finally:
        shutil.rmtree(tmp_dir, ignore_errors=True)


def load_durations(path):
    try:
        with open(path) as f:
            data = json.load(f)
        return {k: float(v) for k, v in data.items()} if isinstance(data, dict) else {}
    except (OSError, ValueError, TypeError):
        return {}


def save_durations(path, durations):
    # Scheduling hint only: it orders submission longest-first and never affects a result.
    try:
        parent = os.path.dirname(os.path.abspath(path))
        if parent:
            os.makedirs(parent, exist_ok=True)
        tmp = "%s.%d" % (path, os.getpid())
        with open(tmp, "w") as f:
            json.dump(durations, f, indent=0, sort_keys=True)
        os.replace(tmp, path)
    except OSError:
        pass


def parse_task_timeout(raw: str | None, env_value: str | None = None) -> float | None:
    """Parse per-task timeout seconds (0 disables; negative/non-finite/non-numeric raises)."""
    source = raw if raw is not None else (env_value if env_value != "" else None)
    if source is None:
        return DEFAULT_TASK_TIMEOUT
    try:
        value = float(source)
    except (TypeError, ValueError) as exc:
        raise ValueError(f"invalid task timeout {source!r}: must be a finite number >= 0") from exc
    if not math.isfinite(value) or value < 0:
        raise ValueError(f"invalid task timeout {source!r}: must be finite >= 0")
    return None if value == 0 else value


def _stop_timed_out_task(p: subprocess.Popen) -> bytes:
    """Terminate/kill a timed-out worker process group, drain pipe output, and reap `p`."""
    try:
        os.killpg(p.pid, signal.SIGTERM)
    except OSError:
        pass
    # Poll rather than wait() so `p` stays un-reaped (reserving pgid == p.pid)
    # until after SIGKILL sweeps any surviving process-group descendants.
    deadline = time.monotonic() + 1.0
    while p.poll() is None and time.monotonic() < deadline:
        time.sleep(0.05)
    try:
        os.killpg(p.pid, signal.SIGKILL)
    except OSError:
        pass
    try:
        rem, _ = p.communicate(timeout=5.0)
        return rem or b""
    except subprocess.TimeoutExpired:
        # Escaped descendant outside the process group still holds stdout open.
        if p.stdout is not None:
            try:
                p.stdout.close()
            except OSError:
                pass
        try:
            p.wait(timeout=5.0)
        except subprocess.TimeoutExpired:
            pass
        return b""


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("-j", "--jobs", type=int, default=int(os.environ.get("NS_UNITTEST_FANOUT_JOBS", "4")))
    ap.add_argument("--serial", default="",
                    help="comma-separated modules to run alone after the pool")
    ap.add_argument("--shard", action="append", default=[],
                    help="comma-separated MOD:N entries to split stateless slow modules across N shards")
    ap.add_argument("--task-timeout", default=None,
                    help="per-module/shard timeout in seconds (0 disables; "
                         f"default NS_UNITTEST_FANOUT_TIMEOUT or {int(DEFAULT_TASK_TIMEOUT)})")
    ap.add_argument("--durations", default=os.path.join(
        os.environ.get("XDG_CACHE_HOME") or os.path.expanduser("~/.cache"),
        "newsheep", "unittest-fanout-durations.json"))
    ap.add_argument("cmd", nargs=argparse.REMAINDER)
    args = ap.parse_args(argv)
    cmd = args.cmd[1:] if args.cmd[:1] == ["--"] else args.cmd
    if not cmd:
        ap.error("missing wrapped command after --")

    try:
        task_timeout = parse_task_timeout(args.task_timeout, os.environ.get("NS_UNITTEST_FANOUT_TIMEOUT"))
    except ValueError as exc:
        ap.error(str(exc))

    serial = {m.strip() for m in args.serial.split(",") if m.strip()}
    raw_shards = list(args.shard)
    if not raw_shards and os.environ.get("NS_UNITTEST_FANOUT_SHARDS"):
        raw_shards = [os.environ["NS_UNITTEST_FANOUT_SHARDS"]]
    try:
        shard_specs = parse_shards(raw_shards, serial)
    except ValueError as exc:
        ap.error(str(exc))

    parsed = split_command(cmd)
    if parsed is None or args.jobs <= 1:
        # Whole-suite serial / unrecognized-command fallback runs one aggregate process,
        # not per-module tasks, so per-module task_timeout is not applied here.
        why = "jobs<=1" if parsed is not None else "command is not '-m unittest [flags] modules'"
        print(f"UNITTEST-FANOUT serial ({why}): {' '.join(cmd[:4])} ...", flush=True)
        return subprocess.call(cmd)
    prefix, flags, modules = parsed

    hints = load_durations(args.durations)

    # Expand each module into 1 unsharded task or K round-robin shard tasks.
    module_tasks: list[list[_Task]] = []
    all_tasks: list[_Task] = []
    active_shards: list[str] = []
    next_task_id = 0
    for mod_idx, mod in enumerate(modules):
        req_shards = shard_specs.get(mod, 1)
        tasks_for_mod: list[_Task] = []
        if req_shards > 1 and mod not in serial:
            ids, reason = discover_shardable_tests(prefix, mod)
            if ids is not None:
                buckets = partition_test_ids(ids, req_shards)
                actual = len(buckets)
                active_shards.append(f"{mod}:{actual}")
                for shard_idx, bucket in enumerate(buckets):
                    task = _Task(
                        task_id=next_task_id,
                        mod_idx=mod_idx,
                        shard_idx=shard_idx,
                        shard_total=actual,
                        module=mod,
                        key=f"{mod}#shard{shard_idx + 1}/{actual}",
                        targets=tuple(bucket),
                    )
                    next_task_id += 1
                    tasks_for_mod.append(task)
                    all_tasks.append(task)
            else:
                print(f"UNITTEST-FANOUT shard-fallback module={mod} reason={reason}", flush=True)
        if not tasks_for_mod:
            task = _Task(
                task_id=next_task_id,
                mod_idx=mod_idx,
                shard_idx=0,
                shard_total=1,
                module=mod,
                key=mod,
                targets=(mod,),
            )
            next_task_id += 1
            tasks_for_mod.append(task)
            all_tasks.append(task)
        module_tasks.append(tasks_for_mod)

    def task_hint(task: _Task) -> float:
        if task.key in hints:
            return hints[task.key]
        if task.module in hints:
            return hints[task.module] / task.shard_total
        return 1e9

    pooled_tasks = [t for t in all_tasks if t.module not in serial]
    # Longest first (unknown tasks first, with explicitly sharded slow modules ahead of
    # unknown unsharded modules on a cold cache) shortens the tail; output order is unaffected.
    schedule = sorted(
        pooled_tasks,
        key=lambda t: (-task_hint(t), -(1 if t.shard_total > 1 else 0), t.mod_idx, t.shard_idx),
    )
    after_tasks = [t for t in all_tasks if t.module in serial]
    pooled_ids = [t.task_id for t in pooled_tasks]

    results: dict[int, tuple[int, bytes, float]] = {}
    done = threading.Condition()
    procs: set[subprocess.Popen] = set()
    active_tmpdirs: set[str] = set()
    stopping = threading.Event()

    def run_task(task: _Task):
        if stopping.is_set():
            with done:
                results[task.task_id] = (130, b"UNITTEST-FANOUT not started: interrupted\n", 0.0)
                done.notify_all()
            return
        t0 = time.monotonic()
        # Private per-worker TMPDIR prevents concurrent workers from colliding on
        # default temp files and ensures leftover temp files are cleaned up on exit.
        worker_tmp = tempfile.mkdtemp(prefix="uf-")
        active_tmpdirs.add(worker_tmp)
        worker_env = {**os.environ, "TMPDIR": worker_tmp, "TMP": worker_tmp, "TEMP": worker_tmp}
        p = None
        try:
            # One session per worker so an interrupt can stop its whole process tree.
            p = subprocess.Popen(
                prefix + flags + list(task.targets),
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                stdin=subprocess.DEVNULL,
                env=worker_env,
                start_new_session=True,
            )
            procs.add(p)
            try:
                out, _ = p.communicate(timeout=task_timeout)
                rc = p.returncode
            except subprocess.TimeoutExpired as exc:
                partial = exc.output or b""
                if isinstance(partial, str):
                    partial = partial.encode(errors="replace")
                tail = _stop_timed_out_task(p)
                banner = (
                    f"\nUNITTEST-FANOUT task timed out after {task_timeout:g}s: {task.key}\n"
                ).encode()
                out = partial + tail + banner
                rc = 124
        except OSError as exc:
            # The printer and serial tail wait for every result. A launch error
            # must publish one too, otherwise a missing interpreter hangs CI.
            rc = 127
            out = f"UNITTEST-FANOUT launch failed: {exc}\n".encode()
        finally:
            if p is not None:
                procs.discard(p)
            active_tmpdirs.discard(worker_tmp)
            shutil.rmtree(worker_tmp, ignore_errors=True)
        with done:
            results[task.task_id] = (rc, out, time.monotonic() - t0)
            done.notify_all()

    def interrupt(signum, _frame):
        stopping.set()
        for p in list(procs):
            try:
                os.killpg(p.pid, signal.SIGTERM)
            except OSError:
                pass
        for tmp_path in list(active_tmpdirs):
            shutil.rmtree(tmp_path, ignore_errors=True)
        raise SystemExit(128 + signum)

    for sig in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP):
        signal.signal(sig, interrupt)

    t_start = time.monotonic()
    shard_note = f" sharded={','.join(active_shards)}" if active_shards else ""
    print(f"UNITTEST-FANOUT modules={len(modules)} tasks={len(all_tasks)} jobs={args.jobs} "
          f"serial-after={len(after_tasks)}{shard_note} (output in list order)", flush=True)
    failed = []
    out_stream = sys.stdout.buffer

    def serial_tail():
        def waiter():
            with done:
                while not all(tid in results for tid in pooled_ids):
                    done.wait(1.0)
            for task in after_tasks:
                run_task(task)
        threading.Thread(target=waiter, daemon=True).start()

    module_secs: dict[str, float] = {}
    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        for task in schedule:
            pool.submit(run_task, task)
        serial_tail()
        for mod_idx, mod in enumerate(modules):
            tasks_for_mod = module_tasks[mod_idx]
            with done:
                while not all(t.task_id in results for t in tasks_for_mod):
                    done.wait(1.0)
            mod_rc = 0
            total_secs = 0.0
            for task in tasks_for_mod:
                rc, out, secs = results[task.task_id]
                out_stream.write(out)
                if out and not out.endswith(b"\n"):
                    out_stream.write(b"\n")
                if rc != 0 and mod_rc == 0:
                    mod_rc = rc
                total_secs += secs
            module_secs[mod] = total_secs
            out_stream.write(f"UNITTEST-FANOUT module={mod} rc={mod_rc} secs={total_secs:.1f}\n".encode())
            out_stream.flush()
            if mod_rc != 0:
                failed.append(mod)

    wall = time.monotonic() - t_start
    durations = dict(hints)
    for mod, secs in module_secs.items():
        durations[mod] = round(secs, 1)
    for task in all_tasks:
        if task.task_id in results:
            durations[task.key] = round(results[task.task_id][2], 1)
    save_durations(args.durations, durations)
    slow = sorted(((results[t.task_id][2], t.key) for t in all_tasks if t.task_id in results), reverse=True)[:8]
    print("UNITTEST-FANOUT slowest: " + ", ".join(f"{k}={s:.0f}s" for s, k in slow))
    print(f"UNITTEST-FANOUT done modules={len(modules)} jobs={args.jobs} wall={wall:.0f}s "
          f"failed={len(failed)}" + (f" ({', '.join(failed)})" if failed else ""), flush=True)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
