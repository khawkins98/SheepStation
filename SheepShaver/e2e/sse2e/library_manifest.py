"""Read-only library format admission for acceptance harnesses.

Match manifest_store.rs's Envelope/profile_id/token contract before projecting
profiles. This is not a CAS snapshot or permission to mutate the library: cleanup
must still bind HOME, the exact live slot lease, PID and start time separately.
"""
from __future__ import annotations

import json
import re
from pathlib import Path
from typing import Any


def decode_manifest(value: Any) -> list[dict[str, Any]]:
    """Admit the legacy array or the complete schema-2 envelope; never guess."""
    incarnations = None
    if isinstance(value, list):
        profiles = value
    elif isinstance(value, dict):
        if (set(value) != {"schema", "revision", "profiles", "incarnations"}
                or type(value["schema"]) is not int or value["schema"] != 2
                or not _token(value["revision"])
                or not isinstance(value["profiles"], list)
                or not isinstance(value["incarnations"], dict)):
            raise ValueError("invalid library schema/revision/envelope")
        profiles = value["profiles"]
        incarnations = value["incarnations"]
    else:
        raise ValueError("library must be a legacy array or schema-2 envelope")

    ids: set[str] = set()
    for profile in profiles:
        name = profile.get("id") if isinstance(profile, dict) else None
        if (not isinstance(name, str) or not name or len(name.encode("utf-8")) > 255
                or name in {".", ".."} or any(c in name for c in ("/", "\\", "\0"))):
            raise ValueError("invalid profile ID")
        if name in ids:
            raise ValueError("duplicate profile ID")
        ids.add(name)
    if incarnations is not None and (set(incarnations) != ids
                                    or any(not _token(v) for v in incarnations.values())):
        raise ValueError("invalid profile incarnation set")
    return profiles


def _token(value: Any) -> bool:
    return isinstance(value, str) and re.fullmatch(r"[0-9a-f]{32}", value) is not None


def _invalid_constant(value: str) -> None:
    # Python otherwise accepts NaN/Infinity, which are not JSON and cannot be
    # admitted by Rust's serde_json parser, even inside an unknown profile field.
    raise ValueError(f"invalid JSON constant: {value}")


def read_manifest(library: Path) -> list[dict[str, Any]]:
    return decode_manifest(json.loads((library / "vms.json").read_text(encoding="utf-8"),
                                      parse_constant=_invalid_constant))
