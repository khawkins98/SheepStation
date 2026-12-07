import pytest
from PIL import Image
from check_console_presented_frame import compare


def fixture(tmp_path):
    image = Image.new("RGB", (80, 60))
    image.putdata([(x * 3 % 256, y * 4 % 256, (x + y) * 2 % 256)
                   for y in range(60) for x in range(80)])
    raw = tmp_path / "raw.png"
    image.save(raw)
    screen = Image.new("RGB", (100, 100), "white")
    screen.paste(image, (10, 5))
    shot = tmp_path / "shot.png"
    screen.save(shot)
    geometry = {"viewportWidth": 100, "canvas": {"x": 10, "y": 5, "width": 80, "height": 60}}
    return raw, shot, geometry


def test_visible_frame_and_retina_capture(tmp_path):
    raw, shot, geometry = fixture(tmp_path)
    assert compare(shot, raw, geometry)["match"] == 1
    with Image.open(shot) as image:
        image.resize((200, 200), Image.Resampling.NEAREST).save(shot)
    assert compare(shot, raw, geometry)["match"] == 1


@pytest.mark.parametrize("fault", ["blank-compositor", "clipped-edge", "outside", "scaled", "transparent", "unpainted-source"])
def test_raw_pixels_alone_cannot_certify_visible_presentation(tmp_path, fault):
    raw, shot, geometry = fixture(tmp_path)
    if fault == "blank-compositor":
        Image.new("RGB", (100, 100), "gray").save(shot)
    elif fault == "clipped-edge":
        with Image.open(shot) as image:
            image.paste("gray", (10, 5, 13, 65))
            image.save(shot)
    elif fault == "outside":
        geometry["canvas"]["x"] = 30
    elif fault == "scaled":
        geometry["canvas"]["width"] = 60
    elif fault == "unpainted-source":
        Image.new("RGB", (80, 60), "gray").save(raw)
    else:
        with Image.open(raw) as image:
            image = image.convert("RGBA")
            image.putalpha(0)
            image.save(raw)
    with pytest.raises(ValueError):
        compare(shot, raw, geometry)
