#!/usr/bin/env python3
"""Contract for the path-independent build identity (#1957).

WHY. A clean rebuild of one commit must be recognisable as the same build. Since #1957 a
same-directory rebuild reproduces the whole-file sha256, but a rebuild in another checkout
directory cannot: ld64 writes absolute object/source paths into the debug map, which moves
__LINKEDIT and therefore LC_UUID and the code signature. `build_identity` must

  * IGNORE exactly those path/signature-derived regions (a synthetic pair that differs only
    there must match, while their whole-file sha256 differs -- the negative control that
    proves the case is being exercised), and
  * NOT ignore anything dyld loads: a byte of code, a dylib name, a chained-fixup byte.

The synthetic Mach-O lets this run on any host (Linux CI included). One test also measures
the real built emulator when it exists and skips, visibly, when it does not.
"""

import hashlib
import json
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

TOOLS = Path(__file__).resolve().parents[1]
REPO = TOOLS.parent.parent
sys.path.insert(0, str(TOOLS))
from sheeplib import build_identity as bi  # noqa: E402

CLI = TOOLS / "core/build-identity"
REAL_BINARY = TOOLS.parent / "src" / "Unix" / "SheepShaver"


def seg64(name, vmaddr, vmsize, fileoff, filesize, sections=()):
    sects = b""
    for sectname, addr, data_off, size, flags in sections:
        sects += struct.pack("<16s16sQQIIIIIIII", sectname, name, addr, size, data_off,
                             2, 0, 0, flags, 0, 0, 0)
    cmdsize = 72 + len(sects)
    return struct.pack("<II16sQQQQiiII", 0x19, cmdsize, name, vmaddr, vmsize, fileoff,
                       filesize, 7, 5, len(sections), 0) + sects


def make_macho(*, code=b"\x1f\x20\x03\xd5" * 4, uuid=b"\x11" * 16, oso_path=b"/a/obj/x.o",
               signature=b"\xaa" * 16, dylib=b"/usr/lib/libSystem.B.dylib",
               fixups=b"\x00\x01\x02\x03\x04\x05\x06\x07"):
    """A minimal thin arm64 MH_EXECUTE: __TEXT,__text + __LINKEDIT holding chained fixups,
    a string table (the stand-in for the N_OSO path) and a code signature."""
    text_off, link_off = 0x400, 0x800
    strtab = b"\0" + oso_path + b"\0"
    fix_off = link_off
    str_off = fix_off + len(fixups)
    sig_off = str_off + len(strtab)
    link_size = sig_off + len(signature) - link_off
    dyl = dylib + b"\0"
    dyl += b"\0" * (-(24 + len(dyl)) % 8)
    cmds = [
        seg64(b"__TEXT", 0x100000000, 0x4000, 0, text_off + len(code),
              [(b"__text", 0x100000000 + text_off, text_off, len(code), 0x80000400)]),
        seg64(b"__LINKEDIT", 0x100004000, 0x4000, link_off, link_size),
        struct.pack("<IIII", 0x80000034, 16, fix_off, len(fixups)),
        struct.pack("<IIIIII", 0x2, 24, 0, 0, str_off, len(strtab)),
        struct.pack("<II", 0x1B, 24) + uuid,
        struct.pack("<IIIIII", 0xC, 24 + len(dyl), 24, 0, 0x10000, 0x10000) + dyl,
        struct.pack("<IIII", 0x1D, 16, sig_off, len(signature)),
    ]
    body = b"".join(cmds)
    header = struct.pack("<IiiIIIII", 0xFEEDFACF, 0x0100000C, 0, 2, len(cmds), len(body), 0, 0)
    image = bytearray(sig_off + len(signature))
    image[0:32] = header
    image[32:32 + len(body)] = body
    image[text_off:text_off + len(code)] = code
    image[fix_off:fix_off + len(fixups)] = fixups
    image[str_off:str_off + len(strtab)] = strtab
    image[sig_off:sig_off + len(signature)] = signature
    return bytes(image)


class IdentityIgnoresOnlyPathAndSignatureRegions(unittest.TestCase):
    def test_other_checkout_path_matches_but_whole_file_hash_differs(self):
        a = make_macho()
        b = make_macho(uuid=b"\x22" * 16, signature=b"\xbb" * 16,
                       oso_path=b"/a/much/longer/other/checkout/obj/x.o")
        # Negative control: the pair really is different on disk, and the longer path
        # really moved the code-signature offset, as a different build directory does.
        self.assertNotEqual(hashlib.sha256(a).digest(), hashlib.sha256(b).digest())
        self.assertNotEqual(len(a), len(b))
        self.assertEqual(bi.compute_bytes(a), bi.compute_bytes(b))

    def test_loaded_content_changes_the_identity(self):
        base = bi.compute_bytes(make_macho()).sha256
        for name, kwargs in (
                ("one code byte", {"code": b"\x1f\x20\x03\xd5" * 3 + b"\x00\x20\x03\xd5"}),
                ("dylib install name", {"dylib": b"/usr/lib/libc++.1.dylib"}),
                ("chained fixup byte", {"fixups": b"\x00\x01\x02\x03\x04\x05\x06\x08"})):
            with self.subTest(name):
                self.assertNotEqual(bi.compute_bytes(make_macho(**kwargs)).sha256, base)

    def test_excluded_regions_are_named(self):
        ident = bi.compute_bytes(make_macho())
        self.assertEqual(ident.scheme, "macho-loaded-v1")
        for region in ("LC_UUID", "LC_CODE_SIGNATURE", "LC_SYMTAB", "__LINKEDIT segment command"):
            self.assertIn(region, ident.excluded)


class NonMachOIsUnmeasured(unittest.TestCase):
    def test_missing_foreign_and_truncated_inputs(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "elf").write_bytes(b"\x7fELF" + b"\0" * 60)
            (root / "short").write_bytes(make_macho()[:40])
            cases = {"missing": root / "nope", "elf": root / "elf", "short": root / "short"}
            for name, path in cases.items():
                with self.subTest(name):
                    r = bi.measure(path)
                    self.assertEqual(r["status"], "UNMEASURED")
                    self.assertNotIn("sha256", r)

    def test_cli_exit_status(self):
        with tempfile.TemporaryDirectory() as tmp:
            good = Path(tmp) / "good"
            good.write_bytes(make_macho())
            ok = subprocess.run([sys.executable, str(CLI), str(good)],
                                capture_output=True, text=True, timeout=120)
            self.assertEqual(ok.returncode, 0, ok.stderr)
            self.assertRegex(ok.stdout, r"^macho-loaded-v1:[0-9a-f]{64}  ")
            bad = subprocess.run([sys.executable, str(CLI), str(good), str(Path(tmp) / "x")],
                                 capture_output=True, text=True, timeout=120)
            self.assertEqual(bad.returncode, 2)
            self.assertIn("UNMEASURED", bad.stdout)


class ReceiptsCarryTheIdentityBesideTheSha(unittest.TestCase):
    def test_gate_receipt_binary_observation(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            receipt, binary = root / "r.json", root / "bin"
            binary.write_bytes(make_macho())
            helper = REPO / "tools" / "gate_receipt.py"
            subprocess.run([sys.executable, str(helper), "start", str(receipt), "--tier",
                            "docs", "--root", str(root)], check=True, capture_output=True, timeout=120)
            subprocess.run([sys.executable, str(helper), "binary", str(receipt), "--stage",
                            "after", str(binary)], check=True, capture_output=True, timeout=120)
            obs = json.loads(receipt.read_text())["binary_observations"][-1]
            # The existing field keeps its meaning: the whole-file sha256.
            self.assertEqual(obs["sha256"], hashlib.sha256(binary.read_bytes()).hexdigest())
            self.assertEqual(obs["build_identity"]["status"], "MEASURED")
            self.assertEqual(obs["build_identity"]["sha256"],
                             bi.compute_bytes(binary.read_bytes()).sha256)


class RealBinary(unittest.TestCase):
    @unittest.skipUnless(REAL_BINARY.is_file() and REAL_BINARY.read_bytes()[:4] == b"\xcf\xfa\xed\xfe",
                         "no built Mach-O emulator in this checkout (UNMEASURED, not passed)")
    def test_built_emulator_is_measurable(self):
        r = bi.measure(REAL_BINARY)
        self.assertEqual(r["status"], "MEASURED", r)


if __name__ == "__main__":
    unittest.main()
