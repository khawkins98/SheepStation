#!/usr/bin/env python3
"""Verify persisted format constants match docs/dev/PERSISTENT-FORMATS.md, release
Compatibility notes, and legacy sample fixtures under tools/fixtures/formats/.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import re
import struct
import subprocess
import sys
from dataclasses import dataclass
from pathlib import Path
from typing import Callable

PERSISTENT_FORMATS_DOC = "docs/dev/PERSISTENT-FORMATS.md"
CHANGELOG_DOC = "CHANGELOG.md"
RELEASE_NOTES_DOC = "docs/RELEASE-NOTES.md"
FIXTURES_REL_DIR = "SheepShaver/tools/fixtures/formats"

REQUIRED_FIXTURES = (
    "vms-legacy-array.json",
    "vms-schema2.json",
    "software-update-schema1.json",
    "software-update-schema2.json",
    "guest-tools-v1.json",
    "snapshot-manifest-v1.json",
    "nvram-store-v1.bin",
    "state-header-v1.bin",
)


@dataclass(frozen=True)
class FormatSpec:
    format_id: str
    source_path: str
    pattern: str
    expected: str
    inventory_tokens: tuple[str, ...]


FORMAT_SPECS: tuple[FormatSpec, ...] = (
    FormatSpec(
        format_id="vms_json_schema",
        source_path="SheepStation/src-tauri/src/manifest_store.rs",
        pattern=r"e\.schema\s*!=\s*(\d+)",
        expected="2",
        inventory_tokens=("vms.json", "manifest_store.rs", "`2`"),
    ),
    FormatSpec(
        format_id="nvram_store_magic",
        source_path="SheepShaver/src/machine/nvram_image.cpp",
        pattern=r'memcpy\(b\.data\(\),\s*"([A-Z0-9]+)"\s*,\s*8\)',
        expected="NSNVRAM1",
        inventory_tokens=("`NSNVRAM1`", "nvram_image.cpp"),
    ),
    FormatSpec(
        format_id="nvram_store_version",
        source_path="SheepShaver/src/machine/nvram_image.cpp",
        pattern=r"put\(b,\s*8,\s*(\d+),\s*4\)",
        expected="1",
        inventory_tokens=("`NSNVRAM1`", "`1`"),
    ),
    FormatSpec(
        format_id="nvram_launch_intent_magic",
        source_path="SheepShaver/src/Unix/nvram_launch_owner.cpp",
        pattern=r'const char magic\[\]\s*=\s*"([A-Z0-9]+)"',
        expected="NSNVI001",
        inventory_tokens=("`NSNVI001`", "nvram_launch_owner.cpp"),
    ),
    FormatSpec(
        format_id="nvram_launch_intent_schema",
        source_path="SheepShaver/src/Unix/nvram_launch_owner.cpp",
        pattern=r"le32\(bytes,\s*8,\s*(\d+)\)",
        expected="1",
        inventory_tokens=("`NSNVI001`", "`1`"),
    ),
    FormatSpec(
        format_id="nvram_recovery_plan_magic",
        source_path="SheepShaver/src/Unix/nvram_recovery_owner.cpp",
        pattern=r'text_put\(b,0,"([A-Z0-9]+)"\);recovery_put\(b,8,1,4\);recovery_put\(b,12,b\.size\(\),4\)',
        expected="NSNVRC01",
        inventory_tokens=("`NSNVRC01`", "nvram_recovery_owner.cpp"),
    ),
    FormatSpec(
        format_id="nvram_recovery_completion_magic",
        source_path="SheepShaver/src/Unix/nvram_recovery_owner.cpp",
        pattern=r'Bytes b\(320,0\);text_put\(b,0,"([A-Z0-9]+)"\)',
        expected="NSNVRCM1",
        inventory_tokens=("`NSNVRCM1`", "nvram_recovery_owner.cpp"),
    ),
    FormatSpec(
        format_id="nvram_recovery_archive_id_magic",
        source_path="SheepShaver/src/Unix/nvram_recovery_owner.cpp",
        pattern=r'Bytes b\(256,0\);text_put\(b,0,"([A-Z0-9]+)"\)',
        expected="NSNVRAI1",
        inventory_tokens=("`NSNVRAI1`", "nvram_recovery_owner.cpp"),
    ),
    FormatSpec(
        format_id="full_state_archive_magic",
        source_path="SheepShaver/src/Unix/nvram_full_state_archive.hpp",
        pattern=r'std::memcmp\(b\.data\(\),"([A-Z0-9]+)",8\)',
        expected="NSFSAR01",
        inventory_tokens=("`NSFSAR01`", "nvram_full_state_archive.hpp"),
    ),
    FormatSpec(
        format_id="full_state_archive_version",
        source_path="SheepShaver/src/Unix/nvram_full_state_archive.hpp",
        pattern=r"if\(u32\(\)!=(\d+)\)return Error::version;",
        expected="1",
        inventory_tokens=("`NSFSAR01`", "`1`"),
    ),
    FormatSpec(
        format_id="full_state_restore_magic",
        source_path="SheepShaver/src/Unix/nvram_full_state_restore.hpp",
        pattern=r'std::memcmp\(bytes\.data\(\),"([A-Z0-9]+)",8\)',
        expected="NSFSRS01",
        inventory_tokens=("`NSFSRS01`", "nvram_full_state_restore.hpp"),
    ),
    FormatSpec(
        format_id="software_update_schema",
        source_path="SheepStation/src-tauri/src/software_update.rs",
        pattern=r"pub const SCHEMA:\s*u32\s*=\s*(\d+);",
        expected="2",
        inventory_tokens=("software-update-schedule.json", "software_update.rs", "`2`"),
    ),
    FormatSpec(
        format_id="guest_tools_schema_rs",
        source_path="SheepStation/src-tauri/src/guest_tools.rs",
        pattern=r'pub const SCHEMA:\s*&str\s*=\s*"([^"]+)";',
        expected="sheepstation-guest-tools/1",
        inventory_tokens=('"sheepstation-guest-tools/1"', "guest_tools.rs"),
    ),
    FormatSpec(
        format_id="guest_tools_bundle_schema_rs",
        source_path="SheepStation/src-tauri/src/guest_tools.rs",
        pattern=r'pub const BUNDLE_SCHEMA:\s*&str\s*=\s*"([^"]+)";',
        expected="sheepstation-guest-tools-bundle/1",
        inventory_tokens=('"sheepstation-guest-tools-bundle/1"', "guest_tools.rs"),
    ),
    FormatSpec(
        format_id="guest_tools_stamp_schema_rs",
        source_path="SheepStation/src-tauri/src/guest_tools.rs",
        pattern=r'const STAMP_SCHEMA:\s*&str\s*=\s*"([^"]+)";',
        expected="sheepstation-guest-tools-stamp/1",
        inventory_tokens=('"sheepstation-guest-tools-stamp/1"', "guest_tools.rs"),
    ),
    FormatSpec(
        format_id="guest_tools_schema_py",
        source_path="SheepShaver/tools/make-guest-tools-disc.py",
        pattern=r'^SCHEMA\s*=\s*"([^"]+)"',
        expected="sheepstation-guest-tools/1",
        inventory_tokens=('"sheepstation-guest-tools/1"', "make-guest-tools-disc.py"),
    ),
    FormatSpec(
        format_id="guest_tools_schema_json",
        source_path="SheepShaver/tools/guest-tools/guest-tools.json",
        pattern=r'"schema"\s*:\s*"([^"]+)"',
        expected="sheepstation-guest-tools/1",
        inventory_tokens=('"sheepstation-guest-tools/1"', "guest-tools.json"),
    ),
    FormatSpec(
        format_id="snapshot_format_version_rs",
        source_path="SheepStation/src-tauri/src/snapshots.rs",
        pattern=r"pub const SNAPSHOT_FORMAT_VERSION:\s*u32\s*=\s*(\d+);",
        expected="1",
        inventory_tokens=("snapshots.rs", "`format_version: 1`"),
    ),
    FormatSpec(
        format_id="snapshot_format_version_h",
        source_path="SheepShaver/src/include/vm_snapshot.h",
        pattern=r"static const uint32_t kFormatVersion\s*=\s*(\d+)u;",
        expected="1",
        inventory_tokens=("vm_snapshot.h", "`format_version = 1`"),
    ),
    FormatSpec(
        format_id="snapshot_state_magic_cpp",
        source_path="SheepShaver/src/machine/vm_snapshot.cpp",
        pattern=r"kStateMagic\[8\]\s*=\s*\{([^}]+)\}",
        expected="SSVMST01",
        inventory_tokens=("`SSVMST01`", "vm_snapshot.cpp"),
    ),
    FormatSpec(
        format_id="snapshot_section_schema_version",
        source_path="SheepShaver/src/Unix/vm_snapshot_runtime.cpp",
        pattern=r"sec->schema_version\s*!=\s*(\d+)u",
        expected="1",
        inventory_tokens=("vm_snapshot_runtime.cpp", "`schema_version = 1`"),
    ),
    FormatSpec(
        format_id="pdf_converter_schema_version",
        source_path="SheepStation/src-tauri/src/printer.rs",
        pattern=r"if manifest\.schema_version\s*!=\s*(\d+)",
        expected="1",
        inventory_tokens=("pdf-converter.json", "printer.rs"),
    ),
)


def _normalize_extracted(format_id: str, raw_value: str) -> str:
    if format_id == "snapshot_state_magic_cpp":
        chars = re.findall(r"'([^'])'", raw_value)
        return "".join(chars)
    return raw_value


def extract_spec_value(text: str, spec: FormatSpec) -> str:
    flags = re.M
    m = re.search(spec.pattern, text, flags)
    if not m:
        raise ValueError(
            f"{spec.format_id}: pattern {spec.pattern!r} did not match in {spec.source_path}"
        )
    return _normalize_extracted(spec.format_id, m.group(1))


def extract_all_from_tree(root: Path, specs: tuple[FormatSpec, ...] = FORMAT_SPECS) -> dict[str, str]:
    values: dict[str, str] = {}
    for spec in specs:
        src = root / spec.source_path
        if not src.is_file():
            raise FileNotFoundError(f"missing monitored source file: {spec.source_path}")
        values[spec.format_id] = extract_spec_value(src.read_text(encoding="utf-8"), spec)
    return values


def _validate_vms_legacy_array(path: Path) -> None:
    data = json.loads(path.read_text(encoding="utf-8"))
    if not isinstance(data, list) or not data:
        raise ValueError("vms-legacy-array.json must be a non-empty JSON array")
    for entry in data:
        if not isinstance(entry, dict) or not isinstance(entry.get("id"), str) or not entry["id"]:
            raise ValueError("vms-legacy-array.json entry missing non-empty string 'id'")


def _validate_vms_schema2(path: Path) -> None:
    data = json.loads(path.read_text(encoding="utf-8"))
    if not isinstance(data, dict) or data.get("schema") != 2:
        raise ValueError("vms-schema2.json must have schema == 2")
    rev = data.get("revision", "")
    if not isinstance(rev, str) or len(rev) != 32 or not re.fullmatch(r"[0-9a-f]{32}", rev):
        raise ValueError("vms-schema2.json has invalid revision")
    if not isinstance(data.get("incarnations"), dict) or not isinstance(data.get("profiles"), list):
        raise ValueError("vms-schema2.json missing incarnations/profiles")


def _validate_software_update(expected_schema: int) -> Callable[[Path], None]:
    valid_states = {
        "pending",
        "absent",
        "gave-up",
        "refused",
        "disabled",
        "already-off",
        "prepared",
        "not-applied",
        "unresolved",
        "declined",
    }

    def _check(path: Path) -> None:
        data = json.loads(path.read_text(encoding="utf-8"))
        if not isinstance(data, dict) or data.get("schema") != expected_schema:
            raise ValueError(f"{path.name}: expected schema == {expected_schema}")
        if data.get("state") not in valid_states or not isinstance(data.get("origin"), str):
            raise ValueError(f"{path.name}: invalid state or origin")

    return _check


def _validate_guest_tools(path: Path) -> None:
    data = json.loads(path.read_text(encoding="utf-8"))
    if not isinstance(data, dict) or data.get("schema") != "sheepstation-guest-tools/1":
        raise ValueError("guest-tools-v1.json: unexpected schema")
    if not isinstance(data.get("disc_version"), int) or data["disc_version"] < 1:
        raise ValueError("guest-tools-v1.json: invalid disc_version")
    if not isinstance(data.get("components"), list) or not data["components"]:
        raise ValueError("guest-tools-v1.json: components must be non-empty")


def _validate_snapshot_manifest(path: Path) -> None:
    data = json.loads(path.read_text(encoding="utf-8"))
    if not isinstance(data, dict) or data.get("format_version") != 1:
        raise ValueError("snapshot-manifest-v1.json: expected format_version == 1")
    for field in ("rom_digest_sha256", "snapshot_digest"):
        val = data.get(field, "")
        if not isinstance(val, str) or not re.fullmatch(r"[0-9a-fA-F]{64}", val):
            raise ValueError(f"snapshot-manifest-v1.json: invalid {field}")
    for field in ("snapshot_uuid", "build_id", "profile", "rom_version", "machine_form_factor"):
        if not isinstance(data.get(field), str) or not data[field].strip():
            raise ValueError(f"snapshot-manifest-v1.json: missing {field}")
    ram_size = data.get("ram_size_bytes", 0)
    page_size = data.get("ram_page_size", 0)
    if (
        not isinstance(ram_size, int)
        or not isinstance(page_size, int)
        or ram_size <= 0
        or page_size <= 0
        or (page_size & (page_size - 1)) != 0
        or ram_size % page_size != 0
    ):
        raise ValueError("snapshot-manifest-v1.json: invalid RAM layout")


def _validate_nvram_store(path: Path) -> None:
    raw = path.read_bytes()
    if len(raw) < 128 or raw[:8] != b"NSNVRAM1":
        raise ValueError("nvram-store-v1.bin: invalid NSNVRAM1 magic or length")
    version, hdr_len, layout, payload_len, generation = struct.unpack_from(">IIIIQ", raw, 8)
    if version != 1 or hdr_len != 128 or layout not in (1, 2) or generation == 0:
        raise ValueError("nvram-store-v1.bin: invalid header fields")
    if len(raw) != 128 + payload_len:
        raise ValueError("nvram-store-v1.bin: payload length mismatch")
    zeroed = bytearray(raw)
    zeroed[64:128] = b"\x00" * 64
    expected_digest = hashlib.sha256(bytes(zeroed)).hexdigest().encode("ascii")
    if raw[64:128] != expected_digest:
        raise ValueError("nvram-store-v1.bin: SHA-256 mismatch")


def _validate_state_header(path: Path) -> None:
    raw = path.read_bytes()
    if len(raw) < 56 or raw[:8] != b"SSVMST01":
        raise ValueError("state-header-v1.bin: invalid SSVMST01 magic or length")
    fmt_ver, flags, section_count, reserved = struct.unpack_from("<IIII", raw, 8)
    if fmt_ver != 1 or flags != 0 or reserved != 0 or section_count < 0:
        raise ValueError("state-header-v1.bin: invalid header fields")
    if hashlib.sha256(raw[:-32]).digest() != raw[-32:]:
        raise ValueError("state-header-v1.bin: trailing SHA-256 mismatch")


FIXTURE_VALIDATORS: dict[str, Callable[[Path], None]] = {
    "vms-legacy-array.json": _validate_vms_legacy_array,
    "vms-schema2.json": _validate_vms_schema2,
    "software-update-schema1.json": _validate_software_update(1),
    "software-update-schema2.json": _validate_software_update(2),
    "guest-tools-v1.json": _validate_guest_tools,
    "snapshot-manifest-v1.json": _validate_snapshot_manifest,
    "nvram-store-v1.bin": _validate_nvram_store,
    "state-header-v1.bin": _validate_state_header,
}


def validate_fixtures(root: Path) -> list[str]:
    errors: list[str] = []
    fdir = root / FIXTURES_REL_DIR
    if not fdir.is_dir():
        return [f"missing fixtures directory: {FIXTURES_REL_DIR}"]
    for name in REQUIRED_FIXTURES:
        fpath = fdir / name
        if not fpath.is_file():
            errors.append(f"missing required format fixture: {FIXTURES_REL_DIR}/{name}")
            continue
        try:
            FIXTURE_VALIDATORS[name](fpath)
        except Exception as exc:  # noqa: BLE001
            errors.append(f"fixture {name} failed validation: {exc}")
    return errors


def check_docs_sync(root: Path, specs: tuple[FormatSpec, ...] = FORMAT_SPECS) -> list[str]:
    errors: list[str] = []
    inv_path = root / PERSISTENT_FORMATS_DOC
    if not inv_path.is_file():
        return [f"missing format inventory doc: {PERSISTENT_FORMATS_DOC}"]
    inv_text = inv_path.read_text(encoding="utf-8")

    for doc_rel in (CHANGELOG_DOC, RELEASE_NOTES_DOC):
        doc_path = root / doc_rel
        if not doc_path.is_file():
            errors.append(f"missing release doc: {doc_rel}")
            continue
        doc_text = doc_path.read_text(encoding="utf-8")
        if not re.search(r"^#{2,3}\s+Compatibility\b", doc_text, re.M):
            errors.append(f"{doc_rel}: missing Compatibility section")

    for spec in specs:
        src_path = root / spec.source_path
        if not src_path.is_file():
            errors.append(f"missing monitored source file: {spec.source_path}")
            continue
        try:
            actual = extract_spec_value(src_path.read_text(encoding="utf-8"), spec)
        except ValueError as exc:
            errors.append(str(exc))
            continue

        if actual != spec.expected:
            errors.append(
                f"{spec.format_id} in {spec.source_path} drifted: found {actual!r}, "
                f"expected {spec.expected!r} (update {PERSISTENT_FORMATS_DOC}, "
                f"{CHANGELOG_DOC}/{RELEASE_NOTES_DOC}, and check_format_versions.py)"
            )
        for token in spec.inventory_tokens:
            if token not in inv_text:
                errors.append(
                    f"{PERSISTENT_FORMATS_DOC} missing expected token {token!r} "
                    f"for {spec.format_id}"
                )
        if actual not in inv_text:
            errors.append(
                f"{PERSISTENT_FORMATS_DOC} does not document current value {actual!r} "
                f"for {spec.format_id}"
            )
    return errors


def _git_show(root: Path, rev: str, rel_path: str) -> str | None:
    proc = subprocess.run(
        ["git", "-C", str(root), "show", f"{rev}:{rel_path}"],
        capture_output=True,
        text=True,
        check=False,
    )
    if proc.returncode != 0:
        return None
    return proc.stdout


def check_diff_coupling(root: Path, base_rev: str, specs: tuple[FormatSpec, ...] = FORMAT_SPECS) -> list[str]:
    errors: list[str] = []
    drifted: list[tuple[FormatSpec, str | None, str]] = []
    for spec in specs:
        cur_path = root / spec.source_path
        if not cur_path.is_file():
            errors.append(f"missing monitored source file: {spec.source_path}")
            continue
        cur_val = extract_spec_value(cur_path.read_text(encoding="utf-8"), spec)
        old_text = _git_show(root, base_rev, spec.source_path)
        old_val: str | None = None
        if old_text is not None:
            try:
                old_val = extract_spec_value(old_text, spec)
            except ValueError:
                old_val = None
        if old_val != cur_val:
            drifted.append((spec, old_val, cur_val))

    if not drifted:
        return errors

    inv_cur = (root / PERSISTENT_FORMATS_DOC).read_text(encoding="utf-8") if (root / PERSISTENT_FORMATS_DOC).is_file() else ""
    inv_old = _git_show(root, base_rev, PERSISTENT_FORMATS_DOC)
    if inv_old is not None and inv_cur == inv_old:
        names = ", ".join(s.format_id for s, _, _ in drifted)
        errors.append(
            f"format version/magic changed ({names}) since {base_rev} without updating {PERSISTENT_FORMATS_DOC}"
        )

    rel_changed = False
    for rel_doc in (CHANGELOG_DOC, RELEASE_NOTES_DOC):
        cur_file = root / rel_doc
        if not cur_file.is_file():
            continue
        cur_text = cur_file.read_text(encoding="utf-8")
        old_text = _git_show(root, base_rev, rel_doc)
        if old_text is None or cur_text != old_text:
            rel_changed = True
    if not rel_changed:
        names = ", ".join(s.format_id for s, _, _ in drifted)
        errors.append(
            f"format version/magic changed ({names}) since {base_rev} without updating {CHANGELOG_DOC} or {RELEASE_NOTES_DOC}"
        )
    return errors


def check_repo(root: Path, base_rev: str | None = None) -> tuple[bool, list[str]]:
    errors = check_docs_sync(root)
    errors.extend(validate_fixtures(root))
    if base_rev:
        errors.extend(check_diff_coupling(root, base_rev))
    return (len(errors) == 0), errors


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--root",
        type=Path,
        default=Path(__file__).resolve().parents[2],
        help="Repository root directory",
    )
    parser.add_argument(
        "--diff-base",
        default=None,
        help="Optional git revision to enforce doc/release-notes co-change on bumped formats",
    )
    args = parser.parse_args(argv)
    ok, errors = check_repo(args.root.resolve(), base_rev=args.diff_base)
    if not ok:
        for err in errors:
            print(f"check_format_versions: FAIL {err}", file=sys.stderr)
        return 1
    print(
        f"check_format_versions: PASS monitored={len(FORMAT_SPECS)} "
        f"fixtures={len(REQUIRED_FIXTURES)}"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
