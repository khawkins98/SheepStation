import json
import shutil
import struct
import sys
from pathlib import Path

import pytest
from native_image_fixture import run_staging

TOOLS = Path(__file__).parents[2] / "tools"
SHEEP = TOOLS / "sheep"
sys.path.insert(0, str(TOOLS))

import apm  # noqa: E402

BS = 512

needs_hfsutils = pytest.mark.skipif(shutil.which("hformat") is None,
                                    reason="hfsutils not installed")


def _bare_hfs(name: str = "Payload") -> bytes:
    body = bytearray(8 * BS)
    struct.pack_into(">H", body, 2 * BS, apm.BD)
    encoded = name.encode("latin1")
    body[2 * BS + 0x24] = len(encoded)
    body[2 * BS + 0x25:2 * BS + 0x25 + len(encoded)] = encoded
    return bytes(body)


def _run(*args):
    cache = Path(args[args.index("--cache-dir") + 1])
    return run_staging([sys.executable, str(SHEEP), *args], cache, timeout=120)


@needs_hfsutils
def test_stage_reports_json_and_caches(tmp_path):
    source = tmp_path / "volume.img"
    source.write_bytes(_bare_hfs("Payload"))
    cache = tmp_path / "cache"

    first = _run("stage", str(source), "--cache-dir", str(cache), "--json")
    assert first.returncode == 0, first.stderr
    built = json.loads(first.stdout)

    # Pin the full contract: Task 9's Rust StagedMedia deserializes exactly these
    # keys, and Task 11's catalogue calls this same command -- a dropped or mistyped key
    # must fail HERE, not as a Rust deserialization error far from the cause.
    # `renamed` carries what had to be shortened to fit HFS's 31-character names; it is
    # present and empty when nothing was, never absent.
    assert set(built) == {"path", "volume", "cached", "kind", "renamed"}
    assert built["renamed"] == []
    assert isinstance(built["path"], str)
    assert isinstance(built["volume"], str)
    assert isinstance(built["kind"], str)
    assert isinstance(built["cached"], bool)
    assert built["cached"] is False
    assert built["volume"] == "Payload"
    assert built["kind"] == "apm-hfs-data"
    assert Path(built["path"]).is_file()

    second = _run("stage", str(source), "--cache-dir", str(cache), "--json")
    assert second.returncode == 0
    cached = json.loads(second.stdout)
    assert set(cached) == {"path", "volume", "cached", "kind", "renamed"}
    assert cached["cached"] is True


@needs_hfsutils
def test_stage_human_output_reports_built_then_cached(tmp_path):
    source = tmp_path / "volume.img"
    source.write_bytes(_bare_hfs("Payload"))
    cache = tmp_path / "cache"

    first = _run("stage", str(source), "--cache-dir", str(cache))
    assert first.returncode == 0, first.stderr
    assert first.stdout.strip().startswith("staged 'Payload' -> ")
    assert first.stdout.strip().endswith("(built)")

    second = _run("stage", str(source), "--cache-dir", str(cache))
    assert second.returncode == 0, second.stderr
    assert second.stdout.strip().startswith("staged 'Payload' -> ")
    assert second.stdout.strip().endswith("(cached)")


@needs_hfsutils
@pytest.mark.host_integration
def test_stage_volume_name_overrides_the_stamped_name(tmp_path):
    # A directory input is built fresh by hformat/install-hfs-tree.py, which is what
    # actually stamps --volume-name into the volume's MDB; an already-formatted
    # bare-HFS source (as in the other tests) carries its own baked-in volume name
    # that --volume-name cannot rewrite, so it is not a useful fixture here.
    source = tmp_path / "AppFolder"
    source.mkdir()
    (source / "readme.txt").write_text("hi")
    cache = tmp_path / "cache"

    result = _run("stage", str(source), "--cache-dir", str(cache),
                  "--volume-name", "CustomName", "--json")

    assert result.returncode == 0, result.stderr
    # build_image_from_directory (via install-hfs-tree.py's install()) prints its own
    # preflight/copy progress -- but on stderr, not stdout. The contract is that
    # stdout is NOTHING but the JSON object: it must parse whole, with no splitting
    # or "take the last line" tolerance required. This is the regression pin for the
    # Critical bug where a directory/archive source polluted stdout with progress
    # ahead of the JSON, which a strict whole-buffer parser (SheepStation's Rust
    # launcher) could not read at all.
    payload = json.loads(result.stdout)
    assert payload["volume"] == "CustomName"


@needs_hfsutils
@pytest.mark.host_integration
def test_stage_json_stdout_is_pure_for_a_directory_source(tmp_path):
    # Pins the Critical fix directly: a directory source (the shape every catalogue
    # entry actually is, once unpacked from its .sit/.hqx) must produce stdout that
    # is the JSON object and nothing else -- no "preflight: ..." line, no "copied
    # N/M: ..." lines, no hmount banner. Before the fix, `json.loads(result.stdout)`
    # here raised `json.decoder.JSONDecodeError` on the leading progress noise,
    # exactly matching the failure the Rust `serde_json::from_slice(&output.stdout)`
    # consumer hit on every real catalogue entry.
    source = tmp_path / "AppFolder"
    source.mkdir()
    (source / "readme.txt").write_text("hi")
    cache = tmp_path / "cache"

    result = _run("stage", str(source), "--cache-dir", str(cache), "--json")

    assert result.returncode == 0, result.stderr
    payload = json.loads(result.stdout)
    assert set(payload) == {"path", "volume", "cached", "kind", "renamed"}
    assert result.stderr == ""


@needs_hfsutils
@pytest.mark.host_integration
def test_stage_human_mode_reports_the_completed_native_build(tmp_path):
    source = tmp_path / "AppFolder"
    source.mkdir()
    (source / "readme.txt").write_text("hi")
    cache = tmp_path / "cache"

    result = _run("stage", str(source), "--cache-dir", str(cache))

    assert result.returncode == 0, result.stderr
    assert result.stdout.strip().startswith("staged '")
    assert result.stdout.strip().endswith("(built)")
    assert result.stderr == ""


@pytest.mark.skipif(sys.platform != "darwin", reason="native HFS+ requires macOS")
@pytest.mark.host_integration
def test_stage_allow_file_builds_a_disc_from_a_lone_file(tmp_path):
    # With --allow-file (passed only by a running Mac's window when the Mac has no writable
    # volume) a single ordinary file becomes a one-file disc named after the whole file name.
    source = tmp_path / "mystery.xyz"
    source.write_bytes(b"\x00" * 4096)

    result = _run("stage", str(source), "--cache-dir", str(tmp_path / "cache"), "--json",
                  "--allow-file")

    assert result.returncode == 0, result.stderr
    payload = json.loads(result.stdout)
    assert payload["volume"] == "mystery.xyz"
    assert payload["kind"] == "apm-hfsplus-data"


@pytest.mark.skipif(sys.platform != "darwin", reason="native HFS+ requires macOS")
@pytest.mark.host_integration
def test_stage_names_a_colon_folder_with_a_hyphen(tmp_path):
    # Regression: the no-Work-Disk window drop sends no title, so the CLI must do the app's
    # old colon-to-hyphen step itself rather than refuse "Folder 1:2".
    source = tmp_path / "Folder 1:2"
    source.mkdir()
    (source / "readme.txt").write_text("hi")

    result = _run("stage", str(source), "--cache-dir", str(tmp_path / "cache"), "--json",
                  "--allow-file")

    assert result.returncode == 0, result.stderr
    assert json.loads(result.stdout)["volume"] == "Folder 1-2"


def test_stage_rejects_a_lone_file_without_allow_file(tmp_path):
    source = tmp_path / "mystery.xyz"
    source.write_bytes(b"\x00" * 4096)

    result = _run("stage", str(source), "--cache-dir", str(tmp_path / "cache"))

    assert result.returncode == 1
    assert "sheep stage: unsupported input: mystery.xyz is neither mountable media" in result.stderr


def test_stage_rejects_a_missing_input(tmp_path):
    result = _run("stage", str(tmp_path / "absent"), "--cache-dir", str(tmp_path / "cache"))

    assert result.returncode == 1
    assert "sheep stage:" in result.stderr


@needs_hfsutils
@pytest.mark.host_integration
def test_stage_retains_a_filename_over_31_characters(tmp_path):
    # HFS+ stores the host name instead of destructively shortening it to the old
    # HFS Standard catalog limit. Mac OS 9 may derive a shorter display name (#1044),
    # but that is not permission for the host staging path to rename the file.
    source = tmp_path / "AppFolder"
    source.mkdir()
    (source / ("A" * 40 + ".txt")).write_text("hi")
    cache = tmp_path / "cache"

    result = _run("stage", str(source), "--cache-dir", str(cache), "--json")

    assert result.returncode == 0, result.stderr
    assert "Traceback" not in result.stderr
    payload = json.loads(result.stdout)
    assert payload["renamed"] == []

    again = _run("stage", str(source), "--cache-dir", str(cache), "--json")
    assert again.returncode == 0, again.stderr
    repeat = json.loads(again.stdout)
    assert repeat["cached"] is True
    assert repeat["renamed"] == payload["renamed"]


@needs_hfsutils
@pytest.mark.host_integration
def test_long_name_json_stdout_remains_pure(tmp_path):
    source = tmp_path / "AppFolder"
    source.mkdir()
    (source / ("A" * 40 + ".txt")).write_text("hi")
    cache = tmp_path / "cache"

    result = _run("stage", str(source), "--cache-dir", str(cache), "--json")

    assert result.returncode == 0, result.stderr
    assert json.loads(result.stdout)["renamed"] == []
    assert result.stderr == ""


@needs_hfsutils
@pytest.mark.host_integration
def test_stage_human_output_does_not_claim_a_long_name_was_shortened(tmp_path):
    source = tmp_path / "AppFolder"
    source.mkdir()
    (source / ("A" * 40 + ".txt")).write_text("hi")
    cache = tmp_path / "cache"

    result = _run("stage", str(source), "--cache-dir", str(cache))

    assert result.returncode == 0, result.stderr
    assert "shortened" not in result.stdout
    assert result.stdout.strip().endswith("(built)")


@needs_hfsutils
@pytest.mark.host_integration
def test_stage_hfsplus_accepts_a_unicode_filename(tmp_path):
    source = tmp_path / "AppFolder"
    source.mkdir()
    (source / "ファイル.txt").write_text("hi")
    cache = tmp_path / "cache"

    result = _run("stage", str(source), "--cache-dir", str(cache))

    assert result.returncode == 0, result.stderr
    assert "Traceback" not in result.stderr
    assert result.stdout.strip().endswith("(built)")


@needs_hfsutils
def test_stage_reports_a_clean_error_for_a_symlink_entry(tmp_path):
    # Same class as the long-filename case above, different raiser
    # (_inventory()'s symlink refusal, R2) -- both must reach the user as a
    # clean message, never a traceback.
    source = tmp_path / "AppFolder"
    source.mkdir()
    outside = tmp_path / "secret.txt"
    outside.write_text("secret")
    (source / "link.txt").symlink_to(outside)
    cache = tmp_path / "cache"

    result = _run("stage", str(source), "--cache-dir", str(cache))

    assert result.returncode == 1
    assert "Traceback" not in result.stderr
    assert result.stderr.strip().startswith("sheep stage:")
    assert "symlink" in result.stderr
