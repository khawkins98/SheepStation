#!/usr/bin/env python3
"""Compare a real WebView screenshot with its same-boundary live canvas export."""
from __future__ import annotations
import argparse
import json
from pathlib import Path
from PIL import Image, ImageChops


def compare(screenshot: Path, framebuffer: Path, geometry: dict) -> dict:
    with Image.open(framebuffer) as source, Image.open(screenshot) as presented:
        source.load()
        presented.load()
        if "A" in source.getbands() and source.getchannel("A").getextrema() != (255, 255):
            raise ValueError("source canvas is not opaque")
        rect = geometry["canvas"]
        if abs(rect["width"] - source.width) > 1 or abs(rect["height"] - source.height) > 1:
            raise ValueError("canvas is not presented at 1:1 CSS geometry")
        scale = presented.width / geometry["viewportWidth"]
        if not 0.5 <= scale <= 4:
            raise ValueError("unqualified screenshot scale")
        left, top = round(rect["x"] * scale), round(rect["y"] * scale)
        width, height = round(source.width * scale), round(source.height * scale)
        if left < 0 or top < 0 or left + width > presented.width or top + height > presented.height:
            raise ValueError("full guest canvas extends outside the screenshot")
        actual = presented.crop((left, top, left + width, top + height)).convert("RGB")
        if actual.size != source.size:
            actual = actual.resize(source.size, Image.Resampling.BOX)
        source = source.convert("RGB")
        actual_colors = actual.getcolors(8)
        if actual_colors is not None and len(actual_colors) < 8:
            raise ValueError("visible canvas is flat or insufficiently painted")
        colors = source.getcolors(8)
        if colors is not None and len(colors) < 8:
            raise ValueError("source canvas is flat or insufficiently painted")
        difference = ImageChops.difference(source, actual)
        def fraction(image):
            red, green, blue = image.split()
            maximum = ImageChops.lighter(ImageChops.lighter(red, green), blue)
            return sum(maximum.histogram()[:25]) / (image.width * image.height)
        # Subpixel rasterization and a cursor/menu-clock update may differ between the two
        # adjacent captures. These tight coverage bounds reject missing presentation; they
        # do not replace the journey's typed guest-error and foreground ownership checks.
        match = fraction(difference)
        # Check every outer band independently: a large matching centre cannot hide clipped edges.
        band = min(16, source.width // 4, source.height // 4)
        bands = [(0, 0, source.width, band), (0, source.height-band, source.width, source.height),
                 (0, 0, band, source.height), (source.width-band, 0, source.width, source.height)]
        edges = [fraction(difference.crop(box)) for box in bands]
        result = {"match": match, "edges": edges, "minimum": 0.98,
                  "framebuffer": list(source.size), "screenshotScale": scale}
        if match < 0.98 or min(edges) < 0.98:
            raise ValueError("visible Console differs from its live framebuffer: " + json.dumps(result))
        return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--screenshot", type=Path, required=True)
    parser.add_argument("--framebuffer", type=Path, required=True)
    parser.add_argument("--geometry", type=Path, required=True)
    args = parser.parse_args()
    try:
        receipt = compare(args.screenshot, args.framebuffer, json.loads(args.geometry.read_text()))
    except (ValueError, OSError, KeyError) as error:
        print(json.dumps({"status": "FAIL", "error": str(error)}))
        return 1
    print(json.dumps({"status": "PASS", **receipt}))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
