#!/usr/bin/env python3
"""guest_apps.py accepts exactly the pinned SheepStation-Apps bundle and nothing else."""
import importlib.util
import json
import os
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import guest_apps_fixture as fixture  # noqa: E402
from guest_apps_fixture import guest_apps  # noqa: E402

TOOLS = HERE.parent
# Two programs with one type and creator, so the swap tests mean something.
TWO = {"guest-system-report": ("GuestSystemReport", "guest_system_report"),
       "network-check": ("NetworkCheck", "network_check")}


class GuestAppsTest(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="guest-apps-test-")).resolve()
        self.addCleanup(shutil.rmtree, self.tmp, True)
        self.bundle, self.lock = self.tmp / "bundle", self.tmp / "lock.json"
        for patch in (mock.patch.object(guest_apps, "APPS", TWO),
                      mock.patch.object(guest_apps, "LOCK", self.lock),
                      mock.patch.object(guest_apps, "CACHE", self.tmp / "cache"),
                      mock.patch.dict(os.environ)):
            patch.start()
            self.addCleanup(patch.stop)
        os.environ.pop(guest_apps.BUNDLE_ENV, None)
        self.manifest = fixture.make_bundle(self.bundle, resource=b"resource" * 40)
        self.report = self.bundle / "GuestSystemReport.bin"
        self.network = self.bundle / "NetworkCheck.bin"
        # Differ in content as well as name, like the real programs.
        raw = fixture.macbinary("NetworkCheck", resource=b"network!" * 40)
        self.network.write_bytes(raw)
        self.manifest["artifacts"]["network-check"].update(
            resource_sha256=guest_apps.sha(b"network!" * 40), file_sha256=guest_apps.sha(raw))
        fixture.write_manifest(self.bundle, self.manifest)
        fixture.write_lock(self.lock, self.manifest)

    def refused(self, needle):
        with self.assertRaisesRegex(guest_apps.GuestAppsError, needle):
            guest_apps.load(self.bundle)

    def repin(self):
        fixture.write_manifest(self.bundle, self.manifest)
        fixture.write_lock(self.lock, self.manifest)

    def test_pinned_bundle_is_accepted_from_any_commit(self):
        self.manifest["provenance"]["commit"] = "3" * 40
        fixture.write_manifest(self.bundle, self.manifest)
        manifest, contents = guest_apps.load(self.bundle)
        self.assertEqual(manifest["provenance"]["commit"], "3" * 40)
        self.assertEqual(contents["NetworkCheck.bin"], self.network.read_bytes())

    def test_missing_and_extra_files(self):
        self.network.rename(self.tmp / "saved")
        self.refused(r"missing \['NetworkCheck.bin'\]")
        (self.tmp / "saved").rename(self.network)
        (self.bundle / "icons" / "spare_icon.r").write_text("")
        self.refused(r"unexpected \['icons/spare_icon.r'\]")

    def test_missing_and_extra_programs_in_a_consistent_bundle(self):
        for apps in ({"network-check": TWO["network-check"]},
                     {**TWO, "set-time-zone": ("SetTimeZone", "set_time_zone")}):
            with self.subTest(sorted(apps)):
                other = self.tmp / str(len(apps))
                with mock.patch.object(guest_apps, "APPS", apps):
                    manifest = fixture.make_bundle(other)
                fixture.write_lock(self.lock, manifest)
                with self.assertRaisesRegex(guest_apps.GuestAppsError, "missing"):
                    guest_apps.load(other)
                with self.assertRaisesRegex(guest_apps.GuestAppsError, "bundle programs are"):
                    guest_apps.check_manifest((other / "bundle.json").read_bytes(),
                                              guest_apps.read_lock())

    def test_truncated_program(self):
        self.report.write_bytes(self.report.read_bytes()[:-128])
        self.refused("GuestSystemReport.bin does not match its hash")
        # A producer that hashed the truncated file is caught by the MacBinary lengths.
        self.manifest["artifacts"]["guest-system-report"]["file_sha256"] = guest_apps.sha(
            self.report.read_bytes())
        self.repin()
        self.refused("GuestSystemReport.bin is truncated")

    def test_one_changed_resource_byte(self):
        raw = bytearray(self.report.read_bytes())
        raw[128 + 5] ^= 1  # the data fork is empty, so this is in the resource fork
        self.report.write_bytes(raw)
        self.refused("GuestSystemReport.bin does not match its hash")
        self.manifest["artifacts"]["guest-system-report"]["file_sha256"] = guest_apps.sha(raw)
        fixture.write_manifest(self.bundle, self.manifest)
        self.refused("content_sha256 is .* the lock wants")
        self.repin()
        self.refused("does not match its fork hashes")

    def test_swapped_programs(self):
        one, two = self.report.read_bytes(), self.network.read_bytes()
        self.assertEqual(one[65:73], two[65:73])  # type and creator cannot tell them apart
        self.report.write_bytes(two)
        self.network.write_bytes(one)
        self.refused("does not match its hash")
        # Swapping the records too makes the bundle self-consistent, but not the pinned one.
        artifacts = self.manifest["artifacts"]
        a, b = artifacts["guest-system-report"], artifacts["network-check"]
        artifacts["guest-system-report"] = {**b, "file": a["file"]}
        artifacts["network-check"] = {**a, "file": b["file"]}
        fixture.write_manifest(self.bundle, self.manifest)
        self.refused("content_sha256 is .* the lock wants")
        # Even a lock pinned to the swapped bundle does not make it right.
        self.repin()
        self.refused("GuestSystemReport.bin holds another program")

    def test_wrong_version(self):
        for version in (2, "1", True, 1.0):
            with self.subTest(version):
                fixture.write_manifest(self.bundle, {**self.manifest, "version": version})
                self.refused("bundle version is .*, the lock wants 1")

    def test_shared_header_drift_even_when_pinned(self):
        good = self.manifest["shared_headers"]
        files = good["files"]
        for drift in ({**good, "version": good["version"] + 1},
                      {**good, "files": {**files, "gt_host_guard.h": "0" * 64}},
                      {**good, "files": {"gt_host_guard.h": files["gt_host_guard.h"]}},
                      good["version"]):
            with self.subTest(drift):
                self.manifest["shared_headers"] = drift
                fixture.write_manifest(self.bundle, self.manifest)
                self.refused("shared headers that differ from lock.json")
                if isinstance(drift, dict):
                    self.repin()  # the lock agrees with the bundle, but this checkout does not
                    self.refused("shared headers that differ from shared-headers.json")
                fixture.write_lock(self.lock, {**self.manifest, "shared_headers": good})

    def test_malformed_provenance(self):
        good = self.manifest["provenance"]
        for change in ({"commit": "main"}, {"commit": "1" * 40 + "\n"}, {"dirty": 0},
                       {"repository": "http://github.com/a/b"}, {"extra": ""},
                       {"repository": "https://github.com/a/b\x1b[2J"}):
            with self.subTest(change):
                fixture.write_manifest(self.bundle,
                                       {**self.manifest, "provenance": {**good, **change}})
                self.refused("malformed provenance")
        self.assertIn("not authenticated", guest_apps.describe(self.manifest))

    def test_control_characters_do_not_reach_messages(self):
        def message():
            with self.assertRaises(guest_apps.GuestAppsError) as caught:
                guest_apps.load(self.bundle)
            self.assertNotRegex(str(caught.exception), r"[\x00-\x1f\x7f]")
        for field in ("version", "schema", "toolchain", "shared_headers", "artifacts", "files",
                      "\x1b[2J"):
            fixture.write_manifest(self.bundle, {**self.manifest, field: "\x1b[2J"})
            message()
        fixture.write_manifest(self.bundle, self.manifest)
        (self.bundle / "\x1b[2J").write_text("")
        message()

    def test_hostile_json(self):
        path = self.bundle / "bundle.json"
        good = path.read_text()
        for raw in ("[" * 200000 + "]" * 200000, '{"a":' * 200000 + "1" + "}" * 200000,
                    "", "[]", "\xff", good.replace("{", '{"version": 9, ', 1)):
            path.write_bytes(raw.encode("latin-1"))
            self.refused("JSON|is not an object")
        self.manifest["artifacts"]["network-check"]["type"] = {"nested": []}
        self.repin()
        self.refused("malformed inventory")

    def test_changed_icon_and_notice(self):
        for name in ("icons/network_check_icon.r", "NOTICE.txt"):
            with self.subTest(name):
                path = self.bundle / name
                saved = path.read_bytes()
                path.write_bytes(saved + b" ")
                self.refused(f"{name} does not match its hash")
                changed = json.loads(json.dumps(self.manifest))
                changed["files"][name] = guest_apps.sha(path.read_bytes())
                fixture.write_manifest(self.bundle, changed)
                self.refused("content_sha256 is .* the lock wants")
                path.write_bytes(saved)
                fixture.write_manifest(self.bundle, self.manifest)

    def test_names_outside_the_bundle(self):
        outside = self.tmp / "NetworkCheck.bin"
        shutil.copyfile(self.network, outside)
        for name in ("../NetworkCheck.bin", str(outside), "icons/../NetworkCheck.bin"):
            with self.subTest(program=name):
                self.manifest["artifacts"]["network-check"]["file"] = name
                self.repin()
                self.refused("network-check is in")
        self.manifest["artifacts"]["network-check"]["file"] = "NetworkCheck.bin"
        for key in ("../../etc", "/etc/hosts"):
            for extra in (True, False):  # beside the real programs, then in place of one
                with self.subTest(artifact=key, extra=extra):
                    changed = json.loads(json.dumps(self.manifest))
                    changed["artifacts"][key] = changed["artifacts"]["network-check"]
                    if not extra:
                        del changed["artifacts"]["network-check"]
                    fixture.write_manifest(self.bundle, changed)
                    fixture.write_lock(self.lock, changed)
                    self.refused("bundle programs are")
        for name in ("../NOTICE.txt", "/etc/hosts", "icons/../../x_icon.r"):
            with self.subTest(file=name):
                changed = json.loads(json.dumps(self.manifest))
                changed["files"][name] = "0" * 64
                fixture.write_manifest(self.bundle, changed)
                fixture.write_lock(self.lock, changed)
                self.refused("bundle files are")

    def test_extra_directories(self):
        for name in ("empty", "icons/empty"):
            (self.bundle / name).mkdir()
            self.refused(f"'{name}' is not a regular file")
            (self.bundle / name).rmdir()

    def test_symbolic_link_as_the_bundle(self):
        link = self.tmp / "link"
        link.symlink_to(self.bundle)
        os.environ[guest_apps.BUNDLE_ENV] = f"{link}/"
        with self.assertRaisesRegex(guest_apps.GuestAppsError, "is a symbolic link"):
            guest_apps.resolve()

    def test_symbolic_links(self):
        for name in ("NetworkCheck.bin", "NOTICE.txt", "bundle.json", "icons"):
            with self.subTest(name):
                path, saved = self.bundle / name, self.tmp / "saved"
                path.rename(saved)
                path.symlink_to(saved)  # right bytes, wrong place
                self.refused(f"'{name}' is not a regular file")
                path.unlink()
                saved.rename(path)
        guest_apps.load(self.bundle)

    def test_offline_cache_hit_and_damaged_cache(self):
        with self.assertRaisesRegex(guest_apps.GuestAppsError, "is not cached at") as miss:
            guest_apps.resolve()
        for part in ("git clone https://github.com/example/apps", "git checkout " + "2" * 40,
                     "make guest-tools", "guest_apps.py install out/guest-tools"):
            self.assertIn(part, str(miss.exception))
        cached = guest_apps.install(self.bundle)
        self.assertEqual(cached, self.tmp / "cache" / self.manifest["content_sha256"])
        shutil.rmtree(self.bundle)
        with mock.patch("socket.socket", side_effect=AssertionError("network")), \
                mock.patch("subprocess.Popen", side_effect=AssertionError("subprocess")):
            root, _, contents = guest_apps.resolve()
        self.assertEqual(root, cached)
        self.assertIn("NetworkCheck.bin", contents)
        (cached / "NOTICE.txt").write_text("damaged")
        with self.assertRaisesRegex(guest_apps.GuestAppsError, "NOTICE.txt does not match"):
            guest_apps.resolve()

    def test_printed_repairs_work_in_a_path_with_spaces(self):
        script = self.tmp / "my checkout" / "guest_apps.py"
        with mock.patch.object(guest_apps, "CACHE", self.tmp / "my cache"), \
                mock.patch.object(guest_apps, "SCRIPT", script):
            def message():
                with self.assertRaises(guest_apps.GuestAppsError) as caught:
                    guest_apps.resolve()
                return str(caught.exception)

            def commands(text):
                return [line.strip() for line in text.splitlines() if line.startswith("  ")]

            install = ["python3", str(script), "install", "out/guest-tools"]
            self.assertEqual(shlex.split(commands(message())[-1]), install)
            cached = guest_apps.install(self.bundle)
            for name in (".DS_Store", "icons/.DS_Store"):
                (cached / name).write_text("finder")
            text = message()
            self.assertIn("Finder added a .DS_Store file", text)
            self.assertEqual(len(commands(text)), 1)
            subprocess.run(["sh", "-ec", commands(text)[0]], check=True, timeout=30)
            guest_apps.resolve()
            (cached / "NetworkCheck.bin").write_bytes(b"")
            repair = commands(message())
            self.assertEqual(shlex.split(repair[-1]), install)
            subprocess.run(["sh", "-ec", repair[0]], check=True, timeout=30)
            self.assertIn("is not cached at", message())
            self.assertTrue(self.bundle.is_dir())

    def test_override_must_be_absolute(self):
        spaced = self.tmp / "built apps"
        self.bundle.rename(spaced)
        os.environ[guest_apps.BUNDLE_ENV] = str(spaced)
        self.assertEqual(guest_apps.resolve()[0], spaced)
        for relative in ("built apps", "./x", "~/x"):
            os.environ[guest_apps.BUNDLE_ENV] = relative
            with self.assertRaisesRegex(guest_apps.GuestAppsError, "must be an absolute path"):
                guest_apps.resolve()

    def test_install_repairs_the_cache_but_refuses_a_bad_bundle(self):
        cached = guest_apps.install(self.bundle)
        (cached / "extra").write_text("")
        guest_apps.install(self.bundle)
        guest_apps.load(cached)
        self.assertEqual(list(cached.parent.iterdir()), [cached])
        self.report.write_bytes(b"")
        with self.assertRaises(guest_apps.GuestAppsError):
            guest_apps.install(self.bundle)
        guest_apps.load(cached)

    def test_override_never_falls_back_to_the_cache(self):
        guest_apps.install(self.bundle)
        for bad in (self.tmp / "absent", self.tmp / "cache"):
            os.environ[guest_apps.BUNDLE_ENV] = str(bad)
            with self.assertRaises(guest_apps.GuestAppsError):
                guest_apps.resolve()
        os.environ[guest_apps.BUNDLE_ENV] = str(self.bundle)
        self.assertEqual(guest_apps.resolve()[0], self.bundle)

    def test_stage_replaces_stale_programs(self):
        launcher = self.tmp / "launcher"
        (launcher / "guest-apps").mkdir(parents=True)
        (launcher / "guest-apps" / "stale").write_text("")
        (launcher / "NetworkCheck.bin").write_text("stale")
        (launcher / "SetupGuestTools.bin").write_text("built here")
        os.environ[guest_apps.BUNDLE_ENV] = str(self.bundle)
        guest_apps.stage(launcher)
        guest_apps.load(launcher / "guest-apps")
        self.assertEqual((launcher / "NetworkCheck.bin").read_bytes(), self.network.read_bytes())
        self.assertEqual((launcher / "SetupGuestTools.bin").read_text(), "built here")

    def test_unpinned_and_malformed_locks(self):
        good = json.loads(self.lock.read_text())
        for change, needle in (({"content_sha256": guest_apps.UNPINNED}, "is a placeholder"),
                               ({"content_sha256": "abc"}, "is malformed"),
                               ({"commit": "main"}, "is malformed"),
                               ({"shared_headers": 2}, "is malformed"), ({"extra": 1}, "is malformed")):
            with self.subTest(change):
                self.lock.write_text(json.dumps({**good, **change}))
                self.refused(needle)


class CheckoutTest(unittest.TestCase):
    """The committed data agrees with itself, whichever programs have moved."""

    def test_committed_lock_is_pinned_or_the_placeholder(self):
        try:
            guest_apps.read_lock()
        except guest_apps.GuestAppsError as exc:
            self.assertIn("is a placeholder", str(exc))

    def test_lock_records_the_current_shared_headers(self):
        """Editing a shared header needs a rebuilt bundle, not only a new hash here."""
        self.assertEqual(guest_apps.LOCK.name, "sheepstation-apps-disc.lock.json")
        lock = json.loads(guest_apps.LOCK.read_text())
        self.assertEqual(lock["shared_headers"], guest_apps.local_headers(),
                         "rebuild the bundle in SheepStation-Apps with these headers and pin it")
        sbi = guest_apps.disc_app_pin("sheepbatchimage", lock)
        self.assertEqual(sbi["package_id"], "org.sheepstation.sheepbatchimage")
        self.assertEqual((sbi["file_type"], sbi["creator"]), ("APPL", "SbI1"))

    def test_moved_programs_keep_their_slots_and_are_not_built_here(self):
        spec = importlib.util.spec_from_file_location(
            "make_guest_tools_disc", TOOLS / "core/make-guest-tools-disc.py")
        disc = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(disc)
        cmake = (TOOLS / "guest-tools-launcher/CMakeLists.txt").read_text()
        targets = set(re.findall(r"^add_(?:guest_tool|application)\((\w+)", cmake, re.M))
        self.assertIn("SetupGuestTools", targets)
        forks = disc.release_forks()
        for key, (program, icon) in guest_apps.APPS.items():
            self.assertEqual(disc.ARTIFACT_FILENAMES[key], f"{program}.bin")
            self.assertIn(key, forks)
            self.assertNotIn(program, targets)
            # Every moved program except Open Start Page has a wizard icon.
            if key != "open-start-page":
                self.assertRegex(cmake, rf"wizard_icon\(\d+ {key} {icon}\)")


if __name__ == "__main__":
    unittest.main()
