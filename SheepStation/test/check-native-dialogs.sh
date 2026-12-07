#!/usr/bin/env bash
# Fails when a bare `confirm`, `prompt` or `alert` call reappears in src/.
#
# These do not work in this webview and never did. wry's WKUIDelegate implements no JavaScript
# panel methods, and WebKit's contract for an unimplemented one is that nothing is drawn and the
# call returns its dismissed value immediately: `confirm()` returns false, `prompt()` returns
# null, `alert()` is a silent no-op (#1015).
#
# That failure mode is why this gate exists rather than a code review note. Nothing throws and
# nothing is logged -- a `confirm()` guard simply takes the refusing branch forever, so the
# feature behind it looks like one that was never finished. Three shipped that way for months:
# deleting a Mac, cancelling the wizard, and quitting with a Mac still running. The last could
# not be worked around at all, because the guard sat after `preventDefault()`.
#
# Use `askConfirm` / `askText` from src/shared/ask.ts instead.
#
# Unlike check-vocabulary.sh this is not a ratchet with a baseline: the answer is zero, and a
# baseline file would only invite the next one to be added to it.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$here"

tmp="$(mktemp)"
trap 'rm -f "$tmp"' EXIT

# Bare `confirm(` and the explicit `window.confirm(` spelling both count. Anything else reached
# through a dot is somebody's own method and is left alone.
#
# The `|| true` is load-bearing: under `set -o pipefail` a grep matching nothing returns 1, so
# the pipeline fails and the script aborts -- silently, before printing -- at exactly the moment
# the check passes. The vocabulary gate shipped with that bug; a gate that breaks when it
# succeeds is worse than no gate.
find src -name '*.ts' ! -name '*.test.ts' -print0 \
  | xargs -0 grep -nE '(^|[^.[:alnum:]_])(window\.)?(confirm|prompt|alert)[[:space:]]*\(' \
  | grep -vE '^[^:]+:[0-9]+: *(\*|//|/\*)' \
  > "$tmp" || true

count="$(wc -l < "$tmp" | tr -d ' ')"

if [ "$count" -gt 0 ]; then
  echo "check:native-dialogs FAILED: $count line(s) with a bare confirm/prompt/alert in src/." >&2
  echo "These always answer 'no' in this webview and draw nothing." >&2
  echo "Use askConfirm / askText from src/shared/ask.ts instead." >&2
  cat "$tmp" >&2
  exit 1
fi

echo "check:native-dialogs: no bare confirm/prompt/alert in src/."
