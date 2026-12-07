import json
import re
import unittest
from pathlib import Path


HERE = Path(__file__).resolve().parent


class TN2011ContractTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.header = (HERE / "tn2011_file_mapping.h").read_text()
        cls.manifest = json.loads((HERE / "tn2011_manifest.json").read_text())

    def test_exact_public_function_subset(self):
        declared = re.findall(r"^OSErr\s+(\w+)\s*\(", self.header, re.MULTILINE)
        self.assertEqual(declared, self.manifest["functions"])

    def test_opaque_ids_and_option_aliases(self):
        for name in self.manifest["opaque_ids"]:
            self.assertRegex(
                self.header, rf"typedef struct Opaque{name} \*{name};")
        for name in self.manifest["option_bits_aliases"]:
            self.assertIn(f"typedef OptionBits {name};", self.header)

    def test_constants_have_compile_time_assertions(self):
        for name, value in self.manifest["constants"].items():
            self.assertIn(name, self.header)
            self.assertRegex(
                self.header,
                rf"\[\({re.escape(name)} == {re.escape(value)}\) \? 1 : -1\]",
            )

    def test_probe_uses_only_manifest_functions(self):
        source = (HERE / "file_mapping_probe.c").read_text()
        used = {name for name in self.manifest["functions"] if f"{name}(" in source}
        self.assertEqual(used, set(self.manifest["functions"]))


if __name__ == "__main__":
    unittest.main()
