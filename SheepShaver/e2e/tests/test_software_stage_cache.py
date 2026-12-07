import os
import shutil
import struct
import subprocess
import sys
import threading
import time
import zipfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import pytest

TOOLS = Path(__file__).parents[2] / "tools"
sys.path.insert(0, str(TOOLS))

import apm  # noqa: E402
from sheeplib import media  # noqa: E402
from sheeplib import software_stage  # noqa: E402

BS = 512

needs_hfsutils = pytest.mark.skipif(shutil.which("hformat") is None,
                                    reason="hfsutils not installed")
needs_unar = pytest.mark.skipif(shutil.which("unar") is None,
                                reason="unar not installed")
needs_xattr = pytest.mark.skipif(shutil.which("xattr") is None,
                                 reason="xattr not installed")


def _set_finder_info(path: Path, type_code: bytes, creator_code: bytes) -> None:
    # install-hfs-tree.py reads com.apple.FinderInfo via `xattr -px`; write it
    # the same way (`xattr -wx`) rather than os.setxattr, which macOS CPython
    # does not implement.
    info = (type_code + creator_code).ljust(32, b"\0")
    subprocess.run(["xattr", "-wx", "com.apple.FinderInfo", info.hex(), str(path)],
                   check=True, timeout=30)


def _bare_hfs(name: str = "Payload") -> bytes:
    body = bytearray(8 * BS)
    struct.pack_into(">H", body, 2 * BS, apm.BD)
    encoded = name.encode("latin1")
    body[2 * BS + 0x24] = len(encoded)
    body[2 * BS + 0x25:2 * BS + 0x25 + len(encoded)] = encoded
    return bytes(body)


def test_source_key_is_stable_for_identical_bytes(tmp_path):
    a, b = tmp_path / "a.img", tmp_path / "b.img"
    a.write_bytes(_bare_hfs())
    b.write_bytes(_bare_hfs())
    assert software_stage.source_key(a) == software_stage.source_key(b)


def test_source_key_changes_with_content(tmp_path):
    a, b = tmp_path / "a.img", tmp_path / "b.img"
    a.write_bytes(_bare_hfs("One"))
    b.write_bytes(_bare_hfs("Two"))
    assert software_stage.source_key(a) != software_stage.source_key(b)


def test_source_key_refuses_a_symlink_escaping_the_tree(tmp_path):
    # source_key() runs FIRST in stage()'s pipeline, before plan_volume_bytes()
    # or install() ever touch the tree -- before this fix it walked via a
    # bare source.rglob("*") and silently read (then discarded) a valid
    # symlink's target bytes into the hash with no refusal at all.
    secret = tmp_path / "secret.txt"
    secret.write_bytes(b"outside the tree")
    payload = tmp_path / "src"
    payload.mkdir()
    (payload / "readme.txt").symlink_to(secret)

    with pytest.raises(ValueError, match="symlink"):
        software_stage.source_key(payload)


def test_source_key_refuses_a_broken_symlink(tmp_path):
    # Regression: a broken symlink has is_dir()/is_file() both False, so the
    # old bare source.rglob("*") walk silently SKIPPED it -- neither hashed
    # nor refused, just missing from the resulting key with no diagnosis.
    payload = tmp_path / "src"
    payload.mkdir()
    target = payload / "gone.txt"
    target.write_bytes(b"temporary")
    link = payload / "readme.txt"
    link.symlink_to(target)
    target.unlink()

    with pytest.raises(ValueError, match="symlink"):
        software_stage.source_key(payload)


@needs_hfsutils
def test_second_stage_is_a_cache_hit(tmp_path):
    source = tmp_path / "volume.img"
    source.write_bytes(_bare_hfs())
    cache = tmp_path / "cache"

    first_path, first_hit = software_stage.stage(source, cache_dir=cache)
    assert first_hit is False

    stamp = first_path.stat().st_mtime_ns
    second_path, second_hit = software_stage.stage(source, cache_dir=cache)

    assert second_hit is True
    assert second_path == first_path
    assert second_path.stat().st_mtime_ns == stamp


@pytest.mark.skipif(sys.platform != "darwin", reason="source_key() reads resource forks via /usr/bin/xattr, macOS-only")
def test_simultaneous_same_key_builds_once_then_hits_cache(tmp_path, monkeypatch):
    source = tmp_path / "source"
    source.mkdir()
    (source / "payload").write_bytes(b"same cold source")
    cache = tmp_path / "cache"
    calls = 0
    calls_lock = threading.Lock()

    def normalize(_source, output, **_kwargs):
        nonlocal calls
        with calls_lock:
            calls += 1
        time.sleep(0.1)
        output.write_bytes(b"complete image")

    monkeypatch.setattr(software_stage, "normalize", normalize)
    with ThreadPoolExecutor(max_workers=2) as executor:
        results = list(executor.map(
            lambda _: software_stage.stage(source, cache_dir=cache), range(2)))

    assert calls == 1
    assert sorted(hit for _path, hit in results) == [False, True]
    assert results[0][0] == results[1][0]
    assert results[0][0].read_bytes() == b"complete image"


def _native_mount_receipt(output):
    return output.parent / f".{output.name}.native-mount.json"


def _make_native_receipt_unstatable(monkeypatch, receipt):
    original_lstat = Path.lstat

    def denied_lstat(path):
        if path == receipt:
            raise PermissionError("receipt metadata denied")
        return original_lstat(path)

    monkeypatch.setattr(Path, "lstat", denied_lstat)


def test_stage_keeps_uncertain_native_partial_out_of_cache(tmp_path, monkeypatch):
    source = tmp_path / "source"
    source.mkdir()
    cache = tmp_path / "cache"

    def uncertain(_source, output, **_kwargs):
        output.write_bytes(b"private image")
        _native_mount_receipt(output).write_text('{"phase":"attaching"}')
        raise software_stage.StageError("ownership is uncertain")

    monkeypatch.setattr(software_stage, "normalize", uncertain)
    with pytest.raises(software_stage.StageError, match="ownership is uncertain"):
        software_stage.stage(source, cache_dir=cache)

    assert list(cache.glob("*.img")) == []
    assert len(list(cache.glob("*.partial"))) == 1
    assert len(list(cache.glob("*.native-mount.json"))) == 1


def test_stage_keeps_receipt_after_abnormal_normalizer_exception(tmp_path, monkeypatch):
    source = tmp_path / "source"
    source.mkdir()
    cache = tmp_path / "cache"

    def runner_died(_source, output, **_kwargs):
        output.write_bytes(b"private image")
        _native_mount_receipt(output).write_text('{"phase":"attaching"}')
        raise RuntimeError("runner died")

    monkeypatch.setattr(software_stage, "normalize", runner_died)
    with pytest.raises(RuntimeError, match="runner died"):
        software_stage.stage(source, cache_dir=cache)

    assert list(cache.glob("*.img")) == []
    assert len(list(cache.glob("*.partial"))) == 1
    assert len(list(cache.glob("*.native-mount.json"))) == 1


@pytest.mark.parametrize(
    "receipt_kind", ("malformed", "unreadable", "dangling-symlink"))
def test_stage_conservatively_keeps_unreadable_native_receipt(
        tmp_path, monkeypatch, receipt_kind):
    source = tmp_path / "source"
    source.mkdir()
    cache = tmp_path / "cache"

    def uncertain(_source, output, **_kwargs):
        output.write_bytes(b"private image")
        receipt = _native_mount_receipt(output)
        if receipt_kind == "malformed":
            receipt.write_text("not JSON")
        elif receipt_kind == "unreadable":
            receipt.write_text('{"phase":"attaching"}')
            receipt.chmod(0)
            assert not os.access(receipt, os.R_OK)
        else:
            receipt.symlink_to(output.parent / "missing-receipt")
        raise software_stage.StageError("native helper failed")

    monkeypatch.setattr(software_stage, "normalize", uncertain)
    with pytest.raises(software_stage.StageError, match="native helper failed"):
        software_stage.stage(source, cache_dir=cache)

    assert list(cache.glob("*.img")) == []
    assert len(list(cache.glob("*.partial"))) == 1
    assert len(list(cache.glob("*.native-mount.json"))) == 1


def test_stage_cleans_ordinary_failed_partial_without_receipt(tmp_path, monkeypatch):
    source = tmp_path / "source"
    source.mkdir()
    cache = tmp_path / "cache"

    def ordinary_failure(_source, output, **_kwargs):
        output.write_bytes(b"safe to remove")
        raise software_stage.StageError("ordinary failure")

    monkeypatch.setattr(software_stage, "normalize", ordinary_failure)
    with pytest.raises(software_stage.StageError, match="ordinary failure"):
        software_stage.stage(source, cache_dir=cache)

    assert list(cache.glob("*.img")) == []
    assert list(cache.glob("*.partial")) == []
    assert list(cache.glob("*.native-mount.json")) == []


def test_stage_keeps_partial_when_receipt_probe_fails(tmp_path, monkeypatch):
    source = tmp_path / "source"
    source.mkdir()
    cache = tmp_path / "cache"

    def uncertain(_source, output, **_kwargs):
        output.write_bytes(b"private image")
        receipt = _native_mount_receipt(output)
        receipt.write_text('{"phase":"attaching"}')
        _make_native_receipt_unstatable(monkeypatch, receipt)
        raise software_stage.StageError("native helper failed")

    monkeypatch.setattr(software_stage, "normalize", uncertain)
    with pytest.raises(software_stage.StageError, match="native helper failed"):
        software_stage.stage(source, cache_dir=cache)

    assert list(cache.glob("*.img")) == []
    assert len(list(cache.glob("*.partial"))) == 1
    assert len(list(cache.glob("*.native-mount.json"))) == 1


def test_stage_rejects_leftover_receipt_before_publishing_cache(tmp_path, monkeypatch):
    source = tmp_path / "source"
    source.mkdir()
    cache = tmp_path / "cache"

    def leaves_receipt(_source, output, **_kwargs):
        output.write_bytes(b"private image")
        _native_mount_receipt(output).write_text('{"phase":"attaching"}')

    monkeypatch.setattr(software_stage, "normalize", leaves_receipt)
    with pytest.raises(software_stage.StageError, match="recovery state remains"):
        software_stage.stage(source, cache_dir=cache)

    assert list(cache.glob("*.img")) == []
    assert len(list(cache.glob("*.partial"))) == 1
    assert len(list(cache.glob("*.native-mount.json"))) == 1


def test_stage_refuses_cache_when_receipt_probe_fails(tmp_path, monkeypatch):
    source = tmp_path / "source"
    source.mkdir()
    cache = tmp_path / "cache"

    def leaves_receipt(_source, output, **_kwargs):
        output.write_bytes(b"private image")
        receipt = _native_mount_receipt(output)
        receipt.write_text('{"phase":"attaching"}')
        _make_native_receipt_unstatable(monkeypatch, receipt)

    monkeypatch.setattr(software_stage, "normalize", leaves_receipt)
    with pytest.raises(software_stage.StageError, match="recovery state remains"):
        software_stage.stage(source, cache_dir=cache)

    assert list(cache.glob("*.img")) == []
    assert len(list(cache.glob("*.partial"))) == 1
    assert len(list(cache.glob("*.native-mount.json"))) == 1


@needs_hfsutils
@pytest.mark.host_integration
def test_a_cache_hit_replays_the_renames_from_its_sidecar(tmp_path):
    # A hit does no work, so it cannot observe a rename -- it reads back what the
    # build recorded. Without this, the SECOND time a user got a title the app would
    # stop telling them their files are under different names, which is exactly when
    # they are most likely to go looking for one.
    source = tmp_path / "AppFolder"
    source.mkdir()
    (source / ("A" * 40 + ".txt")).write_text("hi")
    cache = tmp_path / "cache"

    built: list = []
    path, hit = software_stage.stage(source, cache_dir=cache, renamed=built)
    assert hit is False
    assert built == []  # HFS+ retains the host name; guest display derivation is #1044.

    replayed: list = []
    again, hit = software_stage.stage(source, cache_dir=cache, renamed=replayed)
    assert (again, hit) == (path, True)
    assert replayed == built


@needs_hfsutils
@pytest.mark.host_integration
def test_a_cache_hit_with_no_sidecar_is_still_usable_media(tmp_path):
    # The sidecar is a REPORT, not part of the media. An entry built before it
    # existed -- or one whose sidecar someone deleted -- must still stage; the cost
    # of being wrong here is a report that under-states, never a copy that fails.
    source = tmp_path / "AppFolder"
    source.mkdir()
    (source / ("A" * 40 + ".txt")).write_text("hi")
    cache = tmp_path / "cache"

    path, _ = software_stage.stage(source, cache_dir=cache)
    for sidecar in cache.glob("*.renames.json"):
        sidecar.unlink()

    replayed: list = []
    again, hit = software_stage.stage(source, cache_dir=cache, renamed=replayed)
    assert (again, hit) == (path, True)
    assert replayed == []


@needs_hfsutils
def test_bumping_the_normalizer_version_invalidates_the_cache(tmp_path, monkeypatch):
    # NORMALIZER_VERSION is now one ingredient of _normalizer_fingerprint(),
    # not the raw cache-key text -- and that fingerprint is cached per
    # process (@functools.lru_cache), so a test that changes the version
    # must clear the fingerprint cache too, the same way a real process
    # would only see this take effect on its NEXT run.
    source = tmp_path / "volume.img"
    source.write_bytes(_bare_hfs())
    cache = tmp_path / "cache"

    software_stage.stage(source, cache_dir=cache)
    monkeypatch.setattr(software_stage, "NORMALIZER_VERSION",
                        software_stage.NORMALIZER_VERSION + 1)
    software_stage._normalizer_fingerprint.cache_clear()

    _, hit = software_stage.stage(source, cache_dir=cache)
    assert hit is False


@needs_hfsutils
def test_stage_keys_by_volume_name(tmp_path):
    # normalize() stamps volume_name onto the built image's APM partition
    # entry (apm.wrap_hfs_data_only's `name=`), so two names on the same
    # source bytes are two genuinely different images; the cache must not
    # collapse them into one entry. (The embedded HFS MDB label is baked
    # into the source bytes and unaffected by volume_name for this kind --
    # media.inspect().volume reads that, so check the partition-map name,
    # the field volume_name actually controls, instead.)
    source = tmp_path / "volume.img"
    source.write_bytes(_bare_hfs())
    cache = tmp_path / "cache"

    path_a, hit_a = software_stage.stage(source, cache_dir=cache, volume_name="Alpha")
    path_b, hit_b = software_stage.stage(source, cache_dir=cache, volume_name="Beta")

    assert hit_a is False
    assert hit_b is False
    assert path_a != path_b
    _, parts_a = apm.parse(path_a.read_bytes())
    _, parts_b = apm.parse(path_b.read_bytes())
    assert parts_a[0].name == "Alpha"
    assert parts_b[0].name == "Beta"


@needs_hfsutils
def test_stage_same_volume_name_is_still_a_cache_hit(tmp_path):
    source = tmp_path / "volume.img"
    source.write_bytes(_bare_hfs())
    cache = tmp_path / "cache"

    first_path, first_hit = software_stage.stage(source, cache_dir=cache, volume_name="Same")
    second_path, second_hit = software_stage.stage(source, cache_dir=cache, volume_name="Same")

    assert first_hit is False
    assert second_hit is True
    assert second_path == first_path


@needs_hfsutils
def test_stage_default_volume_name_keys_the_same_as_the_resolved_default(tmp_path):
    # stage(src) and stage(src, volume_name=<what the default resolves to>)
    # produce the same image, so they must be the same cache entry -- the
    # key must resolve the default before hashing, not hash None.
    source = tmp_path / "volume.img"
    source.write_bytes(_bare_hfs("Payload"))
    cache = tmp_path / "cache"

    first_path, first_hit = software_stage.stage(source, cache_dir=cache)
    second_path, second_hit = software_stage.stage(source, cache_dir=cache, volume_name="Payload")

    assert first_hit is False
    assert second_hit is True
    assert second_path == first_path


# --- Invariant: the name in the cache key IS the name that lands on disk ---
#
# normalize() (build the image) and source_key() (name the cache entry) both
# call the single _effective_volume_name() helper, so they cannot disagree
# about what a given input resolves to -- but that is only true as long as
# nobody reintroduces a second, separate copy of the per-kind branching in
# either path. These tests read the ACTUAL built bytes back with the media/
# apm inspection tools (independent of _effective_volume_name()) and compare
# against _effective_volume_name()'s prediction, so a future divergence
# between the two call sites -- the exact bug the volume_name cache-key fix
# addressed -- would show up here as a mismatch, not as a silent stale hit.

@needs_hfsutils
def test_landed_volume_name_matches_the_cache_key_for_bare_hfs(tmp_path):
    source = tmp_path / "volume.img"
    source.write_bytes(_bare_hfs("Embedded"))
    cache = tmp_path / "cache"

    predicted = software_stage._effective_volume_name(source, "KeyMatch")
    built, hit = software_stage.stage(source, cache_dir=cache, volume_name="KeyMatch")
    assert hit is False

    _, parts = apm.parse(built.read_bytes())
    assert parts[0].name == predicted == "KeyMatch"


@needs_hfsutils
@pytest.mark.host_integration
def test_landed_volume_name_matches_the_cache_key_for_directory(tmp_path):
    source = tmp_path / "folder"
    source.mkdir()
    (source / "hello.txt").write_text("hi")
    cache = tmp_path / "cache"

    predicted = software_stage._effective_volume_name(source, "KeyMatch")
    built, hit = software_stage.stage(source, cache_dir=cache, volume_name="KeyMatch")
    assert hit is False

    assert media.inspect(built).volume == predicted == "KeyMatch"


@needs_hfsutils
@needs_unar
@pytest.mark.host_integration
def test_landed_volume_name_matches_the_cache_key_for_archive(tmp_path):
    archive = tmp_path / "Title.zip"
    with zipfile.ZipFile(archive, "w") as zf:
        zf.writestr("Title/READ ME.txt", "hello from the archive\n")
    cache = tmp_path / "cache"

    predicted = software_stage._effective_volume_name(archive, "KeyMatch")
    built, hit = software_stage.stage(archive, cache_dir=cache, volume_name="KeyMatch")
    assert hit is False

    assert media.inspect(built).volume == predicted == "KeyMatch"


@needs_hfsutils
def test_media_kind_ignores_volume_name_matching_the_cache_key(tmp_path):
    # "media" sources are copied byte-for-byte; normalize() never even
    # looks at volume_name for this kind, so _effective_volume_name()
    # predicts None. Verify that prediction against the real build: the
    # output bytes must be untouched by whatever volume_name is passed.
    source = tmp_path / "already.img"
    source.write_bytes(apm.wrap_hfs_data_only(_bare_hfs(name="Ready"), name="Ready"))
    cache = tmp_path / "cache"

    predicted = software_stage._effective_volume_name(source, "SomeName")
    assert predicted is None

    built, hit = software_stage.stage(source, cache_dir=cache, volume_name="SomeName")
    assert hit is False
    assert built.read_bytes() == source.read_bytes()


# --- Directory-kind key gaps: everything install-hfs-tree.py bakes into the
# built volume that source_key()'s walk must also see, or two directories
# differing only in that one input collide on the same cache key and the
# cache silently serves the wrong image. ---

@needs_xattr
def test_source_key_changes_with_finder_info(tmp_path):
    # install-hfs-tree.py._write_macbinary() bakes type/creator/flags from
    # com.apple.FinderInfo into the MacBinary header (:87-90,97) -- most
    # seriously, the type code, which is what makes an application launch
    # at all. Same bytes, different type code must not collide. The two
    # trees are pinned to identical structure and an identical explicit
    # volume_name -- the *only* difference under test is the FinderInfo
    # xattr on the one file, so path/name confounds can't leak in and make
    # the assertion pass for the wrong reason.
    a, b = tmp_path / "one" / "Payload", tmp_path / "two" / "Payload"
    a.mkdir(parents=True)
    b.mkdir(parents=True)
    (a / "App").write_bytes(b"identical payload")
    (b / "App").write_bytes(b"identical payload")
    _set_finder_info(a / "App", b"APPL", b"AAAA")
    _set_finder_info(b / "App", b"TEXT", b"AAAA")

    assert (software_stage.source_key(a, volume_name="Fixed")
            != software_stage.source_key(b, volume_name="Fixed"))


@pytest.mark.skipif(sys.platform != "darwin", reason="source_key() reads resource forks via /usr/bin/xattr, macOS-only")
def test_source_key_changes_with_mtime(tmp_path):
    # install-hfs-tree.py._write_macbinary() bakes st_mtime into the
    # MacBinary header (:94-96) for every file. Same bytes, different
    # mtime must not collide. Same isolation as the FinderInfo test above.
    a, b = tmp_path / "one" / "Payload", tmp_path / "two" / "Payload"
    a.mkdir(parents=True)
    b.mkdir(parents=True)
    (a / "File").write_bytes(b"identical payload")
    (b / "File").write_bytes(b"identical payload")
    os.utime(a / "File", (1_000_000_000, 1_000_000_000))
    os.utime(b / "File", (1_100_000_000, 1_100_000_000))

    assert (software_stage.source_key(a, volume_name="Fixed")
            != software_stage.source_key(b, volume_name="Fixed"))


# --- _normalizer_fingerprint(): the derived replacement for a hand-bumped
# NORMALIZER_VERSION. It must (a) actually change when an input that affects
# the built image changes, (b) be cheap -- computed once per process, not
# once per stage() call -- and (c) never fold a missing tool into a stable,
# indistinguishable-from-normal value. ---

@pytest.fixture(autouse=True)
def _clear_fingerprint_cache():
    # Every test in this file (not just the ones below) can otherwise leak a
    # stale cached fingerprint into the next test via the process-wide
    # @functools.lru_cache -- clear it before and after each test.
    software_stage._normalizer_fingerprint.cache_clear()
    yield
    software_stage._normalizer_fingerprint.cache_clear()


def test_normalizer_source_paths_covers_every_file_that_shapes_the_build():
    # The tests below all monkeypatch _normalizer_source_paths() to control
    # what gets hashed, which means none of them assert anything about the
    # REAL return value -- a future refactor that dropped one of these
    # files from the tuple (e.g. forgetting media.py, whose inspect()
    # decides which normalize() branch runs) would pass every other test
    # here and still under-invalidate the cache. Pin the real tuple
    # directly.
    names = {path.name for path in software_stage._normalizer_source_paths()}
    assert names == {"software_stage.py", "native-hfsplus.py", "apm.py", "media.py"}


def test_normalizer_fingerprint_changes_when_a_source_file_changes(tmp_path, monkeypatch):
    watched = tmp_path / "watched.py"
    watched.write_text("v1")
    monkeypatch.setattr(software_stage, "_normalizer_source_paths", lambda: (watched,))
    monkeypatch.setattr(software_stage, "_tool_version", lambda *a: "pinned")

    software_stage._normalizer_fingerprint.cache_clear()
    before = software_stage._normalizer_fingerprint()

    watched.write_text("v2")
    software_stage._normalizer_fingerprint.cache_clear()
    after = software_stage._normalizer_fingerprint()

    assert before != after


def test_normalizer_fingerprint_changes_when_a_tool_version_changes(monkeypatch):
    monkeypatch.setattr(software_stage, "_normalizer_source_paths", lambda: ())
    monkeypatch.setattr(software_stage, "_tool_version", lambda *a: "unar:v1.10.7")

    software_stage._normalizer_fingerprint.cache_clear()
    before = software_stage._normalizer_fingerprint()

    monkeypatch.setattr(software_stage, "_tool_version", lambda *a: "unar:v1.10.8")
    software_stage._normalizer_fingerprint.cache_clear()
    after = software_stage._normalizer_fingerprint()

    assert before != after


def test_normalizer_fingerprint_changes_with_the_manual_version_lever(monkeypatch):
    monkeypatch.setattr(software_stage, "_normalizer_source_paths", lambda: ())
    monkeypatch.setattr(software_stage, "_tool_version", lambda *a: "pinned")

    software_stage._normalizer_fingerprint.cache_clear()
    before = software_stage._normalizer_fingerprint()

    monkeypatch.setattr(software_stage, "NORMALIZER_VERSION",
                        software_stage.NORMALIZER_VERSION + 1)
    software_stage._normalizer_fingerprint.cache_clear()
    after = software_stage._normalizer_fingerprint()

    assert before != after


def test_normalizer_fingerprint_is_computed_once_per_process(monkeypatch):
    # The fix this pins: shelling out to unar/hformat --version on every
    # stage() call (not just the first) would be needless overhead in a
    # batch import. _tool_version must be invoked only on the FIRST call
    # after a cache clear, never again until cleared.
    calls = []

    def counting_tool_version(*argv):
        calls.append(argv)
        return "pinned"

    monkeypatch.setattr(software_stage, "_normalizer_source_paths", lambda: ())
    monkeypatch.setattr(software_stage, "_tool_version", counting_tool_version)
    software_stage._normalizer_fingerprint.cache_clear()

    first = software_stage._normalizer_fingerprint()
    second = software_stage._normalizer_fingerprint()

    assert first == second
    assert len(calls) == 2, "expected exactly one round of tool-version checks (unar + hformat)"


def test_missing_tool_version_is_visible_not_silently_stable():
    # A tool that can't be found must fold in as something that looks
    # nothing like a real version string -- not silently hash as "" and
    # look identical to "the tool ran and printed nothing".
    result = software_stage._tool_version("definitely-not-a-real-tool-xyz", "--version")
    assert "MISSING" in result


@pytest.mark.skipif(sys.platform != "darwin", reason="source_key() reads resource forks via /usr/bin/xattr, macOS-only")
def test_source_key_changes_with_an_empty_subdirectory(tmp_path):
    # _inventory() lists every directory and install() issues a real hmkdir
    # catalog entry for each (:143-147), so an empty subfolder is a real
    # entry on the built volume even though source_key()'s walk only ever
    # visited files. Same file, one extra empty subdirectory must not
    # collide. Same isolation as the FinderInfo test above.
    a, b = tmp_path / "one" / "Payload", tmp_path / "two" / "Payload"
    a.mkdir(parents=True)
    b.mkdir(parents=True)
    (a / "File").write_bytes(b"identical payload")
    (b / "File").write_bytes(b"identical payload")
    (b / "Empty").mkdir()

    assert (software_stage.source_key(a, volume_name="Fixed")
            != software_stage.source_key(b, volume_name="Fixed"))
