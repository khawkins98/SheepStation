#!/usr/bin/env python3
"""Check scalar move, sign and select instructions against their bit-level rules."""

import argparse
from collections import Counter
from itertools import product
import os
from pathlib import Path
import re
import runpy
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))
import conformance_pool  # noqa: E402
SIGN = 1 << 63
MAGNITUDE = SIGN - 1
INFINITY = 0x7FF0000000000000
SNAN = 0x7FF00000ABCD1234
QNAN = 0xFFF8ABCD1234ABCD
INPUTS = (0, SIGN, 0x3FF0000000000000, 0xBFF0000000000000,
          INFINITY, SIGN | INFINITY, SNAN, QNAN)
MOVES = {"fmr": 72, "fabs": 264, "fneg": 40, "fnabs": 136}
CR1 = 0x0F000000
START = 0x10004000
# Seed different CR1, summary flags and rounding modes before the target.
STATES = ((0xA5C39E71, 0x10000000), (0x5A3C618E, 0x80000003))


def equality_layouts(size):
    # Number register groups in order of their first occurrence. Every
    # register equality relation then has one representative.
    for groups in product(range(size), repeat=size):
        if tuple(dict.fromkeys(groups)) == tuple(range(max(groups) + 1)):
            yield groups


def load_fpr(register, value, load_word):
    offset = 0x100 + 8 * register
    return (*load_word(value >> 32), 0x90610000 | offset,
            *load_word(value & 0xFFFFFFFF), 0x90610000 | (offset + 4),
            0xC8010000 | register << 21 | offset)


def save_fpr(register, gpr, offset):
    return (0xD8010000 | register << 21 | offset,
            0x80010000 | gpr << 21 | offset,
            0x80010000 | (gpr + 1) << 21 | (offset + 4))


def make_case(op, groups, select_register, record, value, state, load_word):
    if op == "fsel":
        # Give the frC group the requested register, even when it aliases
        # another operand. The other groups receive distinct registers.
        c_group = groups[3]
        registers = {c_group: select_register}
        registers.update(zip((g for g in dict.fromkeys(groups) if g != c_group), (2, 3, 4)))
        fd, fa, fb, fc = (registers[g] for g in groups)
        inputs = {fa: value}
        inputs.setdefault(fb, QNAN)
        inputs.setdefault(fc, SNAN)
        magnitude = inputs[fa] & MAGNITUDE
        select_c = magnitude <= INFINITY and (not inputs[fa] & SIGN or magnitude == 0)
        result = inputs[fc if select_c else fb]
        target = 0xFC000000 | fd << 21 | fa << 16 | fb << 11 | fc << 6 | 23 << 1 | record
        # The ordinary emitter matches the ten-bit XO for case 23.
        default_bridge = bool(record or fc)
    else:
        fd, fb = (g + 1 for g in groups)
        inputs = {fb: value}
        result = {
            "fmr": value,
            "fabs": value & MAGNITUDE,
            "fneg": value ^ SIGN,
            "fnabs": value | SIGN,
        }[op]
        target = 0xFC000000 | fd << 21 | fb << 11 | MOVES[op] << 1 | record
        default_bridge = bool(record)

    cr, fpscr = state
    setup = [*load_word(cr), 0x7C6FF120,  # mtcrf 255,r3
             0xFC00010C | (fpscr >> 28) << 12,  # mtfsfi 0,summary
             0xFF80010C | (fpscr & 3) << 12]    # mtfsfi 7,RN
    for register, bits in sorted(inputs.items()):
        setup.extend(load_fpr(register, bits, load_word))
    setup.extend((0x48000008, 0x60000000))
    readback = [*save_fpr(fd, 4, 0x180), 0xFFE0048E, 0xDBE10188, 0x80C1018C, 0x7CE00026]
    expected = {4: result >> 32, 5: result & 0xFFFFFFFF, 6: fpscr,
                7: (cr & ~CR1) | ((fpscr >> 4) & CR1) if record else cr}
    for index, (register, bits) in enumerate(sorted(inputs.items())):
        if register == fd:
            continue
        gpr = 8 + 2 * index
        readback.extend(save_fpr(register, gpr, 0x190 + 8 * index))
        expected[gpr], expected[gpr + 1] = bits >> 32, bits & 0xFFFFFFFF
    label = "".join(map(str, groups))
    return dict(name=f"{op}-{record}-{label}-c{select_register}-{value:016x}-{fpscr:08x}",
                target=target, target_pc=START + 4 * len(setup), default_bridge=default_bridge,
                skip_env="NS_JIT_SKIP_XO63", skip_value=(target >> 1) & 1023,
                expected=expected, words=" ".join(f"{word:08x}" for word in (*setup, target, *readback)))


def cases_for_run(load_word, qemu):
    for op in (*MOVES, "fsel"):
        layouts = tuple(equality_layouts(4 if op == "fsel" else 2))
        c_registers = (0, 5) if op == "fsel" else (0,)
        values, states = (INPUTS, STATES)
        if qemu:
            layouts = [groups for groups in layouts if groups in ((0, 1), (0, 1, 2, 3), (0, 0, 0, 0))]
            values, states = (SIGN, SNAN, QNAN), STATES[:1]
        for groups, c, record, value, state in product(layouts, c_registers, (0, 1), values, states):
            yield make_case(op, groups, c, record, value, state, load_word)


def prepare_execution(case, route, binary, prefs):
    env = {key: os.environ[key] for key in ("PATH", "TMPDIR") if key in os.environ}
    env.update(NS_USE_JIT="0", NS_TEST_HEX=case["words"], NS_TEST_DUMP="1")
    if route in ("jit", "forced-fallback"):
        env.update(NS_TEST_JIT="1", NS_JIT_DEBUG_PC=f"{case['target_pc']:08x}")
    if route == "forced-fallback":
        env[case["skip_env"]] = str(case["skip_value"])
    command = [str(binary), "--config", str(prefs)]
    if route == "qemu":
        command = [sys.executable, str(HERE / "qemu-fpscr-oracle.py"), "--cpu", "750", "--hex", case["words"]]
    return command, env


def score_execution(case, route, child, checks, *, collect_output=False):
    errors = [f"exit={child.returncode}"] if child.returncode else []
    expected = case["expected"]
    try:
        if route == "qemu":
            actual = {int(reg): int(bits, 16) for reg, bits in
                      re.findall(r"\br([4567])=([0-9a-f]{8})\b", child.stdout)}
            if set(actual) != {4, 5, 6, 7}:
                raise ValueError("missing QEMU terminal result")
            expected = {reg: value for reg, value in expected.items() if reg < 8}
        else:
            actual = checks["actual_fields"](child.stderr)
        errors.extend(checks["mismatches"](actual, expected))
        for reg, bit in ((5, 1), (7, 0x01000000)):
            if not checks["mismatches"](actual, {reg: expected[reg] ^ bit}):
                errors.append(f"scorer accepted a wrong GPR{reg} bit")
        if route in ("jit", "forced-fallback"):
            errors.extend(checks["route_errors"](case, route, child.stderr))
    except ValueError as error:
        errors.append(str(error))
    output = ()
    if errors:
        output = (
            f"SCALAR-FP-MOVES {case['name']} {route} FAIL: {', '.join(errors)}",
            (case["words"], child.stdout, child.stderr),
        )
        if not collect_output:
            print(output[0])
            print(*output[1], sep="\n")
    if collect_output:
        return not errors, output
    return not errors


def execute(case, route, binary, prefs, checks, home=None, *, collect_output=False):
    command, env = prepare_execution(case, route, binary, prefs)
    env["HOME"] = str(home if home is not None else prefs.parent)
    child = subprocess.run(command, env=env, capture_output=True, text=True, timeout=30)
    return score_execution(case, route, child, checks, collect_output=collect_output)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=HERE.parent / "src/Unix/SheepShaver")
    parser.add_argument("--qemu", action="store_true", help="cross-check selected cases on QEMU 750")
    args = parser.parse_args()
    jobs = conformance_pool.resolve_jobs(default=1 if args.qemu else None)
    checks = runpy.run_path(str(HERE / "run-merge-unpack-alias.py"))
    load_word = runpy.run_path(str(HERE / "run-scalar-fp-conversions.py"))["load_r3"]
    cases = list(cases_for_run(load_word, args.qemu))
    items = []
    for case in cases:
        routes = ("qemu",) if args.qemu else ("interpreter", "jit")
        if not args.qemu and not case["default_bridge"]:
            routes += ("forced-fallback",)
        for route in routes:
            items.append((case, route))
    counts = Counter()
    failures = 0
    binary = args.binary.resolve()
    with tempfile.TemporaryDirectory(prefix="ss-scalar-fp-moves-") as directory:
        prefs = Path(directory) / "prefs"
        prefs.write_text("nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n")
        home_pool = conformance_pool.WorkerHomePool(directory, jobs)

        def prepare_one(item):
            case, route = item
            return prepare_execution(case, route, binary, prefs)

        def score_one(item, _env, child, exc):
            if exc is not None:
                raise exc
            case, route = item
            return score_execution(case, route, child, checks, collect_output=True)

        for (_, route), (ok, output) in conformance_pool.run_hex_batch(
            items, prepare_one, score_one, binary=binary, prefs=prefs, home_pool=home_pool, jobs=jobs
        ):
            if output:
                print(output[0])
                print(*output[1], sep="\n")
            failures += not ok
            counts[route] += 1
    summary = " ".join(f"{route}={count}" for route, count in counts.items())
    print(f"SCALAR-FP-MOVES forms=10 cases={len(cases)} runs={sum(counts.values())} failures={failures} {summary}")
    return bool(failures)


if __name__ == "__main__":
    sys.exit(main())
