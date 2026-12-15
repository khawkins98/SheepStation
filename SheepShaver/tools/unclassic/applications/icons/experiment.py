"""Small original Finder glyphs for standalone, host-selected trials."""

import hashlib
import io


def artwork(package):
    from PIL import Image, ImageColor

    if package == "gnome-2048":
        glyph = (
            ".##############.",
            "#gggggggggggggg#",
            "#gooooogwwwwwwg#",
            "#gowwwogwwwwwwg#",
            "#gooowogwwwwwwg#",
            "#gowooogwwwwwwg#",
            "#gowwwogwwwwwwg#",
            "#gggggggggggggg#",
            "#gwwwwwgbbbbbbg#",
            "#gwwwwwgbwbwbbg#",
            "#gwwwwwgbwbwbbg#",
            "#gwwwwwgbwwwwbg#",
            "#gwwwwwgbbbwbbg#",
            "#gwwwwwgbbbbbbg#",
            "#gggggggggggggg#",
            ".##############.",
        )
    elif package == "kcalc":
        glyph = (
            "..############..",
            ".#gggggggggggg#.",
            ".#g##########g#.",
            ".#g#wwwwwwbw#g#.",
            ".#g#wwwwwwbw#g#.",
            ".#g##########g#.",
            ".#gggggggggggg#.",
            ".#gwwgwwgwwgbb#.",
            ".#gwwgwwgwwgbb#.",
            ".#gggggggggggg#.",
            ".#gwwgwwgwwgoo#.",
            ".#gwwgwwgwwgoo#.",
            ".#gggggggggggg#.",
            ".#gwwwwwgwwgoo#.",
            ".#gggggggggggg#.",
            "..############..",
        )
    elif package == "libreoffice-writer":
        glyph = (
            "..#########.....",
            "..#wwwwwww##....",
            "..#wwwwwww#g#...",
            "..#wwwwwww####..",
            "..#wwwwwwwwww#..",
            "..#wbbbbbbbbw#..",
            "..#wwwwwwwwww#..",
            "..#w######www#..",
            "..#wwwwwwwwww#..",
            "..#w########w#..",
            "..#wwwwwwwwww#..",
            "..#w#####wwww#..",
            "..#wwwwwwwwww#..",
            "..#bbbbbbbbbb#..",
            "..############..",
            "................",
        )
    else:
        raise ValueError("unknown trial icon")
    palette = dict(zip(".#wgbo", (
        "#00000000", "#000000", "#ffffff", "#999999", "#006699", "#cc6600"
    )))
    image = Image.new("RGBA", (16, 16))
    image.putdata([ImageColor.getcolor(palette[x], "RGBA") for row in glyph for x in row])
    result = {}
    for size in (16, 32):
        stream = io.BytesIO()
        image.resize((size, size), Image.Resampling.NEAREST).save(stream, "PNG")
        result[size] = stream.getvalue()
    return result


def fallback_artwork(package: str) -> dict[int, bytes]:
    """Generate deterministic 16x16 and 32x32 Platinum fallback icons."""
    if package in ("gnome-2048", "kcalc", "libreoffice-writer"):
        return artwork(package)
    from PIL import Image, ImageColor

    accents = ("#006699", "#336633", "#993366", "#cc6600", "#333399", "#666600")
    accent = accents[hashlib.sha256(package.encode("ascii")).digest()[0] % len(accents)]
    glyph = (
        ".##############.",
        "#gggggggggggggg#",
        "#gaaaaaaaaaaaag#",
        "#gawwwwwwwwwwag#",
        "#gaaaaaaaaaaaag#",
        "#gwwwwwwwwwwwwg#",
        "#gww########wwg#",
        "#gww#wwwwww#wwg#",
        "#gww#w####w#wwg#",
        "#gww#w#aa#w#wwg#",
        "#gww#w####w#wwg#",
        "#gww#wwwwww#wwg#",
        "#gww########wwg#",
        "#gwwwwwwwwwwwwg#",
        "#gggggggggggggg#",
        ".##############.",
    )
    palette = {
        ".": "#00000000",
        "#": "#000000",
        "w": "#ffffff",
        "g": "#999999",
        "a": accent,
    }
    image = Image.new("RGBA", (16, 16))
    image.putdata([ImageColor.getcolor(palette[x], "RGBA") for row in glyph for x in row])
    result = {}
    for size in (16, 32):
        stream = io.BytesIO()
        image.resize((size, size), Image.Resampling.NEAREST).save(stream, "PNG")
        result[size] = stream.getvalue()
    return result
