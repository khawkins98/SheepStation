from sse2e import layout_fidelity

NONCE = "314159"
EXPECTED = layout_fidelity.expected_names(NONCE)


def test_complete_guest_readback_passes():
    verdict = layout_fidelity.classify_names(set(EXPECTED.values()), EXPECTED)
    assert verdict.ok
    assert "Swiss-German" in verdict.reason


def test_host_keysym_winning_over_position_fails_with_specific_reason():
    verdict = layout_fidelity.classify_names(
        {f"{NONCE}1z", EXPECTED["legacy_fallback"], EXPECTED["dead_key"],
         EXPECTED["swiss_position"]},
        EXPECTED,
    )
    assert not verdict.ok
    assert "followed its German-style keysym" in verdict.reason


def test_unchanged_guest_layout_cannot_pass_as_swiss_german():
    verdict = layout_fidelity.classify_names(
        {EXPECTED["us_position"], EXPECTED["legacy_fallback"], EXPECTED["dead_key"],
         f"{NONCE}4y"},
        EXPECTED,
    )
    assert not verdict.ok
    assert "guest layout did not change" in verdict.reason


def test_missing_dead_key_and_legacy_controls_are_named():
    verdict = layout_fidelity.classify_names(
        {EXPECTED["us_position"], EXPECTED["swiss_position"]}, EXPECTED)
    assert not verdict.ok
    assert "dead-key sequence" in verdict.reason
    assert "legacy keysym control" in verdict.reason


def test_nonce_must_be_six_ascii_digits():
    for invalid in ("12345", "1234567", "abcdef", "１２３４５６"):
        try:
            layout_fidelity.expected_names(invalid)
        except ValueError:
            pass
        else:
            raise AssertionError(f"accepted invalid nonce {invalid!r}")


def test_fixture_qualification_is_exact_and_fail_closed():
    good = layout_fidelity.FixtureEvidence(
        "bare-hfs", layout_fidelity.FIXTURE_SIZE, "emu  mac", "8.6", (0, 19))
    assert good.qualified
    assert not layout_fidelity.FixtureEvidence(
        "bare-hfs", good.size, good.volume_name, "8.6.1", good.kchr_ids).qualified
    assert not layout_fidelity.FixtureEvidence(
        "bare-hfs", good.size, good.volume_name, good.system_version, (0,)).qualified


def test_missing_finderdisk_returns_unmeasured_exit_4(monkeypatch, capsys):
    from types import SimpleNamespace
    import run_guest_layout_fidelity

    monkeypatch.setattr(
        run_guest_layout_fidelity.config,
        "resolve_assets",
        lambda: SimpleNamespace(rom="/nonexistent/rom.rom", finderdisk=""),
    )
    rc = run_guest_layout_fidelity.main()
    out = capsys.readouterr().out
    assert rc == 4
    assert out.startswith("UNMEASURED:")
    assert "NS_E2E_FINDER_DISK" in out


def test_unqualified_finderdisk_returns_unmeasured_exit_4(monkeypatch, tmp_path, capsys):
    from types import SimpleNamespace
    import run_guest_layout_fidelity

    bogus_disk = tmp_path / "other.dsk"
    bogus_disk.write_bytes(b"not-86-fixture")
    monkeypatch.setattr(
        run_guest_layout_fidelity.config,
        "resolve_assets",
        lambda: SimpleNamespace(rom="/nonexistent/rom.rom", finderdisk=str(bogus_disk)),
    )
    monkeypatch.setattr(
        run_guest_layout_fidelity.layout_fidelity,
        "inspect_fixture",
        lambda _p: layout_fidelity.FixtureEvidence(
            "bare-hfs", 1024, "other", "9.2.2", (0,),
        ),
    )
    rc = run_guest_layout_fidelity.main()
    out = capsys.readouterr().out
    assert rc == 4
    assert out.startswith("UNMEASURED:")
