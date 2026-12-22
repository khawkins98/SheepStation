#!/usr/bin/env python3
"""Offline/direct-launch contracts for ``ss-slot-boot.sh``'s three display surfaces.

There are THREE, and they must stay distinguishable (#1701):

* ``--gui``          -- window, VNC keys STRIPPED. A capture client cannot attach.
* ``--gui-with-vnc`` -- window requested AND VNC kept, with the per-slot 5900+SLOT port,
  so the documented headless recipe stays runnable while a human watches it.
* neither            -- the plain run: the template's VNC keys are kept and the port
  is assigned.

Why all three are pinned here rather than just the new one: the new mode was added by
widening the `--gui` branch, and the cheapest way for it to go wrong later is for one
mode's rewrite to leak into another's prefs. Each test therefore asserts what its mode
does AND what it leaves alone.

NOT COVERED BY THESE TESTS: whether an SDL window and the VNC server actually coexist at
runtime. These are prefs-file contracts against a fake emulator; nothing here boots.
"""

import os
import subprocess
import tempfile
import unittest
from pathlib import Path


TOOLS = Path(__file__).resolve().parents[1]
SLOT_BOOT = TOOLS / "core/ss-slot-boot.sh"


class SlotPrefsHarness:
    """Launches ss-slot-boot.sh against a fake emulator and returns the run-local prefs.

    Shared by every surface's case class so the three contracts are measured through one
    code path; a mixin rather than a base TestCase so the cases do not inherit each
    other's tests.
    """

    def _run(self, root: Path, template: Path, *, gui: bool = False,
             gui_with_vnc: bool = False, env: dict | None = None) -> str:
        emulator = root / "fake-emulator"
        emulator.write_text(
            "#!/bin/bash\n"
            "echo 'PowerPC CPU emulator by gui-fixture'\n",
            encoding="utf-8",
        )
        emulator.chmod(0o755)
        command = [str(SLOT_BOOT), "--slot", "0", "--timeout", "0",
                   "--binary", str(emulator), "--prefs", str(template)]
        if gui:
            command.append("--gui")
        if gui_with_vnc:
            command.append("--gui-with-vnc")
        result = subprocess.run(
            command, text=True, capture_output=True, check=True,
            env={**os.environ, "NS_SLOTS_ROOT": str(root / "slots"), "NS_HOST_EXCLUSIVE_ROOT": str(root / "slots") + "-hostx", **(env or {})}, timeout=120,
        )
        fields = dict(part.split("=", 1) for part in
                      result.stdout.strip().splitlines()[-1].split())
        return (Path(fields["RUNDIR"]) / "prefs").read_text(encoding="utf-8")



class SlotSoundCase(SlotPrefsHarness, unittest.TestCase):
    """NS_E2E_SOUND=1 is the only way a template run gets guest audio (2026-09-29)."""

    TEMPLATE = "machine newworld\nscreen win/640/480\nnosound true\n"

    def _prefs(self, env):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            template = root / "e2e.prefs"
            template.write_text(self.TEMPLATE, encoding="utf-8")
            clean = {k: v for k, v in os.environ.items() if k != "NS_E2E_SOUND"}
            os_env_backup = dict(os.environ)
            try:
                os.environ.clear(); os.environ.update(clean)
                return self._run(root, template, env=env)
            finally:
                os.environ.clear(); os.environ.update(os_env_backup)

    def test_default_run_stays_silent(self):
        prefs = self._prefs({})
        self.assertIn("nosound true", prefs)
        self.assertNotIn("nosound false", prefs)

    def test_opt_in_turns_sound_on_and_changes_nothing_else(self):
        prefs = self._prefs({"NS_E2E_SOUND": "1"})
        self.assertIn("nosound false", prefs)
        self.assertNotIn("nosound true", prefs)
        self.assertIn("screen win/640/480", prefs)
        self.assertIn("machine newworld", prefs)

    def test_only_an_exact_1_arms_it(self):
        for value in ("yes", "true", "0", ""):
            prefs = self._prefs({"NS_E2E_SOUND": value})
            self.assertIn("nosound true", prefs, value)


class SlotGuiCase(SlotPrefsHarness, unittest.TestCase):
    """The two pre-existing surfaces: ``--gui`` (strips) and plain (keeps, allocates)."""

    def test_gui_removes_only_template_vnc_preferences(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            template = root / "vnc.prefs"
            template.write_text(
                "machine newworld\n"
                "screen win/640/480\n"
                "vncserver true\n"
                "vncport 5999\n"
                "nosound true\n",
                encoding="utf-8",
            )
            prefs = self._run(root, template, gui=True)
            self.assertNotIn("vncserver", prefs)
            self.assertNotIn("vncport", prefs)
            self.assertIn("screen win/640/480", prefs)
            self.assertIn("nosound true", prefs)

    def test_headless_template_keeps_vnc_and_gets_slot_port(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            template = root / "vnc.prefs"
            template.write_text("vncserver true\nvncport 5999\n", encoding="utf-8")
            prefs = self._run(root, template, gui=False)
            self.assertIn("vncserver true", prefs)
            self.assertIn("vncport 5900", prefs)
            self.assertNotIn("vncport 5999", prefs)

    def test_headless_template_with_no_vncport_line_still_gets_one(self):
        """#1046: a template that enables VNC but never states a port (the shape
        run_uidump_live_items.py generates) must still resolve to the per-slot port -- the
        wrapper's rewrite is keyed on `vncserver true` alone, not on an existing `vncport` line."""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            template = root / "vnc.prefs"
            template.write_text(
                "rom /Users/Shared/macemu/2001-12-19 - Mac OS ROM 9.0.1.rom\n"
                "cdrom /Users/Shared/macemu/Apple Mac OS 9.2.1/macos_921_ppc.iso\n"
                "bootdriver -62\nramsize 268435456\nnogui true\nvncserver true\nmachine newworld\n",
                encoding="utf-8",
            )
            prefs = self._run(root, template, gui=False)
            self.assertIn("vncserver true", prefs)
            self.assertIn("vncport 5900", prefs)


class SlotGuiWithVncCase(SlotPrefsHarness, unittest.TestCase):
    """#1701: the third surface -- a window that does NOT cost you the capture client.

    The bug this pins: `--gui` strips vncserver/vncport, and ss-visual-capture.py requires
    them, so "watch the boot" and "run the documented VM-on recipe" were mutually exclusive
    and nothing said so.
    """

    RECIPE_TEMPLATE = (
        # The shape of prefs-templates/visual-park-v0227.prefs: the park arm plus one
        # added key, `vncserver true`, and deliberately no screen/depth/sound lines.
        "rom /Users/Shared/macemu/2001-12-19 - Mac OS ROM 9.0.1.rom\n"
        "nocdrom true\n"
        "bootdriver -62\n"
        "ramsize 268435456\n"
        "nogui true\n"
        "vncserver true\n"
        "machine newworld\n"
    )

    def test_gui_with_vnc_keeps_the_server_and_takes_the_slot_port(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            template = root / "recipe.prefs"
            template.write_text(self.RECIPE_TEMPLATE, encoding="utf-8")
            prefs = self._run(root, template, gui_with_vnc=True)
            self.assertIn("vncserver true", prefs)
            self.assertIn("vncport 5900", prefs)

    def test_gui_with_vnc_enables_vnc_even_if_the_template_did_not(self):
        """A window with no listener would silently defeat the capture client that this
        mode exists to keep alive, so the key is rewritten rather than trusted."""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            template = root / "novnc.prefs"
            template.write_text("machine newworld\nvncserver false\n", encoding="utf-8")
            prefs = self._run(root, template, gui_with_vnc=True)
            self.assertIn("vncserver true", prefs)
            self.assertNotIn("vncserver false", prefs)
            self.assertIn("vncport 5900", prefs)

    def test_gui_with_vnc_is_otherwise_the_plain_arm(self):
        """The mode changes the SURFACE, not the experiment: no screen/displaycolordepth/
        hardcursor/nosound delta against a plain headless run of the same template. Line
        ORDER may differ (the vncserver key is rewritten at the end), so compare as a set."""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            template = root / "recipe.prefs"
            template.write_text(self.RECIPE_TEMPLATE, encoding="utf-8")
            watched = self._run(root, template, gui_with_vnc=True)
            plain = self._run(root, template)
            self.assertEqual(sorted(watched.split("\n")), sorted(plain.split("\n")))
            for key in ("screen win/1024/768", "displaycolordepth", "hardcursor"):
                self.assertNotIn(key, watched)

    def test_gui_still_strips_when_the_new_mode_exists(self):
        """The two modes must not converge: --gui's documented contract is unchanged."""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            template = root / "recipe.prefs"
            template.write_text(self.RECIPE_TEMPLATE, encoding="utf-8")
            stripped = self._run(root, template, gui=True)
            self.assertNotIn("vncserver", stripped)
            self.assertNotIn("vncport", stripped)
            kept = self._run(root, template, gui_with_vnc=True)
            self.assertIn("vncserver true", kept)


if __name__ == "__main__":
    unittest.main()
