"""Tests that the assets `sheep boot` RESOLVES are the ones the emulator actually receives.

WHY THIS FILE EXISTS: review of #355 found `sheep boot` preflighting `trampoline-elf`, storing
the resolved path, and then never passing it — so the emulator silently fell back to its
compiled-in `TRAMP_ASSET_DEFAULT_PATH` (`/tmp/newsheep/dump-9.0.1/MacOS.elf`,
trampoline_loader.h:36). Preflight certified one file while the boot read another, and the
fallback lives under /tmp, which macOS purges. The original verification only passed because
both copies happened to exist with the same md5.

A resolver that is not wired to the launch is worse than no resolver: it produces a green
checklist in front of a hard-fatal boot. These tests pin the wiring.

Offline: builds the argv only, never launches anything.
Run: python3 -m unittest test_sheep_boot_argv  (from SheepShaver/tools/)
"""

import argparse
import importlib.util
import json
import os
import shlex
import subprocess
import sys
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from io import StringIO
from types import SimpleNamespace
from pathlib import Path
from unittest import mock

_TOOLS = Path(__file__).resolve().parents[1]
for _sub in (_TOOLS, _TOOLS / "core"):
    if str(_sub) not in sys.path:
        sys.path.insert(0, str(_sub))

import apm
import ata_driver
from sheeplib import preflight
from sheeplib.profiles import ResolvedProfile
from test_sheep_media import (atapi_image, bare_hfs, bare_hfs_data, data_volume_image,
                              foreign_driver_disk, stale_driver_disk)
from test_sheep_runs import hermetic_path

def noncanonical_stale_disk(**kwargs):
    # The historical payload can be identified, but an extra private DDM
    # field disqualifies this disk from transparent substitution.
    disk, digest = stale_driver_disk(**kwargs)
    return disk[:32] + b"!" + disk[33:], digest


TOOLS = Path(__file__).resolve().parents[1]

# `sheep` has no .py extension, so import it by path.
_spec = importlib.util.spec_from_loader(
    "sheep_cli", importlib.machinery.SourceFileLoader("sheep_cli", str(TOOLS / "core/sheep")))
sheep_cli = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(sheep_cli)


_SAVED_PATH = None


def setUpModule():
    """#2588: children (`sheep`, ss-slot-boot.sh -> boot-signature.sh's /sbin/md5) must not
    depend on the caller's PATH. See test_sheep_runs.hermetic_path for what this adds."""
    global _SAVED_PATH
    _SAVED_PATH = os.environ.get("PATH")
    os.environ["PATH"] = hermetic_path(_SAVED_PATH)


def tearDownModule():
    if _SAVED_PATH is None:
        os.environ.pop("PATH", None)
    else:
        os.environ["PATH"] = _SAVED_PATH


class Args:
    """Stand-in for the argparse namespace `build_boot_command` consumes."""

    def __init__(self, profile="p", env=None, timeout=None, passthrough=None, media=None,
                 target=None, optical=None, system=None, exchange=None):
        self.profile = profile
        self.env = env
        self.timeout = timeout
        self.passthrough = passthrough or []
        self.media = media
        self.target = target
        self.optical = optical
        self.system = system
        self.exchange = exchange
        self.deep = False
        self.skip_build_check = True
        self.verbose = False


class BootArgvCase(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        for var in ("NS_M18_ASSET", "NS_M18_DISK_ISO", "NS_SLOT_ROM", "NS_SLOT_CDROM"):
            os.environ.pop(var, None)
        self.addCleanup(self.tmp.cleanup)
        self.cleanup_dirs: list[str] = []
        self.addCleanup(self._rm_tmpdirs)

    def _rm_tmpdirs(self):
        import shutil
        for d in self.cleanup_dirs:
            shutil.rmtree(d, ignore_errors=True)

    def make(self, name: str, size: int = 16) -> Path:
        p = self.root / name
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(b"x" * size)
        return p

    def build(self, profile, resolved, args=None):
        pf = preflight.Preflight(checks=[], resolved=resolved)
        cmd, env, tmpdir = sheep_cli.build_boot_command(profile, pf, args or Args())
        if tmpdir:
            self.cleanup_dirs.append(tmpdir)
        return cmd, env, tmpdir

    def test_hands_on_boot_is_not_marked_as_a_test_boot(self):
        """#3741 scope: a bare `sheep boot` keeps the emulator default (clipboard sharing ON).

        Only a caller that forwards --test-boot (every e2e runner) gets the harness default.
        """
        cmd, _, _ = self.build(ResolvedProfile(name="p"), {})
        self.assertNotIn("--test-boot", cmd)
        marked, _, _ = self.build(ResolvedProfile(name="p"), {},
                                  Args(passthrough=["--test-boot"]))
        self.assertEqual(marked.count("--test-boot"), 1)

    # ── the Critical finding ────────────────────────────────────────────────────────

    def test_resolved_trampoline_elf_is_passed_to_the_emulator(self):
        elf = self.make("MacOS.elf")
        cmd, _, _ = self.build(ResolvedProfile(name="p", assets=["trampoline-elf"]),
                               {"trampoline-elf": elf})
        self.assertIn("--setenv", cmd)
        self.assertIn(f"NS_M18_ASSET={elf}", cmd,
                      "resolving the ELF and not passing it lets the emulator read its "
                      "compiled-in /tmp default instead — the exact purge-fragile path #355 "
                      "exists to retire")

    def test_elf_uses_setenv_not_env_because_paths_contain_spaces(self):
        """The real ROM is '2001-12-19 - Mac OS ROM 9.0.1.rom'; --env word-splits."""
        elf = self.make("dir with spaces/MacOS.elf")
        cmd, _, _ = self.build(ResolvedProfile(name="p", assets=["trampoline-elf"]),
                               {"trampoline-elf": elf})
        idx = cmd.index(f"NS_M18_ASSET={elf}")
        self.assertEqual(cmd[idx - 1], "--setenv",
                         "a spacey path via --env is shredded into bogus tokens")

    def test_caller_supplied_ns_m18_asset_wins(self):
        elf = self.make("MacOS.elf")
        os.environ["NS_M18_ASSET"] = "/my/own/MacOS.elf"
        self.addCleanup(os.environ.pop, "NS_M18_ASSET", None)
        cmd, _, _ = self.build(ResolvedProfile(name="p", assets=["trampoline-elf"]),
                               {"trampoline-elf": elf})
        self.assertNotIn(f"NS_M18_ASSET={elf}", cmd,
                         "an explicit override must not be second-guessed")

    def test_profile_without_the_elf_does_not_get_the_var(self):
        cmd, _, _ = self.build(ResolvedProfile(name="p"), {})
        self.assertFalse([t for t in cmd if t.startswith("NS_M18_ASSET=")])

    # ── ROM / CD reach the wrapper's built-in prefs ─────────────────────────────────

    def test_resolved_rom_and_iso_are_passed_as_wrapper_env(self):
        """These are `rom`/`cdrom` PREFS lines, not emulator env, so they travel via
        NS_SLOT_ROM / NS_SLOT_CDROM. Without this, staging a ROM in repo-root assets/ had no
        effect on what actually got opened — the feature only worked on the one machine whose
        legacy paths were the hardcoded ones."""
        rom, iso = self.make("rom.rom"), self.make("cd.iso")
        _, env, _ = self.build(ResolvedProfile(name="p", assets=["rom-newworld", "iso-921"]),
                               {"rom-newworld": rom, "iso-921": iso})
        self.assertEqual(env["NS_SLOT_ROM"], str(rom))
        self.assertEqual(env["NS_SLOT_CDROM"], str(iso))

    def test_resolved_iso_is_the_explicit_of_disk_medium(self):
        iso = self.make("cd.iso")
        profile = ResolvedProfile(
            name="p", assets=["iso-921"], env=["NS_M18_DISK_SERVE=1"])
        cmd, _, _ = self.build(profile, {"iso-921": iso})
        self.assertIn(f"NS_M18_DISK_ISO={iso}", cmd)

    def test_profile_iso_remains_of_medium_when_ata_boot_disk_is_also_declared(self):
        iso = self.make("cd.iso")
        ata = self.make("boot.dsk", size=64)
        profile = ResolvedProfile(
            name="p", assets=["iso-921"], ata_image="disk-ata-921",
            env=["NS_M18_DISK_SERVE=1"])
        cmd, _, _ = self.build(profile, {"iso-921": iso, "disk-ata-921": ata})
        self.assertIn(f"NS_M18_DISK_ISO={iso}", cmd,
                      "preserve the supported profile's existing OF medium selection")

    def test_caller_supplied_of_medium_wins(self):
        iso = self.make("cd.iso")
        explicit = self.make("my-system.dsk")
        profile = ResolvedProfile(
            name="p", assets=["iso-921"], env=["NS_M18_DISK_SERVE=1"])
        cmd, _, _ = self.build(
            profile, {"iso-921": iso}, Args(env=[f"NS_M18_DISK_ISO={explicit}"]))
        self.assertEqual([t for t in cmd if t.startswith("NS_M18_DISK_ISO=")],
                         [f"NS_M18_DISK_ISO={explicit}"])

    def test_disk_serve_without_a_medium_is_rejected_before_launch(self):
        profile = ResolvedProfile(name="p", env=["NS_M18_DISK_SERVE=1"])
        pf = preflight.Preflight(checks=[], resolved={})
        stderr = StringIO()
        with mock.patch.object(sheep_cli.preflight_mod, "preflight_profile", return_value=pf):
            with redirect_stderr(stderr):
                result = sheep_cli.preflight_boot(profile, None, Args())
        self.assertIsNone(result)
        self.assertIn("boot-medium", stderr.getvalue())
        self.assertIn("--media/--optical/--system", stderr.getvalue())

    def test_real_preflight_parser_reaches_the_check_without_a_traceback(self):
        """Use argparse's real Namespace: synthetic Args once hid a missing attribute."""
        proc = subprocess.run(
            [str(TOOLS / "core/sheep"), "preflight", "--profile", "heavy-finder",
             "--skip-build-check"], capture_output=True, text=True, timeout=120)
        self.assertIn(proc.returncode, (0, 2), proc.stderr)
        self.assertNotIn("Traceback", proc.stderr)
        self.assertTrue("READY" in proc.stdout or "PREFLIGHT FAILED" in proc.stderr)

    def test_caller_enabled_disk_serve_is_preflighted(self):
        profile = ResolvedProfile(name="p")
        pf = preflight.Preflight(checks=[], resolved={})
        stderr = StringIO()
        args = Args(env=["NS_M18_DISK_SERVE=1"])
        with mock.patch.object(sheep_cli.preflight_mod, "preflight_profile", return_value=pf):
            with redirect_stderr(stderr):
                result = sheep_cli.preflight_boot(profile, None, args)
        self.assertIsNone(result)
        self.assertIn("boot-medium", stderr.getvalue())
        with self.assertRaisesRegex(RuntimeError, "no explicit boot medium"):
            self.build(profile, {}, args)

    def test_multiple_resolved_isos_are_rejected_as_ambiguous(self):
        profile = ResolvedProfile(
            name="p", assets=["iso-one", "iso-two"], env=["NS_M18_DISK_SERVE=1"])
        resolved = {"iso-one": self.make("one.iso"), "iso-two": self.make("two.iso")}
        with self.assertRaisesRegex(RuntimeError, "multiple ISO boot media"):
            self.build(profile, resolved)

        pf = preflight.Preflight(checks=[], resolved=resolved)
        stderr = StringIO()
        stdout = StringIO()
        with mock.patch.object(sheep_cli.preflight_mod, "preflight_profile", return_value=pf):
            with redirect_stdout(stdout), redirect_stderr(stderr):
                result = sheep_cli.preflight_boot(profile, None, Args())
        self.assertIsNone(result)
        out = stdout.getvalue() + stderr.getvalue()
        self.assertIn("multiple distinct ISO media", out)
        self.assertIn("one.iso", out, "name the files, or a real ambiguity is undiagnosable")
        self.assertIn("two.iso", out)

    def test_disk_serve_with_caller_media_uses_the_wrapped_boot_medium(self):
        import struct
        source = self.root / "system.hfs"
        payload = bytearray(8 * 512)
        struct.pack_into(">H", payload, 0, 0x4C4B)
        struct.pack_into(">H", payload, 2 * 512, 0x4244)
        source.write_bytes(payload)
        profile = ResolvedProfile(
            name="p", ata_image="disk-ata-921", env=["NS_M18_DISK_SERVE=1"])
        cmd, _, tmpdir = self.build(profile, {}, Args(media=str(source)))
        ata = next(t.split("=", 1)[1] for t in cmd if t.startswith("NS_M18_ATA_IMAGE="))
        self.assertIn(f"NS_M18_DISK_ISO={ata}", cmd)
        self.assertIsNotNone(tmpdir)

    def test_caller_supplied_slot_rom_wins(self):
        rom = self.make("rom.rom")
        os.environ["NS_SLOT_ROM"] = "/my/rom.rom"
        self.addCleanup(os.environ.pop, "NS_SLOT_ROM", None)
        _, env, _ = self.build(ResolvedProfile(name="p", assets=["rom-newworld"]),
                               {"rom-newworld": rom})
        self.assertNotIn("NS_SLOT_ROM", env)

    # ── the ATA per-run copy ────────────────────────────────────────────────────────

    def test_ata_image_is_copied_and_the_copy_is_what_is_passed(self):
        src = self.make("boot.dsk", size=64)
        cmd, _, tmpdir = self.build(ResolvedProfile(name="p", ata_image="disk-ata-921"),
                                    {"disk-ata-921": src})
        self.assertIsNotNone(tmpdir)
        passed = [t for t in cmd if t.startswith("NS_M18_ATA_IMAGE=")]
        self.assertEqual(len(passed), 1)
        copy_path = Path(passed[0].split("=", 1)[1])
        self.assertNotEqual(copy_path, src, "must not point the emulator at the shared asset")
        self.assertTrue(copy_path.exists())
        self.assertEqual(copy_path.read_bytes(), src.read_bytes())
        self.assertTrue(os.access(copy_path, os.W_OK), "the copy must be WRITABLE")

    def test_managed_ata_copy_carries_canonical_source_identity(self):
        """BOOT-SIG must name the managed source, not sheep-ata-<random>/copy."""
        src = self.make("boot.dsk", size=64)
        cmd, _, _ = self.build(ResolvedProfile(name="p", ata_image="disk-ata-921"),
                               {"disk-ata-921": src})
        idx = cmd.index("--ata-identity")
        identity = cmd[idx + 1]
        self.assertIn("asset=disk-ata-921", identity)
        self.assertIn(f"path={src.resolve()}", identity)
        self.assertIn("size=64", identity)
        self.assertNotIn("sheep-ata-", identity)

    def test_caller_supplied_ata_image_skips_the_copy(self):
        """Don't clone 671 MB we are about to override; the caller's --env wins anyway."""
        src = self.make("boot.dsk", size=64)
        args = Args(env=["NS_M18_ATA_IMAGE=/my/disk.dsk"])
        cmd, _, tmpdir = self.build(ResolvedProfile(name="p", ata_image="disk-ata-921"),
                                    {"disk-ata-921": src}, args)
        self.assertIsNone(tmpdir, "no temp copy should have been made")
        self.assertIn("NS_M18_ATA_IMAGE=/my/disk.dsk", cmd)
        self.assertEqual(len([t for t in cmd if t.startswith("NS_M18_ATA_IMAGE=")]), 1)

    def test_manual_ata_preflight_accepts_ata_and_last_override_wins(self):
        ata = self.root / "boot-ata.dsk"
        ata.write_bytes(apm.wrap_hfs_with_driver(
            bare_hfs(), ata_driver.driver_image()))
        info = sheep_cli.validate_manual_ata_override([
            "NS_M18_ATA_IMAGE=/superseded", f"NS_M18_ATA_IMAGE={ata}"])
        self.assertEqual(info.path, ata.resolve())

    def test_manual_ata_preflight_rejects_cd_driver_map(self):
        cd = self.root / "combined-but-cd-class.dsk"
        cd.write_bytes(atapi_image(bare_hfs(name="Mac OS 9.2.2")))
        with self.assertRaisesRegex(ValueError, r"apm-cd.*Apple_Driver_ATA"):
            sheep_cli.validate_manual_ata_override([f"NS_M18_ATA_IMAGE={cd}"])

    def test_manual_ata_preflight_rejects_missing_and_empty_overrides(self):
        for value in ("", str(self.root / "missing.dsk")):
            with self.subTest(value=value), self.assertRaises(ValueError):
                sheep_cli.validate_manual_ata_override([f"NS_M18_ATA_IMAGE={value}"])

    def test_missing_resolution_for_a_declared_ata_image_raises(self):
        with self.assertRaises(RuntimeError):
            self.build(ResolvedProfile(name="p", ata_image="disk-ata-921"), {})

    def test_bare_hfs_media_gets_transient_locked_wrapper_and_no_cd(self):
        import struct
        src = self.root / "boot.hfs"
        payload = bytearray(8 * 512)
        struct.pack_into(">H", payload, 0, 0x4C4B)
        struct.pack_into(">H", payload, 2 * 512, 0x4244)
        src.write_bytes(payload)
        args = Args(media=str(src))
        cmd, env, tmpdir = self.build(
            ResolvedProfile(name="p", ata_image="disk-ata-921"), {}, args)
        passed = [t for t in cmd if t.startswith("NS_M18_ATA_IMAGE=")]
        self.assertEqual(len(passed), 1)
        self.assertNotEqual(Path(passed[0].split("=", 1)[1]), src)
        self.assertEqual(env["NS_SLOT_NO_CDROM"], "1")
        self.assertEqual(src.read_bytes(), payload)
        self.assertIsNotNone(tmpdir)

    def test_iso_media_is_attached_for_a_caller_owned_prefs_template(self):
        source = self.root / "install.iso"
        source.write_bytes(atapi_image(bare_hfs(name="Install CD")))
        cmd, env, tmpdir = self.build(
            ResolvedProfile(name="p", ata_image="disk-ata-921"), {},
            Args(media=str(source), passthrough=["--prefs", "/vm/prefs"]))
        self.assertIn("NS_SLOT_MEDIA_CDROM", env)
        self.assertEqual(env["NS_SLOT_MEDIA_CDROM"], str(source.resolve()))
        self.assertEqual(cmd[-2:], ["--prefs", "/vm/prefs"])
        self.assertIsNotNone(tmpdir)

    def test_media_and_manual_ata_are_not_both_emitted(self):
        """cmd_boot rejects this combination; argv assembly still must not clone a profile disk."""
        args = Args(media=None, env=["NS_M18_ATA_IMAGE=/mine.dsk"])
        cmd, _, tmpdir = self.build(
            ResolvedProfile(name="p", ata_image="disk-ata-921"),
            {"disk-ata-921": self.make("asset.dsk")}, args)
        self.assertIsNone(tmpdir)
        self.assertEqual([t for t in cmd if t.startswith("NS_M18_ATA_IMAGE=")],
                         ["NS_M18_ATA_IMAGE=/mine.dsk"])

    def test_writable_target_is_passed_as_the_persistent_slave_backend(self):
        target = self.make("install-target.dsk", size=4096)
        cmd, _, _ = self.build(ResolvedProfile(name="p"), {}, Args(target=str(target)))
        self.assertIn(f"NS_M18_ATA_SLAVE_IMAGE={target.resolve()}", cmd)
        self.assertEqual(target.read_bytes(), b"x" * 4096,
                         "the launcher must not clone, wrap, or pre-format the installer target")

    def test_native_optical_and_target_are_distinct_persistent_devices(self):
        optical = self.root / "Mac OS Install 9.2.2.iso"
        optical.write_bytes(atapi_image(bare_hfs(name="Install CD")))
        target = self.make("My Mac system.dsk", size=4096)
        cmd, env, tmpdir = self.build(
            ResolvedProfile(name="newworld-native-product"), {},
            Args(profile="newworld-native-product", optical=str(optical), target=str(target)))
        self.assertIn(f"NS_M18_ATAPI_IMAGE={optical.resolve()}", cmd)
        self.assertIn(f"NS_M18_ATA_SLAVE_IMAGE={target.resolve()}", cmd)
        self.assertIsNone(tmpdir, "native optical must not manufacture a compatibility wrapper")
        self.assertNotIn("NS_SLOT_MEDIA_CDROM", env)

    def test_installer_cd_is_named_as_the_startup_device(self):
        # A bootpath naming ata-disk@0 matches no Drive Queue entry when device 0 is the
        # CD, so the ROM waits out its 25 s give-up deadline (the blinking `?`).
        optical = self.root / "install.iso"
        optical.write_bytes(atapi_image(bare_hfs(name="Install CD")))
        part = sheep_cli.media_mod.inspect(optical).partition_index
        target = self.make("target.dsk", size=4096)
        with mock.patch.dict(os.environ, {}, clear=False):
            os.environ.pop("NS_SHEEP_OPTICAL_BOOTPATH", None)
            cmd, _, _ = self.build(
                ResolvedProfile(name="newworld-native-product"), {},
                Args(profile="newworld-native-product", optical=str(optical),
                     target=str(target)))
        self.assertIn(f"NS_M18_OFCI_BOOTPATH=/pci/mac-io/ata-3/atapi-disk@0:{part}", cmd)

    def test_installer_cd_bootpath_rollback_and_scope(self):
        optical = self.root / "install.iso"
        optical.write_bytes(atapi_image(bare_hfs(name="Install CD")))
        system = self.root / "system.dsk"
        system.write_bytes(apm.wrap_hfs_with_driver(
            bare_hfs(name="Macintosh HD"), ata_driver.driver_image(), writable=True))
        cases = [
            ({"NS_SHEEP_OPTICAL_BOOTPATH": "0"}, Args(profile="p", optical=str(optical))),
            ({}, Args(profile="p", optical=str(optical), system=str(system))),
            ({}, Args(profile="p", optical=str(optical),
                      env=["NS_M18_OFCI_BOOTPATH=/caller/path"])),
            ({}, Args(profile="p", optical=str(optical), env=["NS_M18_ATAPI_DEVICE=1"])),
        ]
        for extra, args in cases:
            with self.subTest(extra=extra, env=args.env, system=args.system), \
                    mock.patch.dict(os.environ, extra, clear=False):
                if not extra:
                    os.environ.pop("NS_SHEEP_OPTICAL_BOOTPATH", None)
                cmd, _, _ = self.build(ResolvedProfile(name="p"), {}, args)
                self.assertFalse(any("atapi-disk@0" in tok for tok in cmd), cmd)

    def test_system_disk_is_persistent_primary_and_spacey_path_is_one_token(self):
        system = self.root / "My Installed Mac/system disk.dsk"
        system.parent.mkdir(parents=True)
        system.write_bytes(apm.wrap_hfs_with_driver(
            bare_hfs(name="Macintosh HD"), ata_driver.driver_image(), writable=True))
        cmd, _, tmpdir = self.build(
            ResolvedProfile(name="newworld-native-product"), {},
            Args(profile="newworld-native-product", system=str(system)))
        token = f"NS_M18_ATA_IMAGE={system.resolve()}"
        self.assertIn(token, cmd)
        self.assertEqual(cmd[cmd.index(token) - 1], "--setenv")
        self.assertIsNone(tmpdir)

    def test_newclassic_product_attaches_the_system_disk_itself_read_write(self):
        """#2871 middle path: SheepStation's New Classic launch passes the Mac's disk with
        --system, so the emulator opens that file (no per-run copy) and the profile's
        NS_PK_DISK_RW=1 makes the .Disk HLE attach it read-write."""
        from sheeplib import profiles as sheep_profiles
        system = self.root / "Test Mac.sheepvm/Test Mac.dsk"
        system.parent.mkdir(parents=True)
        system.write_bytes(apm.wrap_hfs_with_driver(
            bare_hfs(name="Macintosh HD"), ata_driver.driver_image(), writable=True))
        prof = sheep_profiles.resolve_profile("newclassic-product-v0228")
        cmd, _, tmpdir = self.build(
            prof, {}, Args(profile=prof.name, system=str(system)))
        self.assertIn(f"NS_M18_ATA_IMAGE={system.resolve()}", cmd)
        self.assertIsNone(tmpdir, "--system must not make a per-run copy")
        # The profile's ENV reaches the emulator through ss-slot-boot.sh --profile.
        self.assertEqual(cmd[cmd.index("--profile") + 1], "newclassic-product-v0228")
        self.assertEqual(prof.env_map.get("NS_PK_DISK_RW"), "1")

    def test_system_disk_rejects_random_and_cd_media(self):
        random_disk = self.make("random-system.dsk", size=4096)
        cd = self.root / "installer-as-system.iso"
        cd.write_bytes(atapi_image(bare_hfs(name="Install CD")))
        for candidate in (random_disk, cd):
            with self.subTest(candidate=candidate.name), self.assertRaisesRegex(
                    ValueError, "system disk"):
                sheep_cli.system_path(str(candidate))

    def test_system_disk_accepts_ata_apm_media(self):
        system = self.root / "system.dsk"
        system.write_bytes(apm.wrap_hfs_with_driver(
            bare_hfs(name="Macintosh HD"), ata_driver.driver_image(), writable=True))
        path, info = sheep_cli.system_path(str(system))
        self.assertEqual(path, system.resolve())
        self.assertTrue(info.ata_ready)

    def test_import_preflight_reads_original_but_launch_still_requires_write(self):
        system = self.root / "Installed Mac Ω with spaces.dsk"
        original = apm.wrap_hfs_with_driver(
            bare_hfs(name="Macintosh HD"), ata_driver.driver_image(), writable=True)
        system.write_bytes(original)
        system.chmod(0o444)
        self.addCleanup(system.chmod, 0o644)
        args = Args(profile="newworld-native-product-v0228")
        args.import_source = str(system)
        with mock.patch.object(sheep_cli, "preflight_boot", return_value=object()) as check:
            with redirect_stdout(StringIO()):
                self.assertEqual(sheep_cli.cmd_preflight(args), 0)
            self.assertEqual(check.call_count, 1, "source admission must still run profile preflight")
        self.assertEqual(system.read_bytes(), original)
        self.assertEqual(system.stat().st_mode & 0o777, 0o444)
        for validator in (sheep_cli.target_path, sheep_cli.system_path, sheep_cli.exchange_path):
            with self.subTest(validator=validator.__name__), self.assertRaisesRegex(ValueError, "not writable"):
                validator(str(system))

    def test_import_source_refuses_locked_and_invalid_media(self):
        locked = self.root / "locked.dsk"
        locked.write_bytes(apm.wrap_hfs_with_driver(
            bare_hfs(name="Locked"), ata_driver.driver_image(), writable=False))
        random_disk = self.make("invalid-import.dsk", size=4096)
        for path in (locked, random_disk):
            with self.subTest(path=path), self.assertRaises(ValueError):
                sheep_cli.system_path(str(path), import_source=True)

    def test_import_source_cannot_be_forwarded_to_boot(self):
        for tail in (["--import-source", "/unowned.dsk"],
                     ["--import-source=/unowned.dsk"],
                     ["--", "--import-source", "/unowned.dsk"]):
            with self.subTest(tail=tail), mock.patch.object(sheep_cli, "cmd_boot") as boot:
                with redirect_stderr(StringIO()), self.assertRaises(SystemExit) as stopped:
                    sheep_cli.main(["boot", "--profile", "newworld-native-product-v0228", *tail])
                self.assertEqual(stopped.exception.code, 2)
                boot.assert_not_called()

    def test_import_source_cannot_mix_with_launch_storage(self):
        args = Args(system="/owned.dsk")
        args.import_source = "/source.dsk"
        with redirect_stderr(StringIO()), mock.patch.object(sheep_cli, "preflight_boot") as check:
            self.assertEqual(sheep_cli.cmd_preflight(args), 2)
        check.assert_not_called()

    def test_import_source_rejects_empty_selector_before_default_media(self):
        args = Args()
        args.import_source = ""
        with redirect_stderr(StringIO()), mock.patch.object(sheep_cli, "apply_implicit_default") as default:
            self.assertEqual(sheep_cli.cmd_preflight(args), 2)
        default.assert_not_called()

    def test_exchange_disk_is_writable_device_one_and_disables_empty_atapi(self):
        system = self.root / "system.dsk"
        exchange = self.root / "exchange.dsk"
        system.write_bytes(apm.wrap_hfs_with_driver(
            bare_hfs(name="Macintosh HD"), ata_driver.driver_image(), writable=True))
        exchange.write_bytes(apm.wrap_hfs_with_driver(
            bare_hfs(name="NewSheep Exchange"), ata_driver.driver_image(), writable=True))
        cmd, _, tmpdir = self.build(
            ResolvedProfile(name="newworld-native-product"), {},
            Args(profile="newworld-native-product", system=str(system),
                 exchange=str(exchange)))
        self.assertIn(f"NS_M18_ATA_IMAGE={system.resolve()}", cmd)
        self.assertIn(f"NS_M18_ATA_SLAVE_IMAGE={exchange.resolve()}", cmd)
        self.assertIn("NS_M18_ATA_SLAVE_REMOVABLE=1", cmd)
        self.assertNotIn("NS_M18_ATAPI_DEVICE=1", cmd)
        self.assertFalse(any(token.startswith("NS_M18_ATAPI_IMAGE=") for token in cmd))
        self.assertIsNone(tmpdir)

    def test_fixed_second_disk_owns_the_empty_optical_slot(self):
        system = self.root / "system.dsk"
        system.write_bytes(apm.wrap_hfs_with_driver(
            bare_hfs(name="Macintosh HD"), ata_driver.driver_image(), writable=True))
        slave = f"NS_M18_ATA_SLAVE_IMAGE={self.root / 'second.dsk'}"
        args = Args(profile="newworld-native-product-v0228", system=str(system), env=[slave])
        cmd, _, _ = self.build(ResolvedProfile(name=args.profile), {}, args)
        self.assertIn(slave, cmd)
        self.assertNotIn("NS_M18_ATAPI_DEVICE=1", cmd)
        self.assertNotIn("NS_M18_ATA_SLAVE_REMOVABLE=1", cmd)
        args.optical = str(self.root / "disc.iso")
        with redirect_stderr(StringIO()) as err:
            self.assertEqual(sheep_cli.cmd_boot(args), 2)
        self.assertIn("both use device 1", err.getvalue())

        args.env = []
        args.optical = None
        with mock.patch.dict(os.environ, {"NS_M18_ATA_SLAVE_IMAGE": "ambient.dsk"}):
            cmd, env, _ = self.build(ResolvedProfile(name=args.profile), {}, args)
        self.assertIn("NS_M18_ATAPI_DEVICE=1", cmd)
        self.assertEqual(env["NS_M18_ATA_SLAVE_IMAGE"], "")

    def test_exchange_disk_requires_writable_ata_hfs(self):
        locked = self.root / "locked-exchange.dsk"
        locked.write_bytes(apm.wrap_hfs_with_driver(
            bare_hfs(name="Locked"), ata_driver.driver_image(), writable=False))
        random_disk = self.make("random-exchange.dsk", size=4096)
        for candidate in (locked, random_disk):
            with self.subTest(candidate=candidate.name), self.assertRaisesRegex(
                    ValueError, "exchange disk"):
                sheep_cli.exchange_path(str(candidate))

    def test_stale_system_and_exchange_admitted_by_default_without_rewrite(self):
        system, exchange = self.root / "system.dsk", self.root / "exchange.dsk"
        boot, digest = stale_driver_disk(name="Macintosh HD")
        data, _ = stale_driver_disk()
        system.write_bytes(boot)
        exchange.write_bytes(data)
        with mock.patch.object(sheep_cli.media_mod, "REFRESHABLE_DRIVER_SHA256", {digest}):
            args = Args(profile="newworld-native-product-v0228", system=str(system),
                        exchange=str(exchange))
            rc, text, _ = self._run_launch(sheep_cli.cmd_boot, args)
            self.assertEqual(rc, "launched", text)
            self.assertIsNone(self.refusal(text))
            self.assertEqual(self.warnings(text), [])
        self.assertEqual(system.read_bytes(), boot)
        self.assertEqual(exchange.read_bytes(), data)

    def test_fixed_secondary_cannot_bypass_retirement_or_alias_system(self):
        original = self.root / "system.dsk"
        original.write_bytes(apm.wrap_hfs_with_driver(
            bare_hfs(), ata_driver.driver_image(), writable=True))
        disk, digest = stale_driver_disk()
        secondary = self.root / "secondary.dsk"
        secondary.write_bytes(disk)
        alias = self.root / "alias.dsk"
        os.link(original, alias)
        key = "NS_M18_ATA_SLAVE_IMAGE="
        args = Args(profile="newworld-native-product-v0228", system=str(original))
        with mock.patch.object(sheep_cli.media_mod, "REFRESHABLE_DRIVER_SHA256", {digest}), \
                mock.patch.object(ata_driver, "COPY_ONLY_IDENTITIES", {digest}):
            for cmd in (sheep_cli.cmd_preflight, sheep_cli.cmd_boot):
                args.env = [key + str(alias), key + str(secondary)]
                rc, text, _ = self._run_launch(cmd, args)
                self.assertEqual(rc, 2, text)
                self.assertEqual(self.refusal(text)["role"], "secondary")
                self.assertIn("NS_M18_ATA_SLAVE_IMAGE", text)
                args.env.reverse()
                rc, text, _ = self._run_launch(cmd, args)
                self.assertEqual(rc, 2, text)
                self.assertIn("must differ from the primary", text)

    def test_retired_driver_keeps_copy_upgrade(self):
        payload, digest = stale_driver_disk()
        original, copy = self.root / "old.dsk", self.root / "new.dsk"
        original.write_bytes(payload)
        media = sheep_cli.media_mod
        with mock.patch.object(media, "REFRESHABLE_DRIVER_SHA256", {digest}), \
                mock.patch.object(ata_driver, "COPY_ONLY_IDENTITIES", {digest}):
            with self.assertRaises(sheep_cli.StaleDriverRefusal) as refusal:
                sheep_cli.exchange_path(str(original))
            self.assertIn("refresh-driver", str(refusal.exception))
            media.refresh_generated_driver(original, copy)
            self.assertEqual(media.generated_driver_state(copy), "current")
            self.assertEqual(sheep_cli.exchange_path(str(copy))[0], copy.resolve())
        self.assertEqual(original.read_bytes(), payload)
        self.assertEqual(copy.read_bytes()[128*512:], payload[128*512:])

    def test_exchange_disk_with_stale_generated_driver_is_refused_with_recovery(self):
        # #58: this disk used to attach, boot, and silently never mount in the guest.
        payload, old_hash = noncanonical_stale_disk()
        exchange = self.root / "old exchange.dsk"
        exchange.write_bytes(payload)
        known = mock.patch.object(
            sheep_cli.media_mod, "REFRESHABLE_DRIVER_SHA256", frozenset({old_hash}))
        with known:
            with self.assertRaises(sheep_cli.StaleDriverRefusal) as refused:
                sheep_cli.exchange_path(str(exchange))
        self.assertIsInstance(refused.exception, ValueError, "callers' exit-2 path must hold")
        self.assertEqual(refused.exception.role, "exchange")
        message = str(refused.exception)
        self.assertIn("stale", message)
        self.assertIn("--exchange", message)
        recovery = sheep_cli.stale_driver_recovery_command(exchange.resolve())
        self.assertIn(recovery, message)
        refreshed = exchange.resolve().with_name("old exchange-refreshed.dsk")
        # N5: the invoked script's absolute path, not a bare `sheep` that is rarely on PATH.
        argv = shlex.split(recovery)
        self.assertEqual(argv, [str((TOOLS / "core/sheep").resolve()), "media", "refresh-driver",
                                str(exchange.resolve()), "-o", str(refreshed)])
        self.assertEqual(exchange.read_bytes(), payload, "refusal must not rewrite the original")

        # Following the printed recovery verbatim yields a copy --exchange accepts.
        with known:
            with redirect_stdout(StringIO()):
                self.assertEqual(sheep_cli.main(argv[1:]), 0)
            resolved, _info = sheep_cli.exchange_path(str(refreshed))
        self.assertEqual(resolved, refreshed)
        self.assertEqual(exchange.read_bytes(), payload)

    def test_system_disk_with_stale_generated_driver_is_refused_with_recovery(self):
        # #58 widened (N4): same read-only predicate, role-specific recovery wording.
        payload, old_hash = noncanonical_stale_disk(name="Macintosh HD")
        system = self.root / "system.dsk"
        system.write_bytes(payload)
        known = mock.patch.object(
            sheep_cli.media_mod, "REFRESHABLE_DRIVER_SHA256", frozenset({old_hash}))
        with known, self.assertRaises(sheep_cli.StaleDriverRefusal) as refused:
            sheep_cli.system_path(str(system))
        self.assertEqual(refused.exception.role, "system")
        message = str(refused.exception)
        self.assertIn("boot the copy with --system", message)
        self.assertIn("blinking ?", message, "state the measured system-disk failure")
        self.assertIn("bdc8c141", message, "scope it to the measured identity")
        self.assertIn(sheep_cli.stale_driver_recovery_command(system.resolve()), message)
        with known, self.assertRaises(sheep_cli.StaleDriverRefusal) as imported:
            sheep_cli.system_path(str(system), import_source=True)
        self.assertEqual(imported.exception.role, "import-source")
        self.assertIn("import the copy", str(imported.exception))
        self.assertEqual(system.read_bytes(), payload)
        # Unknown identity (not patched in): attaches exactly as before.
        resolved, _info = sheep_cli.system_path(str(system))
        self.assertEqual(resolved, system.resolve())

    def test_stale_driver_refusal_carries_machine_readable_marker(self):
        # The app keys on this line, never the prose (N1).
        payload, old_hash = noncanonical_stale_disk(name="Macintosh HD")
        system = self.root / "system.dsk"
        system.write_bytes(payload)
        err = StringIO()
        with mock.patch.object(sheep_cli.media_mod, "REFRESHABLE_DRIVER_SHA256",
                               frozenset({old_hash})), \
                mock.patch.object(sheep_cli, "preflight_boot") as check, \
                redirect_stderr(err), redirect_stdout(StringIO()):
            rc = sheep_cli.cmd_preflight(Args(
                profile="newworld-native-product-v0228", system=str(system)))
        self.assertEqual(rc, 2)
        check.assert_not_called()
        markers = [line for line in err.getvalue().splitlines()
                   if line.startswith(sheep_cli.STALE_DRIVER_MARKER)]
        self.assertEqual(len(markers), 1, err.getvalue())
        facts = json.loads(markers[0][len(sheep_cli.STALE_DRIVER_MARKER):])
        self.assertEqual(facts["code"], "stale-ata-driver")
        self.assertEqual(facts["role"], "system")
        self.assertEqual(facts["path"], str(system.resolve()))
        self.assertEqual(facts["recovery"],
                         sheep_cli.stale_driver_recovery_command(system.resolve()))

    def test_new_classic_system_disk_skips_the_ata_driver_check(self):
        # New Classic serves the disk through the .Disk HLE seam, never its ATA driver.
        from sheeplib import profiles as sheep_profiles
        payload, old_hash = noncanonical_stale_disk(name="Macintosh HD")
        system = self.root / "system.dsk"
        system.write_bytes(payload)
        prof = sheep_profiles.resolve_profile("newclassic-product-v0228")
        self.assertFalse(sheep_cli.profile_loads_disk_ata_driver(prof))
        self.assertTrue(sheep_cli.profile_loads_disk_ata_driver(
            sheep_profiles.resolve_profile("newworld-native-product-v0228")))
        err = StringIO()
        with mock.patch.object(sheep_cli.media_mod, "REFRESHABLE_DRIVER_SHA256",
                               frozenset({old_hash})), \
                mock.patch.object(sheep_cli, "preflight_boot", return_value=None) as check, \
                redirect_stderr(err), redirect_stdout(StringIO()):
            sheep_cli.cmd_preflight(Args(profile=prof.name, system=str(system)))
        self.assertNotIn(sheep_cli.STALE_DRIVER_MARKER, err.getvalue())
        self.assertEqual(check.call_count, 1, err.getvalue())

    def test_hle_exemption_reads_the_effective_env(self):
        # P2: --env overlays the profile; only a profile may exempt itself.
        from sheeplib import profiles as sheep_profiles
        classic = sheep_profiles.resolve_profile("newclassic-product-v0228")
        native = sheep_profiles.resolve_profile("newworld-native-product-v0228")
        loads = sheep_cli.profile_loads_disk_ata_driver
        self.assertFalse(loads(classic, None))
        self.assertTrue(loads(classic, ["NS_II_BOOT_DISK_HLE=0"]))
        self.assertFalse(loads(classic, ["NS_II_BOOT_DISK_HLE=0", "NS_II_BOOT_DISK_HLE=1"]))
        self.assertTrue(loads(native, ["NS_II_BOOT_DISK_HLE=1"]))

    def test_build_boot_command_judges_the_driver_by_profile(self):
        # P1: the builder does not rely on its caller having validated.
        from sheeplib import profiles as sheep_profiles
        payload, old_hash = noncanonical_stale_disk(name="Macintosh HD")
        system = self.root / "system.dsk"
        system.write_bytes(payload)
        with mock.patch.object(sheep_cli.media_mod, "REFRESHABLE_DRIVER_SHA256",
                               frozenset({old_hash})), redirect_stdout(StringIO()):
            with self.assertRaises(sheep_cli.StaleDriverRefusal):
                self.build(ResolvedProfile(name="newworld-native-product"), {},
                           Args(profile="newworld-native-product", system=str(system)))
            classic = sheep_profiles.resolve_profile("newclassic-product-v0228")
            cmd, _, _ = self.build(classic, {}, Args(profile=classic.name, system=str(system)))
        self.assertIn(f"NS_M18_ATA_IMAGE={system.resolve()}", cmd)

    def test_disc_insert_preflight_does_not_rejudge_the_admitted_system_disk(self):
        # B2: Insert Disc into an installed Mac must not refuse on device 0's driver.
        payload, old_hash = noncanonical_stale_disk(name="Macintosh HD")
        system = self.root / "system.dsk"
        system.write_bytes(payload)
        optical = self.root / "data.iso"
        optical.write_bytes(atapi_image(bare_hfs(name="Data CD")))
        known = mock.patch.object(sheep_cli.media_mod, "REFRESHABLE_DRIVER_SHA256",
                                  frozenset({old_hash}))
        for disc_insert, refused in ((True, False), (False, True)):
            with self.subTest(disc_insert=disc_insert):
                args = Args(profile="newworld-native-product-v0228", system=str(system),
                            optical=str(optical))
                args.disc_insert = disc_insert
                err = StringIO()
                with known, mock.patch.object(sheep_cli, "preflight_boot",
                                              return_value=None) as check, \
                        redirect_stderr(err), redirect_stdout(StringIO()):
                    sheep_cli.cmd_preflight(args)
                self.assertEqual(sheep_cli.STALE_DRIVER_MARKER in err.getvalue(), refused)
                self.assertEqual(check.call_count, 0 if refused else 1, err.getvalue())
        # Bounded: never without a disc, never on boot.
        args = Args(profile="newworld-native-product-v0228", system=str(system))
        args.disc_insert = True
        with redirect_stderr(StringIO()) as err, redirect_stdout(StringIO()):
            self.assertEqual(sheep_cli.cmd_preflight(args), 2)
        self.assertIn("--disc-insert requires", err.getvalue())
        for tail in (["--disc-insert"], ["--", "--disc-insert"]):
            with self.subTest(tail=tail), mock.patch.object(sheep_cli, "cmd_boot") as boot, \
                    redirect_stderr(StringIO()), self.assertRaises(SystemExit):
                sheep_cli.main(["boot", "--profile", "newworld-native-product-v0228",
                                "--system", str(system), *tail])
            boot.assert_not_called()

    def test_stale_exchange_disk_refuses_boot_before_launch(self):
        # N7: drive cmd_boot itself, not only the shared validator.
        payload, old_hash = noncanonical_stale_disk()
        system = self.root / "system.dsk"
        system.write_bytes(apm.wrap_hfs_with_driver(
            bare_hfs(name="Macintosh HD"), ata_driver.driver_image(), writable=True))
        exchange = self.root / "exchange.dsk"
        exchange.write_bytes(payload)
        err, out = StringIO(), StringIO()
        with mock.patch.object(sheep_cli.media_mod, "REFRESHABLE_DRIVER_SHA256",
                               frozenset({old_hash})), \
                mock.patch.object(sheep_cli, "build_boot_command") as build, \
                redirect_stderr(err), redirect_stdout(out):
            rc = sheep_cli.main(["boot", "--profile", "newworld-native-product-v0228",
                                 "--skip-build-check", "--system", str(system),
                                 "--exchange", str(exchange)])
        self.assertEqual(rc, 2, err.getvalue())
        build.assert_not_called()
        self.assertIn('"role": "exchange"', err.getvalue())
        self.assertNotIn("running:", out.getvalue())

    def warnings(self, text):
        return [json.loads(line[len(sheep_cli.DRIVER_WARNING_MARKER):])
                for line in text.splitlines()
                if line.startswith(sheep_cli.DRIVER_WARNING_MARKER)]

    def test_unknown_generated_driver_attaches_with_one_tagged_warning(self):
        # #70 stage 2: SheepStation provenance but an unrecognised identity is loud, not
        # refused; the check must not widen the refusal to it.
        payload, old_hash = noncanonical_stale_disk()
        exchange = self.root / "unknown-driver-exchange.dsk"
        exchange.write_bytes(payload)
        err = StringIO()
        with redirect_stderr(err):
            resolved, info = sheep_cli.exchange_path(str(exchange))
            sheep_cli.exchange_path(str(exchange))  # validators run twice per launch
        self.assertEqual(resolved, exchange.resolve())
        self.assertTrue(info.exchange_ready)
        self.assertEqual(self.warnings(err.getvalue()), [{
            "code": "unknown-generated-ata-driver", "role": "exchange",
            "path": str(exchange.resolve()), "sha256": old_hash}])
        self.assertNotIn(sheep_cli.STALE_DRIVER_MARKER, err.getvalue())

    def test_apple_or_third_party_driver_attaches_silently(self):
        exchange = self.root / "foreign-exchange.dsk"
        exchange.write_bytes(foreign_driver_disk(name="NewSheep Exchange"))
        current = self.root / "current-exchange.dsk"
        current.write_bytes(apm.wrap_hfs_with_driver(
            bare_hfs(name="NewSheep Exchange"), ata_driver.driver_image(), writable=True))
        err = StringIO()
        with redirect_stderr(err):
            for disk in (exchange, current):
                sheep_cli.exchange_path(str(disk))
        self.assertEqual(err.getvalue(), "")

    def test_manual_ata_image_refuses_stale_and_warns_on_unknown(self):
        # The e2e graft path (--env NS_M18_ATA_IMAGE) bypasses system_path(). Since #70
        # stage 3 migrated the stale bench asset, sheep owns the stale refusal at this seam;
        # NS_E2E_ALLOW_STALE_ATA_DRIVER=1 downgrades it to the tagged warning.
        from sheeplib import profiles as sheep_profiles
        payload, old_hash = noncanonical_stale_disk(name="Macintosh HD")
        disk = self.root / "graft.dsk"
        disk.write_bytes(payload)
        foreign = self.root / "foreign.dsk"
        foreign.write_bytes(foreign_driver_disk())
        native = sheep_profiles.resolve_profile("newworld-native-product-v0228")
        classic = sheep_profiles.resolve_profile("newclassic-product-v0228")
        known = mock.patch.object(sheep_cli.media_mod, "REFRESHABLE_DRIVER_SHA256",
                                  frozenset({old_hash}))
        allow = {sheep_cli.ALLOW_STALE_ENV: "1"}
        cases = (
            ("stale-refused", disk, native, True, {}, "REFUSE"),
            ("stale-allowed", disk, native, True, allow, "stale-ata-driver"),
            ("unknown", disk, native, False, {}, "unknown-generated-ata-driver"),
            ("hle-skips", disk, classic, True, {}, None),
            ("foreign", foreign, native, True, {}, None),
        )
        for label, path, prof, patched, env, code in cases:
            with self.subTest(label):
                sheep_cli._WARNED.clear()
                err = StringIO()
                environ = {k: v for k, v in os.environ.items()
                           if k != sheep_cli.ALLOW_STALE_ENV}
                environ.update(env)
                with redirect_stderr(err), (known if patched else mock.patch.dict({})), \
                        mock.patch.dict(os.environ, environ, clear=True):
                    if code == "REFUSE":
                        with self.assertRaises(sheep_cli.StaleDriverRefusal) as caught:
                            sheep_cli.validate_manual_ata_override(
                                [f"NS_M18_ATA_IMAGE={path}"], prof)
                        self.assertEqual(caught.exception.role, "manual-ata")
                        self.assertIn("NS_M18_ATA_IMAGE", str(caught.exception))
                        self.assertIn(sheep_cli.ALLOW_STALE_ENV, str(caught.exception))
                        self.assertIn('"code": "stale-ata-driver"', caught.exception.marker())
                        continue
                    info = sheep_cli.validate_manual_ata_override(
                        [f"NS_M18_ATA_IMAGE={path}"], prof)
                self.assertTrue(info.ata_ready)
                found = self.warnings(err.getvalue())
                self.assertEqual([w["code"] for w in found], [code] if code else [])
                if code == "stale-ata-driver":
                    self.assertEqual(found[0]["role"], "manual-ata")
                    self.assertIn("refresh-driver", found[0]["recovery"])
                    self.assertIn(sheep_cli.ALLOW_STALE_ENV, err.getvalue())
        self.assertEqual(disk.read_bytes(), payload)

    def _stale_manual_env(self):
        payload, old_hash = noncanonical_stale_disk(name="Macintosh HD")
        disk = self.root / "combined.dsk"
        disk.write_bytes(payload)
        environ = {k: v for k, v in os.environ.items() if k != sheep_cli.ALLOW_STALE_ENV}
        return disk, payload, old_hash, environ

    def test_manual_ata_snapshot_restore_warns_instead_of_refusing(self):
        # #70 review B1: on restore, the driver
        # already sits in the restored RAM, so a requested restore of an existing snapshot
        # attaches with the tagged warning; everything else is still refused.
        from sheeplib import profiles as sheep_profiles
        disk, payload, old_hash, environ = self._stale_manual_env()
        snapshot = self.root / "snapshots" / "s1"
        snapshot.mkdir(parents=True)
        native = sheep_profiles.resolve_profile("newworld-native-product-v0228")
        known = mock.patch.object(sheep_cli.media_mod, "REFRESHABLE_DRIVER_SHA256",
                                  frozenset({old_hash}))
        image = [f"NS_M18_ATA_IMAGE={disk}"]
        sheep_cli._WARNED.clear()
        err = StringIO()
        with known, redirect_stderr(err), mock.patch.dict(os.environ, environ, clear=True):
            for label, env, passthrough in (
                    ("--env", image + [f"NS_RESTORE_SNAPSHOT={snapshot}"], None),
                    ("--setenv", image, ["--setenv", f"NS_RESTORE_SNAPSHOT={snapshot}"])):
                with self.subTest(label):
                    info = sheep_cli.validate_manual_ata_override(env, native, passthrough)
                    self.assertTrue(info.ata_ready)
            for label, env, passthrough in (
                    ("cold boot", image, None),
                    ("empty value", image + ["NS_RESTORE_SNAPSHOT="], None),
                    ("missing snapshot", image,
                     ["--setenv", f"NS_RESTORE_SNAPSHOT={self.root / 'gone'}"])):
                with self.subTest(label), self.assertRaises(sheep_cli.StaleDriverRefusal):
                    sheep_cli.validate_manual_ata_override(env, native, passthrough)
        found = self.warnings(err.getvalue())
        self.assertEqual({(w["code"], w["role"]) for w in found},
                         {("stale-ata-driver", "manual-ata")})
        self.assertIn("requested snapshot restore", err.getvalue())
        self.assertEqual(disk.read_bytes(), payload)

    def test_app_restore_argv_shape_through_main(self):
        # The app's exact legacy-combined shape (main.rs build_newworld_persistent_boot_command):
        # the disk via --env, the restore via a forwarded `-- --setenv` pair.
        disk, payload, old_hash, environ = self._stale_manual_env()
        snapshot = self.root / "snapshots" / "snap-1"
        snapshot.mkdir(parents=True)

        class Launched(Exception):
            pass

        def argv(restore):
            tail = ["--", "--setenv", f"HOME={self.root}"]
            if restore:
                tail += ["--setenv", f"NS_RESTORE_SNAPSHOT={snapshot}"]
            return ["boot", "--profile", "newworld-native-product-v0228",
                    "--env", f"NS_M18_ATA_IMAGE={disk}", "--env", "NS_M18_DEV_ATA=1",
                    "--timeout", "0", *tail, "--prefs", str(self.root / "prefs")]

        for restore in (True, False):
            with self.subTest(restore=restore):
                sheep_cli._WARNED.clear()
                err = StringIO()
                rc = None
                with mock.patch.object(sheep_cli.media_mod, "REFRESHABLE_DRIVER_SHA256",
                                       frozenset({old_hash})), \
                        mock.patch.dict(os.environ, environ, clear=True), \
                        mock.patch.object(sheep_cli, "preflight_boot",
                                          side_effect=Launched) as launch, \
                        redirect_stderr(err), redirect_stdout(StringIO()):
                    try:
                        rc = sheep_cli.main(argv(restore))
                    except Launched:
                        pass
                text = err.getvalue()
                if restore:
                    launch.assert_called_once()  # got past the driver judgement
                    self.assertNotIn(sheep_cli.STALE_DRIVER_MARKER, text)
                    self.assertEqual([w["code"] for w in self.warnings(text)],
                                     ["stale-ata-driver"])
                else:
                    self.assertEqual(rc, 2)
                    launch.assert_not_called()
                    self.assertIn(sheep_cli.STALE_DRIVER_MARKER, text)
        self.assertEqual(disk.read_bytes(), payload)

    def test_cmd_boot_stale_manual_ata_exits_2_with_tagged_marker(self):
        # #70 review polish 3: the refusal goes through report_storage_refusal, ending with
        # the machine-readable line programs parse.
        disk, payload, old_hash, environ = self._stale_manual_env()
        err = StringIO()
        with mock.patch.object(sheep_cli.media_mod, "REFRESHABLE_DRIVER_SHA256",
                               frozenset({old_hash})), \
                mock.patch.dict(os.environ, environ, clear=True), \
                mock.patch.object(sheep_cli, "preflight_boot") as check, \
                redirect_stderr(err), redirect_stdout(StringIO()):
            rc = sheep_cli.cmd_boot(Args(profile="newworld-native-product-v0228",
                                         env=[f"NS_M18_ATA_IMAGE={disk}"]))
        self.assertEqual(rc, 2)
        check.assert_not_called()
        lines = err.getvalue().strip().splitlines()
        self.assertTrue(lines[0].startswith("sheep: unusable launch storage:"), lines)
        self.assertNotIn("unsafe ATA override", err.getvalue())
        self.assertTrue(lines[-1].startswith(sheep_cli.STALE_DRIVER_MARKER), lines)
        facts = json.loads(lines[-1][len(sheep_cli.STALE_DRIVER_MARKER):])
        self.assertEqual((facts["code"], facts["role"]), ("stale-ata-driver", "manual-ata"))
        self.assertEqual(disk.read_bytes(), payload)

    def _no_allow_env(self):
        return {k: v for k, v in os.environ.items()
                if k not in (sheep_cli.ALLOW_STALE_ENV, "NS_RESTORE_SNAPSHOT")}

    def _run_launch(self, command, args, resolved=None, extra_env=None):
        """Run cmd_preflight/cmd_boot up to the launch with the asset/binary checks stubbed."""
        class Launched(Exception):
            pass

        environ = self._no_allow_env()
        environ.update(extra_env or {})
        pf = SimpleNamespace(resolved=resolved or {})
        err = StringIO()
        rc = None
        sheep_cli._WARNED.clear()
        with mock.patch.dict(os.environ, environ, clear=True), \
                mock.patch.object(sheep_cli, "preflight_boot", return_value=pf), \
                mock.patch.object(sheep_cli, "build_boot_command",
                                  side_effect=Launched) as build, \
                redirect_stderr(err), redirect_stdout(StringIO()):
            try:
                rc = command(args)
            except Launched:
                rc = "launched"
        return rc, err.getvalue(), build

    def refusal(self, text):
        lines = [line for line in text.splitlines()
                 if line.startswith(sheep_cli.STALE_DRIVER_MARKER)]
        return json.loads(lines[-1][len(sheep_cli.STALE_DRIVER_MARKER):]) if lines else None

    def test_locked_profile_ready_media_with_stale_driver_is_refused(self):
        # #70 parent review B1: --media copies a locked partition-6 ATA image verbatim, so its
        # stale driver reaches the guest; preflight and boot refuse it (role "media"). A
        # writable image is re-wrapped with the current driver and passes.
        locked_payload, old_hash = noncanonical_stale_disk(name="Mac OS 9", writable=False)
        locked = self.root / "locked.dsk"
        locked.write_bytes(locked_payload)
        writable_payload, writable_hash = noncanonical_stale_disk(name="Mac OS 9", writable=True)
        writable = self.root / "writable.dsk"
        writable.write_bytes(writable_payload)
        known = mock.patch.object(sheep_cli.media_mod, "REFRESHABLE_DRIVER_SHA256",
                                  frozenset({old_hash, writable_hash}))
        profile = "newworld-native-product-v0228"
        with known:
            for command, done in ((sheep_cli.cmd_preflight, 0), (sheep_cli.cmd_boot, "launched")):
                with self.subTest(command=command.__name__):
                    rc, text, _ = self._run_launch(command, Args(profile=profile, media=str(locked)))
                    self.assertEqual(rc, 2, text)
                    facts = self.refusal(text)
                    self.assertEqual((facts["code"], facts["role"]), ("stale-ata-driver", "media"))
                    self.assertIn("--media", text)
                    rc, text, _ = self._run_launch(command, Args(profile=profile, media=str(writable)))
                    self.assertEqual(rc, done, text)
                    self.assertIsNone(self.refusal(text))
        self.assertEqual(locked.read_bytes(), locked_payload)

    def test_profile_ata_image_asset_with_stale_driver_is_refused(self):
        # B1: the profile ATA_IMAGE branch clones the asset per run; judge the source.
        payload, old_hash = noncanonical_stale_disk(name="Macintosh HD", writable=False)
        asset = self.root / "asset.dsk"
        asset.write_bytes(payload)
        resolved = {"disk-ata-921-photoshop": asset}
        known = mock.patch.object(sheep_cli.media_mod, "REFRESHABLE_DRIVER_SHA256",
                                  frozenset({old_hash}))
        with known:
            for command in (sheep_cli.cmd_preflight, sheep_cli.cmd_boot):
                with self.subTest(command=command.__name__):
                    rc, text, build = self._run_launch(
                        command, Args(profile="heavy-finder-v0227-vmon"), resolved)
                    self.assertEqual(rc, 2, text)
                    build.assert_not_called()
                    self.assertEqual(self.refusal(text)["role"], "asset")
            # A caller-supplied NS_M18_ATA_IMAGE wins over the asset, so the asset is not judged.
            current = self.root / "current.dsk"
            current.write_bytes(apm.wrap_hfs_with_driver(
                bare_hfs(name="Macintosh HD"), ata_driver.driver_image(), writable=True))
            rc, text, _ = self._run_launch(
                sheep_cli.cmd_boot,
                Args(profile="heavy-finder-v0227-vmon", env=[f"NS_M18_ATA_IMAGE={current}"]),
                resolved)
            self.assertEqual(rc, "launched", text)
        self.assertEqual(asset.read_bytes(), payload)

    def test_stale_target_is_refused_and_blank_target_passes(self):
        payload, old_hash = noncanonical_stale_disk(name="Target", writable=True)
        target = self.root / "target.dsk"
        target.write_bytes(payload)
        blank = self.root / "blank.dsk"
        blank.write_bytes(b"\0" * 1024 * 1024)
        media = self.root / "boot.hfs"
        media.write_bytes(bare_hfs(name="Installer"))
        with mock.patch.object(sheep_cli.media_mod, "REFRESHABLE_DRIVER_SHA256",
                               frozenset({old_hash})):
            rc, text, _ = self._run_launch(
                sheep_cli.cmd_boot, Args(profile="newworld-native-product-v0228",
                                         media=str(media), target=str(target)))
            self.assertEqual(rc, 2, text)
            self.assertEqual(self.refusal(text)["role"], "target")
            rc, text, _ = self._run_launch(
                sheep_cli.cmd_boot, Args(profile="newworld-native-product-v0228",
                                         media=str(media), target=str(blank)))
            self.assertEqual(rc, "launched", text)
        self.assertEqual(target.read_bytes(), payload)

    def test_restore_and_escape_hatch_downgrade_every_role(self):
        # One rule (review polish 1 and 5): a requested restore of an existing snapshot, or
        # the exported escape hatch, turns the stale refusal into the tagged warning for
        # --system and --exchange as well as manual-ata.
        system_payload, system_hash = noncanonical_stale_disk(name="Macintosh HD", writable=True)
        system = self.root / "system.dsk"
        system.write_bytes(system_payload)
        exchange_payload, exchange_hash = noncanonical_stale_disk(writable=True)
        exchange = self.root / "exchange.dsk"
        exchange.write_bytes(exchange_payload)
        snapshot = self.root / "snapshots" / "s1"
        snapshot.mkdir(parents=True)
        args = dict(profile="newworld-native-product-v0228", system=str(system),
                    exchange=str(exchange))
        known = mock.patch.object(sheep_cli.media_mod, "REFRESHABLE_DRIVER_SHA256",
                                  frozenset({system_hash, exchange_hash}))
        with known:
            rc, text, _ = self._run_launch(sheep_cli.cmd_preflight, Args(**args))
            self.assertEqual(rc, 2, text)
            for label, extra_env, argv_extra in (
                    ("preflight env restore", {"NS_RESTORE_SNAPSHOT": str(snapshot)}, {}),
                    ("boot --setenv restore", {},
                     {"passthrough": ["--setenv", f"NS_RESTORE_SNAPSHOT={snapshot}"]}),
                    ("escape hatch", {sheep_cli.ALLOW_STALE_ENV: "1"}, {})):
                with self.subTest(label):
                    command = (sheep_cli.cmd_boot if "boot" in label else sheep_cli.cmd_preflight)
                    rc, text, _ = self._run_launch(command, Args(**args, **argv_extra),
                                                   extra_env=extra_env)
                    self.assertIn(rc, (0, "launched"), text)
                    self.assertIsNone(self.refusal(text))
                    roles = sorted(w["role"] for w in self.warnings(text)
                                   if w["code"] == "stale-ata-driver")
                    self.assertEqual(roles, ["exchange", "system"], text)
            # A snapshot path that does not exist is a cold boot.
            rc, text, _ = self._run_launch(
                sheep_cli.cmd_preflight, Args(**args),
                extra_env={"NS_RESTORE_SNAPSHOT": str(self.root / "gone")})
            self.assertEqual(rc, 2, text)

    def test_stale_exchange_disk_fails_preflight_before_launch(self):
        payload, old_hash = noncanonical_stale_disk()
        system = self.root / "system.dsk"
        system.write_bytes(apm.wrap_hfs_with_driver(
            bare_hfs(name="Macintosh HD"), ata_driver.driver_image(), writable=True))
        exchange = self.root / "exchange.dsk"
        exchange.write_bytes(payload)
        err = StringIO()
        with mock.patch.object(sheep_cli.media_mod, "REFRESHABLE_DRIVER_SHA256",
                               frozenset({old_hash})), \
                mock.patch.object(sheep_cli, "preflight_boot") as check, \
                redirect_stderr(err), redirect_stdout(StringIO()):
            rc = sheep_cli.cmd_preflight(Args(
                profile="newworld-native-product-v0228", system=str(system),
                exchange=str(exchange)))
        self.assertEqual(rc, 2)
        check.assert_not_called()
        self.assertIn("sheep media refresh-driver", err.getvalue())

    def test_media_inspect_reports_driver_state(self):
        payload, old_hash = noncanonical_stale_disk()
        stale = self.root / "stale.dsk"
        stale.write_bytes(payload)
        current = self.root / "current.dsk"
        current.write_bytes(apm.wrap_hfs_with_driver(
            bare_hfs(name="Current"), ata_driver.driver_image(), writable=True))
        bare = self.root / "bare.hfs"
        bare.write_bytes(bare_hfs())
        def inspect(path, as_json):
            out = StringIO()
            with redirect_stdout(out):
                self.assertEqual(
                    sheep_cli.cmd_media_inspect(argparse.Namespace(image=str(path), json=as_json)), 0)
            return out.getvalue()

        with mock.patch.object(sheep_cli.media_mod, "REFRESHABLE_DRIVER_SHA256",
                               frozenset({old_hash})):
            facts = json.loads(inspect(stale, True))
            text = inspect(stale, False)
            self.assertEqual(json.loads(inspect(current, True))["driver_state"], "current")
        self.assertEqual(facts["driver_state"], "stale")
        self.assertIn("STALE", text)
        self.assertIn(sheep_cli.stale_driver_recovery_command(stale.resolve()), text)
        unknown = json.loads(inspect(stale, True))
        self.assertEqual((unknown["driver_state"], unknown["driver_sha256"]),
                         ("unknown-generated", old_hash))
        self.assertIn(old_hash, inspect(stale, False))
        foreign = self.root / "foreign.dsk"
        foreign.write_bytes(foreign_driver_disk())
        facts = json.loads(inspect(foreign, True))
        self.assertEqual((facts["driver_state"], facts["driver_sha256"]), ("unmanaged", None))
        self.assertIsNone(json.loads(inspect(bare, True))["driver_state"])
        self.assertEqual(stale.read_bytes(), payload)

    def test_hfsplus_ata_exchange_disk_attaches_to_exchange_but_is_rejected_by_boot_paths(self):
        hfsplus_body = bytearray(16 * apm.BS)
        hfsplus_body[2 * apm.BS:2 * apm.BS + 2] = b"H+"
        prefix = apm.synthetic_apm_prefix(
            16, ata_driver.driver_image(), writable=True, name="NewSheep Exchange",
            exact_ddm_count=True)
        exchange = self.root / "exchange-hfsplus.dsk"
        exchange.write_bytes(prefix + bytes(hfsplus_body) + (b"\0" * (16 * apm.BS)))

        resolved, info = sheep_cli.exchange_path(str(exchange))
        self.assertEqual(resolved, exchange.resolve())
        self.assertEqual(info.kind, "apm-hfsplus-ata")
        self.assertTrue(info.exchange_ready)
        with self.assertRaisesRegex(ValueError, "not an ATA hard disk"):
            sheep_cli.system_path(str(exchange))
        with self.assertRaisesRegex(sheep_cli.media_mod.MediaError, "not bootable media"):
            sheep_cli.inspect_bootable_media(str(exchange))

    def test_exchange_conflicts_fail_before_launch(self):
        system = self.root / "system.dsk"
        exchange = self.root / "exchange.dsk"
        optical = self.root / "install.iso"
        system.write_bytes(apm.wrap_hfs_with_driver(
            bare_hfs(name="Macintosh HD"), ata_driver.driver_image(), writable=True))
        exchange.write_bytes(apm.wrap_hfs_with_driver(
            bare_hfs(name="NewSheep Exchange"), ata_driver.driver_image(), writable=True))
        optical.write_bytes(atapi_image(bare_hfs(name="Install CD")))
        commands = (
            (["--exchange", str(exchange)], "requires --system"),
            (["--system", str(system), "--optical", str(optical),
              "--exchange", str(exchange)], "mutually exclusive"),
            (["--system", str(system), "--target", str(exchange),
              "--exchange", str(exchange)], "mutually exclusive"),
        )
        for extra, expected in commands:
            with self.subTest(extra=extra):
                proc = subprocess.run(
                    [str(TOOLS / "core/sheep"), "boot", "--profile", "newworld-native-product",
                     "--skip-build-check", *extra], capture_output=True, text=True, timeout=120)
                self.assertEqual(proc.returncode, 2)
                self.assertIn(expected, proc.stderr)
                self.assertNotIn("running:", proc.stdout)

    def test_native_device_zero_contract_rejects_competing_inputs(self):
        ata = self.root / "system.dsk"
        ata.write_bytes(apm.wrap_hfs_with_driver(
            bare_hfs(name="Macintosh HD"), ata_driver.driver_image(), writable=True))
        cd = self.root / "install.iso"
        cd.write_bytes(atapi_image(bare_hfs(name="Install CD")))
        commands = (
            ["--system", str(ata), "--env", f"NS_M18_ATAPI_IMAGE={cd}"],
            ["--optical", str(cd), "--env", f"NS_M18_ATA_IMAGE={ata}"],
        )
        for extra in commands:
            with self.subTest(extra=extra):
                proc = subprocess.run(
                    [str(TOOLS / "core/sheep"), "boot", "--profile", "newworld-native-product",
                     "--skip-build-check", *extra], capture_output=True, text=True, timeout=120)
                self.assertEqual(proc.returncode, 2)
                self.assertIn("mutually exclusive", proc.stderr)
                self.assertNotIn("running:", proc.stdout)

    def test_installed_system_and_optical_use_distinct_shared_ata_devices(self):
        system = self.root / "system.dsk"
        system.write_bytes(apm.wrap_hfs_with_driver(
            bare_hfs(name="Macintosh HD"), ata_driver.driver_image(), writable=True))
        cd = self.root / "install.iso"
        cd.write_bytes(atapi_image(bare_hfs(name="Install CD")))
        cmd, _, tmpdir = self.build(
            ResolvedProfile(name="newworld-native-product"), {},
            Args(profile="newworld-native-product", system=str(system), optical=str(cd)))
        self.assertIn(f"NS_M18_ATA_IMAGE={system.resolve()}", cmd)
        self.assertIn("NS_M18_ATAPI_DEVICE=1", cmd)
        self.assertIn(f"NS_M18_ATAPI_IMAGE={cd.resolve()}", cmd)
        self.assertIsNone(tmpdir)

    def test_optical_validation_rejects_non_cd_and_non_512_length(self):
        disk = self.root / "disk.hfs"
        disk.write_bytes(bare_hfs(name="System Disk"))
        with self.assertRaisesRegex(ValueError, "not CD/APM"):
            sheep_cli.optical_path(str(disk))
        cd_pad = self.root / "tail512.iso"
        cd_pad.write_bytes(atapi_image(bare_hfs(name="Install CD")) + b"\x00" * 1024)
        self.assertEqual(sheep_cli.optical_path(str(cd_pad))[0], cd_pad.resolve())
        cd = self.root / "odd.iso"
        cd.write_bytes(atapi_image(bare_hfs(name="Install CD")) + b"x")
        with self.assertRaisesRegex(ValueError, "512"):
            sheep_cli.optical_path(str(cd))

    def test_preflight_rejects_optical_target_identity_before_launch(self):
        cd = self.root / "same.iso"
        cd.write_bytes(atapi_image(bare_hfs(name="Install CD")))
        proc = subprocess.run(
            [str(TOOLS / "core/sheep"), "preflight", "--profile", "newworld-native-product",
             "--optical", str(cd), "--target", str(cd), "--skip-build-check"],
            capture_output=True, text=True, timeout=120)
        self.assertEqual(proc.returncode, 2)
        self.assertIn("must differ", proc.stderr)
        self.assertNotIn("running:", proc.stdout)

    def test_target_validation_rejects_empty_and_unaligned_files(self):
        empty = self.make("empty.dsk", size=0)
        odd = self.make("odd.dsk", size=513)
        for target in (empty, odd):
            with self.subTest(target=target.name):
                with self.assertRaisesRegex(ValueError, "multiple of 512"):
                    sheep_cli.target_path(str(target))

    # ── general argv shape ─────────────────────────────────────────────────────────

    def test_profile_and_overrides_are_forwarded(self):
        args = Args(profile="heavy-finder", timeout=42, env=["FOO=1"], passthrough=["-q"])
        cmd, _, _ = self.build(ResolvedProfile(name="heavy-finder"), {}, args)
        self.assertEqual(cmd[1:3], ["--profile", "heavy-finder"])
        self.assertIn("--timeout", cmd)
        self.assertIn("42", cmd)
        self.assertIn("FOO=1", cmd)
        self.assertEqual(cmd[-1], "-q", "passthrough goes last so it can override")

    def test_caller_env_uses_setenv_not_env_because_paths_contain_spaces(self):
        """#446/#457: NS_M18_ATA_IMAGE for a SheepStation VM lives under
        '~/Library/Application Support/...' -- --env word-splits on that space and
        ss-slot-boot.sh rejects the shredded remainder as 'not K=V'."""
        path = "/Users/Test/Library/Application Support/SheepStation/VMs/My Mac.sheepvm/combined.dsk"
        args = Args(env=[f"NS_M18_ATA_IMAGE={path}"])
        cmd, _, _ = self.build(ResolvedProfile(name="p"), {}, args)
        idx = cmd.index(f"NS_M18_ATA_IMAGE={path}")
        self.assertEqual(cmd[idx - 1], "--setenv",
                         "a spacey --env value is shredded into bogus tokens by "
                         "ss-slot-boot.sh's own --env word-splitting")

    def test_gui_home_and_prefs_paths_with_spaces_stay_single_tokens(self):
        args = Args(passthrough=[
            "--setenv", "HOME=/Users/Test/Application Support/SheepStation/VM",
            "--prefs", "/Users/Test/Application Support/SheepStation/VM/prefs",
        ])
        cmd, _, _ = self.build(ResolvedProfile(name="p"), {}, args)
        self.assertIn("HOME=/Users/Test/Application Support/SheepStation/VM", cmd)
        self.assertIn("/Users/Test/Application Support/SheepStation/VM/prefs", cmd)

    def test_installed_launcher_uses_explicit_emulator_binary(self):
        """A bundled tools runtime has no sibling src/ tree; SheepStation supplies the
        installed/checkout emulator through the slot protocol's canonical override."""
        binary = self.root / "Installed SheepShaver"
        env = {**os.environ, "NS_SLOT_BINARY": str(binary)}
        proc = subprocess.run(
            [sys.executable, "-c",
             "import runpy,sys; sys.path.insert(0, sys.argv[1]); "
             "print(runpy.run_path(sys.argv[2])['BINARY'])",
             str(TOOLS), str(TOOLS / "core/sheep")],
            capture_output=True, text=True, env=env, timeout=120)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertEqual(proc.stdout.strip(), str(binary))

    def test_preflight_rejects_bad_media_without_launching(self):
        """GUI preflight must fail synchronously before the slot wrapper is involved."""
        missing = self.root / "not-there.iso"
        proc = subprocess.run(
            [str(TOOLS / "core/sheep"), "preflight", "--media", str(missing)],
            capture_output=True, text=True, timeout=120)
        self.assertEqual(proc.returncode, 2)
        self.assertIn("unusable --media", proc.stderr)
        self.assertNotIn("running:", proc.stdout)

    def test_preflight_rejects_non_bootable_data_volume_as_media(self):
        """--media is a boot-path entry point: a never-booted software disc (no 'LK' boot
        block, media.inspect() now classifies it as apm-hfs-data instead of raising) must
        still be refused here, not silently passed through to the boot. #1000 Important-1."""
        disc = self.root / "software.img"
        disc.write_bytes(data_volume_image(name="Software"))
        proc = subprocess.run(
            [str(TOOLS / "core/sheep"), "preflight", "--media", str(disc)],
            capture_output=True, text=True, timeout=120)
        self.assertEqual(proc.returncode, 2)
        self.assertIn("unusable --media", proc.stderr)
        self.assertIn("apm-hfs-data is not bootable media", proc.stderr)
        self.assertIn("--optical", proc.stderr)
        self.assertNotIn("running:", proc.stdout)

    def test_preflight_rejects_bare_non_bootable_data_volume_as_media(self):
        """Bare-volume counterpart of the apm-hfs-data refusal above: a raw HFS
        volume fresh out of hformat (no APM wrapper, no 'LK' boot block) must
        also be refused at the --media boot-path entry point, not just its
        already-wrapped APM sibling."""
        disc = self.root / "software.img"
        disc.write_bytes(bare_hfs_data(name="Software"))
        proc = subprocess.run(
            [str(TOOLS / "core/sheep"), "preflight", "--media", str(disc)],
            capture_output=True, text=True, timeout=120)
        self.assertEqual(proc.returncode, 2)
        self.assertIn("unusable --media", proc.stderr)
        self.assertIn("bare-hfs-data is not bootable media", proc.stderr)
        self.assertIn("--optical", proc.stderr)
        self.assertNotIn("running:", proc.stdout)

    def test_boot_rejects_manual_cd_map_before_launching(self):
        cd = self.root / "wrong-transport.dsk"
        cd.write_bytes(atapi_image(bare_hfs(name="Installer")))
        proc = subprocess.run(
            [str(TOOLS / "core/sheep"), "boot", "--profile", "newworld-e2e",
             "--env", f"NS_M18_ATA_IMAGE={cd}"],
            capture_output=True, text=True, timeout=120)
        self.assertEqual(proc.returncode, 2)
        self.assertIn("is apm-cd, not an ATA", proc.stderr)
        self.assertIn("sheep media graft", proc.stderr)
        self.assertNotIn("running:", proc.stdout)

    def test_boot_rejects_non_bootable_data_volume_as_media(self):
        """Same boundary as preflight, on the other --media call site (cmd_boot).
        #1000 Important-1."""
        disc = self.root / "software.img"
        disc.write_bytes(data_volume_image(name="Software"))
        proc = subprocess.run(
            [str(TOOLS / "core/sheep"), "boot", "--profile", "newworld-e2e", "--media", str(disc)],
            capture_output=True, text=True, timeout=120)
        self.assertEqual(proc.returncode, 2)
        self.assertIn("unusable --media", proc.stderr)
        self.assertIn("apm-hfs-data is not bootable media", proc.stderr)
        self.assertNotIn("running:", proc.stdout)

    def test_gui_with_vnc_relays_the_flag_and_leaves_the_timeout_alone(self):
        """#1701: `--gui` zeroes an unset timeout because it declares an interactive
        session. `--gui-with-vnc` declares a WATCHED MEASUREMENT, so it must relay the
        wrapper flag and touch nothing else -- a silent timeout of 0 would turn the
        documented recipe into a different run."""
        args = Args()
        args.gui_with_vnc = True
        cmd, _, _ = self.build(ResolvedProfile(name="p"), {}, args)
        self.assertIn("--gui-with-vnc", cmd)
        self.assertNotIn("--gui", cmd)
        self.assertNotIn("--timeout", cmd, "an unset timeout must stay unset")

    def test_slot_wrapper_exposes_gui_integration_hooks(self):
        script = (TOOLS / "core/ss-slot-boot.sh").read_text()
        self.assertIn("NS_SLOT_BOOTLOG_LINK", script)
        self.assertIn("NS_SLOT_PRESERVE_VNC_PORT", script)
        self.assertIn("NS_SLOT_STREAM_BOOTLOG", script)


class CallerMediumAliasCase(unittest.TestCase):
    """`--media` must not fabricate a second medium out of one file (#974).

    WHY THIS CLASS EXISTS: #976 added the "one ISO medium only" blocker so an ambiguous
    launch cannot silently select the wrong System — and counted asset NAMES.  But
    `preflight_boot` routed `--media` through a hardcoded `iso-921` override key, so a
    profile declaring `iso-922`/`iso-904` resolved BOTH its own name and `iso-921`: two
    names, one file, both the single medium the caller supplied.  Every such launch was
    hard-blocked (`newworld-e2e-v0228`, and the 9.0.4 profile of #977 whose own asset was
    thereby unreachable through `sheep boot`).  Profiles whose asset is literally named
    `iso-921` were unaffected, which is why the supported path stayed green and this
    shipped.  The offline gate was blind because nothing exercised `preflight_boot` with a
    non-`iso-921` profile — so these tests do exactly that.

    Offline: resolution is stubbed with `preflight_profile`'s own contract (assets minus
    `exclude_assets`, plus `asset_overrides`), so no real assets.toml entry is needed.
    """

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        self.addCleanup(self.tmp.cleanup)
        for var in ("NS_M18_DISK_ISO", "NS_SLOT_CDROM", "NS_SLOT_ROM"):
            os.environ.pop(var, None)

    def make(self, name: str, size: int = 16) -> Path:
        p = self.root / name
        p.write_bytes(b"x" * size)
        return p

    def cd(self, path: Path):
        """A caller `--media` that classified as a CD (the `is_cd` branch)."""
        return sheeplib_media_info(path, kind="apm-cd")

    def resolver(self, available: dict):
        """Stand-in honouring `preflight_profile`'s resolution contract."""
        def _inner(profile, **kw):
            excluded = kw.get("exclude_assets") or set()
            overrides = kw.get("asset_overrides") or {}
            resolved = {name: available[name] for name in profile.assets
                        if name not in excluded and name not in overrides
                        and name in available}
            resolved.update({n: Path(p).expanduser().resolve() for n, p in overrides.items()})
            return preflight.Preflight(checks=[], resolved=resolved)
        return _inner

    def run_preflight(self, profile, available, media_info, args=None):
        stdout, stderr = StringIO(), StringIO()
        with mock.patch.object(sheep_cli.preflight_mod, "preflight_profile",
                               side_effect=self.resolver(available)):
            with redirect_stdout(stdout), redirect_stderr(stderr):
                pf = sheep_cli.preflight_boot(profile, media_info, args or Args())
        return pf, stdout.getvalue() + stderr.getvalue()

    # ── the regression ──────────────────────────────────────────────────────────────

    def test_non_921_profile_with_caller_media_is_not_ambiguous(self):
        """THE #974 REGRESSION: this failed against the name-counting predicate."""
        iso = self.make("mac-os-9.2.2.iso")
        profile = ResolvedProfile(
            name="newworld-e2e-v0228-like", assets=["rom-newworld-922", "iso-922"],
            env=["NS_M18_DISK_SERVE=1"])
        pf, out = self.run_preflight(profile, {"iso-922": iso}, self.cd(iso),
                                     Args(media=str(iso)))
        self.assertIsNotNone(pf, f"the launch was refused:\n{out}")
        self.assertNotIn("boot-medium", out,
                         "one file supplied once is not multiple ISO media")
        self.assertEqual([n for n in pf.resolved if n.startswith("iso-")], ["iso-922"],
                         "the caller's medium must REPLACE the profile's ISO asset, not "
                         "arrive under a fabricated second name")

    def test_caller_media_survives_into_the_launch_command(self):
        """Preflight passing is not enough: `build_boot_command` applies the same rule and
        used to raise on the alias one call later — a fixed blocker turned into a crash."""
        iso = self.make("mac-os-9.2.2.iso")
        profile = ResolvedProfile(
            name="p", assets=["iso-922"], env=["NS_M18_DISK_SERVE=1"])
        args = Args(media=str(iso))
        pf, out = self.run_preflight(profile, {"iso-922": iso}, self.cd(iso), args)
        self.assertIsNotNone(pf, out)
        cmd, env, tmpdir = sheep_cli.build_boot_command(profile, pf, Args())
        if tmpdir:
            import shutil
            shutil.rmtree(tmpdir, ignore_errors=True)
        # `preflight_profile` stores the override .resolve()d, and on macOS /var is a
        # symlink to /private/var — compare the file, not the spelling.
        served = Path(env["NS_SLOT_CDROM"])
        self.assertTrue(served.samefile(iso), f"{served} is not {iso}")
        self.assertIn(f"NS_M18_DISK_ISO={served}", cmd)

    def test_904_profile_with_caller_media_is_not_ambiguous(self):
        """#977's 9.0.4 profile: its own asset was unreachable through `sheep boot`."""
        iso = self.make("mac-os-9.0.4.iso")
        profile = ResolvedProfile(
            name="heavy-ata-aim-addbus-v0213-904-like",
            assets=["rom-newworld-904-v0213", "iso-904"], env=["NS_M18_DISK_SERVE=1"])
        pf, out = self.run_preflight(profile, {"iso-904": iso}, self.cd(iso),
                                     Args(media=str(iso)))
        self.assertIsNotNone(pf, f"the launch was refused:\n{out}")
        self.assertNotIn("boot-medium", out)

    def test_921_profile_with_caller_media_still_passes(self):
        """The supported path — unaffected by the defect, and must stay unaffected."""
        iso = self.make("mac-os-9.2.1.iso")
        profile = ResolvedProfile(
            name="newworld-e2e-like", assets=["rom-newworld-921", "iso-921"],
            env=["NS_M18_DISK_SERVE=1"])
        pf, out = self.run_preflight(profile, {"iso-921": iso}, self.cd(iso),
                                     Args(media=str(iso)))
        self.assertIsNotNone(pf, f"the launch was refused:\n{out}")
        self.assertNotIn("boot-medium", out)

    # ── #976's intent, preserved ────────────────────────────────────────────────────

    def test_two_different_files_still_block_even_with_caller_media(self):
        """Do not weaken #976: genuine ambiguity is two FILES, and it still refuses."""
        one, two = self.make("one.iso"), self.make("two.iso")
        profile = ResolvedProfile(
            name="p", assets=["iso-one", "iso-two"], env=["NS_M18_DISK_SERVE=1"])
        pf, out = self.run_preflight(profile, {"iso-one": one, "iso-two": two},
                                     self.cd(one), Args(media=str(one)))
        self.assertIsNone(pf, "two distinct media must never silently select one")
        self.assertIn("multiple distinct ISO media", out)
        self.assertIn("one.iso", out)
        self.assertIn("two.iso", out)

    def test_two_different_files_still_block_without_caller_media(self):
        one, two = self.make("one.iso"), self.make("two.iso")
        profile = ResolvedProfile(
            name="p", assets=["iso-one", "iso-two"], env=["NS_M18_DISK_SERVE=1"])
        pf, out = self.run_preflight(profile, {"iso-one": one, "iso-two": two}, None)
        self.assertIsNone(pf)
        self.assertIn("multiple distinct ISO media", out)

    def test_two_names_for_one_file_via_symlink_are_one_medium(self):
        """Identity is the FILE, not the spelling: /tmp is itself a symlink on macOS, and a
        string compare would call one medium two."""
        real = self.make("real.iso")
        link = self.root / "link.iso"
        link.symlink_to(real)
        profile = ResolvedProfile(
            name="p", assets=["iso-a", "iso-b"], env=["NS_M18_DISK_SERVE=1"])
        pf, out = self.run_preflight(profile, {"iso-a": real, "iso-b": link}, None)
        self.assertIsNotNone(pf, f"the launch was refused:\n{out}")
        self.assertNotIn("boot-medium", out)

    # ── the non-CD branch: the caller's medium replaces the profile's ISO ────────────

    def test_non_cd_caller_media_excludes_the_profiles_own_iso(self):
        """A caller-supplied hard disk is THE medium; the profile's ISO must not resolve
        alongside it and quietly become the OF medium. That exclusion was hardcoded to
        `iso-921` too."""
        disk = self.make("system.dsk")
        iso = self.make("profile.iso")
        profile = ResolvedProfile(
            name="p", assets=["iso-922"], env=["NS_M18_DISK_SERVE=1"])
        pf, out = self.run_preflight(profile, {"iso-922": iso},
                                     sheeplib_media_info(disk, kind="apm-ata"),
                                     Args(media=str(disk)))
        self.assertIsNotNone(pf, f"the launch was refused:\n{out}")
        self.assertEqual([n for n in pf.resolved if n.startswith("iso-")], [])


def sheeplib_media_info(path: Path, *, kind: str):
    from sheeplib import media as media_mod
    return media_mod.MediaInfo(path=path, kind=kind, size=path.stat().st_size,
                               hfs_start=0, hfs_blocks=1, volume="V", blessed_dir=0)


class MultiAssignmentEnvRefusal(unittest.TestCase):
    """#1938: `sheep --env` is ONE K=V per flag; a value packing another NAME= is refused.

    The incident: `sheep boot --env "NS_DETLOG=detlog.bin NS_DETLOG_BUDGET=800000 ..."`
    relayed unsplit via --setenv, so NS_DETLOG got the whole string and the rest were never
    set. Both halves are pinned: the refusal, and that ordinary spaced values still pass
    (otherwise a refuse-every-space regex would satisfy the first half and break paths).
    """

    INCIDENT = ("NS_DETLOG=detlog.bin NS_DETLOG_BUDGET=800000 "
                "NS_RTC_EPOCH=3786912000")

    def test_incident_token_is_detected(self):
        self.assertEqual(sheep_cli.smuggled_env_assignment(self.INCIDENT),
                         "NS_DETLOG_BUDGET=")

    def test_values_with_ordinary_spaces_pass(self):
        for tok in (
                "NS_M18_ATA_IMAGE=/Users/Shared/macemu/My Disk.dsk",
                "NS_SLOT_ROM=/Users/Shared/macemu/2001-12-19 - Mac OS ROM 9.0.1.rom",
                "NS_DETLOG=~/Library/Application Support/NewSheep/detlog.bin",
                "NS_WINDOW_TITLE=slot 3 a=b",           # lowercase is not an env NAME
                "NS_PROBE_PC=0x50312250;0x50312260",     # internal ';' is one value
                "NS_M18_TRAMPOLINE=1",
                "NOEQUALS"):
            with self.subTest(tok=tok):
                self.assertIsNone(sheep_cli.smuggled_env_assignment(tok))

    def test_tab_or_newline_separator_is_also_refused(self):
        self.assertIsNotNone(sheep_cli.smuggled_env_assignment("A=1\tB=2"))
        self.assertIsNotNone(sheep_cli.smuggled_env_assignment("A=1\nB_2=2"))

    def test_cmd_boot_refuses_before_resolving_the_profile(self):
        err = StringIO()
        with mock.patch.object(sheep_cli.profiles_mod, "resolve_profile") as resolve, \
                redirect_stderr(err):
            rc = sheep_cli.cmd_boot(Args(env=["NS_M18_TRAMPOLINE=1", self.INCIDENT]))
        self.assertEqual(rc, 2)
        resolve.assert_not_called()
        self.assertIn("one --env per variable", err.getvalue())

    def test_cmd_preflight_refuses_what_boot_refuses(self):
        err = StringIO()
        with mock.patch.object(sheep_cli.profiles_mod, "resolve_profile") as resolve, \
                redirect_stderr(err):
            rc = sheep_cli.cmd_preflight(Args(env=[self.INCIDENT]))
        self.assertEqual(rc, 2)
        resolve.assert_not_called()

    def test_real_cli_exits_2_on_the_incident_argv(self):
        """Through the real parser, so the check cannot be bypassed by argv wiring."""
        proc = subprocess.run(
            [sys.executable, str(TOOLS / "core/sheep"), "boot", "--profile", "heavy-baseline",
             "--env", self.INCIDENT],
            capture_output=True, text=True, timeout=60)
        self.assertEqual(proc.returncode, 2, proc.stderr)
        self.assertIn("packs a second assignment", proc.stderr)


class OrdinaryRomSelectionCase(unittest.TestCase):
    def setUp(self):
        self.env = mock.patch.dict(os.environ, {}, clear=True)
        self.env.start()
        self.addCleanup(self.env.stop)
        self.args = Args(profile=None)
        self.args.rom = None
        self.prof = sheep_cli.profiles_mod.resolve_profile("heavy-finder")
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.source = Path(temporary.name) / "selected system $(not-shell).dsk"
        self.source.write_bytes(bytes(4096))
        self.info = mock.Mock(path=self.source, partition_index=6, kind="apm-ata",
                              ata_ready=True, is_cd=False)
        self.binding = {"asset": "rom-newworld-922", "family": "v02.28", "path": "/cache/exact.rom",
                        "sha256": "a" * 64, "source_path": str(self.source), "source_size": 4096,
                        "filesystem": "hfs+", "catalog_path": "Systemordner:ROM", "partition_index": 6,
                        "partition_offset_bytes": 512, "partition_size_bytes": 3584}
        self.resolve = mock.patch.object(sheep_cli.rom_media_mod, "resolve", return_value=self.binding)
        self.reader = self.resolve.start()
        self.addCleanup(self.resolve.stop)
        self.manual = mock.patch.object(sheep_cli.rom_media_mod, "resolve_file", return_value={
            **self.binding, "filesystem": "rom-file", "partition_index": None,
            "partition_offset_bytes": None, "partition_size_bytes": None})
        self.file_reader = self.manual.start()
        self.addCleanup(self.manual.stop)

    def select(self, *, media=None, optical=None, system=None):
        return sheep_cli.select_boot_profile(self.args, self.prof, media, optical, system)

    def test_actual_ordinary_entry_preserves_inherited_observers_without_env_options(self):
        observers = {"NS_UI_DUMP_DIR": str(self.source.parent / "owned UI"),
                     "NS_UI_FOREGROUND_SNAPSHOT": "1", "NS_UI_AUTH": "1",
                     "NS_INPUT_LOCKOUT": "1"}
        pf = preflight.Preflight(checks=[], resolved={})
        with mock.patch.dict(os.environ, observers), \
             mock.patch.object(sheep_cli, "system_path", return_value=(self.source, self.info)), \
             mock.patch.object(sheep_cli, "preflight_boot", return_value=pf), \
             mock.patch.object(sheep_cli, "run_child", return_value=0) as launch, \
             redirect_stdout(StringIO()), redirect_stderr(StringIO()):
            # Real parser -> cmd_boot -> select_boot_profile -> build_boot_command.
            # Only the media reader/preflight and external launch are HOST fixtures.
            self.assertEqual(sheep_cli.main(["boot", "--system", str(self.source)]), 0)
            argv, extra = launch.call_args.args
            self.assertEqual(argv[argv.index("--profile") + 1], "newworld-native-product-v0228")
            self.assertFalse(any(token.startswith(key + "=") for key in observers for token in argv))
            self.assertEqual({key: os.environ[key] for key in observers}, observers)
            self.assertEqual({key: extra[key] for key in observers if key in extra}, {})
            self.reader.assert_called()

    def test_actual_ordinary_entry_still_refuses_explicit_observer_env_before_preflight(self):
        for key in ("NS_UI_DUMP_DIR", "NS_UI_FOREGROUND_SNAPSHOT", "NS_UI_AUTH", "NS_INPUT_LOCKOUT"):
            with self.subTest(key=key), \
                 mock.patch.object(sheep_cli, "system_path", return_value=(self.source, self.info)), \
                 mock.patch.object(sheep_cli, "preflight_boot") as preflight_call, \
                 mock.patch.object(sheep_cli, "run_child") as launch, \
                 redirect_stdout(StringIO()), redirect_stderr(StringIO()) as error:
                self.assertEqual(sheep_cli.main(["boot", "--system", str(self.source),
                                                "--env", key + "=1"]), 2)
                self.assertIn("ordinary media boot does not accept --env", error.getvalue())
                preflight_call.assert_not_called()
                launch.assert_not_called()

    def test_system_with_attached_optical_uses_exact_system_and_native_family(self):
        chosen = self.select(optical=(Path("/unrelated-v027.iso"), self.info),
                             system=(self.source, self.info))
        self.assertEqual(chosen.name, "newworld-native-product-v0228")
        self.reader.assert_called_once_with(self.source, allowed_assets=sheep_cli.ORDINARY_AUTOMATIC_ROM_ASSETS)
        self.assertEqual(self.args.boot_rom_role, "system")
        self.assertEqual(chosen.assets, ["rom-newworld-922"])
        self.assertNotIn("NS_M18_ASSET", chosen.env_map)

    def test_optical_physical_partition8_is_not_modeled_partition6(self):
        self.binding["partition_index"] = 8
        chosen = self.select(optical=(self.source, self.info))
        self.assertEqual(chosen.name, "newworld-native-product-v0228")
        self.assertEqual(self.args.boot_rom["partition_index"], 8)
        self.assertEqual(chosen.env_map["NS_M18_OFCI_BOOTPATH"], "/pci/mac-io/ata-3/ata-disk@0:6")

    def test_compatibility_media_selects_original_before_any_clone(self):
        chosen = self.select(media=self.info)
        self.assertEqual(chosen.name, "newworld-legacy-product-v0228")
        self.reader.assert_called_once_with(self.source, allowed_assets=sheep_cli.ORDINARY_AUTOMATIC_ROM_ASSETS)
        self.assertEqual(self.args.boot_rom_role, "media")

    def test_auto_media_layout_refusal_precedes_rom_cache_and_allocation(self):
        for kind, ata, cd, partition in [("bare-hfs", False, False, None),
                                          ("apm-hfs", False, False, 6),
                                          ("apm-ata", True, False, 8)]:
            with self.subTest(kind=kind, partition=partition):
                info = mock.Mock(path=self.source, kind=kind, ata_ready=ata,
                                 is_cd=cd, partition_index=partition)
                with mock.patch.object(sheep_cli.tempfile, "mkdtemp") as allocate:
                    with self.assertRaisesRegex(ValueError, "automatic --media requires"):
                        self.select(media=info)
                    self.reader.assert_not_called()
                    self.file_reader.assert_not_called()
                    allocate.assert_not_called()

    def test_real_boot_parser_refuses_bare_before_cache_preparation_or_child(self):
        bare = mock.Mock(path=self.source, kind="bare-hfs", ata_ready=False,
                         is_cd=False, partition_index=None)
        with mock.patch.object(sheep_cli, "inspect_bootable_media", return_value=bare), \
                mock.patch.object(sheep_cli, "build_boot_command") as prepare, \
                mock.patch.object(sheep_cli, "run_child") as launch, redirect_stderr(StringIO()):
            self.assertEqual(sheep_cli.main(["boot", "--media", str(self.source)]), 2)
        self.reader.assert_not_called()
        self.file_reader.assert_not_called()
        prepare.assert_not_called()
        launch.assert_not_called()

    def test_auto_media_ata6_preservation_is_closed_and_manual_paths_unchanged(self):
        self.select(media=self.info)
        self.assertIs(self.args.boot_media_preserve_ata6, True)
        self.args.profile = None
        self.info.ata_ready = False
        self.info.is_cd = True
        self.select(media=self.info)
        self.assertIs(self.args.boot_media_preserve_ata6, False)
        self.args.profile = None
        self.info.is_cd = False
        self.info.partition_index = None
        self.args.rom = "/manual/ROM.rom"
        self.select(media=self.info)
        self.assertIs(self.args.boot_media_preserve_ata6, False)

    def test_auto_ata6_binding_requires_preserved_geometry_not_original_inode(self):
        for name, family in sheep_cli.rom_media_mod.SUPPORTED_ASSETS.items():
            selected = {**self.binding, "asset": name, "family": family}
            self.reader.return_value = selected; self.args.profile = None
            self.select(media=self.info)
            actual = {**selected, "source_inode": 999}
            self.reader.return_value = actual
            sheep_cli.bind_actual_boot_rom(self.args, self.source)
            self.assertEqual(self.args.boot_rom_actual["source_inode"], 999)
            for field in ("source_size", "partition_offset_bytes", "partition_size_bytes"):
                with self.subTest(asset=name, field=field):
                    self.reader.return_value = {**actual, field: actual[field] + 512}
                    with self.assertRaisesRegex(ValueError, "changed source size or selected partition geometry"):
                        sheep_cli.bind_actual_boot_rom(self.args, self.source)

    def test_explicit_diagnostic_recipe_does_not_call_discovery(self):
        self.args.profile = "heavy-finder"
        self.args.env = ["NS_M18_ASSET=/pinned.elf"]
        self.args.passthrough = ["--prefs", "/pinned.prefs"]
        self.assertIs(self.select(media=self.info), self.prof)
        self.reader.assert_not_called()
        self.file_reader.assert_not_called()

    def test_no_selected_media_retains_historical_recipe(self):
        self.assertIs(self.select(), self.prof)
        self.assertEqual(self.args.profile, "heavy-finder")
        self.reader.assert_not_called()

    # #2503: a fully bare `sheep boot` takes the supported Mac OS 9.2.2 path by attaching the
    # pinned iso-922 installer; every custom input keeps the historical heavy-finder recipe.
    def implicit(self, ok=True):
        res = mock.Mock(ok=ok, path=self.source if ok else None)
        res.describe_remedy.return_value = "stage iso-922"
        return mock.patch.object(sheep_cli.assets_mod, "resolve", return_value=res)

    def test_bare_launch_attaches_supported_922_installer(self):
        self.args.passthrough = ["--slot", "3", "--dry-run"]
        with self.implicit() as resolve, redirect_stdout(StringIO()) as out:
            self.assertIsNone(sheep_cli.apply_implicit_default(self.args))
        resolve.assert_called_once_with("iso-922")
        self.assertEqual(self.args.optical, str(self.source))
        self.assertIn("Mac OS 9.2.2", out.getvalue())

    def test_bare_launch_refuses_missing_installer_instead_of_falling_back(self):
        with self.implicit(ok=False), redirect_stderr(StringIO()) as err:
            self.assertEqual(sheep_cli.apply_implicit_default(self.args), 2)
        self.assertIsNone(getattr(self.args, "optical", None))
        self.assertIn("stage iso-922", err.getvalue())
        self.assertIn("--profile heavy-finder", err.getvalue())

    # #2939: custom inputs with no --profile and no medium used to fall back to heavy-finder
    # with one stderr line, so diagnostics landed on the 9.2.1 arm. They are now refused.
    CUSTOM_INPUT_CASES = [("env", {"env": ["NS_X=1"]}, {}),
                          ("passthrough", {"passthrough": ["--prefs", "/p.prefs"]}, {}),
                          ("target", {"target": "/t.dsk"}, {}),
                          ("exchange", {"exchange": "/x"}, {}),
                          ("authority-env", {}, {"NS_SLOT_BINARY": "/bin/x"}),
                          ("rom-env", {}, {"NS_SHEEP_ROM_NEWWORLD": "/r.rom"}),
                          ("slot-rom-env", {}, {"NS_SLOT_ROM": "/r.rom"})]

    def test_custom_inputs_without_profile_are_refused_naming_the_supported_profile(self):
        for label, attrs, environ in self.CUSTOM_INPUT_CASES:
            with self.subTest(label), mock.patch.dict(os.environ, environ), \
                    self.implicit() as resolve, redirect_stderr(StringIO()) as err:
                args = Args(profile=None)
                args.rom = None
                for key, value in attrs.items():
                    setattr(args, key, value)
                self.assertEqual(sheep_cli.apply_implicit_default(args, "boot"), 2)
                resolve.assert_not_called()
                self.assertIsNone(args.optical)
                self.assertIsNone(args.profile)
                self.assertEqual(err.getvalue().count("\n"), 1, "one-line refusal")
                self.assertIn("sheep boot --profile newworld-native-product-v0228 --optical",
                              err.getvalue())
                self.assertIn("--profile heavy-finder", err.getvalue())

    def run_main(self, argv, stub_build=False):
        """Real parser -> cmd_boot with the launch stubbed; returns (rc, profile, stderr)."""
        cd = mock.Mock(path=self.source, partition_index=6, kind="apm-cd",
                       ata_ready=False, is_cd=True)
        pf = preflight.Preflight(checks=[], resolved={})
        with self.implicit(), \
             mock.patch.object(sheep_cli, "optical_path", return_value=(self.source, cd)), \
             mock.patch.object(sheep_cli, "preflight_boot", return_value=pf), \
             mock.patch.object(sheep_cli, "run_child", return_value=0) as launch, \
             redirect_stdout(StringIO()) as out, redirect_stderr(StringIO()) as err:
            if stub_build:
                # The heavy rigs need staged disks this hermetic test must not depend on;
                # only the resolved profile name matters here.
                build = mock.patch.object(
                    sheep_cli, "build_boot_command",
                    side_effect=lambda prof, pf, args: (["sheep", "--profile", prof.name], {}, None))
                build.start()
                self.addCleanup(build.stop)
            rc = sheep_cli.main(argv)
        profile = None
        if launch.called:
            argv_out, _ = launch.call_args.args
            profile = argv_out[argv_out.index("--profile") + 1]
        return rc, profile, err.getvalue(), out.getvalue()

    def test_real_boot_env_without_profile_never_launches(self):
        for argv in (["boot", "--env", "NS_X=1"], ["boot", "--setenv", "NS_X=1"],
                     ["boot", "--target", "/t.dsk"]):
            with self.subTest(argv):
                rc, profile, err, _ = self.run_main(argv)
                self.assertEqual((rc, profile), (2, None))
                self.assertIn("newworld-native-product-v0228", err)

    def test_real_preflight_env_without_profile_is_refused(self):
        # preflight must refuse what boot refuses, or READY would certify the wrong arm.
        rc, profile, err, _ = self.run_main(["preflight", "--env", "NS_X=1"])
        self.assertEqual(rc, 2)
        self.assertIn("sheep preflight --profile newworld-native-product-v0228", err)

    def test_ambient_variable_refusal_names_it_and_offers_unset(self):
        for name in ("NS_SLOT_BINARY", "NS_SLOT_ROM", "NS_SHEEP_ROM_NEWWORLD"):
            with self.subTest(name), mock.patch.dict(os.environ, {name: "/x"}), \
                    self.implicit(), redirect_stderr(StringIO()) as err:
                args = Args(profile=None)
                args.rom = None
                self.assertEqual(sheep_cli.apply_implicit_default(args, "boot"), 2)
                self.assertIn(f"${name}", err.getvalue())
                self.assertIn(f"or unset {name}", err.getvalue())
        with self.subTest("flag-only has no unset hint"), self.implicit(), \
                redirect_stderr(StringIO()) as err:
            args = Args(profile=None)
            args.rom = None
            args.env = ["NS_X=1"]
            self.assertEqual(sheep_cli.apply_implicit_default(args, "boot"), 2)
            self.assertNotIn("unset", err.getvalue())

    def test_real_boot_resolved_profile_table(self):
        # bare -> product; named profile + env -> that profile, unchanged.
        rc, profile, _, out = self.run_main(["boot"])
        self.assertEqual((rc, profile), (0, "newworld-native-product-v0228"))
        rc, profile, err, out = self.run_main(
            ["boot", "--profile", "heavy-finder", "--env", "NS_X=1"], stub_build=True)
        self.assertEqual((rc, profile, err), (0, "heavy-finder", ""))
        self.assertIn("profile heavy-finder", out)
        rc, profile, _, out = self.run_main(
            ["boot", "--profile", "newworld-native-product-v0228", "--env", "NS_X=1"])
        self.assertEqual((rc, profile), (0, "newworld-native-product-v0228"))
        self.assertIn("profile newworld-native-product-v0228", out)

    def test_explicit_profile_or_medium_is_never_rewritten(self):
        for attrs in ({"profile": "heavy-finder"}, {"system": "/s.dsk"},
                      {"optical": "/o.iso"}, {"media": "/m.dsk"}):
            with self.subTest(attrs), self.implicit() as resolve, \
                    redirect_stdout(StringIO()), redirect_stderr(StringIO()) as err:
                args = Args(profile=None)
                args.rom = None
                for key, value in attrs.items():
                    setattr(args, key, value)
                before = dict(vars(args))
                self.assertIsNone(sheep_cli.apply_implicit_default(args))
                resolve.assert_not_called()
                self.assertEqual(vars(args), before)
                self.assertEqual(err.getvalue(), "")

    def test_real_bare_boot_launches_native_v0228_product_profile(self):
        cd = mock.Mock(path=self.source, partition_index=6, kind="apm-cd",
                       ata_ready=False, is_cd=True)
        pf = preflight.Preflight(checks=[], resolved={})
        with self.implicit(), \
             mock.patch.object(sheep_cli, "optical_path", return_value=(self.source, cd)) as optical, \
             mock.patch.object(sheep_cli, "preflight_boot", return_value=pf), \
             mock.patch.object(sheep_cli, "run_child", return_value=0) as launch, \
             redirect_stdout(StringIO()), redirect_stderr(StringIO()):
            # Real parser -> cmd_boot -> apply_implicit_default -> select_boot_profile.
            self.assertEqual(sheep_cli.main(["boot"]), 0)
        optical.assert_any_call(str(self.source))
        argv, _ = launch.call_args.args
        self.assertEqual(argv[argv.index("--profile") + 1], "newworld-native-product-v0228")
        self.reader.assert_called()

    def test_manual_v027_retains_file_authority_without_discovery(self):
        self.args.rom = "/user/ROM.rom"
        self.file_reader.return_value = {**self.file_reader.return_value,
                                         "asset": "rom-newworld", "family": "v02.27"}
        chosen = self.select(media=self.info)
        self.assertEqual(chosen.name, "newworld-legacy-product-v0227")
        self.assertIsNone(self.args.boot_rom_source)
        self.file_reader.assert_called_once_with(Path(self.args.rom))
        self.reader.assert_not_called()

    def use_real_synthetic_media_resolver(self):
        # Exercise discovery/cache and the real callers, rather than teaching a
        # resolver mock to reject the same family the caller is meant to restrict.
        import hashlib
        from test_rom_media import plus_image
        self.resolve.stop()
        self.source.write_bytes(plus_image())
        payload, _ = sheep_cli.rom_media_mod.extract(self.source)
        cache_patch = mock.patch.object(sheep_cli.rom_media_mod, "DEFAULT_CACHE",
                                       self.source.parent / "private-cache")
        cache_patch.start()
        self.addCleanup(cache_patch.stop)

        def manifest(name):
            spec = sheep_cli.rom_media_mod.assets.AssetSpec(
                name=name, size=len(payload), md5=hashlib.md5(payload).hexdigest())
            return mock.patch.object(sheep_cli.rom_media_mod.assets, "load_manifest",
                                     return_value=({name: spec}, 0))
        return manifest

    def test_exact_candidate_families_select_real_media_and_preserve_ata6(self):
        manifest = self.use_real_synthetic_media_resolver()
        for name, family in sheep_cli.rom_media_mod.SUPPORTED_ASSETS.items():
            for role in ("system", "optical", "cd", "unlocked-ata6"):
                with self.subTest(asset=name, role=role), manifest(name):
                    self.args.profile = None
                    self.info.is_cd = role == "cd"
                    self.info.ata_ready = role != "cd"
                    sources = ({"system": (self.source, self.info)} if role == "system" else
                               {"optical": (self.source, self.info)} if role == "optical" else
                               {"media": self.info})
                    chosen = self.select(**sources)
                    topology = "native" if role in ("system", "optical") else "legacy"
                    self.assertEqual(chosen.name, f"newworld-{topology}-product-{sheep_cli.ROM_FAMILIES[family]}")
                    self.assertEqual(set(chosen.assets), {sheep_cli.ROM_PROFILE_PRIMARY_ASSET[name]})
                    self.assertEqual(sheep_cli.boot_rom_environment(self.args),
                                     {sheep_cli.ROM_KEYS[name]: self.args.boot_rom["path"]})
                    self.assertEqual(Path(self.args.boot_rom["path"]).read_bytes(),
                                     sheep_cli.rom_media_mod.extract(self.source)[0])
                    self.assertEqual(self.args.boot_media_preserve_ata6, role == "unlocked-ata6")
                    self.file_reader.assert_not_called()

    def test_actual_ata6_copy_all_families_preserves_bytes_and_guest_writability(self):
        import hashlib
        import struct
        import shutil
        from test_rom_media import classic_image
        from test_sheep_hfs import ROM_DATA
        self.resolve.stop()
        raw = bytearray(classic_image())
        struct.pack_into(">H", raw, 0, apm.LK)
        for writable in (False, True):
            prepared = apm.wrap_hfs_with_driver(bytes(raw), ata_driver.driver_image(), writable=writable)
            self.source.write_bytes(prepared)
            info = sheep_cli.media_mod.inspect(self.source)
            self.assertTrue(info.ata_ready); self.assertEqual(info.partition_index, 6)
            for name, family in sheep_cli.rom_media_mod.SUPPORTED_ASSETS.items():
                with self.subTest(asset=name, writable=writable), mock.patch.object(
                        sheep_cli.rom_media_mod.assets, "load_manifest", return_value=({name:
                        sheep_cli.rom_media_mod.assets.AssetSpec(name=name, size=len(ROM_DATA),
                            md5=hashlib.md5(ROM_DATA).hexdigest())}, 0)), mock.patch.object(
                        sheep_cli.rom_media_mod, "DEFAULT_CACHE", self.source.parent / "private-cache"):
                    self.args.profile = None; self.args.media = str(self.source)
                    chosen = self.select(media=info)
                    pf = preflight.Preflight(); pf.resolved = {sheep_cli.ROM_PROFILE_PRIMARY_ASSET[name]: Path(self.args.boot_rom["path"])}
                    with redirect_stdout(StringIO()):
                        argv, env, tmpdir = sheep_cli.build_boot_command(chosen, pf, self.args)
                    try:
                        copy = self.args.boot_rom_launch_source
                        self.assertNotEqual(copy, self.source)
                        self.assertEqual(copy.read_bytes(), prepared)
                        self.assertEqual(self.source.read_bytes(), prepared)
                        self.assertEqual(sheep_cli.media_mod.inspect(copy).partition_locked, not writable)
                        self.assertEqual(self.args.boot_rom_actual["asset"], name)
                        self.assertEqual(env[sheep_cli.ROM_KEYS[name]], self.args.boot_rom["path"])
                    finally: shutil.rmtree(tmpdir)

    def test_real_boot_and_preflight_select_exact_family_before_preparation(self):
        manifest = self.use_real_synthetic_media_resolver()
        for name, family in sheep_cli.rom_media_mod.SUPPORTED_ASSETS.items():
            for command in ("boot", "preflight"):
                with self.subTest(asset=name, command=command), manifest(name), \
                        mock.patch.object(sheep_cli, "system_path", return_value=(self.source, self.info)), \
                        mock.patch.object(sheep_cli, "preflight_boot", return_value=None) as ready, \
                        mock.patch.object(sheep_cli, "build_boot_command") as prepare, \
                        mock.patch.object(sheep_cli, "run_child") as launch, redirect_stdout(StringIO()):
                    # Stop at the real preflight seam, after actual selection/cache.
                    # No HOST test launches a guest or claims readiness acceptance.
                    self.assertEqual(sheep_cli.main([command, "--system", str(self.source)]), 2)
                    prof, _, args = ready.call_args.args
                    self.assertEqual(prof.name, f"newworld-native-product-{sheep_cli.ROM_FAMILIES[family]}")
                    self.assertEqual(args.boot_rom["asset"], name)
                    prepare.assert_not_called(); launch.assert_not_called()

    def test_copy_joins_same_exact_family_and_refuses_family_changes(self):
        manifest = self.use_real_synthetic_media_resolver()
        for name in sheep_cli.rom_media_mod.SUPPORTED_ASSETS:
            self.args.profile = None
            with manifest(name):
                self.select(media=self.info)
                self.assertTrue(self.args.boot_media_preserve_ata6)
                sheep_cli.bind_actual_boot_rom(self.args, self.source)
            previous = dict(self.args.boot_rom_actual)
            other = next(asset for asset in sheep_cli.ROM_KEYS if asset != name)
            with self.subTest(asset=name), manifest(other):
                with self.assertRaisesRegex(ValueError, "differs from selected source"):
                    sheep_cli.bind_actual_boot_rom(self.args, self.source)
                self.assertEqual(self.args.boot_rom_actual, previous)

    def test_manual_v024_does_not_use_consumer_automatic_admission(self):
        self.args.rom = "/user/ROM.rom"
        self.file_reader.return_value = {**self.file_reader.return_value,
                                         "asset": "rom-newworld-921", "family": "v02.24"}
        chosen = self.select(media=self.info)
        self.assertEqual(chosen.name, "newworld-legacy-product-v0224")
        sheep_cli.bind_actual_boot_rom(self.args, self.source)
        self.assertIsNone(self.args.boot_rom_actual)
        self.reader.assert_not_called()

    def test_unsupported_or_unqualified_media_refuses_without_global_fallback(self):
        self.reader.side_effect = sheep_cli.rom_media_mod.RomMediaError("unqualified v02.24")
        with self.assertRaisesRegex(ValueError, "unqualified"):
            self.select(media=self.info)
        self.file_reader.assert_not_called()

    def test_system_partition_presence_or_wrong_discovery_is_not_a_binding(self):
        self.info.partition_index = 8
        with self.assertRaisesRegex(ValueError, "APM index 6"):
            self.select(system=(self.source, self.info))
        self.reader.assert_not_called()
        self.info.partition_index = 6
        self.binding["partition_index"] = 8
        with self.assertRaisesRegex(ValueError, "does not match"):
            self.select(system=(self.source, self.info))

    def test_actual_native_storage_argv_keeps_system0_and_optical1(self):
        optical = self.source.with_name("attached-v027.iso")
        optical.write_bytes(bytes(4096))
        self.args.system = str(self.source)
        self.args.optical = str(optical)
        chosen = self.select(system=(self.source, self.info), optical=(optical, self.info))
        pf = preflight.Preflight()
        pf.resolved = {"rom-newworld-922": Path(self.binding["path"])}
        with mock.patch.object(sheep_cli, "system_path", return_value=(self.source, self.info)), \
             mock.patch.object(sheep_cli, "optical_path", return_value=(optical, self.info)):
            argv, _, _ = sheep_cli.build_boot_command(chosen, pf, self.args)
        self.assertEqual([x for x in argv if x.startswith("NS_M18_ATAPI_DEVICE=")], ["NS_M18_ATAPI_DEVICE=1"])
        self.assertIn("NS_M18_ATA_IMAGE=" + str(self.source), argv)
        self.assertIn("NS_M18_ATAPI_IMAGE=" + str(optical), argv)
        self.assertIn("NS_M18_DISK_ISO=" + str(self.source), argv)
        self.assertEqual(self.args.boot_rom_actual["source_path"], str(self.source))
        # Optical-only keeps the existing engine default device0; no fake fix.
        self.args.profile = None
        self.args.system = None
        self.args.optical = str(self.source)
        chosen = self.select(optical=(self.source, self.info))
        with mock.patch.object(sheep_cli, "system_path", return_value=None), \
             mock.patch.object(sheep_cli, "optical_path", return_value=(self.source, self.info)):
            optical_argv, _, _ = sheep_cli.build_boot_command(chosen, pf, self.args)
        self.assertFalse(any(x.startswith("NS_M18_ATAPI_DEVICE=") for x in optical_argv))
        self.assertIn("NS_M18_DISK_ISO=" + str(self.source), optical_argv)

    def test_explicit_profile_retains_custom_engine_media_and_observers(self):
        self.args.profile = "heavy-finder"
        with mock.patch.dict(os.environ, {"NS_SLOT_BINARY": "/custom/engine", "NS_M18_ATAPI_KIND": "zip",
                                         "NS_M18_ATA_SLAVE_IMAGE": "/custom/disk", "NS_M18_DEV_ATAPI": "1"}):
            self.assertIs(self.select(media=self.info), self.prof)
        self.reader.assert_not_called()
        self.args.profile = None
        with mock.patch.dict(os.environ, {"NS_UI_AUTH": "1", "NS_JIT_DIAG_LOG": "/owned/observer.log"}):
            self.assertEqual(self.select(media=self.info).name, "newworld-legacy-product-v0228")

    def test_conflicting_explicit_choices_empty_key_and_family_mismatch_refuse(self):
        for env in ({"NS_SLOT_ROM": "/rom", "NS_SHEEP_ROM_NEWWORLD_922": "/rom"},
                    {"NS_SHEEP_ROM_NEWWORLD_922": ""},
                    {"NS_SHEEP_ROM_NEWWORLD": "/rom"}):
            with self.subTest(env=env), mock.patch.dict(os.environ, env, clear=True):
                with self.assertRaises(ValueError):
                    self.select(media=self.info)
        self.args.rom = "/rom"
        with mock.patch.dict(os.environ, {"NS_SLOT_ROM": "/rom"}):
            with self.assertRaises(ValueError):
                self.select(media=self.info)

    def test_prefs_env_and_ambient_source_or_elf_overrides_refuse(self):
        for attr, value in (("passthrough", ["--prefs", "/x"]), ("env", ["NS_M18_ATA_IMAGE=/x"])):
            setattr(self.args, attr, value)
            with self.assertRaises(ValueError):
                self.select(media=self.info)
            setattr(self.args, attr, [])
        for key in ("NS_SLOT_BINARY", "NS_M18_ASSET", "NS_M18_DISK_ISO", "NS_M18_ATA_IMAGE",
                    "NS_M18_ATA_SLAVE_IMAGE", "NS_M18_ATA_SLAVE_REMOVABLE", "NS_M18_ATAPI_IMAGE",
                    "NS_M18_ATAPI_DEVICE", "NS_M18_ATAPI_KIND", "NS_M18_DEV_ATAPI",
                    "NS_M18_ATAPI_BASE_OVERRIDE", "NS_M18_USB_MASS_STORAGE_IMAGE",
                    "NS_M18_OFCI_BOOTPATH", "NS_SLOT_CDROM", "NS_SLOT_MEDIA_CDROM"):
            with self.subTest(key=key), mock.patch.dict(os.environ, {key: "/opposing"}):
                with self.assertRaises(ValueError):
                    self.select(media=self.info)

    def test_empty_rom_and_profile_cli_refuse_before_discovery_or_recipe(self):
        for action in ("boot", "preflight"):
            for option in ("--rom", "--profile"):
                with self.subTest(action=action, option=option), \
                     mock.patch.object(sheep_cli.profiles_mod, "resolve_profile") as recipe, \
                     mock.patch.object(sheep_cli, "optical_path") as storage, \
                     mock.patch.object(sheep_cli, "run_child") as launch, redirect_stderr(StringIO()):
                    self.assertEqual(sheep_cli.main([action, "--optical", "/do-not-open.iso", option, ""]), 2)
                    recipe.assert_not_called()
                    storage.assert_not_called()
                    launch.assert_not_called()
        self.reader.assert_not_called()

    def test_unknown_rom_environment_does_not_silently_select_automatic(self):
        with mock.patch.dict(os.environ, {"NS_SHEEP_ROM_NEWWORLD_904_V0213": "/research.rom"}):
            with self.assertRaisesRegex(ValueError, "unsupported ordinary ROM selector"):
                self.select(media=self.info)
        self.reader.assert_not_called()

    def test_launch_token_bound_refuses_instead_of_publishing_overlong_metadata(self):
        self.select(media=self.info)
        sheep_cli.bind_actual_boot_rom(self.args, self.source)
        self.args.boot_rom = {**self.binding, "catalog_path": "x" * 16384}
        cmd = ["wrapper"]
        with self.assertRaisesRegex(ValueError, "16 KiB"):
            sheep_cli.publish_boot_rom_command(self.args, cmd, {})
        self.assertEqual(cmd, ["wrapper"])

    def test_test_boot_marker_preserves_the_ordinary_selection(self):
        # #3741: --test-boot only marks a harness launch (clipboard default); it picks no
        # ROM, prefs or medium, so an ordinary media boot may forward it once.
        self.args.passthrough = ["--test-boot", "--slot", "2"]
        self.assertEqual(self.select(media=self.info).name, "newworld-legacy-product-v0228")
        with self.assertRaises(ValueError):
            sheep_cli.ordinary_passthrough(["--test-boot", "--test-boot"])

    def test_safe_slot_output_options_preserve_default_and_authority_options_refuse(self):
        self.args.passthrough = ["--slot", "15", "--quiet", "--dry-run"]
        self.assertEqual(self.select(media=self.info).name, "newworld-legacy-product-v0228")
        for tokens in (["--slot"], ["--slot", "16"], ["--slot", "1", "--slot", "2"],
                       ["-q", "--quiet"], ["--dry-run", "--dry-run"],
                       ["--prefs", "/x"], ["--setenv", "ROM=/x"], ["--config", "/x"]):
            with self.subTest(tokens=tokens), self.assertRaises(ValueError):
                sheep_cli.ordinary_passthrough(tokens)

    def test_manual_cannot_override_profile_or_invent_boot_source(self):
        self.args.rom = "/rom"
        with self.assertRaises(ValueError):
            self.select()
        self.args.profile = "heavy-finder"
        with self.assertRaisesRegex(ValueError, "explicit --profile"):
            self.select(media=self.info)

    def test_actual_argv_has_one_cache_key_and_bounded_encoded_provenance(self):
        import base64
        import json
        chosen = self.select(optical=(self.source, self.info))
        pf = preflight.Preflight()
        pf.resolved = {"rom-newworld-922": Path(self.binding["path"])}
        self.args.profile = chosen.name
        self.args.optical = str(self.source)
        with mock.patch.object(sheep_cli, "optical_path", return_value=(self.source, self.info)):
            argv, env, temporary = sheep_cli.build_boot_command(chosen, pf, self.args)
        self.assertEqual(env["NS_SHEEP_ROM_NEWWORLD_922"], self.binding["path"])
        self.assertEqual([k for k in env if k in sheep_cli.ROM_KEYS.values()], ["NS_SHEEP_ROM_NEWWORLD_922"])
        token = next(x for x in argv if x.startswith("NS_SHEEP_BOOT_ROM_BINDING_B64="))
        encoded = token.split("=", 1)[1]
        self.assertNotRegex(encoded, r"[^A-Za-z0-9_=-]")
        self.assertLessEqual(len(encoded), 16384)
        decoded = json.loads(base64.urlsafe_b64decode(encoded))
        self.assertEqual(decoded["selection"], self.binding)
        self.assertEqual(decoded["role"], "optical")
        self.assertEqual(decoded["schema"], "standalone-media-rom/1")
        self.assertEqual([x for x in argv if any(x.startswith(key + "=") for key in sheep_cli.ROM_KEYS.values())],
                         ["NS_SHEEP_ROM_NEWWORLD_922=" + self.binding["path"]])
        self.assertIsNone(temporary)

    def test_preflight_uses_discovered_cache_without_resolving_global_rom_or_elf(self):
        chosen = self.select(media=self.info)
        self.args.profile = chosen.name
        with mock.patch.object(sheep_cli.preflight_mod, "preflight_profile", return_value=preflight.Preflight()) as check:
            sheep_cli.preflight_boot(chosen, None, self.args)
        self.assertEqual(check.call_args.kwargs["asset_overrides"], {"rom-newworld-922": Path(self.binding["path"])})
        self.assertEqual(chosen.assets, ["rom-newworld-922"])

    def test_changed_generated_copy_cannot_borrow_unchanged_original(self):
        self.select(media=self.info)
        copy = self.source.with_name("private.ata.dsk")
        actual = {**self.binding, "source_path": str(copy), "source_inode": 100}
        self.reader.return_value = actual
        sheep_cli.bind_actual_boot_rom(self.args, copy)
        self.reader.assert_called_with(copy.resolve(), allowed_assets=sheep_cli.ORDINARY_AUTOMATIC_ROM_ASSETS)
        self.reader.return_value = {**actual, "sha256": "b" * 64}
        with self.assertRaisesRegex(ValueError, "differs from selected source"):
            sheep_cli.bind_actual_boot_rom(self.args, copy)
        self.reader.assert_called_with(copy.resolve(), allowed_assets=sheep_cli.ORDINARY_AUTOMATIC_ROM_ASSETS)

    def test_duplicate_or_opposing_producer_declaration_refuses_without_repair(self):
        self.select(media=self.info)
        sheep_cli.bind_actual_boot_rom(self.args, self.source)
        exact = "NS_SHEEP_ROM_NEWWORLD_922=" + self.binding["path"]
        for entries in ([exact, exact], ["NS_SHEEP_ROM_NEWWORLD=/cache/exact.rom"],
                        ["NS_SHEEP_ROM_NEWWORLD_922=/cache/wrong.rom"],
                        ["NS_SHEEP_BOOT_ROM_BINDING_B64=first", "NS_SHEEP_BOOT_ROM_BINDING_B64=second"]):
            cmd = ["wrapper"]
            for entry in entries:
                cmd += ["--setenv", entry]
            before = list(cmd)
            env = {}
            with self.subTest(entries=entries), self.assertRaises(ValueError):
                sheep_cli.publish_boot_rom_command(self.args, cmd, env)
            self.assertEqual(cmd, before)
            self.assertEqual(env, {})

    def test_boot_rom_publication_replaces_existing_token_preserving_media_env(self):
        import base64
        import json
        self.select(media=self.info)
        self.reader.return_value = {**self.binding, "source_inode": 100, "source_device": 2, "source_mtime_ns": 1}
        sheep_cli.bind_actual_boot_rom(self.args, self.source)
        cmd = ["wrapper", "--setenv", "NS_M18_ATA_IMAGE=/already-created-copy"]
        env = {}
        sheep_cli.publish_boot_rom_command(self.args, cmd, env)
        self.args.boot_rom_actual = {**self.args.boot_rom_actual, "source_mtime_ns": 2}
        sheep_cli.publish_boot_rom_command(self.args, cmd, env)
        tokens = [x for x in cmd if x.startswith("NS_SHEEP_BOOT_ROM_BINDING_B64=")]
        self.assertEqual(len(tokens), 1)
        declarations = [x for x in cmd if any(x.startswith(key + "=") for key in sheep_cli.ROM_KEYS.values())]
        self.assertEqual(declarations, ["NS_SHEEP_ROM_NEWWORLD_922=" + self.binding["path"]])
        self.assertEqual(env["NS_SHEEP_ROM_NEWWORLD_922"], self.binding["path"])
        decoded = json.loads(base64.urlsafe_b64decode(tokens[0].split("=", 1)[1]))
        self.assertEqual(decoded["actual_selection"]["source_mtime_ns"], 2)
        self.assertIn("NS_M18_ATA_IMAGE=/already-created-copy", cmd)



class BootAdmission(unittest.TestCase):
    """Ken's host-concurrency decision 2 (2026-11-08): a bare `sheep boot` takes a shared token."""

    def test_boot_is_wrapped_in_a_shared_host_lease(self):
        with mock.patch.dict(os.environ, {}, clear=False):
            os.environ.pop("NS_SHEEP_BOOT_NO_TOKEN", None)
            cmd = sheep_cli.admitted_command(["/x/ss-slot-boot.sh", "--profile", "p"], "sheep boot --profile p")
        self.assertEqual(cmd[:5], [str(sheep_cli.HOST_LEASE), "shared", "--purpose", "sheep boot --profile p", "--"])
        self.assertEqual(cmd[5:], ["/x/ss-slot-boot.sh", "--profile", "p"])
        self.assertTrue(sheep_cli.HOST_LEASE.is_file())

    def test_opt_out_runs_the_command_unchanged_and_says_so(self):
        with mock.patch.dict(os.environ, {"NS_SHEEP_BOOT_NO_TOKEN": "1"}), redirect_stdout(StringIO()) as out:
            cmd = sheep_cli.admitted_command(["/x/ss-slot-boot.sh"], "p")
        self.assertEqual(cmd, ["/x/ss-slot-boot.sh"])
        self.assertIn("WITHOUT a shared boot token", out.getvalue())

    def test_wrapped_child_takes_and_releases_a_real_token(self):
        with tempfile.TemporaryDirectory() as tmp:
            t = Path(tmp)
            env = {"NS_BOOT_LOCK_ROOT": str(t / "lock"), "NS_BOOT_FLOCK_ROOT": str(t / "flock"),
                   "NS_BOOT_SHARED_ROOT": str(t / "flock"),
                   "NS_HOST_EXCLUSIVE_ROOT": str(t / "hx"), "NS_BOOT_ADMITTED": ""}
            seen = t / "seen"
            cmd = sheep_cli.admitted_command(
                ["bash", "-c", f'ls "$NS_BOOT_FLOCK_ROOT/holders" > {seen}; echo "$NS_BOOT_ADMITTED" >> {seen}'], "t")
            with mock.patch.dict(os.environ, env), redirect_stdout(StringIO()):
                os.environ.pop("NS_BOOT_ADMITTED", None)
                self.assertEqual(sheep_cli.run_child(cmd, {}), 0)
            lines = seen.read_text().split()
            self.assertEqual(lines[-1], "shared")
            self.assertTrue(any(tok.isdigit() for tok in lines[:-1]), lines)
            self.assertEqual(list((t / "flock" / "holders").iterdir()), [])

    def test_no_token_env_bypasses_host_lease_for_uncapped_launches(self):
        # #39: end-user SheepStation Macs and maintainer opt-out launches bypass ns-host-lease.
        buf = StringIO()
        with mock.patch.dict(os.environ, {"NS_SHEEP_BOOT_NO_TOKEN": "1"}), redirect_stdout(buf):
            cmd = sheep_cli.admitted_command(["/x/ss-slot-boot.sh"], "sheep boot --profile p")
        self.assertEqual(cmd, ["/x/ss-slot-boot.sh"])
        self.assertIn("NS_SHEEP_BOOT_NO_TOKEN=1", buf.getvalue())


class SheepRefusalGolden(unittest.TestCase):
    """Cross-language seam (#70 parent review): real `sheep` stale-driver refusal output.

    SheepStation's Rust test `real_sheep_refusal_output_parses_for_every_role` parses the
    checked-in golden file; this test regenerates the output from the real CLI functions and
    fails if it drifts, so the marker, JSON keys and role strings cannot change on one side
    only. Paths are normalised (temp root -> /Macs/A.sheepvm, this script -> /sheep).
    Regenerate with NS_UPDATE_SHEEP_REFUSAL_GOLDEN=1.
    """

    GOLDEN = TOOLS.parents[1] / "SheepStation" / "src-tauri" / "testdata" / "sheep-stale-driver-refusals.txt"

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name).resolve()

    def capture(self, command, args, pf=None):
        environ = {k: v for k, v in os.environ.items()
                   if k not in (sheep_cli.ALLOW_STALE_ENV, "NS_RESTORE_SNAPSHOT")}
        err = StringIO()
        sheep_cli._WARNED.clear()
        with mock.patch.dict(os.environ, environ, clear=True), \
                mock.patch.object(sheep_cli, "preflight_boot",
                                  return_value=pf or SimpleNamespace(resolved={})), \
                mock.patch.object(sheep_cli, "build_boot_command",
                                  side_effect=AssertionError("must refuse first")), \
                redirect_stderr(err), redirect_stdout(StringIO()):
            rc = command(args)
        self.assertEqual(rc, 2, err.getvalue())
        text = err.getvalue()
        # Longest first: the resolved /private/var form contains the /var form.
        for form in sorted({str(self.root), str(Path(self.tmp.name))}, key=len, reverse=True):
            text = text.replace(form, "/Macs/A.sheepvm")
        return text.replace(sheep_cli._sheep_invocation(), "/sheep")

    def test_golden_matches_real_sheep_output(self):
        stale_payload, old_hash = noncanonical_stale_disk(name="Macintosh HD", writable=True)
        locked_payload, locked_hash = noncanonical_stale_disk(name="Mac OS 9", writable=False)
        exchange_payload, exchange_hash = noncanonical_stale_disk(writable=True)
        current = self.root / "current.dsk"
        current.write_bytes(apm.wrap_hfs_with_driver(
            bare_hfs(name="Macintosh HD"), ata_driver.driver_image(), writable=True))
        paths = {}
        for name, payload in (("system.dsk", stale_payload), ("exchange.dsk", exchange_payload),
                              ("boot.dsk", locked_payload), ("combined.dsk", stale_payload)):
            paths[name] = self.root / name
            paths[name].write_bytes(payload)
        profile = "newworld-native-product-v0228"
        with mock.patch.object(sheep_cli.media_mod, "REFRESHABLE_DRIVER_SHA256",
                               frozenset({old_hash, locked_hash, exchange_hash})):
            blocks = [
                ("exchange", self.capture(sheep_cli.cmd_preflight, Args(
                    profile=profile, system=str(current), exchange=str(paths["exchange.dsk"])))),
                ("system", self.capture(sheep_cli.cmd_preflight, Args(
                    profile=profile, system=str(paths["system.dsk"])))),
                ("media", self.capture(sheep_cli.cmd_preflight, Args(
                    profile=profile, media=str(paths["boot.dsk"])))),
                ("manual-ata", self.capture(sheep_cli.cmd_boot, Args(
                    profile=profile, env=[f"NS_M18_ATA_IMAGE={paths['combined.dsk']}"]))),
            ]
        text = "".join(f"=== role: {role} ===\n{output}" for role, output in blocks)
        for role, output in blocks:
            self.assertIn(f'"role": "{role}"', output)
        if os.environ.get("NS_UPDATE_SHEEP_REFUSAL_GOLDEN") == "1":
            self.GOLDEN.parent.mkdir(parents=True, exist_ok=True)
            self.GOLDEN.write_text(text)
        self.assertEqual(self.GOLDEN.read_text(), text,
                         "sheep refusal output drifted from the app's golden file; rerun with "
                         "NS_UPDATE_SHEEP_REFUSAL_GOLDEN=1 and check the Rust parser still agrees")

if __name__ == "__main__":
    unittest.main()


class ForwardedFlagOrderTest(unittest.TestCase):
    """A forwarded flag and its value must reach ss-slot-boot.sh in the typed order.

    REGRESSION (2026-09-04): `sheep boot --label X` relayed `X ... --label` -- argparse's
    parse_known_args puts an unrecognized FLAG in `unknown` and its VALUE in the positional
    catch-all, and the two buckets were concatenated. ss-slot-boot.sh then consumed `X` as a
    positional and choked on the dangling `--label`; sheep printed its own help instead of the
    error, so the boot produced NO run directory and no visible reason. Cost: two dead boots.
    """

    def test_unknown_flag_keeps_its_value_adjacent(self):
        argv = ["--slot", "3", "--", "--clone-ata"]
        ordered = sheep_cli._forward_in_argv_order(argv, ["3", "--clone-ata"], ["--slot"])
        self.assertEqual(ordered, ["--slot", "3", "--clone-ata"])
        self.assertLess(ordered.index("--slot"), ordered.index("3"),
                        "the flag must precede its value")

    def test_bare_flag_still_forwards(self):
        self.assertEqual(
            sheep_cli._forward_in_argv_order(["-q"], [], ["-q"]), ["-q"])

    def test_tokens_absent_from_argv_are_kept_not_dropped(self):
        # Defensive: never silently lose a token we cannot locate (argparse strips `--`).
        self.assertEqual(
            sheep_cli._forward_in_argv_order([], ["x"], ["--label"]), ["x", "--label"])

    def test_label_is_a_first_class_flag(self):
        """--label must be DECLARED, not merely forwarded: an undeclared flag was the bug."""
        out = subprocess.run(
            [sys.executable, str(TOOLS / "core/sheep"), "boot", "--help"],
            capture_output=True, text=True, check=True, timeout=120).stdout
        self.assertIn("--label", out)


class InheritedObserverReceiptsCase(unittest.TestCase):
    """Actual resolved/dry-run record paths; no engine, GUI, or owned-UI claim."""

    KEYS = ("NS_UI_DUMP_DIR", "NS_UI_FOREGROUND_SNAPSHOT", "NS_UI_AUTH", "NS_INPUT_LOCKOUT")

    def setUp(self):
        from test_slot_boot_dry_run import DryRunCase
        self.fixture = DryRunCase()
        self.fixture.setUp()
        self.addCleanup(self.fixture.doCleanups)
        self.clean_env = {key: value for key, value in os.environ.items() if key not in self.KEYS}
        self.ui = str(self.fixture.tmp / "owned UI")
        self.ambient = {"NS_UI_DUMP_DIR": self.ui, **{key: "1" for key in self.KEYS[1:]}}

    def fields(self, text):
        import re
        matches = list(re.finditer(r"(?:^| )([A-Za-z_][A-Za-z0-9_]*)=", text))
        return [(match[1], text[match.end():matches[i + 1].start()
                 if i + 1 < len(matches) else len(text)].strip())
                for i, match in enumerate(matches)]

    def records(self, ambient, profile_body="", cli=(), label="run", raw=False):
        profile = self.fixture.tmp / (label + ".profile")
        profile.write_text(profile_body)
        with mock.patch.dict(os.environ, {**self.clean_env, **ambient}, clear=True):
            resolved = subprocess.run([str(TOOLS / "core/ss-slot-boot.sh"), "--print-resolved",
                                      "--profile", str(profile), *cli],
                                     capture_output=True, text=True, check=True, timeout=120).stdout
            env = next(line[4:] for line in resolved.splitlines() if line.startswith("env="))
            record = self.fixture.record("--profile", str(profile), *cli, out=label)
        self.assertEqual(record["dry_run"], "1")
        self.assertFalse(self.fixture.marker.exists(), "dry-run must not execute the emulator")
        observed = [self.fields(env), self.fields(record["env"])]
        for values in observed:
            self.assertEqual(len([key for key, value in values if key in self.KEYS]),
                             len({key for key, value in values if key in self.KEYS}))
        return [dict(values) if raw else {key: value for key, value in values if key in self.KEYS}
                for values in observed]

    def test_four_inherited_values_recorded_uniquely_in_both_paths(self):
        self.assertEqual(self.records(self.ambient), [self.ambient, self.ambient])

    def test_absent_observers_do_not_gain_defaults(self):
        self.assertEqual(self.records({}), [{}, {}])

    def test_empty_is_set_and_is_not_replaced_by_enabled_defaults(self):
        empty = {key: "" for key in self.KEYS}
        self.assertEqual(self.records(empty), [empty, empty])

    def test_profile_overrides_ambient_before_any_cli_overlay(self):
        body = "ENV='NS_UI_DUMP_DIR=/profile NS_UI_AUTH=0 NS_UI_AUTH=profile-final'\n"
        expected = {**self.ambient, "NS_UI_DUMP_DIR": "/profile", "NS_UI_AUTH": "profile-final"}
        self.assertEqual(self.records(self.ambient, body), [expected, expected])

    def test_profile_then_cli_override_inherited_values(self):
        body = "ENV='NS_UI_DUMP_DIR=/profile NS_UI_AUTH=0 NS_UI_AUTH=profile-final'\n"
        expected = {**self.ambient, "NS_UI_DUMP_DIR": "/caller with spaces", "NS_UI_AUTH": "caller"}
        cli = ("--setenv", "NS_UI_DUMP_DIR=/caller with spaces", "--setenv", "NS_UI_AUTH=caller")
        self.assertEqual(self.records(self.ambient, body, cli), [expected, expected])

    def test_unset_filters_profile_but_preserves_existing_inherited_semantics(self):
        body = "ENV='NS_UI_DUMP_DIR=/profile NS_UI_AUTH=0'\nUNSET='NS_UI_DUMP_DIR NS_UI_AUTH'\n"
        self.assertEqual(self.records(self.ambient, body), [self.ambient, self.ambient])
        # With no inherited value, UNSET must still leave those profile keys absent.
        self.assertEqual(self.records({}, body, label="absent"), [{}, {}])

    def test_missing_and_foreign_namespace_are_not_promoted_to_owned_ui(self):
        for label, ambient in [("missing", {key: "1" for key in self.KEYS[1:]}),
                               ("foreign", {**self.ambient, "NS_UI_DUMP_DIR": "/foreign/UI"})]:
            with self.subTest(label=label):
                for values in self.records(ambient, label=label):
                    self.assertNotEqual(values.get("NS_UI_DUMP_DIR"), self.ui)
                    self.assertEqual(values, ambient)

    def test_unrelated_inherited_selectors_are_not_added_to_receipts(self):
        for values in self.records({**self.ambient, "NS_OBSERVER_NOT_DECLARED": "opposing"}, raw=True):
            self.assertNotIn("NS_OBSERVER_NOT_DECLARED", values)
            self.assertEqual({key: values[key] for key in self.KEYS}, self.ambient)
        # Positive opposition: raw inspection detects an explicitly requested
        # custom token, which the existing wrapper must continue to preserve.
        for values in self.records(self.ambient, cli=("--setenv", "NS_OBSERVER_NOT_DECLARED=explicit"),
                                   label="explicit", raw=True):
            self.assertEqual(values["NS_OBSERVER_NOT_DECLARED"], "explicit")
