"""The Quake III result must come from the current replay."""

from PIL import Image, ImageDraw

from run_quake3_demo import (
    console_echoed_token, host_console_open, host_swaps, primitive_rejections, replay_swap_timing,
    scene_content_tiles, timing_result,
)


def test_quake3_result_accepts_real_console_punctuation():
    text = "qbench234567\n2115 frames, 24.7 seconds: 85.6 fps\n"
    assert timing_result(text, "qbench234567") == {"frames": 2115, "seconds": 24.7, "fps": 85.6}


def test_quake3_result_ignores_stale_score_and_inconsistent_ocr():
    old_result = "qbench234567\n2115 frames, 24.7 seconds: 85.6 fps\n"
    assert timing_result(old_result + "qbench765432", "qbench765432") is None
    assert timing_result("qbench765432\n2115 frames 24.7 seconds 95.6 fps", "qbench765432") is None


def test_quake3_rejected_draws_are_counted_by_reason():
    log = ("[ATI-PRIM-REJECT] reason=texture-state count=64 fmt=00000087\n"
           "[ATI-PRIM-REJECT] reason=context count=4 fmt=00000087\n"
           "[ATI-PRIM-REJECT] reason=texture-state count=128 fmt=00000087\n")
    assert primitive_rejections(log) == {"texture-state": 128, "context": 4}


def test_quake3_result_accepts_punctuation_from_hosted_console_crop():
    assert timing_result("1346 frames. 94,2 seconds. 14.3 fps", None) == {
        "frames": 1346, "seconds": 94.2, "fps": 14.3,
    }


def test_host_swap_counter_ignores_offscreen_and_rejected_draws():
    log = (
        "[OPENGL-SPIKE] synchronous-window-swap=1 640x480 backend=metal count=64\n"
        "[OPENGL-SPIKE] synchronous-window-swap=0 640x480 backend=metal count=128\n"
        "[OPENGL-SPIKE] synchronous-offscreen-swap=1 128x128 backend=metal count=160\n"
        "[OPENGL-SPIKE] synchronous-window-swap=1 640x480 backend=metal count=96\n"
    )
    assert host_swaps(log) == 96


def test_host_console_requires_the_same_token_on_both_lines():
    ink = Image.new("L", (340, 80))
    token = Image.new("L", (80, 16))
    draw = ImageDraw.Draw(token)
    for x in range(0, 80, 8):
        draw.rectangle((x, 2, x + 3, 10), fill=255)
    assert not console_echoed_token(ink)
    ink.paste(token, (64, 32))
    assert not console_echoed_token(ink)
    ink.paste(token, (8, 48))
    assert console_echoed_token(ink)
    ink.putpixel((8, 48), 255)
    assert not console_echoed_token(ink)

def test_scene_content_excludes_a_black_view_with_a_solid_hud(tmp_path):
    image = Image.new("L", (576, 406))
    draw = ImageDraw.Draw(image)
    draw.rectangle((30, 365, 530, 380), fill=255)
    path = tmp_path / "scene.png"
    image.save(path)
    assert scene_content_tiles(path) == 0

    # Varying brightness spread across the view counts as content.
    for x in range(576):
        draw.line((x, 0, x, 350), fill=32 + x % 96)
    image.save(path)
    assert scene_content_tiles(path) == 12


def test_host_console_requires_the_red_backing_across_the_crop(tmp_path):
    path = tmp_path / "console.png"
    pixels = Image.new("RGB", (340, 80), (41, 33, 73))
    pixels.save(path)
    assert not host_console_open(path)
    draw = ImageDraw.Draw(pixels)
    draw.rectangle((0, 0, 339, 65), fill=(20, 7, 7))
    pixels.save(path)
    assert host_console_open(path)


def test_replay_swap_timing_uses_cumulative_deltas_inside_one_replay():
    log = (
        "[OPENGL-SPIKE] window-timing count=960 swap-us=9000 readback-us=8000\n"
        "[OPENGL-SPIKE] window-timing count=1152 swap-us=11000 readback-us=10000\n"
        "[OPENGL-SPIKE] window-timing count=1504 swap-us=15500 readback-us=13900\n"
        "[OPENGL-SPIKE] window-timing count=2304 swap-us=18000 readback-us=17000\n"
    )
    assert replay_swap_timing(log, before=1000) == {"swaps": 352, "swap_us": 4500, "readback_us": 3900}
    assert replay_swap_timing(log, before=3000) is None
