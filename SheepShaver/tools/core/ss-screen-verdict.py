#!/usr/bin/env python3
"""Classify what a boot ENDED UP ON, from captured frames + the host log.

    SCREEN-VERDICT: FINDER|PARK|PARK_LIVE|BOMB|CHANGING

WHY THIS EXISTS: a guest bomb (`error type 226`) emits ZERO host-log text. Every
"no bomb, I checked the log" in this project is therefore a false negative, and
`ss-visual-capture.py` hashed frames without ever saying what they SHOWED -- so
"park, bomb, or Finder?" was answered by a human opening PNG files. That made the
one experiment that matters the slowest thing in the repo to get an answer out of,
while `gates.sh docs` answers in 9 seconds. This makes the screen a machine verdict.

VERDICT VOCABULARY AND EXIT CODES deliberately mirror ss-slot-boot.sh's
BOOT-VERDICT: PASS=0, FAIL=3, INCONCLUSIVE=4 (see its write_verdict). With
--expect, a verdict that matches exits 0, a DIFFERENT definite verdict exits 3,
and CHANGING (or too few frames to judge) exits 4 -- never a vacuous PASS. The
same reasoning as that script's --absent liveness gate applies: "the picture had
not settled" is not evidence of anything, so it must not be reported as a result.

UNREADABLE MANIFEST: a manifest that is missing, empty, truncated (a capture killed
mid-write), not valid JSON, or not an object with a `frames` list prints
`SCREEN-VERDICT: UNMEASURED` and exits 5, with or without --expect. Nothing was
classified, so this is neither a verdict nor one of 0/3/4; it used to be an uncaught
traceback (exit 1, no SCREEN-VERDICT line at all). Exit 5 says nothing about the
guest: no frames and no log were read.

REPLAY LOG DISCOVERY: explicit --log wins, otherwise boot.log beside the manifest
wins over its old rundir/boot.log. Only absence permits the old-path fallback;
an empty retained log is still the selected log. A missing explicit --log never
falls back. The selected path and read/empty/missing state are reported on stderr.
Missing or empty logs leave FINDER evidence unmeasured; pixel rules are unchanged.

CLASSIFICATION RULES, in order:
  0. BOMB     -- DSErrCode [$AF0], as the log's `[UI-AUTH] BYTES field=candidate_AF0`
     samples record it, took any value other than 0000 or ffff (#1969). This outranks
     every rule below, FINDER included, and is not withheld on a profile whose PIXEL
     verdict is unauthenticated -- it is not a pixel verdict. See THE DSErrCode VETO.
  1. FINDER   -- the log carries BOTH `[SYSV] osVersion=` and `[READY]`. Log
     evidence outranks pixels here because it is positive and unambiguous; a
     settled desktop's own frames are NOT stable (the menu clock ticks).
  2. BOMB     -- the last N frames are byte-identical AND their hash is a pinned
     bomb-dialog frame.
  3. PARK     -- the last N frames are byte-identical and are not a pinned bomb.
     A run that DID declare a live-paint rect can also land here, and only here:
     when no two usable frames in the whole capture differ at all, nothing
     repainted, so the run has no claim on PARK_LIVE (see its liveness clause).
  4. BOMB     -- the last N frames agree on their MASKED hash (see PARK_LIVE) and
     that masked hash is a pinned masked bomb frame. A whole-frame bomb pin still
     outranks the masked path, so declaring a rect can never hide a settled bomb.
  5. PARK_LIVE-- the last N frames are identical everywhere OUTSIDE a declared
     live-paint rect, enough of the frame is still hashed to mean something, AND
     the capture actually witnessed a repaint: at least two distinct whole-frame
     hashes among its usable frames. "Parked, but repainting."
  6. CHANGING -- anything else, including "fewer than N frames captured".

WHY PARK_LIVE EXISTS (#1370). Before #1369 the VM-on video bridge was dead, so a
parked guest also had a frozen screen and "not progressing" and "not repainting"
were the same observation. #1369 fixed the bridge; the guest still parks on the
9.2 Welcome splash but now repaints a rect over it forever, so the only verdict
the old vocabulary could return was CHANGING -- which exits 4 and can never be a
pass. The canonical VM-on arm therefore failed its own gate on every correct
boot, which is how a gate gets ignored.

WHAT KEEPS "CHANGING CAN NEVER PASS" INTACT. PARK_LIVE is strictly HARDER to
reach than CHANGING, never a relabelling of it:
  * it still needs N usable frames, so a too-short capture window still lands on
    CHANGING exactly as before -- the #1321 safety property;
  * every pixel outside the declared rect must be byte-identical across those N
    frames, so a boot that is actually progressing (icons, a new window, Finder)
    changes something outside the rect and is CHANGING, not a pass; and
  * the rect must be DECLARED IN THE PROFILE and measured, not typed at the
    prompt, and at least MIN_HASHED_FRACTION of the frame must survive it, so a
    mask cannot be widened until nothing that moves is left inside it; and
  * the capture must have WITNESSED a repaint (#1380, below), so a frozen screen
    reads PARK -- it cannot borrow the pass that the word "LIVE" promises.
A run with no declared rect can never reach PARK_LIVE at all: with no masked
hash in the manifest, rule 5 has nothing to evaluate and rule 6 answers.
And since #1380 a run that declared a rect but never repainted cannot reach it
either -- it is a PARK, which on the arm that declares the rect is a FINDING.

THE LIVENESS CLAUSE, AND WHY IT IS JUDGED OVER THE WHOLE CAPTURE (#1380). The
first version of rule 5 computed "were the whole frames still?" and printed it in
prose without ever gating on it, so a DEAD video bridge and a fixed one returned
the same verdict and the same exit code. Measured in #1379 on one binary, VM-on
v02.27: the bridge-dead control (39 `video_doio`, 514 ISI at 0x5058ffc8, frame
frozen at the pre-#1369 park hash 21be039ec42e) and the bridge-fixed treatment
(2,811 `video_doio`, 0 ISI, repainting) were BOTH `PARK_LIVE`, exit 0. Only
instruments the agent had added for its own purposes separated them.
Rule 5 now requires the repaint to have been observed. It asks that of the WHOLE
capture rather than of the settle tail, deliberately: on the archived #1370
re-baseline a healthy repainting arm produced THREE CONSECUTIVE byte-identical
samples twice (a2 t110/140/170, a3 t025/040/060), so a tail-only liveness test
with --settle 3 would pass or fail on the phase of the sampling -- which is the
flaky per-tail basis #1373 removed, re-created one layer down. The comparison
basis stays per RUN (did the profile declare a rect?), exactly as #1373 chose.
⚠ BOUNDED, AND NOT MEASURED BEYOND THIS: a bridge that repaints early and then
dies mid-capture still reads PARK_LIVE, because one change anywhere in the
capture satisfies the clause. Narrowing the liveness window to a trailing slice
would catch that; the measured runs of 3 identical samples above say a 13-sample
schedule cannot carry such a window without flaking, which is why it is not done
here. Measure the longest still run on a live arm before narrowing it.

THE DSErrCode VETO (#1969). The pixel rules pin WHOLE alert frames, and a "Sorry, a
system error occurred" alert that never finished drawing matches no pin. On
2026-09-23 that missed every #1937 bomb: six retained runs ending on a half-drawn
alert (N1, O1, Q1c, B2, VC with $AF0 0002; A1 with 0003) were all PARK_LIVE, a PASS
against their profile's SCREEN_EXPECT, and one was read as a clean regression lead.
The ROM's SysError funnel stores the code in DSErrCode (`move.w d0,$af0.w` at
0x50004a0e, docs/newworld-boot/addresses.tsv), so the code is a witness that does
not depend on how much of the alert got drawn.
  * 0000 and ffff are NOT errors: the ROM initialises DSErrCode 0000 -> ffff, and a
    healthy [READY] run can return to 0000 (retained T2, T4). Every other value is,
    including ones this file has no name for; the name table is for the reader.
  * A TRANSIENT code vetoes too. DSErrCode records transitions, and a run that raised
    a system error and later cleared it (T1's 0003 -> 0000, Q1b's post-[READY] 0002
    flapping) still raised it. Such a run is not a healthy FINDER.
  * Only status=1 (readable) samples count. With no readable sample the veto is
    UNMEASURED, it is reported as such, and the pixel rules decide unchanged --
    absence of a sample is never "clean", and never lifts a pixel refusal.
  * NO EXIT BLOCK (#2245): a run that ended without the exit block (a TERM drain
    skips the atexit summary) is read from its `[UI-AUTH] AF0-LIVE` lines (#2244),
    the same readable samples printed as they changed. An error there vetoes, as
    above; "no error" there stays UNMEASURED, because a change stream cannot prove
    how long sampling ran (a bare VM-on boot sampled only its first 0.1 s). The
    DSERR line then says `source=AF0-LIVE lines (exit block absent)`.
  * CUT-OFF EXIT BLOCK (#2251): a last BEGIN with no END after it means the block
    was killed mid-print, after its STATE samples and possibly before its
    FIRST_ERROR_CODE records. Surviving non-error samples are then UNMEASURED
    (`exit_block=incomplete`), never clean; a live-line error still vetoes, and a
    surviving error is still BOMB (its onset measured from what survived).
⚠ BOUNDED, AND WHAT IT DOES NOT ESTABLISH: the samples exist only when the run armed
NS_UI_AUTH=1 (the VM-on recipe does), and they are a 100 ms-strided sample printed
at exit, so a code raised and cleared between samples, or after the last one, is
missed -- measured once: i1691 cond12 D sampled 0000>ffff>0000 while its exit RAM
dump read 000a. The exit RAM dump is NOT read here. The onset time is seconds after
the first UI-AUTH sample (the first eligible DR callback, near emulator start), not
the capture clock, and does not order the code against [READY]. BOMB here means
"the guest raised a system error", not "the alert is on screen at the end".

⚠ A SETTLED FRAME IS NOT A TERMINAL STATE. The v02.28 arm sits on the clean
Welcome frame at t=8 s and only raises the bomb dialog by t=15 s, so a short
capture window can call a pre-bomb boot PARK. Give the schedule enough tail to
outlive the transition you care about; PARK means "unchanged across the frames
you captured", never "unchanged forever". The same caveat applies to PARK_LIVE,
with one more: it says nothing about what is being painted INSIDE the rect.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import re
import struct
import sys
import zlib
from pathlib import Path

# ── Pinned terminal frames ────────────────────────────────────────────────────
# sha256 over the WHOLE PNG file, which is the `sha256` field ss-visual-capture.py
# has always written. Whole-file hashing is exact-or-nothing: it is the right
# basis for a 1-bit-identical modal dialog, and the wrong one for a live desktop
# (rule 1 handles the desktop from the log instead).
#
# PROVENANCE OF THE BOMB HASH -- verified 2026-09-11, not inherited on trust:
#   * md5 1a71bd00887b0638925393e9b6370518 == sha256 b2303479fba7ff35... , confirmed
#     identical across FOUR independent capture files in TWO evidence directories
#     and TWO ROM arms: i1298-evidence-20260911/{armG-t20,armC-t8,armB-t60}.png and
#     i1300-evidence-20260911/t1a-v0228-t015.png.
#   * The image was OPENED and read: 640x480, "Sorry, a system error occurred. /
#     error type 226 / To temporarily turn off extensions, restart and hold down
#     the shift key." over the "Welcome to Mac OS" 9.2 splash, with a Restart button.
# It is a 640x480 whole-screen hash, so it pins the bomb dialog AT THAT GEOMETRY
# ON THAT BACKGROUND. A bomb over a different background will NOT match and will be
# reported PARK -- a known, deliberate under-detection. Widening this to a
# dialog-rect region hash requires a captured bomb over a second background to
# measure the rect against; no such capture exists, so it is not guessed here.
BOMB_FRAMES = {
    "b2303479fba7ff35a0a1503f10a6380f3dc899644133526f6eb722ff815b7d5d":
        "error type 226 dialog over the Mac OS 9.2 Welcome splash, 640x480",
}
# Recorded for readers, never used as a bomb test: this is the CLEAN Welcome
# splash the v02.27 VM-on arm parked on BEFORE #1369, and the frame the v02.28 arm
# shows just before it bombs. It is the reason rule 2 cannot be replaced by "did the
# frame change" -- both arms settle, on different pictures.
#
# ⚠ SUPERSEDED AS THE VM-ON PARK FRAME, kept because several documents cite it.
# Since #1369 fixed the VM-on video bridge, the v02.27 VM-on arm no longer settles
# on any whole-frame hash at all (#1370): it repaints a rect over this splash
# forever. This hash is still exactly what that arm shows OUTSIDE the rect, and it
# is still the v02.28 arm's pre-bomb frame.
KNOWN_PARK_WELCOME = "21be039ec42ec5e8513f4b8f426090fc88d88a23d000e6c298eae3d5983890e0"

# Masked-hash bomb pins, for rule 4. The key is a `region_sha256` as
# ss-visual-capture.py's region_digest() computes it -- its hash domain covers the
# masking scheme AND the frame geometry, so a masked hash cannot be confused with a
# whole-frame one or compared across a resolution change.
#
# PROVENANCE -- DERIVED, not guessed, and not a second capture: this is
# region_digest() applied to the SAME archived bomb PNG that BOMB_FRAMES pins
# (i1300-evidence-20260911/t1a-v0228-t015.png), under the live-paint rect the
# v02.27 VM-on arm was measured to repaint (96,89,448,126 -- #1370, 2 boots, 26
# frames). It exists because rule 2 cannot fire on an arm whose frames are never
# byte-identical: WITHOUT this pin, fixing the video bridge would have silently
# turned every bomb on that arm into a PARK_LIVE pass.
# It is a real discriminator and that was measured, not assumed: the bomb dialog
# spans (14,14)-(543,214) while the rect covers (96,89)-(543,214), so 
# most of the dialog -- including its whole top-left region -- lies OUTSIDE the mask,
# and the masked bomb hash below differs from the masked park hash
# `e68e240641874bd3...` that all 26 park frames produce.
BOMB_REGION_FRAMES = {
    "c3df303f08c1446e5e46a82db090d88bd03ee29811beadcf0c598faf6d2b041e":
        "masked-frame pixels match a known bomb-dialog reference over the Mac OS 9.2 "
        "Welcome splash, 640x480, outside the v02.27 VM-on live-paint rect "
        "96,89,448,126; displayed text and error number inside the excluded rectangle "
        "are not classified",
}

# Classic 32x32 1-bit Mac OS System Error bomb icon ('#' dark < 128, '.' light >= 128).
# Technique reference: SamwiseMerriadoc/Copland-Revamped `cc3939ad` (`run_cst.py`
# depth- and geometry-agnostic binarized template match; MIT).
BOMB_ICON_32X32: tuple[str, ...] = (
    ".......................#...#....",
    "....................#..#..#.....",
    ".......................#.#......",
    ".................####...#..####.",
    "................#....#..........",
    "...............#......#.#.......",
    "..............#.........#.......",
    "..............#..........#......",
    "...........#######..............",
    "...........#######..............",
    "...........#######..............",
    "........#############...........",
    "......#################.........",
    ".....###################........",
    "....#####################.......",
    "...######...##############......",
    "...#####..#..#############......",
    "..#####..###..#############.....",
    "..#####..##################.....",
    "..#########################.....",
    "..#########################.....",
    "..#########################.....",
    "..#########################.....",
    "...#######################......",
    "...#######################......",
    "....#####################.......",
    ".....###################........",
    "......#################.........",
    "........#############...........",
    "................................",
    "................................",
    "................................",
)
_BOMB_ICON_ROWS: tuple[bytes, ...] = tuple(
    bytes(1 if ch == "#" else 0 for ch in row) for row in BOMB_ICON_32X32
)
_BOMB_ANCHOR_TY = max(range(len(_BOMB_ICON_ROWS)), key=lambda i: _BOMB_ICON_ROWS[i].count(1))
_GRAY_BIN_TABLE = bytes(1 if b < 128 else 0 for b in range(256))
_PNG_MAGIC = b"\x89PNG\r\n\x1a\n"
_PNG_CHANNELS = {0: 1, 2: 3, 4: 2, 6: 4}


def _decode_png(blob: bytes) -> tuple[int, int, int, bytearray]:
    """Decode an 8-bit non-interlaced PNG (color types 0, 2, 4, 6) with stdlib only.

    Kept self-contained so ss-screen-verdict.py stays runnable inside the
    packaged SheepStation bundle without extra bundle resources.
    """
    if not blob.startswith(_PNG_MAGIC):
        raise ValueError("not a PNG")
    pos = len(_PNG_MAGIC)
    header = None
    idat = bytearray()
    while pos + 8 <= len(blob):
        (length,) = struct.unpack(">I", blob[pos:pos + 4])
        kind = blob[pos + 4:pos + 8]
        body = blob[pos + 8:pos + 8 + length]
        pos += 12 + length
        if kind == b"IHDR":
            header = struct.unpack(">IIBBBBB", body)
        elif kind == b"IDAT":
            idat += body
        elif kind == b"IEND":
            break
    if header is None:
        raise ValueError("PNG missing IHDR")
    width, height, depth, colour, compression, filtering, interlace = header
    if depth != 8 or colour not in _PNG_CHANNELS or compression != 0 or filtering != 0 or interlace != 0:
        raise ValueError("unsupported PNG encoding")
    channels = _PNG_CHANNELS[colour]
    raw = zlib.decompress(bytes(idat))
    stride = width * channels
    if len(raw) != (stride + 1) * height:
        raise ValueError("unexpected PNG payload length")
    out = bytearray(stride * height)
    prev = bytearray(stride)
    src = 0
    for y in range(height):
        ftype = raw[src]
        src += 1
        line = bytearray(raw[src:src + stride])
        src += stride
        if ftype == 1:
            for i in range(channels, stride):
                line[i] = (line[i] + line[i - channels]) & 0xFF
        elif ftype == 2:
            for i in range(stride):
                line[i] = (line[i] + prev[i]) & 0xFF
        elif ftype == 3:
            for i in range(stride):
                left = line[i - channels] if i >= channels else 0
                line[i] = (line[i] + ((left + prev[i]) >> 1)) & 0xFF
        elif ftype == 4:
            for i in range(stride):
                left = line[i - channels] if i >= channels else 0
                up = prev[i]
                upleft = prev[i - channels] if i >= channels else 0
                p = left + up - upleft
                pa, pb, pc = abs(p - left), abs(p - up), abs(p - upleft)
                pred = left if (pa <= pb and pa <= pc) else (up if pb <= pc else upleft)
                line[i] = (line[i] + pred) & 0xFF
        elif ftype != 0:
            raise ValueError(f"unknown PNG filter {ftype}")
        out[y * stride:(y + 1) * stride] = line
        prev = line
    return width, height, channels, out


def _binarize_png_rows(blob: bytes) -> tuple[int, int, int, list[bytes]]:
    width, height, channels, pixels = _decode_png(blob)
    stride = width * channels
    rows: list[bytes] = []
    if channels == 1:
        for y in range(height):
            start = y * stride
            rows.append(bytes(pixels[start:start + stride]).translate(_GRAY_BIN_TABLE))
    elif channels == 2:
        for y in range(height):
            start = y * stride
            rows.append(bytes(pixels[start:start + stride:2]).translate(_GRAY_BIN_TABLE))
    elif channels in (3, 4):
        for y in range(height):
            start = y * stride
            row = pixels[start:start + stride]
            rows.append(bytes(
                1 if (77 * r + 150 * g + 29 * b) < 32768 else 0
                for r, g, b in zip(row[0::channels], row[1::channels], row[2::channels])
            ))
    else:
        raise ValueError(f"unsupported channel count {channels}")
    return width, height, channels, rows


def _find_template_in_rows(rows: list[bytes], width: int, height: int,
                           tmpl_rows: tuple[bytes, ...] = _BOMB_ICON_ROWS,
                           anchor_ty: int = _BOMB_ANCHOR_TY) -> tuple[int, int] | None:
    th = len(tmpl_rows)
    tw = len(tmpl_rows[0]) if th else 0
    if not th or not tw or width < tw or height < th:
        return None
    anchor = tmpl_rows[anchor_ty]
    max_y = height - th
    for y in range(max_y + 1):
        row = rows[y + anchor_ty]
        pos = row.find(anchor)
        while pos != -1:
            if all(rows[y + ty][pos:pos + tw] == tmpl_rows[ty]
                   for ty in range(th) if ty != anchor_ty):
                return pos, y
            pos = row.find(anchor, pos + 1)
    return None


def _resolve_frame_png(frame: dict, frames_dir: Path | None) -> Path | None:
    if "path" in frame:
        p = Path(str(frame["path"]))
        if p.is_file():
            return p
    if frames_dir is not None and "file" in frame:
        p = frames_dir / str(frame["file"])
        if p.is_file():
            return p
    return None


def _find_bomb_icon_in_frames(frames: list[dict],
                                frames_dir: Path | None) -> tuple[str, int, int, int, int, int] | None:
    seen_hashes: set[str] = set()
    for frame in reversed(frames):
        sha = frame.get("sha256")
        if sha and sha in seen_hashes:
            continue
        png_path = _resolve_frame_png(frame, frames_dir)
        if png_path is None:
            continue
        if sha:
            seen_hashes.add(sha)
        try:
            width, height, channels, rows = _binarize_png_rows(png_path.read_bytes())
        except (OSError, ValueError, RuntimeError, zlib.error, struct.error):
            continue
        hit = _find_template_in_rows(rows, width, height)
        if hit is not None:
            ix, iy = hit
            return str(frame.get("file") or png_path.name), ix, iy, width, height, channels
    return None

# A mask can be shopped for until nothing that moves is left inside it, at which
# point "unchanged outside the rect" is trivially true. PARK_LIVE therefore refuses
# to fire unless this much of the frame is still hashed. 0.75 is a floor, not a
# target: the one arm that needs the verdict today hashes 0.81625 (a 448x126 rect
# out of 640x480), so the floor rejects a rect materially wider than the measured
# one while leaving room for it to be re-measured slightly larger.
MIN_HASHED_FRACTION = 0.75

VERDICTS = ("FINDER", "PARK", "PARK_LIVE", "BOMB", "CHANGING")
EXIT_MATCH, EXIT_MISMATCH, EXIT_INCONCLUSIVE = 0, 3, 4
# The manifest itself could not be read, so no rule ran. Deliberately not 4: that
# code means "frames were read and had not settled", and deliberately not 1/2,
# which Python and argparse use for a crash and a usage error.
EXIT_UNMEASURED = 5


def finder_in_log(text: str) -> bool:
    """Both markers, as the profiles' EXPECT='[SYSV] osVersion=...;;[READY]' means."""
    return "[SYSV] osVersion=" in text and "[READY]" in text


# ── DSErrCode [$AF0] (rule 0, #1969) ─────────────────────────────────────────
# The line shape is ui_auth.h's; ns-load-ab parses the same line (AF0_RE there).
# status=1 is READABLE; any other status is a failed read and carries no value.
_AF0_RE = re.compile(r"^\[UI-AUTH\] BYTES field=candidate_AF0 address=00000af0 "
                     r"length=2 status=1 domain=\d+ hex=([0-9a-fA-F]{4})\s*$")
# Each BYTES line belongs to the RECORD line before it, which carries the sample time.
_RECORD_NS_RE = re.compile(r"^\[UI-AUTH\] RECORD .*?\bns=(\d+)")
# DSErrCode values that are NOT errors: 0000 before init and after a clean boot,
# ffff the ROM's initialisation value (AGENTS.md section 4).
DSERR_NOT_ERRORS = ("0000", "ffff")
# Inside Macintosh system error IDs 1-13, for the reason line only. An unnamed code
# is still an error.
DSERR_NAMES = {
    "0001": "dsBusErr", "0002": "dsAddressErr", "0003": "dsIllInstErr",
    "0004": "dsZeroDivErr", "0005": "dsChkErr", "0006": "dsOvflowErr",
    "0007": "dsPrivErr", "0008": "dsTraceErr", "0009": "dsLineAErr",
    "000a": "dsLineFErr", "000b": "dsMiscErr", "000c": "dsCoreErr",
    "000d": "dsIrqErr",
}


# #2245: the live lines UI-AUTH prints as $AF0 changes (#2244). Shape owned by
# ppc-cpu.cpp ns_ui_auth_live_af0; sheeplib/runs.py reads the same lines.
_AF0_LIVE_RE = re.compile(r"^\[UI-AUTH\] AF0-LIVE t_ms=(\d+) phase=\d+ from=(none|[0-9a-fA-F]{4}) "
                          r"to=([0-9a-fA-F]{4})\s*$")
_AF0_LIVE_CAP = "[UI-AUTH] AF0-LIVE CAP"
# HOLD lines carry the current value too (value=), and keep coming after the CAP line,
# so a post-cap error is only visible there.
_AF0_HOLD_RE = re.compile(r"^\[UI-AUTH\] AF0-LIVE HOLD t_ms=(\d+) phase=\d+ value=([0-9a-fA-F]{4})")


def _exit_block_state(text: str) -> str:
    """"complete", "absent" (no BEGIN), or "incomplete" (the LAST BEGIN has no END after
    it: the process died mid-print, #2251). Last-vs-last rather than "END anywhere",
    so a log holding a complete block and then a cut one is still flagged.
    The committed fixtures are excerpts with neither line and read as "absent"; callers
    only consult this when the exit samples cannot be trusted as they stand."""
    begin, end = text.rfind("[UI-AUTH] BEGIN "), text.rfind("[UI-AUTH] END ")
    if begin < 0:
        return "absent" if end < 0 else "complete"
    return "complete" if end > begin else "incomplete"


def _dserr_from_live(text: str) -> dict | None:
    """DSErrCode from AF0-LIVE lines, for a run whose exit block is ABSENT (#2245).

    9 of 21 armed runs on 2026-09-30 ended in a TERM drain that skipped the atexit
    summary; their live lines are the only $AF0 record. Rules, stricter than the
    exit block's on purpose:
      * any error code on either side of a change counts (raised-and-cleared still
        raised: rule 0), and its onset is the line's t_ms (same base as the exit
        block's: the first readable sample);
      * live lines NEVER certify "clean": sampling can stop long before exit (a bare
        heavy-finder-v0227-vmon boot sampled only its first 0.1 s) and nothing in the
        change stream proves coverage, so "no error seen" stays "unmeasured" with the
        covered span stated.
    Returns None when the log has no AF0-LIVE line.
    """
    hits = [m.groups() for m in map(_AF0_LIVE_RE.match, text.splitlines()) if m]
    if not hits:
        return None
    # The value sequence: the first line's from= (unless "none", the first sample)
    # followed by every to=, with repeats collapsed.
    sequence = ([hits[0][1].lower()] if hits[0][1] != "none" else []) + [to.lower() for _, _, to in hits]
    transitions = [v for i, v in enumerate(sequence) if i == 0 or sequence[i - 1] != v]
    errors: list[tuple[int, str]] = []   # (t_ms, code), first appearance of each code
    holds = [m.groups() for m in map(_AF0_HOLD_RE.match, text.splitlines()) if m]
    observed = [(int(t), c.lower()) for t, frm, to in hits for c in (frm, to) if c.lower() != "none"]
    observed += [(int(t), v.lower()) for t, v in holds]
    for t_ms, code in sorted(observed, key=lambda o: o[0]):   # EARLIEST sighting = onset
        if code not in DSERR_NOT_ERRORS and code not in [c for _, c in errors]:
            errors.append((t_ms, code))
    last_seen_ms = max(t for t, _ in observed) if observed else 0
    base = {"transitions": transitions, "source": "live",
            "live_capped": _AF0_LIVE_CAP in text, "live_last_s": last_seen_ms / 1000}
    if errors:
        onset_ms, code = errors[0]
        return {**base, "status": "error", "code": code, "onset_s": onset_ms / 1000}
    return {**base, "status": "unmeasured", "code": None, "onset_s": None}


def dserr_from_log(text: str) -> dict:
    """What the log's UI-AUTH samples say about DSErrCode.

    Returns {"status": "error"|"clean"|"unmeasured", "transitions": [...],
    "code": first error value or None, "onset_s": seconds after the first sample or
    None}. "unmeasured" means no readable exit sample exists, or (source="live") that
    live lines showed no error, or (exit_block="incomplete", #2251) that the exit block
    was cut off mid-print so its surviving samples cannot certify clean -- NOT that the
    run was clean. When the exit block is absent or cut off and has no readable sample,
    the result comes from AF0-LIVE lines (source="live", #2245) and is never "clean".
    exit_block is "absent"/"incomplete" when that is why the reading is limited.
    """
    samples: list[tuple[str, int | None]] = []
    ns = None
    for line in text.splitlines():
        m = _RECORD_NS_RE.match(line)
        if m:
            ns = int(m.group(1))
            continue
        m = _AF0_RE.match(line)
        if m:
            samples.append((m.group(1).lower(), ns))
    block = _exit_block_state(text)
    if not samples:
        # An exit block that is absent, or killed mid-print (it then has BEGIN and lost
        # its records), leaves the live lines as the only record. A complete block cannot
        # lack readable samples while live lines exist (each live line IS a readable
        # sample). The committed fixtures are excerpts with neither line; they always
        # carry readable samples and never reach here.
        if block != "complete":
            live = _dserr_from_live(text)
            if live is not None:
                return {**live, "exit_block": block}
        out = {"status": "unmeasured", "transitions": [], "code": None, "onset_s": None}
        return {**out, "exit_block": "incomplete"} if block == "incomplete" else out
    # UI-AUTH prints its bounded first-state table, then the last state, then
    # first samples of distinct error codes. The latter can be older than the
    # last state, so derive transitions in timestamp order.
    ordered = sorted(samples, key=lambda item: (item[1] is None,
                                                item[1] if item[1] is not None else 0))
    transitions: list[str] = []
    for value, _ in ordered:
        if not transitions or transitions[-1] != value:
            transitions.append(value)
    errors = [(v, t) for v, t in samples if v not in DSERR_NOT_ERRORS]
    if not errors:
        # #2251: an exit block killed mid-print (BEGIN, no END) keeps its STATE samples
        # but can lose the FIRST_ERROR_CODE records printed after them, so "no error
        # in what survived" is not "clean". Use the live lines if they show an error;
        # otherwise say unmeasured. Keyed on BEGIN-without-END, not END alone: the
        # committed fixtures are excerpts with neither line and stay as they were.
        if block == "incomplete":
            live = _dserr_from_live(text)
            if live is not None and live["status"] == "error":
                return {**live, "exit_block": "incomplete"}
            return {"status": "unmeasured", "transitions": transitions, "code": None,
                    "onset_s": None, "exit_block": "incomplete"}
        return {"status": "clean", "transitions": transitions, "code": None,
                "onset_s": None}
    # Records are printed grouped by phase and kind, not in time order, so the onset
    # is the EARLIEST timestamped error sample, measured from the earliest sample.
    stamped = [t for _, t in samples if t is not None]
    timed_errors = sorted((t, v) for v, t in errors if t is not None)
    if timed_errors and stamped:
        onset_ns, code = timed_errors[0]
        onset_s = (onset_ns - min(stamped)) / 1e9
    else:
        code, onset_s = errors[0][0], None
    out = {"status": "error", "transitions": transitions, "code": code, "onset_s": onset_s}
    # A cut block's error is real, but its onset is measured only from what survived.
    return {**out, "exit_block": "incomplete"} if block == "incomplete" else out


def dserr_summary(d: dict) -> str:
    """One stderr line's worth: status, transitions, and the first error if any."""
    s = f"status={d['status']}"
    if d.get("exit_block") == "incomplete":
        s += " exit_block=incomplete(BEGIN without END)"
    if d["transitions"]:
        s += f" transitions={'>'.join(d['transitions'])}"
    if d["code"]:
        name = DSERR_NAMES.get(d["code"], "unnamed code")
        when = (f"{d['onset_s']:.1f}s after the first UI-AUTH sample"
                if d["onset_s"] is not None else "time unknown (no RECORD timestamp)")
        s += f" first_error={d['code']} ({name}) at {when}"
    if d.get("source") == "live":
        s += (f" source=AF0-LIVE lines (exit block "
              f"{'cut off' if d.get('exit_block') == 'incomplete' else 'absent'})"
              + ("; live lines capped" if d.get("live_capped") else ""))
        if d["status"] == "unmeasured":
            s += (f" (no error in the live lines up to {d['live_last_s']:.0f}s after the "
                  "first sample; live lines alone never certify clean) -- the pixel rules "
                  "decide unchanged")
        return s
    if d["status"] == "unmeasured" and d.get("exit_block") == "incomplete":
        s += (" (the exit block was cut off after its state samples, so its error records "
              "may be missing; what survived is not a clean reading) -- the pixel rules "
              "decide unchanged")
        return s
    if d["status"] == "unmeasured":
        s += (" (no readable [UI-AUTH] candidate_AF0 sample; NS_UI_AUTH=1 not armed or "
              "the log lacks the exit block) -- the pixel rules decide unchanged")
    return s


def classify(frames: list[dict], log_text: str, settle: int,
             bomb_hashes: dict[str, str],
             bomb_region_hashes: dict[str, str] | None = None,
             frames_dir: Path | None = None) -> tuple[str, str]:
    """Return (verdict, one-line reason). Pure function -- the tests drive it directly."""
    # Rule 0 (#1969): a MEASURED system error outranks log markers and pixels alike.
    # A half-drawn alert matches no pixel pin, and a run can log [READY] and bomb
    # afterwards; neither is a healthy outcome.
    dserr = dserr_from_log(log_text)
    verdict, reason = _classify_log_and_pixels(frames, log_text, settle, bomb_hashes,
                                               bomb_region_hashes, frames_dir=frames_dir)
    if dserr["status"] == "error":
        # The overridden verdict is kept in the reason: "PARK_LIVE, vetoed" is what
        # tells a reader the pixel matcher missed this alert.
        return "BOMB", (f"DSErrCode [$AF0] veto: {dserr_summary(dserr)}; without the "
                        f"veto this run would have read {verdict}: {reason}")
    return verdict, reason


def _classify_log_and_pixels(frames: list[dict], log_text: str, settle: int,
                             bomb_hashes: dict[str, str],
                             bomb_region_hashes: dict[str, str] | None,
                             frames_dir: Path | None = None
                             ) -> tuple[str, str]:
    """Rules 1-6: the [READY] markers, then the pixels. classify() applies rule 0."""
    if finder_in_log(log_text):
        return "FINDER", "[SYSV] osVersion= and [READY] both present in the boot log"

    # Only frames that actually captured can settle anything. A capture ERROR is
    # not a frame: counting one would let a VNC failure masquerade as stability.
    good = [f for f in frames if "sha256" in f and "error" not in f]
    if len(good) < settle:
        icon_hit = _find_bomb_icon_in_frames(good, frames_dir)
        if icon_hit is not None:
            fname, ix, iy, w, h, ch = icon_hit
            return "BOMB", f"bomb icon matched in {fname} at ({ix},{iy}) ({w}x{h} {ch}ch)"
        return "CHANGING", (f"only {len(good)} usable frame(s); need {settle} "
                            f"identical to call the picture settled")
    tail = good[-settle:]
    window = f"{tail[0].get('file', '?')}..{tail[-1].get('file', '?')}"
    hashes = {f["sha256"] for f in tail}
    # Liveness is a property of the CAPTURE, not of the tail -- see the module
    # docstring's liveness clause. Three consecutive identical samples are a
    # measured, normal occurrence on the live arm; a capture with no two distinct
    # frames at all is a bridge that painted nothing.
    repainted = len({f["sha256"] for f in good}) > 1

    # A run that DECLARED a live-paint rect is adjudicated on the masked hash, whether
    # or not the whole frames happen to agree. Choosing the basis per run rather than
    # per tail is deliberate: this arm repaints on its own schedule, so a sample that
    # happens to catch three identical whole frames (measured: 3 of 13 in one 290 s
    # boot) would otherwise report PARK and a sample one frame later PARK_LIVE, and
    # whichever the profile declared, the other would FAIL a correct boot -- the same
    # bug in the other direction. Whether the whole frame also held still is reported
    # in the reason. ⚠ Being visible in the reason is NOT enough and was the #1380
    # defect: a frozen capture is now adjudicated, not narrated -- _classify_live()
    # answers PARK for it.
    if all("region_sha256" in f for f in tail):
        # ...except that a WHOLE-frame bomb match still outranks everything. The masked
        # pin below is tied to one rect; if a run masks a different rect, that pin
        # cannot fire, and a settled bomb must not be reported as a park because of it.
        if len(hashes) == 1 and tail[0]["sha256"] in bomb_hashes:
            return "BOMB", (f"{settle} identical frames {window} == pinned "
                            f"{bomb_hashes[tail[0]['sha256']]} (whole-frame pin; a "
                            f"live-paint rect was declared but did not repaint)")
        verdict, reason = _classify_live(tail, settle, window, repainted, len(good),
                                         bomb_region_hashes or {})
        if verdict == "BOMB":
            return verdict, reason
        icon_hit = _find_bomb_icon_in_frames(good, frames_dir)
        if icon_hit is not None:
            fname, ix, iy, w, h, ch = icon_hit
            return "BOMB", f"bomb icon matched in {fname} at ({ix},{iy}) ({w}x{h} {ch}ch)"
        return verdict, reason

    if len(hashes) == 1:
        digest = tail[0]["sha256"]
        if digest in bomb_hashes:
            return "BOMB", f"{settle} identical frames {window} == pinned {bomb_hashes[digest]}"
        icon_hit = _find_bomb_icon_in_frames(good, frames_dir)
        if icon_hit is not None:
            fname, ix, iy, w, h, ch = icon_hit
            return "BOMB", f"bomb icon matched in {fname} at ({ix},{iy}) ({w}x{h} {ch}ch)"
        return "PARK", f"{settle} identical frames {window} at sha256 {digest[:12]}, no bomb match"
    icon_hit = _find_bomb_icon_in_frames(good, frames_dir)
    if icon_hit is not None:
        fname, ix, iy, w, h, ch = icon_hit
        return "BOMB", f"bomb icon matched in {fname} at ({ix},{iy}) ({w}x{h} {ch}ch)"
    return "CHANGING", (f"last {settle} frames differ ({len(hashes)} distinct hashes); "
                        f"no live-paint rect was declared for this run, so 'unchanged "
                        f"outside the repaint' cannot be tested")


def _classify_live(tail: list[dict], settle: int, window: str, repainted: bool,
                   usable: int, bomb_region_hashes: dict[str, str]) -> tuple[str, str]:
    """PARK_LIVE, or the PARK / CHANGING it degrades to, with the reason it degraded.

    `repainted` is the liveness clause: did ANY two usable frames in the capture
    differ? It is the caller's measurement over the whole run, not over `tail` --
    see the module docstring for why the tail cannot carry it.

    Every rejection below names WHICH condition failed rather than falling through
    to a bare "the frames differ": a verdict that cannot say why it declined the
    stronger reading is one an agent will re-run instead of reading.
    """
    unchanged = f"last {settle} frames"
    region_hashes = {f["region_sha256"] for f in tail}
    if len(region_hashes) != 1:
        return "CHANGING", (f"{unchanged} differ OUTSIDE the declared live-paint rect "
                            f"({len(region_hashes)} distinct masked hashes) -- something "
                            f"is moving that the rect does not cover")
    region_digest = tail[0]["region_sha256"]
    rects = tail[0].get("region_exclude_rects")
    where = f" rect(s) {rects}" if rects else ""

    # The masked bomb pin is read BEFORE the liveness and mask-width clauses below,
    # because neither of those can make a bomb into something else: they exist to
    # withhold a PASS, and BOMB is not a pass. A pinned masked hash is tied to one
    # rect at one geometry (region_digest()'s hash domain covers both), so it cannot
    # be reached by a run masking some other region.
    if region_digest in bomb_region_hashes:
        return "BOMB", (f"{settle} frames {window} agree outside{where} at masked "
                        f"{region_digest[:12]} == pinned "
                        f"{bomb_region_hashes[region_digest]}")

    # THE LIVENESS CLAUSE (#1380). PARK_LIVE says "parked, but repainting"; without
    # this, a run whose framebuffer never changed once satisfied it, and a dead video
    # bridge scored the same exit 0 as a fixed one. A capture with nothing moving is
    # a plain PARK -- on an arm that declares a live rect, that is a FINDING (the
    # repaint stopped, or never started), and it exits 3 against SCREEN_EXPECT=
    # PARK_LIVE. Deliberately placed before the mask-width test: mask width bears on
    # whether "unchanged outside the rect" means anything, and a frame that is
    # byte-identical WHOLE needs no mask to be judged still.
    if not repainted:
        return "PARK", (f"all {usable} usable frame(s) in this capture are "
                        f"byte-identical at sha256 {tail[0]['sha256'][:12]}, no bomb "
                        f"match -- a live-paint rect was declared but NOTHING "
                        f"repainted, so this is not PARK_LIVE")

    fractions = [f.get("region_hashed_pixel_fraction") for f in tail]
    if any(v is None for v in fractions):
        return "CHANGING", (f"{unchanged}: the masked hashes agree but no "
                            f"region_hashed_pixel_fraction was recorded, so how much of "
                            f"the frame they cover is unknown")
    smallest = min(fractions)
    if smallest < MIN_HASHED_FRACTION:
        return "CHANGING", (f"{unchanged}: the masked hashes agree but only "
                            f"{smallest:.4f} of the frame is hashed, under the "
                            f"{MIN_HASHED_FRACTION} floor -- too much is masked for "
                            f"'unchanged outside the rect' to mean anything")
    return "PARK_LIVE", (f"{settle} frames {window} are byte-identical outside{where} "
                         f"(masked sha256 {region_digest[:12]}, {smallest:.4f} of the "
                         f"frame hashed), no bomb match; the capture witnessed a "
                         f"repaint ({usable} usable frames, not all identical)")


class ManifestUnreadable(Exception):
    """The manifest cannot be used at all; the message says why, for the operator."""


def load_run(manifest_path: Path, log_override: Path | None = None
             ) -> tuple[list[dict], str, Path | None]:
    try:
        raw = manifest_path.read_text()
    except (OSError, UnicodeDecodeError) as error:
        raise ManifestUnreadable(f"cannot read it ({error})") from error
    if not raw.strip():
        raise ManifestUnreadable("it is empty (capture killed before the write?)")
    try:
        manifest = json.loads(raw)
    except ValueError as error:
        raise ManifestUnreadable(
            f"it is not valid JSON, possibly truncated ({error})") from error
    if not isinstance(manifest, dict):
        raise ManifestUnreadable(
            f"its top level is a JSON {type(manifest).__name__}, not an object")
    frames = manifest.get("frames", [])
    if not isinstance(frames, list) or not all(isinstance(f, dict) for f in frames):
        raise ManifestUnreadable("its `frames` is not a list of objects")
    # Captures retain their own log; the original slot directory may be pruned
    # or reused. An explicit path is authoritative even when it is missing.
    if log_override is not None:
        candidates = [log_override]
    else:
        candidates = [manifest_path.parent / "boot.log"]
        if manifest.get("rundir"):
            candidates.append(Path(manifest["rundir"]) / "boot.log")
    for candidate in candidates:
        if candidate.is_file():
            candidate = candidate.resolve()
            return frames, candidate.read_text(errors="replace"), candidate
    return frames, "", None


# Profiles on which the PIXEL verdict has been MEASURED to be noise, and the
# evidence that showed it. On these the tool refuses to emit PARK/CHANGING at all
# rather than printing a value a reader will quote anyway.
#
# Why refuse rather than warn: the pixel verdict is the fastest-answering
# instrument in this project, and a fast answer gets quoted regardless of the
# caveats attached to it -- this was warned about three separate times in one
# night and quoted anyway. A doc rule cannot out-run a number on stdout;
# withholding the number can.
#
# What a refusal does NOT establish: nothing about the guest either way. The run
# may be healthy or parked; [$AF0] DSErrCode and the run's counters are how you
# find out.
PIXEL_VERDICT_UNAUTHENTICATED = {
    "heavy-finder-v0227-vmon":
        "counter-identical control runs returned PARK vs CHANGING (#1653): "
        "C1/C2 agreed on every readout -- pc+4_resumes 753,484, sel 5/7/9 "
        "114/2,090/0, same SIGSEGV EA -- and still disagreed on pixels",
}


def pixel_verdict_authenticated(profile: str | None) -> tuple[bool, str | None]:
    """(ok, reason) for a profile name; ok=True when nothing is recorded against it.

    An UNKNOWN profile is authenticated on purpose: this refuses only where a
    matched pair actually failed, so a new profile is never silently downgraded
    on suspicion.
    """
    if not profile:
        return True, None
    return (profile not in PIXEL_VERDICT_UNAUTHENTICATED,
            PIXEL_VERDICT_UNAUTHENTICATED.get(profile))


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("manifest", type=Path,
                    help="manifest.json written by ss-visual-capture.py")
    ap.add_argument("--log", type=Path, default=None,
                    help="boot.log to read FINDER markers from "
                         "(default: adjacent boot.log, then manifest rundir/boot.log; "
                         "an explicit missing path never falls back)")
    ap.add_argument("--settle", type=int, default=3, metavar="N",
                    help="how many trailing frames must be byte-identical (default 3)")
    ap.add_argument("--expect", choices=VERDICTS, default=None,
                    help="the verdict this arm is known to produce. Exit 0 on a match, "
                         "3 on a different definite verdict, 4 on CHANGING.")
    ap.add_argument("--bomb-sha256", action="append", default=[], metavar="SHA",
                    help="pin an ADDITIONAL bomb frame (repeatable). Use only with a "
                         "frame you have opened and confirmed shows the bomb dialog.")
    ap.add_argument("--bomb-region-sha256", action="append", default=[], metavar="SHA",
                    help="pin an ADDITIONAL MASKED bomb frame, i.e. a region_sha256 "
                         "(repeatable). Only meaningful for a run whose manifest carries "
                         "region hashes; derive it with ss-visual-capture.py's "
                         "region_digest() over a real captured bomb, never by hand.")
    ap.add_argument("--json", action="store_true", help="also print the record as JSON")
    ap.add_argument("--profile", default=None,
                    help="boot profile name; on profiles with a MEASURED pixel-verdict "
                         "failure the tool refuses to emit a verdict")
    args = ap.parse_args()

    if args.settle < 2:
        ap.error("--settle must be at least 2: one frame cannot be 'unchanged'")

    try:
        frames, log_text, log_path = load_run(args.manifest, args.log)
    except ManifestUnreadable as error:
        # Fail closed with a line a caller can grep, instead of a traceback. Same
        # stdout/stderr split as every other outcome: one SCREEN-VERDICT line on
        # stdout, the explanation on stderr.
        print("SCREEN-VERDICT: UNMEASURED")
        print(f"SCREEN-VERDICT-REASON: manifest {args.manifest} is unusable: {error}. "
              "No frame or log was read; this says nothing about the guest.",
              file=sys.stderr)
        return EXIT_UNMEASURED
    log_status = "missing" if log_path is None else "read" if log_text else "empty"

    bombs = dict(BOMB_FRAMES)
    for extra in args.bomb_sha256:
        bombs.setdefault(extra.strip().lower(), "operator-supplied bomb frame")
    region_bombs = dict(BOMB_REGION_FRAMES)
    for extra in args.bomb_region_sha256:
        region_bombs.setdefault(extra.strip().lower(),
                                "operator-supplied masked bomb frame")

    verdict, reason = classify(frames, log_text, args.settle, bombs, region_bombs,
                               frames_dir=args.manifest.parent)
    dserr = dserr_from_log(log_text)
    dserr_line = f"SCREEN-VERDICT-DSERR: {dserr_summary(dserr)}"

    ok, unauth_reason = pixel_verdict_authenticated(args.profile)
    # The refusal withholds a PIXEL verdict. A measured DSErrCode error is not one,
    # so it is still reported (#1969: the i1650 baseline bomb was only ever printed
    # as NOT-AUTHENTICATED). A clean or unmeasured DSErrCode does NOT lift the
    # refusal: it says nothing about what the pixels would have meant.
    if not ok and dserr["status"] != "error":
        # The computed verdict still goes to stderr: it is forensically useful and
        # suppressing it entirely would only push the reader back to the PNGs.
        print("SCREEN-VERDICT: NOT-AUTHENTICATED")
        print(f"SCREEN-VERDICT-REASON: profile {args.profile}: {unauth_reason}. "
              f"Read [$AF0] DSErrCode and the run's counters instead. "
              f"(pixel verdict would have been {verdict}: {reason})", file=sys.stderr)
        print(dserr_line, file=sys.stderr)
        sys.stdout.flush()
        sys.stderr.flush()
        return 4

    # The verdict line is the product. Everything else is subordinate to it and
    # goes to stderr, so a caller can do `$(ss-screen-verdict.py ...)` and get
    # exactly one parseable line on stdout.
    print(f"SCREEN-VERDICT: {verdict}")
    print(f"SCREEN-VERDICT-REASON: {reason}", file=sys.stderr)
    if not ok:
        print(f"SCREEN-VERDICT-NOTE: profile {args.profile}'s pixel verdict is "
              f"unauthenticated ({unauth_reason}); this BOMB comes from DSErrCode, "
              f"not pixels.", file=sys.stderr)
    print(dserr_line, file=sys.stderr)
    # State what was NOT available, rather than letting a silent default stand in
    # for a measurement: a missing log makes FINDER undetectable, full stop.
    print(f"SCREEN-VERDICT-LOG: status={log_status} "
          f"path={log_path if log_path is not None else '<none>'}"
          + (f" requested={args.log}" if args.log is not None else ""), file=sys.stderr)
    if not log_text:
        print(f"SCREEN-VERDICT-NOTE: boot log {log_status} -- FINDER evidence is "
              "UNMEASURED; FINDER cannot be detected from frames alone.", file=sys.stderr)
    if args.json:
        print(json.dumps({"verdict": verdict, "reason": reason,
                          "settle": args.settle, "frames": len(frames),
                          "log": str(log_path) if log_path else None,
                          "log_status": log_status, "dserr": dserr,
                          "manifest": str(args.manifest)}, indent=2), file=sys.stderr)

    if args.expect is None:
        return EXIT_MATCH
    if verdict == args.expect:
        print(f"SCREEN-VERDICT-MATCH: expected {args.expect}", file=sys.stderr)
        return EXIT_MATCH
    if verdict == "CHANGING":
        print(f"SCREEN-VERDICT-INCONCLUSIVE: expected {args.expect}; the picture "
              f"never settled, which is not evidence either way. {reason}",
              file=sys.stderr)
        return EXIT_INCONCLUSIVE
    print(f"SCREEN-VERDICT-MISMATCH: expected {args.expect}, got {verdict}. {reason}",
          file=sys.stderr)
    return EXIT_MISMATCH


if __name__ == "__main__":
    raise SystemExit(main())
