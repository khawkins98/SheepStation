"""Testable helpers for the NewWorld visual lifecycle gate."""
from __future__ import annotations

import csv
import hashlib
import json
import re
import statistics
from dataclasses import asdict, dataclass
from pathlib import Path

from PIL import Image, ImageStat

from . import imagecmp


LAUNCH_LOG_RE = re.compile(r"(?P<log>/\S+/boot\.log)")


def launch_log_from_line(line: str) -> Path | None:
    """Return the slot-owned boot log named by ss-slot-boot's launch line."""
    if "launching (timeout=" not in line:
        return None
    match = LAUNCH_LOG_RE.search(line)
    return Path(match.group("log")) if match else None


def key_value_file(path: Path) -> dict[str, str]:
    out: dict[str, str] = {}
    if not path.exists():
        return out
    for line in path.read_text(errors="replace").splitlines():
        if "=" in line:
            key, value = line.split("=", 1)
            out[key] = value
    return out


def pref_value(path: Path, name: str) -> str | None:
    if not path.exists():
        return None
    for line in path.read_text(errors="replace").splitlines():
        key, _, value = line.partition(" ")
        if key == name and value.strip():
            return value.strip()
    return None


@dataclass(frozen=True)
class FrameAssessment:
    path: str
    width: int
    height: int
    colors: int
    non_black_fraction: float
    luminance_stddev: float
    entropy: float
    ok: bool

    def to_dict(self) -> dict[str, object]:
        return asdict(self)


def assess_frame(path: Path) -> FrameAssessment:
    """Reject blank/uniform captures without depending on a copyrighted golden image."""
    with Image.open(path) as source:
        image = source.convert("RGB")
        width, height = image.size
        luminance = image.convert("L")
        histogram = luminance.histogram()
        pixels = max(1, width * height)
        non_black_fraction = sum(histogram[17:]) / pixels
        stddev = float(ImageStat.Stat(luminance).stddev[0])
        entropy = float(luminance.entropy())
        colors_list = image.getcolors(maxcolors=pixels)
        colors = len(colors_list) if colors_list is not None else pixels

    ok = (
        width >= 320
        and height >= 240
        and colors >= 16
        and non_black_fraction >= 0.05
        and stddev >= 5.0
        and entropy >= 1.0
    )
    return FrameAssessment(
        path=str(path),
        width=width,
        height=height,
        colors=colors,
        non_black_fraction=round(non_black_fraction, 6),
        luminance_stddev=round(stddev, 3),
        entropy=round(entropy, 3),
        ok=ok,
    )


def stable_frame_distance(first: Path, second: Path) -> int:
    """pHash distance with the volatile menu-clock/app-label corner masked."""
    with Image.open(first) as image:
        width, height = image.size
    mask = ((max(0, width - 150), 0, width, min(22, height)),)
    return int(imagecmp.phash_masked(first, masks=mask) -
               imagecmp.phash_masked(second, masks=mask))


def file_identity(path: Path, chunk_size: int = 1 << 20) -> dict[str, object]:
    """Stable, cheap identity for large boot media without hashing 671 MiB per run."""
    size = path.stat().st_size
    offsets = sorted({0, max(0, size // 2 - chunk_size // 2), max(0, size - chunk_size)})
    digest = hashlib.sha256()
    digest.update(str(size).encode())
    with path.open("rb") as source:
        for offset in offsets:
            source.seek(offset)
            digest.update(offset.to_bytes(8, "big"))
            digest.update(source.read(chunk_size))
    return {"size": size, "sample_sha256": digest.hexdigest()}


def scenario_identity(profile: str, media: Path, resolved_profile: str,
                      prefs: Path, rom: Path | None = None,
                      trampoline: Path | None = None) -> dict[str, object]:
    """Build-stable workload identity; excludes transient wrapper paths and Git state."""
    normalized_profile = "\n".join(
        line for line in resolved_profile.splitlines() if not line.startswith("binary=")
    )
    components: dict[str, object] = {
        "profile": profile,
        "profile_sha256": hashlib.sha256(normalized_profile.encode()).hexdigest(),
        "prefs_sha256": hashlib.sha256(prefs.read_bytes()).hexdigest(),
        "media": file_identity(media),
    }
    if rom is not None:
        components["rom"] = file_identity(rom)
    if trampoline is not None:
        components["trampoline"] = file_identity(trampoline)
    encoded = json.dumps(components, sort_keys=True, separators=(",", ":")).encode()
    return {"key": hashlib.sha256(encoded).hexdigest()[:16], **components}


def summarize_timings(results: list[dict[str, object]]) -> dict[str, object]:
    """Median/range summary for PASS results from one stable scenario."""
    keys = {str(result.get("scenario", {}).get("key", ""))
            for result in results if isinstance(result.get("scenario"), dict)}
    if len(keys) != 1 or not next(iter(keys), ""):
        raise ValueError("repeat results do not share one non-empty scenario key")

    def values(section: str, field: str) -> list[float]:
        out: list[float] = []
        for result in results:
            part = result.get(section)
            if isinstance(part, dict) and isinstance(part.get(field), (int, float)):
                out.append(float(part[field]))
        return out

    def stats(samples: list[float]) -> dict[str, float]:
        median = statistics.median(samples)
        deviations = [abs(value - median) for value in samples]
        return {
            "median": round(median, 3),
            "mad": round(statistics.median(deviations), 3),
            "min": round(min(samples), 3),
            "max": round(max(samples), 3),
        }

    fields = {
        "host_launch_to_ready": values("host_seconds", "launch_to_ready"),
        "host_launch_to_exit": values("host_seconds", "launch_to_exit"),
        "guest_ready_seconds": values("guest", "ready_seconds"),
    }
    if any(len(samples) != len(results) for samples in fields.values()):
        raise ValueError("repeat result is missing a required timing")
    return {
        "scenario_key": next(iter(keys)),
        "runs": len(results),
        "timings": {name: stats(samples) for name, samples in fields.items()},
    }


HISTORY_COLUMNS = (
    "started_at", "scenario_key", "git_head", "boot_sig", "launch_to_ready",
    "guest_ready_seconds", "shutdown_request_to_exit", "launch_to_exit",
    "stable_phash_distance",
)


def append_timing_history(path: Path, result: dict[str, object]) -> dict[str, str] | None:
    """Append one PASS timing row and return the previous same-scenario row, if any."""
    path.parent.mkdir(parents=True, exist_ok=True)
    previous: dict[str, str] | None = None
    rows: list[dict[str, str]] = []
    if path.exists():
        with path.open(newline="") as source:
            reader = csv.DictReader(source)
            rows = list(reader)
        # Migrate the local append-only history when columns grow. Preserve old
        # rows with blanks rather than emitting a misaligned CSV tail.
        if tuple(reader.fieldnames or ()) != HISTORY_COLUMNS:
            with path.open("w", newline="") as target:
                writer = csv.DictWriter(target, fieldnames=HISTORY_COLUMNS)
                writer.writeheader()
                for old in rows:
                    writer.writerow({name: old.get(name, "") for name in HISTORY_COLUMNS})
    host = result.get("host_seconds", {})
    guest = result.get("guest", {})
    visual = result.get("visual", {})
    scenario = result.get("scenario", {})
    assert (isinstance(host, dict) and isinstance(guest, dict) and
            isinstance(visual, dict) and isinstance(scenario, dict))
    scenario_key = str(scenario.get("key", ""))
    previous = next((row for row in reversed(rows)
                     if row.get("scenario_key", "") == scenario_key), None)
    row = {
        "started_at": result.get("started_at", ""),
        "scenario_key": scenario_key,
        "git_head": result.get("git_head", ""),
        "boot_sig": result.get("boot_sig", ""),
        "launch_to_ready": host.get("launch_to_ready", ""),
        "guest_ready_seconds": guest.get("ready_seconds", ""),
        "shutdown_request_to_exit": host.get("shutdown_request_to_exit", ""),
        "launch_to_exit": host.get("launch_to_exit", ""),
        "stable_phash_distance": visual.get("stable_phash_distance", ""),
    }
    first = not path.exists()
    with path.open("a", newline="") as target:
        writer = csv.DictWriter(target, fieldnames=HISTORY_COLUMNS)
        if first:
            writer.writeheader()
        writer.writerow(row)
    return previous
