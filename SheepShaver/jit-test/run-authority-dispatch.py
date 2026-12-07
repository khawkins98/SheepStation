#!/usr/bin/env python3
"""Exercise #1546 execution authority through real powerpc_cpu::execute calls."""

import os
from pathlib import Path
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[1]
BINARY = ROOT / "src/Unix/SheepShaver"
STEP = "38a50001 18000001"  # addi r5,r5,1; POWERPC_EXEC_RETURN
PRESERVE = "38a50001 7cc63a15 39080001 fc61102a fc83102a 10611000 18000001"


def parse_record(path):
    lines = path.read_text().splitlines()
    if len(lines) != 1 or not lines[0].startswith("INSTRUCTION-MMU-RAW v=1 "):
        raise AssertionError("missing_or_nonunique_sidecar")
    record = {}
    for field in lines[0].split()[1:]:
        if field.count("=") != 1:
            raise AssertionError("malformed_sidecar_field")
        key, value = field.split("=", 1)
        if not key or not value or key in record:
            raise AssertionError("duplicate_or_empty_sidecar_field")
        record[key] = value
    return record


def number(row, key):
    try:
        return int(row[key], 16 if key.endswith("_pc") else 10)
    except (KeyError, ValueError) as exc:
        raise AssertionError("invalid_" + key) from exc


def parse_regdump(log):
    lines = [line for line in log.splitlines() if line.startswith("REGDUMP:")]
    if len(lines) != 1:
        raise AssertionError("regdump_cardinality")
    fields = {}
    for field in lines[0].split()[1:]:
        key, value = field.split("=", 1)
        if key in fields:
            raise AssertionError("duplicate_regdump_field")
        fields[key] = value.lower()
    return fields


def run_case(root, mode, cache, byte_pair=False, preserve_state=False):
    suffix = "-byte-pair" if byte_pair else "-preserve" if preserve_state else ""
    name = f"{mode}-cache{cache}" + suffix
    case = root / name
    case.mkdir()
    prefs = case / "prefs"
    prefs.write_text(
        "machine newworld\nnogui true\nnosound true\nnocdrom true\n"
        "noclipconversion true\nramsize 16777216\n"
    )
    env = {key: value for key, value in os.environ.items()
           if not key.startswith("NS_")}
    env.update({
        "SDL_VIDEODRIVER": "dummy",
        "NS_TEST_HEX": PRESERVE if preserve_state else STEP,
        "NS_TEST_INSTRUCTION_MMU": "authority-dispatch",
        "NS_TEST_INSTRUCTION_MMU_OUT": str(case / "sidecar"),
        "NS_GUEST_INSTRUCTION_MMU": "1",
        "NS_GUEST_INSTRUCTION_A64": "1",
        "NS_GUEST_INSTRUCTION_A64_TRACE": "1",
        "NS_TEST_DUMP": "1",
        "NS_TEST_JIT": "1",
        "NS_USE_JIT": "1",
        "NS_JIT_DEBUG_PC": "10012120",
        "NS_IJIT_CACHE": str(cache),
        "NS_MACHINE": "newworld",
    })
    if mode == "on":
        env["NS_CHRP_ACCESS_LEDGER"] = "1"
    elif mode == "off":
        env["NS_CHRP_ACCESS_LEDGER"] = "0"
    elif mode == "malformed":
        env["NS_CHRP_ACCESS_LEDGER"] = "invalid"
    if byte_pair:
        env["NS_TEST_AUTHORITY_BYTE_PAIR"] = "1"
    if preserve_state:
        env["NS_TEST_AUTHORITY_STATE"] = "1"
    log_path = case / "log"
    with log_path.open("w") as output:
        result = subprocess.run(
            [str(BINARY), "--config", str(prefs)], env=env,
            stdout=output, stderr=subprocess.STDOUT, timeout=15,
            check=False,
        )
    (case / "status").write_text(str(result.returncode) + "\n")
    if result.returncode != 0:
        raise AssertionError(name + "_process")
    row = parse_record(case / "sidecar")
    required_route = {
        "scenario": "authority-dispatch", "requested_engine": "jit",
        "scope_entered": "1", "scope_after": "0", "route_requested": "1",
        "route_authorized": "1", "route_enabled": "1",
        "route_enabled_after": "0", "romcompat_during": "0",
        "romcompat_after": "0",
        "gpr5": "00000012" if preserve_state else "00000002",
    }
    if any(row.get(key) != value for key, value in required_route.items()):
        raise AssertionError(name + "_guest_sentinel")
    log = log_path.read_text()
    expected_compiles = 1 if cache else 2
    compile_ok = (log.count("[GUEST-IJIT] pc=10012120 status=Complete n=4 ") == 2 and
                  log.count("[GUEST-IJIT] pc=10012130 status=Complete n=1 ") == 2 and
                  log.count("[GUEST-IJIT] pc=10012134 status=Complete n=1 ") == 2 and
                  log.count("[GUEST-IJIT] pc=10012138 status=Complete n=1 ") == 2) \
        if preserve_state else \
        log.count("[GUEST-IJIT] pc=10012120 status=Complete n=2 ") == expected_compiles
    if not compile_ok or \
       log.count(f"[IJIT] canonical translation cache armed={cache} (NS_IJIT_CACHE)") != 1 or \
       log.count("REGDUMP:") != 1:
        raise AssertionError(name + "_canonical_dispatch_liveness")
    # The readonly query itself proves that the exact lexical fixture was live.
    # Disabled/malformed modes return a zero snapshot rather than disappearing.
    if number(row, "authority_observed") != 1:
        raise AssertionError(name + "_observation_scope")
    structural = tuple(number(row, key) for key in (
        "authority_fresh_stage", "authority_cache_stage",
        "authority_cache_revalidated", "authority_bind", "authority_enter",
        "authority_emitted_enter", "authority_leave", "authority_postblock",
        "authority_active_failures", "authority_first_failure",
    ))
    identity = tuple(number(row, key) for key in (
        "authority_first_token", "authority_last_token",
        "authority_first_record", "authority_last_record",
        "authority_first_pc", "authority_last_pc",
    ))
    code_size = number(row, "authority_code_size")
    code_size_2 = number(row, "authority_code_size_2")
    code_copy_ok = number(row, "authority_code_copy_ok")
    code_equal = number(row, "authority_code_equal")
    short_refused = number(row, "authority_short_copy_refused")
    pair_first_on = number(row, "authority_pair_first_on")
    pair_second_off = number(row, "authority_pair_second_off")
    if mode in ("disabled", "malformed"):
        if any(structural) or any(identity) or any((code_size, code_size_2,
                                                   code_copy_ok, code_equal,
                                                   short_refused, pair_first_on,
                                                   pair_second_off)):
            raise AssertionError(name + "_disabled_activity")
    else:
        expected_calls = 8 if preserve_state else 2
        expected_enters = 14 if preserve_state else 4
        if structural[3:6] != (expected_calls, expected_calls, expected_enters) or \
           structural[6:9] != (expected_calls, expected_calls, 0) or structural[9] != 0:
            raise AssertionError(name + "_structural_counts")
        if cache == 0 and structural[:3] != (expected_calls, 0, 0):
            raise AssertionError(name + "_fresh_counts")
        if cache == 1 and structural[:3] != (1, 1, 1):
            raise AssertionError(name + "_cache_counts")
        if mode == "on" and not byte_pair:
            if not identity[0] or not identity[1] or identity[0] == identity[1] or \
               identity[2:4] != ((0, 0) if preserve_state else (0, 1)) or \
               identity[4:] != ((0x10012120, 0x10012138) if preserve_state else
                                (0x10012120, 0x10012124)):
                raise AssertionError(name + "_identity")
        elif any(identity):
            raise AssertionError(name + "_off_retained_identity")
        if byte_pair:
            if cache != 0 or code_size == 0 or code_size > 4096 or \
               code_size_2 != code_size or (code_copy_ok, code_equal,
                                             short_refused, pair_first_on,
                                             pair_second_off) != (1, 1, 1, 1, 1):
                raise AssertionError(name + "_generated_byte_pair")
        elif any((code_size, code_size_2, code_copy_ok, code_equal,
                  short_refused, pair_first_on, pair_second_off)):
            raise AssertionError(name + "_unexpected_code_copy")
    if preserve_state:
        registers = parse_regdump(log)
        expected = {
            "GPR5": "00000012", "GPR6": "00000005",
            "GPR7": "00000002", "GPR8": "89abcdf1",
            "CR": "4f123456", "FPR3": "400e000000000000",
            "FPR4": "4018000000000000",
            "VR3": "33333333333333333333333333333333",
        }
        if any(registers.get(key) != value for key, value in expected.items()):
            raise AssertionError(name + "_architectural_state")
        return structural, registers
    return structural


def main():
    if os.uname().machine not in ("arm64", "aarch64"):
        print("METRIC authority_dispatch=skipped reason=requires_direct_aarch64")
        return 0
    if not BINARY.is_file():
        print("AUTHORITY-DISPATCH FAIL missing_binary")
        return 1
    artifact = Path(tempfile.mkdtemp(prefix="ns-authority-dispatch-"))
    print("ARTIFACTS=" + str(artifact), flush=True)
    try:
        for cache in (0, 1):
            on_structure = run_case(artifact, "on", cache)
            off_structure = run_case(artifact, "off", cache)
            if on_structure != off_structure:
                raise AssertionError(f"cache{cache}_on_off_structure")
        run_case(artifact, "disabled", 0)
        run_case(artifact, "malformed", 0)
        run_case(artifact, "on", 0, byte_pair=True)
        preservation = [run_case(artifact, mode, 0, preserve_state=True)
                        for mode in ("on", "off", "disabled")]
        if preservation[0][0] != preservation[1][0] or \
           any(preservation[2][0]):
            raise AssertionError("preservation_mode_shape")
        if preservation[0][1] != preservation[1][1] or \
           preservation[0][1] != preservation[2][1]:
            raise AssertionError("preservation_full_regdump")
    except (AssertionError, subprocess.TimeoutExpired) as exc:
        print("AUTHORITY-DISPATCH FAIL " + str(exc))
        return 1
    print("AUTHORITY-DISPATCH PASS modes=6 byte_pair=1 preservation=3 "
          "actual_cpu_execute=1")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
