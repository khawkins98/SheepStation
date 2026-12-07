"""Synthetic parser controls; these fixtures are never guest execution evidence."""
import importlib.util
from pathlib import Path
import unittest

spec = importlib.util.spec_from_file_location("ram512_receipt",
    Path(__file__).parent / "experimental/newworld-ram512/receipt.py")
receipt = importlib.util.module_from_spec(spec)
spec.loader.exec_module(receipt)
NONCE = "0123456789abcdef"
VALID = (f"RAM512v1 nonce={NONCE} verdict=PASS stage=complete bytes=301989888 "
         "base=02000000 end=14000000 written=75497472 checked=75497472 "
         "mismatches=0 first_bad=0 expected=12345678 observed=12345678 mem_err=0 physical=1fffc000\r")


class ReceiptTests(unittest.TestCase):
    def test_complete_synthetic_contract(self):
        self.assertEqual(receipt.parse(VALID, NONCE, "12345678")["bytes"], receipt.BYTES)

    def test_refuses_wrong_identity_partial_or_contradictory_witness(self):
        for before, after in ((NONCE, "fedcba9876543210"), ("stage=complete", "stage=allocate"),
                              ("checked=75497472", "checked=0"), ("written=75497472", "written=1"),
                              ("mismatches=0", "mismatches=1"), ("observed=12345678", "observed=12345679"),
                              ("end=14000000", "end=10000000"), ("base=02000000", "base=ffffffff"),
                              ("mem_err=0", "mem_err=-108"), ("bytes=301989888", "bytes=288"),
                              ("physical=1fffc000", "physical=00000000")):
            with self.subTest(before=before), self.assertRaises(ValueError):
                receipt.parse(VALID.replace(before, after), NONCE, "12345678")

    def test_refuses_duplicate_unknown_missing_and_multiple_records(self):
        for text in (VALID + VALID, VALID.strip() + " checked=75497472", VALID.strip() + " other=1",
                     VALID.replace("physical=1fffc000", ""), VALID.replace("nonce=" + NONCE, "nonce=")):
            with self.subTest(text=text), self.assertRaises(ValueError):
                receipt.parse(text, NONCE, "12345678")

    def test_equal_guest_hashes_cannot_replace_host_reference(self):
        with self.assertRaises(ValueError):
            receipt.parse(VALID, NONCE, "11111111")


if __name__ == "__main__":
    unittest.main()
