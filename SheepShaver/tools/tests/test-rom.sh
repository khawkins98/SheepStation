#!/usr/bin/env bash
# test-rom.sh -- run the headless ROM harness against a raw OldWorld ROM and print a verdict (#1893).
#
# WHY THIS EXISTS: `make test-rom` used to be a one-line recipe that
#   - hard-coded a Linux CI path for the ROM, so on macOS it never found one;
#   - piped the harness through `grep`, so a missing ROM printed NOTHING and a
#     harness that reported failures still exited 0 (grep's status, not the harness's);
#   - left $(ROM) unquoted, so the real 9500 ROM's filename (spaces and `&`) broke the shell;
#   - needed coreutils `timeout`, which macOS does not ship;
#   - happily ran a compressed NewWorld `<CHRP-BOOT>` ROM, which the harness cannot decode,
#     and reported the resulting garbage as JIT failures.
# In plain terms: a gate that could not run looked like a gate that had nothing to say.
#
# ROM RESOLUTION (first hit wins):
#   1. $1, or $ROM from the environment (`make test-rom ROM=/path`)   -> source=override
#   2. `tools/sheep resolve rom-copland-tnt` (assets.toml)            -> source=registry
#      rom-copland-tnt IS the raw 4 MiB Power Mac 7200/7500/8500/9500 TNT ROM (checksum
#      0x96cd923d); the harness wants exactly that kind of file. `rom-oldworld` is NOT used:
#      despite its name it is the Mac OS ROM 1.1 `<CHRP-BOOT>` container (see assets.toml).
#   3. $TEST_ROM_FALLBACK, a test seam only                              -> source=fallback
#   Nothing else. The old default was a Raspberry Pi CI host path (/workspace/tmp/...), which
#   exists on no supported machine (#3646 D14); with no ROM found the script now refuses with
#   source=unresolved and names the asset to stage.
#
# VERDICTS (one `[test-rom] VERDICT=...` line, always):
#   PASS        exit 0  harness exited 0 and printed its Score line
#   FAIL        exit 1  harness printed its Score line and exited nonzero (it reports failures)
#   REFUSED     exit 2  the input cannot be measured: ROM missing/unreadable/not a regular
#                       file, a compressed `<CHRP-BOOT>` container, not a 4 MiB raw image,
#                       or the harness binary is missing. Nothing was run.
#   UNMEASURED  exit 3  the harness ran but produced no Score line (crash, signal, watchdog),
#                       or it scored cleanly but reported its scan `STOPPED SHORT` of the ROM.
# REFUSED and UNMEASURED are not failures of the JIT and never passes.
#
# WHAT THE REFUSALS DO NOT ESTABLISH: accepting a file proves only "4 MiB, not a CHRP
# container". It does not prove the file is an OldWorld ROM rather than, say, a decoded
# NewWorld dump (NS_DUMP_ROM) of the same size; the harness's own scanner is the judge of
# what it can test in that case.
#
# TIMEOUT: a pure-bash watchdog (TEST_ROM_TIMEOUT seconds, default 120) polls our OWN child
# PID and sends it TERM, then KILL. No GNU `timeout`, and nothing is killed by name.
#
# Test seams (used by tools/test_test_rom.py; not needed for normal use):
#   TEST_ROM_HARNESS  harness binary (default: ../rom-harness/rom-harness)
#   TEST_ROM_SHEEP    resolver (default: ./sheep); TEST_ROM_FALLBACK  a fallback path (default: none)
set -u

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
[[ -d "$SCRIPT_DIR/sheeplib" ]] || SCRIPT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
HARNESS="${TEST_ROM_HARNESS:-$SCRIPT_DIR/../rom-harness/rom-harness}"
SHEEP="${TEST_ROM_SHEEP:-$SCRIPT_DIR/sheep}"
FALLBACK="${TEST_ROM_FALLBACK:-}"
ASSET_KEY="rom-copland-tnt"
TIMEOUT="${TEST_ROM_TIMEOUT:-120}"
# The raw ROM image size the emulator and harness address (ROM_SIZE, 0x400000). A raw
# OldWorld ROM is exactly this; anything else is a container, a truncation or a wrong file.
RAW_ROM_BYTES=4194304

verdict() {  # verdict KIND EXIT detail...
    local kind="$1" code="$2"; shift 2
    echo "[test-rom] VERDICT=$kind $*"
    exit "$code"
}

refuse() {  # refuse REASON detail...
    local reason="$1"; shift
    echo "[test-rom] REFUSED ($reason): $*" >&2
    verdict REFUSED 2 "reason=$reason rom=\"$ROM_PATH\" source=$SOURCE -- nothing was run; this is NOT a pass"
}

ROM_PATH="${1:-${ROM:-}}"
if [[ -n "$ROM_PATH" ]]; then
    SOURCE=override
elif ROM_PATH="$("$SHEEP" resolve "$ASSET_KEY" 2>/dev/null)" && [[ -n "$ROM_PATH" ]]; then
    SOURCE="registry:$ASSET_KEY"
elif [[ -n "$FALLBACK" ]]; then
    ROM_PATH="$FALLBACK"
    SOURCE=fallback
else
    ROM_PATH=""
    SOURCE=unresolved
fi

echo ""
echo "=== ROM Harness (whole ROM) ==="
echo "[test-rom] rom=\"$ROM_PATH\" source=$SOURCE"

if [[ -z "$ROM_PATH" || ! -e "$ROM_PATH" ]]; then
    hint="pass ROM=/path/to/raw-oldworld.rom, or stage the '$ASSET_KEY' asset declared in SheepShaver/tools/assets.toml (tools/sheep resolve $ASSET_KEY explains how; media guide: docs/INSTALLER-MEDIA.md)"
    refuse missing-rom "no such file. $hint"
fi
[[ -f "$ROM_PATH" ]] || refuse not-a-file "not a regular file"
[[ -r "$ROM_PATH" ]] || refuse unreadable-rom "file is not readable"

# Compressed NewWorld/CHRP ROMs start with the `<CHRP-BOOT>` boot-script tag; this is the
# same test decode_rom_image() uses (src/include/rom_decode.hpp). The harness has no
# decoder, so running one produces spurious failures rather than a measurement.
magic="$(LC_ALL=C head -c 11 "$ROM_PATH" 2>/dev/null | LC_ALL=C tr -d '\000')" || refuse unreadable-rom "cannot read header"
if [[ "$magic" == "<CHRP-BOOT>" ]]; then
    refuse compressed-chrp-rom "a compressed NewWorld <CHRP-BOOT> container; the harness has no decoder. Use a raw 4 MiB OldWorld ROM ($ASSET_KEY)"
fi
size="$(LC_ALL=C wc -c < "$ROM_PATH" | tr -d ' ')"
if [[ "$size" != "$RAW_ROM_BYTES" ]]; then
    refuse not-raw-rom "size $size bytes; a raw ROM image is exactly $RAW_ROM_BYTES bytes"
fi

[[ -x "$HARNESS" ]] || refuse missing-harness "harness binary $HARNESS not built (make build-rom-harness)"
[[ "$TIMEOUT" =~ ^[0-9]+$ ]] && (( TIMEOUT > 0 )) || refuse bad-timeout "TEST_ROM_TIMEOUT=$TIMEOUT is not a positive integer"

LOG="$(mktemp "${TMPDIR:-/tmp}/test-rom.XXXXXX")" || refuse no-tempfile "mktemp failed"
trap 'rm -f "$LOG"' EXIT

# SCOPE (#1948): --count=0 tests every block the scanner finds, and the scanner covers the
# whole ROM. Until #1948 this was --count=10000 (2,265 scored blocks on 96CD923D), which
# never reached the Mixed Mode `bclr` handoff rule or most of the ROM. On 96CD923D the
# whole-ROM scan scores 68,912 blocks and the harness reports ~0.12 s of test time.
"$HARNESS" "$ROM_PATH" --count=0 --min-insns=1 --max-insns=64 > "$LOG" 2>&1 &
child=$!

# Poll in 0.2 s steps: the harness takes well under 1 s on the TNT ROM, so a whole-second poll would
# double the wall time. `kill -0` on our own child PID only -- never by process name.
ticks=0; limit=$(( TIMEOUT * 5 )); timed_out=0
while kill -0 "$child" 2>/dev/null; do
    if (( ticks >= limit )); then
        timed_out=1
        kill -TERM "$child" 2>/dev/null
        for _ in 1 2 3 4 5 6 7 8 9 10; do kill -0 "$child" 2>/dev/null || break; sleep 0.5; done
        kill -KILL "$child" 2>/dev/null
        break
    fi
    sleep 0.2
    ticks=$(( ticks + 1 ))
done
wait "$child"; rc=$?

grep -E "Scanned ROM|Score:|Passed:|Failed:|Testable|JIT compile|SIGSEGV|Mixed Mode" "$LOG"
score="$(sed -n 's/^Score: \([0-9]*\/[0-9]*\)$/\1/p' "$LOG" | tail -n 1)"

if (( timed_out )); then
    tail -n 20 "$LOG" >&2
    verdict UNMEASURED 3 "reason=watchdog harness_exit=$rc timeout=${TIMEOUT}s rom=\"$ROM_PATH\" source=$SOURCE -- the harness did not finish; this is NOT a pass"
fi
if [[ -z "$score" ]]; then
    tail -n 20 "$LOG" >&2
    verdict UNMEASURED 3 "reason=no-score-line harness_exit=$rc rom=\"$ROM_PATH\" source=$SOURCE -- the harness did not report a result; this is NOT a pass"
fi
# A clean score over part of the ROM is not a whole-ROM pass (#1948). The harness prints
# `STOPPED SHORT` when its scan ended before the ROM did (before #1948 a fixed block cap
# ended it at ROM+0x36fe08 with nothing printed). This only withholds PASS: observed
# failures still report FAIL below, because a failure in the scanned part is real.
if (( rc == 0 )) && grep -q "STOPPED SHORT" "$LOG"; then
    verdict UNMEASURED 3 "reason=partial-scan score=$score rom=\"$ROM_PATH\" source=$SOURCE -- the scan did not reach the end of the ROM; this is NOT a pass"
fi
if (( rc == 0 )); then
    verdict PASS 0 "score=$score rom=\"$ROM_PATH\" source=$SOURCE"
fi
verdict FAIL 1 "score=$score harness_exit=$rc rom=\"$ROM_PATH\" source=$SOURCE"
