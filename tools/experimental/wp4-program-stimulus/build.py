#!/usr/bin/env python3
"""Build with the pinned offline SDK and retain failures in a new output directory."""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import subprocess

from artifact import SDK_IMAGE, inspect

HERE = Path(__file__).resolve().parent


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True, help="new caller-owned output directory")
    args = parser.parse_args()
    output = args.output.absolute()
    if output.exists() or output.is_symlink():
        parser.error("output must not exist, including dangling symlinks")
    sources = [HERE / "build.py", HERE / "artifact.py", *sorted((HERE / "guest").glob("*"))]
    hashes = {str(path.relative_to(HERE)): hashlib.sha256(path.read_bytes()).hexdigest()
              for path in sources if path.is_file()}
    manifest = {"sdk_image": SDK_IMAGE, "sources": hashes}
    identity = hashlib.sha256(json.dumps(manifest, sort_keys=True).encode()).hexdigest()
    manifest["source_manifest_sha256"] = identity
    manifest["build_id"] = identity[:16]
    output.mkdir(parents=True)
    (output / "source-manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    # Command text is constant. Only the generated lowercase-hex build token is
    # supplied through the environment; source is mounted read-only, no network.
    command = ["docker", "run", "--rm", "--platform", "linux/amd64", "--pull", "never",
               "--network", "none", "-v", f"{HERE / 'guest'}:/src:ro", "-v", f"{output}:/out",
               "-e", f"WP4_BUILD_ID={identity[:16]}", SDK_IMAGE, "sh", "-ec", r'''
cmake -S /src -B /out/build -DCMAKE_TOOLCHAIN_FILE=/Retro68-build/toolchain/powerpc-apple-macos/cmake/retroppc.toolchain.cmake -DCMAKE_BUILD_TYPE=Release "-DWP4_BUILD_ID=$WP4_BUILD_ID"
cmake --build /out/build
powerpc-apple-macos-objdump -dr /out/build/WP4ProgramProbe.xcoff > /out/stimulus.disassembly
powerpc-apple-macos-nm -n /out/build/WP4ProgramProbe.xcoff > /out/stimulus.symbols
ResInfo --all /out/build/WP4ProgramProbe.bin > /out/resources.txt
''']
    (output / "command.json").write_text(json.dumps(command, indent=2) + "\n")
    with (output / "build.log").open("w") as log:
        try:
            code = subprocess.run(command, stdout=log, stderr=subprocess.STDOUT).returncode
        except OSError as error:
            log.write(f"Docker invocation failed: {error}\n")
            code = 127
    (output / "build.exit").write_text(f"{code}\n")
    if code:
        print(f"BUILD FAILED: {output / 'build.log'}")
        return code
    try:
        report = inspect((output / "build/WP4ProgramProbe.bin").read_bytes())
    except ValueError as error:
        (output / "inspection-error.txt").write_text(str(error) + "\n")
        raise
    report["build_id"] = identity[:16]
    (output / "artifact.json").write_text(json.dumps(report, indent=2) + "\n")
    print(f"PREPARED artifact={output / 'artifact.json'} build_id={identity[:16]}; live execution UNMEASURED")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
