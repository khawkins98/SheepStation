#!/usr/bin/env python3
"""Track B3: NS_JIT_REV_CANCEL verification, XLATE slow-exit parity, mutant,
rollback, and ri_instructions microbenchmark runner (asset-free, no boot)."""

import argparse
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path


def run_case(binary: Path, home: Path, prefs: Path, extra_env: dict[str, str], label: str) -> str:
    env = {k: v for k, v in os.environ.items() if not k.startswith("NS_")}
    env.update(
        HOME=str(home),
        NS_USE_JIT="0",
        NS_TEST_HEX="60000000",
        NS_TEST_DUMP="1",
        NS_TEST_JIT="1",
    )
    env.update(extra_env)
    proc = subprocess.run(
        [str(binary), "--config", str(prefs)],
        env=env,
        capture_output=True,
        text=True,
        timeout=60,
    )
    combined = proc.stdout + "\n" + proc.stderr
    if proc.returncode != 0:
        raise AssertionError(f"{label}: exited {proc.returncode}\n{combined}")
    return combined


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument(
        "--binary",
        type=Path,
        default=Path(__file__).resolve().parent.parent / "src" / "Unix" / "SheepShaver",
    )
    ap.add_argument("--bench-iters", type=int, default=2000000)
    args = ap.parse_args()
    binary = args.binary.resolve()
    if not binary.is_file():
        print(f"ERROR: missing binary {binary}", file=sys.stderr)
        return 2

    with tempfile.TemporaryDirectory(prefix="rev-cancel-") as tmp:
        td = Path(tmp)
        home = td / "home"
        home.mkdir()
        prefs = td / "prefs"
        prefs.write_text(
            "nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n"
        )

        # 1. Default ON (NS_JIT_REV_CANCEL unset) + direct-dest=1
        out_default = run_case(
            binary, home, prefs,
            {"NS_TEST_JIT_REV_CANCEL": "1"},
            "default-on",
        )
        assert "[JIT-REV-CANCEL-SELFTEST] PASS" in out_default, out_default
        assert "[JIT-REV-CANCEL] summary rev_cancel=1" in out_default, out_default
        assert "case=complete_byte_split PASS (r5=12345678 " in out_default, out_default
        assert "case=ea_wrap_rev_est_12b_boundary PASS (deltas=6)" in out_default, out_default
        assert "[JIT-REV-CANCEL] case=rev-cancel-split PASS" in out_default, out_default
        assert "fail=0" in out_default, out_default
        print("PASS: default-on fixture (all functional, codegen, MMIO, XLATE slow-exit cases)")

        # 2. Default ON with NS_JIT_LOAD_DIRECT_DEST=0 (fallback path parity)
        out_no_dd = run_case(
            binary, home, prefs,
            {"NS_TEST_JIT_REV_CANCEL": "1", "NS_JIT_LOAD_DIRECT_DEST": "0"},
            "load-direct-dest-0",
        )
        assert "[JIT-REV-CANCEL-SELFTEST] PASS" in out_no_dd, out_no_dd
        assert "[JIT-REV-CANCEL] summary rev_cancel=1" in out_no_dd, out_no_dd
        print("PASS: NS_JIT_LOAD_DIRECT_DEST=0 fallback parity")

        # 3. Rollback toggle: NS_JIT_REV_CANCEL=0
        out_off = run_case(
            binary, home, prefs,
            {"NS_TEST_JIT_REV_CANCEL": "1", "NS_JIT_REV_CANCEL": "0"},
            "rollback-off",
        )
        assert "[JIT-REV-CANCEL-SELFTEST] PASS" in out_off, out_off
        assert "[JIT-REV-CANCEL] summary rev_cancel=0" in out_off, out_off
        print("PASS: NS_JIT_REV_CANCEL=0 rollback toggle")

        # 3b. NS_JIT_XLATE_COLD_FLUSH=0 parity (rev_cancel declines under XLATE when cold flush off)
        out_no_cf = run_case(
            binary, home, prefs,
            {"NS_TEST_JIT_REV_CANCEL": "1", "NS_JIT_XLATE_COLD_FLUSH": "0"},
            "xlate-cold-flush-0",
        )
        assert "[JIT-REV-CANCEL-SELFTEST] PASS" in out_no_cf, out_no_cf
        assert "[JIT-REV-CANCEL] summary rev_cancel=1" in out_no_cf, out_no_cf
        print("PASS: NS_JIT_XLATE_COLD_FLUSH=0 parity (no raw rT corruption)")

        # 4. Required-RED mutant: drop_slow_rev MUST fail slow-exit parity cases
        out_mut = run_case(
            binary, home, prefs,
            {"NS_TEST_JIT_REV_CANCEL": "1", "NS_TEST_JIT_REV_CANCEL_MUTANT": "drop_slow_rev"},
            "mutant-drop-slow-rev",
        )
        assert "[JIT-REV-CANCEL-SELFTEST] FAIL" in out_mut, out_mut
        fail_lines = [l for l in out_mut.splitlines() if "xl_slow_exit_" in l and "FAIL" in l]
        assert len(fail_lines) == 9, f"expected all 9 active slow-exit cases to turn RED, got {len(fail_lines)}: {fail_lines}"
        print(f"PASS: mutant drop_slow_rev turned RED ({len(fail_lines)}/9 active xl_slow_exit cases failed as required)")

        # 5. Scalar copy-loop ri_instructions microbenchmark: =1 vs =0
        bench_re = re.compile(
            r"\[JIT-REV-CANCEL-BENCH\] rev_cancel=(\d+) iters=(\d+) pairs=(\d+) "
            r"elapsed_us=(\d+) retired_insns=(\d+) ri_valid=(\d+) code_bytes=(\d+) revs=(\d+)"
        )
        out_b1 = run_case(
            binary, home, prefs,
            {"NS_TEST_JIT_REV_CANCEL": f"bench:{args.bench_iters}", "NS_JIT_REV_CANCEL": "1"},
            "bench-on",
        )
        out_b0 = run_case(
            binary, home, prefs,
            {"NS_TEST_JIT_REV_CANCEL": f"bench:{args.bench_iters}", "NS_JIT_REV_CANCEL": "0"},
            "bench-off",
        )
        m1 = bench_re.search(out_b1)
        m0 = bench_re.search(out_b0)
        assert m1 and m0, f"missing bench output:\nON:\n{out_b1}\nOFF:\n{out_b0}"
        b1 = {
            "rev_cancel": int(m1.group(1)),
            "iters": int(m1.group(2)),
            "pairs": int(m1.group(3)),
            "elapsed_us": int(m1.group(4)),
            "retired_insns": int(m1.group(5)),
            "ri_valid": int(m1.group(6)),
            "code_bytes": int(m1.group(7)),
            "revs": int(m1.group(8)),
        }
        b0 = {
            "rev_cancel": int(m0.group(1)),
            "iters": int(m0.group(2)),
            "pairs": int(m0.group(3)),
            "elapsed_us": int(m0.group(4)),
            "retired_insns": int(m0.group(5)),
            "ri_valid": int(m0.group(6)),
            "code_bytes": int(m0.group(7)),
            "revs": int(m0.group(8)),
        }
        assert b1["pairs"] == 16 and b1["revs"] == 0, b1
        assert b0["pairs"] == 0 and b0["revs"] == 32, b0
        assert b1["code_bytes"] < b0["code_bytes"], (b1, b0)
        print(
            f"BENCH ON : rev_cancel={b1['rev_cancel']} pairs={b1['pairs']} revs={b1['revs']} "
            f"code_bytes={b1['code_bytes']} elapsed_us={b1['elapsed_us']} "
            f"retired_insns={b1['retired_insns']} ri_valid={b1['ri_valid']}"
        )
        print(
            f"BENCH OFF: rev_cancel={b0['rev_cancel']} pairs={b0['pairs']} revs={b0['revs']} "
            f"code_bytes={b0['code_bytes']} elapsed_us={b0['elapsed_us']} "
            f"retired_insns={b0['retired_insns']} ri_valid={b0['ri_valid']}"
        )
        if b1["ri_valid"] and b0["ri_valid"] and b0["retired_insns"] > 0:
            saved = b0["retired_insns"] - b1["retired_insns"]
            pct = 100.0 * saved / b0["retired_insns"]
            per_iter = saved / args.bench_iters
            print(
                f"BENCH DELTA: saved_ri={saved:,} ({pct:.2f}%), saved_insns_per_iter={per_iter:.2f} "
                f"(expected ~32 REVs saved per 16-word iter)"
            )
            assert saved > args.bench_iters * 20, f"expected >=20 insns saved per iter, got {per_iter:.2f}"

    return 0


if __name__ == "__main__":
    sys.exit(main())
