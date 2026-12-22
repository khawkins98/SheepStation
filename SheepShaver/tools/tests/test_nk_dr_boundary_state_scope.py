"""Source/build firewall for the NanoKernel/DR boundary state (#1081).

The boundary state is emulator metadata. These checks fail the build if it
acquires a production consumer, an address/translation authority surface, a
guest-memory path, a CPU/JIT layout field, or a JSON/PC admission rule -- and
if the test-only #1053 fixture transcription drifts from the versioned
manifests it mirrors.

Scope note: the earlier revision of this file scanned only SheepShaver/src, so
a rom-harness or shared/ consumer passed green, and it matched only the bare
include basename and the class name, so a path-qualified include using only the
header-only value types also passed. It now scans the whole repository, matches
any include resolving to the header, pins every boundary-specific type name,
and pins the exact public surface -- because a blacklist cannot stop a NAMED
address accessor or an Unknown-to-Known setter, which is the regression that
would actually matter.
"""

import json
import re
import subprocess
import unittest
from pathlib import Path

SHEEPSHAVER = Path(__file__).resolve().parents[2]
REPO = SHEEPSHAVER.parent
SEAMS = SHEEPSHAVER / "tools" / "nk-dr-seams" / "v1"

HEADER = SHEEPSHAVER / "src" / "include" / "nk_dr_boundary_state.hpp"
IMPL = SHEEPSHAVER / "src" / "machine" / "nk_dr_boundary_state.cpp"
TEST = SHEEPSHAVER / "src" / "machine" / "tests" / "test_nk_dr_boundary_state.cpp"
FIXTURES = SHEEPSHAVER / "src" / "machine" / "tests" / "test_nk_dr_boundary_fixtures.h"

PRODUCTION = (HEADER, IMPL)

OBSERVER_REL = "SheepShaver/src/machine/nk_dr_boundary_observer.cpp"
OBSERVER_HDR_REL = "SheepShaver/src/include/nk_dr_boundary_observer.h"
HEADER_REL = "SheepShaver/src/include/nk_dr_boundary_state.hpp"
IMPL_REL = "SheepShaver/src/machine/nk_dr_boundary_state.cpp"
TEST_REL = "SheepShaver/src/machine/tests/test_nk_dr_boundary_state.cpp"
FIXTURES_REL = "SheepShaver/src/machine/tests/test_nk_dr_boundary_fixtures.h"

# The header defines the types; the impl and the test are the only users. The
# fixture header names types only in its explanatory comment.
# The authenticated observer is the sole production consumer. Every other
# guard below still applies to it.
ALLOWED = {HEADER_REL, IMPL_REL, TEST_REL, FIXTURES_REL, OBSERVER_REL}
INCLUDERS = {IMPL_REL, TEST_REL, OBSERVER_REL}

# Execution engines may call the observer's C entry points and nothing else.
ENGINES = [
    "SheepShaver/src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit.cpp",
    "SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp",
    "SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp",
    "SheepShaver/src/Unix/main_unix.cpp",
]

# The focused gate target lives in SheepShaver/Makefile; the compile rule lives
# in the machine Makefile. Nothing else may mention the translation unit.
BUILD_FILES = {
    "SheepShaver/Makefile",
    "SheepShaver/src/machine/Makefile",
    # 6a links the state and its observer into the emulator. Still not the
    # rom-harness, and still not any other build file.
    "SheepShaver/src/Unix/Makefile.in",
}

# Deliberately wider than the tree needs today: a new translation-unit suffix
# must not become a silent hole in the firewall.
SOURCE_SUFFIXES = {
    ".c", ".cc", ".cp", ".cpp", ".cxx", ".c++", ".m", ".mm",
    ".h", ".hh", ".hpp", ".hxx", ".h++", ".inc", ".ipp", ".tcc", ".i", ".ii",
}
SKIP_DIRS = {".git", "node_modules", "target", ".venv", "__pycache__"}

# Every boundary-specific type. NkDrBoundaryState alone is not enough: the
# value types are header-only and link-free, so a consumer could use StackRef
# or FrameClaim without ever naming the state class. (newsheep::nkdr is NOT
# usable as a token -- guest_address.hpp shares that namespace.)
BOUNDARY_TYPES = [
    "NkDrBoundaryState", "BoundaryStatus", "BoundaryTxn", "BoundaryReceipt",
    "BoundarySnapshot", "ContextFrame", "FrameClaim", "FrameKind", "TypedRef",
    "StreamRef", "TargetRef", "ReturnRef", "StackRef", "StrongId",
    "StorageObservation", "TxnFamily", "TxnPhase", "TxnDirection", "TxnEffect",
    "StreamRealm", "RefEncoding", "ClaimState",
]

# Tokens that would turn observer metadata into an authority or a guest-memory
# path. None may appear in the production header or implementation.
FORBIDDEN_IN_PRODUCTION = [
    "TranslationWitness", "TranslationEvidenceCandidate", "guest_address.hpp",
    "guest_data_mmu", "guest_instruction_mmu", "paged_mmu", "resolved_pa",
    "RAMBase", "NATMEM", "powerpc_cpu", "powerpc_registers", "ReadMacInt",
    "WriteMacInt", "vm_read", "vm_write", "vm_ptr", "Host_", "sysdeps.h",
    "callback", "provider", "register_",
]

# The public contract may not name a host address or a raw pointer type.
FORBIDDEN_IN_HEADER = ["void *", "void*", "uintptr_t", "intptr_t"]

# Lower-case address vocabulary. The enumerators MachinePhysical and
# MachinePointer are the legitimate realm/encoding words and are capitalized,
# so this case-sensitive check does not collide with them.
ADDRESS_VOCABULARY = [
    "addr", "address", "pointer", "physical", "operand", "host", "offset", "bits",
]

# Pinned public surface. Adding a member here is a deliberate act that must be
# reviewed against the no-forge boundary, not an accident.
TYPED_REF_PUBLIC = [
    "TypedRef", "unknown", "known", "kind", "realm", "encoding", "state",
    "producer", "owner", "generation", "is_known", "same_claim",
]
STATE_PUBLIC = [
    "NkDrBoundaryState", "initialize", "initialized", "depth", "generation",
    "has_pending", "pending", "root", "top", "frame_at",
    "stage_control_transfer", "stage_exception", "stage_return",
    "stage_mixed_mode_enter", "stage_mixed_mode_exit",
    "stage_host_reentry_enter", "stage_host_reentry_exit",
    "stage_context_switch_save", "stage_context_switch_restore",
    "validate", "mark_operated", "commit", "abort_pending",
    "censor_committed",
    "observe_restartable_data_storage_exception",
    "observe_restartable_instruction_storage_exception",
    # Stack authority is asked at the point of use, not enforced at
    # frame admission. Adding it here is the deliberate act a contract change
    # is supposed to require.
    "stack_authority", "snapshot",
]

COMMENT_RE = re.compile(r"/\*.*?\*/|//[^\n]*", re.S)


def repo_visible_files():
    """Tracked files plus new untracked ones, honouring .gitignore.

    Build output must not be scanned: SheepShaver/src/Unix/Makefile is
    generated from Makefile.in and is gitignored, and scanning it made the
    build-file guard fail on a configured tree while passing in CI. Scanning
    what git can see keeps the guard identical in both places, and also drops
    the autoconf conftest sources that appear and vanish mid-build.
    """
    out = subprocess.run(
        ["git", "-C", str(REPO), "ls-files", "--cached", "--others",
         "--exclude-standard", "-z"],
        capture_output=True, text=True, check=True, timeout=60).stdout
    return {REPO / name for name in out.split("\0") if name}


def code_only(text):
    """Strip comments: this firewall polices the API, not the prose that
    explains why a token is banned."""
    return COMMENT_RE.sub(" ", text)


def source_files():
    for path in sorted(repo_visible_files()):
        if not path.is_file() or path.suffix.lower() not in SOURCE_SUFFIXES:
            continue
        if any(part in SKIP_DIRS for part in path.parts):
            continue
        try:
            yield path, path.read_text(encoding="utf-8", errors="replace")
        except (FileNotFoundError, OSError):
            # Autoconf creates and deletes conftest sources during shared
            # builds; those transient files are not repository users.
            continue


# A C++11 raw string literal is DATA the compiler never resolves as a name, so a
# boundary type mentioned inside one is not a consumer. This matters because
# docs/newworld-boot/addresses.tsv is generated into ns_m18_addresses.inc as one
# raw literal, and its prose "meaning" column discusses BoundaryState frames and
# StackRef minting -- which made this firewall report the generated data table as
# a source-level user of the types it exists to contain.
#
# Comments are deliberately NOT stripped here: this file's ALLOWED set already
# admits the fixture header on exactly that basis, and keeping prose in scope is
# what forces a new mention to be declared rather than buried in a comment.
RAW_STRING_RE = re.compile(r'R"([^()\\ ]{0,16})\(.*?\)\1"', re.DOTALL)


def literal_free(text):
    return RAW_STRING_RE.sub(" ", text)


def files_matching(pattern):
    return {
        path.relative_to(REPO).as_posix()
        for path, text in source_files()
        if pattern.search(literal_free(text))
    }


def public_members(class_name):
    """Declarations at one-tab indent in a class's public section. Bodies are
    indented deeper, so call expressions inside them are not picked up."""
    text = HEADER.read_text(encoding="utf-8")
    start = text.index("class %s {" % class_name)
    body = text[start:]
    end = body.find("\nprivate:")
    body = body[:end if end != -1 else len(body)]
    body = body[body.index("public:"):]
    names = []
    for line in code_only(body).splitlines():
        match = re.match(r"^\t(?!\t)[^;{}]*?([A-Za-z_]\w*)\s*\(", line)
        if match:
            names.append(match.group(1))
    return names


class BoundaryStateScopeTest(unittest.TestCase):
    def test_expected_files_exist(self):
        for path in (HEADER, IMPL, TEST, FIXTURES):
            self.assertTrue(path.is_file(), "missing %s" % path)

    # ---------------------------------------------------- no production reach

    def test_no_source_file_anywhere_includes_the_header(self):
        # Matches any include that resolves to the header, path-qualified or
        # not, so "../include/nk_dr_boundary_state.hpp" cannot slip through.
        includers = files_matching(
            re.compile(r'#\s*include\s+["<][^">]*nk_dr_boundary_state\.hpp[">]')
        )
        self.assertEqual(includers, INCLUDERS)

    def test_no_source_file_anywhere_names_a_boundary_type(self):
        pattern = re.compile(r"\b(?:%s)\b" % "|".join(BOUNDARY_TYPES))
        self.assertEqual(files_matching(pattern), ALLOWED)

    def test_fixture_transcription_is_test_only(self):
        users = files_matching(
            re.compile(r'#\s*include\s+["<][^">]*test_nk_dr_boundary_fixtures\.h[">]')
        )
        self.assertEqual(users, {TEST_REL})

    def test_only_the_machine_test_builds_it(self):
        # Header-only use links without naming the .cpp, so the object-list
        # check above is backstopped by the type scan; this catches the rest.
        builders = set()
        for path in sorted(repo_visible_files()):
            if not path.is_file():
                continue
            if path.name not in {"Makefile", "Makefile.in", "Makefile.am",
                                 "configure.ac", "CMakeLists.txt"}:
                continue
            if any(part in SKIP_DIRS for part in path.parts):
                continue
            if "nk_dr_boundary_state" in path.read_text(encoding="utf-8", errors="replace"):
                builders.add(path.relative_to(REPO).as_posix())
        self.assertEqual(builders, BUILD_FILES)

    # ------------------------------------------------------- no authority API

    def test_execution_engines_touch_only_the_observer_c_api(self):
        # The JIT/CPU/glue may call observer C APIs and must never name a
        # boundary type: that is what keeps the state out of layouts the JIT
        # bakes offsets into.
        pattern = re.compile(r"\b(?:%s)\b" % "|".join(BOUNDARY_TYPES))
        for rel in ENGINES:
            path = REPO / rel
            if not path.is_file():
                continue
            text = code_only(path.read_text(encoding="utf-8", errors="replace"))
            found = pattern.findall(text)
            self.assertEqual(found, [], "%s must not name a boundary type" % rel)

    def test_observer_reads_no_guest_memory(self):
        # The authenticated observer may update emulator-private BoundaryState,
        # but reading guest state here would let residue masquerade as proof.
        text = code_only((REPO / OBSERVER_REL).read_text(encoding="utf-8"))
        for token in ("ReadMacInt", "WriteMacInt", "vm_read", "vm_write",
                      "NATMEM", "RAMBase", "gpr[", "powerpc_registers"):
            self.assertNotIn(token, text,
                             "observer must not name %s" % token)

    def test_production_sources_take_no_authority(self):
        for path in PRODUCTION:
            text = code_only(path.read_text(encoding="utf-8"))
            for token in FORBIDDEN_IN_PRODUCTION:
                self.assertNotIn(token, text, "%s must not name %s" % (path.name, token))

    def test_public_header_exposes_no_host_address(self):
        text = code_only(HEADER.read_text(encoding="utf-8"))
        for token in FORBIDDEN_IN_HEADER:
            self.assertNotIn(token, text, "header must not name %s" % token)

    def test_public_header_uses_no_address_vocabulary(self):
        text = code_only(HEADER.read_text(encoding="utf-8"))
        for token in ADDRESS_VOCABULARY:
            self.assertNotRegex(
                text, r"\b" + token + r"\b",
                "header must not name '%s': observer metadata carries identity "
                "and provenance, never operands" % token,
            )

    def test_typed_ref_public_surface_is_pinned(self):
        # A blacklist cannot catch "uint32_t address() const" or
        # "void set_realm(...)". Pinning the surface can.
        self.assertEqual(public_members("TypedRef"), TYPED_REF_PUBLIC)

    def test_state_public_surface_is_pinned(self):
        self.assertEqual(public_members("NkDrBoundaryState"), STATE_PUBLIC)

    def test_header_includes_stay_freestanding(self):
        includes = set(
            re.findall(r'#include\s+[<"]([^">]+)[">]', HEADER.read_text(encoding="utf-8"))
        )
        self.assertEqual(includes, {"stdint.h", "stddef.h"})

    def test_storage_observations_cannot_mutate(self):
        # Const-ness, not a test assertion, is what guarantees a restartable
        # DSI/ISI leaves the pending transaction byte-identical.
        text = HEADER.read_text(encoding="utf-8")
        for name in (
            "observe_restartable_data_storage_exception",
            "observe_restartable_instruction_storage_exception",
        ):
            self.assertRegex(text, re.escape(name) + r"\(\) const;")

    def test_production_carries_no_pc_or_opcode_admission(self):
        manifest = json.loads((SEAMS / "v02.27.json").read_text())
        keys = [event["adapter_key"] for event in manifest["events"]]
        for reject in manifest["explicit_rejects"]:
            keys.extend(entry["adapter_key"] for entry in reject["known_adapters"])
        for path in PRODUCTION:
            text = code_only(path.read_text(encoding="utf-8"))
            self.assertNotIn(".json", text)
            self.assertNotIn(manifest["manifest_id"], text)
            for key in keys:
                self.assertNotIn(key["pc"], text)
                self.assertNotIn(key["pc"][2:], text)
                self.assertNotIn(key["opcode_be"], text)

    # ------------------------------------------------ fixture drift guard

    def fixture_entries(self, macro):
        text = FIXTURES.read_text(encoding="utf-8")
        # Indentation is irrelevant to the preprocessor, so any leading
        # whitespace counts. Anchoring on a literal tab let a space-indented
        # entry compile into the tables while staying invisible here.
        return re.findall(r"^[ \t]*" + macro + r"\(([^)]*)\)", text, re.M)

    @staticmethod
    def split_args(raw):
        return [arg.strip().strip('"') for arg in raw.split(",")]

    def entries(self, macro):
        return [self.split_args(raw) for raw in self.fixture_entries(macro)]

    def test_fixture_scenarios_match_the_oracle(self):
        oracle = json.loads((SEAMS / "v02.27-oracle.json").read_text())
        expected = []
        for scenario in oracle["scenarios"]:
            parents = scenario["external_parent_transactions"]
            self.assertLessEqual(len(parents), 1, scenario["id"])
            expected.append([scenario["id"], parents[0] if parents else ""])
        self.assertEqual(self.entries("NS_FIXTURE_SCENARIO"), expected)

    def test_fixture_events_match_the_oracle(self):
        oracle = json.loads((SEAMS / "v02.27-oracle.json").read_text())
        expected = [
            [
                scenario["id"], event["alias"], event["event_id"],
                event["transaction"], str(event["ordinal"]),
            ]
            for scenario in oracle["scenarios"]
            for event in scenario["events"]
        ]
        self.assertEqual(self.entries("NS_FIXTURE_EVENT"), expected)

    def test_fixture_rejects_and_families_match_the_manifest(self):
        manifest = json.loads((SEAMS / "v02.27.json").read_text())
        self.assertEqual(
            self.entries("NS_FIXTURE_REJECT"),
            [[r["id"], r["family"]] for r in manifest["explicit_rejects"]],
        )
        self.assertEqual(
            self.entries("NS_FIXTURE_FAMILY"),
            [[f["id"], f["status"]] for f in manifest["families"]],
        )

    def test_rejected_families_are_admitted_nowhere(self):
        manifest = json.loads((SEAMS / "v02.27.json").read_text())
        oracle = json.loads((SEAMS / "v02.27-oracle.json").read_text())
        rejected = {reject["family"] for reject in manifest["explicit_rejects"]}
        # The admission namespaces a reject could actually collide with are the
        # manifest's conditional-admit families and the fixture event ids -- not
        # the oracle scenario ids, which are named differently by construction.
        admitted_families = {family["id"] for family in manifest["families"]}
        self.assertEqual(rejected & admitted_families, set())
        event_ids = {event["id"] for event in manifest["events"]}
        self.assertEqual(rejected & event_ids, set())
        scenario_ids = {scenario["id"] for scenario in oracle["scenarios"]}
        self.assertEqual(rejected & scenario_ids, set())
        transcribed = {row[0] for row in self.entries("NS_FIXTURE_SCENARIO")}
        self.assertEqual(rejected & transcribed, set())
        self.assertIn("context-save-restore", rejected)


if __name__ == "__main__":
    unittest.main()
