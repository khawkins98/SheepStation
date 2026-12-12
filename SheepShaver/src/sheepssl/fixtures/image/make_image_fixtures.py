#!/usr/bin/env python3
"""Regenerates the synthetic WebP/AVIF fixtures for sheepssl_image_test.cpp (#47 slice 5).

Every image is drawn here from flat colours and gradients: no photographs, no third-party
content. The checked-in files are what the unit test reads (the test needs no Python or
Pillow); rerun this only to change a fixture, then update the expectations in
sheepssl_image_test.cpp.

    python3 -I SheepShaver/src/sheepssl/fixtures/image/make_image_fixtures.py

Needs Pillow with WebP and AVIF support (Pillow 11.2+ for AVIF).
"""
import io
import os
import sys

from PIL import Image, ImageDraw


def gradient(w, h, mode="RGB"):
    im = Image.new(mode, (w, h))
    px = im.load()
    for y in range(h):
        for x in range(w):
            c = (x * 255 // max(1, w - 1), y * 255 // max(1, h - 1), 128)
            px[x, y] = c if mode == "RGB" else c + (255,)
    return im


def main(out):
    os.makedirs(out, exist_ok=True)
    p = lambda n: os.path.join(out, n)  # noqa: E731

    # Opaque, wider than the 800 px cap: converts to an 800x400 JPEG.
    gradient(1200, 600).save(p("opaque-1200x600.webp"), quality=40, method=6)

    # Real transparency (a transparent left half): converts to a PNG.
    im = gradient(300, 200, "RGBA")
    ImageDraw.Draw(im).rectangle([0, 0, 149, 199], fill=(0, 0, 0, 0))
    im.save(p("alpha-300x200.webp"), lossless=True)

    # Declares alpha but every pixel is opaque: still a JPEG. Encoders drop an
    # all-opaque alpha channel, so this sets the VP8L header's alpha_is_used
    # bit by hand (bit 28 of the little-endian word after the 0x2f signature).
    buf = io.BytesIO()
    gradient(200, 100).save(buf, "WEBP", lossless=True)
    d = bytearray(buf.getvalue())
    assert d[12:16] == b"VP8L" and d[20] == 0x2F
    d[24] |= 0x10
    with open(p("opaque-alpha-flag-200x100.webp"), "wb") as f:
        f.write(d)

    # Animated: frame 0 red, frame 1 green, frame 2 blue. Only frame 0 is kept.
    frames = [Image.new("RGB", (160, 120), c) for c in ((255, 0, 0), (0, 255, 0), (0, 0, 255))]
    frames[0].save(p("anim-3-160x120.webp"), save_all=True, append_images=frames[1:], duration=100, loop=0,
                   lossless=True)

    # EXIF orientation 6 (rotate 90 degrees clockwise to display): stored
    # 200x100 with a red left half and a blue right half; shown 100x200 with
    # red on top.
    im = Image.new("RGB", (200, 100), (255, 0, 0))
    ImageDraw.Draw(im).rectangle([100, 0, 199, 99], fill=(0, 0, 255))
    exif = Image.Exif()
    exif[0x0112] = 6
    im.save(p("exif-rot6-200x100.webp"), lossless=True, exif=exif.tobytes())

    # AVIF, opaque and with alpha.
    gradient(1000, 500).save(p("opaque-1000x500.avif"), quality=40)
    im = gradient(120, 80, "RGBA")
    ImageDraw.Draw(im).rectangle([0, 0, 59, 79], fill=(0, 0, 0, 0))
    im.save(p("alpha-120x80.avif"), quality=60)

    # Animated AVIF (an avis sequence): frame 0 red, frame 1 green.
    frames = [Image.new("RGB", (96, 64), c) for c in ((255, 0, 0), (0, 255, 0))]
    frames[0].save(p("anim-2-96x64.avif"), save_all=True, append_images=frames[1:], duration=100, quality=60)

    # An AVIF whose ispe property lies: coded 1000x1000, ispe says 100x100.
    # ImageIO then returns an all-transparent frame (slice 5 review); the
    # converter must relay the original instead of a blank image. Opaque and
    # with alpha.
    for name, mode, colour in (("ispe-lie-opaque.avif", "RGB", (200, 40, 40)),
                               ("ispe-lie-alpha.avif", "RGBA", (200, 40, 40, 255))):
        im = Image.new(mode, (1000, 1000), colour)
        if mode == "RGBA":
            ImageDraw.Draw(im).rectangle([0, 0, 499, 999], fill=(0, 0, 0, 0))
        buf = io.BytesIO()
        im.save(buf, "AVIF", quality=50)
        d = bytearray(buf.getvalue())
        i = d.find(b"ispe")
        assert i > 0 and d.find(b"ispe", i + 4) < 0
        d[i + 8:i + 16] = (100).to_bytes(4, "big") + (100).to_bytes(4, "big")
        with open(p(name), "wb") as f:
            f.write(d)

    # Past the 2^24 input-pixel cap (5000x4000 = 20 Mpx), tiny on disk: refused from its
    # header, before any decode.
    Image.new("RGB", (5000, 4000), (40, 90, 160)).save(p("huge-5000x4000.webp"), lossless=True)

    # Tall: 800x4000 is within the width cap but past the 2,000,000-pixel output cap.
    Image.new("RGB", (800, 4000), (200, 180, 20)).save(p("tall-800x4000.webp"), lossless=True)


if __name__ == "__main__":
    main(sys.argv[1] if len(sys.argv) > 1 else os.path.dirname(os.path.abspath(__file__)))
