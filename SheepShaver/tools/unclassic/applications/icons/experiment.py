"""Small original Finder glyphs for standalone, host-selected trials."""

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
