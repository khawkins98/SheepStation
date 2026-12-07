#!/usr/bin/env python3
"""Build and execute the real AArch64 chain-entry emitter under two mutations.

This is a no-guest test.  It creates clean Git worktrees, configures and builds
SheepShaver in each, and runs the private NS_TEST_JIT chain-entry fixture.  A
successful process exit is insufficient: the fixture must emit its PASS marker
and REGDUMP GPR3=1; each mutant must instead emit FAIL and GPR3=0.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
from typing import Final

FIXTURE_ENV: Final = {
    "NS_USE_JIT": "0",
    "NS_TEST_HEX": "60000000",
    "NS_TEST_DUMP": "1",
    "NS_TEST_JIT": "1",
    "NS_TEST_JIT_CHRP_CHAIN_ENTRY": "1",
    "NS_CHRP_TRANSITION_RECEIPT": "1",
}
JIT = Path("SheepShaver/src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit.cpp")
CONFIGURE = [
    "./configure", "--enable-sdl-video", "--enable-sdl-audio", "--enable-jit",
    "--without-gtk", "--without-x", "--without-esd", "--with-vdeplug",
    "CPPFLAGS=-I/opt/homebrew/include", "LDFLAGS=-L/opt/homebrew/lib",
]
PREFS = """nogui true
nosound true
nocdrom true
noclipconversion true
ramsize 16777216
"""


# Bounds (#3585): every child here is finite, sized per command rather than one blanket value.
# Technical: a fresh build-ss measured ~1050 s on a loaded host (CONTRIBUTING, 2026-09-26) against
# 50-200 s quiet, so the worktree build gets BUILD_S; autogen/configure get CONFIGURE_S; the
# emulator's synthetic self-test gets SELFTEST_S; git and everything else keep the 120 s default.
# Plain terms: a stuck child now ends the run with TimeoutExpired instead of hanging it forever,
# and a slow but healthy build still finishes. subprocess.run kills only the direct child.
CONFIGURE_S, BUILD_S, SELFTEST_S = 900, 3600, 600
def run(argv: list[str], *, cwd: Path, env: dict[str, str] | None = None,
        timeout: float = 120) -> subprocess.CompletedProcess[str]:
    return subprocess.run(argv, cwd=cwd, env=env, text=True, capture_output=True, check=False, timeout=timeout)


def sha(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def write(path: Path, text: str) -> None:
    path.write_text(text, encoding="utf-8")


def git_text(source: Path, *args: str) -> str:
    result = run(["git", *args], cwd=source)
    if result.returncode:
        raise RuntimeError(result.stderr)
    return result.stdout


def ensure_clean_fixture_source(source: Path, revision: str) -> str:
    resolved = git_text(source, "rev-parse", revision).strip()
    if git_text(source, "status", "--porcelain=v1"):
        raise RuntimeError(f"source worktree is dirty: {source}")
    probe = git_text(source, "show", f"{resolved}:{JIT.as_posix()}")
    if "emit_chrp_relocated_entry_observer(pc);" not in probe:
        raise RuntimeError(f"{resolved} does not contain the chain-entry emitter fixture")
    return resolved


def patch_source(path: Path, mutant: str) -> str:
    text = path.read_text(encoding="utf-8")
    needle = "\t\temit_entry_spcflags_poll(pc);\n\temit_chrp_relocated_entry_observer(pc);\n"
    if text.count(needle) != 1:
        raise RuntimeError(f"{mutant}: expected one exact chain-entry call pair, got {text.count(needle)}")
    if mutant == "remove-emitter":
        changed = text.replace(needle, "\t\temit_entry_spcflags_poll(pc);\n", 1)
    elif mutant == "pre-poll-emitter":
        changed = text.replace(needle, "\temit_chrp_relocated_entry_observer(pc);\n\t\temit_entry_spcflags_poll(pc);\n", 1)
    else:
        raise RuntimeError(f"unknown mutant {mutant}")
    path.write_text(changed, encoding="utf-8")
    return text


def record_json(path: Path, value: object) -> None:
    write(path, json.dumps(value, indent=2, sort_keys=True) + "\n")


def execute_case(source: Path, revision: str, artifacts: Path, case: str, mutant: str | None) -> dict[str, object]:
    case_dir = artifacts / case
    wt = case_dir / "worktree"
    case_dir.mkdir(parents=True)
    add = run(["git", "worktree", "add", "--detach", str(wt), revision], cwd=source)
    write(case_dir / "worktree-add.log", add.stdout + add.stderr)
    if add.returncode:
        raise RuntimeError(f"{case}: worktree add failed")
    jit = wt / JIT
    original = jit.read_bytes()
    mutation = None
    if mutant:
        mutation = patch_source(jit, mutant)
    binary = wt / "SheepShaver/src/Unix/SheepShaver"
    before = {
        "revision": git_text(wt, "rev-parse", "HEAD").strip(),
        "status": git_text(wt, "status", "--porcelain=v1"),
        "jit_sha256_before": hashlib.sha256(original).hexdigest(),
        "jit_sha256_after": sha(jit),
        "mutant": mutant,
        "configure_argv": CONFIGURE,
    }
    record_json(case_dir / "source-before.json", before)
    unix = wt / "SheepShaver/src/Unix"
    # Git worktrees intentionally omit generated configure.  Produce it here
    # rather than borrowing a configured sibling's generated files: each
    # mutated source needs a self-contained, attributable build receipt.
    autogen = run(["./autogen.sh"], cwd=unix, timeout=CONFIGURE_S)
    write(case_dir / "autogen.log", autogen.stdout + autogen.stderr)
    write(case_dir / "autogen.status", f"{autogen.returncode}\n")
    if autogen.returncode:
        raise RuntimeError(f"{case}: autogen failed")
    configure = run(CONFIGURE, cwd=unix, timeout=CONFIGURE_S)
    write(case_dir / "configure.log", configure.stdout + configure.stderr)
    write(case_dir / "configure.status", f"{configure.returncode}\n")
    if configure.returncode:
        raise RuntimeError(f"{case}: configure failed")
    build = run(["make", "-j4"], cwd=unix, timeout=BUILD_S)
    write(case_dir / "build.log", build.stdout + build.stderr)
    write(case_dir / "build.status", f"{build.returncode}\n")
    if build.returncode:
        raise RuntimeError(f"{case}: build failed")
    if not binary.is_file() or not os.access(binary, os.X_OK):
        raise RuntimeError(f"{case}: expected executable missing")
    (case_dir / "test.prefs").write_text(PREFS, encoding="utf-8")
    home = case_dir / "home"; home.mkdir()
    env = os.environ.copy(); env.update(FIXTURE_ENV)
    env.update({"HOME": str(home), "SDL_VIDEODRIVER": "x11", "DISPLAY": ":99"})
    command = [str(binary), "--config", str(case_dir / "test.prefs")]
    binary_before_run = sha(binary)
    runtime = run(command, cwd=wt, env=env, timeout=SELFTEST_S)
    write(case_dir / "runtime.log", runtime.stdout + runtime.stderr)
    write(case_dir / "runtime.status", f"{runtime.returncode}\n")
    after = {
        "binary_sha256_before_run": binary_before_run,
        "binary_sha256_after_run": sha(binary),
        "jit_sha256_after_run": sha(jit),
        "status_after_run": git_text(wt, "status", "--porcelain=v1"),
        "command": command,
        "environment": {k: env[k] for k in sorted(FIXTURE_ENV)},
        "runtime_exit": runtime.returncode,
    }
    record_json(case_dir / "source-after.json", after)
    expectations = {
        None: ("[JIT-CHRP-CHAIN-SELFTEST] PASS", "GPR3=00000001", None),
        "remove-emitter": ("[JIT-CHRP-CHAIN-SELFTEST] FAIL", "GPR3=00000000",
                           "detail=abi hits=0"),
        "pre-poll-emitter": ("[JIT-CHRP-CHAIN-SELFTEST] FAIL", "GPR3=00000000",
                              "detail=pending-spcflags hits=2"),
    }
    marker, gpr3, detail = expectations[mutant]
    passed = (runtime.returncode == 0 and
              runtime.stderr.count(marker) == 1 and
              runtime.stderr.count(gpr3) == 1 and
              binary_before_run == after["binary_sha256_after_run"])
    if detail is not None:
        passed = passed and detail in runtime.stderr
    if not passed:
        raise RuntimeError(f"{case}: expected fixture outcome not observed")
    if "PPC-JIT-A64: code cache allocated" not in runtime.stderr or "first compile in 64KB region 10000000" not in runtime.stderr:
        raise RuntimeError(f"{case}: no native generated-code evidence")
    return {"case": case, "mutant": mutant, "runtime_exit": runtime.returncode,
            "expected_marker": marker, "expected_gpr3": gpr3,
            "binary_sha256": after["binary_sha256_after_run"], "worktree": str(wt)}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, default=Path(__file__).resolve().parents[1])
    parser.add_argument("--revision", required=True, help="clean fixture commit, normally c19d0ce8e5d511554800c733fdd7993071cb7afc")
    parser.add_argument("--artifacts", type=Path, required=True, help="fresh durable output directory")
    args = parser.parse_args()
    source = args.source.resolve()
    if args.artifacts.exists():
        print(f"refusing existing artifacts: {args.artifacts}", file=sys.stderr)
        return 2
    try:
        revision = ensure_clean_fixture_source(source, args.revision)
        args.artifacts.mkdir(parents=True)
        record_json(args.artifacts / "invocation.json", {
            "source": str(source), "revision": revision,
            "script_sha256": sha(Path(__file__).resolve()),
            "cases": ["baseline", "remove-emitter", "pre-poll-emitter"],
            "limits": "Synthetic NS_TEST_JIT fixture only; no guest launch or ROM/media access.",
        })
        results = [execute_case(source, revision, args.artifacts, "baseline", None)]
        for mutant in ("remove-emitter", "pre-poll-emitter"):
            results.append(execute_case(source, revision, args.artifacts, mutant, mutant))
        record_json(args.artifacts / "result.json", {"status": "PASS", "results": results})
        print("JIT-CHRP-CHAIN-MUTATIONS: PASS baseline=1 killed=2")
        return 0
    except Exception as exc:
        if args.artifacts.exists():
            record_json(args.artifacts / "result.json", {"status": "FAIL", "error": str(exc)})
        print(f"JIT-CHRP-CHAIN-MUTATIONS: FAIL {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
