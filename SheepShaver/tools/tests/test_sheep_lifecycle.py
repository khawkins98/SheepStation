"""Offline tests for the profile-declared guest-OS lifecycle contract (#974).

The harness used to hardcode `[SYSV] osVersion=0x0921` per profile, so a 9.0.4 or 9.1
boot that reached Finder would have been reported FAIL by our own gate. These tests hold
both halves of the replacement: a non-9.2.1 pass is EXPRESSIBLE, and expressing it did
not weaken anything -- a wrong-version marker still fails, and a profile that declares no
System is refused rather than passed.

Run: python3 -m unittest test_sheep_lifecycle   (from SheepShaver/tools/)
"""

import unittest

import sys as _ns_sys; from pathlib import Path as _NsPath; _ns_tools = str(_NsPath(__file__).resolve().parents[1]); _ns_tools in _ns_sys.path or _ns_sys.path.insert(0, _ns_tools)
from sheeplib import lifecycle, profiles

CUTOVER_921 = (
    "[ROM-COMPAT-CUTOVER] COMMITTED: sealed plan 88/88, writes=1637, "
    "runtime publications=9, legacy-mutators=skipped, identity=ec86128e, "
    "adb=502fd750/500098a2, ticks-r24=5000bbd2, "
    "exc=1:50315624-50315640/503244e4-50324528, sony=00000000"
)


class GuestOsNameCase(unittest.TestCase):
    """The name is a BCD rule, not a per-identity table -- new versions need no edit."""

    def test_bcd_word_names_its_release(self):
        self.assertEqual(lifecycle.guest_os_name(0x0921), "Mac OS 9.2.1")
        self.assertEqual(lifecycle.guest_os_name(0x0922), "Mac OS 9.2.2")
        self.assertEqual(lifecycle.guest_os_name(0x0904), "Mac OS 9.0.4")
        self.assertEqual(lifecycle.guest_os_name(0x0860), "Mac OS 8.6")

    def test_zero_bugfix_nibble_is_dropped_as_apple_names_it(self):
        self.assertEqual(lifecycle.guest_os_name(0x0910), "Mac OS 9.1")
        self.assertEqual(lifecycle.guest_os_name(0x0900), "Mac OS 9.0")

    def test_a_non_bcd_word_names_no_release(self):
        for bad in (0x09A1, 0x0F21, 0xFFFF):
            with self.subTest(word=bad):
                with self.assertRaises(lifecycle.LifecycleContractError):
                    lifecycle.guest_os_name(bad)


class FromExpectCase(unittest.TestCase):
    def test_a_declared_system_and_cutover_are_read_back_exactly(self):
        expect = ";;".join((CUTOVER_921, "[SYSV] osVersion=0x0921", "[READY] desktop settled"))
        contract = lifecycle.from_expect(expect, "example")
        self.assertEqual(contract.sysv_marker, "[SYSV] osVersion=0x0921")
        self.assertEqual(contract.os_version, 0x0921)
        self.assertEqual(contract.guest_os, "Mac OS 9.2.1")
        self.assertEqual(contract.cutover_record, CUTOVER_921)
        self.assertTrue(contract.has_rom_cutover_contract)

    def test_a_non_921_system_is_expressible(self):
        contract = lifecycle.from_expect("[SYSV] osVersion=0x0904;;[READY]", "example-904")
        self.assertEqual(contract.os_version, 0x0904)
        self.assertEqual(contract.guest_os, "Mac OS 9.0.4")
        self.assertFalse(contract.has_rom_cutover_contract)

    def test_declaring_no_system_is_refused_not_wildcarded(self):
        for expect in ("", "[READY] desktop settled", "[SYSV] something else"):
            with self.subTest(expect=expect):
                with self.assertRaises(lifecycle.LifecycleContractError):
                    lifecycle.from_expect(expect, "example")

    def test_a_malformed_or_ambiguous_declaration_is_refused(self):
        with self.assertRaises(lifecycle.LifecycleContractError):
            lifecycle.from_expect("[SYSV] osVersion=0x921", "example")
        with self.assertRaises(lifecycle.LifecycleContractError):
            lifecycle.from_expect(
                "[SYSV] osVersion=0x0921;;[SYSV] osVersion=0x0904", "example")
        with self.assertRaises(lifecycle.LifecycleContractError):
            lifecycle.from_expect(
                ";;".join((CUTOVER_921, CUTOVER_921.replace("identity=ec86128e",
                                                            "identity=ed26a1ef"),
                           "[SYSV] osVersion=0x0921")), "example")

    def test_a_repeated_identical_declaration_is_not_ambiguous(self):
        contract = lifecycle.from_expect(
            "[SYSV] osVersion=0x0921;;[READY];;[SYSV] osVersion=0x0921", "example")
        self.assertEqual(contract.os_version, 0x0921)


class CommittedProfilesCase(unittest.TestCase):
    """The real committed profiles, resolved through the real ss-slot-boot.sh."""

    def test_supported_newworld_lifecycle_profiles_declare_their_exact_system(self):
        expected = {
            "newworld-e2e": (0x0921, CUTOVER_921),
            "newworld-e2e-idlewait-off": (0x0921, CUTOVER_921),
            "newworld-e2e-v0221": (0x0910, None),
            "newworld-e2e-v0224": (0x0921, None),
            "newworld-e2e-v0228": (0x0922, None),
        }
        for name, (version, record) in expected.items():
            with self.subTest(profile=name):
                contract = lifecycle.for_profile(name)
                self.assertEqual(contract.os_version, version)
                self.assertTrue(contract.has_rom_cutover_contract)
                if record is not None:
                    self.assertEqual(contract.cutover_record, record)

    def test_the_committed_904_pair_can_express_a_non_921_pass(self):
        contract = lifecycle.for_profile("heavy-ata-aim-addbus-v0213-904")
        self.assertEqual(contract.os_version, 0x0904)
        self.assertEqual(contract.guest_os, "Mac OS 9.0.4")
        self.assertNotEqual(contract.sysv_marker,
                            lifecycle.for_profile("newworld-e2e").sysv_marker)

    def test_every_profile_that_expects_a_system_declares_a_parseable_one(self):
        for name in profiles.list_profiles():
            resolved = profiles.resolve_profile(name)
            if lifecycle.SYSV_PREFIX not in resolved.expect:
                continue
            with self.subTest(profile=name):
                contract = lifecycle.for_profile(name)
                self.assertTrue(contract.guest_os.startswith("Mac OS "))

    def test_an_unknown_profile_is_refused(self):
        with self.assertRaises(profiles.ProfileError):
            lifecycle.for_profile("no-such-profile-974")


if __name__ == "__main__":
    unittest.main()
