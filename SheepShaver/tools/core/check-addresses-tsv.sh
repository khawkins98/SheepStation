#!/usr/bin/env bash
# Make-facing entry point for the repository-root semantic address checker.
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
[[ -d "$here/sheeplib" ]] || here="$(cd "$here/.." && pwd)"
repo="$(cd "$here/../.." && pwd)"
exec python3 "$repo/tools/check_addresses_tsv.py" "$@"
