import json
from types import SimpleNamespace

import pytest

from sse2e import persistence
import run_newworld_persistence


def test_catalog_path_reconstructs_unique_file_ancestry():
    folders = [
        SimpleNamespace(parent=1, name="Mac OS 9.2.1", dirid=2),
        SimpleNamespace(parent=2, name="Documents", dirid=10),
    ]
    files = [SimpleNamespace(parent=10, name="NSPersist381", cnid=20)]
    record, path = persistence.catalog_path(files, folders, "NSPersist381")
    assert record.cnid == 20
    assert path == ("Mac OS 9.2.1", "Documents", "NSPersist381")
    assert persistence.finder_navigation(path, "Mac OS 9.2.1") == (
        "Documents", "NSPersist381")


def test_catalog_path_rejects_absence_and_ambiguity():
    record = SimpleNamespace(parent=2, name="same", cnid=20)
    with pytest.raises(ValueError, match="found 0"):
        persistence.catalog_path([], [], "missing")
    with pytest.raises(ValueError, match="found 2"):
        persistence.catalog_path([record, record], [], "same")


def test_catalog_path_rejects_parent_cycle():
    folders = [SimpleNamespace(parent=11, name="A", dirid=10),
               SimpleNamespace(parent=10, name="B", dirid=11)]
    files = [SimpleNamespace(parent=10, name="file", cnid=20)]
    with pytest.raises(ValueError, match="cycle"):
        persistence.catalog_path(files, folders, "file")


def test_finder_navigation_rejects_incomplete_path():
    with pytest.raises(ValueError, match="incomplete"):
        persistence.finder_navigation(("Mac OS 9.2.1",), "Mac OS 9.2.1")


def _clock_line(second, ticks):
    return (f"[GUEST-CLOCK] host_us={second * 1_000_000} ticks={ticks} "
            f"unix60=10 mode68k=20 guest60={ticks} owner=guest dec={second}")


def test_phase_clock_requires_qualified_timescale_one_guest_interval():
    lines = [_clock_line(0, 0), _clock_line(5, 301), _clock_line(10, 602)]
    valid = run_newworld_persistence.qualify_phase_clock("\n".join([
        "CONFIG-FP: gates=x engine=jit timescale=1", *lines,
    ]))
    wrong_scale = run_newworld_persistence.qualify_phase_clock("\n".join([
        "CONFIG-FP: gates=x engine=jit timescale=2", *lines,
    ]))
    assert valid.valid
    assert not wrong_scale.valid
    assert "timescale" in wrong_scale.reason


# --- combine_boot_and_data -----------------------------------------------------------
#
# The disk-construction path reached production with two API-arity bugs (#871) because
# nothing offline could exercise it: the rest of build_persistence_disk needs hfsutils, a
# GUI session and proprietary media. combine_boot_and_data is the extracted pure part, so
# these run in `make e2e-test` and fail loudly on the next signature drift.

import struct  # noqa: E402
import sys as _sys  # noqa: E402
from pathlib import Path as _Path  # noqa: E402

_sys.path.insert(0, str((_Path(__file__).parents[2] / "tools").resolve()))
import apm  # noqa: E402

BS = 512


def _bare_hfs(volname="NSPersistData", nblocks=8):
    """Minimal bare-HFS image: 'LK' boot block at block 0, 'BD' MDB at block 2."""
    buf = bytearray(nblocks * BS)
    struct.pack_into(">H", buf, 0, apm.LK)
    mdb = 2 * BS
    struct.pack_into(">H", buf, mdb, apm.BD)
    name = volname.encode("latin1")[:27]
    buf[mdb + 0x24] = len(name)
    buf[mdb + 0x25:mdb + 0x25 + len(name)] = name
    struct.pack_into(">I", buf, mdb + 0x5C, 100)
    return bytes(buf)


def _apm(parts):
    total = max(p["start"] + p["count"] for p in parts)
    buf = bytearray(total * BS)
    struct.pack_into(">H", buf, 0, apm.DDM_SIG)
    struct.pack_into(">I", buf, 4, total - 1)
    for i, p in enumerate(parts, start=1):
        off = i * BS
        struct.pack_into(">H", buf, off + 0x00, apm.PM_SIG)
        struct.pack_into(">I", buf, off + apm.PM_MAP_CNT, len(parts))
        struct.pack_into(">I", buf, off + apm.PM_PY_START, p["start"])
        struct.pack_into(">I", buf, off + apm.PM_BLK_CNT, p["count"])
        buf[off + apm.PM_NAME:off + apm.PM_NAME + 32] = \
            p.get("name", "").encode("latin1").ljust(32, b"\0")
        buf[off + apm.PM_TYPE:off + apm.PM_TYPE + 32] = \
            p["type"].encode("latin1").ljust(32, b"\0")
        struct.pack_into(">I", buf, off + apm.PM_STATUS, p.get("status", apm.STATUS_LOCKED))
    for p in parts:
        if "hfs" in p:
            s = p["start"] * BS
            buf[s:s + len(p["hfs"])] = p["hfs"]
    return bytes(buf)


def _boot_artifact():
    """A locked bootable Apple_HFS at map index 6, matching the real ATA artifact."""
    return _apm([
        dict(type="Apple_partition_map", start=1, count=63, name="Apple"),
        dict(type="Apple_Driver_ATA", start=64, count=32, name="Macintosh"),
        dict(type="Apple_Driver_ATA", start=96, count=32, name="Macintosh"),
        dict(type="Apple_Patches", start=128, count=32, name="Patch"),
        dict(type="Apple_Free", start=160, count=16, name="Extra"),
        dict(type="Apple_HFS", start=176, count=64, name="BootVol",
             status=apm.STATUS_LOCKED, hfs=_bare_hfs("BootVol", 64)),
    ])


def test_combine_boot_and_data_returns_image_and_both_indices():
    combined, boot_idx, data_idx = run_newworld_persistence.combine_boot_and_data(
        _boot_artifact(), _bare_hfs())
    # The bug this guards: graft_hfs returns a 2-tuple, and passing it straight to
    # write_bytes died as "memoryview: a bytes-like object is required, not 'tuple'".
    assert isinstance(combined, (bytes, bytearray))
    assert boot_idx == 6
    assert data_idx != boot_idx

    _, parts = apm.parse(combined[:16 * BS])
    by_idx = {p.idx: p for p in parts}
    assert by_idx[boot_idx].type == "Apple_HFS" and not by_idx[boot_idx].writable
    data = by_idx[data_idx]
    assert data.type == "Apple_HFS" and data.writable
    assert data.name == run_newworld_persistence.DATA_VOLUME


def test_combine_boot_and_data_reports_a_reused_nontrailing_slot():
    """The returned index must be authoritative, not 'the last entry'.

    reuse_free can place the new entry in an Apple_Free slot that is not trailing, which
    is exactly why graft_hfs returns the index instead of letting the caller guess.
    """
    _, _, data_idx = run_newworld_persistence.combine_boot_and_data(
        _boot_artifact(), _bare_hfs())
    combined, _, second_idx = run_newworld_persistence.combine_boot_and_data(
        _boot_artifact(), _bare_hfs())
    _, parts = apm.parse(combined[:16 * BS])
    assert parts[second_idx - 1].idx == second_idx          # index addresses that entry
    assert parts[second_idx - 1].name == run_newworld_persistence.DATA_VOLUME


def test_combine_boot_and_data_rejects_an_unlocked_boot_partition():
    unlocked = _apm([
        dict(type="Apple_partition_map", start=1, count=63, name="Apple"),
        dict(type="Apple_Driver_ATA", start=64, count=32, name="Macintosh"),
        dict(type="Apple_Driver_ATA", start=96, count=32, name="Macintosh"),
        dict(type="Apple_Patches", start=128, count=32, name="Patch"),
        dict(type="Apple_Free", start=160, count=16, name="Extra"),
        dict(type="Apple_HFS", start=176, count=64, name="BootVol",
             status=apm.STATUS_WRITABLE, hfs=_bare_hfs("BootVol", 64)),
    ])
    # The boot volume staying read-only is the premise of the whole persistence claim:
    # if it were writable, "the data survived" would not prove it survived on p7.
    with pytest.raises(RuntimeError, match="locked boot partition"):
        run_newworld_persistence.combine_boot_and_data(unlocked, _bare_hfs())


# #3672: the persistence lane consumes NS_E2E_HIDE_WINDOW like run_newworld (PK-14 parity).
class _StopAtLaunch(Exception):
    pass


def test_phase_boot_hides_with_overlay_and_strips_the_request(tmp_path, monkeypatch):
    monkeypatch.setenv("NS_E2E_HIDE_WINDOW", "1")
    launches = []

    def popen(cmd, **kwargs):
        launches.append((cmd, kwargs["env"]))
        raise _StopAtLaunch

    monkeypatch.setattr(run_newworld_persistence.subprocess, "Popen", popen)
    args = SimpleNamespace(artifact_dir=tmp_path / "phase", disk=tmp_path / "d.dsk",
                           binary=tmp_path / "SheepShaver", phase="create", token="T",
                           volume=run_newworld_persistence.DATA_VOLUME)
    with pytest.raises(_StopAtLaunch):
        run_newworld_persistence.run_phase(args)
    (cmd, env), = launches
    assert cmd.count("NS_SDL_HIDE_WINDOW=1") == 1
    assert cmd[cmd.index("NS_SDL_HIDE_WINDOW=1") - 1] == "--env"
    assert "NS_E2E_HIDE_WINDOW" not in env


def _parent_args(tmp_path):
    return SimpleNamespace(artifact_dir=tmp_path / "parent", binary=tmp_path / "SheepShaver",
                           token="T", keep_disk=False)


def test_parent_baseline_sees_the_stripped_environment(tmp_path, monkeypatch):
    for name in [name for name in run_newworld_persistence.os.environ if name.startswith("NS_")]:
        monkeypatch.delenv(name)
    monkeypatch.setenv("NS_E2E_HIDE_WINDOW", "1")
    mod = run_newworld_persistence
    seen = []

    def generate_evidence(_contract, *, ambient_env=None, **_kw):
        seen.append(ambient_env)
        # The real, still-strict validator on the environment the lane hands it.
        mod.baseline_mod.validate_release_environment(ambient_env)
        raise RuntimeError("fixture stops after the baseline check")

    monkeypatch.setattr(mod.baseline_mod, "load_contract",
                        lambda: SimpleNamespace(source_media_asset="iso-922"))
    monkeypatch.setattr(mod.run_newworld, "resolve_asset", lambda _name: tmp_path / "src.iso")
    monkeypatch.setattr(mod.baseline_mod, "sha256_file", lambda _path: "0" * 64)
    monkeypatch.setattr(mod.baseline_mod, "generate_evidence", generate_evidence)
    monkeypatch.setattr(mod, "build_persistence_disk",
                        lambda *_a, **_kw: pytest.fail("disk build after a failed baseline"))
    assert mod.run_parent(_parent_args(tmp_path)) == 4
    assert seen and seen[0] is not None and "NS_E2E_HIDE_WINDOW" not in seen[0]
    record = json.loads((tmp_path / "parent" / "persistence.json").read_text())
    assert record["reason"] == "fixture stops after the baseline check"
    assert record["window"] == "hidden (NS_SDL_HIDE_WINDOW=1)"


def test_parent_refuses_a_malformed_hide_request_before_any_disk_work(tmp_path, monkeypatch):
    monkeypatch.setenv("NS_E2E_HIDE_WINDOW", "0")
    mod = run_newworld_persistence
    monkeypatch.setattr(mod.baseline_mod, "load_contract",
                        lambda: pytest.fail("baseline/disk work before hide validation"))
    assert mod.run_parent(_parent_args(tmp_path)) == 4
    record = json.loads((tmp_path / "parent" / "persistence.json").read_text())
    assert record["verdict"] == "INCONCLUSIVE"
    assert "NS_E2E_HIDE_WINDOW must be 1 or unset" in record["reason"]
