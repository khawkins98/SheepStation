#!/usr/bin/env bash
# Deterministic controls for config routing and packaged-process ownership. No app is launched.
set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
app_root="$(cd "$here/../.." && pwd)"
scratch="$(mktemp -d "${TMPDIR:-/tmp}/siliconsheep-lifecycle.XXXXXX")"
owned_dir="$scratch/[owned]"
unrelated_dir="$scratch/owned"
mkdir -p "$owned_dir" "$unrelated_dir"
trap 'kill "${owned_pid:-}" "${unrelated_pid:-}" 2>/dev/null || true; rm -rf "$scratch"' EXIT

export NS_SILICONSHEEP_UI_TEST_BINARY=/bin/true
export NS_SILICONSHEEP_UI_TEST_LIBRARY="$scratch"
export NS_SILICONSHEEP_UI_TEST_ISO="$scratch"

phases=(ati-resize standard-resize ati-settings console-close console-exchange console-interaction console-lifecycle
  console-live console-optical console-performance console-routing console-settings confirms create
  dialogs host-3d-policy install-completion launch-recovery media-lifecycle shutdown-stall return tour unclassic upgrade-disc)
for phase in "${phases[@]}"; do
  export NS_SILICONSHEEP_UI_TEST_PHASE="$phase"
  [ "$phase" = return ] && export NS_SILICONSHEEP_UI_TEST_SHARED="$scratch"
  (cd "$app_root" && pnpm exec tsx -e 'import("./test/webview/wdio.conf.ts")')
done

export NS_SILICONSHEEP_UI_TEST_PHASE=bogus-phase
if (cd "$app_root" && pnpm exec tsx -e 'import("./test/webview/wdio.conf.ts")' >"$scratch/bogus.out" 2>&1); then
  echo "bogus WebDriver phase was accepted" >&2
  exit 1
fi
grep -F "Unknown NS_SILICONSHEEP_UI_TEST_PHASE: bogus-phase" "$scratch/bogus.out" >/dev/null

# Locally linked stand-ins make `comm` expose distinct executable paths. Copying a signed macOS
# system binary changes its identity and the kernel kills it, which would make this control vacuous.
cc -x c -o "$owned_dir/SheepStation" - <<'EOF'
#include <stdlib.h>
#include <unistd.h>
int main(int argc, char **argv) { sleep((unsigned)atoi(argv[1])); return 0; }
EOF
cp "$owned_dir/SheepStation" "$unrelated_dir/SheepStation"
codesign --force --sign - "$unrelated_dir/SheepStation" >/dev/null 2>&1
# Brackets reproduce the review's regex-metacharacter discriminator.
"$owned_dir/SheepStation" 2 & owned_pid=$!
"$unrelated_dir/SheepStation" 20 & unrelated_pid=$!

started=$SECONDS
(cd "$scratch" && "$here/run-tour.sh" --binary "[owned]/SheepStation" --lifecycle-wait-only)
elapsed=$((SECONDS - started))
[ "$elapsed" -ge 1 ] || { echo "owned executable was not waited for" >&2; exit 1; }
if kill -0 "$owned_pid" 2>/dev/null; then
  echo "owned executable was still live after the wait" >&2
  exit 1
fi
kill -0 "$unrelated_pid" || { echo "unrelated executable was reaped" >&2; exit 1; }
kill "$unrelated_pid"
wait "$unrelated_pid" 2>/dev/null || true
unrelated_pid=""

(cd "$app_root" && pnpm exec tsx --test test/webview/managed-run.node-test.ts)
echo "webview lifecycle contracts: all phases owned; bogus phase rejected; exact process conserved"
