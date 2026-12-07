#!/usr/bin/env python3
"""Bounded thread-pool runner and isolated HOME pool for JIT conformance harnesses."""

from collections import deque
from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager
import os
from pathlib import Path
import queue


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
