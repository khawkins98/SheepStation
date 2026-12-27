#!/usr/bin/env bash
set -euo pipefail

script_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
app_root=$(CDPATH= cd -- "$script_dir/../.." && pwd)
schema_dir="$app_root/src-tauri/gen/schemas"
schema_names=(acl-manifests.json capabilities.json desktop-schema.json macOS-schema.json)

for schema_name in "${schema_names[@]}"; do
  if [[ ! -f "$schema_dir/$schema_name" ]]; then
    echo "Missing tracked Tauri schema: $schema_dir/$schema_name" >&2
    exit 2
  fi
done

backup_dir=$(mktemp -d "${TMPDIR:-/tmp}/siliconsheep-ui-schema.XXXXXX")
for schema_name in "${schema_names[@]}"; do
  cp "$schema_dir/$schema_name" "$backup_dir/$schema_name"
done

restore_schemas() {
  status=$?
  trap - EXIT INT TERM
  for schema_name in "${schema_names[@]}"; do
    cp "$backup_dir/$schema_name" "$schema_dir/$schema_name"
  done
  rm -rf "$backup_dir"
  exit "$status"
}
trap restore_schemas EXIT INT TERM

# Enabling the test-only WDIO plugin makes tauri-build rewrite the tracked production
# schemas. Preserve the caller's exact bytes so the pre-commit smoke neither leaves
# test capabilities behind nor erases an unrelated edit when the build fails.
cd "$app_root"
VITE_SILICONSHEEP_UI_TEST=1 "$app_root/tools/with-sccache.sh" pnpm exec tauri build \
  --config src-tauri/tauri.ui-test.conf.json \
  --features ui-test \
  "$@"
