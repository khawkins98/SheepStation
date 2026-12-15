import hashlib
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch
from types import SimpleNamespace

import trials
from store import Selection


class Trials(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.parent = "a" * 64
        self.pin = hashlib.sha256(b"verified").hexdigest()
        self.archive = self.root / f"trial-abiword-{self.pin}.tar"
        self.archive.write_bytes(b"verified")
        (self.root / f"approved-abiword-{self.parent}").write_text(self.pin)
        self.catalog = trials.approved(self.root, self.parent)

    def queue(self):
        return trials.Queue(self.root, self.parent, self.catalog)

    def test_queued_legacy_trial_refused_without_consuming(self):
        queue = self.queue()
        queue.request(b"B")
        saved = queue.path.read_bytes()
        center = Selection(self.root, {"firefox": "1", "galculator": "2"}, self.parent)
        args = SimpleNamespace(
            action="library",
            system=self.root / "system",
            documents=False,
            center=center,
            repo=(self.archive, self.pin),
        )
        with (
            patch.object(trials, "discoveries", return_value=trials.MANIFEST),
            patch.object(trials.library_index, "resources", return_value={}),
            patch.object(trials.shared, "launch") as launch,
        ):
            with self.assertRaisesRegex(NotImplementedError, "retired in Milestone 1"):
                trials.launch(args, self.root, self.parent, None)
            launch.assert_not_called()
            self.assertEqual(queue.path.read_bytes(), saved)

            queue.request(b"F")
            trials.launch(args, self.root, self.parent, None)
            launch.assert_called_once()

    def test_documents_preserve_an_independent_trial_queue(self):
        queue = self.queue()
        queue.request(b"B")
        center = Selection(self.root, {"firefox": "1", "galculator": "2"}, self.parent)
        args = SimpleNamespace(
            action="workspace",
            system=self.root / "system",
            documents=True,
            center=center,
            repo=(self.archive, self.pin),
        )
        with (
            patch("workspace.system_copy", return_value=self.root / "disk"),
            patch.object(trials, "discoveries", return_value=trials.MANIFEST),
            patch.object(trials.library_index, "resources", return_value={}),
            patch.object(trials.shared, "launch") as launch,
        ):
            for pointer in (queue.path.read_bytes(), b"malformed"):
                queue.path.write_bytes(pointer)
                trials.launch(args, self.root, self.parent, None)
                self.assertEqual(queue.path.read_bytes(), pointer)
                self.assertIsNone(center.queue)
                self.assertEqual(launch.call_args.args[0].editors, self.catalog)
                self.assertIsNone(launch.call_args.args[0].shell_archive)
        with (
            patch.object(trials, "discoveries", return_value={}),
            self.assertRaises(ValueError),
        ):
            trials.launch(args, self.root, self.parent, None)

    def test_expanded_documents_require_both_extra_approvals(self):
        center = Selection(self.root, {"firefox": "1", "galculator": "2"}, self.parent)
        args = SimpleNamespace(
            action="workspace",
            system=self.root / "system",
            documents=True,
            expanded=True,
            center=center,
            repo=(self.archive, self.pin),
        )
        writer_pin = hashlib.sha256(b"writer").hexdigest()
        writer_arc = self.root / f"trial-libreoffice-writer-{writer_pin}.tar"
        writer_arc.write_bytes(b"writer")
        (self.root / f"approved-libreoffice-writer-{self.parent}").write_text(writer_pin)
        with (
            patch("workspace.system_copy", return_value=self.root / "disk"),
            patch.object(trials, "discoveries", return_value=trials.MANIFEST),
            patch.object(trials, "approved", return_value=self.catalog),
        ):
            with self.assertRaisesRegex(ValueError, "expanded application"):
                trials.launch(args, self.root, self.parent, None)
            game_pin = hashlib.sha256(b"2048").hexdigest()
            game_arc = self.root / f"trial-gnome-2048-{game_pin}.tar"
            game_arc.write_bytes(b"2048")
            (self.root / f"approved-gnome-2048-{self.parent}").write_text(game_pin)
            with (
                patch.object(trials.library_index, "resources", return_value={}) as res,
                patch.object(trials.shared, "launch") as launch,
            ):
                trials.launch(args, self.root, self.parent, None)
                self.assertEqual(
                    set(launch.call_args.args[0].editors),
                    {"abiword", "libreoffice-writer", "gnome-2048"},
                )
                self.assertEqual(
                    res.call_args.args[2],
                    frozenset(trials.MANIFEST) | frozenset(trials.EXPANDED),
                )
            args.documents = False
            with self.assertRaisesRegex(ValueError, "--documents"):
                trials.launch(args, self.root, self.parent, None)

    def test_trial_reopen_cancel_consume(self):
        s = Selection(self.root, {"firefox": "1", "galculator": "2"}, self.parent)
        with self.assertRaises(ValueError):
            s.request(b"B")
        s.queue = self.queue()
        self.assertEqual(s.request(b"G"), b"FF")
        self.assertEqual(s.request(b"B"), b"BB")
        self.assertEqual(self.queue().request(b"G"), b"BB")
        self.assertEqual(s.request(b"?"), b"33")
        self.assertEqual(s.request(b"F"), b"FF")
        self.assertIsNone(self.queue().take())
        self.assertEqual(s.request(b"B"), b"BB")
        self.assertEqual(self.queue().take(), ("abiword", self.archive, self.pin))
        self.assertIsNone(self.queue().take())

    def test_snapshot_and_limits(self):
        q = self.queue()
        for bad in (b"A", b"E", b"H", b"BB", b"", b"abiword"):
            with self.assertRaises(ValueError):
                q.request(bad)
        for i in range(16):
            q.request(b"B")
            q.request(b"F")
        with self.assertRaises(ValueError):
            q.request(b"B")
        self.queue().request(b"B")
        with self.assertRaises(ValueError):
            trials.Queue(self.root, self.parent, {})
        self.assertEqual(trials.approved(self.root, "f" * 64), {})
        self.archive.write_bytes(b"damaged")
        with self.assertRaises(ValueError):
            trials.approved(self.root, self.parent)

    def test_thumbnail_provider(self):
        for name in trials.PROFILES:
            resolve, verify = trials.commands(name)
            for cmd in (resolve, verify):
                self.assertEqual("tumbler" in cmd.split(), name == "ristretto")

    def test_prepared_installation_is_bound_to_trial(self):
        from trials import layer_disk
        from unittest.mock import patch

        source = "c" * 64
        data = b"layer"
        pin = hashlib.sha256(data).hexdigest()
        path = self.root / f"abiword-{pin}.raw"
        path.write_bytes(data)
        pointer = self.root / ("layer-v1-" + source)
        pointer.write_text(pin)
        item = trials.prepared_image(self.root, "abiword", source)
        self.assertIsNone(trials.prepared_image(self.root, "abiword", "f" * 64))
        self.assertIsNone(trials.prepared_image(self.root, "gnumeric", source))
        with self.assertRaises(ValueError):
            layer_disk("abiword", item)
        with patch("prepared.cache.SIZE", len(data)):
            self.assertEqual(layer_disk("abiword", item), path.resolve())
            with self.assertRaises(ValueError):
                layer_disk("mousepad", item)
            path.write_bytes(b"other")
            with self.assertRaises(ValueError):
                layer_disk("abiword", item)
        pointer.write_text("../bad")
        with self.assertRaises(ValueError):
            trials.prepared_image(self.root, "abiword", source)

    def test_reserved_selectors(self):
        from unittest.mock import patch

        for slot in (2, 4, 8, 9):
            with patch.dict(trials.library_index.OPTIONAL, extra=slot):
                with self.assertRaises(ValueError):
                    self.queue()

    def test_shell_is_never_an_app(self):
        self.assertIsNone(trials.approval(self.root, self.parent, "bash"))
        path = self.root / f"trial-bash-{self.pin}.tar"
        path.write_bytes(b"verified")
        (self.root / f"approved-bash-{self.parent}").write_text(self.pin)
        self.assertEqual(
            trials.approval(self.root, self.parent, "bash"), (path, self.pin)
        )
        self.assertNotIn("bash", trials.approved(self.root, self.parent))
        resolve, verify = trials.commands("bash")
        self.assertTrue(resolve.endswith(" --simulate bash"))
        self.assertIn("apk info --who-owns /bin/bash", verify)
        self.assertNotIn("sway", verify)
        path.write_bytes(b"changed")
        with self.assertRaises(ValueError):
            trials.approval(self.root, self.parent, "bash")

    def test_closed_staging(self):
        for bad in ("abiword; id", "-f", "../abiword", "kcalc", ""):
            with self.assertRaises(ValueError):
                trials.commands(bad)
        path = "community/aarch64/abiword-3.0.8-r0.apk"
        valid = f"/repo/{path}: OK\n/usr/bin/abiword is owned by abiword-3.0.8-r0\n".encode()
        trials.validate("abiword", [path], valid)
        writer_plan = [
            "community/aarch64/libreoffice-writer-25.8.7.3-r5.apk",
            "community/aarch64/libreoffice-common-25.8.7.3-r5.apk",
        ]
        writer_reply = (
            f"/repo/{writer_plan[0]}: OK\n"
            f"/repo/{writer_plan[1]}: OK\n"
            "/usr/lib/libreoffice/program/soffice.bin is owned by libreoffice-common-25.8.7.3-r5\n"
        ).encode()
        trials.validate("libreoffice-writer", writer_plan, writer_reply)
        for bad in (
            b"",
            valid + valid,
            valid.replace(b"OK", b"BAD"),
            valid.replace(b"owned by abiword", b"owned by other"),
        ):
            with self.assertRaises(ValueError):
                trials.validate("abiword", [path], bad)
        with self.assertRaises(ValueError):
            trials.validate("libreoffice-writer", writer_plan[1:], writer_reply)


class Sessions(unittest.TestCase):
    def test_channels(self):
        plan = trials.SessionPlan
        self.assertEqual(plan("WCT", None, True).channels, "WCTD")
        self.assertEqual(plan("T", None, False).channels, "T")
        for app in trials.MANIFEST:
            self.assertEqual(plan("W", app, True).channels, "WD")
            self.assertEqual(plan("W", app, False).channels, "W")
        for slots, name in (("W", None), ("D", None), ("WT", "abiword"), ("W", "bash")):
            with self.assertRaises(ValueError):
                plan(slots, name, True)

    def test_private_copy(self):
        import workspace
        from unittest.mock import patch
        import shutil

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            source = root / "source"
            source.write_bytes(b"base")

            def clone(cmd, check):
                shutil.copyfile(*cmd[-2:])

            with patch.object(workspace.subprocess, "run", side_effect=clone) as cp:
                disk = workspace.system_copy(root, source)
                disk.write_bytes(b"user")
                self.assertEqual(
                    workspace.system_copy(root, source).read_bytes(), b"user"
                )
                self.assertEqual(source.read_bytes(), b"base")
                self.assertEqual(cp.call_count, 1)
                disk.chmod(0o644)
                with self.assertRaises(ValueError):
                    workspace.system_copy(root, source)
                disk.unlink()
                disk.symlink_to(source)
                with self.assertRaises(ValueError):
                    workspace.system_copy(root, source)

    def test_workspace_crash_marker(self):
        import workspace

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            with workspace.in_use(root):
                with self.assertRaises(SystemExit), workspace.in_use(root):
                    self.fail("overlapping workspaces")
            self.assertFalse((root / "workspace.in-use").exists())
