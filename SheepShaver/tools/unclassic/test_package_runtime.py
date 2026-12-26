#!/usr/bin/env python3
"""Unit tests for SheepShaver/tools/unclassic/package-runtime.py."""

import importlib.util
import io
import json
import tarfile
import tempfile
import unittest
from unittest.mock import patch
from contextlib import redirect_stdout
from pathlib import Path

MODULE_PATH = Path(__file__).resolve().parent / "package-runtime.py"
SPEC = importlib.util.spec_from_file_location("package_runtime", MODULE_PATH)
assert SPEC and SPEC.loader
package_runtime = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(package_runtime)

STAGE_QEMU_PATH = Path(__file__).resolve().parent / "stage-qemu-bundle.py"
STAGE_SPEC = importlib.util.spec_from_file_location("stage_qemu_bundle", STAGE_QEMU_PATH)
assert STAGE_SPEC and STAGE_SPEC.loader
stage_qemu_bundle = importlib.util.module_from_spec(STAGE_SPEC)
STAGE_SPEC.loader.exec_module(stage_qemu_bundle)

MAKE_DSK_PATH = Path(__file__).resolve().parent / "make-apps-disk.py"
DSK_SPEC = importlib.util.spec_from_file_location("make_apps_disk", MAKE_DSK_PATH)
assert DSK_SPEC and DSK_SPEC.loader
make_apps_disk = importlib.util.module_from_spec(DSK_SPEC)
DSK_SPEC.loader.exec_module(make_apps_disk)

STAGE_KRUN_PATH = Path(__file__).resolve().parent / "stage-krun-bundle.py"
KRUN_SPEC = importlib.util.spec_from_file_location("stage_krun_bundle", STAGE_KRUN_PATH)
assert KRUN_SPEC and KRUN_SPEC.loader
stage_krun_bundle = importlib.util.module_from_spec(KRUN_SPEC)
KRUN_SPEC.loader.exec_module(stage_krun_bundle)


def _make_sample_kit(root: Path) -> Path:
    kit = root / "kit"
    (kit / "qemu/share/Licenses/qemu-1").mkdir(parents=True)
    (kit / "krun/Licenses/krun-1").mkdir(parents=True)
    (kit / "debian").mkdir(parents=True)
    (kit / "qemu" / "bin").mkdir(parents=True)
    (kit / "krun" / "lib").mkdir(parents=True)
    for rel, content, mode in [
        ("uc-supervisor", b"#!/bin/sh\necho sup\n", 0o755),
        ("uc-egress", b"#!/bin/sh\necho egress\n", 0o755),
        ("uc-krun", b"#!/bin/sh\necho krun\n", 0o755),
        ("UnClassic.dsk", b"HFSPLUSDSK", 0o644),
        ("qemu/share/Licenses/qemu-1/COPYING", b"notice", 0o644),
        ("krun/Licenses/krun-1/LICENSE", b"terms", 0o644),
        ("LICENSE", b"GPLv2\n", 0o644),
        ("debian/appliance.qcow2", b"QCOW2DATA", 0o644),
        ("debian/vmlinuz", b"VMLINUZ", 0o644),
        ("debian/initrd.img", b"INITRD", 0o644),
        ("debian/vmlinuz-16k", b"VMLINUZ16K", 0o644),
        ("debian/initrd-16k.img", b"INITRD16K", 0o644),
        ("debian/metadata.json", b'{"distro":"debian 13"}\n', 0o644),
        ("qemu/bin/qemu-system-aarch64", b"QEMU", 0o755),
        ("krun/lib/libkrun.dylib", b"KRUNLIB", 0o755),
    ]:
        p = kit / rel
        p.write_bytes(content)
        p.chmod(mode)
    return kit


class PackageRuntimeTests(unittest.TestCase):
    def test_deterministic_tar_and_manifest_output(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            kit = _make_sample_kit(root)
            out1 = root / "out1.tar.gz"
            out2 = root / "out2.tar.gz"
            res1 = package_runtime.build_runtime_archive(kit, out1)
            res2 = package_runtime.build_runtime_archive(kit, out2)

            self.assertEqual(res1["sha256"], res2["sha256"])
            self.assertEqual(res1["bytes"], res2["bytes"])
            self.assertEqual(out1.read_bytes(), out2.read_bytes())

            with tarfile.open(out1, "r:gz") as tf:
                names = {m.name for m in tf.getmembers() if m.isfile()}
                self.assertIn("qemu/share/Licenses/qemu-1/COPYING", names)
                self.assertIn("uc-supervisor", names)
                self.assertIn("UnClassic.dsk", names)
                self.assertIn("debian/metadata.json", names)
                self.assertIn("qemu/bin/qemu-system-aarch64", names)
                self.assertIn("krun/lib/libkrun.dylib", names)
                sup_info = tf.getmember("uc-supervisor")
                self.assertEqual(sup_info.mode & 0o777, 0o755)
                self.assertEqual(sup_info.mtime, 0)

            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = package_runtime.main(
                    [
                        "--kit",
                        str(kit),
                        "--out",
                        str(out1),
                        "--version",
                        "0.3.0",
                        "--url",
                        "https://example.invalid/unclassic-0.3.0.tar.gz",
                        "--print-manifest",
                    ]
                )
            self.assertEqual(rc, 0)
            stanza = json.loads(buf.getvalue())
            self.assertEqual(stanza["version"], "0.3.0")
            self.assertEqual(
                stanza["targets"]["aarch64-macos"]["sha256"],
                res1["sha256"],
            )

    def test_rejects_symlinks_and_missing_required_files(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            kit = _make_sample_kit(root)
            (kit / "qemu" / "bin" / "badlink").symlink_to("/bin/sh")
            with self.assertRaises(ValueError):
                package_runtime.build_runtime_archive(kit, root / "bad.tar.gz")

            (kit / "qemu" / "bin" / "badlink").unlink()
            (kit / "debian" / "metadata.json").unlink()
            with self.assertRaises(FileNotFoundError):
                package_runtime.build_runtime_archive(kit, root / "missing.tar.gz")

    def test_required_notices(self):
        with tempfile.TemporaryDirectory() as td:
            kit = _make_sample_kit(Path(td))
            (kit / "LICENSE").unlink()
            with self.assertRaisesRegex(ValueError, "LICENSE"):
                package_runtime.collect_entries(kit)
            (kit / "COPYING").write_text("terms")
            package_runtime.collect_entries(kit)
            (kit / "qemu/share/Licenses/qemu-1/COPYING").unlink()
            with self.assertRaisesRegex(ValueError, "Licenses"):
                package_runtime.collect_entries(kit)

    def test_overlay_notices_travel_with_selected_bundles(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            kit = _make_sample_kit(root)
            (kit / "Licenses").mkdir()
            (kit / "Licenses/NOTICE").write_text("unrelated")
            (kit / "NOTICE").write_text("kit notice")
            qemu = root / "external/qemu"
            krun = root / "external/krun"
            (qemu / "bin").mkdir(parents=True)
            (qemu / "bin/qemu-system-aarch64").write_bytes(b"external qemu")
            (krun / "lib").mkdir(parents=True)
            (krun / "lib/libkrun.dylib").write_bytes(b"external krun")
            for bundle, folder, key in [(qemu, "share/Licenses", "qemu_dir"),
                                         (krun, "Licenses", "krun_dir")]:
                with self.subTest(bundle=bundle.name):
                    notice = bundle / folder / "external/NOTICE"
                    for empty in (False, True):
                        if empty:
                            notice.parent.mkdir(parents=True)
                            notice.touch()
                        with self.assertRaisesRegex(ValueError, "Licenses"):
                            package_runtime.collect_entries(kit, **{key: bundle})
                    notice.write_text(bundle.name)
            out = root / "overlay.tar.gz"
            package_runtime.build_runtime_archive(kit, out, qemu_dir=qemu, krun_dir=krun)
            with tarfile.open(out) as tf:
                self.assertEqual(tf.extractfile("NOTICE").read(), b"kit notice")
                self.assertEqual(tf.extractfile("qemu/share/Licenses/external/NOTICE").read(), b"qemu")
                self.assertEqual(tf.extractfile("krun/Licenses/external/NOTICE").read(), b"krun")
                self.assertFalse(any(n.startswith("Licenses") or "qemu-1/" in n or "krun-1/" in n
                                     for n in tf.getnames()))

    def test_cellar_notices_follow_real_paths_and_require_each_keg(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            keg = root / "Cellar/mesa/1.2"
            keg.mkdir(parents=True)
            link = root / "opt"
            link.symlink_to(keg)
            dest = root / "Licenses"
            with self.assertRaisesRegex(ValueError, "missing notices"):
                stage_qemu_bundle.harvest_notices(dest, [link / "lib/test.dylib"])
            (keg / "license.rst").write_text("terms")
            (keg / "NOTICE").write_text("credits")
            stage_krun_bundle._QEMU.harvest_notices(dest, [link / "lib/test.dylib"])
            self.assertEqual((dest / "mesa-1.2/license.rst").read_text(), "terms")
            self.assertEqual((dest / "mesa-1.2/NOTICE").read_text(), "credits")

    @patch("subprocess.run")
    def test_notice_retry_rebuilds_both_bundles(self, run):
        run.return_value.stdout = "mock version"
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            keg = root / "Cellar/example/2"
            (keg / "bin").mkdir(parents=True)
            (keg / "share/qemu").mkdir(parents=True)
            (keg / "share/qemu/efi-virtio.rom").write_bytes(b"fixture")
            binary = keg / "bin/example"
            binary.write_bytes(b"fixture")
            icd = root / "icd.json"
            icd.write_text(json.dumps({"ICD": {"library_path": str(binary)}}))
            kit = root / "kit"
            for name, stager, folder, stage in [
                ("qemu", stage_qemu_bundle, "share/Licenses",
                 lambda src: stage_qemu_bundle.stage_qemu_bundle(
                     kit / "qemu", binary, binary, notice_source=src)),
                ("krun", stage_krun_bundle._QEMU, "Licenses",
                 lambda src: stage_krun_bundle.stage_krun_bundle(
                     out_kit=kit, uc_krun=binary, entitlements=binary,
                     icd_jsons=[icd], notice_source=src)),
            ]:
                with self.subTest(name=name), patch.object(
                    stager, "read_macho_metadata", return_value=(None, [], [])
                ):
                    source = root / (name + "-notices")
                    wrong = source / "example-1"
                    wrong.mkdir(parents=True)
                    (wrong / "LICENSE").write_text("wrong version")
                    with self.assertRaisesRegex(ValueError, "--notice-source.*example-2"):
                        stage(source)
                    stale = kit / name / "old"
                    stale.mkdir()
                    with self.assertRaisesRegex(ValueError, "separate"):
                        stage(stale)
                    self.assertTrue(stale.exists())
                    version = source / "example-2"
                    version.mkdir()
                    (version / "LICENSE").write_text("correct terms")
                    stage(source)
                    self.assertFalse(stale.exists())
                    self.assertEqual((kit / name / folder / "example-2/LICENSE").read_text(),
                                     "correct terms")
                    self.assertTrue((version / "LICENSE").is_file())

    @patch("subprocess.run", side_effect=AssertionError("unexpected staging subprocess"))
    def test_mixed_case_notice_overlap_preserves_input(self, _run):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            manual = root / "Manual"
            alias = root / "manual"
            manual.mkdir()
            if not alias.exists() or not alias.samefile(manual):
                self.skipTest("requires a case-insensitive filesystem")
            binary = root / "fixture"
            binary.write_bytes(b"fixture")
            for source, output in (
                (manual, alias / "example-2"),
                (manual, alias / "missing" / "example-2"),
                (manual / "example-2", alias),
            ):
                with self.subTest(source=source, output=output):
                    notice = manual / "example-2/LICENSE"
                    notice.parent.mkdir(parents=True, exist_ok=True)
                    notice.write_text("original terms")
                    with self.assertRaisesRegex(ValueError, "separate"):
                        stage_qemu_bundle.stage_qemu_bundle(
                            output, binary, binary, notice_source=source)
                    self.assertEqual(notice.read_text(), "original terms")
                    self.assertFalse((manual / "missing").exists())

    def test_external_notice_symlinks_refused(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            source = root / "manual"
            source.mkdir()
            keg = root / "Cellar/example/2"
            keg.mkdir(parents=True)
            version = source / "example-2"
            version.symlink_to(keg)
            with self.assertRaisesRegex(ValueError, "unsafe notice directory"):
                stage_qemu_bundle.harvest_notices(root / "out", [keg / "bin"], source)
            version.unlink()
            version.mkdir()
            (version / "LICENSE").symlink_to(root / "outside")
            with self.assertRaisesRegex(ValueError, "unsafe notice file"):
                stage_qemu_bundle.harvest_notices(root / "out", [keg / "bin"], source)

    @patch("subprocess.run")
    def test_signing_uses_private_copies_and_verifies_each(self, run):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            kit = _make_sample_kit(root)
            package_runtime.build_runtime_archive(kit, root / "signed.tar.gz",
                                                  codesign_identity="mock")
            commands = [c.args[0] for c in run.call_args_list]
            self.assertEqual(len(commands), 10)
            for sign, verify in zip(commands[::2], commands[1::2]):
                self.assertEqual(sign[:7], ["codesign", "-f", "-s", "mock",
                                            "--options", "runtime", "--timestamp"])
                path = Path(sign[-1])
                self.assertNotIn(kit, path.parents)
                self.assertEqual("--entitlements" in sign,
                                 path.name in ("uc-krun", "qemu-system-aarch64"))
                if "--entitlements" in sign:
                    self.assertTrue(Path(sign[-2]).is_file())
                self.assertEqual(verify, ["codesign", "--verify", "--strict", str(path)])
            run.reset_mock()
            stage_qemu_bundle._codesign_item(kit / "uc-supervisor", identity="-")
            self.assertNotIn("--timestamp", run.call_args_list[0].args[0])

    def test_stage_qemu_parse_and_rewrite_plan(self) -> None:
        sample = """\
Load command 3
          cmd LC_ID_DYLIB
      cmdsize 72
         name /opt/homebrew/opt/glib/lib/libglib-2.0.0.dylib (offset 24)
Load command 12
          cmd LC_LOAD_DYLIB
      cmdsize 56
         name /usr/lib/libSystem.B.dylib (offset 24)
Load command 13
          cmd LC_LOAD_DYLIB
      cmdsize 64
         name /opt/homebrew/opt/pcre2/lib/libpcre2-8.0.dylib (offset 24)
Load command 14
          cmd LC_RPATH
      cmdsize 40
         path /opt/homebrew/lib (offset 12)
"""
        id_dylib, deps, rpaths = stage_qemu_bundle.parse_otool_macho(sample)
        self.assertEqual(id_dylib, "/opt/homebrew/opt/glib/lib/libglib-2.0.0.dylib")
        self.assertEqual(
            deps,
            [
                "/usr/lib/libSystem.B.dylib",
                "/opt/homebrew/opt/pcre2/lib/libpcre2-8.0.dylib",
            ],
        )
        self.assertEqual(rpaths, ["/opt/homebrew/lib"])

        new_id, changes, del_rpaths = stage_qemu_bundle.plan_dylib_rewrites(
            deps,
            is_dylib=True,
            self_name="libglib-2.0.0.dylib",
            rpaths=rpaths,
        )
        self.assertEqual(new_id, "@loader_path/libglib-2.0.0.dylib")
        self.assertEqual(
            changes,
            [
                (
                    "/opt/homebrew/opt/pcre2/lib/libpcre2-8.0.dylib",
                    "@loader_path/libpcre2-8.0.dylib",
                )
            ],
        )
        self.assertEqual(del_rpaths, ["/opt/homebrew/lib"])

        exe_id, exe_changes, _ = stage_qemu_bundle.plan_dylib_rewrites(
            deps,
            is_dylib=False,
            self_name="qemu-system-aarch64",
            rpaths=[],
        )
        self.assertIsNone(exe_id)
        self.assertEqual(
            exe_changes,
            [
                (
                    "/opt/homebrew/opt/pcre2/lib/libpcre2-8.0.dylib",
                    "@loader_path/../lib/libpcre2-8.0.dylib",
                )
            ],
        )

    def test_finder_art_and_volume_flags(self) -> None:
        art = make_apps_disk.unclassic_art
        for kind in ("disc", "store"):
            family = dict(art.family(kind))
            self.assertEqual([len(x) for x in family.values()], [256, 512, 1024, 64, 128, 256])
            for n, tag in ((32, b"ICN#"), (16, b"ics#")):
                mask = family[tag][n*n//8:]
                self.assertEqual(sum(b.bit_count() for b in mask), n*n - art.face(kind, n).count("."))
        self.assertNotEqual(dict(art.family("disc"))[b"icl8"], dict(art.family("store"))[b"icl8"])
        mb = art.binary("disc")
        self.assertEqual(mb[1:7], b"\x05Icon\r")
        self.assertEqual(mb[65:74], b"iconMACS\x40")
        self.assertEqual(make_apps_disk._macbinary_crc16(mb[:124]), int.from_bytes(mb[124:126], "big"))

    def test_volume_icon_only_changes_root_finder_flag(self) -> None:
        import struct
        raw = bytearray(4096)
        raw[1024:1026] = b"BD"
        struct.pack_into(">I", raw, 1044, 512)
        struct.pack_into(">H", raw, 1052, 4)
        struct.pack_into(">HH", raw, 1174, 0, 2)
        struct.pack_into(">I", raw, 2048 + 24, 1)
        struct.pack_into(">H", raw, 2048 + 32, 512)
        leaf = 2560
        raw[leaf + 8] = 255
        struct.pack_into(">H", raw, leaf + 510, 14)
        key = leaf + 14
        struct.pack_into(">BBI10p", raw, key, 15, 0, 1, b"UnClassic")
        rec = key + 16
        struct.pack_into(">H4xI", raw, rec, 256, 2)
        expected = raw.copy()
        expected[rec + 30] = 4
        make_apps_disk.mark_volume_icon(raw)
        self.assertEqual(raw, expected)
        raw[rec + 9] = 3
        with self.assertRaises(ValueError):
            make_apps_disk.mark_volume_icon(raw)

    def test_make_apps_disk_validates_inputs(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            with self.assertRaises(ValueError):
                make_apps_disk.build_apps_disk(root, root / "out.dsk", size_mb=1)
            with self.assertRaises(FileNotFoundError):
                make_apps_disk.build_apps_disk(root, root / "out.dsk", size_mb=8)

    def test_make_apps_disk_sets_macbinary_icon_and_bundle_flags(self) -> None:
        # Minimal valid MacBinary + Resource Map carrying BNDL and ICN# (-16455).
        # Map: header(28) + type_list(2 + 2*8 = 18) + ref_list(2*12 = 24)
        type_list = bytearray()
        type_list.extend((1).to_bytes(2, "big"))  # 2 types - 1
        type_list.extend(b"BNDL" + (0).to_bytes(2, "big") + (18).to_bytes(2, "big"))
        type_list.extend(b"ICN#" + (0).to_bytes(2, "big") + (30).to_bytes(2, "big"))
        refs = (128).to_bytes(2, "big", signed=True) + bytes(10)
        refs += (-16455).to_bytes(2, "big", signed=True) + bytes(10)
        rmap = bytearray(28)
        rmap[24:26] = (28).to_bytes(2, "big")
        rmap.extend(type_list)
        rmap.extend(refs)
        rsrc = bytearray(256 + len(rmap))
        rsrc[4:8] = (256).to_bytes(4, "big")
        rsrc[12:16] = len(rmap).to_bytes(4, "big")
        rsrc[256:] = rmap

        hdr = bytearray(128)
        hdr[1] = 3
        hdr[2:5] = b"App"
        hdr[65:73] = b"APPLUcSc"
        hdr[87:91] = len(rsrc).to_bytes(4, "big")
        patched = make_apps_disk.apply_macbinary_icon_flags(bytes(hdr) + bytes(rsrc))
        self.assertEqual(patched[73], 0x24)  # kHasBundle | kHasCustomIcon
        self.assertEqual((patched[122], patched[123]), (129, 129))
        want_crc = make_apps_disk._macbinary_crc16(patched[:124])
        self.assertEqual(int.from_bytes(patched[124:126], "big"), want_crc)

    def test_stage_krun_icd_rewrite_and_helper_plan(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            lib_src = root / "cellar" / "lib" / "libvulkan_kosmickrisp.dylib"
            lib_src.parent.mkdir(parents=True)
            lib_src.write_bytes(b"FAKEICD")
            icd_src = root / "cellar" / "share" / "kosmickrisp_mesa_icd.aarch64.json"
            icd_src.parent.mkdir(parents=True)
            icd_src.write_text(
                json.dumps({"ICD": {"library_path": str(lib_src), "api_version": "1.3.305"}}),
                encoding="utf-8",
            )
            icd_dst = root / "kit" / "krun" / "share" / "vulkan" / "icd.d" / icd_src.name
            resolved = stage_krun_bundle.rewrite_icd_json(icd_src, icd_dst, "libvulkan_kosmickrisp.dylib")
            self.assertEqual(resolved, lib_src.resolve())
            rewritten = json.loads(icd_dst.read_text(encoding="utf-8"))
            self.assertEqual(rewritten["ICD"]["library_path"], "../../../lib/libvulkan_kosmickrisp.dylib")

        exe_id, exe_changes, del_rp = stage_qemu_bundle.plan_dylib_rewrites(
            ["/tmp/uc-3d-krun-prefix/lib/libkrun.1.dylib", "/System/Library/Frameworks/AudioToolbox.framework/Versions/A/AudioToolbox"],
            is_dylib=False,
            self_name="uc-krun",
            rpaths=["/tmp/uc-3d-krun-prefix/lib"],
            bin_lib_prefix="@loader_path/krun/lib",
        )
        self.assertIsNone(exe_id)
        self.assertEqual(
            exe_changes,
            [("/tmp/uc-3d-krun-prefix/lib/libkrun.1.dylib", "@loader_path/krun/lib/libkrun.1.dylib")],
        )
        self.assertEqual(del_rp, ["/tmp/uc-3d-krun-prefix/lib"])


if __name__ == "__main__":
    unittest.main()
