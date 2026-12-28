#!/usr/bin/env python3
"""Offline validation tests for M3-11 Homebrew cask and M3-10 Linux recipes."""

from __future__ import annotations

import json
import re
import shutil
import stat
import subprocess
import tomllib
import unittest
import xml.etree.ElementTree as ET
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[3]
CARGO_TOML = REPO_ROOT / "SheepStation/src-tauri/Cargo.toml"
PACKAGE_JSON = REPO_ROOT / "SheepStation/package.json"
TAURI_CONF = REPO_ROOT / "SheepStation/src-tauri/tauri.conf.json"
TOOL_TESTS_WORKFLOW = REPO_ROOT / ".github/workflows/tool-tests.yml"
HOMEBREW_CASK = REPO_ROOT / "packaging/homebrew/sheepstation.rb"
LINUX_DIR = REPO_ROOT / "packaging/linux"
FLATPAK_MANIFEST = LINUX_DIR / "io.github.khawkins98.SheepStation.yml"
DESKTOP_ENTRY = LINUX_DIR / "io.github.khawkins98.SheepStation.desktop"
METAINFO_XML = LINUX_DIR / "io.github.khawkins98.SheepStation.metainfo.xml"
APPIMAGE_SCRIPT = LINUX_DIR / "build-appimage.sh"
MIGRATION_DOC = REPO_ROOT / "docs/dev/LIBSLIRP-PASST-MIGRATION.md"


def parse_top_level_yaml_keys(text: str) -> dict[str, list[str]]:
    """Minimal stdlib YAML structure check when PyYAML is not installed.

    Rejects tabs and malformed lines, and collects top-level keys plus their
    indented body lines so required Flatpak manifest sections can be asserted
    without abstaining on hosts lacking PyYAML.
    """
    sections: dict[str, list[str]] = {}
    current_key: str | None = None
    for lineno, raw in enumerate(text.splitlines(), 1):
        if "\t" in raw:
            raise AssertionError(f"YAML line {lineno} contains a tab character: {raw!r}")
        stripped = raw.strip()
        if not stripped or stripped.startswith("#") or stripped in ("---", "..."):
            continue
        indent = len(raw) - len(raw.lstrip(" "))
        if indent == 0:
            if ":" not in stripped or stripped.startswith("- "):
                raise AssertionError(f"YAML line {lineno} invalid top-level entry: {raw!r}")
            key, rest = stripped.split(":", 1)
            key = key.strip()
            if not key:
                raise AssertionError(f"YAML line {lineno} has empty top-level key")
            if key in sections:
                raise AssertionError(f"Duplicate top-level YAML key {key!r} at line {lineno}")
            current_key = key
            sections[key] = [rest.strip()] if rest.strip() else []
        else:
            if current_key is None:
                raise AssertionError(f"Indented YAML line {lineno} before any top-level key")
            sections[current_key].append(stripped)
    return sections


class HomebrewCaskTests(unittest.TestCase):
    def test_cask_exists_and_passes_ruby_syntax(self) -> None:
        self.assertTrue(HOMEBREW_CASK.is_file(), f"Missing {HOMEBREW_CASK}")
        ruby = shutil.which("ruby")
        if ruby is not None:
            proc = subprocess.run(
                [ruby, "-c", str(HOMEBREW_CASK)],
                capture_output=True,
                text=True,
                timeout=30,
                check=False,
            )
            self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)

    def test_cask_contract_and_verified_zap_paths(self) -> None:
        text = HOMEBREW_CASK.read_text(encoding="utf8")
        self.assertIn('cask "sheepstation" do', text)
        self.assertIn('arch arm: "arm64"', text)
        self.assertIn('#{arch}', text)
        self.assertIn('SheepStation-v#{version}-macos-#{arch}.dmg', text)
        self.assertIn('depends_on macos: ">= :tahoe"', text)
        self.assertNotIn(':sonoma', text)
        self.assertIn('26.2', text)
        self.assertIn('app "SheepStation.app"', text)
        self.assertIn("zap trash:", text)
        self.assertIn("M3-4", text)
        self.assertIn("https://github.com/khawkins98/sheepstation", text)
        self.assertNotIn("NewSheep", text)

        expected_paths = [
            "~/Library/Application Support/SheepStation",
            "~/Library/Caches/SheepStation",
            "~/Library/Caches/com.allaboutken.sheepstation",
            "~/Library/Preferences/com.allaboutken.sheepstation.plist",
            "~/Library/Saved Application State/com.allaboutken.sheepstation.savedState",
            "~/Library/WebKit/com.allaboutken.sheepstation",
            "~/Documents/SheepStation Prints",
        ]
        for path in expected_paths:
            self.assertIn(f'"{path}"', text)


class LinuxPackagingRecipeTests(unittest.TestCase):
    def test_flatpak_manifest_valid_yaml_and_required_fields(self) -> None:
        self.assertTrue(FLATPAK_MANIFEST.is_file(), f"Missing {FLATPAK_MANIFEST}")
        text = FLATPAK_MANIFEST.read_text(encoding="utf8")
        sections = parse_top_level_yaml_keys(text)

        try:
            import yaml  # type: ignore
        except ModuleNotFoundError:
            yaml = None
        if yaml is not None:
            parsed = yaml.safe_load(text)
            self.assertIsInstance(parsed, dict)

        app_id = sections.get("id") or sections.get("app-id")
        self.assertIsNotNone(app_id, "Flatpak manifest must define id or app-id")
        self.assertIn("io.github.khawkins98.SheepStation", " ".join(app_id))

        for key in ("runtime", "runtime-version", "sdk", "command", "finish-args", "modules"):
            self.assertIn(key, sections, f"Flatpak manifest missing {key!r}")

        runtime_line = " ".join(sections["runtime"])
        self.assertTrue(
            "org.gnome.Platform" in runtime_line or "org.freedesktop.Platform" in runtime_line,
            f"Unexpected Flatpak runtime: {runtime_line}",
        )

        finish_args = "\n".join(sections["finish-args"])
        for arg in (
            "--share=ipc",
            "--socket=x11",
            "--socket=wayland",
            "--device=dri",
            "--socket=pulseaudio",
            "--share=network",
        ):
            self.assertIn(arg, finish_args)

        modules_text = "\n".join(sections["modules"]).lower()
        for mod in ("sdl3", "vde", "sheepshaver", "sheepstation"):
            self.assertIn(mod, modules_text)
        self.assertNotIn("libvncserver", text.lower())
        self.assertNotIn("PLACEHOLDER_", text)
        self.assertIn(
            "13388fabb361de768ecdf2b65e52bb27d1054cae6ccb6942ba926e378e00db03",
            text,
        )
        self.assertIn(
            "a7d2cc4c3d0c0ffe6aff7eb0029212f2b098313029126dcd12dc542723972379",
            text,
        )
        self.assertNotIn("--without-vnc", text)
        self.assertIn("--with-vdeplug", text)
        self.assertNotIn("--with-vnc", text)

        pkg = json.loads(PACKAGE_JSON.read_text(encoding="utf8"))
        self.assertIn("26", pkg["engines"]["node"])
        self.assertNotIn("node22", text)
        self.assertIn("generated-sources.json", text)
        self.assertIn("flatpak-cargo-generator.py", text)
        self.assertIn("flatpak-node-generator", text)
        self.assertIn("flatpak-builder", text)
        self.assertIn("un-built", text.lower())

    def test_flatpak_offline_pnpm(self) -> None:
        # Flatpak builders must provision the package manager before network access ends.
        # The Corepack digest belongs in package.json, not in the displayed version.
        pkg = json.loads(PACKAGE_JSON.read_text(encoding="utf8"))
        pin = pkg["packageManager"]
        self.assertRegex(pin, r"^pnpm@\d+\.\d+\.\d+\+sha512\.[0-9a-f]{128}$")
        text = FLATPAK_MANIFEST.read_text(encoding="utf8")
        self.assertIn(f"`packageManager` `{pin.split('+')[0]}`", text)
        modules = parse_top_level_yaml_keys(text)["modules"]
        # This recipe uses a single literal command. Only a separate shell word
        # can start a comment, so --offline#typo must fail the flag check.
        installs = [
            re.split(r"\s+#", line, maxsplit=1)[0].split() for line in modules
            if re.match(r"^\s*pnpm\s+install\b", line)
        ]
        self.assertEqual(len(installs), 1)
        self.assertEqual(installs[0][:2], ["pnpm", "install"])
        self.assertCountEqual(installs[0][2:], ["--frozen-lockfile", "--offline"])

    def test_desktop_entry_keys(self) -> None:
        self.assertTrue(DESKTOP_ENTRY.is_file(), f"Missing {DESKTOP_ENTRY}")
        lines = [ln.strip() for ln in DESKTOP_ENTRY.read_text(encoding="utf8").splitlines() if ln.strip()]
        self.assertIn("[Desktop Entry]", lines)
        kv = {}
        for ln in lines:
            if ln.startswith("#") or ln.startswith("["):
                continue
            self.assertIn("=", ln, f"Malformed .desktop line: {ln}")
            k, v = ln.split("=", 1)
            kv[k.strip()] = v.strip()
        self.assertEqual(kv.get("Type"), "Application")
        self.assertEqual(kv.get("Name"), "SheepStation")
        self.assertEqual(kv.get("Icon"), "io.github.khawkins98.SheepStation")
        self.assertEqual(kv.get("Terminal"), "false")
        self.assertIn("System", kv.get("Categories", ""))
        self.assertIn("Emulator", kv.get("Categories", ""))
        self.assertTrue(kv.get("Exec"))

    def test_metainfo_xml_well_formed_and_matches_app_id(self) -> None:
        self.assertTrue(METAINFO_XML.is_file(), f"Missing {METAINFO_XML}")
        root = ET.fromstring(METAINFO_XML.read_text(encoding="utf8"))
        self.assertEqual(root.tag, "component")
        self.assertEqual(root.attrib.get("type"), "desktop-application")
        self.assertEqual(root.findtext("id"), "io.github.khawkins98.SheepStation")
        self.assertEqual(root.findtext("project_license"), "GPL-2.0-or-later")
        self.assertEqual(root.findtext("name"), "SheepStation")
        self.assertTrue((root.findtext("summary") or "").strip())
        self.assertIsNotNone(root.find("description"))
        launchable = root.find("launchable")
        self.assertIsNotNone(launchable)
        self.assertEqual(launchable.attrib.get("type"), "desktop-id")
        self.assertEqual(launchable.text, "io.github.khawkins98.SheepStation.desktop")
        homepage = root.find("./url[@type='homepage']")
        self.assertIsNotNone(homepage)
        self.assertEqual(homepage.text, "https://github.com/khawkins98/sheepstation")

    def test_appimage_script_bash_syntax_and_flags(self) -> None:
        self.assertTrue(APPIMAGE_SCRIPT.is_file(), f"Missing {APPIMAGE_SCRIPT}")
        mode = stat.S_IMODE(APPIMAGE_SCRIPT.stat().st_mode)
        self.assertEqual(mode & 0o111, 0o111, f"build-appimage.sh must be executable, got {oct(mode)}")
        text = APPIMAGE_SCRIPT.read_text(encoding="utf8")
        self.assertTrue(text.startswith("#!/usr/bin/env bash\n"))
        self.assertIn("set -euo pipefail", text)
        for flag in (
            "--enable-sdl-video",
            "--enable-sdl-audio",
            "--enable-jit",
            "--with-vdeplug",
            "AppDir",
        ):
            self.assertIn(flag, text)
        self.assertNotIn("--with-vnc", text)
        self.assertNotIn("--without-vnc", text)
        bash = shutil.which("bash")
        self.assertIsNotNone(bash, "bash must be available to syntax-check build-appimage.sh")
        proc = subprocess.run(
            [bash, "-n", str(APPIMAGE_SCRIPT)],
            capture_output=True,
            text=True,
            timeout=30,
            check=False,
        )
        self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)

    def test_cargo_binary_name_matches_flatpak_and_appimage(self) -> None:
        cargo = tomllib.loads(CARGO_TOML.read_text(encoding="utf8"))
        cargo_bin = cargo["package"]["name"]
        self.assertEqual(cargo_bin, "silicon-sheep")

        flatpak_text = FLATPAK_MANIFEST.read_text(encoding="utf8")
        self.assertIn(f"src-tauri/target/release/{cargo_bin} /app/bin/SheepStation", flatpak_text)
        self.assertNotIn("src-tauri/target/release/SheepStation", flatpak_text)

        appimage_text = APPIMAGE_SCRIPT.read_text(encoding="utf8")
        self.assertIn(
            f'src-tauri/target/release/{cargo_bin}" "$APPDIR/usr/bin/SheepStation"',
            appimage_text,
        )
        self.assertNotIn("target/release/SheepStation", appimage_text)

    def test_tauri_bundle_resources_staged_in_flatpak_and_appimage(self) -> None:
        conf = json.loads(TAURI_CONF.read_text(encoding="utf8"))
        resources: dict[str, str] = conf["bundle"]["resources"]
        self.assertTrue(resources, "tauri.conf.json bundle.resources must not be empty")

        flatpak_text = FLATPAK_MANIFEST.read_text(encoding="utf8")
        appimage_text = APPIMAGE_SCRIPT.read_text(encoding="utf8")
        tauri_src_dir = TAURI_CONF.parent

        for raw_src, raw_dst in resources.items():
            # Both Linux recipes stage resources beside ../Resources/ relative to
            # bin/SheepStation (/app/Resources and $APPDIR/usr/Resources).
            self.assertTrue(raw_src.startswith("../../"), f"Unexpected resource prefix: {raw_src}")
            repo_rel = raw_src.removeprefix("../../")
            flatpak_dst = f"/app/Resources/{raw_dst}"
            appimage_dst = f"$RES_DIR/{raw_dst}"

            if "*" in raw_src:
                matches = list(tauri_src_dir.glob(raw_src))
                self.assertTrue(matches, f"Glob resource matched nothing on disk: {raw_src}")
                self.assertIn(repo_rel, flatpak_text, f"Flatpak missing glob {repo_rel}")
                self.assertIn(flatpak_dst, flatpak_text, f"Flatpak missing glob dest {flatpak_dst}")
                src_dir_part, glob_part = repo_rel.rsplit("/", 1)
                self.assertIn(
                    f'"$REPO_ROOT/{src_dir_part}"/{glob_part}',
                    appimage_text,
                    f"AppImage missing glob {repo_rel}",
                )
                self.assertIn(appimage_dst, appimage_text, f"AppImage missing glob dest {appimage_dst}")
            else:
                src_file = (tauri_src_dir / raw_src).resolve()
                self.assertTrue(src_file.is_file(), f"Missing resource file on disk: {src_file}")
                is_exec = bool(src_file.stat().st_mode & 0o111)
                flatpak_mode = "-Dm755" if is_exec else "-Dm644"
                appimage_mode = "-m755" if is_exec else "-m644"

                self.assertIn(
                    f"install {flatpak_mode} ../{repo_rel} {flatpak_dst}",
                    flatpak_text,
                    f"Flatpak missing staged resource {repo_rel} -> {flatpak_dst} ({flatpak_mode})",
                )
                self.assertIn(
                    f'install {appimage_mode} "$REPO_ROOT/{repo_rel}" "{appimage_dst}"',
                    appimage_text,
                    f"AppImage missing staged resource {repo_rel} -> {appimage_dst} ({appimage_mode})",
                )


class MigrationBlueprintDocTests(unittest.TestCase):
    def test_libslirp_passt_migration_doc_cites_verified_paths_and_links(self) -> None:
        self.assertTrue(MIGRATION_DOC.is_file(), f"Missing {MIGRATION_DOC}")
        text = MIGRATION_DOC.read_text(encoding="utf8")
        self.assertNotIn("slirp_add_guest_service", text)
        required_tokens = [
            "SheepShaver/src/slirp/libslirp.h",
            "SheepShaver/src/slirp/slirp.c",
            "SheepShaver/src/slirp/tcp_subr.c",
            "SheepShaver/src/Unix/ether_unix.cpp",
            "SheepShaver/src/sheepssl/sheepssl_bridge.cpp",
            "SheepStation/core/src/printer.rs",
            "host_service_attach",
            "sheepssl_attach",
            "slirp_get_dns_addr",
            "slirp_add_guestfwd",
            "SlirpWriteCb",
            "slirp_add_unix",
            "libslirp",
            "passt",
        ]
        for token in required_tokens:
            self.assertIn(token, text)

        for target in re.findall(r"\[[^\]]+\]\(([^)#]+)(?:#[^)]+)?\)", text):
            if target.startswith(("http://", "https://", "mailto:")):
                continue
            resolved = (MIGRATION_DOC.parent / target).resolve()
            self.assertTrue(resolved.exists(), f"Broken relative link in migration doc: {target} -> {resolved}")


class WorkflowPathsTests(unittest.TestCase):
    def test_tool_tests_workflow_covers_packaging_and_migration_doc(self) -> None:
        text = TOOL_TESTS_WORKFLOW.read_text(encoding="utf8")
        for event in ("push:", "pull_request:"):
            block = text.split("  " + event, 1)[1].split("\n  pull_request:", 1)[0].split("\n\njobs:", 1)[0]
            self.assertIn('"packaging/**"', block, f"{event} paths missing packaging/**")
            self.assertIn(
                '"docs/dev/LIBSLIRP-PASST-MIGRATION.md"',
                block,
                f"{event} paths missing docs/dev/LIBSLIRP-PASST-MIGRATION.md",
            )
            self.assertGreater(
                block.index('"docs/dev/LIBSLIRP-PASST-MIGRATION.md"'),
                block.index('"!**/*.md"'),
                f"{event} LIBSLIRP-PASST-MIGRATION.md must appear after !**/*.md",
            )


if __name__ == "__main__":
    unittest.main()
