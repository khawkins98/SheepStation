#!/usr/bin/env bash
# Exercise CD setup cancellation and synthetic installed-package UI in the packaged WKWebView.
# No guest installer is run; receipt/removal coverage uses the offline synthetic backend.
#
# Kept outside run-all.sh's assets-free phases (same contract as smoke) because building the
# Upgrade Disc requires the pinned SheepBatchImage.bin binary from SheepStation-Apps.
# Uses a synthetic unmounted HFS+ disk image (zero hdiutil attach, zero proprietary ROMs/media).
set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
app_root="$(cd "$here/../.." && pwd)"
repo_root="$(cd "$app_root/.." && pwd)"
e2e_root="$repo_root/SheepShaver/e2e"
host_lease="$repo_root/SheepShaver/tools/core/ns-host-lease"
dumps_root_sh="$repo_root/SheepShaver/tools/core/ns-dumps-root.sh"
ports_python="$e2e_root/.venv/bin/python"
[ -x "$ports_python" ] || ports_python="python3"
binary="${NS_SILICONSHEEP_UI_TEST_BINARY:-$app_root/src-tauri/target/release/bundle/macos/SheepStation.app/Contents/MacOS/SheepStation}"
sheepbatchimage_bin="${NS_SHEEPBATCHIMAGE_BIN:-}"

while [ $# -gt 0 ]; do
  case "$1" in
    --binary) binary="$2"; shift 2 ;;
    --sheepbatchimage-bin) sheepbatchimage_bin="$2"; shift 2 ;;
    *) echo "unknown argument: $1" >&2; exit 2 ;;
  esac
done

[ -x "$binary" ] || { echo "ui-test binary not found at: $binary" >&2; exit 1; }
[ -x "$host_lease" ] || { echo "ns-host-lease not found at: $host_lease" >&2; exit 1; }
[ -f "$dumps_root_sh" ] || { echo "ns-dumps-root.sh not found at: $dumps_root_sh" >&2; exit 1; }

binary="$(realpath "$binary")"

if [ -z "${NS_UPGRADE_SCREENSHOT_DIR:-}" ]; then
  dumps_root="$(bash "$dumps_root_sh")"
  export NS_UPGRADE_SCREENSHOT_DIR="$dumps_root/rc5-os93-beta1-20261230/installer-ui-screenshots"
fi
mkdir -p "$NS_UPGRADE_SCREENSHOT_DIR"

work="$(mktemp -d "${TMPDIR:-/tmp}/siliconsheep-upgrade-disc.XXXXXX")"
library="$work/VMs"
upgrade_bundle="$work/sheepstation-disc"
mkdir -p "$library/upgrade-mac.sheepvm" "$upgrade_bundle"

cleanup() {
  local rc=$?
  rm -rf "$work"
  exit "$rc"
}
trap cleanup EXIT

sys_disk="$library/upgrade-mac.sheepvm/system.dsk"
(cd "$app_root" && cargo run --manifest-path "$app_root/src-tauri/Cargo.toml" \
  -p sheepstation-core --example sheeppkg_v2_trial --features test-support -- \
  write-synthetic-hfsplus "$sys_disk" 2048)

disc_args=(--release-bundle --with-os93 --bundle-dir "$upgrade_bundle" --artifact-dir "$repo_root/SheepShaver/build/guest-tools/launcher")
if [ -n "$sheepbatchimage_bin" ]; then
  disc_args+=(--sheepbatchimage-bin "$sheepbatchimage_bin")
fi
python3 "$repo_root/SheepShaver/tools/core/make-guest-tools-disc.py" "${disc_args[@]}"

python3 - "$library" "$sys_disk" <<'PY'
import json
import sys
from pathlib import Path

library = Path(sys.argv[1])
sys_disk = sys.argv[2]
profile = [{
    "id": "upgrade-mac.sheepvm",
    "name": "Beta 1 Test Mac",
    "rom_path": "",
    "ram_mb": 256,
    "disk_paths": [sys_disk],
    "system_disk": sys_disk,
    "cd_path": "",
    "screen": "win/800/600",
    "machine_target": "newworld",
    "storage_topology": "native-separate-v1",
    "newworld_boot_role": "installed",
    "os_target": "macos922",
    "os_version": "Mac OS 9.2.2",
    "machine_capability": "enhanced",
    "ati_graphics": True,
    "r100_graphics": False,
    "graphics_policy_version": 1,
}]
(library / "vms.json").write_text(json.dumps(profile, indent=2) + "\n", encoding="utf-8")
PY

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
  'ether slirp' > "$library/upgrade-mac.sheepvm/prefs"

export NS_SILICONSHEEP_UI_TEST_BINARY="$binary"
export NS_SILICONSHEEP_UI_TEST_LIBRARY="$library"
export NS_SILICONSHEEP_UI_TEST_ISO="$library"
export NS_SILICONSHEEP_UI_TEST_PHASE="upgrade-disc"
export NS_UPGRADE_DISC_BUNDLE="$upgrade_bundle"
export NS_GUEST_TOOLS_BUNDLE="$upgrade_bundle"

echo "=== SheepStation OS 9.3 setup and installed packages ==="
(cd "$app_root" && "$host_lease" gui --purpose "SheepStation webview upgrade-disc" -- \
  env PYTHONPATH="$e2e_root${PYTHONPATH:+:$PYTHONPATH}" "$ports_python" -m sse2e.ports -- \
  pnpm exec wdio run test/webview/wdio.conf.ts)

echo "upgrade-disc screenshots saved under: $NS_UPGRADE_SCREENSHOT_DIR"
