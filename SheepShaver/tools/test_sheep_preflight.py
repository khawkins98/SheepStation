"""Offline tests for preflight decisions (#355).

The point of preflight is that a boot which cannot succeed fails in seconds with a remedy,
instead of burning the profile's timeout and then failing its EXPECT. These tests pin that
behaviour without launching anything.

Run: python3 -m unittest test_sheep_preflight  (from SheepShaver/tools/)
"""

import os
import shlex
import shutil
import subprocess
import tempfile
import time
import unittest
from pathlib import Path
from unittest import mock

from sheeplib import preflight
from sheeplib.profiles import ResolvedProfile

PAYLOAD = b"asset-bytes"


class BinaryCheckCase(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        self.addCleanup(self.tmp.cleanup)

    def test_missing_binary_blocks_and_names_the_build_step(self):
        checks = preflight.check_binary(self.root / "SheepShaver", require_fresh=False)
        self.assertEqual(len(checks), 1)
        self.assertTrue(checks[0].blocking)
        self.assertIn("make build", checks[0].remedy)
        self.assertIn("configure", checks[0].remedy,
                      "a fresh clone's real blocker is the unconfigured tree")

    def test_non_executable_binary_blocks(self):
        binary = self.root / "SheepShaver"
        binary.write_bytes(b"\x7fELF")
        binary.chmod(0o644)
        checks = preflight.check_binary(binary, require_fresh=False)
        self.assertTrue(checks[0].blocking)
        self.assertIn("not executable", checks[0].detail)

    def test_present_binary_passes_when_freshness_not_required(self):
        binary = self.root / "SheepShaver"
        binary.write_bytes(b"\x7fELF")
        binary.chmod(0o755)
        checks = preflight.check_binary(binary, require_fresh=False)
        self.assertFalse(any(c.blocking for c in checks))


class ExternalBuildFreshCase(unittest.TestCase):
    def test_external_worktree_uses_its_own_sources(self):
        with tempfile.TemporaryDirectory() as root:
            root = Path(root)
            caller = root / "caller" / "SheepShaver"
            external = root / "external" / "SheepShaver"
            for tree in (caller, external):
                (tree / "tools").mkdir(parents=True)
                (tree / "src" / "Unix").mkdir(parents=True)
                (tree / "src" / "include").mkdir(parents=True)
                (tree / "src" / "Unix" / "configure.ac").write_text("source\n")
            script = caller / "tools" / "check-build-fresh.sh"
            shutil.copy2(preflight.CHECK_BUILD_FRESH, script)
            binary = external / "src" / "Unix" / "SheepShaver"
            binary.write_text("#!/bin/sh\nexit 0\n")
            binary.chmod(0o755)
            caller_header = caller / "src" / "Unix" / "config.h"
            caller_header.write_text("caller generated header\n")
            external_header = external / "src" / "Unix" / "config.h"
            external_header.write_text("external generated header\n")
            now = time.time()
            os.utime(external_header, (now - 20, now - 20))
            os.utime(binary, (now - 10, now - 10))
            os.utime(caller_header, (now, now))
            env = {**os.environ, "NS_SLOT_BINARY": str(binary)}
            fresh = subprocess.run(["bash", str(script)], env=env,
                                   capture_output=True, text=True, timeout=120)
            self.assertEqual(fresh.returncode, 0, fresh.stdout + fresh.stderr)
            self.assertIn("FRESH:", fresh.stdout)

            os.utime(external_header, (now + 10, now + 10))
            stale = subprocess.run(["bash", str(script)], env=env,
                                   capture_output=True, text=True, timeout=120)
            self.assertEqual(stale.returncode, 1, stale.stdout + stale.stderr)
            self.assertIn("EMULATOR SOURCE Unix/config.h", stale.stdout)

            bin_store = root / "bin-store" / "SheepShaver"
            bin_store.parent.mkdir()
            shutil.copy2(binary, bin_store)
            env["NS_SLOT_BINARY"] = str(bin_store)
            unknown = subprocess.run(["bash", str(script)], env=env,
                                     capture_output=True, text=True, timeout=120)
            self.assertEqual(unknown.returncode, 3, unknown.stdout + unknown.stderr)
            self.assertIn("UNMEASURED: external binary", unknown.stdout)
            with mock.patch.object(preflight, "CHECK_BUILD_FRESH", script):
                checks = preflight.check_binary(bin_store)
            self.assertEqual(checks[-1].status, preflight.WARN)
            self.assertIn("UNMEASURED: external binary", checks[-1].detail)


class AssetCheckCase(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        self.repo_assets = self.root / "assets"
        self.user_cfg = self.root / "user.toml"
        self.manifest = self.root / "assets.toml"
        self.manifest.write_text(f"""
version = 1
[defaults]
md5_max_bytes = 1048576
[assets.needed]
role = "a required asset"
filename = "needed.bin"
legacy = ["/nonexistent/needed.bin"]
size = {len(PAYLOAD)}
acquire = "Produce one."
""")
        os.environ.pop("NS_M18_ASSET", None)
        self.addCleanup(self.tmp.cleanup)

    def check(self, names):
        return preflight.check_assets(names, manifest_path=self.manifest,
                                      user_config_path=self.user_cfg,
                                      repo_assets_dir=self.repo_assets)

    def test_missing_asset_blocks_with_a_remedy(self):
        checks, resolved = self.check(["needed"])
        self.assertTrue(checks[0].blocking)
        self.assertEqual(resolved, {})
        self.assertIn("Produce one.", checks[0].remedy)

    def test_present_asset_passes_and_is_returned_for_the_caller(self):
        (self.repo_assets).mkdir(parents=True)
        target = self.repo_assets / "needed.bin"
        target.write_bytes(PAYLOAD)
        checks, resolved = self.check(["needed"])
        self.assertFalse(any(c.blocking for c in checks))
        self.assertEqual(resolved, {"needed": target})

    def test_wrong_size_blocks(self):
        (self.repo_assets).mkdir(parents=True)
        (self.repo_assets / "needed.bin").write_bytes(PAYLOAD + b"more")
        checks, resolved = self.check(["needed"])
        self.assertTrue(checks[0].blocking)
        self.assertEqual(resolved, {})

    def test_missing_optional_asset_warns_but_does_not_block(self):
        """#357: the emulator extracts the Trampoline payload from the configured ROM, so a
        missing staged copy must not be reported as a requirement the user has to satisfy."""
        manifest = self.root / "opt.toml"
        manifest.write_text(f"""
version = 1
[defaults]
md5_max_bytes = 1048576
[assets.maybe]
role = "an optional asset"
filename = "maybe.bin"
optional = true
size = {len(PAYLOAD)}
acquire = "Or don't."
""")
        checks, resolved = preflight.check_assets(["maybe"], manifest_path=manifest,
                                                 user_config_path=self.user_cfg,
                                                 repo_assets_dir=self.repo_assets)
        self.assertFalse(any(c.blocking for c in checks), "optional means never a blocker")
        self.assertEqual(checks[0].status, preflight.WARN)
        self.assertEqual(resolved, {})

    def test_optional_asset_that_IS_present_is_still_identity_checked(self):
        """`optional` means "need not exist", never "not checked" -- a staged copy that is the
        wrong file must still fail, or the guarantee is worthless."""
        manifest = self.root / "opt2.toml"
        manifest.write_text(f"""
version = 1
[defaults]
md5_max_bytes = 1048576
[assets.maybe]
role = "an optional asset"
filename = "maybe.bin"
optional = true
size = {len(PAYLOAD)}
acquire = "Or don't."
""")
        self.repo_assets.mkdir(parents=True, exist_ok=True)
        (self.repo_assets / "maybe.bin").write_bytes(PAYLOAD + b"wrong-size")
        checks, resolved = preflight.check_assets(["maybe"], manifest_path=manifest,
                                                 user_config_path=self.user_cfg,
                                                 repo_assets_dir=self.repo_assets)
        self.assertTrue(checks[0].blocking, "a present-but-wrong optional asset must still fail")
        self.assertEqual(resolved, {})

    def test_empty_asset_list_is_not_an_error(self):
        checks, resolved = self.check([])
        self.assertEqual(checks, [])
        self.assertEqual(resolved, {})

    def test_broken_manifest_blocks_rather_than_silently_passing(self):
        bad = self.root / "bad.toml"
        bad.write_text("nope = = =")
        checks, _ = preflight.check_assets(["needed"], manifest_path=bad,
                                          user_config_path=self.user_cfg,
                                          repo_assets_dir=self.repo_assets)
        self.assertTrue(checks[0].blocking)


class ProfilePreflightCase(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        self.repo_assets = self.root / "assets"
        self.repo_assets.mkdir()
        self.user_cfg = self.root / "user.toml"
        self.manifest = self.root / "assets.toml"
        self.manifest.write_text(f"""
version = 1
[defaults]
md5_max_bytes = 1048576
[assets.elf]
role = "trampoline payload"
filename = "elf.bin"
size = {len(PAYLOAD)}
acquire = "Extract it."
[assets.bootdisk]
role = "boot disk"
filename = "disk.bin"
size = {len(PAYLOAD)}
acquire = "Craft it."
""")
        self.binary = self.root / "SheepShaver"
        self.binary.write_bytes(b"\x7fELF")
        self.binary.chmod(0o755)
        self.addCleanup(self.tmp.cleanup)

    def pf(self, profile):
        return preflight.preflight_profile(
            profile, binary=self.binary, require_fresh=False,
            manifest_path=self.manifest, user_config_path=self.user_cfg,
            repo_assets_dir=self.repo_assets)

    def stage(self, filename):
        (self.repo_assets / filename).write_bytes(PAYLOAD)

    def test_ata_image_is_preflighted_even_though_it_is_a_separate_key(self):
        """The historical failure: a missing NS_M18_ATA_IMAGE is only a WARNING in the
        emulator, so the boot ran the full timeout and then failed EXPECT."""
        self.stage("elf.bin")  # ELF present, boot disk absent
        pf = self.pf(ResolvedProfile(name="p", assets=["elf"], ata_image="bootdisk",
                                     env=["NS_M18_TRAMPOLINE=1"]))
        self.assertFalse(pf.ok)
        self.assertEqual([c.name for c in pf.blockers], ["asset:bootdisk"])

    def test_all_present_passes_and_resolves_both_kinds(self):
        self.stage("elf.bin")
        self.stage("disk.bin")
        pf = self.pf(ResolvedProfile(name="p", assets=["elf"], ata_image="bootdisk"))
        self.assertTrue(pf.ok)
        self.assertEqual(set(pf.resolved), {"elf", "bootdisk"})

    def test_ata_image_not_double_counted_when_also_listed_in_assets(self):
        self.stage("elf.bin")
        self.stage("disk.bin")
        pf = self.pf(ResolvedProfile(name="p", assets=["elf", "bootdisk"],
                                     ata_image="bootdisk"))
        self.assertTrue(pf.ok)
        names = [c.name for c in pf.checks if c.name.startswith("asset:")]
        self.assertEqual(len(names), len(set(names)))

    def test_user_media_can_replace_profile_disk_and_excluded_cd(self):
        self.stage("elf.bin")
        pf = preflight.preflight_profile(
            ResolvedProfile(name="p", assets=["elf"], ata_image="bootdisk"),
            binary=self.binary, require_fresh=False, skip_ata_image=True,
            manifest_path=self.manifest, user_config_path=self.user_cfg,
            repo_assets_dir=self.repo_assets)
        self.assertTrue(pf.ok)
        self.assertEqual(set(pf.resolved), {"elf"})

    def test_profile_declaring_no_assets_warns_but_does_not_block(self):
        pf = self.pf(ResolvedProfile(name="p"))
        self.assertTrue(pf.ok, "a profile with no declared assets must still be bootable")
        self.assertTrue(any(c.status == preflight.WARN for c in pf.checks))


class StaleConfigureCase(unittest.TestCase):
    """`check_configured` mirrors the Makefile.in #1197 guard: Makefile older than Makefile.in,
    configure.ac or m4/*.m4 is a failure with the reconfigure remedy."""

    def setUp(self):
        from sheeplib import readiness
        self.readiness = readiness
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.unix = Path(tmp.name)
        (self.unix / "m4").mkdir()
        self.binary = self.unix / "SheepShaver"
        for name in ("Makefile", "Makefile.in", "configure.ac", "m4/a.m4"):
            (self.unix / name).write_text("x")
            os.utime(self.unix / name, (1000, 1000))
        os.utime(self.unix / "Makefile", (2000, 2000))

    def check(self):
        return self.readiness.check_configured(self.binary, unix_dir=self.unix)

    def test_fresh_configure_passes(self):
        self.assertEqual(self.check().status, "ok")

    def test_newer_input_fails_with_remedy(self):
        for name in ("Makefile.in", "configure.ac", "m4/a.m4"):
            with self.subTest(name=name):
                os.utime(self.unix / name, (3000, 3000))
                try:
                    ch = self.check()
                    self.assertEqual(ch.status, "fail")
                    self.assertIn(Path(name).name, ch.detail)
                    self.assertIn("config.status --config", ch.detail)
                    self.assertIn("rm -rf obj && NO_CONFIGURE=1 ./autogen.sh", ch.remedy)
                finally:
                    # Reset even when an assertion fails, so one failing input cannot make the
                    # later subtests fail for the wrong reason.
                    os.utime(self.unix / name, (1000, 1000))

    def test_comparison_is_whole_seconds_like_make_381(self):
        # /usr/bin/make 3.81 compares at one-second resolution: an input newer by less than a
        # second is up to date to make, so doctor must not call it stale; one second newer is.
        base = 1_700_000_000_000_000_000
        os.utime(self.unix / "Makefile", ns=(base, base))
        os.utime(self.unix / "Makefile.in", ns=(base + 999_999_999, base + 999_999_999))
        self.assertEqual(self.check().status, "ok")
        os.utime(self.unix / "Makefile.in", ns=(base + 1_000_000_000, base + 1_000_000_000))
        self.assertEqual(self.check().status, "fail")

    def test_equal_mtime_is_not_stale(self):
        os.utime(self.unix / "Makefile.in", (2000, 2000))  # make rebuilds only on strictly newer
        self.assertEqual(self.check().status, "ok")

    def test_missing_inputs_do_not_crash(self):
        (self.unix / "configure.ac").unlink()
        self.assertEqual(self.check().status, "ok")

    def test_missing_makefile_is_not_configured(self):
        (self.unix / "Makefile").unlink()
        ch = self.check()
        self.assertEqual(ch.status, "fail")
        self.assertIn("not configured", ch.detail)


class CompileCacheCase(unittest.TestCase):
    """`sheep doctor` says whether fresh worktrees share compiled objects (tools/ns-ccache)."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        self.addCleanup(self.tmp.cleanup)
        self.bin = self.root / "bin"
        self.bin.mkdir()
        # A stub ccache that reports the environment the launcher gave it, then runs the compiler.
        stub = self.bin / "ccache"
        stub.write_text("#!/bin/sh\n"
                        "echo \"basedir=$CCACHE_BASEDIR nohashdir=${CCACHE_NOHASHDIR-unset} "
                        "hashdir=${CCACHE_HASHDIR-unset}\"\n"
                        "case \"$1\" in -k) echo /shared/cache; exit 0;; esac\n"
                        "exec \"$@\"\n")
        stub.chmod(0o755)

    def makefile(self, cc, cxx):
        path = self.root / f"Makefile.{len(list(self.root.glob('Makefile*')))}"
        path.write_text(f"SHELL = /bin/sh\nCC = {cc}\nCXX = {cxx}\nCFLAGS = -g -O2\n")
        return path

    def check(self, makefile, with_ccache=True):
        from sheeplib import readiness
        path = str(self.bin) + os.pathsep + "/usr/bin:/bin" if with_ccache else "/usr/bin:/bin"
        old = os.environ["PATH"]
        os.environ["PATH"] = path
        try:
            return readiness.check_compile_cache(makefile)
        finally:
            os.environ["PATH"] = old

    def test_launcher_from_this_checkout_is_ok(self):
        from sheeplib import readiness
        launcher = shlex.quote(str(readiness.NS_CCACHE))
        ch = self.check(self.makefile(f"{launcher} gcc -std=gnu23", f"{launcher} g++"))
        self.assertEqual(ch.status, preflight.OK, ch.detail)
        self.assertIn("/shared/cache", ch.detail)
        self.assertFalse(ch.blocking)

    def test_quoted_launcher_with_spaces_in_checkout_path_is_ok(self):
        from sheeplib import readiness
        spaced = self.root / "Application Support" / "checkout" / "SheepShaver" / "tools" / "ns-ccache"
        spaced.parent.mkdir(parents=True)
        spaced.write_text("#!/bin/sh\n")
        launcher = shlex.quote(str(spaced))
        with mock.patch.object(readiness, "NS_CCACHE", spaced):
            ch = self.check(self.makefile(f"{launcher} gcc -std=gnu23", f"{launcher} g++"))
        self.assertEqual(ch.status, preflight.OK, ch.detail)
        self.assertIn("/shared/cache", ch.detail)

    def test_plain_ccache_is_named_as_not_shared(self):
        ch = self.check(self.makefile("ccache gcc -std=gnu23", "ccache g++"))
        self.assertEqual(ch.status, preflight.WARN)
        self.assertIn("NOT shared", ch.detail)
        self.assertIn("ns-ccache", ch.remedy)

    def test_uncached_missing_ccache_and_unconfigured_warn_never_fail(self):
        cases = ((self.makefile("gcc -std=gnu23", "g++"), True, "not cached"),
                 (self.makefile("ccache gcc", "ccache g++"), False, "not installed"),
                 (self.root / "absent-Makefile", True, "not configured"))
        for makefile, with_ccache, want in cases:
            with self.subTest(want=want):
                ch = self.check(makefile, with_ccache=with_ccache)
                self.assertEqual(ch.status, preflight.WARN)
                self.assertIn(want, ch.detail)
                self.assertIn("ns-ccache", ch.remedy)

    def test_another_checkouts_launcher_is_flagged(self):
        other = shlex.quote(str(self.root / "other-checkout/SheepShaver/tools/ns-ccache"))
        ch = self.check(self.makefile(f"{other} gcc", f"{other} g++"))
        self.assertEqual(ch.status, preflight.WARN)
        self.assertIn("another checkout", ch.detail)

    def test_launcher_sets_this_checkouts_base_dir_and_drops_hash_dir(self):
        import subprocess
        from sheeplib import readiness
        repo_root = readiness.TOOLS_DIR.parent.parent.resolve()
        env = {**os.environ, "PATH": str(self.bin) + os.pathsep + os.environ["PATH"],
               "CCACHE_BASEDIR": "/some/other/checkout"}
        env.pop("NS_CCACHE_HASHDIR", None)
        out = subprocess.run([str(readiness.NS_CCACHE), "true"], env=env, text=True,
                             capture_output=True, check=True, timeout=120).stdout
        self.assertEqual(out.strip(), f"basedir={repo_root} nohashdir=1 hashdir=unset")
        env["NS_CCACHE_HASHDIR"] = "1"
        out = subprocess.run([str(readiness.NS_CCACHE), "true"], env=env, text=True,
                             capture_output=True, check=True, timeout=120).stdout
        self.assertEqual(out.strip(), f"basedir={repo_root} nohashdir=unset hashdir=1")

    def test_launcher_without_ccache_runs_the_compiler_directly(self):
        import subprocess
        from sheeplib import readiness
        env = {**os.environ, "PATH": "/usr/bin:/bin"}
        result = subprocess.run([str(readiness.NS_CCACHE), "sh", "-c", "echo direct"], env=env,
                                text=True, capture_output=True, timeout=120)
        self.assertEqual((result.returncode, result.stdout), (0, "direct\n"))


if __name__ == "__main__":
    unittest.main()
