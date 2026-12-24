#!/usr/bin/env python3
"""Fail-closed cross-emulator comparator for WP4 program-exception witnesses.

Compares one native SheepShaver [WP4-PROGRAM-WITNESS] stream (#3289) against
one QEMU schema-3 [WP4-PROGRAM-ORACLE3] stream (#3307/#3310) for the same
program-exception cause (`illegal` or `privileged`), joining each side to its
own stopped-image WP4BEFOREv1 receipt.

This tool checks structural entry agreement only (cause, opcode, user-mode
MSR[PR]=1, architectural SRR1 cause bit, entry MSR clear mask, marker r7, and
resolved NanoKernel program-handler target PC, plus optional external modal
error-type agreement). It explicitly preserves all unmeasured boundaries:
physical 0x700 vector execution on native, QEMU target backing, prefix/handler
retirement, handler completion, return-MSR policy, guest health, QEMU guest VM
policy, and external same-run custody.
"""
from __future__ import annotations

import argparse
import importlib.util
import json
import pathlib
import re
from typing import Any

HERE = pathlib.Path(__file__).resolve().parents[1]
REPO_ROOT = HERE.parents[1]

_QEMU_SPEC = importlib.util.spec_from_file_location(
    "wp4_program_oracle3", HERE / "qemu_oracle/qemu-wp4-program3.py"
)
assert _QEMU_SPEC and _QEMU_SPEC.loader
_QEMU_ORACLE = importlib.util.module_from_spec(_QEMU_SPEC)
_QEMU_SPEC.loader.exec_module(_QEMU_ORACLE)

_RECEIPT_SPEC = importlib.util.spec_from_file_location(
    "wp4_program_receipt",
    REPO_ROOT / "tools" / "experimental" / "wp4-program-stimulus" / "receipt.py",
)
assert _RECEIPT_SPEC and _RECEIPT_SPEC.loader
_RECEIPT = importlib.util.module_from_spec(_RECEIPT_SPEC)
_RECEIPT_SPEC.loader.exec_module(_RECEIPT)

NATIVE_PREFIX = "[WP4-PROGRAM-WITNESS] "
NATIVE_EVENTS = (
    "armed",
    "cause",
    "entry",
    "handler-before",
    "handler-executed",
    "next-boundary",
    "end",
)
CAUSE_SRR1_BIT = {
    "illegal": 0x00080000,
    "privileged": 0x00040000,
}
CAUSE_OPCODE = {
    "illegal": 0x00000000,
    "privileged": 0x7CE000A6,
}
EXPECTED_MODAL_ERROR = {
    "illegal": 3,
    "privileged": 7,
}
EXC_SRR1_KEEP_MASK = 0x0200FFFF
EXC_ENTRY_CLEAR_MASK = 0x0000C031
HEX8 = re.compile(r"[0-9a-f]{8}\Z", re.ASCII)


class Refused(ValueError):
    """Raised when either stream, receipt, or cross-emulator invariant fails."""


def _need(cond: bool, reason: str) -> None:
    if not cond:
        raise Refused(reason)


def _hex32(row: dict[str, str], key: str) -> int:
    value = row.get(key)
    _need(isinstance(value, str) and HEX8.fullmatch(value) is not None, f"invalid native {key}")
    return int(value, 16)


def parse_native_witness(
    log: str,
    before_bytes: bytes,
    *,
    nonce: str,
    mode: str,
    build: str,
) -> dict[str, Any]:
    """Parse and validate a native [WP4-PROGRAM-WITNESS] log against its BEFORE receipt."""
    _need(mode in CAUSE_SRR1_BIT, "unsupported mode")
    rows: list[dict[str, str]] = []
    for raw_line in log.splitlines():
        if raw_line.startswith(NATIVE_PREFIX):
            body = raw_line[len(NATIVE_PREFIX):].strip()
            _need(bool(body), "empty native witness line")
            fields: dict[str, str] = {}
            for token in body.split():
                _need("=" in token, "malformed native witness token")
                key, val = token.split("=", 1)
                _need(bool(key) and key not in fields, f"duplicate or empty native key {key}")
                fields[key] = val
            rows.append(fields)
        elif "[WP4-PROGRAM-WITNESS]" in raw_line:
            raise Refused("malformed native witness prefix")

    _need(len(rows) == len(NATIVE_EVENTS), f"native witness row count {len(rows)} != {len(NATIVE_EVENTS)}")
    for expected_event, row in zip(NATIVE_EVENTS, rows):
        _need(row.get("attempt") == "1", "native witness attempt != 1")
        _need(row.get("nonce") == nonce, "native witness nonce mismatch")
        _need(row.get("cause") == mode, "native witness cause mismatch")
        _need(row.get("event") == expected_event, f"native witness event order expected {expected_event}")

    armed, cause, entry, h_before, h_exec, next_b, end = rows
    _need(armed.get("status") == "unmeasured" and armed.get("one_attempt") == "1", "native armed contract")
    _need(
        cause.get("status") == "partial"
        and cause.get("validated") == "1"
        and cause.get("actual_cause") == mode
        and cause.get("depth") == "1"
        and cause.get("prefix_retirement") == "unmeasured",
        "native cause contract",
    )
    try:
        before_parsed = _RECEIPT.match_ss_cause(before_bytes, nonce, mode, build, cause)
    except (ValueError, UnicodeError) as exc:
        raise Refused(f"native BEFORE join failed: {exc}") from exc

    cause_pc = _hex32(cause, "pc")
    cause_opcode = _hex32(cause, "opcode")
    cause_msr = _hex32(cause, "msr")
    cause_lr = _hex32(cause, "lr")
    cause_r1 = _hex32(cause, "r1")
    cause_r7 = _hex32(cause, "r7")
    _need((cause_msr & 0x4000) != 0, "native cause MSR[PR] not set")
    _need(cause_opcode == CAUSE_OPCODE[mode], "native cause opcode mismatch")
    _need(cause_r7 == 0x00006A17, "native cause r7 marker mismatch")

    obs_pc = _hex32(entry, "observed_pc")
    obs_msr = _hex32(entry, "observed_msr")
    obs_srr0 = _hex32(entry, "observed_srr0")
    obs_srr1 = _hex32(entry, "observed_srr1")
    obs_sprg1 = _hex32(entry, "observed_sprg1")
    obs_sprg2 = _hex32(entry, "observed_sprg2")
    exp_pc = _hex32(entry, "expected_pc")
    exp_msr = _hex32(entry, "expected_msr")
    exp_srr0 = _hex32(entry, "expected_srr0")
    exp_srr1 = _hex32(entry, "expected_srr1")
    _need(
        entry.get("status") == "partial" and entry.get("physical_700") == "unmeasured",
        "native entry contract",
    )
    _need(
        (obs_pc, obs_msr, obs_srr0, obs_srr1) == (exp_pc, exp_msr, exp_srr0, exp_srr1),
        "native entry observed/expected disagreement",
    )
    _need(obs_pc != 0 and (obs_pc & 3) == 0, "native entry target pc alignment")
    _need((obs_msr & EXC_ENTRY_CLEAR_MASK) == 0, "native entry MSR clear bits")
    _need(obs_srr0 == cause_pc, "native entry SRR0 != cause PC")
    expected_srr1 = (cause_msr & EXC_SRR1_KEEP_MASK) | CAUSE_SRR1_BIT[mode]
    _need(obs_srr1 == expected_srr1, "native entry SRR1 architectural mask mismatch")
    _need(obs_sprg1 == cause_r1 and obs_sprg2 == cause_lr, "native entry SPRG1/SPRG2 save mismatch")

    h_before_pc = _hex32(h_before, "pc")
    h_start_pc = _hex32(h_exec, "start_pc")
    h_ret_pc = _hex32(h_exec, "returned_pc")
    next_pc = _hex32(next_b, "pc")
    _need(h_before.get("status") == "partial" and h_before_pc == obs_pc, "native handler-before mismatch")
    _need(
        h_exec.get("status") == "partial" and h_start_pc == obs_pc and h_ret_pc != obs_pc,
        "native handler-executed interval mismatch",
    )
    _need(next_b.get("status") == "partial" and next_pc == h_ret_pc and next_pc != obs_pc, "native next-boundary mismatch")
    _need(
        end.get("status") == "interval-observed"
        and end.get("reason") == "distinct-next-boundary"
        and end.get("cause_observed") == "1"
        and end.get("entry_observed") == "1"
        and end.get("interval_observed") == "1"
        and end.get("handler_completion") == "unmeasured"
        and end.get("app_health") == "unmeasured",
        "native end contract",
    )

    return {
        "before": before_parsed,
        "cause_pc": cause_pc,
        "opcode": cause_opcode,
        "cause_msr": cause_msr,
        "entry_pc": obs_pc,
        "entry_msr": obs_msr,
        "srr0": obs_srr0,
        "srr1": obs_srr1,
        "next_boundary_pc": next_pc,
    }


def _parse_qemu_rows(log: str) -> dict[str, dict[str, Any]]:
    by_kind: dict[str, dict[str, Any]] = {}
    for line in log.splitlines():
        if line.startswith(_QEMU_ORACLE.PREFIX):
            row = json.loads(line[len(_QEMU_ORACLE.PREFIX):])
            kind = row.get("kind")
            if kind in (
                "stub-entry-pre",
                "physical-vector-pre",
                "vector-supplier-read",
                "vector-outside-pre",
                "outside-next-distinct-tb",
                "summary",
            ):
                by_kind[kind] = row
    return by_kind


def compare(
    *,
    mode: str,
    native_log: str,
    native_before: bytes,
    native_nonce: str,
    native_build: str,
    qemu_log: str,
    qemu_before: bytes,
    qemu_nonce: str,
    qemu_run: str,
    qemu_build: str,
    stop: str = "continued",
    native_modal_error: int | None = None,
    qemu_modal_error: int | None = None,
) -> dict[str, Any]:
    """Validate both sides independently and verify structural cross-emulator agreement."""
    _need(mode in CAUSE_SRR1_BIT, "unsupported mode")
    _need(stop in ("return", "outside", "continued"), "unsupported stop mode")

    native = parse_native_witness(
        native_log,
        native_before,
        nonce=native_nonce,
        mode=mode,
        build=native_build,
    )
    try:
        qemu_before_text = qemu_before.decode("ascii")
        qemu_check = _QEMU_ORACLE.check(
            qemu_log,
            qemu_before_text,
            nonce=qemu_nonce,
            mode=mode,
            run=qemu_run,
            build=qemu_build,
            stop=stop,
        )
    except (ValueError, UnicodeError) as exc:
        raise Refused(f"qemu schema-3 check refused: {exc}") from exc

    _need(qemu_check.get("structural_source_to_first_boundary") is True, "qemu missing first boundary")
    _need(qemu_check.get("structural_vector_outside_pre") is True, "qemu missing vector-outside-pre")
    if stop == "continued":
        _need(qemu_check.get("structural_outside_next_distinct_tb") is True, "qemu missing outside-next-distinct-tb")
    elif stop == "return":
        _need(qemu_check.get("structural_stub_returned") is True, "qemu missing stub-return")

    qrows = _parse_qemu_rows(qemu_log)
    q_stub = qrows["stub-entry-pre"]
    q_vec = qrows["physical-vector-pre"]
    q_sup = qrows["vector-supplier-read"]
    q_out = qrows["vector-outside-pre"]

    q_opcode = int(q_stub["word"], 16)
    q_cause_msr = int(q_stub["msr"], 16)
    q_vec_msr = int(q_vec["msr"], 16)
    q_srr1 = int(q_vec["srr1"], 16)
    q_target = int(q_sup["value"], 16)
    q_out_pc = int(q_out["callback_pc"], 16)
    q_out_msr = int(q_out["msr"], 16)

    # Cross-emulator structural invariants.
    _need(native["opcode"] == q_opcode == CAUSE_OPCODE[mode], "cross-emulator opcode mismatch")
    _need((q_cause_msr & 0x4000) != 0 and (native["cause_msr"] & 0x4000) != 0, "cross-emulator MSR[PR] mismatch")
    cause_bit = CAUSE_SRR1_BIT[mode]
    _need(
        (native["srr1"] & 0x000F0000) == cause_bit and (q_srr1 & 0x000F0000) == cause_bit,
        "cross-emulator SRR1 cause-bit mismatch",
    )
    _need(
        (native["entry_msr"] & EXC_ENTRY_CLEAR_MASK) == 0
        and (q_vec_msr & EXC_ENTRY_CLEAR_MASK) == 0
        and (q_out_msr & EXC_ENTRY_CLEAR_MASK) == 0,
        "cross-emulator handler entry MSR clear-mask mismatch",
    )
    _need(
        native["entry_pc"] == q_target == q_out_pc,
        f"cross-emulator handler target mismatch: native={native['entry_pc']:08x} qemu={q_target:08x}",
    )

    modal_status = "external-unmeasured"
    if native_modal_error is not None or qemu_modal_error is not None:
        _need(
            native_modal_error is not None and qemu_modal_error is not None,
            "partial modal error type supplied; supply both or neither",
        )
        expected_err = EXPECTED_MODAL_ERROR[mode]
        _need(
            native_modal_error == expected_err and qemu_modal_error == expected_err,
            f"modal error type mismatch: native={native_modal_error} qemu={qemu_modal_error} expected={expected_err}",
        )
        modal_status = f"matched-type-{expected_err}"

    return {
        "verdict": "STRUCTURAL-ENTRY-COMPARED-BACKING-UNMEASURED",
        "mode": mode,
        "stop": stop,
        "opcode": f"{native['opcode']:08x}",
        "srr1_cause_bit": f"{cause_bit:08x}",
        "resolved_handler_pc": f"{native['entry_pc']:08x}",
        "native_entry_msr": f"{native['entry_msr']:08x}",
        "qemu_outside_msr": f"{q_out_msr:08x}",
        "native_next_boundary_pc": f"{native['next_boundary_pc']:08x}",
        "qemu_continued_pc": (
            qrows["outside-next-distinct-tb"]["callback_pc"]
            if "outside-next-distinct-tb" in qrows
            else None
        ),
        "modal_error_comparison": modal_status,
        # Explicit preserved non-claims (never upgraded by this comparator).
        "physical_700": "unmeasured",
        "target_backing": qemu_check["target_backing"],
        "prefix_retirement": "unmeasured",
        "handler_completion": "unmeasured",
        "return_msr_policy": "unmeasured",
        "guest_health": "unmeasured",
        "qemu_guest_vm_policy": "unmeasured",
        "same_run_custody": "external-required",
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--mode", choices=("illegal", "privileged"), required=True)
    parser.add_argument("--native-log", type=pathlib.Path, required=True)
    parser.add_argument("--native-before", type=pathlib.Path, required=True)
    parser.add_argument("--native-nonce", required=True)
    parser.add_argument("--native-build", required=True)
    parser.add_argument("--qemu-log", type=pathlib.Path, required=True)
    parser.add_argument("--qemu-before", type=pathlib.Path, required=True)
    parser.add_argument("--qemu-nonce", required=True)
    parser.add_argument("--qemu-run", required=True)
    parser.add_argument("--qemu-build", required=True)
    parser.add_argument("--stop", choices=("return", "outside", "continued"), default="continued")
    parser.add_argument("--native-modal-error-type", type=int, default=None)
    parser.add_argument("--qemu-modal-error-type", type=int, default=None)
    args = parser.parse_args(argv)
    try:
        result = compare(
            mode=args.mode,
            native_log=args.native_log.read_text(encoding="utf-8", errors="replace"),
            native_before=args.native_before.read_bytes(),
            native_nonce=args.native_nonce,
            native_build=args.native_build,
            qemu_log=args.qemu_log.read_text(encoding="utf-8", errors="replace"),
            qemu_before=args.qemu_before.read_bytes(),
            qemu_nonce=args.qemu_nonce,
            qemu_run=args.qemu_run,
            qemu_build=args.qemu_build,
            stop=args.stop,
            native_modal_error=args.native_modal_error_type,
            qemu_modal_error=args.qemu_modal_error_type,
        )
    except (OSError, UnicodeError, ValueError, TypeError, KeyError, IndexError) as exc:
        print(json.dumps({"verdict": "REFUSED", "reason": str(exc)}, sort_keys=True))
        return 2
    print(json.dumps(result, sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
