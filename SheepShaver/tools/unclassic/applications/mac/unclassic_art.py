"""Original UnClassic Finder resources. Disc face and palette adapted from
SheepStation-Apps tools/volume_icon.py so standalone builds need no artwork checkout.
"""
import binascii
import struct
import sys


def pack(values, bits):
    n = 8 // bits
    return bytes(sum(x << ((n-i-1)*bits) for i, x in enumerate(values[j:j+n]))
                 for j in range(0, len(values), n))


# System 8-bit index, 4-bit fallback, monochrome ink. Reflected light
# uses the Finder's extra neutral shades between the RGB cube steps.
COLORS = {
    ".": (0, 0, 0),
    "w": (0, 0, 0),
    "k": (255, 15, 1),
    "b": (164, 6, 1),
    "B": (121, 7, 1),
    "s": (79, 7, 0),
    "g": (123, 8, 1),
    "l": (80, 8, 0),
    "p": (7, 11, 0),
    "y": (9, 1, 0),
    "h": (1, 0, 0),
    "o": (51, 2, 1),
    "r": (57, 3, 1),
}
COLORS.update(
    {
        str(i): (245 + i, c, int(i >= 5))
        for i, c in enumerate((0, 12, 12, 13, 13, 13, 14, 14, 15, 15))
    }
)


# Penguin on a pearl disc or blue software carton. Separate drawing for list view.
PENGUIN = (
    """
.....kkkkkk.....
....k668889k....
...k68889999k...
...k8ww99ww9k...
...k9wk99wk9k...
...k9wyyyyw9k...
...k8wwooww9k...
..k79wwwwww99k..
.k78wwwwwww199k.
.k89wwwwww1199k.
k89k1wwww111k99k
k9kk11ww1112kk9k
.k.kk221122k..k.
..kyykkkkkkyyk..
.kyyook..kooyyk.
..kkkk....kkkk..""",
    """
..kkkk..
.k8899k.
.kwwwwk.
.k9yy9k.
k9wwww9k
k91ww19k
.kykkyk.
.kk..kk.""",
)


def carton(n):
    small = n == 16
    grid = [["."] * n for _ in range(n)]
    left, top, depth, width = (0, 1, 3, 11) if small else (1, 2, 6, 22)
    for y in range(top, n-2):
        shift = max(0, depth - (y-top))
        end = left + width + min(depth, n-3-y)
        for x in range(left + shift, end + 1):
            u, v = x-left, y-top
            if y == top or y == n-3 or u == shift or x == end or u == width + shift:
                c = "k"
            elif v < depth:
                c = "w" if v == 1 else ("2" if u-v == width//2 else "1")
            elif u > width:
                c = "b" if u == width+1 else "B"
            elif v == depth:
                c = "k"
            elif u == 1 or v == depth+1:
                c = "w"
            elif v < depth + (4 if small else 7):
                c = "B" if u < width-1 else "b"
            elif v == depth + (4 if small else 7):
                c = "b"
            elif u == width-1 or y == n-4:
                c = "4"
            else:
                c = "1" if u+v > width else "0"
            grid[y][x] = c
    for i in range(3, width - (3 if small else 2)):
        grid[top+depth+(2 if small else 4)][i+left] = "w"
    if not small:
        for i in range(4, 12):
            grid[18][i] = "6"
            grid[20][i] = "4"
            grid[25][i] = "B" if i % 2 else "b"
    return grid


def disc(n):
    # A thin dark rim, concentric clear hub and opposing diffraction fans.
    small = n == 16
    radius = 7 if small else 14
    grid = [["."] * n for _ in range(n)]
    for j in range(n):
        for i in range(n):
            x, y = i - radius, j - radius
            d = x * x + y * y
            if d > radius * (radius + 1):
                continue
            light = 2 * x + 3 * y < 0
            c = "012233445"[max(0, min(8, 4 + (2 * x + 3 * y) * 4 // (5 * radius)))]
            if abs(x + y) < radius // 2:
                c = "w" if abs(x + y) <= radius // 6 else ("s" if x + y < 0 else "h")
            if abs(x - y) < radius // 2:
                c = "w" if abs(x - y) <= radius // 6 else ("p" if x - y < 0 else "s")
            if abs(x) < radius // 5 or abs(y) < radius // 5:
                c = "1" if light else "3"
            if not small and 145 <= d <= 164:
                c = "1" if light else "4"
            if d > (radius - 1) ** 2:
                c = "w" if light else "5"
            if d > radius * (radius - 1):
                c = "6" if light else "8"
            if d <= (7 if small else 29):
                c = "4" if light else "w"
            if d <= (5 if small else 21):
                c = "1" if light else "3"
            if d <= (2 if small else 10):
                c = "7" if light else "w"
            if d <= (0 if small else 4):
                c = "."
            grid[j][i] = c
    return grid


def face(kind, n):
    grid = carton(n) if kind == "store" else disc(n)
    badge = PENGUIN[n == 16].split()
    left = n - max(map(len, badge))
    for j, line in enumerate(badge, n - len(badge)):
        for i, c in enumerate(line, left):
            if c != ".":
                grid[j][i] = c
    return "".join(map("".join, grid))


def family(kind):
    for n, tags in (
        (32, (b"ICN#", b"icl4", b"icl8")),
        (16, (b"ics#", b"ics4", b"ics8")),
    ):
        keys = face(kind, n)
        high, low, ink = map(list, zip(*(COLORS[c] for c in keys)))
        yield tags[0], pack(ink + [int(c != ".") for c in keys], 1)
        yield tags[1], pack(low, 4)
        yield tags[2], bytes(high)


def binary(kind):
    # Classic resource map with one unnamed resource per type.
    data = bytearray()
    types = bytearray(struct.pack(">H", 5))
    refs = bytearray()
    for tag, blob in family(kind):
        types.extend(struct.pack(">4sHH", tag, 0, 50 + len(refs)))
        refs.extend(struct.pack(">hhII", -16455, -1, len(data), 0))
        data.extend(struct.pack(">I", len(blob)) + blob)
    header = struct.pack(
        ">IIII", 256, 256 + len(data), len(data), 28 + len(types) + len(refs)
    )
    fork = (
        header.ljust(256, b"\0")
        + data
        + header
        + bytes(8)
        + struct.pack(">HH", 28, 150)
        + types
        + refs
    )
    mb = bytearray(128)
    mb[1:7] = b"\x05Icon\r"
    mb[65:74] = b"iconMACS\x40"
    struct.pack_into(">I", mb, 87, len(fork))
    mb[122:124] = bytes([129, 129])
    struct.pack_into(">H", mb, 124, binascii.crc_hqx(mb[:124], 0))
    return bytes(mb) + fork + bytes(-len(fork) % 128)


if __name__ == "__main__":
    with open(sys.argv[1], "w", encoding="ascii") as out:
        for rid in (128, -16455):
            for tag, blob in family("store"):
                print("data '%s' (%d, purgeable) {" % (tag.decode(), rid), file=out)
                for i in range(0, len(blob), 32):
                    print('    $"%s"' % blob[i:i+32].hex(), file=out)
                print("};", file=out)
