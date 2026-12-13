"""Fail fast on an e2e graft SOURCE disk whose generated ATA driver is known stale (#70 stage 3).

Managed test assets must be current even when the ATA backend could serve a newer
view. Check before grafting so the failure names the source asset to migrate.

Bounds, deliberately narrow:
  - Uses sheep's classifier (``media.generated_driver_identity``); only ``stale`` refuses. An
    ``unknown-generated`` driver is a warning (unmeasured, not known bad). Unmanaged drivers,
    non-APM media and absent files pass silently: this check judges only drivers we wrote.
  - Read-only: only the generated-layout prefix of the file is read; nothing is written.
  - ``NS_E2E_ALLOW_STALE_ATA_DRIVER=1`` skips the refusal for a lane that deliberately measures
    stale-driver behaviour (for example the #70 identity x role matrix). For raw reads also set
    ``NS_ATA_DRIVER_OVERLAY=0`` on the emulator.
"""
from __future__ import annotations

import os
import shlex
import sys
from pathlib import Path

_TOOLS_DIR = Path(__file__).resolve().parents[2] / "tools"
if str(_TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(_TOOLS_DIR))

from sheeplib import media as _media  # noqa: E402

ALLOW_ENV = "NS_E2E_ALLOW_STALE_ATA_DRIVER"


class StaleDriverMedia(RuntimeError):
    """The e2e graft source carries a known pre-#526 generated ATA driver."""


def check_ata_driver(path: Path | str, *, role: str = "boot disk") -> str | None:
    """Return the driver state; raise StaleDriverMedia for ``stale`` unless ALLOW_ENV=1."""
    try:
        state, sha256 = _media.generated_driver_identity(path)
    except _media.MediaError:
        return None  # absent/unreadable: the caller's own existence check reports it
    if state == "stale":
        copy = _media.refreshed_copy_path(path)
        message = (f"e2e {role} {path} carries the stale pre-#526 generated ATA driver "
                   f"{(sha256 or '')[:12]}; {_media.STALE_MEASURED} (#70). Refresh a copy (the original is never opened "
                   f"writable) and point the asset or env override at it: "
                   f"sheep media refresh-driver {shlex.quote(str(path))} "
                   f"-o {shlex.quote(str(copy))}")
        if os.environ.get(ALLOW_ENV) == "1":
            print(f"[E2E-MEDIA-DRIVER] STALE-ALLOWED by {ALLOW_ENV}=1: {message}",
                  file=sys.stderr)
            return state
        raise StaleDriverMedia(message)
    if state == "unknown-generated":
        print(f"[E2E-MEDIA-DRIVER] WARNING: e2e {role} {path} carries an unrecognised "
              f"SheepStation-generated ATA driver {(sha256 or '')[:12]}; its behaviour is "
              f"unmeasured (#70)", file=sys.stderr)
    return state
