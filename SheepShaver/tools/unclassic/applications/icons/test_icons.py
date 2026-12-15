"""Synthetic archives and unnamed Mac resource forks. No packaged artwork."""

import binascii
import gzip
import hashlib
import io
from pathlib import Path
import struct
import tarfile
import tempfile
import unittest

from PIL import Image

from . import APPS, decorate, encode_uprf_v2, macbinary, package_pngs
from .resources import extend, suite


def png(size, blank=False):
    image = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    if not blank:
        image.paste((255, 0, 0, 255), (0, 0, size // 2, size))
    stream = io.BytesIO()
    image.save(stream, format="PNG")
    return stream.getvalue()


def archive(files):
    stream = io.BytesIO()
    with tarfile.open(fileobj=stream, mode="w") as tar:
        for name, data in files:
            entry = tarfile.TarInfo(name)
            if data is None:
                entry.type = tarfile.SYMTYPE
                entry.linkname = "other"
                tar.addfile(entry)
            else:
                entry.size = len(data)
                tar.addfile(entry, io.BytesIO(data))
    return stream.getvalue()


def repo(path, package, files):
    apk = gzip.compress(archive([(".PKGINFO", b"fixture")])) + gzip.compress(
        archive(files)
    )
    blob = archive([(f"community/aarch64/{package}-1.0-r0.apk", apk)])
    path.write_bytes(blob)
    return hashlib.sha256(blob).hexdigest()


def template(creator):
    # Four one-byte resources in a minimal unmodified Retro68-style fork.
    head = bytearray(128)
    head[1:65] = struct.pack(">64p", b"Example")
    head[65:74] = b"APPL" + creator + b"\x01"
    struct.pack_into(">II", head, 83, 4, 386)
    struct.pack_into(">H", head, 124, binascii.crc_hqx(head[:124], 0))
    fork = struct.pack(">4I", 256, 276, 20, 110) + bytes(240)
    fork += b"".join(struct.pack(">IB", 1, i) for i in range(4))
    fork += bytes(24) + struct.pack(">HHH", 28, 110, 3)
    for i, kind in enumerate([b"SIZE", b"MENU", b"MBAR", b"cfrg"]):
        fork += struct.pack(">4sHH", kind, 0, 34 + 12 * i)
    for i in range(4):
        fork += struct.pack(">hHII", 128, 65535, i * 5, 0)
    return bytes(head) + b"CODE" + bytes(124) + fork.ljust(512, b"\x00")


def read_resources(data):
    ds, rs = struct.unpack_from(">II", data, 83)
    fork = data[128 + ((ds + 127) // 128) * 128 :][:rs]
    base, offset, _, _ = struct.unpack_from(">4I", fork)
    start = offset + struct.unpack_from(">H", fork, offset + 24)[0]
    items = {}
    for i in range(struct.unpack_from(">H", fork, start)[0] + 1):
        kind, last, ptr = struct.unpack_from(">4sHH", fork, start + 2 + i * 8)
        for j in range(last + 1):
            ref = start + ptr + 12 * j
            rid = struct.unpack_from(">h", fork, ref)[0]
            pos = base + int.from_bytes(fork[ref + 5 : ref + 8], "big")
            size = struct.unpack_from(">I", fork, pos)[0]
            items[kind, rid] = fork[pos + 4 : pos + 4 + size]
    return items


class FinderIcons(unittest.TestCase):
    def test_managed_pair(self):
        with tempfile.TemporaryDirectory() as work:
            work = Path(work)
            source = work / "UnclassicApp.bin"
            data = template(b"UcAp")
            source.write_bytes(data)
            pin = hashlib.sha256(data).hexdigest()
            for slot, creator in [("W", b"UcWb"), ("C", b"UcCa")]:
                name, package, paths = APPS[creator]
                path = work / "repo.tar"
                h = repo(path, package, [(p, png(n)) for n, p in paths.items()])
                out = decorate(work, source, path, h, slot=slot, app_digest=pin)
                raw = out.read_bytes()
                self.assertEqual(out.name, name + ".bin")
                self.assertEqual(raw[128:256], data[128:256])
                self.assertEqual(raw[69:73], creator)
                resources = read_resources(raw)
                self.assertEqual(
                    resources[b"UPrf", 128], b"1" + slot.encode() + creator
                )
                self.assertEqual(resources[b"BNDL", 128][:4], creator)
            self.assertEqual(source.read_bytes(), data)
            for args in (
                dict(slot="W"),
                dict(slot="N", app_digest=pin),
                dict(slot="C", app_digest="a" * 64),
                dict(slot="C", creator=b"UcWb", app_digest=pin),
            ):
                with self.assertRaises(ValueError):
                    decorate(work, source, "absent", "", **args)
            source.write_bytes(template(b"UcWb"))
            with self.assertRaises(ValueError):
                decorate(
                    work,
                    source,
                    "absent",
                    "",
                    slot="W",
                    app_digest=hashlib.sha256(source.read_bytes()).hexdigest(),
                )

    def test_roundtrip(self):
        for creator, (name, package, paths) in APPS.items():
            with self.subTest(name=name), tempfile.TemporaryDirectory() as work:
                work = Path(work)
                source = work / "Original.bin"
                source.write_bytes(template(creator))
                path = work / "repo.tar"
                h = repo(path, package, [(p, png(n)) for n, p in paths.items()])
                target = decorate(
                    work,
                    source,
                    path,
                    h,
                    creator=creator,
                    app_digest=hashlib.sha256(source.read_bytes()).hexdigest(),
                )
                self.assertEqual(target.name, name + ".bin")
                raw = target.read_bytes()
                self.assertEqual(raw[128:256], source.read_bytes()[128:256])
                self.assertEqual(raw[2 : 2 + raw[1]], name.encode())
                self.assertEqual(raw[65:74], b"APPL" + creator + b"\x24")
                self.assertEqual(
                    binascii.crc_hqx(raw[:124], 0), int.from_bytes(raw[124:126], "big")
                )
                self.assertEqual(len(raw) % 128, 0)
                all_items = read_resources(raw)
                for key, value in read_resources(source.read_bytes()).items():
                    self.assertEqual(all_items[key], value)
                self.assertEqual(all_items[creator, 0][1:], name.encode())
                self.assertEqual(all_items[b"FREF", 128], b"APPL\0\0\0")
                self.assertEqual(
                    all_items[b"BNDL", 128],
                    creator + b"\0\0\0\1FREF\0\0\0\0\0\x80ICN#\0\0\0\0\0\x80",
                )
                for kind, size in (
                    (b"ICN#", 256),
                    (b"ics#", 64),
                    (b"icl8", 1024),
                    (b"ics8", 256),
                ):
                    self.assertEqual(len(all_items[kind, 128]), size)
                    self.assertEqual(all_items[kind, 128], all_items[kind, -16455])
                with self.assertRaises(FileExistsError):
                    decorate(work, source, path, h)

    def test_reject_swapped_slot_before_package_access(self):
        with tempfile.TemporaryDirectory() as work:
            app = Path(work) / "Web.bin"
            app.write_bytes(template(b"UcWb"))
            with self.assertRaisesRegex(ValueError, "creator"):
                decorate(work, app, "absent", "", creator=b"UcCa")
            with self.assertRaisesRegex(ValueError, "template digest"):
                decorate(work, app, "absent", "", app_digest="0" * 64)

    def test_reject_malformed_map(self):
        fork = bytearray(template(b"UcWb")[256 : 256 + 276 + 30])
        struct.pack_into(">I", fork, 12, 30)
        struct.pack_into(">H", fork, 276 + 26, 30)
        with self.assertRaises(ValueError):
            extend(fork, {})

    def test_masks_and_palette(self):
        icons = suite({n: png(n) for n in (16, 32)})
        self.assertEqual(icons[b"ICN#"], b"\xff\xff\0\0" * 64)
        self.assertEqual(icons[b"ics#"], b"\xff\0" * 32)
        self.assertEqual(icons[b"icl8"], (bytes([35]) * 16 + bytes(16)) * 32)
        self.assertEqual(icons[b"ics8"], (bytes([35]) * 8 + bytes(8)) * 16)

    def test_reject_bad_template(self):
        for data in [b"", bytes(128), template(b"UcWb")[:-1]]:
            with self.assertRaises(ValueError):
                macbinary(data, "Firefox", {})
        for fork in [b"", bytes(512), template(b"UcMp")[256 : 642 - 1]]:
            with self.assertRaises(ValueError):
                extend(fork, {})

    def test_reject_wrong_size_and_empty(self):
        for payload in [png(16), png(32, blank=True)]:
            with self.assertRaises(ValueError):
                suite({32: payload})

    def test_archive_rejection(self):
        with tempfile.TemporaryDirectory() as work:
            path = Path(work) / "repo.tar"
            for files in [
                [],
                [("icon", None)],
                [("icon", b"a")] * 2,
                [("icon", bytes(65537))],
            ]:
                h = repo(path, "demo", files)
                with self.assertRaises(ValueError):
                    package_pngs(path, h, "demo", {16: "icon"})
            with self.assertRaisesRegex(ValueError, "unapproved"):
                package_pngs(path, "0" * 64, "demo", {16: "icon"})

    def test_uprf_v2_canonical_app_id(self):
        self.assertEqual(
            encode_uprf_v2("app.9_ok-id", "Title", 2),
            b"2\x02\x0bapp.9_ok-id\x05Title",
        )
        for caps in (0x00, 0x01, 0x02, 0x06, 0x08, 0x12, 0x16, 0x22):
            encoded = encode_uprf_v2("app", "Title", caps)
            self.assertEqual(encoded[1], caps)
        for bad_caps in (-1, 0x04, 0x09, 0x0A, 0x24, 0x3F, 0x40, True):
            with self.assertRaises(ValueError):
                encode_uprf_v2("app", "Title", bad_caps)
        for bad in ("", "Firefox", ".hidden", "-dash", "a" * 65, "bad id"):
            with self.assertRaises(ValueError):
                encode_uprf_v2(bad, "Title", 0)

    def test_uprf_v2_manifest_caps_and_volume_share(self):
        import documents
        from mousepad.profiles import MUX_MANIFEST

        with tempfile.TemporaryDirectory() as work:
            work = Path(work)
            source = work / "build/UnclassicApp.bin"
            source.parent.mkdir()
            source.write_bytes(template(b"UcAp"))
            pin = hashlib.sha256(source.read_bytes()).hexdigest()
            repo_path = work / "repo.tar"
            entries = []
            for app_id in ("firefox", "galculator", "geany"):
                spec = MUX_MANIFEST[app_id]
                apk = gzip.compress(archive([(".PKGINFO", b"fixture")])) + gzip.compress(
                    archive([(p, png(sz)) for sz, p in spec.icon_paths.items()])
                )
                entries.append((f"community/aarch64/{spec.package}-1.0-r0.apk", apk))
            repo_path.write_bytes(archive(entries))
            h = hashlib.sha256(repo_path.read_bytes()).hexdigest()

            out_no_vol = work / "out_no_vol"
            out_no_vol.mkdir()
            apps_no_vol = documents.mux_shortcuts(
                out_no_vol,
                work,
                (repo_path, h),
                pin,
                ("firefox", "galculator", "geany", "gnome-2048"),
                volume_share=False,
            )
            caps_no_vol = {
                a: read_resources(p.read_bytes())[b"UPrf", 128][1]
                for a, p in zip(("firefox", "galculator", "geany", "gnome-2048"), apps_no_vol)
            }
            self.assertEqual(
                caps_no_vol,
                {"firefox": 0x01, "galculator": 0x08, "geany": 0x02, "gnome-2048": 0x22},
            )

            out_vol = work / "out_vol"
            out_vol.mkdir()
            apps_vol = documents.mux_shortcuts(
                out_vol,
                work,
                (repo_path, h),
                pin,
                ("firefox", "galculator", "geany", "gnome-2048"),
                volume_share=True,
            )
            caps_vol = {
                a: read_resources(p.read_bytes())[b"UPrf", 128][1]
                for a, p in zip(("firefox", "galculator", "geany", "gnome-2048"), apps_vol)
            }
            self.assertEqual(
                caps_vol,
                {"firefox": 0x01, "galculator": 0x08, "geany": 0x06, "gnome-2048": 0x22},
            )
            self.assertEqual(MUX_MANIFEST["ristretto"].caps, 0x12)
