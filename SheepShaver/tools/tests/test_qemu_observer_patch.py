#!/usr/bin/env python3
import hashlib
import json
from pathlib import Path
import unittest


ROOT = Path(__file__).resolve().parents[1] / "qemu-observer-patches"
MANIFEST = ROOT / "qemu-v11.0.2-cuda-adb-observer.json"
BUILD_RECEIPT = ROOT / "build-receipt-2026-08-30.json"


class QemuObserverPatchCase(unittest.TestCase):
    def setUp(self):
        self.manifest = json.loads(MANIFEST.read_text())
        self.patch = (ROOT / self.manifest["patch"]["path"]).read_bytes()

    def test_patch_is_identity_bound(self):
        self.assertEqual(
            hashlib.sha256(self.patch).hexdigest(),
            self.manifest["patch"]["sha256"],
        )
        self.assertEqual(
            self.manifest["upstream"]["commit"],
            "e545d8bb9d63e9dd61542b88463183314cff9482",
        )
        self.assertEqual(self.manifest["donor_policy"]["tier"], 3)

    def test_patch_contains_only_bounded_observer_sites(self):
        text = self.patch.decode("ascii")
        changed_files = {
            line.removeprefix("diff --git a/").split(" b/", 1)[0]
            for line in text.splitlines()
            if line.startswith("diff --git a/")
        }
        self.assertEqual(changed_files, set(self.manifest["source_sha256"]))
        for token in (
            "olen > 0 ? obuf[0] : 0",
            "trace_data_in_generation",
            "trace_cuda_packet_send(",
            "trace_cuda_packet_send_data(",
            "trace_cuda_data_recv(",
            "!(ms->b & TIP)",
            "!(ms->b & TACK)",
            "!(ms->b & TREQ)",
        ):
            self.assertIn(token, text)

    def test_build_receipt_is_explicitly_nonportable(self):
        receipt = json.loads(BUILD_RECEIPT.read_text())
        self.assertFalse(receipt["portable_binary_identity"])
        self.assertFalse(receipt["acceptance_authority"])
        self.assertEqual(receipt["source"]["patch_sha256"],
                         self.manifest["patch"]["sha256"])
        self.assertRegex(receipt["binary"]["sha256"], r"^[0-9a-f]{64}$")


if __name__ == "__main__":
    unittest.main()
