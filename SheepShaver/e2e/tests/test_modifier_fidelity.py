from sse2e.modifier_fidelity import (
    ARMS,
    FAMILIES,
    NEGATIVE,
    ProducerEvidence,
    VERDICT_FAIL,
    VERDICT_INCONCLUSIVE,
    VERDICT_PASS,
    classify_consumer,
    producer_codes,
)


TRACE = """
[input] VNC key down sdl=0x400000e1 mac=0x38 mods=0x1
[input] VNC key down sdl=0x61 mac=0x00 mods=0x1
[input] VNC key up sdl=0x400000e1 mac=0x38 mods=0x0
[input] VNC key down sdl=0x400000e5 mac=0x7b mods=0x2
[input] VNC key down sdl=0x61 mac=0x00 mods=0x2
[input] VNC key up sdl=0x400000e5 mac=0x7b mods=0x0
[input] VNC key down sdl=0x400000e6 mac=0x7c mods=0x4
[input] VNC key up sdl=0x400000e6 mac=0x7c mods=0x0
"""

# Every arm behaving, plus the volume's own contents.
WORKING = {"ABC", "DEF", "©", "®", "hij", "System Folder", "Desktop Folder"}


def _verdicts(v):
    return {f.family: f.verdict for f in v.families}


# --- producer -------------------------------------------------------------------

def test_producer_codes_reads_the_exact_delivered_keycode():
    assert producer_codes(TRACE, sdl_keycode=0x400000E1) == [0x38, 0x38]
    assert producer_codes(TRACE, sdl_keycode=0x400000E5) == [0x7B, 0x7B]
    assert producer_codes(TRACE, sdl_keycode=0x400000E6) == [0x7C, 0x7C]


def test_producer_codes_ignores_an_unrelated_key():
    assert producer_codes(TRACE, sdl_keycode=0x400000E4) == []


def test_producer_evidence_reports_left_and_right_as_distinct():
    ev = ProducerEvidence()
    ev.add("lshift", 0x38)
    ev.add("rshift", 0x7B)
    assert ev.distinct("lshift", "rshift")


def test_producer_evidence_catches_the_folded_regression():
    folded = ProducerEvidence()
    folded.add("lshift", 0x38)
    folded.add("rshift", 0x38)
    assert not folded.distinct("lshift", "rshift")


def test_producer_evidence_needs_both_sides_observed():
    partial = ProducerEvidence()
    partial.add("lshift", 0x38)
    assert not partial.distinct("lshift", "rshift")
    assert not ProducerEvidence().distinct("lshift", "rshift")


# --- arm hygiene ----------------------------------------------------------------

def test_every_arm_types_distinct_letters_so_a_readback_cannot_confuse_them():
    typed = [arm.typed for arm in ARMS]
    assert len(set(typed)) == len(typed)
    for a in ARMS:
        for b in ARMS:
            if a is not b:
                assert not set(a.typed) & set(b.typed), f"{a.name} overlaps {b.name}"


def test_every_arm_expects_a_distinct_folder_name():
    expected = [arm.expected for arm in ARMS]
    assert len({name.lower() for name in expected}) == len(expected)


def test_each_family_measures_a_right_key_against_its_own_left_control():
    # Sharing one control across families would let a working Shift vouch for an
    # Option that never arrived.
    assert len({family.control.name for family in FAMILIES}) == len(FAMILIES)
    for family in FAMILIES:
        assert family.measured.modifier.startswith("r")
        assert family.control.modifier.startswith("l")


def test_the_negative_arm_holds_no_modifier():
    assert NEGATIVE.modifier == ""
    assert NEGATIVE.typed == NEGATIVE.expected


# --- consumer verdicts ----------------------------------------------------------

def test_all_families_working_passes():
    v = classify_consumer(WORKING)
    assert v.verdict == VERDICT_PASS and v.ok
    assert _verdicts(v) == {"shift": VERDICT_PASS, "option": VERDICT_PASS}
    assert v.observed == {"rshift": "ABC", "lshift": "DEF",
                          "ralt": "©", "lalt": "®", "plain": "hij"}


def test_a_right_key_the_guest_does_not_recognise_fails_its_family_only():
    # NOT the pre-fix shape. Folding right Shift onto the left-hand code still
    # produced uppercase, so this consumer check would have passed on the old code --
    # the PRODUCER half is what fails there. What this catches is the regression the
    # fix could introduce: emitting a distinct code the guest does not honour.
    # Reproduced live by pointing right Shift at an unused code (0x66).
    v = classify_consumer({"abc", "DEF", "©", "®", "hij"})
    assert v.verdict == VERDICT_FAIL
    assert _verdicts(v) == {"shift": VERDICT_FAIL, "option": VERDICT_PASS}
    assert "ignored the right-hand code as a modifier" in v.reason


def test_right_option_is_judged_independently_of_right_shift():
    v = classify_consumer({"ABC", "DEF", "g", "®", "hij"})
    assert v.verdict == VERDICT_FAIL
    assert _verdicts(v) == {"shift": VERDICT_PASS, "option": VERDICT_FAIL}
    assert "but not option" in v.reason


def test_a_right_key_doing_something_else_fails():
    v = classify_consumer({"aBc", "DEF", "©", "®", "hij"})
    assert _verdicts(v)["shift"] == VERDICT_FAIL
    assert "neither" in v.reason


def test_a_broken_control_makes_only_its_own_family_inconclusive():
    v = classify_consumer({"ABC", "def", "©", "®", "hij"})
    assert v.verdict == VERDICT_INCONCLUSIVE
    assert _verdicts(v) == {"shift": VERDICT_INCONCLUSIVE, "option": VERDICT_PASS}
    assert "positive control failed" in v.reason


def test_a_proven_failure_outranks_an_uncertifiable_family():
    # Shift's control is broken (inconclusive), Option is definitely wrong. The
    # overall verdict must be FAIL: an uncertifiable family does not erase a proven
    # defect elsewhere.
    v = classify_consumer({"ABC", "def", "g", "®", "hij"})
    assert _verdicts(v) == {"shift": VERDICT_INCONCLUSIVE, "option": VERDICT_FAIL}
    assert v.verdict == VERDICT_FAIL


def test_nothing_reached_the_guest_is_inconclusive_not_a_pass_or_fail():
    # The failure the pixel version shipped. Note every measured arm is absent, which
    # a naive check would report as a clean FAIL.
    v = classify_consumer({"System Folder"})
    assert v.verdict == VERDICT_INCONCLUSIVE
    assert not v.ok
    assert "negative control failed" in v.reason


def test_transformed_plain_letters_are_inconclusive():
    # If unmodified typing did not come back verbatim, nothing else can be attributed
    # to a modifier -- checked before any family, so it short-circuits.
    v = classify_consumer({"ABC", "DEF", "©", "®", "HIJ"})
    assert v.verdict == VERDICT_INCONCLUSIVE
    assert "negative control failed" in v.reason
    assert v.families == []


def test_verdict_reports_what_each_arm_actually_produced():
    v = classify_consumer({"abc", "DEF", "©", "®", "hij"})
    assert v.observed["rshift"] == "abc"
    assert v.observed["ralt"] == "©"


def test_unrelated_volume_contents_do_not_disturb_the_verdict():
    noisy = WORKING | {"Applications", "TheVolumeSettingsFolder", "Trash"}
    assert classify_consumer(noisy).verdict == VERDICT_PASS


def test_missing_finderdisk_returns_unmeasured_exit_4(monkeypatch, capsys):
    from types import SimpleNamespace
    import run_modifier_fidelity

    monkeypatch.setattr(
        run_modifier_fidelity.config,
        "resolve_assets",
        lambda: SimpleNamespace(rom="/nonexistent/rom.rom", finderdisk=""),
    )
    monkeypatch.setattr(
        run_modifier_fidelity,
        "Runner",
        lambda **_kw: (_ for _ in ()).throw(AssertionError("must not boot without finderdisk")),
    )
    rc = run_modifier_fidelity.main()
    out = capsys.readouterr().out
    assert rc == 4
    assert out.startswith("UNMEASURED:")
    assert "NS_E2E_FINDER_DISK" in out
