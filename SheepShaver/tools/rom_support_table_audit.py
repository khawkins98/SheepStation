#!/usr/bin/env python3
"""Keep the user-visible NewWorld ROM support list aligned with runtime identity."""

from pathlib import Path
import re
import sys


REPO = Path(__file__).resolve().parents[2]
HEADER = REPO / "SheepShaver/src/include/trampoline_loader.h"
RUNTIME = REPO / "SheepShaver/src/rom_patches.cpp"
ASSETS = REPO / "SheepShaver/tools/assets.toml"
PUBLIC_DOC = REPO / "docs/newworld-boot/SUPPORTED-ROMS.md"
# WHY no `SheepStation/src/main.ts` check: #3547 removed the hardcoded `SUPPORTED_NEWWORLD_ROMS`
# table from `main.ts` so SheepStation gets ROM metadata from `sheep` (`trampoline_loader.h` /
# `rom_patches.cpp`) and points users at `SUPPORTED-ROMS.md` via `SILICON_DOC` below.
SILICON_DOC = REPO / "SheepStation/README.md"
ROOT_DOC = REPO / "README.md"

FAMILIES = (
    ("v02.24", "V0224"),
    ("v02.27", "V0227"),
    ("v02.28", "V0228"),
)


def macro(text: str, name: str) -> str:
    match = re.search(rf'^#define\s+{re.escape(name)}\s+"([0-9a-f]+)"\s*$', text, re.M)
    if not match:
        raise ValueError(f"missing string macro {name}")
    return match.group(1)


def audit() -> bool:
    header = HEADER.read_text()
    runtime = RUNTIME.read_text()
    assets = ASSETS.read_text()
    public_doc = PUBLIC_DOC.read_text()
    silicon_doc = SILICON_DOC.read_text()
    root_doc = ROOT_DOC.read_text()
    failures = []

    for family, suffix in FAMILIES:
        md5_macro = f"TRAMP_ROM_CONTAINER_MD5_{suffix}"
        sha_macro = f"TRAMP_ROM_DECODED_SHA256_{suffix}"
        try:
            md5 = macro(header, md5_macro)
            sha256 = macro(header, sha_macro)
        except ValueError as error:
            failures.append(str(error))
            continue

        for label, content, value in (
            ("public support table", public_doc, family),
            ("public support table", public_doc, md5),
            ("public support table", public_doc, sha256),
            ("asset registry", assets, md5),
            ("runtime refusal", runtime, md5_macro),
        ):
            if value not in content:
                failures.append(f"{label} is missing {value}")

    support_path = "docs/newworld-boot/SUPPORTED-ROMS.md"
    if support_path not in root_doc:
        failures.append(f"README.md does not link {support_path}")
    if "../docs/newworld-boot/SUPPORTED-ROMS.md" not in silicon_doc:
        failures.append("SheepStation/README.md does not link the support table")
    # The boundary sentence changed in bb288b99d, when SheepStation gained automatic media ROM
    # selection and a validated manual override: the old "no free-form ROM switcher" wording was
    # removed from the table, and this check then failed `make test-all-offline` on every
    # checkout. Pin the current statement that the managed diagnostic baseline stays on v02.27
    # while ordinary launches select from boot media. This checks that the boundary is stated,
    # not that the runtime enforces it.
    if ("diagnostic baseline remains pinned to `v02.27`" not in public_doc
            or "select exact v02.24/v02.27/v02.28" not in public_doc):
        failures.append("support table does not state the SheepStation profile boundary")

    if failures:
        for failure in failures:
            print(f"rom_support_table_audit: FAIL: {failure}", file=sys.stderr)
        return False
    print("rom_support_table_audit: PASS (runtime manifest, refusal, assets, docs, and "
          "SheepStation doc link agree on v02.24/v02.27/v02.28)")
    return True


if __name__ == "__main__":
    sys.exit(0 if audit() else 1)
