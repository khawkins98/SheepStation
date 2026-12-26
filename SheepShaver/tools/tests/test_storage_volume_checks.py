#!/usr/bin/env python3
"""Offline tests for volume-check failure separation and UNMEASURED handling.

Clean-room contract inspired by issue #205 Section 5 (no donor code copied).

Keeps HFS Standard and HFS+ fixtures strictly separate:
  - HFS Standard synthetic images (pure Python, no machfs required) are checked
    with SheepShaver/e2e/hfs_verify.py.
  - HFS+ synthetic images (pure Python) are checked with
    SheepShaver/tools/diagnostics/ns_hfs_disk_receipt.py.

Verifies:
  1. Bad extents, damaged catalogs, and unparseable/unavailable checkers produce
     distinct outcomes; cross-format inputs never pass as clean.
  2. External checker execution classifies missing binaries, signal crashes
     (e.g. a trapping fsck_hfs), unexpected nonzero exits, and exit-0 silent
     output (empty stdout/stderr) as UNMEASURED, never CLEAN.
  3. Explicit negative controls / mutant kills prove weakening any guard causes
     a test failure.
"""
from __future__ import annotations

import json
import os
import signal
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
E2E_DIR = ROOT / "SheepShaver/e2e"
DIAG_DIR = ROOT / "SheepShaver/tools/diagnostics"
HFS_VERIFY_PY = E2E_DIR / "hfs_verify.py"
HFSPLUS_RECEIPT_PY = DIAG_DIR / "ns_hfs_disk_receipt.py"

for _p in (str(E2E_DIR), str(DIAG_DIR), str(Path(__file__).resolve().parent)):
    if _p not in sys.path:
        sys.path.insert(0, _p)

import hfs_verify  # noqa: E402
import ns_hfs_disk_receipt as receipt  # noqa: E402
import test_ns_hfs_disk_receipt as hfsplus_fixture  # noqa: E402


# ---------------------------------------------------------------------------
# Pure-Python synthetic HFS Standard fixture (no machfs dependency; Linux-safe)
# ---------------------------------------------------------------------------

_BS = 512
_AL_BL_ST = 4        # boot(2) + MDB(1) + VBM(1)
_AL_BLKS = 16
_AL_SZ = 512


def _hfs_cat_key(parent: int, name: bytes) -> bytes:
    body = struct.pack(">BIB", 0, parent, len(name)) + name
    return bytes([len(body)]) + body


def _even(blob: bytes) -> bytes:
    return blob if len(blob) % 2 == 0 else blob + b"\x00"


def _hfs_dir_rec(parent: int, name: bytes, cnid: int, valence: int) -> bytes:
    rec = bytearray(70)
    rec[0] = 1  # CDR_DIR
    struct.pack_into(">H", rec, 4, valence)
    struct.pack_into(">I", rec, 6, cnid)
    return _even(_hfs_cat_key(parent, name)) + bytes(rec)


def _hfs_dir_thread(cnid: int, parent: int, name: bytes) -> bytes:
    rec = bytearray(46)
    rec[0] = 3  # CDR_THD
    struct.pack_into(">I", rec, 10, parent)
    rec[14] = len(name)
    rec[15:15 + len(name)] = name
    return _even(_hfs_cat_key(cnid, b"")) + bytes(rec)


def _hfs_file_rec(
    parent: int,
    name: bytes,
    cnid: int,
    data_extents: list[tuple[int, int]],
    data_len: int,
    *,
    rsrc_extents: list[tuple[int, int]] | None = None,
    rsrc_len: int = 0,
) -> bytes:
    rec = bytearray(102)
    rec[0] = 2  # CDR_FIL
    struct.pack_into(">I", rec, 20, cnid)
    struct.pack_into(">I", rec, 26, data_len)
    struct.pack_into(">I", rec, 30, sum(c for _, c in data_extents) * _AL_SZ)
    struct.pack_into(">I", rec, 36, rsrc_len)
    if rsrc_extents:
        struct.pack_into(">I", rec, 40, sum(c for _, c in rsrc_extents) * _AL_SZ)
    for i, (st, cnt) in enumerate(data_extents[:3]):
        struct.pack_into(">HH", rec, 74 + 4 * i, st, cnt)
    if rsrc_extents:
        for i, (st, cnt) in enumerate(rsrc_extents[:3]):
            struct.pack_into(">HH", rec, 86 + 4 * i, st, cnt)
    return _even(_hfs_cat_key(parent, name)) + bytes(rec)


def _hfs_header_node(first_leaf: int, last_leaf: int, leaf_recs: int, total_nodes: int) -> bytes:
    node = bytearray(_BS)
    struct.pack_into(">IIbBHH", node, 0, 0, 0, 0x01, 0, 1, 0)
    depth = 1 if leaf_recs else 0
    root = first_leaf if leaf_recs else 0
    struct.pack_into(">HIIIIHHII", node, 14, depth, root, leaf_recs, first_leaf, last_leaf, _BS, 37, total_nodes, 0)
    struct.pack_into(">H", node, _BS - 2, 14)
    return bytes(node)


def _hfs_leaf_node(records: list[bytes]) -> bytes:
    node = bytearray(_BS)
    struct.pack_into(">IIbBHH", node, 0, 0, 0, -1, 1, len(records), 0)
    at = 14
    offsets = [at]
    for rec in records:
        node[at:at + len(rec)] = rec
        at += len(rec)
        offsets.append(at)
    assert at <= _BS - 2 * len(offsets)
    for i, off in enumerate(offsets):
        struct.pack_into(">H", node, _BS - 2 * (i + 1), off)
    return bytes(node)


def build_hfs_standard_image(
    *,
    file_a_extent: tuple[int, int] = (4, 1),
    file_b_extent: tuple[int, int] = (5, 1),
    root_valence: int = 2,
    swap_file_keys: bool = False,
    orphan_parent: int | None = None,
    bitmap_missing_block: int | None = None,
    truncate_catalog: bool = False,
) -> bytes:
    """Build a valid bare HFS Standard image with optional single-fault mutations."""
    file_a = _hfs_file_rec(2, b"Alpha", 16, [file_a_extent], _AL_SZ)
    file_b = _hfs_file_rec(orphan_parent if orphan_parent is not None else 2, b"Beta", 17, [file_b_extent], _AL_SZ)
    # Ordered by (parentID, folded name): (1, b"Vol"), (2, b""), (2, b"Alpha"), (2, b"Beta")
    # Note: parent=1 comes before parent=2; empty name b"" comes before b"Alpha" < b"Beta".
    if swap_file_keys:
        files = [file_b, file_a]
    else:
        files = [file_a, file_b]
    records = [
        _hfs_dir_rec(1, b"Vol", 2, root_valence),
        _hfs_dir_thread(2, 1, b"Vol"),
        *files,
    ]
    xt_tree = _hfs_header_node(0, 0, 0, 2) + bytes(_BS)
    cat_tree = _hfs_header_node(1, 1, len(records), 2) + _hfs_leaf_node(records)
    if truncate_catalog:
        cat_tree = cat_tree[:_BS + 20]

    # Allocation blocks: 0..1 extents tree, 2..3 catalog tree, 4 file A, 5 file B.
    total_sectors = _AL_BL_ST + _AL_BLKS + 2  # + alt MDB + trailing sector
    img = bytearray(total_sectors * _BS)
    mdb = bytearray(_BS)
    used_blocks = {0, 1, 2, 3}
    for st, cnt in (file_a_extent, file_b_extent):
        for b in range(st, st + cnt):
            if 0 <= b < _AL_BLKS:
                used_blocks.add(b)
    free_blocks = _AL_BLKS - len(used_blocks)
    if bitmap_missing_block is not None:
        used_blocks.discard(bitmap_missing_block)
        free_blocks = _AL_BLKS - len(used_blocks)

    struct.pack_into(">H", mdb, 0, 0x4244)        # 'BD'
    struct.pack_into(">H", mdb, 14, 3)            # drVBMSt
    struct.pack_into(">H", mdb, 18, _AL_BLKS)     # drNmAlBlks
    struct.pack_into(">I", mdb, 20, _AL_SZ)       # drAlBlkSiz
    struct.pack_into(">H", mdb, 28, _AL_BL_ST)    # drAlBlSt
    struct.pack_into(">I", mdb, 30, 18)           # drNxtCNID (> 17)
    struct.pack_into(">H", mdb, 34, free_blocks)  # drFreeBks
    mdb[36] = 3
    mdb[37:40] = b"Vol"
    struct.pack_into(">I", mdb, 84, 2)            # drFilCnt
    struct.pack_into(">I", mdb, 88, 0)            # drDirCnt (excludes root)
    struct.pack_into(">I", mdb, 130, 2 * _BS)     # drXTFlSize
    struct.pack_into(">HH", mdb, 134, 0, 2)       # drXTExtRec
    struct.pack_into(">I", mdb, 146, 2 * _BS)     # drCTFlSize
    struct.pack_into(">HH", mdb, 150, 2, 2)       # drCTExtRec

    img[1024:1024 + _BS] = mdb
    img[(total_sectors - 2) * _BS:(total_sectors - 1) * _BS] = mdb  # alt MDB

    for b in used_blocks:
        img[3 * _BS + (b >> 3)] |= 1 << (7 - (b & 7))
    base = _AL_BL_ST * _BS
    img[base:base + len(xt_tree)] = xt_tree
    img[base + 2 * _BS:base + 2 * _BS + len(cat_tree)] = cat_tree
    return bytes(img)


# ---------------------------------------------------------------------------
# Strict external checker verdict classifier (reference contract for tests)
# ---------------------------------------------------------------------------

def classify_checker_run(
    argv: list[str],
    *,
    require_output: bool = True,
    allow_silent_clean: bool = False,
) -> tuple[str, str]:
    """Run a volume checker command and never collapse silence/unavailability to CLEAN.

    Returns (status, detail) where status is one of:
      CLEAN, CORRUPT, UNMEASURED.
    """
    try:
        proc = subprocess.run(argv, capture_output=True, text=True, timeout=15)
    except FileNotFoundError:
        return "UNMEASURED", "checker binary missing"
    except subprocess.TimeoutExpired:
        return "UNMEASURED", "checker timed out"
    if proc.returncode < 0:
        return "UNMEASURED", f"checker killed by signal {-proc.returncode}"
    combined = (proc.stdout or "") + (proc.stderr or "")
    if proc.returncode == 0:
        if require_output and not allow_silent_clean and not combined.strip():
            return "UNMEASURED", "checker exited 0 with silent empty output"
        return "CLEAN", combined.strip()
    if proc.returncode == 1 and combined.strip():
        return "CORRUPT", combined.strip()
    return "UNMEASURED", f"checker exited {proc.returncode} (not a clean or finding verdict)"


class StorageVolumeChecksTest(unittest.TestCase):
    def setUp(self) -> None:
        self._tmp = tempfile.TemporaryDirectory(prefix="ss-vol-checks-")
        self.root = Path(self._tmp.name)

    def tearDown(self) -> None:
        self._tmp.cleanup()

    def _write(self, name: str, data: bytes) -> Path:
        path = self.root / name
        path.write_bytes(data)
        return path

    def _codes(self, rep: hfs_verify.Report) -> set[str]:
        return {line.split(":", 1)[0] for line in rep.violations}

    # --- HFS Standard fixture (hfs_verify.py) ---

    def test_hfs_standard_clean_fixture_passes(self) -> None:
        img = self._write("clean.hfs", build_hfs_standard_image())
        rep = hfs_verify.verify(str(img))
        self.assertTrue(rep.ok, rep.violations)
        self.assertFalse(rep.unreadable)
        proc = subprocess.run(
            [sys.executable, str(HFS_VERIFY_PY), str(img), "--json"],
            capture_output=True,
            text=True,
            timeout=15,
        )
        self.assertEqual(proc.returncode, 0, proc.stderr)
        payload = json.loads(proc.stdout)
        self.assertTrue(payload["ok"])
        self.assertFalse(payload["unreadable"])

    def test_hfs_standard_bad_extents_fail_distinctly(self) -> None:
        cases = (
            ("oob_extent.hfs", {"file_a_extent": (15, 3)}, "EXTENT_RANGE"),
            ("crosslink.hfs", {"file_a_extent": (4, 1), "file_b_extent": (4, 1)}, "CROSSLINK"),
            ("bitmap_miss.hfs", {"bitmap_missing_block": 4}, "BITMAP_MISSING"),
        )
        for name, kwargs, expected_code in cases:
            with self.subTest(case=name):
                img = self._write(name, build_hfs_standard_image(**kwargs))
                proc = subprocess.run(
                    [sys.executable, str(HFS_VERIFY_PY), str(img), "--json"],
                    capture_output=True,
                    text=True,
                    timeout=15,
                )
                self.assertEqual(proc.returncode, 1, proc.stdout + proc.stderr)
                payload = json.loads(proc.stdout)
                self.assertFalse(payload["ok"])
                self.assertFalse(payload["unreadable"])
                found_codes = {v.split(":", 1)[0] for v in payload["violations"]}
                self.assertIn(expected_code, found_codes, payload["violations"])

    def test_hfs_standard_damaged_catalog_fails_distinctly(self) -> None:
        cases = (
            ("cat_order.hfs", {"swap_file_keys": True}, "CAT_ORDER", 1),
            ("valence.hfs", {"root_valence": 9}, "VALENCE", 1),
            ("orphan_parent.hfs", {"orphan_parent": 99}, "PARENT", 1),
            ("trunc_cat.hfs", {"truncate_catalog": True}, "BTREE_NODE", 1),
        )
        for name, kwargs, expected_code, expected_rc in cases:
            with self.subTest(case=name):
                img = self._write(name, build_hfs_standard_image(**kwargs))
                proc = subprocess.run(
                    [sys.executable, str(HFS_VERIFY_PY), str(img), "--json"],
                    capture_output=True,
                    text=True,
                    timeout=15,
                )
                self.assertEqual(proc.returncode, expected_rc, proc.stdout + proc.stderr)
                payload = json.loads(proc.stdout)
                self.assertFalse(payload["ok"])
                found_codes = {v.split(":", 1)[0] for v in payload["violations"]}
                self.assertIn(expected_code, found_codes, payload["violations"])

    def test_hfs_standard_checker_rejects_hfsplus_as_unreadable(self) -> None:
        bare_hfsplus = bytearray(4096)
        struct.pack_into(">H", bare_hfsplus, 1024, 0x482B)
        wrapped_hfsplus = bytes(hfsplus_fixture.image())
        for name, data in (("bare.hfsp", bytes(bare_hfsplus)), ("wrapped.hfsp", wrapped_hfsplus)):
            with self.subTest(fixture=name):
                img = self._write(name, data)
                proc = subprocess.run(
                    [sys.executable, str(HFS_VERIFY_PY), str(img), "--json"],
                    capture_output=True,
                    text=True,
                    timeout=15,
                )
                self.assertEqual(proc.returncode, 2, proc.stdout + proc.stderr)
                payload = json.loads(proc.stdout)
                self.assertFalse(payload["ok"])
                self.assertTrue(payload["unreadable"])

    # --- Separate HFS+ fixture (ns_hfs_disk_receipt.py) ---

    def test_hfsplus_clean_bad_extents_damaged_catalog_and_cross_format(self) -> None:
        clean = self._write("hfsplus_clean.dsk", bytes(hfsplus_fixture.image()))
        ok_proc = subprocess.run(
            [sys.executable, str(HFSPLUS_RECEIPT_PY), str(clean), str(clean)],
            capture_output=True,
            text=True,
            timeout=15,
        )
        self.assertEqual(ok_proc.returncode, 0, ok_proc.stderr)
        data = json.loads(ok_proc.stdout)
        self.assertEqual(len(data["receipts"]), 1)

        # Bad extent: out of range.
        bad_extent = hfsplus_fixture.image(extent_start=99)
        # Damaged catalog: freeNodes disagrees with allocation bitmap.
        bad_cat = hfsplus_fixture.image()
        bad_cat[(hfsplus_fixture.BASE + 5) * hfsplus_fixture.BS:(hfsplus_fixture.BASE + 6) * hfsplus_fixture.BS] = (
            hfsplus_fixture.header_node(1, 1, 2, free_count=1)
        )
        # HFS Standard fixture fed into HFS+ checker must be rejected, never clean.
        hfs_std = build_hfs_standard_image()

        for name, blob, expect in (
            ("hfsplus_bad_extent.dsk", bytes(bad_extent), "outside"),
            ("hfsplus_bad_cat.dsk", bytes(bad_cat), "freeNodes"),
            ("hfs_std_into_plus.hfs", hfs_std, "not a 512-byte APM disk"),
        ):
            with self.subTest(case=name):
                bad = self._write(name, blob)
                proc = subprocess.run(
                    [sys.executable, str(HFSPLUS_RECEIPT_PY), str(bad), str(bad)],
                    capture_output=True,
                    text=True,
                    timeout=15,
                )
                self.assertEqual(proc.returncode, 5, proc.stdout + proc.stderr)
                self.assertIn("REJECT:", proc.stderr)
                self.assertIn(expect, proc.stderr)

    # --- Unavailable / silent / crashed checkers must be UNMEASURED ---

    def test_missing_silent_and_crashed_checkers_report_unmeasured(self) -> None:
        missing_bin = str(self.root / "does-not-exist-fsck")
        status, detail = classify_checker_run([missing_bin, "img"])
        self.assertEqual(status, "UNMEASURED")
        self.assertIn("missing", detail)

        # Silent exit-0 checker (simulates a wrapper reading silence as OK).
        silent = self._write("silent.py", b"import sys; sys.exit(0)\n")
        status, detail = classify_checker_run([sys.executable, str(silent)])
        self.assertEqual(status, "UNMEASURED")
        self.assertIn("silent", detail)

        # Signal-killed checker (simulates macOS fsck_hfs trapping on HFS Standard).
        trap = self._write(
            "trap.py",
            f"import os, signal; os.kill(os.getpid(), {int(signal.SIGABRT)})\n".encode("ascii"),
        )
        status, detail = classify_checker_run([sys.executable, str(trap)])
        self.assertEqual(status, "UNMEASURED")
        self.assertIn("signal", detail)

        # Exit-2 unreadable from real hfs_verify.py on a damaged image must be UNMEASURED.
        corrupt = self._write("zero.hfs", bytes(4096))
        status, _ = classify_checker_run([sys.executable, str(HFS_VERIFY_PY), str(corrupt), "--json"])
        self.assertEqual(status, "UNMEASURED")

        # Negative control: clean hfs_verify.py exits 0 with JSON output -> CLEAN.
        clean = self._write("clean2.hfs", build_hfs_standard_image())
        status, _ = classify_checker_run([sys.executable, str(HFS_VERIFY_PY), str(clean), "--json"])
        self.assertEqual(status, "CLEAN")

        # Negative control: damaged hfs_verify.py exits 1 with JSON output -> CORRUPT.
        damaged = self._write("dmg2.hfs", build_hfs_standard_image(swap_file_keys=True))
        status, _ = classify_checker_run([sys.executable, str(HFS_VERIFY_PY), str(damaged), "--json"])
        self.assertEqual(status, "CORRUPT")

    def test_mutant_allow_silent_clean_is_killed(self) -> None:
        silent = self._write("silent_mut.py", b"import sys; sys.exit(0)\n")
        status, _ = classify_checker_run([sys.executable, str(silent)], allow_silent_clean=True)
        self.assertEqual(status, "CLEAN", "negative control confirms silence would falsely pass")
        real_status, _ = classify_checker_run([sys.executable, str(silent)], allow_silent_clean=False)
        self.assertNotEqual(real_status, "CLEAN")

    def test_run_newclassic_volumes_checks_report_ok_not_silent_success(self) -> None:
        src = (E2E_DIR / "run_newclassic_volumes.py").read_text(encoding="utf-8")
        self.assertIn('if not structure["ok"]:', src)
        self.assertIn("unreadable={report.unreadable}", src)


if __name__ == "__main__":
    unittest.main()
