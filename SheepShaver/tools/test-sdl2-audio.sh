#!/usr/bin/env bash
# #1041: build the secondary SDL2 backend from a clean object tree, boot the
# newworld-audio profile with SDL_AUDIODRIVER=disk, launch a real
# audio-producing guest workload (pinball-smoke), and retain one complete
# play -> host-injected mute -> unmute -> completion -> authentic-shutdown
# PCM/receipt bundle. Then repeats the identical journey against a default
# (SDL3) build as a POSITIVE CONTROL ONLY -- it cannot satisfy any SDL2
# acceptance criterion; see run_newworld_audio.py's --backend check, which
# refuses to let an SDL3 receipt masquerade as SDL2 evidence.
#
# Modeled on tools/test-sdl2-finder-presentation.sh's structure (dirty-tree
# refusal, clean rebuild, binary sha receipt, exec into python) -- extended to
# build+run two binaries instead of one, since a real positive control needs
# an actual second build, not a relabeled result.
set -euo pipefail

TOOLS_DIR=$(cd "$(dirname "$0")" && pwd)
SHEEPSHAVER_DIR=$(cd "$TOOLS_DIR/.." && pwd)
REPO_DIR=$(cd "$SHEEPSHAVER_DIR/.." && pwd)
UNIX_DIR="$SHEEPSHAVER_DIR/src/Unix"
PYTHON="$SHEEPSHAVER_DIR/e2e/.venv/bin/python"
STAMP=$(date +%Y%m%d-%H%M%S)
ARTIFACT_DIR=${NS_SDL2_AUDIO_ARTIFACT_DIR:-"$SHEEPSHAVER_DIR/e2e/artifacts/sdl2-audio-$STAMP"}
MUTE_HOLD_SECONDS=${NS_SDL2_AUDIO_MUTE_HOLD_SECONDS:-5}
BOOT_TIMEOUT=${NS_SDL2_AUDIO_BOOT_TIMEOUT:-120}

if [[ ! -x "$PYTHON" ]]; then
    echo "UNMEASURED: e2e environment absent; run 'make -C SheepShaver e2e-setup'" >&2
    exit 4
fi

# A commit ID cannot bind a receipt to its sources when tracked edits are
# present. Reject before the build so the reusable gate never labels a dirty
# checkout as exact-tip evidence; ignored runtime artifacts remain harmless.
if ! git -C "$REPO_DIR" diff --quiet || ! git -C "$REPO_DIR" diff --cached --quiet; then
    echo "UNMEASURED: tracked source tree is dirty; commit or restore changes before qualification" >&2
    exit 4
fi

mkdir -p "$ARTIFACT_DIR"
BUILD_LOG="$ARTIFACT_DIR/build.log"
BUILD_RECEIPT="$ARTIFACT_DIR/build-receipt.txt"

{
    echo "schema_version=1"
    echo "git_head=$(git -C "$REPO_DIR" rev-parse HEAD)"
    echo "tracked_worktree=clean"
    echo "artifact_dir=$ARTIFACT_DIR"
} > "$BUILD_RECEIPT"

build_one() {
    local label="$1"; shift
    local configure_args=("$@")
    (
        cd "$UNIX_DIR"
        rm -rf obj
        NO_CONFIGURE=1 ./autogen.sh
        ./configure "${configure_args[@]}" \
            CPPFLAGS=-I/opt/homebrew/include LDFLAGS=-L/opt/homebrew/lib
        make -C "$SHEEPSHAVER_DIR" clean
        make -C "$SHEEPSHAVER_DIR" build
    ) 2>&1 | tee -a "$BUILD_LOG" >&2
    # The build log goes to stderr, not stdout: callers capture this function's stdout as
    # the binary path (SDL2_BINARY=$(build_one ...)). With tee on stdout the whole autogen/
    # configure/make transcript became the "path", and both arms reported "binary not
    # found" as UNMEASURED (#2087).
    if [[ ! -x "$UNIX_DIR/SheepShaver" ]]; then
        echo "UNMEASURED: $label build did not produce $UNIX_DIR/SheepShaver" >&2
        exit 4
    fi
    local dest="$ARTIFACT_DIR/SheepShaver-$label"
    cp "$UNIX_DIR/SheepShaver" "$dest"
    {
        echo "${label}_binary=$dest"
        echo "${label}_binary_sha256=$(shasum -a 256 "$dest" | awk '{print $1}')"
        echo "${label}_linked_sdl=$(otool -L "$dest" | grep -i sdl | tr -d '\t' | tr '\n' ';')"
    } >> "$BUILD_RECEIPT"
    echo "$dest"
}

SDL2_BINARY=$(build_one sdl2 --with-sdl2 --enable-jit --without-gtk --without-x --without-esd --with-vdeplug)
SDL3_BINARY=$(build_one sdl3 --enable-jit --without-gtk --without-x --without-esd --with-vdeplug)

SDL2_RESULT_DIR="$ARTIFACT_DIR/sdl2"
SDL3_RESULT_DIR="$ARTIFACT_DIR/sdl3-control"

set +e
"$PYTHON" "$SHEEPSHAVER_DIR/e2e/run_newworld_audio.py" \
    --binary "$SDL2_BINARY" --backend sdl2 --artifact-dir "$SDL2_RESULT_DIR" \
    --mute-hold-seconds "$MUTE_HOLD_SECONDS" --boot-timeout "$BOOT_TIMEOUT"
SDL2_CODE=$?

"$PYTHON" "$SHEEPSHAVER_DIR/e2e/run_newworld_audio.py" \
    --binary "$SDL3_BINARY" --backend sdl3 --artifact-dir "$SDL3_RESULT_DIR" \
    --mute-hold-seconds "$MUTE_HOLD_SECONDS" --boot-timeout "$BOOT_TIMEOUT"
SDL3_CODE=$?
set -e

{
    echo "sdl2_exit=$SDL2_CODE"
    echo "sdl3_control_exit=$SDL3_CODE"
    echo "sdl2_result=$SDL2_RESULT_DIR/result.json"
    echo "sdl3_control_result=$SDL3_RESULT_DIR/result.json"
} >> "$BUILD_RECEIPT"

echo "build receipt: $BUILD_RECEIPT"
echo "SDL2 result:   $SDL2_RESULT_DIR/result.json (exit $SDL2_CODE)"
echo "SDL3 control:  $SDL3_RESULT_DIR/result.json (exit $SDL3_CODE)"

exit "$SDL2_CODE"
