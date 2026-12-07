import importlib.util
from pathlib import Path
import unittest


HERE = Path(__file__).resolve().parent
SPEC = importlib.util.spec_from_file_location("fmap_receipt", HERE / "receipt.py")
assert SPEC and SPEC.loader
receipt = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(receipt)


PASS = (
    "FMAP1 verdict=PASS stage=complete process=0 page_err=0 flmp_err=0 vm_err=0 "
    "page=4096 flmp_raw=00000001 vm_raw=00000009 expected_len=12288 view_len=12288 "
    "delete_data=-43 create=0 open_write=0 write=0 close_write=0 mapped_open=0 map=0 "
    "unmap=0 mapped_close=0 reopen=0 read=0 close_read=0 "
    "boundary=11,8e,11,94,8e,11,8e boundary_ok=1 "
    "expected_hash=90d1ddc5 mapped_hash=90d1ddc5 ordinary_hash=90d1ddc5\r"
)


# Fixed vectors from a separate uint32_t C reference using an incrementing
# uint8_t byte stream (start 17, step 131), not the parser's offset expression.
# No expected digest in these tests is computed by the implementation under test.
FIXTURE_VECTORS = (
    (512, 1536, "7ef345c5", "11,8e,11,94,8e,11,8e"),
    (513, 1539, "5d21de3d", "11,11,94,17,94,17,17"),
    (4096, 12288, "90d1ddc5", "11,8e,11,94,8e,11,8e"),
    (1048576, 3145728, "365c9dc5", "11,8e,11,94,8e,11,8e"),
)


def changed(**fields):
    """Replace whole fields so a map mutation cannot also mutate unmap."""
    words = PASS.strip().split()
    return " ".join(
        f"{key}={fields[key]}" if key in fields else word
        for word in words
        for key in (word.split("=", 1)[0],)
    ) + "\r"


class ReceiptTests(unittest.TestCase):
    def test_accepts_complete_pass(self):
        parsed = receipt.parse_receipt(PASS)
        self.assertEqual(parsed["verdict"], "PASS")
        self.assertEqual(parsed["boundary"], (0x11, 0x8E, 0x11, 0x94, 0x8E, 0x11, 0x8E))

    def test_accepts_bounded_pattern_vectors(self):
        for page, length, digest, boundary in FIXTURE_VECTORS:
            with self.subTest(page=page):
                parsed = receipt.parse_receipt(changed(
                    page=page, expected_len=length, view_len=length,
                    boundary=boundary, expected_hash=digest,
                    mapped_hash=digest, ordinary_hash=digest))
                self.assertEqual(parsed["expected_hash"], int(digest, 16))

    def test_rejects_impossible_pass_contracts(self):
        cases = {
            "flmp selector error": {"flmp_err": -5551},
            "vm selector error": {"vm_err": -5551},
            "API bit absent": {"flmp_raw": "00000000"},
            "API other bit only": {"flmp_raw": "00000002"},
            "VM present bit absent": {"vm_raw": "00000008"},
            "mapping enabled bit absent": {"vm_raw": "00000001"},
            "other VM bits only": {"vm_raw": "00000036"},
            "negative API attributes": {"flmp_raw": "-0000001"},
            "oversize VM attributes": {"vm_raw": "100000009"},
            "oversize API attributes": {"flmp_raw": "100000001"},
            "negative VM attributes": {"vm_raw": "-0000001"},
            "delete error": {"delete_data": -50},
            "delete unattempted": {"delete_data": -32768},
            "zero page": {"page": 0, "expected_len": 0, "view_len": 0},
            "below page bound": {"page": 511, "expected_len": 1533, "view_len": 1533},
            "above page bound": {"page": 1048577, "expected_len": 3145731, "view_len": 3145731},
            "PM oversize page": {"page": 2097152, "expected_len": 6291456, "view_len": 6291456},
            "short expected length": {"expected_len": 12287, "view_len": 12287},
            "short mapped view": {"view_len": 12287},
            "boundary flag": {"boundary_ok": 0},
            "boundary mismatch": {"boundary": "11,8f,11,94,8e,11,8e"},
            "incomplete stage": {"stage": "map"},
        }
        for digest in ("00000000", "1234abcd", "811c9dc5", "90d1ddc6", "190d1ddc5", "-6f2e223b"):
            cases[f"equal invented digest {digest}"] = dict.fromkeys(
                ("expected_hash", "mapped_hash", "ordinary_hash"), digest)
        for key in ("process", "page_err", "flmp_err", "vm_err", "create",
                    "open_write", "write", "close_write", "mapped_open", "map",
                    "unmap", "mapped_close", "reopen", "read", "close_read"):
            cases[f"nonzero status {key}"] = {key: -1}
            cases[f"unattempted status {key}"] = {key: -32768}
        for key in ("expected_hash", "mapped_hash", "ordinary_hash"):
            cases[f"one incorrect digest {key}"] = {key: "90d1ddc6"}
        for name, fields in cases.items():
            with self.subTest(case=name), self.assertRaises(receipt.ReceiptError):
                receipt.parse_receipt(changed(**fields))

    def test_accepts_allowed_delete_and_extra_capability_bits(self):
        parsed = receipt.parse_receipt(changed(delete_data=0,
                                              flmp_raw="80000001", vm_raw="8000003f"))
        self.assertEqual(parsed["verdict"], "PASS")

    def test_preserves_future_fields(self):
        parsed = receipt.parse_receipt(PASS.strip() + " future=opaque")
        self.assertEqual(parsed["future"], "opaque")

    def test_fail_preserves_raw_errors_sentinels_and_undefined_attributes(self):
        parsed = receipt.parse_receipt(changed(
            verdict="FAIL", stage="flmp_gestalt", flmp_err=-5551, vm_err=-5551,
            flmp_raw="ffffffff", vm_raw="deadbeef", page=-1,
            expected_len=0, view_len=0, delete_data=-32768,
            map=-32768, unmap=-32768, boundary_ok=0,
            expected_hash="00000000", mapped_hash="00000000", ordinary_hash="00000000"))
        self.assertEqual(parsed["flmp_err"], -5551)
        self.assertEqual(parsed["vm_raw"], 0xDEADBEEF)
        self.assertEqual(parsed["unmap"], -32768)
        self.assertEqual(parsed["verdict"], "FAIL")

    def test_rejects_malformed_receipts(self):
        for text in (PASS.replace(" page=4096", ""),
                     PASS.replace("verdict=PASS", "verdict=MAYBE"),
                     PASS.replace("page=4096", "page=garbage"),
                     PASS.replace("boundary=11,8e,11,94,8e,11,8e", "boundary=11,8e"),
                     PASS.replace("boundary=11,8e", "boundary=100,8e"),
                     PASS + PASS):
            with self.subTest(text=text), self.assertRaises(receipt.ReceiptError):
                receipt.parse_receipt(text)

    def test_rejects_hash_mismatch_in_pass(self):
        with self.assertRaises(receipt.ReceiptError):
            receipt.parse_receipt(PASS.replace("ordinary_hash=90d1ddc5", "ordinary_hash=90d1ddc6"))

    def test_rejects_cleanup_failure_in_pass(self):
        with self.assertRaises(receipt.ReceiptError):
            receipt.parse_receipt(PASS.replace("unmap=0", "unmap=-1"))

    def test_rejects_wrong_boundary_bytes_in_pass(self):
        with self.assertRaises(receipt.ReceiptError):
            receipt.parse_receipt(PASS.replace("boundary=11,8e", "boundary=11,8f"))

    def test_accepts_fail_with_unattempted_statuses(self):
        failed = changed(verdict="FAIL", stage="map", map=-108, unmap=-32768)
        self.assertEqual(receipt.parse_receipt(failed)["verdict"], "FAIL")

    def test_rejects_duplicate_field(self):
        with self.assertRaises(receipt.ReceiptError):
            receipt.parse_receipt(PASS.strip() + " page=4096")


if __name__ == "__main__":
    unittest.main()
