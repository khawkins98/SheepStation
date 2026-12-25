"""Offline tests for the sheep asset resolver (#355).

No emulator, no GUI, no real assets — everything runs against temp files, so this is
CI-able. Run: python3 -m unittest test_sheep_assets  (from SheepShaver/tools/)
"""

import hashlib
import os
import struct
import tempfile
import unittest
from pathlib import Path
from unittest import mock

import sys as _ns_sys; from pathlib import Path as _NsPath; _ns_tools = str(_NsPath(__file__).resolve().parents[1]); _ns_tools in _ns_sys.path or _ns_sys.path.insert(0, _ns_tools)
from sheeplib import assets


def write(path: Path, data: bytes) -> Path:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)
    return path


PAYLOAD = b"the-real-asset"
PAYLOAD_MD5 = hashlib.md5(PAYLOAD).hexdigest()


def manifest_text(md5_max: int = 1 << 20, *, legacy: str = "/nonexistent/legacy.bin") -> str:
    return f"""
version = 1

[defaults]
md5_max_bytes = {md5_max}

[assets.thing]
role = "a test asset"
filename = "thing.bin"
env = ["SHEEP_TEST_THING", "SHEEP_TEST_THING_ALT"]
legacy = ["{legacy}"]
size = {len(PAYLOAD)}
md5 = "{PAYLOAD_MD5}"
acquire = "Make one with printf."

[assets.sizeless]
role = "an asset with no declared identity"
filename = "sizeless.bin"
"""


class ResolverCase(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        self.manifest = write(self.root / "assets.toml", manifest_text().encode())
        self.repo_assets = self.root / "repo-assets"
        self.user_cfg = self.root / "user.toml"
        # Make sure a stray real env var cannot leak into these tests.
        for var in ("SHEEP_TEST_THING", "SHEEP_TEST_THING_ALT", assets.IGNORE_STAGED_ENV):
            os.environ.pop(var, None)
        self.addCleanup(self.tmp.cleanup)

    def resolve(self, name="thing", **kw):
        return assets.resolve_all([name], manifest_path=self.manifest,
                                  user_config_path=self.user_cfg,
                                  repo_assets_dir=self.repo_assets, **kw)[name]

    # ── precedence ──────────────────────────────────────────────────────────────────

    def test_env_wins_over_everything(self):
        env_copy = write(self.root / "from-env.bin", PAYLOAD)
        write(self.repo_assets / "thing.bin", PAYLOAD)
        os.environ["SHEEP_TEST_THING"] = str(env_copy)
        self.addCleanup(os.environ.pop, "SHEEP_TEST_THING", None)
        res = self.resolve()
        self.assertTrue(res.ok, res.problems)
        self.assertEqual(res.path, env_copy)
        self.assertEqual(res.source, assets.SOURCE_ENV)

    def test_env_list_order_is_honoured(self):
        """The first declared env var wins — for trampoline-elf that is the emulator's own
        NS_M18_ASSET, which is genuinely the file the emulator will load."""
        first = write(self.root / "first.bin", PAYLOAD)
        second = write(self.root / "second.bin", PAYLOAD)
        os.environ["SHEEP_TEST_THING"] = str(first)
        os.environ["SHEEP_TEST_THING_ALT"] = str(second)
        self.addCleanup(os.environ.pop, "SHEEP_TEST_THING", None)
        self.addCleanup(os.environ.pop, "SHEEP_TEST_THING_ALT", None)
        self.assertEqual(self.resolve().path, first)

    def test_repo_assets_beats_user_config_and_legacy(self):
        repo_copy = write(self.repo_assets / "thing.bin", PAYLOAD)
        legacy_copy = write(self.root / "legacy.bin", PAYLOAD)
        write(self.user_cfg, f'[paths]\nthing = "{legacy_copy}"\n'.encode())
        res = self.resolve()
        self.assertEqual(res.path, repo_copy)
        self.assertEqual(res.source, assets.SOURCE_REPO)

    def test_user_config_beats_legacy(self):
        user_copy = write(self.root / "user-copy.bin", PAYLOAD)
        legacy_copy = write(self.root / "legacy-real.bin", PAYLOAD)
        manifest = write(self.root / "m2.toml",
                         manifest_text(legacy=str(legacy_copy)).encode())
        write(self.user_cfg, f'[paths]\nthing = "{user_copy}"\n'.encode())
        res = assets.resolve_all(["thing"], manifest_path=manifest,
                                 user_config_path=self.user_cfg,
                                 repo_assets_dir=self.repo_assets)["thing"]
        self.assertEqual(res.path, user_copy)
        self.assertEqual(res.source, assets.SOURCE_USER_CONFIG)

    def test_legacy_path_still_resolves(self):
        """The whole point of keeping `legacy`: no existing recipe or muscle memory breaks."""
        legacy_copy = write(self.root / "legacy-real.bin", PAYLOAD)
        manifest = write(self.root / "m3.toml",
                         manifest_text(legacy=str(legacy_copy)).encode())
        res = assets.resolve_all(["thing"], manifest_path=manifest,
                                 user_config_path=self.user_cfg,
                                 repo_assets_dir=self.repo_assets)["thing"]
        self.assertEqual(res.path, legacy_copy)
        self.assertEqual(res.source, assets.SOURCE_LEGACY)

    # ── identity ────────────────────────────────────────────────────────────────────

    def test_size_mismatch_is_a_problem(self):
        write(self.repo_assets / "thing.bin", PAYLOAD + b"extra")
        res = self.resolve()
        self.assertTrue(res.found)
        self.assertFalse(res.ok)
        self.assertIn("size is", res.problems[0])
        # A size mismatch already proves the wrong file; we do not also spend time hashing.
        self.assertFalse(res.md5_checked)

    def test_md5_mismatch_is_a_problem(self):
        write(self.repo_assets / "thing.bin", b"wrong-content")  # same length as PAYLOAD? no
        # Force equal size so the size check passes and the hash is what catches it.
        same_size = b"x" * len(PAYLOAD)
        write(self.repo_assets / "thing.bin", same_size)
        res = self.resolve()
        self.assertTrue(res.found)
        self.assertFalse(res.ok)
        self.assertTrue(res.md5_checked)
        self.assertIn("md5 is", res.problems[0])

    def test_md5_skipped_above_threshold_but_forced_by_deep(self):
        manifest = write(self.root / "small.toml", manifest_text(md5_max=1).encode())
        write(self.repo_assets / "thing.bin", b"x" * len(PAYLOAD))
        shallow = assets.resolve_all(["thing"], manifest_path=manifest,
                                     user_config_path=self.user_cfg,
                                     repo_assets_dir=self.repo_assets)["thing"]
        self.assertFalse(shallow.md5_checked)
        self.assertTrue(shallow.ok, "a skipped hash must not be reported as a failure")

        deep = assets.resolve_all(["thing"], manifest_path=manifest, deep=True,
                                  user_config_path=self.user_cfg,
                                  repo_assets_dir=self.repo_assets)["thing"]
        self.assertTrue(deep.md5_checked)
        self.assertFalse(deep.ok)

    def test_asset_without_declared_identity_is_ok_when_present(self):
        write(self.repo_assets / "sizeless.bin", b"anything")
        res = self.resolve("sizeless")
        self.assertTrue(res.ok)
        self.assertFalse(res.md5_checked)

    # ── not found / remedies ────────────────────────────────────────────────────────

    def test_missing_asset_reports_where_it_looked_and_how_to_get_it(self):
        res = self.resolve()
        self.assertFalse(res.found)
        remedy = res.describe_remedy()
        self.assertIn("NOT FOUND", remedy)
        self.assertIn("SHEEP_TEST_THING", remedy)      # every env var it consulted
        self.assertIn("thing.bin", remedy)             # the staging filename
        self.assertIn("printf", remedy)                # the acquire instructions
        self.assertIn("/nonexistent/legacy.bin", remedy)

    def test_wrong_file_remedy_says_fix_the_file_not_the_guard(self):
        write(self.repo_assets / "thing.bin", PAYLOAD + b"!")
        remedy = self.resolve().describe_remedy()
        self.assertIn("WRONG FILE", remedy)
        self.assertIn("S2B-ROM-MISMATCH", remedy)

    def test_env_set_but_missing_is_an_error_not_a_fallthrough(self):
        """An explicit override must never be silently replaced by a fallback.

        For trampoline-elf the first env var is NS_M18_ASSET, which the EMULATOR reads
        (trampoline_loader.h:37). If it is set and the file is missing, the boot hard-fails on
        that exact path -- so reporting a legacy copy as "ok" would make doctor disagree with
        reality. Regression test for a bug in this resolver, found 2026-07-25.
        """
        legacy_copy = write(self.root / "legacy-real.bin", PAYLOAD)
        manifest = write(self.root / "m4.toml",
                         manifest_text(legacy=str(legacy_copy)).encode())
        write(self.repo_assets / "thing.bin", PAYLOAD)   # a perfectly good fallback exists
        os.environ["SHEEP_TEST_THING"] = str(self.root / "does-not-exist.bin")
        self.addCleanup(os.environ.pop, "SHEEP_TEST_THING", None)

        res = assets.resolve_all(["thing"], manifest_path=manifest,
                                 user_config_path=self.user_cfg,
                                 repo_assets_dir=self.repo_assets)["thing"]
        self.assertFalse(res.ok, "a set-but-missing env override must not resolve as ok")
        self.assertIsNone(res.path, "must not silently fall back to the repo/legacy copy")
        self.assertIn("SHEEP_TEST_THING", res.problems[0])
        self.assertIn("SHEEP_TEST_THING", res.describe_remedy())

    def test_empty_env_var_is_ignored_not_treated_as_an_override(self):
        """FOO= (empty) is 'unset' by every convention in this tree, so it must fall through."""
        repo_copy = write(self.repo_assets / "thing.bin", PAYLOAD)
        os.environ["SHEEP_TEST_THING"] = ""
        self.addCleanup(os.environ.pop, "SHEEP_TEST_THING", None)
        res = self.resolve()
        self.assertTrue(res.ok)
        self.assertEqual(res.path, repo_copy)

    def test_unknown_asset_name_raises(self):
        with self.assertRaises(assets.ManifestError):
            assets.resolve_all(["no-such-asset"], manifest_path=self.manifest,
                               user_config_path=self.user_cfg,
                               repo_assets_dir=self.repo_assets)

    # ── manifest errors ─────────────────────────────────────────────────────────────

    def test_missing_manifest_raises(self):
        with self.assertRaises(assets.ManifestError):
            assets.load_manifest(self.root / "nope.toml")

    def test_invalid_toml_raises(self):
        bad = write(self.root / "bad.toml", b"this is not = = toml")
        with self.assertRaises(assets.ManifestError):
            assets.load_manifest(bad)

    def test_manifest_with_no_assets_raises(self):
        empty = write(self.root / "empty.toml", b"version = 1\n")
        with self.assertRaises(assets.ManifestError):
            assets.load_manifest(empty)

    def test_missing_user_config_is_not_an_error(self):
        self.assertEqual(assets.load_user_paths(self.root / "absent.toml"), {})


ROM_ENV = "SHEEP_TEST_ROM_922"
ISO_ENV = "SHEEP_TEST_ISO_922"


def derived_manifest_text(rom: bytes, *, rom_name: str = "rom-newworld-922",
                          derive_from: str = "iso-922") -> str:
    """A manifest whose ROM declares `derive_from`. The asset NAME must be one rom_media admits
    for automatic selection, so the derived tests use the real logical names."""
    return f"""
version = 1

[defaults]
md5_max_bytes = 1048576

[assets.{rom_name}]
role = "test ROM derived from installer media"
filename = "rom-922.rom"
env = ["{ROM_ENV}"]
legacy = ["/nonexistent/legacy-rom-922.rom"]
size = {len(rom)}
md5 = "{hashlib.md5(rom).hexdigest()}"
derive_from = "{derive_from}"
acquire = "Extract it from the installer."

[assets.iso-922]
role = "test installer"
filename = "iso-922.iso"
env = ["{ISO_ENV}"]
acquire = "Bring your own."
"""


class DerivedRomCase(unittest.TestCase):
    """#2527: rom-newworld-922 resolves from the ROM cache or the 9.2.2 installer when no copy
    is staged, so `make e2e` needs one user asset. Synthetic HFS media, no Apple bytes."""

    def setUp(self):
        import test_sheep_hfs as classic
        from sheeplib import rom_media
        self.classic, self.rom_media = classic, rom_media
        self.rom = classic.ROM_DATA
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.manifest = write(self.root / "assets.toml", derived_manifest_text(self.rom).encode())
        self.repo_assets = self.root / "repo-assets"
        self.user_cfg = self.root / "user.toml"
        self.cache = self.root / "cache"
        for var in (ROM_ENV, ISO_ENV, assets.IGNORE_STAGED_ENV, assets.ROM_CACHE_ENV):
            self.addCleanup(self._restore, var, os.environ.pop(var, None))
        os.environ[assets.ROM_CACHE_ENV] = str(self.cache)
        # rom_media checks the extracted identity against the DEFAULT manifest; point it at
        # this test's manifest so the synthetic ROM is the admitted rom-newworld-922.
        real_load = assets.load_manifest
        patch = mock.patch.object(assets, "load_manifest",
                                  side_effect=lambda path=None: real_load(path or self.manifest))
        patch.start()
        self.addCleanup(patch.stop)

    @staticmethod
    def _restore(var, value):
        if value is None:
            os.environ.pop(var, None)
        else:
            os.environ[var] = value

    def installer(self, data: bytes | None = None) -> Path:
        if data is None:
            image = bytearray(self.classic.synthetic_hfs())
            struct.pack_into(">I", image, 1024 + 92, self.classic.SYSTEM_FOLDER_CNID)
            data = bytes(image)
        iso = write(self.root / "media" / "installer.iso", data)
        os.environ[ISO_ENV] = str(iso)
        return iso

    def cached(self, data: bytes | None = None, name: str | None = None) -> Path:
        data = self.rom if data is None else data
        return write(self.cache / f"{name or hashlib.sha256(data).hexdigest()}.rom", data)

    def resolve(self, **kw):
        return assets.resolve_all(["rom-newworld-922"], manifest_path=self.manifest,
                                  user_config_path=self.user_cfg,
                                  repo_assets_dir=self.repo_assets, **kw)["rom-newworld-922"]

    def test_rom_cache_hit_needs_no_installer(self):
        entry = self.cached()
        res = self.resolve()
        self.assertTrue(res.ok, res.problems)
        self.assertEqual(res.path, entry)
        self.assertEqual(res.source, assets.SOURCE_ROM_CACHE)
        self.assertTrue(res.md5_checked)

    def test_cache_entries_that_are_not_this_rom_are_skipped(self):
        self.cached(b"x" * 512)                                   # other ROM / junk entry
        self.cached(name="0" * 64)                                # name does not match bytes
        (self.cache / f"{hashlib.sha256(self.rom).hexdigest()}.rom").symlink_to(
            self.cached(name="f" * 64))                           # symlink, never trusted
        res = self.resolve()
        self.assertFalse(res.found)

    def test_installer_extraction_populates_the_cache(self):
        iso = self.installer()
        before = iso.read_bytes()
        res = self.resolve()
        self.assertTrue(res.ok, res.problems)
        self.assertEqual(res.source, assets.SOURCE_DERIVED_PREFIX + "iso-922")
        self.assertEqual(res.path.parent.resolve(), self.cache.resolve())
        self.assertEqual(res.path.read_bytes(), self.rom)
        self.assertEqual(iso.read_bytes(), before, "extraction must never write the installer")
        # Second resolution is a cache hit, not a second extraction.
        os.environ.pop(ISO_ENV)
        again = self.resolve()
        self.assertEqual(again.source, assets.SOURCE_ROM_CACHE)
        self.assertEqual(again.path.resolve(), res.path.resolve())
        # Re-measured evidence (sheeplib.baseline) compares this, so both passes must agree.
        self.assertEqual(res.stable_source, again.stable_source)

    def test_staged_copy_and_env_override_beat_cache_and_installer(self):
        self.installer()
        self.cached()
        staged = write(self.repo_assets / "rom-922.rom", self.rom)
        res = self.resolve()
        self.assertEqual((res.path, res.source), (staged, assets.SOURCE_REPO))
        env_copy = write(self.root / "env.rom", self.rom)
        os.environ[ROM_ENV] = str(env_copy)
        res = self.resolve()
        self.assertEqual((res.path, res.source), (env_copy, assets.SOURCE_ENV))

    def test_env_set_but_missing_is_not_replaced_by_a_derived_rom(self):
        self.installer()
        self.cached()
        os.environ[ROM_ENV] = str(self.root / "gone.rom")
        res = self.resolve()
        self.assertIsNone(res.path)
        self.assertIn(ROM_ENV, res.problems[0])

    def test_ignore_staged_rehearses_a_fresh_clone_but_env_still_wins(self):
        self.installer()
        write(self.repo_assets / "rom-922.rom", self.rom)
        os.environ[assets.IGNORE_STAGED_ENV] = "iso-921, rom-newworld-922"
        res = self.resolve()
        self.assertEqual(res.source, assets.SOURCE_DERIVED_PREFIX + "iso-922")
        self.assertIn("skipped", assets.Resolution(spec=res.spec).describe_remedy())
        env_copy = write(self.root / "env.rom", self.rom)
        os.environ[ROM_ENV] = str(env_copy)
        self.assertEqual(self.resolve().source, assets.SOURCE_ENV)

    def test_nothing_resolvable_names_the_installer_as_the_remedy(self):
        res = self.resolve()
        self.assertFalse(res.found)
        remedy = res.describe_remedy()
        self.assertIn("iso-922", res.problems[0])
        self.assertIn("ROM cache", remedy)
        self.assertIn("make iso-922 resolvable", remedy)

    def test_wrong_installer_is_a_clear_extraction_problem(self):
        self.installer(b"\0" * (64 * 512))
        res = self.resolve()
        self.assertFalse(res.found)
        self.assertIn("extraction from iso-922", res.problems[0])
        self.assertFalse(any(self.cache.glob("*.rom")) if self.cache.exists() else False)

    def test_a_different_admitted_rom_on_the_medium_is_refused(self):
        """The medium's ROM matches rom-newworld (v02.27) in this manifest, not 922: the
        resolver must not hand a v02.27 image to a profile that asked for v02.28."""
        other = derived_manifest_text(b"not-the-media-rom") + f"""
[assets.rom-newworld]
role = "other admitted family"
filename = "rom-901.rom"
size = {len(self.rom)}
md5 = "{hashlib.md5(self.rom).hexdigest()}"
acquire = "n/a"
"""
        write(self.manifest, other.encode())
        self.installer()
        res = self.resolve()
        self.assertFalse(res.found)
        self.assertIn("extraction from iso-922", res.problems[0])

    def test_unknown_tier_is_a_manifest_error(self):
        bad = write(self.root / "tier.toml",
                    derived_manifest_text(self.rom).replace(
                        'derive_from = "iso-922"', 'derive_from = "iso-922"\ntier = "gold"').encode())
        with self.assertRaises(assets.ManifestError):
            assets.load_manifest(bad)

    def test_derive_from_must_name_a_declared_asset(self):
        bad = write(self.root / "bad.toml",
                    derived_manifest_text(self.rom, derive_from="iso-nope").encode())
        with self.assertRaises(assets.ManifestError):
            assets.load_manifest(bad)


class RealManifestCase(unittest.TestCase):
    """Checks on the committed assets.toml itself — no asset files needed."""

    def test_rom_922_derives_from_the_922_installer(self):
        """#2527: one user asset for `make e2e`."""
        specs, _ = assets.load_manifest()
        self.assertEqual(specs["rom-newworld-922"].derive_from, "iso-922")

    def test_rom_cache_default_matches_rom_media(self):
        from sheeplib import rom_media
        self.assertEqual(assets.DEFAULT_ROM_CACHE, rom_media.DEFAULT_CACHE)

    def test_no_search_default_names_a_personal_home(self):
        """Search defaults may use ~ or /Users/Shared, never one person's home (#2527)."""
        import re
        specs, _ = assets.load_manifest()
        for name, spec in specs.items():
            for cand in spec.legacy:
                with self.subTest(asset=name, path=cand):
                    self.assertIsNone(re.match(r"^/Users/(?!Shared/)", cand))

    def setUp(self):
        self.specs, self.md5_max = assets.load_manifest()

    def test_committed_manifest_parses(self):
        self.assertGreater(len(self.specs), 0)
        self.assertGreater(self.md5_max, 0)

    def test_every_asset_declares_role_filename_and_acquire(self):
        for name, spec in self.specs.items():
            with self.subTest(asset=name):
                self.assertTrue(spec.role, "role is what doctor prints to explain the asset")
                self.assertTrue(spec.filename, "filename is the staging name under assets/")
                self.assertTrue(spec.acquire, "a missing asset must say how to get one")

    def test_trampoline_elf_consults_the_emulators_own_env_var_first(self):
        """NS_M18_ASSET is read by trampoline_loader.h, so if it is set that IS the file the
        emulator loads — the resolver must agree rather than report some other copy."""
        self.assertEqual(self.specs["trampoline-elf"].env[0], "NS_M18_ASSET")

    def test_md5_declared_for_the_small_identity_critical_assets(self):
        for name in ("rom-newworld", "rom-oldworld", "trampoline-elf"):
            with self.subTest(asset=name):
                spec = self.specs[name]
                self.assertTrue(spec.md5, "identity guard needs a hash for this one")
                self.assertLessEqual(spec.size, self.md5_max,
                                     "declared md5 would never be checked by default")

    def test_disc_macbench5_is_optional_advanced_sector_aligned(self):
        spec = self.specs["disc-macbench5"]
        self.assertTrue(spec.optional)
        self.assertEqual(spec.tier, assets.TIER_ADVANCED)
        self.assertEqual(spec.filename, "MacBench5.toast")
        self.assertEqual(spec.env, ("NS_SHEEP_DISC_MACBENCH5",))
        self.assertEqual(spec.size, 356247552)
        self.assertEqual(spec.size % 2048, 0)
        self.assertEqual(spec.md5, "4a43342c512e6985ae58ec21278b6327")
        self.assertFalse(assets.gates_supported_path(spec))


class SizeCandidateSearch(unittest.TestCase):
    """#2532: `sheep setup`'s search is one bounded walk, not an unbounded rglob per asset."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        self.a = assets.AssetSpec(name="a", size=5)
        self.b = assets.AssetSpec(name="b", size=7)

    def tearDown(self):
        self.tmp.cleanup()

    def test_one_walk_serves_every_wanted_size(self):
        write(self.root / "x" / "five.bin", b"12345")
        write(self.root / "seven.bin", b"1234567")
        write(self.root / "other.bin", b"123")
        hits, truncated = assets.find_size_candidates([self.a, self.b], [self.root])
        self.assertFalse(truncated)
        self.assertEqual(hits["a"], [self.root / "x" / "five.bin"])
        self.assertEqual(hits["b"], [self.root / "seven.bin"])

    def test_depth_bound_and_skipped_directories(self):
        write(self.root / "1" / "2" / "ok.bin", b"12345")
        write(self.root / "1" / "2" / "3" / "4" / "deep.bin", b"12345")
        write(self.root / ".venv" / "hidden.bin", b"12345")
        write(self.root / "node_modules" / "dep.bin", b"12345")
        hits, _ = assets.find_size_candidates([self.a], [self.root], max_depth=2)
        self.assertEqual(hits["a"], [self.root / "1" / "2" / "ok.bin"])

    def test_absent_dir_is_skipped_silently_and_progress_names_searched_dirs(self):
        messages = []
        hits, truncated = assets.find_size_candidates(
            [self.a], [self.root / "missing", self.root], progress=messages.append)
        self.assertEqual(hits, {"a": []})
        self.assertFalse(truncated)
        self.assertEqual(len(messages), 1)
        self.assertIn(str(self.root), messages[0])
        self.assertNotIn("missing", messages[0])

    def test_budget_stops_the_walk_and_reports_truncation(self):
        write(self.root / "d" / "five.bin", b"12345")
        ticks = iter([0.0] + [100.0] * 50)
        hits, truncated = assets.find_size_candidates(
            [self.a], [self.root], budget_s=1.0, clock=lambda: next(ticks))
        self.assertTrue(truncated)
        self.assertEqual(hits["a"], [])

    def test_per_asset_cap_and_unsized_specs(self):
        for i in range(5):
            write(self.root / f"f{i}.bin", b"12345")
        unsized = assets.AssetSpec(name="u")
        hits, _ = assets.find_size_candidates([self.a, unsized], [self.root], per_asset=3)
        self.assertEqual(len(hits["a"]), 3)
        self.assertEqual(hits["u"], [])

    def test_supported_predicate_matches_the_manifest_tiers(self):
        specs, _ = assets.load_manifest()
        supported = sorted(n for n, s in specs.items() if assets.gates_supported_path(s))
        self.assertEqual(supported, ["iso-922", "rom-newworld-922"])
        self.assertFalse(assets.gates_supported_path(
            assets.AssetSpec(name="x", tier=assets.TIER_SUPPORTED, optional=True)))

    def test_override_assets_admitted_only_via_explicit_env(self):
        primary = b"PRIMARY_ROM_BYTES"
        sibling = b"SIBLING_ROM_BYTES_1021"
        manifest = write(self.root / "override.toml", f"""
version = 1
[defaults]
md5_max_bytes = 1048576

[assets.rom-primary]
filename = "primary.rom"
env = ["SHEEP_TEST_OVERRIDE_PRIMARY"]
size = {len(primary)}
md5 = "{hashlib.md5(primary).hexdigest()}"
override_assets = ["rom-sibling"]

[assets.rom-sibling]
filename = "sibling.rom"
size = {len(sibling)}
md5 = "{hashlib.md5(sibling).hexdigest()}"
""".encode())
        repo_assets = self.root / "repo-assets"
        user_cfg = self.root / "user.toml"
        sib_file = write(self.root / "sibling.rom", sibling)
        prev = os.environ.pop("SHEEP_TEST_OVERRIDE_PRIMARY", None)
        try:
            # Explicit env override accepts declared sibling identity cleanly.
            os.environ["SHEEP_TEST_OVERRIDE_PRIMARY"] = str(sib_file)
            res = assets.resolve_all(["rom-primary"], manifest_path=manifest,
                                     user_config_path=user_cfg, repo_assets_dir=repo_assets)["rom-primary"]
            self.assertTrue(res.ok)
            self.assertEqual(res.source, assets.SOURCE_ENV)
            self.assertEqual(res.path, sib_file)

            # Staged file with sibling bytes is NOT accepted without explicit env.
            os.environ.pop("SHEEP_TEST_OVERRIDE_PRIMARY", None)
            write(repo_assets / "primary.rom", sibling)
            res2 = assets.resolve_all(["rom-primary"], manifest_path=manifest,
                                      user_config_path=user_cfg, repo_assets_dir=repo_assets)["rom-primary"]
            self.assertFalse(res2.ok)
            self.assertEqual(res2.source, assets.SOURCE_REPO)
        finally:
            if prev is None:
                os.environ.pop("SHEEP_TEST_OVERRIDE_PRIMARY", None)
            else:
                os.environ["SHEEP_TEST_OVERRIDE_PRIMARY"] = prev

        bad_manifest = write(self.root / "bad_override.toml", b"""
version = 1
[assets.rom-primary]
override_assets = ["rom-does-not-exist"]
""")
        with self.assertRaises(assets.ManifestError):
            assets.load_manifest(bad_manifest)


if __name__ == "__main__":
    unittest.main()
