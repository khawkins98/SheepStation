#!/usr/bin/env python3
"""Offline unit tests for #279 Section 2 OpenGL indexed and interleaved-pair checks.

Pure stdlib (+ host C99 compiler for `pair_interleaved_test.c`). Zero MCP or Guest
Agent imports. Exercises the exact shared validators used by `run_opengl_correctness_922.py`
and compiles `opengl_pair_probe.h` directly on the host.
"""
from __future__ import annotations

from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

SHEEPSHAVER = Path(__file__).resolve().parents[2]
TESTBENCH = SHEEPSHAVER / "tools" / "guest-testbench"
if str(TESTBENCH) not in sys.path:
    sys.path.insert(0, str(TESTBENCH))

import opengl_correctness_journal as ocj  # noqa: E402

HASH_A = "1111111111111111"
HASH_B = "2222222222222222"
HASH_C = "3333333333333333"
HASH_AB_COL = "4444444444444444"


def _make_indexed_journal(
    *,
    route: str,
    cva: bool,
    stale_da: int = 0,
    stale_db: int = 4800,
    discontig_line: str = "discontig-geom vtx_pg=1001-1002 col_pg=1005-1006 idx_pg=1009-100a cross=1,1,1 gap_pages=2",
    override_case: tuple[str, str] | None = None,
    override_lines: dict[str, str] | None = None,
) -> str:
    vendor = "SheepStation" if route == "hosted-gl" else "Apple"
    renderer = "SheepRazor SDL GPU" if route == "hosted-gl" else "Generic"
    exts = "GL_EXT_compiled_vertex_array" if cva else ("GL_ARB_multitexture" if route == "apple-gl" else "")
    lines = [
        "app-entry",
        "gl-load=pass",
        f"route_vendor={vendor}",
        f"route_renderer={renderer}",
        "route_version=1.1",
        f"route_extensions={exts}",
        f"route_class={route} route_cva_ext={1 if cva else 0}",
        f"case=imm_a path=immediate status=pass diff=0 max_d=0 bad_samples=0 err=0 tail=1 hash={HASH_A}",
        "samples=imm_a t0=ff0000 t1=00ff00 t2=0000ff t3=ffff00",
        f"case=imm_b path=immediate status=pass diff=0 max_d=0 bad_samples=0 err=0 tail=1 hash={HASH_B}",
        "samples=imm_b t0=00ffff t1=ff00ff t2=ff0000 t3=00ff00",
        f"case=imm_c path=immediate status=pass diff=0 max_d=0 bad_samples=0 err=0 tail=1 hash={HASH_C}",
        "samples=imm_c t0=ffff00 t1=0000ff t2=ff00ff t3=00ffff",
        f"case=imm_ab_col path=immediate status=pass diff=0 max_d=0 bad_samples=0 err=0 tail=1 hash={HASH_AB_COL}",
        "ref-distinct=pass ab=4800 ac=4800 bc=4800 a_abcol=6400",
        f"case=idx_u16_a path=indexed-u16 status=pass diff=0 max_d=0 bad_samples=0 err=0 tail=1 hash={HASH_A}",
        f"case=idx_u8_a path=indexed-u8 status=pass diff=0 max_d=0 bad_samples=0 err=0 tail=1 hash={HASH_A}",
        f"case=idx_u32_a path=indexed-u32 status=pass diff=0 max_d=0 bad_samples=0 err=0 tail=1 hash={HASH_A}",
        f"case=draw_arrays_a path=draw-arrays status=pass diff=0 max_d=0 bad_samples=0 err=0 tail=1 hash={HASH_A}",
        f"case=idx_varied_b path=indexed-u16 status=pass diff=0 max_d=0 bad_samples=0 err=0 tail=1 hash={HASH_B}",
        "negctrl_changed_vtx=pass diff_vs_a=4800",
        "negctrl_stale_array=pass diff_a_vs_b=4800",
        f"case=idx_varied_c path=indexed-u16 status=pass diff=0 max_d=0 bad_samples=0 err=0 tail=1 hash={HASH_C}",
        discontig_line,
        f"case=idx_discontig_b path=indexed-discontig status=pass diff=0 max_d=0 bad_samples=0 err=0 tail=1 hash={HASH_B}",
        f"case=idx_discontig_c path=indexed-discontig status=pass diff=0 max_d=0 bad_samples=0 err=0 tail=1 hash={HASH_C}",
        f"case=idx_strided_b path=indexed-strided status=pass diff=0 max_d=0 bad_samples=0 err=0 tail=1 hash={HASH_B}",
    ]
    if cva:
        lines.extend([
            "cva_bind=pass",
            f"case=idx_cva_locked_a path=indexed-cva-locked status=pass diff=0 max_d=0 bad_samples=0 err=0 tail=1 hash={HASH_A}",
            f"case=idx_cva_rebind_col path=indexed-cva-rebind-col status=pass diff=0 max_d=0 bad_samples=0 err=0 tail=1 hash={HASH_AB_COL}",
            f"cva_stale_locked path=indexed-cva-stale-locked status=pass diff_vs_a={stale_da} diff_vs_b={stale_db} err=0 tail=1",
            f"case=idx_cva_unlock_b path=indexed-cva-unlocked status=pass diff=0 max_d=0 bad_samples=0 err=0 tail=1 hash={HASH_B}",
            f"case=idx_cva_relock_b path=indexed-cva-relocked status=pass diff=0 max_d=0 bad_samples=0 err=0 tail=1 hash={HASH_B}",
            f"case=idx_cva_rebind_vtx_c path=indexed-cva-rebind-vtx status=pass diff=0 max_d=0 bad_samples=0 err=0 tail=1 hash={HASH_C}",
        ])
        swaps = 19
    else:
        lines.append("cva_cases=skipped_not_advertised")
        swaps = 13
    lines.extend([f"swaps={swaps}", "indexed-probe=pass", "app-exit"])
    if override_case is not None:
        prefix, repl = override_case
        lines = [repl if ln.startswith(prefix) else ln for ln in lines]
    if override_lines is not None:
        lines = [override_lines.get(ln.split("=", 1)[0], ln) for ln in lines]
    return "\n".join(lines) + "\n"


def _make_pair_interleaved_journal() -> str:
    lines = [
        "app-entry",
        "entry-word=5058fcf8",
        "getmemfragment=0",
        "findsymbol=0",
        "guest-query=2048",
        "triangle-metadata=pass agl=1.1 gpu=1 memory=33554432 depth=16 stencil=0 strings=1 lights=8",
        *ocj.PAIR_UNINTERRUPTED_LINES,
    ]
    for step, label, exp_l, exp_r in ocj.PAIR_INTERLEAVED_STEPS:
        lines.append(f"pair-interleaved step={step} label={label} port=0 rgb={exp_l} ok=1")
        lines.append(f"pair-interleaved step={step} label={label} port=1 rgb={exp_r} ok=1")
    lines.append("pair-interleaved-summary ok=1 failed_step=-1 final_agreed=1")
    for step, label, port, rgb, matched in ocj.PAIR_DELAYED_LINES:
        lines.append(f"pair-delayed step={step} label={label} port={port} rgb={rgb} ok={matched}")
    lines.extend([
        "pair-delayed-negctrl=pass ok=0 failed_step=1 final_agreed=1",
        "triangle=pass",
        "closeconnection=0",
        "app-exit",
    ])
    return "\n".join(lines) + "\n"


class OpenGLCorrectnessTests(unittest.TestCase):
    def test_host_c_pair_interleaved_state_machine(self) -> None:
        source = TESTBENCH / "pair_interleaved_test.c"
        with tempfile.TemporaryDirectory() as work:
            exe = Path(work) / "pair_interleaved_test"
            subprocess.run(
                ["cc", "-std=c99", "-Wall", "-Wextra", "-Werror",
                 f"-I{TESTBENCH}", str(source), "-o", str(exe)],
                check=True,
                timeout=30,
            )
            out = subprocess.run([str(exe)], check=True, text=True, capture_output=True, timeout=10)
            self.assertIn("PAIR-INTERLEAVED-UNIT PASS", out.stdout)
            self.assertIn("negctrl=step1-fail-final-agreed", out.stdout)

    def test_indexed_journal_valid_routes(self) -> None:
        apple = ocj.validate_indexed_journal(
            _make_indexed_journal(route="apple-gl", cva=False),
            expect_route="apple-gl",
            expect_cva=False,
        )
        hosted_on = ocj.validate_indexed_journal(
            _make_indexed_journal(route="hosted-gl", cva=True),
            expect_route="hosted-gl",
            expect_cva=True,
        )
        hosted_off = ocj.validate_indexed_journal(
            _make_indexed_journal(route="hosted-gl", cva=False),
            expect_route="hosted-gl",
            expect_cva=False,
        )
        ocj.compare_route_results({"apple": apple, "hosted_on": hosted_on, "hosted_off": hosted_off})

    def test_indexed_journal_rejects_route_and_cva_mismatch(self) -> None:
        with self.assertRaises(RuntimeError):
            ocj.validate_indexed_journal(
                _make_indexed_journal(route="apple-gl", cva=False),
                expect_route="hosted-gl",
                expect_cva=False,
            )
        with self.assertRaises(RuntimeError):
            ocj.validate_indexed_journal(
                _make_indexed_journal(route="hosted-gl", cva=False),
                expect_route="hosted-gl",
                expect_cva=True,
            )

    def test_indexed_journal_rejects_stale_and_changed_negctrl_failures(self) -> None:
        with self.assertRaises(RuntimeError):
            ocj.validate_indexed_journal(
                _make_indexed_journal(
                    route="hosted-gl",
                    cva=True,
                    override_lines={"negctrl_changed_vtx": "negctrl_changed_vtx=pass diff_vs_a=0"},
                ),
                expect_route="hosted-gl",
                expect_cva=True,
            )
        with self.assertRaises(RuntimeError):
            ocj.validate_indexed_journal(
                _make_indexed_journal(
                    route="hosted-gl",
                    cva=True,
                    override_lines={"negctrl_stale_array": "negctrl_stale_array=pass diff_a_vs_b=0"},
                ),
                expect_route="hosted-gl",
                expect_cva=True,
            )

    def test_indexed_journal_rejects_discontig_overlap_or_no_cross(self) -> None:
        for bad in (
            "discontig-geom vtx_pg=1001-1001 col_pg=1005-1006 idx_pg=1009-100a cross=0,1,1 gap_pages=2",
            "discontig-geom vtx_pg=1001-1002 col_pg=1002-1003 idx_pg=1009-100a cross=1,1,1 gap_pages=2",
            "discontig-geom vtx_pg=1001-1002 col_pg=1005-1006 idx_pg=1009-100a cross=1,1,1 gap_pages=0",
        ):
            with self.subTest(bad=bad), self.assertRaises(RuntimeError):
                ocj.validate_indexed_journal(
                    _make_indexed_journal(route="hosted-gl", cva=True, discontig_line=bad),
                    expect_route="hosted-gl",
                    expect_cva=True,
                )

    def test_indexed_journal_rejects_cva_cache_miss_on_hosted_gl(self) -> None:
        # If Hosted GL CVA=1 somehow returned Set B while locked, stale-locked proof must fail.
        with self.assertRaises(RuntimeError):
            ocj.validate_indexed_journal(
                _make_indexed_journal(route="hosted-gl", cva=True, stale_da=4800, stale_db=0),
                expect_route="hosted-gl",
                expect_cva=True,
            )

    def test_indexed_journal_rejects_pixel_drift_and_wrong_path(self) -> None:
        with self.assertRaises(RuntimeError):
            ocj.validate_indexed_journal(
                _make_indexed_journal(
                    route="hosted-gl",
                    cva=True,
                    override_case=(
                        "case=idx_u16_a ",
                        f"case=idx_u16_a path=immediate status=pass diff=0 max_d=0 bad_samples=0 err=0 tail=1 hash={HASH_A}",
                    ),
                ),
                expect_route="hosted-gl",
                expect_cva=True,
            )
        with self.assertRaises(RuntimeError):
            ocj.validate_indexed_journal(
                _make_indexed_journal(
                    route="hosted-gl",
                    cva=True,
                    override_case=(
                        "case=idx_discontig_b ",
                        f"case=idx_discontig_b path=indexed-discontig status=pass diff=0 max_d=0 bad_samples=0 err=0 tail=1 hash={HASH_A}",
                    ),
                ),
                expect_route="hosted-gl",
                expect_cva=True,
            )

    def test_compare_route_results_catches_cross_route_mismatch(self) -> None:
        apple = ocj.validate_indexed_journal(
            _make_indexed_journal(route="apple-gl", cva=False),
            expect_route="apple-gl",
            expect_cva=False,
        )
        hosted = ocj.validate_indexed_journal(
            _make_indexed_journal(route="hosted-gl", cva=True),
            expect_route="hosted-gl",
            expect_cva=True,
        )
        hosted["hashes"] = {**hosted["hashes"], "imm_b": "deadbeefdeadbeef"}
        with self.assertRaises(RuntimeError):
            ocj.compare_route_results({"apple": apple, "hosted": hosted})

    def test_pair_interleaved_journal_valid_and_mutants(self) -> None:
        valid = _make_pair_interleaved_journal()
        parsed = ocj.validate_pair_interleaved_journal(valid)
        self.assertEqual(parsed["interleaved_steps"], ["A0/B0", "A1/B0", "A1/B1", "A1/B2", "A2/B2"])
        self.assertEqual(parsed["delayed_negctrl_failed_step"], 1)
        self.assertTrue(parsed["delayed_negctrl_final_agreed"])

        # Mutant 1: swap order changed so right checked before left at A1/B0.
        swapped = valid.replace(
            "pair-interleaved step=1 label=A1/B0 port=0 rgb=0000,0000,ffff ok=1\n"
            "pair-interleaved step=1 label=A1/B0 port=1 rgb=0000,ffff,0000 ok=1",
            "pair-interleaved step=1 label=A1/B0 port=1 rgb=0000,ffff,0000 ok=1\n"
            "pair-interleaved step=1 label=A1/B0 port=0 rgb=0000,0000,ffff ok=1",
        )
        with self.assertRaises(RuntimeError):
            ocj.validate_pair_interleaved_journal(swapped)

        # Mutant 2: delayed negative control claims pass without failing step 1.
        bad_neg = valid.replace(
            "pair-delayed-negctrl=pass ok=0 failed_step=1 final_agreed=1",
            "pair-delayed-negctrl=pass ok=1 failed_step=-1 final_agreed=1",
        )
        with self.assertRaises(RuntimeError):
            ocj.validate_pair_interleaved_journal(bad_neg)

        # Mutant 3: uninterrupted pair test dropped.
        no_uninterrupted = "\n".join(
            ln for ln in valid.splitlines() if not ln.startswith("pair frame=")
        ) + "\n"
        with self.assertRaises(RuntimeError):
            ocj.validate_pair_interleaved_journal(no_uninterrupted)


if __name__ == "__main__":
    unittest.main()
