#!/usr/bin/env bash
# check-docs-safety.sh — lint TRACKED docs for instructions that would kill another
# agent's live SheepShaver run.
#
# This project forbids killing SheepShaver by name because multiple agents/users run
# emulators concurrently. The sanctioned mechanism is the slot protocol
# (SheepShaver/tools/README-slots.md): wrapper-owned timeout shutdown, or an exact
# lease-recorded PID for a verified owned run. `ss-reap.sh` repairs stale leases; since
# #1089 even its compatibility `--all` sweep explicitly spares live runs.
#
# RULE THIS SCRIPT IMPLEMENTS: flag any tracked, non-archived doc line that mentions
#   - `pkill` together with `SheepShaver` (kill-by-name of the emulator), or
#   - `killall`
# UNLESS that same line also contains a negation/warning word (never, not, forbidden,
# don't/do not, avoid, instead of — case-insensitive), which marks the line as
# forbidding the pattern rather than instructing the reader to run it. This is a
# per-line heuristic, not a parser: it will not catch a positive instruction whose
# negation is stated on an earlier or later line, and it does not understand code
# fences vs prose.
#
# Deliberate suppression: some docs legitimately talk ABOUT these flags (including
# this lint's own description) rather than instructing the reader to run them. Rewording into worse documentation to
# dodge the heuristic is not the fix; an explicit, greppable, per-line opt-out is. A
# line is suppressed if IT, OR THE LINE IMMEDIATELY ABOVE IT, contains a marker of the
# form:
#   <!-- docs-safety-ok: <reason> -->
# A reason is required (the marker is rejected as unsuppressed if empty) so every
# suppression is self-justifying and reviewable in a diff. The "line above" form exists
# for contexts where a trailing comment would corrupt the content itself (a Markdown
# table row, a fenced code sample meant to be copy-pasted verbatim). "Immediately
# above" skips over blank lines and bare code-fence delimiters (``` / ```lang) since
# those carry no content of their own — the marker sits outside the fence, right above
# where it opens, and still applies to the first real content line inside it.
#
# Do NOT fix a false positive by broadening NEGATION_RE or the hit patterns above:
# loosening the matcher creates false NEGATIVES (a missed real instruction), which is
# the failure that actually costs someone a live run. Suppression must be opted into
# per line, deliberately, not earned by making the heuristic blinder.
#
# Exclusions: docs/archive/** (historical record; not to be rewritten) and
# CHANGELOG.md (also historical record — entries describe what a past change DID, not
# an instruction for the reader to follow now; same rationale as docs/archive/**).
#
# Usage: SheepShaver/tools/check-docs-safety.sh   (run from anywhere in the repo)
# Exit status: 0 if clean, 1 if any violation remains.

set -uo pipefail

REPO_ROOT="$(git -C "$(dirname "${BASH_SOURCE[0]}")" rev-parse --show-toplevel 2>/dev/null)"
if [[ -z "$REPO_ROOT" ]]; then
    echo "check-docs-safety: not inside a git repo" >&2
    exit 2
fi
cd "$REPO_ROOT"

NEGATION_RE='(never|not|forbidden|don.t|do not|avoid|instead of)'
MARKER_RE='<!--[[:space:]]*docs-safety-ok:[[:space:]]*[^[:space:]].*-->'
FENCE_RE='^[[:space:]]*```'

violations=0

while IFS= read -r -d '' file; do
    # Only scan actual doc files.
    case "$file" in
        docs/archive/*) continue ;;
        CHANGELOG.md) continue ;;
        *.md) ;;
        *) continue ;;
    esac

    line_no=0
    # Most recent non-blank, non-fence-delimiter line seen so far — the "immediately
    # above" anchor for the line-above marker form (see header comment).
    last_content_line=""
    while IFS= read -r line || [[ -n "$line" ]]; do
        line_no=$((line_no + 1))

        hit=0
        if [[ "$line" == *pkill* && "$line" == *SheepShaver* ]]; then
            hit=1
        elif [[ "$line" == *killall* ]]; then
            hit=1
        fi

        is_fence_or_blank=0
        if [[ -z "$line" || "$line" =~ $FENCE_RE ]]; then
            is_fence_or_blank=1
        fi

        if [[ "$hit" -eq 1 ]]; then
            suppressed=0
            # Skip lines that are themselves forbidding the pattern (negated mentions).
            if echo "$line" | grep -qiE "$NEGATION_RE"; then
                suppressed=1
            fi
            # Skip lines carrying an explicit, reasoned suppression marker (on the
            # line itself or the nearest content line above it — see header comment).
            if [[ "$suppressed" -eq 0 ]] && echo "$line" | grep -qE "$MARKER_RE"; then
                suppressed=1
            fi
            if [[ "$suppressed" -eq 0 && -n "$last_content_line" ]] && echo "$last_content_line" | grep -qE "$MARKER_RE"; then
                suppressed=1
            fi

            if [[ "$suppressed" -eq 0 ]]; then
                echo "${file}:${line_no}: ${line}"
                echo "  remedy: use the slot protocol instead (SheepShaver/tools/README-slots.md) — never kill by process name."
                violations=$((violations + 1))
            fi
        fi

        [[ "$is_fence_or_blank" -eq 0 ]] && last_content_line="$line"
    done < "$file"
done < <(git ls-files -z -- '*.md')

if [[ "$violations" -gt 0 ]]; then
    echo ""
    echo "check-docs-safety: $violations violation(s) found." >&2
    exit 1
fi

echo "check-docs-safety: clean — no forbidden-kill instructions found in tracked docs."
exit 0
