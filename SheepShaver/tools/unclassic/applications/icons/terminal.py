"""Generate the private Terminal APPL using an original pixel glyph."""

import hashlib
import io

from PIL import Image, ImageColor

from . import macbinary


def shortcut(work, template, pin):
    data = template.read_bytes()
    if data[69:73] != b"UcSh" or hashlib.sha256(data).hexdigest() != pin:
        raise ValueError("unexpected Terminal template")
    images = artwork()
    target = work / "Terminal.bin"
    with target.open("xb") as out:
        out.write(macbinary(data, "Terminal", images))
    return target


def volume_shortcut(work, template, pin):
    data = template.read_bytes()
    if data[69:73] != b"UcVs" or hashlib.sha256(data).hexdigest() != pin:
        raise ValueError("unexpected Volume Sharing template")
    target = work / "Volume Sharing.bin"
    with target.open("xb") as out:
        out.write(macbinary(data, "Volume Sharing", artwork(volume=True)))
    return target


def artwork(store=False, volume=False):
    glyph = (
        "................",
        ".##############.",
        "#wwwwwwwwwwwwww#",
        "#w#gggggggggggw#",
        "################",
        "#bbbbbbbbbbbbbb#",
        "#bb+bbbbbbbbbbb#",
        "#bbb+bbbbbbbbbb#",
        "#bbbb+bbbbbbbbb#",
        "#bbb+bbbbbbbbbb#",
        "#bb+bbb++++bbbb#",
        "#bbbbbbbbbbbbbb#",
        "#bbbbbbbbbbbbbb#",
        "################",
        ".gggggggggggggg.",
        "................",
    )
    if store:
        glyph = (
            "................",
            "..############..",
            ".#ww++ww++ww++#.",
            ".#ww++ww++ww++#.",
            "#ww++wwww++ww++#",
            "#ww++wwww++ww++#",
            ".##############.",
            ".#wwwwwwwwwwww#.",
            ".#w#####w####w#.",
            ".#w#+++#w#bb#w#.",
            ".#w#+++#w#bb#w#.",
            ".#w#####w#bg#w#.",
            ".#wwwwwww#bb#w#.",
            ".#########bb###.",
            "................",
            "................",
        )
    if volume:
        glyph = (
            "................",
            "...##########...",
            "..#wwwwwwwwww#..",
            ".#wwwwwwwwwwww#.",
            "#gggggggggggggg#",
            "#www########g+w#",
            "################",
            ".......bb.......",
            "..bbbbbbbbbbbb..",
            "..b..........b..",
            "#######..#######",
            "#wwwww#..#wwwww#",
            "#wwwww#..#wwwww#",
            "#######..#######",
            "..###......###..",
            "................",
        )
    palette = dict(
        zip(
            ".#wgb+",
            (
                "#00000000",
                "#000000",
                "#ffffff",
                "#999999",
                "#003366" if store else "#003333",
                "#3399ff" if store else "#66ff99",
            ),
        )
    )
    icon = Image.new("RGBA", (16, 16))
    icon.putdata(
        [ImageColor.getcolor(palette[c], "RGBA") for row in glyph for c in row]
    )
    images = {}
    for size in (16, 32):
        stream = io.BytesIO()
        icon.resize((size, size), Image.Resampling.NEAREST).save(stream, "PNG")
        images[size] = stream.getvalue()
    return images
