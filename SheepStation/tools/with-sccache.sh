#!/usr/bin/env sh
# Optional sccache wrapper for Cargo builds and tests.
# Falls back transparently when sccache is not installed or RUSTC_WRAPPER is
# already explicitly configured (including empty string to opt out).
set -eu
if [ -z "${RUSTC_WRAPPER+x}" ] && command -v sccache >/dev/null 2>&1; then
    export RUSTC_WRAPPER=sccache
    export CARGO_INCREMENTAL="${CARGO_INCREMENTAL:-0}"
fi
exec "$@"
