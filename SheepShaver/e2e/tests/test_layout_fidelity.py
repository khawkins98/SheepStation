from sse2e import layout_fidelity

NONCE = "314159"
EXPECTED = layout_fidelity.expected_names(NONCE)


def test_complete_guest_readback_passes():
    verdict = layout_fidelity.classify_names(set(EXPECTED.values()), EXPECTED)
    assert verdict.ok
    assert "produced 'y' then 'z'" in verdict.reason
    assert "Swiss" not in verdict.reason


def test_wrong_initial_character_fails_with_specific_reason():
    verdict = layout_fidelity.classify_names(
        {f"{NONCE}1z", EXPECTED["x_control"], EXPECTED["dead_key"],
         EXPECTED["final_position"]},
        EXPECTED,
    )
    assert not verdict.ok
    assert "before the keyboard menu action" in verdict.reason


def test_unchanged_y_cannot_pass():
    verdict = layout_fidelity.classify_names(
        {EXPECTED["initial_position"], EXPECTED["x_control"], EXPECTED["dead_key"],
         f"{NONCE}4y"},
        EXPECTED,
    )
    assert not verdict.ok
    assert "KeyY stayed 'y'" in verdict.reason


def test_missing_dead_key_and_x_controls_are_named():
    verdict = layout_fidelity.classify_names(
        {EXPECTED["initial_position"], EXPECTED["final_position"]}, EXPECTED)
    assert not verdict.ok
    assert "dead-key sequence" in verdict.reason
    assert "ADB KeyX control" in verdict.reason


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
    clone = tmp_path / "clone.dsk"
    clone.touch()
    monkeypatch.setenv("NS_E2E_CONSOLE_TRANSPORT", "shm")
    monkeypatch.setattr(run_guest_layout_fidelity.disk, "copy_pristine", lambda *a: clone)
    monkeypatch.setattr(run_guest_layout_fidelity.runner, "preflight", lambda *_: None)
    monkeypatch.setattr(run_guest_layout_fidelity.tempfile, "mkdtemp", lambda **kw: str(tmp_path))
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


def test_native_layout_uses_fixed_adb_codes_and_balanced_option(monkeypatch):
    from types import SimpleNamespace
    import run_guest_layout_fidelity as layout

    edges = []
    rpc = SimpleNamespace(input_key=lambda code, down: edges.append((code, down)),
                          peer_pid=lambda: 456)
    console = layout.RpcConsole(rpc, expected_peer_pid=456, frame_client=object())
    monkeypatch.setattr(layout.time, "sleep", lambda _: None)
    layout._tap(console, "y")
    layout._tap(console, "x")
    layout._compose_e_acute(console)
    layout._tap(console, "y")
    assert edges == [(0x10, 1), (0x10, 0), (0x07, 1), (0x07, 0),
                     (0x3A, 1), (0x0E, 1), (0x0E, 0), (0x3A, 0),
                     (0x0E, 1), (0x0E, 0), (0x10, 1), (0x10, 0)]


def test_stopped_catalog_requires_folders_at_root_or_desktop(tmp_path, monkeypatch):
    from types import SimpleNamespace

    image = tmp_path / "fixture"
    image.touch()

    def volume(fh, base):
        assert fh.mode == "rb" and base == 0
        files = [SimpleNamespace(parent=2, name="file")]
        folders = [SimpleNamespace(parent=parent, dirid=cnid, name=name)
                   for parent, cnid, name in [(2, 16, "Desktop Folder"), (2, 17, "root"),
                                              (16, 18, "named"), (17, 19, "nested")]]
        return SimpleNamespace(catalog_records=lambda: (files, folders))

    monkeypatch.setattr(layout_fidelity, "HfsVolume", volume)
    assert layout_fidelity.folder_names(image) == {"Desktop Folder", "root", "named"}


def test_explicit_vnc_never_boots_or_connects(tmp_path, monkeypatch, capsys):
    from types import SimpleNamespace
    import run_guest_layout_fidelity as layout

    image = tmp_path / "fixture"
    image.touch()
    monkeypatch.setenv("NS_E2E_CONSOLE_TRANSPORT", "vnc")
    monkeypatch.setattr(layout.config, "resolve_assets", lambda: SimpleNamespace(finderdisk=image))
    monkeypatch.setattr(layout_fidelity, "inspect_fixture", lambda _: SimpleNamespace(qualified=True))
    assert layout.main() == 4
    assert "native ADB console" in capsys.readouterr().out


def test_native_desktop_requires_three_consecutive_finder_menus(monkeypatch):
    from types import SimpleNamespace
    import run_guest_layout_fidelity as layout

    def snapshot(*titles):
        return SimpleNamespace(modal_active=False, front_window_is_dialog_record=False,
                               menu_bar=SimpleNamespace(menus=[SimpleNamespace(title=t) for t in titles]))

    ok = snapshot("File", "Special")
    frames = iter([ok, ok, snapshot("File"), ok, ok, ok])

    def wait(read, predicate, **kw):
        assert [predicate(read(1)) for _ in range(6)] == [False] * 5 + [True]

    closed = []
    monkeypatch.setattr(layout.uidump, "snapshot", lambda *a, **k: next(frames))
    monkeypatch.setattr(layout.waits, "wait_for_snapshot", wait)
    monkeypatch.setattr(layout.finder, "close_to_desktop", lambda _, **kw: closed.append(kw["vnc"]))
    console = object()
    layout._prepare_desktop(console, "ui", SimpleNamespace(is_running=lambda: True))
    assert closed == [console]


def test_wrong_peer_receives_no_layout_keys():
    from types import SimpleNamespace
    import pytest
    import run_guest_layout_fidelity as layout
    from sse2e.console_frame import StaleConsoleSessionError

    rpc = SimpleNamespace(input_key=lambda *_: pytest.fail("foreign input"),
                          peer_pid=lambda: 123)
    console = layout.RpcConsole(rpc, expected_peer_pid=456, frame_client=object())
    with pytest.raises(StaleConsoleSessionError, match="peer PID mismatch"):
        layout._tap(console, "y")


def test_source_alias_and_contaminated_clone_both_refuse_before_boot(tmp_path, monkeypatch, capsys):
    from types import SimpleNamespace
    import pytest
    import run_guest_layout_fidelity as layout

    source = tmp_path / "source.dsk"
    source.touch()
    clone = tmp_path / "clone.dsk"
    clone.touch()
    monkeypatch.setenv("NS_E2E_CONSOLE_TRANSPORT", "shm")
    monkeypatch.setattr(layout.config, "resolve_assets",
                        lambda: SimpleNamespace(finderdisk=source, rom="rom"))
    monkeypatch.setattr(layout.config, "require_asset", lambda *_: None)
    monkeypatch.setattr(layout.tempfile, "mkdtemp", lambda **kw: str(tmp_path))
    monkeypatch.setattr(layout.runner, "preflight", lambda *_: None)
    monkeypatch.setattr(layout, "Runner", lambda **kw: pytest.fail("unexpected launch"))
    monkeypatch.setattr(layout.disk, "copy_pristine", lambda *a: source)
    assert layout.main() == 1
    assert "aliases" in capsys.readouterr().out

    monkeypatch.setattr(layout.disk, "copy_pristine", lambda *a: clone)
    monkeypatch.setattr(layout_fidelity, "inspect_fixture", lambda _: SimpleNamespace(qualified=True))
    monkeypatch.setattr(layout_fidelity, "folder_names", lambda path: {"1000001y"} if path == clone else set())
    monkeypatch.setattr(layout.secrets, "randbelow", lambda _: 0)
    assert layout.main() == 1
    assert "uncontaminated" in capsys.readouterr().out
