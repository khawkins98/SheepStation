"""Fail fast on an e2e graft SOURCE disk whose generated ATA driver is known stale (#70 stage 3).

WHY: a disk carrying a pre-#526 generated driver (``sheeplib.media.REFRESHABLE_DRIVER_SHA256``)
is refused by `sheep` at launch. One such identity (bdc8c141...) was measured to boot the
v02.28 product path to a blinking `?` and not to mount as an exchange disk (#58, #70,
2026-12-11); the others are unmeasured (``media.STALE_MEASURED``). The launch refusal itself is owned by `sheep`
(``validate_manual_ata_override``), the one seam every ``NS_M18_ATA_IMAGE`` caller shares. This
module only checks the workload lanes' graft source before the graft, so the failure names the
asset to migrate instead of a disposable derived copy, and costs no graft work.

Bounds, deliberately narrow:
  - Uses sheep's classifier (``media.generated_driver_identity``); only ``stale`` refuses. An
    ``unknown-generated`` driver is a warning (unmeasured, not known bad). Unmanaged drivers,
    non-APM media and absent files pass silently: this check judges only drivers we wrote.
  - Read-only: only the generated-layout prefix of the file is read; nothing is written.
  - ``NS_E2E_ALLOW_STALE_ATA_DRIVER=1`` skips the refusal for a lane that deliberately measures
    stale-driver behaviour (for example the #70 identity x role matrix). The launched `sheep`
    inherits it and downgrades its own refusal the same way.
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
