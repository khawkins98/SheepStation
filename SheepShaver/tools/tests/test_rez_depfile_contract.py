#!/usr/bin/env python3
"""Contract tests for Retro68 Rez nested-include dependency tracking.

Clean-room contract inspired by issue #205 Section 5 (no donor code copied).

Checks:
  1. Static CMakeLists.txt contract on SheepShaver/tools/guest-tools-launcher:
     every .r file that #includes icons/*.r is inventoried, confirming which
     targets go through add_guest_tool()'s inlining workaround and pinning
     SheepStationAgent as the one target currently bypassing add_guest_tool().
  2. Portable POSIX `make` incremental-build tests with a simulated Rez tool:
       - Clean build runs Rez once.
       - Unchanged incremental rebuild skips Rez (0 runs).
       - Negative control (top-level .r dependency only, no depfile): editing
         an included icon or menu header SKIPS Rez (stale output!).
       - With nested-include depfile (or inlined output): editing an included
         icon-only header OR menu-only header triggers exactly one Rez rebuild,
         and a subsequent unchanged rebuild skips Rez.
  3. Optional read-only probe of the pinned Retro68 Docker image (ONLY if
     already cached locally — never pulls from network). Confirms whether
     Retro68's Rez supports --depfile; skips explicitly as UNMEASURED if Docker
     or the pinned image is absent (e.g. Linux CI runners).
"""
from __future__ import annotations

import os
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
LAUNCHER_DIR = ROOT / "SheepShaver/tools/guest-tools-launcher"
CMAKE_LISTS = LAUNCHER_DIR / "CMakeLists.txt"
HOST_TOOLS_MK = ROOT / "SheepShaver/mk/host-tools.mk"


def _pinned_retro68_image() -> str | None:
    text = HOST_TOOLS_MK.read_text(encoding="utf-8")
    m = re.search(r"^RETRO68_IMAGE\s*\?=\s*(\S+)", text, re.M)
    return m.group(1) if m else None


def _retro68_cached_locally(image: str) -> bool:
    if not shutil.which("docker"):
        return False
    try:
        proc = subprocess.run(
            ["docker", "image", "inspect", image],
            capture_output=True,
            text=True,
            timeout=10,
        )
        return proc.returncode == 0
    except (OSError, subprocess.TimeoutExpired):
        return False


class RezDepfileContractTest(unittest.TestCase):
    def test_guest_tools_launcher_icon_include_coverage_contract(self) -> None:
        cmake_text = CMAKE_LISTS.read_text(encoding="utf-8")
        # Confirm workaround anchor in add_guest_tool().
        self.assertIn('if(rez MATCHES "#include \\"(icons/[a-z_]+[.]r)\\"")', cmake_text)
        self.assertIn("CMAKE_CONFIGURE_DEPENDS", cmake_text)

        r_with_icon_include = sorted(
            p.name
            for p in LAUNCHER_DIR.glob("*.r")
            if re.search(r'#include\s+"icons/[a-z_]+\.r"', p.read_text(encoding="utf-8"))
        )
        self.assertGreaterEqual(len(r_with_icon_include), 10)

        guest_tool_r: set[str] = set()
        for body in re.findall(r"add_guest_tool\(([^)]*)\)", cmake_text, re.S):
            guest_tool_r.update(re.findall(r"\b([a-z_]+\.r)\b", body))
        bypassed = sorted(name for name in r_with_icon_include if name not in guest_tool_r)
        # Pin the exact current gap visibly: sheepstation_agent.r includes an icon
        # but SheepStationAgent calls add_application(...) directly instead of
        # add_guest_tool(...). Update this assertion if/when CMakeLists.txt is fixed.
        self.assertEqual(bypassed, ["sheepstation_agent.r"])

    def test_make_incremental_rez_icon_and_menu_edits(self) -> None:
        if not shutil.which("make"):
            self.skipTest("UNMEASURED: make is not installed on PATH")

        with tempfile.TemporaryDirectory(prefix="ss-rez-dep-") as tmp:
            root = Path(tmp)
            inc = root / "includes"
            inc.mkdir()
            top = root / "app.r"
            icon = inc / "app_icon.r"
            menu = inc / "app_menu.r"
            top.write_text('#include "includes/app_icon.r"\n#include "includes/app_menu.r"\n', encoding="utf-8")
            icon.write_text("ICON_V1\n", encoding="utf-8")
            menu.write_text("MENU_V1\n", encoding="utf-8")

            # Fake Rez emits output concatenating included files, logs invocations,
            # and optionally writes a GCC/Boost.Wave-style depfile.
            fake_rez = root / "fake_rez.py"
            fake_rez.write_text(
                "import pathlib, sys\n"
                "src, out, log = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2]), pathlib.Path(sys.argv[3])\n"
                "dep = pathlib.Path(sys.argv[4]) if len(sys.argv) > 4 else None\n"
                "root = src.parent\n"
                "deps = [src]\n"
                "chunks = []\n"
                "for line in src.read_text().splitlines():\n"
                "    if line.startswith('#include \"') and line.endswith('\"'):\n"
                "        inc = root / line[len('#include \"'):-1]\n"
                "        deps.append(inc)\n"
                "        chunks.append(inc.read_text())\n"
                "    else:\n"
                "        chunks.append(line + '\\n')\n"
                "out.write_text(''.join(chunks))\n"
                "if dep is not None:\n"
                "    dep.write_text(f'{out}: ' + ' '.join(str(p) for p in deps) + '\\n')\n"
                "with log.open('a') as fh:\n"
                "    fh.write('REZ\\n')\n",
                encoding="utf-8",
            )

            def run_make(makefile: Path) -> subprocess.CompletedProcess[str]:
                return subprocess.run(
                    ["make", "-f", str(makefile), "-C", str(root)],
                    capture_output=True,
                    text=True,
                    timeout=15,
                )

            # Keep all synthetic fixture timestamps in the past so coarse
            # filesystems (1 s granularity) stay deterministic with zero sleeps.
            # Editing an input sets previous outputs 10 s older than the edited
            # input, modeling "input edited after the prior build".
            base_t = time.time() - 60.0
            for p in (top, icon, menu):
                os.utime(p, (base_t, base_t))

            def edit_after_build(path: Path, new_text: str, out_paths: list[Path]) -> None:
                edit_t = time.time() - 5.0
                for out_p in out_paths:
                    if out_p.exists():
                        os.utime(out_p, (edit_t - 10.0, edit_t - 10.0))
                path.write_text(new_text, encoding="utf-8")
                os.utime(path, (edit_t, edit_t))

            py = shlex.quote(sys.executable)

            # --- Negative control: top-level .r dependency only (no depfile) ---
            no_dep_log = root / "nodep.log"
            no_dep_out = root / "nodep.rsrc"
            mk_nodep = root / "Makefile.nodep"
            mk_nodep.write_text(
                f"{no_dep_out}: {top}\n"
                f"\t@{py} {fake_rez} {top} {no_dep_out} {no_dep_log}\n",
                encoding="utf-8",
            )
            self.assertEqual(run_make(mk_nodep).returncode, 0)
            self.assertEqual(len(no_dep_log.read_text().splitlines()), 1)
            edit_after_build(icon, "ICON_V2\n", [no_dep_out])
            self.assertEqual(run_make(mk_nodep).returncode, 0)
            # Without nested-include deps, make skips Rez and leaves stale ICON_V1!
            self.assertEqual(len(no_dep_log.read_text().splitlines()), 1)
            self.assertIn("ICON_V1", no_dep_out.read_text())

            # --- Positive contract: depfile tracks nested icon and menu includes ---
            dep_log = root / "dep.log"
            dep_out = root / "dep.rsrc"
            dep_file = root / "dep.rsrc.d"
            mk_dep = root / "Makefile.dep"
            mk_dep.write_text(
                f"all: {dep_out}\n"
                f"{dep_out}: {top}\n"
                f"\t@{py} {fake_rez} {top} {dep_out} {dep_log} {dep_file}\n"
                f"-include {dep_file}\n",
                encoding="utf-8",
            )
            # Clean build runs Rez once.
            self.assertEqual(run_make(mk_dep).returncode, 0)
            self.assertEqual(len(dep_log.read_text().splitlines()), 1)
            self.assertIn("ICON_V2", dep_out.read_text())
            self.assertIn("MENU_V1", dep_out.read_text())

            # Unchanged incremental rebuild skips Rez.
            self.assertEqual(run_make(mk_dep).returncode, 0)
            self.assertEqual(len(dep_log.read_text().splitlines()), 1)

            # Icon-only edit triggers exactly one rebuild.
            edit_after_build(icon, "ICON_V3\n", [dep_out])
            self.assertEqual(run_make(mk_dep).returncode, 0)
            self.assertEqual(len(dep_log.read_text().splitlines()), 2)
            self.assertIn("ICON_V3", dep_out.read_text())
            self.assertIn("MENU_V1", dep_out.read_text())

            # Menu-only edit triggers exactly one rebuild.
            edit_after_build(menu, "MENU_V2\n", [dep_out])
            self.assertEqual(run_make(mk_dep).returncode, 0)
            self.assertEqual(len(dep_log.read_text().splitlines()), 3)
            self.assertIn("ICON_V3", dep_out.read_text())
            self.assertIn("MENU_V2", dep_out.read_text())

            # Subsequent unchanged build skips Rez again.
            self.assertEqual(run_make(mk_dep).returncode, 0)
            self.assertEqual(len(dep_log.read_text().splitlines()), 3)

    def test_pinned_retro68_rez_depfile_support_probe(self) -> None:
        image = _pinned_retro68_image()
        if not image or not _retro68_cached_locally(image):
            self.skipTest("UNMEASURED: pinned Retro68 Docker image not cached locally")
        proc = subprocess.run(
            [
                "docker", "run", "--rm", "--platform", "linux/amd64", image,
                "sh", "-lc", "/Retro68-build/toolchain/bin/Rez --help 2>&1",
            ],
            capture_output=True,
            text=True,
            timeout=30,
        )
        # Pinned image currently lacks --depfile, confirming the CMakeLists.txt
        # icon-inlining workaround is still required until a supported toolchain ships it.
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertNotIn("--depfile", proc.stdout + proc.stderr)


if __name__ == "__main__":
    unittest.main()
