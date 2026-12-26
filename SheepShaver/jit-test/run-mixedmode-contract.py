#!/usr/bin/env python3
"""Mixed-Mode callback contract harness (Issue #205 Wave 1).

Exercises thunks.cpp (ThunksInit / SheepRoutineDescriptor) and
sheepshaver_cpu::execute_macos_code(tvect, 2, args) under BOTH NS_USE_JIT=0
(interpreter) and NS_USE_JIT=1 (AArch64 JIT), using a guest-owned transition
vector with nonzero TOC and a 2-argument RoutineDescriptor, plus independent
negative-control mutations on expected r2 and argument order.
"""
from __future__ import annotations

import argparse
import os
from pathlib import Path
import platform
import subprocess
import sys

HERE = Path(__file__).resolve().parent
SHEEPSHAVER = HERE.parent
DEFAULT_BINARY = SHEEPSHAVER / "src/Unix/SheepShaver"
DEFAULT_PREFS = SHEEPSHAVER / "e2e/config/test.prefs.template"

EXPECTED_CALLEE_R2 = 0xCAFEBABE
EXPECTED_ARG0 = 0x13572468
EXPECTED_ARG1 = 0x24681357
EXPECTED_RETVAL = (EXPECTED_ARG0 ^ EXPECTED_ARG1) + (EXPECTED_CALLEE_R2 & 0xFFFF)
EXPECTED_CALLER_R2 = 0x11223344
EXPECTED_CALLER_R1 = 0x10340000
EXPECTED_CALLEE_R1 = EXPECTED_CALLER_R1 - 64
EXPECTED_CALLER_R3 = 0xAAAA0003
EXPECTED_CALLER_R4 = 0xBBBB0004


def run_probe(binary: Path, prefs: Path, *, use_jit: int, mode: str) -> str:
    env = {k: v for k, v in os.environ.items() if not k.startswith("NS_")}
    env.update({
        "SDL_VIDEODRIVER": "dummy",
        "NS_USE_JIT": str(use_jit),
        "NS_TEST_HEX": "60000000",
        "NS_TEST_DUMP": "1",
        "NS_TEST_MIXEDMODE_CONTRACT": mode,
    })
    proc = subprocess.run(
        [str(binary), "--config", str(prefs)],
        env=env,
        capture_output=True,
        text=True,
        timeout=30,
        check=False,
    )
    if proc.returncode != 0:
        raise RuntimeError(
            f"SheepShaver exited {proc.returncode} for jit={use_jit} mode={mode}:\n"
            f"{proc.stdout}\n{proc.stderr}"
        )
    return proc.stdout + proc.stderr


def parse_contract_record(output: str) -> tuple[dict[str, str], str, str]:
    contract_lines = [line for line in output.splitlines() if line.startswith("[MIXEDMODE-CONTRACT] ")]
    selftest_lines = [line for line in output.splitlines() if line.startswith("[MIXEDMODE-CONTRACT-SELFTEST] ")]
    regdump_lines = [line for line in output.splitlines() if line.startswith("REGDUMP:")]
    if len(contract_lines) != 1 or len(selftest_lines) != 1 or len(regdump_lines) != 1:
        raise AssertionError(
            f"missing or duplicate contract lines: contract={len(contract_lines)} "
            f"selftest={len(selftest_lines)} regdump={len(regdump_lines)}"
        )
    fields: dict[str, str] = {}
    for token in contract_lines[0].split()[1:]:
        if "=" not in token:
            raise AssertionError(f"malformed field: {token}")
        key, value = token.split("=", 1)
        fields[key] = value.lower()
    return fields, selftest_lines[0], regdump_lines[0]


def verify_contract_output(
    output: str,
    *,
    use_jit: int,
    expected_r2: int = EXPECTED_CALLEE_R2,
    expected_args: tuple[int, int] = (EXPECTED_ARG0, EXPECTED_ARG1),
) -> str:
    fields, selftest, regdump = parse_contract_record(output)
    if selftest != "[MIXEDMODE-CONTRACT-SELFTEST] PASS":
        raise AssertionError(f"selftest did not PASS: {selftest}")
    if " GPR3=00000001 " not in f" {regdump} ":
        raise AssertionError(f"REGDUMP GPR3 != 1: {regdump}")
    if fields.get("thunks_ok") != "1" or fields.get("rd_ok") != "1":
        raise AssertionError(f"thunks/RoutineDescriptor check failed: {fields}")
    if int(fields["jit"]) != use_jit:
        raise AssertionError(f"jit mismatch: got {fields['jit']}, expected {use_jit}")
    if platform.machine().lower() in ("arm64", "aarch64"):
        if int(fields["native_block"]) != use_jit:
            raise AssertionError(
                f"native_block={fields['native_block']} disagreed with NS_USE_JIT={use_jit}"
            )
    if int(fields["callee_r2"], 16) != expected_r2:
        raise AssertionError(
            f"callee_r2={fields['callee_r2']} != expected {expected_r2:08x}"
        )
    got_args = (int(fields["arg0"], 16), int(fields["arg1"], 16))
    if got_args != expected_args:
        raise AssertionError(
            f"arg order mismatch: got ({got_args[0]:08x}, {got_args[1]:08x}), "
            f"expected ({expected_args[0]:08x}, {expected_args[1]:08x})"
        )
    if int(fields["callee_r1"], 16) != EXPECTED_CALLEE_R1:
        raise AssertionError(f"callee_r1={fields['callee_r1']} != {EXPECTED_CALLEE_R1:08x}")
    if int(fields["retval"], 16) != EXPECTED_RETVAL:
        raise AssertionError(f"retval={fields['retval']} != {EXPECTED_RETVAL:08x}")
    if int(fields["caller_r2"], 16) != EXPECTED_CALLER_R2:
        raise AssertionError(f"caller_r2={fields['caller_r2']} != {EXPECTED_CALLER_R2:08x}")
    if int(fields["caller_r1"], 16) != EXPECTED_CALLER_R1:
        raise AssertionError(f"caller_r1={fields['caller_r1']} != {EXPECTED_CALLER_R1:08x}")
    if int(fields["caller_r3"], 16) != EXPECTED_CALLER_R3:
        raise AssertionError(f"caller_r3={fields['caller_r3']} != {EXPECTED_CALLER_R3:08x}")
    if int(fields["caller_r4"], 16) != EXPECTED_CALLER_R4:
        raise AssertionError(f"caller_r4={fields['caller_r4']} != {EXPECTED_CALLER_R4:08x}")
    return regdump


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=DEFAULT_BINARY)
    parser.add_argument("--prefs", type=Path, default=DEFAULT_PREFS)
    args = parser.parse_args()

    if not args.binary.is_file():
        print(f"UNMEASURED: missing binary {args.binary} (run make build-ss)", file=sys.stderr)
        return 2
    if not args.prefs.is_file():
        print(f"UNMEASURED: missing prefs {args.prefs}", file=sys.stderr)
        return 2

    regdumps: dict[int, str] = {}
    outputs: dict[int, str] = {}
    for use_jit in (0, 1):
        out = run_probe(args.binary, args.prefs, use_jit=use_jit, mode="1")
        regdumps[use_jit] = verify_contract_output(out, use_jit=use_jit)
        outputs[use_jit] = out
        print(f"MIXEDMODE-CONTRACT arm=NS_USE_JIT={use_jit} PASS")

    if regdumps[0] != regdumps[1]:
        raise AssertionError(f"interp vs JIT REGDUMP mismatch:\n{regdumps[0]}\n{regdumps[1]}")

    # Verifier-side independent negative controls on clean output.
    for use_jit in (0, 1):
        try:
            verify_contract_output(outputs[use_jit], use_jit=use_jit, expected_r2=EXPECTED_CALLEE_R2 ^ 1)
        except AssertionError:
            pass
        else:
            raise AssertionError(f"verifier failed to reject mutated expected_r2 (jit={use_jit})")
        try:
            verify_contract_output(
                outputs[use_jit], use_jit=use_jit, expected_args=(EXPECTED_ARG1, EXPECTED_ARG0)
            )
        except AssertionError:
            pass
        else:
            raise AssertionError(f"verifier failed to reject swapped expected_args (jit={use_jit})")

    # Guest-side independent negative controls: corrupt TVector TOC and swap argument order.
    for use_jit in (0, 1):
        for mutant in ("mutate_toc", "swap_args"):
            mut_out = run_probe(args.binary, args.prefs, use_jit=use_jit, mode=mutant)
            fields, selftest, regdump = parse_contract_record(mut_out)
            if selftest != "[MIXEDMODE-CONTRACT-SELFTEST] FAIL" or " GPR3=00000000 " not in f" {regdump} ":
                raise AssertionError(f"guest mutant {mutant} (jit={use_jit}) did not FAIL loudly: {selftest}")
            try:
                verify_contract_output(mut_out, use_jit=use_jit)
            except AssertionError:
                pass
            else:
                raise AssertionError(f"verifier accepted guest mutant {mutant} (jit={use_jit})")
            print(f"MIXEDMODE-NEGATIVE-CONTROL mutant={mutant} NS_USE_JIT={use_jit} REJECTED-AS-EXPECTED ({fields['callee_r2']},{fields['arg0']},{fields['arg1']})")

    print("[MIXEDMODE-CONTRACT] ALL POSITIVE AND NEGATIVE CONTROLS PASS")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
