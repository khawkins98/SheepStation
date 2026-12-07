#!/usr/bin/env python3
"""Check the structural PR-body contract described in CONTRIBUTING.md.

This intentionally checks presence and evidence markers, not writing quality. A
reviewer still decides whether the introduction genuinely helps a new reader.

It also rejects GitHub closing keywords anywhere except the one deliberate
form (#2006); ``--commit-msg-file`` runs only that rule for the commit-msg
hook, while ``--title`` enforces plain ASCII, the 72-character length cap, and
closing-keyword hygiene for local preflight and the PR-title workflow.

Check this script's exit status directly; never pipe it into a filter before
chaining a merge (e.g. ``... | tail -1 && ...``), because a shell pipeline
without ``pipefail`` returns the filter's zero status and masks lint failures.
"""

import argparse
import json
import re
import sys
from pathlib import Path


REQUIRED_SECTIONS = (
    "User impact",
    "Technical summary",
    "Acceptance criteria",
    "Branch-tip gates",
    "Status / definition of done",
)

# PR titles become the squash-merge commit subject (CONTRIBUTING.md), so they
# share the commit-msg hook's plain-ASCII and 72-char cap. Allowed bytes match
# the former pr-title-lint.yml pattern: TAB (0x09) and printable ASCII (0x20-0x7e),
# rejecting non-ASCII and control characters including CR/LF.
TITLE_MAX_LEN = 72
TITLE_DISALLOWED_RE = re.compile(r"[^\x09\x20-\x7e]+")


def without_html_comments(text):
    return re.sub(r"<!--.*?-->", "", text, flags=re.DOTALL)


def outside_fenced_blocks(text):
    """Return prose outside Markdown fenced code blocks.

    A literal ``\\n`` can be a deliberate code example, but in prose it nearly
    always means a client submitted escaped newlines instead of a readable body.
    """
    kept = []
    fence = None
    for line in text.splitlines(keepends=True):
        match = re.match(r"^\s*(`{3,}|~{3,})", line)
        if match:
            token = match.group(1)[0]
            if fence is None:
                fence = token
            elif token == fence:
                fence = None
            continue
        if fence is None:
            kept.append(line)
    return "".join(kept)


# GitHub closing-keyword grammar (#2006). Source: GitHub Docs, "Linking a pull
# request to an issue": the keywords are close/closes/closed, fix/fixes/fixed,
# resolve/resolves/resolved, "followed by colons or in uppercase", before
# #N or OWNER/REPO#N; commit messages merged to the default branch count too.
# GitHub applies them WHEREVER the phrase appears -- inside a quotation, after
# a negation, in a code span. That is how #1621 (twice) and #1608 were closed
# by accident, so this pattern is deliberately wider than the documented forms:
# it also takes a full issue URL and GH-N, any whitespace (including a line
# break) between keyword and reference, and matches inside code. The leading
# guard is "not preceded by a letter/digit/_" so "prefix #1" is not flagged;
# whether GitHub itself would close on "prefix #1" is SUSPECTED no, unmeasured.
CLOSING_KEYWORD = r"(?:close[sd]?|fix(?:e[sd])?|resolve[sd]?)"
ISSUE_REFERENCE = (
    r"(?:https?://github\.com/[\w.-]+/[\w.-]+/issues/\d+"
    r"|[\w.-]+/[\w.-]+#\d+"
    r"|#\d+"
    r"|GH-\d+)"
)
CLOSING_PHRASE_RE = re.compile(
    r"(?<![A-Za-z0-9_])" + CLOSING_KEYWORD + r"\s*:?\s*" + ISSUE_REFERENCE + r"(?![\w/])",
    re.IGNORECASE,
)
# The ONE allowed form: the phrase begins in column 0 of its line, outside a
# fenced code block, and keyword and reference sit on that same line
# ("Fixes #123", "Fixes #123. Part of #100."). Not after a list bullet, a
# quote marker or indentation: a deliberate closure has to be recognisable at a
# glance and greppable as ^Fixes. Only the phrase at column 0 is allowed, so in
# "Fixes #1, but not close #2" the second phrase is still rejected. Close
# several issues with several lines.


def _fenced_line_flags(lines):
    """Return, per line, whether it is a fence delimiter or inside a fence."""
    flags = []
    fence = None
    for line in lines:
        match = re.match(r"^\s*(`{3,}|~{3,})", line)
        if match:
            token = match.group(1)[0]
            if fence is None:
                fence = token
            elif token == fence:
                fence = None
            flags.append(True)
            continue
        flags.append(fence is not None)
    return flags


def closing_keyword_errors(text, commit_message=False):
    """Reject closing-keyword phrases that are not the deliberate line form.

    A phrase is allowed only when it begins in column 0 of a line outside a
    fenced code block (a deliberate closure is not example code) and ends on
    that line. Everything else -- inline, quoted, negated, in a code span or
    block, after a bullet, or split across lines -- is
    rejected, because GitHub would close the issue anyway. With
    ``commit_message``, lines starting with '#' are dropped first, as git's
    default cleanup does.

    This does not establish that GitHub WILL close on every rejected phrase;
    it rejects anything GitHub might act on.
    """
    lines = text.splitlines()
    if commit_message:
        lines = [line for line in lines if not line.startswith("#")]
    in_fence = _fenced_line_flags(lines)
    joined = "\n".join(lines)
    starts = []
    offset = 0
    for line in lines:
        starts.append(offset)
        offset += len(line) + 1

    errors = []
    for match in CLOSING_PHRASE_RE.finditer(joined):
        index = 0
        while index + 1 < len(starts) and starts[index + 1] <= match.start():
            index += 1
        line = lines[index]
        line_end = starts[index] + len(line)
        if (
            not in_fence[index]
            and match.start() == starts[index]
            and match.end() <= line_end
        ):
            continue
        phrase = " ".join(match.group(0).split())
        reference = re.search(ISSUE_REFERENCE + r"$", phrase, re.IGNORECASE).group(0)
        errors.append(
            'line {}: closing keyword "{}" does not start its line; GitHub '
            "closes the issue even when the phrase is quoted, negated or in code. Write "
            '"Part of {}" or "Refs {}" instead, or start a line with "Fixes {}" '
            "if this really completes it (CONTRIBUTING.md, #2006).".format(
                index + 1, phrase, reference, reference, reference
            )
        )
    return errors


def sections(body):
    found = {}
    matches = list(re.finditer(r"^##[ \t]+(.+?)[ \t]*$", body, flags=re.MULTILINE))
    for index, match in enumerate(matches):
        title = match.group(1).strip()
        if title in REQUIRED_SECTIONS:
            end = matches[index + 1].start() if index + 1 < len(matches) else len(body)
            found[title] = body[match.end():end]
    return found


def meaningful_text(text):
    text = without_html_comments(text)
    lines = []
    for line in text.splitlines():
        stripped = line.strip()
        if not stripped or stripped in {"-", "*"}:
            continue
        if re.fullmatch(r"[-*] \[[ xX]\]", stripped):
            continue
        lines.append(stripped)
    return "\n".join(lines)


def check_title(title):
    """Check PR title: plain ASCII (TAB + 0x20-0x7e), <= 72 chars, no misplaced closing keywords."""
    errors = []
    bad = TITLE_DISALLOWED_RE.findall(title)
    if bad:
        offending = ", ".join(ascii(chunk) for chunk in bad)
        errors.append(
            "PR title contains non-ASCII or control characters ({}). "
            "Use plain ASCII - e.g. '-' not an em-dash (CONTRIBUTING.md).".format(offending)
        )
    if len(title) > TITLE_MAX_LEN:
        errors.append(
            "PR title is {} chars (limit {}; it wraps in GitHub). "
            "Shorten it; put detail in the description (CONTRIBUTING.md).".format(
                len(title), TITLE_MAX_LEN
            )
        )
    errors.extend(closing_keyword_errors(title))
    return errors


def check_body(body):
    errors = []
    prose = outside_fenced_blocks(body)
    if "\\n" in prose:
        errors.append("PR body contains literal \\n outside a fenced code block; use real newlines.")

    found = sections(body)
    for title in REQUIRED_SECTIONS:
        if title not in found:
            errors.append("missing required heading: ## " + title)
        elif not meaningful_text(found[title]):
            errors.append("section has no reader-visible content: ## " + title)

    user_impact = meaningful_text(found.get("User impact", ""))
    technical = meaningful_text(found.get("Technical summary", ""))
    if user_impact and len(re.sub(r"[^A-Za-z0-9]", "", user_impact)) < 20:
        errors.append("## User impact needs a short reader-facing explanation, not a placeholder.")
    if technical and len(re.sub(r"[^A-Za-z0-9]", "", technical)) < 20:
        errors.append("## Technical summary needs a short explanation, not a placeholder.")

    acceptance = meaningful_text(found.get("Acceptance criteria", ""))
    if acceptance and not re.search(r"\b(?:VERIFIED|SUSPECTED)\b", acceptance, re.IGNORECASE):
        errors.append("## Acceptance criteria must tag the measured claim VERIFIED or SUSPECTED.")

    gates = meaningful_text(found.get("Branch-tip gates", ""))
    if gates and not re.search(r"\b(?:PASS|FAIL|UNMEASURED|N/A)\b|score\s*=", gates, re.IGNORECASE):
        errors.append("## Branch-tip gates needs an actual result (PASS, FAIL, UNMEASURED, N/A, or score=...).")

    all_visible = meaningful_text(body)
    if all_visible and not re.search(r"\b(?:does not|did not|unmeasured|limitation)\b", all_visible, re.IGNORECASE):
        errors.append("state a current limitation or what did not happen, as required by CONTRIBUTING.md.")
    # Raw body, HTML comments included: whether GitHub skips keywords inside
    # a comment is unmeasured, so a comment is not a safe place for one.
    errors.extend(closing_keyword_errors(body))
    return errors


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--event", type=Path, help="GitHub pull_request event JSON")
    source.add_argument("--body-file", type=Path, help="local PR body to check")
    source.add_argument(
        "--commit-msg-file",
        type=Path,
        help="commit message file (commit-msg hook); checks only closing keywords",
    )
    source.add_argument(
        "--title",
        help="PR title; checks plain ASCII, 72-char cap, and closing keywords",
    )
    args = parser.parse_args(argv)

    if args.commit_msg_file:
        errors = closing_keyword_errors(args.commit_msg_file.read_text(), commit_message=True)
        for error in errors:
            print("ERROR: " + error)
        if errors:
            return 1
        print("OK: commit message has no misplaced closing keyword.")
        return 0

    if args.title is not None:
        errors = check_title(args.title)
        for error in errors:
            print("ERROR: " + error)
        if errors:
            return 1
        print("OK: PR title is plain ASCII, <= {} chars, and has no misplaced closing keyword.".format(TITLE_MAX_LEN))
        return 0

    if args.event:
        event = json.loads(args.event.read_text())
        body = event.get("pull_request", {}).get("body")
        if body is None:
            parser.error("event has no pull_request.body")
    else:
        body = args.body_file.read_text()

    errors = check_body(body)
    if errors:
        for error in errors:
            print("ERROR: " + error)
        print("See CONTRIBUTING.md#required-pr-protocol and .github/pull_request_template.md.")
        return 1
    print("OK: PR body satisfies the structural contract.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
