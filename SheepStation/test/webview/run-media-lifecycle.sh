#!/usr/bin/env bash
# Run live packaged 9.2.2 WebDriver media coexistence and lifecycle verification (Journeys B1, B2, B3).
# Requires the opt-in ui-test build (`pnpm build:ui-test:app`) plus a built SheepShaver emulator binary
# and local 9.2.2 assets (`macos922-import-source.dsk` + `iso-922`).
set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
app_root="$(cd "$here/../.." && pwd)"
repo_root="$(cd "$app_root/.." && pwd)"
e2e_root="$repo_root/SheepShaver/e2e"
host_lease="$repo_root/SheepShaver/tools/core/ns-host-lease"
sheep_cli="$repo_root/SheepShaver/tools/sheep"
native_hfsplus="$repo_root/SheepShaver/tools/native-hfsplus.py"

ports_python="$e2e_root/.venv/bin/python"
[ -x "$ports_python" ] || ports_python="python3"

binary="${NS_SILICONSHEEP_UI_TEST_BINARY:-$app_root/src-tauri/target/release/bundle/macos/SheepStation.app/Contents/MacOS/SheepStation}"
emulator="${NS_SLOT_BINARY:-$repo_root/SheepShaver/src/Unix/SheepShaver}"
source_disk="${NS_E2E_NEWWORLD_IMPORT:-/Users/Shared/macemu/macos922-import-source.dsk}"
iso=""
artifacts_out=""

while [ $# -gt 0 ]; do
  case "$1" in
    --binary) binary="$2"; shift 2 ;;
    --emulator) emulator="$2"; shift 2 ;;
    --source) source_disk="$2"; shift 2 ;;
    --iso) iso="$2"; shift 2 ;;
    --artifacts) artifacts_out="$2"; shift 2 ;;
    *) echo "unknown argument: $1" >&2; exit 2 ;;
  esac
done

binary="$(realpath "$binary")"
emulator="$(realpath "$emulator")"
source_disk="$(realpath "$source_disk")"
if [ -z "$iso" ]; then
  iso="$("$sheep_cli" resolve iso-922)"
fi
iso="$(realpath "$iso")"

[ -x "$binary" ] || { echo "ui-test binary not found: $binary" >&2; exit 1; }
[ -x "$host_lease" ] || { echo "ns-host-lease not found: $host_lease" >&2; exit 1; }
[ -x "$emulator" ] || { echo "emulator binary not found: $emulator" >&2; exit 1; }
[ -f "$source_disk" ] || { echo "9.2.2 import source disk not found: $source_disk" >&2; exit 1; }
[ -f "$iso" ] || { echo "iso-922 not found: $iso" >&2; exit 1; }

work="$(mktemp -d "${TMPDIR:-/tmp}/siliconsheep-media-lifecycle.XXXXXX")"
artifacts="$work/artifacts"
library="$work/VMs"
sources="$work/sources"
host_files="$work/host-files"
mkdir -p "$artifacts" "$sources" "$host_files"

cleanup() {
  local rc=$?
  # Never abandon an emulator on exit and never leave large `.dsk`/`.img` copies in dumps.
  if [ -n "${artifacts_out:-}" ]; then
    mkdir -p "$artifacts_out"
    cp -R "$artifacts/." "$artifacts_out/" 2>/dev/null || true
    if [ -d "$library" ]; then
      find "$library" -name '*.log' -exec sh -c 'mkdir -p "$1/logs"; cp "$2" "$1/logs/$(basename "$2")"' _ "$artifacts_out" {} \;
      if [ "$rc" -ne 0 ]; then
        cp "$library/vms.json" "$artifacts_out/failure-vms.json" 2>/dev/null || true
        {
          find "$library" -maxdepth 5 -ls || true
          find "$library" -name 'mount.json' -exec sh -c 'echo "=== $1 ==="; cat "$1"; echo' _ {} \; || true
          for dsk in "$library"/*/volumes/*.dsk; do
            [ -f "$dsk" ] || continue
            echo "=== verify $dsk ==="
            python3 "$native_hfsplus" verify --image "$dsk" 2>&1 || echo "VERIFY FAILED rc=$?"
          done
        } > "$artifacts_out/failure-tree.txt" 2>&1 || true
      fi
    fi
  fi
  rm -rf "$work"
  exit "$rc"
}
trap cleanup EXIT

python3 "$native_hfsplus" create --image "$sources/local-session.dsk" --size $((64 * 1024 * 1024)) --name "SessionDisk"
python3 "$native_hfsplus" create --image "$sources/local-persistent.dsk" --size $((64 * 1024 * 1024)) --name "PersistDisk"
printf 'media-1009 session 1 persistence marker\n' > "$host_files/session1-marker.txt"

# Qualify one isolated installed 9.2.2 Mac using read-only existing e2e setup helpers (Software Update off clone).
PYTHONPATH="$e2e_root" "$ports_python" - "$work" "$library" "$source_disk" "$binary" "$emulator" <<'PY'
import os
import sys
from pathlib import Path
import run_siliconsheep_import as imported
import run_siliconsheep_exchange_disk as exchange
import run_siliconsheep_install as installer
import run_webview_variation as variation
from sse2e import siliconsheep

work = Path(sys.argv[1])
library = Path(sys.argv[2])
source = Path(sys.argv[3])
binary = Path(sys.argv[4])
emulator = Path(sys.argv[5])

import_source, _su_edit = variation.su_import_source(source, work, "off")
adapter = siliconsheep.PackagedAcceptance(binary, library, emulator=emulator)
adapter.console_owner_pid = os.getpid()
try:
    req = work / "create.json"
    imported.create_request(req, import_source)
    created = adapter.create(req)["profile"]
    vm_id = str(created["id"])
    adapter.set_sheepssl(vm_id, "off")
    vm_home = library / vm_id
    ui = work / "qual-ui"
    ui.mkdir()
    try:
        exchange.qualify_imported_vm(
            adapter, vm_id, vm_home, ui, declared_vnc_port=None,
            boot_log_timeout=480.0,
            focus_desktop=False,
        )
    finally:
        installer.cleanup_active_launches()
finally:
    if import_source != source:
        import_source.unlink(missing_ok=True)
PY

binary_sha="$(shasum -a 256 "$binary" | awk '{print $1}')"
emulator_sha="$(shasum -a 256 "$emulator" | awk '{print $1}')"
binary_uuid="$(otool -l "$binary" | awk '/cmd LC_UUID/{found=1} found && /uuid/{print $2; exit}')"
emulator_uuid="$(otool -l "$emulator" | awk '/cmd LC_UUID/{found=1} found && /uuid/{print $2; exit}')"

export NS_SILICONSHEEP_UI_TEST_BINARY="$binary"
export NS_SILICONSHEEP_UI_TEST_LIBRARY="$library"
export NS_SILICONSHEEP_UI_TEST_ISO="$iso"
export NS_SILICONSHEEP_UI_TEST_PHASE="media-lifecycle"
export NS_SLOT_BINARY="$emulator"
export NS_PHASE_ARTIFACT_ROOT="$artifacts"
export NS_MEDIA_SESSION_DISK="$sources/local-session.dsk"
export NS_MEDIA_PERSIST_DISK="$sources/local-persistent.dsk"
export NS_MEDIA_MARKER_FILE="$host_files/session1-marker.txt"

(cd "$app_root" && "$host_lease" gui --purpose "SheepStation webview media-lifecycle" -- \
  env PYTHONPATH="$e2e_root" "$ports_python" -m sse2e.ports -- \
  pnpm exec wdio run test/webview/wdio.conf.ts)

python3 - "$artifacts/media-lifecycle.json" "$binary" "$binary_sha" "$binary_uuid" "$emulator" "$emulator_sha" "$emulator_uuid" <<'PY'
import json, sys
from pathlib import Path
p = Path(sys.argv[1])
data = json.loads(p.read_text())
data["app_binary"] = {"path": sys.argv[2], "sha256": sys.argv[3], "lc_uuid": sys.argv[4]}
data["emulator_binary"] = {"path": sys.argv[5], "sha256": sys.argv[6], "lc_uuid": sys.argv[7]}
p.write_text(json.dumps(data, indent=2) + "\n")
PY

echo "PASS media-lifecycle receipts archived at: ${artifacts_out:-$artifacts}"
