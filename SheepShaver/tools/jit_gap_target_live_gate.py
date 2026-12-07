#!/usr/bin/env python3
"""Exercise the opt-in first-gap branch witness with real PPC/JIT vectors."""

import os
import subprocess
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
EMU = ROOT / "src/Unix/SheepShaver"
PREFS = ROOT / "e2e/config/test.prefs.template"
REMOVE = (
    "NS_TEST_HEX_FILE", "NS_TEST_INIT", "NS_TEST_JIT_CHAIN_INVALIDATION",
    "NS_TEST_MSR", "NS_TEST_DEC_PENDING", "NS_TEST_EXT_PENDING",
    "NS_TEST_EXC_STUB", "NS_TEST_EXC_STATS", "NS_TEST_HOST_IRQ",
    "NS_JIT_MAX_INSNS", "NS_JIT_INTERP_RANGE", "NS_JIT_CHAIN_BREAK_PC",
    "NS_JIT_SKIP_OPC", "NS_JIT_SKIP_XO", "NS_JIT_SKIP_XO19",
    "NS_JIT_SKIP_XO63", "NS_JIT_SKIP_SPR", "NS_JIT_TARGET_WORDS_REPLACE",
)


def run(words: str, jit: bool) -> tuple[int, str]:
    env = os.environ.copy()
    for name in REMOVE:
        env.pop(name, None)
    env.update(NS_TEST_HEX=words, NS_TEST_DUMP="1", NS_USE_JIT="0",
               NS_JIT_GAP_TARGET_ONCE="1")
    if jit:
        env["NS_TEST_JIT"] = "1"
    else:
        env.pop("NS_TEST_JIT", None)
    result = subprocess.run([str(EMU), "--config", str(PREFS)], env=env,
                            cwd=ROOT, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, text=True, timeout=15,
                            check=False)
    return result.returncode, result.stdout


def require(condition: bool, name: str, status: int, output: str) -> None:
    if not condition:
        raise AssertionError(f"{name}: exit={status}\n{output[-3500:]}")


def main() -> None:
    # `lis r3,0x54f6; ori r3,r3,0xf6f6; mtlr r3; blr` proves the
    # architectural low-bit mask and the source word of the native transfer.
    wild = "3c6054f6 6063f6f6 7c6803a6 4e800020"
    expected = ("[JIT-GAP-TARGET] OBSERVED lane=native-bclr pc=1000400c "
                "op=4e800020 raw_lr=54f6f6f6 ctr=00000000 "
                "target=54f6f6f4 taken=1")
    status, output = run(wild, True)
    require("[JIT-GAP-TARGET] ARMED" in output and expected in output and
            output.count("[JIT-GAP-TARGET] OBSERVED") == 1,
            "native wild-target positive", status, output)
    print(f"NATIVE exit={status} " + next(line for line in output.splitlines() if expected in line))

    # The shared interpreted branch handler must name the same source and
    # pre-link LR. A JIT-only probe would miss bridge/forced-interpreter arms.
    status, output = run(wild, False)
    interpreted = expected.replace("lane=native-bclr", "lane=interpreter")
    require(interpreted in output and output.count("[JIT-GAP-TARGET] OBSERVED") == 1,
            "interpreter wild-target positive", status, output)
    print(f"INTERPRETER exit={status} " + next(line for line in output.splitlines() if interpreted in line))

    status, output = run("4e800020", True)
    require(status == 0 and "NS_TEST_JIT: native execution complete" in output and
            "[JIT-GAP-TARGET] ARMED" in output and
            "[JIT-GAP-TARGET] OBSERVED" not in output,
            "benign-return negative", status, output)
    print(f"BENIGN exit={status} observed=0 native_complete=1")

    # `lis r3,0x6800; mtlr r3; blr` crosses the upper boundary. Its eventual
    # fetch may fail; the decision must not be scored as an in-gap transfer.
    status, output = run("3c606800 7c6803a6 4e800020", True)
    require("[JIT-GAP-TARGET] ARMED" in output and
            "[JIT-GAP-TARGET] OBSERVED" not in output and
            "first compile in 64KB region 68000000 (pc=68000000)" in output,
            "arena-boundary negative", status, output)
    print(f"ARENA exit={status} observed=0 target=68000000")
    print("JIT-GAP-TARGET: PASS native+interpreter positive, benign+arena negatives")


if __name__ == "__main__":
    main()
