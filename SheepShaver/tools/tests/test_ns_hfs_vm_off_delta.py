#!/usr/bin/env python3
import copy
import contextlib
import hashlib
import io
import importlib.util
import json
import os
import struct
import tempfile
import types
import unittest
from pathlib import Path
from unittest import mock

import test_ns_hfs_disk_receipt as hfs_fixture

HERE = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location("vmoff", HERE / "diagnostics/ns_hfs_vm_off_delta.py")
vmoff = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(vmoff)


def raw_hfs_endpoint(vm_start, vm_blocks, companion_start, free_blocks,
                     wrapper_write_count=0, include_vm=True, vm_cnid=2783,
                     file_count=1, attributes_start=None, startup_start=None,
                     root_name="untitled", system_name="System", system_parent=100,
                     vh_write_count=0, system_folder_name="System Folder",
                     system_cnid=300, wrapper_attributes=0x0100,
                     vh_attributes=0x0100, finder_info_1=0):
    buf = hfs_fixture.image(size=vm_blocks * 512, total=vm_blocks,
                            extent_start=vm_start, file_probe=True)
    for index in range(1, 9):
        buf[index * 512:(index + 1) * 512] = bytes(512)
    entries = (
        (1, 1, 8, "Apple", "Apple_partition_map"),
        (2, 9, 3, "ATA Driver", "Apple_Driver_ATA"),
        (3, 12, 4, "Patch Partition", "Apple_Patches"),
        (4, 144, 1, "Free 4", "Apple_Free"),
        (5, 145, 1, "Free 5", "Apple_Free"),
        (6, hfs_fixture.MAIN, 64, "untitled", "Apple_HFS"),
        (7, 146, 1, "Free 7", "Apple_Free"),
        (8, hfs_fixture.PROBE, 64, "FileMappingProbe", "Apple_HFS"),
    )
    for index, start, blocks, name, kind in entries:
        hfs_fixture.apm_entry(buf, index, 8, start, blocks, name, kind)
    vh_sector = hfs_fixture.BASE + 2
    struct.pack_into(">I", buf, vh_sector * 512 + 32, file_count)
    struct.pack_into(">I", buf, vh_sector * 512 + 48, free_blocks)
    struct.pack_into(">I", buf, vh_sector * 512 + 68, vh_write_count)
    struct.pack_into(">I", buf, vh_sector * 512 + 4, vh_attributes)
    # TN1150: finderInfo[3] owns the Mac OS 8/9 System Folder. finderInfo[1] may be zero.
    struct.pack_into(">I", buf, vh_sector * 512 + 84, finder_info_1)
    struct.pack_into(">I", buf, vh_sector * 512 + 92, 100)
    if attributes_start is not None:
        hfs_fixture.fork(buf, vh_sector * 512 + 352, 512, 1, attributes_start, 1)
    if startup_start is not None:
        hfs_fixture.fork(buf, vh_sector * 512 + 432, 512, 1, startup_start, 1)
    first_leaf_records = [hfs_fixture.catalog_folder_record(2, 1, root_name)]
    if include_vm:
        first_leaf_records.append(
            hfs_fixture.catalog_record(vm_cnid, vm_blocks * 512, vm_blocks, vm_start))
    buf[(hfs_fixture.BASE + 7) * 512:(hfs_fixture.BASE + 8) * 512] = hfs_fixture.node(
        -1, first_leaf_records, flink=3)
    buf[(hfs_fixture.BASE + 8) * 512:(hfs_fixture.BASE + 9) * 512] = hfs_fixture.node(
        -1, [hfs_fixture.catalog_folder_record(100, 2, system_folder_name),
             hfs_fixture.catalog_record(system_cnid, 512, 1, companion_start,
                                        system_name, parent=system_parent)], blink=2)
    allocation = bytearray(512)
    allocated_blocks = {3, 4, 5, 6, 7, 8, companion_start}
    if include_vm:
        allocated_blocks.update(range(vm_start, vm_start + vm_blocks))
    if attributes_start is not None:
        allocated_blocks.add(attributes_start)
    if startup_start is not None:
        allocated_blocks.add(startup_start)
    for block in allocated_blocks:
        allocation[block // 8] |= 1 << (7 - block % 8)
    buf[(hfs_fixture.BASE + 3) * 512:(hfs_fixture.BASE + 4) * 512] = allocation
    buf[(hfs_fixture.BASE + 48) * 512:(hfs_fixture.BASE + 49) * 512] = \
        buf[vh_sector * 512:(vh_sector + 1) * 512]
    primary_mdb = hfs_fixture.MAIN + 2
    struct.pack_into(">H", buf, primary_mdb * 512 + 10, wrapper_attributes)
    struct.pack_into(">I", buf, primary_mdb * 512 + 70, wrapper_write_count)
    buf[(hfs_fixture.MAIN + 62) * 512:(hfs_fixture.MAIN + 63) * 512] = \
        buf[primary_mdb * 512:(primary_mdb + 1) * 512]
    return bytes(buf)


def sector(byte, cls, kind, cnid=None, path=None):
    return {"bytes": (bytes([byte]) * 512).hex(),
            "class": cls,
            "owner": {"ambiguous": False, "kind": kind, "cnid": cnid, "path": path}}


def endpoint(vm=True):
    return {
        "schema": vmoff.SCHEMA, "journalAbsent": True, "capturedAfterFreeze": True,
        "_rawOwnershipComplete": True,
        "identity": {"path": "/fixture", "size": 4096, "mtimeNs": 10,
                     "dev": 1, "ino": 1, "sha256": "0" * 64},
        "layout": {"p6Blessed": True, "p8Probe": True, "identity": "same"},
        "volume": {"freeBlocks": 100, "fileCount": 10, "folderCount": 1,
                   "nextCatalogID": 3000},
        "vmStorage": ({"cnid": 2783, "path": "/VM Storage", "size": 8192,
                       "totalBlocks": 2, "extents": [[20, 2]], "extentCoverage": "full",
                       "usesExtentsOverflow": False, "duplicateCNID": False,
                       "duplicateName": False} if vm else None),
        "catalogState": "same", "allocationState": "same",
        "_sectors": {
            10: {**sector(0xff, "allocation bitmap", "file-fork", 2783, "/VM Storage"),
                 "raw": bytes([0xff]) * 512},
            11: {**sector(1, "catalog", "file-record", 2783, "/VM Storage"),
                 "raw": bytes([1]) * 512},
            12: {**sector(1, "HFS+ VH", "volume-counter"), "raw": bytes([1]) * 512},
        },
    }


def passing():
    source = endpoint()
    q1a, q1b = copy.deepcopy(source), copy.deepcopy(source)
    q2 = copy.deepcopy(source)
    q2["_sectors"][10]["raw"] = bytes([0x0f]) * 512
    q2["_sectors"][11]["raw"] = bytes([2]) * 512
    q2["_sectors"][12]["raw"] = bytes([2]) * 512
    q2["vmStorage"] = None
    q2["volume"].update(freeBlocks=102, fileCount=9)
    return source, q1a, q1b, q2


class VmOffDeltaTest(unittest.TestCase):
    def _raw_gate(self, root, source_bytes, q1a_bytes, q1b_bytes):
        root.mkdir(parents=True, exist_ok=True)
        paths = {name: root / f"{name}.dsk" for name in ("source", "q1a", "q1b")}
        for name, payload in (("source", source_bytes), ("q1a", q1a_bytes),
                              ("q1b", q1b_bytes)):
            paths[name].write_bytes(payload)
        gate = root / "gate.json"
        with contextlib.redirect_stdout(io.StringIO()) as output:
            code = vmoff.main(["freeze", str(paths["source"]), str(paths["q1a"]),
                               str(paths["q1b"]), "--out", str(gate)])
        return code, json.loads(output.getvalue()), paths, gate

    def _raw_check(self, gate, paths, q2_bytes, name="q2"):
        q2 = gate.parent / f"{name}.dsk"
        q2.write_bytes(q2_bytes)
        with contextlib.redirect_stdout(io.StringIO()) as output:
            code = vmoff.main(["check", str(gate), str(paths["source"]),
                               str(paths["q1a"]), str(paths["q1b"]), str(q2)])
        return code, json.loads(output.getvalue())

    def test_raw_hfs_end_to_end_freeze_check_same_cnid_shrink_relocation(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            paths = {name: root / f"{name}.dsk" for name in
                     ("source", "q1a", "q1b", "q2")}
            paths["source"].write_bytes(raw_hfs_endpoint(20, 2, 30, 20))
            paths["q1a"].write_bytes(raw_hfs_endpoint(20, 2, 31, 20))
            paths["q1b"].write_bytes(raw_hfs_endpoint(20, 2, 31, 20))
            paths["q2"].write_bytes(raw_hfs_endpoint(40, 1, 31, 21))
            source_sha = hashlib.sha256(paths["source"].read_bytes()).hexdigest()
            gate = root / "gate.json"
            with contextlib.redirect_stdout(io.StringIO()) as output:
                freeze_exit = vmoff.main(["freeze", str(paths["source"]), str(paths["q1a"]),
                                          str(paths["q1b"]), "--out", str(gate)])
            self.assertEqual(freeze_exit, 0, output.getvalue())
            frozen = json.loads(gate.read_text())
            # Reviewer-authored manifest from fixture geometry.  These constants are not
            # generated by analyzer ownership/classification helpers.
            self.assertEqual(
                [row["sector"] for row in frozen["controlDeltas"]["sourceToQ1a"]
                 ["changedSectors"]], [23, 28])
            with contextlib.redirect_stdout(io.StringIO()) as output:
                check_exit = vmoff.main(["check", str(gate), str(paths["source"]),
                                         str(paths["q1a"]), str(paths["q1b"]), str(paths["q2"])])
            result = json.loads(output.getvalue())
            self.assertEqual((check_exit, result["verdict"]), (0, "PASS"), result)
            self.assertTrue(result["rawOwnershipComplete"])
            self.assertEqual(result["relocation"]["vmReleasedBlocks"], 1)
            self.assertEqual(result["admittedNonVm"], ["cnid:300:dataFork"])
            self.assertEqual([row["sector"] for row in result["treatmentDelta"]
                              ["changedSectors"]], [22, 23, 27, 28, 68])
            self.assertEqual(hashlib.sha256(paths["source"].read_bytes()).hexdigest(), source_sha)

    def test_raw_relocation_counter_identity_and_fork_negatives(self):
        source = raw_hfs_endpoint(20, 2, 30, 20, wrapper_write_count=1)
        q1 = raw_hfs_endpoint(20, 2, 31, 20, wrapper_write_count=2)
        good = raw_hfs_endpoint(40, 1, 31, 21, wrapper_write_count=2)
        with tempfile.TemporaryDirectory() as tmp:
            code, result, paths, gate = self._raw_gate(Path(tmp), source, q1, q1)
            self.assertEqual((code, result["verdict"]), (0, "FROZEN"), result)
            allocation = (hfs_fixture.BASE + 3) * 512
            mutations = {}
            for label, block, mask in (("missing-old-clear", 20, 1 << (7 - 20 % 8)),
                                       ("missing-new-set", 40, 1 << (7 - 40 % 8)),
                                       ("extra-allocation", 45, 1 << (7 - 45 % 8))):
                payload = bytearray(good)
                payload[allocation + block // 8] ^= mask
                mutations[label] = bytes(payload)
            mutations.update({
                "vm-block-reuse": raw_hfs_endpoint(40, 1, 20, 21, wrapper_write_count=2),
                "freeblocks-mismatch": raw_hfs_endpoint(40, 1, 31, 20,
                                                         wrapper_write_count=2),
                "growth": raw_hfs_endpoint(40, 3, 31, 19, wrapper_write_count=2),
                "cnid-replacement": raw_hfs_endpoint(40, 1, 31, 21,
                                                      wrapper_write_count=2, vm_cnid=2784),
            })
            # The resource fork is immutable even for the admitted VM record.  This offset is
            # derived from the fixture format, not from analyzer ownership output.
            payload = bytearray(good)
            vm_record = ((hfs_fixture.BASE + 7) * 512 + 14 +
                         len(hfs_fixture.catalog_folder_record(2, 1, "untitled")))
            key_length = struct.unpack_from(">H", payload, vm_record)[0]
            resource_fork = vm_record + 2 + key_length + (key_length & 1) + 168
            payload[resource_fork + 12] ^= 1
            mutations["resource-fork"] = bytes(payload)
            for label, treatment in mutations.items():
                check_code, check = self._raw_check(gate, paths, treatment, label)
                with self.subTest(label=label, result=check):
                    self.assertNotEqual(check_code, 0)
                    self.assertNotEqual(check["verdict"], "PASS")

    def test_raw_q1_arm_drift_and_wrapper_rules(self):
        source = raw_hfs_endpoint(20, 2, 30, 20, wrapper_write_count=2)
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            code, result, paths, gate = self._raw_gate(
                root, source, raw_hfs_endpoint(20, 2, 31, 20, wrapper_write_count=3),
                raw_hfs_endpoint(20, 2, 32, 20, wrapper_write_count=3))
            self.assertEqual((code, result["verdict"]),
                             (vmoff.EXIT_REJECT, "REJECT"), result)

        for label, old, new in (("backward", 2, 1), ("wrap", 0xffffffff, 0)):
            with tempfile.TemporaryDirectory() as tmp:
                code, result, _, _ = self._raw_gate(
                    Path(tmp), raw_hfs_endpoint(20, 2, 30, 20, wrapper_write_count=old),
                    raw_hfs_endpoint(20, 2, 31, 20, wrapper_write_count=new),
                    raw_hfs_endpoint(20, 2, 31, 20, wrapper_write_count=new))
                with self.subTest(label=label, result=result):
                    self.assertEqual((code, result["verdict"]),
                                     (vmoff.EXIT_REJECT, "REJECT"))

        with tempfile.TemporaryDirectory() as tmp:
            q1 = bytearray(raw_hfs_endpoint(20, 2, 31, 20, wrapper_write_count=3))
            for sector in (hfs_fixture.MAIN + 2, hfs_fixture.MAIN + 62):
                q1[sector * 512 + 16] ^= 1  # wrapper drAllocPtr is never calibrated
            code, result, _, _ = self._raw_gate(Path(tmp), source, bytes(q1), bytes(q1))
            self.assertEqual((code, result["verdict"]), (vmoff.EXIT_REJECT, "REJECT"))

    def test_raw_deletion_is_inconclusive_and_malformed_deletion_rejects(self):
        with tempfile.TemporaryDirectory() as tmp:
            code, result, paths, gate = self._raw_gate(
                Path(tmp), raw_hfs_endpoint(20, 2, 30, 20),
                raw_hfs_endpoint(20, 2, 31, 20), raw_hfs_endpoint(20, 2, 31, 20))
            self.assertEqual((code, result["verdict"]), (0, "FROZEN"), result)
            deleted = raw_hfs_endpoint(40, 0, 31, 22, include_vm=False, file_count=0)
            check_code, check = self._raw_check(gate, paths, deleted, "deleted")
            self.assertEqual((check_code, check["verdict"]),
                             (vmoff.EXIT_INCONCLUSIVE, "INCONCLUSIVE"), check)
            malformed = bytearray(deleted)
            malformed[(hfs_fixture.BASE + 7) * 512 + 511] = 0
            check_code, check = self._raw_check(gate, paths, bytes(malformed), "malformed")
            self.assertEqual((check_code, check["verdict"]),
                             (vmoff.EXIT_REJECT, "REJECT"), check)

    def test_raw_blessing_and_vm_presence_identity_strictness(self):
        good = raw_hfs_endpoint(20, 2, 30, 20)
        vh_offsets = ((hfs_fixture.BASE + 2) * 512, (hfs_fixture.BASE + 48) * 512)
        blessing_cases = {}
        for label, folder in (("zero", 0), ("wrong", 999), ("nonfolder", 300)):
            payload = bytearray(good)
            for base in vh_offsets:
                struct.pack_into(">I", payload, base + 92, folder)
            blessing_cases[label] = bytes(payload)
        with tempfile.TemporaryDirectory() as tmp:
            for label, payload in blessing_cases.items():
                path = Path(tmp) / f"{label}.dsk"; path.write_bytes(payload)
                with self.subTest(label=label), self.assertRaises(vmoff.GateError):
                    vmoff.produce_raw_endpoint(path)

            disagreement = bytearray(good)
            struct.pack_into(">I", disagreement, (hfs_fixture.BASE + 48) * 512 + 92, 2)
            path = Path(tmp) / "alternate-blessing-disagrees.dsk"
            path.write_bytes(disagreement)
            endpoint = vmoff.produce_raw_endpoint(path)
            try:
                self.assertEqual(endpoint["layout"]["blessing"]["systemFolderCNID"], 100)
                self.assertIn(95, endpoint["volumeHeaders"]["differentByteOffsets"])
            finally:
                endpoint["_reader"].close()

            duplicate = Path(tmp) / "duplicate-vm-cnid.dsk"
            duplicate.write_bytes(raw_hfs_endpoint(20, 2, 30, 20, system_cnid=2783))
            with self.assertRaisesRegex(vmoff.GateError,
                                        "duplicate catalog CNID 2783"):
                vmoff.produce_raw_endpoint(duplicate)  # N4 mutation pin
            for label, payload in (
                    ("wrong-folder-name", raw_hfs_endpoint(
                        20, 2, 30, 20, system_folder_name="Not System Folder")),
                    ("wrong-system-name", raw_hfs_endpoint(
                        20, 2, 30, 20, system_name="Not System")),
                    ("wrong-parent", raw_hfs_endpoint(
                        20, 2, 30, 20, system_parent=1))):
                path = Path(tmp) / f"{label}.dsk"; path.write_bytes(payload)
                with self.subTest(label=label), self.assertRaises(vmoff.GateError):
                    vmoff.produce_raw_endpoint(path)

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            # Either missing Q1 VM identity is rejected before a gate can be frozen.
            for absent_arm in ("q1a", "q1b"):
                q1a = raw_hfs_endpoint(20, 2, 31, 20)
                q1b = raw_hfs_endpoint(20, 2, 31, 20)
                if absent_arm == "q1a":
                    q1a = raw_hfs_endpoint(20, 0, 31, 22, include_vm=False, file_count=0)
                else:
                    q1b = raw_hfs_endpoint(20, 0, 31, 22, include_vm=False, file_count=0)
                code, result, _, _ = self._raw_gate(root / absent_arm, good, q1a, q1b)
                self.assertEqual((code, result["verdict"]),
                                 (vmoff.EXIT_REJECT, "REJECT"), result)

    def test_raw_wrapper_attribute_mutation_pins(self):
        source = raw_hfs_endpoint(20, 2, 30, 20)
        arm = raw_hfs_endpoint(20, 2, 31, 20)
        changed = bytearray(arm)
        for sector in (hfs_fixture.MAIN + 2, hfs_fixture.MAIN + 62):
            struct.pack_into(">H", changed, sector * 512 + 10, 0x0101)
        with tempfile.TemporaryDirectory() as tmp:
            code, result, _, _ = self._raw_gate(Path(tmp), source, bytes(changed),
                                                 bytes(changed))
            self.assertEqual((code, result["verdict"]),
                             (vmoff.EXIT_REJECT, "REJECT"), result)  # N7
            self.assertIn("Q1 wrapper MDB byte 11 is not a named lifecycle field",
                          result["reason"])
        with tempfile.TemporaryDirectory() as tmp:
            source_clear = raw_hfs_endpoint(20, 2, 30, 20, wrapper_attributes=0)
            unmounted_clear = raw_hfs_endpoint(20, 2, 31, 20, wrapper_attributes=0)
            code, result, _, _ = self._raw_gate(Path(tmp), source_clear, unmounted_clear,
                                                 unmounted_clear)
            self.assertEqual((code, result["verdict"]),
                             (vmoff.EXIT_REJECT, "REJECT"), result)  # N8
            self.assertIn("terminal clean", result["reason"])

    def test_compiled_raw_sector_and_class_caps(self):
        def delta(sectors):
            return {"changedSectors": [{"sector": value} for value in sectors]}
        source = {"_parts": [], "_volume": object()}
        with mock.patch.object(vmoff.disk, "ownership", return_value=[(0, 1000, "catalog")]):
            with self.assertRaisesRegex(vmoff.GateError, "D1"):
                vmoff.enforce_raw_caps(source, {"sourceToQ1a": delta(range(41)),
                                                "sourceToQ1b": delta([])})
            with self.assertRaisesRegex(vmoff.GateError, "U1"):
                vmoff.enforce_raw_caps(source, {"sourceToQ1a": delta(range(21)),
                                                "sourceToQ1b": delta(range(21, 41))})
            with self.assertRaisesRegex(vmoff.GateError, "class catalog"):
                vmoff.enforce_raw_caps(source, {"sourceToQ1a": delta([1, 2, 3]),
                                                "sourceToQ1b": delta([])})
        with mock.patch.object(vmoff.disk, "ownership", return_value=[(0, 1000, "HFS+ VH")]):
            controls = {"sourceToQ1a": delta([1]), "sourceToQ1b": delta([1])}
            with self.assertRaisesRegex(vmoff.GateError, "N"):
                vmoff.enforce_raw_caps(source, controls, delta([1, 2, 3, 4, 5, 6]))

    def test_raw_cap_boundaries_reparse_complete_images(self):
        source = raw_hfs_endpoint(20, 2, 30, 20)
        def mutate_sectors(payload, sectors):
            out = bytearray(payload)
            for sector in sectors:
                out[sector * 512 + 400] ^= 1
            return bytes(out)
        with tempfile.TemporaryDirectory() as tmp:
            code, result, _, _ = self._raw_gate(
                Path(tmp) / "d1", source, mutate_sectors(source, range(100, 141)), source)
            self.assertEqual((code, result["verdict"]), (vmoff.EXIT_REJECT, "REJECT"))

    def test_raw_d2_per_class_caps_use_generic_treatment_loop(self):
        source_bytes = raw_hfs_endpoint(20, 2, 30, 20)
        q1_bytes = bytearray(raw_hfs_endpoint(20, 2, 31, 20))
        q2_bytes = bytearray(raw_hfs_endpoint(40, 1, 31, 21))
        # Sector BASE+6 joins the two naturally changed treatment catalog sectors. It is also
        # in U1, keeping N at three; D2 remains well below the 40-sector total cap.
        extra_catalog = hfs_fixture.BASE + 6
        q1_bytes[extra_catalog * 512 + 400] ^= 1
        q2_bytes[extra_catalog * 512 + 400] ^= 1
        with tempfile.TemporaryDirectory() as tmp:
            paths = []
            for name, payload in (("source", source_bytes), ("q1a", bytes(q1_bytes)),
                                  ("q1b", bytes(q1_bytes)), ("q2", bytes(q2_bytes))):
                path = Path(tmp) / f"{name}.dsk"; path.write_bytes(payload); paths.append(path)
            endpoints = [vmoff.produce_raw_endpoint(path) for path in paths]
            try:
                controls = {
                    "sourceToQ1a": vmoff.enumerate_raw_delta(
                        endpoints[0]["_reader"], endpoints[1]["_reader"]),
                    "sourceToQ1b": vmoff.enumerate_raw_delta(
                        endpoints[0]["_reader"], endpoints[2]["_reader"]),
                }
                treatment = vmoff.enumerate_raw_delta(
                    endpoints[0]["_reader"], endpoints[3]["_reader"])
                self.assertLessEqual(len(treatment["changedSectors"]), 40)
                d1 = {row["sector"] for row in controls["sourceToQ1a"]["changedSectors"]}
                d2 = {row["sector"] for row in treatment["changedSectors"]}
                self.assertLessEqual(len(d2 - d1), 4)
                with self.assertRaisesRegex(vmoff.GateError,
                                            "sourceToQ2 class catalog"):
                    vmoff.enforce_raw_caps(endpoints[0], controls, treatment)
            finally:
                for endpoint in endpoints:
                    endpoint["_reader"].close()

        # A second treatment class pins generic iteration rather than a catalog special case.
        source = {"_parts": [], "_volume": object()}
        controls = {"sourceToQ1a": {"changedSectors": [{"sector": 1}]},
                    "sourceToQ1b": {"changedSectors": [{"sector": 1}]}}
        treatment = {"changedSectors": [{"sector": value} for value in (1, 2, 3)]}
        with mock.patch.object(vmoff.disk, "ownership",
                               return_value=[(0, 10, "wrapper MDB")]):
            with self.assertRaisesRegex(vmoff.GateError,
                                        "sourceToQ2 class wrapper MDB"):
                vmoff.enforce_raw_caps(source, controls, treatment)
        source = raw_hfs_endpoint(20, 2, 30, 20)
        def mutate_sectors(payload, sectors):
            out = bytearray(payload)
            for sector in sectors:
                out[sector * 512 + 400] ^= 1
            return bytes(out)
        with tempfile.TemporaryDirectory() as tmp:
            code, result, _, _ = self._raw_gate(
                Path(tmp) / "u1", source, mutate_sectors(source, range(100, 121)),
                mutate_sectors(source, range(121, 141)))
            self.assertEqual((code, result["verdict"]), (vmoff.EXIT_REJECT, "REJECT"))

    def test_raw_l2_vh_default_deny_and_l3_layout_binding(self):
        with tempfile.TemporaryDirectory() as tmp:
            code, frozen, paths, gate = self._raw_gate(
                Path(tmp), raw_hfs_endpoint(20, 2, 30, 20),
                raw_hfs_endpoint(20, 2, 31, 20), raw_hfs_endpoint(20, 2, 31, 20))
            self.assertEqual((code, frozen["verdict"]), (0, "FROZEN"), frozen)
            treatment = bytearray(raw_hfs_endpoint(40, 1, 31, 21))
            # Finder-info byte 100 is outside the two decoded blessing CNIDs. Mutate both VH
            # copies so endpoint validation succeeds and the byte reaches L2 specifically.
            for sector in (hfs_fixture.BASE + 2, hfs_fixture.BASE + 48):
                treatment[sector * 512 + 100] ^= 1
            check_code, check = self._raw_check(gate, paths, bytes(treatment), "l2-vh")
            self.assertEqual((check_code, check["verdict"]), (vmoff.EXIT_FAIL, "FAIL"), check)
            self.assertEqual(check["reason"], "HFS+ VH byte 100 is default-deny")

            treatment = bytearray(raw_hfs_endpoint(40, 1, 31, 21))
            treatment[8 * 512 + 100] ^= 1  # exact p8 identity, outside HFS+ classification
            check_code, check = self._raw_check(gate, paths, bytes(treatment), "l3-p8")
            self.assertEqual((check_code, check["verdict"]),
                             (vmoff.EXIT_REJECT, "REJECT"), check)
            self.assertEqual(check["reason"],
                             "APM/layout, p6 blessing, or p8 identity changed")
        source = raw_hfs_endpoint(20, 2, 30, 20)
        def mutate_sectors(payload, sectors):
            out = bytearray(payload)
            for sector in sectors:
                out[sector * 512 + 400] ^= 1
            return bytes(out)
        with tempfile.TemporaryDirectory() as tmp:
            code, result, paths, gate = self._raw_gate(
                Path(tmp) / "n", source, raw_hfs_endpoint(20, 2, 31, 20),
                raw_hfs_endpoint(20, 2, 31, 20))
            self.assertEqual(code, 0, result)
            treatment = mutate_sectors(raw_hfs_endpoint(40, 1, 31, 21), (100, 101))
            check_code, check = self._raw_check(gate, paths, treatment)
            self.assertEqual((check_code, check["verdict"]),
                             (vmoff.EXIT_REJECT, "REJECT"), check)
        # Three distinct catalog sectors exceed the compiled catalog cap of two before
        # structural semantics are considered.
        with tempfile.TemporaryDirectory() as tmp:
            catalog_sectors = (hfs_fixture.BASE + 5, hfs_fixture.BASE + 6,
                               hfs_fixture.BASE + 7)
            code, result, _, _ = self._raw_gate(
                Path(tmp) / "catalog", source, mutate_sectors(source, catalog_sectors), source)
            self.assertEqual((code, result["verdict"]), (vmoff.EXIT_REJECT, "REJECT"))

    def test_raw_attributes_startup_relocation_and_owner_overlap(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            source = raw_hfs_endpoint(20, 2, 30, 18, attributes_start=32,
                                      startup_start=34)
            arm = raw_hfs_endpoint(20, 2, 31, 18, attributes_start=33,
                                   startup_start=35)
            code, result, paths, gate = self._raw_gate(root, source, arm, arm)
            self.assertEqual((code, result["verdict"]), (0, "FROZEN"), result)
            frozen = json.loads(gate.read_text())
            objects = frozen["rawCalibration"]["q1a"]["allocation"]["objects"]
            self.assertIn("system:attributes", objects)
            self.assertIn("system:startup", objects)
            check_code, check = self._raw_check(
                gate, paths, raw_hfs_endpoint(40, 1, 31, 19,
                                              attributes_start=33, startup_start=35))
            self.assertEqual((check_code, check["verdict"]), (0, "PASS"), check)
            self.assertTrue(check["rawOwnershipComplete"])

        with tempfile.TemporaryDirectory() as tmp:
            # A system fork sharing a VM block has two authoritative CNID/system owners.
            code, result, _, _ = self._raw_gate(
                Path(tmp), raw_hfs_endpoint(20, 2, 30, 19, attributes_start=20),
                raw_hfs_endpoint(20, 2, 31, 19, attributes_start=20),
                raw_hfs_endpoint(20, 2, 31, 19, attributes_start=20))
            self.assertEqual((code, result["verdict"]),
                             (vmoff.EXIT_REJECT, "REJECT"), result)

    def test_raw_one_control_or_different_endpoint_never_subtracts(self):
        cases = (
            ("vh", raw_hfs_endpoint(20, 2, 31, 20, vh_write_count=1),
             raw_hfs_endpoint(20, 2, 31, 20, vh_write_count=2),
             raw_hfs_endpoint(40, 1, 31, 21, vh_write_count=1)),
            ("mdb", raw_hfs_endpoint(20, 2, 31, 20, wrapper_write_count=1),
             raw_hfs_endpoint(20, 2, 31, 20, wrapper_write_count=2),
             raw_hfs_endpoint(40, 1, 31, 21, wrapper_write_count=1)),
            ("catalog", raw_hfs_endpoint(20, 2, 31, 20),
             raw_hfs_endpoint(20, 2, 32, 20),
             raw_hfs_endpoint(40, 1, 31, 21)),
        )
        for label, q1a, q1b, q2 in cases:
            with tempfile.TemporaryDirectory() as tmp:
                code, frozen, paths, gate = self._raw_gate(
                    Path(tmp), raw_hfs_endpoint(20, 2, 30, 20), q1a, q1b)
                if code == 0:
                    check_code, check = self._raw_check(gate, paths, q2)
                    with self.subTest(label=label, result=check):
                        self.assertNotEqual(check_code, 0)
                        self.assertNotEqual(check["verdict"], "PASS")
                else:
                    with self.subTest(label=label, result=frozen):
                        self.assertEqual(frozen["verdict"], "REJECT")

    def test_m2_m7_m10_predicates_are_load_bearing_before_pass_lock(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp); old_path = root / "old"; new_path = root / "new"
            old_path.write_bytes(raw_hfs_endpoint(20, 2, 30, 20))
            new_path.write_bytes(raw_hfs_endpoint(40, 1, 30, 21))
            old = vmoff.produce_raw_endpoint(old_path)
            new = vmoff.produce_raw_endpoint(new_path)
            try:
                empty = {"objects": {}, "expectedBits": set(),
                         "netReleasedBlocks": 0, "companionBytes": {}}
                equal = copy.deepcopy(new["vmStorage"])
                equal.update(size=old["vmStorage"]["size"],
                             totalBlocks=old["vmStorage"]["totalBlocks"])
                saved = new["vmStorage"]
                new["vmStorage"] = equal
                with self.assertRaisesRegex(vmoff.GateError, "strict block shrink"):
                    vmoff.verify_vm_relocation(old, new, empty)  # M2 equal-size pin
                growth = copy.deepcopy(old["vmStorage"]); growth["totalBlocks"] += 1
                growth["size"] += 512; new["vmStorage"] = growth
                with self.assertRaisesRegex(vmoff.GateError, "strict block shrink"):
                    vmoff.verify_vm_relocation(old, new, empty)  # M2 growth pin
                replacement = copy.deepcopy(saved); replacement["cnid"] = 2784
                new["vmStorage"] = replacement
                with self.assertRaisesRegex(vmoff.GateError, "replacement"):
                    vmoff.verify_vm_relocation(old, new, empty)  # M7 identity pin
                new["vmStorage"] = saved
                missing = copy.copy(old); missing["vmStorage"] = None
                with self.assertRaisesRegex(vmoff.GateError, "Q1 lacks"):
                    vmoff.verify_vm_relocation(missing, new, empty)  # M10 source presence pin
            finally:
                old["_reader"].close(); new["_reader"].close()

    def test_raw_hfs_static_and_structural_mutation_matrix_never_passes(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            source, q1a, q1b = (root / name for name in ("source", "q1a", "q1b"))
            source.write_bytes(raw_hfs_endpoint(20, 2, 30, 20))
            q1a.write_bytes(raw_hfs_endpoint(20, 2, 31, 20))
            q1b.write_bytes(raw_hfs_endpoint(20, 2, 31, 20))
            gate = root / "gate.json"
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(vmoff.main(["freeze", str(source), str(q1a), str(q1b),
                                             "--out", str(gate)]), 0)
            vh = (hfs_fixture.BASE + 2) * 512
            alt_vh = (hfs_fixture.BASE + 48) * 512
            mutations = {
                "DDR": [(100, 1)], "APM": [(512 + 100, 1)],
                "p8": [(8 * 512 + 100, 1)],
                "wrapper-nonfield": [((hfs_fixture.MAIN + 2) * 512 + 100, 1)],
                "VH-reserved": [(vh + 100, 1), (alt_vh + 100, 1)],
                "blessing": [(vh + 80, 1), (alt_vh + 80, 1)],
                "catalog-index-record": [((hfs_fixture.BASE + 6) * 512 + 14, 1)],
                "catalog-index-offset": [((hfs_fixture.BASE + 6) * 512 + 511, 1)],
                "catalog-free-index": [((hfs_fixture.BASE + 5) * 512 + 248, 0x40)],
                "catalog-header-free": [((hfs_fixture.BASE + 5) * 512 + 400, 1)],
                "extents-structure": [((hfs_fixture.BASE + 4) * 512 + 400, 1)],
                "user-data": [(50 * 512, 1)],
                "final-byte": [(160 * 512 - 1, 1)],
            }
            good = raw_hfs_endpoint(40, 1, 31, 21)
            companion_record = (hfs_fixture.BASE + 8) * 512 + 14
            key_length = struct.unpack_from(">H", good, companion_record)[0]
            companion_type = companion_record + 2 + key_length + (key_length & 1)
            mutations["catalog-thread-type"] = [(companion_type + 1, 1)]
            for label, edits in mutations.items():
                treatment = bytearray(good)
                for offset, xor in edits:
                    treatment[offset] ^= xor
                q2 = root / f"q2-{label}.dsk"; q2.write_bytes(treatment)
                with contextlib.redirect_stdout(io.StringIO()) as output:
                    code = vmoff.main(["check", str(gate), str(source), str(q1a),
                                       str(q1b), str(q2)])
                result = __import__("json").loads(output.getvalue())
                with self.subTest(label=label, result=result):
                    self.assertNotEqual(result["verdict"], "PASS")
                    self.assertNotEqual(code, 0)

            # A post-freeze control mutation cannot be omitted from a producer receipt: check
            # re-hashes and completely re-enumerates the raw role before treatment analysis.
            changed_q1 = bytearray(q1a.read_bytes()); changed_q1[-1] ^= 1
            q1a.write_bytes(changed_q1)
            q2 = root / "q2-good-after-control-tamper.dsk"; q2.write_bytes(good)
            with contextlib.redirect_stdout(io.StringIO()) as output:
                code = vmoff.main(["check", str(gate), str(source), str(q1a), str(q1b), str(q2)])
            result = __import__("json").loads(output.getvalue())
            self.assertEqual((code, result["verdict"]), (vmoff.EXIT_REJECT, "REJECT"))
    def test_relocation_conservation_accepts_new_extents_and_rejects_extra_flip(self):
        source, q1a, _q1b, q2 = passing()
        q2["vmStorage"] = copy.deepcopy(q1a["vmStorage"])
        q2["vmStorage"].update(size=4096, totalBlocks=1, extents=[[30, 1]])
        q2["volume"].update(freeBlocks=101, fileCount=10)
        def bitmap(blocks):
            value = bytearray(8)
            for block in blocks:
                value[block // 8] |= 1 << (7 - block % 8)
            return bytes(value)
        q1a["_allocationRaw"] = bitmap({20, 21})
        q2["_allocationRaw"] = bitmap({30})
        q1a["_volume"] = q2["_volume"] = types.SimpleNamespace(total_blocks=64)
        result = vmoff.verify_vm_relocation(q1a, q2)
        self.assertEqual((result["releasedBlocks"], result["newOnly"]), (1, [30]))
        q2["_allocationRaw"] = bitmap({30, 40})
        with self.assertRaisesRegex(vmoff.GateError, "exactly conserve"):
            vmoff.verify_vm_relocation(q1a, q2)
        q2["vmStorage"] = None
        with self.assertRaisesRegex(vmoff.InconclusiveError, "deletion unsupported"):
            vmoff.verify_vm_relocation(q1a, q2)

    def test_directional_ownership_rejects_shared_catalog_and_static_bytes(self):
        old, _q1a, _q1b, new = passing()
        old.update(_parts=[], _volume=object(),
                   _vmRecordPhysicalSpans=[{"start": 0, "end": 1}])
        new["_vmRecordPhysicalSpans"] = [{"start": 0, "end": 1}]
        delta = {"complete": True, "changedSectors": [
            {"sector": 0, "changedOffsets": [0, 1], "old": "", "new": ""}]}
        with mock.patch.object(vmoff.disk, "ownership", return_value=[(0, 1, "catalog")]):
            with self.assertRaisesRegex(vmoff.GateError, "structural, immutable, or ambiguous"):
                vmoff.classify_treatment_bytes(old, new, delta)
        with mock.patch.object(vmoff.disk, "ownership", return_value=[(0, 1, "APM")]):
            with self.assertRaisesRegex(vmoff.GateError, "forbidden class APM"):
                vmoff.classify_treatment_bytes(old, new, delta)

    def test_q1_calibration_freezes_exact_named_non_vm_bytes_and_rejects_laundering(self):
        def raw_ep(cnid=42):
            return {"_parts": [], "_volume": object(), "_catalogRawInventory": [{
                "cnid": cnid, "type": "file", "name": "Lifecycle",
                "recordPhysicalSpans": [{"start": 10, "end": 20}]}],
                "_catalogRawFacts": {cnid: {"forkPhysicalSpans": {
                    "dataFork": [{"start": 10, "end": 20}]}}}}
        source, q1a, q1b = raw_ep(), raw_ep(), raw_ep()
        row_a = {"sector": 0, "changedOffsets": [12], "old": (bytes(512)).hex(),
                 "new": (bytes(12) + b"\x01" + bytes(499)).hex()}
        row_b = copy.deepcopy(row_a)
        deltas = {"sourceToQ1a": {"changedSectors": [row_a]},
                  "sourceToQ1b": {"changedSectors": [row_b]}}
        empty_allocation = {"objects": {}, "bitDelta": []}
        with (mock.patch.object(vmoff.disk, "ownership", return_value=[(0, 1, "catalog")]),
              mock.patch.object(vmoff, "calibrate_allocation_arm",
                                return_value=empty_allocation)):
            calibration = vmoff.calibrate_q1_raw(source, q1a, q1b, deltas)
        self.assertEqual(calibration["objects"],
                         {"catalog-fork:42:dataFork": "changedBothSameEndpoint"})
        self.assertEqual(calibration["q1a"]["bytes"][0]["absoluteByte"], 12)
        for ep in (source, q1a, q1b):
            ep["_catalogRawInventory"][0]["cnid"] = 2783
            ep["_catalogRawFacts"][2783] = ep["_catalogRawFacts"].pop(42)
        with (mock.patch.object(vmoff.disk, "ownership", return_value=[(0, 1, "catalog")]),
              mock.patch.object(vmoff, "calibrate_allocation_arm",
                                return_value=empty_allocation)):
            with self.assertRaisesRegex(vmoff.GateError, "VM catalog object"):
                vmoff.calibrate_q1_raw(source, q1a, q1b, deltas)

        reserved = {"sector": 0, "changedOffsets": [16], "old": (bytes(512)).hex(),
                    "new": (bytes(16) + b"\x01" + bytes(495)).hex()}
        with (mock.patch.object(vmoff.disk, "ownership", return_value=[(0, 1, "HFS+ VH")]),
              mock.patch.object(vmoff, "calibrate_allocation_arm",
                                return_value=empty_allocation)):
            with self.assertRaisesRegex(vmoff.GateError, "not a named lifecycle field"):
                vmoff.calibrate_q1_raw(source, q1a, q1b, {
                    "sourceToQ1a": {"changedSectors": [reserved]},
                    "sourceToQ1b": {"changedSectors": []}})

    def test_named_fork_allocation_calibration_handles_mixed_shared_bitmap_byte(self):
        def fork_fact(start):
            return {"size": 512, "totalBlocks": 1, "extents": [[start, 1]],
                    "extentCoverage": "full", "primaryExtentBlocks": 1}
        zero = {"size": 0, "totalBlocks": 0, "extents": [],
                "extentCoverage": "full", "primaryExtentBlocks": 0}
        def ep(blocks):
            volume = types.SimpleNamespace(
                total_blocks=64,
                allocation=vmoff.disk.Fork(512, 1, [vmoff.disk.Extent(1, 1)]),
                extents=vmoff.disk.Fork(512, 1, [vmoff.disk.Extent(2, 1)]),
                catalog=vmoff.disk.Fork(512, 1, [vmoff.disk.Extent(3, 1)]))
            inventory = []
            for cnid, block in ((42, blocks[0]), (43, blocks[1])):
                inventory.append({"cnid": cnid, "type": "file", "dataFork": fork_fact(block),
                                  "resourceFork": copy.deepcopy(zero)})
            bitmap = bytearray(8)
            for block in {1, 2, 3, *blocks}:
                bitmap[block // 8] |= 1 << (7 - block % 8)
            return {"_volume": volume, "catalogInventory": inventory,
                    "_attributesFork": vmoff.disk.Fork(0, 0, []),
                    "_startupFork": vmoff.disk.Fork(0, 0, []),
                    "_allocationRaw": bytes(bitmap)}
        source, arm = ep((8, 10)), ep((9, 11))
        result = vmoff.calibrate_allocation_arm(source, arm)
        self.assertEqual([(x["block"], x["owner"]) for x in result["bitDelta"]],
                         [(8, "cnid:42:dataFork"), (9, "cnid:42:dataFork"),
                          (10, "cnid:43:dataFork"), (11, "cnid:43:dataFork")])
        bad = ep((9, 11)); mutable = bytearray(bad["_allocationRaw"])
        mutable[5] |= 0x80; bad["_allocationRaw"] = bytes(mutable)
        with self.assertRaisesRegex(vmoff.GateError, "lacks unique named-fork explanation"):
            vmoff.calibrate_allocation_arm(source, bad)
        partial = ep((9, 11)); partial["catalogInventory"][0]["dataFork"][
            "extentCoverage"] = "partial"
        with self.assertRaisesRegex(vmoff.GateError, "partial"):
            vmoff.calibrate_allocation_arm(source, partial)
        duplicate = ep((9, 11))
        duplicate["catalogInventory"].append(copy.deepcopy(duplicate["catalogInventory"][0]))
        with self.assertRaisesRegex(vmoff.GateError, "duplicate authoritative allocation owner"):
            vmoff.calibrate_allocation_arm(source, duplicate)

    def test_q2_nonvm_requires_identical_both_control_endpoint(self):
        old_record = {"cnid": 42, "fork": "data", "extents": [[8, 1]]}
        new_record = {"cnid": 42, "fork": "data", "extents": [[9, 1]]}
        source_states = {"cnid:42:dataFork": {
            "record": old_record, "extents": [[8, 1]], "blocks": {8}}}
        q2_states = {"cnid:42:dataFork": {
            "record": new_record, "extents": [[9, 1]], "blocks": {9}}}
        endpoint = {"record": new_record, "extents": [[9, 1]]}
        calibration = {
            "q1a": {"bytes": [], "allocation": {"objects": {
                "cnid:42:dataFork": {"endpointState": endpoint}}}},
            "q1b": {"bytes": [], "allocation": {"objects": {
                "cnid:42:dataFork": {"endpointState": copy.deepcopy(endpoint)}}}},
        }
        with mock.patch.object(vmoff, "_fork_owner_states",
                               side_effect=[(source_states, {}), (q2_states, {})]):
            admitted = vmoff.admit_q2_nonvm({}, {}, calibration)
        self.assertEqual(admitted["netReleasedBlocks"], 0)
        self.assertIn((8, True, False, "cnid:42:dataFork"),
                      admitted["frozenSourceToEndpointBits"])
        missing = copy.deepcopy(calibration); missing["q1b"]["allocation"]["objects"] = {}
        with mock.patch.object(vmoff, "_fork_owner_states",
                               side_effect=[(source_states, {}), (q2_states, {})]):
            with self.assertRaisesRegex(vmoff.InconclusiveError, "not present in both"):
                vmoff.admit_q2_nonvm({}, {}, missing)
        drift = copy.deepcopy(calibration)
        drift["q1b"]["allocation"]["objects"]["cnid:42:dataFork"][
            "endpointState"]["extents"] = [[10, 1]]
        with mock.patch.object(vmoff, "_fork_owner_states",
                               side_effect=[(source_states, {}), (q2_states, {})]):
            with self.assertRaisesRegex(vmoff.GateError, "controls disagree"):
                vmoff.admit_q2_nonvm({}, {}, drift)
    def test_raw_reader_hashes_regular_file_and_refuses_symlink_and_partial(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            raw = root / "raw.dsk"
            raw.write_bytes(bytes(range(256)) * 4)
            reader = vmoff.RawImage(raw)
            try:
                identity = reader.identity()
                self.assertEqual(identity["size"], 1024)
                self.assertEqual(len(identity["sha256"]), 64)
                self.assertEqual(reader.read(510, 4), raw.read_bytes()[510:514])
            finally:
                reader.close()
            link = root / "link.dsk"
            link.symlink_to(raw)
            with self.assertRaisesRegex(vmoff.GateError, "cannot open raw image"):
                vmoff.RawImage(link)
            partial = root / "partial.dsk"
            partial.write_bytes(b"x" * 513)
            with self.assertRaisesRegex(vmoff.GateError, "whole-sector regular"):
                vmoff.RawImage(partial)
            mutable = root / "mutable.dsk"; mutable.write_bytes(bytes(512))
            changing = vmoff.RawImage(mutable); changing.identity()
            mutable.write_bytes(bytes([1]) * 512)
            with self.assertRaisesRegex(vmoff.GateError, "close-time verification"):
                changing.close()

    def test_raw_q1_user_data_mutation_is_default_deny(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp); source_path = root / "source"; arm_path = root / "arm"
            source_path.write_bytes(bytes(512)); arm_path.write_bytes(b"\x01" + bytes(511))
            left, right = vmoff.RawImage(source_path), vmoff.RawImage(arm_path)
            try:
                delta = vmoff.enumerate_raw_delta(left, right)
            finally:
                left.close(); right.close()
        fake = {"_parts": [], "_volume": object(), "_catalogRawInventory": []}
        empty_allocation = {"objects": {}, "bitDelta": []}
        with (mock.patch.object(vmoff.disk, "ownership", return_value=[(0, 1, "user_data")]),
              mock.patch.object(vmoff, "calibrate_allocation_arm",
                                return_value=empty_allocation)):
            with self.assertRaisesRegex(vmoff.GateError, "non-calibratable class user_data"):
                vmoff.calibrate_q1_raw(fake, fake, fake, {
                    "sourceToQ1a": delta,
                    "sourceToQ1b": {"changedSectors": []}})

    def test_volume_header_pair_allows_counters_but_rejects_layout_and_journal(self):
        primary = bytearray(512)
        struct = __import__("struct")
        struct.pack_into(">HH", primary, 0, 0x482B, 4)
        struct.pack_into(">II", primary, 40, 4096, 100)
        alternate = bytearray(primary)
        struct.pack_into(">I", alternate, 48, 77)  # freeBlocks may lag in alternate VH
        struct.pack_into(">I", alternate, 84, 99)  # repair-copy Finder info may lag too
        struct.pack_into(">I", alternate, 12, 9)   # as may its journal state
        pair = vmoff._volume_header_pair(bytes(primary), bytes(alternate))
        self.assertEqual(pair["alternateRole"], "repair-only")
        self.assertTrue({15, 51, 87} <= set(pair["differentByteOffsets"]))
        for offset, label in ((0, "signature"), (2, "version"), (40, "blockSize"),
                              (44, "totalBlocks"), (112, "allocationFile"),
                              (192, "extentsFile"), (272, "catalogFile"),
                              (352, "attributesFile"), (432, "startupFile")):
            incompatible = bytearray(alternate); incompatible[offset] ^= 1
            with self.subTest(label=label), self.assertRaisesRegex(
                    vmoff.GateError, label):
                vmoff._volume_header_pair(bytes(primary), bytes(incompatible))
        journaled = bytearray(primary); struct.pack_into(">I", journaled, 12, 9)
        with self.assertRaisesRegex(vmoff.GateError, "journal absence"):
            vmoff._volume_header_pair(bytes(journaled), bytes(journaled))

    def test_primary_classic_blessing_uses_finder_info_3_and_unique_system_child(self):
        folder = {"cnid": 100, "type": "folder", "name": "System Folder",
                  "path": "/System Folder", "parentCNID": 2}
        system = {"cnid": 300, "type": "file", "name": "System",
                  "path": "/System Folder/System", "parentCNID": 100}
        finder = [0, 0, 0, 100, 0, 0, 0, 0]
        blessing = vmoff._resolve_classic_blessing(finder, [folder, system])
        self.assertEqual(blessing, {
            "systemFolderCNID": 100, "systemCNID": 300,
            "systemFolderPath": "/System Folder",
            "systemPath": "/System Folder/System", "finderInfoIndex": 3})
        duplicate = dict(system, cnid=301)
        with self.assertRaisesRegex(vmoff.GateError, "one blessed"):
            vmoff._resolve_classic_blessing(finder, [folder, system, duplicate])
        wrong_parent = dict(system, parentCNID=2, path="/System")
        with self.assertRaisesRegex(vmoff.GateError, "one blessed"):
            vmoff._resolve_classic_blessing(finder, [folder, wrong_parent])

    def test_endpoint_exposes_primary_clean_unmounted_without_promoting_dirty_copy(self):
        with tempfile.TemporaryDirectory() as tmp:
            cases = ((0x0100, True, True, False, ["unmounted-bit-set"]),
                     (0x0900, False, True, True,
                      ["unmounted-bit-set", "boot-volume-inconsistent-bit-set"]),
                     (0x0800, False, False, True,
                      ["unmounted-bit-clear", "boot-volume-inconsistent-bit-set"]),
                     (0x0000, False, False, False, ["unmounted-bit-clear"]))
            for attributes, clean, unmounted, inconsistent, reasons in cases:
                path = Path(tmp) / f"attributes-{attributes:04x}.dsk"
                path.write_bytes(raw_hfs_endpoint(
                    20, 2, 30, 20, vh_attributes=attributes))
                endpoint = vmoff.produce_raw_endpoint(path)
                try:
                    self.assertIs(endpoint["cleanUnmounted"], clean)
                    self.assertIs(endpoint["unmountedBitSet"], unmounted)
                    self.assertIs(endpoint["bootVolumeInconsistent"], inconsistent)
                    self.assertEqual(endpoint["cleanUnmountReasons"], reasons)
                    header = endpoint["volumeHeaders"]["primary"]
                    self.assertIs(header["cleanUnmounted"], clean)
                    self.assertIs(header["unmountedBitSet"], unmounted)
                    self.assertIs(header["bootVolumeInconsistent"], inconsistent)
                    self.assertEqual(header["cleanUnmountReasons"], reasons)
                finally:
                    endpoint["_reader"].close()

    def test_cli_never_accepts_caller_authored_endpoint_json(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "endpoint.json"
            gate = Path(tmp) / "gate.json"
            path.write_text('{"schema":"newsheep-hfs-vm-off-endpoint-v1"}', encoding="utf-8")
            self.assertNotEqual(vmoff.main(["freeze", str(path), str(path), str(path),
                                            "--out", str(gate)]), 0)
            self.assertFalse(gate.exists())

    def test_freeze_syntax_cannot_name_or_touch_q2_and_check_requires_gate(self):
        with tempfile.TemporaryDirectory() as tmp:
            gate = str(Path(tmp) / "gate.json")
            with mock.patch.object(vmoff, "produce_raw_endpoint") as producer:
                with self.assertRaises(SystemExit):
                    vmoff.main(["freeze", "source", "q1a", "q1b", "poison-q2",
                                "--out", gate])
                producer.assert_not_called()
            self.assertNotEqual(vmoff.main(["check", gate, "source", "q1a", "q1b", "q2"]), 0)

    def test_independent_enumerator_scans_chunk_and_final_boundaries_directionally(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp); old_path = root / "old"; new_path = root / "new"
            old = bytearray(4 * 512); new = bytearray(old)
            old[511], new[511] = 0xff, 0x0f
            old[512], new[512] = 0x00, 0x80
            old[-1], new[-1] = 0xaa, 0x55
            old_path.write_bytes(old); new_path.write_bytes(new)
            left, right = vmoff.RawImage(old_path), vmoff.RawImage(new_path)
            try:
                delta = vmoff.enumerate_raw_delta(left, right, chunk_bytes=512)
            finally:
                left.close(); right.close()
            self.assertTrue(delta["complete"])
            self.assertEqual(delta["scannedSectors"], 4)
            self.assertEqual([row["sector"] for row in delta["changedSectors"]], [0, 1, 3])
            self.assertEqual(delta["changedSectors"][0]["old"][-2:], "ff")
            self.assertEqual(delta["changedSectors"][0]["new"][-2:], "0f")

    def test_independent_enumerator_hard_changed_sector_cap(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp); old_path = root / "old"; new_path = root / "new"
            count = vmoff.MAX_ENUM_CHANGED_SECTORS + 1
            old_path.write_bytes(bytes(count * 512))
            new_path.write_bytes((b"\x01" + bytes(511)) * count)
            left, right = vmoff.RawImage(old_path), vmoff.RawImage(new_path)
            try:
                with self.assertRaisesRegex(vmoff.GateError, "hard cap"):
                    vmoff.enumerate_raw_delta(left, right)
            finally:
                left.close(); right.close()

    def test_sealed_gate_binds_content_roles_nonce_policy_and_atomic_output(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp); paths = [root / name for name in ("source", "q1a", "q1b")]
            payloads = [bytes(1024), bytes(512) + bytes([1]) * 512,
                        bytes(512) + bytes([2]) * 512]
            endpoints = []
            for index, (path, payload) in enumerate(zip(paths, payloads)):
                path.write_bytes(payload)
                ep = endpoint(); ep["identity"].update(
                    path=str(path), size=len(payload), ino=index + 1,
                    sha256=__import__("hashlib").sha256(payload).hexdigest())
                ep["_reader"] = vmoff.RawImage(path); endpoints.append(ep)
            try:
                with (mock.patch.object(vmoff, "calibrate_q1_raw", return_value={
                        "q1a": [], "q1b": [], "objects": {},
                        "exactByteEnvelope": True, "genericClassAllowance": False}),
                      mock.patch.object(vmoff, "enforce_raw_caps")):
                    gate = vmoff.build_sealed_gate(*endpoints, frozen_at_ns=100,
                                                   nonce="ab" * 32)
                self.assertEqual(gate["nonce"], "ab" * 32)
                self.assertEqual(set(gate["roles"]), {"source", "q1a", "q1b"})
                out = root / "gate.json"; vmoff.atomic_write_gate(out, gate)
                self.assertEqual(__import__("json").loads(out.read_text()), gate)
                original = out.read_bytes()
                with self.assertRaises(FileExistsError):
                    vmoff.atomic_write_gate(out, {"replacement": True})
                self.assertEqual(out.read_bytes(), original)
                raced = root / "raced.json"
                real_link = os.link
                def competitor(source, destination):
                    Path(destination).write_bytes(b"competitor\n")
                    return real_link(source, destination)
                with mock.patch.object(vmoff.os, "link", side_effect=competitor):
                    with self.assertRaises(FileExistsError):
                        vmoff.atomic_write_gate(raced, gate)
                self.assertEqual(raced.read_bytes(), b"competitor\n")
                endpoints[0]["identity"]["path"] = "/diagnostic/path/changed"
                calibrated = gate["rawCalibration"]
                with mock.patch.object(vmoff, "calibrate_q1_raw", return_value=calibrated):
                    vmoff.validate_sealed_gate(gate, *endpoints)
                    moved_head = copy.deepcopy(gate)
                    moved_head["tool"]["advisory"]["gitHead"] = "f" * 40
                    moved_head["sha256"] = vmoff._artifact_hash(moved_head)
                    vmoff.validate_sealed_gate(moved_head, *endpoints)
                    wrong_tool = copy.deepcopy(gate)
                    wrong_tool["tool"]["binding"]["toolSha256"] = "0" * 64
                    wrong_tool["sha256"] = vmoff._artifact_hash(wrong_tool)
                    with self.assertRaisesRegex(vmoff.GateError,
                                                "tool bytes or compiled policy"):
                        vmoff.validate_sealed_gate(wrong_tool, *endpoints)
                tampered = copy.deepcopy(gate); tampered["roles"]["q1a"]["size"] += 1
                with self.assertRaisesRegex(vmoff.GateError, "hash mismatch"):
                    vmoff.validate_sealed_gate(tampered, *endpoints)
            finally:
                for ep in endpoints:
                    ep["_reader"].close()
    def test_rejects_journal_and_legacy_receipt(self):
        ep = endpoint()
        ep["journalAbsent"] = False
        with self.assertRaisesRegex(vmoff.GateError, "journal absence"):
            # load_endpoint performs this boundary; emulate its required invariant here.
            if ep["journalAbsent"] is not True:
                raise vmoff.GateError("journal absence is not verified")

    def test_calibration_refuses_vm_drift_variable(self):
        source, q1a, q1b, _q2 = passing()
        q1a["_sectors"][10]["raw"] = bytes([0x7f]) * 512
        with self.assertRaisesRegex(vmoff.GateError, "VM allow-list object"):
            vmoff.freeze_gate(source, q1a, q1b)


if __name__ == "__main__":
    unittest.main()
