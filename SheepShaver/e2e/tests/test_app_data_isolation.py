"""#3712: UI runs must leave the real SheepStation user data untouched."""
from pathlib import Path

import pytest

import run_webview_variation
from sse2e import app_data_isolation as iso


def _home(tmp_path: Path) -> Path:
    home = tmp_path / "home"
    (home / "Library" / "Application Support").mkdir(parents=True)
    (home / "Library" / "Caches" / "SheepStation" / "roms").mkdir(parents=True)
    (home / "Library" / "Caches" / "SheepStation" / "roms" / "rom.bin").write_bytes(b"rom")
    return home


def _compare(home, mutate):
    paths = iso.real_app_paths(home)
    before = iso.snapshot(paths)
    mutate()
    return iso.compare(before, iso.snapshot(paths), home)


def test_untouched_real_folders_report_nothing(tmp_path):
    home = _home(tmp_path)
    report = _compare(home, lambda: None)
    assert report.hard == [] and report.warnings == [] and report.lines() == []


def test_a_staged_copy_in_real_application_support_is_a_hard_harness_failure(tmp_path):
    home = _home(tmp_path)
    staged = iso.real_staged_dir(home)

    def leak():
        staged.mkdir(parents=True)
        (staged / "fb21e5f2.img").write_bytes(b"x" * 10)

    report = _compare(home, leak)
    assert f"created {staged / 'fb21e5f2.img'}" in report.hard
    assert report.lines()[0].startswith("FATAL-HARNESS: ISOLATION FAIL")
    assert "Not a product result" in report.lines()[0]


def test_removing_an_old_staged_copy_is_only_a_warning(tmp_path):
    home = _home(tmp_path)
    staged = iso.real_staged_dir(home)
    staged.mkdir(parents=True)
    old = staged / "old.img"
    old.write_bytes(b"x")
    report = _compare(home, old.unlink)
    assert report.hard == []
    assert any(line.startswith("removed ") for line in report.warnings)


@pytest.mark.parametrize("relative", [
    ("WebKit", iso.BUNDLE_ID, "LocalStorage", "localstorage.sqlite3"),
    ("Caches", "SheepStation", "roms", "new.rom"),
    ("Caches", "NewSheep", "nvram-creator", "creator.bin"),
])
def test_other_real_paths_are_warnings_that_name_the_path(tmp_path, relative):
    home = _home(tmp_path)
    target = home / "Library" / Path(*relative)
    report = _compare(home, lambda: (target.parent.mkdir(parents=True, exist_ok=True),
                                     target.write_bytes(b"a")))
    assert report.hard == []
    assert f"created {target}" in report.warnings
    assert report.lines()[0].startswith("ISOLATION WARNING")


def _owned_home(path: Path) -> Path:
    (path / "Library").mkdir(parents=True)
    (path / iso.APP_HOME_MARKER).write_text("created by wdio.conf.ts\n")
    return path


def test_cleanup_removes_only_the_per_run_app_home_and_staged_cache(tmp_path):
    work = tmp_path / "work"
    _owned_home(work / iso.APP_HOME_DIRNAME)
    for name in (iso.STAGED_DIRNAME, "VMs", "artifacts"):
        (work / name).mkdir(parents=True)
    (work / iso.STAGED_DIRNAME / "big.img").write_bytes(b"x")
    removed, refusals = iso.cleanup_run_data(work, environ={}, home=tmp_path / "home")
    assert refusals == []
    assert sorted(p.name for p in removed) == sorted([iso.APP_HOME_DIRNAME, iso.STAGED_DIRNAME])
    assert sorted(p.name for p in work.iterdir()) == ["VMs", "artifacts"]


def test_cleanup_removes_a_pinned_app_home_this_run_created(tmp_path):
    work = tmp_path / "work"
    work.mkdir()
    pinned = _owned_home(tmp_path / "tmp" / "pinned-home")
    removed, refusals = iso.cleanup_run_data(
        work, environ={iso.APP_HOME_ENV: str(pinned)},
        home=tmp_path / "home", temp_root=tmp_path / "tmp")
    assert refusals == [] and removed == [pinned] and not pinned.exists()


def _refused(tmp_path, pinned: Path, home: Path):
    work = tmp_path / "work"
    work.mkdir(exist_ok=True)
    removed, refusals = iso.cleanup_run_data(
        work, environ={iso.APP_HOME_ENV: str(pinned)}, home=home, temp_root=tmp_path / "tmp")
    assert removed == [] and len(refusals) == 1 and refusals[0].startswith("ISOLATION CLEANUP REFUSED")
    return refusals[0]


def test_cleanup_refuses_home_even_with_a_marker(tmp_path):
    home = _owned_home(tmp_path / "tmp" / "users" / "me")      # inside the temp root on purpose
    assert "$HOME" in _refused(tmp_path, home, home)
    assert home.exists()


def test_cleanup_refuses_an_ancestor_of_home(tmp_path):
    home = tmp_path / "tmp" / "users" / "me"
    home.mkdir(parents=True)
    ancestor = _owned_home(tmp_path / "tmp" / "users")
    assert "ancestors" in _refused(tmp_path, ancestor, home)
    assert home.exists()


def test_cleanup_refuses_a_path_outside_the_run_roots(tmp_path):
    outside = _owned_home(tmp_path / "elsewhere" / "data")
    assert "outside this run's roots" in _refused(tmp_path, outside, tmp_path / "home")
    assert outside.exists()


def test_cleanup_refuses_a_symlink_that_escapes_the_roots(tmp_path):
    outside = _owned_home(tmp_path / "elsewhere" / "data")
    (tmp_path / "tmp").mkdir()
    link = tmp_path / "tmp" / "looks-temporary"
    link.symlink_to(outside, target_is_directory=True)
    assert "outside this run's roots" in _refused(tmp_path, link, tmp_path / "home")
    assert outside.exists() and (outside / iso.APP_HOME_MARKER).exists()


def test_cleanup_refuses_a_directory_this_run_did_not_create(tmp_path):
    existing = tmp_path / "tmp" / "someones-data"
    (existing / "keep.txt").parent.mkdir(parents=True)
    (existing / "keep.txt").write_text("x")
    assert "not created by this run" in _refused(tmp_path, existing, tmp_path / "home")
    assert (existing / "keep.txt").exists()


def test_cleanup_refuses_the_filesystem_root(tmp_path):
    message = iso.removal_refusal(Path("/"), [Path("/")], home=tmp_path / "home")
    assert message and "filesystem root" in message


def test_paths_agree_with_the_wdio_side_and_the_app():
    repo = Path(__file__).resolve().parents[3]
    app_data_ts = (repo / "SheepStation/test/webview/app-data.ts").read_text()
    assert f'UI_TEST_APP_HOME_DIRNAME = "{iso.APP_HOME_DIRNAME}"' in app_data_ts
    assert f'UI_TEST_APP_HOME_ENV = "{iso.APP_HOME_ENV}"' in app_data_ts
    assert f'UI_TEST_APP_HOME_MARKER = "{iso.APP_HOME_MARKER}"' in app_data_ts
    conf = (repo / "SheepStation/src-tauri/tauri.conf.json").read_text()
    assert f'"identifier": "{iso.BUNDLE_ID}"' in conf
    supervisor_rs = (repo / "SheepStation/src-tauri/src/supervisor.rs").read_text()
    assert '.map(|parent| parent.join("staged"))' in supervisor_rs


def test_variation_runner_checks_around_wdio_even_when_it_fails(tmp_path, monkeypatch):
    """The listing and cleanup sit in run_wdio's finally, and a hard leak is a harness exit (4)."""
    source = Path(run_webview_variation.__file__).read_text()
    block = source[source.index("real_before = app_data_isolation.snapshot(real_paths)"):]
    block = block[:block.index("if not expected_evidence.is_file()")]
    assert block.index("run_wdio(env)") < block.index("finally:") < block.index("cleanup_run_data(work)")
    assert "for refusal in app_data_isolation.cleanup_run_data(work)[1]:" in block
    assert "app_data_isolation.compare(" in block
    assert issubclass(run_webview_variation.IsolationFailure, run_webview_variation.VariationError)
    assert "if isinstance(error, IsolationFailure):\n            # Already printed" in source
