import os
import subprocess
import tempfile
import unittest
from pathlib import Path


TOOLS = Path(__file__).resolve().parents[1]
GATE = TOOLS / "core/cfm-contract-gate.sh"


class CfmContractLaunchOwnerTest(unittest.TestCase):
    def run_gate(self, *args, env=None):
        return subprocess.run(
            ["bash", str(GATE), *args], text=True, capture_output=True,
            env={**os.environ, **(env or {})}, timeout=120)

    def fake_launcher(self, directory):
        path = Path(directory) / "fake-launcher"
        path.write_text("#!/bin/sh\nprintf '%s\\n' \"$@\" > \"$NS_CFM_ARGV\"\nprintf '%s' \"${NS_M18_ATA_IMAGE-unset}\" > \"$NS_CFM_ATA_ENV\"\necho 'FAKE LAUNCHER DETAIL: no guest started' >&2\n[ -z \"${NS_CFM_FAKE_SUMMARY:-}\" ] || printf '%s\\n' \"$NS_CFM_FAKE_SUMMARY\"\nexit \"${NS_CFM_FAKE_EXIT:-7}\"\n")
        path.chmod(0o755)
        return path

    def test_live_mode_refuses_missing_and_conflicting_owner(self):
        missing = self.run_gate()
        self.assertEqual(missing.returncode, 2)
        self.assertIn("requires an explicit --profile or --prefs owner", missing.stderr)
        conflict = self.run_gate("--profile", "p", "--prefs", "x")
        self.assertEqual(conflict.returncode, 2)
        self.assertIn("choose exactly one", conflict.stderr)
        missing_value = self.run_gate("--profile")
        self.assertEqual(missing_value.returncode, 2)
        self.assertIn("--profile requires a nonempty value", missing_value.stderr)

    def test_profile_uses_sheep_and_preserves_launcher_detail(self):
        with tempfile.TemporaryDirectory() as td:
            argv = Path(td) / "argv"
            ata_env = Path(td) / "ata-env"
            fake = self.fake_launcher(td)
            got = self.run_gate(
                "--profile", "heavy-owned", "--timeout", "17", "--env", "EXTRA=1",
                env={"NS_CFM_CONTRACT_SHEEP": str(fake), "NS_CFM_ARGV": str(argv),
                     "NS_CFM_ATA_ENV": str(ata_env)})
            self.assertEqual(got.returncode, 2)
            words = argv.read_text().splitlines()
            self.assertEqual(words[:4], ["boot", "--profile", "heavy-owned", "--label"])
            self.assertIn("--timeout", words)
            self.assertEqual(words[words.index("--timeout") + 1], "17")
            self.assertIn("EXTRA=1", words[words.index("--env") + 1])
            self.assertEqual(ata_env.read_text(), "unset")
            self.assertIn("FAKE LAUNCHER DETAIL", got.stderr)

    def test_prefs_uses_slot_owner_and_preserves_launcher_detail(self):
        with tempfile.TemporaryDirectory() as td:
            argv = Path(td) / "argv"
            ata_env = Path(td) / "ata-env"
            fake = self.fake_launcher(td)
            got = self.run_gate(
                "--prefs", "/owned/private.prefs",
                env={"NS_CFM_CONTRACT_SLOT_BOOT": str(fake), "NS_CFM_ARGV": str(argv),
                     "NS_CFM_ATA_ENV": str(ata_env),
                     "NS_M18_ATA_IMAGE": "/ambient/shared.dsk"})
            self.assertEqual(got.returncode, 2)
            words = argv.read_text().splitlines()
            self.assertEqual(words[:2], ["--prefs", "/owned/private.prefs"])
            self.assertEqual(ata_env.read_text(), "unset")
            self.assertIn("FAKE LAUNCHER DETAIL", got.stderr)

    def test_prefs_refuses_ata_env_outside_its_private_disk_lines(self):
        got = self.run_gate(
            "--prefs", "/owned/private.prefs", "--env", "NS_M18_ATA_IMAGE=/shared.dsk")
        self.assertEqual(got.returncode, 2)
        self.assertIn("must be declared as a disk line", got.stderr)

    def test_slot_prefs_contract_copies_disk_to_the_run(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            source = root / "template.dsk"
            source.write_text("template-private-media\n")
            prefs = root / "owned.prefs"
            prefs.write_text(
                f"rom {root / 'fake.rom'}\n"
                "ramsize 268435456\n"
                "machine newworld\n"
                f"disk {source}\n")
            emulator = root / "fake-emulator"
            emulator.write_text("#!/bin/sh\nprintf 'FAKE-EMULATOR-ATA=%s\\n' \"${NS_M18_ATA_IMAGE-unset}\"\nexit 0\n")
            emulator.chmod(0o755)
            # #1675: isolate BOTH shared resources ss-slot-boot.sh waits on.
            # NS_SLOTS_ROOT alone left this case queueing on the real
            # machine-wide lease (/tmp/ss-host-exclusive/lock) behind another
            # agent's --exclusive boot, so the wrapper never reached the
            # private-disk copy and the case failed "0 != 1" -- a contention
            # timeout wearing the exact shape of a code regression. A fake
            # emulator arbitrates nothing on this host, so it must not queue.
            env = {**os.environ,
                   "NS_SLOTS_ROOT": str(root / "slots"),
                   "NS_HOST_EXCLUSIVE_ROOT": str(root / "host-exclusive"),
                   "NS_HOST_EXCLUSIVE_TOKEN": ""}
            env.pop("NS_M18_ATA_IMAGE", None)
            # The stub prints and exits by itself, so the timeout is only a backstop.
            # At 1 s a loaded shared host killed it before it printed (the boot.log
            # assertion below failed, 2026-09-30); 15 s costs nothing when quiet.
            subprocess.run(
                [str(TOOLS / "core/ss-slot-boot.sh"), "--prefs", str(prefs),
                 "--binary", str(emulator), "--timeout", "15", "--label", "cfm-owner-test"],
                text=True, capture_output=True, env=env, check=False, timeout=120)
            runs = list((root / "slots").glob("slot*/runs/*"))
            self.assertEqual(len(runs), 1)
            generated = (runs[0] / "prefs").read_text().splitlines()
            disk_lines = [line for line in generated if line.startswith("disk ")]
            self.assertEqual(len(disk_lines), 1)
            private_disk = Path(disk_lines[0].split(" ", 1)[1])
            self.assertNotEqual(private_disk, source)
            self.assertEqual(private_disk.parent, runs[0])
            self.assertEqual(private_disk.read_text(), source.read_text())
            self.assertIn("FAKE-EMULATOR-ATA=unset", (runs[0] / "boot.log").read_text())

    def test_offline_log_never_invokes_a_launcher(self):
        with tempfile.TemporaryDirectory() as td:
            marker = Path(td) / "argv"
            fake = self.fake_launcher(td)
            log = Path(td) / "empty.log"
            log.write_text("")
            got = self.run_gate(
                "--log", str(log),
                env={"NS_CFM_CONTRACT_SHEEP": str(fake),
                     "NS_CFM_CONTRACT_SLOT_BOOT": str(fake),
                     "NS_CFM_ARGV": str(marker), "NS_CFM_ATA_ENV": str(Path(td) / "ata-env")})
            self.assertEqual(got.returncode, 2)
            self.assertFalse(marker.exists())
            self.assertIn("exact site observation unavailable", got.stdout)

    def test_live_refuses_nonzero_non_timeout_even_with_existing_log(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            argv, ata_env = root / "argv", root / "ata-env"
            fake, log = self.fake_launcher(td), root / "boot.log"
            log.write_text("retained positive body is irrelevant to completion refusal\n")
            summary = f"SLOT=0 RUNDIR={root} EXIT=7 TIMED_OUT=0 LOG={log} DIAG={root / 'diag'}"
            got = self.run_gate(
                "--profile", "owned", env={"NS_CFM_CONTRACT_SHEEP": str(fake),
                "NS_CFM_ARGV": str(argv), "NS_CFM_ATA_ENV": str(ata_env),
                "NS_CFM_FAKE_SUMMARY": summary, "NS_CFM_FAKE_EXIT": "7"})
            self.assertEqual(got.returncode, 2)
            self.assertIn("without completing the timed observation window", got.stderr)
            self.assertNotIn("site observation", got.stdout)

    def test_live_admits_clean_or_timed_completion_before_log_parser(self):
        for exit_status, timed_out in ((0, 0), (1, 1), (124, 1)):
            with self.subTest(exit_status=exit_status, timed_out=timed_out), tempfile.TemporaryDirectory() as td:
                root = Path(td)
                argv, ata_env = root / "argv", root / "ata-env"
                fake, log = self.fake_launcher(td), root / "boot.log"
                log.write_text("")
                summary = (f"SLOT=0 RUNDIR={root} EXIT={exit_status} TIMED_OUT={timed_out} "
                           f"LOG={log} DIAG={root / 'diag'}")
                got = self.run_gate(
                    "--profile", "owned", env={"NS_CFM_CONTRACT_SHEEP": str(fake),
                    "NS_CFM_ARGV": str(argv), "NS_CFM_ATA_ENV": str(ata_env),
                    "NS_CFM_FAKE_SUMMARY": summary,
                    "NS_CFM_FAKE_EXIT": str(exit_status)})
                self.assertEqual(got.returncode, 2)
                self.assertIn("exact site observation unavailable", got.stdout)
                self.assertNotIn("completion receipts", got.stderr)

    def test_prefs_admits_slot_owned_completion_before_log_parser(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            argv, ata_env = root / "argv", root / "ata-env"
            fake, log = self.fake_launcher(td), root / "boot.log"
            prefs = root / "prefs"
            prefs.write_text("rom /tmp/fake.rom\n")
            log.write_text("")
            summary = f"SLOT=0 RUNDIR={root} EXIT=0 TIMED_OUT=0 LOG={log} DIAG={root / 'diag'}"
            got = self.run_gate(
                "--prefs", str(prefs), env={"NS_CFM_CONTRACT_SLOT_BOOT": str(fake),
                "NS_CFM_ARGV": str(argv), "NS_CFM_ATA_ENV": str(ata_env),
                "NS_CFM_FAKE_SUMMARY": summary, "NS_CFM_FAKE_EXIT": "0"})
            self.assertEqual(got.returncode, 2)
            self.assertIn("exact site observation unavailable", got.stdout)
            self.assertNotIn("completion receipts", got.stderr)

    def test_live_refuses_missing_duplicate_malformed_or_mismatched_receipt(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            log, fake = root / "boot.log", self.fake_launcher(td)
            log.write_text("")
            valid = f"SLOT=0 RUNDIR={root} EXIT=0 TIMED_OUT=0 LOG={log} DIAG={root / 'diag'}"
            cases = {
                "missing": "",
                "duplicate": valid + "\n" + valid,
                "malformed": f"SLOT=0 EXIT=0 LOG={log}",
                "rc-mismatch": valid.replace("EXIT=0", "EXIT=1"),
                "foreign-log": valid.replace(f"LOG={log}", f"LOG={root / 'foreign.log'}"),
            }
            for name, summary in cases.items():
                with self.subTest(name=name):
                    argv, ata_env = root / (name + "-argv"), root / (name + "-ata")
                    got = self.run_gate(
                        "--profile", "owned", env={"NS_CFM_CONTRACT_SHEEP": str(fake),
                        "NS_CFM_ARGV": str(argv), "NS_CFM_ATA_ENV": str(ata_env),
                        "NS_CFM_FAKE_SUMMARY": summary, "NS_CFM_FAKE_EXIT": "0"})
                    self.assertEqual(got.returncode, 2)
                    self.assertIn("INFRA ERROR", got.stderr)

    def test_empty_log_is_refused_before_any_launcher(self):
        got = self.run_gate("--log", "")
        self.assertEqual(got.returncode, 2)
        self.assertIn("--log requires a nonempty value", got.stderr)


if __name__ == "__main__":
    unittest.main()
