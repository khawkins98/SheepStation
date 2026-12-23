#!/usr/bin/env python3
"""
Test interpreter self-modifying code around isync and block_info lifetime.

Checks:
1. Mid-block store + icbi + isync followed by a patched instruction under
   NS_USE_JIT=0 executes the newly patched instruction (GPR4=0x00000002),
   not the stale pre-patch decoded instruction (GPR4=0x00000001).
2. Same workload (including same-cache-line icbi on the active block under
   NS_ICOUNT_EXACT=1) compiled with AddressSanitizer + lazy_allocator chunk
   poisoning reports no use-after-poison on freed block_info (bi->size).
"""

import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
SHEEPSHAVER_DIR = os.path.dirname(SCRIPT_DIR)
DEFAULT_BIN = os.path.join(SHEEPSHAVER_DIR, "src", "Unix", "SheepShaver")
UNIX_DIR = os.path.join(SHEEPSHAVER_DIR, "src", "Unix")

# Straight-line SMC block (code base 0x10004000):
#   word 0 (0x10004000): 7fc802a6  mflr r30         (save return LR)
#   word 1 (0x10004004): 48000005  bl +4            (LR := 0x10004008)
#   word 2 (0x10004008): 7fa802a6  mflr r29         (r29 := 0x10004008)
#   word 3 (0x1000400c): 3ce03880  lis r7, 0x3880
#   word 4 (0x10004010): 60e70002  ori r7, r7, 2    (r7 := 0x38800002 = li r4, 2)
#   word 5 (0x10004014): 90fd001c  stw r7, 28(r29)  (patch word 9 @ 0x10004024)
#   word 6 (0x10004018): 391d001c  addi r8, r29, 28 (r8 := 0x10004024)
#   word 7 (0x1000401c): 7c0047ac  icbi 0, r8       (invalidates [0x10004020, 0x10004040))
#   word 8 (0x10004020): 4c00012c  isync            (must end block so word 9 re-decodes)
#   word 9 (0x10004024): 38800001  li r4, 1         (patched to li r4, 2)
#   word 10(0x10004028): 7fc803a6  mtlr r30         (restore LR)
#   word 11(0x1000402c): 4e800020  blr
SMC_HEX = (
    "7fc802a6 48000005 7fa802a6 3ce03880 "
    "60e70002 90fd001c 391d001c 7c0047ac "
    "4c00012c 38800001 7fc803a6 4e800020"
)

ASAN_CPP_SOURCES = [
    "../kpx_cpu/src/cpu/ppc/ppc-cpu.cpp",
    "../kpx_cpu/src/cpu/ppc/ppc-cpu-observers.cpp",
    "../kpx_cpu/src/cpu/ppc/ppc-decode.cpp",
    "../kpx_cpu/src/cpu/ppc/ppc-execute.cpp",
    "../kpx_cpu/sheepshaver_glue.cpp",
    "../kpx_cpu/sheepshaver_glue_tests.cpp",
]

ASAN_OBJ_REPLACE = {
    "obj/ppc-cpu.o",
    "obj/ppc-cpu-observers.o",
    "obj/ppc-decode.o",
    "obj/ppc-execute.o",
    "obj/sheepshaver_glue.o",
    "obj/sheepshaver_glue_tests.o",
}


def run_vector(binary: str, extra_env=None):
    env = {k: v for k, v in os.environ.items() if not k.startswith("NS_")}
    env["NS_USE_JIT"] = "0"
    env["NS_TEST_JIT"] = "0"
    env["NS_TEST_HEX"] = SMC_HEX
    env["NS_TEST_DUMP"] = "1"
    if extra_env:
        env.update(extra_env)
    with tempfile.TemporaryDirectory(prefix="ss-isync-home-") as home_dir:
        env["HOME"] = home_dir
        prefs_path = os.path.join(home_dir, "prefs")
        with open(prefs_path, "w") as pf:
            pf.write("ramsize 16777216\n")
        proc = subprocess.run(
            [binary, "--config", prefs_path],
            env=env,
            capture_output=True,
            text=True,
            timeout=30,
        )
    out = proc.stdout + proc.stderr
    m_gpr4 = re.search(r"GPR4=([0-9a-fA-F]{8})", out)
    return proc.returncode, out, (int(m_gpr4.group(1), 16) if m_gpr4 else None)


def build_asan_binary(tmpdir: str) -> str:
    cxx = shutil.which("clang++") or shutil.which("g++")
    if not cxx:
        raise RuntimeError("No C++ compiler (clang++/g++) found for ASan build")

    dry_cc = subprocess.run(
        ["make", "-n", "-W", "../kpx_cpu/src/cpu/ppc/ppc-cpu.cpp", "obj/ppc-cpu.o"],
        cwd=UNIX_DIR,
        capture_output=True,
        text=True,
        timeout=30,
    )
    cxx_flags = []
    if dry_cc.returncode == 0:
        import shlex
        for tok in shlex.split(dry_cc.stdout):
            if tok.startswith(("-I", "-D")) and not tok.startswith("-D_FORTIFY_SOURCE"):
                cxx_flags.append(tok)
    if not cxx_flags:
        cxx_flags = [
            "-I../kpx_cpu/include",
            "-I../kpx_cpu/src",
            "-DUSE_AARCH64_JIT",
            "-I../kpx_cpu/src/cpu/jit/aarch64",
            "-DUSE_JIT",
            "-I../include",
            "-I.",
            "-I../CrossPlatform",
            "-I../slirp",
            "-I../sheepssl",
            "-I../printer",
            "-DHAVE_CONFIG_H",
            "-D_REENTRANT",
            '-DDATADIR="/usr/local/share/SheepShaver"',
            "-DNS_MMIO_BACKPATCH",
        ]
    cxx_flags.extend([
        "-O1",
        "-g",
        "-fno-omit-frame-pointer",
        "-fsanitize=address",
    ])
    asan_objs = []
    for src in ASAN_CPP_SOURCES:
        obj_name = os.path.basename(src).replace(".cpp", ".o")
        obj_path = os.path.join(tmpdir, obj_name)
        cmd = [cxx] + cxx_flags + ["-c", src, "-o", obj_path]
        subprocess.run(cmd, cwd=UNIX_DIR, check=True, capture_output=True, text=True, timeout=180)
        asan_objs.append(obj_path)

    # Extract exact link objects from `make -n -W obj/main.o SheepShaver` dry run in src/Unix.
    dry = subprocess.run(
        ["make", "-n", "-W", "obj/main.o", "SheepShaver"],
        cwd=UNIX_DIR,
        capture_output=True,
        text=True,
        timeout=30,
    )
    link_line = None
    for line in dry.stdout.splitlines():
        if " -o SheepShaver " in line:
            link_line = line
            break
    if not link_line:
        raise RuntimeError(f"Could not extract SheepShaver link command: {dry.stdout!r} {dry.stderr!r}")

    tokens = link_line.split()
    out_idx = tokens.index("-o")
    out_bin = os.path.join(tmpdir, "SheepShaver-asan")
    new_tokens = [cxx, "-fsanitize=address", "-o", out_bin]
    for tok in tokens[out_idx + 2:]:
        if tok in ASAN_OBJ_REPLACE:
            continue
        new_tokens.append(tok)
    new_tokens.extend(asan_objs)

    subprocess.run(new_tokens, cwd=UNIX_DIR, check=True, capture_output=True, text=True, timeout=60)
    return out_bin


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", default=DEFAULT_BIN, help="Path to SheepShaver binary")
    parser.add_argument("--no-asan", action="store_true", help="Skip ASan build/run")
    args = parser.parse_args()

    failed = 0

    rc, out, gpr4 = run_vector(args.bin)
    if rc != 0 or gpr4 != 2:
        print(f"ISYNC-SMC interp FAIL: rc={rc} GPR4={gpr4!r} (expected 2)")
        failed += 1
    else:
        print(f"ISYNC-SMC interp PASS: GPR4=0x{gpr4:08x}")

    if not args.no_asan:
        tmpdir = tempfile.mkdtemp(prefix="ss-isync-asan-")
        try:
            asan_bin = build_asan_binary(tmpdir)
            for label, extra in [
                ("asan-duff", {}),
                ("asan-icount-exact", {"NS_ICOUNT_EXACT": "1"}),
            ]:
                rc, out, gpr4 = run_vector(
                    asan_bin,
                    extra_env={**extra, "ASAN_OPTIONS": "detect_leaks=0"},
                )
                if rc != 0 or gpr4 != 2 or "AddressSanitizer" in out:
                    print(f"ISYNC-SMC {label} FAIL: rc={rc} GPR4={gpr4!r}")
                    for line in out.splitlines():
                        if "ERROR:" in line or "SUMMARY:" in line or "ppc-cpu.cpp" in line or "GPR4=" in line:
                            print("  ", line)
                    failed += 1
                else:
                    print(f"ISYNC-SMC {label} PASS: GPR4=0x{gpr4:08x} (no ASan errors)")
        finally:
            shutil.rmtree(tmpdir, ignore_errors=True)

    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
