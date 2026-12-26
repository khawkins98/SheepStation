#!/usr/bin/env python3
"""test_tool_test_runner_inventory.py -- every tools/test_*.py must have a runner.

A TEST NO GATE RUNS IS NOT A GATE
---------------------------------
`test_jit_chain_site_safety.py` was RED from 4919cd5ba onward and nobody saw it.
It was named in SheepShaver/Makefile and in NO workflow file; the only workflow
that reached it at all did so transitively through `make test-all-offline` in
drift-gates, which has been dispatch-only since 2026-08-01 -- so in practice no
job ran it. Symmetrically, eleven modules were named only in
.github/workflows/tool-tests.yml and in no Makefile target, so a developer could
not reproduce the CI lane locally. Both directions were measured on c8617a3c6
(#1326); this file is the guard that stops them recurring.

WHAT IT CHECKS (two independent ratchets, both shrink-only)
-----------------------------------------------------------
  no_runner     the module is reached by NO Makefile target and NO workflow --
                it runs only under a bare `python3 -m unittest` sweep of this
                directory, which nothing schedules. 76 of these on c8617a3c6.
  no_ci_runner  the module is reached by a Makefile target but by no automatic workflow --
                manual-only workflow reachability also belongs here.

Reachability from a workflow is TRANSITIVE through make: a workflow step that
runs `make -C SheepShaver test-tools-ci` reaches every module that target and its
prerequisites name. It has to be, because removing the duplicated list is the
whole point of #1326 -- a YAML-only grep would call every module unreachable the
moment the workflow stops naming modules.

WHY A BACKLOG RATCHET AND NOT A ONE-SHOT CLEANUP. Wiring all 79 backlogged
modules into a job in one change would either turn the lane red for reasons
nobody has triaged, or -- far worse -- tempt someone to make it green by
deleting or skipping tests. The failure this file exists to prevent is a hidden
red, and a counted, shrink-only backlog makes every one of them visible now
while forbidding an 80th. Shrink it by wiring a module into a runner and
removing its line, never by deleting the module.

TRIGGER CLASSIFICATION (#1383): only code-triggered workflows (push,
pull_request, pull_request_target, merge_group) count toward CI coverage.
Dispatch-only reachability remains visible, but is a no_ci_runner gap, not a
pass. Schedule/workflow_call/other triggers are reported separately and do not
prove a code-change gate. The scanner accepts the repository's block mapping,
scalar and inline-list `on` forms and rejects unsupported syntax loudly.

DELIBERATE LIMIT: this remains NAME + TRIGGER reachability, not proof that a job
ran. Branch/path filters, job conditions, runner availability and test outcomes
are not evaluated. An automatic classification means a code trigger is declared,
not that every PR runs the module. The frontier screen modules separately pin
their route through tool-tests.yml's pull_request trigger.
"""


import json
import fnmatch
import os
import re
import shutil
import sys
import unittest
from unittest import mock
import tempfile
from pathlib import Path

HERE = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
SHEEPSHAVER = os.path.dirname(HERE)
REPO = os.path.dirname(SHEEPSHAVER)
MAKEFILE = os.path.join(SHEEPSHAVER, "Makefile")
WORKFLOW_DIR = os.path.join(REPO, ".github", "workflows")
BACKLOG = os.path.join(HERE, "tool-test-runner-backlog.json")

# Tokens that look like a module name but are not one (unittest method names,
# C++ binaries, make targets). Anything not matching a real file is ignored
# anyway; this pattern only bounds the scan.
TOKEN = re.compile(r"\btest_[A-Za-z0-9_]+\b")


# Load the independent lane-input ratchet in the same unittest run: the observer
# inventory scorer requires one completion receipt, so separate recipe commands
# would turn successful checks into UNMEASURED. Its derivation never uses this
# inventory's broad test-tools-ci list to select observer owners (#1573).
def load_tests(loader, tests, pattern):
    sys.path.insert(0, os.path.join(REPO, "tools"))
    import test_observer_registry
    tests.addTests(loader.loadTestsFromModule(test_observer_registry))
    return tests


def modules():
    scan_dir = os.path.join(HERE, "tests") if os.path.isdir(os.path.join(HERE, "tests")) else HERE
    return sorted(f[:-3] for f in os.listdir(scan_dir)
                  if f.startswith("test_") and f.endswith(".py"))


def _tokens(text):
    return set(TOKEN.findall(text))


# A make rule header: "target: prereq prereq". Deliberately tolerant -- this
# reads the Makefile as text, not as make's own dependency graph, because the
# question is "does any recipe MENTION this module", not "what would make do".
RULE = re.compile(r"^([A-Za-z0-9][A-Za-z0-9._/-]*)\s*:{1,2}(?!=)(.*)$")
INCLUDE = re.compile(r"^(-?)include\s+(.+)$")
VAR_ASSIGN = re.compile(r"^([A-Za-z0-9_]+)\s*(?::=|\?=|\+=|=)\s*(.*)$")
VAR_REF = re.compile(r"\$\(([A-Za-z0-9_]+)\)")
MANIFEST_REF = re.compile(r"\b(mk/[A-Za-z0-9._/-]+\.txt)\b")
# `make -C SheepShaver test-foo`, `make test-foo`, `$(MAKE) -C ... test-foo`.
MAKE_CALL = re.compile(r"(?:\$\(MAKE\)|\bmake\b)((?:\s+-[A-Za-z]\S*|\s+-C\s+\S+|\s+[A-Za-z0-9][A-Za-z0-9._/-]*)+)")


def _read_manifest_tokens(base, rel_path):
    """Read a `mk/*.txt` module manifest relative to *base*, ignoring `#` comments."""
    inc = os.path.realpath(os.path.join(base, rel_path))
    if os.path.commonpath([base, inc]) != base:
        raise ValueError(f"manifest escapes Makefile directory: {rel_path}")
    if not os.path.exists(inc):
        raise FileNotFoundError(inc)
    with open(inc, errors="replace") as fh:
        stripped = "\n".join(line.split("#", 1)[0] for line in fh.read().splitlines())
    return _tokens(stripped)


def _expand_vars(raw, vars_map, seen=None):
    seen = seen or set()
    def repl(match):
        name = match.group(1)
        if name in seen or name not in vars_map:
            return match.group(0)
        return _expand_vars(vars_map[name], vars_map, seen | {name})
    return VAR_REF.sub(repl, raw)


def _load_makefile_texts(entry):
    """Read entry and any literal `include mk/...` files relative to its directory."""
    base = os.path.realpath(os.path.dirname(os.path.abspath(entry)))
    seen, texts = set(), []

    def walk(path):
        real = os.path.realpath(path)
        if real in seen:
            return
        seen.add(real)
        with open(path, errors="replace") as fh:
            text = fh.read()
        texts.append(text)
        for line in text.splitlines():
            m = INCLUDE.match(line.strip())
            if not m:
                continue
            optional = m.group(1) == "-"
            for token in m.group(2).split():
                if not token.startswith("mk/") or "$" in token or any(c in token for c in "*?["):
                    continue
                inc = os.path.realpath(os.path.join(base, token))
                if os.path.commonpath([base, inc]) != base:
                    raise ValueError(f"include escapes Makefile directory: {token}")
                if not os.path.exists(inc):
                    if optional:
                        continue
                    raise FileNotFoundError(inc)
                walk(inc)

    walk(entry)
    return texts


def parse_makefile():
    """-> (target -> (prereqs, recipe_text), all test_* tokens anywhere)."""
    base = os.path.realpath(os.path.dirname(os.path.abspath(MAKEFILE)))
    rules, order, vars_map = {}, [], {}
    texts = _load_makefile_texts(MAKEFILE)
    for text in texts:
        cur = None
        for line in text.splitlines():
            if line.startswith("\t") and cur:
                rules[cur][1].append(line)
                continue
            vm = VAR_ASSIGN.match(line.strip()) if not line.startswith("\t") else None
            if vm and not line.strip().startswith("#"):
                vars_map[vm.group(1)] = vm.group(2)
                cur = None
                continue
            m = RULE.match(line)
            if m and not line.startswith("\t"):
                cur = m.group(1)
                rules.setdefault(cur, (m.group(2).split(), []))
                if cur not in order:
                    order.append(cur)
                # A target may be declared twice; merge prereqs.
                prereqs, recipe = rules[cur]
                rules[cur] = (sorted(set(prereqs) | set(m.group(2).split())), recipe)
            elif not line.startswith("\t"):
                cur = None
    manifest_cache = {}
    all_tokens = _tokens("\n".join(texts))
    for vname in list(vars_map):
        expanded = _expand_vars(vars_map[vname], vars_map)
        vars_map[vname] = expanded
        for mpath in MANIFEST_REF.findall(expanded):
            manifest_cache.setdefault(mpath, _read_manifest_tokens(base, mpath))
            all_tokens |= manifest_cache[mpath]
    resolved_rules = {}
    for k, (prereqs, recipe_lines) in rules.items():
        recipe = "\n".join(recipe_lines)
        expanded_recipe = _expand_vars(recipe, vars_map)
        extra_tokens = set()
        for mpath in MANIFEST_REF.findall(expanded_recipe):
            manifest_cache.setdefault(mpath, _read_manifest_tokens(base, mpath))
            extra_tokens |= manifest_cache[mpath]
            all_tokens |= manifest_cache[mpath]
        if extra_tokens:
            recipe = recipe + "\n" + " ".join(sorted(extra_tokens))
        resolved_rules[k] = (prereqs, recipe)
    return resolved_rules, all_tokens


def modules_reached_by(targets, rules):
    """Transitively expand make targets, collecting test_* tokens.

    The workflow names a make TARGET, not modules (that is the point of #1326 --
    one list, in the Makefile). So "is this module reached from CI" is a question
    about the target graph, and answering it by grepping the YAML for module
    names would report every module as unreachable the moment the duplication is
    removed. Cycles are possible in a hand-written Makefile; `seen` bounds it.
    """
    found, seen, queue = set(), set(), list(targets)
    while queue:
        t = queue.pop()
        if t in seen or t not in rules:
            continue
        seen.add(t)
        prereqs, recipe = rules[t]
        found |= _tokens(recipe)
        queue.extend(prereqs)
        for call in MAKE_CALL.findall(recipe):
            queue.extend(w for w in call.split()
                         if not w.startswith("-") and "/" not in w)
    return found


def makefile_tokens():
    return parse_makefile()[1]


CODE_TRIGGERS = {"push", "pull_request", "pull_request_target", "merge_group"}
WORKFLOW_SUFFIXES = (".yml", ".yaml")


def workflow_triggers(text):
    """Read only the root `on` declaration, never commented-out alternatives.

    This bounded parser is stdlib-only so the inventory runs before dependencies
    are installed. Unknown YAML shapes refuse classification instead of silently
    granting automatic coverage. Nested inputs/paths are not event names.
    """
    lines = [line.split("#", 1)[0].rstrip() for line in text.splitlines()]
    declarations = [(i, re.match(r"^(?:on|'on'|\"on\"):\s*(.*)$", line))
                    for i, line in enumerate(lines)]
    declarations = [(i, m) for i, m in declarations if m]
    if len(declarations) != 1:
        raise ValueError("workflow needs exactly one supported root on declaration")
    index, declaration = declarations[0]
    inline = declaration[1]
    if inline:
        if inline.startswith("[") and inline.endswith("]"):
            values = inline[1:-1].split(",")
        else:
            values = [inline]
        events = {value.strip().strip("\"'") for value in values}
        if not events or any(not re.fullmatch(r"[a-z_]+", event) for event in events):
            raise ValueError("unsupported inline workflow trigger syntax: " + inline)
        return events
    events, indent = set(), None
    for line in lines[index + 1:]:
        if not line:
            continue
        depth = len(line) - len(line.lstrip())
        if depth == 0:
            break
        if indent is None:
            indent = depth
        if depth != indent:
            continue
        event = re.fullmatch(r"\s*['\"]?([a-z_]+)['\"]?:.*", line)
        if not event:
            raise ValueError("unsupported workflow trigger entry: " + line)
        events.add(event[1])
    if not events:
        raise ValueError("workflow on declaration has no events")
    return events


def workflow_tokens(trigger_class="automatic"):
    """Resolve modules through make, separated by declared trigger class."""
    rules, _ = parse_makefile()
    found = set()
    for name in sorted(os.listdir(WORKFLOW_DIR)):
        if not name.endswith(WORKFLOW_SUFFIXES):
            continue
        with open(os.path.join(WORKFLOW_DIR, name), errors="replace") as fh:
            text = fh.read()
        events = workflow_triggers(text)
        classes = set()
        if events & CODE_TRIGGERS:
            classes.add("automatic")
        if "workflow_dispatch" in events:
            classes.add("manual")
        if events - CODE_TRIGGERS - {"workflow_dispatch"}:
            classes.add("other")
        if trigger_class != "all" and trigger_class not in classes:
            continue
        # A commented-out make call is not an executable route.
        text = "\n".join(line.split("#", 1)[0] for line in text.splitlines())
        found |= _tokens(text)
        targets = []
        for call in MAKE_CALL.findall(text):
            targets.extend(w for w in call.split()
                           if not w.startswith("-") and "/" not in w)
        found |= modules_reached_by(targets, rules)
    return found


def classify():
    mk, wf = makefile_tokens(), workflow_tokens()
    any_workflow = workflow_tokens("all")
    no_runner, no_ci_runner = [], []
    for m in modules():
        if m in wf:
            continue
        if m in mk or m in any_workflow:
            no_ci_runner.append(m)
        else:
            no_runner.append(m)
    return no_runner, no_ci_runner


class WorkflowTriggerControls(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        root = Path(self.tmp.name)
        self.workflow = root / "workflow.yml"
        makefile = root / "Makefile"
        makefile.write_text("outer: inner\ninner:\n\tpython3 -m unittest test_alpha\n"
                            "local:\n\tpython3 -m unittest test_beta\n")
        for module in ("test_alpha", "test_beta"):
            (root / (module + ".py")).touch()
        patch = mock.patch.multiple(sys.modules[__name__], HERE=str(root),
                                    MAKEFILE=str(makefile), WORKFLOW_DIR=str(root))
        patch.start()
        self.addCleanup(patch.stop)

    def write_workflow(self, triggers, command="make -C SheepShaver outer"):
        self.workflow.write_text(triggers + "\njobs:\n  unit:\n    steps:\n"
                                  "      - run: " + command + "\n")

    def test_manual_to_automatic_mutation_changes_gap(self):
        self.write_workflow("on:\n  workflow_dispatch:")
        self.assertEqual(workflow_tokens(), set())
        self.assertEqual(workflow_tokens("manual"), {"test_alpha"})
        self.assertEqual(classify(), ([], ["test_alpha", "test_beta"]))
        self.write_workflow("on:\n  workflow_dispatch:\n  pull_request:")
        self.assertEqual(workflow_tokens(), {"test_alpha"})
        self.assertEqual(classify(), ([], ["test_beta"]))
        # Removing the automatic event must restore the gap, even though the
        # module remains reachable through exactly the same make prerequisites.
        self.write_workflow("on:\n  workflow_dispatch:")
        self.assertIn("test_alpha", classify()[1])

    def test_commented_triggers_and_calls_do_not_grant_coverage(self):
        self.write_workflow("#on:\n#  pull_request:\non:\n  workflow_dispatch:")
        self.assertEqual(workflow_tokens(), set())
        self.write_workflow("on: pull_request", "echo harmless # make outer test_alpha")
        self.assertEqual(workflow_tokens(), set())

    def test_nested_inputs_cannot_impersonate_an_automatic_event(self):
        self.write_workflow("on:\n  workflow_dispatch:\n    inputs:\n      pull_request:")
        self.assertEqual(workflow_tokens(), set())

    def test_schedule_is_not_a_code_change_gate(self):
        self.write_workflow("on:\n  schedule:\n    - cron: '0 0 * * *'")
        self.assertEqual(workflow_tokens(), set())
        self.assertEqual(workflow_tokens("other"), {"test_alpha"})
        self.assertIn("test_alpha", classify()[1])

    def test_supported_trigger_forms(self):
        for declaration in ("on: pull_request", "on: [push, pull_request]",
                            "'on': [\"push\", 'pull_request']",
                            "on:\n  pull_request:\n    paths:\n      - '**.py'"):
            with self.subTest(declaration=declaration):
                self.write_workflow(declaration)
                self.assertEqual(workflow_tokens(), {"test_alpha"})

    def test_unknown_or_empty_yaml_refuses_classification(self):
        for declaration in ("on: *events", "on: {pull_request: null}", "on:",
                            "name: missing trigger"):
            with self.subTest(declaration=declaration):
                self.write_workflow(declaration)
                with self.assertRaises(ValueError):
                    workflow_tokens()

    def test_included_mk_targets_and_tokens_are_discovered(self):
        root = Path(MAKEFILE).parent
        mk = root / "mk"
        mk.mkdir()
        (mk / "extra.mk").write_text("included-suite:\n\tpython3 -m unittest test_gamma\n")
        (root / "test_gamma.py").touch()
        Path(MAKEFILE).write_text(
            "include mk/extra.mk\n"
            "outer: inner included-suite\n"
            "inner:\n\tpython3 -m unittest test_alpha\n"
            "local:\n\tpython3 -m unittest test_beta\n"
        )
        self.write_workflow("on: pull_request")
        self.assertIn("test_gamma", makefile_tokens())
        self.assertEqual(workflow_tokens(), {"test_alpha", "test_gamma"})
        self.assertEqual(classify(), ([], ["test_beta"]))

    def test_included_mk_cycle_terminates(self):
        root = Path(MAKEFILE).parent
        mk = root / "mk"
        mk.mkdir()
        (mk / "a.mk").write_text("include mk/b.mk\ntgt-a:\n\tpython3 -m unittest test_gamma\n")
        (mk / "b.mk").write_text("include mk/a.mk\ntgt-b:\n\tpython3 -m unittest test_delta\n")
        Path(MAKEFILE).write_text("include mk/a.mk\nouter: tgt-a tgt-b\n")
        rules, tokens = parse_makefile()
        self.assertIn("tgt-a", rules)
        self.assertIn("tgt-b", rules)
        self.assertEqual(tokens, {"test_gamma", "test_delta"})

    def test_manifest_txt_is_discovered_and_comments_ignored(self):
        root = Path(MAKEFILE).parent
        mk = root / "mk"
        mk.mkdir()
        (mk / "outer.txt").write_text("# test_commented_out\ntest_gamma\ntest_delta # inline\n")
        (root / "test_gamma.py").touch()
        (root / "test_delta.py").touch()
        Path(MAKEFILE).write_text(
            "TEST_OUTER_MODULES = $(shell cat mk/outer.txt)\n"
            "outer:\n\tpython3 -m unittest $(TEST_OUTER_MODULES)\n"
            "local:\n\tpython3 -m unittest test_beta\n"
        )
        self.write_workflow("on: pull_request")
        self.assertEqual(makefile_tokens(), {"test_beta", "test_gamma", "test_delta"})
        self.assertEqual(workflow_tokens(), {"test_gamma", "test_delta"})
        self.assertEqual(classify(), (["test_alpha"], ["test_beta"]))


class FrontierScreenAutomaticRoute(unittest.TestCase):
    def test_screen_modules_are_reached_by_the_pull_request_workflow(self):
        # Pin this specific route, not any workflow elsewhere in the repository.
        source = Path(WORKFLOW_DIR) / "tool-tests.yml"
        self.assertIn("pull_request", workflow_triggers(source.read_text()))
        with tempfile.TemporaryDirectory() as tmp:
            (Path(tmp) / source.name).write_text(source.read_text())
            with mock.patch.dict(globals(), WORKFLOW_DIR=tmp):
                self.assertTrue({"test_ss_screen_verdict", "test_ss_visual_capture_region"}
                                <= workflow_tokens())

    def assert_workflow_inputs_trigger_tools(self, text, paths=None):
        if paths is None:
            paths = [".github/workflows/inventory-input" + suffix for suffix in WORKFLOW_SUFFIXES]
        # This checks the repository's quoted block-list path filters, applying
        # last-match-wins including exclusions. Name reachability alone cannot
        # catch editing a consumed workflow outside the gate's own path filter.
        for trigger in ("push", "pull_request"):
            block = re.search(r"^  " + trigger + r":\n(.*?)(?=^  [a-z_]+:|^\S|\Z)",
                              text, re.M | re.S)
            self.assertIsNotNone(block, trigger)
            patterns = re.findall(r"^\s+- [\"'](.+)[\"']\s*$", block[1], re.M)
            for path in paths:
                matches = False
                for pattern in patterns:
                    negative = pattern.startswith("!")
                    if fnmatch.fnmatchcase(path, pattern[1:] if negative else pattern):
                        matches = not negative
                self.assertTrue(matches, (trigger, path, patterns))

    def test_format_registry_inputs_trigger_tools(self):
        with mock.patch.object(sys, "path", [os.path.join(HERE, "core"), *sys.path]):
            import check_format_versions as formats
        paths = {spec.source_path for spec in formats.FORMAT_SPECS}
        paths.update((formats.PERSISTENT_FORMATS_DOC, formats.CHANGELOG_DOC, formats.RELEASE_NOTES_DOC))
        paths.update(f"{formats.FIXTURES_REL_DIR}/{name}" for name in formats.REQUIRED_FIXTURES)
        self.assert_workflow_inputs_trigger_tools(
            (Path(WORKFLOW_DIR) / "tool-tests.yml").read_text(), sorted(paths))

    def test_every_consumed_workflow_suffix_triggers_the_inventory(self):
        self.assert_workflow_inputs_trigger_tools(
            (Path(WORKFLOW_DIR) / "tool-tests.yml").read_text())

    def test_dropping_yaml_filter_is_rejected(self):
        text = (Path(WORKFLOW_DIR) / "tool-tests.yml").read_text()
        mutated = text.replace('      - ".github/workflows/*.yaml"\n', "")
        self.assertNotEqual(mutated, text)
        with self.assertRaises(AssertionError):
            self.assert_workflow_inputs_trigger_tools(mutated)

    def test_removing_the_ci_route_is_rejected(self):
        with tempfile.TemporaryDirectory() as tmp:
            altered = Path(tmp) / "Makefile"
            mk_dir = Path(MAKEFILE).parent / "mk"
            if mk_dir.is_dir():
                shutil.copytree(mk_dir, Path(tmp) / "mk")
            altered.write_text(Path(MAKEFILE).read_text())
            manifest = Path(tmp) / "mk/test-tools-ci.txt"
            target_file = manifest if manifest.is_file() else altered
            text = target_file.read_text()
            self.assertIn("test_ss_screen_verdict", text)
            self.assertIn("test_ss_visual_capture_region", text)
            if manifest.is_file():
                target_file.write_text("\n".join(
                    line for line in text.splitlines()
                    if line.strip() not in ("test_ss_screen_verdict", "test_ss_visual_capture_region")
                ) + "\n")
            else:
                target_file.write_text(
                    text.replace("test_ss_screen_verdict", "test_other_verdict")
                        .replace("test_ss_visual_capture_region", "test_other_region")
                )
            with mock.patch.dict(globals(), MAKEFILE=str(altered)):
                with self.assertRaises(AssertionError):
                    self.test_screen_modules_are_reached_by_the_pull_request_workflow()

    def test_manual_only_screen_route_is_rejected(self):
        with tempfile.TemporaryDirectory() as tmp:
            (Path(tmp) / "tool-tests.yml").write_text(
                "on: workflow_dispatch\njobs:\n  unit:\n    steps:\n"
                "      - run: make -C SheepShaver test-tools-ci\n")
            with mock.patch.dict(globals(), WORKFLOW_DIR=tmp):
                with self.assertRaises(AssertionError):
                    self.test_screen_modules_are_reached_by_the_pull_request_workflow()


class ToolTestRunnerInventory(unittest.TestCase):

    def setUp(self):
        with open(BACKLOG) as fh:
            self.backlog = json.load(fh)
        self.no_runner, self.no_ci_runner = classify()

    def _check(self, bucket, actual):
        recorded = set(self.backlog[bucket])
        actual = set(actual)
        new = sorted(actual - recorded)
        self.assertFalse(
            new,
            "%d module(s) exist with no %s and are not in the %r backlog:\n  %s\n"
            "A test no gate runs is not a gate. Wire each into a Makefile target "
            "(and, for CI coverage, into a code-triggered workflow), or -- only if it is "
            "genuinely unrunnable in that lane -- add it to %s with the reason in "
            "the commit message. Do NOT delete or skip the test to clear this."
            % (len(new),
               "runner at all" if bucket == "no_runner" else "CI runner",
               bucket, "\n  ".join(new), os.path.basename(BACKLOG)))

    def test_no_module_is_unrunnable_without_being_recorded(self):
        """A module named by no Makefile target and no workflow."""
        self._check("no_runner", self.no_runner)

    def test_no_module_escapes_ci_without_being_recorded(self):
        """A module reachable locally/manually but not by an automatic workflow."""
        self._check("no_ci_runner", self.no_ci_runner)

    def test_backlog_has_no_stale_entries(self):
        """An entry that has been wired up, or deleted, must leave the backlog.

        Without this the backlog only grows as a fiction: a module wired into a
        runner would keep its line, and the count would stop meaning anything.
        """
        present = set(modules())
        stale = []
        for bucket, actual in (("no_runner", self.no_runner),
                               ("no_ci_runner", self.no_ci_runner)):
            for name in self.backlog[bucket]:
                if name not in present:
                    stale.append("%s: %s (module no longer exists)"
                                 % (bucket, name))
                elif name not in set(actual):
                    stale.append("%s: %s (now has a runner -- remove this line "
                                 "and bank the gain)" % (bucket, name))
        self.assertFalse(stale, "stale backlog entries:\n  " + "\n  ".join(stale))

    def test_the_two_buckets_are_disjoint_and_the_scan_found_something(self):
        """In-band positive control.

        A scan that silently matched nothing -- a moved Makefile, a renamed
        workflow directory -- would classify EVERY module as `no_runner` and,
        because the backlog would then be a subset, could still look calm on the
        stale check alone. Assert the scan actually resolved runners.
        """
        self.assertEqual(set(self.no_runner) & set(self.no_ci_runner), set())
        total = len(modules())
        self.assertGreater(total, 100, "module scan found almost nothing")
        reached = total - len(self.no_runner) - len(self.no_ci_runner)
        self.assertGreater(
            reached, 20,
            "only %d of %d modules resolved to a workflow runner -- the scan "
            "itself is probably broken, not the repo" % (reached, total))


if __name__ == "__main__":
    present = set(modules())
    automatic = workflow_tokens()
    manual_only = (workflow_tokens("manual") - automatic) & present
    print("RUNNER-INVENTORY automatic=%d manual_only=%d (CI gap) other_only=%d" % (
        len(automatic & present), len(manual_only),
        len((workflow_tokens("other") - automatic - manual_only) & present)))
    for name in sorted(manual_only):
        print("MANUAL-ONLY CI-GAP " + name)
    if "--update-backlog" in sys.argv:
        nr, nci = classify()
        with open(BACKLOG) as fh:
            doc = json.load(fh)
        doc["no_runner"], doc["no_ci_runner"] = nr, nci
        with open(BACKLOG, "w") as fh:
            json.dump(doc, fh, indent=2)
            fh.write("\n")
        print("backlog rewritten: no_runner=%d no_ci_runner=%d" % (len(nr), len(nci)))
        sys.exit(0)
    sys.exit(0 if unittest.main(argv=[sys.argv[0]], exit=False)
             .result.wasSuccessful() else 1)
