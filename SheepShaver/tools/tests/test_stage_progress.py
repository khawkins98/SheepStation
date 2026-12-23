#!/usr/bin/env python3
import io
import hashlib
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

TOOLS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLS))
from sheeplib import catalog, software_stage  # noqa: E402


class Response(io.BytesIO):
    def __init__(self, body: bytes, length):
        super().__init__(body)
        self.headers = {} if length is None else {"Content-Length": str(length)}
    def __enter__(self): return self
    def __exit__(self, *_args): self.close()


class StageProgressTests(unittest.TestCase):
    def test_download_reports_measured_total_and_unknown_total(self):
        for supplied_total, expected_total in ((3, 3), (None, None), ("invalid", None), (-1, None)):
            events = []
            with tempfile.TemporaryDirectory() as temp, mock.patch.object(
                    catalog.urllib.request, "urlopen",
                    return_value=Response(b"abc", supplied_total)):
                catalog._download("https://example.invalid/file", Path(temp) / "out",
                                  progress=lambda phase, **values: events.append((phase, values)))
            self.assertEqual(events[-1][1], {"completed": 3, "total": expected_total})

    def test_download_drops_a_disproved_total_to_indeterminate(self):
        events = []
        with tempfile.TemporaryDirectory() as temp, mock.patch.object(
                catalog.urllib.request, "urlopen", return_value=Response(b"abc", 0)):
            catalog._download("https://example.invalid/file", Path(temp) / "out",
                              progress=lambda phase, **values: events.append((phase, values)))
        self.assertEqual(events[0][1], {"completed": 0, "total": 0})
        self.assertEqual(events[-1][1], {"completed": 3, "total": None})

    def test_fetch_cancellation_removes_its_partial_and_keeps_complete_cache(self):
        body = b"download body"
        entry = catalog.Entry("slow", "Slow", "internet-archive", "https://example.invalid",
                              "", "item", "file.zip", hashlib.sha256(body).hexdigest())
        with tempfile.TemporaryDirectory() as temp, mock.patch.object(
                catalog.urllib.request, "urlopen", return_value=Response(body, len(body))):
            root = Path(temp)
            completed = root / "already-complete.img"
            completed.write_bytes(b"keep")
            def cancel(_phase, **values):
                if values.get("completed"):
                    raise OSError("cancelled")
            with self.assertRaises(catalog.CatalogError):
                catalog.resolve(entry, cache_dir=root, progress=cancel)
            self.assertEqual(completed.read_bytes(), b"keep")
            self.assertEqual(list(root.glob("*.partial")), [])

    def test_verify_cancellation_removes_its_partial_and_keeps_complete_cache(self):
        body = b"download body"
        entry = catalog.Entry("slow", "Slow", "internet-archive", "https://example.invalid",
                              "", "item", "file.zip", hashlib.sha256(body).hexdigest())
        with tempfile.TemporaryDirectory() as temp, mock.patch.object(
                catalog.urllib.request, "urlopen", return_value=Response(body, len(body))):
            root = Path(temp)
            completed = root / "already-complete.img"
            completed.write_bytes(b"keep")
            def cancel(phase, **_values):
                if phase == "verify":
                    raise OSError("cancelled")
            with self.assertRaises(OSError):
                catalog.resolve(entry, cache_dir=root, progress=cancel)
            self.assertEqual(completed.read_bytes(), b"keep")
            self.assertEqual(list(root.glob("*.partial")), [])

    @unittest.skipIf(
        sys.platform != "darwin" or not Path("/usr/bin/xattr").exists(),
        "source_key() reads FinderInfo via /usr/bin/xattr, macOS-only",
    )
    def test_cancel_shaped_failure_removes_only_its_partial(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            source = root / "source"
            source.mkdir()
            (source / "file").write_bytes(b"source")
            completed = root / "completed.img"
            completed.write_bytes(b"keep")
            with mock.patch.object(software_stage, "normalize", side_effect=KeyboardInterrupt):
                with self.assertRaises(KeyboardInterrupt):
                    software_stage.stage(source, cache_dir=root)
            self.assertEqual(completed.read_bytes(), b"keep")
            self.assertEqual(list(root.glob("*.partial")), [])


if __name__ == "__main__": unittest.main()
