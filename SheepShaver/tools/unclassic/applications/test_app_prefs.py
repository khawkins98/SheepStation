"""Red-team and unit tests for host-owned validated application preferences."""

import json
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import app_prefs as prefs


class AppPrefsTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)

    def test_defaults_and_roundtrip(self):
        self.assertEqual(prefs.load(self.root), prefs.defaults())
        updated = prefs.update(self.root, "desktop", "ui_scale", "large")
        self.assertEqual(updated["desktop"]["ui_scale"], "large")
        self.assertEqual(
            (self.root / prefs.FILENAME).stat().st_mode & 0o777, 0o600
        )
        updated = prefs.update(self.root, "galculator", "show_menu_bar", True)
        self.assertTrue(updated["galculator"]["show_menu_bar"])
        updated = prefs.update(self.root, "firefox", "text_scale", "xlarge")
        self.assertEqual(updated["firefox"]["text_scale"], "xlarge")
        loaded = prefs.load(self.root)
        self.assertEqual(loaded, updated)

        # App-scoped reset restores only that section.
        partial = prefs.reset(self.root, "galculator")
        self.assertFalse(partial["galculator"]["show_menu_bar"])
        self.assertEqual(partial["desktop"]["ui_scale"], "large")
        self.assertEqual(partial["firefox"]["text_scale"], "xlarge")

        # Full reset removes the persisted record cleanly.
        self.assertEqual(prefs.reset(self.root), prefs.defaults())
        self.assertFalse((self.root / prefs.FILENAME).exists())
        self.assertEqual(prefs.reset(self.root), prefs.defaults())

    def test_refuses_symlinks_oversized_and_malformed(self):
        target = self.root / "outside.json"
        target.write_text('{"version":1,"apps":{}}')
        record = self.root / prefs.FILENAME
        record.symlink_to(target)
        with self.assertRaises(OSError):
            prefs.load(self.root)
        with self.assertRaises(ValueError):
            prefs.reset(self.root)
        record.unlink()

        record.write_bytes(b" " * (prefs.MAX_BYTES + 1))
        with self.assertRaises(ValueError):
            prefs.load(self.root)

        for raw in (
            b"{bad",
            b"\xff\xfe",
            b'{"version":1,"version":1,"apps":{}}',
            b'{"version":2,"apps":{}}',
            b'{"version":true,"apps":{}}',
            b'{"version":1.0,"apps":{}}',
            b'{"version":1,"apps":{},"extra":1}',
            b'{"version":1,"apps":{"evil":{}}}',
            b'{"version":1,"apps":{"desktop":{"evil":"1"}}}',
            b'{"version":1,"apps":{"desktop":{"ui_scale":"14px; } body {"}}}',
            b'{"version":1,"apps":{"galculator":{"show_menu_bar":1}}}',
            b'{"version":1,"apps":{"firefox":{"text_scale":"14"}}}',
        ):
            record.write_bytes(raw)
            with self.subTest(raw=raw), self.assertRaises(ValueError):
                prefs.load(self.root)

    def test_rejects_bad_mutations_and_preserves_prior_on_io_error(self):
        prefs.update(self.root, "desktop", "ui_scale", "compact")
        for app, key, val in (
            ("unknown", "ui_scale", "normal"),
            ("desktop", "unknown", "normal"),
            ("desktop", "ui_scale", "huge"),
            ("desktop", "ui_scale", 12),
            ("galculator", "show_menu_bar", 1),
            ("galculator", "show_menu_bar", "true"),
            ("firefox", "text_scale", "small"),
        ):
            with self.subTest(app=app, key=key, val=val), self.assertRaises(ValueError):
                prefs.update(self.root, app, key, val)

        with self.assertRaises(ValueError):
            prefs.parse_value("galculator", "show_menu_bar", "TRUE")
        with self.assertRaises(ValueError):
            prefs.reset(self.root, "evil")

        with patch("catalog.os.replace", side_effect=OSError("disk full")):
            with self.assertRaises(OSError):
                prefs.update(self.root, "desktop", "ui_scale", "large")
        self.assertEqual(prefs.load(self.root)["desktop"]["ui_scale"], "compact")

    def test_closed_renderers(self):
        base = b"/* base */\n"
        d = prefs.defaults()
        self.assertEqual(prefs.render_platinum_css(base, d), base)
        self.assertEqual(
            prefs.render_galculator_conf(d), b"[general]\nshow_menu_bar=FALSE\n"
        )
        self.assertEqual(prefs.render_firefox_user_js(d), b"")

        d["desktop"]["ui_scale"] = "large"
        d["galculator"]["show_menu_bar"] = True
        d["firefox"]["text_scale"] = "large"
        css = prefs.render_platinum_css(base, d)
        self.assertTrue(css.startswith(base))
        self.assertIn(b"14px", css)
        self.assertEqual(
            prefs.render_galculator_conf(d), b"[general]\nshow_menu_bar=TRUE\n"
        )
        self.assertIn(b"font.minimum-size.x-western", prefs.render_firefox_user_js(d))


if __name__ == "__main__":
    unittest.main()
