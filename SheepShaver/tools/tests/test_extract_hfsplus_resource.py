#!/usr/bin/env python3
"""Asset-free negative and positive tests for extract-hfsplus-resource.py."""

import hashlib
import importlib.util
import json
import os
import struct
import tempfile
import unittest
from pathlib import Path
from unittest import mock

import test_ns_hfs_disk_receipt as fixture
import test_ns_hfs_vm_off_delta as endpoint_fixture


HERE = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location(
    "extract_hfsplus_resource", HERE / "core/extract-hfsplus-resource.py")
extractor = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(extractor)


def resource_fork(payload=b"organic-resource", resource_type=b"boot", resource_id=3,
                  duplicate=False):
    references = []
    data = bytearray()
    for current_id in ([resource_id, resource_id] if duplicate else [resource_id]):
        relative = len(data)
        data += struct.pack(">I", len(payload)) + payload
        references.append(struct.pack(">hhI4s", current_id, -1, relative, bytes(4)))
    type_list = (struct.pack(">H", 0) + resource_type +
                 struct.pack(">HH", len(references) - 1, 10) + b"".join(references))
    data_at = 256
    map_at = data_at + len(data)
    type_rel, name_rel = 28, 28 + len(type_list)
    map_size = name_rel
    header = struct.pack(">IIII", data_at, map_at, len(data), map_size)
    resource_map = bytearray(map_size)
    resource_map[:16] = header
    struct.pack_into(">HH", resource_map, 24, type_rel, name_rel)
    resource_map[type_rel:type_rel + len(type_list)] = type_list
    fork = bytearray(map_at + map_size)
    fork[:16] = header
    fork[data_at:data_at + len(data)] = data
    fork[map_at:map_at + map_size] = resource_map
    return bytes(fork)


def image_with_resource(fork_bytes=None):
    fork_bytes = resource_fork() if fork_bytes is None else fork_bytes
    data = bytearray(endpoint_fixture.raw_hfs_endpoint(20, 2, 30, 20))
    # The System record is the second record in catalog leaf 3.
    leaf = (fixture.BASE + 8) * fixture.BS
    record = leaf + 14 + len(fixture.catalog_folder_record(100, 2, "System Folder"))
    key_length = struct.unpack_from(">H", data, record)[0]
    value = record + 2 + key_length + (key_length & 1)
    blocks = (len(fork_bytes) + fixture.BS - 1) // fixture.BS
    fixture.fork(data, value + 168, len(fork_bytes), blocks, 35, blocks)
    start = (fixture.BASE + 35) * fixture.BS
    data[start:start + len(fork_bytes)] = fork_bytes
    allocation = (fixture.BASE + 3) * fixture.BS
    for block in range(35, 35 + blocks):
        data[allocation + block // 8] |= 1 << (7 - block % 8)
    return bytes(data)


class ExtractResourceTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)
        self.image = self.root / "system.dsk"
        self.image.write_bytes(image_with_resource())
        self.output = self.root / "boot3.bin"
        self.receipt = self.root / "receipt.json"

    def tearDown(self):
        self.temp.cleanup()

    def run_extract(self, **overrides):
        values = {"image": self.image, "catalog_path": "/System Folder/System",
                  "resource_type": "boot", "resource_id": 3,
                  "output": self.output, "receipt_output": self.receipt}
        values.update(overrides)
        return extractor.extract(**values)

    def test_positive_exact_extract_receipt_and_source_immutability(self):
        before = hashlib.sha256(self.image.read_bytes()).hexdigest()
        result = self.run_extract()
        self.assertEqual(self.output.read_bytes(), b"organic-resource")
        self.assertEqual(json.loads(self.receipt.read_text()), result)
        self.assertEqual(result["verdict"], "PASS")
        self.assertTrue(result["readOnly"]["verified"])
        self.assertEqual(result["source"]["identityBefore"],
                         result["source"]["identityAfter"])
        self.assertEqual(hashlib.sha256(self.image.read_bytes()).hexdigest(), before)

    def test_source_symlink_is_rejected_without_outputs(self):
        link = self.root / "linked.dsk"
        link.symlink_to(self.image)
        with self.assertRaisesRegex(Exception, "cannot open raw image"):
            self.run_extract(image=link)
        self.assertFalse(self.output.exists())
        self.assertFalse(self.receipt.exists())

    def test_source_identity_drift_is_rejected_before_outputs(self):
        original = extractor.raw_endpoint.RawImage.identity
        calls = 0

        def drifting(reader):
            nonlocal calls
            result = original(reader)
            calls += 1
            if calls == 2:
                result = dict(result, mtimeNs=result["mtimeNs"] + 1)
            return result

        with mock.patch.object(extractor.raw_endpoint.RawImage, "identity", drifting):
            with self.assertRaisesRegex(extractor.ExtractError, "identity changed"):
                self.run_extract()
        self.assertFalse(self.output.exists())
        self.assertFalse(self.receipt.exists())

    def test_close_time_source_drift_is_rejected_before_outputs(self):
        original = extractor.raw_endpoint.RawImage.close
        calls = 0

        def drift_on_close(reader):
            nonlocal calls
            calls += 1
            original(reader)
            if calls == 1:
                raise extractor.raw_endpoint.GateError(
                    "raw image changed before close-time verification")

        with mock.patch.object(extractor.raw_endpoint.RawImage, "close", drift_on_close):
            with self.assertRaisesRegex(Exception, "close-time verification"):
                self.run_extract()
        self.assertFalse(self.output.exists())
        self.assertFalse(self.receipt.exists())

    def test_non_read_only_descriptor_is_rejected_before_outputs(self):
        with mock.patch.object(extractor.fcntl, "fcntl", return_value=os.O_RDWR):
            with self.assertRaisesRegex(extractor.ExtractError, "not O_RDONLY"):
                self.run_extract()
        self.assertFalse(self.output.exists())
        self.assertFalse(self.receipt.exists())

    def test_missing_wrong_path_type_and_id_reject(self):
        cases = ({"catalog_path": "/System Folder/Absent"},
                 {"resource_type": "gpch"}, {"resource_id": 4})
        for index, values in enumerate(cases):
            with self.subTest(values=values), self.assertRaises(extractor.ExtractError):
                self.run_extract(output=self.root / f"out-{index}",
                                 receipt_output=self.root / f"receipt-{index}", **values)

    def test_duplicate_resource_id_is_rejected(self):
        self.image.write_bytes(image_with_resource(resource_fork(duplicate=True)))
        with self.assertRaisesRegex(extractor.ExtractError, "duplicate resource id"):
            self.run_extract()

    def test_malformed_map_offsets_overlap_and_truncation_reject(self):
        variants = []
        bad_copy = bytearray(resource_fork())
        map_at = struct.unpack_from(">I", bad_copy, 4)[0]
        bad_copy[map_at] ^= 1
        variants.append(bytes(bad_copy))
        overlap = bytearray(resource_fork()); struct.pack_into(">I", overlap, 4, 8)
        variants.append(bytes(overlap))
        type_in_header = bytearray(resource_fork())
        map_at = struct.unpack_from(">I", type_in_header, 4)[0]
        struct.pack_into(">H", type_in_header, map_at + 24, 16)
        variants.append(bytes(type_in_header))
        name_in_types = bytearray(resource_fork())
        struct.pack_into(">H", name_in_types, map_at + 26, 30)
        variants.append(bytes(name_in_types))
        truncated = resource_fork()[:20]
        variants.append(truncated)
        for index, fork_bytes in enumerate(variants):
            with self.subTest(index=index), self.assertRaises(extractor.ExtractError):
                extractor.parse_resource_fork(fork_bytes, b"boot", 3)

    def test_partial_primary_extents_are_rejected(self):
        data = bytearray(image_with_resource())
        leaf = (fixture.BASE + 8) * fixture.BS
        record = leaf + 14 + len(fixture.catalog_folder_record(100, 2, "System Folder"))
        key_length = struct.unpack_from(">H", data, record)[0]
        value = record + 2 + key_length + (key_length & 1)
        struct.pack_into(">I", data, value + 168 + 12, 2)
        self.image.write_bytes(data)
        with self.assertRaisesRegex(extractor.ExtractError, "fully covered"):
            self.run_extract()

    def test_existing_or_symlink_output_rejects_exclusively(self):
        self.output.write_bytes(b"do-not-overwrite")
        with self.assertRaises(FileExistsError):
            self.run_extract()
        self.assertEqual(self.output.read_bytes(), b"do-not-overwrite")
        self.output.unlink()
        target = self.root / "target"; target.write_bytes(b"target")
        self.output.symlink_to(target)
        with self.assertRaises(FileExistsError):
            self.run_extract()
        self.assertEqual(target.read_bytes(), b"target")

    def test_existing_receipt_leaves_payload_explicitly_incomplete(self):
        self.receipt.write_text("keep")
        with self.assertRaises(FileExistsError):
            self.run_extract()
        self.assertEqual(self.output.read_bytes(), b"organic-resource")
        self.assertEqual(self.receipt.read_text(), "keep")

    def test_parent_trust_policy_rejects_split_symlink_writable_and_unowned(self):
        other = self.root / "other"; other.mkdir(mode=0o700)
        with self.assertRaisesRegex(extractor.ExtractError, "same parent"):
            self.run_extract(receipt_output=other / "receipt.json")
        linked = self.root / "linked"; linked.symlink_to(other)
        with self.assertRaises(OSError):
            self.run_extract(output=linked / "out", receipt_output=linked / "receipt")
        os.chmod(other, 0o770)
        with self.assertRaisesRegex(extractor.ExtractError, "group- or world-writable"):
            self.run_extract(output=other / "out", receipt_output=other / "receipt")
        os.chmod(other, 0o700)
        with mock.patch.object(extractor.os, "geteuid", return_value=os.geteuid() + 1):
            with self.assertRaisesRegex(extractor.ExtractError, "effective user"):
                self.run_extract(output=other / "out", receipt_output=other / "receipt")

    def test_payload_and_receipt_write_fsync_and_publish_fail_closed(self):
        stages = ("write", "fsync", "publish")
        for stage in stages:
            for target_call in (1, 2):
                with self.subTest(stage=stage, target_call=target_call):
                    output = self.root / f"{stage}-{target_call}.bin"
                    receipt = self.root / f"{stage}-{target_call}.json"
                    helper = {"write": "_write_bytes", "fsync": "_fsync_file",
                              "publish": "_publish_no_replace"}[stage]
                    original = getattr(extractor, helper)
                    calls = 0

                    def injected(*args, **kwargs):
                        nonlocal calls
                        calls += 1
                        if calls == target_call:
                            raise OSError(f"injected {stage} failure")
                        return original(*args, **kwargs)

                    with mock.patch.object(extractor, helper, injected):
                        with self.assertRaisesRegex(OSError, f"injected {stage}"):
                            self.run_extract(output=output, receipt_output=receipt)
                    if stage == "publish" and target_call == 2:
                        self.assertEqual(output.read_bytes(), b"organic-resource")
                    else:
                        self.assertFalse(output.exists())
                    self.assertFalse(receipt.exists())
                    self.assertEqual(list(self.root.glob(".extract-hfsplus-resource-*")), [])

    def test_receipt_is_published_after_payload_and_is_completion_authority(self):
        original = extractor._publish_no_replace
        published = []

        def recording(stage_fd, staged_name, parent_fd, final_name):
            published.append(final_name)
            return original(stage_fd, staged_name, parent_fd, final_name)

        with mock.patch.object(extractor, "_publish_no_replace", recording):
            result = self.run_extract()
        self.assertEqual(published, [self.output.name, self.receipt.name])
        self.assertTrue(result["source"]["closeVerified"])
        self.assertTrue(result["outputs"]["trustedParent"]["verified"])
        self.assertTrue(self.receipt.exists())

    def test_staged_path_substitution_never_publishes_or_deletes_substitute(self):
        original = extractor._verify_staged_source
        substituted = False

        def substitute(stage_fd, item):
            nonlocal substituted
            if not substituted:
                substituted = True
                held = item["name"] + ".held"
                os.rename(item["name"], held, src_dir_fd=stage_fd, dst_dir_fd=stage_fd)
                fd = os.open(item["name"], os.O_WRONLY | os.O_CREAT | os.O_EXCL,
                             0o600, dir_fd=stage_fd)
                os.write(fd, b"substitute-must-survive")
                os.close(fd)
            return original(stage_fd, item)

        with mock.patch.object(extractor, "_verify_staged_source", substitute):
            with self.assertRaisesRegex(extractor.ExtractError, "substituted"):
                self.run_extract()
        self.assertFalse(self.output.exists())
        self.assertFalse(self.receipt.exists())
        stages = list(self.root.glob(".extract-hfsplus-resource-*"))
        self.assertEqual(len(stages), 1)
        survivors = [path.read_bytes() for path in stages[0].iterdir()]
        self.assertIn(b"substitute-must-survive", survivors)


if __name__ == "__main__":
    unittest.main()
