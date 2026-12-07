#!/usr/bin/env bash
# Build the secondary SDL2 backend from a clean object tree, then retain one
# complete NewWorld Finder presentation/lifecycle receipt. This intentionally
# delegates the boot to run_newworld.py so slot, disk-clone, and telemetry
# ownership stay identical to the established SDL3 lifecycle gate.
set -euo pipefail

TOOLS_DIR=$(cd "$(dirname "$0")" && pwd)
SHEEPSHAVER_DIR=$(cd "$TOOLS_DIR/.." && pwd)
REPO_DIR=$(cd "$SHEEPSHAVER_DIR/.." && pwd)
UNIX_DIR="$SHEEPSHAVER_DIR/src/Unix"
PYTHON="$SHEEPSHAVER_DIR/e2e/.venv/bin/python"
STAMP=$(date +%Y%m%d-%H%M%S)
ARTIFACT_DIR=${NS_SDL2_FINDER_ARTIFACT_DIR:-"$SHEEPSHAVER_DIR/e2e/artifacts/sdl2-finder-$STAMP"}

# This is a wrapper-only output-location control, not an emulator setting.  Keep
# the value for --artifact-dir, then remove only this consumed key: otherwise
# run_newworld.py correctly rejects it as an ambient NS_* baseline override.
# Do not scrub other NS_* variables here; those must still reach the baseline
# validator and be refused when they would alter a qualified run.
unset NS_SDL2_FINDER_ARTIFACT_DIR

# The wrapper owns one build/lifecycle receipt directory.  A later argparse
# value would otherwise override the recorded --artifact-dir and split build
# evidence from the lifecycle evidence.  Python argparse accepts unambiguous
# long-option abbreviations, so reject the entire --art* namespace rather
# than maintaining an incomplete list of spellings.  All non-artifact runner
# options still forward below.
for arg in "$@"; do
    case "$arg" in
        --art*)
            echo "INCONCLUSIVE: use NS_SDL2_FINDER_ARTIFACT_DIR, not $arg" >&2
            exit 4
            ;;
    esac
done

if [[ ! -x "$PYTHON" ]]; then
    echo "INCONCLUSIVE: e2e environment absent; run 'make -C SheepShaver e2e-setup'" >&2
    exit 4
fi

# A commit ID cannot bind a receipt to its sources when tracked edits are
# present. Reject before the build so the reusable gate never labels a dirty
# checkout as exact-tip evidence; ignored runtime artifacts remain harmless.
if ! git -C "$REPO_DIR" diff --quiet || ! git -C "$REPO_DIR" diff --cached --quiet; then
    echo "INCONCLUSIVE: tracked source tree is dirty; commit or restore changes before qualification" >&2
    exit 4
fi

mkdir -p "$ARTIFACT_DIR"
BUILD_LOG="$ARTIFACT_DIR/build.log"
BUILD_RECEIPT="$ARTIFACT_DIR/build-receipt.txt"

{
    echo "schema_version=1"
    echo "git_head=$(git -C "$REPO_DIR" rev-parse HEAD)"
    echo "tracked_worktree=clean"
    echo "configure=--enable-sdl-video --enable-sdl-audio --enable-jit --with-sdl2 --without-gtk --without-x --without-esd --with-vdeplug CPPFLAGS=-I/opt/homebrew/include LDFLAGS=-L/opt/homebrew/lib"
    echo "artifact_dir=$ARTIFACT_DIR"
} > "$BUILD_RECEIPT"

(
    cd "$UNIX_DIR"
    NO_CONFIGURE=1 ./autogen.sh
    ./configure --enable-sdl-video --enable-sdl-audio --enable-jit --with-sdl2 \
        --without-gtk --without-x --without-esd --with-vdeplug \
        CPPFLAGS=-I/opt/homebrew/include LDFLAGS=-L/opt/homebrew/lib
    make -C "$SHEEPSHAVER_DIR" clean
    make -C "$SHEEPSHAVER_DIR" build-ss
) 2>&1 | tee "$BUILD_LOG"

BINARY="$UNIX_DIR/SheepShaver"
if [[ ! -x "$BINARY" ]]; then
    echo "INCONCLUSIVE: SDL2 build did not produce $BINARY" >&2
    exit 4
fi
{
    echo "binary=$BINARY"
    echo "binary_sha256=$(shasum -a 256 "$BINARY" | awk '{print $1}')"
    echo "binary_size=$(stat -f %z "$BINARY")"
    echo "binary_mtime=$(stat -f %m "$BINARY")"
} >> "$BUILD_RECEIPT"

exec "$PYTHON" "$SHEEPSHAVER_DIR/e2e/run_newworld.py" \
    --profile newworld-e2e \
    --binary "$BINARY" \
    --artifact-dir "$ARTIFACT_DIR" \
    --qualify-finder-presentation \
    --skip-mouse-capture-rpc \
    "$@"
