#!/usr/bin/env python3
"""Read-only bounded decoded-Console crop restoration, with a held-drag witness.

This is for the Standard Display test's potentially lossy Console transport.
It neither proves exact guest VRAM restoration nor identifies a codec cause.
"""
from __future__ import annotations
import argparse
import json
from pathlib import Path
from PIL import Image, ImageChops


def _load(path: Path, metadata: dict) -> Image.Image:
    values = [metadata.get(key) for key in ("left", "top", "width", "height")]
    if any(type(value) is not int for value in values):
        raise ValueError("crop origin and dimensions must be integer metadata")
    left, top, width, height = values
    if left < 0 or top < 0 or width <= 8 or height <= 8:
        raise ValueError("invalid crop origin or dimensions")
    with Image.open(path) as original:
        original.load()
        if original.format != "PNG" or original.size != (width, height):
            raise ValueError("PNG extent does not match crop metadata")
        if original.convert("RGBA").getchannel("A").getextrema() != (255, 255):
            raise ValueError("crop is not opaque")
        image = original.convert("RGB")
    colors = image.getcolors(8)
    if colors is not None and len(colors) < 8:
        raise ValueError("crop is flat or insufficiently painted")
    return image


def _difference(baseline: Image.Image, sample: Image.Image) -> dict:
    red, green, blue = ImageChops.difference(baseline, sample).split()
    maximum = ImageChops.lighter(ImageChops.lighter(red, green), blue)
    histogram = maximum.histogram()
    pixels = baseline.width * baseline.height
    within8 = sum(histogram[:9]) / pixels
    max_delta = maximum.getextrema()[1]
    return {"pixels": pixels, "maxChannelDelta": max_delta,
            "within8Fraction": within8, "over32Fraction": sum(histogram[33:]) / pixels,
            "restored": max_delta <= 32 and within8 >= 0.995}


def assess(baseline: Path, held: Path, sample: Path,
           baseline_metadata: dict, held_metadata: dict, sample_metadata: dict) -> dict:
    if any(not isinstance(metadata, dict)
           for metadata in (baseline_metadata, held_metadata, sample_metadata)):
        raise ValueError("crop metadata must be objects")
    keys = ("left", "top", "width", "height")
    geometry = tuple(baseline_metadata.get(key) for key in keys)
    if any(tuple(metadata.get(key) for key in keys) != geometry
           for metadata in (held_metadata, sample_metadata)):
        raise ValueError("crop origin or dimensions changed")
    original = _load(baseline, baseline_metadata)
    held_image = _load(held, held_metadata)
    sample_image = _load(sample, sample_metadata)
    witness = _difference(original, held_image)
    result = _difference(original, sample_image)
    # The same restoration predicate must reject the actual held drawing,
    # with substantial high-contrast change. A hash change or codec noise alone
    # cannot license a tolerant restoration verdict.
    qualified = not witness["restored"] and witness["over32Fraction"] > 0.01
    return {"status": "PASS" if qualified and result["restored"] else "FAIL",
            "scope": "bounded decoded Console crop; not exact guest VRAM or codec attribution",
            "limits": {"maxChannelDelta": 32, "minimumWithin8Fraction": 0.995,
                       "minimumHeldOver32FractionExclusive": 0.01},
            "geometry": dict(zip(keys, geometry)), "controlQualified": qualified,
            "held": witness, "sample": result, "restored": result["restored"]}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("baseline", "held", "sample", "baseline-metadata", "held-metadata", "sample-metadata"):
        parser.add_argument("--" + name, type=Path, required=True)
    args = parser.parse_args()
    try:
        result = assess(args.baseline, args.held, args.sample,
                        json.loads(args.baseline_metadata.read_text()),
                        json.loads(args.held_metadata.read_text()),
                        json.loads(args.sample_metadata.read_text()))
    except (ValueError, OSError, KeyError, TypeError) as error:
        result = {"status": "FAIL", "error": str(error)}
    print(json.dumps(result))
    return 0 if result["status"] == "PASS" else 1


if __name__ == "__main__":
    raise SystemExit(main())
