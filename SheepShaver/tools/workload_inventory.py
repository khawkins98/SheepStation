#!/usr/bin/env python3
"""Validate the representative NewWorld workload inventory without third-party modules."""

from __future__ import annotations

import json
from pathlib import Path
import re
import sys
from typing import Any


SHEEPSHAVER = Path(__file__).resolve().parents[1]
INVENTORY = SHEEPSHAVER / "e2e" / "workloads.json"
SCHEMA = SHEEPSHAVER / "e2e" / "workloads.schema.json"
REQUIRED_CATEGORIES = {"game", "image-processing", "productivity"}
# "blocked" keeps a workload's entrypoint and evidence contract in the inventory while
# declaring that it is not currently runnable/scored as qualified (photoshop701-unsharp is
# expected to FAIL until #1898's blockers land). A blocked entry must name its tracking
# issue so the reason is followable, and a qualified entry must not carry one, so "has a
# tracker" and "is blocked" cannot drift apart. The validator does NOT check that the
# tracker is open or that the workload really fails; it records a declared state only.
BLOCKED_STATUS = "blocked"
VALID_STATUSES = {"qualified-correctness", "qualified-timing", BLOCKED_STATUS}
TRACKER_RE = re.compile(r"^#[1-9][0-9]*$")
VALID_ARCHITECTURES = {"powerpc-native", "mixed-mode", "68k"}
VALID_LICENSES = {"private-commercial", "private-demo"}
ID_RE = re.compile(r"^[a-z0-9][a-z0-9-]+$")


def _object_required(schema: dict[str, Any]) -> set[str]:
    return set(schema.get("required", ()))


def validate(data: Any, schema: Any, sheepshaver: Path = SHEEPSHAVER) -> list[str]:
    errors: list[str] = []
    if not isinstance(data, dict):
        return ["inventory root must be an object"]
    if not isinstance(schema, dict):
        return ["schema root must be an object"]

    missing_root = _object_required(schema) - set(data)
    if missing_root:
        errors.append(f"inventory root lacks: {', '.join(sorted(missing_root))}")
    unknown_root = set(data) - set(schema.get("properties", {}))
    if unknown_root:
        errors.append(f"inventory root has unknown fields: {', '.join(sorted(unknown_root))}")
    if data.get("schema_version") != 1:
        errors.append("schema_version must be 1")
    workloads = data.get("workloads")
    if not isinstance(workloads, list) or len(workloads) < 3:
        return errors + ["workloads must contain at least three entries"]

    item_schema = schema.get("properties", {}).get("workloads", {}).get("items", {})
    required = _object_required(item_schema)
    allowed = set(item_schema.get("properties", {}))
    entry_schema = item_schema.get("properties", {}).get("entrypoint", {})
    media_schema = item_schema.get("properties", {}).get("media", {}).get("items", {})
    base = (sheepshaver / "Makefile").resolve().parent
    seen: set[Path] = set()
    makefile_parts: list[str] = []

    def _walk_make(path: Path) -> None:
        real = path.resolve()
        if real in seen:
            return
        seen.add(real)
        text = path.read_text()
        makefile_parts.append(text)
        for line in text.splitlines():
            m = re.match(r"^(-?)include\s+(.+)$", line.strip())
            if not m:
                continue
            optional = m.group(1) == "-"
            for tok in m.group(2).split():
                if not tok.startswith("mk/") or "$" in tok or any(c in tok for c in "*?["):
                    continue
                inc = (base / tok).resolve()
                try:
                    inc.relative_to(base)
                except ValueError as exc:
                    raise ValueError(f"include escapes Makefile directory: {tok}") from exc
                if not inc.exists():
                    if optional:
                        continue
                    raise FileNotFoundError(inc)
                _walk_make(inc)

    _walk_make(sheepshaver / "Makefile")
    makefile = "\n".join(makefile_parts)
    make_targets = set(re.findall(r"^([A-Za-z0-9_.-]+)\s*:", makefile, re.MULTILINE))
    ids: set[str] = set()
    categories: set[str] = set()

    for index, workload in enumerate(workloads):
        label = f"workloads[{index}]"
        if not isinstance(workload, dict):
            errors.append(f"{label} must be an object")
            continue
        missing = required - set(workload)
        if missing:
            errors.append(f"{label} lacks: {', '.join(sorted(missing))}")
            continue
        unknown = set(workload) - allowed
        if unknown:
            errors.append(f"{label} has unknown fields: {', '.join(sorted(unknown))}")

        workload_id = workload["id"]
        if not isinstance(workload_id, str) or not ID_RE.fullmatch(workload_id):
            errors.append(f"{label}.id is not a stable lowercase identifier")
        elif workload_id in ids:
            errors.append(f"duplicate workload id: {workload_id}")
        else:
            ids.add(workload_id)

        category = workload["category"]
        if category not in REQUIRED_CATEGORIES:
            errors.append(f"{label}.category is unsupported: {category!r}")
        else:
            categories.add(category)
        if workload["status"] not in VALID_STATUSES:
            errors.append(f"{label}.status is unsupported: {workload['status']!r}")
        tracker = workload.get("tracker")
        if workload["status"] == BLOCKED_STATUS:
            if tracker is None:
                errors.append(f"{label}: blocked status requires a tracker (e.g. \"#1898\")")
            elif not isinstance(tracker, str) or not TRACKER_RE.fullmatch(tracker):
                errors.append(
                    f"{label}.tracker must be an issue reference like \"#1898\": {tracker!r}")
        elif tracker is not None:
            errors.append(f"{label}.tracker is only valid with blocked status")
        if workload["guest_architecture"] not in VALID_ARCHITECTURES:
            errors.append(
                f"{label}.guest_architecture is unsupported: {workload['guest_architecture']!r}")

        entrypoint = workload["entrypoint"]
        if not isinstance(entrypoint, dict):
            errors.append(f"{label}.entrypoint must be an object")
        else:
            missing_entry = _object_required(entry_schema) - set(entrypoint)
            unknown_entry = set(entrypoint) - set(entry_schema.get("properties", {}))
            if missing_entry:
                errors.append(
                    f"{label}.entrypoint lacks: {', '.join(sorted(missing_entry))}")
            if unknown_entry:
                errors.append(
                    f"{label}.entrypoint has unknown fields: {', '.join(sorted(unknown_entry))}")
            target = entrypoint.get("make_target")
            script = entrypoint.get("script")
            environment = entrypoint.get("environment")
            if target not in make_targets:
                errors.append(f"{label} names absent Make target {target!r}")
            if not isinstance(script, str) or not (sheepshaver / script).is_file():
                errors.append(f"{label} names absent entry script {script!r}")
            if not isinstance(environment, dict) or not all(
                    isinstance(key, str) and isinstance(value, str)
                    for key, value in environment.items()):
                errors.append(f"{label}.entrypoint.environment must map strings to strings")

        media = workload["media"]
        if not isinstance(media, list) or not media:
            errors.append(f"{label}.media must name at least one prerequisite")
        else:
            for media_index, item in enumerate(media):
                media_label = f"{label}.media[{media_index}]"
                if not isinstance(item, dict):
                    errors.append(f"{media_label} must be an object")
                    continue
                missing_media = _object_required(media_schema) - set(item)
                unknown_media = set(item) - set(media_schema.get("properties", {}))
                if missing_media:
                    errors.append(
                        f"{media_label} lacks: {', '.join(sorted(missing_media))}")
                if unknown_media:
                    errors.append(
                        f"{media_label} has unknown fields: {', '.join(sorted(unknown_media))}")
                if item.get("license") not in VALID_LICENSES:
                    errors.append(f"{media_label}.license is unsupported")
                if item.get("redistributable") is not False:
                    errors.append(f"{media_label} must preserve the private-media boundary")
                for field in ("description", "source"):
                    if not isinstance(item.get(field), str) or not item[field].strip():
                        errors.append(f"{media_label}.{field} must be non-empty")

        if not isinstance(workload["scored_boundary"], str) or not workload["scored_boundary"].strip():
            errors.append(f"{label}.scored_boundary must be non-empty")
        evidence = workload["completion_evidence"]
        if not isinstance(evidence, list) or len(evidence) < 2 or not all(
                isinstance(value, str) and value.strip() for value in evidence):
            errors.append(f"{label}.completion_evidence must contain at least two checks")
        timeout = workload["timeout_seconds"]
        if not isinstance(timeout, int) or isinstance(timeout, bool) or not 1 <= timeout <= 3600:
            errors.append(f"{label}.timeout_seconds must be an integer from 1 to 3600")

    absent_categories = REQUIRED_CATEGORIES - categories
    if absent_categories:
        errors.append(
            "inventory lacks representative categories: " + ", ".join(sorted(absent_categories)))
    return errors


def summary(data: dict[str, Any]) -> str:
    """Describe a validated inventory for the PASS line, naming each blocked workload and its
    tracker so the gate output never counts a blocked workload as qualified."""
    workloads = data["workloads"]
    blocked = [item for item in workloads if item["status"] == BLOCKED_STATUS]
    text = (f"{len(workloads)} workloads; {len(workloads) - len(blocked)} qualified; "
            f"categories={','.join(sorted(REQUIRED_CATEGORIES))}")
    if blocked:
        text += "; " + ", ".join(
            f"{item['id']} blocked on {item['tracker']}" for item in blocked)
    return text


def main() -> int:
    data = json.loads(INVENTORY.read_text())
    schema = json.loads(SCHEMA.read_text())
    errors = validate(data, schema)
    if errors:
        for error in errors:
            print(f"workload_inventory: FAIL: {error}", file=sys.stderr)
        return 1
    print(f"workload_inventory: PASS ({summary(data)})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
