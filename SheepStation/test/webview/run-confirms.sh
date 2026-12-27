#!/usr/bin/env bash
# Drive the two confirmations that guarded unreachable actions, against the real packaged webview.
#
# WHY THE REAL WEBVIEW. `window.confirm` returns false immediately in this app -- wry's
# WKUIDelegate implements no JS-panel method, and WebKit never draws a panel it has no delegate
# for. jsdom stubs confirm() to return false too, so a jsdom suite is green against exactly the
# bug this covers (#1015). Only the real WKWebView distinguishes "a dialog opened" from "a dialog
# silently did not".
#
# The two cases are the ones where always-"no" made an action UNREACHABLE rather than awkward:
# deleting a Mac, and cancelling the wizard once it had progress.
#
# Assets-free by construction: no ROM, no disc image, no emulator process. The fixture Mac exists
# only to be deleted, and the wizard reaches "has progress" via the Old World target, the one
# path that becomes ready with no media.
#
# Deliberately NOT wired into `pnpm test:unit`: it needs the opt-in ui-test app build, and the
# fast gate staying fast is why people run it.
#
#   pnpm build:ui-test        # once, to produce the app this drives
#   ./run-confirms.sh
set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
app_root="$(cd "$here/../.." && pwd)"
repo_root="$(cd "$app_root/.." && pwd)"
e2e_root="$repo_root/SheepShaver/e2e"
host_lease="$repo_root/SheepShaver/tools/core/ns-host-lease"
ports_python="$e2e_root/.venv/bin/python"
[ -x "$ports_python" ] || ports_python="python3"
binary="$app_root/src-tauri/target/release/bundle/macos/SheepStation.app/Contents/MacOS/SheepStation"

while [ $# -gt 0 ]; do
  case "$1" in
    --binary) binary="$2"; shift 2 ;;
    *) echo "unknown argument: $1" >&2; exit 2 ;;
  esac
done

if [ ! -x "$binary" ]; then
  echo "ui-test binary not found at: $binary" >&2
  echo "Build it first:  cd $app_root && pnpm build:ui-test" >&2
  exit 1
fi
if [ ! -x "$host_lease" ]; then
  echo "ns-host-lease not found at: $host_lease" >&2
  exit 1
fi

run_root="$(mktemp -d "${TMPDIR:-/tmp}/siliconsheep-confirms.XXXXXX")"
library="$run_root/VMs"
mkdir -p "$library/confirm-mac.sheepvm"

# The last Mac's deletion exposes first-run setup when no engine is discoverable (#2667),
# which intentionally has no New Mac button. Give engine discovery a private executable so
# this assets-free phase reaches the real wizard even in an unbuilt checkout. This is NOT an
# emulator: it has no NewSheep identity marker, refuses execution, and any invocation fails
# the phase below. No ROM, VM policy, media, or guest outcome is simulated here.
engine="$run_root/nonbooting-engine"
cat > "$engine" <<'EOF'
#!/bin/sh
printf '%s\n' 'ERROR: confirms phase attempted to execute its nonbooting engine' > "$0.invoked"
exit 97
EOF
chmod +x "$engine"
export NS_SLOT_BINARY="$engine"

# A Mac that is ALLOWED a Work Disk, which is the one thing the tour's fixture is not.
# writable_volumes_reason() refuses any profile that cannot keep anything between starts, so the
# storage topology and boot role below are load-bearing: without them "Create Work Disk..." is
# rendered disabled and the dialog under test is unreachable. Still no ROM, disk or ISO -- the
# predicate reads the profile's topology fields, not media on disk.
printf '%s\n' \
  '[{' \
  '  "id": "confirm-mac.sheepvm",' \
  '  "name": "Confirm Mac",' \
  '  "rom_path": "",' \
  '  "ram_mb": 256,' \
  '  "disk_paths": [],' \
  '  "cd_path": "",' \
  '  "screen": "win/800/600",' \
  '  "machine_target": "newworld",' \
  '  "storage_topology": "native-separate-v1",' \
  '  "newworld_boot_role": "installed",' \
  '  "ati_graphics": true,' \
  '  "r100_graphics": false,' \
  '  "graphics_policy_version": 1,' \
  '  "native_nvram_device": "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"' \
  '}]' > "$library/vms.json"
printf '%s\n' \
  'machine newworld' \
  'ramsize 268435456' \
  'screen win/800/600' \
  'nosound false' \
  'noclipboard false' \
  'vncserver true' \
  'mousegrabscale 150' \
  'hardcursor true' \
  'dynamic_resize false' \
  'video_mode_list full' \
  'fastappletalk true' \
  'ether slirp' > "$library/confirm-mac.sheepvm/prefs"

export NS_SILICONSHEEP_UI_TEST_BINARY="$binary"
export NS_SILICONSHEEP_UI_TEST_LIBRARY="$library"
# wdio.conf requires an ISO path for the phases that install. Pointing it at the isolated library
# proves the variable is unused here without inventing media.
export NS_SILICONSHEEP_UI_TEST_ISO="$library"
export NS_SILICONSHEEP_UI_TEST_PHASE=confirms

echo "=== SheepStation confirmations ==="
set +e
(cd "$app_root" && "$host_lease" gui --purpose "SheepStation webview confirms" -- \
  env PYTHONPATH="$e2e_root${PYTHONPATH:+:$PYTHONPATH}" "$ports_python" -m sse2e.ports -- \
  pnpm exec wdio run test/webview/wdio.conf.ts)
status=$?
set -e

if [ -e "$engine.invoked" ]; then
  cat "$engine.invoked" >&2
  status=1
else
  echo "nonbooting engine: never executed (confirmation UI only)"
fi

echo
echo "run artifacts: $run_root"
exit "$status"
