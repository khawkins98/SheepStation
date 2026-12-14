"""Generate private synthetic indexes, including malformed archive cases."""

import gzip
import hashlib
import io
from pathlib import Path
import struct
import tarfile
import tempfile
import unittest
from unittest.mock import patch

import library_index as lib


def tar(entries):
    raw = io.BytesIO()
    with tarfile.open(fileobj=raw, mode="w", format=tarfile.USTAR_FORMAT) as out:
        for name, body in entries:
            member = tarfile.TarInfo(name)
            if body is None:
                member.type = tarfile.SYMTYPE
                member.linkname = "/outside"
                out.addfile(member)
            else:
                member.size = len(body)
                out.addfile(member, io.BytesIO(body))
    return raw.getvalue()


def entry(name, *, version=b"1.0-r0", summary=b"Example"):
    return b"P:" + name + b"\nV:" + version + b"\nA:aarch64\nT:" + summary + b"\n\n"


def index(data):
    # Like v2, one gzip stream ends after the signature entry and the
    # next starts directly with the tar header for the index.
    sig = tar([(".SIGN.RSA.fixture", b"test")])[:1024]
    return gzip.compress(sig) + gzip.compress(tar([("APKINDEX", data)]))


def unpack(payload):
    magic, count = struct.unpack_from(">4sI", payload)
    pos = 8
    rows = []
    for _ in range(count):
        n, v, d, category, repo, action = payload[pos : pos + 6]
        pos += 6
        name, version, desc = struct.unpack_from(f">{n}s{v}s{d}s", payload, pos)
        rows.append((name, version, desc, category, repo, action))
        pos += n + v + d
    return magic, pos == len(payload), rows


class Catalogue(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.archive = Path(temp.name) / "repo.tar"

    def snapshot(self, *entries):
        raw = tar(entries)
        self.archive.write_bytes(raw)
        return self.archive, hashlib.sha256(raw).hexdigest()

    def pair(self, main, community):
        return self.snapshot(
            (lib.INDEXES[1], index(community)),
            ("community/aarch64/ignore.apk", b"irrelevant"),
            (lib.INDEXES[0], index(main)),
        )

    def test_slot_contract(self):
        # The same fixture drives Classic profile matching and Go worker
        # selection. Exercise both serialized host formats without real APKs.
        import documents
        import featured
        import icons
        from icons.test_icons import png, read_resources, template

        slots = {slot: name for name, (slot, *_) in featured.APPS.items()}
        slots.update(documents.ALL_EDITORS)
        self.assertEqual("".join(slots), "WCMAGRLP")
        self.assertEqual(slots.keys(), icons.PROFILES.keys())
        repo = self.pair(
            b"".join(entry(name.encode()) for name in featured.APPS),
            b"".join(entry(name.encode()) for name in documents.ALL_EDITORS.values()),
        )
        [(rid, payload)] = lib.resources(*repo, frozenset(documents.ALL_EDITORS.values()))[
            b"ULib"
        ]
        self.assertEqual(rid, 128)
        actions = {row[0].decode(): row[5] for row in unpack(payload)[2]}
        fixture = Path(__file__).with_name("testdata") / "slots.txt"
        for slot, line in zip(slots, fixture.read_text().splitlines(), strict=True):
            record, action, label, name = line.split()
            self.assertEqual((slots[slot], actions[name]), (name, int(action)))
            if slot in documents.ALL_EDITORS:
                self.assertEqual(lib.ALL_MANAGED[name].label, label)
            else:
                self.assertEqual(icons.APPS[icons.PROFILES[slot]][:2], (label, name))
            app = icons.macbinary(template(b"UcAp"), label, {48: png(48)}, slot=slot)
            self.assertEqual(app[69:73], record[2:].encode())
            self.assertEqual(read_resources(app)[b"UPrf", 128], record.encode())

    def test_wire_order_duplicates_and_actions(self):
        repo = self.pair(
            entry(b"z", summary=b"A\tB\xc3\xa9") + entry(b"mousepad"),
            entry(b"firefox")
            + entry(b"galculator")
            + entry(b"abiword")
            + entry(b"mousepad", version=b"9")
            + entry(b"abiword-dev")
            + entry(b"abiword", version=b"7"),
        )
        result = lib.resources(*repo, frozenset({"mousepad", "z", "abiword-dev"}))
        [(rid, payload)] = result[b"ULib"]
        self.assertEqual(rid, 128)
        self.assertEqual(
            unpack(payload),
            (
                b"UCL1",
                True,
                [
                    (b"abiword", b"1.0-r0", b"Example", 1, 1, 0),
                    (b"abiword-dev", b"1.0-r0", b"Example", 0, 1, 0),
                    (b"firefox", b"1.0-r0", b"Example", 2, 1, 1),
                    (b"galculator", b"1.0-r0", b"Example", 6, 1, 2),
                    (b"mousepad", b"1.0-r0", b"Example", 6, 0, 3),
                    (b"z", b"1.0-r0", b"A?B?", 0, 0, 0),
                ],
            ),
        )

    def test_classic_dispatch_matches_manifest(self):
        import re
        from mousepad.profiles import ALL_MANAGED, EXPANDED, MANIFEST

        # The Classic parser refuses even an otherwise valid row if its
        # wire action points at the wrong package. Detect drift before boot.
        header = (Path(__file__).parent / "mac/store_library.h").read_text()
        names = header.split("actionNames[] = {", 1)[1].split("};", 1)[0]
        self.assertEqual(
            re.findall(r'"([^"]*)"', names),
            [
                "",
                "firefox",
                "galculator",
                "mousepad",
                "abiword",
                "gnumeric",
                "ristretto",
                "libreoffice-writer",
                "gnome-2048",
            ],
        )
        self.assertEqual(
            {key: value.action for key, value in MANIFEST.items()},
            {"mousepad": 3, "abiword": 4, "gnumeric": 5, "ristretto": 6},
        )
        self.assertEqual(
            {key: value.action for key, value in ALL_MANAGED.items()},
            {
                "mousepad": 3,
                "abiword": 4,
                "gnumeric": 5,
                "ristretto": 6,
                "libreoffice-writer": 7,
                "gnome-2048": 8,
            },
        )
        self.assertEqual(MANIFEST["ristretto"].dependencies, ("tumbler",))
        self.assertEqual(EXPANDED["libreoffice-writer"].provider, "libreoffice-common")
        self.assertEqual(lib.OPTIONAL["libreoffice-writer"], 7)
        self.assertNotIn("libreoffice-writer", MANIFEST)

    def test_optional_actions_only_when_available(self):
        names = [
            "mousepad",
            "abiword",
            "gnumeric",
            "ristretto",
            "libreoffice-writer",
            "gnome-2048",
        ]
        repo = self.pair(entry(b"cli"), b"".join(entry(x.encode()) for x in names))
        for approved, expected in (
            (frozenset(), [0] * 6),
            (frozenset(names[:4]), [3, 4, 5, 6, 0, 0]),
            (frozenset(names), [3, 4, 5, 6, 7, 8]),
        ):
            payload = lib.resources(*repo, approved)[b"ULib"][0][1]
            actions = {r[0].decode(): r[-1] for r in unpack(payload)[2]}
            self.assertEqual([actions[n] for n in names], expected)

    def test_limits(self):
        args = self.pair(
            entry(b"a" * 127, version=b"2" * 63, summary=b"x" * 200), entry(b"b")
        )
        row = lib.packages(*args)[0]
        self.assertEqual(
            (len(row.name), len(row.version), len(row.description)), (127, 63, 160)
        )
        with patch.object(lib, "MAX_RESOURCE", 100), self.assertRaises(ValueError):
            lib.resources(*args, frozenset())
        with patch.object(lib, "MAX_ROWS", 1), self.assertRaises(ValueError):
            lib.packages(*args)
        with (
            patch.object(lib, "MIB", 1024),
            self.assertRaisesRegex(ValueError, "oversized Alpine index"),
        ):
            lib.packages(*self.pair(entry(b"ok", summary=b"x" * 40000), entry(b"b")))

    def test_reject_bad_identities(self):
        for body in [
            entry(b"../firefox"),
            entry(b"firefox\nP:mousepad"),
            entry(b"X" * 128),
            entry(b"pkg", version=b"1" * 64),
            entry(b"pkg").replace(b"aarch64", b"x86_64"),
        ]:
            with self.subTest(sample=body), self.assertRaises(ValueError):
                lib.packages(*self.pair(body, entry(b"b")))

    def test_reject_unapproved_and_malformed_archives(self):
        good = index(entry(b"app"))
        main, community = lib.INDEXES
        path, _ = self.pair(entry(b"a"), entry(b"b"))
        with self.assertRaisesRegex(ValueError, "unapproved"):
            lib.packages(path, "0" * 64)
        for entries in [
            [(main, good)],
            [(main, good), (main, good), (community, good)],
            [(main, None), (community, good)],
            [(main, good), (community, b"not gzip")],
            [(main, good), (community, good[:-6])],
            [(main, good), (community, gzip.compress(tar([("APKINDEX", None)])))],
            [
                (main, good),
                (community, gzip.compress(tar([("APKINDEX", entry(b"app"))] * 2))),
            ],
        ]:
            with self.subTest(count=len(entries)), self.assertRaises(ValueError):
                lib.packages(*self.snapshot(*entries))
