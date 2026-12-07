#!/usr/bin/env python3
"""Fail closed on the exact QEMU source and #1151 observer patch.

This verifier never applies the patch, builds QEMU, or starts an emulator. It
checks provenance, exact source bytes, and whether git can apply the patch.
"""

import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys


HERE = Path(__file__).resolve().parent
MANIFEST = HERE / "qemu-v11.0.2-cuda-adb-observer.json"


def sha256(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def git(source, *args):
    return subprocess.run(
        ["git", "-C", str(source), *args], check=True,
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
    ).stdout.rstrip("\n")


def verify(source, expected_state="auto"):
    manifest = json.loads(MANIFEST.read_text())
    patch = HERE / manifest["patch"]["path"]
    if sha256(patch) != manifest["patch"]["sha256"]:
        raise ValueError("observer patch SHA-256 differs from manifest")
    if git(source, "rev-parse", "HEAD") != manifest["upstream"]["commit"]:
        raise ValueError("QEMU checkout is not the pinned upstream commit")
    if git(source, "rev-parse", "HEAD^{tree}") != manifest["upstream"]["tree"]:
        raise ValueError("QEMU source tree differs from pinned upstream tree")
    status = git(source, "status", "--porcelain").splitlines()
    paths = set(manifest["source_sha256"])
    clean = not status
    patched = ({line[3:] for line in status} == paths and
               all(line[:2] == " M" for line in status))
    state = "clean" if clean else "patched" if patched else "unknown"
    if expected_state != "auto" and state != expected_state:
        raise ValueError(f"QEMU source is {state}, expected {expected_state}")
    if state == "unknown":
        raise ValueError("QEMU source has changes outside the exact observer patch")
    hashes = manifest["source_sha256" if state == "clean" else "patched_sha256"]
    for relative, expected in hashes.items():
        if sha256(source / relative) != expected:
            raise ValueError(f"QEMU {state} bytes differ: {relative}")
    apply_args = ["--check"] if state == "clean" else ["--reverse", "--check"]
    subprocess.run(["git", "-C", str(source), "apply", *apply_args, str(patch)],
                   check=True)
    return manifest, state


def main(argv=None):
    parser = argparse.ArgumentParser()
    parser.add_argument("qemu_source", type=Path)
    parser.add_argument("--state", choices=("auto", "clean", "patched"), default="auto")
    args = parser.parse_args(argv)
    try:
        manifest, state = verify(args.qemu_source.resolve(), args.state)
    except (OSError, ValueError, subprocess.CalledProcessError) as exc:
        print(f"NO-GO: {exc}", file=sys.stderr)
        return 1
    print(f"VERIFIED: exact {state} QEMU observer source")
    print("commit=" + manifest["upstream"]["commit"])
    print("patch_sha256=" + manifest["patch"]["sha256"])
    print("No QEMU binary was executed.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
