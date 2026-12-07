#!/usr/bin/env python3
"""Run one raw PPC vector on QEMU's 750 model and expose FPSCR/CR in GPRs.

This is the independent behavioral oracle for the FPSCR vectors added by #889.
It intentionally does not import or execute SheepShaver code. The input is the
same space-separated instruction format accepted by NS_TEST_HEX; the wrapper
enables the FPU, supplies r1-backed scratch RAM, then copies FPSCR to r30 and CR
to r31 before entering a liveness loop.
"""

import argparse
import pathlib
import re
import struct
import subprocess
import tempfile
import time


PROLOGUE = (
    0x7C0000A6,  # mfmsr r0
    0x60002000,  # ori r0,r0,0x2000 (MSR[FP])
    0x7C000124,  # mtmsr r0
    0x4C00012C,  # isync
    0x3C200001,  # lis r1,1 (scratch base 0x00010000)
)


def parse_args():
    parser = argparse.ArgumentParser()
    parser.add_argument("--hex", required=True, help="space-separated 32-bit PPC words")
    parser.add_argument("--qemu", default="qemu-system-ppc")
    parser.add_argument("--cpu", default="750")
    parser.add_argument(
        "--timeout", type=float, default=2.0,
        help="seconds to wait for QEMU to publish the terminal liveness state",
    )
    return parser.parse_args()


def parse_words(text):
    tokens = text.split()
    if not tokens or any(not re.fullmatch(r"[0-9a-fA-F]{8}", token) for token in tokens):
        raise SystemExit("--hex must contain one or more exact eight-digit hexadecimal words")
    return [int(token, 16) for token in tokens]


def parse_last_state(log, loop_pc):
    states = log.split("NIP ")
    wanted = "%08x" % loop_pc
    for state in reversed(states):
        if not state.startswith(wanted):
            continue
        gprs = {}
        for base_text, values_text in re.findall(r"GPR(\d\d) ((?:[0-9a-f]{16} ?){4})", state):
            base = int(base_text)
            for offset, value in enumerate(values_text.split()):
                gprs[base + offset] = int(value, 16)
        cr_match = re.search(r"^CR ([0-9a-f]{8})", state, re.MULTILINE)
        if len(gprs) == 32 and cr_match:
            return gprs, int(cr_match.group(1), 16)
    raise SystemExit("INCONCLUSIVE: QEMU never logged the terminal liveness loop")


def main():
    args = parse_args()
    vector = parse_words(args.hex)
    # r30 receives the exact FPSCR word; r31 independently receives CR.
    epilogue = (
        0xFFC0048E,  # mffs f30
        0xDBC10180,  # stfd f30,0x180(r1)
        0x83C10184,  # lwz r30,0x184(r1)
        0x7FE00026,  # mfcr r31
        0x48000000,  # b . (positive liveness control)
    )
    words = PROLOGUE + tuple(vector) + epilogue
    loop_pc = 0x00100000 + 4 * (len(words) - 1)

    with tempfile.TemporaryDirectory(prefix="ns889-qemu-") as temp:
        temp_path = pathlib.Path(temp)
        image = temp_path / "oracle.bin"
        log = temp_path / "qemu.log"
        image.write_bytes(b"".join(struct.pack(">I", word) for word in words))
        command = [
            args.qemu, "-M", "none", "-cpu", args.cpu, "-m", "16M",
            "-accel", "tcg,one-insn-per-tb=on", "-nographic",
            "-monitor", "none", "-serial", "none",
            "-device", "loader,file=%s,addr=0x100000,cpu-num=0,force-raw=on" % image,
            "-d", "cpu", "-D", str(log),
        ]
        try:
            process = subprocess.Popen(
                command, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE
            )
        except FileNotFoundError:
            raise SystemExit("INCONCLUSIVE: QEMU executable not found: %s" % args.qemu)
        # QEMU startup can exceed 150 ms on a busy shared host. Poll for the
        # exact terminal PC instead of sleeping once: seeing it proves the vector
        # and epilogue ran, while the deadline keeps a broken oracle bounded.
        deadline = time.monotonic() + args.timeout
        wanted = "NIP %08x" % loop_pc
        while time.monotonic() < deadline:
            if log.exists() and wanted in log.read_text(errors="replace"):
                break
            if process.poll() is not None:
                break
            time.sleep(0.02)
        if process.poll() is None:
            process.terminate()  # SIGTERM preserves QEMU's final CPU-log records.
        _, stderr = process.communicate(timeout=5)
        if process.returncode not in (0, -15):
            raise SystemExit("QEMU failed (%d): %s" %
                             (process.returncode, stderr.decode(errors="replace").strip()))
        if not log.exists():
            raise SystemExit("INCONCLUSIVE: QEMU produced no CPU log before the %.2fs deadline" %
                             args.timeout)
        gprs, cr = parse_last_state(log.read_text(), loop_pc)

    print("QEMU-ORACLE cpu=%s loop=%08x fpscr=%08x cr=%08x "
          "r4=%08x r5=%08x r6=%08x r7=%08x" %
          (args.cpu, loop_pc, gprs[30], cr, gprs[4], gprs[5], gprs[6], gprs[7]))


if __name__ == "__main__":
    main()
