import pytest
from PIL import Image
from check_console_control_restoration import assess


def fixture(tmp_path):
    baseline = Image.new("RGBA", (100, 80))
    baseline.putdata([(40+x, 50+y, 60+(x+y)//2, 255) for y in range(80) for x in range(100)])
    held = baseline.copy()
    # A visible selection border, not a single hash-changing pixel.
    for x in range(10, 90):
        for y in (10, 69):
            held.putpixel((x, y), (255, 255, 255, 255))
    sample = baseline.copy()
    paths = [tmp_path / (name + ".png") for name in ("baseline", "held", "sample")]
    for image, path in zip((baseline, held, sample), paths):
        image.save(path)
    meta = {"left": 150, "top": 379, "width": 100, "height": 80}
    return paths, [meta.copy() for _ in paths]


def run(paths, metadata):
    return assess(*paths, *metadata)


def test_bounded_noise_restores_but_actual_held_control_does_not(tmp_path):
    paths, metadata = fixture(tmp_path)
    with Image.open(paths[2]) as image:
        # Small transport differences everywhere, plus a bounded isolated outlier.
        image.putdata([(r+1, g, b, a) for r,g,b,a in [image.getpixel((x,y)) for y in range(image.height) for x in range(image.width)]])
        image.putpixel((20, 20), (92, 70, 80, 255))  # Red delta32, only1/8000 >8.
        image.save(paths[2])
    result = run(paths, metadata)
    assert result["status"] == "PASS" and result["controlQualified"]
    assert result["sample"]["maxChannelDelta"] == 32
    negative = assess(paths[0], paths[1], paths[1], *metadata)
    assert negative["status"] == "FAIL" and negative["controlQualified"]
    assert not negative["restored"] and negative["held"]["over32Fraction"] > 0.01


@pytest.mark.parametrize("fault", ["max33", "wide-low-contrast", "held-no-change", "held-sparse", "held-one-percent",
                                   "origin", "metadata-size", "png-size", "transparent-baseline",
                                   "transparent-held", "transparent-sample", "flat-baseline",
                                   "flat-held", "flat-sample", "missing-origin", "noninteger-origin"])
def test_refuses_corrupt_or_unqualified_comparisons(tmp_path, fault):
    paths, metadata = fixture(tmp_path)
    if fault in ("max33", "wide-low-contrast", "held-no-change", "held-sparse", "held-one-percent"):
        with Image.open(paths[0]) as image:
            image = image.copy()
        target = 2
        if fault == "max33":
            image.putpixel((20, 20), (93, 70, 80, 255))
        elif fault == "wide-low-contrast":
            image.putdata([(r+16,g,b,a) for r,g,b,a in [image.getpixel((x,y)) for y in range(image.height) for x in range(image.width)]])
        else:
            target = 1
            if fault == "held-sparse":
                image.putpixel((20,20), (255,255,255,255))
            elif fault == "held-one-percent":
                for x in range(10,90):
                    image.putpixel((x,20), (255,255,255,255))
        image.save(paths[target])
        assert run(paths, metadata)["status"] == "FAIL"
    else:
        if fault == "origin":
            metadata[2]["left"] += 1
        elif fault == "metadata-size":
            metadata[2]["width"] -= 1
        elif fault == "missing-origin":
            for item in metadata:
                del item["left"]
        elif fault == "noninteger-origin":
            for item in metadata:
                item["left"] = "150"
        elif fault == "png-size":
            Image.new("RGB", (99,80)).save(paths[2])
        elif fault.startswith("transparent"):
            target = {"baseline":0,"held":1,"sample":2}[fault.split("-")[1]]
            with Image.open(paths[target]) as image:
                image.putpixel((0,0), (0,0,0,254))
                image.save(paths[target])
        else:
            target = {"baseline":0,"held":1,"sample":2}[fault.split("-")[1]]
            Image.new("RGBA", (100,80), (100,100,100,255)).save(paths[target])
        with pytest.raises(ValueError):
            run(paths, metadata)


@pytest.mark.parametrize("changed,passes", [(40, True), (41, False)])
def test_within8_fraction_boundary_is_not_a_global_max_only_rule(tmp_path, changed, passes):
    paths, metadata = fixture(tmp_path)
    with Image.open(paths[2]) as image:
        for x in range(changed):
            r,g,b,a = image.getpixel((x,20))
            image.putpixel((x,20), (r+9,g,b,a))
        image.save(paths[2])
    result = run(paths, metadata)
    assert result["controlQualified"]
    assert result["sample"]["maxChannelDelta"] == 9
    assert (result["status"] == "PASS") is passes
