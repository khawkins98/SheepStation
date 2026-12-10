#!/usr/bin/env python3
"""Parallel per-vector runner for SheepShaver/jit-test/run.sh (#39).

Runs each vector in its own isolated SheepShaver process and $HOME directory
across a bounded ThreadPoolExecutor sized by NS_JIT_TEST_JOBS (default
min(4, cpu_count), via conformance_pool.resolve_jobs).

What this preserves:
  - Per-vector process isolation (fresh RAM mapping, fresh JIT cache, fresh
    HOME=$RUN_DIR/test-<subdir>, identical prefs and env to run_ppc_test).
  - Exact REGDUMP file paths ($RUN_DIR/<name>-run1.txt and -run2.txt) and
    emu.log paths ($RUN_DIR/test-<subdir>/emu.log) so run.sh's serial scoring
    loop and oracle checks execute in deterministic TEST_ORDER order.
  - Per-spawn 15 s timeout matching ss_timeout in run.sh.

What this does NOT change:
  - NS_HARNESS_BATCH=1 (handled directly in run.sh).
  - NS_JIT_TEST_JOBS=1 (run.sh keeps its original serial bash path).
"""

from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import subprocess
import sys

SCRIPT_DIR = Path(__file__).resolve().parent
if str(SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPT_DIR))

import conformance_pool  # noqa: E402

PREFS_TEXT = (
    "nogui true\n"
    "nosound true\n"
    "nocdrom true\n"
    "noclipconversion true\n"
    "ramsize 16777216\n"
)

PER_SPAWN_TIMEOUT_S = 15


def run_one_arm(
    bin_path: str,
    run_dir: Path,
    subdir_name: str,
    hex_words: str,
    outfile: Path,
    want_jit: bool,
    fpu_exceptions: str,
    base_env: dict[str, str],
) -> None:
    td = run_dir / f"test-{subdir_name}"
    td.mkdir(parents=True, exist_ok=True)
    prefs = td / "prefs"
    prefs.write_text(PREFS_TEXT, encoding="utf-8")

    env = dict(base_env)
    env.update(
        {
            "SDL_VIDEODRIVER": "x11",
            "DISPLAY": ":99",
            "HOME": str(td),
            "NS_USE_JIT": "0",
            "NS_TEST_HEX": hex_words,
            "NS_TEST_DUMP": "1",
            "NS_TEST_JIT": "1" if want_jit else "",
            "NS_TEST_DSISR": "0x13579BDF",
            "NS_TEST_DAR": "0x2468ACE0",
            "NS_TEST_REQUIRE_FPU_EXCEPTIONS": fpu_exceptions,
        }
    )

    log_path = td / "emu.log"
    with log_path.open("wb") as log_f:
        try:
            subprocess.run(
                [bin_path, "--config", str(prefs)],
                env=env,
                stdout=log_f,
                stderr=subprocess.STDOUT,
                timeout=PER_SPAWN_TIMEOUT_S,
                check=False,
            )
        except subprocess.TimeoutExpired:
            pass

    regdump_lines: list[bytes] = []
    try:
        with log_path.open("rb") as log_f:
            for line in log_f:
                if line.startswith(b"REGDUMP:"):
                    regdump_lines.append(line)
    except OSError:
        pass
    outfile.write_bytes(b"".join(regdump_lines))


def load_vectors(path: Path) -> list[tuple[str, str]]:
    vectors: list[tuple[str, str]] = []
    for raw in path.read_text(encoding="utf-8").splitlines():
        if not raw:
            continue
        name, hex_words = raw.split("\t", 1)
        vectors.append((name, hex_words))
    return vectors


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--bin", required=True, help="Path to SheepShaver binary")
    parser.add_argument("--run-dir", required=True, help="Run scratch directory")
    parser.add_argument("--mode", choices=("jit", "interp"), required=True)
    parser.add_argument("--vectors", required=True, help="TSV of name<TAB>hex")
    parser.add_argument("--fpu-exceptions", default="0")
    args = parser.parse_args(argv)

    try:
        jobs = conformance_pool.resolve_jobs()
    except ValueError as exc:
        print(f"HARNESS ERROR: {exc}", file=sys.stderr)
        return 2

    run_dir = Path(args.run_dir)
    vectors = load_vectors(Path(args.vectors))
    print(f"HARNESS parallel_jobs={jobs} vectors={len(vectors)}", file=sys.stderr, flush=True)

    base_env = dict(os.environ)
    tasks: list[tuple[str, str, Path, bool]] = []
    for name, hex_words in vectors:
        out1 = run_dir / f"{name}-run1.txt"
        out2 = run_dir / f"{name}-run2.txt"
        tasks.append((name, hex_words, out1, False))
        if args.mode == "jit":
            tasks.append((f"{name}_jit", hex_words, out2, True))
        else:
            tasks.append((f"{name}_r2", hex_words, out2, False))

    def worker(item: tuple[str, str, Path, bool]) -> None:
        subdir_name, hex_words, outfile, want_jit = item
        run_one_arm(
            args.bin,
            run_dir,
            subdir_name,
            hex_words,
            outfile,
            want_jit,
            args.fpu_exceptions,
            base_env,
        )

    with ThreadPoolExecutor(max_workers=jobs) as executor:
        for _ in executor.map(worker, tasks):
            pass

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
