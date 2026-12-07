#!/usr/bin/env bash
# Refuse to certify a production bundle that was never scanned.
#
# WHY THIS IS A SCRIPT AND NOT `! grep -R ... dist/assets/*.js`:
# that one-liner passed having scanned NOTHING. `grep -R` exits 2 when the path
# does not exist, `!` inverts 2 to 0, and the gate reported success -- from
# inside the shipping `pnpm check` chain, so a tree with no `dist/` certified
# its own production seams clean. Measured 2026-09-11 (#1258): with `dist/`
# absent, exit was 0, byte-identical to a real pass.
#
# The rule this encodes: a gate that inspected zero units of its own domain has
# not passed, it has abstained -- and an abstention that prints PASS is worse
# than no gate, because it is counted as evidence.
set -uo pipefail

SEAMS='Injected asynchronous launch failure|ns-ui-test-fail-next-launch|ns-ui-test-hold-software-operation|injected cancellation refusal'
DIR="${1:-dist/assets}"

shopt -s nullglob
files=("$DIR"/*.js)
shopt -u nullglob

if [[ ${#files[@]} -eq 0 ]]; then
    echo "check:production-seams: REFUSING -- no .js files in '$DIR'." >&2
    echo "  Nothing was scanned, so nothing is certified. Run 'pnpm vite:build' first." >&2
    exit 1
fi

# Report the denominator. A count is what separates "clean" from "did not look".
if grep -l -E "$SEAMS" "${files[@]}"; then
    echo "check:production-seams: FAIL -- test seam(s) reached the production bundle (scanned ${#files[@]} file(s))" >&2
    exit 1
fi

echo "check:production-seams: PASS (scanned ${#files[@]} file(s) in $DIR, no test seams)"
