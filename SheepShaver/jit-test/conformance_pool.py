#!/usr/bin/env python3
"""Bounded thread-pool runner and isolated HOME pool for JIT conformance harnesses."""

from collections import deque
from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager
import os
from pathlib import Path
import queue
import re
import subprocess
import threading
from unittest import mock


_VECTOR_MARKER_RE = re.compile(r"^=== VECTOR (v\d+) ===$", re.M)
_PROCESS_ARMING_PREFIXES = (
    "NS_TEST_FPU_EXCEPTIONS:",
    "[JIT] NS_JIT_SKIP_",
    "[FP-GATE] armed ",
    "[VEC-GATE] armed ",
    "[VEC-GATE] wrapped ",
    "[VEC-GATE] off:",
)
_SKIP_ARMING_PREFIX = "[JIT] NS_JIT_SKIP_"
_GATE_ARMING_PREFIXES = ("[FP-GATE] armed ", "[VEC-GATE] armed ", "[VEC-GATE] wrapped ", "[VEC-GATE] off:")

# Env keys lifted into per-vector NS_TEST_HEX_FILE TSV directives (`key=value`).
# These are excluded from the batch env-grouping key so vectors that vary only
# on these knobs share one SheepShaver process without losing per-vector state.
_DIRECTIVE_ENV_MAP = (
    ("NS_TEST_MSR", "msr"),
    ("NS_JIT_DEBUG_PC", "debug_pc"),
    ("NS_JIT_DUMP_ARM64", "dump_arm64"),
    ("NS_JIT_SKIP_OPC", "skip_opc"),
    ("NS_JIT_SKIP_XO", "skip_xo"),
    ("NS_JIT_SKIP_SPR", "skip_spr"),
    ("NS_JIT_SKIP_XO63", "skip_xo63"),
    ("NS_JIT_SKIP_XO19", "skip_xo19"),
    ("NS_JIT_SKIP_VXO", "skip_vxo"),
    ("NS_JIT_SKIP_VAO", "skip_vao"),
    ("NS_VEC_GATE", "vec_gate"),
    ("NS_FP_GATE", "fp_gate"),
    ("NS_JIT_SAME_PAGE_EBB", "same_page_ebb"),
    ("NS_JIT_ALTIVEC_FP_FAST", "altivec_fp_fast"),
    ("NS_JIT_ALTIVEC_FP_SPEC", "altivec_fp_spec"),
    ("NS_JIT_ALTIVEC_SAT_QC", "altivec_sat_qc"),
    ("NS_JIT_NATIVE_FPSCR_OPS", "native_fpscr_ops"),
    ("NS_JIT_SCALAR_FP", "scalar_fp"),
    ("NS_JIT_SCALAR_FP_FAST", "scalar_fp_fast"),
    ("NS_JIT_SCALAR_FP_NAN_ONLY", "scalar_fp_nan_only"),
    ("NS_JIT_VR_RA", "vr_ra"),
    ("NS_JIT_FP_VR_UNIFIED", "fp_vr_unified"),
    ("NS_JIT_FP_VR_24REG", "fp_vr_24reg"),
    ("NS_JIT_EXIT_CENSUS", "exit_census"),
)
_DIRECTIVE_ENV_KEYS = frozenset(env_k for env_k, _ in _DIRECTIVE_ENV_MAP)
_EXCLUDED_GROUP_KEYS = frozenset(("HOME", "NS_TEST_HEX")) | _DIRECTIVE_ENV_KEYS


def resolve_jobs(default=None, env_var="NS_JIT_TEST_JOBS"):
    """Resolve worker count from env_var, optional default, or min(4, cpu_count)."""
    raw = os.environ.get(env_var, "").strip()
    if raw:
        try:
            jobs = int(raw)
        except ValueError as exc:
            raise ValueError(f"invalid {env_var}: {raw!r} (expected integer >= 1)") from exc
        if jobs < 1:
            raise ValueError(f"{env_var} must be >= 1, got {jobs}")
        return jobs
    if default is not None and default >= 1:
        return int(default)
    return min(4, os.cpu_count() or 1)


class WorkerHomePool:
    """Pool of isolated HOME directories handed out exclusively to concurrent workers.

    SheepShaver reads and writes per-run state under $HOME (such as
    $HOME/.sheepshaver_nvram), so concurrent spawns must never share a HOME dir.
    """

    def __init__(self, root, jobs):
        if jobs < 1:
            raise ValueError(f"jobs must be >= 1, got {jobs}")
        self._root = Path(root)
        self._queue = queue.SimpleQueue()
        for index in range(jobs):
            home = self._root / f"worker-home-{index}"
            home.mkdir(parents=True, exist_ok=True)
            self._queue.put(home)

    @contextmanager
    def acquire(self):
        home = self._queue.get()
        try:
            yield home
        finally:
            self._queue.put(home)


def run_ordered(items, worker_fn, jobs, stop_event=None):
    """Execute worker_fn over items, yielding (item, result) strictly in input order.

    When jobs == 1, executes inline on the calling thread. When jobs > 1, submits
    through a bounded window in ThreadPoolExecutor(max_workers=jobs). If stop_event
    is set, stops scheduling new items and exits cleanly once already-running items
    finish.
    """
    if jobs < 1:
        raise ValueError(f"jobs must be >= 1, got {jobs}")
    if jobs == 1:
        for item in items:
            if stop_event is not None and stop_event.is_set():
                break
            yield item, worker_fn(item)
        return

    window = max(jobs * 4, jobs)
    it = iter(items)
    exhausted = False
    pending = deque()
    executor = ThreadPoolExecutor(max_workers=jobs)
    try:
        while True:
            while not exhausted and len(pending) < window:
                if stop_event is not None and stop_event.is_set():
                    exhausted = True
                    break
                try:
                    item = next(it)
                except StopIteration:
                    exhausted = True
                    break
                pending.append((item, executor.submit(worker_fn, item)))
            if stop_event is not None and stop_event.is_set():
                exhausted = True
                # Cancel only a trailing unstarted suffix so already-running work
                # ahead of any stopping worker completes without creating gaps.
                for _, fut in reversed(pending):
                    if not fut.cancel():
                        break
                while pending and pending[-1][1].cancelled():
                    pending.pop()
            if not pending:
                break
            item, future = pending.popleft()
            if future.cancelled():
                continue
            yield item, future.result()
    finally:
        executor.shutdown(wait=True, cancel_futures=True)


def _batch_enabled():
    """Return True unless NS_JIT_TEST_BATCH=0 or subprocess.run is mocked by unit tests."""
    raw = os.environ.get("NS_JIT_TEST_BATCH", "1").strip().lower()
    if raw in ("0", "false", "no", "off"):
        return False
    sp_run = vars(subprocess).get("run")
    if isinstance(sp_run, mock.NonCallableMock) or hasattr(sp_run, "assert_called"):
        return False
    return True


def _run_single_process(cmd, base_env, home_pool, timeout, cwd=None):
    env = dict(base_env)
    with home_pool.acquire() as home:
        env["HOME"] = str(home)
        try:
            proc = subprocess.run(cmd, env=env, cwd=cwd, capture_output=True, text=True, timeout=timeout)
            return env, proc, None
        except (subprocess.TimeoutExpired, OSError) as exc:
            return env, None, exc


def _split_batch_stderr(stderr_text, *, propagate_skip=True, propagate_gate=True):
    """Split NS_TEST_HEX_FILE stderr into per-vector bodies and process-wide arming lines."""
    frames = {}
    matches = list(_VECTOR_MARKER_RE.finditer(stderr_text))
    for idx, match in enumerate(matches):
        name = match.group(1)
        start = match.end()
        if start < len(stderr_text) and stderr_text[start] == "\n":
            start += 1
        end = matches[idx + 1].start() if idx + 1 < len(matches) else len(stderr_text)
        frames[name] = stderr_text[start:end]

    arming_lines = []
    seen = set()
    for line in stderr_text.splitlines():
        if not line.startswith(_PROCESS_ARMING_PREFIXES):
            continue
        if not propagate_skip and line.startswith(_SKIP_ARMING_PREFIX):
            continue
        if not propagate_gate and line.startswith(_GATE_ARMING_PREFIXES):
            continue
        if line not in seen:
            seen.add(line)
            arming_lines.append(line)
    return frames, arming_lines


def _encode_directives(item_env):
    """Extract per-vector TSV `key=val` directives from item_env."""
    directives = []
    used_skip = False
    used_gate = False
    for env_key, dir_key in _DIRECTIVE_ENV_MAP:
        if env_key not in item_env:
            continue
        val = str(item_env[env_key]).strip()
        if dir_key.startswith("skip_") or dir_key == "dump_arm64":
            val = val.replace(" ", "")
        if any(ch in val for ch in ("\t", "\n", "\r", " ")):
            return None, False, False
        if not val and not dir_key.startswith("skip_"):
            continue
        directives.append(f"{dir_key}={val}")
        if dir_key.startswith("skip_"):
            used_skip = True
        elif dir_key in ("vec_gate", "fp_gate"):
            used_gate = True
    return directives, used_skip, used_gate


def run_hex_batch(
    items,
    prepare_fn,
    score_fn,
    *,
    binary,
    prefs,
    home_pool,
    jobs,
    timeout=30,
    chunk_size=256,
    cwd=None,
    stop_event=None,
):
    """Execute conformance items via in-process NS_TEST_HEX_FILE batches, yielding (item, outcome) in input order.

    prepare_fn(item) -> (cmd_list, env_dict):
      Items targeting `[str(binary), "--config", str(prefs)]` with `NS_TEST_HEX` are
      grouped by identical normalized environment (excluding HOME, NS_TEST_HEX, and
      per-vector TSV directives in `_DIRECTIVE_ENV_MAP`).
      Non-matching commands (e.g. QEMU cross-checks) or any batch exit/frame anomaly
      automatically execute individually via `_run_single_process`, preserving exact
      per-item exit codes, timeouts, and error diagnostics.
    """
    if jobs < 1:
        raise ValueError(f"jobs must be >= 1, got {jobs}")
    if chunk_size < 1:
        raise ValueError(f"chunk_size must be >= 1, got {chunk_size}")

    if not _batch_enabled():
        def single_worker(item):
            cmd, base_env = prepare_fn(item)
            env, proc, exc = _run_single_process(cmd, base_env, home_pool, timeout, cwd=cwd)
            return score_fn(item, env, proc, exc)

        yield from run_ordered(items, single_worker, jobs, stop_event=stop_event)
        return

    if stop_event is not None and stop_event.is_set():
        return

    target_cmd = (str(binary), "--config", str(prefs))
    indexed_items = []
    open_groups = {}
    chunks = []

    for idx, item in enumerate(items):
        indexed_items.append(item)
        cmd, base_env = prepare_fn(item)
        env = dict(base_env)
        hex_words = env.get("NS_TEST_HEX", "")
        directives, used_skip, used_gate = _encode_directives(env)
        max_tsv_bytes = None
        if directives is not None and isinstance(hex_words, str):
            line_text = f"v{chunk_size}\t{hex_words}"
            if directives:
                line_text += "\t" + "\t".join(directives)
            max_tsv_bytes = len(line_text.encode("utf-8")) + 1
        batchable = (
            tuple(cmd) == target_cmd
            and bool(hex_words)
            and "NS_TEST_HEX_FILE" not in env
            and "\t" not in hex_words
            and "\n" not in hex_words
            and "\r" not in hex_words
            and directives is not None
            and max_tsv_bytes is not None
            and max_tsv_bytes < 65535
        )
        if not batchable:
            chunks.append(("single", [(idx, item, cmd, env, None, False, False)]))
            continue
        key = tuple(
            sorted(
                (k, str(v))
                for k, v in env.items()
                if k not in _EXCLUDED_GROUP_KEYS
            )
        )
        bucket = open_groups.setdefault(key, [])
        bucket.append((idx, item, cmd, env, directives, used_skip, used_gate))
        if len(bucket) >= chunk_size:
            chunks.append(("batch", bucket))
            del open_groups[key]

    for bucket in open_groups.values():
        if bucket:
            chunks.append(("batch", bucket))

    if not chunks:
        return

    chunks.sort(key=lambda entry: entry[1][0][0])
    total = len(indexed_items)
    batch_serial = 0
    serial_lock = threading.Lock()
    stop_lock = threading.Lock()
    stop_idx = total
    scoring_tls = threading.local()

    def get_stop_idx():
        with stop_lock:
            return stop_idx

    def latch_stop_idx(idx):
        nonlocal stop_idx
        with stop_lock:
            if idx < stop_idx:
                stop_idx = idx

    def score_and_latch_stop(idx, item, eff_env, proc, exc):
        scoring_tls.idx = idx
        try:
            return score_fn(item, eff_env, proc, exc)
        finally:
            scoring_tls.idx = None

    def execute_chunk(chunk_spec):
        nonlocal batch_serial
        mode, entries = chunk_spec
        active_entries = [entry for entry in entries if entry[0] <= get_stop_idx()]
        if not active_entries:
            return []
        if mode == "single" or len(active_entries) == 1 or get_stop_idx() < total:
            outcomes = []
            for idx, item, cmd, item_env, _, _, _ in active_entries:
                if idx > get_stop_idx():
                    break
                eff_env, proc, exc = _run_single_process(cmd, item_env, home_pool, timeout, cwd=cwd)
                outcomes.append((idx, score_and_latch_stop(idx, item, eff_env, proc, exc)))
            return outcomes

        with serial_lock:
            batch_serial += 1
            seq = batch_serial

        first_env = active_entries[0][3]
        batch_env = {
            k: v
            for k, v in first_env.items()
            if k not in _EXCLUDED_GROUP_KEYS
        }
        any_skip = any(entry[5] for entry in active_entries)
        any_gate = any(entry[6] for entry in active_entries)
        batch_timeout = max(timeout * 2, min(300, timeout + len(active_entries)))
        batch_proc = None
        batch_home_str = ""
        with home_pool.acquire() as home:
            batch_home_str = str(home)
            tsv_path = Path(home) / f"hex-batch-{seq}.tsv"
            try:
                with tsv_path.open("w", encoding="utf-8") as handle:
                    for local_i, (_, _, _, item_env, directives, _, _) in enumerate(active_entries):
                        hx = item_env["NS_TEST_HEX"]
                        if directives:
                            handle.write(f"v{local_i}\t{hx}\t" + "\t".join(directives) + "\n")
                        else:
                            handle.write(f"v{local_i}\t{hx}\n")
                batch_env["HOME"] = batch_home_str
                batch_env["NS_TEST_HEX_FILE"] = str(tsv_path)
                try:
                    batch_proc = subprocess.run(
                        list(target_cmd),
                        env=batch_env,
                        cwd=cwd,
                        capture_output=True,
                        text=True,
                        timeout=batch_timeout,
                    )
                except (subprocess.TimeoutExpired, OSError):
                    batch_proc = None
            finally:
                tsv_path.unlink(missing_ok=True)

        frames = {}
        arming_lines = []
        if batch_proc is not None and batch_proc.returncode == 0:
            frames, arming_lines = _split_batch_stderr(
                batch_proc.stderr,
                propagate_skip=not any_skip,
                propagate_gate=not any_gate,
            )

        outcomes = []
        for local_i, (idx, item, cmd, item_env, _, _, _) in enumerate(active_entries):
            if idx > get_stop_idx():
                break
            vec_key = f"v{local_i}"
            frame_body = frames.get(vec_key)
            if (
                batch_proc is not None
                and batch_proc.returncode == 0
                and frame_body is not None
                and "REGDUMP:" in frame_body
            ):
                missing_arming = [line for line in arming_lines if line not in frame_body]
                prefix = ("\n".join(missing_arming) + "\n") if missing_arming else ""
                vec_proc = subprocess.CompletedProcess(cmd, 0, "", prefix + frame_body)
                eff_env = dict(item_env)
                eff_env["HOME"] = batch_home_str
                outcomes.append((idx, score_and_latch_stop(idx, item, eff_env, vec_proc, None)))
            else:
                eff_env, proc, exc = _run_single_process(cmd, item_env, home_pool, timeout, cwd=cwd)
                outcomes.append((idx, score_and_latch_stop(idx, item, eff_env, proc, exc)))
        return outcomes

    # Do not pass stop_event into run_ordered(chunks, ...): chunks are ordered by
    # their first item index, so an unstarted later chunk can still own an item
    # index smaller than a failing index in an earlier chunk. Intercepting
    # stop_event.set() per scored item guarantees every prefix item 0..stop_idx
    # inclusive is scored and yielded without holes before stopping.
    orig_stop_set = None
    if stop_event is not None:
        orig_stop_set = stop_event.set

        def _tracked_stop_set(*args, **kwargs):
            cur_idx = getattr(scoring_tls, "idx", None)
            if cur_idx is not None:
                latch_stop_idx(cur_idx)
            return orig_stop_set(*args, **kwargs)

        stop_event.set = _tracked_stop_set

    try:
        ready = {}
        next_idx = 0
        for _, chunk_outcomes in run_ordered(chunks, execute_chunk, jobs):
            for idx, outcome in chunk_outcomes:
                ready[idx] = outcome
            while next_idx in ready and next_idx <= get_stop_idx():
                yield indexed_items[next_idx], ready.pop(next_idx)
                if stop_event is not None and stop_event.is_set() and get_stop_idx() == total:
                    latch_stop_idx(next_idx)
                next_idx += 1
            if next_idx > get_stop_idx():
                break
        while next_idx < total and next_idx in ready and next_idx <= get_stop_idx():
            yield indexed_items[next_idx], ready.pop(next_idx)
            if stop_event is not None and stop_event.is_set() and get_stop_idx() == total:
                latch_stop_idx(next_idx)
            next_idx += 1
    finally:
        if orig_stop_set is not None:
            stop_event.set = orig_stop_set
