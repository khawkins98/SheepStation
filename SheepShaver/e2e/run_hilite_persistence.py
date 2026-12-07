#!/usr/bin/env python3
"""Backwards-compatible CLI/module shim for ``sse2e.hilite`` (#2681 S4, #3537).

All Layer 1/2 Highlight-colour persistence mechanics now live in
``sse2e/hilite.py`` so ``sse2e/nvram_app.py`` and ``sse2e/nvram_reset_lane.py``
can import them without any ``sse2e -> run_*`` up-import.
"""
from __future__ import annotations

import argparse
from dataclasses import dataclass
import json
import os
from pathlib import Path
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import uuid

from sse2e import fast_path, hilite, native_nvram, newworld, session, shutdown_wait, uidump, vnc as vnc_driver
from sse2e.hilite import (
    APPEARANCE,
    APPEARANCE_TAB_REL,
    BLACK_RGB,
    BLACK_SPEC,
    CUDA_UNWIND,
    DEFAULT_COLORS,
    DEFAULT_PERSIST,
    FACTORY_LAVENDER,
    HIGHLIGHT_LABELS_922,
    HIGHLIGHT_REL,
    HIGHLIGHT_TEXT,
    HighlightPopup,
    MENU_TOP_Y,
    MIN_FREE_GIB,
    NVRAM_RESTART_RETAINED,
    OTHER_LABEL,
    PICKER_PANES,
    PICKER_ROW_FIRST,
    PICKER_ROW_PITCH,
    PICKER_TITLE,
    POWERDOWN_ACK,
    READY,
    RESET_ACK,
    ROW_HEIGHT,
    SHEEP_RESTART,
    SPECIAL_MEASURED_SHAPES,
    SPECIAL_ROW_Y,
    SWATCH_BLACK_MAX,
    SYSV_922,
    TAB_MIN_SIZE,
    GuestFailure,
    HarnessRefusal,
    Run,
    _on_screen,
    _same_row,
    _tab_control,
    drive,
    dserr_error,
    dserr_hex,
    find_highlight_popup,
    free_gib,
    is_black_spec,
    judge,
    launch_command,
    learn_offset,
    leg_verdict,
    main,
    newworld_kv,
    nvram_pass_fds,
    parse_env,
    picker_list_rows,
    picker_new_swatch,
    picker_pane,
    plan_popup_drag,
    reading,
    resolve_color,
    restart_proof,
    rgb_hex,
    same_pid_restart_proof,
    special_item_y,
    swatch_is_black,
)
from sse2e.vnc import Vnc

import run_installed_target_check as itc
import run_newworld
import run_newworld_virtual_memory as vmr
import run_siliconsheep_install as installer


def _fast_path_receipts(text: str, *, runner: str = "hilite-persistence") -> dict:
    return fast_path.receipts(text, runner=runner)


hilite.configure_hooks(
    clone_disk=lambda *args, **kwargs: itc.clone_disk(*args, **kwargs),
    selected_profile=lambda *args, **kwargs: itc.selected_profile(*args, **kwargs),
    retain_work=lambda *args, **kwargs: itc.retain_work(*args, **kwargs),
    vnc_port=lambda *args, **kwargs: itc.vnc_port(*args, **kwargs),
    lease_emulator_pid=lambda *args, **kwargs: itc.lease_emulator_pid(*args, **kwargs),
    product_boot_command=lambda *args, **kwargs: itc.product_boot_command(*args, **kwargs),
    finder_authenticated=lambda *args, **kwargs: vmr.finder_authenticated(*args, **kwargs),
    boot_volume_name=lambda *args, **kwargs: vmr.boot_volume_name(*args, **kwargs),
    recover_finder_desktop=lambda *args, **kwargs: vmr.recover_finder_desktop(*args, **kwargs),
    quit_first_boot_assistant=lambda *args, **kwargs: installer.quit_first_boot_assistant(*args, **kwargs),
    fast_path_receipts=_fast_path_receipts,
    sheepshaver=lambda: itc.SHEEPSHAVER,
    repo=lambda: itc.REPO,
)

__all__ = [
    "APPEARANCE",
    "APPEARANCE_TAB_REL",
    "BLACK_RGB",
    "BLACK_SPEC",
    "CUDA_UNWIND",
    "DEFAULT_COLORS",
    "DEFAULT_PERSIST",
    "FACTORY_LAVENDER",
    "GuestFailure",
    "HIGHLIGHT_LABELS_922",
    "HIGHLIGHT_REL",
    "HIGHLIGHT_TEXT",
    "HarnessRefusal",
    "HighlightPopup",
    "MENU_TOP_Y",
    "MIN_FREE_GIB",
    "NVRAM_RESTART_RETAINED",
    "OTHER_LABEL",
    "PICKER_PANES",
    "PICKER_ROW_FIRST",
    "PICKER_ROW_PITCH",
    "PICKER_TITLE",
    "POWERDOWN_ACK",
    "Path",
    "READY",
    "RESET_ACK",
    "ROW_HEIGHT",
    "Run",
    "SHEEP_RESTART",
    "SPECIAL_MEASURED_SHAPES",
    "SPECIAL_ROW_Y",
    "SWATCH_BLACK_MAX",
    "SYSV_922",
    "TAB_MIN_SIZE",
    "Vnc",
    "_fast_path_receipts",
    "_on_screen",
    "_same_row",
    "_tab_control",
    "argparse",
    "dataclass",
    "drive",
    "dserr_error",
    "dserr_hex",
    "find_highlight_popup",
    "free_gib",
    "hilite",
    "is_black_spec",
    "json",
    "judge",
    "launch_command",
    "learn_offset",
    "leg_verdict",
    "main",
    "native_nvram",
    "newworld",
    "newworld_kv",
    "nvram_pass_fds",
    "os",
    "parse_env",
    "picker_list_rows",
    "picker_new_swatch",
    "picker_pane",
    "plan_popup_drag",
    "reading",
    "resolve_color",
    "restart_proof",
    "rgb_hex",
    "run_newworld",
    "same_pid_restart_proof",
    "session",
    "shutil",
    "shutdown_wait",
    "signal",
    "special_item_y",
    "subprocess",
    "swatch_is_black",
    "tempfile",
    "time",
    "uidump",
    "uuid",
    "vnc_driver",
]

session.install_shim_module(
    __name__,
    hilite,
    frozenset(
        {
            "Run",
            "drive",
            "judge",
            "main",
            "free_gib",
            "launch_command",
            "time",
            "tempfile",
            "os",
            "uidump",
            "vnc_driver",
            "Vnc",
            "signal",
            "is_black_spec",
            "shutil",
            "subprocess",
            "json",
            "uuid",
        }
    ),
)


if __name__ == "__main__":
    sys.exit(main())
