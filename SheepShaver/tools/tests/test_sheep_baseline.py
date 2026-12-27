"""Offline tests for the #381 committed baseline contract and generated evidence."""

import hashlib
import tempfile
import unittest
from copy import deepcopy
from datetime import datetime, timezone
from pathlib import Path

import sys as _ns_sys; from pathlib import Path as _NsPath; _ns_tools = str(_NsPath(__file__).resolve().parents[1]); _ns_tools in _ns_sys.path or _ns_sys.path.insert(0, _ns_tools)
from sheeplib import baseline


class BaselineEvidenceCase(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        self.addCleanup(self.tmp.cleanup)
        self.assets = self.root / "assets"
        self.assets.mkdir()
        self.prefs = self.root / "prefs"
        self.prefs.write_text("machine newworld\n")
        self.rom = self._asset("rom.bin", b"rom")
        self.iso = self._asset("install.iso", b"iso-image")
        self.disk = self._asset("boot.dsk", b"boot-disk")
        self.binary = self._asset("SheepShaver", b"executable")
        self.binary.chmod(0o755)
        self.asset_manifest = self.root / "assets.toml"
        self.asset_manifest.write_text(f"""
version = 1
[defaults]
md5_max_bytes = 1048576
[assets.rom-newworld]
filename = "rom.bin"
size = {self.rom.stat().st_size}
[assets.iso-921]
filename = "install.iso"
size = {self.iso.stat().st_size}
[assets.disk-ata-921]
filename = "boot.dsk"
size = {self.disk.stat().st_size}
[assets.trampoline-elf]
filename = "MacOS.elf"
optional = true
size = 10
""")
        self.slot_boot = self.root / "slot.sh"
        self.slot_boot.write_text(f"""#!/bin/sh
cat <<'OUT'
profile=newworld-e2e
chain=heavy newworld-e2e
label=newworld-e2e
timeout=240
prefs={self.prefs}
binary=/tmp/SheepShaver
env=NS_M18_TRAMPOLINE=1 NS_M18_DEV_ATA=1
env_defaults=
expect=[READY]
absent=
reached=
assets=rom-newworld trampoline-elf iso-921
ata_image=disk-ata-921
OUT
""")
        self.slot_boot.chmod(0o755)
        self.contract_path = self.root / "baseline.toml"
        self.contract_path.write_text(f"""
schema_version = 1
id = "test-baseline"
status = "candidate"
profile = "newworld-e2e"
guest_os = "Mac OS 9.2.1"
host_os = "Darwin"
host_arch = "arm64"
identity_assets = ["rom-newworld", "iso-921"]
optional_assets = ["trampoline-elf"]
source_media_asset = "iso-921"
source_media_policy = "transient-locked-ata-wrapper"
source_media_immutable = true
minimum_release_runs = 5
require_clean_worktree = true
blocked_by = []
[asset_sha256]
rom-newworld = "{hashlib.sha256(b'rom').hexdigest()}"
iso-921 = "{hashlib.sha256(b'iso-image').hexdigest()}"
[expected]
machine_profile = "newworld"
[lifecycle]
markers = ["[READY]", "[DUMP-DONE]"]
""")

    def _asset(self, name, data):
        path = self.assets / name
        path.write_bytes(data)
        return path

    def evidence(self, *, binary_path=None, source_media_path=None,
                 ambient_env=None, worktree_dirty=False):
        contract = baseline.load_contract(self.contract_path)
        return baseline.generate_evidence(
            contract,
            slot_boot=self.slot_boot,
            asset_manifest_path=self.asset_manifest,
            user_config_path=self.root / "no-user-config.toml",
            repo_assets_dir=self.assets,
            repo_root=self.root,
            binary_path=binary_path or self.binary,
            source_media_path=source_media_path,
            require_fresh_binary=False,
            ambient_env={} if ambient_env is None else ambient_env,
            host_system="Darwin",
            host_machine="arm64",
            git_head="0123456789abcdef",
            worktree_dirty=worktree_dirty,
            now=lambda: datetime(2026, 7, 26, tzinfo=timezone.utc),
        )

    def test_full_hash_evidence_and_optional_rom_derivation(self):
        evidence = self.evidence()
        self.assertEqual(evidence["assets"]["iso-921"]["sha256"],
                         hashlib.sha256(b"iso-image").hexdigest())
        self.assertEqual(evidence["assets"]["trampoline-elf"], {
            "present": False,
            "source": "derived-from-rom",
            "identity": "covered by rom-newworld",
        })
        self.assertEqual(evidence["media"], {
            "source_asset": "iso-921",
            "policy": "transient-locked-ata-wrapper",
            "source_immutable": True,
        })
        self.assertEqual(evidence["build"]["sha256"],
                         hashlib.sha256(b"executable").hexdigest())
        self.assertNotIn(str(self.root), str(evidence["assets"]),
                         "portable evidence must not disclose local asset paths")

    def test_profile_identity_is_content_based_not_path_based(self):
        first = self.evidence()["profile"]["configuration_sha256"]
        moved = self.root / "elsewhere" / "prefs"
        moved.parent.mkdir()
        moved.write_bytes(self.prefs.read_bytes())
        script = self.slot_boot.read_text().replace(str(self.prefs), str(moved))
        self.slot_boot.write_text(script)
        second = self.evidence()["profile"]["configuration_sha256"]
        self.assertEqual(first, second)

    def test_contract_rejects_non_copy_writable_policy(self):
        self.contract_path.write_text(
            self.contract_path.read_text().replace("transient-locked-ata-wrapper",
                                                   "shared-writable"))
        with self.assertRaisesRegex(baseline.BaselineError, "source media policy"):
            baseline.load_contract(self.contract_path)

    def test_support_status_cannot_carry_a_blocker(self):
        self.contract_path.write_text(
            self.contract_path.read_text().replace("blocked_by = []", "blocked_by = [373]"))
        with self.assertRaisesRegex(baseline.BaselineError, "cannot carry blocked_by"):
            baseline.load_contract(self.contract_path)

    def test_research_witness_must_name_its_blocker(self):
        text = self.contract_path.read_text()
        text = text.replace('status = "candidate"', 'status = "research-witness"')
        self.contract_path.write_text(text)
        with self.assertRaisesRegex(baseline.BaselineError, "must name blocked_by"):
            baseline.load_contract(self.contract_path)

    def test_research_witness_with_a_blocker_is_valid(self):
        text = self.contract_path.read_text()
        text = text.replace('status = "candidate"', 'status = "research-witness"')
        text = text.replace("blocked_by = []", "blocked_by = [373]")
        self.contract_path.write_text(text)
        self.assertEqual(baseline.load_contract(self.contract_path).blocked_by, (373,))

    def test_contract_asset_must_be_declared_by_profile(self):
        self.slot_boot.write_text(
            self.slot_boot.read_text().replace(" iso-921", ""))
        with self.assertRaisesRegex(baseline.BaselineError, "iso-921"):
            self.evidence()

    def test_same_size_wrong_media_cannot_define_a_new_baseline(self):
        self.iso.write_bytes(b"bad-image")
        self.assertEqual(len(b"bad-image"), len(b"iso-image"))
        with self.assertRaisesRegex(baseline.BaselineError, "sha256"):
            self.evidence()

    def test_copy_policy_must_name_the_profile_ata_source(self):
        self.contract_path.write_text(
            self.contract_path.read_text().replace("transient-locked-ata-wrapper",
                                                   "copy-per-run"))
        with self.assertRaisesRegex(baseline.BaselineError, "ATA_IMAGE"):
            self.evidence()

    def test_committed_contract_parses(self):
        contract = baseline.load_contract()
        self.assertEqual(contract.profile, "newworld-e2e")
        self.assertEqual(contract.source_media_policy, "transient-locked-ata-wrapper")
        self.assertEqual(contract.blocked_by, ())

    def test_reused_evidence_rejects_a_different_source_revision(self):
        contract = baseline.load_contract(self.contract_path)
        evidence = self.evidence()
        with self.assertRaisesRegex(baseline.BaselineError, "source"):
            baseline.validate_evidence(
                evidence, contract, repo_root=self.root,
                binary_path=self.binary,
                slot_boot=self.slot_boot, asset_manifest_path=self.asset_manifest,
                user_config_path=self.root / "no-user-config.toml",
                repo_assets_dir=self.assets, require_fresh_binary=False, ambient_env={},
                host_system="Darwin", host_machine="arm64", git_head="different",
                worktree_dirty=False)

    def test_alternate_launch_binary_is_the_recorded_build(self):
        alternate = self._asset("AlternateSheepShaver", b"alternate-executable")
        alternate.chmod(0o755)
        evidence = self.evidence(
            binary_path=alternate,
            ambient_env={"NS_SLOT_BINARY": str(alternate)},
        )
        self.assertEqual(evidence["build"]["sha256"],
                         hashlib.sha256(b"alternate-executable").hexdigest())
        self.assertEqual(evidence["profile"]["ambient_ns_bindings"], {
            "NS_SLOT_BINARY": "build.sha256",
        })

    def test_binary_selector_cannot_disagree_with_measured_binary(self):
        with self.assertRaisesRegex(baseline.BaselineError, "NS_SLOT_BINARY"):
            self.evidence(ambient_env={"NS_SLOT_BINARY": str(self.root / "other")})

    def test_922_asset_selectors_are_bound_not_refused(self):
        """#2527: the documented 9.2.2 selectors only choose which file resolves; the bytes
        stay sha256-bound, so they are recorded rather than refusing `make e2e`."""
        env = {"NS_SHEEP_ISO_922": "/x.iso", "NS_SHEEP_ROM_NEWWORLD_922": "/x.rom",
               "NS_SHEEP_ROM_CACHE": "/c", "NS_SHEEP_ASSETS_IGNORE_STAGED": "rom-newworld-922"}
        bindings = baseline.validate_release_environment(env)
        self.assertEqual(sorted(bindings), sorted(env))
        self.assertTrue(all(value.startswith("assets.") for value in bindings.values()))

    def test_uncommitted_ambient_control_is_rejected(self):
        controls = {
            "NS_SEED_MEM": "0x1000=0x12345678",
            "NS_M18_DECODE_TRACE": "0x50000000",
        }
        for name, value in controls.items():
            with self.subTest(name=name):
                with self.assertRaisesRegex(baseline.BaselineError, name):
                    self.evidence(ambient_env={name: value})

    def test_gates_runner_knob_is_still_rejected_by_baseline(self):
        with self.assertRaisesRegex(baseline.BaselineError, "NS_GATES_RUN_CI_STEPS"):
            self.evidence(ambient_env={"NS_GATES_RUN_CI_STEPS": "1"})

    def test_thread_qos_is_admitted_for_known_modes_and_refused_otherwise(self):
        for mode in ("interactive", "observe", "off", "0"):
            with self.subTest(mode=mode):
                bindings = baseline.validate_release_environment({"NS_THREAD_QOS": mode})
                self.assertEqual(bindings, {"NS_THREAD_QOS": "host.thread_qos"})
        for bad in ("background", "bogus"):
            with self.subTest(bad=bad):
                with self.assertRaisesRegex(baseline.BaselineError, "NS_THREAD_QOS"):
                    self.evidence(ambient_env={"NS_THREAD_QOS": bad})
        with self.assertRaisesRegex(baseline.BaselineError, "NS_UNKNOWN_CONTROL"):
            self.evidence(ambient_env={"NS_THREAD_QOS": "interactive",
                                       "NS_UNKNOWN_CONTROL": "1"})

    def test_boot_admission_marker_is_recorded_not_bound(self):
        # #2299: ns-boot-lock.sh exports NS_BOOT_ADMITTED to what it admits. It is not a
        # behaviour control, so admitted evidence must equal unadmitted evidence in every
        # compared section and record the admission separately.
        plain = self.evidence(ambient_env={})
        for mode in ("shared", "exclusive", "1"):
            with self.subTest(mode=mode):
                admitted = self.evidence(ambient_env={"NS_BOOT_ADMITTED": mode})
                self.assertEqual(admitted["admission"], {"NS_BOOT_ADMITTED": mode})
                self.assertEqual(admitted["profile"]["ambient_ns_bindings"], {})
                for section in ("baseline", "source", "host", "build", "profile", "assets",
                                "media"):
                    self.assertEqual(admitted[section], plain[section], section)
        self.assertEqual(plain["admission"], {"NS_BOOT_ADMITTED": "none"})

    def test_boot_admission_marker_with_a_foreign_value_is_rejected(self):
        with self.assertRaisesRegex(baseline.BaselineError, "NS_BOOT_ADMITTED"):
            self.evidence(ambient_env={"NS_BOOT_ADMITTED": "yes-please"})

    def test_other_boot_lock_variables_stay_refused(self):
        with self.assertRaisesRegex(baseline.BaselineError, "NS_BOOT_LOCK_ROOT"):
            self.evidence(ambient_env={"NS_BOOT_ADMITTED": "shared",
                                       "NS_BOOT_LOCK_ROOT": "/tmp/elsewhere"})

    def test_dirty_worktree_is_non_qualifying(self):
        with self.assertRaisesRegex(baseline.BaselineError, "clean source worktree"):
            self.evidence(worktree_dirty=True)

    def test_reused_evidence_rejects_same_size_wrong_launch_media(self):
        contract = baseline.load_contract(self.contract_path)
        evidence = self.evidence(source_media_path=self.iso)
        wrong = self._asset("wrong.iso", b"bad-image")
        self.assertEqual(wrong.stat().st_size, self.iso.stat().st_size)
        with self.assertRaisesRegex(baseline.BaselineError, "sha256"):
            baseline.validate_evidence(
                evidence, contract, repo_root=self.root,
                binary_path=self.binary, source_media_path=wrong,
                slot_boot=self.slot_boot, asset_manifest_path=self.asset_manifest,
                user_config_path=self.root / "no-user-config.toml",
                repo_assets_dir=self.assets, require_fresh_binary=False, ambient_env={},
                host_system="Darwin", host_machine="arm64",
                git_head="0123456789abcdef", worktree_dirty=False)

    def test_reused_evidence_rejects_tampered_sections(self):
        contract = baseline.load_contract(self.contract_path)
        evidence = self.evidence()
        mutations = (
            ("assets", lambda item: item["iso-921"].update(sha256="0" * 64)),
            ("profile", lambda item: item.update(configuration_sha256="0" * 64)),
            ("media", lambda item: item.update(policy="shared-writable")),
            ("source", lambda item: item.update(source_reproducible=False)),
        )
        for section, mutate in mutations:
            with self.subTest(section=section):
                tampered = deepcopy(evidence)
                mutate(tampered[section])
                with self.assertRaisesRegex(baseline.BaselineError, section):
                    baseline.validate_evidence(
                        tampered, contract, repo_root=self.root,
                        binary_path=self.binary, slot_boot=self.slot_boot,
                        asset_manifest_path=self.asset_manifest,
                        user_config_path=self.root / "no-user-config.toml",
                        repo_assets_dir=self.assets, require_fresh_binary=False,
                        ambient_env={}, host_system="Darwin", host_machine="arm64",
                        git_head="0123456789abcdef", worktree_dirty=False)


if __name__ == "__main__":
    unittest.main()
