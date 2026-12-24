#!/usr/bin/env python3
"""Drive an exact Rage128Ps game launch and report its terminal PM4 census.

This is normally a diagnostic, not a gameplay gate. The explicit
``--require-sacrifice-lifecycle`` mode is the narrow exception: it requires the
authenticated Sacrifice launch, return to Finder, and the guest's real clean
shutdown. It deliberately uses a copy-on-write clone of the installed games
disk, the exact stock Ps NDRV, and the Ps profile. Using the generic workload
runner would currently measure its hard-coded non-ATI profile and Pinball media,
which can produce a healthy but irrelevant zero for the Rage 128 3D frontier.

SELECTED-SINK RUNS ARE A TWO-PROCESS MERGE-PAUSE. `--finder-repaint-census` with
NS_M18_ATI_WATCH_MANIFEST set does not produce the manifest. It holds the
authenticated close live, prints

    RAGE128PS_FINDER_WATCH_MANIFEST_WAITING screenshot=... manifest_file=... timeout=120

and blocks for 120s while an EXTERNAL SELECTOR you run yourself hashes that exact
persisted screenshot (tools/ati-watch-hash.py) and atomically publishes the
manifest. Nobody publishing it is not an error you will notice: the run still
exits 0 and every downstream counter simply reads zero.

Preconditions, all required, listed in the order they bite. Each one alone
yields the same all-zero census, so check them in this order instead of
re-running:

  1. NS_M18_R100_PIXMAP_HANDOFF=1 -- owns owner discovery. Without it the
     selected-sink hook returns before any call is tracked and the probe is
     inert. Tell: [RAGE128PS-SELECTED-SINK-INERT].
  2. NS_M18_RAGE128PS_SELECTED_SINK=1 -- arms the observation itself.
  3. NS_M18_ATI_WATCH_MANIFEST=<path that does not exist yet> -- a stale file is
     refused at launch so an earlier close cannot pose as this run's writer.
  4. NS_M18_ATI_WATCH_RUN_NONCE=<non-zero> -- the loader rejects NONCE when this
     is unset, whatever the manifest says.
  5. NS_RAGE128_REPAINT_LEDGER=1 -- this is what binds the app-state observer.
     Unset, NSATIRepaintLedgerMarkAppState() returns immediately, so the close
     chord is never seen by anything.
  6. NS_M18_TRACEDB_JIT=<path> -- the inline sink's FIRST guard drops every
     observed store while the TraceDB JIT ring is empty:

         if (!NSATIRepaintLedgerGetState(&state) || state.jit_store_next == 0u)
                 { s_ps_selected_sink_lost++; return; }

     The tell is `cell=N` with `lost=N` in the SUMMARY: the stores were seen and
     then discarded. Note `pre_hits++` sits BELOW that return, so `pre=0` is a
     symptom of this and not, as it looks, a dispatch or chain-break problem.
  7. A published close action. `[ATI-REPAINT-APP] close-action=` is the ONLY
     source of the id the manifest must echo, and it needs a Finder-only
     COMPLETE Command-W chord on top of precondition 5. No [ATI-REPAINT-APP]
     line means the id is still 0 and every manifest rejects ACTION however
     exact its pixels are. A VNC-level close_event=1 does NOT imply that
     observer fired: run 20260811-235340.84417 reported close_event=1 and
     structural_close=1 while the id stayed 0, because 5 was missing.

Diagnose from [ATI-WATCH-LOADER] SUMMARY: reject-file-absent means no selector
ran, reject-nonce means precondition 4, reject-action means precondition 5, and
reject-hash means the screenshot changed after it was hashed.

An explicitly requested pacing window measures changed scanout generations in
the proven game viewport; it does not claim to observe the game engine's
internal frame counter.
"""

from __future__ import annotations

import argparse
import atexit
import functools
import hashlib
import json
import math
import os
from pathlib import Path
import re
import secrets
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import time
import traceback
from typing import Any

from PIL import Image


REPO = Path(__file__).resolve().parents[3]
SHEEPSHAVER = REPO / "SheepShaver"
E2E = SHEEPSHAVER / "e2e"
sys.path.insert(0, str(E2E))

import run_newworld as lifecycle_lease  # noqa: E402
from run_newworld import LifecycleLeaseError  # noqa: E402
from run_newworld_benchmark import (  # noqa: E402
    SlotRunner, classify_lease_refusal, wait_for_port,
)
from sse2e import (  # noqa: E402
    bootvol, drive, finder_visual, observe, persistence, phase_profile,
    session, sfx_capsule, uidump,
)
from sse2e.rpc import (  # noqa: E402
    METHOD_GET_STATS, METHOD_MOUSE_GRAB, RpcClient, RpcError,
    socket_path_from_log,
)
from sse2e.vnc import Vnc, frame_receipt_unique_exact  # noqa: E402
from sheeplib import rage128ps_assets  # noqa: E402


DEFAULT_DISK = rage128ps_assets.DEFAULT_GAMES_DISK
DEFAULT_NDRV = rage128ps_assets.DEFAULT_NDRV
NDRV_SHA256 = rage128ps_assets.NDRV_SHA256
DOCUMENTED_GAMES_DISK_SHA256 = rage128ps_assets.MEDIA_IDENTITIES["games-disk"][2]
HFS_VOLUME_UNMOUNTED = 0x0100
SACRIFICE_REPAIR_READINESS_DEFAULT_SECONDS = 1200.0
SACRIFICE_REMAINING_DEFAULT_SECONDS = 1200.0
SACRIFICE_STARTUP_ALLOWANCE_SECONDS = 60.0
SACRIFICE_FATAL_TEXT = (
    "A Fatal Error has occured,.",
    "Please report this to MacPlay.",
)
SACRIFICE_FATAL_BUTTON = "Sorry!"
SACRIFICE_FATAL_TEXT_RECT = (174, 133, 426, 205)
SACRIFICE_FATAL_TEXT_RGB_SHA256 = (
    "0d2a748ba0852942c777c046a7ebc76a998ea6268f6369c2756cb87c979a3835")
SACRIFICE_FATAL_FILES = (
    ("error.err", "sacrifice-error.err"),
    ("gllog.txt", "sacrifice-gllog.txt"),
    ("Sacrifice Prefs", "sacrifice-prefs"),
)
# Same env-override pattern as DEFAULT_DISK/DEFAULT_NDRV below. A diagnostic arm
# (e.g. the nosound profile used to discriminate audio ownership of the #888 quit
# hang) must inherit this profile so the graphics gates stay comparable.
PROFILE = os.environ.get("NS_RAGE128PS_PROFILE", "newworld-ati-rage128ps-spike")
FRAME_RECEIPT_CAP = 32
RAGE128PS_SINK_REASON_NAMES = (
    "precondition", "context", "topology", "scissor", "dst-format",
    "vc-format", "vertex-shape", "dst-surface", "z-state", "blend-state",
    "texture-state", "texture-mode", "vertex-85", "vertex-87",
)
FRAME_NON_GAME_RECEIPTS = 1
FRAME_COVERAGE_MAX_ATTEMPTS = 18
FRAME_COVERAGE_INTERVAL_SECONDS = 0.075
FRAME_PACING_MIN_SECONDS = 2.0
FRAME_PACING_MAX_SECONDS = 30.0
DEUS_EX_GAMEPLAY_READY_TIMEOUT_SECONDS = 180.0
DEUS_EX_GAMEPLAY_POLL_SECONDS = 5.0
DEUS_EX_GAMEPLAY_SEGMENT_SECONDS = 60.0
DEUS_EX_GAMEPLAY_INPUT_INTERVAL_SECONDS = 10.0
DEUS_EX_GAMEPLAY_EXACT_ATTEMPTS = 3
# Finder + Disk First Aid + staging + launch + up to 180 s of loading + the 60 s
# movement segment + census close exceeded the generic 600 s slot cap on a
# loaded host (G3D-E2 e2-1b: segment pass=1, then slot TIMED_OUT=1 before the
# census could close the run).
DEUS_EX_GAMEPLAY_SLOT_TIMEOUT_SECONDS = 900
DEUS_EX_EXIT_POINTER_SETTLE_SECONDS = 3.0
DEUS_EX_EXIT_SELECTION_SETTLE_SECONDS = 1.0
DEUS_EX_EXIT_CONFIRM_SETTLE_SECONDS = 2.0
DEUS_EX_EXIT_CLICK_HOLD_SECONDS = 0.35
DEUS_EX_EXIT_RESULT_SETTLE_SECONDS = 2.0
DEUS_EX_EXIT_FINDER_TIMEOUT_SECONDS = 30.0
DEUS_EX_EXIT_MENU_TIMEOUT_SECONDS = 30.0
DEUS_EX_EXIT_OBSERVATION_MIN_SECONDS = 5.0
DEUS_EX_EXIT_OBSERVATION_MAX_SECONDS = 90.0
DEUS_EX_JIT_PROFILE_FILENAMES = {
    "pre-exit": "deus-ex-pre-exit-jit-phase.json",
    "exit": "deus-ex-exit-jit-phase.json",
}
DEUS_EX_TRAINING_MAPS = (
    "00_Training.dx", "00_TrainingCombat.dx", "00_TrainingFinal.dx",
)
IO_COUNTER_NAMES = (
    "system_reads", "system_writes", "exchange_reads", "exchange_writes",
    "optical_reads",
)

GAMES = {
    "sacrifice": ("Sacrifice", "Sacrifice"),
    "deus-ex": ("Deus Ex", "Deus Ex"),
}


# The receipt carries the numeric reason; naming it here keeps the audit line
# readable without letting a consumer invent a meaning for an unknown value.
PRECURSOR_REASON_NAMES = {
    "0": "measured", "1": "no-window", "2": "gap", "3": "target-absent",
    "4": "target-identity", "5": "sink-evidence", "6": "texture-unmeasured",
    "7": "target-mutated",
}


class Rage128PsIoSampler:
    """Sample production device-LED counters without touching guest media."""

    def __init__(self, endpoint: Path, runner: SlotRunner):
        self.endpoint = endpoint
        # The emulator's C2.0 server owns one session-style client. Silicon
        # Sheep retains that connection too; reconnecting after Finder can be
        # refused and must not be reported as a zero device counter.
        # #1890: connect as a lease-checked action and keep the client
        # LeaseBoundClient-wrapped, so every RPC re-proves the pinned lease on
        # both sides of the call (as the other slot runners do since
        # #1812/#1862).  Plain terms: a successor guest that took this slot's
        # socket path is never sampled or commanded.  close() is deliberately
        # unguarded: dropping our own local connection is safe after exit.
        self.client = runner.guarded_client(
            runner.action(lambda: RpcClient.connect(endpoint)))
        self.previous_label: str | None = None
        self.previous: dict[str, int] | None = None
        self.finder: dict[str, int] | None = None
        self.optical_launch_control = False
        self.finder_hostdata_previous_label: str | None = None
        self.finder_hostdata_previous: dict[str, int] | None = None

    def sample_finder_hostdata(self, label: str) -> dict[str, int]:
        """Sample only decoder-owned HOSTDATA counters for Finder chronology."""
        raw = self.client.invoke_get_string(METHOD_GET_STATS)
        names = (
            "ati_hostdata_default_observed",
            "ati_hostdata_default_invalid",
            "ati_hostdata_default_considered",
            "ati_hostdata_default_accepted",
            "ati_hostdata_default_rejected",
            "ati_hostdata_default_sink_rejected",
            "ati_hostdata_default_readback",
            "ati_hostdata_default_readback_mismatch",
            "ati_hostdata_default_bytes_changed",
            "ati_hostdata_default_mismatched_bytes",
        )
        values: dict[str, int] = {}
        for name in names:
            match = re.search(rf"(?:^|\s){re.escape(name)}=(\d+)(?:\s|$)", raw)
            if match is None:
                raise RuntimeError(f"GET_STATS omitted Finder HOSTDATA counter {name}")
            values[name] = int(match.group(1))
        prior = self.finder_hostdata_previous
        prior_label = self.finder_hostdata_previous_label or "none"
        monotonic = prior is None or all(values[name] >= prior[name]
                                         for name in names)
        deltas = {
            name: 0 if prior is None else values[name] - prior[name]
            for name in names
        }
        conserved = values["ati_hostdata_default_invalid"] <= (
            values["ati_hostdata_default_observed"])
        delta_conserved = prior is None or (
            deltas["ati_hostdata_default_invalid"] <=
            deltas["ati_hostdata_default_observed"])
        print(
            "RAGE128PS_FINDER_HOSTDATA "
            f"label={label} valid=1 monotonic={int(monotonic)} "
            f"conserved={int(conserved)} delta_conserved={int(delta_conserved)} "
            f"observed={values['ati_hostdata_default_observed']} "
            f"invalid={values['ati_hostdata_default_invalid']} "
            f"considered={values['ati_hostdata_default_considered']} "
            f"accepted={values['ati_hostdata_default_accepted']} "
            f"rejected={values['ati_hostdata_default_rejected']} "
            f"sink_rejected={values['ati_hostdata_default_sink_rejected']} "
            f"readback={values['ati_hostdata_default_readback']} "
            f"readback_mismatch={values['ati_hostdata_default_readback_mismatch']} "
            f"bytes_changed={values['ati_hostdata_default_bytes_changed']} "
            f"mismatched_bytes={values['ati_hostdata_default_mismatched_bytes']} "
            f"delta_from={prior_label} "
            f"delta_observed={deltas['ati_hostdata_default_observed']} "
            f"delta_invalid={deltas['ati_hostdata_default_invalid']}",
            flush=True,
        )
        if not monotonic or not conserved or not delta_conserved:
            raise RuntimeError("Finder HOSTDATA counters violated monotonic conservation")
        self.finder_hostdata_previous = dict(values)
        self.finder_hostdata_previous_label = label
        return values

    def sample(self, label: str) -> dict[str, int]:
        # These counters advance only after successful ATA sectors or ATAPI
        # blocks transfer. A stable optical count does not exclude non-data CDB
        # polling such as TEST UNIT READY or REQUEST SENSE.
        raw = self.client.invoke_get_string(METHOD_GET_STATS)
        values: dict[str, int] = {}
        for name in IO_COUNTER_NAMES:
            match = re.search(rf"(?:^|\s){re.escape(name)}=(\d+)(?:\s|$)", raw)
            if match is None:
                raise RuntimeError(f"GET_STATS omitted production counter {name}")
            values[name] = int(match.group(1))
        prior = self.previous
        prior_label = self.previous_label or "none"
        monotonic = prior is None or all(values[name] >= prior[name]
                                         for name in IO_COUNTER_NAMES)
        deltas = {
            name: 0 if prior is None else values[name] - prior[name]
            for name in IO_COUNTER_NAMES
        }
        optical_zero = prior is not None and deltas["optical_reads"] == 0
        zero_verdict = (
            "NOT-CLAIMED" if not optical_zero else
            "LICENSED" if self.optical_launch_control else "UNMEASURED"
        )
        print(
            "RAGE128PS_IO_SAMPLE "
            f"label={label} valid=1 monotonic={int(monotonic)} "
            f"system_reads={values['system_reads']} "
            f"system_writes={values['system_writes']} "
            f"exchange_reads={values['exchange_reads']} "
            f"exchange_writes={values['exchange_writes']} "
            f"optical_reads={values['optical_reads']} "
            f"delta_from={prior_label} "
            f"delta_system_reads={deltas['system_reads']} "
            f"delta_system_writes={deltas['system_writes']} "
            f"delta_exchange_reads={deltas['exchange_reads']} "
            f"delta_exchange_writes={deltas['exchange_writes']} "
            f"delta_optical_reads={deltas['optical_reads']} "
            f"optical_zero_claim={zero_verdict}",
            flush=True,
        )
        if label == "finder":
            self.finder = dict(values)
            fired = values["system_reads"] > 0
            print(
                "RAGE128PS_IO_CONTROL control=finder-system-reads "
                f"value={values['system_reads']} fired={int(fired)} "
                f"verdict={'PASS' if fired else 'FAIL'}",
                flush=True,
            )
        elif label == "pre-game-viewport":
            if self.finder is None:
                optical_delta = 0
                verdict = "UNMEASURED"
            else:
                optical_delta = values["optical_reads"] - self.finder["optical_reads"]
                self.optical_launch_control = optical_delta > 0 and monotonic
                verdict = "PASS" if self.optical_launch_control else "FAIL"
            print(
                "RAGE128PS_IO_CONTROL control=game-launch-optical-reads "
                f"delta_from=finder value={optical_delta} "
                f"fired={int(self.optical_launch_control)} verdict={verdict}",
                flush=True,
            )
        self.previous = dict(values)
        self.previous_label = label
        return values

    def close(self) -> None:
        self.client.close()


def frame_receipt_precursor_measured(receipt: dict[str, str]) -> bool:
    """Validate a precursor window from its evidence, not from its verdict byte.

    `precursor_reason=0` alone is a claim, not proof: a partial or misordered
    serialization would drop supporting fields and still read as measured. Every
    clause below must be present and consistent, including the exact raster/copy
    hash equality that carries the no-mutation result.
    """
    required = (
        "precursor_reason", "precursor_gap_free", "precursor_target_in_window",
        "precursor_first_seq", "precursor_last_seq", "precursor_decisions",
        "precursor_raster", "precursor_raster_bytes",
        "precursor_raster_hash_after", "precursor_copy_source_bounds_hash",
        "precursor_texture_none", "precursor_texture_fragments",
        "precursor_texture_mip_mask", "precursor_texture_taps",
        "precursor_texture_taps_nonzero",
        "precursor_texture_addr_min", "precursor_texture_addr_max",
        "precursor_texture_source_bytes", "precursor_texture_hash",
        "precursor_texture_nonzero", "precursor_texture_upload_joined",
        "precursor_texture_upload_seq", "precursor_texture_upload_hash",
        "precursor_texture_upload_range_hash",
        "precursor_texture_upload_range_nonzero",
        "precursor_texture_upload_range_equal",
        "precursor_texture_upload_source_nonzero",
        "precursor_texture_upload_source_words",
        "precursor_texture_upload_producer_kind",
        "precursor_color_fragments",
    )
    if any(name not in receipt for name in required):
        return False
    try:
        if int(receipt["precursor_reason"]) != 0:
            return False
        if receipt["precursor_gap_free"] != "1":
            return False
        if receipt["precursor_target_in_window"] != "1":
            return False
        # The window must end on the packet immediately before the copy, and
        # cover the target packet it names.
        last = int(receipt["precursor_last_seq"])
        first = int(receipt["precursor_first_seq"])
        decisions = int(receipt["precursor_decisions"])
        if decisions <= 0 or last - first + 1 != decisions:
            return False
        if last + 1 != int(receipt["copy_packet_seq"]):
            return False
        if not first <= int(receipt["target_packet_seq"]) <= last:
            return False
        # Nonzero raster evidence: a window that wrote nothing proves nothing.
        raster_bytes = int(receipt["precursor_raster_bytes"])
        if raster_bytes <= 0:
            return False
        if int(receipt["precursor_color_fragments"]) <= 0:
            return False
        raster = [int(value) for value in receipt["precursor_raster"].split(",")]
        if len(raster) != 4:
            return False
        left, top, right, bottom = raster
        pixel_bytes = int(receipt["bytes_per_pixel"])
        if (pixel_bytes not in (2, 4) or right < left or bottom < top or
                raster_bytes != (right - left + 1) * (bottom - top + 1) *
                pixel_bytes):
            return False
        # Texture state must be one of the two measured states, not silence.
        texture_fragments = int(receipt["precursor_texture_fragments"])
        texture_taps = int(receipt["precursor_texture_taps"])
        texture_taps_nonzero = int(receipt["precursor_texture_taps_nonzero"])
        texture_mip_mask = int(receipt["precursor_texture_mip_mask"], 16)
        texture_min = int(receipt["precursor_texture_addr_min"], 16)
        texture_max = int(receipt["precursor_texture_addr_max"], 16)
        texture_bytes = int(receipt["precursor_texture_source_bytes"])
        texture_hash = int(receipt["precursor_texture_hash"], 16)
        texture_nonzero = int(receipt["precursor_texture_nonzero"])
        upload_joined = receipt["precursor_texture_upload_joined"] == "1"
        upload_seq = int(receipt["precursor_texture_upload_seq"])
        upload_hash = int(receipt["precursor_texture_upload_hash"], 16)
        upload_range_hash = int(
            receipt["precursor_texture_upload_range_hash"], 16)
        upload_range_nonzero = int(
            receipt["precursor_texture_upload_range_nonzero"])
        upload_range_equal = (
            receipt["precursor_texture_upload_range_equal"] == "1")
        upload_source_nonzero = int(
            receipt["precursor_texture_upload_source_nonzero"])
        upload_source_words = int(
            receipt["precursor_texture_upload_source_words"])
        upload_producer_kind = int(
            receipt["precursor_texture_upload_producer_kind"])
        textured = texture_fragments > 0
        none_flag = receipt["precursor_texture_none"] == "1"
        if textured == none_flag:
            return False
        if textured:
            if (texture_taps <= 0 or not 0 <= texture_taps_nonzero <= texture_taps or
                    texture_mip_mask == 0 or
                    texture_max <= texture_min or
                    texture_max - texture_min != texture_bytes or
                    texture_hash == 0 or not 0 <= texture_nonzero <= texture_bytes or
                    not upload_joined or upload_seq <= 0 or upload_hash == 0 or
                    upload_range_hash == 0 or
                    not 0 <= upload_range_nonzero <= texture_bytes or
                    not upload_range_equal or upload_source_words <= 0 or
                    not 0 <= upload_source_nonzero <= upload_source_words or
                    not 0 <= upload_producer_kind <= 0xff):
                return False
        elif any((texture_taps, texture_taps_nonzero, texture_mip_mask,
                  texture_min, texture_max,
                  texture_bytes, texture_hash, texture_nonzero,
                  int(upload_joined), upload_seq, upload_hash,
                  upload_range_hash, upload_range_nonzero,
                  int(upload_range_equal), upload_source_nonzero,
                  upload_source_words, upload_producer_kind)):
            return False
        # The no-mutation result itself.
        if (receipt["precursor_raster_hash_after"] !=
                receipt["precursor_copy_source_bounds_hash"]):
            return False
        if int(receipt["precursor_raster_hash_after"], 16) == 0:
            return False
    except (KeyError, ValueError):
        return False
    return True


def frame_receipt_audit_lines(receipts: list[dict[str, str]]) -> list[str]:
    """Describe exact lifecycle coverage without hiding honest non-joins."""
    status_counts = {"0": 0, "1": 0, "2": 0, "3": 0}
    unknown = 0
    for receipt in receipts:
        status = receipt.get("lifecycle_status")
        if status in status_counts:
            status_counts[status] += 1
        else:
            unknown += 1

    lines = [
        "RAGE128PS_FRAME_RECEIPT_STATUS "
        f"game_receipts={len(receipts)} missing={status_counts['0']} "
        f"unique_exact={status_counts['1']} nojoin={status_counts['2']} "
        f"ambiguous={status_counts['3']} unknown={unknown}"
    ]
    # Emit identities only for the same strict predicate used by the gate. A
    # status-only match can be vacuous, and naming it would overstate causality.
    for receipt in receipts:
        if not frame_receipt_unique_exact(receipt):
            continue
        lines.append(
            "RAGE128PS_FRAME_UNIQUE_EXACT "
            f"artifact={receipt.get('png_file', '<unknown>')} "
            f"refresh_generation={receipt['refresh_generation']} "
            f"copy_serial={receipt['copy_serial']} "
            f"copy_packet_seq={receipt['copy_packet_seq']} "
            f"target_packet_seq={receipt['target_packet_seq']} "
            f"target_generation={receipt['target_generation']}"
        )
        # The precursor is optional evidence for this same exact generation.
        # Absent fields are reported absent, never defaulted to a passing zero.
        if "precursor_reason" in receipt:
            reason = receipt["precursor_reason"]
            lines.append(
                "RAGE128PS_FRAME_PRECURSOR_WINDOW "
                f"refresh_generation={receipt['refresh_generation']} "
                f"reason={PRECURSOR_REASON_NAMES.get(reason, reason)} "
                f"measured={int(frame_receipt_precursor_measured(receipt))} "
                f"decisions={receipt.get('precursor_decisions', '?')} "
                f"gap_free={receipt.get('precursor_gap_free', '?')} "
                f"target_in_window={receipt.get('precursor_target_in_window', '?')} "
                f"seq={receipt.get('precursor_first_seq', '?')}.."
                f"{receipt.get('precursor_last_seq', '?')} "
                f"format={receipt.get('precursor_format', '?')} "
                f"control={receipt.get('precursor_control', '?')} "
                f"vertex_words={receipt.get('precursor_vertex_words', '?')} "
                f"vertex_hash={receipt.get('precursor_vertex_hash', '?')} "
                f"scissor={receipt.get('precursor_bounds', '?')} "
                f"raster={receipt.get('precursor_raster', '?')} "
                f"raster_bytes={receipt.get('precursor_raster_bytes', '?')} "
                f"triangles={receipt.get('precursor_triangles', '?')} "
                f"color_fragments={receipt.get('precursor_color_fragments', '?')} "
                f"depth={receipt.get('precursor_depth', '?')} "
                f"texture_fragments={receipt.get('precursor_texture_fragments', '?')} "
                f"texture_mip_mask={receipt.get('precursor_texture_mip_mask', '?')} "
                f"texture_taps={receipt.get('precursor_texture_taps', '?')} "
                f"texture_taps_nonzero="
                f"{receipt.get('precursor_texture_taps_nonzero', '?')} "
                f"texture_addr={receipt.get('precursor_texture_addr_min', '?')}.."
                f"{receipt.get('precursor_texture_addr_max', '?')} "
                f"texture_bytes={receipt.get('precursor_texture_source_bytes', '?')} "
                f"texture_none={receipt.get('precursor_texture_none', '?')} "
                f"texture_hash={receipt.get('precursor_texture_hash', '?')} "
                f"texture_nonzero={receipt.get('precursor_texture_nonzero', '?')} "
                f"texture_upload_joined="
                f"{receipt.get('precursor_texture_upload_joined', '?')} "
                f"texture_at_upload="
                f"{receipt.get('precursor_texture_upload_range_hash', '?')}/"
                f"{receipt.get('precursor_texture_upload_range_nonzero', '?')}/"
                f"{receipt.get('precursor_texture_upload_range_equal', '?')} "
                f"texture_upload_surface="
                f"{receipt.get('precursor_texture_upload_source_nonzero', '?')}/"
                f"{receipt.get('precursor_texture_upload_source_words', '?')}/"
                f"{receipt.get('precursor_texture_upload_producer_kind', '?')} "
                f"raster_hash_after={receipt.get('precursor_raster_hash_after', '?')} "
                "copy_source_bounds_hash="
                f"{receipt.get('precursor_copy_source_bounds_hash', '?')}"
            )
        if "region_measured" in receipt:
            lines.append(
                "RAGE128PS_FRAME_REGION_WINDOW "
                f"refresh_generation={receipt['refresh_generation']} "
                f"measured={receipt['region_measured']} "
                f"window_complete={receipt.get('region_window_complete', '?')} "
                f"candidates={receipt.get('region_candidates', '?')} "
                f"mutated={receipt.get('region_mutated', '?')} "
                f"span_mutated={receipt.get('region_span_mutated', '?')} "
                f"packet_seq={receipt.get('region_packet_seq', '?')} "
                f"raster={receipt.get('region_raster', '?')} "
                f"raster_bytes={receipt.get('region_raster_bytes', '?')} "
                f"texture_taps={receipt.get('region_texture_taps', '?')} "
                f"texture_taps_nonzero="
                f"{receipt.get('region_texture_taps_nonzero', '?')} "
                f"texture_raw={receipt.get('region_texture_raw', '?')} "
                f"texture_source={receipt.get('region_texture_source', '?')} "
                f"texture_upload={receipt.get('region_texture_upload', '?')} "
                f"output_rgb={receipt.get('region_output_rgb', '?')} "
                f"paired_texture_rgb="
                f"{receipt.get('region_paired_texture_rgb', '?')} "
                f"target_pixel={receipt.get('region_target_point', '?')},"
                f"{receipt.get('region_target_pixel', '?')} "
                f"pipeline={receipt.get('region_target_pipeline', '?')} "
                f"texture_mip_mask="
                f"{receipt.get('region_texture_mip_mask', '?')} "
                f"state={receipt.get('region_state', '?')} "
                f"upload_surface={receipt.get('region_upload_surface', '?')} "
                f"upload_range_equal="
                f"{receipt.get('region_upload_range_equal', '?')}"
            )
    return lines


def frame_coverage_budget(game_receipt_count: int) -> int:
    """Keep the fallback sampler inside the server's bounded receipt ring."""
    available = FRAME_RECEIPT_CAP - FRAME_NON_GAME_RECEIPTS - game_receipt_count
    return max(0, min(FRAME_COVERAGE_MAX_ATTEMPTS, available))


def capture_exact_coverage(vnc: Vnc, artifacts: Path,
                           receipts: list[dict[str, str]],
                           started: float) -> tuple[int, int]:
    """Sample bounded new generations; never reinterpret NOJOIN/AMBIGUOUS."""
    attempts = 0
    repeated_generations = 0
    seen = {receipt.get("refresh_generation") for receipt in receipts}
    if any(frame_receipt_unique_exact(receipt) for receipt in receipts):
        budget = 0
    else:
        budget = frame_coverage_budget(len(receipts))
    for index in range(1, budget + 1):
        time.sleep(FRAME_COVERAGE_INTERVAL_SECONDS)
        receipt = capture_burst_frame(
            vnc, artifacts / f"03-game-coverage-{index:02d}.png",
            index, started)
        attempts += 1
        if receipt is None:
            continue
        generation = receipt.get("refresh_generation")
        if generation in seen:
            repeated_generations += 1
        seen.add(generation)
        receipts.append(receipt)
        if frame_receipt_unique_exact(receipt):
            break
    print(
        "RAGE128PS_FRAME_COVERAGE "
        f"attempts={attempts} repeated_generation={repeated_generations} "
        f"game_receipts={len(receipts)} total_receipts="
        f"{FRAME_NON_GAME_RECEIPTS + len(receipts)}/{FRAME_RECEIPT_CAP} "
        f"strict_hit={int(any(frame_receipt_unique_exact(item) for item in receipts))}",
        flush=True,
    )
    return attempts, repeated_generations


def frame_global_controls(log: str) -> tuple[bool, bool]:
    """Validate terminal RFB conservation and lifecycle verdict after teardown."""
    rfb_prefix = "[RAGE128PS-FRAME-RFB] requests="
    rfb_lines = [line for line in log.splitlines() if line.startswith(rfb_prefix)]
    lifecycle_prefix = "[ATI-FRAME-LIFECYCLE] SUMMARY "
    lifecycle_lines = [line for line in log.splitlines()
                       if line.startswith(lifecycle_prefix)]
    if len(rfb_lines) != 1 or len(lifecycle_lines) != 1:
        return False, False
    try:
        fields = dict(item.split("=", 1) for item in rfb_lines[0].split()[1:])
        requests = int(fields["requests"])
        cut_seen, cut_accepted = map(int, fields["cut"].split("/"))
        shape_accepted, shape_rejected = map(int, fields["shape"].split("/"))
        lookup = [int(value) for value in fields["lookup"].split("/")]
        rfb_clean = (
            requests > 0 and
            requests == int(fields["display"]) == int(fields["finished"]) ==
            int(fields["receipts"]) == cut_seen == cut_accepted ==
            int(fields["request-hook"]) == shape_accepted and
            shape_rejected == 0 and len(lookup) == 4 and sum(lookup) == requests and
            all(int(fields[name]) == 0 for name in (
                "pending-overwrite", "duplicate", "bad-control", "send-failed",
                "storage-overwritten", "storage-failed"))
        )
        lifecycle_fields = dict(item.split("=", 1)
                                for item in lifecycle_lines[0].split()[2:]
                                if "=" in item)
        lifecycle_valid = lifecycle_fields.get("verdict") == "VALID"
    except (KeyError, ValueError):
        return False, False
    return rfb_clean, lifecycle_valid


def frame_precursor_summary(log: str) -> bool:
    """Report the precursor-window census as its own conserved accounting.

    This deliberately does not gate the lifecycle verdict. Packet-window
    coverage and presentation-transport fidelity are different claims, and
    folding them would let a coverage failure read as a transport failure or
    the reverse.
    """
    prefix = "[ATI-FRAME-PRECURSOR] SUMMARY "
    lines = [line for line in log.splitlines() if line.startswith(prefix)]
    if len(lines) != 1:
        print("RAGE128PS_FRAME_PRECURSOR present=0 verdict=UNMEASURED", flush=True)
        return False
    body = lines[0][len(prefix):]
    reasons_at = body.find("reasons={")
    head = body[:reasons_at] if reasons_at >= 0 else body
    reasons_text = (body[reasons_at + len("reasons={"):].rstrip().rstrip("}")
                    if reasons_at >= 0 else "")
    try:
        fields = dict(item.split("=", 1) for item in head.split() if "=" in item)
        reasons = dict(item.split("=", 1)
                       for item in reasons_text.split(",") if "=" in item)
        windows = int(fields["windows"])
        measured = int(fields["measured"])
        conserve = int(fields["conserve"])
        reason_sum = sum(int(value) for value in reasons.values())
    except (KeyError, ValueError):
        print("RAGE128PS_FRAME_PRECURSOR present=1 verdict=MALFORMED", flush=True)
        return False
    # A window total that does not decompose into named reasons would let an
    # unexplained outcome hide inside the total.
    conserved = conserve == 1 and reason_sum == windows and measured <= windows
    print(
        "RAGE128PS_FRAME_PRECURSOR present=1 "
        f"windows={windows} measured={measured} conserve={conserve} "
        f"reason_sum={reason_sum} "
        f"prims_observed={fields.get('prims-observed', '?')} "
        f"decisions={fields.get('decisions', '?')} "
        f"reasons={{{reasons_text}}} "
        f"verdict={'CONSERVED' if conserved else 'INVALID'}",
        flush=True,
    )
    return conserved


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def inspect_apm_hfs_clean_state(path: Path) -> dict[str, int | str | bool]:
    """Read the first bounded APM Apple_HFS MDB without mounting or repairing it.

    Classic HFS calls bit 8 of ``drAtrb`` "volume unmounted".  Set means the
    preceding guest unmounted cleanly; clear means Disk First Aid may repair it.
    This is only an initial-media observation.  It never predicts whether a
    repair will finish and deliberately performs no write or host mount.
    """
    size = path.stat().st_size
    if size < 512:
        raise ValueError("media is too small for an Apple driver descriptor")
    with path.open("rb") as source:
        descriptor = source.read(512)
        if descriptor[:2] != b"ER":
            raise ValueError("media has no valid ER driver descriptor")
        block_size = struct.unpack_from(">H", descriptor, 2)[0]
        if (block_size < 512 or block_size > 4096 or
                block_size & (block_size - 1)):
            raise ValueError("driver descriptor block size is not a sane power of two")
        if size < block_size * 2:
            raise ValueError("media is too small for its driver descriptor block size")
        source.seek(block_size)
        first = source.read(block_size)
        if len(first) != block_size or first[:2] != b"PM":
            raise ValueError("media has no valid first APM entry")
        map_entries = struct.unpack_from(">I", first, 4)[0]
        if map_entries == 0 or map_entries > min(4096, size // block_size - 1):
            raise ValueError("APM entry count is zero or out of bounds")
        for index in range(1, map_entries + 1):
            source.seek(index * block_size)
            entry = source.read(block_size)
            if len(entry) != block_size or entry[:2] != b"PM":
                raise ValueError(f"APM entry {index} is truncated or malformed")
            if struct.unpack_from(">I", entry, 4)[0] != map_entries:
                raise ValueError(f"APM entry {index} has inconsistent map count")
            part_type = entry[48:80].split(b"\0", 1)[0]
            if part_type != b"Apple_HFS":
                continue
            start = struct.unpack_from(">I", entry, 8)[0]
            count = struct.unpack_from(">I", entry, 12)[0]
            if (count * block_size < 1024 + 512 or
                    start > size // block_size or
                    count > size // block_size - start):
                raise ValueError(f"Apple_HFS partition {index} is out of bounds")
            # HFS logical blocks are always 512 bytes.  Its primary MDB is
            # byte offset 1024 into the partition even when the containing
            # APM/DDM uses 2048-byte blocks.
            source.seek(start * block_size + 1024)
            mdb = source.read(512)
            if len(mdb) != 512 or mdb[:2] != b"BD":
                raise ValueError(f"Apple_HFS partition {index} has no classic HFS MDB")
            attributes = struct.unpack_from(">H", mdb, 10)[0]
            return {
                "partition": index,
                "apm_block_size": block_size,
                "start_block": start,
                "block_count": count,
                "attributes": attributes,
                "clean_unmounted": bool(attributes & HFS_VOLUME_UNMOUNTED),
            }
    raise ValueError("APM contains no Apple_HFS partition")


def lifecycle_slot_timeout(repair_readiness_seconds: float,
                           remaining_seconds: float) -> int:
    """Cover bounded process/VNC startup plus both semantic budgets."""
    return math.ceil(SACRIFICE_STARTUP_ALLOWANCE_SECONDS +
                     repair_readiness_seconds + remaining_seconds)


def lifecycle_readiness_exit_code(ready: bool, requested: bool) -> int:
    """Map an unobserved lifecycle boundary to the Truth Protocol status."""
    return 4 if requested and not ready else 0


RUN_EXCEPTION_FILE = "census-exception.txt"


def record_run_failure(runner: SlotRunner, exc: BaseException,
                       artifacts: Path) -> tuple[int, dict[str, object]]:
    """Turn an aborted census run into a recorded verdict, never a traceback (#1881).

    Technical: ``main()`` reaches this for any exception raised while the slot
    run is owned.  A ``LifecycleLeaseError`` goes to the shared
    ``classify_lease_refusal`` (#1879): identity loss (rollover,
    label/binary/rundir mismatch, foreign process tree, a lease that never
    bound) is ``FATAL-HARNESS`` and nothing of the run is read; a
    ``LifecycleLeaseExited`` from a live action on a guest that already exited
    is ``FAIL`` only when ``guest_exit_outcome`` re-proves the pinned lease and
    binds this run's own ``EXIT=``/``TIMED_OUT=``.  Any other exception -- the
    gate or VNC error a dead guest produces -- goes through
    ``SlotRunner.report_log`` (#1877), which settles a finished run the same
    way; its refusal is ``FATAL-HARNESS`` too.  Otherwise the run is ``FAIL``
    (exit 1, the status the uncaught exception used to produce).  Plain terms:
    a guest crash is a real result and gets a verdict line; a run we cannot
    prove is ours is never scored.

    Deliberate limits: this does not score the census predicates (an aborted
    run never reached them), does not explain why the guest exited, and never
    infers an outcome -- ``slot_exit=UNMEASURED`` means the wrapper had not yet
    exited (the guest may still be live) or printed no line naming this run.
    """
    def one_line(value: object) -> str:
        return " ".join(str(value).split())

    failure: dict[str, object] = {
        "verdict": "FAIL", "error_type": type(exc).__name__, "error": one_line(exc),
    }
    try:
        # Retained as evidence rather than printed: the console carries the
        # verdict, the file carries where in the census the run aborted.
        (artifacts / RUN_EXCEPTION_FILE).write_text("".join(
            traceback.format_exception(type(exc), exc, exc.__traceback__)))
        failure["exception_file"] = RUN_EXCEPTION_FILE
    except OSError as write_error:
        failure["exception_file"] = f"UNWRITTEN:{type(write_error).__name__}"
    if isinstance(exc, LifecycleLeaseError):
        # The shared classifier (#1879) the other slot runners use: identity
        # loss is FATAL-HARNESS without any wait or read; an Exited refusal
        # is FAIL only once guest_exit_outcome() re-proves the pinned lease
        # and binds this run's own EXIT= line, else FATAL-HARNESS.
        record = classify_lease_refusal(runner, exc)
        failure["verdict"] = record["verdict"]
        if record["verdict"] == "FAIL":
            failure["slot_outcome"] = record["slot_outcome"]
        else:
            reason = f"lifecycle lease refusal: {one_line(exc)}"
            if "guest_exit_refusal" in record:
                reason += f"; guest exit unproved: {one_line(record['guest_exit_refusal'])}"
            failure["reason"] = reason
    else:
        runner.report_log(failure)  # never raises; the log text is not needed here
        if failure["verdict"] == "INCONCLUSIVE":
            # report_log's non-scored refusal, spelled as HOW-WE-WORK's
            # FATAL-HARNESS so it cannot be read as a guest result.
            failure["verdict"] = "FATAL-HARNESS"
            failure["reason"] = one_line(failure.pop("lease_refusal"))
    outcome = failure.get("slot_outcome")
    fields = [f"verdict={failure['verdict']}"]
    if failure["verdict"] == "FAIL":
        if isinstance(outcome, dict):
            fields += [f"slot_exit={outcome['exit']}",
                       f"slot_timed_out={int(bool(outcome['timed_out']))}"]
        else:
            fields += ["slot_exit=UNMEASURED", "slot_timed_out=UNMEASURED"]
    fields += [f"error_type={failure['error_type']}",
               f"exception_file={failure['exception_file']}"]
    if "artifact_error" in failure:
        fields.append(f"artifact_error={one_line(failure['artifact_error'])}")
    # Free text last: it may itself contain '=' or spaces.
    if failure["verdict"] == "FATAL-HARNESS":
        fields.append(f"reason={failure['reason']} (after: {failure['error']})")
    else:
        fields.append(f"error={failure['error']}")
    print("RAGE128PS_RUN_VERDICT " + " ".join(fields), flush=True)
    relay_exit = outcome.get("relay_exit") if isinstance(outcome, dict) else None
    print(f"ARTIFACTS={artifacts} "
          f"EXIT={'UNMEASURED' if relay_exit is None else relay_exit}", flush=True)
    return (4 if failure["verdict"] == "FATAL-HARNESS" else 1), failure


def owned_media_released(runner: SlotRunner) -> tuple[bool, str]:
    """Whether the private games clone can no longer be in use by our run (#1890).

    Technical: ``main()``'s ``finally`` calls this after ``runner.terminate()``,
    which deliberately returns without signalling when the live lease cannot
    be re-proved ours (rollover, successor, lost identity).  Deleting the clone
    then could pull media from under a wrapper and emulator that are still
    running.  So removal needs positive proof that nothing of ours is left:
    * no relay was ever started; or
    * the relay has exited AND, when a lease was pinned, the pinned
      ``wrapper_pid`` and ``emu_pid`` are both absent from the process table
      (a zombie counts as exited, as in ``lifecycle_lease_identity``); or
    * the relay exited on its own (return code >= 0) and no lease was ever
      pinned: ``sheep boot``'s ``run_child`` returns only after ``wait()`` on
      its wrapper, so that wrapper has been reaped.
    A relay killed by a signal (``terminate()``'s SIGKILL fallback) does not
    prove its wrapper exited -- the orphan can still be tearing down its
    emulator -- which is why the pinned PIDs, not the relay, decide.
    Plain terms: the multi-gigabyte clone is deleted only when we can show our
    guest is gone; otherwise it is left in the temp dir and the reason printed.

    Deliberate limits: absence of the pinned PIDs is checked, never the current
    lease, so a rollover after our run ended does not block cleanup, and a
    reused PID only ever keeps the clone (the safe direction).  This does NOT
    establish that the guest shut down cleanly or that the clone is intact.
    It never raises.
    """
    proc = runner.proc
    if proc is None:
        return True, "no-relay-started"
    code = proc.poll()
    if code is None:
        return False, "relay-still-running"
    if runner.guard is None:
        if code >= 0:
            return True, "relay-exited-unbound"
        return False, f"relay-signalled-{-code}-lease-unbound"
    identity = runner.guard.identity
    try:
        # Via the module so the tests' controlled process table applies.
        processes = lifecycle_lease._host_processes()
    except Exception as exc:  # noqa: BLE001 -- an unreadable table keeps the clone
        return False, f"process-table-unreadable-{type(exc).__name__}"
    # Only a zombie (ps state Z: exited, awaiting wait()) counts as gone. #2277 replaced
    # run_newworld._is_zombie with _is_lease_exiting, which also matches an `E` (still
    # exiting) row; that process may still hold the disk clone open, so deleting the clone
    # on it would be unsafe. Plain terms: keep the clone until the emulator has truly exited.
    present = [
        f"{role}={pid}"
        for role, pid in (("wrapper", identity.wrapper_pid),
                          ("emulator", identity.emulator_pid))
        if (process := processes.get(pid)) is not None and
        not str(process.get("stat", "")).startswith("Z")
    ]
    if present:
        return False, "pinned-" + ",".join(present) + "-present"
    return True, "pinned-run-exited"


def capture_game_frame(vnc: Any, path: Path, kind: str, index: int,
                       started: float) -> dict[str, str] | None:
    """Capture and report guest-framebuffer telemetry without gating the run."""
    receipt = vnc.capture_joined(str(path)) if getattr(vnc, "joined_capture_enabled", False) else None
    if receipt is None:
        vnc.capture(str(path))
    else:
        # The server writes png_file into the sidecar after returning the live
        # receipt. Keep the in-memory copy equally attributable so the final
        # exact-hit summary never names verified evidence as <unknown>.
        receipt["png_file"] = path.name
    with Image.open(path) as source:
        frame = source.convert("RGB")
        pixels = frame.tobytes()
        nonblack = sum(
            pixels[offset] != 0 or pixels[offset + 1] != 0 or pixels[offset + 2] != 0
            for offset in range(0, len(pixels), 3)
        )
        total = frame.width * frame.height
        # Hash decoded pixels rather than PNG bytes so encoder metadata cannot
        # make an unchanged guest frame look different between captures.
        digest = hashlib.sha256()
        digest.update(frame.width.to_bytes(4, "big"))
        digest.update(frame.height.to_bytes(4, "big"))
        digest.update(pixels)
        # Excluding the Mac menu bar makes animation comparisons insensitive
        # to its clock. This is still an interior framebuffer metric, not a
        # claim that every retained pixel belongs to the game viewport.
        interior_y = 20 if frame.height > 20 else 0
        interior = frame.crop((0, interior_y, frame.width, frame.height))
        interior_pixels = interior.tobytes()
        interior_nonblack = sum(
            interior_pixels[offset] != 0 or
            interior_pixels[offset + 1] != 0 or
            interior_pixels[offset + 2] != 0
            for offset in range(0, len(interior_pixels), 3)
        )
        interior_total = interior.width * interior.height
        interior_digest = hashlib.sha256()
        interior_digest.update(interior.width.to_bytes(4, "big"))
        interior_digest.update(interior.height.to_bytes(4, "big"))
        interior_digest.update(interior_pixels)
    print(
        "RAGE128PS_GAME_FRAME "
        f"kind={kind} index={index} file={path.name} "
        f"elapsed_ms={int((time.monotonic() - started) * 1000)} "
        f"size={frame.width}x{frame.height} rgb_sha256={digest.hexdigest()} "
        f"nonblack={nonblack}/{total} nonblack_fraction={nonblack / total:.6f} "
        f"interior_y={interior_y} interior_rgb_sha256={interior_digest.hexdigest()} "
        f"interior_nonblack={interior_nonblack}/{interior_total} "
        f"interior_nonblack_fraction={interior_nonblack / interior_total:.6f}" +
        ("" if receipt is None else
         f" rfb_capture_nonce={receipt['capture_nonce']} "
         f"rfb_request={receipt['request']} "
         f"rfb_refresh_generation={receipt['refresh_generation']} "
         f"rfb_rgb_fnv1a64={receipt['rgb_fnv1a64']} "
         f"frame_lifecycle={receipt['lifecycle_lookup']}/"
         f"{receipt['lifecycle_status']} "
         f"frame_stage={receipt['lifecycle_stage_mask']}/"
         f"{receipt['lifecycle_stage_flags']}/"
         f"{receipt['lifecycle_stage_points']} "
         f"frame_copy={receipt['copy_serial']}/"
         f"{receipt['copy_packet_seq']}/"
         f"{receipt['target_packet_seq']}/"
         f"{receipt['target_generation']} "
         f"frame_copy_hash={receipt['post_copy_hash']}/"
         f"{receipt['scanout_hash']} "
         f"frame_receipt={receipt['receipt_sidecar']}"),
        flush=True,
    )
    return receipt


def capture_burst_frame(vnc: Vnc, path: Path, index: int,
                        started: float) -> dict[str, str] | None:
    """Capture one best-effort burst frame without turning telemetry into a gate."""
    try:
        return capture_game_frame(vnc, path, "burst", index, started)
    except LifecycleLeaseError:
        # #1890: best effort covers a slow or failed capture, never a lease
        # refusal.  LifecycleLeaseError subclasses RuntimeError, so without
        # this clause identity loss would print as a missed burst frame and
        # the census would keep driving a run it cannot prove is ours.
        raise
    except Exception as exc:
        detail = " ".join(str(exc).split())[:160]
        print(
            "RAGE128PS_GAME_FRAME "
            f"kind=burst index={index} file={path.name} "
            f"elapsed_ms={int((time.monotonic() - started) * 1000)} "
            f"error={type(exc).__name__}:{detail}",
            flush=True,
        )
        return None


def capture_frame_pacing(vnc: Vnc, artifacts: Path,
                         started: float, duration: float
                         ) -> tuple[list[dict[str, str]], bool]:
    """Measure changed scanout generations across one bounded viewport window.

    The refresh generation advances only when the validated ATI scanout bytes
    change. Two joined captures therefore bound every intervening generation
    without polling fast enough to perturb presentation. This is visible-frame
    cadence, not an invented guest or engine frame counter.
    """
    start_receipt = capture_game_frame(
        vnc, artifacts / "03-game-pacing-start.png", "pacing-start", 0, started)
    window_started = time.monotonic()
    time.sleep(max(0.0, window_started + duration - time.monotonic()))
    end_receipt = capture_game_frame(
        vnc, artifacts / "03-game-pacing-end.png", "pacing-end", 1, started)
    elapsed = time.monotonic() - window_started
    receipts = [item for item in (start_receipt, end_receipt) if item is not None]
    start_generation = 0
    end_generation = 0
    if start_receipt is not None and end_receipt is not None:
        try:
            start_generation = int(start_receipt["refresh_generation"])
            end_generation = int(end_receipt["refresh_generation"])
        except (KeyError, ValueError):
            start_generation = 0
            end_generation = 0
    monotonic = start_generation > 0 and end_generation >= start_generation
    generation_delta = end_generation - start_generation if monotonic else 0
    nonvacuous = monotonic and generation_delta > 0 and elapsed > 0.0
    updates_per_s = generation_delta / elapsed if nonvacuous else 0.0
    start_exact = bool(start_receipt and frame_receipt_unique_exact(start_receipt))
    end_exact = bool(end_receipt and frame_receipt_unique_exact(end_receipt))
    print(
        "RAGE128PS_FRAME_PACING "
        f"schema=1 boundary=deus-ex-viewport "
        f"requested_ms={int(duration * 1000)} elapsed_us={int(elapsed * 1000000)} "
        f"start_generation={start_generation} end_generation={end_generation} "
        f"generation_delta={generation_delta} updates_per_s={updates_per_s:.6f} "
        f"start_exact={int(start_exact)} end_exact={int(end_exact)} "
        f"monotonic={int(monotonic)} nonvacuous={int(nonvacuous)}",
        flush=True,
    )
    return receipts, nonvacuous


def capture_deus_ex_click_transition(vnc: Vnc, artifacts: Path,
                                     started: float, delay: float,
                                     transition_seconds: float = 1.0,
                                     compact: bool = False) -> list[dict[str, str]]:
    """Click the Deus Ex intro once and retain the immediate visual transition."""
    time.sleep(max(0.0, started + delay - time.monotonic()))
    capture_started = time.monotonic()
    print(
        "RAGE128PS_GAME_CLICK "
        f"requested_delay_ms={int(delay * 1000)} "
        f"actual_capture_start_ms={int((capture_started - started) * 1000)}",
        flush=True,
    )
    before = artifacts / "03-deus-ex-click-before.png"
    receipts = []
    receipt = capture_game_frame(vnc, before, "click-before", 0, started)
    if receipt is not None:
        receipts.append(receipt)
    with Image.open(before) as frame:
        center_x = frame.width // 2
        center_y = frame.height // 2

    # VNC injects synthetic host input through the authentic guest ADB path; it
    # does not mutate game or ATI state directly. Do this immediately after the
    # front-app gate so the bounded samples cannot race the later quit sequence.
    vnc.held_click(center_x, center_y, settle=3.0, hold=0.35)
    released = time.monotonic()
    # One changed frame proves the click-to-menu transition. The denser burst is
    # useful for transition archaeology, but made the normal hundreds-of-runs
    # loop pay for three byte-identical receipts before doing any game work.
    checkpoints = ([(0.2, "0200ms")] if compact else
                   [(0.2, "0200ms"), (0.5, "0500ms"), (1.0, "1000ms")])
    # The default stays short for iterative packet work. Stability arms can
    # request later whole-second frames without changing the click or silently
    # treating an entrance-animation phase as a settled rendering defect.
    for second in range(2, int(transition_seconds) + 1):
        checkpoints.append((float(second), f"{second:02d}s"))
    for index, (delay, label) in enumerate(checkpoints, start=1):
        time.sleep(max(0.0, released + delay - time.monotonic()))
        receipt = capture_game_frame(
            vnc,
            artifacts / f"03-deus-ex-click-after-{label}.png",
            "click-after", index, started,
        )
        if receipt is not None:
            receipts.append(receipt)
    return receipts


def deus_ex_modal_bracket_present(path: Path) -> bool:
    """Recognize the measured left bracket shared by Deus Ex menu modals."""
    with Image.open(path) as source:
        frame = source.convert("RGB")
        if frame.size != (640, 480):
            return False
        # Two independent authentic arms measured exactly 0 nonblack pixels in
        # this strip on the main menu and 873 on both Training dialogs. Keep a
        # wide lower bound: this proves modal geometry, not its text or owner.
        strip = frame.crop((170, 190, 190, 320))
        pixels = strip.tobytes()
        nonblack = sum(any(pixels[index:index + 3])
                       for index in range(0, len(pixels), 3))
        return nonblack >= 400


def deus_ex_exit_control_present(path: Path) -> bool:
    """Recognize the measured Exit control on the settled 640x480 main menu."""
    with Image.open(path) as source:
        frame = source.convert("RGB")
        if frame.size != (640, 480) or deus_ex_modal_bracket_present(path):
            return False
        # These deliberately wide bounds identify the complete bottom control
        # and its bright label. They reject loading/3D/black/modal frames, which
        # previously let a blind Up/Enter sequence exercise Training and then
        # mislabel that activity as a failed quit.
        control = frame.crop((196, 382, 452, 431))
        label = frame.crop((280, 390, 360, 420))
        control_pixels = control.tobytes()
        label_pixels = label.tobytes()
        nonblack = sum(any(control_pixels[index:index + 3])
                       for index in range(0, len(control_pixels), 3))
        light = sum(min(label_pixels[index:index + 3]) >= 160
                    for index in range(0, len(label_pixels), 3))
        return 4000 <= nonblack <= 9000 and 150 <= light <= 500


def emit_deus_ex_final_visual(path: Path) -> str:
    """Label the retained last frame without promoting pixels into a gate."""
    with Image.open(path) as source:
        frame = source.convert("RGB")
        pixels = frame.tobytes()
    nonblack = 0
    blue = 0
    for index in range(0, len(pixels), 3):
        red, green, value = pixels[index:index + 3]
        nonblack += int(bool(red or green or value))
        blue += int(value >= 128 and value >= red * 2 and value >= green * 2)
    if deus_ex_modal_bracket_present(path):
        state = "menu-modal"
    elif blue >= 100:
        state = "loading"
    elif nonblack < 1000:
        state = "mostly-black"
    else:
        state = "rendered"
    # This forces every arm to surface what its final PNG actually depicts.
    # It remains diagnostic: exact frame/GPU/CPU receipts decide causality.
    print(
        "RAGE128PS_FINAL_VISUAL "
        f"state={state} nonblack={nonblack} blue={blue} "
        f"file={path.name} gate=0",
        flush=True,
    )
    return state


def frame_nonblack_pixels(path: Path) -> int:
    """Count visible RGB pixels without assigning semantic meaning to them."""
    with Image.open(path) as source:
        pixels = source.convert("RGB").tobytes()
    return sum(any(pixels[index:index + 3])
               for index in range(0, len(pixels), 3))


# The blue "LOADING" label of the ION STORM loading screen sits inside this
# box (x0, y0, x1, y1, inclusive) at 640x480. Measured on G3D-E1 frames: every
# loading frame has 1,137-1,418 qualifying blue pixels here, every training
# world frame has 0 (the HUD's blue transmission icon is outside the box).
DEUS_EX_LOADING_LABEL_BOX = (230, 215, 410, 260)
DEUS_EX_LOADING_LABEL_MIN_BLUE = 300


def deus_ex_loading_label_blue(path: Path) -> int:
    """Count saturated-blue pixels inside the LOADING label box."""
    x0, y0, x1, y1 = DEUS_EX_LOADING_LABEL_BOX
    with Image.open(path) as source:
        frame = source.convert("RGB")
        if frame.size != (640, 480):
            return 0
        region = frame.crop((x0, y0, x1 + 1, y1 + 1)).tobytes()
    blue = 0
    for index in range(0, len(region), 3):
        red, green, value = region[index:index + 3]
        blue += int(value >= 128 and value >= red * 2 and value >= green * 2)
    return blue


def deus_ex_training_world_ready(*, exact: bool, nonblank: int,
                                 loading_blue: int) -> bool:
    """Decide whether a polled frame is the training world, not loading.

    Nonblank pixels alone are not enough. Once guest texture uploads execute
    (NS_M18_RAGE128PS_GENERAL_UPLOAD), the textured ION STORM loading logo has
    about 31k nonblank pixels. That crossed the old 10k threshold, so the
    movement segment was scored against the loading screen (G3D-E1 boot 6).
    This does not establish that the world is rendered correctly. It only
    keeps the gate from starting before gameplay is loaded.
    """
    return (exact and nonblank >= 10000 and
            loading_blue < DEUS_EX_LOADING_LABEL_MIN_BLUE)


def deus_ex_gameplay_result_valid(*, input_trace: bool, exact_scored: int,
                                  scored_frames: int, all_nonblank: bool,
                                  all_counter_delta: bool, all_changed: bool,
                                  distinct_hashes: int) -> bool:
    """Apply the bounded training-gameplay acceptance contract."""
    # A single animated frame cannot stand in for the full movement segment.
    # Requiring all six scored frames to change prevents a transient render from
    # being promoted into the sustained-gameplay result promised by this gate.
    return (input_trace and scored_frames == 6 and exact_scored >= 2 and
            all_nonblank and all_counter_delta and all_changed and
            distinct_hashes >= 2)


def capture_deus_ex_training_gameplay(
        runner: SlotRunner, vnc: Vnc, artifacts: Path,
        started: float) -> tuple[list[dict[str, str]], bool]:
    """Find the authentic training wait, then score bounded movement input.

    The loading transition is mostly blank, while the later training world is
    nonblank and continuously changing.  Require that visual transition plus
    an exact receipt instead of the old blind Start-Game click.  Input transport
    and frame liveness are reported independently: their coexistence does not
    prove that a particular framebuffer delta is avatar motion, and the visibly
    corrupt 3D raster is not called correct.
    """
    receipts: list[dict[str, str]] = []
    deadline = time.monotonic() + DEUS_EX_GAMEPLAY_READY_TIMEOUT_SECONDS
    ready: dict[str, str] | None = None
    poll = 0
    while time.monotonic() < deadline:
        path = artifacts / f"05-deus-ex-training-ready-{poll:02d}.png"
        receipt = capture_game_frame(
            vnc, path, "training-gameplay-ready", poll, started)
        if receipt is not None:
            receipts.append(receipt)
        nonblank = frame_nonblack_pixels(path)
        loading_blue = deus_ex_loading_label_blue(path)
        exact = bool(receipt and frame_receipt_unique_exact(receipt))
        world = deus_ex_training_world_ready(
            exact=exact, nonblank=nonblank, loading_blue=loading_blue)
        print(
            "RAGE128PS_GAMEPLAY_READY "
            f"poll={poll} exact={int(exact)} world={int(world)} "
            f"nonblank={nonblank} loading_blue={loading_blue} "
            f"generation={receipt.get('refresh_generation', 'MISSING') if receipt else 'MISSING'}",
            flush=True,
        )
        if world:
            ready = receipt
            break
        poll += 1
        time.sleep(DEUS_EX_GAMEPLAY_POLL_SECONDS)

    if ready is None:
        print("RAGE128PS_GAMEPLAY entered=UNKNOWN reason=no-exact-world pass=0",
              flush=True)
        return receipts, False

    segment_started = time.monotonic()
    distinct_hashes = {ready["rgb_fnv1a64"]}
    all_changed = True
    exact_scored = 0
    all_nonblank = True
    all_counter_delta = True
    all_input_trace = True
    movement_keys = ("w", "d", "w", "a", "w", "d")
    previous_scored = ready
    for index, key in enumerate(movement_keys, start=1):
        due = segment_started + ((index - 1) *
                                 DEUS_EX_GAMEPLAY_INPUT_INTERVAL_SECONDS)
        time.sleep(max(0.0, due - time.monotonic()))
        before = previous_scored
        since = drive._nlines(runner)
        vnc.key_down(key)
        try:
            time.sleep(1.0)
        finally:
            vnc.key_up(key)
        receipt: dict[str, str] | None = None
        path: Path | None = None
        attempts = 0
        for attempt in range(1, DEUS_EX_GAMEPLAY_EXACT_ATTEMPTS + 1):
            attempts = attempt
            path = artifacts / (
                f"05-deus-ex-training-gameplay-{index:02d}-attempt-{attempt}.png")
            candidate = capture_game_frame(
                vnc, path, "training-gameplay-input", index, started)
            if candidate is not None:
                receipts.append(candidate)
                receipt = candidate
            if candidate and frame_receipt_unique_exact(candidate):
                break
            time.sleep(FRAME_COVERAGE_INTERVAL_SECONDS)
        exact = bool(receipt and frame_receipt_unique_exact(receipt))
        if path is None:
            raise RuntimeError("gameplay exact-attempt loop did not execute")
        # Rendering can delay trace-log publication beyond the key-up call.
        # Check only after the bounded receipt attempts, while retaining the
        # pre-input line cursor so earlier launch keys cannot satisfy this row.
        down = await_log_since(
            runner, since, f"[input] VNC key down sdl=0x{ord(key):x}", 2.0)
        up = await_log_since(
            runner, since, f"[input] VNC key up sdl=0x{ord(key):x}", 2.0)
        input_trace = down and up
        all_input_trace = all_input_trace and input_trace
        nonblank = frame_nonblack_pixels(path)
        changed = bool(
            receipt and before and
            receipt.get("rgb_fnv1a64") != before.get("rgb_fnv1a64"))
        exact_scored += int(exact)
        all_nonblank = all_nonblank and nonblank >= 10000
        all_changed = all_changed and changed
        if receipt:
            distinct_hashes.add(receipt.get("rgb_fnv1a64", ""))
        counter_delta = emit_action_counter_delta(
            f"training-gameplay-{key}-{index}", before, receipt)
        all_counter_delta = all_counter_delta and counter_delta
        if receipt is not None:
            previous_scored = receipt
        print(
            "RAGE128PS_GAMEPLAY_INPUT "
            f"index={index} key={key} trace={int(input_trace)} "
            f"attempts={attempts} exact={int(exact)} "
            f"changed={int(changed)} nonblank={nonblank}",
            flush=True,
        )

    time.sleep(max(0.0, segment_started + DEUS_EX_GAMEPLAY_SEGMENT_SECONDS -
                       time.monotonic()))
    valid = deus_ex_gameplay_result_valid(
        input_trace=all_input_trace,
        exact_scored=exact_scored,
        scored_frames=len(movement_keys),
        all_nonblank=all_nonblank,
        all_counter_delta=all_counter_delta,
        all_changed=all_changed,
        distinct_hashes=len(distinct_hashes),
    )
    print(
        "RAGE128PS_GAMEPLAY "
        f"entered=1 seconds={int(DEUS_EX_GAMEPLAY_SEGMENT_SECONDS)} "
        f"inputs={len(movement_keys)} input_trace={int(all_input_trace)} "
        f"exact={exact_scored}/{len(movement_keys)} "
        f"nonblank={int(all_nonblank)} counters={int(all_counter_delta)} "
        f"changed={int(all_changed)} "
        f"distinct={len(distinct_hashes)} pass={int(valid)}",
        flush=True,
    )
    return receipts, valid


def capture_deus_ex_menu_action(vnc: Vnc, artifacts: Path, started: float,
                                action: str,
                                io_sampler: Rage128PsIoSampler,
                                compact: bool = False,
                                probe_loading_escape: bool = False) -> list[dict[str, str]]:
    """Exercise one default-selected Deus Ex menu action after it settles."""
    before = artifacts / f"04-deus-ex-{action}-before.png"
    receipts: list[dict[str, str]] = []
    receipt = capture_game_frame(vnc, before, "menu-action-before", 0, started)
    if receipt is not None:
        receipts.append(receipt)
    # This settled viewport closes the positive-control interval that begins at
    # Finder. Later optical-zero deltas are claims only if this launch interval
    # first proves that successful ATAPI block counters really advanced.
    io_sampler.sample("pre-game-viewport")
    with Image.open(before) as frame:
        if frame.size != (640, 480):
            raise RuntimeError("Deus Ex menu action is licensed only at measured 640x480")
    if action not in ("new-game", "training"):
        raise RuntimeError(f"unsupported Deus Ex menu action: {action}")
    training_flow = action == "training"
    if training_flow:
        # The intro-dismiss click leaves the pointer over Training at the only
        # licensed 640x480 viewport, but Enter does not activate that hover on
        # the first dispatch. Click the measured button itself so the following
        # two retained frames really are Training Mission and Important Note;
        # otherwise the harness waits forever at OK and forges a loading wall.
        vnc.click_when_converged(320, 238, settle=3.0)
        activation_probe = artifacts / "04-deus-ex-training-activation-probe.png"
        activation_receipt = capture_game_frame(
            vnc, activation_probe, "training-activation-probe", 0, started)
        if activation_receipt is not None:
            receipts.append(activation_receipt)
        if not deus_ex_modal_bracket_present(activation_probe):
            # This game's RAVE loop can use the click only to establish hover.
            # Enter is then licensed by the measured Training selection, and
            # the first checkpoint below must prove the resulting modal.
            vnc.key("enter")
    else:
        # New Game is the menu's keyboard default. Enter exercises that state
        # directly without adding an unrelated pointer-convergence dependency.
        vnc.key("enter")
    released = time.monotonic()
    checkpoints = [(0.5, "0500ms"), (2.0, "02s"), (5.0, "05s")]
    if action == "training" and not compact:
        checkpoints.extend(((15.0, "15s"), (30.0, "30s"),
                            (60.0, "60s"), (90.0, "90s"),
                            (120.0, "120s")))
    for index, (delay, label) in enumerate(checkpoints, start=1):
        time.sleep(max(0.0, released + delay - time.monotonic()))
        receipt = capture_game_frame(
            vnc, artifacts / f"04-deus-ex-{action}-after-{label}.png",
            "menu-action-after", index, started)
        if receipt is not None:
            receipts.append(receipt)
        if training_flow:
            io_sampler.sample(f"training-{label}")
        if training_flow and index == 1:
            # Training opens the observed Training Mission confirmation;
            # its default bright selection is Yes. Capture that positive control
            # before the second Enter, then measure loading/gameplay from here.
            if not deus_ex_modal_bracket_present(
                    artifacts / f"04-deus-ex-{action}-after-{label}.png"):
                raise RuntimeError("Training Mission modal did not appear")
            vnc.key("enter")
            released = time.monotonic()
        elif training_flow and index == 2:
            # The Yes path presents a second observed Important Note modal
            # before loading. Preserve its 2-second frame as the positive
            # control, then accept the sole/default OK button with Enter.
            if not deus_ex_modal_bracket_present(
                    artifacts / f"04-deus-ex-{action}-after-{label}.png"):
                raise RuntimeError("Important Note modal did not appear")
            vnc.key("enter")
            released = time.monotonic()
        elif training_flow and index == 3 and deus_ex_modal_bracket_present(
                artifacts / f"04-deus-ex-{action}-after-{label}.png"):
            raise RuntimeError("Important Note remained after its OK action")
    if action == "training":
        # The third receipt is the observed LOADING transition. Do not invent a
        # Start Game click or call this gameplay: the earlier coordinate arm
        # clicked the loading screen itself and could only manufacture progress.
        print("RAGE128PS_GAMEPLAY entered=UNKNOWN "
              "evidence=training-loading-transition-only", flush=True)
        if probe_loading_escape:
            # This is a diagnostic input, not a recovery: a changed receipt
            # proves the live game returned to an event-responsive menu, while
            # an unchanged receipt leaves the lower wait/fault path open.
            before_escape = receipts[-1] if receipts else None
            vnc.key("esc")
            receipt = capture_game_frame(
                vnc, artifacts / "05-deus-ex-training-after-escape-0000ms.png",
                "loading-escape-after", 1, started)
            if receipt is not None:
                receipts.append(receipt)
            emit_action_counter_delta(
                "loading-escape-immediate", before_escape, receipt)
            # The same-stream immediate cut proves the host injection boundary,
            # but the guest consumes ADB input asynchronously. Keep one bounded
            # delayed cut so a zero cannot be mistaken for no guest response.
            time.sleep(0.5)
            delayed_receipt = capture_game_frame(
                vnc, artifacts / "05-deus-ex-training-after-escape-0500ms.png",
                "loading-escape-after", 2, started)
            if delayed_receipt is not None:
                receipts.append(delayed_receipt)
            emit_action_counter_delta(
                "loading-escape-0500ms", before_escape, delayed_receipt)
    return receipts


def emit_action_counter_delta(action: str, before: dict[str, str] | None,
                              after: dict[str, str] | None) -> bool:
    """Report one causally bracketed live sink/copy delta, or fail closed."""
    if before is None or after is None:
        print(f"RAGE128PS_ACTION_COUNTER_DELTA action={action} valid=0 "
              "reason=missing-receipt", flush=True)
        return False
    try:
        if before["counter_snapshot"] != "1" or after["counter_snapshot"] != "1":
            raise ValueError("counter snapshot control did not fire")
        before_sink = tuple(int(value) for value in before["counter_sink"].split(","))
        after_sink = tuple(int(value) for value in after["counter_sink"].split(","))
        before_reasons = tuple(
            int(value) for value in before["counter_reasons"].split(","))
        after_reasons = tuple(
            int(value) for value in after["counter_reasons"].split(","))
        before_copy = tuple(int(value) for value in before["counter_copy"].split(","))
        after_copy = tuple(int(value) for value in after["counter_copy"].split(","))
        if (len(before_sink) != 5 or len(after_sink) != 5 or
                len(before_reasons) != len(RAGE128PS_SINK_REASON_NAMES) or
                len(after_reasons) != len(RAGE128PS_SINK_REASON_NAMES) or
                len(before_copy) != 3 or len(after_copy) != 3):
            raise ValueError("counter snapshot shape changed")
        sink = tuple(end - start for start, end in zip(before_sink, after_sink))
        reasons = tuple(end - start for start, end in zip(before_reasons, after_reasons))
        copy = tuple(end - start for start, end in zip(before_copy, after_copy))
        nonnegative = all(value >= 0 for value in sink + reasons + copy)
        # sink=(entered,calls,accepted,rejected,reason_sum), while every copy
        # callback is classified once as invalid or published.
        conserved = (nonnegative and sink[1] == sink[2] + sink[3] and
                     sink[3] == sink[4] == sum(reasons) and
                     copy[0] == copy[1] + copy[2])
    except (KeyError, ValueError) as exc:
        print(f"RAGE128PS_ACTION_COUNTER_DELTA action={action} valid=0 "
              f"reason={type(exc).__name__}:{exc}", flush=True)
        return False
    reason_text = ",".join(
        f"{name}:{value}" for name, value in zip(RAGE128PS_SINK_REASON_NAMES, reasons))
    print(
        "RAGE128PS_ACTION_COUNTER_DELTA "
        f"action={action} valid=1 entered={sink[0]} calls={sink[1]} "
        f"accepted={sink[2]} rejected={sink[3]} reason_sum={sink[4]} "
        f"reasons={{{reason_text}}} "
        f"copy={copy[0]},{copy[1]},{copy[2]} conserve={int(conserved)}",
        flush=True,
    )
    return conserved


def await_deus_ex_viewport(vnc: Vnc, artifacts: Path,
                           timeout: float = 90.0) -> None:
    """Wait until the asynchronous package launch has replaced Finder."""
    from PIL import Image

    deadline = time.monotonic() + timeout
    probe = artifacts / "03-deus-ex-viewport-gate.png"
    attempts = 0
    while time.monotonic() < deadline:
        attempts += 1
        vnc.capture(str(probe))
        frame = finder_visual.analyze_finder_frame(probe)
        image = Image.open(probe).convert("RGB")
        band_height = min(20, image.height)
        pixels = [image.getpixel((x, y))
                  for y in range(band_height) for x in range(image.width)]
        dark = sum(max(pixel) <= 32 for pixel in pixels)
        dark_fraction = dark / len(pixels) if pixels else 0.0
        if dark_fraction >= 0.90:
            print(
                "RAGE128PS_GAME_VIEWPORT "
                f"ready=1 attempts={attempts} dark_band={dark_fraction:.6f} "
                f"digest={frame.pixel_digest}",
                flush=True,
            )
            return
        time.sleep(0.5)
    # A frontmost Deus Ex process can coexist with its Finder folder for several
    # seconds. Treat that as not launched rather than clicking the app icon and
    # reporting an attractive but irrelevant zero-3D run.
    raise RuntimeError("Deus Ex viewport did not replace Finder")


def seed_deus_ex_rave(media: Path, run_root: Path) -> None:
    """Choose RAVE and bind authentic app exit on the disposable clone."""
    hfs_home = run_root / "hfs-state"
    hfs_home.mkdir()
    config = run_root / "DeusEx.ini"
    env = dict(os.environ, HOME=str(hfs_home))
    subprocess.run(["hmount", str(media), "2"], env=env,
                   check=True, stdout=subprocess.DEVNULL)
    subprocess.run(["hcopy", "-t", ":Deus Ex:DeusEx.ini", str(config)],
                   env=env, check=True)
    text = config.read_text(encoding="mac_roman")
    first_run_key = "FirstRun=0"
    game_key = "GameRenderDevice=GlideDrv.GlideRenderDevice"
    render_key = "RenderDevice=GlideDrv.GlideRenderDevice"
    lines = text.splitlines()
    seeded_first_run = "FirstRun=400"
    seeded_game = "GameRenderDevice=RaveDrv.RaveRenderDevice"
    seeded_render = "RenderDevice=RaveDrv.RaveRenderDevice"
    pristine = (lines.count(first_run_key) == 1 and
                lines.count(game_key) == 1 and lines.count(render_key) == 1)
    seeded = (lines.count(seeded_first_run) == 1 and
              lines.count(seeded_game) == 1 and
              lines.count(seeded_render) == 1)
    if not pristine and not seeded:
        raise RuntimeError("Deus Ex renderer keys do not match the installed oracle")
    if pristine:
        lines = [
            seeded_first_run if line == first_run_key else
            seeded_game if line == game_key else
            seeded_render if line == render_key else line
            for line in lines
        ]
        text = "\n".join(lines) + "\n"
        config.write_text(text, encoding="mac_roman")
        # This Unreal build reports version 400 in DeusEx.log. Its FirstRun=0 is
        # a sentinel that opens the custom chooser, not a disabled boolean.
        subprocess.run(["hcopy", "-t", str(config),
                        ":Deus Ex:DeusEx.ini"], env=env, check=True)

    user = run_root / "User.ini"
    subprocess.run(["hcopy", "-t", ":Deus Ex:User.ini", str(user)],
                   env=env, check=True)
    user_lines = user.read_text(encoding="mac_roman").splitlines()
    source_exit_key = "F12=ActivateAugmentation 9"
    seeded_exit_key = "F12=exit"
    if user_lines.count(source_exit_key) == 1:
        user_lines = [seeded_exit_key if line == source_exit_key else line
                      for line in user_lines]
        user.write_text("\n".join(user_lines) + "\n", encoding="mac_roman")
        subprocess.run(["hcopy", "-t", str(user), ":Deus Ex:User.ini"],
                       env=env, check=True)
    elif user_lines.count(seeded_exit_key) != 1:
        raise RuntimeError("Deus Ex F12 binding does not match installed oracle")
    # This modifies only the private test clone. F12 remains ordinary guest
    # input and invokes Unreal's native `exit`; Finder return is still observed
    # independently, so the binding cannot manufacture an application exit.
    subprocess.run(["humount"], env=env, check=False,
                   stdout=subprocess.DEVNULL)


def stage_deus_ex_training_maps(media: Path, optical: Path,
                                run_root: Path) -> None:
    """Install the retail training maps on only the disposable game clone.

    The shared installed image deliberately has an empty Maps directory and
    normally streams maps from the retail CD. This explicit A/B separates that
    media path from the 3D pipeline without inventing content: hcopy preserves
    each disc file's MacBinary type/creator metadata and the logged SHA-256
    identifies the exact bytes placed on the private clone.
    """
    hfs_home = run_root / "hfs-training-state"
    hfs_home.mkdir()
    staging = run_root / "training-maps"
    staging.mkdir()
    env = dict(os.environ, HOME=str(hfs_home))
    subprocess.run(["hmount", str(optical), "1"], env=env, check=True,
                   stdout=subprocess.DEVNULL)
    try:
        for name in DEUS_EX_TRAINING_MAPS:
            local = staging / f"{name}.bin"
            subprocess.run(["hcopy", "-m", f":Maps:{name}", str(local)],
                           env=env, check=True)
    finally:
        subprocess.run(["humount"], env=env, check=False,
                       stdout=subprocess.DEVNULL)

    subprocess.run(["hmount", str(media), "2"], env=env, check=True,
                   stdout=subprocess.DEVNULL)
    try:
        for name in DEUS_EX_TRAINING_MAPS:
            local = staging / f"{name}.bin"
            subprocess.run(["hcopy", "-m", str(local), ":Deus Ex:Maps:"],
                           env=env, check=True)
            print(
                "RAGE128PS_TRAINING_MAP "
                f"name={name} macbinary_sha256={sha256(local)}",
                flush=True,
            )
    finally:
        subprocess.run(["humount"], env=env, check=False,
                       stdout=subprocess.DEVNULL)


def stage_deus_ex_retail_assets(media: Path, optical: Path,
                                run_root: Path) -> None:
    """Place the retail Maps and Textures trees on only the private clone.

    The minimal installed oracle normally streams both trees from CD, but the
    current ATAPI run reads only 31 blocks and never reaches character setup.
    This explicit full-install treatment preserves every MacBinary fork and
    records a deterministic tree digest. The optical device remains attached
    for authentication/system files, so this does not isolate CD traffic.
    """
    hfs_home = run_root / "hfs-retail-state"
    hfs_home.mkdir()
    staging = run_root / "retail-assets"
    staging.mkdir()
    env = dict(os.environ, HOME=str(hfs_home))
    subprocess.run(["hmount", str(optical), "1"], env=env, check=True,
                   stdout=subprocess.DEVNULL)
    try:
        for directory in ("Maps", "Textures"):
            local_dir = staging / directory
            local_dir.mkdir()
            subprocess.run(["hcopy", "-m", f":{directory}:*",
                            str(local_dir)], env=env, check=True)
    finally:
        subprocess.run(["humount"], env=env, check=False,
                       stdout=subprocess.DEVNULL)

    subprocess.run(["hmount", str(media), "2"], env=env, check=True,
                   stdout=subprocess.DEVNULL)
    try:
        for directory in ("Maps", "Textures"):
            files = sorted((staging / directory).iterdir(),
                           key=lambda item: item.name.casefold())
            if not files:
                raise RuntimeError(f"retail {directory} extraction was empty")
            subprocess.run(
                ["hcopy", "-m", *map(str, files), f":Deus Ex:{directory}:"],
                env=env, check=True,
            )
            tree_hash = hashlib.sha256()
            total = 0
            for item in files:
                payload = item.read_bytes()
                encoded_name = item.name.encode("utf-8")
                tree_hash.update(len(encoded_name).to_bytes(4, "big"))
                tree_hash.update(encoded_name)
                tree_hash.update(len(payload).to_bytes(8, "big"))
                tree_hash.update(payload)
                total += len(payload)
            print(
                "RAGE128PS_RETAIL_ASSETS "
                f"directory={directory} files={len(files)} bytes={total} "
                f"tree_sha256={tree_hash.hexdigest()}",
                flush=True,
            )
    finally:
        subprocess.run(["humount"], env=env, check=False,
                       stdout=subprocess.DEVNULL)

def await_finder_window_identity(dump_dir: Path, title: str,
                                 timeout: float,
                                 expected_ptr: str | None = None) -> uidump.Snapshot:
    """Require one exact, unobstructed Finder window from a fresh UI nonce."""
    deadline = time.monotonic() + timeout
    last = "no snapshot"
    while time.monotonic() < deadline:
        remaining = deadline - time.monotonic()
        # A fixed five-second inner request repeatedly failed under diagnostic
        # scale 6 even though the caller had correctly granted 30 seconds.
        # Divide the full semantic budget into up to three nonce attempts: one
        # slow/missed dump remains retryable, while no request can escape the
        # caller's bounded deadline.
        snapshot_timeout = min(remaining, max(5.0, timeout / 3.0))
        try:
            snap = uidump.snapshot(
                str(dump_dir), timeout=snapshot_timeout)
        except TimeoutError as exc:
            last = str(exc)
            if time.monotonic() >= deadline:
                break
            continue
        front = snap.front_window()
        visible_dialogs = [window for window in snap.windows
                           if window.is_dialog and window.visible]
        front_ptr = None if front is None else front._d.get("ptr")
        if (not snap.modal_active and not visible_dialogs and front is not None and
                not front.is_dialog and front.active and front.visible and
                not front.collapsed and not front.suspect and front.title == title):
            if expected_ptr is None or front_ptr == expected_ptr:
                return snap
        last = (
            f"front={None if front is None else front.title!r} "
            f"front_ptr={front_ptr!r} expected_ptr={expected_ptr!r} "
            f"front_dialog={int(bool(front and front.is_dialog))} "
            f"modal={int(snap.modal_active)} visible_dialogs={len(visible_dialogs)}")
        time.sleep(0.2)
    raise RuntimeError(f"Finder window identity {title!r} not authenticated: {last}")


def recover_finder_parent(runner: SlotRunner, vnc: Vnc, dump_dir: Path,
                          parent_title: str, timeout_scale: float,
                          max_closes: int = 12) -> None:
    """Unwind proven wrong Finder windows without acknowledging any dialog."""
    def require_finder_owner(context: str) -> None:
        lines = (runner.log_text().splitlines()
                 if hasattr(runner, "log_text") else [])
        app_events = [observe.parse_app(line) for line in lines]
        app_events = [event for event in app_events if event is not None]
        if not app_events or app_events[-1].app == "Finder":
            return
        # READY can be followed by the authentic FBC Indexing Scheduler while
        # newly mounted media is catalogued. It owns no Finder window, so a
        # guessed Command-W would target the wrong process. Wait for a fresh
        # Finder hand-back before inspecting or sending any Finder key. Repeat
        # this check immediately before every key because FBC can transiently
        # retake ownership after an earlier window snapshot.
        transient = app_events[-1].app
        if drive._await_since(
                runner, len(lines),
                lambda event: event.app == "Finder" and not event.modal,
                90.0 * timeout_scale,
                f"Finder ownership before {context}") is None:
            raise RuntimeError(
                f"Finder did not return from {transient!r} before {context}")

    for close_attempt in range(max_closes + 1):
        require_finder_owner("navigation snapshot")
        # FBC/media indexing can delay the diagnostic dump handler even after
        # Finder has authentically returned. Preserve the exact nonce/window
        # checks while granting the same bounded slow-guest allowance used by
        # the surrounding parent-identity gate.
        snap = uidump.snapshot(str(dump_dir), timeout=30.0 * timeout_scale)
        front = snap.front_window()
        if (snap.modal_active or front is None or front.is_dialog or
                any(window.is_dialog and window.visible for window in snap.windows)):
            raise RuntimeError(
                "Finder navigation encountered a dialog; refusing blind recovery input")
        if front.title == parent_title:
            await_finder_window_identity(
                dump_dir, parent_title, 90.0 * timeout_scale)
            require_finder_owner("selection cancel")
            vnc.key("esc")
            time.sleep(0.6)
            return
        if close_attempt == max_closes:
            break
        require_finder_owner(f"wrong-window close {close_attempt + 1}")
        since = drive._nlines(runner)
        vnc.key("super-w")
        vnc.key_up("meta")
        if drive._await_since(
                runner, since,
                lambda event: event.app == "Finder" and not event.modal,
                5.0 * timeout_scale,
                f"Finder closed wrong window {close_attempt + 1}") is None:
            # Finder may consume Command-W without publishing an APP row, or
            # defer it while the optical window is still populating. Neither
            # licenses another blind key. Re-enter the bounded loop, recheck
            # Finder ownership, and obtain a fresh nonce/window identity before
            # deciding whether the parent returned or this exact window needs
            # another close attempt.
            continue
    raise RuntimeError(
        f"Finder did not recover parent window {parent_title!r} after "
        f"{max_closes} authenticated closes")


def open_selected(runner: SlotRunner, vnc: Vnc, dump_dir: Path, name: str,
                  settle: float = 2.0, expect_finder: bool = True,
                  timeout_scale: float = 1.0,
                  parent_title: str = "Desktop",
                  parent_window_ptr: str | None = None) -> uidump.Snapshot | None:
    for attempt in range(3 if expect_finder else 1):
        if attempt:
            recover_finder_parent(
                runner, vnc, dump_dir, parent_title, timeout_scale)
        else:
            # Spotlight's FBC Indexing Scheduler can transiently own the menu
            # bar after READY while newly mounted volumes are indexed. Wait for
            # the authentic Finder parent to return; typing during that interval
            # either vanishes or selects an unrelated optical item. An exact
            # retained WindowPtr remains a short fail-closed check because a
            # same-title replacement must never be accepted.
            parent_timeout = 5.0 if parent_window_ptr is not None else 90.0
            try:
                await_finder_window_identity(
                    dump_dir, parent_title, parent_timeout * timeout_scale,
                    expected_ptr=parent_window_ptr)
            except RuntimeError:
                # A mounted CD window (the Sacrifice disc) can auto-open over
                # the Desktop after READY (G3D-E1 b4b, G3D-E2 e2-1). Only the
                # unretained Desktop parent may be recovered: it goes through
                # the same authenticated, dialog-refusing close loop as later
                # attempts. A retained WindowPtr mismatch still fails closed.
                if parent_window_ptr is not None:
                    raise
                recover_finder_parent(
                    runner, vnc, dump_dir, parent_title, timeout_scale)
        since = drive._nlines(runner)
        vnc.type_text(name, delay=0.06)
        # Finder resolves type-to-select asynchronously over ADB. Opening after
        # the last key was delivered intermittently reused the previous icon,
        # making a sound Ps boot look like a game/driver failure.
        # Generated JIT profiling counters slow guest-side Finder key handling.
        # Scale this delivery allowance with the same declared control factor as
        # the title gate; otherwise the harness can send Command-O while Finder
        # has only consumed a prefix and manufacture a pre-game timeout.
        time.sleep(2.0 * timeout_scale)
        # Mounted installers can auto-open a same-title ``Sacrifice`` window
        # after the installed folder was authenticated. Recheck the exact
        # WindowPtr immediately before Open so an optical EULA cannot inherit
        # the selection and masquerade as the installed application path.
        try:
            await_finder_window_identity(
                dump_dir, parent_title, 5.0 * timeout_scale,
                expected_ptr=parent_window_ptr)
        except RuntimeError:
            # A mounted optical volume may auto-open while Finder is selecting
            # an outer folder. That replacement is recoverable only before an
            # ordinary Finder-folder open: send no Open key and let the next
            # attempt authenticate/close it. The final application launch is
            # bound to an exact retained WindowPtr and remains fail-closed.
            if expect_finder and parent_window_ptr is None:
                continue
            raise
        vnc.key("super-o")
        # vncdotool normally releases Meta, but an interrupted composite can
        # leave it asserted and turn later text into shortcuts.
        vnc.key_up("meta")
        if not expect_finder:
            time.sleep(settle)
            return None
        opened = drive._await_since(
            runner, since,
            lambda event: (event.app == "Finder" and not event.modal and
                           event.title == name),
            10.0 * timeout_scale,
            f"Finder opened {name} attempt {attempt + 1}") is not None
        if opened:
            try:
                opened_snap = await_finder_window_identity(
                    dump_dir, name, 5.0 * timeout_scale)
            except RuntimeError:
                opened = False
        if opened:
            time.sleep(settle)
            return opened_snap
        time.sleep(1.0)
    raise RuntimeError(f"Finder did not open {name!r}")


def close_sacrifice_optical_autowindow(
        runner: SlotRunner, vnc: Vnc, dump_dir: Path,
        timeout_scale: float) -> bool:
    """Close the retail CD window before selecting the installed game path.

    The Sacrifice CD opens a Finder window named ``Sacrifice`` shortly after
    the settled Desktop. At this point the harness has not opened E2E Games, so
    that fresh same-title window can only be the attached optical launch root.
    """
    since = drive._nlines(runner)
    appeared = drive._await_since(
        runner, since,
        lambda event: (event.app == "Finder" and not event.modal and
                       event.title == "Sacrifice"),
        120.0 * timeout_scale,
        "Sacrifice optical auto-window",
    ) is not None
    if not appeared:
        print(
            "RAGE128PS_SACRIFICE_OPTICAL_WINDOW appeared=0 closed=0 "
            "input=none verdict=NOT-OBSERVED",
            flush=True,
        )
        return False
    closed = 0
    while True:
        await_finder_window_identity(
            dump_dir, "Sacrifice", 120.0 * timeout_scale)
        recover_finder_parent(
            runner, vnc, dump_dir, "Desktop", timeout_scale)
        closed += 1
        await_finder_window_identity(
            dump_dir, "Desktop", 30.0 * timeout_scale)
        # Multiple diskEvt/indexing passes can queue more than one optical
        # auto-window. Drain them before navigating; otherwise a delayed copy
        # can cover the installed same-title folder after it was authenticated.
        since = drive._nlines(runner)
        reappeared = drive._await_since(
            runner, since,
            lambda event: (event.app == "Finder" and not event.modal and
                           event.title == "Sacrifice"),
            30.0 * timeout_scale,
            "Sacrifice optical window stability",
        ) is not None
        if not reappeared:
            break
        if closed >= 12:
            raise RuntimeError(
                "Sacrifice optical window did not settle after 12 closes")
    print(
        f"RAGE128PS_SACRIFICE_OPTICAL_WINDOW appeared=1 closed={closed} "
        "parent=Desktop input=authenticated-command-w verdict=PASS",
        flush=True,
    )
    return True


def await_log_since(runner: SlotRunner, since: int, marker: str,
                    timeout: float) -> bool:
    """Require a fresh emulator marker while failing promptly on process exit."""
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if any(marker in line for line in runner.log_text().splitlines()[since:]):
            return True
        if not runner.is_running():
            return False
        time.sleep(0.05)
    return False


def prepare_deus_ex_exit_menu(vnc: Vnc, final_frame: Path,
                              timeout: float) -> Path:
    """Await and authenticate the main menu without guessing a load delay."""
    started = time.monotonic()
    candidate = final_frame
    if deus_ex_modal_bracket_present(candidate):
        vnc.key("esc")
        time.sleep(DEUS_EX_EXIT_CONFIRM_SETTLE_SECONDS)
        candidate = final_frame.with_name("03-deus-ex-exit-ready.png")
        if vnc.joined_capture_enabled:
            vnc.capture_joined(str(candidate))
        else:
            vnc.capture(str(candidate))
    deadline = started + timeout
    while not deus_ex_exit_control_present(candidate):
        if time.monotonic() >= deadline:
            raise RuntimeError(
                "Deus Ex Exit control was not visible before the semantic "
                "menu deadline; refusing blind quit input")
        time.sleep(0.5)
        candidate = final_frame.with_name("03-deus-ex-exit-ready.png")
        if vnc.joined_capture_enabled:
            vnc.capture_joined(str(candidate))
        else:
            vnc.capture(str(candidate))
    print(
        "RAGE128PS_DEUS_EX_EXIT_MENU "
        f"elapsed_ms={int((time.monotonic() - started) * 1000)} "
        f"deadline_ms={int(timeout * 1000)} pass=1",
        flush=True,
    )
    return candidate


def quit_deus_ex_from_menu(runner: SlotRunner, vnc: Vnc,
                           final_frame: Path, rpc: RpcClient) -> tuple[int, bool]:
    """Activate only a visually authenticated Deus Ex Exit/Yes path."""
    with Image.open(final_frame) as source:
        if source.size != (640, 480):
            raise RuntimeError("Deus Ex Exit control requires measured 640x480 mode")
    if not deus_ex_exit_control_present(final_frame):
        raise RuntimeError("Deus Ex Exit menu lost after its authenticated boundary")
    # Park the captured relative cursor away from all controls, then use the
    # menu's documented New Game -> Up-wrap -> Exit contract. A visual change
    # in the exact Exit control is mandatory before Enter, preventing a hover
    # on Training/Play Intro from being mislabeled as quit navigation.
    vnc.move(20, 100, settle=DEUS_EX_EXIT_POINTER_SETTLE_SECONDS)
    vnc.key("up")
    time.sleep(DEUS_EX_EXIT_SELECTION_SETTLE_SECONDS)
    selected = final_frame.with_name("03-deus-ex-exit-selected.png")
    if vnc.joined_capture_enabled:
        vnc.capture_joined(str(selected))
    else:
        vnc.capture(str(selected))
    with Image.open(final_frame) as before_source, Image.open(selected) as after_source:
        before_exit = before_source.convert("RGB").crop((196, 382, 452, 431)).tobytes()
        after_exit = after_source.convert("RGB").crop((196, 382, 452, 431)).tobytes()
    if before_exit == after_exit or not deus_ex_exit_control_present(selected):
        raise RuntimeError("Deus Ex Exit control did not become selected")
    vnc.key("enter")
    time.sleep(DEUS_EX_EXIT_CONFIRM_SETTLE_SECONDS)
    confirm = final_frame.with_name("03-deus-ex-exit-confirm.png")
    if vnc.joined_capture_enabled:
        vnc.capture_joined(str(confirm))
    else:
        vnc.capture(str(confirm))
    if not deus_ex_modal_bracket_present(confirm):
        raise RuntimeError("Deus Ex Exit click did not produce a modal")
    with Image.open(final_frame) as before_source, Image.open(confirm) as after_source:
        before_modal = before_source.convert("RGB").crop((170, 190, 470, 330)).tobytes()
        after_modal = after_source.convert("RGB").crop((170, 190, 470, 330)).tobytes()
    if before_modal == after_modal:
        raise RuntimeError("Deus Ex Exit modal crop did not change")
    # The capsule epoch begins at the authenticated semantic boundary, before
    # the affirmative key. This prevents normal launch/gameplay audio from
    # being mislabeled as the terminal teardown command.
    # Best effort: the capsule needs NS_JIT_SFX_QUEUE_PROBE, and that probe emits
    # instructions into hot compiled code, so a lifecycle run is entitled to
    # decline it. A diagnostic must never fail the thing it instruments -- an
    # unarmed capsule previously aborted the whole quit sequence with a bare
    # `RPC method 31 expected ACK, got -3004`, which reads like a product fault.
    try:
        sfx_capsule.request_and_wait(rpc, sfx_capsule.CAPSULE_ARM, "armed")
    except LifecycleLeaseError:
        # #1890: an unarmed capsule is optional; a lease refusal is not, and
        # must reach main()'s verdict path instead of the Enter keys below.
        raise
    except Exception as exc:
        print(f"RAGE128PS_DEUS_EX_SFX_CAPSULE arm unavailable: {exc}",
              flush=True)
    since = drive._nlines(runner)
    vnc.key_up("enter")
    vnc.key_down("enter")
    time.sleep(DEUS_EX_EXIT_CLICK_HOLD_SECONDS)
    vnc.key_up("enter")
    time.sleep(DEUS_EX_EXIT_RESULT_SETTLE_SECONDS)
    result = final_frame.with_name("03-deus-ex-exit-result.png")
    if vnc.joined_capture_enabled:
        vnc.capture_joined(str(result))
    else:
        vnc.capture(str(result))
    return since, False


def freeze_deus_ex_jit_profile(client: RpcClient, artifacts: Path,
                               boundary: str, start_generation: str) -> Path:
    """Freeze and persist only a qualified, generation-stable JIT phase."""
    stop_stats = phase_profile.request_and_wait(
        client, phase_profile.PROFILE_STOP, "frozen")
    frozen = json.loads(phase_profile.read_frozen_profile(client))
    if not isinstance(frozen, dict):
        raise RuntimeError(
            f"Deus Ex {boundary} JIT phase profile was not an object")
    stop_generation = stop_stats.get("cache_generation", "")
    cpu_qualified = bool((frozen.get("cpu") or {}).get("qualified", False))
    generation_stable = bool(
        start_generation and stop_generation and
        start_generation == stop_generation and
        frozen.get("generationStable", False))
    qualified = cpu_qualified and generation_stable
    try:
        profile_path = artifacts / DEUS_EX_JIT_PROFILE_FILENAMES[boundary]
    except KeyError as exc:
        raise RuntimeError(
            f"unknown Deus Ex JIT profile boundary {boundary!r}") from exc
    if qualified:
        profile_path.write_text(
            json.dumps(frozen, indent=2, sort_keys=True) + "\n")
    print(
        f"RAGE128PS_{boundary.upper().replace('-', '_')}_JIT_PROFILE "
        f"file={profile_path.name if qualified else 'MISSING'} "
        f"cpu_qualified={int(cpu_qualified)} "
        f"generation_stable={int(generation_stable)} "
        f"pass={int(qualified)}",
        flush=True,
    )
    if not qualified:
        raise RuntimeError(
            f"Deus Ex {boundary} JIT phase profile did not qualify")
    return profile_path


def capture_deus_ex_pre_exit_profile(client: RpcClient, artifacts: Path,
                                      duration: float) -> Path:
    """Profile an input-free control while Deus Ex remains at the quit-menu boundary."""
    start_stats = phase_profile.request_and_wait(
        client, phase_profile.PROFILE_START, "active")
    start_generation = start_stats.get("cache_generation", "")
    started = time.monotonic()
    try:
        time.sleep(duration)
    except BaseException:
        # Do not leave profiling active if the matched control is interrupted;
        # a partial interval must never be persisted as comparison evidence.
        phase_profile.request_and_wait(
            client, phase_profile.PROFILE_STOP, "frozen")
        raise
    elapsed = time.monotonic() - started
    profile_path = freeze_deus_ex_jit_profile(
        client, artifacts, "pre-exit", start_generation)
    print(
        "RAGE128PS_PRE_EXIT_JIT_CONTROL "
        f"requested_ms={int(duration * 1000)} "
        f"elapsed_us={int(elapsed * 1000000)} "
        "input_sent=0 state=deus-ex-pre-quit-menu pass=1",
        flush=True,
    )
    return profile_path


def release_deus_ex_mouse_capture(runner: SlotRunner, rpc: RpcClient) -> None:
    """Release capture after Finder owns the display or a failed journey ends."""
    if not runner.is_running():
        return
    release_since = drive._nlines(runner)
    try:
        rpc.invoke_int32(METHOD_MOUSE_GRAB, 0)
    except RpcError:
        if not runner.is_running():
            return
        raise
    if not await_log_since(
            runner, release_since,
            "[input] mouse capture=OFF source=rpc", 5.0):
        raise RuntimeError("Deus Ex mouse release did not complete")


# #1890: the three blocks below were inline in main().  They are functions only
# so that tests can inject identity loss inside each one's handler; their
# statements, output lines and ordering are unchanged.  Each handler lets a
# LifecycleLeaseError through first.  It subclasses RuntimeError, so a refusal
# raised inside these blocks used to be relabelled as a gate or telemetry
# failure while the census kept sending input.  Re-raised, it reaches main()'s
# except -> record_run_failure -> classify_lease_refusal: identity loss is
# FATAL-HARNESS, and an Exited refusal is FAIL only once the pinned lease is
# re-proved (#1879/#1881).  Deliberate limit: open_selected's own RuntimeError
# handlers are untouched, because their bodies (await_finder_window_identity ->
# uidump.snapshot) never consult the lease, so no refusal can arise there.

def await_deus_ex_viewport_or_retry(
        runner: SlotRunner, vnc: Vnc, dump_dir: Path, artifacts: Path, *,
        app: str, folder: str, timeout_scale: float,
        launch_stage) -> float | None:
    """Await the RAVE viewport, retrying the app once; return the retry start."""
    try:
        await_deus_ex_viewport(vnc, artifacts)
    except LifecycleLeaseError:
        raise
    except RuntimeError:
        # Deus Ex intermittently becomes frontmost but never creates
        # its RAVE viewport. Preserve that failure, then retry the app
        # once inside the already-proven VM instead of paying another
        # boot. Both Finder return and viewport remain semantic gates.
        failed_viewport = artifacts / "03-deus-ex-viewport-gate.png"
        if failed_viewport.exists():
            failed_viewport.replace(
                artifacts / "03-deus-ex-viewport-attempt-1-failed.png")
        finder_since = drive._nlines(runner)
        drive.quit_app(runner, vnc)
        if drive._await_front_app(
                runner, finder_since, "Finder", app,
                timeout=30.0 * timeout_scale) is None:
            raise RuntimeError(
                "failed Deus Ex launch did not return to Finder")
        retry_since = drive._nlines(runner)
        open_selected(
            runner, vnc, dump_dir, app, settle=0.2,
            expect_finder=False,
            timeout_scale=timeout_scale,
            parent_title=folder)
        if drive._await_since(
                runner, retry_since,
                lambda event: (event.app != "Finder" and
                               app.lower() in event.app.lower()),
                90.0 * timeout_scale,
                f"{app} retry front application") is None:
            raise RuntimeError("Deus Ex retry did not become frontmost")
        launch_stage("game-retry-front")
        retry_started = time.monotonic()
        await_deus_ex_viewport(vnc, artifacts)
        return retry_started
    return None


def freeze_deus_ex_sfx_postmortem(client: RpcClient, artifacts: Path) -> None:
    """Best-effort SFX capsule freeze on the failed-quit forensic path."""
    try:
        capsule = sfx_capsule.request_and_wait(
            client, sfx_capsule.CAPSULE_FREEZE,
            "frozen")
        capsule_path = artifacts / "deus-ex-sfx-postmortem.json"
        capsule_path.write_text(
            json.dumps(capsule, indent=2, sort_keys=True) + "\n")
        print(
            "RAGE128PS_DEUS_EX_SFX_CAPSULE "
            f"file={capsule_path.name} "
            f"epoch={capsule.get('applied_epoch', 0)} "
            f"queue_valid={int(bool(capsule.get('queue_valid', False)))}",
            flush=True,
        )
    except LifecycleLeaseError:
        raise
    except Exception as exc:
        print(
            "RAGE128PS_DEUS_EX_SFX_CAPSULE unavailable: "
            f"{exc} (set NS_JIT_SFX_QUEUE_PROBE=1 to capture it)",
            flush=True,
        )


def relaunch_game(runner: SlotRunner, vnc: Vnc, dump_dir: Path, artifacts: Path,
                  *, app: str, folder: str, game: str,
                  timeout_scale: float) -> bool:
    """Second in-VM launch after an authenticated quit; True when it relaunched."""
    relaunched = False
    try:
        since = drive._nlines(runner)
        open_selected(runner, vnc, dump_dir, app, settle=0.2,
                      expect_finder=False,
                      timeout_scale=timeout_scale,
                      parent_title=folder)
        front = drive._await_since(
            runner, since,
            lambda event: (event.app != "Finder" and
                           app.lower() in event.app.lower()),
            90.0 * timeout_scale,
            f"{app} relaunch front application") is not None
        if front and game == "deus-ex":
            await_deus_ex_viewport(
                vnc, artifacts,
                timeout=90.0 * timeout_scale)
        relaunched = front
    except LifecycleLeaseError:
        # Reachable even with unguarded clients: drive._await_since's owned log
        # reads refuse on rollover.  This handler used to print that as a
        # relaunch gate failure and then capture whatever answered on the
        # slot's VNC port.
        raise
    except RuntimeError as exc:
        print(f"RAGE128PS_RELAUNCH gate failed: {exc}", flush=True)
    vnc.capture(str(artifacts / "04-relaunch-state.png"))
    print(f"RAGE128PS_RELAUNCH requested=1 ok={int(relaunched)}",
          flush=True)
    return relaunched


def latest_bar2_summary(log: str) -> str:
    # PM4 controls have a dedicated bounded line. The aggregate BAR2 formatter
    # carries optional rings and can overflow as new diagnostic evidence grows;
    # using its startup banner after that failure manufactured MISSING fields.
    summaries = [line for line in log.splitlines() if line.startswith("[ATI-PM4]")]
    if summaries:
        return summaries[-1]
    summaries = [line for line in log.splitlines()
                 if line.startswith("[ATI-BAR2] generation=")]
    return summaries[-1] if summaries else ""


def field(summary: str, pattern: str) -> str:
    match = re.search(pattern, summary)
    return match.group(1) if match else "MISSING"


def print_census(log: str, game: str, launched: bool) -> bool:
    summary = latest_bar2_summary(log)
    ready = observe.saw_desktop_ready(log)
    identity = "PCI=1002:5046" in log and "ATY,Rage128Ps" in log
    launches = field(summary, r"\blaunches=(\d+)")
    gart = field(summary, r"\bgart_fail=(\d+)")
    type3 = field(summary, r"\btype3=\{([^}]*)\}")
    target3d = field(summary, r"\btarget3d=([^ ]+)")
    tri3d = field(summary, r"\btri3d=([^ ]+)")
    prim3d = field(summary, r"\bprim3d=\{([^}]*)\}")
    storage = field(summary, r"\bprim3d_storage=\{([^}]*)\}")
    malformed = field(summary, r"\bmalformed=(\d+)")
    print(
        "RAGE128PS_GAME_CENSUS "
        f"game={game} ready={int(ready)} identity={int(identity)} "
        f"app_launched={int(launched)} launches={launches} gart_fail={gart} "
        f"type3={{{type3}}} target3d={target3d} tri3d={tri3d} "
        f"prim3d={{{prim3d}}} "
        f"prim3d_storage={{{storage}}} malformed={malformed}",
        flush=True,
    )
    # A zero 3D count is evidence only if the exact identity, settled Finder,
    # game app transition, and nonzero PM4 positive control all fired.
    return bool(summary and ready and identity and launched and launches not in ("0", "MISSING"))


def print_packaged_journey(log: str, *, requested: bool, launched: bool,
                           app_exited: bool, frame_pacing_valid: bool,
                           unique_exact: int, exit_code: int | None) -> bool:
    """Conserve the cross-subsystem #681 journey without inventing a signal.

    Each field is backed by its owning observer: renderer completion, exact
    frame receipts, VNC's host-to-ADB trace, AWACS dispatch, settled Finder
    return, and the established two-signature guest shutdown predicate.
    """
    if not requested:
        return True
    sink_lines = [line for line in log.splitlines()
                  if line.startswith("[ATI-PRIM-SINK]")]
    sink = sink_lines[-1] if sink_lines else ""
    handled = field(sink, r"\bhost=\{[^}]*handled:(\d+)")
    input_events = len(re.findall(r"\[input\] VNC (?:key|mouse) (?:down|up)\b", log))
    audio = re.findall(
        r"\[AUDIO-AWACS-CENSUS\] dispatches=(\d+) play_accepted=(\d+)", log)
    audio_dispatches, audio_play = audio[-1] if audio else ("MISSING", "MISSING")
    shutdown = drive.clean_shutdown(exit_code, log)
    frames = frame_pacing_valid and unique_exact >= 2
    coherent = unique_exact > 0
    graphics = handled not in ("0", "MISSING")
    input_valid = input_events > 0
    audio_valid = audio_play not in ("0", "MISSING")
    valid = (launched and graphics and frames and coherent and input_valid and
             audio_valid and app_exited and shutdown)
    print(
        "RAGE128PS_PACKAGED_JOURNEY "
        f"app_launched={int(launched)} host_draws={handled} "
        f"frames={int(frames)} coherent={int(coherent)} "
        f"exact_receipts={unique_exact} input_events={input_events} "
        f"audio_dispatches={audio_dispatches} audio_play={audio_play} "
        f"app_exit={int(app_exited)} shutdown={int(shutdown)} "
        f"exit={exit_code if exit_code is not None else 'MISSING'} "
        f"pass={int(valid)}",
        flush=True,
    )
    return valid


def print_sacrifice_lifecycle(log: str, *, requested: bool,
                              launch_authenticated: bool,
                              finder_return: bool,
                              exit_code: int | None) -> bool:
    """Require each independently owned boundary of the Sacrifice journey."""
    if not requested:
        return True
    clean_signatures = observe.saw_clean_shutdown(log)
    exit_zero = exit_code == 0
    valid = (launch_authenticated and finder_return and exit_zero and
             clean_signatures)
    print(
        "RAGE128PS_SACRIFICE_LIFECYCLE "
        f"launch_authenticated={int(launch_authenticated)} "
        f"finder_return={int(finder_return)} exit_zero={int(exit_zero)} "
        f"clean_signatures={int(clean_signatures)} "
        f"exit={exit_code if exit_code is not None else 'MISSING'} "
        f"pass={int(valid)}",
        flush=True,
    )
    return valid


def authenticate_sacrifice_fatal(
        snap: uidump.Snapshot, *, text_rgb_sha256: str | None = None,
        ) -> tuple[uidump.Window, uidump.Item]:
    """Authenticate the exact observed MacPlay terminal dialog, or reject it.

    APP telemetry supplies Sacrifice ownership separately.  This classifier is
    deliberately exact: correcting the retail dialog's spelling/punctuation or
    accepting a background/disabled lookalike would turn a different failure
    into evidence for this frontier.
    """
    dialog = snap.front_dialog()
    if (not snap.nonce or dialog is None or
            not dialog.active or not dialog.visible or dialog.collapsed or
            dialog.suspect or not snap.clickable(dialog)):
        raise ValueError("front window is not an active, visible, trusted dialog")
    static_items = [item for item in dialog.items if item.type == "staticText"]
    if len(static_items) != 1:
        raise ValueError(
            f"expected one fatal staticText item, found {len(static_items)}")
    static = static_items[0]
    static_rect = (static.rect.left, static.rect.top,
                   static.rect.right, static.rect.bottom)
    if static_rect != SACRIFICE_FATAL_TEXT_RECT:
        raise ValueError(f"fatal staticText rect mismatch: {static_rect!r}")
    text_lines = tuple(line for line in static.text.splitlines() if line)
    semantic_text = text_lines == SACRIFICE_FATAL_TEXT
    # Backend A reports this exact application alert as modeless and exposes
    # its parameterised staticText as empty. In that measured case, bind the
    # fresh APP-owned front dialog to the exact stable RGB crop seen in two
    # independent runs. This is a visual identity receipt, not OCR and not
    # permission to accept another blank or modeless dialog.
    if text_lines and not semantic_text:
        raise ValueError(f"fatal text mismatch: {static.text!r}")
    if text_rgb_sha256 != SACRIFICE_FATAL_TEXT_RGB_SHA256:
        raise ValueError(f"fatal text RGB mismatch: {text_rgb_sha256!r}")
    buttons = [item for item in dialog.items
               if item.text == SACRIFICE_FATAL_BUTTON]
    if len(buttons) != 1:
        raise ValueError(f"expected one exact {SACRIFICE_FATAL_BUTTON!r} button")
    button = buttons[0]
    if not button.enabled or not button.is_default:
        raise ValueError("exact fatal acknowledgement is not enabled and default")
    return dialog, button


def await_sacrifice_fatal_ui(vnc: Vnc, dump_dir: Path, artifacts: Path,
                             timeout: float) -> tuple[uidump.Snapshot,
                                                      uidump.Window, str]:
    """Retry nonce-fresh semantic dumps until the exact dialog is readable."""
    deadline = time.monotonic() + timeout
    last_error = "no snapshot"
    while time.monotonic() < deadline:
        try:
            snap = uidump.snapshot(
                str(dump_dir), timeout=min(5.0, max(0.2, deadline - time.monotonic())))
            screenshot = artifacts / "03-sacrifice-fatal.png"
            vnc.capture(str(screenshot))
            with Image.open(screenshot) as image:
                text_rgb_sha256 = hashlib.sha256(
                    image.convert("RGB").crop(
                        SACRIFICE_FATAL_TEXT_RECT).tobytes()).hexdigest()
            dialog, _ = authenticate_sacrifice_fatal(
                snap, text_rgb_sha256=text_rgb_sha256)
            evidence = artifacts / "03-sacrifice-fatal-ui.json"
            evidence.write_text(json.dumps(snap.raw, indent=2, sort_keys=True) + "\n")
            print(
                "RAGE128PS_SACRIFICE_FATAL_UI "
                f"nonce={snap.nonce} app_modal=1 "
                f"uidump_modal={int(snap.modal_active)} active=1 visible=1 "
                f"text_sha256={hashlib.sha256(chr(10).join(SACRIFICE_FATAL_TEXT).encode()).hexdigest()} "
                f"text_rgb_sha256={text_rgb_sha256} "
                f"button={SACRIFICE_FATAL_BUTTON!r} file={evidence.name} pass=1",
                flush=True,
            )
            return snap, dialog, text_rgb_sha256
        except (AssertionError, TimeoutError, ValueError) as exc:
            last_error = " ".join(str(exc).split())
            time.sleep(0.25)
    raise RuntimeError(
        f"exact Sacrifice MacPlay fatal UI was not authenticated: {last_error}")


def dismiss_sacrifice_fatal(
        runner: SlotRunner, vnc: Vnc, dump_dir: Path, artifacts: Path,
        snap: uidump.Snapshot, dialog: uidump.Window, text_rgb_sha256: str,
        timeout_scale: float,
        max_attempts: int = 4) -> int:
    """Retry only the freshly authenticated control until Finder responds.

    VNC input emission proves host delivery, not guest consumption.  Each
    retry therefore reacquires the exact nonce/crop/dialog identity; an
    unguarded Return here could dismiss a different alert that raced MacPlay.
    The returned cursor predates every attempt so the later settled-Finder gate
    can authenticate the complete transition rather than a stale event.
    """
    since = drive._nlines(runner)
    current_snap = snap
    current_dialog = dialog
    current_text_rgb_sha256 = text_rgb_sha256
    for attempt in range(1, max_attempts + 1):
        # Return is authorized only by the complete fresh receipt: exact crop,
        # unique enabled/default Sorry!, and the front trusted dialog. This is
        # default-control activation, not the blind Finder-recovery Return that
        # previously launched EULA.htm from an unrelated selected icon.
        authenticated_dialog, _ = authenticate_sacrifice_fatal(
            current_snap, text_rgb_sha256=current_text_rgb_sha256)
        if authenticated_dialog is not current_dialog:
            raise RuntimeError("Sacrifice fatal dialog identity changed before activation")
        vnc.key("return")
        settled_finder = drive._await_front_app(
            runner, since, "Finder", "Sacrifice",
            timeout=5.0 * timeout_scale)
        if settled_finder is not None:
            print(
                "RAGE128PS_SACRIFICE_FATAL_DISMISS "
                "method=authenticated-default-return "
                f"attempts={attempt} finder_transition=1 "
                "settled_finder=1 pass=1",
                flush=True,
            )
            return since
        if attempt < max_attempts:
            (current_snap, current_dialog,
             current_text_rgb_sha256) = await_sacrifice_fatal_ui(
                 vnc, dump_dir, artifacts, 5.0 * timeout_scale)
    print(
        "RAGE128PS_SACRIFICE_FATAL_DISMISS "
        "method=authenticated-default-return "
        f"attempts={max_attempts} finder_transition=0 "
        "settled_finder=0 pass=0",
        flush=True,
    )
    raise RuntimeError(
        f"exact Sacrifice fatal control did not return Finder after {max_attempts} attempts")


def sacrifice_pre3d_terminal(log: str) -> bool:
    """Require a live PM4 control while every measured 3D frontier stays zero."""
    summary = latest_bar2_summary(log)
    launches = field(summary, r"\blaunches=(\d+)")
    opcode25 = field(summary, r"\btype3=\{[^}]*\b25:(\d+)")
    target3d = field(summary, r"\btarget3d=([^ ]+)")
    tri3d = field(summary, r"\btri3d=([^ ]+)")
    prim3d = field(summary, r"\bprim3d=\{([^}]*)\}")
    malformed = field(summary, r"\bmalformed=(\d+)")
    valid = (
        launches not in ("0", "MISSING") and opcode25 == "0" and
        target3d == "0/00000000/0" and tri3d == "0/0/0" and
        prim3d == "accepted:0,rejected:0,sink:0" and malformed == "0"
    )
    print(
        "RAGE128PS_SACRIFICE_PRE3D "
        f"launches={launches} opcode25={opcode25} target3d={target3d} "
        f"tri3d={tri3d} prim3d={{{prim3d}}} malformed={malformed} "
        f"pass={int(valid)}",
        flush=True,
    )
    return valid


def sacrifice_vm_decision_terminal(log: str, *, requested: bool) -> bool:
    """Require the exact, read-only VM prerequisite decision when armed."""
    if not requested:
        return True
    summaries = [line for line in log.splitlines()
                 if line.startswith("[SACRIFICE-VM-DECISION] liveness=")]
    summary = summaries[-1] if len(summaries) == 1 else ""
    values = {
        "liveness": field(summary, r"\bliveness=(\d+)"),
        "calls": field(summary, r"\bfile_mapping_calls=(\d+)"),
        "consumers": field(summary, r"\bconsumers=(\d+)"),
        "result": field(summary, r"\bresult=(\d+)"),
        "false": field(summary, r"\bfalse=(\d+)"),
        "reason": field(summary, r"\breason=([^ ]+)"),
        "events": field(summary, r"\bevents=(\d+)"),
        "ambiguous": field(summary, r"\bambiguous=(\d+)"),
        "overflow": field(summary, r"\boverflow=(\d+)"),
        "order_bad": field(summary, r"\border_bad=(\d+)"),
        "signature_bad": field(summary, r"\bsignature_bad=(\d+)"),
        "integrity": field(summary, r"\bintegrity=([^ ]+)"),
    }
    valid = (
        len(summaries) == 1 and values["liveness"] == "1" and
        values["calls"] == "1" and values["consumers"] == "1" and
        values["result"] == "0" and values["false"] == "1" and
        values["reason"] == "vm-prerequisite" and
        values["events"] == "4" and values["ambiguous"] == "0" and
        values["overflow"] == "0" and values["order_bad"] == "0" and
        values["signature_bad"] == "0" and values["integrity"] == "PASS"
    )
    print(
        "RAGE128PS_SACRIFICE_VM_DECISION "
        f"summaries={len(summaries)} " +
        " ".join(f"{name}={value}" for name, value in values.items()) +
        f" pass={int(valid)}",
        flush=True,
    )
    return valid


def extract_sacrifice_fatal_files(
        media: Path, artifacts: Path, *, clean_guest_exit: bool) -> bool:
    """Persist exact clone-local crash files after an authenticated clean exit.

    Absence is a useful result and is recorded as such.  Ambiguity, a wrong
    colon path, or an unreadable volume is not absence and fails the mode.
    """
    guest_clean = clean_guest_exit is True
    manifest: dict[str, object] = {
        "media": str(media), "files": {}, "guest_clean_shutdown": guest_clean}
    if not guest_clean:
        manifest.update({"pass": False, "error": "unclean-guest-exit"})
        path = artifacts / "sacrifice-fatal-files.json"
        path.write_text(json.dumps(manifest, indent=2, sort_keys=True) + "\n")
        print(
            "RAGE128PS_SACRIFICE_FATAL_FILES guest_clean_shutdown=0 "
            f"manifest={path.name} pass=0 reason=unclean-guest-exit",
            flush=True,
        )
        return False
    try:
        state = inspect_apm_hfs_clean_state(media)
    except (OSError, ValueError) as exc:
        manifest.update({
            "primary_mdb_unmounted_bit": False, "pass": False,
            "error": f"{type(exc).__name__}: {' '.join(str(exc).split())}",
        })
        path = artifacts / "sacrifice-fatal-files.json"
        path.write_text(json.dumps(manifest, indent=2, sort_keys=True) + "\n")
        print(
            "RAGE128PS_SACRIFICE_FATAL_FILES guest_clean_shutdown=1 "
            "primary_mdb_unmounted_bit=UNKNOWN "
            f"manifest={path.name} pass=0 reason=unreadable-media",
            flush=True,
        )
        return False
    primary_unmounted = bool(state["clean_unmounted"])
    # The HFS+ wrapper's primary MDB bit remains stale after an authentic
    # startup repair and POWERDOWN.  Keep it visible, but do not let that stale
    # wrapper observation overrule the same run's guest shutdown receipt.
    manifest["primary_mdb_unmounted_bit"] = primary_unmounted
    valid = True
    for guest_name, artifact_name in SACRIFICE_FATAL_FILES:
        item: dict[str, object]
        try:
            found = persistence.read_persisted_file(media, guest_name)
        except ValueError as exc:
            message = " ".join(str(exc).split())
            if message.endswith("found 0"):
                item = {"status": "absent", "guest_name": guest_name}
            else:
                item = {"status": "error", "guest_name": guest_name,
                        "error": message}
                valid = False
        except (OSError, IndexError) as exc:
            item = {"status": "error", "guest_name": guest_name,
                    "error": f"{type(exc).__name__}: {' '.join(str(exc).split())}"}
            valid = False
        else:
            expected_tail = ("Sacrifice", guest_name)
            if tuple(found.path[-2:]) != expected_tail:
                item = {"status": "error", "guest_name": guest_name,
                        "error": f"wrong colon path {':'.join(found.path)}"}
                valid = False
            else:
                output = artifacts / artifact_name
                output.write_bytes(found.data)
                item = {
                    "status": "present", "guest_name": guest_name,
                    "colon_path": ":".join(found.path), "cnid": found.cnid,
                    "bytes": len(found.data), "sha256": sha256(output),
                    "artifact": output.name,
                }
        manifest["files"][guest_name] = item
        print(
            "RAGE128PS_SACRIFICE_FATAL_FILE "
            f"name={guest_name!r} status={item['status']} "
            f"bytes={item.get('bytes', 'MISSING')} "
            f"sha256={item.get('sha256', 'MISSING')} "
            f"artifact={item.get('artifact', 'MISSING')}",
            flush=True,
        )
    manifest["pass"] = valid
    path = artifacts / "sacrifice-fatal-files.json"
    path.write_text(json.dumps(manifest, indent=2, sort_keys=True) + "\n")
    print(
        "RAGE128PS_SACRIFICE_FATAL_FILES "
        f"guest_clean_shutdown=1 "
        f"primary_mdb_unmounted_bit={int(primary_unmounted)} "
        f"manifest={path.name} pass={int(valid)}",
        flush=True,
    )
    return valid


def sacrifice_catalog_snapshot(media: Path) -> dict[str, dict[str, object]]:
    """Hash every data fork at the volume root or below exact :Sacrifice:."""
    result: dict[str, dict[str, object]] = {}
    with media.open("rb") as source:
        image_type = bootvol.identify_block0(source.read(512))
        bases = [0]
        if image_type == "apm":
            bases = []
            source.seek(512)
            first = source.read(512)
            count = bootvol.u32(first, 4)
            for index in range(1, count + 1):
                source.seek(index * 512)
                entry = source.read(512)
                if len(entry) < 80 or bootvol.u16(entry, 0) != bootvol.PM_SIG:
                    raise ValueError(f"malformed APM entry {index}")
                if entry[48:80].split(b"\0", 1)[0] == b"Apple_HFS":
                    bases.append(bootvol.u32(entry, 8) * 512)
        if not bases:
            raise ValueError("media exposes no classic HFS partition")
        for base in bases:
            volume = bootvol.HfsVolume(source, base)
            files, folders = volume.catalog_records()
            by_id = {folder.dirid: folder for folder in folders}
            for record in files:
                names = [record.name]
                parent = record.parent
                seen: set[int] = set()
                while parent in by_id:
                    if parent in seen:
                        raise ValueError(
                            f"cycle in HFS catalog ancestry at CNID {parent}")
                    seen.add(parent)
                    folder = by_id[parent]
                    names.append(folder.name)
                    parent = folder.parent
                names.reverse()
                path = tuple(names)
                if not path or path[0] != volume.volname:
                    path = (volume.volname,) + path
                relative = path[1:]
                if not (len(relative) == 1 or
                        (relative and relative[0] == "Sacrifice")):
                    continue
                colon_path = ":".join(path)
                if colon_path in result:
                    raise ValueError(f"duplicate HFS colon path {colon_path!r}")
                data = volume.read_fork(record)
                result[colon_path] = {
                    "cnid": record.cnid, "bytes": len(data),
                    "sha256": hashlib.sha256(data).hexdigest(), "data": data,
                }
    return result


def persist_sacrifice_catalog_diff(
        before: dict[str, dict[str, object]], media: Path,
        artifacts: Path) -> bool:
    """Archive new/changed relevant forks; an empty diff is explicit evidence."""
    after = sacrifice_catalog_snapshot(media)
    rows = []
    output_dir = artifacts / "sacrifice-catalog-diff"
    for colon_path, item in sorted(after.items()):
        prior = before.get(colon_path)
        if prior is not None and prior["sha256"] == item["sha256"]:
            continue
        output_dir.mkdir(exist_ok=True)
        output = output_dir / (
            f"{len(rows):03d}-{hashlib.sha256(colon_path.encode()).hexdigest()[:12]}.bin")
        output.write_bytes(item["data"])
        rows.append({
            "status": "new" if prior is None else "changed",
            "colon_path": colon_path, "cnid": item["cnid"],
            "bytes": item["bytes"], "sha256": item["sha256"],
            "artifact": str(output.relative_to(artifacts)),
        })
    removed = sorted(set(before) - set(after))
    manifest = {
        "scope": "volume-root-and-Sacrifice-tree", "new_or_changed": rows,
        "removed": removed, "pass": True,
    }
    path = artifacts / "sacrifice-catalog-diff.json"
    path.write_text(json.dumps(manifest, indent=2, sort_keys=True) + "\n")
    print(
        "RAGE128PS_SACRIFICE_CATALOG_DIFF "
        f"new_or_changed={len(rows)} removed={len(removed)} "
        f"manifest={path.name} pass=1",
        flush=True,
    )
    return True


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("game", choices=sorted(GAMES))
    parser.add_argument("--slot", type=int, default=0)
    parser.add_argument("--hold-seconds", type=float, default=30.0)
    parser.add_argument(
        "--fast-iteration", action="store_true",
        help=("retain causal controls but skip redundant burst captures, long "
              "settles, and the known-failing game quit wait"),
    )
    parser.add_argument(
        "--finder-repaint-census", action="store_true",
        help=("stop before game launch; capture a clean Desktop -> Sacrifice "
              "open -> close -> Desktop round trip and compare the desktop "
              "pixels below the menu bar exactly"),
    )
    parser.add_argument(
        "--ready-timeout", type=float, default=90.0, metavar="SECONDS",
        help=("Finder positive-control deadline (default: 90; successful Ps "
              "boots can settle after 60 seconds during Disk First Aid)"),
    )
    parser.add_argument(
        "--control-timeout-scale", type=float, default=1.0, metavar="FACTOR",
        help="scale semantic UI wait deadlines (default: 1; useful with no-chain tracing)",
    )
    parser.add_argument(
        "--click-deus-ex-intro", action="store_true",
        help="click the Deus Ex viewport center and capture its 1-second transition",
    )
    parser.add_argument(
        "--deus-ex-intro-click-delay", type=float, default=None, metavar="SECONDS",
        help="delay before the intro pre-click capture (default: 3.0 when enabled)",
    )
    parser.add_argument(
        "--deus-ex-transition-seconds", type=int, default=1,
        metavar="SECONDS",
        help="capture the intro-to-menu transition through this second (1..10; default: 1)",
    )
    parser.add_argument(
        "--frame-pacing-seconds", type=float, default=0.0,
        metavar="SECONDS",
        help=("measure authenticated changed-scanout cadence in the settled "
              "Deus Ex viewport (2..15; disabled by default)"),
    )
    parser.add_argument(
        "--close-game-before-shutdown", action="store_true",
        help=("after all scored/captured game evidence, quit the application "
              "back to Finder before requesting authentic shutdown"),
    )
    parser.add_argument(
        "--relaunch-after-quit", action="store_true",
        help=("after the application returns to Finder, launch it a second time "
              "and require its viewport again; the relaunch leg of the lifecycle "
              "was previously only ever verified by hand"),
    )
    parser.add_argument(
        "--deus-ex-exit-observation-seconds", type=float,
        default=DEUS_EX_EXIT_FINDER_TIMEOUT_SECONDS, metavar="SECONDS",
        help=("bounded Finder-return observation after Deus Ex confirmation "
              "(5..90; default: 30; use 90 for acceptance evidence)"),
    )
    parser.add_argument(
        "--profile-deus-ex-exit", action="store_true",
        help=("capture a qualified JIT phase profile from immediately before "
              "the packaged Deus Ex exit keys through the Finder-return gate"),
    )
    parser.add_argument(
        "--profile-deus-ex-pre-exit", action="store_true",
        help=("capture a matched input-free JIT control at the Deus Ex menu "
              "immediately before --profile-deus-ex-exit"),
    )
    parser.add_argument(
        "--packaged-journey", action="store_true",
        help=("require the complete #681 graphics, changing-frame, input, "
              "audio, application-exit, and authentic-shutdown journey"),
    )
    parser.add_argument(
        "--require-sacrifice-lifecycle", action="store_true",
        help=("require the authenticated Sacrifice launch, application return "
              "to Finder, exit code 0, and both guest-shutdown signatures"),
    )
    parser.add_argument(
        "--sacrifice-fatal-frontier", action="store_true",
        help=("require the nonce-authenticated exact MacPlay fatal, prove it is "
              "pre-3D, preserve Finder return and clean shutdown, then extract "
              "named crash-file candidates and the clone-local catalog diff"),
    )
    parser.add_argument(
        "--repair-readiness-seconds", type=float,
        default=SACRIFICE_REPAIR_READINESS_DEFAULT_SECONDS, metavar="SECONDS",
        help=("same-boot Disk First Aid plus settled-Finder budget used only by "
              "the Sacrifice lifecycle/fatal modes (default: 1200)"),
    )
    parser.add_argument(
        "--lifecycle-remaining-seconds", type=float,
        default=SACRIFICE_REMAINING_DEFAULT_SECONDS, metavar="SECONDS",
        help=("post-Finder UI, application-return, and shutdown budget used only "
              "by the Sacrifice lifecycle/fatal modes (default: 1200)"),
    )
    parser.add_argument(
        "--deus-ex-menu-action", choices=("new-game", "training"),
        help=("after a settled transition, activate New Game; 'training' also "
              "accepts the measured Training Mission and Important Note dialogs"),
    )
    parser.add_argument(
        "--stage-deus-ex-training-maps", action="store_true",
        help=("copy the three authentic retail-CD training maps onto only the "
              "disposable games clone for an explicit media-path A/B"),
    )
    parser.add_argument(
        "--stage-deus-ex-retail-assets", action="store_true",
        help=("copy the authentic retail Maps and Textures trees onto only "
              "the disposable clone for a fully installed workload A/B"),
    )
    parser.add_argument(
        "--probe-deus-ex-loading-escape", action="store_true",
        help=("after the measured Training LOADING frame, send Escape and "
              "capture immediate and 500 ms diagnostic response frames"),
    )
    parser.add_argument(
        "--deus-ex-extended-training-observation", action="store_true",
        help=("retain the 15 and 30 second Training checkpoints while using "
              "the semantic fast-launch gates"),
    )
    parser.add_argument(
        "--deus-ex-training-gameplay", action="store_true",
        help=("after the staged Training transition, require an exact nonblank "
              "world frame and a changing nonblank 60-second movement segment"),
    )
    parser.add_argument("--disk", type=Path,
                        default=Path(os.environ.get("NS_RAGE128PS_GAMES_DISK", DEFAULT_DISK)))
    parser.add_argument("--ndrv", type=Path,
                        default=Path(os.environ.get("NS_RAGE128PS_NDRV", DEFAULT_NDRV)))
    parser.add_argument(
        "--artifact-dir", type=Path,
        help=("durable evidence directory (default: e2e/artifacts/rage128ps-<game>-<run>; "
              "must not already exist)"),
    )
    parser.add_argument(
        "--keep-work", action="store_true",
        help="retain the disposable multi-gigabyte games clone for debugging",
    )
    args = parser.parse_args()
    if args.click_deus_ex_intro and args.game != "deus-ex":
        parser.error("--click-deus-ex-intro requires game=deus-ex")
    if args.deus_ex_intro_click_delay is not None and not args.click_deus_ex_intro:
        parser.error("--deus-ex-intro-click-delay requires --click-deus-ex-intro")
    if args.deus_ex_menu_action and args.game != "deus-ex":
        parser.error("--deus-ex-menu-action requires game=deus-ex")
    if args.stage_deus_ex_training_maps and args.deus_ex_menu_action != "training":
        parser.error("--stage-deus-ex-training-maps requires --deus-ex-menu-action=training")
    if (args.stage_deus_ex_retail_assets and
            args.deus_ex_menu_action != "training"):
        parser.error("--stage-deus-ex-retail-assets requires --deus-ex-menu-action=training")
    if args.stage_deus_ex_training_maps and args.stage_deus_ex_retail_assets:
        parser.error("choose one Deus Ex asset-staging treatment")
    if (args.probe_deus_ex_loading_escape and
            args.deus_ex_menu_action != "training"):
        parser.error("--probe-deus-ex-loading-escape requires --deus-ex-menu-action=training")
    if (args.deus_ex_extended_training_observation and
            args.deus_ex_menu_action != "training"):
        parser.error("--deus-ex-extended-training-observation requires "
                     "--deus-ex-menu-action=training")
    if (args.deus_ex_training_gameplay and
            args.deus_ex_menu_action != "training"):
        parser.error("--deus-ex-training-gameplay requires "
                     "--deus-ex-menu-action=training")
    if args.deus_ex_training_gameplay and not args.stage_deus_ex_retail_assets:
        parser.error("--deus-ex-training-gameplay requires "
                     "--stage-deus-ex-retail-assets")
    if args.deus_ex_training_gameplay and os.environ.get(
            "NS_M18_RAGE128PS_FRAME_LIFECYCLE", "0") in ("", "0"):
        parser.error("--deus-ex-training-gameplay requires the authenticated "
                     "frame lifecycle")
    if args.deus_ex_training_gameplay and os.environ.get(
            "NS_VNC_INPUT_TRACE", "0") in ("", "0"):
        parser.error("--deus-ex-training-gameplay requires NS_VNC_INPUT_TRACE=1")
    if args.deus_ex_menu_action and not (
            args.fast_iteration or args.click_deus_ex_intro):
        parser.error("--deus-ex-menu-action requires an intro click")
    if not 1 <= args.deus_ex_transition_seconds <= 10:
        parser.error("--deus-ex-transition-seconds must be between 1 and 10")
    if args.frame_pacing_seconds and args.game != "deus-ex":
        parser.error("--frame-pacing-seconds requires game=deus-ex")
    if args.frame_pacing_seconds and not (
            FRAME_PACING_MIN_SECONDS <= args.frame_pacing_seconds <=
            FRAME_PACING_MAX_SECONDS):
        parser.error("--frame-pacing-seconds must be between 2 and 30")
    if args.frame_pacing_seconds and os.environ.get(
            "NS_M18_RAGE128PS_FRAME_LIFECYCLE", "0") in ("", "0"):
        parser.error("--frame-pacing-seconds requires the authenticated frame lifecycle")
    if args.close_game_before_shutdown and args.game != "deus-ex":
        parser.error("--close-game-before-shutdown requires game=deus-ex")
    if args.close_game_before_shutdown and args.deus_ex_menu_action:
        # Menu actions deliberately leave the authenticated main-menu state,
        # while the close path only waits for a visually proven Exit control.
        # Rejecting the composition prevents a long passive timeout from being
        # mistaken for an emulated application-exit failure.
        parser.error("--close-game-before-shutdown requires the menu-only "
                     "lifecycle; omit --deus-ex-menu-action")
    if (not math.isfinite(args.deus_ex_exit_observation_seconds) or not
            DEUS_EX_EXIT_OBSERVATION_MIN_SECONDS <=
            args.deus_ex_exit_observation_seconds <=
            DEUS_EX_EXIT_OBSERVATION_MAX_SECONDS):
        parser.error("--deus-ex-exit-observation-seconds must be between 5 and 90")
    if args.profile_deus_ex_exit and not args.close_game_before_shutdown:
        parser.error("--profile-deus-ex-exit requires --close-game-before-shutdown")
    if args.profile_deus_ex_exit and os.environ.get(
            "NS_JIT_PROFILE", "0") in ("", "0"):
        parser.error("--profile-deus-ex-exit requires NS_JIT_PROFILE")
    if args.profile_deus_ex_pre_exit and not args.profile_deus_ex_exit:
        parser.error("--profile-deus-ex-pre-exit requires --profile-deus-ex-exit")
    if args.packaged_journey and args.game != "deus-ex":
        parser.error("--packaged-journey requires game=deus-ex")
    if args.packaged_journey and not args.close_game_before_shutdown:
        parser.error("--packaged-journey requires --close-game-before-shutdown")
    if args.packaged_journey and not args.frame_pacing_seconds:
        parser.error("--packaged-journey requires --frame-pacing-seconds")
    if args.packaged_journey and os.environ.get(
            "NS_M18_AUDIO_CENSUS", "0") in ("", "0"):
        parser.error("--packaged-journey requires NS_M18_AUDIO_CENSUS=1")
    if args.packaged_journey and os.environ.get(
            "NS_VNC_INPUT_TRACE", "0") in ("", "0"):
        parser.error("--packaged-journey requires NS_VNC_INPUT_TRACE=1")
    if args.require_sacrifice_lifecycle and args.game != "sacrifice":
        parser.error("--require-sacrifice-lifecycle requires game=sacrifice")
    if args.require_sacrifice_lifecycle and args.finder_repaint_census:
        parser.error("--require-sacrifice-lifecycle cannot be combined with "
                     "--finder-repaint-census")
    if args.require_sacrifice_lifecycle and args.relaunch_after_quit:
        parser.error("--require-sacrifice-lifecycle cannot be combined with "
                     "--relaunch-after-quit")
    if args.sacrifice_fatal_frontier and args.game != "sacrifice":
        parser.error("--sacrifice-fatal-frontier requires game=sacrifice")
    if args.sacrifice_fatal_frontier and args.finder_repaint_census:
        parser.error("--sacrifice-fatal-frontier cannot be combined with "
                     "--finder-repaint-census")
    if args.sacrifice_fatal_frontier and args.relaunch_after_quit:
        parser.error("--sacrifice-fatal-frontier cannot be combined with "
                     "--relaunch-after-quit")
    for name, value in (("--repair-readiness-seconds",
                         args.repair_readiness_seconds),
                        ("--lifecycle-remaining-seconds",
                         args.lifecycle_remaining_seconds)):
        if not math.isfinite(value) or value <= 0.0:
            parser.error(f"{name} must be a finite positive value")
    intro_click_delay = (3.0 if args.deus_ex_intro_click_delay is None
                         else args.deus_ex_intro_click_delay)
    sacrifice_lifecycle_requested = (
        args.require_sacrifice_lifecycle or args.sacrifice_fatal_frontier)
    if args.click_deus_ex_intro and (
            not math.isfinite(intro_click_delay) or intro_click_delay < 0.0):
        parser.error("--deus-ex-intro-click-delay must be a finite non-negative value")
    if (not math.isfinite(args.control_timeout_scale) or
            args.control_timeout_scale <= 0.0):
        parser.error("--control-timeout-scale must be a finite positive value")

    finder_pixel_points: Path | None = None
    finder_watch_manifest: Path | None = None
    pixel_ledger_requested = os.environ.get(
        "NS_M18_RAGE128_PIXEL_LEDGER", "0") not in ("", "0")
    if args.finder_repaint_census and pixel_ledger_requested:
        points_value = os.environ.get("NS_M18_RAGE128_PIXEL_POINTS_FILE", "")
        if not points_value:
            raise SystemExit(
                "Finder pixel ledger requires NS_M18_RAGE128_PIXEL_POINTS_FILE")
        finder_pixel_points = Path(points_value).expanduser().resolve()
        # Truth Protocol: coordinates must be selected from this run's persisted
        # corrupt frame. Accepting an old file would make correct-looking writer
        # rows unauthenticated even when every downstream counter fires.
        if finder_pixel_points.exists():
            raise SystemExit(
                "Finder pixel points file must not exist at harness launch: "
                f"{finder_pixel_points}")
    if args.finder_repaint_census:
        manifest_value = os.environ.get("NS_M18_ATI_WATCH_MANIFEST", "")
        if manifest_value:
            finder_watch_manifest = Path(manifest_value).expanduser().resolve()
            # The emulator authenticates this screenshot, action, nonce, and
            # geometry as one observation. Refuse a stale file before boot so
            # an earlier close cannot be mistaken for this run's last writer.
            if finder_watch_manifest.exists():
                raise SystemExit(
                    "Finder ATI watch manifest must not exist at harness launch: "
                    f"{finder_watch_manifest}")

    disk = args.disk.expanduser().resolve()
    ndrv = args.ndrv.expanduser().resolve()
    folder, app = GAMES[args.game]
    optical_source = rage128ps_assets.resolved_optical(args.game).resolve()
    if not disk.is_file():
        raise SystemExit(f"games disk is absent: {disk}")
    ndrv_was_absent = not ndrv.exists()
    try:
        ndrv = rage128ps_assets.ensure_ndrv(ndrv, disk)
    except rage128ps_assets.NdrvRecoveryError as exc:
        raise SystemExit(f"Ps NDRV recovery failed:\n{exc}") from exc
    if ndrv_was_absent:
        print(
            "RAGE128PS_NDRV_RECOVERED "
            f"path={ndrv} sha256={NDRV_SHA256} source={disk} "
            f"offset={rage128ps_assets.NDRV_OFFSET} bytes={rage128ps_assets.NDRV_SIZE}",
            flush=True,
        )
    if not optical_source.is_file():
        env_name = ("NS_RAGE128PS_DEUS_EX_OPTICAL" if args.game == "deus-ex" else
                    "NS_RAGE128PS_SACRIFICE_OPTICAL")
        raise SystemExit(
            f"game optical image is absent: {optical_source}; stage media you own there or "
            f"set {env_name}")

    run_root = Path(tempfile.mkdtemp(prefix=f"rage128ps-{args.game}-"))
    # A distinct object, so the owned-run teardown can unregister exactly this
    # hook when it must keep a clone that may still be in use (#1890).
    setup_cleanup = functools.partial(shutil.rmtree, run_root, ignore_errors=True)
    if not args.keep_work:
        # Census artifacts used to live under this purge-prone directory, which
        # also left a 7.3 GB clone behind after every run.  Evidence now lives
        # separately; this hook covers setup failures before SlotRunner exists.
        atexit.register(setup_cleanup)
    artifact_default = (
        E2E / "artifacts" /
        f"rage128ps-{args.game}-{time.strftime('%Y%m%d-%H%M%S')}-{os.getpid()}"
    )
    artifacts = (args.artifact_dir or artifact_default).expanduser().resolve()
    if artifacts == run_root or run_root in artifacts.parents:
        raise SystemExit("--artifact-dir must be outside the disposable run directory")
    try:
        artifacts.mkdir(parents=True)
    except FileExistsError as exc:
        raise SystemExit(f"artifact directory already exists: {artifacts}") from exc
    print(
        f"RAGE128PS_ARTIFACTS path={artifacts} "
        f"work={run_root} keep_work={int(args.keep_work)}",
        flush=True,
    )
    media = run_root / "games-clone.dsk"
    subprocess.run(["cp", "-c", str(disk), str(media)], check=True)
    sacrifice_catalog_before: dict[str, dict[str, object]] | None = None
    if sacrifice_lifecycle_requested:
        # Hash the source and clone independently.  A changed source hash is
        # evidence about user-owned media, not permission to bless or rewrite
        # it; the lifecycle continues only on the already-created private clone.
        source_hash = sha256(disk)
        clone_hash = sha256(media)
        print(
            "RAGE128PS_MEDIA_PROVENANCE "
            f"source={disk} source_sha256={source_hash} "
            f"documented_sha256={DOCUMENTED_GAMES_DISK_SHA256} "
            f"documented_match={int(source_hash == DOCUMENTED_GAMES_DISK_SHA256)} "
            f"clone={media} clone_sha256={clone_hash} "
            f"clone_matches_source={int(clone_hash == source_hash)} "
            "source_write=none",
            flush=True,
        )
        if clone_hash != source_hash:
            raise RuntimeError("private games clone does not match its source")
        try:
            hfs_state = inspect_apm_hfs_clean_state(media)
        except (OSError, ValueError) as exc:
            print(
                "RAGE128PS_MEDIA_HFS initial=1 valid=0 "
                f"reason={type(exc).__name__}:{' '.join(str(exc).split())}",
                flush=True,
            )
            raise RuntimeError("private games clone has no inspectable classic HFS MDB") from exc
        print(
            "RAGE128PS_MEDIA_HFS initial=1 valid=1 "
            f"partition={hfs_state['partition']} "
            f"apm_block_size={hfs_state['apm_block_size']} "
            f"start_block={hfs_state['start_block']} "
            f"block_count={hfs_state['block_count']} "
            f"attributes=0x{hfs_state['attributes']:04x} "
            f"clean_unmounted={int(hfs_state['clean_unmounted'])} "
            "inspection=read-only repair_action=none",
            flush=True,
        )
        if args.sacrifice_fatal_frontier:
            sacrifice_catalog_before = sacrifice_catalog_snapshot(media)
            baseline = {
                path: {key: value for key, value in item.items() if key != "data"}
                for path, item in sorted(sacrifice_catalog_before.items())
            }
            baseline_path = artifacts / "sacrifice-catalog-before.json"
            baseline_path.write_text(
                json.dumps(baseline, indent=2, sort_keys=True) + "\n")
            print(
                "RAGE128PS_SACRIFICE_CATALOG_BEFORE "
                f"files={len(baseline)} manifest={baseline_path.name} pass=1",
                flush=True,
            )
    # SlotRunner rejects whitespace in env values. A private symlink also makes
    # the launched path immutable in the run record without renaming user media.
    optical = run_root / "game-disc.img"
    optical.symlink_to(optical_source)
    if args.stage_deus_ex_training_maps:
        stage_deus_ex_training_maps(media, optical, run_root)
    elif args.stage_deus_ex_retail_assets:
        stage_deus_ex_retail_assets(media, optical, run_root)
    if args.game == "deus-ex" and not args.finder_repaint_census:
        seed_deus_ex_rave(media, run_root)
    durable_dump_dir = artifacts / "uidump"
    durable_dump_dir.mkdir()
    dump_dir = run_root / "uidump"
    dump_dir.symlink_to(durable_dump_dir, target_is_directory=True)
    frame_lifecycle = os.environ.get("NS_M18_RAGE128PS_FRAME_LIFECYCLE", "0") not in ("", "0")
    frame_receipts = artifacts / "frame-receipts"
    runtime_frame_receipts = run_root / "frame-receipts"
    frame_run_nonce = secrets.token_hex(8)
    if frame_lifecycle:
        frame_receipts.mkdir()
        runtime_frame_receipts.symlink_to(frame_receipts, target_is_directory=True)

    extra_env = {
        "NS_EXPERIMENTAL_ATI_RAGE128PS_NDRV": str(ndrv),
        "NS_M18_ATAPI_IMAGE": str(optical),
        # The native disk and optical drive share dev_ata's authentic
        # taskfile. Device 0 stays the boot disk; device 1 is the CD. The
        # separate dev_atapi aperture is diagnostic-only and would not be
        # discovered through the ata-3 OF node used by this system.
        "NS_M18_ATAPI_DEVICE": "1",
    }
    if frame_lifecycle:
        extra_env.update({
            "NS_M18_RAGE128PS_FRAME_LIFECYCLE": "1",
            # Hand the emulator the real directory, never the run_root symlink.
            # vnc_server.cpp opens it with O_NOFOLLOW and rejects anything that is
            # not a caller-owned, non-group/other-writable directory. A symlink
            # fails that check, so the RFB receipt lane printed "disabled: unsafe
            # receipt directory" and every census run with FRAME_LIFECYCLE=1 died at
            # its first joined Finder capture. That has been true since the
            # artifacts moved out of run_root (#1000).
            # The symlink stays only as a convenience view inside run_root.
            "NS_M18_RAGE128PS_FRAME_RECEIPT_DIR": str(frame_receipts),
            "NS_M18_RAGE128PS_FRAME_RUN_NONCE": frame_run_nonce,
        })
    # SlotRunner deliberately builds an explicit child environment. Forward
    # only named texture gates (default-off experiments, plus GENERAL_UPLOAD's
    # "=0" opt-out since #2862) so the printed boot command
    # certifies which causal arm ran; implicit shell inheritance previously
    # made a healthy zero indistinguishable from a gate that never fired.
    for name in ("NS_M18_RAGE128PS_LOWER_UPLOAD",
                 "NS_M18_RAGE128PS_LARGE_UPLOAD",
                 "NS_M18_RAGE128PS_GENERAL_UPLOAD",
                 "NS_M18_RAGE128PS_TEX_CACHE_SPLIT",
                 "NS_M18_RAGE128PS_TOPOLOGY_EXPAND",
                 "NS_M18_RAGE128PS_FINDER_HOSTDATA",
                 # #888 renderer selection must be visible in the printed slot
                 # contract; inherited-only Metal would make a CPU run look armed.
                 "NS_M18_RAGE128PS_3D_BACKEND",
                 "NS_M18_RAGE128PS_3D_COMPARE",
                 "NS_M18_RAGE128PS_3D_DEFER",
                 "NS_M18_RAGE128PS_3D_DEFER_COMPARE",
                 "NS_M18_RAGE128PS_3D_ASYNC_CENSUS",
                 "NS_M18_RAGE128PS_3D_ASYNC",
                 "NS_M18_RAGE128PS_3D_ASYNC_COMPARE",
                 "NS_M18_RAGE128PS_3D_ASYNC_CHAIN_CENSUS",
                 "NS_M18_RAGE128PS_3D_ASYNC_CHAIN",
                 "NS_M18_RAGE128PS_3D_RESOURCE_CACHE",
                 "NS_M18_RAGE128PS_3D_TIMING",
                 # These diagnostics must reach the emulator as explicit sheep
                 # overlays. SlotRunner inherits the harness environment, but
                 # inherited variables are not part of the boot profile contract.
                 "NS_M18_RAGE128_PIXEL_LEDGER",
                 "NS_M18_RAGE128_PIXEL_POINTS_FILE",
                 "NS_M18_ATI_WATCH_MANIFEST",
                 "NS_M18_ATI_WATCH_RUN_NONCE",
                 "NS_RAGE128_VISIBLE_WRITER_PROBE",
                 "NS_RAGE128_REPAINT_LEDGER",
                 # The packet/PixMap join is read-only, but it still must be an
                 # explicit child overlay so an inherited shell flag cannot make
                 # an unarmed run look like a measured absence.
                 "NS_M18_RAGE128PS_PACKET_PIXMAP_OWNER",
                 "NS_VNC_INPUT_TRACE",
                 # DSErrCode ($AF0) transition samples, so ss-screen-verdict can
                 # read a guest SysError from this run's log (#1969).
                 "NS_UI_AUTH",
                 # Native SDL/VNC receipt is only the producer boundary. This
                 # bounded ADB ledger proves NewWorld's hardware-input ring
                 # subsequently delivered each keyboard edge to guest Talk-R0.
                 "NS_ADB_KEY_TRACE",
                 # The interpreter and JIT TraceDBs are separate observation
                 # realms. Forward both explicitly so a missing overlay cannot make
                 # an unarmed interpreter seam look like a measured zero.
                 "NS_M18_TRACEDB",
                 "NS_M18_TRACEDB_JIT",
                 "NS_M18_TRACEDB_REGIONS",
                 "NS_M18_TRACEDB_JIT_CAP",
                 "NS_M18_TRACEDB_JIT_PCS",
                 "NS_JIT_NO_CHAIN",
                 # A runtime JIT differential is meaningful only when the
                 # isolated child receives the named range. Silently dropping
                 # it made an apparent interpreter arm execute the JIT path.
                 "NS_JIT_INTERP_RANGE",
                 # Interpreter-only probes must be explicit overlays too. A
                 # dropped trace request otherwise makes a boot look like a
                 # silent target instead of an unarmed instrument.
                 "NS_M18_DECODE_TRACE",
                 # Boundary and repair A/Bs must be explicit child inputs. The
                 # harness otherwise drops shell overrides, making a rollback
                 # or detector arm look like a silent population result.
                 "NS_M18_DR_STACK_TRANSITIONS",
                 # GetSharedLibrary is the first faithful discriminator for
                 # Sacrifice's AGL/DrawSprocket startup chain.  SlotRunner does
                 # not inherit the parent shell, so dropping this observer
                 # would turn an unarmed run into a plausible "no library"
                 # result.  Forwarding only arms the existing read-only census.
                 "NS_M18_GSL_CENSUS",
                 # Exact installed-app signatures join the FileMappingAvailable
                 # result to the fatal reason in both execution engines. It is
                 # observation-only, but must be explicit in the slot record.
                 "NS_SACRIFICE_VM_DECISION",
                 "NS_REPAIR_DEBUG",
                 "NS_M18_STEP_TRACE",
                 "NS_JIT_TRACE_RING",
                 "NS_JIT_WATCH_ADDR",
                 "NS_JIT_WATCH_DUMPS",
                 "NS_JIT_CHAIN_BREAK_PC",
                 "NS_PROBE_PC",
                 "NS_PROBE_GATE_SKIP",
                 "NS_PROBE_GATE_CAP",
                 "NS_M18_PAGED_READ",
                 "NS_M18_R100_PIXMAP_HANDOFF",
                 "NS_M18_RAGE128PS_SELECTED_SINK",
                 "NS_M18_EXIT_TO_SHELL_TRACE",
                 "NS_M18_XCUR_TRACE",
                 # Profiling is explicit because SlotRunner does not inherit
                 # the shell. Dropping these vars produces a plausible empty
                 # profile, so the Finder-stage banner below is mandatory.
                 "NS_JIT_PROFILE",
                 "NS_JIT_PROFILE_PC",
                 "NS_JIT_PROFILE_DISASM",
                 # Exact hot-loop inline latch: forwarding is part of the
                 # evidence identity, and unlike a dispatcher probe it does
                 # not turn the observed SFX spin into the workload.
                 "NS_JIT_SFX_QUEUE_PROBE",
                 "NS_JIT_TARGET_WORDS",
                 "NS_JIT_TARGET_WORDS_FOLLOW",
                 "NS_JIT_TARGET_WORDS_R1_WORDS",
                 "NS_JIT_TARGET_WORDS_R3_WORDS",
                 "NS_JIT_TARGET_WORDS_R4_WORDS",
                 "NS_JIT_TARGET_WORDS_R3_PTR_OFFSET",
                 "NS_JIT_TARGET_WORDS_R3_PTR_WORD_OFFSET",
                 "NS_JIT_TARGET_WORDS_QUIET",
                 "NS_M18_AUDIO_CENSUS",
                 # Forward the #992 refill override explicitly so a durable
                 # launch record proves either the treatment or its recovery
                 # opt-out instead of silently dropping the inherited value.
                 "NS_M18_AUDIO_REFILL",
                 "NS_M18_AUDIO_NATIVE_PASSTHROUGH",
                 "NS_M18_AUDIO_CALLBACK_PROBE",
                 "NS_M18_AUDIO_FULL_HLE_BRIDGE",
                 # The profile defaults to SDL's /dev/null disk sink for
                 # deterministic automation. Explicit forwarding permits an
                 # authenticated audible/CoreAudio arm without bypassing slots.
                 "SDL_AUDIODRIVER",
                 "SDL_AUDIO_DISK_OUTPUT_FILE",
                 # Native completion evidence must conserve the whole modeled
                 # interrupt route, not stop at the SDL retirement producer.
                 "NS_IRQ_TRACE",
                 "NS_PIC_TRACE",
                 "NS_M18_IRQ_TRACE",
                 "NS_NW_HOSTIRQ_EDGE_TRACE",
                 "NS_JIT_PHASE_AUTO",
                 "NS_JIT_PHASE_PC",
                 "NS_JIT_PHASE_SPAN",
                 "NS_JIT_NATIVE_MAP",
                 # The point is part of the evidence identity. Forward it by
                 # name so the recorded child command proves which native
                 # guest pixel was measured instead of relying on shell state.
                 "NS_M18_RAGE128PS_FRAME_REGION_POINT",
                 "NS_M18_RAGE128PS_FRAME_REGION_SELECT"):
        if name in os.environ:
            extra_env[name] = os.environ[name]

    if extra_env.get("NS_M18_RAGE128PS_SELECTED_SINK", "0") not in ("", "0"):
        # The selected sink is observed in the C dispatcher, while ordinary JIT
        # chains enter after that hook. Break only the measured Ps converter
        # store block: global no-chain made Finder too slow to consume the close,
        # and interpreting this block would discard the inline TraceDB oracle.
        extra_env.setdefault("NS_JIT_CHAIN_BREAK_PC", "0x103e6638")

    runner_timeout = (lifecycle_slot_timeout(
        args.repair_readiness_seconds, args.lifecycle_remaining_seconds)
        if sacrifice_lifecycle_requested
        else DEUS_EX_GAMEPLAY_SLOT_TIMEOUT_SECONDS
        if args.deus_ex_training_gameplay else 600)
    ready_timeout = (args.repair_readiness_seconds
                     if sacrifice_lifecycle_requested else args.ready_timeout)
    if sacrifice_lifecycle_requested:
        print(
            "RAGE128PS_LIFECYCLE_BUDGET "
            f"startup_allowance_seconds={SACRIFICE_STARTUP_ALLOWANCE_SECONDS:g} "
            f"repair_readiness_seconds={args.repair_readiness_seconds:g} "
            f"remaining_seconds={args.lifecycle_remaining_seconds:g} "
            f"slot_timeout_seconds={runner_timeout} "
            f"covers_sum={int(runner_timeout >= SACRIFICE_STARTUP_ALLOWANCE_SECONDS + ready_timeout + args.lifecycle_remaining_seconds)} "
            "same_boot=1 active_repair_action=none timeout_verdict=INCONCLUSIVE",
            flush=True,
        )
    runner = SlotRunner(
        media, dump_dir, args.slot, profile=PROFILE,
        extra_env=extra_env,
        # Extended loading controls plus one authenticated in-VM relaunch can
        # exceed the shared 360-second default without being a hung emulator.
        timeout=runner_timeout,
    )
    vnc = None
    io_sampler = None
    launched = False
    sacrifice_fatal_authenticated = False
    sacrifice_fatal_dismiss_since: int | None = None
    game_frame_receipts: list[dict[str, str]] = []
    frame_pacing_valid = not bool(args.frame_pacing_seconds)
    # Vacuously true unless --relaunch-after-quit asks for the second launch, and
    # initialised here so an early return cannot leave it unbound.
    relaunch_valid = True
    repair_stats: dict[str, bool] = {}
    launch_started = time.monotonic()

    def launch_stage(name: str) -> None:
        """Expose launcher latency so fixed waits are removed from evidence."""
        print(
            "RAGE128PS_LAUNCH_STAGE "
            f"stage={name} elapsed_ms="
            f"{int((time.monotonic() - launch_started) * 1000)}",
            flush=True,
        )

    try:
        runner.start()
        transport = session.resolve_console_transport()
        if frame_lifecycle:
            port = runner.vnc_port()
            if not port or not wait_for_port(port, timeout=20.0):
                raise RuntimeError("Ps VNC endpoint did not become reachable")
            # #1890: connect as a lease-checked action and keep the client
            # LeaseBoundClient-wrapped, as the other slot runners do: every VNC
            # call re-proves the pinned lease immediately before and after it, so
            # a successor guest on this slot's port is never sent input or filed
            # as our pixels.  close() stays unguarded: it only drops our socket.
            vnc = runner.guarded_client(runner.action(lambda: Vnc(
                port=port,
                frame_receipt_dir=frame_receipts,
                frame_run_nonce=frame_run_nonce,
            )))
        elif transport == "vnc":
            port = runner.vnc_port()
            if not port or not wait_for_port(port, timeout=20.0):
                raise RuntimeError("Ps VNC endpoint did not become reachable")
            vnc = runner.guarded_client(runner.action(lambda: Vnc(port=port)))
        else:
            vnc = runner.attach_console(timeout=20.0, guarded=True)
        # NS_JIT_NO_CHAIN and instruction-level producer traces deliberately
        # reduce throughput. Keep the normal deadline unchanged, but let those
        # observational arms wait rather than manufacture a false boot wall.
        finder_ready = drive._await_ready(
            runner, ready_timeout, vnc=vnc, artifacts=artifacts,
            stats=repair_stats)
        completed_alert_dismissed = int(bool(
            repair_stats.get("host_repair_dismissed", False)))
        if not finder_ready:
            if sacrifice_lifecycle_requested:
                print(
                    "RAGE128PS_LIFECYCLE_READINESS "
                    f"budget_seconds={ready_timeout:g} ready=0 "
                    f"completed_alert_dismissed={completed_alert_dismissed} "
                    "active_repair_action=none same_boot=1 "
                    "verdict=INCONCLUSIVE narrative_status=UNMEASURED",
                    flush=True,
                )
                # Returning from inside the try still executes the common final
                # capture, connection close, reactor shutdown, leased-runner
                # termination, and clone cleanup below.
                return lifecycle_readiness_exit_code(False, True)
            raise RuntimeError("Ps Finder did not emit the settled positive control")
        if sacrifice_lifecycle_requested:
            print(
                "RAGE128PS_LIFECYCLE_READINESS "
                f"budget_seconds={ready_timeout:g} ready=1 "
                f"completed_alert_dismissed={completed_alert_dismissed} "
                "active_repair_action=none "
                "same_boot=1 verdict=PASS",
                flush=True,
            )
        launch_stage("finder-ready")
        if "NS_JIT_PROFILE" in extra_env:
            banner = "[JIT] NS_JIT_PROFILE on"
            fired = banner in runner.log_text()
            print(
                "RAGE128PS_JIT_PROFILE_CONTROL "
                f"requested=1 banner={int(fired)} verdict="
                f"{'PASS' if fired else 'FAIL'}",
                flush=True,
            )
            if not fired:
                raise RuntimeError("requested JIT profiler did not arm")
        finder_frame = artifacts / "01-finder.png"
        # READY proves guest state, not Finder input focus. Eight seconds is a
        # measured guest-side boundary: a one-second fast path still produced a
        # coherent Desktop receipt, but three type-to-select/Open retries were
        # ignored. Keep this wait until a positive focus oracle replaces it;
        # otherwise launcher speed manufactures a false game/driver failure.
        time.sleep(8.0)
        if frame_lifecycle:
            control = vnc.capture_joined(str(finder_frame))
            print(
                "RAGE128PS_FRAME_CONTROL "
                f"capture_nonce={control['capture_nonce']} "
                f"request={control['request']} "
                f"refresh_generation={control['refresh_generation']} "
                f"rgb_fnv1a64={control['rgb_fnv1a64']}",
                flush=True,
            )
        else:
            vnc.capture(str(finder_frame))
        finder_observation = finder_visual.analyze_finder_frame(finder_frame)
        rpc_endpoint = socket_path_from_log(runner.log_text())
        if rpc_endpoint is None:
            raise RuntimeError("GET_STATS endpoint absent at Finder positive control")
        io_sampler = Rage128PsIoSampler(rpc_endpoint, runner)
        io_sampler.sample("finder")
        desktop_point = finder_visual.discover_desktop_point(finder_frame)
        if desktop_point is None:
            raise RuntimeError("could not prove a blank Finder wallpaper target")
        # Disk First Aid dismissal can leave Finder frontmost in telemetry but
        # not owning keyboard focus. Select a measured wallpaper patch rather
        # than a fixed coordinate that an ATI stale window could cover.
        vnc.click_when_converged(*desktop_point, settle=1.5)

        # Close persisted Finder windows one at a time until the semantic APP
        # observer proves Desktop. Option-Command-W left the old Sacrifice icon
        # selected even though its window closed, so a later Command-O reopened
        # the wrong volume. A title gate avoids both the fixed-count and stale-
        # framebuffer traps.
        # A joined frame with no coherent Finder window is already the Desktop
        # launch root. Sending Command-W in that state creates no APP transition,
        # so the old loop paid six timeouts for evidence that could never fire.
        # Keep the focus click above: READY/Desktop state does not prove that the
        # Finder owns keyboard focus after Disk First Aid has been dismissed.
        at_desktop = not finder_observation.has_open_window
        if at_desktop:
            launch_stage("finder-root-visible")
        else:
            for _ in range(6):
                since = drive._nlines(runner)
                vnc.key("super-w")
                vnc.key_up("meta")
                if drive._await_since(
                        runner, since,
                        lambda event: event.app == "Finder" and event.title == "Desktop",
                        4.0 * args.control_timeout_scale,
                        "Finder Desktop launch root") is not None:
                    at_desktop = True
                    launch_stage("finder-root-closed")
                    break
        if not at_desktop:
            raise RuntimeError("Finder did not close its persisted windows")
        if args.finder_repaint_census:
            # A structural "window closed" event is insufficient for ATI: stale
            # pixels previously left the old window visible after Finder had
            # processed Command-W.  Use one known volume and compare only the
            # desktop below the changing menu-bar clock.  The same wallpaper
            # click before and after also removes icon-selection as a confound.
            with Image.open(finder_frame) as finder_image:
                cursor_park = (finder_image.width // 2, finder_image.height - 8)
            desktop_control = artifacts / "02-finder-desktop-control.png"
            vnc.click_when_converged(*desktop_point, settle=0.5)
            # Cursor pixels are not Finder repaint output. Park below the exact
            # footprint oracle before both digests so a successful menu action
            # cannot move the pointer into the window and manufacture failure.
            vnc.move(*cursor_park, settle=0.5)
            vnc.capture(str(desktop_control))
            io_sampler.sample_finder_hostdata("desktop-control")
            if finder_pixel_points is not None:
                # Publish the actual frame before inviting selection. The file
                # was proven absent before boot; an external temp+rename now
                # binds all four points to this run instead of a historical image.
                print(
                    "RAGE128PS_FINDER_PIXEL_POINTS_WAITING "
                    f"screenshot={desktop_control} "
                    f"points_file={finder_pixel_points} timeout=120",
                    flush=True,
                )
                deadline = time.monotonic() + 120.0
                while (not finder_pixel_points.is_file() and
                       time.monotonic() < deadline):
                    time.sleep(0.1)
                if not finder_pixel_points.is_file():
                    raise RuntimeError(
                        "Finder pixel points were not atomically published within 120s")
                print(
                    "RAGE128PS_FINDER_PIXEL_POINTS_PUBLISHED "
                    f"points_file={finder_pixel_points}",
                    flush=True,
                )
            menu_before = artifacts / "02-finder-file-menu-before.png"
            menu_open = artifacts / "02-finder-file-menu-open.png"
            menu_snapshot = uidump.snapshot(str(dump_dir), timeout=5.0)
            menu_bar = menu_snapshot.menu_bar
            menu_titles = ([] if menu_bar is None else
                           [menu.title for menu in menu_bar.menus])
            file_menu = menu_bar.menu("File") if menu_bar is not None else None
            menu_screen = menu_snapshot.raw.get("screen") or {}
            menu_width = int(menu_screen.get("width", 0))
            menu_height = int(menu_screen.get("height", 0))
            menu_bar_height = 0 if menu_bar is None else int(menu_bar.height or 0)
            semantic_owner = (at_desktop and not menu_snapshot.modal_active and
                              menu_bar is not None and menu_bar_height == 20 and
                              menu_width >= 300 and menu_height >= 140)
            if not semantic_owner:
                raise RuntimeError(
                    "Finder File-menu positive control lacks semantic ownership: "
                    f"desktop={int(at_desktop)} "
                    f"modal={int(menu_snapshot.modal_active)} "
                    f"menu_bar={int(menu_bar is not None)} "
                    f"menu_bar_height={menu_bar_height} "
                    f"menu_titles={menu_titles!r} "
                    f"screen={menu_width}x{menu_height}")
            vnc.capture(str(menu_before))
            # Desktop ownership and the non-modal 20-pixel menu bar prove where
            # the click lands. Backend A can publish an empty menu inventory for
            # this NDRV, so `menus=[]` is UNKNOWN rather than evidence that File
            # is absent. The measured 9.2.2 title center supplies only the pointer
            # coordinate; hold-open/cancel remains the authentic menu helper.
            vnc.open_menu_and_capture(55, str(menu_open), settle=1.0)
            with Image.open(menu_before) as before_image, Image.open(menu_open) as open_image:
                if before_image.size != open_image.size:
                    raise RuntimeError("Finder File-menu control changed frame geometry")
                width, height = before_image.size
                control_box = (20, 20, min(250, width), min(320, height))
                before_pixels = before_image.convert("RGB").crop(control_box).tobytes()
                open_pixels = open_image.convert("RGB").crop(control_box).tobytes()
            menu_visual_change = before_pixels != open_pixels
            # The UI dump can observe the menu one refresh before the first held
            # gesture reaches VNC. That helper cancels after its PNG, so retry
            # the authentic gesture with a longer settle; semantic ownership
            # alone is never accepted as visual evidence.
            for _ in range(2):
                if menu_visual_change:
                    break
                vnc.open_menu_and_capture(55, str(menu_open), settle=2.0)
                with Image.open(menu_open) as open_image:
                    open_pixels = open_image.convert("RGB").crop(
                        control_box).tobytes()
                menu_visual_change = before_pixels != open_pixels
            print(
                "RAGE128PS_FINDER_MENU_CONTROL "
                "semantic_owner=1 "
                f"menu_bar_height={menu_bar_height} "
                f"menu_inventory={len(menu_titles)} "
                f"file_reported={int(file_menu is not None)} "
                f"file_enabled={int(file_menu.enabled) if file_menu else -1} "
                f"file_items={len(file_menu.items) if file_menu else -1} "
                f"screen={menu_width}x{menu_height} "
                f"visual_change={int(menu_visual_change)} "
                f"control_box={','.join(map(str, control_box))} "
                f"screenshot={menu_open}",
                flush=True,
            )
            if not menu_visual_change:
                raise RuntimeError("Finder File menu did not visibly open")
            # Open the desktop's Sacrifice icon directly. Selecting the nested
            # icon inside E2E Games can emit a transient title event without
            # opening it, leaving the ledger bound to an earlier close.
            open_selected(runner, vnc, dump_dir, "Sacrifice", settle=0.5,
                          timeout_scale=args.control_timeout_scale)
            finder_open = artifacts / "02-finder-open.png"
            vnc.capture(str(finder_open))
            io_sampler.sample_finder_hostdata("finder-open")
            open_observation = finder_visual.analyze_finder_frame(finder_open)
            if finder_watch_manifest is not None:
                # Park before Command-W so the authenticated close remains the
                # final input action. Moving after the close invalidates the
                # immutable writer boundary even when the pixels look right.
                vnc.move(*cursor_park, settle=0.5)
            since = drive._nlines(runner)
            vnc.key("super-w")
            # Composite keyPress normally releases Meta, but this explicit
            # release is part of the measured close chord/action and prevents
            # an interrupted VNC combo from leaving later input modified.
            vnc.key_up("meta")
            closed_event = drive._await_since(
                runner, since,
                lambda event: event.app == "Finder" and event.title == "Desktop",
                4.0 * args.control_timeout_scale,
                "Finder repaint close") is not None
            if finder_watch_manifest is None:
                vnc.click_when_converged(*desktop_point, settle=0.75)
                vnc.move(*cursor_park, settle=0.5)
            finder_closed = artifacts / "02-finder-closed.png"
            vnc.capture(str(finder_closed))
            io_sampler.sample_finder_hostdata("finder-closed")
            closed_observation = finder_visual.analyze_finder_frame(finder_closed)
            if finder_watch_manifest is not None:
                # Keep the authenticated close action live while an external
                # selector hashes this exact persisted frame and atomically
                # publishes its four observed points. Without this barrier the
                # guest can shut down before the selected-sink join ever fires.
                print(
                    "RAGE128PS_FINDER_WATCH_MANIFEST_WAITING "
                    f"screenshot={finder_closed} "
                    f"manifest_file={finder_watch_manifest} timeout=120",
                    flush=True,
                )
                deadline = time.monotonic() + 120.0
                while (not finder_watch_manifest.is_file() and
                       time.monotonic() < deadline):
                    time.sleep(0.1)
                if not finder_watch_manifest.is_file():
                    raise RuntimeError(
                        "Finder ATI watch manifest was not atomically published "
                        "within 120s")
                print(
                    "RAGE128PS_FINDER_WATCH_MANIFEST_PUBLISHED "
                    f"manifest_file={finder_watch_manifest}",
                    flush=True,
                )

            structural_close = finder_visual.closed_window(
                open_observation, closed_observation)
            # The VNC frame includes the independently moving guest cursor, so
            # a whole-desktop digest false-fails an otherwise exact repaint.
            # Hash the footprint proved by the observed title bar instead: any
            # stale Finder body or scrollbar remains inside this rectangle,
            # while the menu clock and Control Strip are deliberately excluded.
            if open_observation.windows:
                left, top, right, _ = open_observation.windows[0].title_bounds
                with Image.open(finder_open) as image:
                    repaint_box = (left, top, right, image.height - 32)
            else:
                repaint_box = (0, 20, 0, 20)
            cursor_outside_repaint = not (
                repaint_box[0] <= cursor_park[0] < repaint_box[2] and
                repaint_box[1] <= cursor_park[1] < repaint_box[3])

            def repaint_digest(path: Path) -> str:
                with Image.open(path) as image:
                    pixels = image.convert("RGB").crop(repaint_box).tobytes()
                return hashlib.sha256(pixels).hexdigest()

            control_digest = repaint_digest(desktop_control)
            closed_digest = repaint_digest(finder_closed)
            exact_restore = bool(open_observation.windows) and (
                cursor_outside_repaint and control_digest == closed_digest)
            print(
                "RAGE128PS_FINDER_REPAINT "
                f"open_window={int(open_observation.has_open_window)} "
                f"close_event={int(closed_event)} "
                f"structural_close={int(structural_close)} "
                f"exact_window_footprint_restore={int(exact_restore)} "
                f"repaint_box={','.join(map(str, repaint_box))} "
                f"cursor_park={cursor_park[0]},{cursor_park[1]} "
                f"cursor_outside_repaint={int(cursor_outside_repaint)} "
                f"control_rgb_sha256={control_digest} "
                f"closed_rgb_sha256={closed_digest}",
                flush=True,
            )
            io_sampler.sample("finder-repaint-closed")
            io_sampler.close()
            io_sampler = None
            vnc.close()
            vnc = None
            runner.request_shutdown()
            code = runner.wait(timeout=20.0)
            if code is None:
                os.kill(runner._emulator_pid(), signal.SIGTERM)
                code = runner.wait(timeout=15.0)
            print(f"ARTIFACTS={artifacts} EXIT={code}", flush=True)
            return 0 if (closed_event and structural_close and exact_restore) else 1
        if args.game == "sacrifice" and sacrifice_lifecycle_requested:
            close_sacrifice_optical_autowindow(
                runner, vnc, dump_dir, args.control_timeout_scale)
            launch_stage("sacrifice-optical-window-settled")
        # The exact APP title transition is the folder-open barrier; the next
        # selector retains its measured two-second ADB convergence.
        open_selected(runner, vnc, dump_dir, "E2E Games", settle=0.0,
                      timeout_scale=args.control_timeout_scale)
        launch_stage("games-volume-open")
        game_folder_snap = open_selected(
            runner, vnc, dump_dir, folder, settle=0.0,
            timeout_scale=args.control_timeout_scale,
            parent_title="E2E Games")
        game_folder_front = (None if game_folder_snap is None else
                             game_folder_snap.front_window())
        game_folder_ptr = (None if game_folder_front is None else
                           game_folder_front._d.get("ptr"))
        if not game_folder_ptr:
            raise RuntimeError(
                "installed game-folder window has no stable pointer identity")
        launch_stage("game-folder-open")
        # This capture is also an RFB/Finder synchronization point: without it,
        # the application-front observer can race the still-selected app icon
        # and the subsequent viewport click lands in Finder. Keep it even in
        # fast mode; it prevents a quick, healthy-looking zero-3D measurement.
        vnc.capture(str(artifacts / "02-game-folder.png"))

        since = drive._nlines(runner)
        open_selected(runner, vnc, dump_dir, app, settle=0.2,
                      expect_finder=False,
                      timeout_scale=args.control_timeout_scale,
                      parent_title=folder,
                      parent_window_ptr=game_folder_ptr)
        launched = drive._await_since(
            runner, since,
            lambda event: event.app != "Finder" and app.lower() in event.app.lower(),
            90.0 * args.control_timeout_scale, f"{app} front application",
        ) is not None
        if launched:
            launch_stage("game-front")
        if launched and args.sacrifice_fatal_frontier:
            if drive._await_since(
                    runner, since,
                    lambda event: event.app == "Sacrifice" and event.modal,
                    90.0 * args.control_timeout_scale,
                    "Sacrifice-owned fatal modal") is None:
                raise RuntimeError("Sacrifice did not publish its fatal modal")
            fatal_snap, fatal_dialog, fatal_text_rgb_sha256 = await_sacrifice_fatal_ui(
                vnc, dump_dir, artifacts, 15.0 * args.control_timeout_scale)
            sacrifice_fatal_dismiss_since = dismiss_sacrifice_fatal(
                runner, vnc, dump_dir, artifacts, fatal_snap, fatal_dialog,
                fatal_text_rgb_sha256, args.control_timeout_scale)
            sacrifice_fatal_authenticated = True
            launch_stage("sacrifice-fatal-authenticated")
        game_capture_started = time.monotonic()
        if launched and args.fast_iteration and args.game == "deus-ex":
            # Reuse the proven pre-click capture and held-click handshake. The
            # front-application observer fires while the package launcher can
            # still be loading, so a blind early click produces a fast but
            # irrelevant zero-3D run. Fast mode removes only later redundant
            # bursts and waits, never this synchronization/positive control.
            retry_started = await_deus_ex_viewport_or_retry(
                runner, vnc, dump_dir, artifacts, app=app, folder=folder,
                timeout_scale=args.control_timeout_scale,
                launch_stage=launch_stage)
            if retry_started is not None:
                game_capture_started = retry_started
            launch_stage("game-viewport")
            game_frame_receipts.extend(capture_deus_ex_click_transition(
                vnc, artifacts, game_capture_started, 0.0,
                args.deus_ex_transition_seconds, compact=True))
        elif launched and args.click_deus_ex_intro:
            game_frame_receipts.extend(capture_deus_ex_click_transition(
                vnc, artifacts, game_capture_started, intro_click_delay,
                args.deus_ex_transition_seconds))
        gameplay_valid = True
        if launched and args.deus_ex_menu_action:
            game_frame_receipts.extend(capture_deus_ex_menu_action(
                vnc, artifacts, game_capture_started,
                args.deus_ex_menu_action,
                io_sampler,
                compact=(args.fast_iteration and not
                         args.deus_ex_extended_training_observation),
                probe_loading_escape=args.probe_deus_ex_loading_escape))
        if launched and args.deus_ex_training_gameplay:
            gameplay_receipts, gameplay_valid = capture_deus_ex_training_gameplay(
                runner, vnc, artifacts, game_capture_started)
            game_frame_receipts.extend(gameplay_receipts)
        if launched and args.frame_pacing_seconds:
            pacing_receipts, frame_pacing_valid = capture_frame_pacing(
                vnc, artifacts, game_capture_started, args.frame_pacing_seconds)
            game_frame_receipts.extend(pacing_receipts)
        if launched and not args.fast_iteration:
            # A single late frame missed transient animated 3D states. Keep a
            # small post-frontmost burst as diagnostic evidence only; hashes
            # and pixel fractions deliberately do not affect the census gate.
            for index in range(1, 9):
                time.sleep(1.0)
                receipt = capture_burst_frame(
                    vnc,
                    artifacts / f"03-game-burst-{index:02d}-{index:02d}s.png",
                    index, game_capture_started,
                )
                if receipt is not None:
                    game_frame_receipts.append(receipt)
        if launched and args.game == "deus-ex" and not args.fast_iteration:
            # Give the RAVE viewport time to replace the launcher backdrop;
            # the screenshot and PM4 positive controls decide whether it did.
            time.sleep(7.0)
        if not args.fast_iteration:
            time.sleep(max(0.0, args.hold_seconds))
        final_frame = artifacts / "03-game-census.png"
        receipt = capture_game_frame(
            vnc, final_frame, "final", 0, game_capture_started)
        if receipt is not None:
            game_frame_receipts.append(receipt)
        if launched and args.game == "deus-ex":
            emit_deus_ex_final_visual(final_frame)
        if frame_lifecycle:
            capture_exact_coverage(
                vnc, artifacts, game_frame_receipts, game_capture_started)
        unique_exact = sum(frame_receipt_unique_exact(item)
                           for item in game_frame_receipts)
        app_exited = False
        app_exit_route = "none"
        exit_profile_started = False
        exit_profile_start_generation = ""
        if launched and (not args.fast_iteration or
                         sacrifice_lifecycle_requested or
                         args.deus_ex_extended_training_observation or
                         args.close_game_before_shutdown):
            # Long diagnostic arms preserve the disposable disk specifically
            # so the game's -log stream can be inspected. Ask the app to quit
            # and flush it before VM teardown. Qualification fast arms opt in
            # after scoring so terminal renderer ledgers cannot sample an open
            # PM4 launch from the SIGTERM dump thread and call it a clean drain.
            deus_ex_capture = False
            if args.game == "deus-ex" and args.close_game_before_shutdown:
                final_frame = prepare_deus_ex_exit_menu(
                    vnc, final_frame,
                    DEUS_EX_EXIT_MENU_TIMEOUT_SECONDS *
                    args.control_timeout_scale)
                if args.profile_deus_ex_pre_exit:
                    # Match the failed-exit arm's full semantic deadline: the
                    # fixed key/dialog settles plus the scaled Finder wait. No
                    # input is sent in this interval, so its profile is a real
                    # pre-confirmation control rather than an earlier launch phase.
                    pre_exit_duration = (
                        DEUS_EX_EXIT_POINTER_SETTLE_SECONDS +
                        DEUS_EX_EXIT_SELECTION_SETTLE_SECONDS +
                        DEUS_EX_EXIT_CONFIRM_SETTLE_SECONDS +
                        DEUS_EX_EXIT_CLICK_HOLD_SECONDS +
                        DEUS_EX_EXIT_RESULT_SETTLE_SECONDS +
                        args.deus_ex_exit_observation_seconds)
                    capture_deus_ex_pre_exit_profile(
                        io_sampler.client, artifacts, pre_exit_duration)
                if args.profile_deus_ex_exit:
                    start_stats = phase_profile.request_and_wait(
                        io_sampler.client, phase_profile.PROFILE_START, "active")
                    exit_profile_started = True
                    exit_profile_start_generation = start_stats.get(
                        "cache_generation", "")
                since, deus_ex_capture = quit_deus_ex_from_menu(
                    runner, vnc, final_frame, io_sampler.client)
                print(
                    "RAGE128PS_DEUS_EX_EXIT_OBSERVATION "
                    f"seconds={args.deus_ex_exit_observation_seconds:.3f} "
                    "authority=Finder-return",
                    flush=True,
                )
            else:
                since = (sacrifice_fatal_dismiss_since
                         if args.sacrifice_fatal_frontier
                         else drive.quit_app(runner, vnc))
            try:
                app_exited = drive._await_front_app(
                    runner, since, "Finder", app,
                    timeout=args.deus_ex_exit_observation_seconds) is not None
                if app_exited:
                    app_exit_route = "application"
                elif args.game == "deus-ex" and args.close_game_before_shutdown:
                    # Only reached when the quit FAILED, so this is the forensic
                    # path. Same rule as the arm: if the probe was not enabled
                    # there is no capsule to freeze, and that must be reported
                    # rather than replacing the real failure with an RPC error.
                    freeze_deus_ex_sfx_postmortem(io_sampler.client, artifacts)
            finally:
                if deus_ex_capture:
                    release_deus_ex_mouse_capture(runner, io_sampler.client)
                if exit_profile_started:
                    exit_profile_started = False
                    freeze_deus_ex_jit_profile(
                        io_sampler.client, artifacts, "exit",
                        exit_profile_start_generation)
        finder_required = (args.close_game_before_shutdown or
                           sacrifice_lifecycle_requested)
        print(
            "RAGE128PS_APP_EXIT "
            f"requested={int(finder_required)} "
            f"exited={int(app_exited)} route={app_exit_route}",
            flush=True,
        )
        # Relaunch leg. A game that starts and quits once has not been shown to
        # be usable: the interesting failure is state the first run left behind
        # (a sound channel never disposed, a driver never reopened), which only a
        # second launch exposes. Requiring the viewport again -- not merely a
        # front-application event -- is what makes this a real gate, since the
        # front-app observer fires while the package launcher is still loading.
        relaunch_valid = True
        if args.relaunch_after_quit:
            relaunch_valid = False
            if not app_exited:
                print("RAGE128PS_RELAUNCH requested=1 ok=0 reason=no-first-exit",
                      flush=True)
            else:
                relaunch_valid = relaunch_game(
                    runner, vnc, dump_dir, artifacts, app=app, folder=folder,
                    game=args.game, timeout_scale=args.control_timeout_scale)
        io_sampler.close()
        io_sampler = None
        vnc.close()
        vnc = None
        shutdown_allowed = not finder_required or app_exited
        if runner.is_running() and shutdown_allowed:
            runner.request_shutdown()
        shutdown_timeout = (0.0 if not shutdown_allowed else
                            45.0 if sacrifice_lifecycle_requested else
                            20.0 if args.close_game_before_shutdown else
                            8.0 if args.fast_iteration else 45.0)
        code = runner.wait(timeout=shutdown_timeout)
        if code is None:
            # Never send Power into an application-owned modal: that previously
            # let the game dialog masquerade as Mac OS's Shut Down dialog. On a
            # failed app-exit proof, terminate only this leased diagnostic VM;
            # the packaged acceptance remains failed and cannot claim shutdown.
            os.kill(runner._emulator_pid(), signal.SIGTERM)
            code = runner.wait(timeout=15.0)
        log = runner.log_text()
        census_valid = print_census(log, args.game, launched)
        valid = (census_valid and frame_pacing_valid and gameplay_valid and
                 relaunch_valid)
        if args.sacrifice_fatal_frontier:
            pre3d_valid = sacrifice_pre3d_terminal(log)
            vm_decision_requested = os.environ.get(
                "NS_SACRIFICE_VM_DECISION", "0") not in ("", "0")
            vm_decision_valid = sacrifice_vm_decision_terminal(
                log, requested=vm_decision_requested)
            clean = drive.clean_shutdown(code, log)
            files_valid = False
            if clean:
                files_valid = extract_sacrifice_fatal_files(
                    media, artifacts, clean_guest_exit=clean)
                if sacrifice_catalog_before is None:
                    files_valid = False
                    diff_path = artifacts / "sacrifice-catalog-diff.json"
                    diff_path.write_text(json.dumps({
                        "scope": "volume-root-and-Sacrifice-tree",
                        "pass": False, "error": "missing-prelaunch-baseline",
                    }, indent=2, sort_keys=True) + "\n")
                    print(
                        "RAGE128PS_SACRIFICE_CATALOG_DIFF pass=0 "
                        f"manifest={diff_path.name} "
                        "reason=missing-prelaunch-baseline", flush=True)
                else:
                    try:
                        diff_valid = persist_sacrifice_catalog_diff(
                            sacrifice_catalog_before, media, artifacts)
                    except (OSError, ValueError, IndexError) as exc:
                        diff_path = artifacts / "sacrifice-catalog-diff.json"
                        diff_path.write_text(json.dumps({
                            "scope": "volume-root-and-Sacrifice-tree",
                            "pass": False,
                            "error": (f"{type(exc).__name__}: "
                                      f"{' '.join(str(exc).split())}"),
                        }, indent=2, sort_keys=True) + "\n")
                        print(
                            "RAGE128PS_SACRIFICE_CATALOG_DIFF pass=0 "
                            f"manifest={diff_path.name} reason=unreadable-media",
                            flush=True,
                        )
                        diff_valid = False
                    files_valid = diff_valid and files_valid
            else:
                print(
                    "RAGE128PS_SACRIFICE_FATAL_FILES clean_unmounted=0 "
                    "manifest=MISSING pass=0 reason=unclean-guest-exit",
                    flush=True,
                )
            fatal_valid = (sacrifice_fatal_authenticated and app_exited and
                           pre3d_valid and vm_decision_valid and clean and
                           files_valid)
            print(
                "RAGE128PS_SACRIFICE_FATAL_FRONTIER "
                f"ui={int(sacrifice_fatal_authenticated)} "
                f"app_front_liveness={int(launched)} "
                f"finder_return={int(app_exited)} pre3d={int(pre3d_valid)} "
                f"vm_decision_requested={int(vm_decision_requested)} "
                f"vm_decision={'NOT-REQUESTED' if not vm_decision_requested else 'PASS' if vm_decision_valid else 'FAIL'} "
                f"shutdown={int(clean)} files={int(files_valid)} "
                f"pass={int(fatal_valid)}",
                flush=True,
            )
            valid = valid and fatal_valid
        if frame_lifecycle:
            rfb_clean, lifecycle_valid = frame_global_controls(log)
            # Reported beside the causal control, never folded into it.
            frame_precursor_summary(log)
            causal_valid = unique_exact > 0 and rfb_clean and lifecycle_valid
            for line in frame_receipt_audit_lines(game_frame_receipts):
                print(line, flush=True)
            print(
                "RAGE128PS_FRAME_CAUSAL_CONTROL "
                f"game_receipts={len(game_frame_receipts)} "
                f"unique_exact_nonvacuous={unique_exact} "
                f"rfb_clean={int(rfb_clean)} "
                f"lifecycle_valid={int(lifecycle_valid)} "
                f"pass={int(causal_valid)}",
                flush=True,
            )
            # Receipt identity alone is insufficient: teardown must certify
            # both the transport conservation and the lifecycle's global state.
            valid = valid and causal_valid
        journey_valid = print_packaged_journey(
            log, requested=args.packaged_journey, launched=launched,
            app_exited=app_exited, frame_pacing_valid=frame_pacing_valid,
            unique_exact=unique_exact, exit_code=code)
        valid = valid and journey_valid
        sacrifice_lifecycle_valid = print_sacrifice_lifecycle(
            log, requested=sacrifice_lifecycle_requested,
            launch_authenticated=census_valid, finder_return=app_exited,
            exit_code=code)
        valid = valid and sacrifice_lifecycle_valid
        print(f"ARTIFACTS={artifacts} EXIT={code}", flush=True)
        return 0 if valid else 1
    except Exception as exc:
        # #1881: without this clause an exited guest (or any aborted gate)
        # ended the census in a traceback with no verdict.  KeyboardInterrupt
        # and SystemExit are deliberately not caught.
        exit_code, failure = record_run_failure(runner, exc, artifacts)
        if failure["verdict"] == "FATAL-HARNESS" or not runner.is_running():
            # Our run has exited or can no longer be proved ours, so whatever
            # answers on this slot's VNC port now is not our guest: the final
            # frame taken below could be a successor's screen.  Skip it rather
            # than file foreign pixels as this run's evidence.
            if vnc is not None:
                try:
                    vnc.close()
                except Exception:
                    pass
                vnc = None
            print("RAGE128PS_FINAL_SCREEN skipped "
                  "reason=owned-run-exited-or-unproved", flush=True)
        return exit_code
    finally:
        if io_sampler is not None:
            try:
                io_sampler.close()
            except Exception:
                pass
        if vnc is not None:
            # Always capture the final screen, on success AND on every failure
            # path, before the connection goes away. A run that dies at a
            # semantic gate reports only which gate failed, which repeatedly sent
            # us after the wrong thing: three consecutive "Finder did not open
            # 'E2E Games'" aborts were actually the harness having opened
            # Sacrifice and stranded a "could not be opened" modal over
            # everything. One frame would have said so immediately. Best effort
            # by construction -- if the emulator is already gone, or the guest is
            # too busy to answer, the rest of teardown must still run.
            try:
                vnc.capture(str(artifacts / "99-final-state.png"))
                print(f"RAGE128PS_FINAL_SCREEN file=99-final-state.png",
                      flush=True)
            except Exception as exc:
                print(f"RAGE128PS_FINAL_SCREEN unavailable: {exc}", flush=True)
            try:
                vnc.close()
            except Exception:
                pass
        drive.reactor_shutdown()
        runner.terminate()
        if args.keep_work:
            print(f"RAGE128PS_WORK_RETAINED path={run_root}", flush=True)
        else:
            released, why = owned_media_released(runner)
            if released:
                shutil.rmtree(run_root, ignore_errors=True)
            else:
                # terminate() declined to signal (lease not provably ours) or
                # our wrapper/emulator may still hold the clone: leave it, and
                # stop the setup-failure hook from deleting it at exit.
                atexit.unregister(setup_cleanup)
                print(f"RAGE128PS_WORK_RETAINED path={run_root} "
                      f"reason=owned-run-not-proved-exited detail={why}",
                      flush=True)


if __name__ == "__main__":
    raise SystemExit(main())
