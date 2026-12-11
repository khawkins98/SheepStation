"""Refuse e2e boot media whose SheepStation-generated ATA driver is known stale (#70 stage 3).

WHY: a disk carrying a pre-#526 generated driver (identities in
``sheeplib.media.REFRESHABLE_DRIVER_SHA256``) boots the v02.28 product path to a blinking `?`
and never mounts as a second or exchange disk (#58, #70 measurement 2026-12-11). A lane that
boots one burns its whole timeout and then reports a guest failure that is really an asset
failure. Refusing before launch costs nothing a stale disk could have measured.

Bounds, deliberately narrow:
  - Only the exact known-stale identities refuse. A SheepStation-provenance driver outside the
    list is reported as a warning (unmeasured, not known bad). Apple/donor drivers, non-APM
    media and absent files pass silently: this check judges only drivers this project wrote.
  - Read-only: only the generated-layout prefix of the file is read; nothing is written.
  - ``NS_E2E_ALLOW_STALE_ATA_DRIVER=1`` skips the refusal for a lane that deliberately measures
    stale-driver behaviour (for example the #70 identity x role matrix); it prints that it did.
"""
from __future__ import annotations

import os
import sys
from pathlib import Path

_TOOLS_DIR = Path(__file__).resolve().parents[2] / "tools"
if str(_TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(_TOOLS_DIR))

from sheeplib import media as _media  # noqa: E402

ALLOW_ENV = "NS_E2E_ALLOW_STALE_ATA_DRIVER"


class StaleDriverMedia(RuntimeError):
    """The e2e boot medium carries a known pre-#526 generated ATA driver."""


def check_ata_driver(path: Path | str, *, role: str = "boot disk") -> _media.DriverState:
    """Raise StaleDriverMedia for a known-stale generated driver; warn on an unlisted one."""
    state = _media.generated_driver_state(path)
    if state.state == _media.DRIVER_STALE:
        message = (f"e2e {role} {path} carries the stale pre-#526 generated ATA driver "
                   f"{state.driver_sha256[:12]}, which does not boot or mount on the v02.28 "
                   f"product path (#70). Fix: {_media.stale_driver_remedy(path)}")
        if os.environ.get(ALLOW_ENV) == "1":
            print(f"[E2E-MEDIA-DRIVER] STALE-ALLOWED by {ALLOW_ENV}=1: {message}",
                  file=sys.stderr)
            return state
        raise StaleDriverMedia(message)
    if state.state == _media.DRIVER_UNKNOWN_GENERATED:
        print(f"[E2E-MEDIA-DRIVER] WARNING: e2e {role} {path} carries an unlisted "
              f"SheepStation-generated ATA driver ({state.driver_sha256[:12] or state.detail}); "
              f"its behaviour is unmeasured (#70)", file=sys.stderr)
    return state
