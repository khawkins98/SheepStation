#!/usr/bin/env python3
"""Unit and negative-control tests for wp4_program_compare.py (#3256)."""
from __future__ import annotations

import json
import pathlib
import subprocess
import sys
import tempfile
import unittest

HERE = pathlib.Path(__file__).resolve().parents[1]
for _sub in (HERE / "qemu_oracle", HERE / "diagnostics"):
    if str(_sub) not in sys.path:
        sys.path.insert(0, str(_sub))

import wp4_program_compare as comparator  # noqa: E402

NONCE = "123456789abcdef0"
RUN = "11112222333344445555666677778888"
BUILD = "1864f5504007e2ba"
FIXTURE_DIR = HERE / "test-data" / "wp4-program3"


def make_before(mode: str, *, nonce: str = NONCE, entry: int = 0x00100000) -> bytes:
    word = "00000000" if mode == "illegal" else "7ce000a6"
    pc = entry + 12
    return (
        f"WP4BEFOREv1 nonce={nonce} mode={mode} build={BUILD} "
        f"descriptor=00400000 toc=00500000 entry={entry:08x} pc={pc:08x} "
        f"word={word} hi={nonce[:8]} lo={nonce[8:]} "
        f"words=7c651b78,7c862378,38e06a17,{word},7ce33b78,4e800020\r"
    ).encode("ascii")


def make_native_log(
    mode: str,
    *,
    nonce: str = NONCE,
    pc: int = 0x0010000C,
    msr: int = 0x0000D032,
    entry_pc: int = 0x00F1DC58,
    next_pc: int = 0x00F1DC5C,
    srr1: int | None = None,
    opcode: str | None = None,
    end_status: str = "interval-observed",
) -> str:
    word = opcode if opcode is not None else ("00000000" if mode == "illegal" else "7ce000a6")
    bit = 0x00080000 if mode == "illegal" else 0x00040000
    srr1_val = ((msr & 0x0200FFFF) | bit) if srr1 is None else srr1
    return "\n".join(
        [
            "unrelated startup line",
            f"[WP4-PROGRAM-WITNESS] attempt=1 nonce={nonce} cause={mode} event=armed status=unmeasured one_attempt=1 before_identity=external nonce_freshness=external",
            f"[WP4-PROGRAM-WITNESS] attempt=1 nonce={nonce} cause={mode} event=cause status=partial validated=1 actual_cause={mode} pc={pc:08x} opcode={word} msr={msr:08x} lr=00300000 r1=00200000 r5={nonce[:8]} r6={nonce[8:]} r7=00006a17 owner=7a7b6b4010 scope=100 depth=1 prefix_retirement=unmeasured",
            f"[WP4-PROGRAM-WITNESS] attempt=1 nonce={nonce} cause={mode} event=entry status=partial observed_pc={entry_pc:08x} observed_msr=00001000 observed_srr0={pc:08x} observed_srr1={srr1_val:08x} observed_sprg1=00200000 observed_sprg2=00300000 expected_pc={entry_pc:08x} expected_msr=00001000 expected_srr0={pc:08x} expected_srr1={srr1_val:08x} physical_700=unmeasured",
            f"[WP4-PROGRAM-WITNESS] attempt=1 nonce={nonce} cause={mode} event=handler-before status=partial pc={entry_pc:08x} opcode=unmeasured lane=native-C execution=not-yet-observed",
            f"[WP4-PROGRAM-WITNESS] attempt=1 nonce={nonce} cause={mode} event=handler-executed status=partial kind=native-C-interval-returned start_pc={entry_pc:08x} opcode=unmeasured returned_pc={next_pc:08x} retirement=unmeasured chain_interiors=unmeasured",
            f"[WP4-PROGRAM-WITNESS] attempt=1 nonce={nonce} cause={mode} event=next-boundary status=partial pc={next_pc:08x} lane=native-C",
            f"[WP4-PROGRAM-WITNESS] attempt=1 nonce={nonce} cause={mode} event=end status={end_status} reason=distinct-next-boundary cause_observed=1 entry_observed=1 interval_observed=1 external_before=required prefix_retirement=unmeasured handler_completion=unmeasured app_after=external app_health=unmeasured",
        ]
    ) + "\n"


class TestWp4ProgramCompare(unittest.TestCase):
    def test_synthetic_illegal_return_mode_and_non_claims(self) -> None:
        qemu_log = (FIXTURE_DIR / "synthetic-illegal.jsonl").read_text(encoding="utf-8")
        result = comparator.compare(
            mode="illegal",
            native_log=make_native_log("illegal", nonce="fedcba9876543210"),
            native_before=make_before("illegal", nonce="fedcba9876543210"),
            native_nonce="fedcba9876543210",
            native_build=BUILD,
            qemu_log=qemu_log,
            qemu_before=make_before("illegal"),
            qemu_nonce=NONCE,
            qemu_run=RUN,
            qemu_build=BUILD,
            stop="return",
            native_modal_error=3,
            qemu_modal_error=3,
        )
        self.assertEqual(result["verdict"], "STRUCTURAL-ENTRY-COMPARED-BACKING-UNMEASURED")
        self.assertEqual(result["mode"], "illegal")
        self.assertEqual(result["opcode"], "00000000")
        self.assertEqual(result["srr1_cause_bit"], "00080000")
        self.assertEqual(result["resolved_handler_pc"], "00f1dc58")
        self.assertEqual(result["modal_error_comparison"], "matched-type-3")
        for key in (
            "physical_700",
            "target_backing",
            "prefix_retirement",
            "handler_completion",
            "return_msr_policy",
            "guest_health",
            "qemu_guest_vm_policy",
        ):
            self.assertEqual(result[key], "unmeasured", key)
        self.assertEqual(result["same_run_custody"], "external-required")

    def test_synthetic_privileged_continued_mode(self) -> None:
        qemu_log = (FIXTURE_DIR / "synthetic-privileged.jsonl").read_text(encoding="utf-8")
        result = comparator.compare(
            mode="privileged",
            native_log=make_native_log("privileged"),
            native_before=make_before("privileged"),
            native_nonce=NONCE,
            native_build=BUILD,
            qemu_log=qemu_log,
            qemu_before=make_before("privileged"),
            qemu_nonce=NONCE,
            qemu_run=RUN,
            qemu_build=BUILD,
            stop="continued",
            native_modal_error=7,
            qemu_modal_error=7,
        )
        self.assertEqual(result["verdict"], "STRUCTURAL-ENTRY-COMPARED-BACKING-UNMEASURED")
        self.assertEqual(result["mode"], "privileged")
        self.assertEqual(result["opcode"], "7ce000a6")
        self.assertEqual(result["srr1_cause_bit"], "00040000")
        self.assertEqual(result["resolved_handler_pc"], "00f1dc58")
        self.assertEqual(result["qemu_continued_pc"], "00f1dc5c")
        self.assertEqual(result["modal_error_comparison"], "matched-type-7")

    def test_omitted_modal_stays_external_unmeasured(self) -> None:
        qemu_log = (FIXTURE_DIR / "synthetic-privileged.jsonl").read_text(encoding="utf-8")
        result = comparator.compare(
            mode="privileged",
            native_log=make_native_log("privileged"),
            native_before=make_before("privileged"),
            native_nonce=NONCE,
            native_build=BUILD,
            qemu_log=qemu_log,
            qemu_before=make_before("privileged"),
            qemu_nonce=NONCE,
            qemu_run=RUN,
            qemu_build=BUILD,
            stop="continued",
        )
        self.assertEqual(result["modal_error_comparison"], "external-unmeasured")

    def test_negative_controls_refuse(self) -> None:
        priv_qemu = (FIXTURE_DIR / "synthetic-privileged.jsonl").read_text(encoding="utf-8")
        ill_qemu = (FIXTURE_DIR / "synthetic-illegal.jsonl").read_text(encoding="utf-8")

        cases = [
            (
                "cross-cause-native-privileged-vs-qemu-illegal",
                dict(
                    mode="illegal",
                    native_log=make_native_log("privileged"),
                    native_before=make_before("privileged"),
                    qemu_log=ill_qemu,
                    qemu_before=make_before("illegal"),
                    stop="return",
                ),
            ),
            (
                "mismatched-resolved-handler-target",
                dict(
                    mode="privileged",
                    native_log=make_native_log("privileged", entry_pc=0x00F14700, next_pc=0x00F13D44),
                    native_before=make_before("privileged"),
                    qemu_log=priv_qemu,
                    qemu_before=make_before("privileged"),
                    stop="continued",
                ),
            ),
            (
                "native-msr-pr-clear",
                dict(
                    mode="illegal",
                    native_log=make_native_log("illegal", msr=0x00009032),
                    native_before=make_before("illegal"),
                    qemu_log=ill_qemu,
                    qemu_before=make_before("illegal"),
                    stop="return",
                ),
            ),
            (
                "native-wrong-srr1-cause-bit",
                dict(
                    mode="privileged",
                    native_log=make_native_log("privileged", srr1=0x0008D032),
                    native_before=make_before("privileged"),
                    qemu_log=priv_qemu,
                    qemu_before=make_before("privileged"),
                    stop="continued",
                ),
            ),
            (
                "native-refused-end-status",
                dict(
                    mode="privileged",
                    native_log=make_native_log("privileged", end_status="refused"),
                    native_before=make_before("privileged"),
                    qemu_log=priv_qemu,
                    qemu_before=make_before("privileged"),
                    stop="continued",
                ),
            ),
            (
                "native-missing-event",
                dict(
                    mode="privileged",
                    native_log="\n".join(make_native_log("privileged").splitlines()[:-1]) + "\n",
                    native_before=make_before("privileged"),
                    qemu_log=priv_qemu,
                    qemu_before=make_before("privileged"),
                    stop="continued",
                ),
            ),
            (
                "native-malformed-prefix",
                dict(
                    mode="privileged",
                    native_log=make_native_log("privileged") + "noise [WP4-PROGRAM-WITNESS] forged\n",
                    native_before=make_before("privileged"),
                    qemu_log=priv_qemu,
                    qemu_before=make_before("privileged"),
                    stop="continued",
                ),
            ),
            (
                "corrupt-native-before",
                dict(
                    mode="privileged",
                    native_log=make_native_log("privileged"),
                    native_before=b"corrupt\r",
                    qemu_log=priv_qemu,
                    qemu_before=make_before("privileged"),
                    stop="continued",
                ),
            ),
            (
                "mismatched-modal-error-type",
                dict(
                    mode="privileged",
                    native_log=make_native_log("privileged"),
                    native_before=make_before("privileged"),
                    qemu_log=priv_qemu,
                    qemu_before=make_before("privileged"),
                    stop="continued",
                    native_modal_error=7,
                    qemu_modal_error=3,
                ),
            ),
            (
                "partial-modal-error-type",
                dict(
                    mode="privileged",
                    native_log=make_native_log("privileged"),
                    native_before=make_before("privileged"),
                    qemu_log=priv_qemu,
                    qemu_before=make_before("privileged"),
                    stop="continued",
                    native_modal_error=7,
                ),
            ),
            (
                "wrong-stop-mode",
                dict(
                    mode="privileged",
                    native_log=make_native_log("privileged"),
                    native_before=make_before("privileged"),
                    qemu_log=priv_qemu,
                    qemu_before=make_before("privileged"),
                    stop="return",
                ),
            ),
        ]
        for label, kwargs in cases:
            with self.subTest(case=label), self.assertRaises(comparator.Refused):
                comparator.compare(
                    native_nonce=NONCE,
                    native_build=BUILD,
                    qemu_nonce=NONCE,
                    qemu_run=RUN,
                    qemu_build=BUILD,
                    **kwargs,
                )

    def test_cli_pass_and_refuse_exit_codes(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            n_log = root / "native.log"
            n_before = root / "native.before"
            q_before = root / "qemu.before"
            n_log.write_text(make_native_log("privileged"), encoding="utf-8")
            n_before.write_bytes(make_before("privileged"))
            q_before.write_bytes(make_before("privileged"))
            q_log = FIXTURE_DIR / "synthetic-privileged.jsonl"

            base_cmd = [
                sys.executable,
                str(HERE / "diagnostics/wp4_program_compare.py"),
                "--mode", "privileged",
                "--native-log", str(n_log),
                "--native-before", str(n_before),
                "--native-nonce", NONCE,
                "--native-build", BUILD,
                "--qemu-log", str(q_log),
                "--qemu-before", str(q_before),
                "--qemu-nonce", NONCE,
                "--qemu-run", RUN,
                "--qemu-build", BUILD,
                "--stop", "continued",
            ]
            ok = subprocess.run(base_cmd, capture_output=True, text=True, timeout=120)
            self.assertEqual(ok.returncode, 0, ok.stdout + ok.stderr)
            payload = json.loads(ok.stdout)
            self.assertEqual(payload["verdict"], "STRUCTURAL-ENTRY-COMPARED-BACKING-UNMEASURED")
            self.assertEqual(payload["target_backing"], "unmeasured")

            bad = subprocess.run(
                base_cmd + ["--native-modal-error-type", "3", "--qemu-modal-error-type", "3"],
                capture_output=True,
                text=True, timeout=120,
            )
            self.assertEqual(bad.returncode, 2)
            self.assertEqual(json.loads(bad.stdout)["verdict"], "REFUSED")


if __name__ == "__main__":
    unittest.main()
