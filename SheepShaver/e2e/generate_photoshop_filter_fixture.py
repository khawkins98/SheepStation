#!/usr/bin/env python3
"""Generate the deterministic private Photoshop filter benchmark TIFF."""

from __future__ import annotations

import argparse
import os
from pathlib import Path
import subprocess

from PIL import Image, ImageDraw, ImageFilter


# The guest opens this file through the extfs "Unix" volume (host `/`), so it must live at an
# absolute host path the guest can walk: every component visible in a Mac OS 9 Open dialog (no
# leading dot) and at most 31 characters. /Users/Shared is the macOS all-users directory, so the
# default names no particular person (#2527). The file is regenerated before every filter run,
# so moving it loses nothing. Override with NS_E2E_PHOTOSHOP_FIXTURE=/abs/path.tif.
FIXTURE_ENV = "NS_E2E_PHOTOSHOP_FIXTURE"
NEUTRAL_DEFAULT = Path("/Users/Shared/NewSheep/Photoshop Bench/NewSheep Filter Bench.tif")


def fixture_path() -> Path:
    """The configured fixture path: $NS_E2E_PHOTOSHOP_FIXTURE, else the neutral default."""
    value = os.environ.get(FIXTURE_ENV)
    path = Path(value).expanduser() if value else NEUTRAL_DEFAULT
    if not path.is_absolute():
        raise ValueError(f"${FIXTURE_ENV} must be an absolute path: {value}")
    return path


def guest_walk(path: Path) -> tuple[str, ...]:
    """The folder/file names typed in the guest's Open dialog to reach `path` via "Unix"."""
    parts = path.parts[1:]
    bad = [part for part in parts if part.startswith(".") or len(part) > 31]
    if bad:
        raise ValueError(f"fixture path component(s) {bad} cannot be typed in a Mac OS 9 Open "
                         f"dialog (leading dot or longer than 31 characters): {path}")
    return ("Unix", *parts)


DEFAULT_OUTPUT = fixture_path()
FINDER_INFO = b"TIFF8BIM" + bytes(24)


def generate(path: Path, size: int = 4096) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    gradient = Image.linear_gradient("L").resize((size, size))
    vertical = gradient.transpose(Image.Transpose.ROTATE_90)
    blue = Image.blend(gradient, vertical, 0.5)
    image = Image.merge("RGB", (gradient, vertical, blue))

    checker = Image.new("RGB", (size, size), (0, 0, 0))
    draw = ImageDraw.Draw(checker)
    cell = max(12, size * 192 // 4096)
    for y in range(0, size, cell):
        for x in range(0, size, cell):
            color = ((64, 0, 48) if ((x // cell) ^ (y // cell)) & 1
                     else (0, 48, 32))
            draw.rectangle(
                (x, y, min(size, x + cell - 1), min(size, y + cell - 1)),
                fill=color,
            )
    image = Image.blend(image, checker, 0.28)
    draw = ImageDraw.Draw(image)
    for index in range(32):
        inset = size * (64 + index * 54) // 4096
        color = ((index * 47) % 256, (220 - index * 29) % 256,
                 (40 + index * 71) % 256)
        draw.ellipse(
            (inset, inset, size - inset, size - inset),
            outline=color,
            width=max(1, size * 17 // 4096),
        )
    image = image.filter(ImageFilter.GaussianBlur(size * 2.4 / 4096))
    image.save(path, format="TIFF", compression="tiff_lzw")
    subprocess.run(
        ["xattr", "-wx", "com.apple.FinderInfo", FINDER_INFO.hex(), str(path)],
        check=True,
    )


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT)
    parser.add_argument("--size", type=int, default=4096)
    args = parser.parse_args()
    if args.size < 128:
        parser.error("--size must be at least 128")
    generate(args.output.resolve(), args.size)
    print(args.output.resolve())
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
