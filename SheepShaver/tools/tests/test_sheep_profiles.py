"""Offline tests for boot-profile resolution and inheritance (#355).

These exercise the REAL committed profiles through the real ss-slot-boot.sh
(--print-resolved needs no built binary), so they are also a drift guard: if someone adds a
profile with a bad parent, a cycle, or an asset name that is not declared in assets.toml,
these fail.

Run: python3 -m unittest test_sheep_profiles  (from SheepShaver/tools/)
"""

import re
import subprocess
import tempfile
import unittest
from pathlib import Path

import sys as _ns_sys; from pathlib import Path as _NsPath
for _sub in (_NsPath(__file__).resolve().parents[1], _NsPath(__file__).resolve().parents[1] / "core"):
    if str(_sub) not in _ns_sys.path:
        _ns_sys.path.insert(0, str(_sub))
from sheeplib import assets, profiles
from source_audit import SourceAuditCase, read_source

TOOLS = Path(__file__).resolve().parents[1]
MATCHED_PRODUCT_PROFILES = {
    f"newworld-{topology}-product-{family}": asset
    for topology in ("native", "legacy")
    for family, asset in (("v0224", "rom-newworld-921"),
                          ("v0227", "rom-newworld"), ("v0228", "rom-newworld-922"))
}


class CommittedProfilesCase(unittest.TestCase):
    def test_audio_system_matches_922_workload_without_weakening_lifecycle(self):
        parent = profiles.resolve_profile("newworld-e2e")
        audio = profiles.resolve_profile("newworld-audio")
        old_system = "[SYSV] osVersion=0x0921"
        actual_system = "[SYSV] osVersion=0x0922"
        self.assertIn(old_system, parent.expect.split(";;"))
        self.assertEqual(audio.expect, parent.expect.replace(old_system, actual_system))
        # Pin the negative as well: accepting either System would hide another
        # wrong-medium launch rather than repair the audio runner's contract.
        self.assertIn(actual_system, audio.expect.split(";;"))
        self.assertNotIn(old_system, audio.expect)
        self.assertEqual(audio.assets, parent.assets)  # same v02.27 ROM, not v02.28
        self.assertEqual(audio.timeout, parent.timeout)
        self.assertEqual(audio.env_map, {**parent.env_map, "SDL_AUDIODRIVER": "disk"})

    def test_native_installer_profiles_omit_retired_nk_window_split(self):
        # #2871 Phase C: Routed Memory and NS_M18_NK_WINDOW_SPLIT are retired; Coherent
        # Memory (XLATE) serves blue's pages directly on every NewWorld profile.
        for name in ("newworld-native-atapi-921", "newworld-native-atapi-922",
                     "newworld-native-atapi-922-v0228"):
            with self.subTest(profile=name):
                env = profiles.resolve_profile(name).env_map
                self.assertNotIn("NS_M18_NK_WINDOW_SPLIT", env)

    def test_profiles_are_discovered_and_template_is_excluded(self):
        names = profiles.list_profiles()
        self.assertIn("heavy-finder", names)
        self.assertIn("heavy-baseline", names)
        self.assertNotIn("_template", names)
        for n in names:
            self.assertFalse(n.startswith("_"))

    def test_every_committed_profile_resolves(self):
        """Catches a missing parent, a cycle, or an unparseable key in any profile."""
        for name in profiles.list_profiles():
            with self.subTest(profile=name):
                p = profiles.resolve_profile(name)
                self.assertEqual(p.name, name)
                self.assertGreater(p.timeout, 0, "every profile needs a timeout")
                self.assertTrue(p.env, "a profile with no gate env is almost certainly broken")

    def test_every_declared_asset_name_exists_in_the_manifest(self):
        """The drift guard: a profile naming an asset the manifest does not declare would
        otherwise fail only at boot time, as a confusing 'unknown asset' error."""
        specs, _ = assets.load_manifest()
        for name in profiles.list_profiles():
            p = profiles.resolve_profile(name)
            for asset_name in list(p.assets) + ([p.ata_image] if p.ata_image else []):
                with self.subTest(profile=name, asset=asset_name):
                    self.assertIn(asset_name, specs)

    def test_heavy_profiles_declare_one_rom_and_any_explicit_trampoline(self):
        """Every NewWorld profile pins one ROM. Media-ROM profiles derive the matching
        Trampoline from it instead of declaring the original v02.27 staged payload."""
        for name in profiles.list_profiles():
            p = profiles.resolve_profile(name)
            if not p.env_map.get("NS_M18_TRAMPOLINE"):
                continue
            with self.subTest(profile=name):
                roms = [asset for asset in p.assets if asset.startswith("rom-newworld")]
                self.assertEqual(len(roms), 1)
                if roms == ["rom-newworld"] and name not in MATCHED_PRODUCT_PROFILES:
                    self.assertIn("trampoline-elf", p.assets)

    def test_matched_product_profiles_bind_exact_rom_without_staged_elf(self):
        for name, asset in MATCHED_PRODUCT_PROFILES.items():
            with self.subTest(profile=name):
                profile = profiles.resolve_profile(name)
                self.assertEqual(profile.assets, [asset])
                self.assertEqual(profile.env_map["NS_M18_TRAMPOLINE"], "1")
                template = Path(profile.prefs).read_text()
                self.assertIn(f"rom @asset:{asset}@", template)
                self.assertIn("nocdrom true" if "-native-" in name else "nocdrom false", template)
                self.assertFalse(profile.harness_diagnostics)

    def test_922_acceptance_v0228_siblings_bind_the_media_rom(self):
        """#2503: the 9.2.2 ATI and ATAPI acceptance arms load the v02.28 ROM.

        ASSETS, the prefs `rom` line and the in-band identity must agree; a stray
        `trampoline-elf` would hand the 9.0.1 MacOS.elf to a v02.28 ROM.
        """
        for name, parent in (("newworld-ati-cursor-v0228", "newworld-ati-cursor"),
                             ("newworld-native-atapi-922-v0228", "newworld-native-atapi-922")):
            with self.subTest(profile=name):
                profile = profiles.resolve_profile(name)
                self.assertEqual([a for a in profile.assets if a.startswith("rom-")],
                                 ["rom-newworld-922"])
                self.assertNotIn("trampoline-elf", profile.assets)
                self.assertIn("rom @asset:rom-newworld-922@", Path(profile.prefs).read_text())
                base = profiles.resolve_profile(parent)
                self.assertEqual({k: v for k, v in profile.env_map.items()
                                  if k != "NS_M18_ATA_QUEUE_DUMP"}, base.env_map)
        atapi = profiles.resolve_profile("newworld-native-atapi-922-v0228")
        self.assertIn("identity=ecc6f29a", atapi.expect.split(";;"))
        self.assertIn("[ATAPI-ACCEPT] boot-vcb=PASS", atapi.expect.split(";;"))
        self.assertNotIn("NS_M18_ATA_ACCEPT", atapi.env_map)

    def test_ati_holdout_v0228_siblings_change_only_the_rom(self):
        """#2503: the ATI spike and ADB control arms have v02.28 siblings.

        Each sibling must load the v02.28 ROM through ASSETS and its prefs, keep its
        parent's gates and every non-ROM prefs line, and assert the v02.28 identity
        in-band. The census's "inherit the spike" contract needs the chain to pass
        through the parent rather than through newworld-ati-cursor-v0228.
        """
        for name, parent in (("newworld-ati-r100-spike-v0228", "newworld-ati-r100-spike"),
                             ("newworld-ati-rage128ps-spike-v0228",
                              "newworld-ati-rage128ps-spike"),
                             ("newworld-ati-cursor-adb-v0228", "newworld-ati-cursor-adb")):
            with self.subTest(profile=name):
                profile = profiles.resolve_profile(name)
                base = profiles.resolve_profile(parent)
                self.assertEqual(profile.chain[:-1], base.chain)
                self.assertEqual(profile.assets, ["rom-newworld-922"])
                self.assertEqual(profile.env_map, base.env_map)
                self.assertEqual(profile.expect.split(";;"), ["identity=ecc6f29a"])

                def settings(path):
                    return [line for line in Path(path).read_text().splitlines()
                            if line.strip() and not line.lstrip().startswith("#")]

                child_prefs, parent_prefs = settings(profile.prefs), settings(base.prefs)
                self.assertIn("rom @asset:rom-newworld-922@", child_prefs)
                self.assertIn("rom @asset:rom-newworld@", parent_prefs)
                self.assertEqual([l for l in child_prefs if not l.startswith("rom ")],
                                 [l for l in parent_prefs if not l.startswith("rom ")])
                self.assertEqual(profiles.support_tier(profile), "supported")

    def test_matched_product_profiles_disable_unconfigured_host_sharing(self):
        # Resolve the real wrapper/profile chain; assert the effective preference
        # rather than just a comment so an inherited/duplicate path cannot win.
        for name in MATCHED_PRODUCT_PROFILES:
            with self.subTest(profile=name):
                profile = profiles.resolve_profile(name)
                prefs = [line.split(None, 1) for line in Path(profile.prefs).read_text().splitlines()
                         if line.strip() and not line.lstrip().startswith("#")]
                self.assertEqual([value for key, value in prefs if key == "extfs"], ["false"])

    def test_explicit_custom_product_prefs_keep_requested_sharing(self):
        # A caller-owned diagnostic profile can opt into a specific host folder;
        # the product template must not rewrite that separate prefs authority.
        with tempfile.TemporaryDirectory() as directory:
            folder = Path(directory)
            prefs = folder / "custom.prefs"
            prefs.write_text("extfs /explicit/shared folder\n")
            custom = folder / "custom.profile"
            custom.write_text("INHERIT=newworld-native-product-v0224\nPREFS=" + str(prefs) + "\n")
            resolved = profiles.resolve_profile(str(custom))
            self.assertEqual(Path(resolved.prefs), prefs)
            self.assertEqual(prefs.read_text(), "extfs /explicit/shared folder\n")

    def test_prefs_template_paths_resolve_from_this_cwd(self):
        """oracle-86-cfm-watch used to die with 'template not found' when run from the cwd
        the docs prescribe, because its PREFS= is repo-root-relative."""
        for name in profiles.list_profiles():
            p = profiles.resolve_profile(name)
            if p.prefs and p.prefs != "<built-in>":
                with self.subTest(profile=name):
                    self.assertTrue(Path(p.prefs).is_file(), f"unresolvable PREFS: {p.prefs}")


class InheritanceCase(unittest.TestCase):
    def test_heavy_finder_inherits_rather_than_duplicating(self):
        p = profiles.resolve_profile("heavy-finder")
        self.assertEqual(p.inherits, ["heavy-ata-aim-addbus"])
        self.assertEqual(p.chain, ["heavy-ata-aim-addbus", "heavy-finder"])

    # The control and treatment now deliberately differ at the automount selector:
    # the parent pins =0 and heavy-finder pins =1.  The exact resolved-map invariant
    # lives in test_heavy_finder_uses_explicit_distinct_automount_arms below.

    def test_child_scalars_override_the_parents(self):
        parent = profiles.resolve_profile("heavy-ata-aim-addbus")
        child = profiles.resolve_profile("heavy-finder")
        self.assertEqual(child.timeout, 150)
        self.assertNotEqual(child.timeout, parent.timeout)
        self.assertEqual(child.label, "heavy-finder")

    def test_child_inherits_asset_declarations_it_does_not_restate(self):
        parent = profiles.resolve_profile("heavy-ata-aim-addbus")
        child = profiles.resolve_profile("heavy-finder")
        self.assertEqual(child.assets, parent.assets)
        self.assertEqual(child.ata_image, parent.ata_image)
        self.assertEqual(child.ata_image, "disk-ata-921")

    def test_v0213_research_profile_keeps_real_ata_media(self):
        """The research-ROM delta must not recreate the false no-medium AddBus wall."""
        parent = profiles.resolve_profile("heavy-ata-aim-addbus")
        child = profiles.resolve_profile("heavy-ata-aim-addbus-v0213")
        self.assertEqual(child.chain,
                         ["heavy-ata-aim-addbus", "heavy-ata-aim-addbus-v0213"])
        self.assertEqual(child.ata_image, parent.ata_image)
        self.assertEqual(child.ata_image, "disk-ata-921")
        self.assertEqual(child.assets, ["rom-newworld-904-v0213", "iso-921"])
        self.assertEqual(Path(child.prefs).resolve(),
                         (TOOLS / "prefs-templates/newworld-v0213.prefs").resolve())
        self.assertEqual(child.env_map["NS_NW_HOST_IRQ"], "0")
        for gate in ("NS_M18_V0213_EXPERIMENTAL",
                     "NS_M18_V0213_INTERRUPT_ATTACH",
                     "NS_M18_V0213_INTERRUPT_HELPER",
                     "NS_M18_V0213_INTERRUPT_CLOSURE",
                     "NS_M18_V0213_PPC_LOWMEM_ALIAS"):
            self.assertEqual(child.env_map[gate], "1")

    def test_v0213_e2e_owns_the_exact_family_interrupt_contract(self):
        """The lifecycle runner must not inherit the synthetic host IRQ used by later ROMs."""
        profile = profiles.resolve_profile("newworld-e2e-v0213")
        self.assertEqual(profile.env_map["NS_NW_HOST_IRQ"], "0")
        for gate in ("NS_M18_V0213_EXPERIMENTAL",
                     "NS_M18_V0213_INTERRUPT_ATTACH",
                     "NS_M18_V0213_INTERRUPT_HELPER",
                     "NS_M18_V0213_INTERRUPT_CLOSURE",
                     "NS_M18_V0213_PPC_LOWMEM_ALIAS"):
            self.assertEqual(profile.env_map[gate], "1")

    def test_env_map_applies_later_wins(self):
        p = profiles.ResolvedProfile(name="x", env=["A=1", "B=2", "A=3"])
        self.assertEqual(p.env_map, {"A": "3", "B": "2"})

    def test_gmac_network_card_is_on_only_for_the_measured_922_product(self):
        """Product and supported acceptance share the measured v02.28 card;
        earlier-ROM research rigs retain their gate-off hardware."""
        for name in ("newworld-native-product", "newworld-native-product-v0228",
                     "newworld-product-v0228", "newworld-e2e-v0228"):
            self.assertEqual(profiles.resolve_profile(name).env_map.get("NS_NW_GMAC"), "1", name)
        for name in ("newworld-native-product-v0224", "newworld-native-product-v0227",
                     "newworld-product", "newworld-e2e", "heavy-finder"):
            self.assertNotIn("NS_NW_GMAC", profiles.resolve_profile(name).env_map, name)
        prefs = (Path(__file__).resolve().parents[1] / "prefs-templates" /
                 "newworld-native-product-v0228.prefs").read_text().splitlines()
        self.assertIn("ether slirp", prefs)

    def test_newclassic_product_profile_takes_the_callers_disk_read_write(self):
        """#2871: SheepStation's New Classic launch. The medium is always the caller's: the
        Mac's own disk via --system, so no disk/ISO asset is pinned and nothing is copied.
        Since the 2026-11-07 "middle path" decision New Classic writes that disk for real
        (NS_PK_DISK_RW=1 in the profile); SheepStation takes the APFS snapshot before launch.
        The research profiles keep their own per-run copies (ATA_IMAGE), unchanged."""
        p = profiles.resolve_profile("newclassic-product-v0228")
        self.assertEqual(p.assets, ["rom-newworld-922"])
        self.assertEqual(p.ata_image, "")
        self.assertEqual(p.env_map, {"NS_II_BOOT_DISK_HLE": "1", "NS_PK_DISK_RW": "1"})
        self.assertEqual(profiles.resolve_profile("newclassic-iso-922").ata_image, "iso-922")
        self.assertNotIn("NS_PK_DISK_RW", profiles.resolve_profile("newclassic-iso-922").env_map)
        self.assertEqual(profiles.resolve_profile("newclassic-disk-922").ata_image, "disk-apps-922")
        self.assertFalse(p.harness_diagnostics)
        self.assertEqual(profiles.support_tier(p), "supported")
        prefs = (Path(__file__).resolve().parents[1] / "prefs-templates" /
                 "newclassic-v0228.prefs").read_text().splitlines()
        self.assertIn("architecture newclassic", prefs)

    def test_newclassic_profile_disables_unconfigured_host_sharing(self):
        # Resolve the real New Classic template and profiles so an inherited or omitted
        # extfs line can never silently inherit Unix's default extfs=/ host root.
        template = (TOOLS / "prefs-templates/newclassic-v0228.prefs").read_text()
        prefs = [line.split(None, 1) for line in template.splitlines()
                 if line.strip() and not line.lstrip().startswith("#")]
        self.assertEqual([value for key, value in prefs if key == "extfs"], ["false"])
        for name in ("newclassic-iso-922", "newclassic-disk-922", "newclassic-product-v0228"):
            with self.subTest(profile=name):
                profile = profiles.resolve_profile(name)
                resolved_prefs = [line.split(None, 1) for line in Path(profile.prefs).read_text().splitlines()
                                  if line.strip() and not line.lstrip().startswith("#")]
                self.assertEqual([value for key, value in resolved_prefs if key == "extfs"], ["false"])

    def test_newclassic_research_profiles_require_the_cursor_task_receipt(self):
        """#2851: New Classic has no display VBL interrupt, so the pointer moves only if the
        PseudoKernel's VBL rail runs the cursor task (JCrsrTask). Before that service the
        keyboard worked but every VNC/SDL move left the cursor at (15,15). Each research
        boot must therefore print the service's receipt, or `sheep boot` fails it."""
        for name in ("newclassic-iso-922", "newclassic-disk-922"):
            expect = profiles.resolve_profile(name).expect.split(";;")
            self.assertIn("[PK-DEV] cursor task: JCrsrTask", expect, name)

    def test_newworld_products_share_a_diagnostic_free_machine_contract(self):
        base = profiles.resolve_profile("newworld-product-base")
        product = profiles.resolve_profile("newworld-product")
        native = profiles.resolve_profile("newworld-native-product")
        self.assertEqual(product.inherits, ["newworld-product-base"])
        self.assertEqual(native.inherits, ["newworld-product-base"])
        self.assertEqual(product.env_map, base.env_map)
        # #2670 B4: the native product family adds exactly one machine input, the GMAC
        # network card; everything else is the shared base contract.
        self.assertEqual(native.env_map, {**base.env_map, "NS_NW_GMAC": "1"})
        self.assertNotIn("NS_NW_GMAC", base.env_map)
        for resolved in (base, product, native):
            self.assertEqual(resolved.assets, ["rom-newworld", "trampoline-elf"])
            self.assertEqual(resolved.ata_image, "")
            self.assertFalse(resolved.harness_diagnostics)
            for diagnostic in (
                "NS_TERM_DUMP",
                "NS_NW_TRAMPOLINE",
                "NS_ROM_LENIENT",
                "NS_TIME_SCALE",
                "NS_JIT_DIAG_LOG",
                "NS_GUEST_CLOCK_TRACE",
                "NS_M18_ATI_PM4_TRACE",
            ):
                self.assertNotIn(diagnostic, resolved.env_map)
                self.assertFalse(any(token.startswith(f"{diagnostic}=")
                                     for token in resolved.env_defaults))
                self.assertFalse(any(token.startswith(f"{diagnostic}=")
                                     for token in resolved.env_perslot))
            # These mechanisms default on, but the sealed ROM plan consumes
            # their explicit values as its production admission schema.
            for admission_selector in (
                "NS_M18_TRAMPOLINE",
                "NS_M18_NK_SUPERVISOR",
                "NS_M18_PAGED_MMU",
                "NS_M18_LIVE_KDP",
                "NS_NW_HOST_IRQ",
                "NS_M18_DTBASE_PROPAGATE",
                "NS_M18_NW_DISK_AUTOMOUNT",
            ):
                self.assertEqual(resolved.env_map[admission_selector], "1")
            for required in (
                "NS_M18_DEV_ATA",
                "NS_M18_DISK_SERVE",
                "NS_M18_DEV_ATI",
                "NS_M18_ATI_PM4_2D",
                "NS_EXPERIMENTAL_ATI_RAGE128PS_IDENTITY",
            ):
                self.assertEqual(resolved.env_map[required], "1")
        # The wrapper starts from its built-in template; SheepStation replaces it with the
        # VM's own prefs after `--`, which is the same ownership path used in production.
        self.assertEqual(product.prefs, "<built-in>")
        self.assertEqual(product.expect, "")

    def test_product_profiles_still_allow_deliberate_diagnostics(self):
        resolved = profiles.resolve_profile(
            "newworld-product",
            extra_env=[
                "NS_TERM_DUMP=1",
                "NS_JIT_DIAG_LOG=/tmp/deliberate.log",
                "NS_GUEST_CLOCK_TRACE=1",
                "NS_M18_ATI_PM4_TRACE=1",
            ],
        )
        self.assertEqual(resolved.env_map["NS_TERM_DUMP"], "1")
        self.assertEqual(resolved.env_map["NS_JIT_DIAG_LOG"], "/tmp/deliberate.log")
        self.assertEqual(resolved.env_map["NS_GUEST_CLOCK_TRACE"], "1")
        self.assertEqual(resolved.env_map["NS_M18_ATI_PM4_TRACE"], "1")

        cursor = profiles.resolve_profile("newworld-ati-cursor")
        self.assertTrue(cursor.harness_diagnostics)
        self.assertTrue(any(token.startswith("NS_TERM_DUMP=")
                            for token in cursor.env_defaults))
        self.assertTrue(any(token.startswith("NS_JIT_DIAG_LOG=")
                            for token in cursor.env_perslot))

    def test_managed_product_and_native_atapi_profiles_omit_retired_nk_window_split(self):
        """#2871 Phase C: retired NS_M18_NK_WINDOW_SPLIT is no longer set by profiles."""
        for name in (
                "newworld-product-base",
                "newworld-product",
                "newworld-native-product",
                "newworld-native-atapi-921",
                "newworld-native-atapi-922",
                "newworld-e2e-v0228",
                "newworld-e2e",
        ):
            with self.subTest(profile=name):
                resolved = profiles.resolve_profile(name)
                self.assertNotIn("NS_M18_NK_WINDOW_SPLIT", resolved.env_map)
        child = profiles.resolve_profile("newworld-e2e-v0228")
        self.assertEqual(child.env_map.get("NS_GUEST_CLOCK_TRACE"), "1")

    def test_supported_e2e_has_product_ethernet_without_changing_research_parent(self):
        # Factory native PRAM selects EtherTalk. A supported acceptance machine
        # missing its product NIC posts a real startup error, not a GMAC failure.
        child = profiles.resolve_profile("newworld-e2e-v0228")
        product = profiles.resolve_profile("newworld-native-product-v0228")
        self.assertEqual(child.env_map.get("NS_NW_GMAC"), product.env_map["NS_NW_GMAC"])
        self.assertIn("ether slirp", Path(child.prefs).read_text().splitlines())
        parent = profiles.resolve_profile("newworld-e2e")
        self.assertNotIn("NS_NW_GMAC", parent.env_map)
        self.assertNotIn("ether slirp", Path(parent.prefs).read_text().splitlines())

    def test_newworld_vm_control_is_restartable_without_ati_or_optical(self):
        resolved = profiles.resolve_profile("newworld-vm-control")

        self.assertEqual(resolved.inherits,
                         ["newworld-product-base", "newworld-product"])
        self.assertFalse(resolved.harness_diagnostics)
        self.assertEqual(resolved.ata_image, "")
        self.assertEqual(resolved.prefs, "<built-in>")
        self.assertEqual(resolved.assets, ["rom-newworld", "trampoline-elf"])
        for selector in (
                "NS_M18_DEV_ATI",
                "NS_M18_ATI_APERTURES",
                "NS_M18_ATI_AGP_TOPOLOGY",
                "NS_M18_ATI_PM4_2D",
                "NS_EXPERIMENTAL_ATI_RAGE128PS_IDENTITY",
                "NS_M18_RAGE128PS_FINDER_HOSTDATA",
        ):
            # These selectors default on. An absent value would leak the product ATI
            # path into a control boot, so require an explicit resolved zero.
            self.assertEqual(resolved.env_map.get(selector), "0")


class AssetPlaceholderCase(SourceAuditCase):
    """@asset:NAME@ in a PREFS= template (#361).

    Before this, every prefs-template hardcoded /Users/Shared/macemu paths, so staging a ROM into
    repo-root assets/ had no effect on what a `--prefs` boot actually opened — the templates only
    ever worked on the one machine whose legacy paths were the hardcoded ones.
    """

    def test_committed_templates_use_placeholders_not_absolute_asset_paths(self):
        tdir = TOOLS / "prefs-templates"
        for tpl in sorted(tdir.glob("*.prefs")):
            with self.subTest(template=tpl.name):
                for line in tpl.read_text().splitlines():
                    if line.startswith("#") or not line.strip():
                        continue
                    self.assertNotIn("/Users/Shared/macemu", line,
                                     f"{tpl.name} still hardcodes a machine-specific asset path")

    def test_every_placeholder_names_a_declared_asset(self):
        """A typo'd placeholder would fail only at boot time, as a confusing die() mid-run."""
        specs, _ = assets.load_manifest()
        pat = re.compile(r"@asset:([a-zA-Z0-9_-]+)@")
        found = 0
        for tpl in sorted((TOOLS / "prefs-templates").glob("*.prefs")):
            for line in tpl.read_text().splitlines():
                if line.startswith("#"):
                    continue                     # headers document the syntax; not real uses
                for name in pat.findall(line):
                    found += 1
                    with self.subTest(template=tpl.name, asset=name):
                        self.assertIn(name, specs)
        self.assertGreater(found, 0, "expected the committed templates to use placeholders")

    def test_placeholder_expansion_is_skipped_inside_comments(self):
        """The templates' own headers contain a literal @asset:NAME@ to document the syntax.
        Expanding comment lines made the first attempt die trying to resolve an asset called
        'NAME' — so this is a real regression guard, not a hypothetical."""
        script = read_source(TOOLS / "core/ss-slot-boot.sh")
        self.assertIn('"$line" != \\#*', script,
                      "the expander must skip comment lines")

    def test_interactive_templates_name_and_separate_their_pointer_surfaces(self):
        """The ordinary template must not drift back to the native captured path.

        SheepStation's Console speaks absolute RFB input and defaults NewWorld Macs to a
        hardware cursor. Keeping the captured-motion variant is useful, but an ambiguous
        `newworld-play` name previously made that specialist variant look like the product.
        """
        product = read_source(TOOLS / "prefs-templates/newworld-play.prefs")
        grabbed = read_source(TOOLS / "prefs-templates/newworld-native-grabbed.prefs")
        product_prefs = [line.strip() for line in product.splitlines()
                         if line.strip() and not line.lstrip().startswith("#")]
        grabbed_prefs = [line.strip() for line in grabbed.splitlines()
                         if line.strip() and not line.lstrip().startswith("#")]

        self.assertIn("Console", product.split("rom ", 1)[0])
        self.assertIn("hardcursor true", product_prefs)
        self.assertNotIn("init_grab true", product_prefs)
        self.assertIn("native-window", grabbed.split("rom ", 1)[0])
        self.assertIn("init_grab true", grabbed_prefs)
        self.assertNotIn("hardcursor true", grabbed_prefs)
        self.assertFalse((TOOLS / "prefs-templates/newworld-hardcursor.prefs").exists(),
                         "the old diagnostic duplicate should not become a third flavour")


class TempProfileCase(unittest.TestCase):
    """Inheritance mechanics against throwaway profiles."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.d = Path(self.tmp.name)
        self.addCleanup(self.tmp.cleanup)

    def write(self, name: str, body: str) -> Path:
        p = self.d / f"{name}.profile"
        p.write_text(body)
        return p

    def resolved(self, path: Path) -> dict[str, str]:
        out = subprocess.run(
            ["bash", str(TOOLS / "core/ss-slot-boot.sh"), "--print-resolved", "--profile", str(path)],
            capture_output=True, text=True, check=True, timeout=120).stdout
        return dict(line.split("=", 1) for line in out.splitlines() if "=" in line)

    def run_expect_failure(self, path: Path) -> subprocess.CompletedProcess:
        return subprocess.run(
            ["bash", str(TOOLS / "core/ss-slot-boot.sh"), "--print-resolved", "--profile", str(path)],
            capture_output=True, text=True, timeout=120)

    def test_parent_applied_before_child_regardless_of_line_order(self):
        """The INHERIT line sits AFTER the child's own ENV here; the parent must still be
        applied first, or the child's override would lose."""
        parent = self.write("p", "ENV='A=parent B=parent'\nTIMEOUT=11\n")
        child = self.write("c", f"ENV='A=child'\nINHERIT={parent}\nTIMEOUT=22\n")
        fields = self.resolved(child)
        env = dict(tok.split("=", 1) for tok in fields["env"].split())
        self.assertEqual(env["A"], "child", "child must win over parent")
        self.assertEqual(env["B"], "parent", "parent-only vars must survive")
        self.assertEqual(fields["timeout"], "22")

    def test_multi_level_inheritance(self):
        g = self.write("g", "ENV='A=grand B=grand C=grand'\nTIMEOUT=1\n")
        p = self.write("p", f"INHERIT={g}\nENV='B=parent'\n")
        c = self.write("c", f"INHERIT={p}\nENV='C=child'\n")
        env = dict(tok.split("=", 1) for tok in self.resolved(c)["env"].split())
        self.assertEqual((env["A"], env["B"], env["C"]), ("grand", "parent", "child"))

    def test_self_inheritance_is_a_hard_error(self):
        p = self.d / "self.profile"
        p.write_text(f"INHERIT={p}\nENV='A=1'\n")
        proc = self.run_expect_failure(p)
        self.assertEqual(proc.returncode, 2)
        self.assertIn("cycle", proc.stderr.lower())

    def test_mutual_inheritance_cycle_is_a_hard_error(self):
        a = self.d / "a.profile"
        b = self.d / "b.profile"
        a.write_text(f"INHERIT={b}\nENV='A=1'\n")
        b.write_text(f"INHERIT={a}\nENV='B=1'\n")
        proc = self.run_expect_failure(a)
        self.assertEqual(proc.returncode, 2)
        self.assertIn("cycle", proc.stderr.lower())

    def test_missing_parent_is_a_hard_error(self):
        c = self.write("c", "INHERIT=no-such-parent-profile\nENV='A=1'\n")
        proc = self.run_expect_failure(c)
        self.assertEqual(proc.returncode, 2)
        self.assertIn("not found", proc.stderr.lower())

    def test_outermost_profile_names_the_run(self):
        """Provenance: the lease/launch record must say which profile the operator asked
        for, not whichever ancestor was parsed last."""
        parent = self.write("theparent", "ENV='A=1'\nLABEL='parentlabel'\n")
        child = self.write("thechild", f"INHERIT={parent}\nENV='B=1'\n")
        fields = self.resolved(child)
        self.assertEqual(fields["profile"], str(child))
        # LABEL is not restated by the child, so it legitimately inherits.
        self.assertEqual(fields["label"], "parentlabel")

    def test_unknown_key_warns_but_does_not_fail(self):
        c = self.write("c", "ENV='A=1'\nWHAT_IS_THIS=42\n")
        proc = self.run_expect_failure(c)
        self.assertEqual(proc.returncode, 0)
        self.assertIn("unknown profile key", proc.stderr)

    def test_unset_removes_an_inherited_var_entirely(self):
        """UNSET= is the primitive that makes a child able to DROP a parent's gate.

        Without it, a child had to set the gate to whatever value happened to be
        equivalent-to-unset for that gate's own resolver -- a hand-derived argument no test
        could enforce, which would rot silently if the gate were normalised onto
        MachineFrontierGate (whose unset default is ON for NewWorld). Flagged in review.
        """
        parent = self.write("p", "ENV='KEEP=1 DROPME=1 ALSO=2'\nTIMEOUT=5\n")
        child = self.write("c", f"INHERIT={parent}\nUNSET='DROPME'\n")
        fields = self.resolved(child)
        env = dict(tok.split("=", 1) for tok in fields["env"].split())
        self.assertNotIn("DROPME", env, "UNSET must remove the var, not merely set it to 0")
        self.assertEqual(env, {"KEEP": "1", "ALSO": "2"})
        self.assertEqual(fields["unset"], "DROPME")

    def test_unset_can_drop_several_vars(self):
        parent = self.write("p", "ENV='A=1 B=2 C=3'\n")
        child = self.write("c", f"INHERIT={parent}\nUNSET='A C'\n")
        env = dict(tok.split("=", 1) for tok in self.resolved(child)["env"].split())
        self.assertEqual(env, {"B": "2"})

    def test_cli_env_is_never_filtered_by_unset(self):
        """An operator must still be able to re-enable a gate the profile drops."""
        parent = self.write("p", "ENV='DROPME=1'\n")
        child = self.write("c", f"INHERIT={parent}\nUNSET='DROPME'\n")
        out = subprocess.run(
            ["bash", str(TOOLS / "core/ss-slot-boot.sh"), "--print-resolved",
             "--profile", str(child), "--env", "DROPME=7"],
            capture_output=True, text=True, check=True, timeout=120).stdout
        fields = dict(line.split("=", 1) for line in out.splitlines() if "=" in line)
        env = dict(tok.split("=", 1) for tok in fields["env"].split())
        self.assertEqual(env.get("DROPME"), "7")

    def test_unset_of_a_var_nobody_set_is_harmless(self):
        p = self.write("p", "ENV='A=1'\nUNSET='NOT_PRESENT'\n")
        env = dict(tok.split("=", 1) for tok in self.resolved(p)["env"].split())
        self.assertEqual(env, {"A": "1"})

    def test_heavy_finder_uses_explicit_distinct_automount_arms(self):
        """The parent control and Finder treatment must select explicit, distinct arms."""
        parent = profiles.resolve_profile("heavy-ata-aim-addbus")
        child = profiles.resolve_profile("heavy-finder")
        expected = {k: v for k, v in parent.env_map.items()
                    if k != "NS_M18_ATA_ACCEPT"}
        expected["NS_M18_NW_DISK_AUTOMOUNT"] = "1"
        self.assertEqual(child.env_map, expected)
        self.assertNotIn("NS_M18_ATA_ACCEPT", child.env_map)
        self.assertEqual(parent.env_map["NS_M18_NW_DISK_AUTOMOUNT"], "0")
        self.assertEqual(child.env_map["NS_M18_NW_DISK_AUTOMOUNT"], "1")
        self.assertNotEqual(parent.env_map["NS_M18_NW_DISK_AUTOMOUNT"],
                            child.env_map["NS_M18_NW_DISK_AUTOMOUNT"])
        self.assertNotIn("NS_M18_DISPLAY_DEVICE", child.env_map,
                         "the graduated native display must come from the NewWorld default")

    def test_native_install_profiles_drop_parent_ata_accept_observer(self):
        for name in ("newworld-native-atapi-922", "newworld-native-product"):
            with self.subTest(profile=name):
                child = profiles.resolve_profile(name)
                self.assertNotIn("NS_M18_ATA_ACCEPT", child.env_map)

    def test_setenv_takes_one_token_and_does_not_word_split(self):
        """Asset paths contain spaces ('2001-12-19 - Mac OS ROM 9.0.1.rom'); --setenv keeps one token."""
        p = self.write("p", "ENV='A=1'\n")
        out = subprocess.run(
            ["bash", str(TOOLS / "core/ss-slot-boot.sh"), "--print-resolved", "--profile", str(p),
             "--setenv", "ROMPATH=/a b/Mac OS ROM 9.0.1.rom"],
            capture_output=True, text=True, check=True, timeout=120).stdout
        fields = dict(line.split("=", 1) for line in out.splitlines() if "=" in line)
        self.assertIn("ROMPATH=/a b/Mac OS ROM 9.0.1.rom", fields["env"])

    def test_env_is_repeatable_single_assignment_and_preserves_spaces(self):
        """#98 5D: ss-slot-boot.sh --env now takes repeatable single-assignment K=V like sheep."""
        p = self.write("p", "ENV='A=1'\n")
        proc = subprocess.run(
            ["bash", str(TOOLS / "core/ss-slot-boot.sh"), "--print-resolved", "--profile", str(p),
             "--env", "ROMPATH=/a b/Mac OS ROM.rom", "--env", "EXTRA=2"],
            capture_output=True, text=True, check=True, timeout=120)
        self.assertEqual(proc.stderr, "", "single-assignment --env must not emit deprecation warning")
        fields = dict(line.split("=", 1) for line in proc.stdout.splitlines() if "=" in line)
        self.assertIn("ROMPATH=/a b/Mac OS ROM.rom", fields["env"])
        self.assertIn("EXTRA=2", fields["env"])

    def test_legacy_multi_assignment_env_warns_deprecated_and_splits(self):
        """Legacy space-separated multi-var --env emits a deprecation warning and still splits."""
        p = self.write("p", "ENV='A=1'\n")
        proc = subprocess.run(
            ["bash", str(TOOLS / "core/ss-slot-boot.sh"), "--print-resolved", "--profile", str(p),
             "--env", "NS_X=1 NS_Y=2"],
            capture_output=True, text=True, check=True, timeout=120)
        self.assertIn("DEPRECATED", proc.stderr)
        fields = dict(line.split("=", 1) for line in proc.stdout.splitlines() if "=" in line)
        self.assertIn("NS_X=1", fields["env"])
        self.assertIn("NS_Y=2", fields["env"])

    def test_asset_keys_are_accepted_silently_by_the_shell(self):
        """ASSETS=/ATA_IMAGE= are for `sheep`; ss-slot-boot.sh must not warn about them,
        and must not act on them either (a bare run behaves exactly as before)."""
        c = self.write("c", "ENV='A=1'\nASSETS='rom-newworld'\nATA_IMAGE=disk-ata-921\n")
        proc = self.run_expect_failure(c)
        self.assertEqual(proc.returncode, 0)
        self.assertNotIn("unknown profile key", proc.stderr)
        fields = dict(line.split("=", 1) for line in proc.stdout.splitlines() if "=" in line)
        self.assertEqual(fields["assets"], "rom-newworld")
        self.assertEqual(fields["ata_image"], "disk-ata-921")
        self.assertNotIn("NS_M18_ATA_IMAGE", fields["env"],
                         "the shell must NOT set the ATA image itself; that is sheep's job")



class SupportTierTest(unittest.TestCase):
    """#2503: `sheep profiles` groups recipes by the support tier their pinned ROM implies."""

    def tier(self, name, assets):
        return profiles.support_tier(profiles.ResolvedProfile(name=name, assets=assets))

    def test_tiers_follow_the_declared_rom(self):
        self.assertEqual(self.tier("x", ["rom-newworld-922", "iso-922"]), "supported")
        self.assertEqual(self.tier("x", ["rom-newworld", "trampoline-elf", "iso-921"]),
                         "advanced-newworld")
        self.assertEqual(self.tier("x", ["rom-newworld", "iso-922"]), "advanced-newworld")
        self.assertEqual(self.tier("x", ["rom-oldworld", "disk-macos86"]), "advanced-oldworld")
        self.assertEqual(self.tier("x", ["rom-copland-tnt", "disk-macos86"]), "research")
        self.assertEqual(self.tier("x", []), "unclassified")

    def test_launcher_bases_are_not_labelled_by_their_fallback_rom(self):
        for name in profiles.LAUNCHER_BASE_PROFILES:
            self.assertEqual(self.tier(name, ["rom-newworld", "trampoline-elf"]), "launcher-base")

    def test_committed_profiles_land_where_the_support_policy_says(self):
        expected = {"newworld-native-product-v0228": "supported",
                    "newworld-e2e-v0228": "supported",
                    "newworld-native-product": "launcher-base",
                    "heavy-finder": "advanced-newworld",
                    "oracle-86-cfm-watch": "advanced-oldworld"}
        for name, tier in expected.items():
            with self.subTest(name):
                self.assertEqual(profiles.support_tier(profiles.resolve_profile(name)), tier)
        keys = [key for key, _ in profiles.SUPPORT_TIERS]
        self.assertEqual(keys[0], "supported")


class ResolveTimeoutTests(unittest.TestCase):
    def test_resolve_profile_timeout_raises_profile_error(self):
        import subprocess
        from unittest.mock import patch
        with patch.object(
            profiles.subprocess,
            "run",
            side_effect=subprocess.TimeoutExpired(["ss-slot-boot.sh"], 60),
        ) as run_mock:
            with self.assertRaisesRegex(profiles.ProfileError, "timed out"):
                profiles.resolve_profile("newworld-native-product-v0228")
        self.assertEqual(run_mock.call_args.kwargs.get("timeout"), 60)


if __name__ == "__main__":
    unittest.main()
