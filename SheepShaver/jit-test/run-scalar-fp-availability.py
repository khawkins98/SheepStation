#!/usr/bin/env python3
"""Verify scalar FP availability routes and 7400 model exclusions."""

import argparse
from itertools import product
import os
from pathlib import Path
import re
import runpy
from signal import SIGABRT
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))
import conformance_pool  # noqa: E402
moves = runpy.run_path(str(HERE / "run-scalar-fp-moves.py"))
checker = runpy.run_path(str(HERE / "run-merge-unpack-alias.py"))
load = runpy.run_path(str(HERE / "run-scalar-fp-conversions.py"))["load_r3"]
CODE = 0x10004000
MSR_ON = 0x3000
MSR_OFF = 0x1000
MSR_WRITE = 0x7E800124
ISYNC = 0x4C00012C


def targets():
    for name, xo in {"fmr":72,"fabs":264,"fneg":40,"fnabs":136,"frsp":12,"fctiw":14,"fctiwz":15}.items():
        for rc in (0,1):
            yield name + "."*rc, 63<<26 | 1<<21 | 2<<11 | xo<<1 | rc
    for name, op, xo in (("fres",59,24),("frsqrte",63,26)):
        for rc in (0,1):
            yield name + "."*rc, op<<26 | 1<<21 | 2<<11 | xo<<1 | rc
    for name,xo in {"fadd":21,"fsub":20,"fmul":25,"fdiv":18,
                    "fmadd":29,"fmsub":28,"fnmadd":31,"fnmsub":30}.items():
        for op,rc in product((59,63),(0,1)):
            word = op<<26 | 1<<21 | 2<<16 | xo<<1 | rc
            if name != "fmul":
                word |= 3<<11
            if name == "fmul" or xo >= 28:
                word |= 4<<6
            yield name + ("s" if op == 59 else "") + "."*rc, word
    for rc in (0,1):
        yield "fsel" + "."*rc, 63<<26 | 1<<21 | 2<<16 | 3<<11 | 4<<6 | 23<<1 | rc
    yield "fsel-c0", 63<<26 | 1<<21 | 2<<16 | 3<<11 | 23<<1
    for name,xo in (("fcmpu",0),("fcmpo",32)):
        yield name, 63<<26 | 2<<23 | 2<<16 | 3<<11 | xo<<1
    for name,word in {
        "mcrfs":0xFD000080, "mffs":0xFC20048E, "mtfsb0":0xFC60008C,
        "mtfsb1":0xFC60004C, "mtfsf":0xFD00158E, "mtfsfi":0xFC00110C,
    }.items():
        for rc in ((0,) if name == "mcrfs" else (0,1)):
            yield name + "."*rc, word | rc
    for name,op,xo in (
        ("lfs",48,0),("lfsu",49,0),("lfd",50,0),("lfdu",51,0),
        ("stfs",52,0),("stfsu",53,0),("stfd",54,0),("stfdu",55,0),
        ("lfsx",31,535),("lfsux",31,567),("lfdx",31,599),("lfdux",31,631),
        ("stfsx",31,663),("stfsux",31,695),("stfdx",31,727),("stfdux",31,759),
        ("stfiwx",31,983),
    ):
        yield name, op<<26 | 1<<21 | 10<<16 | (11<<11 | xo<<1 if xo else 0x100)


def fixture(word, mode):
    # Zero SPRG3 deliberately. The existing permissive gate reports UNRESOLVED
    # rather than delivering a real exception with this fixture.
    prefix = [0x3A800000, 0x7E9343A6,
              0x3A800000 | MSR_ON, MSR_WRITE, ISYNC,
              *moves["load_fpr"](1, 0x3FF0000000000000, load),
              *moves["load_fpr"](2, 0x3FF8000000000000, load),
              *moves["load_fpr"](3, 0x4000000000000000, load),
              *moves["load_fpr"](4, 0x4008000000000000, load),
              0x39410200, 0x39600100,
              *load(0x3FC00000), 0x90610300, *load(0x7C6944A9), 0x90610304,
              0x3A800000 | mode, MSR_WRITE, ISYNC, 0x7DC000A6,
              0x48000008, 0x60000000]
    pc = CODE + 4 * len(prefix)
    suffix = [0x7DE000A6, 0x3A800000 | MSR_ON, MSR_WRITE, ISYNC,
              *moves["save_fpr"](1,4,0x230), 0xFFE0048E,
              *moves["save_fpr"](31,8,0x238), 0x7CE00026, 0x81810300, 0x81A10304]
    return pc, " ".join(f"{part:08x}" for part in (*prefix,word,*suffix))


def native_form(name):
    return (
        name in (
            "fmr", "fabs", "fneg", "fnabs", "fsel-c0",
            "mffs", "mtfsb0", "mtfsb1", "mtfsf", "mtfsfi",
            "frsp", "fctiw", "fctiwz", "fcmpu", "fcmpo",
            "fadd", "fadds", "fsub", "fsubs", "fmul", "fmuls", "fdiv", "fdivs",
            "fmadd", "fmadds", "fmsub", "fmsubs", "fnmadd", "fnmadds", "fnmsub", "fnmsubs",
        )
        or (name.startswith(("lf", "stf")) and not name.startswith("stfiwx"))
    )


FP_REFUSAL = re.compile(
    r"^\[FP-GATE\] UNRESOLVED #\d+ outcome=\d+ pc=([0-9a-f]{8}) "
    r"op=([0-9a-f]{8}) msr=([0-9a-f]{8}) sprg3=00000000 .*executed permissively$",
    re.M,
)
READBACK = (4, 5, 7, 9, 10, 12, 13)


def target_skip(word):
    primary, xo = word >> 26, (word >> 1) & 1023
    if primary == 31:
        return "NS_JIT_SKIP_XO", "XO31 sub-opcodes", xo
    if primary == 63:
        return "NS_JIT_SKIP_XO63", "XO63 sub-opcodes", xo
    return "NS_JIT_SKIP_OPC", "opcodes", primary


def environment(prefs, program, home=None):
    env = {key: os.environ[key] for key in ("PATH", "TMPDIR") if key in os.environ}
    env.update(HOME=str(home if home is not None else prefs.parent), NS_TEST_HEX=program,
               NS_TEST_DUMP="1", NS_USE_JIT="0")
    return env


def witness_errors(log, pc, word, mode, gate):
    expected = [(f"{pc:08x}", f"{word:08x}", f"{mode:08x}")] if gate and mode == MSR_OFF else []
    reports = FP_REFUSAL.findall(log)
    errors = []
    if reports != expected or log.count("[FP-GATE] UNRESOLVED ") != len(expected):
        errors.append(f"availability expected={expected} observed={reports}")
    if "[FP-GATE] F800 #" in log:
        errors.append("unexpected handler entry in the no-handler fixture")
    return errors


def _evaluate_case(name, word, route, binary, prefs, home=None):
    baseline = None
    arm_failures = []
    output = []
    for mode, gate in ((MSR_ON, True), (MSR_OFF, True), (MSR_OFF, False)):
        pc, program = fixture(word, mode)
        env = environment(prefs, program, home=home)
        env["NS_FP_GATE"] = str(int(gate))
        if route != "interpreter":
            env.update(NS_TEST_JIT="1", NS_JIT_DEBUG_PC=f"{pc:08x}")
        force_tag = None
        if route == "forced":
            skip, domain, value = target_skip(word)
            env[skip] = str(value)
            force_tag = f"[JIT] {skip}: {domain} {value}"
        result = subprocess.run([str(binary), "--config", str(prefs)], env=env,
                                capture_output=True, text=True, timeout=30)
        log = result.stdout + result.stderr
        errors = witness_errors(log, pc, word, mode, gate)
        if mode == MSR_OFF and gate and not witness_errors(log, pc, word ^ 1, mode, gate):
            errors.append("accepted the wrong opcode in the gate receipt")
        if result.returncode:
            errors.append(f"exit={result.returncode}")
        if route != "interpreter":
            case = dict(target=word, target_pc=pc,
                        default_bridge=route == "forced" or not native_form(name))
            errors.extend(checker["route_errors"](case, "jit", log))
        if force_tag and not re.search(re.escape(force_tag) + r"\s", log):
            errors.append("missing explicit target skip receipt")
        try:
            regs = checker["actual_fields"](log)
            errors.extend(checker["mismatches"](regs, {14: mode, 15: mode}))
            readback = tuple(regs[index] for index in READBACK)
            if baseline is None and mode == MSR_ON:
                baseline = readback
            elif readback != baseline:
                errors.append("readback differs from the matched FP-on control")
        except ValueError as failure:
            errors.append(str(failure))
        if errors:
            output.append(f"{name} {route} MSR={mode:08x} gate={int(gate)}: {', '.join(errors)}")
        arm_failures.append(bool(errors))
    return arm_failures, output


def compare_case(name, word, route, binary, prefs, home=None):
    arm_failures, output = _evaluate_case(name, word, route, binary, prefs, home=home)
    for line in output:
        print(line)
    return iter(arm_failures)


def unsupported_targets():
    for name, primary, xo in (
        ("fcfid", 63, 846), ("fctid", 63, 814), ("fctidz", 63, 815),
        ("fsqrt", 63, 22), ("fsqrts", 59, 22),
    ):
        for rc in (0, 1):
            yield name + "." * rc, primary << 26 | 1 << 21 | 2 << 11 | xo << 1 | rc


def check_unsupported(name, word, route, binary, prefs, home=None, *, collect_output=False):
    pc = "1000400c"
    env = environment(prefs, f"38600100 48000008 60000000 {word:08x} 38800007", home=home)
    env["NS_ILLEGAL_OPCODE_STOP"] = "1"
    if route == "jit":
        env.update(NS_TEST_JIT="1", NS_JIT_DEBUG_PC=pc)
    result = subprocess.run([str(binary), "--config", str(prefs)], env=env,
                            capture_output=True, text=True, timeout=30)
    log = result.stdout + result.stderr
    stop = f"STOP NS_ILLEGAL_OPCODE_STOP=1: undecoded word pc={pc} op={word:08x}"
    errors = []
    if result.returncode != -SIGABRT or log.count(stop) != 1:
        errors.append(f"missing exact stop or SIGABRT, exit={result.returncode}")
    if "[ILLEGAL-OPCODE] when=fatal generic=1" not in log or "REGDUMP:" in log:
        errors.append("missing fatal census or reached the terminal readback")
    if route == "jit" and not re.search(
        rf"^JIT-DBG {pc}: compile_one FALLBACK->inline-interp at \+0 op={word:08x}\b", log, re.M
    ):
        errors.append("missing exact fallback receipt")
    output = f"{name} {route}: {', '.join(errors)}" if errors else None
    if not collect_output and output:
        print(output)
    if collect_output:
        return bool(errors), output
    return bool(errors)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=HERE.parent / "src/Unix/SheepShaver")
    args = parser.parse_args()
    jobs = conformance_pool.resolve_jobs()
    binary = args.binary.resolve(strict=True)
    decoded = tuple(targets())
    unsupported = tuple(unsupported_targets())
    if len(decoded) != 83 or len(unsupported) != 10:
        raise ValueError("scalar availability matrix changed size")
    names = {name for name, _ in (*decoded, *unsupported)}
    words = {word for _, word in (*decoded, *unsupported)}
    if len(names) != len(words) or len(words) != len(decoded) + len(unsupported):
        raise ValueError("duplicate scalar availability form or target")
    compare_items = [
        (name, word, route)
        for name, word in decoded
        for route in (("interpreter", "jit", "forced") if native_form(name) else ("interpreter", "jit"))
    ]
    unsupported_items = [
        (name, word, route)
        for ((name, word), route) in product(unsupported, ("interpreter", "jit"))
    ]
    compare_arms = [
        (name, word, route, mode, gate)
        for name, word, route in compare_items
        for mode, gate in ((MSR_ON, True), (MSR_OFF, True), (MSR_OFF, False))
    ]
    checks = []
    stops = []
    with tempfile.TemporaryDirectory(prefix="ss-scalar-availability-") as directory:
        prefs = Path(directory) / "prefs"
        prefs.write_text("nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n")
        home_pool = conformance_pool.WorkerHomePool(directory, jobs)

        def prepare_arm(item):
            name, word, route, mode, gate = item
            pc, program = fixture(word, mode)
            env = {key: os.environ[key] for key in ("PATH", "TMPDIR") if key in os.environ}
            env.update(NS_TEST_HEX=program, NS_TEST_DUMP="1", NS_USE_JIT="0", NS_FP_GATE=str(int(gate)))
            if route != "interpreter":
                env.update(NS_TEST_JIT="1", NS_JIT_DEBUG_PC=f"{pc:08x}")
            if route == "forced":
                skip, _domain, value = target_skip(word)
                env[skip] = str(value)
            return [str(binary), "--config", str(prefs)], env

        def score_arm(item, _env, result, exc):
            if exc is not None:
                raise exc
            name, word, route, mode, gate = item
            pc, _ = fixture(word, mode)
            force_tag = None
            if route == "forced":
                skip, domain, value = target_skip(word)
                force_tag = f"[JIT] {skip}: {domain} {value}"
            log = result.stdout + result.stderr
            errors = witness_errors(log, pc, word, mode, gate)
            if mode == MSR_OFF and gate and not witness_errors(log, pc, word ^ 1, mode, gate):
                errors.append("accepted the wrong opcode in the gate receipt")
            if result.returncode:
                errors.append(f"exit={result.returncode}")
            if route != "interpreter":
                case = dict(target=word, target_pc=pc,
                            default_bridge=route == "forced" or not native_form(name))
                errors.extend(checker["route_errors"](case, "jit", log))
            if force_tag and not re.search(re.escape(force_tag) + r"\s", log):
                errors.append("missing explicit target skip receipt")
            readback = None
            try:
                regs = checker["actual_fields"](log)
                errors.extend(checker["mismatches"](regs, {14: mode, 15: mode}))
                readback = tuple(regs[index] for index in READBACK)
            except ValueError as failure:
                errors.append(str(failure))
            return errors, readback

        def run_unsupported(item):
            name, word, route = item
            with home_pool.acquire() as home:
                return check_unsupported(name, word, route, binary, prefs, home=home, collect_output=True)

        baselines = {}
        for item, (errors, readback) in conformance_pool.run_hex_batch(
            compare_arms, prepare_arm, score_arm, binary=binary, prefs=prefs, home_pool=home_pool, jobs=jobs
        ):
            name, _word, route, mode, gate = item
            key = (name, route)
            if readback is not None:
                if mode == MSR_ON and key not in baselines:
                    baselines[key] = readback
                elif readback != baselines.get(key):
                    errors.append("readback differs from the matched FP-on control")
            if errors:
                print(f"{name} {route} MSR={mode:08x} gate={int(gate)}: {', '.join(errors)}")
            checks.append(bool(errors))
        for _, (failed, output) in conformance_pool.run_ordered(unsupported_items, run_unsupported, jobs):
            if output:
                print(output)
            stops.append(failed)
    failures = sum(checks) + sum(stops)
    print(f"SCALAR-FP-AVAILABILITY cases={len(decoded)} runs={len(checks)} "
          f"unsupported_runs={len(stops)} failures={failures}")
    return bool(failures)


if __name__ == "__main__":
    sys.exit(main())
