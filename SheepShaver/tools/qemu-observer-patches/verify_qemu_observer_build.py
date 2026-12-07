#!/usr/bin/env python3
"""Verify the recorded observer build without executing its QEMU binary."""

import argparse
import json
from pathlib import Path
import sys

from verify_qemu_observer_patch import sha256, verify


HERE = Path(__file__).resolve().parent
RECEIPT = HERE / "build-receipt-2026-08-30.json"


def main(argv=None):
    parser = argparse.ArgumentParser()
    parser.add_argument("qemu_source", type=Path)
    parser.add_argument("qemu_binary", type=Path)
    args = parser.parse_args(argv)
    try:
        _manifest, state = verify(args.qemu_source.resolve(), "patched")
        if state != "patched":
            raise ValueError("observer source is not exact patched state")
        receipt = json.loads(RECEIPT.read_text())
        binary = args.qemu_binary.resolve()
        if binary.stat().st_size != receipt["binary"]["size_bytes"]:
            raise ValueError("QEMU binary size differs from host-specific receipt")
        if sha256(binary) != receipt["binary"]["sha256"]:
            raise ValueError("QEMU binary SHA-256 differs from host-specific receipt")
        config = (args.qemu_source / "build" / "config-host.mak").read_text()
        meson = (args.qemu_source / "build" / "meson-logs" / "meson-log.txt").read_text()
        if "TARGET_DIRS=ppc-softmmu" not in config:
            raise ValueError("build target is not ppc-softmmu")
        if "trace_backends                  : simple,log" not in meson:
            raise ValueError("build lacks exact simple,log trace backends")
        if "Project version: 11.0.2" not in meson:
            raise ValueError("build log lacks QEMU 11.0.2 identity")
        schema = args.qemu_source / "build" / "trace" / "trace-events-all"
        if not schema.is_file() or sha256(schema) != receipt["build"]["trace_events_all_sha256"]:
            raise ValueError("generated trace-events-all is missing or differs")
    except (OSError, ValueError) as exc:
        print(f"NO-GO: {exc}", file=sys.stderr)
        return 1
    print("VERIFIED: host-specific patched QEMU observer build receipt")
    print("binary_sha256=" + receipt["binary"]["sha256"])
    print("portable_binary_identity=false")
    print("No QEMU binary was executed.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
