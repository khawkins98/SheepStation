#!/usr/bin/env bash
# Drive the writable-volume dialogs against the real packaged WKWebView.
#
# WHY THIS RUNS IN THE REAL WEBVIEW AND NOWHERE ELSE. The bugs this gate exists to catch were
# three dialogs that could never open: `window.prompt` and `window.confirm` return their dismissed
# value immediately in this app, because wry's WKUIDelegate implements no JS-panel method and
# WebKit's contract for an unimplemented one is "do not show the panel". That is a property of the
# HOST, not of the code -- an in-process DOM emulator such as jsdom stubs those same functions the
# same way, so a jsdom suite would have been perfectly green against all three broken dialogs.
# Only the real WKWebView can tell "a dialog opened" from "a dialog silently did not".
#
# Assets-free by construction: the fixture owns a profile with no ROM, no disk image and no ISO,
# and no emulator process is ever started. Every backend call these dialogs make
# (create_work_disk, forget_writable_volume) is host-side file work that answers "offline" when
# no guest is running, which is exactly the state under test.
#
# Deliberately NOT wired into `pnpm test:unit` or `make e2e-test`. It needs the opt-in ui-test
# app build, and the fast gate staying fast is why people run it.
#
#   pnpm build:ui-test        # once, to produce the app this drives
#   ./run-dialogs.sh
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

run_root="$(mktemp -d "${TMPDIR:-/tmp}/siliconsheep-dialogs.XXXXXX")"
library="$run_root/VMs"
mkdir -p "$library/dialogs-mac.sheepvm"

# A Mac that is ALLOWED a Work Disk, which is the one thing the tour's fixture is not.
# writable_volumes_reason() refuses any profile that cannot keep anything between starts, so the
# storage topology and boot role below are load-bearing: without them "Create Work Disk..." is
# rendered disabled and the dialog under test is unreachable. Still no ROM, disk or ISO -- the
# predicate reads the profile's topology fields, not media on disk.
printf '%s\n' \
  '[{' \
  '  "id": "dialogs-mac.sheepvm",' \
  '  "name": "Dialogs Mac",' \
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
  '  "graphics_policy_version": 1' \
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
  'ether slirp' > "$library/dialogs-mac.sheepvm/prefs"

export NS_SILICONSHEEP_UI_TEST_BINARY="$binary"
export NS_SILICONSHEEP_UI_TEST_LIBRARY="$library"
# wdio.conf requires an ISO path for the phases that install. Pointing it at the isolated library
# proves the variable is unused here without inventing media.
export NS_SILICONSHEEP_UI_TEST_ISO="$library"
export NS_SILICONSHEEP_UI_TEST_PHASE=dialogs

echo "=== SheepStation writable-volume dialogs ==="
set +e
(cd "$app_root" && "$host_lease" gui --purpose "SheepStation webview dialogs" -- \
  env PYTHONPATH="$e2e_root${PYTHONPATH:+:$PYTHONPATH}" "$ports_python" -m sse2e.ports -- \
  pnpm exec wdio run test/webview/wdio.conf.ts)
status=$?
set -e

echo
echo "run artifacts: $run_root"
exit "$status"
