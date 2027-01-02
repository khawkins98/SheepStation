#!/usr/bin/env python3
"""Verify persisted format constants match docs/dev/PERSISTENT-FORMATS.md, release
Compatibility notes, and legacy sample fixtures under tools/fixtures/formats/.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import posixpath
import re
import struct
import zlib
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
    "mac-pointer-v1.json",
    "sheeppkg-trust-v1.json",
    "upgrade-disc-v1.json",
    "snapshot-manifest-v1.json",
    "nvram-store-v1.bin",
    "state-header-v1.bin",
    "state-sections-1-7-v1.bin",
    "state-sections-1-8-v1.bin",
)

ROW_VMS = "| **Library manifest (`vms.json`)** |"
ROW_NVRAM_STORE = "| **Native NVRAM store (`state.v1`, `previous.v1`)** |"
ROW_NVRAM_INTENT = "| **NVRAM launch / creation intent (`creation.intent.v1`)** |"
ROW_NVRAM_JSON = "| **NVRAM JSON views (`identity.json`, `creation.json`, `creation-committed.json`)** |"
ROW_NVRAM_RECOVERY = "| **NVRAM cold recovery (`NSNVRC01`, `NSNVRAI1`, `NSNVRCM1`)** |"
ROW_NVRAM_RESET = "| **NVRAM reset & policy migration plans** |"
ROW_FULL_STATE = "| **Full-state archive & restore journal (`NSFSAR01`, `NSFSRS01`)** |"
ROW_SOFTWARE_UPDATE = "| **Software Update receipt (`software-update-schedule.json`)** |"
ROW_GUEST_TOOLS = "| **Guest Tools manifest, bundle & stamp** |"
ROW_SNAPSHOT = "| **Whole-machine snapshot bundle (`#50`, `#74`)** |"
ROW_PDF_CONVERTER = "| **PDF converter manifest (`pdf-converter.json`)** |"
ROW_MAC_POINTER = "| **Mac pointer document (`.sheepstation`)** |"
ROW_SHEEPPKG_TRUST = "| **SheepPkg v2 trust store (`sheeppkg-v2-trust.json`)** |"
ROW_UPGRADE_DISC = "| **SheepStation Upgrade Disc catalog (`*.sheeppkg.json`)** |"
ROW_EXTFS_CNID = "| **ExtFS CNID snapshot (`kHleDrivers` ExtFS CNID table)** |"


@dataclass(frozen=True)
class FormatSpec:
    format_id: str
    source_path: str
    pattern: str
    expected: str
    row_prefix: str
    row_column: str  # "version" (col 3) or "stamp" (col 2)
    inventory_tokens: tuple[str, ...]
    compat_tokens: tuple[str, ...] = ()


FORMAT_SPECS: tuple[FormatSpec, ...] = (
    FormatSpec(
        format_id="mcp_clients_schema",
        source_path="SheepStation/core/src/mcp/auth.rs",
        pattern=r'let payload = ClientsFile \{\s*schema:\s*(\d+)',
        expected="1",
        row_prefix="| **MCP clients (`clients.json`)** |",
        row_column="version",
        inventory_tokens=("`auth.rs`", "clients.json"),
    ),
    FormatSpec(
        format_id="mcp_audit_filename",
        source_path="SheepStation/core/src/mcp/audit.rs",
        pattern=r'AUDIT_FILE_NAME: &str = "([^"]+)"',
        expected="audit.jsonl",
        row_prefix="| **MCP audit (`audit.jsonl`)** |",
        row_column="stamp",
        inventory_tokens=("`audit.rs`", "Unversioned"),
    ),
    FormatSpec(
        format_id="unclassic_manifest_schema",
        source_path="SheepStation/src-tauri/unclassic-runtime.json",
        pattern=r'"schemaVersion":\s*(\d+)',
        expected="1",
        row_prefix="| **UnClassic runtime manifest** |",
        row_column="version",
        inventory_tokens=("`unclassic_runtime.rs`", "unclassic-runtime.json"),
    ),
    FormatSpec(
        format_id="unclassic_reader_schema",
        source_path="SheepStation/core/src/unclassic_runtime.rs",
        pattern=r'manifest\.schema_version != (\d+)',
        expected="1",
        row_prefix="| **UnClassic runtime manifest** |",
        row_column="version",
        inventory_tokens=("`unclassic_runtime.rs`", "unclassic-runtime.json"),
    ),
    FormatSpec(
        format_id="snapshot_clocks_writer",
        source_path="SheepShaver/src/Unix/vm_snapshot_runtime.cpp",
        pattern=r'w\.WriteU32\((\d+)u\)\s*\|\|\s*!w\.WriteU32\(ticks_16a\)',
        expected="2",
        row_prefix="| **Snapshot clock payload** |",
        row_column="version",
        inventory_tokens=("`vm_snapshot_runtime.cpp`", "kClocks"),
    ),
    FormatSpec(
        format_id="snapshot_clocks_reader",
        source_path="SheepShaver/src/Unix/vm_snapshot_runtime.cpp",
        pattern=r'ver != 1u && ver != (\d+)u',
        expected="2",
        row_prefix="| **Snapshot clock payload** |",
        row_column="version",
        inventory_tokens=("`vm_snapshot_runtime.cpp`", "kClocks"),
    ),
    FormatSpec(
        format_id="vms_json_schema",
        source_path="SheepStation/core/src/manifest_store.rs",
        pattern=r"e\.schema\s*!=\s*(\d+)",
        expected="2",
        row_prefix=ROW_VMS,
        row_column="version",
        inventory_tokens=("vms.json", "manifest_store.rs", "`2`"),
        compat_tokens=("`vms.json`", "`schema: 2`"),
    ),
    FormatSpec(
        format_id="nvram_store_magic",
        source_path="SheepShaver/src/machine/nvram_image.cpp",
        pattern=r'memcpy\(b\.data\(\),\s*"([A-Z0-9]+)"\s*,\s*8\)',
        expected="NSNVRAM1",
        row_prefix=ROW_NVRAM_STORE,
        row_column="stamp",
        inventory_tokens=("`NSNVRAM1`", "nvram_image.cpp"),
        compat_tokens=("`NSNVRAM1` v1",),
    ),
    FormatSpec(
        format_id="nvram_store_version",
        source_path="SheepShaver/src/machine/nvram_image.cpp",
        pattern=r"put\(b,\s*8,\s*(\d+),\s*4\)",
        expected="1",
        row_prefix=ROW_NVRAM_STORE,
        row_column="version",
        inventory_tokens=("`NSNVRAM1`", "`1`"),
        compat_tokens=("`NSNVRAM1` v1",),
    ),
    FormatSpec(
        format_id="nvram_launch_intent_magic",
        source_path="SheepShaver/src/Unix/nvram_launch_owner.cpp",
        pattern=r'const char magic\[\]\s*=\s*"([A-Z0-9]+)"',
        expected="NSNVI001",
        row_prefix=ROW_NVRAM_INTENT,
        row_column="stamp",
        inventory_tokens=("`NSNVI001`", "nvram_launch_owner.cpp"),
    ),
    FormatSpec(
        format_id="nvram_launch_intent_schema",
        source_path="SheepShaver/src/Unix/nvram_launch_owner.cpp",
        pattern=r"le32\(bytes,\s*8,\s*(\d+)\)",
        expected="1",
        row_prefix=ROW_NVRAM_INTENT,
        row_column="version",
        inventory_tokens=("`NSNVI001`", "`1`"),
    ),
    FormatSpec(
        format_id="nvram_ownership_intent_magic_rs",
        source_path="SheepStation/core/src/nvram_ownership.rs",
        pattern=r'bytes\[\.\.8\]\.copy_from_slice\(b"([A-Z0-9]+)"\)',
        expected="NSNVI001",
        row_prefix=ROW_NVRAM_INTENT,
        row_column="stamp",
        inventory_tokens=("`NSNVI001`", "nvram_ownership.rs"),
    ),
    FormatSpec(
        format_id="nvram_ownership_json_schema_rs",
        source_path="SheepStation/core/src/nvram_ownership.rs",
        pattern=r'if self\.schema != (\d+)\s*\|\|\s*self\.provenance != "explicit-new-vm-v1"',
        expected="1",
        row_prefix=ROW_NVRAM_JSON,
        row_column="version",
        inventory_tokens=('`"schema": 1`', "nvram_ownership.rs"),
    ),
    FormatSpec(
        format_id="nvram_recovery_plan_magic",
        source_path="SheepShaver/src/Unix/nvram_recovery_owner.cpp",
        pattern=r'text_put\(b,0,"([A-Z0-9]+)"\);recovery_put\(b,8,1,4\);recovery_put\(b,12,b\.size\(\),4\)',
        expected="NSNVRC01",
        row_prefix=ROW_NVRAM_RECOVERY,
        row_column="stamp",
        inventory_tokens=("`NSNVRC01`", "nvram_recovery_owner.cpp"),
    ),
    FormatSpec(
        format_id="nvram_recovery_completion_magic",
        source_path="SheepShaver/src/Unix/nvram_recovery_owner.cpp",
        pattern=r'Bytes b\(320,0\);text_put\(b,0,"([A-Z0-9]+)"\)',
        expected="NSNVRCM1",
        row_prefix=ROW_NVRAM_RECOVERY,
        row_column="stamp",
        inventory_tokens=("`NSNVRCM1`", "nvram_recovery_owner.cpp"),
    ),
    FormatSpec(
        format_id="nvram_recovery_archive_id_magic",
        source_path="SheepShaver/src/Unix/nvram_recovery_owner.cpp",
        pattern=r'Bytes b\(256,0\);text_put\(b,0,"([A-Z0-9]+)"\)',
        expected="NSNVRAI1",
        row_prefix=ROW_NVRAM_RECOVERY,
        row_column="stamp",
        inventory_tokens=("`NSNVRAI1`", "nvram_recovery_owner.cpp"),
    ),
    FormatSpec(
        format_id="nvram_reset_plan_schema_rs",
        source_path="SheepStation/core/src/nvram_reset.rs",
        pattern=r"if plan\.schema != (\d+)\s*\|\|\s*plan\.profile != id",
        expected="1",
        row_prefix=ROW_NVRAM_RESET,
        row_column="version",
        inventory_tokens=('`"schema": 1`', "nvram_reset.rs"),
    ),
    FormatSpec(
        format_id="profile_policy_plan_schema_rs",
        source_path="SheepStation/core/src/profile_policy.rs",
        pattern=r"if plan\.schema != (\d+)",
        expected="1",
        row_prefix=ROW_NVRAM_RESET,
        row_column="version",
        inventory_tokens=('`"schema": 1`', "profile_policy.rs"),
    ),
    FormatSpec(
        format_id="full_state_archive_magic",
        source_path="SheepShaver/src/Unix/nvram_full_state_archive.hpp",
        pattern=r'std::memcmp\(b\.data\(\),"([A-Z0-9]+)",8\)',
        expected="NSFSAR01",
        row_prefix=ROW_FULL_STATE,
        row_column="stamp",
        inventory_tokens=("`NSFSAR01`", "nvram_full_state_archive.hpp"),
        compat_tokens=("`NSFSAR01`/`NSFSRS01` v1",),
    ),
    FormatSpec(
        format_id="full_state_archive_version",
        source_path="SheepShaver/src/Unix/nvram_full_state_archive.hpp",
        pattern=r"if\(u32\(\)!=(\d+)\)return Error::version;",
        expected="1",
        row_prefix=ROW_FULL_STATE,
        row_column="version",
        inventory_tokens=("`NSFSAR01`", "`1`"),
        compat_tokens=("`NSFSAR01`/`NSFSRS01` v1",),
    ),
    FormatSpec(
        format_id="full_state_restore_magic",
        source_path="SheepShaver/src/Unix/nvram_full_state_restore.hpp",
        pattern=r'std::memcmp\(bytes\.data\(\),"([A-Z0-9]+)",8\)',
        expected="NSFSRS01",
        row_prefix=ROW_FULL_STATE,
        row_column="stamp",
        inventory_tokens=("`NSFSRS01`", "nvram_full_state_restore.hpp"),
        compat_tokens=("`NSFSAR01`/`NSFSRS01` v1",),
    ),
    FormatSpec(
        format_id="software_update_schema",
        source_path="SheepStation/core/src/software_update.rs",
        pattern=r"pub const SCHEMA:\s*u32\s*=\s*(\d+);",
        expected="2",
        row_prefix=ROW_SOFTWARE_UPDATE,
        row_column="version",
        inventory_tokens=("software-update-schedule.json", "software_update.rs", "`2`"),
        compat_tokens=("Software Update", "`schema: 2`"),
    ),
    FormatSpec(
        format_id="guest_tools_schema_rs",
        source_path="SheepStation/core/src/guest_tools.rs",
        pattern=r'pub const SCHEMA:\s*&str\s*=\s*"([^"]+)";',
        expected="sheepstation-guest-tools/1",
        row_prefix=ROW_GUEST_TOOLS,
        row_column="stamp",
        inventory_tokens=('"sheepstation-guest-tools/1"', "guest_tools.rs"),
        compat_tokens=("`sheepstation-guest-tools/1`",),
    ),
    FormatSpec(
        format_id="guest_tools_bundle_schema_rs",
        source_path="SheepStation/core/src/guest_tools.rs",
        pattern=r'pub const BUNDLE_SCHEMA:\s*&str\s*=\s*"([^"]+)";',
        expected="sheepstation-guest-tools-bundle/1",
        row_prefix=ROW_GUEST_TOOLS,
        row_column="stamp",
        inventory_tokens=('"sheepstation-guest-tools-bundle/1"', "guest_tools.rs"),
    ),
    FormatSpec(
        format_id="guest_tools_stamp_schema_rs",
        source_path="SheepStation/core/src/guest_tools.rs",
        pattern=r'const STAMP_SCHEMA:\s*&str\s*=\s*"([^"]+)";',
        expected="sheepstation-guest-tools-stamp/1",
        row_prefix=ROW_GUEST_TOOLS,
        row_column="stamp",
        inventory_tokens=('"sheepstation-guest-tools-stamp/1"', "guest_tools.rs"),
    ),
    FormatSpec(
        format_id="guest_tools_schema_py",
        source_path="SheepShaver/tools/make-guest-tools-disc.py",
        pattern=r'^SCHEMA\s*=\s*"([^"]+)"',
        expected="sheepstation-guest-tools/1",
        row_prefix=ROW_GUEST_TOOLS,
        row_column="stamp",
        inventory_tokens=('"sheepstation-guest-tools/1"', "make-guest-tools-disc.py"),
        compat_tokens=("`sheepstation-guest-tools/1`",),
    ),
    FormatSpec(
        format_id="guest_tools_bundle_schema_py",
        source_path="SheepShaver/tools/make-guest-tools-disc.py",
        pattern=r'^BUNDLE_SCHEMA\s*=\s*"([^"]+)"',
        expected="sheepstation-guest-tools-bundle/1",
        row_prefix=ROW_GUEST_TOOLS,
        row_column="stamp",
        inventory_tokens=('"sheepstation-guest-tools-bundle/1"', "make-guest-tools-disc.py"),
    ),
    FormatSpec(
        format_id="guest_tools_schema_json",
        source_path="SheepShaver/tools/guest-tools/guest-tools.json",
        pattern=r'"schema"\s*:\s*"([^"]+)"',
        expected="sheepstation-guest-tools/1",
        row_prefix=ROW_GUEST_TOOLS,
        row_column="stamp",
        inventory_tokens=('"sheepstation-guest-tools/1"', "guest-tools.json"),
        compat_tokens=("`sheepstation-guest-tools/1`",),
    ),
    FormatSpec(
        format_id="snapshot_format_version_rs",
        source_path="SheepStation/core/src/snapshots.rs",
        pattern=r"pub const SNAPSHOT_FORMAT_VERSION:\s*u32\s*=\s*(\d+);",
        expected="1",
        row_prefix=ROW_SNAPSHOT,
        row_column="version",
        inventory_tokens=("snapshots.rs", "`format_version`: 1", "`1`"),
        compat_tokens=("`format_version: 1`", "`SSVMST01`"),
    ),
    FormatSpec(
        format_id="snapshot_format_version_h",
        source_path="SheepShaver/src/include/vm_snapshot.h",
        pattern=r"static const uint32_t kFormatVersion\s*=\s*(\d+)u;",
        expected="1",
        row_prefix=ROW_SNAPSHOT,
        row_column="version",
        inventory_tokens=("vm_snapshot.h", "`format_version = 1`", "`1`"),
        compat_tokens=("`format_version: 1`", "`SSVMST01`"),
    ),
    FormatSpec(
        format_id="snapshot_state_magic_cpp",
        source_path="SheepShaver/src/machine/vm_snapshot.cpp",
        pattern=r"kStateMagic\[8\]\s*=\s*\{([^}]+)\}",
        expected="SSVMST01",
        row_prefix=ROW_SNAPSHOT,
        row_column="stamp",
        inventory_tokens=("`SSVMST01`", "vm_snapshot.cpp"),
        compat_tokens=("`SSVMST01`",),
    ),
    FormatSpec(
        format_id="snapshot_section_schema_version",
        source_path="SheepShaver/src/Unix/vm_snapshot_runtime.cpp",
        pattern=r"sec->schema_version\s*!=\s*(\d+)u",
        expected="1",
        row_prefix=ROW_SNAPSHOT,
        row_column="version",
        inventory_tokens=("vm_snapshot_runtime.cpp", "`schema_version = 1`", "`1`"),
        compat_tokens=("`schema_version: 1`",),
    ),
    FormatSpec(
        format_id="snapshot_nvram_section_schema_version",
        source_path="SheepShaver/src/Unix/vm_snapshot_runtime.cpp",
        pattern=r"nvram_sec->schema_version\s*!=\s*(\d+)u",
        expected="1",
        row_prefix=ROW_SNAPSHOT,
        row_column="version",
        inventory_tokens=("vm_snapshot_runtime.cpp", "`schema_version = 1`", "`1`"),
        compat_tokens=("`schema_version: 1`",),
    ),
    # The app reads this one section id to decide how to launch a restore (snapshot_state.rs), so
    # the engine and the app must agree on it. Widening either side needs the other.
    FormatSpec(
        format_id="snapshot_nvram_section_id_h",
        source_path="SheepShaver/src/include/vm_snapshot.h",
        pattern=r"kNativeNvram\s*=\s*(\d+)u,",
        expected="8",
        row_prefix=ROW_SNAPSHOT,
        row_column="stamp",
        inventory_tokens=("section id `8`",),
    ),
    FormatSpec(
        format_id="snapshot_nvram_section_id_rs",
        source_path="SheepStation/core/src/snapshot_state.rs",
        pattern=r"const NATIVE_NVRAM_SECTION_ID:\s*u32\s*=\s*(\d+);",
        expected="8",
        row_prefix=ROW_SNAPSHOT,
        row_column="stamp",
        inventory_tokens=("section id `8`", "snapshot_state.rs"),
    ),
    FormatSpec(
        format_id="snapshot_state_format_version_rs",
        source_path="SheepStation/core/src/snapshot_state.rs",
        pattern=r"const STATE_FORMAT_VERSION:\s*u32\s*=\s*(\d+);",
        expected="1",
        row_prefix=ROW_SNAPSHOT,
        row_column="version",
        inventory_tokens=("snapshot_state.rs",),
    ),
    FormatSpec(
        format_id="pdf_converter_schema_version",
        source_path="SheepStation/core/src/printer.rs",
        pattern=r"if manifest\.schema_version\s*!=\s*(\d+)",
        expected="1",
        row_prefix=ROW_PDF_CONVERTER,
        row_column="version",
        inventory_tokens=("pdf-converter.json", "printer.rs", "`1`"),
    ),
    FormatSpec(
        format_id="pdf_converter_manifest_json",
        source_path="SheepStation/src-tauri/pdf-converter.json",
        pattern=r'"schemaVersion"\s*:\s*(\d+)',
        expected="1",
        row_prefix=ROW_PDF_CONVERTER,
        row_column="version",
        inventory_tokens=('"schemaVersion": 1', "pdf-converter.json", "`1`"),
    ),
    FormatSpec(
        format_id="mac_pointer_schema_rs",
        source_path="SheepStation/core/src/mac_pointer.rs",
        pattern=r'pub const MAC_POINTER_SCHEMA:\s*&str\s*=\s*"([^"]+)";',
        expected="sheepstation-mac-pointer/1",
        row_prefix=ROW_MAC_POINTER,
        row_column="stamp",
        inventory_tokens=('"sheepstation-mac-pointer/1"', "mac_pointer.rs"),
        compat_tokens=("`sheepstation-mac-pointer/1`",),
    ),
    FormatSpec(
        format_id="sheeppkg_trust_store_schema_rs",
        source_path="SheepStation/core/src/sheeppkg_v2.rs",
        pattern=r'pub const SHEEPPKG_TRUST_STORE_SCHEMA:\s*&str\s*=\s*"([^"]+)";',
        expected="sheepstation-sheeppkg-trust/1",
        row_prefix=ROW_SHEEPPKG_TRUST,
        row_column="stamp",
        inventory_tokens=('"sheepstation-sheeppkg-trust/1"', "sheeppkg_v2.rs"),
        compat_tokens=("`sheepstation-sheeppkg-trust/1`",),
    ),
    FormatSpec(
        format_id="upgrade_disc_schema_rs",
        source_path="SheepStation/core/src/sheeppkg_v2.rs",
        pattern=r'pub const UPGRADE_DISC_SCHEMA:\s*&str\s*=\s*"([^"]+)";',
        expected="sheepstation-upgrade-disc/1",
        row_prefix=ROW_UPGRADE_DISC,
        row_column="stamp",
        inventory_tokens=('"sheepstation-upgrade-disc/1"', "sheeppkg_v2.rs"),
        compat_tokens=("`sheepstation-upgrade-disc/1`",),
    ),
    FormatSpec(
        format_id="extfs_cnid_save_version",
        source_path="SheepShaver/src/extfs.cpp",
        pattern=r"extfs_put_u32\(buf,\s*&pos,\s*use_v2\s*\?\s*(\d+)u\s*:\s*1u\);",
        expected="2",
        row_prefix=ROW_EXTFS_CNID,
        row_column="version",
        inventory_tokens=("SheepShaver/src/extfs.cpp", "`1`", "`2`"),
    ),
    FormatSpec(
        format_id="extfs_cnid_load_version",
        source_path="SheepShaver/src/extfs.cpp",
        pattern=r"\(ver != 1u && ver != (\d+)u\)",
        expected="2",
        row_prefix=ROW_EXTFS_CNID,
        row_column="version",
        inventory_tokens=("SheepShaver/src/extfs.cpp", "`1`", "`2`"),
    ),
)


def _normalize_extracted(format_id: str, raw_value: str) -> str:
    if format_id == "snapshot_state_magic_cpp":
        chars = re.findall(r"'([^'])'", raw_value)
        return "".join(chars)
    return raw_value


def extract_spec_value(text: str, spec: FormatSpec) -> str:
    m = re.search(spec.pattern, text, re.M)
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


def _is_hex64(value: object) -> bool:
    return isinstance(value, str) and bool(re.fullmatch(r"[0-9a-fA-F]{64}", value))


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


def _validate_mac_pointer(path: Path) -> None:
    data = json.loads(path.read_text(encoding="utf-8"))
    if not isinstance(data, dict) or data.get("schema") != "sheepstation-mac-pointer/1":
        raise ValueError("mac-pointer-v1.json: unexpected schema")
    if not isinstance(data.get("id"), str) or not data["id"]:
        raise ValueError("mac-pointer-v1.json: missing non-empty string 'id'")


def _validate_sheeppkg_trust(path: Path) -> None:
    data = json.loads(path.read_text(encoding="utf-8"))
    if not isinstance(data, dict) or data.get("schema") != "sheepstation-sheeppkg-trust/1":
        raise ValueError("sheeppkg-trust-v1.json: unexpected schema")
    epoch = data.get("epoch")
    if not isinstance(epoch, int) or isinstance(epoch, bool) or epoch < 0:
        raise ValueError("sheeppkg-trust-v1.json: invalid epoch")
    keys = data.get("keys")
    revoked = data.get("revoked_key_ids")
    if not isinstance(keys, list) or not isinstance(revoked, list):
        raise ValueError("sheeppkg-trust-v1.json: keys and revoked_key_ids must be lists")
    seen_ids: set[str] = set()
    for idx, entry in enumerate(keys):
        if not isinstance(entry, dict):
            raise ValueError(f"sheeppkg-trust-v1.json: keys[{idx}] must be an object")
        kid = entry.get("key_id")
        if not isinstance(kid, str) or not kid or kid in seen_ids:
            raise ValueError(f"sheeppkg-trust-v1.json: invalid or duplicate key_id at keys[{idx}]")
        seen_ids.add(kid)
        pub = entry.get("pubkey_x963_hex")
        if not isinstance(pub, str) or not re.fullmatch(r"04[0-9a-f]{128}", pub):
            raise ValueError(f"sheeppkg-trust-v1.json: invalid pubkey_x963_hex at keys[{idx}]")
        added = entry.get("added_epoch")
        if not isinstance(added, int) or isinstance(added, bool) or added < 0 or added > epoch:
            raise ValueError(f"sheeppkg-trust-v1.json: invalid added_epoch at keys[{idx}]")
    for idx, rkid in enumerate(revoked):
        if not isinstance(rkid, str) or not rkid:
            raise ValueError(f"sheeppkg-trust-v1.json: invalid revoked_key_ids[{idx}]")


def _validate_upgrade_disc(path: Path) -> None:
    data = json.loads(path.read_text(encoding="utf-8"))
    if not isinstance(data, dict) or data.get("schema") != "sheepstation-upgrade-disc/1":
        raise ValueError("upgrade-disc-v1.json: unexpected schema")
    valid_os = ("9.2.2", "9.3", "9.5", "9.6")
    if data.get("target_os_version") not in valid_os or data.get("min_os_version") not in valid_os:
        raise ValueError("upgrade-disc-v1.json: invalid OS version")
    if data.get("requires_profile") not in ("faithful", "enhanced"):
        raise ValueError("upgrade-disc-v1.json: invalid requires_profile")
    media = data.get("media")
    if (
        not isinstance(media, dict)
        or not _is_hex64(media.get("image_sha256"))
        or not isinstance(media.get("image_size_bytes"), int)
        or isinstance(media.get("image_size_bytes"), bool)
        or media["image_size_bytes"] <= 0
        or media["image_size_bytes"] > 16 * 1024 * 1024
    ):
        raise ValueError("upgrade-disc-v1.json: invalid media descriptor")
    pkgs = data.get("packages")
    if not isinstance(pkgs, list) or not pkgs:
        raise ValueError("upgrade-disc-v1.json: packages must be non-empty")


def _validate_snapshot_manifest(path: Path) -> None:
    data = json.loads(path.read_text(encoding="utf-8"))
    if not isinstance(data, dict) or data.get("format_version") != 1:
        raise ValueError("snapshot-manifest-v1.json: expected format_version == 1")
    for field in ("rom_digest_sha256", "snapshot_digest"):
        if not _is_hex64(data.get(field)):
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

    ram_layout = data.get("ram_layout")
    if not isinstance(ram_layout, dict):
        raise ValueError("snapshot-manifest-v1.json: missing ram_layout object")
    for region in ("ram", "emu_lowmem", "nvram", "state"):
        entry = ram_layout.get(region)
        if not isinstance(entry, dict):
            raise ValueError(f"snapshot-manifest-v1.json: missing ram_layout.{region}")
        if not isinstance(entry.get("filename"), str) or not entry["filename"].strip():
            raise ValueError(f"snapshot-manifest-v1.json: invalid ram_layout.{region}.filename")
        if (
            not isinstance(entry.get("size_bytes"), int)
            or entry["size_bytes"] <= 0
            or not isinstance(entry.get("payload_bytes"), int)
            or entry["payload_bytes"] <= 0
        ):
            raise ValueError(f"snapshot-manifest-v1.json: invalid ram_layout.{region} sizes")
        if not _is_hex64(entry.get("sha256")):
            raise ValueError(f"snapshot-manifest-v1.json: invalid ram_layout.{region}.sha256")
    vram = ram_layout.get("vram")
    if not isinstance(vram, dict):
        raise ValueError("snapshot-manifest-v1.json: missing ram_layout.vram")
    if not isinstance(vram.get("filename"), str) or not vram["filename"].strip():
        raise ValueError("snapshot-manifest-v1.json: invalid ram_layout.vram.filename")
    if not _is_hex64(vram.get("sha256")):
        raise ValueError("snapshot-manifest-v1.json: invalid ram_layout.vram.sha256")
    if (
        not isinstance(vram.get("size_bytes"), int)
        or vram["size_bytes"] <= 0
        or not isinstance(vram.get("width"), int)
        or vram["width"] <= 0
        or not isinstance(vram.get("height"), int)
        or vram["height"] <= 0
        or vram.get("depth") not in (1, 2, 4, 8, 16, 32)
        or not isinstance(vram.get("bytes_per_row"), int)
        or vram["bytes_per_row"] <= 0
    ):
        raise ValueError("snapshot-manifest-v1.json: invalid ram_layout.vram geometry")

    disks = data.get("disks")
    if not isinstance(disks, list):
        raise ValueError("snapshot-manifest-v1.json: disks must be a list")
    for idx, disk in enumerate(disks):
        if not isinstance(disk, dict):
            raise ValueError(f"snapshot-manifest-v1.json: disks[{idx}] must be an object")
        for sfield in ("role", "path"):
            if not isinstance(disk.get(sfield), str) or not disk[sfield].strip():
                raise ValueError(f"snapshot-manifest-v1.json: invalid disks[{idx}].{sfield}")
        if not isinstance(disk.get("size_bytes"), int) or disk["size_bytes"] < 0:
            raise ValueError(f"snapshot-manifest-v1.json: invalid disks[{idx}].size_bytes")
        if not _is_hex64(disk.get("sha256")):
            raise ValueError(f"snapshot-manifest-v1.json: invalid disks[{idx}].sha256")
        if not isinstance(disk.get("read_only"), bool) or not isinstance(disk.get("mounted"), bool):
            raise ValueError(f"snapshot-manifest-v1.json: invalid disks[{idx}] booleans")

    clock = data.get("clock_policy")
    if not isinstance(clock, dict) or clock.get("mode") not in ("frozen", "resync_rtc"):
        raise ValueError("snapshot-manifest-v1.json: invalid clock_policy.mode")
    for cfield in ("ticks_16a", "mac_time_20c", "tb_raw"):
        if not isinstance(clock.get(cfield), int) or clock[cfield] < 0:
            raise ValueError(f"snapshot-manifest-v1.json: invalid clock_policy.{cfield}")

    net = data.get("network")
    if not isinstance(net, dict) or net.get("mode") not in ("none", "slirp", "vde"):
        raise ValueError("snapshot-manifest-v1.json: invalid network.mode")
    mac = net.get("mac_address", "")
    if not isinstance(mac, str) or not re.fullmatch(r"(?:[0-9a-fA-F]{2}:){5}[0-9a-fA-F]{2}", mac):
        raise ValueError("snapshot-manifest-v1.json: invalid network.mac_address")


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


def _validate_state_sections(last_id: int) -> Callable[[Path], None]:
    """A state written by the engine's StateTlvWriter: section n holds n bytes of value n."""
    def validate(path: Path) -> None:
        _validate_state_header(path)
        raw = path.read_bytes()
        offset, ids = 24, []
        while offset < len(raw) - 32:
            section, schema, length, crc = struct.unpack_from("<IIII", raw, offset)
            payload = raw[offset + 16:offset + 16 + length]
            if schema != 1 or payload != bytes([section]) * section or zlib.crc32(payload) != crc:
                raise ValueError(f"{path.name}: invalid section {section}")
            ids.append(section)
            offset += 16 + length
        if ids != list(range(1, last_id + 1)) or struct.unpack_from("<I", raw, 16)[0] != last_id:
            raise ValueError(f"{path.name}: expected sections 1..{last_id}, found {ids}")
    return validate


FIXTURE_VALIDATORS: dict[str, Callable[[Path], None]] = {
    "vms-legacy-array.json": _validate_vms_legacy_array,
    "vms-schema2.json": _validate_vms_schema2,
    "software-update-schema1.json": _validate_software_update(1),
    "software-update-schema2.json": _validate_software_update(2),
    "guest-tools-v1.json": _validate_guest_tools,
    "mac-pointer-v1.json": _validate_mac_pointer,
    "sheeppkg-trust-v1.json": _validate_sheeppkg_trust,
    "upgrade-disc-v1.json": _validate_upgrade_disc,
    "snapshot-manifest-v1.json": _validate_snapshot_manifest,
    "nvram-store-v1.bin": _validate_nvram_store,
    "state-header-v1.bin": _validate_state_header,
    "state-sections-1-7-v1.bin": _validate_state_sections(7),
    "state-sections-1-8-v1.bin": _validate_state_sections(8),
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


def _inventory_rows(inv_text: str) -> dict[str, list[str]]:
    rows: dict[str, list[str]] = {}
    for line in inv_text.splitlines():
        if not line.startswith("| **"):
            continue
        cells = [c.strip() for c in line.strip().strip("|").split("|")]
        if len(cells) >= 6:
            rows[line] = cells
    return rows


def _extract_compat_section(doc_text: str) -> str | None:
    lines = doc_text.splitlines()
    start_idx: int | None = None
    start_level = 0
    for idx, line in enumerate(lines):
        m = re.match(r"^(#{2,3})\s+Compatibility\b", line)
        if m:
            start_idx = idx + 1
            start_level = len(m.group(1))
            break
    if start_idx is None:
        return None
    end_idx = len(lines)
    for idx in range(start_idx, len(lines)):
        m = re.match(r"^(#{1,6})\s+", lines[idx])
        if m and len(m.group(1)) <= start_level:
            end_idx = idx
            break
    return "\n".join(lines[start_idx:end_idx])


def check_docs_sync(root: Path, specs: tuple[FormatSpec, ...] = FORMAT_SPECS) -> list[str]:
    errors: list[str] = []
    inv_path = root / PERSISTENT_FORMATS_DOC
    if not inv_path.is_file():
        return [f"missing format inventory doc: {PERSISTENT_FORMATS_DOC}"]
    inv_text = inv_path.read_text(encoding="utf-8")
    inv_rows = _inventory_rows(inv_text)

    compat_sections: dict[str, str] = {}
    for doc_rel in (CHANGELOG_DOC, RELEASE_NOTES_DOC):
        doc_path = root / doc_rel
        if not doc_path.is_file():
            errors.append(f"missing release doc: {doc_rel}")
            continue
        section = _extract_compat_section(doc_path.read_text(encoding="utf-8"))
        if section is None:
            errors.append(f"{doc_rel}: missing Compatibility section")
        else:
            compat_sections[doc_rel] = section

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

        matching = [(row, cells) for row, cells in inv_rows.items() if row.startswith(spec.row_prefix)]
        if len(matching) != 1:
            errors.append(
                f"{PERSISTENT_FORMATS_DOC} must contain exactly one table row starting with "
                f"{spec.row_prefix!r} for {spec.format_id} (found {len(matching)})"
            )
            continue
        row_line, cells = matching[0]
        target_cell = cells[3] if spec.row_column == "version" else cells[2]
        expected_cell_token = f"`{actual}`"
        if spec.row_column == "version":
            if not (target_cell == expected_cell_token or target_cell.startswith(expected_cell_token + " ")):
                errors.append(
                    f"{PERSISTENT_FORMATS_DOC} row {spec.row_prefix!r} Version/schema cell "
                    f"{target_cell!r} does not start with {expected_cell_token!r} for {spec.format_id}"
                )
        else:
            if actual not in target_cell:
                errors.append(
                    f"{PERSISTENT_FORMATS_DOC} row {spec.row_prefix!r} Stamp/magic cell "
                    f"{target_cell!r} does not document {actual!r} for {spec.format_id}"
                )

        # Normalize backticked key/value phrasing in row text so either `"schema": 1` or `schema: 1`
        # is verified cleanly within this exact row only.
        for token in spec.inventory_tokens:
            if token == '`"schema": 1`':
                if '"schema": 1' not in row_line:
                    errors.append(
                        f"{PERSISTENT_FORMATS_DOC} row {spec.row_prefix!r} missing '\"schema\": 1' "
                        f"for {spec.format_id}"
                    )
            elif token == "`format_version`: 1":
                if '"format_version": 1' not in row_line:
                    errors.append(
                        f"{PERSISTENT_FORMATS_DOC} row {spec.row_prefix!r} missing '\"format_version\": 1' "
                        f"for {spec.format_id}"
                    )
            elif token not in row_line:
                errors.append(
                    f"{PERSISTENT_FORMATS_DOC} row {spec.row_prefix!r} missing expected token {token!r} "
                    f"for {spec.format_id}"
                )

        for doc_rel, section in compat_sections.items():
            for ctok in spec.compat_tokens:
                if ctok not in section:
                    errors.append(
                        f"{doc_rel} Compatibility section missing {ctok!r} for {spec.format_id}"
                    )
    return errors


def _git_show(root: Path, rev: str, rel_path: str, _depth: int = 0) -> str | None:
    if _depth > 5:
        return None
    tree_proc = subprocess.run(
        ["git", "-C", str(root), "ls-tree", rev, "--", rel_path],
        capture_output=True,
        text=True,
        check=False,
        timeout=60,
    )
    is_symlink = tree_proc.returncode == 0 and tree_proc.stdout.startswith("120000 ")
    proc = subprocess.run(
        ["git", "-C", str(root), "show", f"{rev}:{rel_path}"],
        capture_output=True,
        text=True,
        check=False,
        timeout=60,
    )
    if proc.returncode != 0:
        return None
    if is_symlink:
        target = posixpath.normpath(
            posixpath.join(posixpath.dirname(rel_path), proc.stdout.strip())
        )
        return _git_show(root, rev, target, _depth + 1)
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

    for rel_doc in (CHANGELOG_DOC, RELEASE_NOTES_DOC):
        cur_file = root / rel_doc
        if not cur_file.is_file():
            continue
        cur_text = cur_file.read_text(encoding="utf-8")
        old_text = _git_show(root, base_rev, rel_doc)
        if old_text is not None and cur_text == old_text:
            names = ", ".join(s.format_id for s, _, _ in drifted)
            errors.append(
                f"format version/magic changed ({names}) since {base_rev} without updating {rel_doc}"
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
        default=Path(__file__).resolve().parents[3],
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
