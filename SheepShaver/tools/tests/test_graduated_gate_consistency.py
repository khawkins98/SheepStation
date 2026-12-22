"""Offline architecture audit for graduated NewWorld-default selectors (#402).

The C++ catalog is the executable inventory.  Every catalogued production read
must use MachineFrontierGate (or a named accessor implemented in
machine_profile.cpp), and the active reference table must publish the same set.
"""

import re
import unittest
from pathlib import Path

from source_audit import SourceAuditCase, read_source


ROOT = Path(__file__).resolve().parents[3]
PROFILE_CPP = ROOT / "SheepShaver/src/machine/machine_profile.cpp"
PROFILE_HEADER = ROOT / "SheepShaver/src/include/machine_profile.h"
MAIN_UNIX = ROOT / "SheepShaver/src/Unix/main_unix.cpp"
INVENTORY = ROOT / "docs/newworld-boot/GRADUATED-SELECTORS.md"
OFCI_FIDELITY = ROOT / "docs/newworld-boot/OF-CI-FIDELITY.md"
PROFILE_DIR = ROOT / "SheepShaver/tools/boot-profiles"
FLEET_BOOT = ROOT / "SheepShaver/tools/diagnostics/fleet-boot.py"
FLEET_DOC = ROOT / "SheepShaver/tools/README-fleet-boot.md"
CONVERGE = ROOT / "SheepShaver/tools/diagnostics/ss-converge.py"
PRODUCTION_ROOTS = (ROOT / "SheepShaver/src",)
SOURCE_SUFFIXES = {".c", ".cc", ".cpp", ".h", ".hpp", ".m", ".mm"}


def catalog_names() -> list[str]:
    text = read_source(PROFILE_CPP, errors="replace")
    match = re.search(
        r"k_graduated_gates\[\]\s*=\s*\{(?P<body>.*?)\n\};", text, re.DOTALL
    )
    if not match:
        raise AssertionError("could not find code under test: k_graduated_gates literal catalog")
    return re.findall(r'"(NS_[A-Z0-9_]+)"', match.group("body"))


def production_sources():
    for root in PRODUCTION_ROOTS:
        for path in root.rglob("*"):
            if path.suffix not in SOURCE_SUFFIXES or path.name.startswith("test_"):
                continue
            yield path


# The file-level rule "a name starting with test_ is not production" has no
# equivalent inside sheepshaver_glue.cpp, which carries the standalone opcode
# harness in the same translation unit as production glue. These functions are
# harness FIXTURE code: it either admits a hand-launched vector case or executes
# that already-admitted synthetic case. It runs on no boot path. Calls in these
# functions may resolve the explicit fixture profile before memoized gates are
# read; they do not select production boot policy.
#
# This list is deliberately a pinned set of FUNCTION NAMES, not a pattern over
# the ns_test_ prefix: a pattern would let any future function opt itself out of
# the #402/#928 firewall by choosing its own name. Adding an entry is the
# reviewed act. Everything else in these files, harness or not, stays policed.
HARNESS_FIXTURE_FUNCTIONS = {
    "SheepShaver/src/kpx_cpu/sheepshaver_glue_tests.cpp": (
        "ns_test_data_mmu_parse_request",
        "ns_run_one_vector",
    ),
}


def _fixture_line_spans(path, text):
    """Line numbers (1-based) inside this file's pinned harness fixtures."""
    names = HARNESS_FIXTURE_FUNCTIONS.get(path.relative_to(ROOT).as_posix())
    if not names:
        return frozenset()
    lines = text.splitlines()
    covered = set()
    for name in names:
        start = None
        for index, line in enumerate(lines):
            if re.match(r"^\s*(?:static\s+|extern\s+\"C\"\s+)*\w[\w:<>*& ]*\b"
                        + re.escape(name) + r"\s*\(", line):
                start = index
                break
        if start is None:
            raise AssertionError(
                "could not find pinned harness fixture %s; the exemption must "
                "be re-justified or removed, not silently skipped" % name
            )
        depth, opened = 0, False
        for index in range(start, len(lines)):
            depth += lines[index].count("{") - lines[index].count("}")
            opened = opened or "{" in lines[index]
            covered.add(index + 1)
            if opened and depth <= 0:
                break
    return frozenset(covered)


class GraduatedGateConsistencyCase(SourceAuditCase):
    def test_catalog_is_sorted_unique_and_published(self):
        names = catalog_names()
        self.assertEqual(names, sorted(set(names)))
        inventory_text = read_source(INVENTORY, errors="replace")
        ordinary = inventory_text.split("## Ordinary graduated selectors", 1)[1].split(
            "## Special selector", 1
        )[0]
        documented = re.findall(
            r"^\| `(?P<name>NS_[A-Z0-9_]+)` \|",
            ordinary,
            re.MULTILINE,
        )
        # HEAVY has legacy precedence and is intentionally documented in its own
        # table rather than pretending it is an ordinary catalog member.
        self.assertEqual(names, documented)

    def test_no_catalogued_selector_is_reparsed_raw(self):
        names = set(catalog_names())
        offenders = []
        raw = re.compile(
            r'(?:getenv|MachineEnvFlag)\s*\(\s*"(NS_[A-Z0-9_]+)"\s*\)'
        )
        for path in production_sources():
            text = path.read_text(errors="replace")
            fixture_lines = _fixture_line_spans(path, text)
            for line_no, line in enumerate(text.splitlines(), 1):
                if line_no in fixture_lines:
                    continue
                for name in raw.findall(line):
                    if name in names:
                        offenders.append(f"{path.relative_to(ROOT)}:{line_no}:{name}")
        self.assertEqual(
            offenders,
            [],
            "graduated selectors must resolve through MachineFrontierGate; "
            f"raw readers: {offenders}",
        )

    def test_machine_config_owns_all_semantic_selector_reads(self):
        """#928: mutable process state must not become a second machine policy."""
        managed = set(catalog_names()) | {
            "NS_MACHINE",
            "NS_NW_TRAMPOLINE",
            "NS_MMIO_BUS",
            "NS_M18_HEAVY_68K",
            "NS_M18_LIGHT_68K",
            "NS_M18_DEV_ATI",
            "NS_M18_ATI_APERTURES",
            "NS_M18_ATI_AGP_TOPOLOGY",
            "NS_EXPERIMENTAL_ATI_R100_IDENTITY",
            "NS_EXPERIMENTAL_ATI_RAGE128PS_IDENTITY",
        }
        raw = re.compile(
            r'(?:getenv|MachineEnvFlag)\s*\(\s*"(NS_[A-Z0-9_]+)"\s*\)'
        )
        offenders = []
        for path in production_sources():
            if path == PROFILE_CPP:
                continue
            text = path.read_text(errors="replace")
            fixture_lines = _fixture_line_spans(path, text)
            for line_no, line in enumerate(text.splitlines(), 1):
                if line_no in fixture_lines:
                    continue
                for name in raw.findall(line):
                    if name in managed:
                        # The standalone opcode harness has no PrefsInit path;
                        # this one presence check decides whether to construct
                        # its optional machine snapshot and is not a policy
                        # interpretation. The following test pins the adapter.
                        if (
                            path == ROOT / "SheepShaver/src/kpx_cpu/sheepshaver_glue_tests.cpp"
                            and name == "NS_MACHINE"
                        ):
                            continue
                        offenders.append(f"{path.relative_to(ROOT)}:{line_no}:{name}")
        self.assertEqual(
            offenders,
            [],
            "semantic machine selectors must be read only by MachineConfig; "
            f"raw readers: {offenders}",
        )

    def test_machine_config_has_one_boot_initializer_and_harness_adapter(self):
        main = read_source(MAIN_UNIX, errors="replace")
        glue_path = ROOT / "SheepShaver/src/kpx_cpu/sheepshaver_glue_tests.cpp"
        glue = read_source(glue_path, errors="replace")
        self.assertEqual(main.count("MachineConfigInit();"), 1)
        # One boot initializer in the glue's PRODUCTION span. The pinned harness
        # fixture resolves the config again per vector case because opcode entry
        # precedes normal boot initialization; counting those would make this
        # assertion track fixture-case churn instead of the boot seam it guards.
        fixture_lines = _fixture_line_spans(glue_path, glue)
        production_glue = [
            line for line_no, line in enumerate(glue.splitlines(), 1)
            if line_no not in fixture_lines
        ]
        self.assertEqual(
            sum(line.count("MachineConfigInit();") for line in production_glue), 1
        )
        # ...and the fixture span must actually be where the rest live, so a
        # wrong/empty span cannot make the count above pass by excluding nothing.
        # Includes the closed OF/native-owner fixture config capture and the
        # #3161 access_pc fixture inside ns_run_one_vector; opcode entry precedes
        # normal boot configuration there as well.
        # #2210 step 3 removed the vector-unavailable and vector-restart fixture captures (8 -> 6).
        # #3380 item 3 removed the native-A/B and native-cache fixture captures (6 -> 4).
        # ns_run_one_vector captures configuration for both NS_TEST_MACHINE_CONFIG
        # and NS_TEST_JIT_XLATE_STWCX before normal boot configuration (4 -> 6).
        self.assertEqual(glue.count("MachineConfigInit();"), 6)
        self.assertIn('e = getenv("NS_MACHINE");', glue)
        self.assertNotIn("MachineProfileInit", main + glue)

    def test_ati_identity_consumers_use_latched_accessors(self):
        consumers = "\n".join(
            read_source(path, errors="replace")
            for path in (
                MAIN_UNIX,
                ROOT / "SheepShaver/src/machine/openfirmware_ci.cpp",
                ROOT / "SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp",
            )
        )
        self.assertIn("MachineAtiR100IdentityEnabled()", consumers)
        self.assertIn("MachineAtiRage128PsIdentityEnabled()", consumers)
        self.assertNotRegex(
            consumers,
            r'MachineEnvFlag\("NS_EXPERIMENTAL_ATI_(?:R100|RAGE128PS)_IDENTITY"\)',
        )

    def test_ofci_compat_guide_matches_graduated_policy(self):
        """#196: the active fidelity guide must not repeat the pre-#258 default."""
        text = read_source(OFCI_FIDELITY, errors="replace")
        self.assertIn(
            "NewWorld-default-ON through `MachineFrontierGate`",
            text,
        )
        self.assertIn("`NS_M18_OFCI_COMPAT_DRIVERS`", text)
        for stale in (
            "still-default-OFF",
            "which is\nDEFAULT-OFF",
            "flip `NS_M18_OFCI_COMPAT` default-ON",
            "| *(gated off)* | `uni-north` |",
        ):
            self.assertNotIn(stale, text)

    def test_every_frontier_literal_is_catalogued_and_consumed(self):
        names = set(catalog_names())
        consumers = {name: [] for name in names}
        unknown = []
        call = re.compile(r'MachineFrontierGate\("(NS_[A-Z0-9_]+)"\)')
        for path in production_sources():
            for line_no, line in enumerate(path.read_text(errors="replace").splitlines(), 1):
                for name in call.findall(line):
                    where = f"{path.relative_to(ROOT)}:{line_no}"
                    if name not in names:
                        unknown.append(f"{where}:{name}")
                    elif path != PROFILE_CPP or name in (
                        "NS_M18_DISPLAY_DEVICE",
                        "NS_M18_DEV_AWACS",
                    ):
                        consumers[name].append(where)
        self.assertEqual(unknown, [], f"uncatalogued frontier calls: {unknown}")
        missing = sorted(name for name, uses in consumers.items() if not uses)
        self.assertEqual(missing, [], f"catalogued selectors with no production consumer: {missing}")

    def test_fingerprint_emits_all_resolved_catalog_values(self):
        text = read_source(MAIN_UNIX, errors="replace")
        self.assertIn("MachineGraduatedGateCount()", text)
        self.assertIn("MachineGraduatedGateName(i)", text)
        self.assertIn("MachineFrontierGate(name) ? 1 : 0", text)
        self.assertIn("resolved=%s", text)

    def test_profiles_do_not_unset_default_on_selectors_to_make_off_arms(self):
        default_on = set(catalog_names()) | {"NS_M18_HEAVY_68K"}
        offenders = []
        for path in PROFILE_DIR.glob("*.profile"):
            for line_no, line in enumerate(path.read_text(errors="replace").splitlines(), 1):
                if not line.startswith("UNSET="):
                    continue
                removed = set(re.findall(r"NS_[A-Z0-9_]+", line))
                for name in sorted(removed & default_on):
                    offenders.append(f"{path.name}:{line_no}:{name}")
        self.assertEqual(
            offenders,
            [],
            "default-on off arms must pin =0, not delete the selector: "
            f"{offenders}",
        )

    def test_heavy_keeps_the_named_legacy_precedence_accessor(self):
        combined = read_source(PROFILE_CPP, errors="replace") + read_source(
            PROFILE_HEADER, errors="replace"
        )
        self.assertIn("MachineHeavy68kEnabledForProfile", combined)
        self.assertNotIn("NS_M18_HEAVY_68K", catalog_names())

    def test_ddmin_treats_deletion_as_delta_and_requires_resolved_proof(self):
        fleet = read_source(FLEET_BOOT, errors="replace")
        docs = read_source(FLEET_DOC, errors="replace")
        converge = read_source(CONVERGE, errors="replace")
        marker = "delta-over-slot-and-machine-defaults"
        self.assertIn(marker, fleet)
        self.assertIn(marker, docs)
        self.assertIn("PROFILE_CPP", fleet)
        self.assertIn("expected_resolved_tags()", fleet)
        self.assertIn("actual == expected", fleet)
        self.assertIn('resolved_policy_complete(res) and ref["pred"](res)', fleet)
        self.assertIn('"resolved_policy": res.get("resolved_policy")', fleet)
        self.assertIn('[slot_boot, "--print-resolved"]', fleet)
        self.assertNotRegex(
            docs + converge,
            r"no\s+`?NS_M18_TRAMPOLINE`?\s*(?:=>|⇒).*no\s+HEAVY",
        )


if __name__ == "__main__":
    unittest.main()
