"""Fork PRs never reach a self-hosted runner (#3646, Phase 3 CI hardening).

WHY (technical): the Contabo and macOS self-hosted runners hold private media, asset-store
access and repository credentials. A fork PR runs the fork's code, so every job that is not on a
GitHub-hosted runner must carry the same-repo guard; every workflow must declare least-privilege
`permissions:` with write grants limited to a reviewed allowlist; no workflow may use
`pull_request_target`/`workflow_run` (which run with the base repository's elevated token); and
the macOS self-hosted workflows stay dispatch-only.
WHY (plain): an outside contributor's PR must never execute on the maintainer's machines.

Runner identity is an ALLOWLIST: a job counts as GitHub-hosted only when its `runs-on` is one
literal `ubuntu-*`, `macos-*` or `windows-*` label. Any other label set (`contabo`,
`[contabo-short]`, `[self-hosted, macOS]`) needs the guard. A `runs-on` or job shape the parser
cannot read (a `{group: ...}` mapping, an expression, an alias or anchor, a multi-line flow list,
a flow-style job, a merge key) fails the test rather than being guessed.

What this does NOT establish: it is the second layer only. A fork PR runs the fork's own copy of
these workflow files, so a fork can delete a guard; the real lock is the repository setting
"Require approval for all external contributors" plus a runner group restricted to this repo
(.github/workflows/README.md#fork-pull-requests). This test stops a same-repo change from
removing the guard by accident, and only for the block-style YAML shapes its parser knows.
It does not evaluate expressions beyond recognising the guard as a top-level `&&` conjunct.

PyYAML is not a repo dependency, so this uses a small parser for the block-style YAML our
workflows use: top-level keys, trigger names, permissions, and each job's `runs-on`, `if`,
`uses` and `permissions`.
"""

import re
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
WORKFLOWS = ROOT / ".github/workflows"

# Tests the payload, not event_name: pull_request_review* also carries a fork's pull_request,
# and an event_name test would let those through.
GUARD = ("github.event.pull_request == null || "
         "github.event.pull_request.head.repo.full_name == github.repository")
# These run with the base repository's token and secrets while handling PR-controlled input.
FORBIDDEN_TRIGGERS = ("pull_request_target", "workflow_run")
# Not forbidden everywhere, but never on a workflow that has a self-hosted job.
SELF_HOSTED_FORBIDDEN_PREFIXES = ("pull_request_review", "workflow_run")
HOSTED_LABEL = re.compile(r"^(ubuntu|macos|windows)-[a-z0-9.-]+$")
PLAIN_LABEL = re.compile(r"^[A-Za-z0-9_.-]+$")
# Every write grant needs a reviewed reason here (#3646).
WRITE_ALLOWLIST = {
    ("cancel-closed-pr-runs.yml", "top", "actions"): "cancels a closed PR's queued and running runs",
    ("golden-path.yml", "top", "contents"): "pushes the freshness-receipt branch",
    ("golden-path.yml", "top", "pull-requests"): "opens or edits the receipt PR",
    ("golden-path.yml", "top", "issues"): "posts the verdict comment on #2092",
    ("website.yml", "deploy", "pages"): "deploys the staged static site to GitHub Pages on manual main dispatch",
    ("website.yml", "deploy", "id-token"): "mints the OIDC token required by actions/deploy-pages on manual main dispatch",
}
BLOCK_SCALAR = re.compile(r"^([A-Za-z0-9_.'\"-]+)\s*:\s*[|>][-+0-9]*$")
KEY = re.compile(r"^(['\"]?)([A-Za-z0-9_.-]+)\1\s*:(?:\s+(.*))?$")


def _strip_comment(line):
    quote = None
    for i, ch in enumerate(line):
        if quote:
            if ch == quote:
                quote = None
        elif ch in "'\"":
            quote = ch
        elif ch == "#" and (i == 0 or line[i - 1] in " \t"):
            return line[:i].rstrip()
    return line.rstrip()


def _logical_lines(text):
    """(indent, content) pairs; comments dropped, block scalars folded onto their key line."""
    raw = text.splitlines()
    out = []
    i = 0
    while i < len(raw):
        line = _strip_comment(raw[i])
        i += 1
        if not line.strip():
            continue
        indent = len(line) - len(line.lstrip(" "))
        content = line.strip()
        match = BLOCK_SCALAR.match(content)
        if match:
            body = []
            while i < len(raw) and (not raw[i].strip()
                                    or len(raw[i]) - len(raw[i].lstrip(" ")) > indent):
                if raw[i].strip():
                    body.append(raw[i].strip())
                i += 1
            content = f"{match.group(1)}: {' '.join(body)}"
        out.append((indent, content))
    return out


def _children(lines, start):
    """Indices of the direct children of lines[start] (the block indented under it)."""
    parent = lines[start][0]
    kids = []
    child_indent = None
    for j in range(start + 1, len(lines)):
        indent = lines[j][0]
        if indent <= parent:
            break
        if child_indent is None:
            child_indent = indent
        if indent == child_indent:
            kids.append(j)
    return kids


def _key_value(content):
    match = KEY.match(content)
    if not match:
        return None, None
    return match.group(2), (match.group(3) or "").strip()


def _unquote(value):
    if len(value) >= 2 and value[0] == value[-1] and value[0] in "'\"":
        return value[1:-1]
    return value


def _labels(items):
    """Plain runner labels, or None when any item is not a literal label."""
    labels = [_unquote(item.strip()) for item in items]
    if not labels or not all(PLAIN_LABEL.match(label) for label in labels):
        return None
    return labels


def _parse_runs_on(value, nested_lines):
    if value.startswith("["):
        if not value.endswith("]"):
            return None  # a flow list spread over several lines
        return _labels([v for v in value[1:-1].split(",") if v.strip()])
    if value:
        return _labels([value])  # rejects expressions, aliases, anchors, flow mappings
    if nested_lines and all(content.startswith("- ") for content in nested_lines):
        return _labels([content[2:] for content in nested_lines])
    return None  # a `group:`/`labels:` mapping, or nothing


def _parse_permissions(lines, idx, value):
    """{'inline': str} or {'grants': {scope: level}}; None when unreadable."""
    if value:
        return {"inline": _unquote(value)} if PLAIN_LABEL.match(_unquote(value)) else None
    grants = {}
    for kid in _children(lines, idx):
        key, level = _key_value(lines[kid][1])
        if key is None or not PLAIN_LABEL.match(level or ""):
            return None
        grants[key] = level
    return {"grants": grants}


def parse_workflow(text):
    """Return top keys, triggers, permissions, jobs and the shapes the parser could not read."""
    lines = _logical_lines(text)
    wf = {"top": set(), "triggers": set(), "permissions": None, "jobs": {}, "errors": []}
    for idx, (indent, content) in enumerate(lines):
        if indent != 0:
            continue
        key, value = _key_value(content)
        if key is None:
            wf["errors"].append(f"unreadable top-level line {content!r}")
            continue
        wf["top"].add(key)
        if key == "on":
            if value.startswith("[") and value.endswith("]"):
                wf["triggers"].update(_unquote(v.strip()) for v in value[1:-1].split(",") if v.strip())
            elif value and PLAIN_LABEL.match(_unquote(value)):
                wf["triggers"].add(_unquote(value))
            elif value:
                wf["errors"].append(f"unreadable `on: {value}`")
            for kid in _children(lines, idx):
                kid_content = lines[kid][1]
                if kid_content.startswith("- "):
                    wf["triggers"].add(_unquote(kid_content[2:].strip()))
                else:
                    trigger = _key_value(kid_content)[0]
                    if trigger is None:
                        wf["errors"].append(f"unreadable trigger {kid_content!r}")
                    else:
                        wf["triggers"].add(trigger)
        elif key == "permissions":
            wf["permissions"] = _parse_permissions(lines, idx, value)
            if wf["permissions"] is None:
                wf["errors"].append("unreadable top-level permissions")
        elif key == "jobs":
            if value:
                wf["errors"].append("`jobs:` is not a block mapping")
            for job_idx in _children(lines, idx):
                name, job_value = _key_value(lines[job_idx][1])
                if name is None or job_value:
                    wf["errors"].append(f"job {lines[job_idx][1]!r} is not a block mapping")
                    continue
                job = {"runs_on": None, "if": None, "uses": None, "permissions": None}
                saw_runs_on = False
                for field_idx in _children(lines, job_idx):
                    field, fvalue = _key_value(lines[field_idx][1])
                    nested = [lines[n][1] for n in _children(lines, field_idx)]
                    if field is None:
                        # Covers `<<: *defaults` merge keys and `? key` complex keys.
                        wf["errors"].append(f"job {name}: unreadable line {lines[field_idx][1]!r}")
                    elif field == "runs-on":
                        saw_runs_on = True
                        job["runs_on"] = _parse_runs_on(fvalue, nested)
                        if job["runs_on"] is None:
                            wf["errors"].append(f"job {name}: unreadable runs-on {fvalue or nested!r}")
                    elif field == "if":
                        # A plain scalar may wrap onto deeper lines.
                        job["if"] = " ".join([fvalue] + nested).strip()
                    elif field == "uses":
                        job["uses"] = _unquote(fvalue)
                    elif field == "permissions":
                        job["permissions"] = _parse_permissions(lines, field_idx, fvalue)
                        if job["permissions"] is None:
                            wf["errors"].append(f"job {name}: unreadable permissions")
                if not saw_runs_on and not job["uses"]:
                    wf["errors"].append(f"job {name}: neither runs-on nor uses")
                wf["jobs"][name] = job
    return wf


def _split_top_level(expr, op):
    parts, depth, quote, start, i = [], 0, None, 0, 0
    while i < len(expr):
        ch = expr[i]
        if quote:
            if ch == quote:
                quote = None
        elif ch == "'":
            quote = ch
        elif ch == "(":
            depth += 1
        elif ch == ")":
            depth -= 1
        elif depth == 0 and expr.startswith(op, i):
            parts.append(expr[start:i].strip())
            start = i + len(op)
            i = start
            continue
        i += 1
    parts.append(expr[start:].strip())
    return parts


def has_guard(condition):
    """True when the job condition is the guard, or the guard is a top-level `&&` conjunct.

    Any top-level `||` around the guard (for example `always() || (guard)`) would let a fork PR
    through, so it does not count.
    """
    if not condition:
        return False
    expr = " ".join(_unquote(condition).split())
    if expr.startswith("${{") and expr.endswith("}}"):
        expr = expr[3:-2].strip()
    if expr in (GUARD, f"({GUARD})"):
        return True
    if len(_split_top_level(expr, "||")) != 1:
        return False
    return f"({GUARD})" in _split_top_level(expr, "&&")


def _hosted(job):
    labels = job["runs_on"]
    return labels is not None and len(labels) == 1 and bool(HOSTED_LABEL.match(labels[0].lower()))


def _needs_guard(job):
    # A local reusable-workflow call is checked in the callee; an external one cannot be.
    if job["uses"]:
        return not job["uses"].startswith("./")
    return not _hosted(job)


def _permission_problems(name, scope, perms):
    if perms is None:
        return []
    if "inline" in perms:
        if perms["inline"] == "write-all":
            return [f"{name}: {scope} permissions: write-all"]
        return []
    return [f"{name}: {scope} grants {key}: write without a WRITE_ALLOWLIST reason"
            for key, level in perms["grants"].items()
            if level == "write" and (name, scope, key) not in WRITE_ALLOWLIST]


def check_workflows(files):
    """files: {name: text}. Returns a list of violation strings."""
    problems = []
    for name, text in sorted(files.items()):
        wf = parse_workflow(text)
        problems += [f"{name}: parser cannot read it: {error}" for error in wf["errors"]]
        code = "\n".join(content for _, content in _logical_lines(text))
        for trigger in FORBIDDEN_TRIGGERS:
            if trigger in wf["triggers"] or re.search(rf"\b{trigger}\b", code):
                problems.append(f"{name}: uses {trigger}, which runs with the base repo's token")
        if "permissions" not in wf["top"]:
            problems.append(f"{name}: no top-level permissions: block")
        problems += _permission_problems(name, "top", wf["permissions"])
        if not wf["triggers"]:
            problems.append(f"{name}: could not read any trigger from `on:`")
        self_hosted = False
        for job_name, job in wf["jobs"].items():
            problems += _permission_problems(name, job_name, job["permissions"])
            if not job["uses"] and not _hosted(job):
                self_hosted = True
            # Stricter than "runnable on a PR": a trigger added later must not silently expose
            # a runner, and a workflow_call callee inherits its caller's event.
            if _needs_guard(job) and not has_guard(job["if"]):
                problems.append(f"{name}: job {job_name} is not on a GitHub-hosted runner and "
                                f"lacks the same-repo guard `if: {GUARD}`")
            labels = [label.lower() for label in (job["runs_on"] or [])]
            if not _hosted(job) and "macos" in labels and wf["triggers"] != {"workflow_dispatch"}:
                problems.append(f"{name}: macOS self-hosted job {job_name} must be "
                                f"workflow_dispatch-only, has {sorted(wf['triggers'])}")
        if self_hosted:
            for trigger in sorted(wf["triggers"]):
                if trigger.startswith(SELF_HOSTED_FORBIDDEN_PREFIXES):
                    problems.append(f"{name}: trigger {trigger} on a workflow with a "
                                    "self-hosted job")
    return problems


def _repo_files():
    return {p.name: p.read_text() for p in sorted(WORKFLOWS.glob("*.y*ml"))}


GUARD_IF = f"    if: ${{{{ !cancelled() && ({GUARD}) }}}}\n"
SAFE = f"""name: x
on:
  pull_request:
    paths: ["a"]
  push:
permissions:
  contents: read
jobs:
  a:
{GUARD_IF}    runs-on: [self-hosted, contabo]
    steps:
      - run: echo hi # not a comment-sensitive line
  b:
    runs-on: ubuntu-latest
"""


class RepoWorkflowTests(unittest.TestCase):
    def test_repo_workflows_are_fork_safe(self):
        files = _repo_files()
        self.assertGreater(len(files), 5)
        self.assertEqual(check_workflows(files), [])

    def test_parser_sees_every_self_hosted_job(self):
        # Guards against a parser regression that reads zero jobs and passes vacuously.
        files = _repo_files()
        guarded = sorted(f"{name}:{job}" for name, text in files.items()
                         for job, spec in parse_workflow(text)["jobs"].items()
                         if _needs_guard(spec))
        for expected in ("tool-tests.yml:tool-units", "tree-dedupe.yml:check",
                         "source-contracts.yml:source-contracts",
                         "sheepssl-units.yml:sheepssl-units",
                         "configure-addressing.yml:configure-addressing",
                         "golden-path.yml:golden-path", "e2e.yml:e2e-run",
                         "pr-body-lint.yml:body-lint", "siliconsheep-units.yml:rust-units"):
            self.assertIn(expected, guarded)
        self.assertEqual(len(guarded), 15, guarded)

    def test_macos_workflows_are_dispatch_only(self):
        for name in ("e2e.yml", "golden-path.yml"):
            wf = parse_workflow((WORKFLOWS / name).read_text())
            self.assertEqual(wf["triggers"], {"workflow_dispatch"}, name)

    def test_old_event_name_guard_is_rejected_on_the_real_tree(self):
        old = ("github.event_name != 'pull_request' || "
               "github.event.pull_request.head.repo.full_name == github.repository")
        files = {name: text.replace(GUARD, old) for name, text in _repo_files().items()}
        self.assertEqual(sum("lacks the same-repo guard" in p for p in check_workflows(files)), 15)


class CheckerTests(unittest.TestCase):
    def check(self, text):
        return check_workflows({"w.yml": text})

    def assertFlags(self, text, needle):
        problems = self.check(text)
        self.assertTrue(any(needle in p for p in problems), problems)

    def test_safe_fixture_passes(self):
        self.assertEqual(self.check(SAFE), [])

    def test_unguarded_self_hosted_job_fails(self):
        self.assertFlags(SAFE.replace(GUARD_IF, ""), "job a is not on a GitHub-hosted runner")

    def test_guard_behind_top_level_or_fails(self):
        self.assertFlags(SAFE.replace("!cancelled() &&", "always() ||"), "lacks the same-repo guard")
        # `&&` binds tighter than `||`: this is `always() || (!cancelled() && guard)`, although
        # splitting on `&&` alone would yield a bare `(guard)` conjunct.
        self.assertFlags(SAFE.replace("!cancelled() &&", "always() || !cancelled() &&"),
                         "lacks the same-repo guard")

    def test_inverted_guard_fails(self):
        self.assertFlags(SAFE.replace("full_name == github", "full_name != github"),
                         "lacks the same-repo guard")

    def test_event_name_guard_fails(self):
        self.assertFlags(SAFE.replace("github.event.pull_request == null",
                                      "github.event_name != 'pull_request'"),
                         "lacks the same-repo guard")

    def test_custom_label_without_self_hosted_needs_guard(self):
        for runs_on in ("contabo", "[contabo-short]", "macOS", "'contabo'"):
            text = SAFE.replace(GUARD_IF, "").replace("[self-hosted, contabo]", runs_on)
            self.assertFlags(text, "job a is not on a GitHub-hosted runner")
            guarded = SAFE.replace("[self-hosted, contabo]", runs_on)
            if runs_on != "macOS":
                self.assertEqual(self.check(guarded), [], runs_on)

    def test_spaced_runs_on_key_needs_guard(self):
        text = SAFE.replace(GUARD_IF, "").replace("    runs-on: [self-hosted", "    runs-on : [self-hosted")
        self.assertFlags(text, "job a is not on a GitHub-hosted runner")

    def test_unreadable_runs_on_forms_fail(self):
        for form in ("{group: g}", "\n      group: g", "[self-hosted,\n      contabo]",
                     "*runner", "&r [self-hosted]", "${{ matrix.os }}", ""):
            text = SAFE.replace("[self-hosted, contabo]", form)
            self.assertFlags(text, "parser cannot read it")

    def test_flow_style_job_and_merge_key_fail(self):
        flow = SAFE.replace("  b:\n    runs-on: ubuntu-latest\n", "  b: {runs-on: contabo}\n")
        self.assertFlags(flow, "job 'b: {runs-on: contabo}' is not a block mapping")
        alias = SAFE.replace("  b:\n    runs-on: ubuntu-latest\n", "  b: *job\n")
        self.assertFlags(alias, "is not a block mapping")
        merge = SAFE.replace("  b:\n    runs-on: ubuntu-latest\n",
                             "  b:\n    <<: *defaults\n    runs-on: ubuntu-latest\n")
        self.assertFlags(merge, "unreadable line '<<: *defaults'")
        flow_jobs = SAFE.split("jobs:\n")[0] + "jobs: {a: {runs-on: contabo}}\n"
        self.assertFlags(flow_jobs, "`jobs:` is not a block mapping")

    def test_folded_block_if_and_block_list_runs_on(self):
        text = SAFE.replace(GUARD_IF, "    if: >-\n      !cancelled() &&\n"
                            f"      ({GUARD})\n").replace(
            "    runs-on: [self-hosted, contabo]\n",
            "    runs-on:\n      - self-hosted\n      - contabo\n")
        self.assertEqual(parse_workflow(text)["jobs"]["a"]["runs_on"], ["self-hosted", "contabo"])
        self.assertEqual(self.check(text), [])

    def test_missing_permissions_fails(self):
        self.assertIn("w.yml: no top-level permissions: block",
                      self.check(SAFE.replace("permissions:\n  contents: read\n", "")))

    def test_write_all_and_unlisted_write_grants_fail(self):
        self.assertFlags(SAFE.replace("permissions:\n  contents: read\n", "permissions: write-all\n"),
                         "top permissions: write-all")
        self.assertFlags(SAFE.replace("  contents: read\n", "  contents: write\n"),
                         "top grants contents: write")
        job = SAFE.replace("  b:\n    runs-on: ubuntu-latest\n",
                           "  b:\n    permissions:\n      issues: write\n    runs-on: ubuntu-latest\n")
        self.assertFlags(job, "b grants issues: write")
        self.assertFlags(SAFE.replace("  b:\n    runs-on: ubuntu-latest\n",
                                      "  b:\n    permissions: write-all\n    runs-on: ubuntu-latest\n"),
                         "b permissions: write-all")
        # Allowlisted only for the named file.
        allowed = SAFE.replace("  contents: read\n", "  issues: write\n")
        self.assertEqual(check_workflows({"golden-path.yml": allowed}), [])

    def test_pull_request_target_fails(self):
        self.assertFlags(SAFE.replace("  push:\n", "  pull_request_target:\n"), "pull_request_target")

    def test_workflow_run_fails(self):
        self.assertFlags(SAFE.replace("  push:\n", "  workflow_run:\n    workflows: [x]\n"),
                         "workflow_run")

    def test_pull_request_review_forbidden_with_self_hosted_jobs(self):
        for trigger in ("pull_request_review", "pull_request_review_comment"):
            self.assertFlags(SAFE.replace("  push:\n", f"  {trigger}:\n"), f"trigger {trigger}")
        hosted_only = SAFE.replace(GUARD_IF, "").replace("[self-hosted, contabo]", "ubuntu-24.04")
        self.assertEqual(self.check(hosted_only.replace("  push:\n", "  pull_request_review:\n")), [])

    def test_macos_self_hosted_with_push_fails(self):
        text = SAFE.replace("[self-hosted, contabo]", "[self-hosted, macOS]")
        self.assertFlags(text, "workflow_dispatch-only")
        dispatch = text.replace("on:\n  pull_request:\n    paths: [\"a\"]\n  push:\n",
                                "on:\n  workflow_dispatch:\n")
        self.assertEqual(self.check(dispatch), [])

    def test_reusable_callee_is_checked_and_on_forms(self):
        callee = ('"on":\n  workflow_call:\npermissions:\n  contents: read\n'
                  "jobs:\n  c:\n    runs-on: [self-hosted, contabo-short]\n")
        self.assertEqual(parse_workflow(callee)["triggers"], {"workflow_call"})
        self.assertFlags(callee, "job c is not on a GitHub-hosted runner")
        self.assertEqual(parse_workflow("on: [push, pull_request]\n")["triggers"],
                         {"push", "pull_request"})
        self.assertEqual(parse_workflow("on :\n  push:\n")["triggers"], {"push"})


if __name__ == "__main__":
    unittest.main()
