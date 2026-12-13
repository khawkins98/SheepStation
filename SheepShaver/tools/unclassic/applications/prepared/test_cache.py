"""Offline negative cases for receipt and publication preconditions."""

import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

import cache


class Prepared(unittest.TestCase):
    def setUp(self):
        self.identity = b"f" * 64
        self.reply = (
            b"UC-BOOT "
            + self.identity
            + b"\nUC-RESTORED\n"
            + cache.BINARY
            + b"  /usr/bin/abiword\nUC-MAPPED 2034 1000\nUC-STATUS-0-END\n"
        )

    def test_receipt(self):
        self.assertEqual(cache.evidence(self.reply, False), self.identity)
        for reply in (
            self.reply * 2,
            self.reply.replace(b"1000", b"0"),
            self.reply.replace(b"UC-MAPPED", b"UNMAPPED"),
            self.reply.replace(cache.BINARY, b"0" * 64),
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

            def mutate(*args):
                layer.write_bytes(b"YYY")
                return b"b" * 64

            boot.side_effect = mutate
            with self.assertRaises(RuntimeError):
                cache.check_layer(None, None, layer, pin, seen)
