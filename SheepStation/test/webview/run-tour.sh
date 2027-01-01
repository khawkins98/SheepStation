#!/usr/bin/env bash
# Capture the SheepStation surface tour against an isolated VM library.
#
# The tour never touches the user's real library. A caller may seed a private
# clone for visual review, while the smoke gate uses tiny generated fixtures:
#
#   ./run-tour.sh                         # empty first-run library
#   ./run-tour.sh --fixture-state populated
#   ./run-tour.sh --fixture-state unreadable
#   ./run-tour.sh --all-states            # assets-free smoke coverage
#   ./run-tour.sh --seed-from <lib>       # visual review of a cloned library
#   NS_TOUR_INSTALLER=/path/to/922.iso ./run-tour.sh  # supported path through review, no creation
#
# Requires the opt-in ui-test build: pnpm build:ui-test
set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
app_root="$(cd "$here/../.." && pwd)"
repo_root="$(cd "$app_root/.." && pwd)"
e2e_root="$repo_root/SheepShaver/e2e"
host_lease="$repo_root/SheepShaver/tools/core/ns-host-lease"
ports_python="$e2e_root/.venv/bin/python"
[ -x "$ports_python" ] || ports_python="python3"
# An alternate packaged binary lets this isolated tour leave a maintainer’s
# already-running app and its resources alone. Explicit --binary still wins.
binary="${NS_SILICONSHEEP_UI_TEST_BINARY:-$app_root/src-tauri/target/release/bundle/macos/SheepStation.app/Contents/MacOS/SheepStation}"

seed_from=""
fixture_state="empty"
all_states=0
lifecycle_wait_only=0
while [ $# -gt 0 ]; do
  case "$1" in
    --seed-from) seed_from="$2"; fixture_state="seeded"; shift 2 ;;
    --fixture-state) fixture_state="$2"; shift 2 ;;
    --all-states) all_states=1; shift ;;
    --binary) binary="$2"; shift 2 ;;
    --lifecycle-wait-only) lifecycle_wait_only=1; shift ;;
    *) echo "unknown argument: $1" >&2; exit 2 ;;
  esac
done

if [ "$all_states" -eq 1 ] && [ -n "$seed_from" ]; then
  echo "--all-states and --seed-from are mutually exclusive" >&2
  exit 2
fi
case "$fixture_state" in
  empty|populated|unreadable|seeded) ;;
  *) echo "unknown fixture state: $fixture_state" >&2; exit 2 ;;
esac

if [ ! -x "$binary" ]; then
  echo "ui-test binary not found at: $binary" >&2
  echo "Build it first:  cd $app_root && pnpm build:ui-test" >&2
  exit 1
fi

# WDIO resolves its application path before launch. Keep the lifecycle owner in that same
# absolute spelling so a relative --binary cannot become invisible to the postcondition.
binary="$(realpath "$binary")"

prepare_fixture() {
  local state="$1"
  local library="$2"
  mkdir -p "$library"

  case "$state" in
    empty)
      ;;
    unreadable)
      # A truncated manifest must render the recovery surface, never the new-library invitation.
      # Keeping this malformed on purpose prevents a later "helpful" fixture parser from turning
      # the safety regression back into an empty-library pass.
      printf '[{"id":"damaged-library"' > "$library/vms.json"
      ;;
    populated)
      # The Console and Mac Settings windows need a profile, not a bootable guest. This fixture
      # deliberately owns no ROM, disk, or ISO: adding one would make an assets-free UI assertion
      # depend on proprietary media even though no emulator process is started.
      # The synthetic media_rom binding exercises v02.28 settings with empty paths and digests.
      mkdir -p "$library/tour-mac.sheepvm" "$library/backup.sheepvm" "$library/asleep.sheepvm"
      printf '%s\n' \
        '[{' \
        '  "id": "tour-mac.sheepvm",' \
        '  "name": "Tour Mac",' \
        '  "rom_path": "",' \
        '  "ram_mb": 256,' \
        '  "disk_paths": [],' \
        '  "cd_path": "",' \
        '  "screen": "win/800/600",' \
        '  "machine_target": "newworld",' \
        '  "media_rom": {' \
        '    "family": "v02.28", "asset": "synthetic-tour-rom",' \
        '    "path": "", "sha256": "", "md5": "", "source_path": "",' \
        '    "source_size": 0, "source_mtime_ns": 0, "filesystem": "", "catalog_path": ""' \
        '  },' \
        '  "ati_graphics": true,' \
        '  "r100_graphics": false,' \
        '  "graphics_policy_version": 1' \
        '}, {' \
        '  "id": "backup.sheepvm", "name": "Backup Mac",' \
        '  "rom_path": "", "disk_paths": [], "cd_path": "", "ram_mb": 256,' \
        '  "screen": "win/800/600", "machine_target": "newworld",' \
        '  "ati_graphics": true, "r100_graphics": false, "graphics_policy_version": 1' \
        '}, {' \
        '  "id": "asleep.sheepvm", "name": "Asleep Mac",' \
        '  "rom_path": "", "disk_paths": [], "cd_path": "", "ram_mb": 256,' \
        '  "screen": "win/800/600", "machine_target": "newworld",' \
        '  "ati_graphics": true, "r100_graphics": false, "graphics_policy_version": 1' \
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
        'ignoresegv true' \
        'jit68k true' \
        'seriala /dev/synthetic-tour-serial' \
        'dynamic_resize false' \
        'video_mode_list full' \
        'fastappletalk true' \
        'ether slirp' > "$library/tour-mac.sheepvm/prefs"
      cp "$library/tour-mac.sheepvm/prefs" "$library/backup.sheepvm/prefs"
      cp "$library/tour-mac.sheepvm/prefs" "$library/asleep.sheepvm/prefs"
      # Only the manifest and its label: enough to be listed as suspended, nothing to resume.
      python3 - "$library/asleep.sheepvm/snapshots" <<'PY'
import json
import sys
from pathlib import Path

root = Path(sys.argv[1])
bundle = root / "snap-tour-suspended"
bundle.mkdir(parents=True)
digest = "0" * 64
region = {"filename": "synthetic", "size_bytes": 0, "payload_bytes": 0, "sha256": digest}
(bundle / "manifest.json").write_text(json.dumps({
    "format_version": 1, "snapshot_uuid": "synthetic-tour", "created_unix_ms": 1798675200000,
    "build_id": "synthetic-tour", "profile": "newworld-native-product-v0228",
    "rom_digest_sha256": digest, "rom_version": "v02.28", "machine_form_factor": "PowerMac3,1",
    "ram_size_bytes": 268435456, "ram_page_size": 16384, "ram_offset": 0,
    "ram_layout": {"ram": region, "emu_lowmem": region, "nvram": region, "state": region,
                   "vram": {"filename": "synthetic", "size_bytes": 0, "sha256": digest,
                            "width": 800, "height": 600, "depth": 32, "bytes_per_row": 3200}},
    "disks": [], "clock_policy": {"mode": "synthetic", "ticks_16a": 0, "mac_time_20c": 0, "tb_raw": 0},
    "network": {"mac_address": "", "mode": "none"}, "snapshot_digest": digest,
}) + "\n", encoding="utf-8")
(root / ".labels.json").write_text(json.dumps({bundle.name: "Suspended"}) + "\n", encoding="utf-8")
PY
      ;;
    seeded)
      if [ ! -d "$seed_from" ]; then
        echo "seed library not found: $seed_from" >&2
        return 2
      fi
      # -c asks for APFS clones. The source is only ever read.
      cp -c -R "$seed_from"/* "$library"/ 2>/dev/null || cp -R "$seed_from"/* "$library"/
      echo "seeded from: $seed_from"
      ;;
  esac
}

wait_for_packaged_exit() {
  local deadline=$((SECONDS + 10))
  local pids=""
  while [ "$SECONDS" -lt "$deadline" ]; do
    # The kernel-backed `txt` entry is the canonical executable identity. Command lines and
    # macOS's truncated `comm` field are not. Exact awk equality keeps metacharacters literal and
    # cannot charge an unrelated lookalike process to this run.
    pids="$(lsof -d txt -Fn 2>/dev/null | awk -v executable="$binary" '
      /^p[0-9]+$/ { pid=substr($0, 2); next }
      /^n/ && substr($0, 2) == executable { print pid }
    ')"
    [ -z "$pids" ] && return 0
    sleep 0.1
  done
  echo "packaged app/embedded driver was not reaped after the spec: ${pids//$'\n'/, }" >&2
  return 1
}

if [ "$lifecycle_wait_only" -eq 1 ]; then
  wait_for_packaged_exit
  exit $?
fi

if [ ! -x "$host_lease" ]; then
  echo "ns-host-lease not found at: $host_lease" >&2
  exit 1
fi

run_root="$(mktemp -d "${TMPDIR:-/tmp}/siliconsheep-tour.XXXXXX")"

# APFS-clone the packaged .app bundle into $run_root so lsof -d txt isolates
# this run's process and same-worktree `build-ui-test.sh` codesign cannot
# SIGKILL an active tour.
if [[ "$binary" == *.app/Contents/MacOS/* ]]; then
  app_bundle="${binary%/Contents/MacOS/*}"
  bundle_rel="${binary#"$app_bundle/"}"
  if [[ "$app_bundle" == *.app && -d "$app_bundle" ]]; then
    cloned_bundle="$run_root/$(basename "$app_bundle")"
    cp -c -R "$app_bundle" "$cloned_bundle" 2>/dev/null || cp -R "$app_bundle" "$cloned_bundle"
    binary="$(realpath "$cloned_bundle/$bundle_rel")"
  fi
fi

# Engine discovery must not silently skip the assistant on a fresh checkout. This
# executable is discovery-only; its positive execution trap proves the tour boots no guest.
engine="$run_root/nonbooting-engine"
cat > "$engine" <<'EOF'
#!/bin/sh
# NewSheep-Engine-Marker/1
printf '%s\n' 'ERROR: surface tour attempted to execute its nonbooting engine' > "$0.invoked"
exit 99
EOF
chmod +x "$engine"
export NS_SLOT_BINARY="$engine"

run_state() {
  local state="$1"
  local state_root="$run_root/$state"
  local library="$state_root/VMs"
  prepare_fixture "$state" "$library"

  # The tour does not install anything, but wdio.conf requires an ISO path for phases that do.
  # Pointing it at the isolated library proves the variable is unused without inventing media.
  local refusal_file="$state_root/host-refusal.json"
  rm -f "$refusal_file"
  local refusal_nonce
  refusal_nonce="$(python3 -c 'import uuid; print(uuid.uuid4().hex)')"
  export NS_SILICONSHEEP_UI_TEST_BINARY="$binary"
  export NS_SILICONSHEEP_UI_TEST_LIBRARY="$library"
  export NS_SILICONSHEEP_UI_TEST_ISO="$library"
  export NS_SILICONSHEEP_UI_TEST_PHASE=tour
  export NS_TOUR_LIBRARY_STATE="$state"
  export NS_GOLDEN_HOST_REFUSAL_FILE="$refusal_file"
  export NS_GOLDEN_HOST_REFUSAL_NONCE="$refusal_nonce"
  export NS_SHEEP_TOOLS_DIR="$repo_root/SheepShaver/tools"
  # Optional for a hand-run tour: a ROM lets it walk the later wizard pages. The assets-free
  # smoke deliberately leaves this empty and stops before any proprietary input is required.
  if [ "$state" = seeded ]; then
    export NS_TOUR_ROM="${NS_TOUR_ROM:-}"
  else
    # Generated smoke fixtures must remain assets-free even when the caller's shell happens to
    # carry a private ROM override from an earlier acceptance run.
    export NS_TOUR_ROM=""
  fi

  echo "=== SheepStation surface tour: $state ==="
  set +e
  (cd "$app_root" && "$host_lease" gui --purpose "SheepStation surface tour ($state)" -- \
    env PYTHONPATH="$e2e_root${PYTHONPATH:+:$PYTHONPATH}" "$ports_python" -m sse2e.ports -- \
    pnpm exec wdio run test/webview/wdio.conf.ts)
  local wdio_status=$?
  set -e
  # WDIO can return just before macOS reports the packaged process gone. Starting the next
  # fixture in that window reuses the embedded driver's fixed port and observes the wrong app.
  # Wait only for this exact worktree binary; never reap another contributor's SheepStation.
  local wait_status=0
  if ! wait_for_packaged_exit; then
    wait_status=1
    wdio_status=1
  fi
  echo
  echo "screenshots: $state_root/artifacts/tour"
  [ -f "$state_root/artifacts/tour/INDEX.md" ] && cat "$state_root/artifacts/tour/INDEX.md"
  if [ "$wdio_status" -ne 0 ] && [ "$wait_status" -eq 0 ] && [ -f "$refusal_file" ]; then
    local lock_detail=""
    if lock_detail="$(python3 - "$refusal_file" "$refusal_nonce" <<'PY'
import json, sys
from pathlib import Path
try:
    record = json.loads(Path(sys.argv[1]).read_text(encoding="utf-8"))
except (OSError, ValueError):
    raise SystemExit(1)
if (not isinstance(record, dict)
        or record.get("nonce") != sys.argv[2]
        or record.get("state") != "locked"):
    raise SystemExit(1)
print(str(record.get("detail") or "current-user console is locked"))
PY
    )"; then
      echo "TOUR-HOST-LOCKED: UNMEASURED ($lock_detail)"
      return 3
    fi
  fi
  # Reserve exit 3 strictly for a nonce-verified host desktop lock refusal above.
  [ "$wdio_status" -eq 3 ] && wdio_status=1
  return "$wdio_status"
}

status=0
host_locked=0
if [ "$all_states" -eq 1 ]; then
  for state in empty populated unreadable; do
    state_rc=0
    run_state "$state" || state_rc=$?
    if [ "$state_rc" -eq 3 ]; then
      host_locked=1
      [ "$status" -eq 0 ] && status=3
      break
    elif [ "$state_rc" -ne 0 ]; then
      status=1
    fi
  done
else
  run_state "$fixture_state" || status=$?
  [ "$status" -eq 3 ] && host_locked=1
fi

echo "tour artifacts: $run_root"

if [ -e "$engine.invoked" ]; then
  cat "$engine.invoked" >&2
  [ "$host_locked" -eq 1 ] && echo "TOUR-HOST-LOCKED: FAIL (nonbooting engine invoked)"
  exit 1
fi
echo "nonbooting engine: never executed (surface tour only)"
if [ "$status" -eq 3 ]; then
  echo "TOUR-HOST-LOCKED: UNMEASURED (host desktop locked during tour; unlock and rerun)"
elif [ "$status" -ne 0 ] && [ "$host_locked" -eq 1 ]; then
  echo "TOUR-HOST-LOCKED: FAIL (prior tour state failed)"
fi
exit "$status"
