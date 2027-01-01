#!/usr/bin/env python3
"""Units for tools/package-release.py (#2529): the otool parsers and the dylib-closure plan.

These run anywhere (no otool, no build): the planner takes an injected inspector and resolver,
so the cases below are fabricated load commands. The end-to-end check -- stage the real
emulator, build the app, verify nothing still points into /opt/homebrew -- is
`python3 tools/package-release.py` itself, whose VERIFY line is the evidence.

Run: python3 test/test_package_release.py  (or `pnpm test:package-release`)
"""

from __future__ import annotations

import importlib.util
import json
import os
import plistlib
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
from pathlib import Path

HERE = Path(__file__).resolve().parent
SPEC = importlib.util.spec_from_file_location("package_release", HERE.parent / "tools" / "package-release.py")
pr = importlib.util.module_from_spec(SPEC)
assert SPEC.loader is not None
# Registered before exec: dataclasses resolves annotations through sys.modules.
sys.modules["package_release"] = pr
SPEC.loader.exec_module(pr)

OTOOL_L_BINARY = """/x/SheepShaver:
\t/opt/homebrew/opt/vde/lib/libvdeplug.3.dylib (compatibility version 4.0.0, current version 4.1.0)
\t/usr/lib/libSystem.B.dylib (compatibility version 1.0.0, current version 1356.0.0)
\t/opt/homebrew/opt/sdl3/lib/libSDL3.0.dylib (compatibility version 401.0.0, current version 401.14.0)
\t/System/Library/Frameworks/AppKit.framework/Versions/C/AppKit (compatibility version 45.0.0, current version 2685.30.107)
"""

OTOOL_L_DYLIB = """/opt/homebrew/opt/foo/lib/libfoo.1.dylib:
\t/opt/homebrew/opt/foo/lib/libfoo.1.dylib (compatibility version 1.0.0, current version 1.2.0)
\t/opt/homebrew/opt/bar/lib/libbar.2.dylib (compatibility version 2.0.0, current version 2.0.0)
"""

OTOOL_L_LOAD = """/x:
Load command 9
      cmd LC_BUILD_VERSION
  cmdsize 32
 platform 1
    minos 26.2
      sdk 26.4
Load command 14
          cmd LC_RPATH
      cmdsize 32
         path @loader_path/../lib (offset 12)
"""



# Tests that run pr.main() are checked against the real app version (tauri.conf.json), so their
# tags derive from it: a version bump must not turn them into tag-mismatch refusals.
MAIN_TAG = f"v{pr.app_version()}-alpha.4"
OTHER_TAG = f"v{pr.app_version()}-alpha.9"

class Parsers(unittest.TestCase):
    def test_dependencies_skip_the_header_and_own_id(self):
        self.assertEqual(
            pr.parse_otool_deps(OTOOL_L_BINARY),
            ["/opt/homebrew/opt/vde/lib/libvdeplug.3.dylib",
             "/usr/lib/libSystem.B.dylib",
             "/opt/homebrew/opt/sdl3/lib/libSDL3.0.dylib",
             "/System/Library/Frameworks/AppKit.framework/Versions/C/AppKit"])
        own = "/opt/homebrew/opt/foo/lib/libfoo.1.dylib"
        self.assertEqual(pr.parse_otool_deps(OTOOL_L_DYLIB, own),
                         ["/opt/homebrew/opt/bar/lib/libbar.2.dylib"])

    def test_install_id(self):
        self.assertEqual(pr.parse_otool_id("/x/libfoo.dylib:\n/opt/x/libfoo.1.dylib\n"),
                         "/opt/x/libfoo.1.dylib")
        self.assertIsNone(pr.parse_otool_id("/x/SheepShaver:\n"))

    def test_minos_and_rpaths(self):
        self.assertEqual(pr.parse_minos(OTOOL_L_LOAD), "26.2")
        self.assertEqual(pr.parse_rpaths(OTOOL_L_LOAD), ["@loader_path/../lib"])
        self.assertIsNone(pr.parse_minos("/x:\n"))
        self.assertGreater(pr.version_key("26.10"), pr.version_key("26.2"))

    def test_system_libraries_are_not_shipped(self):
        self.assertTrue(pr.is_system("/usr/lib/libc++.1.dylib"))
        self.assertTrue(pr.is_system("/System/Library/Frameworks/Metal.framework/Metal"))
        self.assertFalse(pr.is_system("/opt/homebrew/lib/libSDL3.0.dylib"))
        self.assertFalse(pr.is_system("/usr/local/lib/libSDL3.0.dylib"))


class ClosurePlan(unittest.TestCase):
    def plan(self, graph, minos=None):
        minos = minos or {}

        def inspector(path):
            return pr.MachO(deps=graph[str(path)], own_id=None, rpaths=[], minos=minos.get(str(path)))

        def resolver(ref, loader, executable, rpaths):
            return Path(ref.replace("/opt/homebrew/opt/", "/cellar/"))

        return pr.plan_closure(Path("/exe/SheepShaver"), inspector, resolver)

    def test_walks_transitive_dependencies_once(self):
        # liba -> libb -> libc, and liba -> libc directly: libc ships once.
        graph = {
            "/exe/SheepShaver": ["/opt/homebrew/opt/a/lib/liba.1.dylib",
                                 "/usr/lib/libSystem.B.dylib"],
            "/cellar/a/lib/liba.1.dylib": ["/opt/homebrew/opt/b/lib/libb.2.dylib",
                                           "/opt/homebrew/opt/c/lib/libc.3.dylib"],
            "/cellar/b/lib/libb.2.dylib": ["/opt/homebrew/opt/c/lib/libc.3.dylib"],
            "/cellar/c/lib/libc.3.dylib": [],
        }
        plan = self.plan(graph)
        self.assertEqual(sorted(plan.dylibs), ["liba.1.dylib", "libb.2.dylib", "libc.3.dylib"])
        self.assertEqual(plan.rewrites[Path("/cellar/b/lib/libb.2.dylib")],
                         [("/opt/homebrew/opt/c/lib/libc.3.dylib", "libc.3.dylib")])
        # System references are left alone, not rewritten.
        self.assertEqual([ref for ref, _ in plan.rewrites[Path("/exe/SheepShaver")]],
                         ["/opt/homebrew/opt/a/lib/liba.1.dylib"])

    def test_refuses_two_libraries_with_one_bundle_name(self):
        graph = {
            "/exe/SheepShaver": ["/opt/homebrew/opt/a/lib/libz.1.dylib",
                                 "/opt/homebrew/opt/b/lib/libz.1.dylib"],
            "/cellar/a/lib/libz.1.dylib": [],
            "/cellar/b/lib/libz.1.dylib": [],
        }
        with self.assertRaises(pr.PackagingError):
            self.plan(graph)

    def test_records_every_minos(self):
        graph = {"/exe/SheepShaver": ["/opt/homebrew/opt/a/lib/liba.dylib"],
                 "/cellar/a/lib/liba.dylib": []}
        plan = self.plan(graph, {"/exe/SheepShaver": "26.2", "/cellar/a/lib/liba.dylib": "26.0"})
        self.assertEqual(max(plan.minos.values(), key=pr.version_key), "26.2")


class EngineMarker(unittest.TestCase):
    def test_marker_matches_the_apps_prefix(self):
        # Must stay byte-identical to MARKER_PREFIX in core/src/engine_identity.rs.
        rust = (HERE.parent / "core" / "src" / "engine_identity.rs").read_text()
        self.assertIn('b"' + pr.ENGINE_MARKER.decode() + '"', rust)

    def test_marker_detection(self):
        import tempfile
        with tempfile.TemporaryDirectory() as tmp:
            marked = Path(tmp) / "marked"
            marked.write_bytes(b"\0" * 100 + b"NewSheep-Engine-Marker/1\0")
            plain = Path(tmp) / "plain"
            plain.write_bytes(b"SheepShaver (C) 1997-2008\0")
            self.assertTrue(pr.has_engine_marker(marked))
            self.assertFalse(pr.has_engine_marker(plain))


class Overlay(unittest.TestCase):
    def test_overlay_maps_contents_paths_and_minimum_version(self):
        staged = {pr.HELPER_BINARY_REL: Path(f"/s/{pr.HELPER_BINARY_REL}"),
                  f"{pr.HELPER_FRAMEWORKS_REL}/libSDL3.0.dylib": Path(f"/s/{pr.HELPER_FRAMEWORKS_REL}/libSDL3.0.dylib")}
        mac = pr.overlay(staged, "26.2")["bundle"]["macOS"]
        self.assertEqual(mac["files"][pr.HELPER_BINARY_REL], f"/s/{pr.HELPER_BINARY_REL}")
        self.assertEqual(mac["minimumSystemVersion"], "26.2")
        self.assertNotIn("minimumSystemVersion", pr.overlay(staged, None)["bundle"]["macOS"])


class ReleaseDeployment(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.app = Path(self.tmp.name) / "SheepStation.app"
        (self.app / "Contents/MacOS").mkdir(parents=True)
        self.plist("26.2")

    def plist(self, target):
        (self.app / "Contents/Info.plist").write_bytes(
            plistlib.dumps({"LSMinimumSystemVersion": target}))

    def macho(self, name):
        path = self.app / "Contents" / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(b"\xcf\xfa\xed\xfe")
        return path

    def inspector(self, values):
        return lambda path: pr.MachO([], None, [], values[path.name])

    def test_compatibility_floor_allows_older_dependencies(self):
        self.macho("MacOS/SheepStation")
        self.macho(pr.HELPER_BINARY_REL)
        values = {"SheepStation": "26.2", "SheepShaver": "26.2.0"}
        self.assertEqual(pr.deployment_problems(self.app, self.inspector(values)), [])

    def test_rejects_newer_dependency_even_when_plist_matches(self):
        self.macho(pr.HELPER_BINARY_REL)
        failures = pr.deployment_problems(self.app, self.inspector({"SheepShaver": "27.0"}))
        self.assertEqual(len(failures), 1)
        self.assertIn("SheepShaver", failures[0])

    def test_rejects_raised_or_lowered_plist_and_unknown_engine_minos(self):
        self.macho(pr.HELPER_BINARY_REL)
        for declared in ("27.0", "26.0"):
            self.plist(declared)
            failures = pr.deployment_problems(self.app, self.inspector({"SheepShaver": None}))
            self.assertEqual(len(failures), 2)
            self.assertIn("LSMinimumSystemVersion", failures[0])
            self.assertIn("unknown", failures[1])

    def test_checks_all_load_command_targets_and_old_macos_command(self):
        self.macho(pr.HELPER_BINARY_REL)
        with patch.object(pr, "run", return_value=(
                "cmd LC_BUILD_VERSION\n minos 26.0\n"
                "cmd LC_VERSION_MIN_MACOSX\n cmdsize 16\n version 27.0\n")):
            self.assertEqual(len(pr.deployment_problems(self.app)), 1)

    def test_build_overrides_host_deployment_target(self):
        with patch.dict(os.environ, {"MACOSX_DEPLOYMENT_TARGET": "27.0"}), \
                patch.object(pr.subprocess, "run") as run:
            run.return_value.returncode = 0
            pr.build(Path("/overlay.json"), {"MACOSX_DEPLOYMENT_TARGET": "28.0"})
        self.assertEqual(run.call_args.kwargs["env"]["MACOSX_DEPLOYMENT_TARGET"], "26.2")


class Licences(unittest.TestCase):
    """The licence step on a fabricated Cellar in a temp dir: no Homebrew, no HOME needed."""

    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, self.tmp)
        self.cellar = self.tmp / "Cellar"
        self.repo = self.tmp / "repo"
        self.repo.mkdir()
        (self.repo / "COPYING.GPLv3").write_bytes((pr.REPO_ROOT / "COPYING.GPLv3").read_bytes())
        (self.repo / "COPYING").write_text("GNU GENERAL PUBLIC LICENSE\nVersion 2\n")
        (self.repo / "COPYRIGHT").write_text("SheepShaver (C) Christian Bauer\n")
        (self.repo / "CREDITS.md").write_text("# Credits\n")
        (self.repo / "SheepShaver/src/slirp").mkdir(parents=True)
        (self.repo / "SheepShaver/src/slirp/COPYRIGHT").write_text("Danny Gasparovski\n")

    def keg(self, name, version, dylibs, files=(), doc=None, spdx=None):
        keg = self.cellar / name / version
        (keg / "lib").mkdir(parents=True)
        for dylib in dylibs:
            (keg / "lib" / dylib).write_bytes(b"\xcf\xfa\xed\xfe")
        for filename, text in files:
            (keg / filename).write_text(text)
        for filename, text in (doc or {}).items():
            (keg / "share" / "doc" / name).mkdir(parents=True, exist_ok=True)
            (keg / "share" / "doc" / name / filename).write_text(text)
        if spdx:
            (keg / "sbom.spdx.json").write_text(json.dumps({"packages": [
                {"name": name, "licenseConcluded": spdx,
                 "downloadLocation": f"https://example.org/{name}.tar.gz"}]}))
        return {dylib: keg / "lib" / dylib for dylib in dylibs}

    def test_finds_root_doc_and_linked_licence_files(self):
        dylibs = {}
        dylibs.update(self.keg("sdl3", "3.4.14", ["libSDL3.0.dylib"],
                               [("LICENSE.txt", "zlib")], spdx="Zlib"))
        dylibs.update(self.keg("vde", "2.3.3", ["libvdeplug.3.dylib"],
                               [("COPYING", "GPL"), ("COPYING.libvdeplug", "LGPL"),
                                ("README", "not a licence")]))
        # libjpeg-turbo's LICENSE.md points at README.ijg, where the IJG licence text lives.
        dylibs.update(self.keg("jpeg-turbo", "3.2.0", ["libjpeg.8.dylib"],
                               [("LICENSE.md", "see [README.ijg](README.ijg)")],
                               doc={"LICENSE.md": "see [README.ijg](README.ijg)",
                                    "README.ijg": "IJG terms"}))
        packages = {p.name: p for p in pr.collect_licences(dylibs)}
        self.assertEqual(sorted(packages), ["jpeg-turbo", "sdl3", "vde"])
        self.assertEqual([f.name for f in packages["vde"].files], ["COPYING", "COPYING.libvdeplug"])
        self.assertEqual(sorted(f.name for f in packages["jpeg-turbo"].files),
                         ["LICENSE.md", "README.ijg"])
        self.assertEqual(packages["sdl3"].spdx, "Zlib")

    def test_one_keg_supplying_two_dylibs_ships_one_notice(self):
        dylibs = self.keg("vde", "2.3.3", ["libvdeplug.3.dylib", "libvdehist.0.dylib"],
                          [("COPYING", "GPL"), ("COPYING.libvdeplug", "LGPL")],
                          spdx="GPL-2.0-or-later AND LGPL-2.1-or-later")
        [package] = pr.collect_licences(dylibs)
        self.assertEqual(package.dylibs, ["libvdehist.0.dylib", "libvdeplug.3.dylib"])

    def test_keg_without_licence_text_is_an_error(self):
        dylibs = self.keg("sdl3", "3.4.14", ["libSDL3.0.dylib"], [("LICENSE.txt", "zlib")],
                          spdx="Zlib")
        dylibs.update(self.keg("mystery", "1.0", ["libmystery.1.dylib"], [("README", "hi")]))
        with self.assertRaises(pr.PackagingError) as caught:
            pr.collect_licences(dylibs)
        self.assertIn("mystery 1.0", str(caught.exception))
        self.assertIn("libmystery.1.dylib", str(caught.exception))
        # And the stage step does not leave a partial notice set behind.
        stage = self.tmp / "stage"
        with self.assertRaises(pr.PackagingError):
            pr.stage_licences(dylibs, stage, self.repo)
        self.assertFalse((stage / "Licenses").exists())

    def test_dylib_outside_any_keg_is_an_error(self):
        loose = self.tmp / "usr-local" / "lib" / "libfoo.1.dylib"
        loose.parent.mkdir(parents=True)
        loose.write_bytes(b"")
        with self.assertRaises(pr.PackagingError) as caught:
            pr.collect_licences({"libfoo.1.dylib": loose})
        self.assertIn("not from a Homebrew keg", str(caught.exception))

    def test_missing_own_licence_is_an_error(self):
        dylibs = self.keg("sdl3", "3.4.14", ["libSDL3.0.dylib"], [("LICENSE.txt", "zlib")],
                          spdx="Zlib")
        (self.repo / "COPYING").unlink()
        with self.assertRaises(pr.PackagingError):
            pr.stage_licences(dylibs, self.tmp / "stage", self.repo)

    def test_invalid_launcher_licence_blocks_staging(self):
        notice = self.repo / "COPYING.GPLv3"
        notice.unlink()
        for content in (None, b"", b"  \n"):
            with self.subTest(content=content):
                if content is not None:
                    notice.write_bytes(content)
                with self.assertRaisesRegex(pr.PackagingError, "COPYING[.]GPLv3"):
                    pr.stage_licences({}, self.tmp / "stage", self.repo)

    def test_stage_writes_notices_index_and_bundle_paths(self):
        dylibs = self.keg("sdl3", "3.4.14", ["libSDL3.0.dylib"], [("LICENSE.txt", "zlib")],
                          spdx="Zlib")
        dylibs.update(self.keg("vde", "2.3.3", ["libvdeplug.3.dylib"],
                               [("COPYING", "GPL"), ("COPYING.libvdeplug", "LGPL")],
                               spdx="GPL-2.0-or-later AND LGPL-2.1-or-later"))
        staged = pr.stage_licences(dylibs, self.tmp / "stage", self.repo)
        self.assertEqual(sorted(staged), [
            "Resources/Licenses/NewSheep/COPYING",
            "Resources/Licenses/NewSheep/COPYING.GPLv3",
            "Resources/Licenses/NewSheep/COPYRIGHT",
            "Resources/Licenses/NewSheep/CREDITS.md",
            "Resources/Licenses/NewSheep/slirp/COPYRIGHT",
            "Resources/Licenses/README.txt",
            "Resources/Licenses/sdl3-3.4.14/LICENSE.txt",
            "Resources/Licenses/vde-2.3.3/COPYING",
            "Resources/Licenses/vde-2.3.3/COPYING.libvdeplug",
        ])
        index = staged["Resources/Licenses/README.txt"].read_text()
        for needle in ("libSDL3.0.dylib", "libvdeplug.3.dylib", "Zlib",
                       "GPL-2.0-or-later AND LGPL-2.1-or-later",
                       "https://example.org/sdl3.tar.gz", pr.REPO_URL):
            self.assertIn(needle, index)
        self.assertIn("vde", index.split("Source code")[1])
        # The app itself is GPL-2.0-or-later (package.json / Cargo.toml), like the engine;
        # the index must say so, not only name SheepShaver.
        self.assertIn("SheepStation and SheepShaver / NewSheep: GNU GPL version 2", index)
        self.assertIn("GNU GPL version 3 (COPYING.GPLv3)", index)
        self.assertIn("Version 3, 29 June 2007", staged["Resources/Licenses/NewSheep/COPYING.GPLv3"].read_text())
        # The source offer must name the public repository, never the private archive (#3646).
        self.assertNotIn("khawkins98/NewSheep", index)

    def test_index_names_an_explicit_source_offer_and_tag(self):
        dylibs = self.keg("sdl3", "3.4.14", ["libSDL3.0.dylib"], [("LICENSE.txt", "zlib")],
                          spdx="Zlib")
        staged = pr.stage_licences(dylibs, self.tmp / "stage", self.repo,
                                   source_url="https://github.com/owner/archive",
                                   release_tag="v0.1.0-alpha.4")
        index = staged["Resources/Licenses/README.txt"].read_text()
        self.assertIn("  Source: https://github.com/owner/archive", index)
        self.assertIn("repository https://github.com/owner/archive (release tag v0.1.0-alpha.4).", index)
        self.assertNotIn(pr.REPO_URL, index)

    def test_source_offer_repo_matches_the_app_constants(self):
        # One public repository URL per language (#3651): the GPL source offer written here must
        # agree with the app's TypeScript and Rust `PROJECT_REPO_URL`, so the cutover cannot leave
        # the shipped notice pointing somewhere the app does not.
        import re
        app = HERE.parent
        ts = (app / "src" / "shared" / "project-links.ts").read_text()
        rust = (app / "src-tauri" / "src" / "lib.rs").read_text()
        ts_url = re.search(r'export const PROJECT_REPO_URL = "([^"]+)";', ts)
        rust_url = re.search(r'const PROJECT_REPO_URL: &str = "([^"]+)";', rust)
        self.assertIsNotNone(ts_url)
        self.assertIsNotNone(rust_url)
        self.assertEqual(pr.REPO_URL, ts_url.group(1))
        self.assertEqual(pr.REPO_URL, rust_url.group(1))

    def test_verify_flags_a_dylib_missing_from_the_index(self):
        app = self.tmp / "SheepStation.app"
        (app / "Contents" / "Frameworks").mkdir(parents=True)
        (app / "Contents" / "Frameworks" / "libSDL3.0.dylib").write_bytes(b"")
        self.assertEqual(len(pr.licence_problems(app)), 1)  # no index at all
        licences = app / "Contents" / "Resources" / "Licenses"
        (licences / "NewSheep").mkdir(parents=True)
        (licences / "NewSheep" / "COPYING").write_text("GPL")
        (licences / "NewSheep" / "COPYING.GPLv3").write_text("GPLv3")
        (licences / "README.txt").write_text("sdl3-3.4.14/\n  Provides: libSDL3.0.dylib\n")
        self.assertEqual(pr.licence_problems(app), [])
        (app / "Contents" / "Frameworks" / "libvdeplug.3.dylib").write_bytes(b"")
        self.assertEqual(pr.licence_problems(app),
                         ["Frameworks/libvdeplug.3.dylib has no entry in "
                          "Contents/Resources/Licenses/README.txt"])


MACHO_BYTES = b"\xcf\xfa\xed\xfe" + b"\0" * 28
# #47: a release engine also carries the HTML simplifier pair (capability + one Auto marker).
SIMPLIFY_MARKERS = pr.SHEEPSSL_SIMPLIFY_CAPABILITY + b"\0" + pr.SHEEPSSL_SIMPLIFY_AUTO_MARKERS[0]


def make_tar(path: Path, entries: dict[str, bytes | str]) -> Path:
    """A tarball whose entries are files (bytes) or symlinks (str target)."""
    import io
    import tarfile
    with tarfile.open(path, "w:gz") as tar:
        for name, payload in entries.items():
            info = tarfile.TarInfo(name)
            if isinstance(payload, str):
                info.type = tarfile.SYMTYPE
                info.linkname = payload
                tar.addfile(info)
            else:
                info.size = len(payload)
                info.mode = 0o755
                tar.addfile(info, io.BytesIO(payload))
    return path


class RetiredLauncherAndPython(unittest.TestCase):
    """#98 1A/1B: verify_app enforces zero bundled CPython and zero wrapper scripts."""

    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="pkg-release-retired-"))
        self.addCleanup(shutil.rmtree, self.tmp, True)

    def _minimal_resources_app(self):
        app = self.tmp / "SheepStation.app"
        res = app / "Contents" / "Resources"
        (res / "ether-ndrv").mkdir(parents=True)
        (res / "docs").mkdir(parents=True)
        (res / "ether-ndrv" / "ethernet-pci.pef").write_bytes(b"pef")
        (res / "docs" / "FAQ.md").write_text("# FAQ\n")
        return app

    def test_clean_app_passes_retired_launcher_problems(self):
        app = self._minimal_resources_app()
        self.assertEqual(pr.retired_launcher_problems(app), [])

    def test_rejects_bundled_python_directory(self):
        app = self._minimal_resources_app()
        py = app / "Contents" / "Resources" / "python" / "bin" / "python3"
        py.parent.mkdir(parents=True)
        py.write_text("#!/bin/sh\n")
        problems = pr.retired_launcher_problems(app)
        self.assertTrue(any("Contents/Resources/python" in p for p in problems), problems)

    def test_rejects_bundled_launcher_or_py_scripts(self):
        app = self._minimal_resources_app()
        launcher = app / "Contents" / "Resources" / "launcher" / "SheepShaver" / "tools" / "sheep"
        launcher.parent.mkdir(parents=True)
        launcher.write_text("#!/bin/sh\n")
        py = app / "Contents" / "Resources" / "helper.py"
        py.write_text("print('hi')\n")
        problems = pr.retired_launcher_problems(app)
        self.assertTrue(any("Contents/Resources/launcher" in p for p in problems), problems)
        self.assertTrue(any("helper.py" in p for p in problems), problems)


def crate_package(root: Path, name: str, version: str, licence="MIT", files=("LICENSE-MIT",),
                  source="registry+https://github.com/rust-lang/crates.io-index", authors=()):
    """A cargo-metadata `packages[]` entry whose source dir is a real temp dir."""
    crate_dir = root / "registry" / "src" / "index.crates.io-0" / f"{name}-{version}"
    crate_dir.mkdir(parents=True, exist_ok=True)
    (crate_dir / "Cargo.toml").write_text(f'[package]\nname = "{name}"\n')
    for filename in files:
        (crate_dir / filename).write_text(f"{licence} text for {name}\n")
    return {"id": f"{name} {version}", "name": name, "version": version, "license": licence,
            "license_file": None, "source": source, "authors": list(authors),
            "repository": f"https://example.org/{name}",
            "manifest_path": str(crate_dir / "Cargo.toml")}


def node(package_id, *deps):
    """A cargo-metadata resolve node; each dep is (id, kind) with kind None/'build'/'dev'."""
    return {"id": package_id, "deps": [
        {"pkg": dep, "dep_kinds": [{"kind": kind, "target": None}]} for dep, kind in deps]}


def npm_package(node_modules: Path, name: str, version: str, licence="MIT",
                files=(("LICENSE", "MIT text"),)) -> Path:
    """A package in pnpm's layout: node_modules/.pnpm/<name>@<v>/node_modules/<name>."""
    store = node_modules / ".pnpm" / f"{name.replace('/', '+')}@{version}" / "node_modules"
    directory = store / name
    (directory / "dist").mkdir(parents=True)
    (directory / "package.json").write_text(json.dumps(
        {"name": name, "version": version, "license": licence}))
    # A nested, nameless package.json (as "type": "module" stubs are) must not end the lookup.
    (directory / "dist" / "package.json").write_text('{"type": "module"}')
    (directory / "dist" / "index.js").write_text("export {}\n")
    for filename, text in files:
        (directory / filename).write_text(text)
    return directory


class AppDependencyNotices(unittest.TestCase):
    """#2549: notices for the Rust crates and npm packages inside the SheepStation executable.

    Fabricated cargo metadata, pnpm listings, node_modules trees and apps in a temp dir: no cargo,
    pnpm, node or network. Runs the same with HOME empty and PATH=/usr/bin:/bin."""

    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="pkg-release-deps-"))
        self.addCleanup(shutil.rmtree, self.tmp, True)
        self.texts = self.tmp / "texts"
        self.texts.mkdir()
        (self.texts / "MIT.txt").write_text("MIT License\n\nCopyright (c) <year> <copyright holders>\n\nPermission...\n")
        (self.texts / "MPL-2.0.txt").write_text("Mozilla Public License Version 2.0\n")

    def metadata(self):
        """root -> a (normal) -> d (normal); root -> b (build) -> e; root -> c (dev); a -> f (build)."""
        packages = [crate_package(self.tmp, n, "1.0.0") for n in "abcdef"]
        packages.append({"id": "silicon-sheep 0.1.0", "name": "silicon-sheep", "version": "0.1.0",
                         "license": None, "source": None, "authors": [], "manifest_path": "/x"})
        nodes = [node("silicon-sheep 0.1.0", ("a 1.0.0", None), ("b 1.0.0", "build"),
                      ("c 1.0.0", "dev")),
                 node("a 1.0.0", ("d 1.0.0", None), ("f 1.0.0", "build")),
                 node("b 1.0.0", ("e 1.0.0", None)),
                 node("c 1.0.0"), node("d 1.0.0"), node("e 1.0.0"), node("f 1.0.0")]
        return {"packages": packages, "resolve": {"root": "silicon-sheep 0.1.0", "nodes": nodes}}

    def test_shipped_crates_follow_normal_edges_only(self):
        crates = pr.shipped_crates(self.metadata())
        self.assertEqual([c.name for c in crates], ["a", "d"])
        self.assertEqual(crates[0].files, ["LICENSE-MIT"])
        self.assertEqual(crates[0].bundle_dir, "rust/a-1.0.0")

    def test_core_is_first_party_but_its_normal_dependencies_ship(self):
        metadata = self.metadata()
        core = metadata["packages"][0]
        core.update(name="sheepstation-core", source=None,
                    manifest_path=str(pr.APP_ROOT / "core/Cargo.toml"))
        metadata["workspace_members"] = [core["id"]]
        self.assertEqual([c.name for c in pr.shipped_crates(metadata)], ["d"])
        core["manifest_path"] = str(self.tmp / "impostor/Cargo.toml")
        with self.assertRaisesRegex(pr.PackagingError, "path dependency"):
            pr.shipped_crates(metadata)

    def test_a_path_dependency_is_refused(self):
        metadata = self.metadata()
        metadata["packages"][0]["source"] = None
        with self.assertRaisesRegex(pr.PackagingError, "path dependency"):
            pr.shipped_crates(metadata)

    def test_licence_file_search(self):
        root = self.tmp / "pkg"
        for rel in ("LICENSE-MIT", "COPYING", "UNLICENSE", "AUTHORS", "LICENSE.spdx",
                    "docs/LICENSE.MPL-2.0", "vendor/pako/LICENSE",
                    "src/license.rs", "tests/LICENSE", "a/b/c/LICENSE", "README.md"):
            (root / rel).parent.mkdir(parents=True, exist_ok=True)
            (root / rel).write_text("text\n")
        self.assertEqual(pr.package_licence_files(root), [
            "AUTHORS", "COPYING", "LICENSE-MIT", "LICENSE.spdx", "UNLICENSE",
            "docs/LICENSE.MPL-2.0", "vendor/pako/LICENSE"])
        (root / "LICENSE.spdx").write_text("SPDXVersion: SPDX-2.1\nPackageLicenseDeclared: MIT\n")
        self.assertFalse(pr.is_licence_text(root / "LICENSE.spdx"))
        self.assertFalse(pr.is_licence_text(root / "AUTHORS"))
        self.assertTrue(pr.is_licence_text(root / "COPYING"))
        (root / "COPYING").write_text("  \n")
        self.assertFalse(pr.is_licence_text(root / "COPYING"))

    def bare_crate(self, name="objc2", licence="MIT", authors=("Mads Marquart <m@example.org>",)):
        package = crate_package(self.tmp, name, "0.6.4", licence, files=(), authors=authors)
        metadata = {"packages": [package, {"id": "root", "name": "root", "version": "0",
                                           "source": None, "manifest_path": "/x"}],
                    "resolve": {"root": "root", "nodes": [node("root", (package["id"], None)),
                                                          node(package["id"])]}}
        return pr.shipped_crates(metadata)

    def test_crate_without_licence_text_stops_packaging(self):
        crates = self.bare_crate()
        with self.assertRaises(pr.PackagingError) as caught:
            pr.apply_overrides(crates, {"cargo": {}, "npm": {}}, self.texts)
        self.assertIn("objc2 0.6.4", str(caught.exception))
        self.assertIn("overrides.json", str(caught.exception))

    def test_override_supplies_the_standard_text_with_the_holder(self):
        crates = self.bare_crate()
        overrides = {"cargo": {"objc2": {"declared": "MIT", "use": "MIT", "why": "root-only"}}}
        self.assertEqual(pr.apply_overrides(crates, overrides, self.texts), [])
        texts = pr.override_texts(crates[0], self.texts)
        self.assertIn("Copyright (c) Mads Marquart\n", texts["MIT.txt"])  # authors, email dropped
        self.assertNotIn("<year>", texts["MIT.txt"])
        self.assertIn("root-only", texts["NOTICE-SheepStation.txt"])

    def test_override_for_a_relicensed_crate_or_missing_holder_is_refused(self):
        overrides = {"cargo": {"objc2": {"declared": "MIT", "use": "MIT"}}}
        with self.assertRaisesRegex(pr.PackagingError, "now declares 'Apache-2.0'"):
            pr.apply_overrides(self.bare_crate(licence="Apache-2.0"), overrides, self.texts)
        with self.assertRaisesRegex(pr.PackagingError, "needs a copyright holder"):
            pr.apply_overrides(self.bare_crate(authors=()), overrides, self.texts)
        # MPL-2.0's text has no holder line, so no holder is needed.
        mpl = {"cargo": {"selectors": {"declared": "MPL-2.0", "use": "MPL-2.0"}}}
        pr.apply_overrides(self.bare_crate("selectors", "MPL-2.0", authors=()), mpl, self.texts)

    def test_unneeded_override_is_reported(self):
        crates = pr.shipped_crates(self.metadata())
        overrides = {"cargo": {"a": {"declared": "MIT", "use": "MIT"}}}
        self.assertEqual(pr.apply_overrides(crates, overrides, self.texts), ["cargo a"])
        self.assertIsNone(crates[0].override)

    def test_committed_overrides_are_well_formed(self):
        overrides = pr.load_overrides()
        for kind in ("cargo", "npm"):
            for name, entry in overrides[kind].items():
                self.assertTrue((pr.APP_LICENCE_DATA / "texts" / f"{entry['use']}.txt").is_file(),
                                f"{kind} {name}")
                self.assertTrue(entry.get("declared") and entry.get("why"), f"{kind} {name}")

    def npm_tree(self):
        """An app root with pnpm's layout: html2canvas inlines css-line-break; foo is unbundled."""
        app_root = self.tmp / "app"
        modules = app_root / "node_modules"
        html2canvas = npm_package(modules, "html2canvas", "1.4.1")
        css = npm_package(modules, "css-line-break", "2.1.0")
        foo = npm_package(modules, "foo", "1.0.0")
        vite = npm_package(modules, "vite", "8.0.0", files=(("LICENSE.md", "MIT"),))
        # pnpm links a package's dependencies beside it in its store dir; rolldown is reachable
        # only from vite, not from the app root.
        (vite.parent / "rolldown").symlink_to(npm_package(modules, "rolldown", "1.0.0"))
        (modules / "vite").symlink_to(vite)
        (app_root / "src").mkdir()
        (app_root / "src" / "main.ts").write_text("")
        listing = [{"dependencies": {
            "html2canvas": {"version": "1.4.1", "path": str(html2canvas), "dependencies": {
                "css-line-break": {"version": "2.1.0", "path": str(css)}}},
            "foo": {"version": "1.0.0", "path": str(foo)}}}]
        ids = [str(app_root / "src" / "main.ts"), str(html2canvas / "dist" / "index.js") + "?x",
               "\0vite/preload-helper.js", "\0rolldown/runtime.js"]
        return app_root, listing, ids

    def test_npm_set_is_the_bundle_plus_its_production_closure(self):
        app_root, listing, ids = self.npm_tree()
        graph = pr.prod_graph(listing, {"html2canvas": "^1", "foo": "1"})
        npm, not_bundled = pr.shipped_npm(ids, graph, app_root)
        self.assertEqual([(d.name, d.version) for d in npm], [
            ("css-line-break", "2.1.0"), ("html2canvas", "1.4.1"),
            ("rolldown", "1.0.0"), ("vite", "8.0.0")])
        self.assertEqual(not_bundled, [("foo", "1.0.0")])
        self.assertEqual(npm[1].files, ["LICENSE"])

    def test_npm_unknowns_are_refused(self):
        app_root, listing, ids = self.npm_tree()
        graph = pr.prod_graph(listing)
        with self.assertRaisesRegex(pr.PackagingError, "virtual module"):
            pr.shipped_npm(ids + ["\0mystery/helper.js"], graph, app_root)
        with self.assertRaisesRegex(pr.PackagingError, "outside SheepStation"):
            pr.shipped_npm(ids + [str(self.tmp / "elsewhere.js")], graph, app_root)
        with self.assertRaisesRegex(pr.PackagingError, "pnpm install"):
            pr.prod_graph([{}], {"html2canvas": "^1"})

    def built_app(self, crates, npm, not_bundled, binary=b""):
        app = self.tmp / "SheepStation.app"
        if app.exists():
            shutil.rmtree(app)
        contents = app / "Contents"
        (contents / "MacOS").mkdir(parents=True)
        import plistlib
        with (contents / "Info.plist").open("wb") as handle:
            plistlib.dump({"CFBundleExecutable": "SheepStation"}, handle)
        (contents / "MacOS" / "SheepStation").write_bytes(binary)
        (contents / pr.LICENCE_DIR).mkdir(parents=True)
        (contents / pr.LICENCE_DIR / pr.LICENCE_INDEX).write_text("dylibs\n")
        result = pr.install_app_dependency_notices(app, crates, npm, not_bundled)
        return app, result

    def test_install_writes_notices_index_and_manifest_and_verify_accepts_it(self):
        crates = pr.shipped_crates(self.metadata())
        app_root, listing, ids = self.npm_tree()
        graph = pr.prod_graph(listing)
        npm, not_bundled = pr.shipped_npm(ids, graph, app_root)
        binary = (b"\0/Users/x/.cargo/registry/src/index.crates.io-1949cf8c/a-1.0.0/src/lib.rs\0"
                  b"/rustc/abc/library/core/src/x.rs\0")
        app, result = self.built_app(crates, npm, not_bundled, binary)
        self.assertEqual((result["crates"], result["npm"]), (2, 4))
        licences = app / "Contents" / pr.LICENCE_DIR
        self.assertTrue((licences / "rust" / "d-1.0.0" / "LICENSE-MIT").is_file())
        self.assertTrue((licences / "npm" / "html2canvas-1.4.1" / "LICENSE").is_file())
        index = (licences / pr.LICENCE_INDEX).read_text()
        self.assertTrue(index.startswith("dylibs\n"))
        self.assertIn("rust/a-1.0.0/  MIT", index)
        self.assertIn("npm/vite-8.0.0/  vite 8.0.0  MIT", index)
        manifest = json.loads((licences / pr.DEP_MANIFEST).read_text())
        self.assertEqual(manifest["npm_not_bundled"], [{"name": "foo", "version": "1.0.0"}])

        verify = lambda **kw: pr.app_dependency_problems(
            app, kw.get("metadata", self.metadata), kw.get("listing", lambda: listing))
        # package.json "dependencies" is read from the real checkout: give the fake listing the
        # real names so prod_graph's install check passes.
        real = json.loads((pr.APP_ROOT / "package.json").read_text())["dependencies"]
        for name in real:
            listing[0]["dependencies"].setdefault(
                name, {"version": "0", "path": str(self.tmp)})
        manifest["npm_not_bundled"] += [{"name": n, "version": "0"} for n in real]
        (licences / pr.DEP_MANIFEST).write_text(json.dumps(manifest))
        self.assertEqual(verify(), [])

        gui = app / "Contents" / "MacOS" / "SheepStation"
        for marker in (b"NS_UNCLASSIC_KIT", b"/unclassic/debian/provision.py",
                       b"/unclassic/supervisor/Cargo.toml"):
            gui.write_bytes(binary + marker)
            self.assertEqual(verify(), ["Contents/MacOS/SheepStation contains the Unclassic development bridge"])
        gui.write_bytes(binary)

        # A crate the binary carries but the notices do not.
        (app / "Contents" / "MacOS" / "SheepStation").write_bytes(
            binary + b"/registry/src/index.crates.io-1/objc2-app-kit-0.3.2/src/x.rs")
        self.assertEqual(verify(), ["Contents/MacOS/SheepStation contains crate objc2-app-kit "
                                    "0.3.2, which has no licence notice"])
        (app / "Contents" / "MacOS" / "SheepStation").write_bytes(binary)

        # A crate Cargo.lock adds after packaging.
        def more_crates():
            metadata = self.metadata()
            metadata["resolve"]["nodes"][1]["deps"].append(
                {"pkg": "e 1.0.0", "dep_kinds": [{"kind": None}]})
            return metadata
        self.assertEqual(verify(metadata=more_crates),
                         ["crate e 1.0.0 (Cargo.lock) has no licence notice in this app"])

        # A production npm package that is neither noticed nor recorded as unbundled.
        listing[0]["dependencies"]["bar"] = {"version": "2.0.0", "path": str(self.tmp)}
        self.assertEqual(len(verify()), 1)
        self.assertIn("npm package bar 2.0.0", verify()[0])
        del listing[0]["dependencies"]["bar"]

        # A notice directory that lost its text, and tooling that cannot run.
        shutil.rmtree(licences / "rust" / "d-1.0.0")
        def no_cargo():
            raise pr.PackagingError("cargo not found")
        problems = verify(metadata=no_cargo)
        self.assertIn("Resources/Licenses/rust/d-1.0.0/ has no licence text", problems)
        self.assertTrue(any("cannot list the crates" in p for p in problems), problems)

    def test_verify_refuses_an_app_without_dependency_notices(self):
        app = self.tmp / "Old.app"
        (app / "Contents" / pr.LICENCE_DIR).mkdir(parents=True)
        problems = pr.app_dependency_problems(app, None, None)
        self.assertEqual(len(problems), 1)
        self.assertIn("#2549", problems[0])

    def test_blind_binary_witness_is_a_problem(self):
        crates = pr.shipped_crates(self.metadata())
        app, _ = self.built_app(crates, [], [], binary=b"stripped")
        problems = pr.app_dependency_problems(
            app, self.metadata, lambda: [{"dependencies": {
                n: {"version": "0", "path": "/x"} for n in
                json.loads((pr.APP_ROOT / "package.json").read_text())["dependencies"]}}])
        self.assertTrue(any("blind" in p for p in problems), problems)

    def test_crate_paths_in_binary(self):
        data = (b"/home/u/.cargo/registry/src/index.crates.io-6f17d22bba15001f/"
                b"objc2-app-kit-0.3.2/src/a.rs\0/registry/src/x/serde_json-1.0.140/src/de.rs"
                b"\0/registry/src/x/windows-0.61.0-rc.1/src/lib.rs")
        self.assertEqual(pr.crates_in_binary(data), {
            ("objc2-app-kit", "0.3.2"), ("serde_json", "1.0.140"), ("windows", "0.61.0-rc.1")})

    def test_copyleft_is_flagged(self):
        crates = self.bare_crate("selectors", "MPL-2.0", authors=())
        self.assertEqual(pr.copyleft_of(crates), ["selectors 0.6.4 (MPL-2.0)"])


class BundledUnar(unittest.TestCase):
    """Bundling, LGPL licence harvesting, closure, and verification for `unar`."""

    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, self.tmp)
        self.cellar = self.tmp / "Cellar"
        self.repo = self.tmp / "repo"
        self.repo.mkdir()
        (self.repo / "COPYING.GPLv3").write_bytes((pr.REPO_ROOT / "COPYING.GPLv3").read_bytes())
        (self.repo / "COPYING").write_text("GNU GENERAL PUBLIC LICENSE\nVersion 2\n")
        (self.repo / "COPYRIGHT").write_text("SheepShaver (C) Christian Bauer\n")
        (self.repo / "CREDITS.md").write_text("# Credits\n")
        (self.repo / "SheepShaver/src/slirp").mkdir(parents=True)
        (self.repo / "SheepShaver/src/slirp/COPYRIGHT").write_text("Danny Gasparovski\n")

    def fake_unar_keg(self, *, version="1.10.8_7", with_license=True, spdx="LGPL-2.1-or-later"):
        keg = self.cellar / "unar" / version
        (keg / "bin").mkdir(parents=True)
        binary = keg / "bin" / "unar"
        binary.write_bytes(b"\xcf\xfa\xed\xfe\0")
        binary.chmod(0o755)
        if with_license:
            (keg / "LICENSE").write_text("GNU LESSER GENERAL PUBLIC LICENSE Version 2.1\n")
        if spdx:
            (keg / "sbom.spdx.json").write_text(json.dumps({"packages": [{
                "name": "unar",
                "licenseConcluded": spdx,
                "downloadLocation": "https://github.com/MacPaw/XADMaster/archive/refs/tags/v1.10.8.tar.gz",
            }]}))
        return binary

    def test_find_unar_accepts_override_and_refuses_missing(self):
        binary = self.fake_unar_keg()
        self.assertEqual(pr.find_unar(binary), binary)
        non_exec = self.tmp / "nonexec-unar"
        non_exec.write_bytes(b"stub")
        non_exec.chmod(0o644)
        with self.assertRaises(pr.PackagingError):
            pr.find_unar(non_exec)
        with self.assertRaises(pr.PackagingError):
            pr.find_unar(self.tmp / "absent-unar")

    def test_collect_and_stage_licences_harvests_unar_lgpl_notice(self):
        unar = self.fake_unar_keg()
        packages = pr.collect_licences({}, executables={"MacOS/unar": unar})
        self.assertEqual(len(packages), 1)
        pkg = packages[0]
        self.assertEqual(pkg.name, "unar")
        self.assertEqual(pkg.version, "1.10.8_7")
        self.assertEqual(pkg.dylibs, ["MacOS/unar"])
        self.assertEqual(pkg.spdx, "LGPL-2.1-or-later")

        stage_dir = self.tmp / "stage"
        staged = pr.stage_licences({}, stage_dir, self.repo, executables={"MacOS/unar": unar})
        self.assertIn("Resources/Licenses/unar-1.10.8_7/LICENSE", staged)
        index = staged["Resources/Licenses/README.txt"].read_text()
        self.assertIn("unar-1.10.8_7/", index)
        self.assertIn("Provides: MacOS/unar", index)
        self.assertIn("Licence (Homebrew SBOM): LGPL-2.1-or-later", index)
        self.assertIn("MacPaw/XADMaster", index)
        self.assertIn("carry a GPL or LGPL licence: unar.", index)

    def test_unar_without_keg_or_licence_text_is_refused(self):
        unlicensed = self.fake_unar_keg(with_license=False)
        with self.assertRaisesRegex(pr.PackagingError, "LICENSE/COPYING"):
            pr.collect_licences({}, executables={"MacOS/unar": unlicensed})

        loose = self.tmp / "loose-unar"
        loose.write_bytes(b"\xcf\xfa\xed\xfe\0")
        with self.assertRaisesRegex(pr.PackagingError, "not from a Homebrew keg"):
            pr.collect_licences({}, executables={"MacOS/unar": loose})

    def test_stage_places_unar_and_merges_any_extra_dylibs(self):
        emu = self.tmp / "SheepShaver"
        emu.write_bytes(b"emu")
        unar = self.fake_unar_keg()
        lib = self.tmp / "libfoo.1.dylib"
        lib.write_bytes(b"lib")
        other_lib = self.tmp / "libother.1.dylib"
        other_lib.write_bytes(b"other")

        emu_plan = pr.Plan(executable=emu, dylibs={"libfoo.1.dylib": lib}, rewrites={emu: []})
        unar_plan = pr.Plan(executable=unar, dylibs={"libfoo.1.dylib": other_lib}, rewrites={unar: []})
        ran = []
        with unittest.mock.patch.object(pr, "run", side_effect=lambda argv, **_: ran.append(argv) or ""):
            staged = pr.stage(emu_plan, self.tmp / "stage", extra_executables={"MacOS/unar": unar_plan})
        self.assertIn(pr.HELPER_BINARY_REL, staged)
        self.assertIn(f"{pr.HELPER_FRAMEWORKS_REL}/libfoo.1.dylib", staged)
        self.assertIn(pr.HELPER_PLIST_REL, staged)
        self.assertIn(f"{pr.HELPER_RESOURCES_REL}/icon.icns", staged)
        self.assertIn("MacOS/unar", staged)
        self.assertIn("Frameworks/libfoo.1.dylib", staged)
        self.assertTrue(os.access(staged["MacOS/unar"], os.X_OK))
        self.assertIn(["codesign", "--force", "--sign", "-", "--timestamp=none",
                       str(staged["MacOS/unar"])], ran)

        # Two conflicting dylibs within outer extra_executables closures are still refused.
        conflict_plan = pr.Plan(executable=unar, dylibs={"libfoo.1.dylib": lib})
        with self.assertRaisesRegex(pr.PackagingError, "two different libraries"):
            pr.stage(emu_plan, self.tmp / "stage2", extra_executables={"MacOS/unar": unar_plan, "MacOS/other": conflict_plan})

    def test_unar_problems_checks_executable_closure_lgpl_notice_and_runnable(self):
        app = self.tmp / "SheepStation.app"
        contents = app / "Contents"
        (contents / "MacOS").mkdir(parents=True)
        (contents / "Frameworks").mkdir()
        (contents / "Resources" / "Licenses" / "NewSheep").mkdir(parents=True)

        # Missing binary.
        self.assertEqual(len(pr.unar_problems(app)), 1)

        # Stage binary + LGPL notice cleanly.
        unar_src = self.fake_unar_keg()
        stage_dir = self.tmp / "stage"
        pr.stage_licences({}, stage_dir, self.repo, executables={"MacOS/unar": unar_src})
        shutil.copytree(stage_dir / "Licenses", contents / "Resources" / "Licenses", dirs_exist_ok=True)
        unar_bin = contents / "MacOS" / "unar"
        shutil.copy2(unar_src, unar_bin)
        unar_bin.chmod(0o755)

        system_macho = pr.MachO(deps=["/usr/lib/libc++.1.dylib",
                                      "/System/Library/Frameworks/Foundation.framework/Foundation"],
                                own_id=None, rpaths=[], minos="26.0")
        ok_proc = subprocess.CompletedProcess([str(unar_bin), "--version"], 0, "v1.10.7\n", "")
        self.assertEqual(pr.unar_problems(app, runner=lambda *a, **k: ok_proc,
                                          inspector=lambda _: system_macho), [])

        # Non-system Homebrew dependency not rewritten to Frameworks fails verification.
        homebrew_macho = pr.MachO(deps=["/opt/homebrew/lib/libbad.dylib"],
                                  own_id=None, rpaths=[], minos="26.0")
        dep_problems = pr.unar_problems(app, runner=lambda *a, **k: ok_proc,
                                        inspector=lambda _: homebrew_macho)
        self.assertTrue(any("/opt/homebrew/lib/libbad.dylib" in p for p in dep_problems), dep_problems)

        # Broken binary runtime exit fails verification.
        bad_proc = subprocess.CompletedProcess([str(unar_bin), "--version"], 1, "", "dyld: missing")
        run_problems = pr.unar_problems(app, runner=lambda *a, **k: bad_proc,
                                        inspector=lambda _: system_macho)
        self.assertTrue(any("failed to run" in p for p in run_problems), run_problems)

        # Deleting the unar licence directory fails even if README.txt still mentions MacOS/unar.
        shutil.rmtree(contents / "Resources" / "Licenses" / "unar-1.10.8_7")
        lic_problems = pr.unar_problems(app, runner=lambda *a, **k: ok_proc,
                                        inspector=lambda _: system_macho)
        self.assertTrue(any("no unar licence text" in p for p in lic_problems), lic_problems)

        # Removing MacOS/unar from README.txt also fails.
        (contents / "Resources" / "Licenses" / "README.txt").write_text("empty\n")
        idx_problems = pr.unar_problems(app, runner=lambda *a, **k: ok_proc,
                                        inspector=lambda _: system_macho)
        self.assertTrue(any("MacOS/unar has no entry" in p for p in idx_problems), idx_problems)


class CellarOverride(unittest.TestCase):
    """Isolated `--cellar-override` / `NS_RELEASE_CELLAR_OVERRIDE` bottle staging (#3532)."""

    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="pkg-release-cellar-"))
        self.addCleanup(shutil.rmtree, self.tmp, True)
        self.repo = self.tmp / "repo"
        self.repo.mkdir()
        (self.repo / "COPYING.GPLv3").write_bytes((pr.REPO_ROOT / "COPYING.GPLv3").read_bytes())
        (self.repo / "COPYING").write_text("GNU GENERAL PUBLIC LICENSE\nVersion 2\n")
        (self.repo / "COPYRIGHT").write_text("SheepShaver (C) Christian Bauer\n")
        (self.repo / "CREDITS.md").write_text("# Credits\n")
        (self.repo / "SheepShaver/src/slirp").mkdir(parents=True)
        (self.repo / "SheepShaver/src/slirp/COPYRIGHT").write_text("Danny Gasparovski\n")

        self.host_root = self.tmp / "host-homebrew"
        self.host_cellar = self.host_root / "Cellar"
        self.host_opt = self.host_root / "opt"
        self.host_opt.mkdir(parents=True)

        self.override_cellar = (self.tmp / "tahoe" / "Cellar")
        self.override_cellar.mkdir(parents=True)

    def make_keg(self, cellar: Path, formula: str, version: str, dylibs: list[str],
                 *, symlinks: dict[str, str] | None = None,
                 extra_files: dict[str, bytes] | None = None,
                 licence_name: str = "LICENSE.txt", spdx: str | None = "MIT",
                 opt_root: Path | None = None) -> Path:
        keg = cellar / formula / version
        (keg / "lib").mkdir(parents=True, exist_ok=True)
        for name in dylibs:
            (keg / "lib" / name).write_bytes(MACHO_BYTES)
        for link_name, target in (symlinks or {}).items():
            link_path = keg / link_name
            link_path.parent.mkdir(parents=True, exist_ok=True)
            link_path.symlink_to(target)
        for rel, data in (extra_files or {}).items():
            file_path = keg / rel
            file_path.parent.mkdir(parents=True, exist_ok=True)
            file_path.write_bytes(data)
        if licence_name:
            (keg / licence_name).write_text(f"{formula} {version} licence\n")
        if spdx:
            (keg / "sbom.spdx.json").write_text(json.dumps({"packages": [
                {"name": formula, "licenseConcluded": spdx,
                 "downloadLocation": f"https://example.org/{formula}-{version}.tar.gz"}]}))
        if opt_root is not None:
            (opt_root / formula).symlink_to(keg)
        return keg

    def test_resolve_cellar_override_cli_and_env_validation(self):
        self.assertIsNone(pr.resolve_cellar_override(None, {}))
        self.assertIsNone(pr.resolve_cellar_override(None, {pr.CELLAR_OVERRIDE_ENV: "   "}))
        self.assertEqual(
            pr.resolve_cellar_override(None, {pr.CELLAR_OVERRIDE_ENV: str(self.override_cellar)}),
            self.override_cellar.resolve(),
        )
        other_override = self.tmp / "cli" / "Cellar"
        other_override.mkdir(parents=True)
        self.assertEqual(
            pr.resolve_cellar_override(other_override, {pr.CELLAR_OVERRIDE_ENV: str(self.override_cellar)}),
            other_override.resolve(),
        )
        # Fails closed if directory does not exist or is not named 'Cellar'.
        wrong_name = self.tmp / "not-cellar"
        wrong_name.mkdir()
        with self.assertRaisesRegex(pr.PackagingError, "named 'Cellar'"):
            pr.resolve_cellar_override(wrong_name, {})
        with self.assertRaisesRegex(pr.PackagingError, "named 'Cellar'"):
            pr.resolve_cellar_override(self.tmp / "missing" / "Cellar", {})
        symlink_cellar = self.tmp / "Cellar"
        symlink_cellar.symlink_to(wrong_name)
        with self.assertRaisesRegex(pr.PackagingError, "must be named 'Cellar'"):
            pr.resolve_cellar_override(symlink_cellar, {})

    def test_substitutes_keg_across_patch_mismatch_and_harvests_overridden_licences(self):
        # Host has 27.0 bottles (sdl3 3.4.14 is 26.0 and stays on host; vde 2.3.2 & libfoo 1.1.0 are overridden).
        host_sdl = self.make_keg(self.host_cellar, "sdl3", "3.4.14", ["libSDL3.0.dylib"],
                                 licence_name="LICENSE.txt", spdx="Zlib", opt_root=self.host_opt)
        host_vde = self.make_keg(self.host_cellar, "vde", "2.3.2", ["libvdeplug.2.3.2.dylib"],
                                 symlinks={"lib/libvdeplug.3.dylib": "libvdeplug.2.3.2.dylib"},
                                 licence_name="COPYING", spdx="GPL-2.0-or-later AND LGPL-2.1-or-later",
                                 opt_root=self.host_opt)
        host_foo = self.make_keg(self.host_cellar, "foo", "1.1.0", ["libfoo.1.dylib", "libfoohelper.1.dylib"],
                                 opt_root=self.host_opt)

        # Override Cellar holds arm64_tahoe 26.2 bottles with different patch versions (vde 2.3.3, foo 1.0.9).
        ov_vde = self.make_keg(self.override_cellar, "vde", "2.3.3", ["libvdeplug.2.3.3.dylib"],
                               symlinks={"lib/libvdeplug.3.dylib": "libvdeplug.2.3.3.dylib"},
                               licence_name="COPYING", spdx="GPL-2.0-or-later AND LGPL-2.1-or-later")
        ov_foo = self.make_keg(self.override_cellar, "foo", "1.0.9", ["libfoo.1.dylib", "libfoohelper.1.dylib"],
                               licence_name="LICENSE.txt", spdx="MIT")

        exe = self.tmp / "SheepShaver"
        exe.write_bytes(MACHO_BYTES)

        sdl_ref = str(self.host_opt / "sdl3/lib/libSDL3.0.dylib")
        vde_ref = str(self.host_opt / "vde/lib/libvdeplug.3.dylib")
        host_foo_ref = str(self.host_opt / "foo/lib/libfoo.1.dylib")
        # Un-poured Homebrew bottle placeholders inside the overridden vde & foo.
        prefix_helper_ref = "@@HOMEBREW_PREFIX@@/opt/foo/lib/libfoohelper.1.dylib"
        cellar_helper_ref = "@@HOMEBREW_CELLAR@@/foo/1.0.9/lib/libfoohelper.1.dylib"

        graph = {
            str(exe.resolve()): pr.MachO([sdl_ref, vde_ref], None, [], "26.2"),
            str((host_sdl / "lib/libSDL3.0.dylib").resolve()): pr.MachO([], sdl_ref, [], "26.0"),
            str((ov_vde / "lib/libvdeplug.2.3.3.dylib").resolve()): pr.MachO(
                [host_foo_ref], "@@HOMEBREW_PREFIX@@/opt/vde/lib/libvdeplug.3.dylib", [], "26.0"
            ),
            str((ov_foo / "lib/libfoo.1.dylib").resolve()): pr.MachO(
                [prefix_helper_ref, cellar_helper_ref], "@@HOMEBREW_PREFIX@@/opt/foo/lib/libfoo.1.dylib", [], "26.0"
            ),
            str((ov_foo / "lib/libfoohelper.1.dylib").resolve()): pr.MachO(
                [], "@@HOMEBREW_CELLAR@@/foo/1.0.9/lib/libfoohelper.1.dylib", [], "26.0"
            ),
            # Host 27.0 entries would fail minos check if touched.
            str((host_vde / "lib/libvdeplug.2.3.2.dylib").resolve()): pr.MachO([], vde_ref, [], "27.0"),
            str((host_foo / "lib/libfoo.1.dylib").resolve()): pr.MachO([], host_foo_ref, [], "27.0"),
        }

        plan = pr.plan_closure(exe, inspector=lambda p: graph[str(p)], cellar_override=self.override_cellar)
        self.assertEqual(plan.dylibs["libSDL3.0.dylib"], (host_sdl / "lib/libSDL3.0.dylib").resolve())
        self.assertEqual(plan.dylibs["libvdeplug.3.dylib"], (ov_vde / "lib/libvdeplug.2.3.3.dylib").resolve())
        self.assertEqual(plan.dylibs["libfoo.1.dylib"], (ov_foo / "lib/libfoo.1.dylib").resolve())
        self.assertEqual(plan.dylibs["libfoohelper.1.dylib"], (ov_foo / "lib/libfoohelper.1.dylib").resolve())
        self.assertTrue(all(pr.version_key(v) <= pr.version_key("26.2") for v in plan.minos.values()))
        self.assertIn((prefix_helper_ref, "libfoohelper.1.dylib"), plan.rewrites[(ov_foo / "lib/libfoo.1.dylib").resolve()])
        self.assertIn((cellar_helper_ref, "libfoohelper.1.dylib"), plan.rewrites[(ov_foo / "lib/libfoo.1.dylib").resolve()])

        staged = pr.stage_licences(plan.dylibs, self.tmp / "stage", self.repo)
        self.assertIn("Resources/Licenses/vde-2.3.3/COPYING", staged)
        self.assertIn("Resources/Licenses/foo-1.0.9/LICENSE.txt", staged)
        self.assertNotIn("Resources/Licenses/vde-2.3.2/COPYING", staged)
        self.assertNotIn("Resources/Licenses/foo-1.1.0/LICENSE.txt", staged)

    def test_falls_back_to_host_keg_relative_subpath_when_not_in_lib(self):
        self.make_keg(self.host_cellar, "pkg", "1.0", [], extra_files={"libexec/lib/libcustom.1.dylib": MACHO_BYTES},
                      opt_root=self.host_opt)
        ov_pkg = self.make_keg(self.override_cellar, "pkg", "0.9", [],
                               extra_files={"libexec/lib/libcustom.1.dylib": MACHO_BYTES})
        ref = str(self.host_opt / "pkg/libexec/lib/libcustom.1.dylib")
        got = pr.resolve_reference(ref, self.tmp / "SheepShaver", self.tmp / "SheepShaver", [],
                                   cellar_override=self.override_cellar)
        self.assertEqual(got, (ov_pkg / "libexec/lib/libcustom.1.dylib").resolve())

    def test_refuses_homebrew_placeholders_outside_override(self):
        self.make_keg(self.override_cellar, "foo", "1.0.9", ["libfoo.1.dylib"])
        host_loader = self.make_keg(self.host_cellar, "vde", "2.3.3", ["libvdeplug.3.dylib"])
        exe = self.tmp / "SheepShaver"
        exe.write_bytes(MACHO_BYTES)

        for ref in ("@@HOMEBREW_PREFIX@@/opt/foo/lib/libfoo.1.dylib",
                    "@@HOMEBREW_CELLAR@@/foo/1.0.9/lib/libfoo.1.dylib"):
            with self.assertRaisesRegex(pr.PackagingError, "without --cellar-override"):
                pr.resolve_reference(ref, exe, exe, [], cellar_override=None)
            with self.assertRaisesRegex(pr.PackagingError, "outside cellar override"):
                pr.resolve_reference(ref, host_loader / "lib/libvdeplug.3.dylib", exe, [],
                                     cellar_override=self.override_cellar)

    def test_refuses_ambiguous_missing_or_malformed_override_kegs(self):
        ov_vde = self.make_keg(self.override_cellar, "vde", "2.3.3", ["libvdeplug.3.dylib"])
        self.make_keg(self.host_cellar, "vde", "2.3.2", ["libvdeplug.3.dylib", "libmissing.1.dylib"],
                      opt_root=self.host_opt)
        loader = ov_vde / "lib/libvdeplug.3.dylib"

        # Missing dylib inside overridden keg.
        with self.assertRaisesRegex(pr.PackagingError, "not found in overridden keg"):
            pr.resolve_reference("@@HOMEBREW_PREFIX@@/opt/vde/lib/libmissing.1.dylib",
                                 loader, self.tmp / "SheepShaver", [], cellar_override=self.override_cellar)
        with self.assertRaisesRegex(pr.PackagingError, "not found in overridden keg"):
            pr.resolve_reference(str(self.host_opt / "vde/lib/libmissing.1.dylib"),
                                 self.tmp / "SheepShaver", self.tmp / "SheepShaver", [],
                                 cellar_override=self.override_cellar)

        # Missing formula directory for placeholder.
        with self.assertRaisesRegex(pr.PackagingError, "no formula directory"):
            pr.resolve_reference("@@HOMEBREW_PREFIX@@/opt/bar/lib/libbar.2.dylib",
                                 loader, self.tmp / "SheepShaver", [], cellar_override=self.override_cellar)

        # Path traversal or unsupported placeholder rejected.
        for bad_ref in ("@@HOMEBREW_PREFIX@@/opt/vde/../escape.dylib",
                        "@@HOMEBREW_CELLAR@@/vde/2.3.3/../../escape.dylib",
                        "@@HOMEBREW_OTHER@@/vde/lib/libvdeplug.3.dylib"):
            with self.assertRaises(pr.PackagingError):
                pr.resolve_reference(bad_ref, loader, self.tmp / "SheepShaver", [],
                                     cellar_override=self.override_cellar)

        # >1 version dir in override fails closed.
        self.make_keg(self.override_cellar, "vde", "2.3.2", ["libvdeplug.3.dylib"])
        with self.assertRaisesRegex(pr.PackagingError, "expected exactly 1 version directory"):
            pr.resolve_reference(str(self.host_opt / "vde/lib/libvdeplug.3.dylib"),
                                 self.tmp / "SheepShaver", self.tmp / "SheepShaver", [],
                                 cellar_override=self.override_cellar)

    def test_verify_rejects_homebrew_refs_placeholders_and_newer_minos(self):
        app = self.tmp / "SheepStation.app"
        contents = app / "Contents"
        (contents / "MacOS").mkdir(parents=True)
        (contents / "Frameworks").mkdir()
        (contents / pr.HELPER_CONTENTS_REL / "MacOS").mkdir(parents=True)
        (contents / pr.HELPER_FRAMEWORKS_REL).mkdir(parents=True)
        (contents / pr.HELPER_RESOURCES_REL).mkdir(parents=True)
        emu = contents / pr.HELPER_BINARY_REL
        emu.write_bytes(MACHO_BYTES)
        emu.chmod(0o755)
        dylib = contents / pr.HELPER_FRAMEWORKS_REL / "libvdeplug.3.dylib"
        dylib.write_bytes(MACHO_BYTES)

        clean_graph = {
            emu.resolve(): pr.MachO([pr.FRAMEWORK_REF + "libvdeplug.3.dylib", "/usr/lib/libSystem.B.dylib"], None, [], "26.2"),
            dylib.resolve(): pr.MachO(["/usr/lib/libSystem.B.dylib"], pr.FRAMEWORK_REF + "libvdeplug.3.dylib", [], "26.0"),
        }
        self.assertEqual(pr.bundle_macho_problems(app, inspector=lambda p: clean_graph[p.resolve()]), [])

        bad_cases = [
            (dylib.resolve(), pr.MachO(["@@HOMEBREW_PREFIX@@/opt/vde/lib/libvdehist.0.dylib"],
                                       pr.FRAMEWORK_REF + "libvdeplug.3.dylib", [], "26.0"), "still links @@HOMEBREW_PREFIX@@"),
            (dylib.resolve(), pr.MachO([], "@@HOMEBREW_CELLAR@@/vde/2.3.3/lib/libvdeplug.3.dylib", [], "26.0"),
             "has install id"),
            (dylib.resolve(), pr.MachO(["/opt/homebrew/opt/foo/lib/libfoo.1.dylib"], pr.FRAMEWORK_REF + "libvdeplug.3.dylib", [], "26.0"),
             "still links /opt/homebrew"),
            (dylib.resolve(), pr.MachO(["/usr/local/lib/libfoo.dylib"], pr.FRAMEWORK_REF + "libvdeplug.3.dylib", [], "26.0"),
             "still links /usr/local"),
        ]
        for target, macho, needle in bad_cases:
            graph = dict(clean_graph)
            graph[target] = macho
            problems = pr.bundle_macho_problems(app, inspector=lambda p, g=graph: g[p.resolve()])
            self.assertTrue(any(needle in problem for problem in problems), problems)

        # >26.2 minos inside override still fails deployment check & packaging.
        (contents / "Info.plist").write_bytes(plistlib.dumps({"LSMinimumSystemVersion": "26.2"}))
        dep_problems = pr.deployment_problems(
            app, inspector=lambda p: pr.MachO([], None, [], "27.0" if p == dylib else "26.0")
        )
        self.assertEqual(len(dep_problems), 1)
        self.assertIn("libvdeplug.3.dylib", dep_problems[0])

    def test_main_rejects_newer_minos_even_with_cellar_override_and_mentions_flag(self):
        ov_vde = self.make_keg(self.override_cellar, "vde", "2.3.3", ["libvdeplug.3.dylib"],
                               licence_name="COPYING", spdx="GPL-2.0-or-later AND LGPL-2.1-or-later")
        emu = self.tmp / "SheepShaver"
        emu.write_bytes(pr.ENGINE_MARKER + b"1\0" + pr.SHEEPSSL_CAPABILITY + b"\0"
                        + pr.SHEEPSSL_AUTO_MARKERS[1] + SIMPLIFY_MARKERS)
        emu.chmod(0o755)
        unar = self.tmp / "unar"
        unar.write_bytes(MACHO_BYTES)
        unar.chmod(0o755)
        plan_emu = pr.Plan(
            executable=emu.resolve(),
            dylibs={"libvdeplug.3.dylib": (ov_vde / "lib/libvdeplug.3.dylib").resolve()},
            minos={emu.resolve(): "26.2", (ov_vde / "lib/libvdeplug.3.dylib").resolve(): "27.0"},
        )
        plan_unar = pr.Plan(executable=unar.resolve(), minos={unar.resolve(): "26.0"})
        stderr = []
        with patch.object(pr.sys, "platform", "darwin"), \
                patch.object(pr, "sheepssl_tarballs", return_value={}), \
                patch.object(pr, "cargo_metadata", return_value={}), \
                patch.object(pr, "shipped_crates", return_value=[]), \
                patch.object(pr, "apply_overrides", return_value=[]), \
                patch.object(pr, "pnpm_prod_tree", return_value=[{}]), \
                patch.object(pr, "prod_graph", return_value={}), \
                patch.object(pr, "plan_closure", side_effect=[plan_emu, plan_unar]), \
                patch.object(pr, "check_source_offer"), \
                patch("sys.stderr.write", side_effect=stderr.append):
            rc = pr.main([
                "--emulator", str(emu),
                "--unar", str(unar),
                "--cellar-override", str(self.override_cellar),
                "--stage-only",
                "--release-tag", f"{MAIN_TAG}",
            ])
        self.assertEqual(rc, 2)
        err_text = "".join(stderr)
        self.assertIn("27.0", err_text)
        self.assertIn("--cellar-override", err_text)
        self.assertIn(pr.CELLAR_OVERRIDE_ENV, err_text)


class SheepSSL(unittest.TestCase):
    """#3757: release builds ship SheepSSL statically, with its notices, and adding no OpenSSL."""

    TEXTS = {"gnutls": ["COPYING", "COPYING.LESSERv2"], "libtasn1": ["COPYING", "COPYING.LESSERv2"],
             "nettle": ["COPYINGv2", "COPYINGv3", "COPYING.LESSERv3"],
             "gmp": ["COPYING", "COPYINGv2", "COPYINGv3", "COPYING.LESSERv3"]}
    VERSIONS = {"gnutls": "3.8.14", "libtasn1": "4.21.0", "nettle": "4.0", "gmp": "6.3.0"}

    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, self.tmp)
        self.dl = self.tmp / "dl"
        self.dl.mkdir()

    def fake_sources(self, drop: tuple[str, str] | None = None):
        sources, tarballs = [], {}
        for name, version in self.VERSIONS.items():
            entries = {f"{name}-{version}/{t}": f"{name} {t}".encode()
                       for t in self.TEXTS[name] if (name, t) != drop}
            entries[f"{name}-{version}/lib/COPYING"] = b"nested: not shipped"
            entries[f"{name}-{version}/README"] = b"readme"
            tarball = make_tar(self.dl / f"{name}-{version}.tar.gz", entries)
            sources.append(pr.SheepSSLSource(name, version, f"https://example.org/{tarball.name}",
                                             pr.sha256_of(tarball)))
            tarballs[name] = tarball
        return sources, tarballs

    def staged_index(self) -> Path:
        root = self.tmp / "stage" / "Licenses"
        root.mkdir(parents=True)
        (root / pr.LICENCE_INDEX).write_text("SheepStation third-party notices\n")
        return root

    def test_capability_marker_matches_the_app_and_the_engine(self):
        rust = (HERE.parent / "core" / "src" / "engine_identity.rs").read_text()
        prefix = pr.SHEEPSSL_CAPABILITY.decode().rsplit("/", 1)[0] + "/"
        self.assertIn(f'b"{prefix}"', rust)
        self.assertIn('b"NewSheep-Engine-SheepSSL-Auto/on\\0"', rust)
        engine = (HERE.parents[1] / "SheepShaver" / "src" / "Unix" / "user_strings_unix.cpp").read_text()
        self.assertIn(f'"{pr.SHEEPSSL_CAPABILITY.decode()}"', engine)
        self.assertIn('"NewSheep-Engine-SheepSSL-Auto/on"', engine)
        self.assertIn('"NewSheep-Engine-SheepSSL-Auto/off"', engine)
        # #47: the simplifier pair is spelled the same in all three places.
        self.assertIn(f'b"{pr.SHEEPSSL_SIMPLIFY_CAPABILITY.decode()}\\0"', rust)
        self.assertIn('b"NewSheep-Engine-SheepSSL-Simplify-Auto/on\\0"', rust)
        self.assertIn(f'"{pr.SHEEPSSL_SIMPLIFY_CAPABILITY.decode()}"', engine)
        for marker in pr.SHEEPSSL_SIMPLIFY_AUTO_MARKERS:
            self.assertIn(f'"{marker[:-1].decode()}"', engine)

    def test_capability_detection(self):
        marked, plain = self.tmp / "marked", self.tmp / "plain"
        marked.write_bytes(b"\0" * 64 + pr.SHEEPSSL_CAPABILITY + b"\0")
        plain.write_bytes(pr.ENGINE_MARKER + b"1\0")
        self.assertTrue(pr.has_sheepssl_capability(marked))
        self.assertFalse(pr.has_sheepssl_capability(plain))
        bumped = self.tmp / "bumped"
        bumped.write_bytes(pr.SHEEPSSL_CAPABILITY + b"0\0")
        self.assertFalse(pr.has_sheepssl_capability(bumped))
        self.assertIsNone(pr.sheepssl_auto_state(marked))
        marked.write_bytes(pr.SHEEPSSL_AUTO_MARKERS[0])
        self.assertEqual(pr.sheepssl_auto_state(marked), "on")
        marked.write_bytes(pr.SHEEPSSL_AUTO_MARKERS[1])
        self.assertEqual(pr.sheepssl_auto_state(marked), "off")
        marked.write_bytes(pr.SHEEPSSL_AUTO_MARKERS[0] + pr.SHEEPSSL_AUTO_MARKERS[1])
        self.assertIsNone(pr.sheepssl_auto_state(marked))
        marked.write_bytes(b"NewSheep-Engine-SheepSSL-Auto/on")
        self.assertIsNone(pr.sheepssl_auto_state(marked))

    def test_main_refuses_an_engine_without_the_marker_before_any_request(self):
        emu = self.tmp / "SheepShaver"
        for payload, needle in [
            (pr.ENGINE_MARKER + b"1\0", "lacks the SheepSSL capability marker"),
            (pr.ENGINE_MARKER + b"1\0NewSheep-Engine-Capability/sheepssl/1\0", "lacks the SheepSSL capability marker"),
            (pr.ENGINE_MARKER + b"1\0" + pr.SHEEPSSL_CAPABILITY + b"\0", "SheepSSL Automatic-default marker"),
            (pr.ENGINE_MARKER + b"1\0" + pr.SHEEPSSL_CAPABILITY + b"\0" + pr.SHEEPSSL_AUTO_MARKERS[0],
             "lacks the HTML simplifier markers"),
            (pr.ENGINE_MARKER + b"1\0" + pr.SHEEPSSL_CAPABILITY + b"\0" + pr.SHEEPSSL_AUTO_MARKERS[0]
             + pr.SHEEPSSL_SIMPLIFY_CAPABILITY + b"\0" + pr.SHEEPSSL_SIMPLIFY_AUTO_MARKERS[1],
             "Simplify-Auto/off; release builds ship the simplifier"),
        ]:
            emu.write_bytes(payload)
            err = []
            with patch.object(pr.sys, "platform", "darwin"), \
                    patch.object(pr, "resolve_cellar_override", return_value=None), \
                    patch.object(pr, "http_status", side_effect=AssertionError("no network")), \
                    patch.object(pr, "sheepssl_tarballs", side_effect=AssertionError("must not stage")), \
                    patch("builtins.print", side_effect=lambda *a, **k: err.append(" ".join(map(str, a)))):
                rc = pr.main(["--emulator", str(emu), "--release-tag", f"{MAIN_TAG}"])
            self.assertEqual(rc, 2)
            self.assertIn(needle, "\n".join(err))
            self.assertIn("build-release.sh" if "Automatic-default" in needle or "simplifier" in needle or "Simplify" in needle
                          else "--with-sheepssl", "\n".join(err))

    def test_pins_are_read_from_the_build_script(self):
        sources = pr.sheepssl_sources()
        self.assertEqual(sorted(s.name for s in sources), ["gmp", "gnutls", "libtasn1", "nettle"])
        script = pr.SHEEPSSL_BUILD_SCRIPT.read_text()
        for source in sources:
            self.assertTrue(source.url.startswith("https://"), source.url)
            self.assertTrue(source.url.endswith(source.tarball))
            self.assertIn(source.sha256, script)
            self.assertIn(f"{source.name}-{source.version}.tar.", source.tarball)
        self.assertEqual({s.name: s.terms[0] for s in sources},
                         {"gnutls": "LGPL-2.1-or-later", "libtasn1": "LGPL-2.1-or-later",
                          "nettle": "GPL-2.0-or-later", "gmp": "GPL-2.0-or-later"})

    def test_pins_refuse_an_unknown_library_or_a_malformed_pin(self):
        good = pr.SHEEPSSL_BUILD_SCRIPT.read_text()
        extra = self.tmp / "extra.sh"
        extra.write_text(good + '\nZ_VER=1.0\nZ_SHA256=' + "a" * 64 +
                         '\nfetch "https://x/zlib-$Z_VER.tar.gz" $Z_SHA256\n')
        with self.assertRaisesRegex(pr.PackagingError, "SHEEPSSL_LICENCE_TERMS"):
            pr.sheepssl_sources(extra)
        broken = self.tmp / "broken.sh"
        broken.write_text(good.replace("GMP_SHA256=", "GMP_SHA256=zz", 1))
        with self.assertRaisesRegex(pr.PackagingError, "cannot read the pin for GMP"):
            pr.sheepssl_sources(broken)

    def test_tarballs_are_rehashed(self):
        sources, tarballs = self.fake_sources()
        self.assertEqual(pr.sheepssl_tarballs(sources, self.dl), tarballs)
        tarballs["gmp"].write_bytes(b"tampered")
        (self.dl / sources[0].tarball).unlink()
        with self.assertRaises(pr.PackagingError) as caught:
            pr.sheepssl_tarballs(sources, self.dl)
        self.assertIn("is missing", str(caught.exception))
        self.assertIn("is not the pinned", str(caught.exception))

    def make_prefix(self, stamp="stamp-ok") -> Path:
        prefix = self.tmp / "prefix"
        (prefix / "lib").mkdir(parents=True)
        (prefix / "share").mkdir()
        (prefix / pr.SHEEPSSL_STAMP).write_text(stamp + "\n")
        (prefix / pr.SHEEPSSL_RELEASE_STAMP).write_text("deployment-target=26.2 signatures=verified\n")
        for name in pr.SHEEPSSL_ARCHIVES:
            (prefix / "lib" / name).write_bytes(b"!<arch>\n")
        return prefix

    def test_prefix_needs_the_pinned_stamp_and_release_floor_objects(self):
        prefix = self.make_prefix()
        problems, summary = pr.sheepssl_prefix_problems(prefix, "stamp-ok",
                                                        targets=lambda p: ["26.2", "26.0"])
        self.assertEqual(problems, [])
        self.assertIn("10 object(s) in 5 archives, newest minos 26.2", summary)
        self.assertIn("signatures=verified", summary)
        # A host-OS dev cache (built on macOS 27) is refused, naming every archive.
        problems, _ = pr.sheepssl_prefix_problems(prefix, "stamp-ok", targets=lambda p: ["27.0"])
        self.assertEqual(len(problems), len(pr.SHEEPSSL_ARCHIVES))
        self.assertIn("above the release floor 26.2", problems[0])
        # An archive whose members record no target cannot be certified.
        problems, _ = pr.sheepssl_prefix_problems(prefix, "stamp-ok", targets=lambda p: [])
        self.assertIn("no minos recorded", problems[0])
        problems, _ = pr.sheepssl_prefix_problems(prefix, "other-stamp", targets=lambda p: ["26.0"])
        self.assertEqual(len(problems), 1)
        self.assertIn("expected 'other-stamp'", problems[0])
        (prefix / "lib" / "libgmp.a").unlink()
        problems, _ = pr.sheepssl_prefix_problems(prefix, "stamp-ok", targets=lambda p: ["26.0"])
        self.assertTrue(any("libgmp.a is missing" in p for p in problems))

    def test_linked_prefix_is_read_from_the_configured_makefile(self):
        makefile = self.tmp / "Makefile"
        makefile.write_text("CPPFLAGS = -I/opt/homebrew/include\n"
                            "SHEEPSSL_CPPFLAGS = -I/c/sheepssl-deps/release-macos-26.2/gnutls-3.8.14-p1/include\n")
        self.assertEqual(pr.linked_sheepssl_prefix(makefile),
                         Path("/c/sheepssl-deps/release-macos-26.2/gnutls-3.8.14-p1"))
        makefile.write_text("SHEEPSSL_CPPFLAGS = \n")
        self.assertIsNone(pr.linked_sheepssl_prefix(makefile))
        self.assertIsNone(pr.linked_sheepssl_prefix(self.tmp / "absent"))

    def test_stage_ships_top_level_texts_patch_script_and_index(self):
        sources, tarballs = self.fake_sources()
        root = self.staged_index()
        staged = pr.stage_sheepssl_licences(sources, tarballs, self.tmp / "stage",
                                            release_tag="v0.1.0-alpha.4")
        self.assertEqual((root / "gnutls-3.8.14" / "COPYING.LESSERv2").read_text(),
                         "gnutls COPYING.LESSERv2")
        self.assertTrue((root / "gmp-6.3.0" / "COPYINGv2").is_file())
        self.assertFalse((root / "gmp-6.3.0" / "README").exists())
        self.assertFalse((root / "gmp-6.3.0" / "lib").exists())
        self.assertTrue((root / "sheepssl" / pr.SHEEPSSL_PATCH.name).is_file())
        self.assertTrue((root / "sheepssl" / "build-gnutls.sh").is_file())
        self.assertIn(f"{pr.LICENCE_DIR}/nettle-4.0/COPYINGv2", staged)
        self.assertIn(f"{pr.LICENCE_DIR}/sheepssl/{pr.SHEEPSSL_PATCH.name}", staged)
        index = (root / pr.LICENCE_INDEX).read_text()
        self.assertIn("Licence taken: GPL-2.0-or-later (COPYINGv2); upstream: "
                      "GPL-2.0-or-later OR LGPL-3.0-or-later", index)
        self.assertIn("Licence taken: LGPL-2.1-or-later (COPYING.LESSERv2)", index)
        self.assertIn(f"SHA-256: {sources[0].sha256}", index)
        self.assertIn("SheepStation-v0.1.0-alpha.4-sheepssl-sources.tar", index)
        self.assertFalse((self.tmp / "stage" / ".sheepssl-licences").exists())

    def test_stage_refuses_a_missing_option_text_or_a_keg_collision(self):
        sources, tarballs = self.fake_sources(drop=("nettle", "COPYINGv2"))
        self.staged_index()
        with self.assertRaisesRegex(pr.PackagingError, "no top-level COPYINGv2"):
            pr.stage_sheepssl_licences(sources, tarballs, self.tmp / "stage")
        shutil.rmtree(self.tmp / "stage")
        sources, tarballs = self.fake_sources()
        root = self.staged_index()
        (root / "gmp-6.3.0").mkdir()
        with self.assertRaisesRegex(pr.PackagingError, "already holds a bundled keg"):
            pr.stage_sheepssl_licences(sources, tarballs, self.tmp / "stage")
        shutil.rmtree(self.tmp / "stage")
        self.tmp.joinpath("stage").mkdir()
        with self.assertRaisesRegex(pr.PackagingError, "stage_licences must run first"):
            pr.stage_sheepssl_licences(sources, tarballs, self.tmp / "stage")

    def test_source_archive_holds_tarballs_signatures_patch_script_and_sums(self):
        import tarfile
        sources, tarballs = self.fake_sources()
        (self.dl / "gmp-6.3.0.tar.gz.sig").write_bytes(b"sig")
        out = self.tmp / "out"
        out.mkdir()
        archive = pr.write_sheepssl_source_archive(out, "v0.1.0-alpha.4", sources, tarballs)
        self.assertEqual(archive.name, "SheepStation-v0.1.0-alpha.4-sheepssl-sources.tar")
        with tarfile.open(archive) as tar:
            names = {Path(n).name for n in tar.getnames()}
            sums = tar.extractfile(f"{archive.stem}/SHA256SUMS").read().decode()
        self.assertEqual(names, {s.tarball for s in sources} | {
            "gmp-6.3.0.tar.gz.sig", pr.SHEEPSSL_PATCH.name, "build-gnutls.sh", "SHA256SUMS"})
        for source in sources:
            self.assertIn(f"{source.sha256}  {source.tarball}", sums)
        self.assertEqual([p.name for p in out.iterdir()], [archive.name])

    def make_app(self, sources, tarballs) -> Path:
        app = self.tmp / "SheepStation.app"
        (app / "Contents" / pr.HELPER_CONTENTS_REL / "MacOS").mkdir(parents=True)
        (app / "Contents" / pr.HELPER_FRAMEWORKS_REL).mkdir(parents=True)
        (app / "Contents" / "Frameworks").mkdir()
        engine = app / "Contents" / pr.HELPER_BINARY_REL
        engine.write_bytes(MACHO_BYTES + pr.ENGINE_MARKER + b"1\0"
                           + pr.SHEEPSSL_CAPABILITY + b"\0" + pr.SHEEPSSL_AUTO_MARKERS[1] + SIMPLIFY_MARKERS)
        stage = self.tmp / "stage"
        self.staged_index()
        for bundle_path, source in pr.stage_sheepssl_licences(sources, tarballs, stage).items():
            target = app / "Contents" / bundle_path
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(source, target)
        shutil.copyfile(stage / "Licenses" / pr.LICENCE_INDEX,
                        app / "Contents" / pr.LICENCE_DIR / pr.LICENCE_INDEX)
        return app

    def test_verify_accepts_static_sheepssl_with_without_vnc_closure(self):
        sources, tarballs = self.fake_sources()
        app = self.make_app(sources, tarballs)
        (app / "Contents" / pr.HELPER_FRAMEWORKS_REL / "libSDL3.0.dylib").write_bytes(MACHO_BYTES)
        (app / "Contents" / pr.HELPER_FRAMEWORKS_REL / "libvdeplug.3.dylib").write_bytes(MACHO_BYTES)
        deps = [pr.FRAMEWORK_REF + "libSDL3.0.dylib", pr.FRAMEWORK_REF + "libvdeplug.3.dylib",
                "/usr/lib/libiconv.2.dylib",
                "/System/Library/Frameworks/Network.framework/Versions/A/Network"]
        engine = pr.MachO(deps, None, [], "26.2")
        syms = ["_main", "_gnutls_global_init", "_nettle_sha256_init", "___gmpz_init"]
        self.assertEqual(pr.sheepssl_problems(app, inspector=lambda p: engine,
                                              symbols=lambda p: syms, sources=sources), [])

    def test_verify_refuses_missing_marker_dynamic_stack_openssl_and_notices(self):
        sources, tarballs = self.fake_sources()
        app = self.make_app(sources, tarballs)
        engine_path = app / "Contents" / pr.HELPER_BINARY_REL
        clean = pr.MachO(["/usr/lib/libSystem.B.dylib"], None, [], "26.2")
        syms = ["_gnutls_global_init"]

        def problems(inspector=lambda p: clean, symbols=lambda p: syms):
            return "\n".join(pr.sheepssl_problems(app, inspector=inspector, symbols=symbols,
                                                  sources=sources))

        engine_path.write_bytes(MACHO_BYTES + pr.ENGINE_MARKER + b"1\0")
        self.assertIn("lacks the SheepSSL capability marker", problems())
        self.assertIn("SheepSSL Automatic-default marker", problems())
        engine_path.write_bytes(MACHO_BYTES + pr.SHEEPSSL_CAPABILITY + b"\0")
        self.assertIn("SheepSSL Automatic-default marker", problems())
        engine_path.write_bytes(MACHO_BYTES + pr.SHEEPSSL_CAPABILITY + b"\0" + pr.SHEEPSSL_AUTO_MARKERS[0] + SIMPLIFY_MARKERS)
        self.assertEqual(problems(), "")
        engine_path.write_bytes(MACHO_BYTES + pr.SHEEPSSL_CAPABILITY + b"\0" + pr.SHEEPSSL_AUTO_MARKERS[1] + SIMPLIFY_MARKERS)
        self.assertEqual(problems(), "")
        # #47: the simplifier pair is required too (capability plus exactly one Auto marker).
        ssl = MACHO_BYTES + pr.SHEEPSSL_CAPABILITY + b"\0" + pr.SHEEPSSL_AUTO_MARKERS[0]
        for extra in (b"", pr.SHEEPSSL_SIMPLIFY_AUTO_MARKERS[0],
                      pr.SHEEPSSL_SIMPLIFY_CAPABILITY + b"\0",
                      pr.SHEEPSSL_SIMPLIFY_CAPABILITY + b"\0" + b"".join(pr.SHEEPSSL_SIMPLIFY_AUTO_MARKERS)):
            engine_path.write_bytes(ssl + extra)
            self.assertIn("lacks the HTML simplifier markers", problems(), extra)
        engine_path.write_bytes(ssl + pr.SHEEPSSL_SIMPLIFY_CAPABILITY + b"\0" + pr.SHEEPSSL_SIMPLIFY_AUTO_MARKERS[1])
        self.assertEqual(pr.sheepssl_simplify_state(engine_path), "off")
        # Release builds ship the simplifier on by default: an Auto/off engine is refused.
        self.assertIn("Simplify-Auto/off; release builds ship", problems())
        self.assertNotIn("lacks the HTML simplifier markers", problems())
        engine_path.write_bytes(ssl + SIMPLIFY_MARKERS)
        self.assertEqual(pr.sheepssl_simplify_state(engine_path), "on")
        dynamic = pr.MachO(["/opt/homebrew/opt/gnutls/lib/libgnutls.30.dylib"], None, [], "26.2")
        self.assertIn("libgnutls.30.dylib: SheepSSL's GnuTLS stack must be static",
                      problems(inspector=lambda p: dynamic))
        direct = pr.MachO([pr.FRAMEWORK_REF + "libcrypto.3.dylib"], None, [], "26.2")
        self.assertIn("links OpenSSL", problems(inspector=lambda p: direct))
        self.assertIn("defines 1 OpenSSL symbol(s) (e.g. _SSL_CTX_new)",
                      problems(symbols=lambda p: syms + ["_SSL_CTX_new"]))
        self.assertIn("defines no gnutls_* symbol", problems(symbols=lambda p: ["_main"]))
        (app / "Contents" / pr.HELPER_FRAMEWORKS_REL / "libnettle.8.dylib").write_bytes(MACHO_BYTES)
        self.assertIn("libnettle.8.dylib is bundled", problems())
        (app / "Contents" / pr.HELPER_FRAMEWORKS_REL / "libnettle.8.dylib").unlink()
        (app / "Contents" / pr.LICENCE_DIR / "gmp-6.3.0" / "COPYINGv2").unlink()
        (app / "Contents" / pr.LICENCE_DIR / "sheepssl" / pr.SHEEPSSL_PATCH.name).unlink()
        text = problems()
        self.assertIn("no gmp licence at Resources/Licenses/gmp-6.3.0/COPYINGv2", text)
        self.assertIn("no GnuTLS patch", text)

    def test_build_release_links_a_release_floor_prefix_checked_before_configure(self):
        script = (HERE.parent / "tools" / "build-release.sh").read_text()
        self.assertIn('--with-sheepssl="$sheepssl_prefix"', script)
        self.assertIn("release-macos-$MACOSX_DEPLOYMENT_TARGET", script)
        configure = script.index("./configure ")
        self.assertLess(script.index("--check-sheepssl-deps"), configure)
        self.assertLess(script.index("export MACOSX_DEPLOYMENT_TARGET=26.2"),
                        script.index("build-gnutls.sh"))
        # Makefile.in prepends SHEEPSSL_CPPFLAGS ahead of CPPFLAGS only for sheepssl_*.o, and
        # build-release.sh verifies the emitted .d records read the prefix's GnuTLS headers.
        self.assertRegex(script, r'CPPFLAGS="?[^"\n]*-I/opt/homebrew/include')
        self.assertIn("obj/sheepssl_*.d", script)
        self.assertIn("obj/sheepssl_bridge.d", script)
        makefile_in = (HERE.parents[1] / "SheepShaver" / "src" / "Unix" / "Makefile.in").read_text()
        self.assertIn("$(OBJ_DIR)/sheepssl_%.o : CPPFLAGS := $(SHEEPSSL_CPPFLAGS) $(CPPFLAGS)", makefile_in)


class SourceOffer(unittest.TestCase):
    """#3646: release packaging refuses a GPL source offer that is not publicly reachable.

    Network is always mocked: `status` stands in for the anonymous GitHub API request."""

    def statuses(self, mapping):
        seen = []

        def status(url):
            seen.append(url)
            for suffix, result in mapping.items():
                if url.endswith(suffix):
                    return result
            raise AssertionError(f"unexpected URL {url}")
        return status, seen

    def test_reachable_repository_and_tag_pass(self):
        status, seen = self.statuses({"/SheepStation": 200, "/git/ref/tags/v0.1.0": 200})
        pr.check_source_offer(pr.REPO_URL, "v0.1.0", status=status)
        self.assertEqual(seen, ["https://api.github.com/repos/khawkins98/SheepStation",
                                "https://api.github.com/repos/khawkins98/SheepStation/git/ref/tags/v0.1.0"])

    def test_missing_repository_tag_or_network_refuses_with_the_override(self):
        cases = (({"/SheepStation": 404}, "repository of https://github.com/khawkins98/SheepStation "
                  "is not publicly reachable (HTTP 404)"),
                 ({"/SheepStation": 200, "/git/ref/tags/v0.1.0": 404}, "release tag v0.1.0 of"),
                 ({"/SheepStation": "unreachable: no route"}, "(unreachable: no route)"))
        for mapping, needle in cases:
            with self.subTest(mapping=mapping):
                status, _ = self.statuses(mapping)
                with self.assertRaises(pr.PackagingError) as caught:
                    pr.check_source_offer(pr.REPO_URL, "v0.1.0", status=status)
                text = str(caught.exception)
                self.assertIn(needle, text)
                self.assertIn("--source-offer-url", text)
                self.assertIn(pr.SOURCE_OFFER_ENV, text)

    def test_malformed_url_or_tag_refuses_without_a_request(self):
        status, seen = self.statuses({})
        for url, tag in (("http://github.com/a/b", "v1"), ("https://example.org/a/b", "v1"),
                         (pr.REPO_URL, "../x"), (pr.REPO_URL, "")):
            with self.subTest(url=url, tag=tag), self.assertRaises(pr.PackagingError):
                pr.check_source_offer(url, tag, status=status)
        self.assertEqual(seen, [])

    def test_override_resolution(self):
        self.assertEqual(pr.resolve_source_offer(None, {}), (pr.REPO_URL, False))
        archive = "https://github.com/khawkins98/NewSheep"
        self.assertEqual(pr.resolve_source_offer(archive, {}), (archive, True))
        self.assertEqual(pr.resolve_source_offer(None, {pr.SOURCE_OFFER_ENV: archive}), (archive, True))
        self.assertEqual(pr.resolve_source_offer("https://github.com/a/b",
                                                 {pr.SOURCE_OFFER_ENV: archive}),
                         ("https://github.com/a/b", True))
        # Any https URL may be an override (recorded unverified unless it is a GitHub repo).
        self.assertEqual(pr.resolve_source_offer("https://example.org/src", {}),
                         ("https://example.org/src", True))
        with self.assertRaisesRegex(pr.PackagingError, "not an https URL"):
            pr.resolve_source_offer("http://example.org/x", {})

    def test_release_tag_is_required_and_must_match_the_packaged_version(self):
        self.assertEqual(pr.resolve_release_tag("v0.1.0-alpha.4", "0.1.0", {}), "v0.1.0-alpha.4")
        self.assertEqual(pr.resolve_release_tag(None, "0.1.0", {pr.RELEASE_TAG_ENV: "v0.1.0"}), "v0.1.0")
        with self.assertRaisesRegex(pr.PackagingError, "--release-tag .*v0.1.0-alpha.N"):
            pr.resolve_release_tag(None, "0.1.0", {})
        for bad in ("v0.2.0-alpha.1", "0.1.0-alpha.1", "v0.1.0alpha", "v0.1.0-", "v0.1.0-a/b"):
            with self.subTest(bad=bad), self.assertRaisesRegex(pr.PackagingError, "does not match"):
                pr.resolve_release_tag(bad, "0.1.0", {})
        self.assertRegex(pr.app_version(), r"^\d+\.\d+\.\d+")

    def test_override_wording_never_claims_the_public_repository(self):
        public = "\n".join(pr.source_offer_text(pr.REPO_URL, "v0.1.0-alpha.4", pr.OFFER_PUBLIC))
        self.assertIn(f"public\nrepository {pr.REPO_URL} (release tag v0.1.0-alpha.4).", public)
        verified = "\n".join(pr.source_offer_text("https://github.com/o/archive", "v0.1.0-alpha.4",
                                                   pr.OFFER_OVERRIDE_VERIFIED))
        self.assertIn("is available at\nhttps://github.com/o/archive (provided at packaging time via "
                      "--source-offer-url), release tag v0.1.0-alpha.4.", verified)
        unverified = "\n".join(pr.source_offer_text("https://example.org/src", "v0.1.0-alpha.4",
                                                     pr.OFFER_OVERRIDE_UNVERIFIED))
        self.assertIn("release tag v0.1.0-alpha.4, not verified at packaging time.", unverified)
        for text in (verified, unverified):
            self.assertNotIn("public", text)

    def run_main(self, argv, env):
        """Run main() up to the source-offer gate; staging is stubbed to stop right after it."""
        emu = Path(tempfile.mkdtemp()) / "SheepShaver"
        emu.write_bytes(pr.ENGINE_MARKER + b"1\0" + pr.SHEEPSSL_CAPABILITY + b"\0"
                        + pr.SHEEPSSL_AUTO_MARKERS[1] + SIMPLIFY_MARKERS)
        out, err = [], []
        stop = pr.PackagingError("stopped after the source-offer gate")
        with patch.object(pr.sys, "platform", "darwin"), \
                patch.object(pr, "resolve_cellar_override", return_value=None), \
                patch.object(pr, "find_unar", return_value=emu), \
                patch.object(pr, "sheepssl_tarballs", side_effect=stop) as fetch, \
                patch.dict(os.environ, env, clear=False), \
                patch("builtins.print", side_effect=lambda *a, **k: (err if k.get("file") else out).append(" ".join(map(str, a)))):
            if pr.SOURCE_OFFER_ENV not in env:
                os.environ.pop(pr.SOURCE_OFFER_ENV, None)
            rc = pr.main(["--emulator", str(emu), *argv])
        return rc, "\n".join(out), "\n".join(err), fetch.called

    def test_main_refuses_a_missing_release_tag_before_any_request(self):
        with patch.object(pr, "http_status", side_effect=AssertionError("no network")):
            rc, _, err, staged = self.run_main([], {})
        self.assertEqual(rc, 2)
        self.assertIn("--release-tag", err)
        self.assertFalse(staged)

    def test_main_refuses_an_unreachable_offer_before_staging(self):
        with patch.object(pr, "http_status", return_value=404) as status:
            rc, _, err, staged = self.run_main(["--release-tag", f"{MAIN_TAG}"], {})
        self.assertEqual(rc, 2)
        self.assertIn("GPL source offer", err)
        self.assertFalse(staged)
        self.assertTrue(status.called)

    def test_main_checks_the_named_release_tag(self):
        seen = []
        with patch.object(pr, "http_status", side_effect=lambda url: seen.append(url) or 200):
            rc, out, err, staged = self.run_main(["--release-tag", f"{MAIN_TAG}"], {})
        self.assertTrue(staged)  # passed the gate and reached the (stubbed) staging
        self.assertTrue(seen[-1].endswith(f"/git/ref/tags/{MAIN_TAG}"))
        self.assertIn(f"tag {MAIN_TAG} (publicly reachable)", out)

    def test_main_github_override_is_verified_with_gh_not_anonymously(self):
        archive = "https://github.com/khawkins98/NewSheep"
        seen = []
        with patch.object(pr, "http_status", side_effect=AssertionError("no anonymous request")), \
                patch.object(pr, "gh_status", side_effect=lambda url: seen.append(url) or 200):
            rc, out, _, staged = self.run_main(["--release-tag", f"{MAIN_TAG}"],
                                               {pr.SOURCE_OFFER_ENV: archive})
        self.assertTrue(staged)
        self.assertEqual(seen, ["https://api.github.com/repos/khawkins98/NewSheep",
                                f"https://api.github.com/repos/khawkins98/NewSheep/git/ref/tags/{MAIN_TAG}"])
        self.assertIn("(override, verified with gh;", out)
        with patch.object(pr, "gh_status",
                          side_effect=lambda url: "gh api: HTTP 404" if "/tags/" in url else 200):
            rc, _, err, staged = self.run_main(["--release-tag", f"{OTHER_TAG}"],
                                               {pr.SOURCE_OFFER_ENV: archive})
        self.assertEqual(rc, 2)
        self.assertFalse(staged)
        self.assertIn(f"release tag {OTHER_TAG} of https://github.com/khawkins98/NewSheep is not "
                      "reachable with your gh credentials (gh api: HTTP 404)", err)

    def test_main_non_github_override_is_recorded_unverified(self):
        with patch.object(pr, "http_status", side_effect=AssertionError("no network")), \
                patch.object(pr, "gh_status", side_effect=AssertionError("no network")):
            rc, out, _, staged = self.run_main(["--release-tag", f"{MAIN_TAG}"],
                                               {pr.SOURCE_OFFER_ENV: "https://example.org/src"})
        self.assertTrue(staged)
        self.assertIn("(override, NOT verified: not a GitHub repository; the README says so)", out)

    def test_preflight_checks_only_the_offer_and_runs_before_the_engine_build(self):
        with patch.object(pr, "http_status", side_effect=AssertionError("no network")), \
                patch.dict(os.environ, {}, clear=False):
            os.environ.pop(pr.RELEASE_TAG_ENV, None)
            os.environ.pop(pr.SOURCE_OFFER_ENV, None)
            with patch("sys.stderr.write"):
                self.assertEqual(pr.main(["--preflight"]), 2)  # no tag: refused, no request
        with patch.object(pr, "http_status", return_value=200), \
                patch.object(pr, "sheepssl_tarballs", side_effect=AssertionError("must not stage")), \
                patch("builtins.print"):
            self.assertEqual(pr.main(["--preflight", "--release-tag", MAIN_TAG]), 0)
        script = (HERE.parent / "tools" / "build-release.sh").read_text()
        self.assertLess(script.index("package-release.py\" --preflight \"$@\""), script.index("autogen.sh"))

    def test_gh_status_maps_results(self):
        ok = subprocess.CompletedProcess([], 0, stdout="{}", stderr="")
        bad = subprocess.CompletedProcess([], 1, stdout="", stderr="gh: Not Found (HTTP 404)\n")
        with patch.object(pr.subprocess, "run", return_value=ok) as run:
            self.assertEqual(pr.gh_status("https://api.github.com/repos/o/r/git/ref/tags/v1"), 200)
            self.assertEqual(run.call_args.args[0][-1], "repos/o/r/git/ref/tags/v1")
            self.assertIn("GET", run.call_args.args[0])
        with patch.object(pr.subprocess, "run", return_value=bad):
            self.assertEqual(pr.gh_status("https://api.github.com/repos/o/r"), "gh api: gh: Not Found (HTTP 404)")
        with patch.object(pr.subprocess, "run", side_effect=FileNotFoundError):
            self.assertEqual(pr.gh_status("https://api.github.com/repos/o/r"), "gh is not installed")


def guest_tools_macbinary(rsrc=b"\0" * 256, ftype: bytes = b"APPL", creator: bytes = b"NSGT") -> bytes:
    """A minimal MacBinary II APPL/INIT standing in for a Retro68 Guest Tools artifact."""
    name = b"InstallCertificate"
    head = bytearray(128)
    head[1] = len(name)
    head[2:2 + len(name)] = name
    head[65:73] = ftype + creator
    head[87:91] = len(rsrc).to_bytes(4, "big")
    head[122], head[123] = 129, 129
    crc = 0
    for byte in head[:124]:  # CRC-16/XMODEM, which hfsutils checks
        crc ^= byte << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
    head[124:126] = crc.to_bytes(2, "big")
    return bytes(head) + rsrc + b"\0" * ((-len(rsrc)) % 128)


HAVE_HFSUTILS = bool(shutil.which("hformat") and shutil.which("hmkdir"))


class GuestTools(unittest.TestCase):
    """#3757: the release ships the Guest Tools template, manifest and the program's notice."""

    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="sheepssl-gtapp-pkg-"))
        self.addCleanup(shutil.rmtree, self.tmp, True)

        # Exercise the actual fork checks with a synthetic reviewed baseline.
        gt = pr._guest_tools_builder()
        fixture = self.tmp / "forks.json"
        fixture.write_text(json.dumps({key: gt.fork_hashes(b"", bytes(256))
                                       for key in gt.ARTIFACT_FILENAMES}))
        gt.FORK_LOCK = fixture
        sys.path.insert(0, str(pr.REPO_ROOT / "SheepShaver/tools/tests"))
        self.addCleanup(sys.path.remove, str(pr.REPO_ROOT / "SheepShaver/tools/tests"))
        import guest_apps_fixture
        self.apps_fixture = guest_apps_fixture
        builder = patch.object(pr, "_guest_tools_builder", return_value=gt)
        builder.start()
        self.addCleanup(builder.stop)

    def build_bundle(self) -> Path:
        gt = pr._guest_tools_builder()
        manifest = gt.load_manifest(gt.DEFAULT_MANIFEST)
        art_dir = self.tmp / "launchers"
        art_dir.mkdir(exist_ok=True)
        for artifact_id in sorted(gt.known_artifacts(manifest)):
            ftype = b"INIT" if artifact_id.endswith("-extension") else b"APPL"
            creator = b"NSGA" if artifact_id == "sheepstation-agent" else b"NSGT"
            (art_dir / gt.ARTIFACT_FILENAMES[artifact_id]).write_bytes(
                guest_tools_macbinary(ftype=ftype, creator=creator)
            )
        self.apps_fixture.pin_launcher_dir(self, art_dir, self.tmp / "lock.json")
        bundle = self.tmp / "bundle"
        with patch("builtins.print"):
            gt.main(["--template", "--bundle-dir", str(bundle), "--artifact-dir", str(art_dir)])
        return bundle

    def test_missing_bundle_is_refused_with_the_build_command(self):
        problems = pr.guest_tools_bundle_problems(self.tmp / "none")
        self.assertEqual(len(problems), 1)
        self.assertIn("make-guest-tools-disc.py --release-bundle", problems[0])
        with self.assertRaises(pr.PackagingError):
            pr.stage_guest_tools(self.tmp / "none", self.tmp / "stage")

    def test_verify_refuses_an_app_without_guest_tools(self):
        app = self.tmp / "SheepStation.app"
        (app / "Contents").mkdir(parents=True)
        self.assertIn("no Guest Tools bundle", pr.guest_tools_problems(app)[0])

    def test_launcher_notice_names_the_retro68_runtime_pieces(self):
        text = (pr.REPO_ROOT / "SheepShaver/tools/guest-tools-launcher/NOTICE.txt").read_text()
        for needle in ("libretrocrt", "libgcc", "newlib", "GCC Runtime Library Exception",
                       "sha256:e8b6cc8ac3c0cf26dcb299d5396cc7055c102b6bc46b67e2df960453af8ae92b"):
            self.assertIn(needle, text)
        # The digest is the one the host-tools Makefile builds with.
        self.assertIn("e8b6cc8ac3c0cf26dcb299d5396cc7055c102b6bc46b67e2df960453af8ae92b",
                      (pr.REPO_ROOT / "SheepShaver/mk/host-tools.mk").read_text())

    @unittest.skipUnless(HAVE_HFSUTILS, "hfsutils not installed")
    def test_manual_template_refuses_autostart_or_a_different_hidden_wizard(self):
        import hashlib
        import io
        bundle = self.build_bundle()
        gt = pr._guest_tools_builder()
        from sheeplib import hfs
        record_path = bundle / "guest-tools-bundle.json"
        record = json.loads(record_path.read_text())
        template = bundle / record["template"]
        disc = template.read_bytes()
        base = gt.apm_hfs_base(disc)
        vol = hfs.HfsVolume(io.BytesIO(disc), base=base)
        hidden = next(r for r in vol.catalog_records()[0] if r.name == "Start Setup")
        report = next(r for r in vol.catalog_records()[0] if r.name == "Guest System Report")
        for offset, reason in [(base + 107, "AutoStart slot"),
                               (vol.fork_extents(report, resource=True)[0].image_offset,
                                "fork mismatch for guest-system-report"),
                               (vol.fork_extents(hidden, resource=True)[0].image_offset,
                                "hidden Start Setup")]:
            changed = bytearray(disc)
            changed[offset] ^= 1
            template.write_bytes(changed)
            record["template_sha256"] = hashlib.sha256(changed).hexdigest()
            record_path.write_text(json.dumps(record))
            self.assertIn(reason, " ".join(pr.guest_tools_bundle_problems(bundle)))

    @unittest.skipUnless(HAVE_HFSUTILS, "hfsutils not installed")
    def test_rejects_redirected_wizard_even_with_intact_programs(self):
        import hashlib
        bundle = self.build_bundle()
        receipt = bundle / "guest-tools-bundle.json"
        record = json.loads(receipt.read_text())
        template = bundle / record["template"]
        disc = template.read_bytes()
        # Change only the folder and entry fields. Pad the summary so the
        # report label, index length, HFS layout and program forks stay intact.
        route = b"|Guest System Report|Guest System Report|-|"
        self.assertEqual(disc.count(route), 1)
        changed = disc.replace(route, b"|Network Check|Network Check|-|".ljust(len(route)))
        template.write_bytes(changed)
        record["template_sha256"] = hashlib.sha256(changed).hexdigest()
        receipt.write_text(json.dumps(record))
        self.assertIn("wizard index", " ".join(pr.guest_tools_bundle_problems(bundle)))

    @unittest.skipUnless(HAVE_HFSUTILS, "hfsutils not installed")
    def test_rejects_invalid_guest_tools_receipt(self):
        bundle = self.build_bundle()
        receipt = bundle / "guest-tools-bundle.json"
        record = json.loads(receipt.read_text())
        for field, value in (("tools_digest", "0" * 64), ("artifacts", None),
                             ("artifacts", dict.fromkeys(record["artifacts"], "bad"))):
            with self.subTest(field=field, value=value):
                receipt.write_text(json.dumps({**record, field: value}))
                self.assertIn(field, " ".join(pr.guest_tools_bundle_problems(bundle)))

    @unittest.skipUnless(HAVE_HFSUTILS, "hfsutils not installed: template build NOT MEASURED")
    def test_stale_manifest_with_matching_receipt_is_refused(self):
        import hashlib
        bundle = self.build_bundle()
        path = bundle / "guest-tools.json"
        m = json.loads(path.read_text())
        m["components"][0]["description"] += " (stale)"
        path.write_text(json.dumps(m))
        receipt = bundle / "guest-tools-bundle.json"
        record = json.loads(receipt.read_text())
        record["manifest_sha256"] = hashlib.sha256(path.read_bytes()).hexdigest()
        receipt.write_text(json.dumps(record))
        self.assertIn("manifest differs", " ".join(pr.guest_tools_bundle_problems(bundle)))

    @unittest.skipUnless(HAVE_HFSUTILS, "hfsutils not installed: template build NOT MEASURED")
    def test_stage_and_verify_a_built_bundle(self):
        bundle = self.build_bundle()
        self.assertEqual(pr.guest_tools_bundle_problems(bundle), [])
        stage = self.tmp / "stage"
        (stage / "Licenses").mkdir(parents=True)
        (stage / "Licenses" / pr.LICENCE_INDEX).write_text("index\n")
        staged = pr.stage_guest_tools(bundle, stage)
        self.assertEqual(sorted(staged), sorted([
            f"{pr.GUEST_TOOLS_DIR}/guest-tools.json",
            f"{pr.GUEST_TOOLS_DIR}/guest-tools-bundle.json",
            f"{pr.GUEST_TOOLS_DIR}/sheepstation-guest-tools-template.img",
            f"{pr.GUEST_TOOLS_LICENCE_DIR}/NOTICE.txt",
            f"{pr.GUEST_TOOLS_LICENCE_DIR}/{pr.GUEST_APPS_NOTICE}",
        ]))
        index = (stage / "Licenses" / pr.LICENCE_INDEX).read_text()
        self.assertIn("guest-tools/", index)
        # The source of the programs built elsewhere: the locked repository and commit.
        self.assertIn("Source: https://github.com/example/apps\n  commit " + "2" * 40, index)
        # Assemble the app layout the overlay produces and verify it.
        app = self.tmp / "SheepStation.app"
        for dest, src in staged.items():
            target = app / "Contents" / dest
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(src, target)
        shutil.copyfile(stage / "Licenses" / pr.LICENCE_INDEX,
                        app / "Contents" / pr.LICENCE_DIR / pr.LICENCE_INDEX)
        self.assertEqual(pr.guest_tools_problems(app), [])
        (app / "Contents" / pr.GUEST_TOOLS_LICENCE_DIR / "NOTICE.txt").unlink()
        self.assertIn("program notice", " ".join(pr.guest_tools_problems(app)))
        (app / "Contents" / pr.GUEST_TOOLS_LICENCE_DIR / pr.GUEST_APPS_NOTICE).unlink()
        self.assertIn("SheepStation-Apps notice", " ".join(pr.guest_tools_problems(app)))

    @unittest.skipUnless(HAVE_HFSUTILS, "hfsutils not installed: template build NOT MEASURED")
    def test_rejects_a_guest_apps_notice_or_record_that_is_not_the_locked_one(self):
        bundle = self.build_bundle()
        notice, record = bundle / pr.GUEST_APPS_NOTICE, bundle / pr.GUEST_APPS_RECORD
        saved = notice.read_bytes(), record.read_bytes()
        notice.write_bytes(saved[0] + b"edited")
        self.assertIn("is not the notice pinned", " ".join(pr.guest_tools_bundle_problems(bundle)))
        notice.write_bytes(saved[0])
        record.write_bytes(saved[1].replace(b'"sheepstation-retro68:', b'"other:'))
        self.assertIn(pr.GUEST_APPS_RECORD, " ".join(pr.guest_tools_bundle_problems(bundle)))
        record.write_bytes(saved[1])
        self.assertEqual(pr.guest_tools_bundle_problems(bundle), [])
        # A locked notice must still name the runtimes and the compiler that built the programs.
        for name in ("newlib", "ab" * 20):
            with patch.object(self.apps_fixture, "NOTICE",
                              self.apps_fixture.NOTICE.replace(name.encode(), b"x")):
                shutil.rmtree(self.tmp / "launchers")
                bundle = self.build_bundle()
            self.assertIn(f"lacks {name!r}", " ".join(pr.guest_tools_bundle_problems(bundle)))
        notice.unlink()
        self.assertIn(f"lacks {pr.GUEST_APPS_NOTICE}", pr.guest_tools_bundle_problems(bundle)[0])

    @unittest.skipUnless(HAVE_HFSUTILS, "hfsutils not installed: template build NOT MEASURED")
    def test_a_template_carrying_a_ca_or_lacking_the_program_is_refused(self):
        import hashlib
        import io
        bundle = self.build_bundle()
        record_path = bundle / "guest-tools-bundle.json"
        record = json.loads(record_path.read_text())
        template = bundle / record["template"]
        disc = bytearray(template.read_bytes())
        gt = pr._guest_tools_builder()
        from sheeplib import hfs
        vol = hfs.HfsVolume(io.BytesIO(bytes(disc)), base=gt.apm_hfs_base(bytes(disc)))
        files, _ = vol.catalog_records()
        ca = next(r for r in files if r.name == "SheepStation CA.crt")
        at = vol.fork_extents(ca)[0].image_offset
        disc[at:at + 4] = b"\x30\x82\x01\x00"  # a build host's CA must never ship
        template.write_bytes(bytes(disc))
        record["template_sha256"] = hashlib.sha256(bytes(disc)).hexdigest()
        record_path.write_text(json.dumps(record))
        self.assertIn("untouched placeholder", " ".join(pr.guest_tools_bundle_problems(bundle)))
        # A record that drops the program artifact is refused too.
        record["artifacts"] = {}
        record_path.write_text(json.dumps(record))
        self.assertIn("artifacts", " ".join(pr.guest_tools_bundle_problems(bundle)))

    @unittest.skipUnless(HAVE_HFSUTILS, "hfsutils not installed: template build NOT MEASURED")
    def test_bundle_with_optional_wizard_is_validated(self):
        gt = pr._guest_tools_builder()
        manifest_path = self.tmp / "guest-tools.json"
        manifest = json.loads(gt.DEFAULT_MANIFEST.read_text())
        manifest["wizard"] = {
            "name": "Setup Guest Tools",
            "artifact": "setup-guest-tools",
            "type": "APPL",
            "creator": "NSGT",
        }
        manifest_path.write_text(json.dumps(manifest))
        for comp in manifest["components"]:
            for entry in comp["files"]:
                if "source" in entry:
                    dst = self.tmp / entry["source"]
                    dst.parent.mkdir(parents=True, exist_ok=True)
                    shutil.copyfile(gt.DEFAULT_MANIFEST.parent / entry["source"], dst)
        art_dir = self.tmp / "launchers"
        art_dir.mkdir()
        for artifact_id in sorted(gt.known_artifacts(manifest)):
            ftype = b"INIT" if artifact_id.endswith("-extension") else b"APPL"
            creator = b"NSGA" if artifact_id == "sheepstation-agent" else b"NSGT"
            (art_dir / gt.ARTIFACT_FILENAMES[artifact_id]).write_bytes(
                guest_tools_macbinary(ftype=ftype, creator=creator)
            )
        self.apps_fixture.pin_launcher_dir(self, art_dir, self.tmp / "lock.json")
        bundle = self.tmp / "bundle"
        with patch("builtins.print"):
            gt.main(["--manifest", str(manifest_path), "--release-bundle",
                     "--bundle-dir", str(bundle), "--artifact-dir", str(art_dir)])
        self.assertEqual(pr.guest_tools_bundle_problems(bundle), [])
        # Dropping the wizard artifact from the record is refused.
        record_path = bundle / "guest-tools-bundle.json"
        record = json.loads(record_path.read_text())
        record["artifacts"].pop("setup-guest-tools")
        record_path.write_text(json.dumps(record))
        self.assertIn("setup-guest-tools", " ".join(pr.guest_tools_bundle_problems(bundle)))

    def test_build_release_builds_the_launcher_or_takes_a_cached_one(self):
        script = (HERE.parent / "tools" / "build-release.sh").read_text()
        self.assertIn("NS_GUEST_TOOLS_LAUNCHER", script)
        self.assertIn("NS_GUEST_TOOLS_LAUNCHER_DIR", script)
        self.assertIn("guest-tools-launcher", script)
        self.assertIn("make-guest-tools-disc.py --release-bundle", script)
        self.assertIn("--artifact-dir", script)
        self.assertNotIn("--release-bundle --launcher", script)
        self.assertIn("--guest-tools-bundle", script)

        block_start = script.index("guest_tools_launcher_dir=")
        block_end = script.index("guest_tools_bundle=")
        block = script[block_start:block_end]
        env = dict(os.environ, NS_GUEST_TOOLS_LAUNCHER="/tmp/InstallCertificate.bin")
        env.pop("NS_GUEST_TOOLS_LAUNCHER_DIR", None)
        proc = subprocess.run(
            ["bash", "-euo", "pipefail", "-c", block],
            env=env,
            capture_output=True,
            text=True,
        )
        self.assertEqual(proc.returncode, 1)
        self.assertIn("NS_GUEST_TOOLS_LAUNCHER_DIR", proc.stderr)


class HelperBundleAndBottomUpSigning(unittest.TestCase):
    """#3814 Track 2B: Option B helper .app layout, Info.plist, and bottom-up signing."""

    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="ss-helper-pkg-"))
        self.addCleanup(shutil.rmtree, self.tmp, True)

    def _build_fake_app(self) -> Path:
        app = self.tmp / "SheepStation.app"
        contents = app / "Contents"
        (contents / "MacOS").mkdir(parents=True)
        (contents / "Frameworks").mkdir()
        (contents / "Resources").mkdir(parents=True)
        (contents / pr.HELPER_CONTENTS_REL / "MacOS").mkdir(parents=True)
        (contents / pr.HELPER_FRAMEWORKS_REL).mkdir(parents=True)
        (contents / pr.HELPER_RESOURCES_REL).mkdir(parents=True)

        (contents / "MacOS" / "SheepStation").write_bytes(MACHO_BYTES)
        (contents / "MacOS" / "SheepStation").chmod(0o755)
        (contents / "MacOS" / "unar").write_bytes(MACHO_BYTES)
        (contents / "MacOS" / "unar").chmod(0o755)
        (contents / "Frameworks" / "libouter.1.dylib").write_bytes(MACHO_BYTES)
        (contents / pr.HELPER_BINARY_REL).write_bytes(MACHO_BYTES)
        (contents / pr.HELPER_BINARY_REL).chmod(0o755)
        (contents / pr.HELPER_FRAMEWORKS_REL / "libSDL3.0.dylib").write_bytes(MACHO_BYTES)
        (contents / pr.HELPER_RESOURCES_REL / "icon.icns").write_bytes(b"icns")
        (contents / pr.HELPER_PLIST_REL).write_bytes(pr.helper_info_plist(version="0.1.0"))
        return app

    def test_helper_info_plist_contract(self):
        app = self._build_fake_app()
        self.assertEqual(pr.helper_bundle_problems(app), [])
        plist = plistlib.loads((app / "Contents" / pr.HELPER_PLIST_REL).read_bytes())
        self.assertEqual(plist["CFBundleName"], "SheepStation Machine")
        self.assertEqual(plist["CFBundleDisplayName"], "SheepStation Machine")
        self.assertEqual(plist["CFBundleIdentifier"], "com.allaboutken.sheepstation.machine")
        self.assertEqual(plist["CFBundleExecutable"], "SheepShaver")
        self.assertEqual(plist["CFBundlePackageType"], "APPL")
        self.assertEqual(plist["LSMinimumSystemVersion"], pr.RELEASE_MACOS_TARGET)
        self.assertIs(plist["NSHighResolutionCapable"], True)
        self.assertEqual(plist["CFBundleIconFile"], "icon.icns")
        self.assertIs(plist["LSUIElement"], False)
        self.assertNotIn("CFBundleDocumentTypes", plist)
        self.assertTrue(plist["NSMicrophoneUsageDescription"])
        self.assertTrue(plist["NSCameraUsageDescription"])

        bad_plist = dict(plist, LSUIElement=True, LSMinimumSystemVersion="10.7.0",
                         CFBundleIdentifier="com.example.wrong",
                         CFBundleDocumentTypes=[{"CFBundleTypeExtensions": ["sheepvm"]}],
                         NSMicrophoneUsageDescription="", NSCameraUsageDescription="  ")
        (app / "Contents" / pr.HELPER_PLIST_REL).write_bytes(plistlib.dumps(bad_plist))
        problems = "\n".join(pr.helper_bundle_problems(app))
        self.assertIn("LSUIElement", problems)
        self.assertIn("LSMinimumSystemVersion", problems)
        self.assertIn("CFBundleIdentifier", problems)
        self.assertIn("CFBundleDocumentTypes", problems)
        self.assertIn("NSMicrophoneUsageDescription", problems)
        self.assertIn("NSCameraUsageDescription", problems)

    def test_sign_app_bottom_up_order_entitlement_isolation_and_no_deep(self):
        app = self._build_fake_app()
        calls: list[list[str]] = []
        pr.sign_app_bottom_up(app, identity="-", runner=lambda argv: calls.append(argv) or "")
        self.assertEqual(len(calls), 6)
        for argv in calls:
            self.assertNotIn("--deep", argv)
            self.assertIn("--timestamp=none", argv)
            self.assertNotIn("--options", argv)

        targets = [Path(c[-1]).relative_to(app).as_posix() if Path(c[-1]) != app else "." for c in calls]
        self.assertEqual(targets, [
            "Contents/Frameworks/libouter.1.dylib",
            "Contents/MacOS/unar",
            f"Contents/{pr.HELPER_FRAMEWORKS_REL}/libSDL3.0.dylib",
            f"Contents/{pr.HELPER_BINARY_REL}",
            f"Contents/{pr.HELPER_BUNDLE_REL}",
            ".",
        ])
        for argv, target in zip(calls, targets):
            has_ent = "--entitlements" in argv
            if target in (f"Contents/{pr.HELPER_BINARY_REL}", f"Contents/{pr.HELPER_BUNDLE_REL}"):
                self.assertTrue(has_ent, f"expected helper entitlements on {target}: {argv}")
                self.assertIn(str(pr.HELPER_ENTITLEMENTS), argv)
            elif target == ".":
                self.assertTrue(has_ent, f"expected outer entitlements on {target}: {argv}")
                self.assertIn(str(pr.OUTER_ENTITLEMENTS), argv)
            else:
                self.assertFalse(has_ent, f"unexpected entitlements on {target}: {argv}")

        dev_calls: list[list[str]] = []
        pr.sign_app_bottom_up(app, identity="Developer ID Application: Test",
                              runner=lambda argv: dev_calls.append(argv) or "")
        for argv in dev_calls:
            self.assertNotIn("--deep", argv)
            self.assertIn("--options", argv)
            self.assertIn("runtime", argv)
            self.assertIn("--timestamp", argv)
            self.assertNotIn("--timestamp=none", argv)

    def test_entitlement_problems_enforces_jit_and_media_isolation(self):
        self.assertEqual(pr.JIT_ENTITLEMENT_KEY, "com.apple.security.cs.allow-jit")
        helper_ents = plistlib.loads(pr.HELPER_ENTITLEMENTS.read_bytes())
        self.assertEqual(helper_ents, {
            "com.apple.security.cs.allow-jit": True,
            "com.apple.security.device.audio-input": True,
            "com.apple.security.device.camera": True,
        })
        outer_ents = plistlib.loads(pr.OUTER_ENTITLEMENTS.read_bytes())
        self.assertEqual(outer_ents, {
            "com.apple.security.device.audio-input": True,
            "com.apple.security.device.camera": True,
        })

        app = self._build_fake_app()
        (app / "Contents" / "Info.plist").write_bytes(plistlib.dumps({
            "NSMicrophoneUsageDescription": "mic",
            "NSCameraUsageDescription": "cam",
        }, fmt=plistlib.FMT_XML))
        self.assertEqual(pr.media_usage_problems(app), [])
        (app / "Contents" / "Info.plist").write_bytes(plistlib.dumps({}, fmt=plistlib.FMT_XML))
        usage_probs = "\n".join(pr.media_usage_problems(app))
        self.assertIn("NSMicrophoneUsageDescription", usage_probs)
        self.assertIn("NSCameraUsageDescription", usage_probs)

        helper_xml = plistlib.dumps(helper_ents, fmt=plistlib.FMT_XML).decode()
        outer_xml = plistlib.dumps(outer_ents, fmt=plistlib.FMT_XML).decode()
        jit_xml = plistlib.dumps({pr.JIT_ENTITLEMENT_KEY: True}, fmt=plistlib.FMT_XML).decode()
        broad_xml = plistlib.dumps({
            **helper_ents,
            pr.DISALLOWED_JIT_ENTITLEMENT_KEY: True,
        }, fmt=plistlib.FMT_XML).decode()
        empty_xml = plistlib.dumps({}, fmt=plistlib.FMT_XML).decode()

        def make_runner(mapping):
            def runner(argv, **_kw):
                target = Path(argv[-1])
                key = "." if target == app else target.relative_to(app).as_posix()
                return subprocess.CompletedProcess(argv, 0, stdout=mapping.get(key, empty_xml), stderr="")
            return runner

        ok_map = {
            ".": outer_xml,
            "Contents/MacOS/SheepStation": outer_xml,
            f"Contents/{pr.HELPER_BINARY_REL}": helper_xml,
            f"Contents/{pr.HELPER_BUNDLE_REL}": helper_xml,
        }
        self.assertEqual(pr.entitlement_problems(app, runner=make_runner(ok_map)), [])

        # Helper carrying broadened allow-unsigned-executable-memory must be rejected.
        broad_helper = dict(ok_map, **{f"Contents/{pr.HELPER_BINARY_REL}": broad_xml})
        problems_broad = pr.entitlement_problems(app, runner=make_runner(broad_helper))
        self.assertTrue(any("allow-unsigned-executable-memory" in p for p in problems_broad), problems_broad)

        # Outer app carrying JIT entitlement must be rejected.
        bad_outer = dict(ok_map, **{"Contents/MacOS/SheepStation": helper_xml})
        problems = pr.entitlement_problems(app, runner=make_runner(bad_outer))
        self.assertTrue(any("must not carry" in p and "allow-jit" in p for p in problems), problems)

        # Outer app lacking audio-input or camera entitlement must be rejected.
        missing_outer_media = dict(ok_map, **{".": empty_xml})
        problems_media = pr.entitlement_problems(app, runner=make_runner(missing_outer_media))
        self.assertTrue(any("audio-input" in p for p in problems_media), problems_media)
        self.assertTrue(any("camera" in p for p in problems_media), problems_media)

        # unar carrying any JIT or media entitlement must be rejected.
        bad_unar = dict(ok_map, **{"Contents/MacOS/unar": jit_xml})
        problems_unar = pr.entitlement_problems(app, runner=make_runner(bad_unar))
        self.assertTrue(any("Contents/MacOS/unar must not carry" in p for p in problems_unar), problems_unar)

        # Helper missing JIT or media entitlement must be rejected.
        missing_helper = dict(ok_map)
        missing_helper[f"Contents/{pr.HELPER_BINARY_REL}"] = empty_xml
        problems = pr.entitlement_problems(app, runner=make_runner(missing_helper))
        self.assertTrue(any("lacks" in p for p in problems), problems)

        # Hypervisor entitlement must never appear on the outer app or SheepShaver helper.
        hv_xml = plistlib.dumps({pr.HYPERVISOR_ENTITLEMENT_KEY: True}, fmt=plistlib.FMT_XML).decode()
        bad_hv_outer = dict(ok_map, **{"Contents/MacOS/SheepStation": hv_xml})
        self.assertTrue(
            any("hypervisor" in p for p in pr.entitlement_problems(app, runner=make_runner(bad_hv_outer)))
        )


class Gplv2LicenceGuard(unittest.TestCase):
    """#3740 / #3815: `--without-vnc` release builds stay GPLv2-compatible and fail closed."""

    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="ss-gplv2-guard-"))
        self.addCleanup(shutil.rmtree, self.tmp, True)
        self.cellar = self.tmp / "Cellar"
        self.repo = self.tmp / "repo"
        self.repo.mkdir()
        (self.repo / "COPYING.GPLv3").write_bytes((pr.REPO_ROOT / "COPYING.GPLv3").read_bytes())
        (self.repo / "COPYING").write_text("GNU GENERAL PUBLIC LICENSE\nVersion 2\n")
        (self.repo / "COPYRIGHT").write_text("SheepShaver (C) Christian Bauer\n")
        (self.repo / "CREDITS.md").write_text("# Credits\n")
        (self.repo / "SheepShaver/src/slirp").mkdir(parents=True)
        (self.repo / "SheepShaver/src/slirp/COPYRIGHT").write_text("Danny Gasparovski\n")
        self.dl = self.tmp / "dl"
        self.dl.mkdir()
        self.VERSIONS = SheepSSL.VERSIONS
        self.TEXTS = SheepSSL.TEXTS

    def _fake_sheepssl_sources(self):
        return SheepSSL.fake_sources(self)

    def _keg(self, name: str, version: str, dylibs: list[str], spdx: str | None,
             *, bin_name: str | None = None) -> tuple[dict[str, Path], dict[str, Path]]:
        keg = self.cellar / name / version
        (keg / "lib").mkdir(parents=True, exist_ok=True)
        (keg / "LICENSE.txt").write_text(f"{name} licence\n")
        if spdx is not None:
            (keg / "sbom.spdx.json").write_text(json.dumps({"packages": [{
                "name": name,
                "licenseConcluded": spdx,
                "downloadLocation": f"https://example.org/{name}.tar.gz",
            }]}))
        out_dylibs = {}
        for d in dylibs:
            p = keg / "lib" / d
            p.write_bytes(MACHO_BYTES)
            out_dylibs[d] = p
        out_exes = {}
        if bin_name:
            (keg / "bin").mkdir(parents=True, exist_ok=True)
            exe = keg / "bin" / bin_name
            exe.write_bytes(MACHO_BYTES)
            exe.chmod(0o755)
            out_exes[f"MacOS/{bin_name}"] = exe
        return out_dylibs, out_exes

    def test_spdx_expression_compatibility_parser(self):
        accepted = [
            "Zlib",
            "GPL-2.0-or-later AND LGPL-2.1-or-later",
            "LGPL-2.1-or-later",
            "(Apache-2.0 OR MIT)",
            "IJG AND Zlib AND BSD-3-Clause",
            "libpng-2.0",
            "((Zlib))",
            "MIT AND (GPL-3.0-only OR BSD-3-Clause)",
            "GPL-2.0-only",
        ]
        for expr in accepted:
            with self.subTest(accepted=expr):
                self.assertTrue(pr.is_gplv2_compatible_spdx(expr), expr)

        rejected = [
            "Apache-2.0",
            "OpenSSL",
            "SSLEAY",
            "MIT AND Apache-2.0",
            "GPL-3.0-only",
            "GPL-3.0-or-later",
            "LGPL-3.0-only",
            "LGPL-3.0-or-later",
            "AGPL-3.0-only",
            "AGPL-3.0-or-later",
            None,
            "",
            "   ",
            "NOASSERTION",
            "NONE",
            "(MIT",
            "MIT)",
            "()",
            "MIT Apache-2.0",
            "MIT OR",
            "Apache-2.0 OR",
            "Unknown-License-1.0",
            "GPL-2.0-or-later WITH GCC-exception-3.1",
            "(MIT OR )",
        ]
        for expr in rejected:
            with self.subTest(rejected=expr):
                self.assertFalse(pr.is_gplv2_compatible_spdx(expr), repr(expr))

    def test_stage_licences_refuses_openssl_vnc_and_incompatible_spdx(self):
        sdl_dylibs, _ = self._keg("sdl3", "3.4.14", ["libSDL3.0.dylib"], "Zlib")
        vde_dylibs, _ = self._keg("vde", "2.3.3", ["libvdeplug.3.dylib"],
                                  "GPL-2.0-or-later AND LGPL-2.1-or-later")
        _, unar_exes = self._keg("unar", "1.10.8_7", [], "LGPL-2.1-or-later", bin_name="unar")

        clean_dylibs = {**sdl_dylibs, **vde_dylibs}
        staged = pr.stage_licences(clean_dylibs, self.tmp / "stage-clean", self.repo,
                                   executables=unar_exes)
        index = staged["Resources/Licenses/README.txt"].read_text()
        self.assertIn("Zlib", index)
        self.assertIn("GPL-2.0-or-later AND LGPL-2.1-or-later", index)
        self.assertIn("LGPL-2.1-or-later", index)

        # OpenSSL (Apache-2.0) is refused.
        ssl_dylibs, _ = self._keg("openssl@4", "4.1.1", ["libssl.4.dylib", "libcrypto.4.dylib"],
                                  "Apache-2.0")
        with self.assertRaisesRegex(pr.PackagingError, "#3740"):
            pr.stage_licences({**clean_dylibs, **ssl_dylibs}, self.tmp / "stage-ssl", self.repo)

        # libvncserver is refused even if its own SBOM is GPL-2.0-or-later.
        vnc_dylibs, _ = self._keg("libvncserver", "0.9.15_1", ["libvncserver.1.dylib"],
                                  "GPL-2.0-or-later")
        with self.assertRaisesRegex(pr.PackagingError, "#3740"):
            pr.stage_licences({**clean_dylibs, **vnc_dylibs}, self.tmp / "stage-vnc", self.repo)

        # Incompatible or missing SBOM SPDX expressions are refused fail-closed.
        for bad_spdx in ("Apache-2.0", "OpenSSL", "MIT AND Apache-2.0", "GPL-3.0-only", "NOASSERTION", None):
            bad_dylibs, _ = self._keg("badpkg", "1.0.0", ["libbad.1.dylib"], bad_spdx)
            with self.subTest(bad_spdx=bad_spdx), self.assertRaisesRegex(pr.PackagingError, "#3740"):
                pr.stage_licences({**clean_dylibs, **bad_dylibs}, self.tmp / "stage-bad", self.repo)

    def test_build_release_passes_without_vnc_and_checks_zero_vnc_openssl(self):
        script = (HERE.parent / "tools" / "build-release.sh").read_text()
        self.assertNotIn("--with-vnc", script)
        self.assertNotIn("--without-vnc", script)
        configure_idx = script.index("./configure ")
        pkg_idx = script.index("package-release.py --sheepssl-prefix")
        check_idx = script.index("otool -L ./SheepShaver")
        self.assertLess(configure_idx, check_idx)
        self.assertLess(check_idx, pkg_idx)
        self.assertIn("libvncserver|libssl|libcrypto", script)

    def _build_clean_without_vnc_app(self):
        app = self.tmp / "SheepStation.app"
        contents = app / "Contents"
        (contents / "MacOS").mkdir(parents=True)
        (contents / "Frameworks").mkdir()
        (contents / pr.HELPER_CONTENTS_REL / "MacOS").mkdir(parents=True)
        (contents / pr.HELPER_FRAMEWORKS_REL).mkdir(parents=True)
        (contents / pr.HELPER_RESOURCES_REL).mkdir(parents=True)
        (contents / "Resources" / "ether-ndrv").mkdir(parents=True)
        (contents / "Resources" / "docs").mkdir(parents=True)
        (contents / "Resources" / "ether-ndrv" / "ethernet-pci.pef").write_bytes(b"pef")
        (contents / "Resources" / "docs" / "FAQ.md").write_text("# FAQ\n")

        (contents / "Info.plist").write_bytes(plistlib.dumps({
            "CFBundleExecutable": "SheepStation",
            "LSMinimumSystemVersion": pr.RELEASE_MACOS_TARGET,
            "NSMicrophoneUsageDescription": pr.MICROPHONE_USAGE_DESCRIPTION,
            "NSCameraUsageDescription": pr.CAMERA_USAGE_DESCRIPTION,
            "CFBundleDocumentTypes": [
                {
                    "CFBundleTypeExtensions": ["sheepstation"],
                    "CFBundleTypeName": "SheepStation Mac",
                    "CFBundleTypeRole": "Editor",
                    "LSHandlerRank": "Owner",
                },
                {
                    "CFBundleTypeExtensions": ["sheepvm"],
                    "CFBundleTypeName": "SheepShaver Virtual Machine",
                    "CFBundleTypeRole": "Editor",
                    "LSHandlerRank": "Alternate",
                    "LSTypeIsPackage": True,
                },
                {
                    "CFBundleTypeExtensions": list(pr.DISK_IMAGE_ASSOCIATION_EXTS),
                    "CFBundleTypeName": "Classic Mac Disk Image",
                    "CFBundleTypeRole": "Viewer",
                    "LSHandlerRank": "Alternate",
                },
            ],
        }))
        outer_bin = contents / "MacOS" / "SheepStation"
        outer_bin.write_bytes(MACHO_BYTES)
        outer_bin.chmod(0o755)

        (contents / pr.HELPER_RESOURCES_REL / "icon.icns").write_bytes(b"icns")
        (contents / pr.HELPER_PLIST_REL).write_bytes(pr.helper_info_plist(version="0.1.0"))
        helper_bin = contents / pr.HELPER_BINARY_REL
        helper_bin.write_bytes(
            MACHO_BYTES + pr.ENGINE_MARKER + b"1\0"
            + pr.SHEEPSSL_CAPABILITY + b"\0" + pr.SHEEPSSL_AUTO_MARKERS[1] + SIMPLIFY_MARKERS
        )
        helper_bin.chmod(0o755)

        sdl_dylibs, _ = self._keg("sdl3", "3.4.14", ["libSDL3.0.dylib"], "Zlib")
        vde_dylibs, _ = self._keg("vde", "2.3.3", ["libvdeplug.3.dylib"],
                                  "GPL-2.0-or-later AND LGPL-2.1-or-later")
        _, unar_exes = self._keg("unar", "1.10.8_7", [], "LGPL-2.1-or-later", bin_name="unar")
        shutil.copy2(sdl_dylibs["libSDL3.0.dylib"], contents / pr.HELPER_FRAMEWORKS_REL / "libSDL3.0.dylib")
        shutil.copy2(vde_dylibs["libvdeplug.3.dylib"], contents / pr.HELPER_FRAMEWORKS_REL / "libvdeplug.3.dylib")
        shutil.copy2(unar_exes["MacOS/unar"], contents / "MacOS" / "unar")
        bridge_bin = contents / "MacOS" / pr.MCP_BRIDGE_NAME
        bridge_bin.write_bytes(MACHO_BYTES)
        bridge_bin.chmod(0o755)

        stage_dir = self.tmp / "stage"
        pr.stage_licences({**sdl_dylibs, **vde_dylibs}, stage_dir, self.repo, executables=unar_exes)

        # Add SheepSSL static notices (matching a real release bundle).
        ssl_sources, ssl_tarballs = self._fake_sheepssl_sources()
        pr.stage_sheepssl_licences(ssl_sources, ssl_tarballs, stage_dir, release_tag="v0.1.0-alpha.4")
        shutil.copytree(stage_dir / "Licenses", contents / pr.LICENCE_DIR)
        (contents / pr.LICENCE_DIR / pr.DEP_MANIFEST).write_text(json.dumps({
            "schema": 1, "cargo": [], "npm": [], "npm_not_bundled": [],
        }))

        macho_graph = {
            outer_bin.resolve(): pr.MachO(["/usr/lib/libSystem.B.dylib"], None, [], pr.RELEASE_MACOS_TARGET),
            helper_bin.resolve(): pr.MachO([
                pr.FRAMEWORK_REF + "libSDL3.0.dylib",
                pr.FRAMEWORK_REF + "libvdeplug.3.dylib",
                "/usr/lib/libSystem.B.dylib",
            ], None, [], pr.RELEASE_MACOS_TARGET),
            (contents / pr.HELPER_FRAMEWORKS_REL / "libSDL3.0.dylib").resolve(): pr.MachO(
                ["/usr/lib/libSystem.B.dylib"], pr.FRAMEWORK_REF + "libSDL3.0.dylib", [], "26.0"
            ),
            (contents / pr.HELPER_FRAMEWORKS_REL / "libvdeplug.3.dylib").resolve(): pr.MachO(
                ["/usr/lib/libSystem.B.dylib"], pr.FRAMEWORK_REF + "libvdeplug.3.dylib", [], "26.0"
            ),
            (contents / "MacOS" / "unar").resolve(): pr.MachO(["/usr/lib/libSystem.B.dylib"], None, [], "26.0"),
            bridge_bin.resolve(): pr.MachO(["/usr/lib/libSystem.B.dylib"], None, [], pr.RELEASE_MACOS_TARGET),
        }
        return app, macho_graph, ssl_sources

    def test_verify_app_passes_clean_without_vnc_and_fails_on_mutations(self):
        app, macho_graph, ssl_sources = self._build_clean_without_vnc_app()
        contents = app / "Contents"
        helper_ents = plistlib.loads(pr.HELPER_ENTITLEMENTS.read_bytes())
        outer_ents = plistlib.loads(pr.OUTER_ENTITLEMENTS.read_bytes())
        helper_xml = plistlib.dumps(helper_ents, fmt=plistlib.FMT_XML).decode()
        outer_xml = plistlib.dumps(outer_ents, fmt=plistlib.FMT_XML).decode()
        empty_xml = plistlib.dumps({}, fmt=plistlib.FMT_XML).decode()

        bad_unar = False

        def run_subproc(argv, **_kw):
            if argv[0] == "codesign" and "-d" in argv:
                target = Path(argv[-1])
                if target in (contents / pr.HELPER_BINARY_REL, contents / pr.HELPER_BUNDLE_REL):
                    payload = helper_xml
                elif target in (app, contents / "MacOS" / "SheepStation"):
                    payload = outer_xml
                else:
                    payload = empty_xml
                return subprocess.CompletedProcess(argv, 0, stdout=payload, stderr="")
            if argv == ["codesign", "--verify", "--strict", str(contents / "MacOS" / "unar")] and bad_unar:
                return subprocess.CompletedProcess(argv, 1, stdout="", stderr="invalid signature")
            if argv[0] == "codesign" and "--verify" in argv:
                return subprocess.CompletedProcess(argv, 0, stdout="", stderr="")
            if argv[0] == str(contents / "MacOS" / "unar"):
                return subprocess.CompletedProcess(argv, 0, stdout="v1.10.8\n", stderr="")
            if argv[0] == str(contents / "MacOS" / pr.MCP_BRIDGE_NAME):
                return subprocess.CompletedProcess(argv, 0, stdout="mcp-stdio-bridge 1.0.0\n", stderr="")
            raise AssertionError(f"unexpected subprocess {argv}")

        def fake_inspector(path: Path) -> pr.MachO:
            return macho_graph[path.resolve()]

        orig_unar_problems = pr.unar_problems
        orig_mcp_problems = pr.mcp_packaging_problems
        orig_entitlement_problems = pr.entitlement_problems

        def run_verify(graph_override=None):
            active_graph = macho_graph if graph_override is None else graph_override

            def fake_run(argv, **_kw):
                if argv[0] == "otool":
                    flag, target = argv[1], Path(argv[2]).resolve()
                    info = active_graph[target]
                    if flag == "-D":
                        return f"{target}:\n{info.own_id}\n" if info.own_id else f"{target}:\n"
                    if flag == "-l":
                        return f"{target}:\n  minos {info.minos or '26.2'}\n"
                    if flag == "-L":
                        lines = [f"{target}:"]
                        if info.own_id:
                            lines.append(f"\t{info.own_id} (compatibility version 1.0.0, current version 1.0.0)")
                        for dep in info.deps:
                            lines.append(f"\t{dep} (compatibility version 1.0.0, current version 1.0.0)")
                        return "\n".join(lines) + "\n"
                if argv[0] == "nm":
                    return "_main\n_gnutls_global_init\n"
                return ""

            insp = lambda p: active_graph[p.resolve()]
            with patch.object(pr, "run", side_effect=fake_run), \
                    patch.object(pr.subprocess, "run", side_effect=run_subproc), \
                    patch.object(pr, "sheepssl_sources", return_value=ssl_sources), \
                    patch.object(pr, "unar_problems", side_effect=lambda a: orig_unar_problems(a, runner=run_subproc, inspector=insp)), \
                    patch.object(pr, "mcp_packaging_problems", side_effect=lambda a: orig_mcp_problems(a, inspector=insp, runner=run_subproc)), \
                    patch.object(pr, "entitlement_problems", side_effect=lambda a: orig_entitlement_problems(a, runner=run_subproc)), \
                    patch.object(pr, "app_dependency_problems", return_value=[]), \
                    patch.object(pr, "guest_tools_problems", return_value=[]), \
                    patch.object(pr, "upgrade_disc_problems", return_value=[]):
                return pr.verify_app(app)

        # Clean --without-vnc bundle passes verify_app().
        self.assertEqual(run_verify(), [])
        self.assertEqual(pr.gplv2_licence_problems(app, inspector=fake_inspector, sources=ssl_sources), [])

        launcher_notice = contents / pr.LICENCE_DIR / "NewSheep" / "COPYING.GPLv3"
        original_notice = launcher_notice.read_bytes()
        launcher_notice.unlink()
        for content in (None, b"", b"  \n"):
            with self.subTest(content=content):
                if content is not None:
                    launcher_notice.write_bytes(content)
                self.assertIn(f"missing or empty licence at {launcher_notice.relative_to(app)}", run_verify())
        launcher_notice.write_bytes(original_notice)

        bad_unar = True
        self.assertIn("codesign --verify (unar) failed: invalid signature", run_verify())
        bad_unar = False

        # Mutation 0: planting retired CPython or launcher scripts fails verify_app().
        planted_py = contents / "Resources" / "python" / "bin" / "python3"
        planted_py.parent.mkdir(parents=True)
        planted_py.write_text("#!/bin/sh\n")
        problems_py = run_verify()
        self.assertTrue(any("#98 1B" in p for p in problems_py), problems_py)
        shutil.rmtree(contents / "Resources" / "python")

        planted_launcher = contents / "Resources" / "launcher" / "sheep"
        planted_launcher.parent.mkdir(parents=True)
        planted_launcher.write_text("#!/bin/sh\n")
        problems_launcher = run_verify()
        self.assertTrue(any("#98 1A" in p for p in problems_launcher), problems_launcher)
        shutil.rmtree(contents / "Resources" / "launcher")

        # Mutation 1: planting libssl.4.dylib or libcrypto.4.dylib in Contents/Frameworks/ fails --verify.
        for name in ("libssl.4.dylib", "libcrypto.4.dylib", "libvncserver.1.dylib"):
            planted = contents / "Frameworks" / name
            planted.write_bytes(MACHO_BYTES)
            graph = dict(macho_graph)
            graph[planted.resolve()] = pr.MachO(["/usr/lib/libSystem.B.dylib"], pr.FRAMEWORK_REF + name, [], "26.0")
            problems = run_verify(graph)
            self.assertTrue(any("#3740" in p and name in p for p in problems), (name, problems))
            planted.unlink()

        # Mutation 2: planting libssl.4.dylib in helper Frameworks/ fails --verify.
        helper_planted = contents / pr.HELPER_FRAMEWORKS_REL / "libssl.4.dylib"
        helper_planted.write_bytes(MACHO_BYTES)
        graph = dict(macho_graph)
        graph[helper_planted.resolve()] = pr.MachO(
            ["/usr/lib/libSystem.B.dylib"], pr.FRAMEWORK_REF + "libssl.4.dylib", [], "26.0"
        )
        problems = run_verify(graph)
        self.assertTrue(any("#3740" in p and "libssl.4.dylib" in p for p in problems), problems)
        helper_planted.unlink()

        # Mutation 3: linking libcrypto / libvncserver from any bundled Mach-O fails --verify.
        unar_bin = (contents / "MacOS" / "unar").resolve()
        for bad_ref in (pr.FRAMEWORK_REF + "libcrypto.4.dylib", "/opt/homebrew/opt/libvncserver/lib/libvncserver.1.dylib"):
            graph = dict(macho_graph)
            graph[unar_bin] = pr.MachO([bad_ref], None, [], "26.0")
            problems = run_verify(graph)
            self.assertTrue(any("#3740" in p and bad_ref in p for p in problems), (bad_ref, problems))

        # Mutation 4: tampering/planting Apache-2.0 / OpenSSL SPDX in Licenses/README.txt fails --verify.
        readme = contents / pr.LICENCE_DIR / pr.LICENCE_INDEX
        orig_readme = readme.read_text()
        try:
            for mutated in (
                orig_readme.replace("Licence (Homebrew SBOM): Zlib", "Licence (Homebrew SBOM): Apache-2.0"),
                orig_readme.replace("Licence (Homebrew SBOM): Zlib", "SPDX: Apache-2.0"),
                orig_readme.replace("Licence (Homebrew SBOM): Zlib\n", ""),
                orig_readme + "\nopenssl@4-4.1.1/\n  Provides: libssl.4.dylib\n  SPDX: Apache-2.0\n",
                orig_readme + "\nfoo-1.0/\n  Provides: libfoo.1.dylib\n  SPDX: OpenSSL\n",
            ):
                readme.write_text(mutated)
                problems = run_verify()
                self.assertTrue(any("#3740" in p for p in problems), problems)
        finally:
            readme.write_text(orig_readme)

        # Mutation 5: planting dev-only MCP markers, bundling mcp-headless, or dropping mcp-stdio-bridge fails verify_app().
        bridge_bin = contents / "MacOS" / pr.MCP_BRIDGE_NAME
        orig_bridge = bridge_bin.read_bytes()
        outer_bin = contents / "MacOS" / "SheepStation"
        orig_outer = outer_bin.read_bytes()
        try:
            for marker in pr.DEV_MCP_MARKERS:
                outer_bin.write_bytes(orig_outer + b"\0" + marker + b"\0")
                problems_outer_dev = run_verify()
                self.assertTrue(
                    any(marker.decode("ascii") in p for p in problems_outer_dev),
                    (marker, problems_outer_dev),
                )
            outer_bin.write_bytes(orig_outer)

            bridge_bin.write_bytes(orig_bridge + b"\0mcp_dev_read_memory\0")
            problems_bridge_dev = run_verify()
            self.assertTrue(
                any("mcp_dev_read_memory" in p for p in problems_bridge_dev),
                problems_bridge_dev,
            )
            bridge_bin.write_bytes(orig_bridge)

            planted_headless = contents / "MacOS" / pr.MCP_HEADLESS_NAME
            planted_headless.write_bytes(MACHO_BYTES)
            graph = dict(macho_graph)
            graph[planted_headless.resolve()] = pr.MachO(["/usr/lib/libSystem.B.dylib"], None, [], pr.RELEASE_MACOS_TARGET)
            problems_headless = run_verify(graph)
            self.assertTrue(any("mcp-headless" in p for p in problems_headless), problems_headless)
            planted_headless.unlink()

            bridge_bin.unlink()
            problems_missing_bridge = run_verify()
            self.assertTrue(any("mcp-stdio-bridge" in p for p in problems_missing_bridge), problems_missing_bridge)
        finally:
            outer_bin.write_bytes(orig_outer)
            bridge_bin.write_bytes(orig_bridge)

    @unittest.skipUnless(
        sys.platform == "darwin" and shutil.which("otool") and shutil.which("clang"),
        "real Mach-O otool mutation check requires macOS clang + otool",
    )
    def test_real_otool_mutation_control_catches_planted_libssl_and_dylib_link(self):
        app, _, ssl_sources = self._build_clean_without_vnc_app()
        contents = app / "Contents"
        # Replace synthetic Mach-O bytes with real compiled Mach-Os so `pr.inspect` runs real `otool`.
        c_lib = self.tmp / "noop.c"
        c_lib.write_text("int ss_noop(void) { return 0; }\n")
        c_exe = self.tmp / "main.c"
        c_exe.write_text("int main(void) { return 0; }\n")

        sdl_dylib = contents / pr.HELPER_FRAMEWORKS_REL / "libSDL3.0.dylib"
        vde_dylib = contents / pr.HELPER_FRAMEWORKS_REL / "libvdeplug.3.dylib"
        for target, ref_name in ((sdl_dylib, "libSDL3.0.dylib"), (vde_dylib, "libvdeplug.3.dylib")):
            subprocess.run(
                ["clang", "-dynamiclib", "-install_name", pr.FRAMEWORK_REF + ref_name,
                 str(c_lib), "-o", str(target)],
                check=True, capture_output=True, text=True, timeout=30,
            )
        for exe in (
            contents / "MacOS" / "SheepStation",
            contents / pr.HELPER_BINARY_REL,
            contents / "MacOS" / "unar",
        ):
            subprocess.run(["clang", str(c_exe), "-o", str(exe)],
                           check=True, capture_output=True, text=True, timeout=30)

        self.assertEqual(pr.gplv2_licence_problems(app, sources=ssl_sources), [])

        # Plant a real Mach-O dylib named libssl.4.dylib AND link it from SheepShaver.
        libssl = contents / pr.HELPER_FRAMEWORKS_REL / "libssl.4.dylib"
        subprocess.run(
            ["clang", "-dynamiclib", "-install_name", pr.FRAMEWORK_REF + "libssl.4.dylib",
             str(c_lib), "-o", str(libssl)],
            check=True, capture_output=True, text=True, timeout=30,
        )
        subprocess.run(
            ["clang", str(c_exe), str(libssl), "-o", str(contents / pr.HELPER_BINARY_REL)],
            check=True, capture_output=True, text=True, timeout=30,
        )
        problems = pr.gplv2_licence_problems(app, sources=ssl_sources)
        self.assertTrue(any("libssl.4.dylib" in p and "#3740" in p for p in problems), problems)
        self.assertTrue(any("SheepShaver" in p and "libssl.4.dylib" in p for p in problems), problems)


class DocumentTypesAndHelperBanTests(unittest.TestCase):
    """Verify outer Info.plist / tauri.conf.json file associations and helper plist ban."""

    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="ss-doctypes-"))
        self.addCleanup(shutil.rmtree, self.tmp, True)

    def test_checked_in_tauri_conf_and_info_plist_match_contract(self):
        tauri_conf = json.loads((HERE.parent / "src-tauri" / "tauri.conf.json").read_text())
        assocs = tauri_conf["bundle"]["fileAssociations"]
        by_ext = {}
        for assoc in assocs:
            for ext in assoc["ext"]:
                by_ext[ext.lower()] = assoc

        self.assertEqual(by_ext["sheepstation"]["rank"], "Owner")
        self.assertEqual(by_ext["sheepvm"]["role"], "Editor")
        self.assertIn(by_ext["sheepvm"]["rank"], ("Default", "Alternate"))
        for ext in pr.DISK_IMAGE_ASSOCIATION_EXTS:
            self.assertEqual(by_ext[ext]["rank"], "Alternate", ext)

        outer_app = self.tmp / "CheckedIn.app"
        (outer_app / "Contents").mkdir(parents=True)
        shutil.copy2(HERE.parent / "src-tauri" / "Info.plist", outer_app / "Contents" / "Info.plist")
        self.assertEqual(pr.document_type_problems(outer_app), [])

    def test_document_type_problems_enforces_ranks_package_and_helper_ban(self):
        app = self.tmp / "SheepStation.app"
        contents = app / "Contents"
        (contents / "MacOS").mkdir(parents=True)
        (contents / pr.HELPER_CONTENTS_REL / "MacOS").mkdir(parents=True)
        (contents / pr.HELPER_RESOURCES_REL).mkdir(parents=True)
        (contents / pr.HELPER_BINARY_REL).write_bytes(MACHO_BYTES)
        (contents / pr.HELPER_BINARY_REL).chmod(0o755)
        (contents / pr.HELPER_RESOURCES_REL / "icon.icns").write_bytes(b"icns")
        (contents / pr.HELPER_PLIST_REL).write_bytes(pr.helper_info_plist(version="1.0.0"))

        valid_plist = plistlib.loads((HERE.parent / "src-tauri" / "Info.plist").read_bytes())
        (contents / "Info.plist").write_bytes(plistlib.dumps(valid_plist))
        self.assertEqual(pr.document_type_problems(app), [])
        self.assertEqual(pr.helper_bundle_problems(app), [])

        # Missing LSTypeIsPackage on .sheepvm fails.
        no_pkg = json.loads(json.dumps(valid_plist))
        no_pkg["CFBundleDocumentTypes"][1].pop("LSTypeIsPackage", None)
        (contents / "Info.plist").write_bytes(plistlib.dumps(no_pkg))
        self.assertTrue(any("LSTypeIsPackage" in p for p in pr.document_type_problems(app)))

        # Non-Owner rank on .sheepstation fails.
        non_owner = json.loads(json.dumps(valid_plist))
        non_owner["CFBundleDocumentTypes"][0]["LSHandlerRank"] = "Alternate"
        (contents / "Info.plist").write_bytes(plistlib.dumps(non_owner))
        self.assertTrue(any(".sheepstation" in p and "Owner" in p for p in pr.document_type_problems(app)))

        # Non-Alternate rank on disk images fails.
        bad_disk_rank = json.loads(json.dumps(valid_plist))
        bad_disk_rank["CFBundleDocumentTypes"][2]["LSHandlerRank"] = "Owner"
        (contents / "Info.plist").write_bytes(plistlib.dumps(bad_disk_rank))
        self.assertTrue(any("Alternate" in p for p in pr.document_type_problems(app)))

        # Helper plist must NEVER carry CFBundleDocumentTypes.
        bad_helper = plistlib.loads((contents / pr.HELPER_PLIST_REL).read_bytes())
        bad_helper["CFBundleDocumentTypes"] = valid_plist["CFBundleDocumentTypes"]
        (contents / pr.HELPER_PLIST_REL).write_bytes(plistlib.dumps(bad_helper))
        self.assertTrue(any("CFBundleDocumentTypes" in p for p in pr.helper_bundle_problems(app)))


class HostServiceHelperStagingTests(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="ss-host-svc-pkg-"))
        self.addCleanup(shutil.rmtree, self.tmp, True)

    def _write_exec(self, path: Path, content: bytes = MACHO_BYTES) -> Path:
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(content)
        path.chmod(0o755)
        return path

    def test_discover_and_stage_webview_helper_when_absent_and_present(self):
        emu_dir = self.tmp / "engine"
        emulator = self._write_exec(emu_dir / "SheepShaver")

        # Absent optional helper returns empty dicts.
        exes, files = pr.discover_host_service_helpers(emulator)
        self.assertEqual(exes, {})
        self.assertEqual(files, {})

        # Non-executable web helper is ignored.
        web_helper = emu_dir / pr.WEBVIEW_HELPER_NAME
        web_helper.write_bytes(MACHO_BYTES)
        web_helper.chmod(0o644)
        exes, files = pr.discover_host_service_helpers(emulator)
        self.assertEqual(exes, {})
        self.assertEqual(files, {})

        # Executable web helper is discovered and staged inside Helper.app/Contents/MacOS/.
        web_helper.chmod(0o755)
        exes, files = pr.discover_host_service_helpers(emulator)
        self.assertEqual(exes, {pr.WEBVIEW_HELPER_REL: web_helper})
        self.assertEqual(files, {})

        stage_dir = self.tmp / "stage"
        with patch.object(pr, "run", return_value=""):
            staged = pr.stage(
                pr.Plan(executable=emulator),
                stage_dir,
                helper_extra_executables={
                    pr.WEBVIEW_HELPER_REL: pr.Plan(executable=web_helper),
                },
            )
        self.assertIn(pr.WEBVIEW_HELPER_REL, staged)
        self.assertEqual(staged[pr.WEBVIEW_HELPER_REL].stat().st_mode & 0o777, 0o755)

    def test_discover_refuses_helper_missing_required_sibling_file(self):
        emu_dir = self.tmp / "engine"
        emulator = self._write_exec(emu_dir / "SheepShaver")
        self._write_exec(emu_dir / "example-helper")
        spec = pr.HostServiceHelperSpec(
            binary_name="example-helper",
            bundle_rel=f"{pr.HELPER_CONTENTS_REL}/MacOS/example-helper",
            verify_label="example-helper",
            entitlements=self.tmp / "example.entitlements",
            required_sibling_files=("example.policy",),
        )
        with self.assertRaises(pr.PackagingError):
            pr.discover_host_service_helpers(emulator, specs=(spec,))

        policy = emu_dir / "example.policy"
        policy.write_text("policy\n")
        exes, files = pr.discover_host_service_helpers(emulator, specs=(spec,))
        self.assertEqual(exes, {spec.bundle_rel: emu_dir / "example-helper"})
        self.assertEqual(files, {f"{pr.HELPER_RESOURCES_REL}/example.policy": policy})

    def test_sign_and_entitlement_checks_cover_webview_helper(self):
        app = self.tmp / "SheepStation.app"
        contents = app / "Contents"
        (contents / "MacOS").mkdir(parents=True)
        (contents / pr.HELPER_RESOURCES_REL).mkdir(parents=True)
        self._write_exec(contents / "MacOS" / "SheepStation")
        self._write_exec(contents / pr.HELPER_BINARY_REL)
        self._write_exec(contents / pr.WEBVIEW_HELPER_REL)
        (contents / pr.HELPER_RESOURCES_REL / "icon.icns").write_bytes(b"icns")
        (contents / pr.HELPER_PLIST_REL).write_bytes(pr.helper_info_plist(version="1.0.0"))
        self.assertEqual(pr.helper_bundle_problems(app), [])

        wv_ents_file = self.tmp / "webview_helper.entitlements"
        wv_ents_file.write_bytes(plistlib.dumps({pr.JIT_ENTITLEMENT_KEY: True}, fmt=plistlib.FMT_XML))

        calls: list[list[str]] = []
        pr.sign_app_bottom_up(
            app,
            identity="-",
            host_service_entitlements={pr.WEBVIEW_HELPER_REL: wv_ents_file},
            runner=lambda argv: calls.append(argv) or "",
        )
        signed = [
            (Path(c[-1]).relative_to(app).as_posix() if Path(c[-1]) != app else ".", c)
            for c in calls
        ]
        targets = [t for t, _ in signed]
        self.assertEqual(targets, [
            f"Contents/{pr.WEBVIEW_HELPER_REL}",
            f"Contents/{pr.HELPER_BINARY_REL}",
            f"Contents/{pr.HELPER_BUNDLE_REL}",
            ".",
        ])
        self.assertIn(str(wv_ents_file), signed[0][1])

        helper_xml = plistlib.dumps(plistlib.loads(pr.HELPER_ENTITLEMENTS.read_bytes()), fmt=plistlib.FMT_XML).decode()
        outer_xml = plistlib.dumps(plistlib.loads(pr.OUTER_ENTITLEMENTS.read_bytes()), fmt=plistlib.FMT_XML).decode()
        wv_ok_xml = plistlib.dumps({pr.JIT_ENTITLEMENT_KEY: True}, fmt=plistlib.FMT_XML).decode()
        empty_xml = plistlib.dumps({}, fmt=plistlib.FMT_XML).decode()

        def make_runner(mapping):
            def runner(argv, **_kw):
                target = Path(argv[-1])
                key = "." if target == app else target.relative_to(app).as_posix()
                return subprocess.CompletedProcess(argv, 0, stdout=mapping.get(key, empty_xml), stderr="")
            return runner

        ok_map = {
            ".": outer_xml,
            "Contents/MacOS/SheepStation": outer_xml,
            f"Contents/{pr.HELPER_BINARY_REL}": helper_xml,
            f"Contents/{pr.HELPER_BUNDLE_REL}": helper_xml,
            f"Contents/{pr.WEBVIEW_HELPER_REL}": wv_ok_xml,
        }
        self.assertEqual(pr.entitlement_problems(app, runner=make_runner(ok_map)), [])

        # Missing allow-jit is rejected on webview helper.
        no_jit = dict(ok_map, **{f"Contents/{pr.WEBVIEW_HELPER_REL}": empty_xml})
        self.assertTrue(
            any(pr.JIT_ENTITLEMENT_KEY in p for p in pr.entitlement_problems(app, runner=make_runner(no_jit)))
        )

        # allow-unsigned-executable-memory, hypervisor, and media entitlements remain forbidden.
        for forbidden in (
            pr.DISALLOWED_JIT_ENTITLEMENT_KEY,
            pr.HYPERVISOR_ENTITLEMENT_KEY,
            *pr.MEDIA_ENTITLEMENT_KEYS,
        ):
            bad_xml = plistlib.dumps({
                pr.JIT_ENTITLEMENT_KEY: True,
                forbidden: True,
            }, fmt=plistlib.FMT_XML).decode()
            bad_map = dict(ok_map, **{f"Contents/{pr.WEBVIEW_HELPER_REL}": bad_xml})
            self.assertTrue(
                any(forbidden in p for p in pr.entitlement_problems(app, runner=make_runner(bad_map))),
                f"expected entitlement_problems to reject {forbidden}",
            )

    def test_discover_stage_sign_and_verify_hybrid_worker_with_sandbox_profile(self):
        emu_dir = self.tmp / "engine"
        emulator = self._write_exec(emu_dir / "SheepShaver")
        hybrid_worker = self._write_exec(emu_dir / pr.HYBRID_WORKER_NAME)
        hybrid_sb = emu_dir / pr.HYBRID_WORKER_SB_NAME

        # Missing hybrid_worker.sb alongside sheepstation-hybrid-worker is refused.
        with self.assertRaises(pr.PackagingError):
            pr.discover_host_service_helpers(emulator)

        hybrid_sb.write_text("(version 1)\n(deny default)\n")
        web_helper = self._write_exec(emu_dir / pr.WEBVIEW_HELPER_NAME)

        exes, files = pr.discover_host_service_helpers(emulator)
        self.assertEqual(exes, {
            pr.WEBVIEW_HELPER_REL: web_helper,
            pr.HYBRID_WORKER_REL: hybrid_worker,
        })
        self.assertEqual(files, {
            pr.HYBRID_WORKER_SB_REL: hybrid_sb,
        })

        self.assertEqual(
            pr.HYBRID_WORKER_SB_REL,
            f"{pr.HELPER_RESOURCES_REL}/{pr.HYBRID_WORKER_SB_NAME}",
        )

        stage_dir = self.tmp / "stage"
        with patch.object(pr, "run", return_value=""):
            with self.assertRaisesRegex(pr.PackagingError, "Contents/MacOS"):
                pr.stage(
                    pr.Plan(executable=emulator),
                    stage_dir,
                    helper_extra_executables={
                        pr.HYBRID_WORKER_REL: pr.Plan(executable=hybrid_worker),
                    },
                    helper_extra_files={
                        f"{pr.HELPER_CONTENTS_REL}/MacOS/{pr.HYBRID_WORKER_SB_NAME}": hybrid_sb,
                    },
                )
            staged = pr.stage(
                pr.Plan(executable=emulator),
                stage_dir,
                helper_extra_executables={
                    pr.WEBVIEW_HELPER_REL: pr.Plan(executable=web_helper),
                    pr.HYBRID_WORKER_REL: pr.Plan(executable=hybrid_worker),
                },
                helper_extra_files={pr.HYBRID_WORKER_SB_REL: hybrid_sb},
            )
        self.assertIn(pr.WEBVIEW_HELPER_REL, staged)
        self.assertIn(pr.HYBRID_WORKER_REL, staged)
        self.assertIn(pr.HYBRID_WORKER_SB_REL, staged)
        self.assertEqual(staged[pr.HYBRID_WORKER_SB_REL].stat().st_mode & 0o777, 0o644)

        app = self.tmp / "SheepStation.app"
        contents = app / "Contents"
        (contents / "MacOS").mkdir(parents=True)
        (contents / pr.HELPER_RESOURCES_REL).mkdir(parents=True)
        self._write_exec(contents / "MacOS" / "SheepStation")
        self._write_exec(contents / pr.HELPER_BINARY_REL)
        self._write_exec(contents / pr.WEBVIEW_HELPER_REL)
        self._write_exec(contents / pr.HYBRID_WORKER_REL)
        (contents / pr.HELPER_RESOURCES_REL / "icon.icns").write_bytes(b"icns")
        (contents / pr.HELPER_PLIST_REL).write_bytes(pr.helper_info_plist(version="1.0.0"))

        self.assertTrue(any("hybrid_worker.sb" in p for p in pr.helper_bundle_problems(app)))
        (contents / pr.HYBRID_WORKER_SB_REL).write_text("(version 1)\n(deny default)\n")
        self.assertEqual(pr.helper_bundle_problems(app), [])

        # Even if hybrid_worker.sb exists in Resources/, planting a non-Mach-O file in MacOS/ must fail.
        bad_macos_sb = contents / pr.HELPER_CONTENTS_REL / "MacOS" / pr.HYBRID_WORKER_SB_NAME
        bad_macos_sb.write_text("(version 1)\n(deny default)\n")
        self.assertTrue(
            any("non-Mach-O" in p and pr.HYBRID_WORKER_SB_NAME in p for p in pr.helper_bundle_problems(app))
        )
        bad_macos_sb.unlink()
        self.assertEqual(pr.helper_bundle_problems(app), [])

        calls: list[list[str]] = []
        pr.sign_app_bottom_up(app, identity="-", runner=lambda argv: calls.append(argv) or "")
        for argv in calls:
            self.assertNotIn("--deep", argv)
        signed = [
            (Path(c[-1]).relative_to(app).as_posix() if Path(c[-1]) != app else ".", c)
            for c in calls
        ]
        self.assertEqual([t for t, _ in signed], [
            f"Contents/{pr.WEBVIEW_HELPER_REL}",
            f"Contents/{pr.HYBRID_WORKER_REL}",
            f"Contents/{pr.HELPER_BINARY_REL}",
            f"Contents/{pr.HELPER_BUNDLE_REL}",
            ".",
        ])
        self.assertIn(str(pr.HYBRID_WORKER_ENTITLEMENTS), signed[1][1])

        # Verify actual hybrid_worker.entitlements file carries allow-jit only.
        hw_ents = plistlib.loads(pr.HYBRID_WORKER_ENTITLEMENTS.read_bytes())
        self.assertEqual(hw_ents, {pr.JIT_ENTITLEMENT_KEY: True})

        helper_xml = plistlib.dumps(plistlib.loads(pr.HELPER_ENTITLEMENTS.read_bytes()), fmt=plistlib.FMT_XML).decode()
        outer_xml = plistlib.dumps(plistlib.loads(pr.OUTER_ENTITLEMENTS.read_bytes()), fmt=plistlib.FMT_XML).decode()
        ok_hw_xml = plistlib.dumps(hw_ents, fmt=plistlib.FMT_XML).decode()
        empty_xml = plistlib.dumps({}, fmt=plistlib.FMT_XML).decode()

        def make_runner(mapping):
            def runner(argv, **_kw):
                target = Path(argv[-1])
                key = "." if target == app else target.relative_to(app).as_posix()
                return subprocess.CompletedProcess(argv, 0, stdout=mapping.get(key, empty_xml), stderr="")
            return runner

        ok_map = {
            ".": outer_xml,
            "Contents/MacOS/SheepStation": outer_xml,
            f"Contents/{pr.HELPER_BINARY_REL}": helper_xml,
            f"Contents/{pr.HELPER_BUNDLE_REL}": helper_xml,
            f"Contents/{pr.WEBVIEW_HELPER_REL}": ok_hw_xml,
            f"Contents/{pr.HYBRID_WORKER_REL}": ok_hw_xml,
        }
        self.assertEqual(pr.entitlement_problems(app, runner=make_runner(ok_map)), [])

        for forbidden in (
            pr.DISALLOWED_JIT_ENTITLEMENT_KEY,
            pr.HYPERVISOR_ENTITLEMENT_KEY,
            *pr.MEDIA_ENTITLEMENT_KEYS,
        ):
            bad_xml = plistlib.dumps({pr.JIT_ENTITLEMENT_KEY: True, forbidden: True}, fmt=plistlib.FMT_XML).decode()
            bad_map = dict(ok_map, **{f"Contents/{pr.HYBRID_WORKER_REL}": bad_xml})
            self.assertTrue(
                any(forbidden in p for p in pr.entitlement_problems(app, runner=make_runner(bad_map))),
                f"expected entitlement_problems to reject {forbidden} on hybrid worker",
            )

    @unittest.skipUnless(
        sys.platform == "darwin" and shutil.which("clang") and shutil.which("codesign"),
        "real codesign check requires macOS clang + codesign",
    )
    def test_real_codesign_accepts_hybrid_worker_sb_in_resources_and_rejects_macos(self):
        c_exe = self.tmp / "main.c"
        c_exe.write_text("int main(void) { return 0; }\n")

        app = self.tmp / "SheepStation.app"
        contents = app / "Contents"
        (contents / "MacOS").mkdir(parents=True)
        (contents / pr.HELPER_CONTENTS_REL / "MacOS").mkdir(parents=True)
        (contents / pr.HELPER_RESOURCES_REL).mkdir(parents=True)

        (contents / "Info.plist").write_bytes(plistlib.dumps({
            "CFBundleExecutable": "SheepStation",
            "CFBundleIdentifier": "com.allaboutken.sheepstation.test",
            "CFBundlePackageType": "APPL",
            "CFBundleShortVersionString": "0.1.0",
            "CFBundleVersion": "0.1.0",
        }))
        (contents / pr.HELPER_RESOURCES_REL / "icon.icns").write_bytes(b"icns")
        (contents / pr.HELPER_PLIST_REL).write_bytes(pr.helper_info_plist(version="0.1.0"))
        (contents / pr.HYBRID_WORKER_SB_REL).write_text("(version 1)\n(deny default)\n")

        for exe_rel in (
            "MacOS/SheepStation",
            pr.HELPER_BINARY_REL,
            pr.WEBVIEW_HELPER_REL,
            pr.HYBRID_WORKER_REL,
        ):
            subprocess.run(
                ["clang", str(c_exe), "-o", str(contents / exe_rel)],
                check=True, capture_output=True, text=True, timeout=30,
            )

        self.assertEqual(pr.helper_bundle_problems(app), [])
        pr.sign_app_bottom_up(app, identity="-")
        subprocess.run(
            ["codesign", "--verify", "--deep", "--strict", str(app)],
            check=True, capture_output=True, text=True, timeout=30,
        )
        self.assertEqual(pr.entitlement_problems(app), [])

        # Reproduce the RC4 packaging failure: placing hybrid_worker.sb in Contents/MacOS/
        # fails both helper_bundle_problems() and real Apple codesign.
        bad_macos_sb = contents / pr.HELPER_CONTENTS_REL / "MacOS" / pr.HYBRID_WORKER_SB_NAME
        bad_macos_sb.write_text("(version 1)\n(deny default)\n")
        self.assertTrue(any("non-Mach-O" in p for p in pr.helper_bundle_problems(app)))
        with self.assertRaises(pr.PackagingError):
            pr.sign_app_bottom_up(app, identity="-")



class UpgradeDiscTests(unittest.TestCase):
    """OS 9.3 Beta 1 Upgrade Disc builder, C2 volume icon, staging, and --verify gates."""

    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="ss-upgrade-disc-test-"))
        self.addCleanup(shutil.rmtree, self.tmp, True)
        spec = importlib.util.spec_from_file_location(
            "build_upgrade_disc", HERE.parent / "tools" / "build-upgrade-disc.py"
        )
        assert spec and spec.loader
        self.bud = importlib.util.module_from_spec(spec)
        sys.modules["build_upgrade_disc"] = self.bud
        spec.loader.exec_module(self.bud)

    def _make_synthetic_batchimage(self) -> tuple[Path, bytes, bytes, dict]:
        import hashlib
        import startup_screen_pict

        df = b"PEF-SYNTHETIC-BATCHIMAGE-DATA" * 8
        rf = b"RSRC-SYNTHETIC-BATCHIMAGE" * 4
        mb = startup_screen_pict.build_macbinary_ii(
            "SheepBatchImage", df, rf, file_type=b"APPL", creator=b"SbI1", fd_flags=0
        )
        bin_path = self.tmp / "SheepBatchImage.bin"
        bin_path.write_bytes(mb)
        pins = {
            "SHEEPBATCHIMAGE_PEF_BYTES": len(df),
            "SHEEPBATCHIMAGE_PEF_SHA256": hashlib.sha256(df).hexdigest(),
            "SHEEPBATCHIMAGE_RESOURCE_BYTES": len(rf),
            "SHEEPBATCHIMAGE_RESOURCE_SHA256": hashlib.sha256(rf).hexdigest(),
        }
        return bin_path, df, rf, pins

    @unittest.skipUnless(HAVE_HFSUTILS, "hfsutils not installed")
    def test_default_disc_requires_successful_pinned_installer_build(self):
        import subprocess
        with patch.object(self.bud.subprocess, "run", side_effect=subprocess.CalledProcessError(1, "build")) as run:
            with self.assertRaises(subprocess.CalledProcessError):
                self.bud.build_upgrade_disc_bundle(self.tmp / "release")
        self.assertEqual(Path(run.call_args.args[0][0]).name, "build.sh")
        self.assertIn("os93-installer", run.call_args.args[0][0])

    def test_installer_rejects_other_apps_and_truncation(self):
        import startup_screen_pict

        app, *_ = self._make_synthetic_batchimage()
        with self.assertRaisesRegex(self.bud.UpgradeDiscBuildError, "APPL/SS93"):
            self.bud.guest_installer_forks(app)
        raw = startup_screen_pict.build_macbinary_ii(
            "InstallOS93", b"Joy!peffpwpc" + bytes(200), b"resource",
            file_type=b"APPL", creator=b"SS93", fd_flags=0,
        )
        app.write_bytes(raw[:384])
        with self.assertRaisesRegex(self.bud.UpgradeDiscBuildError, "incomplete"):
            self.bud.guest_installer_forks(app)

    def test_installer_rejects_pr424_and_unknown_completion_protocols(self):
        import startup_screen_pict

        app = self.tmp / "InstallOS93.bin"
        # A nonempty #424 resource fork and the right Finder codes alone are insufficient.
        for resource in ((b"DLOG", 128, 0, b"installer"), (b"SS93", 129, 0, b"SS93-v1"),
                         (b"SS93", 128, 0, b"SS93-v10")):
            with self.subTest(resource=resource):
                app.write_bytes(startup_screen_pict.build_macbinary_ii(
                    "InstallOS93", b"Joy!peffpwpc" + bytes(200),
                    self.bud.build_resource_fork_multi([resource]),
                    file_type=b"APPL", creator=b"SS93", fd_flags=0,
                ))
                with self.assertRaisesRegex(self.bud.UpgradeDiscBuildError, "SS93-v1"):
                    self.bud.guest_installer_forks(app)

    def _installer_resources(self):
        return self.bud.build_resource_fork_multi([(b"SS93", 128, 0, b"SS93-v1")])

    @unittest.skipUnless(HAVE_HFSUTILS, "hfsutils not installed")
    def test_installer_is_disc_only(self):
        import startup_screen_pict

        app = self.tmp / "InstallOS93.bin"
        forks = b"Joy!peffpwpc" + bytes(200), self._installer_resources()
        app.write_bytes(startup_screen_pict.build_macbinary_ii(
            "InstallOS93", *forks, file_type=b"APPL", creator=b"SS93", fd_flags=0,
        ))
        self.assertEqual(self.bud.guest_installer_forks(app), forks)
        batch, _, _, pins = self._make_synthetic_batchimage()
        out = self.tmp / "proof"
        with patch.multiple(self.bud, **pins):
            self.bud.build_upgrade_disc_bundle(out, sheepbatchimage_bin=batch, guest_installer=app)
        catalog = json.loads((out / "upgrade-disc.json").read_text())
        self.assertEqual([len(pkg["payloads"]) for pkg in catalog["packages"]], [5, 1])
        self.assertNotIn(self.bud.INSTALLER_NAME, json.dumps(catalog))

    def test_offline_resolution_order_and_macbinary_validation(self):
        import startup_screen_pict

        # Missing everywhere fails fast naming expected cache path and Apps commit.
        empty_home = self.tmp / "home"
        with self.assertRaises(self.bud.UpgradeDiscBuildError) as caught:
            self.bud.resolve_sheepbatchimage_bin(
                None,
                environ={},
                home=empty_home,
                shared_dump=self.tmp / "missing-dump.bin",
                apps_dir=self.tmp / "missing-apps",
            )
        self.assertIn(self.bud.SHEEPBATCHIMAGE_APPS_REV, str(caught.exception))
        self.assertIn("Library/Caches/SheepStation/upgrade-disc", str(caught.exception))

        # Bad CRC, wrong creator, or non-zero fd_flags are rejected fail-closed.
        df = b"A" * self.bud.SHEEPBATCHIMAGE_PEF_BYTES
        rf = b"B" * self.bud.SHEEPBATCHIMAGE_RESOURCE_BYTES
        bad_flags = startup_screen_pict.build_macbinary_ii(
            "SheepBatchImage", df, rf, file_type=b"APPL", creator=b"SbI1", fd_flags=0x0400
        )
        with self.assertRaisesRegex(self.bud.UpgradeDiscBuildError, "fd_flags"):
            self.bud.parse_and_verify_sheepbatchimage_macbinary(bad_flags)

        bad_crc = bytearray(
            startup_screen_pict.build_macbinary_ii(
                "SheepBatchImage", df, rf, file_type=b"APPL", creator=b"SbI1", fd_flags=0
            )
        )
        bad_crc[124] ^= 0xFF
        with self.assertRaisesRegex(self.bud.UpgradeDiscBuildError, "CRC-16"):
            self.bud.parse_and_verify_sheepbatchimage_macbinary(bytes(bad_crc))

        # Cache path is preferred ahead of shared dump when present and valid.
        bin_path, _, _, pins = self._make_synthetic_batchimage()
        cache_bin = self.bud.expected_cache_sheepbatchimage_path(empty_home)
        cache_bin.parent.mkdir(parents=True)
        shutil.copyfile(bin_path, cache_bin)
        with patch.multiple(self.bud, **pins):
            resolved, _, _ = self.bud.resolve_sheepbatchimage_bin(
                None,
                environ={},
                home=empty_home,
                shared_dump=self.tmp / "missing-dump.bin",
                apps_dir=self.tmp / "missing-apps",
            )
        self.assertEqual(resolved, cache_bin)

    @unittest.skipUnless(HAVE_HFSUTILS, "hfsutils not installed")
    def test_build_stage_verify_and_fail_closed_mutations(self):
        import hashlib
        import io
        from PIL import Image
        from core import apm
        from sheeplib import hfs

        bin_path, _df, _rf, pins = self._make_synthetic_batchimage()
        pr_pins = {
            "UPGRADE_BATCHIMAGE_PEF_BYTES": pins["SHEEPBATCHIMAGE_PEF_BYTES"],
            "UPGRADE_BATCHIMAGE_PEF_SHA256": pins["SHEEPBATCHIMAGE_PEF_SHA256"],
            "UPGRADE_BATCHIMAGE_RESOURCE_BYTES": pins["SHEEPBATCHIMAGE_RESOURCE_BYTES"],
            "UPGRADE_BATCHIMAGE_RESOURCE_SHA256": pins["SHEEPBATCHIMAGE_RESOURCE_SHA256"],
        }
        bundle = self.tmp / "upgrade-disc-bundle"
        with patch.multiple(self.bud, **pins), patch.multiple(pr, **pr_pins):
            import startup_screen_pict
            installer = self.tmp / "InstallOS93.bin"
            installer.write_bytes(startup_screen_pict.build_macbinary_ii(
                "InstallOS93", b"Joy!peffpwpc" + bytes(200), self._installer_resources(),
                file_type=b"APPL", creator=b"SS93", fd_flags=0))
            info = self.bud.build_upgrade_disc_bundle(bundle, sheepbatchimage_bin=bin_path,
                                                       guest_installer=installer)
            self.assertEqual(pr.upgrade_disc_bundle_problems(bundle), [])

            gt_version = json.loads(
                (pr.REPO_ROOT / "SheepShaver/tools/guest-tools/guest-tools.json").read_text()
            )["disc_version"]
            self.assertEqual(info["guest_tools_disc_version"], gt_version)

            catalog = json.loads((bundle / "upgrade-disc.json").read_text())
            self.assertEqual(catalog["disc_version"], "9.3.0-beta.1")
            self.assertEqual(catalog["target_os_version"], "9.3")
            self.assertEqual(catalog["media"]["volume_name"], "SheepStation 9.3")

            # Verify both seamless wallpaper payloads are present in org.sheepstation.os.
            os_pkg = next(pkg for pkg in catalog["packages"] if pkg["package_id"] == "org.sheepstation.os")
            wp_by_dst = {p["install_path"]: p for p in os_pkg["payloads"]}
            for wp_name in ("SheepStation 9.3", "SheepStation 9.3 Classic"):
                wp = wp_by_dst[f"/System Folder/Appearance/Desktop Pictures/{wp_name}"]
                self.assertEqual(wp["source_path"], f"/Desktop Pictures/{wp_name}")
                self.assertEqual(wp["finder_metadata"], {"file_type": "JPEG", "creator": "apcp", "fd_flags": 0})
                self.assertEqual(wp["resource_fork_bytes"], 0)
            self.assertEqual(catalog["guest_tools"]["disc_version"], gt_version)
            self.assertEqual(
                catalog["guest_tools"]["guest_apps_lock_commit"],
                pr.UPGRADE_GUEST_APPS_LOCK_COMMIT,
            )

            # Verify FolderRec.fd_flags and :Icon\r directly via sheeplib.hfs.
            disc_path = bundle / pr.UPGRADE_IMAGE_FILENAME
            disc_bytes = disc_path.read_bytes()
            _, parts = apm.parse(disc_bytes)
            hfs_part = [p for p in parts if p.type == "Apple_HFS"][0]
            vol = hfs.HfsVolume(io.BytesIO(disc_bytes), base=hfs_part.start * apm.BS)
            # A correctly re-pinned older bundle must still be rejected when the
            # companion has changed Finder identity or lacks the protocol.
            companion_offset = disc_bytes.index(b"APPLSS93")
            resources = self._installer_resources()
            type_offset = disc_bytes.index(resources) + resources.rindex(b"SS93")
            for offset, replacement, expected in (
                (companion_offset, b"APPLnope", "APPL/SS93"),
                (companion_offset, b"TEXTSS93", "APPL/SS93"),
                (companion_offset + 8, b"\x00\x00", "APPL/SS93"),
                (type_offset, b"DLOG", "SS93-v1"),
                (disc_bytes.index(b"SS93-v1"), b"SS93-v2", "SS93-v1"),
            ):
                broken = bytearray(disc_bytes)
                broken[offset:offset + len(replacement)] = replacement
                disc_path.write_bytes(broken)
                changed_catalog = json.loads((bundle / "upgrade-disc.json").read_text())
                changed_catalog["media"]["image_sha256"] = hashlib.sha256(broken).hexdigest()
                changed_bytes = (json.dumps(changed_catalog, indent=2) + "\n").encode()
                (bundle / "upgrade-disc.json").write_bytes(changed_bytes)
                changed_pin = json.loads((bundle / "upgrade-disc-pin.json").read_text())
                changed_pin["image_sha256"] = hashlib.sha256(broken).hexdigest()
                changed_pin["catalog_sha256"] = hashlib.sha256(changed_bytes).hexdigest()
                (bundle / "upgrade-disc-pin.json").write_text(json.dumps(changed_pin))
                self.assertTrue(any(expected in problem
                                    for problem in pr.upgrade_disc_bundle_problems(bundle)))
            disc_path.write_bytes(disc_bytes)
            original_catalog = (json.dumps(catalog, indent=2) + "\n").encode()
            (bundle / "upgrade-disc.json").write_bytes(original_catalog)
            changed_pin["image_sha256"] = hashlib.sha256(disc_bytes).hexdigest()
            changed_pin["catalog_sha256"] = hashlib.sha256(original_catalog).hexdigest()
            (bundle / "upgrade-disc-pin.json").write_text(json.dumps(changed_pin))
            self.assertEqual(vol.volname, "SheepStation 9.3")
            files, folders = vol.catalog_records()
            root_dir = next(f for f in folders if f.parent == 1 and f.dirid == 2)
            self.assertTrue(root_dir.fd_flags & 0x0400)
            icon_rec = next(f for f in files if f.parent == 2 and f.name == "Icon\r")
            self.assertEqual(icon_rec.ftype, b"icon")
            self.assertEqual(icon_rec.creator, b"MACS")
            self.assertTrue(icon_rec.fd_flags & 0x4000)
            rsrc = hfs.parse_resource_fork(vol.read_fork(icon_rec, resource=True))
            for rtype in ("ICN#", "icl4", "icl8", "ics#", "ics4", "ics8", "icns"):
                self.assertIn((rtype, -16455), rsrc)
            with Image.open(io.BytesIO(rsrc[("icns", -16455)][1])) as icns_img:
                self.assertEqual(icns_img.size, (32, 32))

            # Stage and audit README + Licenses/upgrade-disc/NOTICE.txt.
            stage = self.tmp / "stage"
            (stage / "Licenses").mkdir(parents=True)
            (stage / "Licenses" / pr.LICENCE_INDEX).write_text(
                "NewSheep/\n  Provides: MacOS/SheepStation\n"
            )
            staged = pr.stage_upgrade_disc(bundle, stage)
            self.assertIn(f"{pr.UPGRADE_DISC_DIR}/{pr.UPGRADE_IMAGE_FILENAME}", staged)
            self.assertIn(f"{pr.UPGRADE_DISC_LICENCE_DIR}/NOTICE.txt", staged)

            app = self.tmp / "SheepStation.app"
            for rel, src in staged.items():
                dest = app / "Contents" / rel
                dest.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(src, dest)
            index_dest = app / "Contents" / pr.LICENCE_DIR / pr.LICENCE_INDEX
            shutil.copyfile(stage / "Licenses" / pr.LICENCE_INDEX, index_dest)

            self.assertEqual(pr.upgrade_disc_problems(app), [])
            self.assertEqual(pr._audit_readme_homebrew_spdx(app, index_dest, sources=[]), [])

            # Mutation 1: missing NOTICE.txt or missing README entry fails closed.
            notice_file = app / "Contents" / pr.UPGRADE_DISC_LICENCE_DIR / "NOTICE.txt"
            orig_notice = notice_file.read_text()
            notice_file.write_text(orig_notice.replace("libretrocrt", "removed"))
            self.assertTrue(any("libretrocrt" in p for p in pr.upgrade_disc_problems(app)))
            notice_file.unlink()
            self.assertTrue(any("NOTICE.txt" in p for p in pr.upgrade_disc_problems(app)))
            notice_file.write_text(orig_notice)

            orig_index = index_dest.read_text()
            index_dest.write_text("NewSheep/\n  Provides: MacOS/SheepStation\n")
            self.assertTrue(any("upgrade-disc/" in p for p in pr.upgrade_disc_problems(app)))

            # Spoofed or non-exact upgrade-disc/ Provides or SPDX lines must be rejected
            # by BOTH upgrade_disc_problems() and gplv2_licence_problems() / _audit_readme_homebrew_spdx().
            spoofed_cases = (
                "NewSheep/\n  Provides: MacOS/SheepStation\n\nupgrade-disc/\n  Provides: Contents/Resources/spoofed\n",
                "NewSheep/\n  Provides: MacOS/SheepStation\n\nupgrade-disc/\n  Provides: Contents/Resources/spoofed\n  SPDX: MIT\n",
                "NewSheep/\n  Provides: MacOS/SheepStation\n\nupgrade-disc/\n  Provides: Contents/Resources/upgrade-disc/evil\n",
                "NewSheep/\n  Provides: MacOS/SheepStation\n\nupgrade-disc/\n  Provides: Contents/Resources/upgrade-disc\n  SPDX: MIT\n",
            )
            for bad_readme in spoofed_cases:
                with self.subTest(bad_readme=bad_readme):
                    index_dest.write_text(bad_readme)
                    self.assertTrue(
                        any("upgrade-disc/" in p for p in pr.upgrade_disc_problems(app)),
                        pr.upgrade_disc_problems(app),
                    )
                    self.assertTrue(
                        any("upgrade-disc/" in p for p in pr._audit_readme_homebrew_spdx(app, index_dest, sources=[])),
                        pr._audit_readme_homebrew_spdx(app, index_dest, sources=[]),
                    )
                    self.assertTrue(
                        any("upgrade-disc/" in p for p in pr.gplv2_licence_problems(app, inspector=lambda _: pr.MachO([], None, [], "26.2"), sources=[])),
                        pr.gplv2_licence_problems(app, inspector=lambda _: pr.MachO([], None, [], "26.2"), sources=[]),
                    )

            index_dest.write_text(orig_index)

            # Mutation 2: tampered pin hash fails.
            pin_path = app / "Contents" / pr.UPGRADE_DISC_DIR / "upgrade-disc-pin.json"
            orig_pin = pin_path.read_bytes()
            pin_obj = json.loads(orig_pin)
            pin_obj["catalog_sha256"] = "0" * 64
            pin_path.write_text(json.dumps(pin_obj))
            self.assertTrue(any("catalog_sha256 mismatch" in p for p in pr.upgrade_disc_problems(app)))
            pin_path.write_bytes(orig_pin)

            # Mutation 3: mutually consistent pin+catalog tamper (e.g. requires_profile=faithful)
            # is still caught by pinned Beta 1 invariants in package-release.py.
            cat_path = app / "Contents" / pr.UPGRADE_DISC_DIR / "upgrade-disc.json"
            orig_cat = cat_path.read_bytes()
            tampered_cat = json.loads(orig_cat)
            tampered_cat["requires_profile"] = "faithful"
            tampered_cat_bytes = json.dumps(tampered_cat, indent=2).encode("utf-8")
            cat_path.write_bytes(tampered_cat_bytes)
            pin_obj = json.loads(orig_pin)
            pin_obj["catalog_sha256"] = hashlib.sha256(tampered_cat_bytes).hexdigest()
            pin_path.write_text(json.dumps(pin_obj))
            self.assertTrue(any("requires_profile" in p for p in pr.upgrade_disc_problems(app)))
            cat_path.write_bytes(orig_cat)
            pin_path.write_bytes(orig_pin)

            # Mutation 3b: smuggling another /System Folder/... install_path or dropping a wallpaper
            # with a matching pin SHA-256 must fail closed.
            smuggled_cat = json.loads(orig_cat)
            evil_payload = dict(smuggled_cat["packages"][0]["payloads"][2])
            evil_payload["install_path"] = "/System Folder/Appearance/Desktop Pictures/Evil"
            smuggled_cat["packages"][0]["payloads"].append(evil_payload)
            smuggled_bytes = json.dumps(smuggled_cat, indent=2).encode("utf-8")
            cat_path.write_bytes(smuggled_bytes)
            pin_obj = json.loads(orig_pin)
            pin_obj["catalog_sha256"] = hashlib.sha256(smuggled_bytes).hexdigest()
            pin_path.write_text(json.dumps(pin_obj))
            self.assertTrue(any("forbidden System Folder path" in p for p in pr.upgrade_disc_problems(app)))

            dropped_cat = json.loads(orig_cat)
            dropped_cat["packages"][0]["payloads"] = [
                p for p in dropped_cat["packages"][0]["payloads"]
                if not p["install_path"].endswith("/SheepStation 9.3 Classic")
            ]
            dropped_bytes = json.dumps(dropped_cat, indent=2).encode("utf-8")
            cat_path.write_bytes(dropped_bytes)
            pin_obj["catalog_sha256"] = hashlib.sha256(dropped_bytes).hexdigest()
            pin_path.write_text(json.dumps(pin_obj))
            self.assertTrue(any("SheepStation 9.3 Classic" in p for p in pr.upgrade_disc_problems(app)))
            cat_path.write_bytes(orig_cat)
            pin_path.write_bytes(orig_pin)

            # Mutation 4: stripping kHasCustomIcon (0x0400) with updated hashes still fails.
            app_disc = app / "Contents" / pr.UPGRADE_DISC_DIR / pr.UPGRADE_IMAGE_FILENAME
            raw_disc = bytearray(disc_bytes)
            # Clear kHasCustomIcon byte on root directory record inside HFS catalog leaf.
            hfs_base = hfs_part.start * apm.BS
            block = int.from_bytes(raw_disc[hfs_base + 1044 : hfs_base + 1048], "big")
            tree = (
                hfs_base
                + int.from_bytes(raw_disc[hfs_base + 1052 : hfs_base + 1054], "big") * 512
                + int.from_bytes(raw_disc[hfs_base + 1174 : hfs_base + 1176], "big") * block
            )
            leaf = int.from_bytes(raw_disc[tree + 24 : tree + 28], "big")
            start = tree + leaf * 512
            key = start + int.from_bytes(raw_disc[start + 510 : start + 512], "big")
            record = key + ((raw_disc[key] + 2) & ~1)
            raw_disc[record + 30] &= ~0x04
            app_disc.write_bytes(bytes(raw_disc))
            new_img_sha = hashlib.sha256(bytes(raw_disc)).hexdigest()
            cat_obj = json.loads(orig_cat)
            cat_obj["media"]["image_sha256"] = new_img_sha
            cat_bytes2 = json.dumps(cat_obj, indent=2).encode("utf-8")
            cat_path.write_bytes(cat_bytes2)
            pin_obj = json.loads(orig_pin)
            pin_obj["image_sha256"] = new_img_sha
            pin_obj["catalog_sha256"] = hashlib.sha256(cat_bytes2).hexdigest()
            pin_path.write_text(json.dumps(pin_obj))
            self.assertTrue(any("kHasCustomIcon" in p for p in pr.upgrade_disc_problems(app)))

    def test_seamless_desktop_wallpaper_assets_and_deterministic_jpeg(self):
        from PIL import Image

        cases = (
            (self.bud.DEFAULT_PURPLE_TILE_PATH, (256, 256)),
            (self.bud.DEFAULT_CLASSIC_TILE_PATH, (512, 512)),
        )
        for path, expected_size in cases:
            with self.subTest(asset=path.name):
                self.assertTrue(path.is_file(), f"missing {path}")
                with Image.open(path) as im:
                    self.assertEqual(im.size, expected_size)
                    rgb = im.convert("RGB")
                    w, h = rgb.size
                    raw = rgb.tobytes()
                    # Check row 0 vs row h-1 and col 0 vs col w-1 exact seamlessness.
                    row0 = raw[: w * 3]
                    row_last = raw[(h - 1) * w * 3 :]
                    self.assertEqual(row0, row_last)
                    for y in range(h):
                        c0 = raw[y * w * 3 : y * w * 3 + 3]
                        c_last = raw[(y * w + w - 1) * 3 : (y * w + w - 1) * 3 + 3]
                        self.assertEqual(c0, c_last, f"seam at row {y}")

                jpg1 = self.bud.encode_desktop_picture_jpeg(path)
                jpg2 = self.bud.encode_desktop_picture_jpeg(path)
                self.assertEqual(jpg1, jpg2)
                self.assertTrue(jpg1.startswith(b"\xff\xd8\xff\xe0"))
                self.assertTrue(jpg1.endswith(b"\xff\xd9"))

    def test_release_installer_options_under_macos_bash(self):
        import subprocess
        script = (HERE.parent / "tools" / "build-release.sh").read_text()
        start = script.index('  if [[ -n "${NS_OS93_GUEST_INSTALLER:-}" ]]')
        end = script.index('\n  fi', start) + len('\n  fi')
        block = script[start:end]
        for supplied in (False, True):
            env = dict(os.environ)
            env.pop("NS_OS93_GUEST_INSTALLER", None)
            if supplied:
                env["NS_OS93_GUEST_INSTALLER"] = "/tmp/built app.bin"
            result = subprocess.run(['/bin/bash', '-uc',
                'python3() { printf "<%s>\\n" "$@"; }; app_root=/tmp/app; '
                'upgrade_disc_bundle=/tmp/disc; ' + block],
                env=env, text=True, capture_output=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual("<--guest-installer>" in result.stdout, supplied)
            if supplied:
                self.assertIn("</tmp/built app.bin>", result.stdout)

    def test_build_release_wires_upgrade_disc(self):
        script = (HERE.parent / "tools" / "build-release.sh").read_text()
        self.assertIn("build-upgrade-disc.py", script)
        self.assertIn("NS_UPGRADE_DISC_DIR", script)
        self.assertIn("--upgrade-disc-bundle", script)

if __name__ == "__main__":
    unittest.main()
