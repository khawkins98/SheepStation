#!/usr/bin/env python3
"""Show that each key element of #2601 content-validated reuse is load-bearing.

No guest. Creates ONE clean Git worktree at --revision, configures it once
(shared ns-ccache), then for the baseline and each mutant restores ppc-jit.cpp,
applies exactly one mutation, rebuilds and runs the private NS_TEST_JIT
content-reuse fixture with NS_JIT_CONTENT_REUSE=1.

Kill contract (design §7): the baseline must print PASS and REGDUMP GPR3=1; each
mutant must BUILD (a compile failure is an error, never a kill) and then print
FAIL with its pre-registered reason and GPR3=0.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys

JIT = Path("SheepShaver/src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit.cpp")
FIXTURE_ENV = {
    "NS_TEST_HEX": "60000000",
    "NS_TEST_DUMP": "1",
    "NS_TEST_JIT": "1",
    "NS_TEST_JIT_CONTENT_REUSE": "1",
    "NS_JIT_CONTENT_REUSE": "1",
}
PREFS = "nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n"
# mutant -> (exact source line marker, replacement for the marked line, expected fixture reason)
MUTANTS = {
    "memcmp": (
        "    if (memcmp(jit_cr_arena + r->words_off, p0, 4u * n) != 0) // CR-MUTATION:memcmp\n",
        "    if (false) // CR-MUTATION:memcmp removed\n",
        "reason=bytes-miss-executes-new-word"),
    "generation": (
        "    if (r->generation != jit_cache_generation_load()) // CR-MUTATION:generation\n",
        "    if (false) // CR-MUTATION:generation removed\n",
        "reason=generation-miss"),
    "retire-revert": (
        "        if (s->patched) { revert(s); jit_cr.sites_reverted++; } // CR-MUTATION:retire-revert\n",
        "        (void)revert; // CR-MUTATION:retire-revert removed\n",
        "reason=retire-restores-and-releases-outgoing"),
    "mmio": (
        "    if (jit_content_reuse_mmio_overlap(r->code, r->end)) reason = 1; // CR-MUTATION:mmio\n",
        "    // CR-MUTATION:mmio removed\n",
        "reason=mmio-ineligible"),
    "xl-intrapage-key": (
        "                    s_xl_compile_key == 0xffffffffu || t->xl_key != s_xl_compile_key) continue; // CR-MUTATION:xl-intrapage-key\n",
        "                    false) continue; // CR-MUTATION:xl-intrapage-key removed\n",
        "reason=xlate-intrapage-cross-key-refused"),
    "xl-cross-lit": (
        "        if (lit_loc) { *lit_loc = lit_val; if (!lo || lit_loc < lo) lo = lit_loc; if (!hi || lit_loc > hi) hi = lit_loc; } // CR-MUTATION:xl-cross-lit\n",
        "        (void)lit_loc; (void)lit_val; // CR-MUTATION:xl-cross-lit removed\n",
        "reason=xlate-cross-lit-retarget"),
}


# Bounds (#3585): every child here is finite, sized per command rather than one blanket value.
# Technical: a fresh build-ss measured ~1050 s on a loaded host (CONTRIBUTING, 2026-09-26) against
# 50-200 s quiet, so the worktree build gets BUILD_S; autogen/configure get CONFIGURE_S; the
# emulator's synthetic self-test gets SELFTEST_S; git and everything else keep the 120 s default.
# Plain terms: a stuck child now ends the run with TimeoutExpired instead of hanging it forever,
# and a slow but healthy build still finishes. subprocess.run kills only the direct child.
CONFIGURE_S, BUILD_S, SELFTEST_S = 900, 3600, 600
def run(argv, *, cwd, env=None, timeout=120):
    return subprocess.run(argv, cwd=cwd, env=env, text=True, capture_output=True, check=False, timeout=timeout)


def sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--source", type=Path, default=Path(__file__).resolve().parents[2])
    ap.add_argument("--revision", default="HEAD", help="committed revision containing the fixture")
    ap.add_argument("--artifacts", type=Path, required=True, help="fresh output directory")
    ap.add_argument("--jobs", default="6")
    args = ap.parse_args()
    if args.artifacts.exists():
        print(f"refusing existing artifacts: {args.artifacts}", file=sys.stderr)
        return 2
    source = args.source.resolve()
    args.artifacts.mkdir(parents=True)
    rev = run(["git", "rev-parse", args.revision], cwd=source).stdout.strip()
    wt = args.artifacts / "worktree"
    results: list[dict[str, object]] = []
    try:
        add = run(["git", "worktree", "add", "--detach", str(wt), rev], cwd=source)
        if add.returncode:
            raise RuntimeError("worktree add failed: " + add.stderr)
        jit = wt / JIT
        original = jit.read_text(encoding="utf-8")
        for marker, _, _ in MUTANTS.values():
            if original.count(marker) != 1:
                raise RuntimeError(f"marker not unique at {rev}: {marker.strip()}")
        unix = wt / "SheepShaver/src/Unix"
        ccache = str(wt / "SheepShaver/tools/ns-ccache")
        steps = [
            (["./autogen.sh"], {**os.environ, "NO_CONFIGURE": "1"}),
            (["./configure", "--enable-sdl-video", "--enable-sdl-audio", "--enable-jit",
              "--without-gtk", "--without-x", "--without-esd", "--with-vdeplug",
              "CPPFLAGS=-I/opt/homebrew/include", "LDFLAGS=-L/opt/homebrew/lib",
              f"CC={ccache} gcc", f"CXX={ccache} g++"], None),
        ]
        for argv, env in steps:
            q = run(argv, cwd=unix, env=env, timeout=CONFIGURE_S)
            (args.artifacts / f"{argv[0].strip('./')}.log").write_text(q.stdout + q.stderr)
            if q.returncode:
                raise RuntimeError(f"{argv[0]} failed")
        (args.artifacts / "test.prefs").write_text(PREFS)
        for case in ["baseline", *MUTANTS]:
            text = original
            if case != "baseline":
                marker, replacement, _ = MUTANTS[case]
                text = original.replace(marker, replacement, 1)
            jit.write_text(text, encoding="utf-8")
            # Never trust mtimes across back-to-back rewrites: a ccache hit can
            # restore an object with an OLD mtime (APFS clone), and make then
            # skips the link. Drop the object and the binary so every case
            # provably recompiles the mutated unit and relinks.
            (unix / "obj/ppc-jit.o").unlink(missing_ok=True)
            (unix / "SheepShaver").unlink(missing_ok=True)
            build = run(["make", f"-j{args.jobs}", "SheepShaver"], cwd=unix, timeout=BUILD_S)
            (args.artifacts / f"{case}.build.log").write_text(build.stdout + build.stderr)
            if build.returncode:
                # A mutant that does not compile proves nothing about behaviour.
                raise RuntimeError(f"{case}: build failed (compile failure is not a kill)")
            if "ppc-jit.cpp" not in build.stdout + build.stderr or "-o SheepShaver" not in build.stdout:
                raise RuntimeError(f"{case}: build did not recompile ppc-jit.cpp and relink")
            home = args.artifacts / f"{case}.home"
            home.mkdir()
            env = {k: v for k, v in os.environ.items() if not k.startswith("NS_")}
            env.update(FIXTURE_ENV)
            env["HOME"] = str(home)
            q = run([str(unix / "SheepShaver"), "--config", str(args.artifacts / "test.prefs")],
                    cwd=wt, env=env, timeout=SELFTEST_S)
            log = q.stdout + q.stderr
            (args.artifacts / f"{case}.runtime.log").write_text(log)
            if case == "baseline":
                ok = (q.returncode == 0 and "[JIT-CONTENT-REUSE-SELFTEST] PASS mode=on" in log
                      and "GPR3=00000001" in log)
                expected = "PASS mode=on"
            else:
                expected = MUTANTS[case][2]
                ok = (q.returncode == 0 and f"[JIT-CONTENT-REUSE-SELFTEST] FAIL {expected}" in log
                      and "GPR3=00000000" in log)
            results.append({"case": case, "expected": expected, "observed": ok,
                            "runtime_exit": q.returncode, "source_sha256": sha(text.encode())})
            if not ok:
                raise RuntimeError(f"{case}: expected outcome '{expected}' not observed")
        jit.write_text(original, encoding="utf-8")
        (args.artifacts / "result.json").write_text(json.dumps(
            {"status": "PASS", "revision": rev, "results": results,
             "limits": "Synthetic NS_TEST_JIT fixture only; no guest, ROM or media."}, indent=2) + "\n")
        print(f"JIT-CONTENT-REUSE-MUTATIONS: PASS baseline=1 killed={len(MUTANTS)}")
        return 0
    except Exception as exc:  # noqa: BLE001 - record and fail closed
        (args.artifacts / "result.json").write_text(json.dumps(
            {"status": "FAIL", "revision": rev, "error": str(exc), "results": results}, indent=2) + "\n")
        print(f"JIT-CONTENT-REUSE-MUTATIONS: FAIL {exc}", file=sys.stderr)
        return 1
    finally:
        run(["git", "worktree", "remove", "--force", str(wt)], cwd=source)


if __name__ == "__main__":
    raise SystemExit(main())
