"""The Quake III result must come from the current replay."""

from run_quake3_demo import primitive_rejections, timing_result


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
