#!/usr/bin/env python3
"""Contract and live verification tests for Retro68 Rez nested-include deps.

Clean-room contract inspired by issue #205 Section 5 (no donor code copied).

Findings on pinned Retro68 toolchains (verified 2026-12-27):
  - Pinned image `ghcr.io/autc04/retro68@sha256:e8b6cc8ac3c0cf26dcb299d5396cc7055c102b6bc46b67e2df960453af8ae92b`
    does NOT support `--depfile`: `Rez --help` omits it and `Rez --depfile ...`
    exits 1 with `ERROR: unrecognised option '--depfile'`.
  - Local image `sheepstation-retro68:tegetpoint-2576302` also omits `--depfile`
    from `Rez --help`.
  - `powerpc-apple-macos/cmake/add_application.cmake` declares only
    `DEPENDS ${abspath}` for each `.r` input, so stock incremental CMake builds
    silently skip `Rez` after nested icon-only or menu-only edits and leave
    stale resources in both `*.r.rsrc.bin` and the linked `.bin` app.
  - Both existing SheepStation workarounds (`APPEND DEPENDS` as in
    `unclassic/applications/mac/CMakeLists.txt`, and `CMAKE_CONFIGURE_DEPENDS`
    + `file(GENERATE)` inlining as in `guest-tools-launcher/CMakeLists.txt`)
    skip `Rez` on unchanged rebuilds, re-run `Rez` once per icon-only or
    menu-only nested edit, and produce resource forks byte-identical to a fresh
    clean rebuild (note: MacBinary II header bytes 0..127 carry filename,
    timestamps, and CRC-16, so byte-identity checks compare extracted forks
    after validating the MacBinary II CRC-16).
  - Therefore the explicit-dependency / inlining workarounds must remain until
    a supported pinned Retro68 toolchain ships `--depfile`.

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
  3. Optional cached-only probe of the pinned Retro68 Docker image (never pulls
     from network). Confirms `Rez --help` omits `--depfile` and `Rez --depfile`
     fails with exit code != 0; skips explicitly as UNMEASURED if Docker or the
     pinned image is absent (e.g. Linux CI runners).
  4. Optional cached-only live Retro68 CMake + `Rez` incremental-vs-clean test
     (never pulls from network, zero host mounts). Runs a clean-room fixture
     (`main.r` -> `inc/icon.r` + `inc/menu.r`) in three modes:
       - negative control (stock `add_application`, no nested deps): edits to
         `inc/icon.r` or `inc/menu.r` skip `Rez` and produce stale forks.
       - explicit `APPEND DEPENDS` (Unclassic pattern): unchanged skips `Rez`,
         icon-only and menu-only edits each re-run `Rez` once and match clean
         rebuild resource and data forks byte-for-byte.
       - `CMAKE_CONFIGURE_DEPENDS` + `file(GENERATE)` inlining (guest-tools
         pattern): unchanged skips `Rez`, icon-only and menu-only edits each
         re-run `Rez` once and match clean rebuild forks byte-for-byte.
     Skips explicitly as UNMEASURED if Docker or the pinned image is absent.
"""
from __future__ import annotations

import json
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
sys.path.insert(0, str(ROOT / "SheepShaver/tools/core"))
import guest_apps  # noqa: E402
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
        # Programs built in SheepStation-Apps have no target here, even while their source remains.
        moved = {f"{stem}.r" for _, stem in guest_apps.APPS.values()}
        bypassed = sorted(set(r_with_icon_include) - guest_tool_r - moved)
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
        script = (
            "set -u\n"
            "HELP=$(/Retro68-build/toolchain/bin/Rez --help 2>&1); HELP_RC=$?\n"
            "mkdir -p /tmp/ss-rez-flag\n"
            "printf '#include \"MacTypes.r\"\\n' >/tmp/ss-rez-flag/empty.r\n"
            "FLAG=$(/Retro68-build/toolchain/bin/Rez --depfile /tmp/ss-rez-flag/empty.d "
            "-I /Retro68-build/toolchain/powerpc-apple-macos/RIncludes "
            "/tmp/ss-rez-flag/empty.r -o /tmp/ss-rez-flag/empty.bin 2>&1); FLAG_RC=$?\n"
            "python3 -c 'import json, sys; print(json.dumps({"
            "\"help_rc\": int(sys.argv[1]), \"help\": sys.argv[2], "
            "\"flag_rc\": int(sys.argv[3]), \"flag\": sys.argv[4]}))' "
            "\"$HELP_RC\" \"$HELP\" \"$FLAG_RC\" \"$FLAG\"\n"
        )
        proc = subprocess.run(
            ["docker", "run", "--rm", "--platform", "linux/amd64", image, "sh", "-lc", script],
            capture_output=True,
            text=True,
            timeout=30,
        )
        self.assertEqual(proc.returncode, 0, proc.stderr)
        res = json.loads(proc.stdout.strip().splitlines()[-1])
        # Pinned image currently lacks --depfile, confirming the CMakeLists.txt
        # workarounds are still required until a supported toolchain ships it.
        self.assertEqual(res["help_rc"], 0, res["help"])
        self.assertNotIn("--depfile", res["help"])
        self.assertNotEqual(res["flag_rc"], 0, res["flag"])
        self.assertIn("--depfile", res["flag"])
        self.assertRegex(res["flag"].lower(), r"unrecogni[sz]ed option")

    def test_live_retro68_cmake_incremental_nested_includes(self) -> None:
        image = _pinned_retro68_image()
        if not image or not _retro68_cached_locally(image):
            self.skipTest("UNMEASURED: pinned Retro68 Docker image not cached locally")
        proc = subprocess.run(
            [
                "docker", "run", "--rm", "-i", "--platform", "linux/amd64",
                image, "python3", "-",
            ],
            input=_LIVE_RETRO68_CMAKE_SCRIPT,
            capture_output=True,
            text=True,
            timeout=300,
        )
        self.assertEqual(proc.returncode, 0, f"STDOUT:\n{proc.stdout}\nSTDERR:\n{proc.stderr}")
        report = json.loads(proc.stdout.strip().splitlines()[-1])

        # Clean reference forks must be distinct across v1, icon-only v2, and menu-only v3.
        clean = report["clean"]
        for label in ("v1", "v2_icon", "v3_menu"):
            self.assertGreater(clean[label]["rsrc_len"], 0, label)
            self.assertGreater(clean[label]["app_data_len"], 0, label)
            self.assertGreater(clean[label]["app_rsrc_len"], 0, label)
        self.assertNotEqual(clean["v1"]["rsrc_sha256"], clean["v2_icon"]["rsrc_sha256"])
        self.assertNotEqual(clean["v2_icon"]["rsrc_sha256"], clean["v3_menu"]["rsrc_sha256"])
        self.assertNotEqual(clean["v1"]["app_rsrc_sha256"], clean["v2_icon"]["app_rsrc_sha256"])
        self.assertNotEqual(clean["v2_icon"]["app_rsrc_sha256"], clean["v3_menu"]["app_rsrc_sha256"])
        self.assertTrue(clean["v1"]["has_menu_file"])
        self.assertTrue(clean["v3_menu"]["has_menu_edit"])
        self.assertFalse(clean["v1"]["has_menu_edit"])

        # Negative control: stock add_application (top-level .r dep only) silently skips Rez
        # on nested icon-only and menu-only edits, shipping stale resources.
        neg = report["modes"]["negative_no_nested_deps"]
        self.assertEqual(neg["baseline"]["main_rez_runs"], 1)
        self.assertEqual(neg["baseline"]["link_rez_runs"], 1)
        self.assertEqual(neg["baseline"]["rsrc_sha256"], clean["v1"]["rsrc_sha256"])
        self.assertEqual(neg["unchanged"]["main_rez_runs"], 0)
        self.assertEqual(neg["unchanged"]["link_rez_runs"], 0)
        self.assertEqual(neg["unchanged"]["rsrc_mtime_ns"], neg["baseline"]["rsrc_mtime_ns"])
        self.assertEqual(neg["icon_edit"]["main_rez_runs"], 0)
        self.assertEqual(neg["icon_edit"]["link_rez_runs"], 0)
        self.assertEqual(neg["icon_edit"]["rsrc_mtime_ns"], neg["baseline"]["rsrc_mtime_ns"])
        self.assertEqual(neg["icon_edit"]["rsrc_sha256"], clean["v1"]["rsrc_sha256"])
        self.assertNotEqual(neg["icon_edit"]["rsrc_sha256"], clean["v2_icon"]["rsrc_sha256"])
        self.assertEqual(neg["icon_edit"]["app_rsrc_sha256"], clean["v1"]["app_rsrc_sha256"])
        self.assertNotEqual(neg["icon_edit"]["app_rsrc_sha256"], clean["v2_icon"]["app_rsrc_sha256"])
        self.assertEqual(neg["menu_edit"]["main_rez_runs"], 0)
        self.assertEqual(neg["menu_edit"]["link_rez_runs"], 0)
        self.assertEqual(neg["menu_edit"]["rsrc_sha256"], clean["v1"]["rsrc_sha256"])
        self.assertNotEqual(neg["menu_edit"]["rsrc_sha256"], clean["v3_menu"]["rsrc_sha256"])
        self.assertEqual(neg["menu_edit"]["app_rsrc_sha256"], clean["v1"]["app_rsrc_sha256"])
        self.assertNotEqual(neg["menu_edit"]["app_rsrc_sha256"], clean["v3_menu"]["app_rsrc_sha256"])

        # Positive modes: both SheepStation workarounds must skip Rez when unchanged,
        # re-run Rez exactly once per nested edit, and match clean rebuild forks byte-for-byte.
        for mode_name in ("positive_explicit_depends", "positive_inline_flatten"):
            with self.subTest(mode=mode_name):
                mode = report["modes"][mode_name]
                self.assertEqual(mode["baseline"]["main_rez_runs"], 1)
                self.assertEqual(mode["baseline"]["link_rez_runs"], 1)
                self.assertEqual(mode["baseline"]["rsrc_sha256"], clean["v1"]["rsrc_sha256"])
                self.assertEqual(mode["baseline"]["app_rsrc_sha256"], clean["v1"]["app_rsrc_sha256"])
                self.assertEqual(mode["baseline"]["app_data_sha256"], clean["v1"]["app_data_sha256"])

                self.assertEqual(mode["unchanged"]["main_rez_runs"], 0)
                self.assertEqual(mode["unchanged"]["link_rez_runs"], 0)
                self.assertEqual(mode["unchanged"]["rsrc_mtime_ns"], mode["baseline"]["rsrc_mtime_ns"])

                self.assertEqual(mode["icon_edit"]["main_rez_runs"], 1)
                self.assertEqual(mode["icon_edit"]["link_rez_runs"], 1)
                self.assertEqual(mode["icon_edit"]["rsrc_sha256"], clean["v2_icon"]["rsrc_sha256"])
                self.assertEqual(mode["icon_edit"]["app_rsrc_sha256"], clean["v2_icon"]["app_rsrc_sha256"])
                self.assertEqual(mode["icon_edit"]["app_data_sha256"], clean["v2_icon"]["app_data_sha256"])
                self.assertNotEqual(mode["icon_edit"]["rsrc_sha256"], clean["v1"]["rsrc_sha256"])

                self.assertEqual(mode["menu_edit"]["main_rez_runs"], 1)
                self.assertEqual(mode["menu_edit"]["link_rez_runs"], 1)
                self.assertEqual(mode["menu_edit"]["rsrc_sha256"], clean["v3_menu"]["rsrc_sha256"])
                self.assertEqual(mode["menu_edit"]["app_rsrc_sha256"], clean["v3_menu"]["app_rsrc_sha256"])
                self.assertEqual(mode["menu_edit"]["app_data_sha256"], clean["v3_menu"]["app_data_sha256"])
                self.assertNotEqual(mode["menu_edit"]["rsrc_sha256"], clean["v2_icon"]["rsrc_sha256"])
                self.assertTrue(mode["menu_edit"]["has_menu_edit"])

                self.assertEqual(mode["final_unchanged"]["main_rez_runs"], 0)
                self.assertEqual(mode["final_unchanged"]["link_rez_runs"], 0)
                self.assertEqual(mode["final_unchanged"]["rsrc_mtime_ns"], mode["menu_edit"]["rsrc_mtime_ns"])
        print(
            f"\nLIVE-RETRO68-REZ image={image} "
            f"v1={clean['v1']['rsrc_sha256'][:12]} "
            f"v2={clean['v2_icon']['rsrc_sha256'][:12]} "
            f"v3={clean['v3_menu']['rsrc_sha256'][:12]} "
            f"neg_stale=CONFIRMED explicit_depends=MATCH inline_flatten=MATCH",
            file=sys.stderr,
        )


_LIVE_RETRO68_CMAKE_SCRIPT = r"""
import hashlib
import json
import os
import pathlib
import struct
import subprocess
import tempfile
import time


def crc16_xmodem(data: bytes) -> int:
    crc = 0
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if (crc & 0x8000) else (crc << 1) & 0xFFFF
    return crc


def extract_macbinary_forks(path: pathlib.Path) -> tuple[bytes, bytes]:
    raw = path.read_bytes()
    if len(raw) < 128:
        raise AssertionError(f"{path} too short for MacBinary II: {len(raw)}")
    expected_crc = struct.unpack(">H", raw[124:126])[0]
    actual_crc = crc16_xmodem(raw[:124])
    if expected_crc != actual_crc:
        raise AssertionError(f"{path} MacBinary II CRC mismatch: {expected_crc:#x} != {actual_crc:#x}")
    data_len = struct.unpack(">I", raw[83:87])[0]
    rsrc_len = struct.unpack(">I", raw[87:91])[0]
    data_off = 128
    data = raw[data_off : data_off + data_len]
    data_pad = (128 - (data_len % 128)) % 128
    rsrc_off = data_off + data_len + data_pad
    rsrc = raw[rsrc_off : rsrc_off + rsrc_len]
    if len(data) != data_len or len(rsrc) != rsrc_len:
        raise AssertionError(f"{path} truncated MacBinary II payload")
    return data, rsrc


def sha256_hex(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def icon_r(pattern_hex: str) -> str:
    row = f'        $"{pattern_hex} {pattern_hex} {pattern_hex} {pattern_hex} {pattern_hex} {pattern_hex} {pattern_hex} {pattern_hex}"\n'
    mask = '        $"FFFF FFFF FFFF FFFF FFFF FFFF FFFF FFFF"\n'
    return (
        "resource 'ICN#' (128) {\n"
        "    {\n"
        + row * 8
        + "        ,\n"
        + mask * 8
        + "    }\n"
        "};\n"
    )


def menu_r(title: str, item: str, key: str) -> str:
    return (
        "resource 'MENU' (128) {\n"
        f'    128, textMenuProc, allEnabled, enabled, "{title}",\n'
        "    {\n"
        f'        "{item}", noIcon, "{key}", noMark, plain,\n'
        '        "Quit", noIcon, "Q", noMark, plain\n'
        "    }\n"
        "};\n"
    )


ICON_V1 = icon_r("0000")
ICON_V2 = icon_r("AA55")
MENU_V1 = menu_r("File", "Open", "O")
MENU_V2 = menu_r("Edit", "Copy", "C")
MAIN_R = (
    '#include "Icons.r"\n'
    '#include "Menus.r"\n'
    '#include "inc/icon.r"\n'
    '#include "inc/menu.r"\n'
)
APP_C = "int main(void) { return 0; }\n"

CMAKE_TEMPLATES = {
    "negative_no_nested_deps": (
        "cmake_minimum_required(VERSION 3.16)\n"
        "project(RezProbe C)\n"
        "add_application(RezProbe app.c main.r TYPE APPL CREATOR RzPb)\n"
    ),
    "positive_explicit_depends": (
        "cmake_minimum_required(VERSION 3.16)\n"
        "project(RezProbe C)\n"
        "add_application(RezProbe app.c main.r TYPE APPL CREATOR RzPb)\n"
        'add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/main.r.rsrc.bin"\n'
        '    APPEND DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/inc/icon.r"\n'
        '                   "${CMAKE_CURRENT_SOURCE_DIR}/inc/menu.r")\n'
    ),
    "positive_inline_flatten": (
        "cmake_minimum_required(VERSION 3.16)\n"
        "project(RezProbe C)\n"
        'set(top "${CMAKE_CURRENT_SOURCE_DIR}/main.r")\n'
        'set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${top}")\n'
        'file(READ "${top}" rez)\n'
        'foreach(inc inc/icon.r inc/menu.r)\n'
        '    set(inc_path "${CMAKE_CURRENT_SOURCE_DIR}/${inc}")\n'
        '    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${inc_path}")\n'
        '    file(READ "${inc_path}" inc_text)\n'
        '    string(REPLACE "#include \\"${inc}\\"" "${inc_text}" rez "${rez}")\n'
        "endforeach()\n"
        'set(flat "${CMAKE_CURRENT_BINARY_DIR}/main.r")\n'
        'file(GENERATE OUTPUT "${flat}" CONTENT "${rez}")\n'
        'add_application(RezProbe app.c "${flat}" TYPE APPL CREATOR RzPb)\n'
    ),
}


def run_cmd(args: list[str], cwd: pathlib.Path | None = None) -> None:
    proc = subprocess.run(args, cwd=cwd, capture_output=True, text=True, timeout=60)
    if proc.returncode != 0:
        raise RuntimeError(f"cmd failed: {args}\nSTDOUT:\n{proc.stdout}\nSTDERR:\n{proc.stderr}")


def write_sources(src_dir: pathlib.Path, icon_text: str, menu_text: str) -> None:
    (src_dir / "inc").mkdir(parents=True, exist_ok=True)
    (src_dir / "app.c").write_text(APP_C, encoding="utf-8")
    (src_dir / "main.r").write_text(MAIN_R, encoding="utf-8")
    (src_dir / "inc" / "icon.r").write_text(icon_text, encoding="utf-8")
    (src_dir / "inc" / "menu.r").write_text(menu_text, encoding="utf-8")


def snapshot(build_dir: pathlib.Path, rez_log: pathlib.Path, start_lines: int) -> dict:
    lines = rez_log.read_text(encoding="utf-8").splitlines()[start_lines:]
    main_rez_runs = sum(1 for ln in lines if "main.r.rsrc.bin" in ln and "RetroPPCAPPL.r" not in ln)
    link_rez_runs = sum(1 for ln in lines if "RetroPPCAPPL.r" in ln)
    rsrc_path = build_dir / "main.r.rsrc.bin"
    app_path = build_dir / "RezProbe.bin"
    rsrc_data, rsrc_fork = extract_macbinary_forks(rsrc_path)
    app_data, app_fork = extract_macbinary_forks(app_path)
    if rsrc_data:
        raise AssertionError(f"expected empty data fork in {rsrc_path}, got {len(rsrc_data)} bytes")
    return {
        "main_rez_runs": main_rez_runs,
        "link_rez_runs": link_rez_runs,
        "rsrc_mtime_ns": rsrc_path.stat().st_mtime_ns,
        "rsrc_len": len(rsrc_fork),
        "rsrc_sha256": sha256_hex(rsrc_fork),
        "app_data_len": len(app_data),
        "app_data_sha256": sha256_hex(app_data),
        "app_rsrc_len": len(app_fork),
        "app_rsrc_sha256": sha256_hex(app_fork),
        "has_menu_file": b"File" in rsrc_fork and b"Open" in rsrc_fork,
        "has_menu_edit": b"Edit" in rsrc_fork and b"Copy" in rsrc_fork,
    }


def wait_next_tick(reference_mtime_ns: int) -> None:
    # Ensure edited inputs have a strictly newer mtime than prior outputs even on coarse filesystems.
    while time.time_ns() <= reference_mtime_ns + 50_000_000:
        time.sleep(0.01)


with tempfile.TemporaryDirectory(prefix="ss-rez-live-") as tmp:
    root = pathlib.Path(tmp)
    rez_log = root / "rez.log"
    rez_log.write_text("", encoding="utf-8")
    rez_wrap = root / "rez_wrap.sh"
    rez_wrap.write_text(
        "#!/bin/sh\n"
        f"printf '%s\\n' \"$*\" >> {rez_log}\n"
        "exec /Retro68-build/toolchain/bin/Rez \"$@\"\n",
        encoding="utf-8",
    )
    os.chmod(rez_wrap, 0o755)

    toolchain_wrap = root / "retroppc_wrap.cmake"
    toolchain_wrap.write_text(
        "include(/Retro68-build/toolchain/powerpc-apple-macos/cmake/retroppc.toolchain.cmake)\n"
        f'set(REZ "{rez_wrap}")\n',
        encoding="utf-8",
    )

    def configure_and_build(src_dir: pathlib.Path, build_dir: pathlib.Path) -> dict:
        start = len(rez_log.read_text(encoding="utf-8").splitlines())
        run_cmd([
            "cmake", "-S", str(src_dir), "-B", str(build_dir),
            f"-DCMAKE_TOOLCHAIN_FILE={toolchain_wrap}",
            "-DCMAKE_BUILD_TYPE=Release",
        ])
        run_cmd(["cmake", "--build", str(build_dir)])
        return snapshot(build_dir, rez_log, start)

    def rebuild(build_dir: pathlib.Path) -> dict:
        start = len(rez_log.read_text(encoding="utf-8").splitlines())
        run_cmd(["cmake", "--build", str(build_dir)])
        return snapshot(build_dir, rez_log, start)

    clean = {}
    for label, (ic, mn) in (
        ("v1", (ICON_V1, MENU_V1)),
        ("v2_icon", (ICON_V2, MENU_V1)),
        ("v3_menu", (ICON_V2, MENU_V2)),
    ):
        src_dir = root / f"clean-{label}-src"
        bld_dir = root / f"clean-{label}-bld"
        write_sources(src_dir, ic, mn)
        (src_dir / "CMakeLists.txt").write_text(CMAKE_TEMPLATES["negative_no_nested_deps"], encoding="utf-8")
        clean[label] = configure_and_build(src_dir, bld_dir)

    modes = {}
    for mode_name, cmake_text in CMAKE_TEMPLATES.items():
        src_dir = root / f"{mode_name}-src"
        bld_dir = root / f"{mode_name}-bld"
        write_sources(src_dir, ICON_V1, MENU_V1)
        (src_dir / "CMakeLists.txt").write_text(cmake_text, encoding="utf-8")
        base = configure_and_build(src_dir, bld_dir)
        unchanged = rebuild(bld_dir)

        wait_next_tick(base["rsrc_mtime_ns"])
        (src_dir / "inc" / "icon.r").write_text(ICON_V2, encoding="utf-8")
        icon_edit = rebuild(bld_dir)

        wait_next_tick(max(base["rsrc_mtime_ns"], icon_edit["rsrc_mtime_ns"]))
        (src_dir / "inc" / "menu.r").write_text(MENU_V2, encoding="utf-8")
        menu_edit = rebuild(bld_dir)

        final_unchanged = rebuild(bld_dir)
        modes[mode_name] = {
            "baseline": base,
            "unchanged": unchanged,
            "icon_edit": icon_edit,
            "menu_edit": menu_edit,
            "final_unchanged": final_unchanged,
        }

    print(json.dumps({"clean": clean, "modes": modes}))
"""


if __name__ == "__main__":
    unittest.main()
