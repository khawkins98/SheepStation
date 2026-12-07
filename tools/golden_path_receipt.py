#!/usr/bin/env python3
"""Read or update the tracked receipt for the latest golden-path PASS on main.

The receipt was designed for the scheduled `golden-path.yml` run, which needs a self-hosted
macOS runner that does not exist (its dispatches have only ever been cancelled). A manual,
local `tools/gates.sh golden` PASS on a main commit may therefore be recorded with
`--source manual-local`. Why the label: a reader must be able to tell an unattended scheduled
PASS from one an operator ran and watched; `report` always prints which it is. A record
without `source` (the workflow's form) is read as `scheduled`.
"""
import argparse
import json
from pathlib import Path
import subprocess

RECEIPT = Path("docs/dev/GOLDEN-PATH-LAST-PASS.json")
SOURCES = ("scheduled", "manual-local")
SOURCE_LABEL = {"scheduled": "scheduled workflow run", "manual-local": "manual local run"}
REPORT_FIELDS = frozenset({"verdict", "failedStage", "totalSeconds", "stages"})
STAGE_FIELDS = frozenset({"stage", "seconds", "verdict"})


def sanitized_report(data: object) -> dict:
    """Whitelist the public result schema; never copy runner paths or future fields."""
    if not isinstance(data, dict):
        raise ValueError("golden path report must be a JSON object")
    safe = {key: data[key] for key in REPORT_FIELDS if key in data}
    stages = safe.get("stages")
    if stages is not None:
        if not isinstance(stages, list) or any(not isinstance(stage, dict) for stage in stages):
            raise ValueError("golden path stages must be an array of objects")
        safe["stages"] = [
            {key: stage[key] for key in STAGE_FIELDS if key in stage}
            for stage in stages
        ]
    return safe


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="action", required=True)
    report = sub.add_parser("report")
    report.add_argument("--root", type=Path, default=Path.cwd())
    sanitize = sub.add_parser("sanitize")
    sanitize.add_argument("--source", type=Path, required=True)
    sanitize.add_argument("--destination", type=Path, required=True)
    record = sub.add_parser("record")
    record.add_argument("--sha", required=True)
    record.add_argument("--date", required=True)
    record.add_argument("--artifact", required=True)
    record.add_argument("--root", type=Path, default=Path.cwd())
    record.add_argument("--source", choices=SOURCES, default="scheduled")
    args = parser.parse_args()
    if args.action == "sanitize":
        try:
            data = json.loads(args.source.read_text(encoding="utf-8"))
            safe = sanitized_report(data)
        except (OSError, ValueError) as exc:
            parser.error(f"cannot sanitize golden path report: {exc}")
        args.destination.parent.mkdir(parents=True, exist_ok=True)
        args.destination.write_text(json.dumps(safe, indent=2) + "\n", encoding="utf-8")
        return 0
    receipt_path = args.root / RECEIPT
    if args.action == "record":
        if args.source == "manual-local":
            # A manual receipt stands for main: refuse a commit origin/main does not contain,
            # so a branch or scratch-merge PASS cannot be recorded as main's.
            on_main = subprocess.run(
                ["git", "-C", str(args.root), "merge-base", "--is-ancestor", args.sha, "origin/main"],
                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=60).returncode == 0
            if not on_main:
                parser.error(f"--source manual-local requires {args.sha} to be on origin/main")
        data = {"status": "PASS", "sha": args.sha, "date": args.date,
                "artifact": args.artifact, "source": args.source}
        receipt_path.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")
        print(f"recorded golden-path PASS: {args.sha} ({args.date})")
        return 0

    try:
        data = json.loads(receipt_path.read_text(encoding="utf-8"))
    except FileNotFoundError:
        print("GOLDEN PATH FRESHNESS: UNMEASURED (no main PASS recorded)")
        return 0
    except (OSError, ValueError) as exc:
        print(f"GOLDEN PATH FRESHNESS: UNMEASURED (receipt unavailable: {exc})")
        return 0
    if data.get("status") != "PASS" or not data.get("sha"):
        print("GOLDEN PATH FRESHNESS: UNMEASURED (no main PASS recorded)")
        return 0
    ref = "origin/main"
    try:
        exists = subprocess.run(["git", "-C", str(args.root), "rev-parse", "--verify", ref],
                                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                                timeout=60).returncode == 0
    except subprocess.TimeoutExpired:
        print(f"GOLDEN PATH FRESHNESS: UNMEASURED (timed out resolving {ref})")
        return 0
    if not exists:
        ref = "HEAD"
    try:
        count = int(subprocess.check_output(
            ["git", "-C", str(args.root), "rev-list", "--count", f"{data['sha']}..{ref}"],
            text=True, stderr=subprocess.DEVNULL, timeout=60).strip())
    except (OSError, subprocess.CalledProcessError, subprocess.TimeoutExpired, ValueError):
        print(f"GOLDEN PATH FRESHNESS: UNMEASURED (cannot compare {data['sha']} to {ref})")
        return 0
    target = "origin/main" if ref == "origin/main" else "this checkout (origin/main unavailable)"
    source = SOURCE_LABEL.get(data.get("source", "scheduled"), f"source {data.get('source')!r}")
    print(f"GOLDEN PATH LAST PASS: {data['sha']} ({data.get('date', 'date unrecorded')}, {source})")
    print(f"GOLDEN PATH FRESHNESS: {count} {target} commit(s) since last PASS")
    print(f"GOLDEN PATH ARTIFACT: {data.get('artifact', 'unrecorded')}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
