"""Exercise the macOS ExtFS backend on owned APFS fixtures."""

from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
FIXTURE = Path(__file__).resolve().with_name("extfs-metadata-fixture")


@unittest.skipUnless(sys.platform == "darwin", "UNMEASURED: requires macOS and APFS")
class TestExtfsMetadataAPFS(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        scratch = tempfile.TemporaryDirectory(prefix="extfs-metadata-")
        cls.addClassCleanup(scratch.cleanup)
        cls.scratch = Path(scratch.name)
        cls.binary = cls.scratch / "extfs-metadata"
        subprocess.run(
            [
                "c++", "-std=c++17", "-Wall", "-Wextra",
                "-Wno-deprecated-declarations",  # The shipped backend calls syscall(2).
                "-I", FIXTURE, "-I", ROOT / "SheepShaver/src/include",
                ROOT / "shared/MacOSX/extfs_macosx.cpp", FIXTURE / "metadata.cpp",
                "-framework", "CoreFoundation", "-o", cls.binary,
            ],
            check=True,
            timeout=60,
        )

    def run_case(self, case):
        root = self.scratch / case
        root.mkdir()
        result = subprocess.run(
            [self.binary, case, root], capture_output=True, text=True, timeout=15
        )
        if result.returncode == 77:
            self.skipTest(result.stdout.strip())
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_native_finder_info_and_basilisk_xattrs(self):
        self.run_case("xattrs")

    def test_legacy_finf_mode(self):
        self.run_case("finf")

    def test_native_resource_forks(self):
        self.run_case("rsrc")


if __name__ == "__main__":
    unittest.main()
