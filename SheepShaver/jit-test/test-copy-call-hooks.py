#!/usr/bin/env python3
"""Manual bounded private-hook regression; no guest/media/ring or live acceptance.

Requires the external canonical asset because interpreter arming follows the
production hash contract. The asset is never copied into the repository.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--canonical", type=Path, required=True)
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    binary, canonical = args.binary.resolve(), args.canonical.resolve()
    if hashlib.sha256(canonical.read_bytes()).hexdigest() != (
        "d3b345499f0b370d4cf3f4b4edb6bc792396e76c5f1ced2898643a60ee14cdb0"
    ) or canonical.stat().st_size != 6022:
        parser.error("canonical asset hash/extent mismatch")
    output = args.output or Path(tempfile.mkdtemp(prefix="copy-call-hooks-"))
    output = output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    rows, references = [], {}
    for engine in ("legacy", "interpreter", "canonical"):
        for gate in ("unset", "0", "1"):
            cell = output / (engine + "-" + gate)
            cell.mkdir()  # Refuse replacing an earlier receipt.
            prefs = cell / "prefs"
            prefs.write_text("screen win/640/480\nramsize 16777216\nnosound true\n"
                             + ("machine newworld\n" if engine == "canonical" else ""))
            env = {key: os.environ[key] for key in ("PATH", "TMPDIR", "LANG")
                   if key in os.environ}
            env.update(HOME=str(cell), SDL_VIDEODRIVER="dummy",
                       NS_TEST_HEX="2c850080 4d820020 4e800020",
                       NS_TEST_JIT="0" if engine == "interpreter" else "1",
                       NS_USE_JIT="0" if engine == "interpreter" else "1",
                       NS_TEST_COPY_CALL_HOOK="1", NS_TEST_DUMP="1",
                       NS_COPY_CALL_CANONICAL=str(canonical))
            if gate != "unset":
                env["NS_COPY_CALL_OBSERVE"] = gate
            if engine == "canonical":
                env.update(NS_MACHINE="newworld", NS_GUEST_INSTRUCTION_MMU="1",
                           NS_GUEST_INSTRUCTION_A64="1", NS_GUEST_INSTRUCTION_A64_TRACE="1",
                           NS_TEST_INSTRUCTION_MMU="authority-dispatch",
                           NS_TEST_INSTRUCTION_MMU_OUT=str(cell / "authority.json"),
                           NS_TEST_HEX=env["NS_TEST_HEX"] + " 18000001")
            argv = [str(binary), "--config", str(prefs)]
            (cell / "recipe.json").write_text(json.dumps(dict(argv=argv, env=env), indent=2))
            with (cell / "log").open("w") as log:
                process = subprocess.Popen(argv, cwd=binary.parent, env=env,
                                           stdout=log, stderr=subprocess.STDOUT)
                timed_out = False
                try:
                    code = process.wait(timeout=20)
                except subprocess.TimeoutExpired:
                    timed_out = True
                    process.terminate()  # Exact child only, never a process-name kill.
                    try:
                        code = process.wait(timeout=5)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        code = process.wait(timeout=5)
            lines = (cell / "log").read_text().splitlines()
            registers = [line for line in lines if line.startswith("REGDUMP:")]
            hooks = [line for line in lines if line.startswith("[COPY-CALL-HOOK-TEST]")]
            if gate == "unset":
                references[engine] = registers
            expected = (6 if engine == "canonical" else 3) if gate == "1" else 0
            lane = "lane=1" if engine == "interpreter" else "lane=0"
            passed = (code == 0 and not timed_out and bool(registers)
                      and registers == references[engine] and len(hooks) == expected
                      and all(lane in row for row in hooks))
            rows.append(dict(engine=engine, gate=gate, exit=code, timed_out=timed_out,
                             hooks=hooks, passed=passed))
    result = dict(binary_sha256=hashlib.sha256(binary.read_bytes()).hexdigest(), cells=rows,
                  scope="private emitted/direct-interpreter wiring; guest UNRUN; byte identity UNMEASURED")
    (output / "results.json").write_text(json.dumps(result, indent=2))
    print("COPY-CALL-HOOKS", "PASS" if all(row["passed"] for row in rows) else "FAIL", output)
    return 0 if all(row["passed"] for row in rows) else 1


if __name__ == "__main__":
    raise SystemExit(main())
