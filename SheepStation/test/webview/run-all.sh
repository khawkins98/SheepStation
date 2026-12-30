#!/usr/bin/env bash
# Build the ui-test app once and run every assets-free webview phase.
#
# WHY. These phases catch a bug class nothing else can: `window.confirm` returns false and
# `window.prompt` returns null in this webview, and jsdom stubs them the same way, so a jsdom
# suite is green against exactly the bugs they exist to find. But they need the opt-in ui-test
# build, so they sit outside `pnpm check` -- and the cost of that is measured, not theoretical:
# #1024 moved settings into the Mac's own window, dialogs.spec.ts kept switching to a window
# nothing creates any more, and it failed in its `before` hook on main for days because nothing
# ran it.
#
# `check:webview-specs` is the cheap half of that fix and runs in the fast gate. This is the
# other half: one command, so running the real thing before merging a UI change is a single step
# rather than remembering which runners exist.
#
#   ./run-all.sh              # build, then run every assets-free phase
#   ./run-all.sh --no-build   # reuse the app already built
#
# NOT INCLUDED: the `smoke` phase or `run-upgrade-disc.sh`. `smoke` installs Mac OS and needs real
# media; `run-upgrade-disc.sh` builds an Upgrade Disc requiring cached `SheepBatchImage.bin`. Both
# stay outside the assets-free phases; run them directly when a change touches install, Upgrade Disc,
# or Console lifecycle. Saying so
# here rather than quietly running three phases and calling it "all".
set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
app_root="$(cd "$here/../.." && pwd)"
repo_root="$(cd "$app_root/.." && pwd)"
host_lease="$repo_root/SheepShaver/tools/core/ns-host-lease"

build=1
while [ $# -gt 0 ]; do
  case "$1" in
    --no-build) build=0; shift ;;
    *) echo "unknown argument: $1" >&2; exit 2 ;;
  esac
done

if [ "$build" -eq 1 ]; then
  echo "=== building the ui-test app ==="
  # Rebuilding by default is what makes this safe to run at any point, rather than only after
  # remembering which build ran last. It is also cheap next to the phases themselves.
  (cd "$app_root" && pnpm build:ui-test:app)
else
  # Not a hypothetical. A confirms run once failed twice in a row with "clicking Delete produced
  # no dialog" -- the exact wording of a real product regression -- and a rebuild fixed it, with
  # no source change in between. The cause was never established (a production `vite:build` in
  # `pnpm check` was the obvious suspect and was ruled out: the app embeds its frontend, so a
  # production dist demonstrably does not affect it). Until it is understood, treat a failure
  # after --no-build as suspect and re-run with a build before believing it.
  echo "warning: --no-build. A stale app fails in language indistinguishable from a product" >&2
  echo "         bug. Re-run without --no-build before trusting any failure below." >&2
fi

phases=(run-dialogs.sh run-confirms.sh run-software-cancellation.sh run-tour.sh)

if [ ! -x "$host_lease" ]; then
  echo "ns-host-lease not found at: $host_lease" >&2
  exit 1
fi

"$host_lease" gui --purpose "SheepStation webview suite" -- bash -c '
  set -euo pipefail
  here="$1"; shift
  failed=()
  for phase in "$@"; do
    echo
    echo "=== $phase ==="
    if "$here/$phase"; then
      echo "--- $phase: PASS"
    else
      echo "--- $phase: FAIL"
      failed+=("$phase")
    fi
  done
  echo
  if [ "${#failed[@]}" -gt 0 ]; then
    echo "webview phases FAILED: ${failed[*]}" >&2
    exit 1
  fi
  echo "webview phases: $# passed (smoke not included -- it needs real media)."
' _ "$here" "${phases[@]}"
