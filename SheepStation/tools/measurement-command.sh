#!/usr/bin/env bash
# Cooperative admission only: a later lease cannot stop an admitted compiler or
# a dev server's subsequent rebuilds. Do not export a bypass to nested commands;
# it would also let unrelated builds inherit permission during a scored lease.
set -euo pipefail
app_root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
if [[ $# -eq 0 ]]; then
  echo "usage: measurement-command.sh <command> [arguments...]" >&2
  exit 2
fi
bash "$app_root/../SheepShaver/tools/ns-measurement-lease.sh" wait \
  --who "SheepStation $*" --quiet
exec "$@"
