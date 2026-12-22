#!/usr/bin/env python3
"""Offline/direct-launch contracts for ss-slot-boot.sh --clone-ata.

The fake emulator and cp shim keep these tests independent of a built SheepShaver and
of the host filesystem's clone support. No guest is booted.
"""

import os
import subprocess
import tempfile
import unittest
from pathlib import Path

TOOLS = Path(__file__).resolve().parents[1]
SLOT_BOOT = TOOLS / "core/ss-slot-boot.sh"
REAPER = TOOLS / "core/ss-reap.sh"


class SlotAtaCloneCase(unittest.TestCase):
    def make_executable(self, path: Path, body: str) -> None:
        path.write_text(body, encoding="utf-8")
        path.chmod(0o755)

    def test_print_resolved_reports_intent_without_side_effects(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "slots-never-created"
            source = Path(tmp) / "source disk.dsk"
            source.write_bytes(b"disk")
            env = {**os.environ, "NS_SLOTS_ROOT": str(root), "NS_HOST_EXCLUSIVE_ROOT": str(root) + "-hostx"}
            result = subprocess.run(
                [str(SLOT_BOOT), "--print-resolved", "--clone-ata",
                 "--setenv", f"NS_M18_ATA_IMAGE={source}"],
                text=True, capture_output=True, env=env, check=True, timeout=120,
            )
            self.assertIn("clone_ata=1", result.stdout)
            self.assertIn(f"clone_ata_source={source}", result.stdout)
            self.assertFalse(root.exists(), "--print-resolved acquired a slot or made a clone")

    def test_clone_is_last_wins_and_records_provenance(self):
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            slots = tmp_path / "slots"
            source = tmp_path / "source.dsk"
            source.write_bytes(b"disk")
            bin_dir = tmp_path / "bin"
            bin_dir.mkdir()
            self.make_executable(
                bin_dir / "cp",
                "#!/bin/bash\n"
                "[[ $1 == -c ]] || exit 91\n"
                "shift; [[ $1 == -- ]] && shift\n"
                "/bin/cp \"$1\" \"$2\"\n",
            )
            emulator = tmp_path / "fake-emulator"
            self.make_executable(
                emulator,
                "#!/bin/bash\n"
                "echo 'PowerPC CPU emulator by clone-fixture'\n"
                "echo \"ATA=$NS_M18_ATA_IMAGE\"\n",
            )
            env = {
                **os.environ,
                "NS_SLOTS_ROOT": str(slots), "NS_HOST_EXCLUSIVE_ROOT": str(slots) + "-hostx",
                "PATH": f"{bin_dir}:{os.environ.get('PATH', '')}",
            }
            result = subprocess.run(
                [str(SLOT_BOOT), "--slot", "0", "--timeout", "0",
                 "--binary", str(emulator), "--clone-ata",
                 "--setenv", f"NS_M18_ATA_IMAGE={source}"],
                text=True, capture_output=True, env=env, check=True, timeout=120,
            )
            summary = result.stdout.strip().splitlines()[-1]
            fields = dict(part.split("=", 1) for part in summary.split())
            rundir = Path(fields["RUNDIR"])
            launch = (rundir / "launch").read_text(encoding="utf-8")
            clone = next(rundir.glob("ata-clone-*"))
            self.assertIn(f"ata_clone_source={source}", launch)
            self.assertIn(f"ata_clone_path={clone}", launch)
            self.assertIn("ata_clone_method=cp-c", launch)
            self.assertIn(f"ata_clone_source_size={source.stat().st_size}", launch)
            self.assertIn("ata_clone_source_mtime=", launch)
            self.assertIn("ata_clone_source_file_id=", launch)
            self.assertIn(f"ATA={clone}", (rundir / "boot.log").read_text(encoding="utf-8"))
            self.assertEqual(clone.read_bytes(), b"disk")

            # Per-run clone paths differ, but those paths are harness plumbing rather
            # than behavioral input. Equivalent arms from one source must compare equal.
            result2 = subprocess.run(
                [str(SLOT_BOOT), "--slot", "1", "--timeout", "0",
                 "--binary", str(emulator), "--clone-ata",
                 "--setenv", f"NS_M18_ATA_IMAGE={source}"],
                text=True, capture_output=True, env=env, check=True, timeout=120,
            )
            fields2 = dict(part.split("=", 1) for part in
                           result2.stdout.strip().splitlines()[-1].split())
            launch2 = (Path(fields2["RUNDIR"]) / "launch").read_text(encoding="utf-8")
            sig1 = next(line for line in launch.splitlines() if line.startswith("boot_sig="))
            sig2 = next(line for line in launch2.splitlines() if line.startswith("boot_sig="))
            self.assertEqual(sig1, sig2)

    def test_explicit_env_beats_a_profiles_own_default_disk_under_clone_ata(self):
        """A caller's --setenv NS_M18_ATA_IMAGE must win over a profile default,
        even with --clone-ata in play (I1166-GETSET-ENGINE-BOUNDARY.md 'harness/tooling
        defects' #1: investigated and found NOT reproducible with the current
        ATA_CLONE_SOURCE/ENV_EXTRA precedence, but no test exercised the exact
        --profile + --clone-ata + explicit --env combination the doc described.
        This locks that combination in so a future change can't silently regress it).
        """
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            # A profile that sets its OWN NS_M18_ATA_IMAGE default directly (no
            # committed profile does this today -- ATA_IMAGE= is translated by `sheep`,
            # not read here -- but the precedence contract must hold regardless of how
            # a future profile is authored).
            profile_default = tmp_path / "profile-default-should-not-be-used.dsk"
            profile_default.write_bytes(b"profile-default")
            profile = tmp_path / "has-own-default.profile"
            profile.write_text(
                f"ENV='NS_M18_ATA_IMAGE={profile_default}'\nTIMEOUT=0\n"
                "LABEL='has-own-default'\n", encoding="utf-8")

            source = tmp_path / "caller-supplied.dsk"
            source.write_bytes(b"caller-supplied")
            bin_dir = tmp_path / "bin"
            bin_dir.mkdir()
            self.make_executable(
                bin_dir / "cp",
                "#!/bin/bash\n"
                "[[ $1 == -c ]] || exit 91\n"
                "shift; [[ $1 == -- ]] && shift\n"
                "/bin/cp \"$1\" \"$2\"\n",
            )
            emulator = tmp_path / "fake-emulator"
            self.make_executable(
                emulator,
                "#!/bin/bash\n"
                "echo 'PowerPC CPU emulator by clone-fixture'\n"
                "echo \"ATA=$NS_M18_ATA_IMAGE\"\n",
            )
            env = {
                **os.environ,
                "NS_SLOTS_ROOT": str(tmp_path / "slots"), "NS_HOST_EXCLUSIVE_ROOT": str(tmp_path / "slots") + "-hostx",
                "PATH": f"{bin_dir}:{os.environ.get('PATH', '')}",
            }
            result = subprocess.run(
                [str(SLOT_BOOT), "--slot", "0", "--timeout", "0",
                 "--binary", str(emulator), "--profile", str(profile),
                 "--clone-ata", "--setenv", f"NS_M18_ATA_IMAGE={source}"],
                text=True, capture_output=True, env=env, check=True, timeout=120,
            )
            summary = result.stdout.strip().splitlines()[-1]
            fields = dict(part.split("=", 1) for part in summary.split())
            rundir = Path(fields["RUNDIR"])
            launch = (rundir / "launch").read_text(encoding="utf-8")
            self.assertIn(f"ata_clone_source={source}", launch)
            # The profile default MAY still appear earlier in the resolved env= line (an
            # overridden token is legitimate provenance, and env(1) honors only the LAST
            # repeated assignment) -- what must never happen is the emulator actually
            # seeing it. Assert on the value actually launched, not mere presence in the
            # log of a token that was correctly overridden.
            self.assertNotIn(f"ata-clone-{profile_default.name}",
                              os.listdir(rundir))
            clone = next(rundir.glob("ata-clone-*"))
            self.assertEqual(clone.name, f"ata-clone-{source.name}")
            self.assertEqual(clone.read_bytes(), b"caller-supplied")
            self.assertIn(f"ATA={clone}", (rundir / "boot.log").read_text(encoding="utf-8"))

    def test_missing_source_fails_before_emulator(self):
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            emulator = tmp_path / "must-not-run"
            marker = tmp_path / "ran"
            self.make_executable(emulator, f"#!/bin/bash\ntouch '{marker}'\n")
            result = subprocess.run(
                [str(SLOT_BOOT), "--slot", "0", "--binary", str(emulator),
                 "--clone-ata", "--setenv",
                 f"NS_M18_ATA_IMAGE={tmp_path / 'missing.dsk'}"],
                text=True, capture_output=True,
                env={**os.environ, "NS_SLOTS_ROOT": str(tmp_path / "slots"), "NS_HOST_EXCLUSIVE_ROOT": str(tmp_path / "slots") + "-hostx"}, timeout=120,
            )
            self.assertEqual(result.returncode, 2)
            self.assertIn("missing or not a regular file", result.stderr)
            self.assertFalse(marker.exists())

    def test_clone_failure_never_falls_back_to_full_copy(self):
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            source = tmp_path / "source.dsk"
            source.write_bytes(b"must-not-be-copied")
            bin_dir = tmp_path / "bin"
            bin_dir.mkdir()
            attempts = tmp_path / "cp-attempts"
            self.make_executable(
                bin_dir / "cp",
                f"#!/bin/bash\necho \"$*\" >> '{attempts}'\nexit 1\n",
            )
            emulator = tmp_path / "must-not-run"
            marker = tmp_path / "ran"
            self.make_executable(emulator, f"#!/bin/bash\ntouch '{marker}'\n")
            result = subprocess.run(
                [str(SLOT_BOOT), "--slot", "0", "--binary", str(emulator),
                 "--clone-ata", "--setenv", f"NS_M18_ATA_IMAGE={source}"],
                text=True, capture_output=True,
                env={**os.environ, "NS_SLOTS_ROOT": str(tmp_path / "slots"), "NS_HOST_EXCLUSIVE_ROOT": str(tmp_path / "slots") + "-hostx",
                     "PATH": f"{bin_dir}:{os.environ.get('PATH', '')}"}, timeout=120,
            )
            self.assertEqual(result.returncode, 2)
            self.assertIn("refusing a full copy", result.stderr)
            attempt_lines = attempts.read_text(encoding="utf-8").splitlines()
            self.assertEqual(len(attempt_lines), 2)
            self.assertTrue(attempt_lines[0].startswith(f"-c -- {source} "))
            self.assertTrue(attempt_lines[1].startswith(
                f"--reflink=always -- {source} "))
            for line in attempt_lines:
                self.assertTrue(line.endswith("/ata-clone-source.dsk"))
            self.assertFalse(marker.exists())

    def test_reaper_deletes_extensionless_clone(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "slots"
            slot = root / "slot0"
            runs = slot / "runs" / "fixture"
            (slot / "lock").mkdir(parents=True)
            runs.mkdir(parents=True)
            clone = runs / "ata-clone-SystemDisk"
            clone.write_bytes(b"private blocks")
            (slot / "lease").write_text(
                "wrapper_pid=99999999\nemu_pid=99999998\nlabel=fixture\nstart=1\n",
                encoding="utf-8",
            )
            result = subprocess.run(
                [str(REAPER)], text=True, capture_output=True,
                env={**os.environ, "NS_SLOTS_ROOT": str(root), "NS_HOST_EXCLUSIVE_ROOT": str(root) + "-hostx"}, check=True, timeout=120,
            )
            self.assertIn("released", result.stdout)
            self.assertFalse(clone.exists())


if __name__ == "__main__":
    unittest.main()
