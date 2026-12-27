#!/usr/bin/env bash
# Drive cancellation refusal controls through the real packaged WKWebView and backend lease.
set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
app_root="$(cd "$here/../.." && pwd)"
repo_root="$(cd "$app_root/.." && pwd)"
e2e_root="$repo_root/SheepShaver/e2e"
host_lease="$repo_root/SheepShaver/tools/core/ns-host-lease"
ports_python="$e2e_root/.venv/bin/python"
[ -x "$ports_python" ] || ports_python="python3"
binary="$app_root/src-tauri/target/release/bundle/macos/SheepStation.app/Contents/MacOS/SheepStation"

if [ ! -x "$binary" ]; then
  echo "ui-test binary not found at: $binary" >&2
  echo "Build it first: cd $app_root && pnpm build:ui-test:app" >&2
  exit 1
fi
if [ ! -x "$host_lease" ]; then
  echo "ns-host-lease not found at: $host_lease" >&2
  exit 1
fi

run_root="$(mktemp -d "${TMPDIR:-/tmp}/siliconsheep-cancel-ui.XXXXXX")"
library="$run_root/VMs"
mkdir -p "$library"

export NS_SILICONSHEEP_UI_TEST_BINARY="$binary"
export NS_SILICONSHEEP_UI_TEST_LIBRARY="$library"
# This assets-free phase does not open media; the config still requires an isolated placeholder.
export NS_SILICONSHEEP_UI_TEST_ISO="$library"
export NS_SILICONSHEEP_UI_TEST_PHASE=software-cancellation

(cd "$app_root" && "$host_lease" gui --purpose "SheepStation webview software-cancellation" -- \
  env PYTHONPATH="$e2e_root${PYTHONPATH:+:$PYTHONPATH}" "$ports_python" -m sse2e.ports -- \
  pnpm exec wdio run test/webview/wdio.conf.ts)
echo "software cancellation UI artifacts: $run_root"
