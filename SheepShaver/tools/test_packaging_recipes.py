#!/usr/bin/env python3
"""Offline validation tests for M3-11 Homebrew cask and M3-10 Linux recipes."""

from __future__ import annotations

import re
import shutil
import subprocess
import unittest
import xml.etree.ElementTree as ET
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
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
                check=False,
            )
            self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)

    def test_cask_contract_and_verified_zap_paths(self) -> None:
        text = HOMEBREW_CASK.read_text(encoding="utf8")
        self.assertIn('cask "sheepstation" do', text)
        self.assertIn('arch arm: "arm64"', text)
        self.assertIn('depends_on macos: ">= :sonoma"', text)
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
        for mod in ("sdl3", "vde", "libvncserver", "sheepshaver", "sheepstation"):
            self.assertIn(mod, modules_text)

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
        text = APPIMAGE_SCRIPT.read_text(encoding="utf8")
        self.assertTrue(text.startswith("#!/usr/bin/env bash\n"))
        self.assertIn("set -euo pipefail", text)
        for flag in ("--enable-sdl-video", "--enable-sdl-audio", "--enable-jit", "AppDir"):
            self.assertIn(flag, text)
        bash = shutil.which("bash")
        self.assertIsNotNone(bash, "bash must be available to syntax-check build-appimage.sh")
        proc = subprocess.run([bash, "-n", str(APPIMAGE_SCRIPT)], capture_output=True, text=True, check=False)
        self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)


class MigrationBlueprintDocTests(unittest.TestCase):
    def test_libslirp_passt_migration_doc_cites_verified_paths_and_links(self) -> None:
        self.assertTrue(MIGRATION_DOC.is_file(), f"Missing {MIGRATION_DOC}")
        text = MIGRATION_DOC.read_text(encoding="utf8")
        required_tokens = [
            "shared/slirp/libslirp.h",
            "shared/slirp/slirp.c",
            "shared/slirp/tcp_subr.c",
            "shared/Unix/ether_unix.cpp",
            "SheepShaver/src/sheepssl/sheepssl_bridge.cpp",
            "SheepStation/src-tauri/src/printer.rs",
            "host_service_attach",
            "sheepssl_attach",
            "slirp_get_dns_addr",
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


if __name__ == "__main__":
    unittest.main()
