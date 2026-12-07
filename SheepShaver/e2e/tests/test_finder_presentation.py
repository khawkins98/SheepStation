from pathlib import Path
import random

from PIL import Image, ImageDraw

from sse2e.finder_presentation import (FIXTURE_DIR, assess_finder_presentation,
                                       parse_sdl2_dirty_producer,
                                       verify_finder_fixture_bundle)


def _canonical() -> Image.Image:
    return Image.open(FIXTURE_DIR / "canonical-finder.png").convert("RGB")


def test_provenance_bound_canonical_fixture_passes():
    manifest = verify_finder_fixture_bundle()
    assert manifest["source_receipt"]["git_head"] == "093598f49a5e29f94a218a09da1d5a5718be074d"
    assert manifest["independent_calibration_receipt"]["git_head"] == "19baf42998f90555a4a67ef11ef05dd3f8cfc6e2"
    result = assess_finder_presentation(FIXTURE_DIR / "canonical-finder.png")
    assert result.ok and result.canonical_cell_error == 0.0


def test_provenance_bound_rejected_fixture_fails():
    result = assess_finder_presentation(FIXTURE_DIR / "rejected-black-window.png")
    assert not result.ok and result.canonical_cell_error > 30.0


def test_wrong_dimensions_and_pixel_mode_are_retained(tmp_path: Path):
    path = tmp_path / "wrong.png"
    _canonical().resize((800, 600)).convert("RGBA").save(path)
    result = assess_finder_presentation(path)
    assert any("dimensions=800x600" in failure for failure in result.failures)
    assert any("PNG/RGB8" in failure for failure in result.failures)


def test_uniform_frame_cannot_pass_as_finder(tmp_path: Path):
    path = tmp_path / "uniform.png"
    Image.new("RGB", (640, 480), (170, 170, 170)).save(path)
    assert not assess_finder_presentation(path).ok


def test_channel_scrambled_stable_menu_cannot_pass(tmp_path: Path):
    path = tmp_path / "corrupt.png"
    image = _canonical()
    draw = ImageDraw.Draw(image)
    for x in range(480):
        draw.line((x, 0, x, 19), fill=((x * 37) % 256, (x * 83) % 256, (x * 151) % 256))
    image.save(path)
    assert not assess_finder_presentation(path).ok


def _shuffle_tiles_within_regions(image: Image.Image, tile_size: int) -> None:
    body = image.crop((0, 20, 640, 448))
    rng = random.Random(1052)
    for top, bottom in ((0, 264), (264, body.height)):
        region = body.crop((0, top, body.width, bottom))
        tiles: dict[tuple[int, int], list[Image.Image]] = {}
        placements = []
        for y in range(0, region.height, tile_size):
            for x in range(0, region.width, tile_size):
                tile = region.crop((x, y, min(x + tile_size, region.width), min(y + tile_size, region.height)))
                tiles.setdefault(tile.size, []).append(tile)
                placements.append((x, y, tile.size))
        for same_size in tiles.values():
            rng.shuffle(same_size)
        offsets = {size: 0 for size in tiles}
        for x, y, size in placements:
            image.paste(tiles[size][offsets[size]], (x, 20 + top + y))
            offsets[size] += 1


def test_within_region_tile_shuffles_cannot_pass(tmp_path: Path):
    for tile_size in (8, 16, 32, 48, 64, 96, 128):
        path = tmp_path / f"tile-{tile_size}.png"
        image = _canonical()
        _shuffle_tiles_within_regions(image, tile_size)
        image.save(path)
        assert not assess_finder_presentation(path).ok, tile_size


def test_body_row_and_pixel_permutations_cannot_pass(tmp_path: Path):
    for kind in ("rows", "pixels"):
        path = tmp_path / f"{kind}.png"
        image = _canonical()
        body = image.crop((0, 20, 640, 448))
        if kind == "rows":
            parts = [body.crop((0, y, 640, y + 1)) for y in range(body.height)]
            random.Random(1052).shuffle(parts)
            for y, row in enumerate(parts):
                image.paste(row, (0, 20 + y))
        else:
            pixels = list(body.get_flattened_data())
            random.Random(1052).shuffle(pixels)
            body.putdata(pixels)
            image.paste(body, (0, 20))
        image.save(path)
        assert not assess_finder_presentation(path).ok


def test_within_cell_mean_preserving_corruption_cannot_pass(tmp_path: Path):
    path = tmp_path / "within-cell-shuffle.png"
    image = _canonical()
    cell_index = 0
    for y in range(0, 480, 16):
        for x in range(0, 640, 16):
            if x >= 480 and y < 20:
                cell_index += 1
                continue
            box = (x, y, min(x + 16, 640), min(y + 16, 480))
            tile = image.crop(box)
            pixels = list(tile.get_flattened_data())
            random.Random(1052 + cell_index).shuffle(pixels)
            tile.putdata(pixels)
            image.paste(tile, box[:2])
            cell_index += 1
    image.save(path)
    result = assess_finder_presentation(path)
    # Exact-cell RGB means survive, but native text/icon edges do not. Keeping
    # both assertions prevents a future threshold tweak from hiding the blind spot.
    assert result.canonical_cell_error < 1.0
    assert result.canonical_edge_error > result.canonical_max_edge_error
    assert not result.ok


def test_within_cell_four_pixel_block_permutation_cannot_pass(tmp_path: Path):
    path = tmp_path / "within-cell-four-pixel-blocks.png"
    image = _canonical()
    cell_index = 0
    for y in range(0, 480, 16):
        for x in range(0, 640, 16):
            if x >= 480 and y < 20:
                cell_index += 1
                continue
            box = (x, y, min(x + 16, 640), min(y + 16, 480))
            tile = image.crop(box)
            placements = [(bx, by) for by in range(0, tile.height, 4)
                          for bx in range(0, tile.width, 4)]
            blocks = [tile.crop((bx, by, min(bx + 4, tile.width),
                                 min(by + 4, tile.height)))
                      for bx, by in placements]
            random.Random(1052 + cell_index).shuffle(blocks)
            for block, placement in zip(blocks, placements):
                tile.paste(block, placement)
            image.paste(tile, box[:2])
            cell_index += 1
    image.save(path)
    result = assess_finder_presentation(path)
    assert result.canonical_edge_error < result.canonical_max_edge_error
    assert result.canonical_detail_error > result.canonical_max_detail_error
    assert not result.ok


def test_eight_pixel_cell_rotations_cannot_pass(tmp_path: Path):
    path = tmp_path / "eight-pixel-rotations.png"
    image = _canonical()
    for y in range(0, 480, 8):
        for x in range(0, 640, 8):
            if x >= 480 and y < 20:
                continue
            box = (x, y, min(x + 8, 640), min(y + 8, 480))
            image.paste(image.crop(box).rotate(180), box[:2])
    image.save(path)
    result = assess_finder_presentation(path)
    assert result.canonical_edge_error < result.canonical_max_edge_error
    assert result.canonical_detail_error > result.canonical_max_detail_error
    assert not result.ok


def test_band_shear_cannot_pass(tmp_path: Path):
    path = tmp_path / "band-shear.png"
    source = _canonical()
    image = source.copy()
    for y in range(20, 448, 16):
        band = source.crop((0, y, 640, min(y + 16, 448)))
        offset = (((y - 20) // 16) * 73) % 640
        image.paste(band.crop((640 - offset, 0, 640, band.height)), (0, y))
        image.paste(band.crop((0, 0, 640 - offset, band.height)), (offset, y))
    image.save(path)
    assert not assess_finder_presentation(path).ok


def test_large_black_window_occlusions_cannot_pass(tmp_path: Path):
    for width, height in ((250, 160), (320, 200), (380, 230)):
        path = tmp_path / f"black-{width}x{height}.png"
        image = _canonical()
        ImageDraw.Draw(image).rectangle((0, 20, width - 1, 20 + height - 1), fill=(0, 0, 0))
        image.save(path)
        assert not assess_finder_presentation(path).ok


def test_trivial_smooth_body_cannot_pass(tmp_path: Path):
    path = tmp_path / "one-rectangle.png"
    image = _canonical()
    draw = ImageDraw.Draw(image)
    draw.rectangle((0, 20, 639, 447), fill=(40, 40, 40))
    draw.rectangle((96, 96, 543, 351), fill=(220, 220, 220))
    image.save(path)
    assert not assess_finder_presentation(path).ok


def test_low_amplitude_checker_does_not_create_false_rejection(tmp_path: Path):
    path = tmp_path / "checker.png"
    image = _canonical()
    pixels = image.load()
    for y in range(20, 448):
        for x in range(640):
            adjustment = 7 if (x + y) % 2 else -7
            pixels[x, y] = tuple(max(0, min(255, channel + adjustment)) for channel in pixels[x, y])
    image.save(path)
    result = assess_finder_presentation(path)
    assert result.ok and result.canonical_cell_error < 1.0
    assert result.canonical_detail_error < result.canonical_max_detail_error


def test_sdl2_dirty_producer_requires_positive_measured_rect():
    assert parse_sdl2_dirty_producer("[VNC] SDL2 dirty producer rects=80 first=0,0,64,64") == {
        "count": 80, "x": 0, "y": 0, "w": 64, "h": 64}
    assert parse_sdl2_dirty_producer("[VNC] SDL2 dirty producer rects=1 first=0,0,0,480") is None
    assert parse_sdl2_dirty_producer("VNC server enabled") is None
