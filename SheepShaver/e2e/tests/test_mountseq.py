"""Offline unit tests for the #194 mount read-SEQUENCE model (sse2e.mountseq).

WHY THIS EXISTS (the #194 need it serves):
    bootvol proves the mount-critical STRUCTURES exist; mountseq proves the .Disk transport
    (shared/disk.cpp DiskPrime) can actually SERVE them - every read the ROM's _MountVol /
    StartBoot path issues must be 512-aligned (else DiskPrime paramErr) and in-bounds (else
    readErr). These tests exercise the whole read-sequence walk against the SAME synthetic HFS
    image the bootvol tests use (offline, no assets, no emulator) plus the two transport guards
    in isolation, and asset-gate one real-9.2.2 cross-check.

WHY THIS WAY (the design choice):
    Reuse the synthetic builder from test_bootvol (raw per-spec bytes, shares no logic with the
    reader) so a served walk is a genuine round-trip signal. The guard tests poke TransportFile
    directly with a mis-aligned and an out-of-bounds read to prove it rejects exactly what
    DiskPrime rejects (disk.cpp:330-331 paramErr, :337-339 readErr) - the poke-immune half.

ALTERNATIVES CONSIDERED AND REJECTED:
    (a) Only assert on the real .dsk - not offline-safe (proprietary assets absent in CI).
    (b) Trust that "structures exist" implies "transport serves them" - false: a structure
        reachable only by a mis-aligned read passes bootvol yet fails DiskPrime on a live mount;
        the whole point of this module is to catch that, so it needs its own tests.

DEPENDENCIES + BLOCKERS: end-to-end "does it mount" is deferred (BLOCKED by #201, the accl park
    upstream of _MountVol); this is the isolated, unit-testable half - "the transport serves
    what the mount will request". PR #211 (https://github.com/khawkins98/NewSheep/pull/211);
    issue #194.
"""

import importlib.util
import os
from pathlib import Path

import pytest

from sse2e import mountseq
from sse2e.mountseq import TransportFile, TransportParamErr, TransportReadErr

# Reuse the synthetic HFS builder + constants from the bootvol tests (no shared logic with the
# reader/transport under test, so agreement is a real signal).
_BOOTVOL_SPEC = importlib.util.spec_from_file_location(
    "e2e_test_bootvol", Path(__file__).with_name("test_bootvol.py")
)
assert _BOOTVOL_SPEC is not None and _BOOTVOL_SPEC.loader is not None
_BOOTVOL_MOD = importlib.util.module_from_spec(_BOOTVOL_SPEC)
_BOOTVOL_SPEC.loader.exec_module(_BOOTVOL_MOD)
build_synthetic_hfs = _BOOTVOL_MOD.build_synthetic_hfs
SYSFOLDER_CNID = _BOOTVOL_MOD.SYSFOLDER_CNID


def _write(tmp_path, name, data):
    p = tmp_path / name
    p.write_bytes(data)
    return str(p)


# ---------------------------------------------------------------------------
# TransportFile guards in isolation (the DiskPrime contract, poke-immune)
# ---------------------------------------------------------------------------
def test_transport_serves_aligned_read(tmp_path):
    p = _write(tmp_path, "flat.bin", b"\xAB" * 4096)
    log = []
    with open(p, "rb") as fh:
        tf = TransportFile(fh, start_byte=0, num_blocks=8, log=log)
        tf.seek(1024)
        data = tf.read(512)
    assert data == b"\xAB" * 512
    assert log[-1].ok and log[-1].position == 1024 and log[-1].length == 512


def test_transport_rejects_misaligned_position(tmp_path):
    # DiskPrime: (position & 0x1ff) => paramErr (disk.cpp:330).
    p = _write(tmp_path, "flat.bin", b"\0" * 4096)
    with open(p, "rb") as fh:
        tf = TransportFile(fh, start_byte=0, num_blocks=8, log=[])
        tf.seek(0x201)                       # 513: not 512-aligned
        with pytest.raises(TransportParamErr):
            tf.read(512)


def test_transport_rejects_misaligned_length(tmp_path):
    # DiskPrime: (length & 0x1ff) => paramErr.
    p = _write(tmp_path, "flat.bin", b"\0" * 4096)
    with open(p, "rb") as fh:
        tf = TransportFile(fh, start_byte=0, num_blocks=8, log=[])
        tf.seek(0)
        with pytest.raises(TransportParamErr):
            tf.read(500)                     # not a 512 multiple


def test_transport_rejects_out_of_bounds(tmp_path):
    # A read extending past the drive's block count => readErr (disk.cpp short read).
    p = _write(tmp_path, "flat.bin", b"\0" * 2048)   # 4 blocks
    with open(p, "rb") as fh:
        tf = TransportFile(fh, start_byte=0, num_blocks=4, log=[])
        tf.seek(2048)                        # starts at EOF
        with pytest.raises(TransportReadErr):
            tf.read(512)


def test_transport_honors_start_byte(tmp_path):
    # DiskPrime validates the VOLUME-RELATIVE position, then preads at start_byte+position.
    # A partition based at byte 512 serves relative offset 0 from absolute byte 512.
    p = _write(tmp_path, "part.bin", b"\x00" * 512 + b"\x5A" * 512)
    log = []
    with open(p, "rb") as fh:
        tf = TransportFile(fh, start_byte=512, num_blocks=2, log=log)
        tf.seek(512)                         # HfsVolume seeks to base+off; base=512 => rel off 0
        data = tf.read(512)
    assert data == b"\x5A" * 512
    assert log[-1].position == 0             # validated the relative offset, not absolute


# ---------------------------------------------------------------------------
# Full mount-read-sequence walk on the synthetic image (offline, no assets)
# ---------------------------------------------------------------------------
def test_synthetic_transport_serves_mount(tmp_path):
    img = _write(tmp_path, "synth9.dsk", build_synthetic_hfs("Synth 9x", "9.2.1", "9.2"))
    seq = mountseq.walk_mount_read_sequence(img)
    assert seq.served, seq.error
    assert seq.error is None
    assert seq.volume_name == "Synth 9x"
    assert seq.blessed_cnid == SYSFOLDER_CNID
    assert seq.system_folder_name == "System Folder"
    assert seq.system_version == "9.2.1"
    assert seq.boot_resource_ids == (1,)
    # Every read the mount reconstruction issued was transport-legal.
    assert seq.all_reads_512_aligned
    assert all(s.ok for s in seq.steps)
    # The named landmark reads are present and in order.
    names = [s.name for s in seq.steps]
    assert names[0].startswith("boot-blocks")
    assert names[1].startswith("MDB")
    assert any(n.startswith("catalog B-tree") for n in names)


def test_synthetic_boot_blocks_read_is_blocks_0_1(tmp_path):
    # Step 1 must be the 1024-byte boot-blocks read at position 0 (logical blocks 0-1).
    img = _write(tmp_path, "synth9.dsk", build_synthetic_hfs())
    seq = mountseq.walk_mount_read_sequence(img)
    bb = seq.steps[0]
    assert bb.position == 0 and bb.length == mountseq.BOOT_BLOCKS_LEN and bb.ok


def test_synthetic_mdb_read_is_block_2(tmp_path):
    # Step 2 must read the MDB at byte 1024 (logical block 2), 512 bytes.
    img = _write(tmp_path, "synth9.dsk", build_synthetic_hfs())
    seq = mountseq.walk_mount_read_sequence(img)
    mdb = next(s for s in seq.steps if s.name.startswith("MDB"))
    assert mdb.position == mountseq.MDB_POSITION and mdb.length == mountseq.MDB_LEN


def test_synthetic_no_boot_block_fails_walk(tmp_path):
    img = _write(tmp_path, "noboot.dsk", build_synthetic_hfs(with_boot_block=False))
    seq = mountseq.walk_mount_read_sequence(img)
    assert not seq.served
    assert "boot blocks" in seq.error


def test_synthetic_unblessed_fails_walk(tmp_path):
    img = _write(tmp_path, "unbl.dsk", build_synthetic_hfs(blessed=False))
    seq = mountseq.walk_mount_read_sequence(img)
    assert not seq.served
    assert "blessed" in seq.error or "drFndrInfo" in seq.error


def test_synthetic_no_boot_resource_fails_walk(tmp_path):
    # Structures reachable, but the System has no loadable 'boot' resource: walk reaches the
    # last step and reports it unserved (StartBoot's next read would find nothing).
    img = _write(tmp_path, "norsrc.dsk", build_synthetic_hfs(with_boot_resource=False))
    seq = mountseq.walk_mount_read_sequence(img)
    assert not seq.served
    assert "boot" in seq.error
    # The reads that DID happen were still all transport-legal.
    assert seq.all_reads_512_aligned


# ---------------------------------------------------------------------------
# Asset-gated cross-check against real Apple bytes (skipped when absent)
# ---------------------------------------------------------------------------
_REAL = "/Users/Shared/macemu/macos922.dsk"


@pytest.mark.skipif(not os.path.exists(_REAL), reason="real 9.2.2 asset not present")
def test_real_macos922_transport_serves_mount():
    # The whole mount read-sequence for the real 9.2.2 volume must be transport-legal: every
    # read 512-aligned + in-bounds, landing on well-formed structures through to the System
    # file's 'boot' resources (measured IDs include 1,2,3).
    seq = mountseq.walk_mount_read_sequence(_REAL)
    assert seq.served, seq.error
    assert seq.volume_name == "Mac OS 9.2.2"
    assert seq.system_version == "9.2.2"
    assert set([1, 2, 3]).issubset(set(seq.boot_resource_ids))
    assert seq.all_reads_512_aligned
    assert all(s.ok for s in seq.steps)
    # Boot blocks + MDB land where the ROM expects (blocks 0-1 then block 2).
    assert seq.steps[0].position == 0 and seq.steps[0].length == 1024
    mdb = next(s for s in seq.steps if s.name.startswith("MDB"))
    assert mdb.position == 1024 and mdb.length == 512
