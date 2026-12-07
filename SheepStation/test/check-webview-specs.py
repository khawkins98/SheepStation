#!/usr/bin/env python3
"""Fail when a webview spec refers to something the app can no longer produce.

WHY THIS EXISTS. The webview phases (`run-dialogs.sh`, `run-confirms.sh`, `run-tour.sh`) need the
opt-in ui-test app build, so they are deliberately outside `pnpm check` -- the fast gate staying
fast is why people run it. The cost of that choice showed up for real: #1024 moved a Mac's
settings into the Mac's own window, `dialogs.spec.ts` went on switching to a
"configuration-<id>" window that nothing creates any more, and the whole phase failed in its
`before` hook on main for days. Nothing noticed, because nothing ran it.

This is the cheap half of the fix. It runs in the fast gate, needs no build, no app and no
window, and catches the specific way those specs rot: they name things -- window labels, actions,
sections -- that the app used to make and no longer does.

It deliberately does NOT try to be a substitute for running the phases. A spec can be perfectly
consistent with the source and still be wrong about behaviour; only the real WKWebView answers
that. What this rules out is the class of failure where the spec is talking about an app that no
longer exists.

TWO RULES, both derived from the source rather than hardcoded, so this file does not become its
own stale copy of the app's vocabulary:

1. **Window labels.** Every label a spec switches to must be one the app can create -- an exact
   literal (`main`, `inspector`, `app-settings`) or a generated prefix (`console-`). This is the
   rule that would have caught #1024 the day it landed.

2. **`data-*` tokens.** Every `data-action` / `data-modal` / `data-section` a spec selects must
   appear as a quoted string somewhere in `src/`.

Rule 2 is deliberately loose -- "appears as a string", not "appears as a literal attribute" --
and that is a measured choice, not laziness. Many of these tokens are never written as an
attribute at all: `hand-over-volume` is produced by `button("hand-over-volume", ...)` and the
settings sections come from a table of tuples. Requiring a literal `data-action="..."` reported
seven tokens that all genuinely exist, and a gate that cries wolf is one somebody switches off.
The looser rule still catches what matters: rename or delete a token and the string disappears
from src entirely.

3. **No raw WebDriver clicks or displayed-waits (#2559)** in the specs that drive the golden and
   tour screens (smoke, confirms, tour). render() replaces #app on every state change, and the
   embedded macOS driver reports a detached element as a generic "A JavaScript exception
   occurred", which WebdriverIO does not re-fetch. So `el.click()` and a non-reverse
   `$(sel).waitForDisplayed()` must go through `test/webview/fresh-element.ts` (`freshClick`,
   `waitForFreshDisplayed`, or a spec's own fresh-poll helper). This is a line scan: it skips
   `//` comments and optional-chained DOM clicks (`?.click()` inside browser.execute), and it
   does not see a call split across lines or a handle passed through another name. It says
   nothing about reads (getText/getAttribute); those follow the same convention by review.
"""
from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent.parent
SPECS = HERE / "test/webview/specs"


def read_all(root: Path, suffix: str, skip_tests: bool = False) -> str:
    parts = []
    for path in sorted(root.rglob(f"*{suffix}")):
        if skip_tests and path.name.endswith(".test.ts"):
            continue
        parts.append(path.read_text())
    return "\n".join(parts)


def producible_labels(ts: str, rust: str) -> tuple[set[str], set[str]]:
    """Window labels the app can actually create: exact ones, and generated prefixes."""
    labels = set(re.findall(r'WebviewWindow\(\s*"([a-z][a-z0-9-]*)"', ts))
    labels |= set(re.findall(r'const\s+[A-Z_]*LABEL[A-Z_]*\s*=\s*"([a-z][a-z0-9-]*)"', ts))
    # The Library window is built in Rust, not TypeScript, so scanning only the frontend would
    # report `main` -- the one label every spec uses -- as unproducible.
    labels |= set(re.findall(r'WebviewWindowBuilder::new\([^,]+,\s*"([a-z][a-z0-9-]*)"', rust))
    labels |= set(re.findall(r'get_webview_window\(\s*"([a-z][a-z0-9-]*)"', rust))

    conf = json.loads((HERE / "src-tauri/tauri.conf.json").read_text())
    for window in conf.get("app", {}).get("windows", []) or []:
        if window.get("label"):
            labels.add(window["label"])

    # `console-${vmId}` and friends: a per-Mac label is generated, so specs can only be checked
    # against its prefix.
    prefixes = set(re.findall(r"`([a-z][a-z0-9-]*-)\$\{", ts))
    return labels, prefixes


def spec_window_labels() -> dict[str, list[tuple[str, int]]]:
    """Labels each spec names, whether inline or via a `const SOMETHING_WINDOW = "..."`.

    Both forms matter: the stale label from #1024 was in a constant, so a check that only read
    `switchWindow("...")` arguments would have missed the very bug that motivated this.
    """
    found: dict[str, list[tuple[str, int]]] = {}
    for path in sorted(SPECS.glob("*.ts")):
        for number, line in enumerate(path.read_text().splitlines(), 1):
            for label in re.findall(r'switch(?:To)?Window\(\s*"([^"]+)"', line):
                found.setdefault(label, []).append((path.name, number))
            for label in re.findall(r'const\s+[A-Z_]*WINDOW[A-Z_]*\s*=\s*"([^"]+)"', line):
                found.setdefault(label, []).append((path.name, number))
    return found


RETIRED_CONSOLE_PATTERNS: tuple[tuple[re.Pattern[str], str], ...] = (
    (re.compile(r"switchWindow\(\s*consoleLabel\b"), "switchWindow(consoleLabel) targets retired Console WebView"),
    (re.compile(r"index\.html\?console="), "index.html?console= URL targets retired Console WebView"),
    (re.compile(r"\.console-display__rfb\b"), ".console-display__rfb selector targets retired noVNC RFB canvas"),
    (re.compile(r"#console-rfb-target\b"), "#console-rfb-target selector targets retired noVNC RFB target"),
    (re.compile(r"\.console-toolbar\b"), ".console-toolbar selector targets retired Console WebView toolbar"),
    (re.compile(r"\.console-shell\b"), ".console-shell selector targets retired Console WebView shell"),
    (re.compile(r"#console-transport-status\b"), "#console-transport-status targets retired Console WebView status overlay"),
    (re.compile(r"ns-ui-test-console-transport\b"), "ns-ui-test-console-transport targets retired RFB test seam"),
    (re.compile(r"ns-ui-test-request-console-close\b"), "ns-ui-test-request-console-close targets retired Console WebView close event"),
    (re.compile(r"siliconsheep\.console-scale\."), "siliconsheep.console-scale.* targets retired noVNC scaling key"),
)


def retired_console_references() -> list[str]:
    """Find specs still referencing Console WebView / noVNC DOM nodes or test seams (#3815)."""
    found: list[str] = []
    for path in sorted(SPECS.glob("*.ts")):
        for number, line in enumerate(path.read_text().splitlines(), 1):
            if line.lstrip().startswith("//"):
                continue
            for pattern, reason in RETIRED_CONSOLE_PATTERNS:
                if pattern.search(line):
                    found.append(f"{path.name}:{number}: {reason}")
                    break
    return found


def spec_data_tokens() -> dict[tuple[str, str], list[tuple[str, int]]]:
    found: dict[tuple[str, str], list[tuple[str, int]]] = {}
    for path in sorted(SPECS.glob("*.ts")):
        for number, line in enumerate(path.read_text().splitlines(), 1):
            for attr in ("action", "modal", "section"):
                for token in re.findall(r'data-%s="([a-z0-9-]+)"' % attr, line):
                    found.setdefault((attr, token), []).append((path.name, number))
    return found


# Rule 3 (#2559). dialogs.spec.ts and software-cancellation.spec.ts are not yet swept.
FRESH_SPECS = ("smoke.spec.ts", "confirms.spec.ts", "tour.spec.ts")
RAW_ACTIONS = (
    (re.compile(r"(?<!\?)\.click\("), "WebDriver .click(); use freshClick(selector)"),
    (re.compile(r"\.waitForDisplayed\((?![^)]*reverse)"),
     "non-reverse .waitForDisplayed(); use waitForFreshDisplayed(selector)"),
)


def raw_webdriver_actions() -> list[str]:
    problems = []
    for name in FRESH_SPECS:
        for number, line in enumerate((SPECS / name).read_text().splitlines(), 1):
            if line.lstrip().startswith("//"):
                continue
            for pattern, advice in RAW_ACTIONS:
                if pattern.search(line):
                    problems.append(f"{name}:{number}: raw {advice} -- {line.strip()}")
    return problems


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--audit-console-refs",
        action="store_true",
        help="Print remaining Console WebView / noVNC references across specs without failing while console- is still in src/.",
    )
    parser.add_argument(
        "--sdl3-cutover",
        action="store_true",
        help="Fail if any spec still references retired Console WebView / noVNC selectors or seams.",
    )
    args = parser.parse_args(argv)

    ts = read_all(HERE / "src", ".ts", skip_tests=True)
    rust = read_all(HERE / "src-tauri/src", ".rs")
    labels, prefixes = producible_labels(ts, rust)

    problems: list[str] = []

    for label, sites in sorted(spec_window_labels().items()):
        if label in labels or any(label.startswith(p) for p in prefixes):
            continue
        where = ", ".join(f"{f}:{n}" for f, n in sites)
        problems.append(
            f'window label "{label}" ({where}) is one nothing in the app creates.\n'
            f"    it can create: {', '.join(sorted(labels))}"
            f" or anything starting with {', '.join(sorted(prefixes))}"
        )

    for (attr, token), sites in sorted(spec_data_tokens().items()):
        if f'"{token}"' in ts or f"'{token}'" in ts:
            continue
        where = ", ".join(f"{f}:{n}" for f, n in sites)
        problems.append(f'data-{attr}="{token}" ({where}) appears nowhere in src/.')

    raw = raw_webdriver_actions()
    if raw:
        print("check:webview-specs FAILED: raw WebDriver actions on possibly stale handles (#2559)",
              file=sys.stderr)
        for problem in raw:
            print(f"  - {problem}", file=sys.stderr)
        return 1

    console_cutover_active = args.sdl3_cutover or "console-" not in prefixes
    retired_refs = retired_console_references()
    if console_cutover_active and retired_refs:
        for ref in retired_refs:
            problems.append(ref)

    if problems:
        print("check:webview-specs FAILED", file=sys.stderr)
        print(
            "A webview spec names something the app no longer produces, so the phase would fail\n"
            "the moment somebody ran it -- which, since these phases are outside `pnpm check`,\n"
            "might not be for weeks.\n",
            file=sys.stderr,
        )
        for problem in problems:
            print(f"  - {problem}", file=sys.stderr)
        return 1

    if args.audit_console_refs:
        by_spec: dict[str, int] = {}
        for ref in retired_refs:
            spec_name = ref.split(":", 1)[0]
            by_spec[spec_name] = by_spec.get(spec_name, 0) + 1
        print(f"console-webview audit: {len(retired_refs)} reference(s) across {len(by_spec)} spec(s)")
        for spec_name, count in sorted(by_spec.items()):
            print(f"  - {spec_name}: {count}")

    print("check:webview-specs: every window label and data-* token still exists; "
          "smoke/confirms/tour use fresh-element actions.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
