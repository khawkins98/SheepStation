#!/usr/bin/env python3
"""Check the actual bridge producer with the asset-free AArch64 opcode fixture."""

import argparse
import os
from pathlib import Path
import re
import subprocess


ROOT = Path(__file__).resolve().parents[1]
BIN = ROOT / "src/Unix/SheepShaver"
PREFS = ROOT / "e2e/config/test.prefs.template"
# Two operand encodings of fres followed by fadds. Both mnemonics delegate
# naturally under the legacy AArch64 opcode fixture, with stock sysreg routing.
BRIDGED = "ec201030 ec401830 ec60202a"
TAG = "[WP3-BRIDGE]"


def require(condition, message):
    if not condition:
        raise SystemExit(message)


def run(logs, name, *, expected, selector="1", words=BRIDGED, native=True,
        stage=None, skip_xos=None, fallback=None, records="-"):
    env = {key: value for key, value in os.environ.items() if not key.startswith("NS_")}
    env.update(NS_TEST_HEX=words, NS_TEST_DUMP="1")
    if native:
        env.update(NS_TEST_JIT="1", NS_JIT_DEBUG_PC="10004000")
    if selector is not None:
        env["NS_WP3_BRIDGE_COUNTS"] = selector
    if stage is not None:
        env["NS_WP3"] = stage
    if skip_xos is not None:
        env["NS_JIT_SKIP_XO"] = skip_xos

    path = logs / f"{name}.log"
    with path.open("w") as output, subprocess.Popen(
        [BIN, "--config", PREFS], cwd=ROOT, env=env, stdout=output, stderr=subprocess.STDOUT
    ) as proc:
        try:
            status = proc.wait(timeout=30)
        except subprocess.TimeoutExpired:
            proc.kill()
            raise SystemExit(f"{path}: opcode fixture timed out")
        require(status == 0, f"{path}: opcode fixture exited {status}")

    lines = path.read_text(errors="replace").splitlines()
    dump = [line for line in lines if line.startswith("REGDUMP:")]
    notes = [line for line in lines if line.startswith(TAG)]
    forms = [line for line in lines if line.startswith("[JIT-BRIDGE-FORMS]")]
    require(len(dump) == 1, f"{path}: expected one architectural register dump")
    if stage:
        require(f"[WP3] stages={stage} default_on=1" in lines, f"{path}: stage absent")
    if native:
        require(any(re.fullmatch(r"NS_TEST_JIT: native blocks executed=[1-9]\d* reached_sentinel=1", line)
                    for line in lines), f"{path}: native fixture did not finish")
    if fallback:
        require(any("FALLBACK->inline-interp" in line and f"op={fallback} " in line
                    for line in lines), f"{path}: missing inline bridge emission at entry")
    if expected is None:
        require(not notes and not forms, f"{path}: disabled observer printed receipts")
    else:
        require(len(notes) == 2 and notes[0] == f"{TAG} armed version=1 pid={proc.pid}",
                f"{path}: expected one startup arm and one summary from PID {proc.pid}")
        match = re.fullmatch(
            rf"\[WP3-BRIDGE\] version=1 pid={proc.pid} seq=1 phase=opcode-test "
            r"total=(\d+) class_sum=(\d+) "
            r"classes=([a-z0-9_]+\.?:\d+(?:,[a-z0-9_]+\.?:\d+)*)", notes[1]
        )
        require(match is not None, f"{path}: malformed or wrong-boundary summary {notes[1]}")
        total, class_sum = map(int, match.group(1, 2))
        pairs = [field.split(":") for field in match[3].split(",")]
        counts = {key: int(value) for key, value in pairs}
        require(len(counts) == len(pairs) and total == class_sum == sum(counts.values()),
                f"{path}: duplicate or unreconciled class counts {notes[1]}")
        require(counts == expected, f"{path}: expected {expected}, got {counts}")
        require(len(forms) == 1 and re.fullmatch(
            rf"\[JIT-BRIDGE-FORMS\] pid={proc.pid} thread=\d+ phase=opcode-test epoch=0 "
            rf"cpu_ns=[1-9]\d* cpu_time_valid=1 vector_record={re.escape(records)}", forms[0]),
            f"{path}: unexpected record-form subset {forms}")
    print(f"{name}: {notes[-1] if notes else 'no witness lines'}")
    return dump[0]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("logs", type=Path)
    args = parser.parse_args()
    args.logs.mkdir(parents=True, exist_ok=True)
    if not BIN.is_file():
        parser.error(f"build the AArch64 emulator first ({BIN})")

    plain = run(args.logs, "unset", selector=None, expected=None, fallback="ec201030")
    for name, selector in (("zero", "0"), ("empty", ""), ("word", "true"),
                           ("padded", "1 "), ("numeric-alias", "01")):
        dump = run(args.logs, name, selector=selector, expected=None, fallback="ec201030")
        require(dump == plain, f"{name}: architectural output changed")
    stage_only = run(args.logs, "stage-only", selector=None, stage="line,apply", expected=None,
                     fallback="ec201030")
    natural = {"other": 0, "fres": 2, "fadds": 1}
    armed = run(args.logs, "natural", expected=natural, fallback="ec201030")
    stage_armed = run(args.logs, "stage-and-observer", stage="line,apply", expected=natural,
                      fallback="ec201030")
    interp = run(args.logs, "interpreter-only", native=False, expected={"other": 0})
    require(plain == stage_only == armed == stage_armed == interp,
            "paired opcode vectors disagree on architectural output")
    run(args.logs, "native-only", words="38630001", expected={"other": 0})
    # Force the normally native NOP aliases only in this test, with dstst first.
    run(args.logs, "dst-aliases", words="7c0002ec 7c0002ac", skip_xos="342,374",
        fallback="7c0002ec", expected={"other": 0, "dst": 2})
    # Force the bridge for stwcx. so the parser must preserve the decoder's dot.
    run(args.logs, "dotted-mnemonic", words="38c00000 7c03312d", skip_xos="150",
        fallback="7c03312d", expected={"other": 0, "stwcx.": 1})
    # The native non-record comparison leaves only the CR6 form on the bridge.
    run(args.logs, "vector-compare-forms", words="100002c6 100006c6",
        fallback="100006c6", expected={"other": 0, "vcmpgtfp": 1},
        records="vcmpgtfp.:1")
    print("WP3 bridge counts: PASS")


if __name__ == "__main__":
    main()
