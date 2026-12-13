"""Offline negative cases for receipt and publication preconditions."""

import io
import tarfile
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

import cache


class Prepared(unittest.TestCase):
    def setUp(self):
        self.identity = b"f" * 64
        self.reply = (
            b"UC-BOOT "
            + self.identity
            + b"\nUC-RESTORED\n"
            + cache.SNAPSHOTS["abiword"].sha256.encode()
            + b"  /usr/bin/abiword\nUC-MAPPED 2034 1000\nUC-STATUS-0-END\n"
        )

    def test_receipt(self):
        self.assertEqual(cache.evidence(self.reply, False), self.identity)
        for reply in (
            self.reply * 2,
            self.reply.replace(b"1000", b"0"),
            self.reply.replace(b"UC-MAPPED", b"UNMAPPED"),
            self.reply.replace(cache.SNAPSHOTS["abiword"].sha256.encode(), b"0" * 64),
            self.reply.replace(b"0-END", b"1-END"),
            self.reply.replace(b"UC-RESTORED", b"UC-PREPARED 1"),
        ):
            with self.assertRaises(RuntimeError):
                cache.evidence(reply, False)
        with self.assertRaises(RuntimeError):
            cache.evidence(self.reply, True)

    def test_reuse_requires_correct_size_pin_and_new_boot(self):
        with (
            tempfile.TemporaryDirectory() as tmp,
            patch.object(cache, "SIZE", 3),
            patch.object(cache, "boot", return_value=self.identity) as boot,
        ):
            layer = Path(tmp) / "test.raw"
            layer.write_bytes(b"xx")
            with self.assertRaises(ValueError):
                cache.check_layer(None, None, layer, cache.digest(layer), set())
            layer.write_bytes(b"xxx")
            with self.assertRaises(ValueError):
                cache.check_layer(None, None, layer, "invalid", set())
            boot.assert_not_called()
            seen = set()
            pin = cache.digest(layer)
            cache.check_layer(None, None, layer, pin, seen)
            with self.assertRaises(RuntimeError):
                cache.check_layer(None, None, layer, pin, seen)

            def mutate(*args, **kwargs):
                layer.write_bytes(b"YYY")
                return b"b" * 64

            boot.side_effect = mutate
            with self.assertRaises(RuntimeError):
                cache.check_layer(None, None, layer, pin, seen)

    def test_helpers_bind_selected_app(self):
        for app, snapshot in cache.SNAPSHOTS.items():
            with self.subTest(app=app):
                data = io.BytesIO()
                with tarfile.open(fileobj=data, mode="w") as tar:
                    cache.add_profile(tar, app)
                data.seek(0)
                with tarfile.open(fileobj=data) as tar:
                    record = tar.extractfile("layer-profile").read().decode().split()
                self.assertEqual(
                    record,
                    [
                        app,
                        cache.executable(app),
                        app + "-" + snapshot.version,
                        str(snapshot.count),
                        snapshot.sha256,
                        *cache.dependencies(app),
                    ],
                )
                reply = self.reply.replace(
                    cache.SNAPSHOTS["abiword"].sha256.encode(), snapshot.sha256.encode()
                ).replace(b"/usr/bin/abiword", cache.executable(app).encode())
                self.assertEqual(cache.evidence(reply, False, app), self.identity)
                other = "abiword" if app != "abiword" else "mousepad"
                with self.assertRaises(RuntimeError):
                    cache.evidence(reply, False, other)
        self.assertEqual(cache.layer_size("abiword"), 512 << 20)
        self.assertGreater(cache.layer_size("ristretto"), 584 << 20)
        with self.assertRaises(ValueError):
            cache.add_profile(None, "bash")

    def test_publication_requires_two_distinct_cold_restores(self):
        with tempfile.TemporaryDirectory() as tmp, patch.object(cache, "SIZE", 3):
            repo = Path(tmp) / "test.tar"
            out = Path(tmp) / "out.raw"
            repo.write_bytes(b"fixture")
            flags = SimpleNamespace(signum=0)
            for replies, success in [
                ([b"builder", b"first", b"first"], False),
                ([b"builder", b"first", b"builder"], False),
                ([b"builder", b"first", b"second"], True),
            ]:
                with (
                    patch.object(cache, "boot", side_effect=replies) as boot,
                    patch("builtins.print"),
                ):

                    def run():
                        return cache.build(
                            None, flags, repo, cache.digest(repo), out, app="mousepad"
                        )

                    if success:
                        self.assertEqual(run(), cache.digest(out))
                    else:
                        with self.assertRaises(RuntimeError):
                            run()
                        self.assertFalse(out.exists())
                    self.assertEqual(
                        [len(c.args) for c in boot.call_args_list], [4, 3, 3]
                    )
                    self.assertTrue(
                        all(
                            c.kwargs == {"app": "mousepad"} for c in boot.call_args_list
                        )
                    )
