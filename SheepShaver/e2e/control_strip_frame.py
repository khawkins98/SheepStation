#!/usr/bin/env python3
"""Read-only stock 9.2.2 bottom-left Control Strip footprint/crop observation.

This classifies the grey footprint, not icon correctness or a guest operation.
The caller must independently bind the frame/run and verify real input/DM End.
"""
import argparse
import hashlib
import json
from pathlib import Path
from PIL import Image


def observe(frame: Path, prefix: Path) -> dict:
    original = Image.open(frame)
    alpha = original.getchannel('A').getextrema() if 'A' in original.getbands() else (255, 255)
    if alpha != (255, 255):
        raise ValueError(f'frame is not opaque: alpha={alpha}')
    image = original.convert('RGB')
    if image.width < 500 or image.height < 240:
        raise ValueError('unsupported frame extent for this stock-media observation')
    band = image.crop((0, image.height - 24, 500, image.height))
    counts = [0] * band.width
    for y in range(band.height):
        for x in range(band.width):
            r, g, b = band.getpixel((x, y))
            if min(r, g, b) >= 100 and max(r, g, b) - min(r, g, b) <= 4:
                counts[x] += 1
    xs = [x for x, count in enumerate(counts) if count >= 2]
    components = []
    for x in xs:
        if not components or x - components[-1][1] > 2:
            components.append([x, x])
        else:
            components[-1][1] = x
    band.save(str(prefix) + '-strip.png')
    body = image.crop((0, image.height - 24, 464, image.height))
    body.save(str(prefix) + '-body.png')
    return {'frame': str(frame), 'width': image.width, 'height': image.height,
            'band': [0, image.height - 24, 500, image.height], 'alpha': alpha,
            'greyPixels': sum(counts), 'components': components,
            'largestComponent': max((b - a + 1 for a, b in components), default=0),
            'rightmost': xs[-1] if xs else None,
            'bodySha256': hashlib.sha256(body.tobytes()).hexdigest()}


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--frame', type=Path, required=True)
    parser.add_argument('--prefix', type=Path, required=True)
    args = parser.parse_args()
    print(json.dumps(observe(args.frame, args.prefix)))
