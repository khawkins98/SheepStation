#!/usr/bin/env bash
# check-build-fresh.sh — fail-loud staleness guard for the SheepShaver binary.
#
# WHY: a recurring foot-gun in this project (memory: stale_build_struct_offsets) is
# editing a source/header, NOT rebuilding, then reading the stale binary's wrong results
# as a *logic* bug — wasting whole debugging arcs. This makes "is the binary I'm about to
# boot built from the CURRENT sources?" a one-line check; run it before any gated boot.
#
# HOW: pure mtime comparison — is any source file (.cpp/.c/.h/.hpp) NEWER than the binary?
# This targets the exact failure mode (edited-but-not-rebuilt). It deliberately does NOT
# use `make -q`: that Makefile has always-rebuilt prerequisites, so query-mode gives false
# STALE on a freshly-built binary (verified 2026-06-20). mtime can't lie about "you edited
# this after the last link."
#
# SCOPE: only files that are COMPILED INTO the emulator count -- .c/.cpp/.h/.hpp
# under SheepShaver/src and shared/, plus the three ATA header inputs. Other tools,
# shell wrappers and docs are not scanned and cannot make the binary stale; a STALE
# verdict always names an emulator source, and says so on its first line.
#
# Usage:  SheepShaver/tools/check-build-fresh.sh            # checks src/Unix/SheepShaver
#         SheepShaver/tools/check-build-fresh.sh --fix      # rebuild if stale, then re-check
# Exit:   0 = FRESH   1 = STALE   2 = binary missing   3 = source tree unknown
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SRC_DIR="$SCRIPT_DIR/../src"
UNIX_DIR="$SRC_DIR/Unix"
# shared/ compiles straight into this binary -- obj/video_sdl3.o, obj/adb.o,
# obj/ether_unix.o and more come from there, not from SheepShaver/src. Scanning
# only src/ left the entire video, input and ADB layer invisible to this guard:
# an edit to shared/SDL/video_sdl3.cpp reported FRESH against a binary that did
# not contain it, which is the exact false result the guard exists to prevent.
SHARED_DIR="$SCRIPT_DIR/../../shared"
# NS_SLOT_BINARY (same variable ss-slot-boot.sh uses) lets a caller check a
# non-default binary; otherwise the standard path.
BIN="${NS_SLOT_BINARY:-$UNIX_DIR/SheepShaver}"
FIX=0; [[ "${1:-}" == "--fix" ]] && FIX=1

if [[ ! -x "$BIN" ]]; then
    echo "STALE: binary missing ($BIN) — run 'make -j8 SheepShaver' in src/Unix first."
    exit 2
fi

# A caller may launch a binary built in another worktree. Its generated
# config.h and source files belong to that binary's tree, not this tool's
# checkout; scanning here can reject a correct build or certify a stale one.
BIN_DIR="$(cd "$(dirname "$BIN")" && pwd -P)"
LOCAL_UNIX_DIR="$(cd "$UNIX_DIR" && pwd -P)"
if [[ "$BIN_DIR" != "$LOCAL_UNIX_DIR" ]]; then
    if [[ "$BIN_DIR" == */SheepShaver/src/Unix &&
          -f "$BIN_DIR/configure.ac" && -d "$BIN_DIR/../include" ]]; then
        UNIX_DIR="$BIN_DIR"
        SRC_DIR="$BIN_DIR/.."
        SHARED_DIR="$BIN_DIR/../../../shared"
    else
        echo "UNMEASURED: external binary has no recognizable SheepShaver source tree: $BIN"
        echo "  source freshness must be established from its own build receipt."
        exit 3
    fi
fi

# First source file (excluding build dirs) newer than the binary, if any.
#
# test_*/bench_* are EXCLUDED because they are standalone programs that are never
# linked into the emulator -- src/machine's unit suite and benchmarks build their
# own binaries. Counting them made the guard fire on the most ordinary sequence
# there is: run `make check-portable`, then boot. The suite rebuilds its own
# objects, their mtimes land after the emulator's, and every subsequent boot was
# refused for a "staleness" that could not affect the binary by construction.
#
# The guard is worth keeping strict -- booting a stale binary produces confident
# wrong results -- so this narrows it by what CANNOT be linked in, not by
# convenience. Everything else under src/ still counts, including src/machine's
# real device sources, which ARE linked in.
SCAN_DIRS=("$SRC_DIR")
[[ -d "$SHARED_DIR" ]] && SCAN_DIRS+=("$SHARED_DIR")
# Standalone native gates use both test_*.cpp and *_test.cpp; neither is
# linked into SheepShaver, so they cannot make its binary stale.
NEWER=$(find "${SCAN_DIRS[@]}" \( -name obj -o -name '.deps' \) -prune -o \
        -type f \( -name '*.cpp' -o -name '*.c' -o -name '*.h' -o -name '*.hpp' \) \
        ! -name 'test_*' ! -name '*_test.cpp' ! -name 'bench_*' \
        -newer "$BIN" -print 2>/dev/null | head -1 || true)

# These Python files generate obj/ata_overlay_data.h for dev_ata.o.
for input in "$SRC_DIR"/../tools/{apm,ata_driver,gen_ata_overlay}.py; do
    if [[ -z "$NEWER" && "$input" -nt "$BIN" ]]; then NEWER="$input"; fi
done

if [[ -z "$NEWER" ]]; then
    echo "FRESH: $(basename "$BIN") is newer than all sources  (built $(date -r "$BIN" '+%Y-%m-%d %H:%M:%S'))"
    exit 0
fi

REL="${NEWER#"$SRC_DIR"/}"; REL="${REL#"$SHARED_DIR"/}"
# The triggering file goes on the FIRST line, and the line says which CLASS of
# file it is.
#
# Plain: `sheep boot` quotes only the FIRST line of this output, so the old
# heading ("... is OLDER than edited source(s), e.g.:") reached the reader with
# the filename stripped off. An agent who had just edited a Python harness file
# read the bare word "stale" as an accusation about that edit, and could not
# tell from the message that a .py edit is not even measured here. The refusal
# is correct and stays; only its legibility changes.
echo "STALE: $BIN is older than EMULATOR SOURCE $REL  ($(date -r "$NEWER" '+%H:%M:%S') vs binary $(date -r "$BIN" '+%H:%M:%S')) -- rebuild required"
echo "         (class: emulator source, compiled into the binary)"

# If harness/tooling files are ALSO newer, say so explicitly and say it is not
# the cause. Without this the reader has two recent edits and no way to tell
# which one the guard is talking about -- exactly the confusion reported.
HARNESS_NEWER=$(find "$SCRIPT_DIR" "$SCRIPT_DIR/../e2e" "$SCRIPT_DIR/../docs" \
        \( -name obj -o -name '.deps' -o -name '__pycache__' \) -prune -o \
        -type f \( -name '*.py' -o -name '*.sh' -o -name '*.md' \) \
        ! -name apm.py ! -name ata_driver.py ! -name gen_ata_overlay.py \
        -newer "$BIN" -print 2>/dev/null | head -1 || true)
if [[ -n "$HARNESS_NEWER" ]]; then
    echo "  note: harness/tooling files are also newer than the binary, e.g."
    echo "        ${HARNESS_NEWER#"$SCRIPT_DIR"/}"
    echo "        These are NOT compiled in and do NOT affect the binary. They are"
    echo "        not what made this STALE and rebuilding will not 'fix' them."
fi
if [[ $FIX -eq 1 ]]; then
    echo "  --fix: rebuilding (make -j8 SheepShaver) ..."
    make -C "$UNIX_DIR" -j8 SheepShaver >/dev/null
    echo "FRESH (rebuilt): $(date -r "$BIN" '+%Y-%m-%d %H:%M:%S')"
    exit 0
fi
echo "  -> run:  (cd $UNIX_DIR && make -j8 SheepShaver)   before trusting any boot result."
echo "  -> or:   $0 --fix"
exit 1
