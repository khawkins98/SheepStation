#!/usr/bin/env bash
# Explicit preflight for the two integration tests that exercise real Mac OS media.
#
# The Rust tests remain ignored in the assets-free suite. Letting them return success when the
# private ISO was absent made a named variation indistinguishable from a pass that ran nothing, so
# this runner refuses before Cargo unless every non-redistributable prerequisite is present.
set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
app_root="$(cd "$here/.." && pwd)"
iso="/Users/Shared/macemu/macos-922-uni.iso"

for required in "$iso" "$app_root/../SheepShaver/tools/sheep" "$app_root/../SheepShaver/tools/apm-tool"; do
  if [ ! -f "$required" ]; then
    echo "private-storage prerequisite missing: $required" >&2
    echo "No test ran; this is not a pass." >&2
    exit 2
  fi
done

cd "$app_root/src-tauri"
exec ../tools/with-sccache.sh cargo test --locked -p sheepstation-core --lib private_media_ -- --ignored --test-threads=1
