"""Exercise the macOS ExtFS backend on owned APFS fixtures."""

from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[3]
FIXTURE = Path(__file__).resolve().parents[1] / "extfs-metadata-fixture"


@unittest.skipUnless(sys.platform == "darwin", "UNMEASURED: requires macOS and APFS")
class TestExtfsMetadataAPFS(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        scratch = tempfile.TemporaryDirectory(prefix="extfs-metadata-")
        cls.addClassCleanup(scratch.cleanup)
        cls.scratch = Path(scratch.name)
        cls.binary = cls.scratch / "extfs-metadata"
        cls.enotsup_binary = cls.scratch / "extfs-metadata-enotsup"
        base_cmd = [
            "c++", "-std=c++17", "-Wall", "-Wextra",
            "-Werror=deprecated-declarations",
            "-I", FIXTURE, "-I", ROOT / "SheepShaver/src/include",
            ROOT / "SheepShaver/src/MacOSX/extfs_macosx.cpp", FIXTURE / "metadata.cpp",
            "-framework", "CoreFoundation",
        ]
        subprocess.run([*base_cmd, "-o", cls.binary], check=True, timeout=60)
        subprocess.run(
            [*base_cmd, "-DFORCE_XATTR_ENOTSUP", "-o", cls.enotsup_binary],
            check=True,
            timeout=60,
        )

    def run_case(self, case, binary=None):
        root = self.scratch / case
        root.mkdir()
        result = subprocess.run(
            [binary or self.binary, case, root], capture_output=True, text=True, timeout=15
        )
        if result.returncode == 77:
            self.skipTest(result.stdout.strip())
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_native_finder_info_and_basilisk_xattrs(self):
        self.run_case("xattrs")

    def test_legacy_finf_mode(self):
        self.run_case("finf", binary=self.enotsup_binary)

    def test_native_resource_forks(self):
        self.run_case("rsrc")

    def test_extended_flags_preserved(self):
        self.run_case("extended_flags")

    def test_folder_no_default_file_flags(self):
        self.run_case("folder_flags")

    def test_case_insensitive_ext_and_alias_strip(self):
        self.run_case("ext_and_alias")

    def test_utf8_filename_fallback_and_null_guard(self):
        self.run_case("filename_conv")

    def test_dynamic_xattrs_without_extfs_pref(self):
        self.run_case("dynamic_xattrs")

    def test_no_deprecated_declarations(self):
        obj = self.scratch / "extfs_macosx.o"
        res = subprocess.run(
            [
                "c++", "-std=c++17", "-Wall", "-Wextra",
                "-Werror=deprecated-declarations",
                "-c",
                "-I", FIXTURE, "-I", ROOT / "SheepShaver/src/include",
                ROOT / "SheepShaver/src/MacOSX/extfs_macosx.cpp",
                "-o", obj,
            ],
            capture_output=True,
            text=True,
            timeout=60,
        )
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)


if __name__ == "__main__":
    unittest.main()
