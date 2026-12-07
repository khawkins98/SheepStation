#!/usr/bin/env python3
"""Say whether a pull request's checks are green, refusing to read "no data" as green.

    tools/pr_checks_green.py 2777                      # exit 0 only if GREEN
    tools/pr_checks_green.py 2777 --expect-head SHA    # ...and the PR head is still SHA
    tools/pr_checks_green.py --from-file checks.json   # offline, for tests

Exit codes: 0 GREEN, 1 FAILING (a check failed or was cancelled), 2 PENDING (something still
running or queued), 3 UNMEASURED (gh failed, output empty or unparseable, no check passed, or
the head moved).

WHY (technical): `gh pr checks` prints nothing, or exits non-zero, when the API returns 502,
when checks have not been created yet just after a push, or when the PR has none. A merge
watcher that tested "no failing line" merged on empty output twice (2026-10-19). This reads
the JSON form and counts what it actually saw: GREEN needs at least one passing check and
nothing failing or pending. A skipped check counts as neither, so an all-skipped PR is
UNMEASURED.

WHY (plain): "I could not see any checks" must never mean "all checks passed".

It does NOT know which checks are REQUIRED by branch protection or which workflows SHOULD have
run for the changed paths. A PR whose relevant workflow never triggered can still read GREEN
on the checks that did run. `--expect-head` guards only against a push after the read.
"""
from __future__ import annotations

import argparse
import json
import subprocess
import sys

GREEN, FAILING, PENDING, UNMEASURED = 0, 1, 2, 3
NAMES = {GREEN: "GREEN", FAILING: "FAILING", PENDING: "PENDING", UNMEASURED: "UNMEASURED"}
FIELDS = "name,state,bucket,workflow"


def classify(checks) -> tuple[int, str]:
    """Verdict for the parsed `gh pr checks --json` list."""
    if not isinstance(checks, list):
        return UNMEASURED, "checks output is not a JSON list"
    if not checks:
        return UNMEASURED, "no checks reported (empty is not green)"
    buckets: dict[str, list[str]] = {}
    for check in checks:
        if not isinstance(check, dict):
            return UNMEASURED, f"unparseable check entry {check!r}"
        bucket = str(check.get("bucket", "")).lower()
        label = f"{check.get('workflow') or '?'}/{check.get('name') or '?'}"
        buckets.setdefault(bucket, []).append(label)
    unknown = set(buckets) - {"pass", "fail", "pending", "skipping", "cancel"}
    if unknown:
        return UNMEASURED, f"unknown check bucket(s) {sorted(unknown)}: {buckets}"
    if buckets.get("fail") or buckets.get("cancel"):
        return FAILING, f"failing: {buckets.get('fail', []) + buckets.get('cancel', [])}"
    if buckets.get("pending"):
        return PENDING, f"pending: {buckets['pending']}"
    if not buckets.get("pass"):
        return UNMEASURED, f"no check passed (skipped only: {buckets.get('skipping', [])})"
    skipped = buckets.get("skipping", [])
    return GREEN, (f"{len(buckets['pass'])} passed"
                   + (f", {len(skipped)} skipped" if skipped else ""))


def _gh(args: list[str]) -> tuple[int, str, str]:
    run = subprocess.run(["gh", *args], capture_output=True, text=True, timeout=120)
    return run.returncode, run.stdout, run.stderr


def read_live(pr: str, repo: str | None, expect_head: str | None) -> tuple[int, str]:
    repo_args = ["--repo", repo] if repo else []
    head = None
    if expect_head:
        code, out, err = _gh(["pr", "view", pr, *repo_args, "--json", "headRefOid"])
        try:
            head = json.loads(out)["headRefOid"] if code == 0 else None
        except (ValueError, KeyError, TypeError):
            head = None
        if head is None:
            return UNMEASURED, f"could not read the PR head: {err.strip() or out.strip()}"
        if not head.startswith(expect_head):
            return UNMEASURED, f"PR head moved: expected {expect_head}, found {head}"
    # gh can exit non-zero (8 while checks are pending, 1 when one failed) and still print JSON;
    # the parsed content, not the exit code, decides. No parseable JSON is UNMEASURED.
    code, out, err = _gh(["pr", "checks", pr, *repo_args, "--json", FIELDS])
    try:
        checks = json.loads(out)
    except ValueError:
        return UNMEASURED, f"gh pr checks gave no JSON (exit {code}): {err.strip() or out.strip()!r}"
    verdict, detail = classify(checks)
    if verdict == GREEN and expect_head:
        # Re-read the head: a push between the two reads would make these checks stale.
        code, out, _err = _gh(["pr", "view", pr, *repo_args, "--json", "headRefOid"])
        try:
            again = json.loads(out)["headRefOid"] if code == 0 else None
        except (ValueError, KeyError, TypeError):
            again = None
        if again != head:
            return UNMEASURED, f"PR head moved during the read: {head} -> {again}"
    return verdict, detail


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n", 1)[0])
    parser.add_argument("pr", nargs="?", help="PR number or URL")
    parser.add_argument("--repo", help="OWNER/REPO (default: the current repository)")
    parser.add_argument("--expect-head", metavar="SHA",
                        help="UNMEASURED unless the PR head is (still) this commit")
    parser.add_argument("--from-file", metavar="JSON",
                        help="classify a saved `gh pr checks --json` output instead")
    args = parser.parse_args(argv)
    if args.from_file:
        try:
            with open(args.from_file) as handle:
                text = handle.read()
            verdict, detail = classify(json.loads(text)) if text.strip() else (
                UNMEASURED, "empty checks file (empty is not green)")
        except (OSError, ValueError) as exc:
            verdict, detail = UNMEASURED, f"unreadable checks file: {exc}"
    elif args.pr:
        verdict, detail = read_live(args.pr, args.repo, args.expect_head)
    else:
        parser.error("give a PR number or --from-file")
    print(f"PR-CHECKS: {NAMES[verdict]}: {detail}")
    return verdict


if __name__ == "__main__":
    sys.exit(main())
