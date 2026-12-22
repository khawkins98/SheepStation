#!/usr/bin/env python3
"""Focused regressions for the QEMU oracle wrappers.

Run: python3 SheepShaver/tools/test_oracle_tools.py
"""

import importlib.util
import json
import os
import re
import subprocess
import tempfile
import time
import unittest


HERE = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))


def _load_oracle_reach():
    spec = importlib.util.spec_from_file_location(
        "ss_oracle_reach", os.path.join(HERE, "qemu_oracle/ss-oracle-reach.py"))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


oracle_reach = _load_oracle_reach()


class AddressWorldNormalization(unittest.TestCase):
    def test_canonical_sheep_rom_address_is_rebased(self):
        address = oracle_reach.normalize(0x5019D000)
        self.assertEqual(address["world"], "sheep-rom")
        self.assertEqual(address["ss_rom"], 0x5019D000)
        self.assertEqual(address["probe"], 0xFFD9D000)

    def test_qemu_rom_address_has_canonical_sheep_peer(self):
        address = oracle_reach.normalize(0xFFD9D000)
        self.assertEqual(address["world"], "qemu-rom")
        self.assertEqual(address["ss_rom"], 0x5019D000)
        self.assertEqual(address["probe"], 0xFFD9D000)

    def test_loaded_system_address_is_raw_not_rom_rebased(self):
        address = oracle_reach.normalize(0x004CF310)
        self.assertEqual(address["world"], "raw")
        self.assertIsNone(address["ss_rom"])
        self.assertEqual(address["probe"], 0x004CF310)

    def test_high_sheep_system_address_is_also_raw(self):
        address = oracle_reach.normalize(0x1005A9B8)
        self.assertEqual(address["world"], "raw")
        self.assertIsNone(address["ss_rom"])
        self.assertEqual(address["probe"], 0x1005A9B8)


class QemuRigLadderParsing(unittest.TestCase):
    def _run_rig(self, tmp, *args):
        cd_image = os.path.join(tmp, "oracle.iso")
        with open(cd_image, "wb"):
            pass
        argv_capture = os.path.join(tmp, "qemu-argv.txt")
        fake_qemu = os.path.join(tmp, "fake-qemu")
        with open(fake_qemu, "w") as script:
            script.write('#!/bin/sh\nprintf "%s\\n" "$@" > "$QEMU_ARGV_CAPTURE"\n')
        os.chmod(fake_qemu, 0o755)
        rundir = os.path.join(tmp, "run")
        env = os.environ.copy()
        env.update({
            "CD_IMAGE": cd_image,
            "QEMU_BIN": fake_qemu,
            "QEMU_ARGV_CAPTURE": argv_capture,
        })
        result = subprocess.run(
            [
                os.path.join(HERE, "qemu_oracle/qemu-rig.sh"),
                "--rundir", rundir,
                "--timeout", "0",
                "--ladder", "",
                *args,
            ],
            env=env,
            capture_output=True,
            text=True,
            timeout=10,
        )
        # The rig intentionally leaves QEMU running, so its background launch can
        # complete just after the wrapper exits in this zero-second offline test.
        deadline = time.monotonic() + 2
        while not os.path.exists(argv_capture) and time.monotonic() < deadline:
            time.sleep(0.01)
        return result, rundir, argv_capture

    def test_empty_ladder_reaches_final_stage_under_set_u(self):
        with tempfile.TemporaryDirectory() as tmp:
            cd_image = os.path.join(tmp, "oracle.iso")
            with open(cd_image, "wb"):
                pass
            rundir = os.path.join(tmp, "run")
            env = os.environ.copy()
            env.update({
                "CD_IMAGE": cd_image,
                "QEMU_BIN": "/usr/bin/true",
            })
            result = subprocess.run(
                [
                    os.path.join(HERE, "qemu_oracle/qemu-rig.sh"),
                    "--rundir", rundir,
                    "--timeout", "0",
                    "--ladder", "",
                ],
                env=env,
                capture_output=True,
                text=True,
                timeout=10,
            )
            self.assertEqual(
                result.returncode, 0,
                f"stdout:\n{result.stdout}\nstderr:\n{result.stderr}",
            )
            self.assertNotIn("unbound variable", result.stderr)
            with open(os.path.join(rundir, "probes.txt")) as probes:
                self.assertIn("(monitor not ready at 0s)", probes.read())

    def test_vnc_port_is_loopback_only_and_stamped(self):
        with tempfile.TemporaryDirectory() as tmp:
            result, rundir, argv_capture = self._run_rig(
                tmp, "--vnc-port", "5997")
            self.assertEqual(
                result.returncode, 0,
                f"stdout:\n{result.stdout}\nstderr:\n{result.stderr}",
            )
            with open(argv_capture) as argv:
                launched = argv.read().splitlines()
            self.assertIn("-display", launched)
            self.assertIn("none", launched)
            self.assertIn("-vnc", launched)
            self.assertIn("127.0.0.1:97", launched)
            with open(os.path.join(rundir, "qemu.log")) as log:
                self.assertIn(
                    "VNC: enabled endpoint=127.0.0.1:5997 display=:97",
                    log.read(),
                )

    def test_no_vnc_is_explicit_and_adds_no_vnc_argument(self):
        with tempfile.TemporaryDirectory() as tmp:
            result, rundir, argv_capture = self._run_rig(tmp, "--no-vnc")
            self.assertEqual(
                result.returncode, 0,
                f"stdout:\n{result.stdout}\nstderr:\n{result.stderr}",
            )
            with open(argv_capture) as argv:
                launched = argv.read().splitlines()
            self.assertNotIn("-vnc", launched)
            with open(os.path.join(rundir, "qemu.log")) as log:
                self.assertIn("VNC: disabled (--no-vnc/default)", log.read())

    def test_vnc_and_no_vnc_are_mutually_exclusive(self):
        with tempfile.TemporaryDirectory() as tmp:
            result, _, _ = self._run_rig(tmp, "--vnc", "--no-vnc")
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("cannot be combined", result.stderr)

    def test_disk_mode_is_snapshot_stamped_and_does_not_require_cd(self):
        with tempfile.TemporaryDirectory() as tmp:
            disk_image = os.path.join(tmp, "oracle disk.dsk")
            with open(disk_image, "wb"):
                pass
            rundir = os.path.join(tmp, "run")
            env = os.environ.copy()
            env.update({
                "CD_IMAGE": os.path.join(tmp, "missing.iso"),
                "QEMU_DISK_IMAGE": disk_image,
                "QEMU_BIN": "/usr/bin/true",
            })
            result = subprocess.run(
                [
                    os.path.join(HERE, "qemu_oracle/qemu-rig.sh"),
                    "--rundir", rundir,
                    "--timeout", "0",
                    "--ladder", "",
                ],
                env=env,
                capture_output=True,
                text=True,
                timeout=10,
            )
            self.assertEqual(
                result.returncode, 0,
                f"stdout:\n{result.stdout}\nstderr:\n{result.stderr}",
            )
            with open(os.path.join(rundir, "qemu.log")) as log:
                stamped = log.read()
            self.assertIn(f"DISK: {disk_image} (snapshot=on)", stamped)
            self.assertIn("ROM=from-disk SYSTEM_DISK=oracle disk.dsk", stamped)
            self.assertNotIn("SYSTEM_CD=", stamped)


class QemuChrpEntryOracleSchema(unittest.TestCase):
    """#1078: schema + internal-consistency checks for the halted-vCPU CHRP
    entry oracle. This is a MEASURED capture (see the file's own
    `reproduction` block to regenerate it), so the checks here validate
    shape and arithmetic, not the specific numbers -- a fresh capture on a
    different QEMU/OpenBIOS build is allowed to disagree on VSID/PTEG
    placement without failing this test."""

    def setUp(self):
        path = os.path.join(HERE, "oracle-corpus", "qemu-chrp-entry-901.json")
        with open(path) as f:
            self.doc = json.load(f)

    def test_top_level_shape(self):
        for key in (
            "_meta", "capture", "_schema", "target", "host",
            "cpu_state_at_breakpoint", "entry_bytes", "translation",
            "vector_0x400", "reproduction",
        ):
            self.assertIn(key, self.doc)
        self.assertEqual(self.doc["_meta"]["provenance"].split(" ", 1)[0], "MEASURED")

    def test_rom_identity_matches_supported_roms_v0227(self):
        supported_roms = os.path.join(
            HERE, "..", "..", "docs", "newworld-boot", "SUPPORTED-ROMS.md")
        with open(supported_roms) as f:
            text = f.read()
        md5 = self.doc["target"]["rom_source_container_md5"]
        self.assertIn(md5, text, "capture's ROM MD5 is not the documented v02.27 identity")
        # The row must be tagged v02.27, not one of the other two supported families.
        row = next(line for line in text.splitlines() if md5 in line)
        self.assertIn("v02.27", row)

    def test_no_bat_covers_the_entry_pc(self):
        cpu = self.doc["cpu_state_at_breakpoint"]
        bats = [cpu[f"{kind}bat{n}{half}"]
                for kind in ("i", "d") for n in range(4) for half in ("u", "l")]
        self.assertTrue(all(int(v, 16) == 0 for v in bats),
                         "a nonzero BAT would contradict translation.route=hash_pte")
        self.assertEqual(self.doc["translation"]["route"], "hash_pte")

    def test_msr_bits_agree_with_msr_word(self):
        cpu = self.doc["cpu_state_at_breakpoint"]
        msr = int(cpu["msr"], 16)
        bits = cpu["msr_bits"]
        # Bit positions per the standard 32-bit PowerPC MSR layout.
        positions = {
            "POW": 0x00040000, "ILE": 0x00010000, "EE": 0x00008000,
            "PR": 0x00004000, "FP": 0x00002000, "ME": 0x00001000,
            "FE0": 0x00000800, "SE": 0x00000400, "BE": 0x00000200,
            "FE1": 0x00000100, "IP": 0x00000040, "IR": 0x00000020,
            "DR": 0x00000010, "PM": 0x00000004, "RI": 0x00000002,
            "LE": 0x00000001,
        }
        for name, mask in positions.items():
            expected = 1 if (msr & mask) else 0
            self.assertEqual(bits[name], expected, f"MSR bit {name} mismatch")

    def test_gva2gpa_identity_matches_pte_rpn(self):
        translation = self.doc["translation"]
        entry_pc = int(self.doc["target"]["entry_pc"], 16)
        gpa = int(translation["gva2gpa_0020f078"], 16)
        self.assertEqual(gpa, entry_pc, "gva2gpa must agree with the entry PC (V=P)")
        pte = translation["htab"]["matching_pte"]["decoded"]
        rpn_page = int(pte["RPN"], 16) << 12
        self.assertEqual(rpn_page, gpa & 0xFFFFF000,
                          "matched PTE's RPN must cover the gva2gpa'd page")

    def test_hash_cross_check_arithmetic(self):
        # Re-derive the PTEG index from VSID+page-index and confirm it lands
        # in the same 64-byte PTEG as the recorded matching_pte, i.e. the
        # derived SR0 VSID is not a scan coincidence.
        htab = self.doc["translation"]["htab"]
        pte = htab["matching_pte"]
        vsid = int(pte["decoded"]["VSID"], 16)
        self.assertEqual(vsid, vsid & 0xFFFFFF, "VSID is architecturally 24 bits")
        entry_pc = int(self.doc["target"]["entry_pc"], 16)
        page_index = (entry_pc >> 12) & 0xFFFF
        n_ptegs = htab["n_ptegs"]
        pteg_index = (vsid ^ page_index) & (n_ptegs - 1)
        htaborg = int(htab["htaborg"], 16)
        expected_pteg_base = htaborg + pteg_index * 64
        pte_addr = int(pte["pteg_physical_address"], 16)
        self.assertEqual(pte_addr & ~0x3F, expected_pteg_base,
                          "matched PTE must sit inside the PTEG its own VSID hashes to")
        self.assertEqual(int(pte["decoded"]["H"]), 0, "primary hash claimed but H bit disagrees")

    def test_htab_geometry_is_internally_consistent(self):
        htab = self.doc["translation"]["htab"]
        htabmask = int(htab["htabmask"], 16)
        self.assertEqual(htab["size_bytes"], 65536 * (htabmask + 1),
                          "HTAB size must follow the standard SDR1 HTABMASK formula")
        self.assertEqual(htab["n_ptegs"], htab["size_bytes"] // 64,
                          "a PTEG is always 8 PTEs * 8 bytes = 64 bytes")
        self.assertLessEqual(htab["valid_ptes_in_table"], htab["n_ptegs"] * 8,
                              "valid PTE count cannot exceed the table's total PTE slots")

    def test_sprg0_sprg3_disagree_with_isi_preflights_expected_kdp(self):
        # #1078 red-team fix: confirm the numeric reason RouteInvalid fires --
        # guest_isi_live.cpp derives kdp=(SDR1&0xffff0000)-0x2000 and requires
        # sprg0==kdp (and sprg3>=kdp); neither holds in this capture.  (Since the
        # NanoKernel identity, sprg0 may instead equal the established identity
        # KDP -- nk_kdp_identity.h -- which a QEMU capture has no notion of.)
        cpu = self.doc["cpu_state_at_breakpoint"]
        sdr1 = int(cpu["sdr1"], 16)
        sprg0 = int(cpu["sprg0"], 16)
        sprg3 = int(cpu["sprg3"], 16)
        kdp = (sdr1 & 0xFFFF0000) - 0x2000
        self.assertNotEqual(sprg0, kdp,
                             "if sprg0==kdp held, the RouteInvalid finding would need re-explaining")
        self.assertLess(sprg3, kdp, "sprg3 must also fall below kdp in this capture")

    def test_vector_0x400_is_unmapped_but_physically_owned_by_firmware(self):
        vec = self.doc["vector_0x400"]
        self.assertFalse(vec["ea_translatable"])
        # First physical word must be a valid PPC branch (opcode 18 = 0x48/4).
        first_word = int(vec["pa_content"].split()[0], 16)
        primary_opcode = first_word >> 26
        self.assertEqual(primary_opcode, 18, "expected a PPC branch opcode at physical 0x400")

    def test_entry_bytes_hex_is_well_formed(self):
        hex_bytes = self.doc["entry_bytes"]["hex"]
        self.assertIsNotNone(re.fullmatch(r"[0-9a-f]{32}", hex_bytes))
        self.assertTrue(hex_bytes.startswith("7d6802a648000009"),
                         "mflr/bl prologue must match the #1078 issue's stated entry bytes")

    def test_entry_bytes_final_word_decodes_as_mflr_r2(self):
        # mfspr rD,LR encodes as 31<<26 | rD<<21 | 8<<16 | 339<<1; solving that
        # for rD against the fourth captured word pins the exact register.
        final_word = int(self.doc["entry_bytes"]["hex"][24:32], 16)
        rd = (final_word >> 21) & 0x1F
        self.assertEqual((31 << 26) | (rd << 21) | (8 << 16) | (339 << 1), final_word)
        self.assertEqual(rd, 2, "final prologue word must decode as mflr r2, not r9 or r11")
        self.assertIn("mflr r2", self.doc["entry_bytes"]["decoded"])


if __name__ == "__main__":
    unittest.main(verbosity=2)
