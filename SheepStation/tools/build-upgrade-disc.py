#!/usr/bin/env python3
"""Deterministic builder for the SheepStation OS 9.3 Beta 1 Upgrade Disc.

Produces:
  - SheepStation-OS-9.3-Beta-1-Upgrade-Disc.dsk (APM + HFS volume with custom C2 CD icon)
  - upgrade-disc.json (UpgradeDiscCatalog schema sheepstation-upgrade-disc/1)
  - upgrade-disc-pin.json (sheepstation-upgrade-disc-pin/1, release-pinned-sha256)
  - NOTICE.txt (third-party & toolchain notice for SheepBatchImage)

Zero ECDSA P-256 private keys, zero changes to guest-apps.lock.json, zero hdiutil attach.
"""

from __future__ import annotations

import argparse
import hashlib
import io
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
from collections import deque
from pathlib import Path
from typing import Mapping, Sequence

from PIL import Image

TOOLS_DIR = Path(__file__).resolve().parent
APP_ROOT = TOOLS_DIR.parent
REPO_ROOT = APP_ROOT.parent
SHAVER_TOOLS = REPO_ROOT / "SheepShaver" / "tools"
for _p in (TOOLS_DIR, SHAVER_TOOLS, SHAVER_TOOLS / "core"):
    if str(_p) not in sys.path:
        sys.path.insert(0, str(_p))

import apm  # noqa: E402
import startup_screen_pict  # noqa: E402
from sheeplib import dumps as sheeplib_dumps, hfs  # noqa: E402

SCHEMA = "sheepstation-upgrade-disc/1"
PIN_SCHEMA = "sheepstation-upgrade-disc-pin/1"
DISC_ID = "org.sheepstation.upgrade-disc"
DISC_VERSION = "9.3.0-beta.1"
TARGET_OS_VERSION = "9.3"
MIN_OS_VERSION = "9.2.2"
REQUIRES_PROFILE = "enhanced"
VOLUME_NAME = "SheepStation 9.3"
INSTALLER_NAME = "Install SheepStation OS 9.3"
IMAGE_FILENAME = "SheepStation-OS-9.3-Beta-1-Upgrade-Disc.dsk"
CATALOG_FILENAME = "upgrade-disc.json"
PIN_FILENAME = "upgrade-disc-pin.json"
NOTICE_FILENAME = "NOTICE.txt"

IMAGE_BYTES = 4 * 1024 * 1024
DEFAULT_OUT_DIR = APP_ROOT / "build" / "upgrade-disc"
DEFAULT_ASSET_PATH = REPO_ROOT / startup_screen_pict.DEFAULT_ASSET_REL
DEFAULT_PURPLE_TILE_REL = Path("SheepStation/assets/os93-beta1-desktop-tile-purple.png")
DEFAULT_CLASSIC_TILE_REL = Path("SheepStation/assets/os93-beta1-desktop-tile-classic.png")
DEFAULT_PURPLE_TILE_PATH = REPO_ROOT / DEFAULT_PURPLE_TILE_REL
DEFAULT_CLASSIC_TILE_PATH = REPO_ROOT / DEFAULT_CLASSIC_TILE_REL
WALLPAPER_PURPLE_NAME = "SheepStation 9.3"
WALLPAPER_CLASSIC_NAME = "SheepStation 9.3 Classic"
ABOUT_OS93_NAME = "About SheepStation OS 9.3"
GUEST_TOOLS_MANIFEST = SHAVER_TOOLS / "guest-tools" / "guest-tools.json"
GUEST_APPS_LOCK = SHAVER_TOOLS / "guest-tools" / "guest-apps.lock.json"
GUEST_APPS_LOCK_COMMIT = "28b2c0f7859bbf61ebdd3d3bf3544fbb5f288eaa"
MIN_GUEST_TOOLS_DISC_VERSION = 15

SHEEPSTATION_OS_PACKAGE_ID = "org.sheepstation.os"
SHEEPBATCHIMAGE_PACKAGE_ID = "org.sheepstation.sheepbatchimage"
SHEEPBATCHIMAGE_VERSION = "1.0.0"
SHEEPBATCHIMAGE_APPS_REV = "74e1d2086edd34e6e11198faa9aed351c8725c3d"
SHEEPBATCHIMAGE_FILE_TYPE = "APPL"
SHEEPBATCHIMAGE_CREATOR = "SbI1"
SHEEPBATCHIMAGE_PEF_BYTES = 171793
SHEEPBATCHIMAGE_PEF_SHA256 = (
    "6d62fd93f1874f48a6202788b304273960203fe52c7b7ff9f6e7df54151da2f9"
)
SHEEPBATCHIMAGE_RESOURCE_BYTES = 436
SHEEPBATCHIMAGE_RESOURCE_SHA256 = (
    "fb42566898c00f61d6d623558935bf839076e7307f051251a755852298e3e955"
)

DEFAULT_APPS_REPO = Path.home() / "Developer" / "SheepStation-Apps"

ICON_RESOURCE_ID = -16455
ICON_RESOURCE_TYPES = (b"ICN#", b"icl4", b"icl8", b"ics#", b"ics4", b"ics8", b"icns")


class UpgradeDiscBuildError(RuntimeError):
    pass


def sha256_hex(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def expected_cache_sheepbatchimage_path(home: Path | None = None) -> Path:
    base = home if home is not None else Path.home()
    return (
        base
        / "Library"
        / "Caches"
        / "SheepStation"
        / "upgrade-disc"
        / SHEEPBATCHIMAGE_APPS_REV
        / "SheepBatchImage.bin"
    )


def parse_and_verify_sheepbatchimage_macbinary(raw: bytes, label: str = "SheepBatchImage.bin") -> tuple[bytes, bytes]:
    """Strictly verify MacBinary II header, CRC-16, Finder codes, and pinned fork SHA-256."""
    if len(raw) < 128:
        raise UpgradeDiscBuildError(f"{label}: MacBinary header is shorter than 128 bytes")
    if raw[0] != 0 or raw[74] != 0:
        raise UpgradeDiscBuildError(f"{label}: invalid MacBinary version/zero header bytes")
    nlen = raw[1]
    if nlen != len(b"SheepBatchImage") or raw[2 : 2 + nlen] != b"SheepBatchImage":
        actual_name = raw[2 : 2 + min(nlen, 63)].decode("mac_roman", "replace")
        raise UpgradeDiscBuildError(
            f"{label}: MacBinary name {actual_name!r} != 'SheepBatchImage'"
        )
    ftype = raw[65:69]
    creator = raw[69:73]
    if ftype != b"APPL" or creator != b"SbI1":
        raise UpgradeDiscBuildError(
            f"{label}: Finder metadata {ftype!r}/{creator!r} != b'APPL'/b'SbI1'"
        )
    fd_flags = (raw[73] << 8) | raw[101]
    if fd_flags != 0:
        raise UpgradeDiscBuildError(f"{label}: MacBinary fd_flags 0x{fd_flags:04x} != 0x0000")

    stored_crc = int.from_bytes(raw[124:126], "big")
    if raw[122] == 129 or stored_crc != 0:
        expected_crc = startup_screen_pict._macbinary_crc16(raw[:124])
        if stored_crc != expected_crc:
            raise UpgradeDiscBuildError(
                f"{label}: MacBinary CRC-16 0x{stored_crc:04x} != expected 0x{expected_crc:04x}"
            )

    dlen = int.from_bytes(raw[83:87], "big")
    rlen = int.from_bytes(raw[87:91], "big")
    roff = 128 + ((dlen + 127) // 128) * 128
    if roff + rlen > len(raw):
        raise UpgradeDiscBuildError(f"{label}: truncated MacBinary forks")
    data_fork = raw[128 : 128 + dlen]
    resource_fork = raw[roff : roff + rlen]

    if len(data_fork) != SHEEPBATCHIMAGE_PEF_BYTES:
        raise UpgradeDiscBuildError(
            f"{label}: data fork length {len(data_fork)} != {SHEEPBATCHIMAGE_PEF_BYTES}"
        )
    if len(resource_fork) != SHEEPBATCHIMAGE_RESOURCE_BYTES:
        raise UpgradeDiscBuildError(
            f"{label}: resource fork length {len(resource_fork)} != {SHEEPBATCHIMAGE_RESOURCE_BYTES}"
        )
    df_sha = sha256_hex(data_fork)
    if df_sha != SHEEPBATCHIMAGE_PEF_SHA256:
        raise UpgradeDiscBuildError(
            f"{label}: data_fork_sha256 {df_sha} != pinned {SHEEPBATCHIMAGE_PEF_SHA256}"
        )
    rf_sha = sha256_hex(resource_fork)
    if rf_sha != SHEEPBATCHIMAGE_RESOURCE_SHA256:
        raise UpgradeDiscBuildError(
            f"{label}: resource_fork_sha256 {rf_sha} != pinned {SHEEPBATCHIMAGE_RESOURCE_SHA256}"
        )
    return data_fork, resource_fork


def _try_offline_apps_build(apps_dir: Path) -> Path | None:
    """Optionally build SheepBatchImage.bin offline if SheepStation-Apps is at exact commit and clean."""
    if not (apps_dir / ".git").exists():
        return None
    if not shutil.which("git") or not shutil.which("docker") or not shutil.which("make"):
        return None
    head = subprocess.run(
        ["git", "-C", str(apps_dir), "rev-parse", "HEAD"],
        capture_output=True,
        text=True,
        check=False,
    )
    if head.returncode != 0 or head.stdout.strip() != SHEEPBATCHIMAGE_APPS_REV:
        return None
    dirty = subprocess.run(
        ["git", "-C", str(apps_dir), "status", "--porcelain"],
        capture_output=True,
        text=True,
        check=False,
    )
    if dirty.returncode != 0 or dirty.stdout.strip():
        return None
    docker_ok = subprocess.run(
        ["docker", "info"],
        capture_output=True,
        text=True,
        check=False,
    )
    if docker_ok.returncode != 0:
        return None
    subprocess.run(
        ["make", "-C", str(apps_dir), "batch-image-rust"],
        check=True,
    )
    for rel in (
        Path("out/rust-ppc/batch-image-rust/SheepBatchImage.bin"),
        Path("build/batch-image-rust/SheepBatchImage.bin"),
        Path("out/SheepBatchImage.bin"),
    ):
        cand = apps_dir / rel
        if cand.is_file():
            return cand
    return None


def resolve_sheepbatchimage_bin(
    cli_path: Path | None = None,
    *,
    environ: Mapping[str, str] | None = None,
    home: Path | None = None,
    shared_dump: Path | None = None,
    apps_dir: Path | None = None,
) -> tuple[Path, bytes, bytes]:
    """Resolve and verify SheepBatchImage.bin strictly offline in priority order."""
    env = os.environ if environ is None else environ
    cache_path = expected_cache_sheepbatchimage_path(home)

    explicit = cli_path or (
        Path(env["NS_SHEEPBATCHIMAGE_BIN"]) if env.get("NS_SHEEPBATCHIMAGE_BIN", "").strip() else None
    )
    if explicit is not None:
        if not explicit.is_file():
            raise UpgradeDiscBuildError(
                f"SheepBatchImage.bin not found at explicit path {explicit} "
                f"(expected pinned SheepStation-Apps {SHEEPBATCHIMAGE_APPS_REV})"
            )
        df, rf = parse_and_verify_sheepbatchimage_macbinary(explicit.read_bytes(), str(explicit))
        return explicit, df, rf

    candidates: list[Path] = [cache_path]
    dumps_env = env.get("NS_DUMPS_DIR", "").strip()
    if dumps_env:
        candidates.append(
            Path(dumps_env)
            / "os93-beta1-20261230"
            / "g93-2-batch-image"
            / "app-build"
            / "SheepBatchImage.bin"
        )
    if shared_dump is not None:
        candidates.append(shared_dump)
    else:
        try:
            candidates.append(
                sheeplib_dumps.dumps_root()
                / "os93-beta1-20261230"
                / "g93-2-batch-image"
                / "app-build"
                / "SheepBatchImage.bin"
            )
        except Exception:
            pass

    for cand in candidates:
        if cand.is_file():
            df, rf = parse_and_verify_sheepbatchimage_macbinary(cand.read_bytes(), str(cand))
            return cand, df, rf

    apps_candidate = apps_dir or (
        Path(env["NS_SHEEPSTATION_APPS_DIR"])
        if env.get("NS_SHEEPSTATION_APPS_DIR", "").strip()
        else DEFAULT_APPS_REPO
    )
    if apps_candidate is not None and apps_candidate.is_dir():
        built = _try_offline_apps_build(apps_candidate)
        if built is not None and built.is_file():
            df, rf = parse_and_verify_sheepbatchimage_macbinary(built.read_bytes(), str(built))
            return built, df, rf

    raise UpgradeDiscBuildError(
        "SheepBatchImage.bin not found offline. Expected pinned MacBinary II at "
        f"{cache_path} (from SheepStation-Apps commit {SHEEPBATCHIMAGE_APPS_REV}), "
        "or pass --sheepbatchimage-bin PATH / NS_SHEEPBATCHIMAGE_BIN."
    )


def load_guest_tools_hook() -> dict[str, object]:
    """Read disc_version from guest-tools.json and verify guest-apps.lock.json is untouched."""
    if not GUEST_TOOLS_MANIFEST.is_file():
        raise UpgradeDiscBuildError(f"missing Guest Tools manifest {GUEST_TOOLS_MANIFEST}")
    if not GUEST_APPS_LOCK.is_file():
        raise UpgradeDiscBuildError(f"missing Guest Apps lock {GUEST_APPS_LOCK}")
    manifest = json.loads(GUEST_TOOLS_MANIFEST.read_text(encoding="utf-8"))
    disc_version = manifest.get("disc_version")
    if (
        not isinstance(disc_version, int)
        or isinstance(disc_version, bool)
        or disc_version < MIN_GUEST_TOOLS_DISC_VERSION
    ):
        raise UpgradeDiscBuildError(
            f"{GUEST_TOOLS_MANIFEST} disc_version {disc_version!r} must be >= {MIN_GUEST_TOOLS_DISC_VERSION}"
        )
    lock = json.loads(GUEST_APPS_LOCK.read_text(encoding="utf-8"))
    lock_commit = lock.get("commit")
    if lock_commit != GUEST_APPS_LOCK_COMMIT:
        raise UpgradeDiscBuildError(
            f"{GUEST_APPS_LOCK} commit {lock_commit!r} != expected {GUEST_APPS_LOCK_COMMIT!r} "
            "(guest-apps.lock.json must stay untouched)"
        )
    return {
        "disc_version": disc_version,
        "guest_apps_lock_commit": lock_commit,
        "optional": True,
    }


def build_read_me_text(guest_tools_disc_version: int) -> bytes:
    """Clean-room plain MacRoman Read Me (CR line endings, zero em dashes, zero Apple marks)."""
    lines = [
        "SheepStation OS 9.3 Beta 1 Upgrade Disc",
        "=======================================",
        "",
        "Welcome to SheepStation OS 9.3 Beta 1 for PowerPC Macs running Mac OS 9.2.2.",
        "",
        "What this disc installs",
        "----------------------",
        "1. OS 9.3 Core (org.sheepstation.os):",
        "   - System Folder:StartupScreen (SheepStation OS 9.3 Beta 1 boot splash screen).",
        "   - About SheepStation OS 9.3 (added to the top-left system menu).",
        "   - System Folder:Appearance:Desktop Pictures:SheepStation 9.3 (default seamless tile).",
        "   - System Folder:Appearance:Desktop Pictures:SheepStation 9.3 Classic.",
        "   - Applications (Mac OS 9):SheepStation OS 9.3 Beta 1 Read Me (this file).",
        "",
        "2. SheepBatchImage (org.sheepstation.sheepbatchimage, version 1.0.0):",
        "   - Native no_std PowerPC batch image processor from SheepStation-Apps",
        f"     (commit {SHEEPBATCHIMAGE_APPS_REV[:9]}).",
        "   - Installed at Applications (Mac OS 9):SheepBatchImage.",
        "",
        "3. Guest Tools (optional, separate disc):",
        f"   - Guest Tools disc version {guest_tools_disc_version} can be staged on next boot.",
        "   - Experimental host integrations remain opt-in and off by default.",
        "",
        "Safety and compatibility",
        "------------------------",
        "- This upgrade preserves existing custom desktop backgrounds and all Mac files,",
        "  and refuses to overwrite an existing System Folder:StartupScreen.",
        "- System and Finder files on your startup volume are never modified.",
        "- OS upgrades are forward-only (9.2.2 to 9.3). To keep a separate Mac OS 9.2.2",
        "  installation, use Clone and Upgrade or Duplicate in SheepStation first.",
        "",
        "Licensing",
        "---------",
        "SheepStation and SheepBatchImage are free software licensed under GPL-2.0-or-later.",
        "See Help -> Third-Party Acknowledgements inside SheepStation for full notices.",
        "",
    ]
    text = "\r".join(lines)
    if "\u2014" in text:
        raise UpgradeDiscBuildError("Read Me must not contain em dashes")
    return text.encode("mac_roman", "strict")


def build_about_os93_text(guest_tools_disc_version: int) -> bytes:
    """Clean-room plain MacRoman About item for the Apple Menu (CR line endings, zero em dashes, zero Apple marks)."""
    lines = [
        "About SheepStation OS 9.3",
        "=========================",
        "",
        "Version: SheepStation OS 9.3 Beta 1",
        "Baseline: Mac OS 9.2.2 (unmodified System and Finder)",
        "",
        "What is included",
        "----------------",
        "- StartupScreen (centered 384x320 C2 boot splash card).",
        "- Desktop Pictures: SheepStation 9.3 (default seamless purple tile) and",
        "  SheepStation 9.3 Classic (periwinkle tile). Choose either in",
        "  Control Panels -> Appearance -> Desktop -> Place Picture...",
        "- Applications (Mac OS 9): SheepStation OS 9.3 Beta 1 Read Me.",
        "- Optional native Rust app: Applications (Mac OS 9): SheepBatchImage 1.0.0.",
        f"- Optional Guest Tools disc version {guest_tools_disc_version}.",
        "",
        "Compatibility note",
        "------------------",
        "System and Finder files on this startup disk are never modified, so",
        "existing classic software continues to see Mac OS 9.2.2. As a result,",
        "About This Computer and System Profiler continue to report Mac OS 9.2.2.",
        "",
        "OS upgrades are forward-only (9.2.2 to 9.3). Keep a backup via Clone",
        "and Upgrade or Duplicate in SheepStation if you want a separate 9.2.2 copy.",
        "",
    ]
    text = "\r".join(lines)
    if "\u2014" in text or "Apple" in text:
        raise UpgradeDiscBuildError("About SheepStation OS 9.3 must not contain em dashes or 'Apple'")
    return text.encode("mac_roman", "strict")


# --- Classic Mac OS 4-bit & 8-bit palettes + C2 CD Volume Icon -------------------------------

MAC_4BIT_PALETTE: tuple[tuple[int, int, int], ...] = (
    (255, 255, 255),  # 0 white
    (255, 255, 0),    # 1 yellow
    (255, 102, 0),    # 2 orange
    (221, 0, 0),      # 3 red
    (255, 0, 153),    # 4 magenta
    (51, 0, 153),     # 5 purple
    (0, 0, 204),      # 6 blue
    (0, 153, 255),    # 7 cyan
    (0, 170, 0),      # 8 green
    (0, 102, 0),      # 9 dark green
    (102, 51, 0),     # 10 brown
    (153, 102, 51),   # 11 tan
    (204, 204, 204),  # 12 light gray
    (136, 136, 136),  # 13 medium gray
    (68, 68, 68),     # 14 dark gray
    (0, 0, 0),        # 15 black
)


def _build_mac_8bit_palette() -> tuple[tuple[int, int, int], ...]:
    cube_steps = (255, 204, 153, 102, 51, 0)
    pal: list[tuple[int, int, int]] = []
    for r in cube_steps:
        for g in cube_steps:
            for b in cube_steps:
                pal.append((r, g, b))
    # Index 215 is omitted from the 6x6x6 black slot in Classic Mac CLUT; black sits at 255.
    pal.pop()
    ramp = (238, 221, 187, 170, 136, 119, 85, 68, 34, 17)
    for v in ramp:
        pal.append((v, 0, 0))
    for v in ramp:
        pal.append((0, v, 0))
    for v in ramp:
        pal.append((0, 0, v))
    for v in ramp:
        pal.append((v, v, v))
    pal.append((0, 0, 0))
    assert len(pal) == 256
    return tuple(pal)


MAC_8BIT_PALETTE = _build_mac_8bit_palette()


def _nearest_palette_idx(rgb: tuple[int, int, int], palette: Sequence[tuple[int, int, int]]) -> int:
    r, g, b = rgb
    best_idx = 0
    best_dist = 1 << 30
    for idx, (pr, pg, pb) in enumerate(palette):
        dr, dg, db = r - pr, g - pg, b - pb
        dist = dr * dr + dg * dg + db * db
        if dist < best_dist:
            best_dist = dist
            best_idx = idx
            if dist == 0:
                break
    return best_idx


def _extract_c2_sheep_badge(asset_path: Path) -> Image.Image:
    """Crop the C2 two-tone wool sheep from os93-beta1-startup-screen.png with transparent exterior."""
    if not asset_path.is_file():
        raise UpgradeDiscBuildError(f"missing C2 startup screen asset {asset_path}")
    with Image.open(asset_path) as im:
        rgb = im.convert("RGB")
    # Tight bounding region around the centered C2 sheep inside the 384x320 card.
    crop = rgb.crop((93, 42, 290, 177)).convert("RGBA")
    w, h = crop.size
    px = crop.load()
    visited = bytearray(w * h)
    q: deque[tuple[int, int]] = deque()
    for x in range(w):
        q.append((x, 0))
        q.append((x, h - 1))
    for y in range(h):
        q.append((0, y))
        q.append((w - 1, y))
    while q:
        cx, cy = q.popleft()
        pos = cy * w + cx
        if visited[pos]:
            continue
        visited[pos] = 1
        r, g, b, _ = px[cx, cy]
        if r >= 238 and g >= 238 and b >= 238:
            px[cx, cy] = (255, 255, 255, 0)
            if cx > 0:
                q.append((cx - 1, cy))
            if cx + 1 < w:
                q.append((cx + 1, cy))
            if cy > 0:
                q.append((cx, cy - 1))
            if cy + 1 < h:
                q.append((cx, cy + 1))
    return crop


def _render_cd_disc_base(size: int) -> Image.Image:
    """Render a deterministic Classic Mac CD disc silhouette with subtle C2 indigo/pearl sheen."""
    im = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    px = im.load()
    c = (size - 1) / 2.0
    outer_r = size * 0.455
    rim_r = outer_r - (0.95 if size == 32 else 0.85)
    hub_outer = size * 0.17
    hub_inner = size * 0.08

    for y in range(size):
        for x in range(size):
            dx = x - c
            dy = y - c
            dist = (dx * dx + dy * dy) ** 0.5
            if dist > outer_r:
                continue
            if dist <= hub_inner:
                continue
            if dist > rim_r:
                # Crisp dark slate/indigo outer rim for classic desktop contrast.
                alpha = 255 if dist <= outer_r - 0.35 else int(max(0, min(255, (outer_r - dist) * 510)))
                px[x, y] = (34, 40, 74, alpha)
                continue
            if dist <= hub_outer:
                # Inner plastic hub ring.
                if dist > hub_outer - (1.1 if size == 32 else 0.8):
                    px[x, y] = (108, 118, 160, 255)
                else:
                    px[x, y] = (224, 228, 240, 255)
                continue

            # Metallic pearl disc surface with opposing diagonal C2 indigo/lavender diffraction fans.
            diag = (dx + dy) / max(1.0, outer_r)
            anti = (dx - dy) / max(1.0, outer_r)
            base = 228 - int(18 * diag)
            r = base - 4
            g = base - 2
            b = min(255, base + 14)

            if abs(anti) < 0.34:
                strength = 1.0 - abs(anti) / 0.34
                r = int(r - 22 * strength)
                g = int(g - 14 * strength)
                b = min(255, int(b + 24 * strength))
            if abs(diag) < 0.25 and dist > hub_outer + 1.5:
                strength = 1.0 - abs(diag) / 0.25
                r = min(255, int(r + 18 * strength))
                g = min(255, int(g + 16 * strength))
                b = min(255, int(b + 20 * strength))

            # Subtle top-left bevel highlight & bottom-right bevel shadow.
            if dist > rim_r - 1.4:
                if dx + dy < 0:
                    r, g, b = min(255, r + 24), min(255, g + 24), min(255, b + 20)
                else:
                    r, g, b = max(0, r - 38), max(0, g - 34), max(0, b - 20)

            px[x, y] = (max(0, min(255, r)), max(0, min(255, g)), max(0, min(255, b)), 255)

    return im


def render_c2_cd_volume_icons(asset_path: Path = DEFAULT_ASSET_PATH) -> tuple[Image.Image, Image.Image]:
    """Deterministically build 32x32 and 16x16 RGBA C2 CD volume icons from the C2 PNG."""
    badge = _extract_c2_sheep_badge(asset_path)

    # 32x32 icon: render at 2x or directly with crisp Lanczos badge overlay centered in lower-mid disc.
    disc32 = _render_cd_disc_base(32)
    sheep32 = badge.resize((26, 18), Image.Resampling.LANCZOS)
    # Soft white halo behind ears/outline improves readability over the metallic rim.
    overlay32 = Image.new("RGBA", (32, 32), (0, 0, 0, 0))
    overlay32.paste(sheep32, (3, 12), sheep32)
    icon32 = Image.alpha_composite(disc32, overlay32)

    # 16x16 small icon: crisp CD disc + centered C2 sheep badge.
    disc16 = _render_cd_disc_base(16)
    sheep16 = badge.resize((14, 10), Image.Resampling.LANCZOS)
    overlay16 = Image.new("RGBA", (16, 16), (0, 0, 0, 0))
    overlay16.paste(sheep16, (1, 5), sheep16)
    icon16 = Image.alpha_composite(disc16, overlay16)

    return icon32, icon16


def _pack_bits_per_pixel(values: Sequence[int], bits: int) -> bytes:
    per_byte = 8 // bits
    out = bytearray()
    for i in range(0, len(values), per_byte):
        acc = 0
        for j in range(per_byte):
            acc = (acc << bits) | (values[i + j] & ((1 << bits) - 1))
        out.append(acc)
    return bytes(out)


def _rgba_pixels(im: Image.Image) -> list[tuple[int, int, int, int]]:
    raw = im.convert("RGBA").tobytes()
    return [(raw[i], raw[i + 1], raw[i + 2], raw[i + 3]) for i in range(0, len(raw), 4)]


def _encode_classic_icon_triplet(im: Image.Image) -> tuple[bytes, bytes, bytes]:
    """Encode a 32x32 or 16x16 RGBA image into (ICN#/ics#, icl4/ics4, icl8/ics8)."""
    w, h = im.size
    if (w, h) not in ((32, 32), (16, 16)):
        raise ValueError(f"unsupported classic icon size {w}x{h}")
    pixels = _rgba_pixels(im)
    mask_bits: list[int] = []
    bw_bits: list[int] = []
    idx4: list[int] = []
    idx8: list[int] = []

    for r, g, b, a in pixels:
        opaque = a >= 128
        mask_bits.append(1 if opaque else 0)
        if not opaque:
            bw_bits.append(0)
            idx4.append(0)
            idx8.append(0)
        else:
            luma = (299 * r + 587 * g + 114 * b) // 1000
            bw_bits.append(1 if luma < 140 else 0)
            idx4.append(_nearest_palette_idx((r, g, b), MAC_4BIT_PALETTE))
            idx8.append(_nearest_palette_idx((r, g, b), MAC_8BIT_PALETTE))

    mono_plus_mask = _pack_bits_per_pixel(bw_bits, 1) + _pack_bits_per_pixel(mask_bits, 1)
    bits4 = _pack_bits_per_pixel(idx4, 4)
    bits8 = bytes(idx8)
    return mono_plus_mask, bits4, bits8


def _icns_packbits_channel(channel: bytes) -> bytes:
    """Compress a single R/G/B plane using Classic Mac OS .icns PackBits RLE."""
    n = len(channel)
    out = bytearray()
    i = 0
    lit_start = 0

    def flush_literals(end: int) -> None:
        nonlocal lit_start
        while lit_start < end:
            chunk = min(128, end - lit_start)
            out.append(chunk - 1)
            out.extend(channel[lit_start : lit_start + chunk])
            lit_start += chunk

    while i < n:
        run_len = 1
        while i + run_len < n and run_len < 130 and channel[i + run_len] == channel[i]:
            run_len += 1
        if run_len >= 3:
            flush_literals(i)
            out.append(run_len + 125)
            out.append(channel[i])
            i += run_len
            lit_start = i
        else:
            i += 1
            if i - lit_start == 128:
                flush_literals(i)
    flush_literals(n)
    return bytes(out)


def _encode_icns_32bit_and_mask(im: Image.Image) -> tuple[bytes, bytes]:
    """Encode (il32/is32 PackBits-RGB, l8mk/s8mk 8-bit alpha mask) from an RGBA image."""
    pixels = _rgba_pixels(im)
    r_plane = bytes(p[0] if p[3] > 0 else 0 for p in pixels)
    g_plane = bytes(p[1] if p[3] > 0 else 0 for p in pixels)
    b_plane = bytes(p[2] if p[3] > 0 else 0 for p in pixels)
    mask = bytes(p[3] for p in pixels)
    compressed = (
        _icns_packbits_channel(r_plane)
        + _icns_packbits_channel(g_plane)
        + _icns_packbits_channel(b_plane)
    )
    # PIL / IconServices distinguish compressed vs raw RGB by length == w*h*3 or w*h*4.
    if len(compressed) in (len(pixels) * 3, len(pixels) * 4):
        # Emit an explicit uncompressed literal encoding of the 3 channels with length != w*h*3
        # (guaranteed since splitting into 128-byte literal chunks adds 1 byte per chunk).
        def literal_only(ch: bytes) -> bytes:
            out = bytearray()
            for off in range(0, len(ch), 128):
                chunk = ch[off : off + 128]
                out.append(len(chunk) - 1)
                out.extend(chunk)
            return bytes(out)

        compressed = literal_only(r_plane) + literal_only(g_plane) + literal_only(b_plane)
    return compressed, mask


def build_volume_icon_resources(asset_path: Path = DEFAULT_ASSET_PATH) -> dict[bytes, bytes]:
    """Return {4-byte resource type: blob} for ID -16455 including classic and 'icns' entries."""
    icon32, icon16 = render_c2_cd_volume_icons(asset_path)
    icn_hash, icl4, icl8 = _encode_classic_icon_triplet(icon32)
    ics_hash, ics4, ics8 = _encode_classic_icon_triplet(icon16)
    il32, l8mk = _encode_icns_32bit_and_mask(icon32)
    is32, s8mk = _encode_icns_32bit_and_mask(icon16)

    icns_entries = (
        (b"ICN#", icn_hash),
        (b"icl4", icl4),
        (b"icl8", icl8),
        (b"il32", il32),
        (b"l8mk", l8mk),
        (b"ics#", ics_hash),
        (b"ics4", ics4),
        (b"ics8", ics8),
        (b"is32", is32),
        (b"s8mk", s8mk),
    )
    icns_body = bytearray()
    for tag, blob in icns_entries:
        icns_body.extend(struct.pack(">4sI", tag, 8 + len(blob)))
        icns_body.extend(blob)
    icns_blob = struct.pack(">4sI", b"icns", 8 + len(icns_body)) + bytes(icns_body)

    return {
        b"ICN#": icn_hash,
        b"icl4": icl4,
        b"icl8": icl8,
        b"ics#": ics_hash,
        b"ics4": ics4,
        b"ics8": ics8,
        b"icns": icns_blob,
    }


def build_resource_fork_multi(
    resources: Sequence[tuple[bytes, int, int, bytes]],
) -> bytes:
    """Wrap [(rtype_4B, res_id, attrs, blob)] into a Classic Mac OS Resource Manager fork."""
    by_type: dict[bytes, list[tuple[int, int, bytes]]] = {}
    for rtype, rid, attrs, blob in resources:
        if len(rtype) != 4:
            raise ValueError(f"resource type {rtype!r} must be 4 bytes")
        by_type.setdefault(rtype, []).append((rid, attrs, blob))
    if not by_type:
        raise ValueError("resource fork requires at least one resource")

    data_area = bytearray()
    type_list = bytearray(struct.pack(">H", len(by_type) - 1))
    ref_list = bytearray()
    ref_base = 2 + len(by_type) * 8

    for rtype, items in by_type.items():
        type_list.extend(struct.pack(">4sHH", rtype, len(items) - 1, ref_base + len(ref_list)))
        for rid, attrs, blob in items:
            offset_in_data = len(data_area)
            data_area.extend(struct.pack(">I", len(blob)))
            data_area.extend(blob)
            attr_and_off = ((attrs & 0xFF) << 24) | (offset_in_data & 0xFFFFFF)
            ref_list.extend(struct.pack(">hhII", rid, -1, attr_and_off, 0))

    data_off = 256
    data_len = len(data_area)
    map_off = data_off + data_len
    type_list_off = 28
    map_len = type_list_off + len(type_list) + len(ref_list)
    header = struct.pack(">IIII", data_off, map_off, data_len, map_len)

    rmap = bytearray(type_list_off)
    rmap[0:16] = header
    struct.pack_into(">HH", rmap, 24, type_list_off, map_len)
    return header + bytes(240) + bytes(data_area) + bytes(rmap) + bytes(type_list) + bytes(ref_list)


def build_volume_icon_macbinary(asset_path: Path = DEFAULT_ASSET_PATH) -> bytes:
    """Build deterministic MacBinary II bytes for invisible root :Icon\\r (ID -16455)."""
    res_map = build_volume_icon_resources(asset_path)
    entries = [(rtype, ICON_RESOURCE_ID, 0x20, res_map[rtype]) for rtype in ICON_RESOURCE_TYPES]
    rfork = build_resource_fork_multi(entries)
    return startup_screen_pict.build_macbinary_ii(
        "Icon\r",
        b"",
        rfork,
        file_type=b"icon",
        creator=b"MACS",
        fd_flags=0x4000,
    )


def mark_volume_icon(raw: bytearray, volume_name: bytes) -> None:
    """Set kHasCustomIcon (0x0400) on the freshly formatted HFS root directory record."""
    def word(offset: int) -> int:
        return struct.unpack_from(">H", raw, offset)[0]

    def longword(offset: int) -> int:
        return struct.unpack_from(">I", raw, offset)[0]

    block = longword(1024 + 20)
    tree = word(1024 + 28) * 512 + word(1024 + 150) * block
    leaf = longword(tree + 24)
    if (
        raw[1024:1026] != b"BD"
        or word(tree + 32) != 512
        or not leaf
        or (leaf + 1) * 512 > word(1024 + 152) * block
    ):
        raise UpgradeDiscBuildError("Unexpected HFS catalog layout while marking kHasCustomIcon")

    start = tree + leaf * 512
    key = start + word(start + 510)
    record = key + ((raw[key] + 2) & ~1)
    expected_key_name = bytes([len(volume_name)]) + volume_name
    if (
        raw[start + 8] != 255
        or key != start + 14
        or record + 32 > start + 510
        or longword(key + 2) != 1
        or raw[key + 6 : key + 7 + len(volume_name)] != expected_key_name
        or word(record) != 256
        or longword(record + 6) != 2
    ):
        raise UpgradeDiscBuildError(
            f"Cannot identify HFS root directory record for {volume_name!r}"
        )
    raw[record + 30] |= 0x04


def build_notice_text() -> str:
    return "\n".join([
        "SheepStation OS 9.3 Beta 1 Upgrade Disc - Third-Party Notices",
        "=============================================================",
        "",
        "1. SheepStation OS 9.3 Core (org.sheepstation.os)",
        "   - StartupScreen ('PICT' ID 0), Desktop Pictures ('SheepStation 9.3' and",
        "     'SheepStation 9.3 Classic'), and Read Me (OS 9.3 Beta 1).",
        "   - Original SheepStation artwork and clean-room text, licensed GPL-2.0-or-later.",
        "   - Zero Apple binaries, headers, or ROM bytes are included.",
        "",
        "2. SheepBatchImage (org.sheepstation.sheepbatchimage, version 1.0.0)",
        "   - Native PowerPC application built from SheepStation-Apps",
        f"     (https://github.com/khawkins98/SheepStation-Apps, commit {SHEEPBATCHIMAGE_APPS_REV}).",
        "   - Licensed under GNU General Public License, version 2 or later (GPL-2.0-or-later).",
        "   - Embeds the #![no_std] Rust staticlib sheep-batch-filter (GPL-2.0-or-later).",
        "",
        "3. Install SheepStation OS 9.3 companion (APPL/SS93)",
        "   - SheepStation source: SheepShaver/tools/os93-installer (GPL-2.0-or-later).",
        "   - Built with pinned ghcr.io/autc04/retro68; see os93-installer/build.sh.",
        "",
        "Retro68 toolchain runtime libraries linked into SheepBatchImage and the installer",
        "---------------------------------------------------------------",
        "- Retro68 libretrocrt (https://github.com/autc04/Retro68): GNU GPL version 3 or later",
        "  with the GCC Runtime Library Exception, version 3.1.",
        "- GCC libgcc: Copyright Free Software Foundation, GNU GPL version 3 or later with",
        "  the GCC Runtime Library Exception, version 3.1.",
        "- newlib libc: Copyright The Regents of the University of California, Red Hat, Inc.",
        "  and others; BSD-style licences (COPYING.NEWLIB).",
        "",
    ])


def encode_desktop_picture_jpeg(png_path: Path) -> bytes:
    """Deterministically encode a seamless PNG tile as a Mac-compatible baseline RGB JFIF JPEG."""
    if not png_path.is_file():
        raise UpgradeDiscBuildError(f"missing desktop wallpaper asset {png_path}")
    with Image.open(png_path) as im:
        rgb = im.convert("RGB")
        buf = io.BytesIO()
        rgb.save(
            buf,
            format="JPEG",
            quality=92,
            progressive=False,
            optimize=False,
            subsampling=0,
        )
    data = buf.getvalue()
    if not data.startswith(b"\xff\xd8\xff\xe0") or not data.endswith(b"\xff\xd9"):
        raise UpgradeDiscBuildError(f"encoded JPEG for {png_path} is not a clean baseline JFIF")
    if b"Exif\x00" in data[:256] or b"ICC_PROFILE" in data[:1024]:
        raise UpgradeDiscBuildError(f"encoded JPEG for {png_path} contains unexpected EXIF/ICC metadata")
    return data


def _run_hfs(argv: Sequence[str], env: Mapping[str, str]) -> None:
    subprocess.run(argv, check=True, env=env, capture_output=True, text=True)


def require_installer_protocol(resource_fork: bytes) -> None:
    """The #424 app also identifies as APPL/SS93 but never writes a completion record."""
    try:
        protocol = hfs.parse_resource_fork(resource_fork).get(("SS93", 128))
    except hfs.HfsError as exc:
        raise UpgradeDiscBuildError(f"unreadable guest installer resource fork: {exc}") from exc
    if protocol is None or protocol[1] != b"SS93-v1":
        raise UpgradeDiscBuildError(
            "guest installer lacks the SS93-v1 completion record protocol. Rebuild InstallOS93.bin."
        )


def guest_installer_forks(path: Path) -> tuple[bytes, bytes]:
    """Read the PowerPC installer emitted by the standalone Retro68 build."""
    raw = path.read_bytes()
    if len(raw) < 128 or raw[65:73] != b"APPLSS93" or raw[0] or raw[74]:
        raise UpgradeDiscBuildError(f"{path}: expected an APPL/SS93 MacBinary")
    dlen = int.from_bytes(raw[83:87], "big")
    rlen = int.from_bytes(raw[87:91], "big")
    roff = 128 + (dlen + 127) // 128 * 128
    if not rlen or roff + rlen > len(raw) or raw[128:140] != b"Joy!peffpwpc" or dlen < 12:
        raise UpgradeDiscBuildError(f"{path}: incomplete PowerPC installer")
    resources = raw[roff:roff + rlen]
    require_installer_protocol(resources)
    return raw[128:128 + dlen], resources


def verify_built_disc(
    disc_bytes: bytes,
    *,
    expected_startup_rsrc: bytes,
    expected_readme_df: bytes,
    expected_about_df: bytes,
    expected_purple_df: bytes,
    expected_classic_df: bytes,
    expected_batch_df: bytes,
    expected_batch_rf: bytes,
    installer: tuple[bytes, bytes] | None = None,
) -> None:
    """Independently parse the built APM + HFS image with sheeplib.hfs and verify every contract."""
    _ddr_cnt, parts = apm.parse(disc_bytes)
    hfs_parts = [p for p in parts if p.type == "Apple_HFS"]
    if len(hfs_parts) != 1:
        raise UpgradeDiscBuildError(f"expected 1 Apple_HFS partition, got {len(hfs_parts)}")
    if len(disc_bytes) % apm.OPTICAL_SECTOR_BYTES != 0:
        raise UpgradeDiscBuildError(
            f"Upgrade Disc size {len(disc_bytes)} is not a multiple of {apm.OPTICAL_SECTOR_BYTES}"
        )

    vol = hfs.HfsVolume(io.BytesIO(disc_bytes), base=hfs_parts[0].start * apm.BS)
    if vol.volname != VOLUME_NAME:
        raise UpgradeDiscBuildError(f"HFS volume name {vol.volname!r} != {VOLUME_NAME!r}")

    files, folders = vol.catalog_records()
    root_folders = [f for f in folders if f.parent == 1 and f.dirid == 2]
    if len(root_folders) != 1:
        raise UpgradeDiscBuildError(f"expected 1 root folder record, got {len(root_folders)}")
    if (root_folders[0].fd_flags & 0x0400) == 0:
        raise UpgradeDiscBuildError(
            f"root FolderRec.fd_flags 0x{root_folders[0].fd_flags:04x} missing kHasCustomIcon (0x0400)"
        )

    by_path = {vol.path_of(f): f for f in files}

    if installer is not None:
        app = by_path.get((INSTALLER_NAME,))
        if (app is None or app.ftype != b"APPL" or app.creator != b"SS93"
                or not app.fd_flags & 0x0400
                or (vol.read_fork(app), vol.read_fork(app, resource=True)) != installer):
            raise UpgradeDiscBuildError("guest installer metadata or forks mismatch")

    icon_rec = by_path.get(("Icon\r",))
    if icon_rec is None:
        raise UpgradeDiscBuildError("missing root :Icon\\r file")
    if icon_rec.ftype != b"icon" or icon_rec.creator != b"MACS":
        raise UpgradeDiscBuildError(
            f":Icon\\r Finder codes {icon_rec.ftype!r}/{icon_rec.creator!r} != b'icon'/b'MACS'"
        )
    if (icon_rec.fd_flags & 0x4000) == 0:
        raise UpgradeDiscBuildError(
            f":Icon\\r fd_flags 0x{icon_rec.fd_flags:04x} missing kIsInvisible (0x4000)"
        )
    if icon_rec.dlen != 0 or icon_rec.rlen == 0:
        raise UpgradeDiscBuildError(
            f":Icon\\r fork sizes invalid (dlen={icon_rec.dlen}, rlen={icon_rec.rlen})"
        )
    icon_rsrc = hfs.parse_resource_fork(vol.read_fork(icon_rec, resource=True))
    for rtype in ICON_RESOURCE_TYPES:
        key = (rtype.decode("mac_roman"), ICON_RESOURCE_ID)
        if key not in icon_rsrc or not icon_rsrc[key][1]:
            raise UpgradeDiscBuildError(f":Icon\\r missing resource {key}")
    icns_bytes = icon_rsrc[("icns", ICON_RESOURCE_ID)][1]
    with Image.open(io.BytesIO(icns_bytes)) as parsed_icns:
        if parsed_icns.size != (32, 32):
            raise UpgradeDiscBuildError(f":Icon\\r 'icns' decoded size {parsed_icns.size} != (32, 32)")

    ss_rec = by_path.get(("StartupScreen",))
    if ss_rec is None or ss_rec.ftype != b"PICT" or ss_rec.creator != b"ttxt":
        raise UpgradeDiscBuildError("missing or mistyped /StartupScreen")
    if vol.read_fork(ss_rec) != b"" or vol.read_fork(ss_rec, resource=True) != expected_startup_rsrc:
        raise UpgradeDiscBuildError("/StartupScreen forks do not match deterministic PICT ID 0 build")

    rm_rec = by_path.get(("Read Me (OS 9.3 Beta 1)",))
    if rm_rec is None or rm_rec.ftype != b"TEXT" or rm_rec.creator != b"ttxt":
        raise UpgradeDiscBuildError("missing or mistyped /Read Me (OS 9.3 Beta 1)")
    if vol.read_fork(rm_rec) != expected_readme_df or vol.read_fork(rm_rec, resource=True) != b"":
        raise UpgradeDiscBuildError("/Read Me (OS 9.3 Beta 1) forks mismatch")

    about_rec = by_path.get((ABOUT_OS93_NAME,))
    if about_rec is None or about_rec.ftype != b"TEXT" or about_rec.creator != b"ttxt":
        raise UpgradeDiscBuildError(f"missing or mistyped /{ABOUT_OS93_NAME}")
    if vol.read_fork(about_rec) != expected_about_df or vol.read_fork(about_rec, resource=True) != b"":
        raise UpgradeDiscBuildError(f"/{ABOUT_OS93_NAME} forks mismatch")

    for wp_name, expected_wp in (
        (WALLPAPER_PURPLE_NAME, expected_purple_df),
        (WALLPAPER_CLASSIC_NAME, expected_classic_df),
    ):
        wp_rec = by_path.get(("Desktop Pictures", wp_name))
        if (
            wp_rec is None
            or wp_rec.ftype != b"JPEG"
            or wp_rec.creator != b"apcp"
            or wp_rec.fd_flags != 0
        ):
            raise UpgradeDiscBuildError(f"missing or mistyped /Desktop Pictures/{wp_name}")
        wp_df = vol.read_fork(wp_rec)
        if wp_df != expected_wp or vol.read_fork(wp_rec, resource=True) != b"":
            raise UpgradeDiscBuildError(f"/Desktop Pictures/{wp_name} forks mismatch")
        if not wp_df.startswith(b"\xff\xd8\xff\xe0"):
            raise UpgradeDiscBuildError(f"/Desktop Pictures/{wp_name} lacks baseline JFIF header")

    sbi_rec = by_path.get(("Applications", "SheepBatchImage"))
    if (
        sbi_rec is None
        or sbi_rec.ftype != b"APPL"
        or sbi_rec.creator != b"SbI1"
        or sbi_rec.fd_flags != 0
    ):
        raise UpgradeDiscBuildError("missing or mistyped /Applications/SheepBatchImage")
    if (
        vol.read_fork(sbi_rec) != expected_batch_df
        or vol.read_fork(sbi_rec, resource=True) != expected_batch_rf
    ):
        raise UpgradeDiscBuildError("/Applications/SheepBatchImage forks do not match pinned SHA-256")


def build_upgrade_disc_bundle(
    out_dir: Path,
    *,
    asset_path: Path = DEFAULT_ASSET_PATH,
    purple_tile_path: Path = DEFAULT_PURPLE_TILE_PATH,
    classic_tile_path: Path = DEFAULT_CLASSIC_TILE_PATH,
    sheepbatchimage_bin: Path | None = None,
    guest_installer: Path | None = None,
    environ: Mapping[str, str] | None = None,
    home: Path | None = None,
    shared_dump: Path | None = None,
    apps_dir: Path | None = None,
) -> dict[str, object]:
    for tool in ("hformat", "hmkdir", "hcopy", "hattrib", "humount"):
        if not shutil.which(tool):
            raise UpgradeDiscBuildError(
                f"missing required hfsutils binary {tool!r}; run `brew install hfsutils`"
            )

    if guest_installer is None:
        build_dir = out_dir.resolve() / "guest-installer-build"
        subprocess.run([str(SHAVER_TOOLS / "os93-installer" / "build.sh"), str(build_dir)], check=True)
        guest_installer = build_dir / "InstallOS93.bin"
    installer = guest_installer_forks(guest_installer)
    guest_tools_hook = load_guest_tools_hook()
    sbi_source, batch_df, batch_rf = resolve_sheepbatchimage_bin(
        sheepbatchimage_bin,
        environ=environ,
        home=home,
        shared_dump=shared_dump,
        apps_dir=apps_dir,
    )
    startup_df, startup_rf = startup_screen_pict.build_startup_screen_forks(asset_path)
    readme_df = build_read_me_text(int(guest_tools_hook["disc_version"]))
    about_df = build_about_os93_text(int(guest_tools_hook["disc_version"]))
    purple_df = encode_desktop_picture_jpeg(purple_tile_path)
    classic_df = encode_desktop_picture_jpeg(classic_tile_path)
    icon_mb = build_volume_icon_macbinary(asset_path)

    startup_mb = startup_screen_pict.build_macbinary_ii(
        "StartupScreen",
        startup_df,
        startup_rf,
        file_type=b"PICT",
        creator=b"ttxt",
        fd_flags=0x0000,
    )
    batch_mb = startup_screen_pict.build_macbinary_ii(
        "SheepBatchImage",
        batch_df,
        batch_rf,
        file_type=b"APPL",
        creator=b"SbI1",
        fd_flags=0x0000,
    )

    with tempfile.TemporaryDirectory(prefix="ns-upgrade-disc-") as td_raw:
        td = Path(td_raw)
        env = dict(os.environ, HOME=str(td))
        raw_hfs = td / "upgrade-raw.hfs"
        with raw_hfs.open("wb") as handle:
            handle.truncate(IMAGE_BYTES)

        icon_file = td / "Icon.bin"
        icon_file.write_bytes(icon_mb)
        ss_file = td / "StartupScreen.bin"
        ss_file.write_bytes(startup_mb)
        rm_file = td / "ReadMe.txt"
        rm_file.write_bytes(readme_df)
        about_file = td / "AboutOS93.txt"
        about_file.write_bytes(about_df)
        purple_file = td / "SheepStation93.jpg"
        purple_file.write_bytes(purple_df)
        classic_file = td / "SheepStation93Classic.jpg"
        classic_file.write_bytes(classic_df)
        sbi_file = td / "SheepBatchImage.bin"
        sbi_file.write_bytes(batch_mb)

        _run_hfs(["hformat", "-l", VOLUME_NAME, str(raw_hfs)], env)
        try:
            if installer is not None:
                app_file = td / "InstallOS93.bin"
                app_file.write_bytes(startup_screen_pict.build_macbinary_ii(
                    INSTALLER_NAME, *installer, file_type=b"APPL", creator=b"SS93", fd_flags=0x0400,
                ))
                _run_hfs(["hcopy", "-m", str(app_file), f":{INSTALLER_NAME}"], env)
            _run_hfs(["hmkdir", ":Applications"], env)
            _run_hfs(["hmkdir", ":Desktop Pictures"], env)
            _run_hfs(["hcopy", "-m", str(icon_file), ":Icon\r"], env)
            _run_hfs(["hattrib", "+i", ":Icon\r"], env)
            _run_hfs(["hcopy", "-m", str(ss_file), ":StartupScreen"], env)
            _run_hfs(["hcopy", "-r", str(rm_file), ":Read Me (OS 9.3 Beta 1)"], env)
            _run_hfs(["hattrib", "-t", "TEXT", "-c", "ttxt", ":Read Me (OS 9.3 Beta 1)"], env)
            _run_hfs(["hcopy", "-r", str(about_file), f":{ABOUT_OS93_NAME}"], env)
            _run_hfs(["hattrib", "-t", "TEXT", "-c", "ttxt", f":{ABOUT_OS93_NAME}"], env)
            _run_hfs(["hcopy", "-r", str(purple_file), f":Desktop Pictures:{WALLPAPER_PURPLE_NAME}"], env)
            _run_hfs(["hattrib", "-t", "JPEG", "-c", "apcp", f":Desktop Pictures:{WALLPAPER_PURPLE_NAME}"], env)
            _run_hfs(["hcopy", "-r", str(classic_file), f":Desktop Pictures:{WALLPAPER_CLASSIC_NAME}"], env)
            _run_hfs(["hattrib", "-t", "JPEG", "-c", "apcp", f":Desktop Pictures:{WALLPAPER_CLASSIC_NAME}"], env)
            _run_hfs(["hcopy", "-m", str(sbi_file), ":Applications:SheepBatchImage"], env)
        finally:
            subprocess.run(["humount"], env=env, check=False, capture_output=True)

        raw = bytearray(raw_hfs.read_bytes())
        vol_bytes = VOLUME_NAME.encode("mac_roman")
        mark_volume_icon(raw, vol_bytes)
        disc_bytes = apm.wrap_hfs_data_only(bytes(raw), name=vol_bytes)

    verify_built_disc(
        disc_bytes,
        expected_startup_rsrc=startup_rf,
        expected_readme_df=readme_df,
        expected_about_df=about_df,
        expected_purple_df=purple_df,
        expected_classic_df=classic_df,
        expected_batch_df=batch_df,
        expected_batch_rf=batch_rf,
        installer=installer,
    )

    image_sha = sha256_hex(disc_bytes)
    catalog = {
        "schema": SCHEMA,
        "disc_id": DISC_ID,
        "disc_version": DISC_VERSION,
        "target_os_version": TARGET_OS_VERSION,
        "min_os_version": MIN_OS_VERSION,
        "requires_profile": REQUIRES_PROFILE,
        "requires_host_caps": [],
        "media": {
            "image_sha256": image_sha,
            "image_size_bytes": len(disc_bytes),
            "volume_name": VOLUME_NAME,
        },
        "guest_tools": guest_tools_hook,
        "packages": [
            {
                "package_id": SHEEPSTATION_OS_PACKAGE_ID,
                "version": DISC_VERSION,
                "kind": "os_upgrade",
                "requires_profile": REQUIRES_PROFILE,
                "requires_host_caps": [],
                "restart_mode": "none",
                "dependencies": [],
                "payloads": [
                    {
                        "source_path": "/StartupScreen",
                        "install_path": "/System Folder/StartupScreen",
                        "data_fork_sha256": sha256_hex(startup_df),
                        "data_fork_bytes": len(startup_df),
                        "resource_fork_sha256": sha256_hex(startup_rf),
                        "resource_fork_bytes": len(startup_rf),
                        "finder_metadata": {
                            "file_type": "PICT",
                            "creator": "ttxt",
                            "fd_flags": 0,
                        },
                    },
                    {
                        "source_path": "/Read Me (OS 9.3 Beta 1)",
                        "install_path": "/Applications (Mac OS 9)/SheepStation OS 9.3 Beta 1 Read Me",
                        "data_fork_sha256": sha256_hex(readme_df),
                        "data_fork_bytes": len(readme_df),
                        "resource_fork_sha256": sha256_hex(b""),
                        "resource_fork_bytes": 0,
                        "finder_metadata": {
                            "file_type": "TEXT",
                            "creator": "ttxt",
                            "fd_flags": 0,
                        },
                    },
                    {
                        "source_path": f"/{ABOUT_OS93_NAME}",
                        "install_path": f"/System Folder/Apple Menu Items/{ABOUT_OS93_NAME}",
                        "data_fork_sha256": sha256_hex(about_df),
                        "data_fork_bytes": len(about_df),
                        "resource_fork_sha256": sha256_hex(b""),
                        "resource_fork_bytes": 0,
                        "finder_metadata": {
                            "file_type": "TEXT",
                            "creator": "ttxt",
                            "fd_flags": 0,
                        },
                    },
                    {
                        "source_path": f"/Desktop Pictures/{WALLPAPER_PURPLE_NAME}",
                        "install_path": f"/System Folder/Appearance/Desktop Pictures/{WALLPAPER_PURPLE_NAME}",
                        "data_fork_sha256": sha256_hex(purple_df),
                        "data_fork_bytes": len(purple_df),
                        "resource_fork_sha256": sha256_hex(b""),
                        "resource_fork_bytes": 0,
                        "finder_metadata": {
                            "file_type": "JPEG",
                            "creator": "apcp",
                            "fd_flags": 0,
                        },
                    },
                    {
                        "source_path": f"/Desktop Pictures/{WALLPAPER_CLASSIC_NAME}",
                        "install_path": f"/System Folder/Appearance/Desktop Pictures/{WALLPAPER_CLASSIC_NAME}",
                        "data_fork_sha256": sha256_hex(classic_df),
                        "data_fork_bytes": len(classic_df),
                        "resource_fork_sha256": sha256_hex(b""),
                        "resource_fork_bytes": 0,
                        "finder_metadata": {
                            "file_type": "JPEG",
                            "creator": "apcp",
                            "fd_flags": 0,
                        },
                    },
                ],
            },
            {
                "package_id": SHEEPBATCHIMAGE_PACKAGE_ID,
                "version": SHEEPBATCHIMAGE_VERSION,
                "kind": "app",
                "requires_profile": REQUIRES_PROFILE,
                "requires_host_caps": [],
                "restart_mode": "none",
                "dependencies": [],
                "payloads": [
                    {
                        "source_path": "/Applications/SheepBatchImage",
                        "install_path": "/Applications (Mac OS 9)/SheepBatchImage",
                        "data_fork_sha256": SHEEPBATCHIMAGE_PEF_SHA256,
                        "data_fork_bytes": SHEEPBATCHIMAGE_PEF_BYTES,
                        "resource_fork_sha256": SHEEPBATCHIMAGE_RESOURCE_SHA256,
                        "resource_fork_bytes": SHEEPBATCHIMAGE_RESOURCE_BYTES,
                        "finder_metadata": {
                            "file_type": SHEEPBATCHIMAGE_FILE_TYPE,
                            "creator": SHEEPBATCHIMAGE_CREATOR,
                            "fd_flags": 0,
                        },
                    }
                ],
            },
        ],
    }

    catalog_bytes = (json.dumps(catalog, indent=2) + "\n").encode("utf-8")
    catalog_sha = sha256_hex(catalog_bytes)
    pin = {
        "schema": PIN_SCHEMA,
        "disc_id": DISC_ID,
        "target_os_version": TARGET_OS_VERSION,
        "verification": "release-pinned-sha256",
        "catalog_sha256": catalog_sha,
        "image_sha256": image_sha,
        "image_filename": IMAGE_FILENAME,
    }
    pin_bytes = (json.dumps(pin, indent=2) + "\n").encode("utf-8")
    notice_bytes = build_notice_text().encode("utf-8")

    out_dir.mkdir(parents=True, exist_ok=True)
    for filename, payload in (
        (IMAGE_FILENAME, disc_bytes),
        (CATALOG_FILENAME, catalog_bytes),
        (PIN_FILENAME, pin_bytes),
        (NOTICE_FILENAME, notice_bytes),
    ):
        dest = out_dir / filename
        tmp_dest = dest.with_suffix(dest.suffix + ".tmp")
        tmp_dest.write_bytes(payload)
        os.replace(tmp_dest, dest)

    return {
        "out_dir": str(out_dir),
        "sheepbatchimage_source": str(sbi_source),
        "image_sha256": image_sha,
        "image_size_bytes": len(disc_bytes),
        "catalog_sha256": catalog_sha,
        "guest_tools_disc_version": guest_tools_hook["disc_version"],
    }


def main(argv: Sequence[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument(
        "--out-dir",
        "--out",
        dest="out_dir",
        type=Path,
        default=DEFAULT_OUT_DIR,
        help=f"Output bundle directory (default: {DEFAULT_OUT_DIR})",
    )
    parser.add_argument(
        "--asset",
        type=Path,
        default=DEFAULT_ASSET_PATH,
        help=f"384x320 C2 PNG asset path (default: {DEFAULT_ASSET_PATH})",
    )
    parser.add_argument(
        "--sheepbatchimage-bin",
        type=Path,
        default=None,
        help="Path to pinned SheepBatchImage.bin MacBinary II file",
    )
    parser.add_argument("--guest-installer", type=Path,
                        help="Use an explicitly built InstallOS93.bin (otherwise build with pinned Retro68)")
    args = parser.parse_args(argv)
    try:
        info = build_upgrade_disc_bundle(
            args.out_dir,
            asset_path=args.asset,
            sheepbatchimage_bin=args.sheepbatchimage_bin,
            guest_installer=args.guest_installer,
        )
    except UpgradeDiscBuildError as exc:
        print(f"build-upgrade-disc: {exc}", file=sys.stderr)
        return 1
    print(
        f"BUILT UPGRADE DISC: {info['out_dir']} "
        f"image_sha256={info['image_sha256']} "
        f"catalog_sha256={info['catalog_sha256']} "
        f"guest_tools_disc_version={info['guest_tools_disc_version']}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
