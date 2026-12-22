#!/usr/bin/env python3
"""Offline contracts for ss-visual-capture.py: region-scoped frame hashing (#1298)
and evidence-directory retention (#1349).

RegionHashTest uses REAL captured frames: the menu-bar clock advances once a
minute, and a drawn stand-in would only prove the masker masks what the test
itself drew. Only that class skips when its uncommitted host-local frame corpus
is absent. RectParsingTest, RetainRunFilesTest and InterpreterSelectionTest use
invalid inputs, temporary files or owned subprocesses and run offline without
captured frames, an emulator, or guest assets. RunIdentityTest and PinOwnRunTest
cover run identity (#1936) the same way: a temporary slots root, a fake wrapper
process tree or a synthetic process table, and no emulator.
"""
import hashlib
import importlib.util
import os
import pathlib
import subprocess
import sys
import json
import shutil
from pathlib import Path
import tempfile
import time
import types
import unittest

HERE = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
TOOL = os.path.join(HERE, "core/ss-visual-capture.py")

# HANG BOUND, not an assertion: only turns a stuck child or fixture into a failure
# instead of a hung suite. No test here claims anything runs fast. (The pin-timeout
# test below is the one real timing claim and has its own explicit bounds.)
HANG_S = 60
if HERE not in sys.path:
    sys.path.insert(0, HERE)
from sheeplib.dumps import dumps_root  # noqa: E402
# Retained evidence under the developer dumps root (#3646); absent elsewhere -> SKIP.
FRAMES = str(dumps_root() / "i1298-evidence-20260911")

# Menu-bar clock at 640x480. Wider and taller than the measured 8x9 drift box
# (514,5)-(522,14) so a longer time string ("12:58 PM") stays inside it.
CLOCK_RECT = (500, 0, 140, 20)


def load_tool():
    spec = importlib.util.spec_from_file_location("ss_visual_capture", TOOL)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def frame(name):
    with open(os.path.join(FRAMES, name), "rb") as fh:
        return fh.read()


@unittest.skipUnless(os.path.isdir(FRAMES), f"host-local frame corpus absent: {FRAMES} "
                     f"(dumps root {dumps_root()}; set NS_DUMPS_DIR or [dirs] dumps in "
                     "~/.config/sheep/assets.toml)")
class RegionHashTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tool = load_tool()

    def region(self, name, rects=(CLOCK_RECT,)):
        return self.tool.hash_frame(frame(name), list(rects))

    def test_clock_mask_converges_two_finder_frames(self):
        """Two frames of ONE settled desktop, four minutes apart."""
        a, b = self.region("armA-finder.png"), self.region("armA-late.png")
        self.assertNotEqual(a["sha256"], b["sha256"],
                            "premise gone: the whole-file hashes no longer differ")
        self.assertEqual(a["region_sha256"], b["region_sha256"])

    def test_clock_mask_still_discriminates_bomb_from_welcome(self):
        """ANTI-GAMING control: the mask must not blind the hash to real content."""
        bomb, welcome = self.region("armG-t20.png"), self.region("armE-t20.png")
        self.assertNotEqual(bomb["region_sha256"], welcome["region_sha256"])

    def test_hashed_pixel_fraction_is_recorded_and_large(self):
        record = self.region("armA-finder.png")
        self.assertEqual(record["region_exclude_rects"], [list(CLOCK_RECT)])
        self.assertEqual(record["region_frame_pixels"], 640 * 480)
        self.assertEqual(record["region_excluded_pixels"], 140 * 20)
        self.assertAlmostEqual(record["region_hashed_pixel_fraction"],
                               (640 * 480 - 140 * 20) / (640 * 480), places=6)
        self.assertEqual(record["changed_basis"], "region_sha256")

    def test_overlapping_rects_count_the_union_once(self):
        record = self.region("armA-finder.png",
                             rects=[(0, 0, 100, 100), (50, 50, 100, 100)])
        self.assertEqual(record["region_excluded_pixels"], 100 * 100 * 2 - 50 * 50)

    def test_rects_are_clipped_to_the_frame(self):
        record = self.region("armA-finder.png", rects=[(600, 460, 999, 999)])
        self.assertEqual(record["region_excluded_pixels"], 40 * 20)

    def test_no_rect_is_the_unchanged_whole_file_sha256(self):
        blob = frame("armA-finder.png")
        record = self.tool.hash_frame(blob, [])
        self.assertEqual(record, {"sha256": hashlib.sha256(blob).hexdigest()})

    def test_masked_hash_differs_from_unmasked_hash(self):
        """The mask must actually change what is hashed, not silently no-op."""
        record = self.region("armA-finder.png")
        self.assertNotEqual(record["region_sha256"], record["sha256"])
        unmasked = self.tool.region_digest(frame("armA-finder.png"), [])
        self.assertNotEqual(record["region_sha256"], unmasked["region_sha256"])
        self.assertEqual(unmasked["region_hashed_pixel_fraction"], 1.0)


class RectParsingTest(unittest.TestCase):
    """No frames needed: argument validation must hold on any host."""

    @classmethod
    def setUpClass(cls):
        cls.tool = load_tool()

    def test_parses_four_integers(self):
        self.assertEqual(self.tool.parse_rect(" 500, 0 ,140,20 "), (500, 0, 140, 20))

    def test_rejects_malformed(self):
        import argparse
        for bad in ["500,0,140", "a,b,c,d", "500,0,140,20,3", "-1,0,10,10", "0,0,0,10"]:
            with self.subTest(bad=bad), self.assertRaises(argparse.ArgumentTypeError):
                self.tool.parse_rect(bad)

    def test_rejects_non_png(self):
        with self.assertRaises(self.tool.PngDecodeError):
            self.tool.region_digest(b"not a png at all", [(0, 0, 1, 1)])


class RetainRunFilesTest(unittest.TestCase):
    """`--out` must contain the MEASUREMENT, not only the pictures (#1349).

    boot.log lives in the slot run directory, which README-slots prunes after 60
    minutes, and it holds every census line, witness count and [NW-VM-SHADOW]
    receipt a write-up quotes. An agent nearly shipped an evidence directory of
    PNGs and a manifest with the measurement left behind in a temporary dir.
    """

    @classmethod
    def setUpClass(cls):
        cls.tool = load_tool()

    def test_copies_the_run_records_and_reports_what_it_got(self):
        with tempfile.TemporaryDirectory() as tmp:
            rundir = os.path.join(tmp, "rundir")
            out = os.path.join(tmp, "out")
            os.makedirs(rundir)
            os.makedirs(out)
            for name, body in (("boot.log", "[NW-VM-SHADOW] INSTALLED\n"),
                               ("launch", "rom_md5=deadbeef\n"),
                               ("prefs", "vncserver true\n")):
                with open(os.path.join(rundir, name), "w") as fh:
                    fh.write(body)
            records = self.tool.retain_run_files(pathlib.Path(rundir),
                                                 pathlib.Path(out))
            status = {r["name"]: r["status"] for r in records}
            self.assertEqual(status["boot.log"], "copied")
            self.assertEqual(status["launch"], "copied")
            self.assertEqual(status["prefs"], "copied")
            # Absent is a first-class, honest outcome: jit_diag.log is created
            # lazily by the JIT and `verdict` only exists when one was adjudicated.
            self.assertEqual(status["jit_diag.log"], "absent")
            self.assertEqual(status["verdict"], "absent")
            self.assertEqual(status["host-conditions"], "absent")
            with open(os.path.join(out, "boot.log")) as fh:
                self.assertIn("[NW-VM-SHADOW]", fh.read())
            self.assertEqual([r["bytes"] for r in records if r["name"] == "boot.log"],
                             [os.path.getsize(os.path.join(rundir, "boot.log"))])

    def test_host_conditions_are_retained_with_the_run(self):
        """#1608: throttling changed outcomes, so the snapshot must travel with them."""
        with tempfile.TemporaryDirectory() as tmp:
            rundir = os.path.join(tmp, "rundir")
            out = os.path.join(tmp, "out")
            os.makedirs(rundir)
            os.makedirs(out)
            body = "[before]\nlow_power_mode=1\n[after]\nlow_power_mode=1\n"
            with open(os.path.join(rundir, "host-conditions"), "w") as fh:
                fh.write(body)
            records = self.tool.retain_run_files(pathlib.Path(rundir),
                                                 pathlib.Path(out))
            status = {r["name"]: r["status"] for r in records}
            self.assertEqual(status["host-conditions"], "copied")
            with open(os.path.join(out, "host-conditions")) as fh:
                self.assertEqual(fh.read(), body)

    def test_retains_matched_crash_reports_and_records_absence(self):
        """#1608: the wrapper's crash-report-<pid>.ips is evidence too."""
        with tempfile.TemporaryDirectory() as tmp:
            rundir = os.path.join(tmp, "rundir")
            out = os.path.join(tmp, "out")
            os.makedirs(rundir)
            os.makedirs(out)
            records = self.tool.retain_run_files(pathlib.Path(rundir), pathlib.Path(out))
            crash = [r for r in records if "crash-report" in r["name"]]
            self.assertEqual([(r["name"], r["status"]) for r in crash],
                             [("crash-report-*.ips", "absent")])
            with open(os.path.join(rundir, "crash-report-4242.ips"), "w") as fh:
                fh.write('{"app_name":"SheepShaver"}\n{"pid" : 4242}\n')
            records = self.tool.retain_run_files(pathlib.Path(rundir), pathlib.Path(out))
            status = {r["name"]: r["status"] for r in records}
            self.assertEqual(status.get("crash-report-4242.ips"), "copied")
            self.assertNotIn("crash-report-*.ips", status)
            with open(os.path.join(out, "crash-report-4242.ips")) as fh:
                self.assertIn('"pid" : 4242', fh.read())

    def test_out_inside_the_rundir_does_not_truncate_the_log(self):
        """copy2 onto itself would empty the one file that IS the measurement."""
        with tempfile.TemporaryDirectory() as rundir:
            with open(os.path.join(rundir, "boot.log"), "w") as fh:
                fh.write("census rows\n")
            records = self.tool.retain_run_files(pathlib.Path(rundir),
                                                 pathlib.Path(rundir))
            status = {r["name"]: r["status"] for r in records}
            self.assertEqual(status["boot.log"], "same-path")
            with open(os.path.join(rundir, "boot.log")) as fh:
                self.assertEqual(fh.read(), "census rows\n")

    def test_boot_log_is_the_first_thing_retained(self):
        """Order is documentation: the log is the measurement, the rest is context."""
        self.assertEqual(self.tool.RETAINED_RUN_FILES[0], "boot.log")

    def test_a_copy_failure_is_recorded_not_raised(self):
        """A finished run must never be lost to a retention error."""
        with tempfile.TemporaryDirectory() as tmp:
            rundir = os.path.join(tmp, "rundir")
            os.makedirs(rundir)
            # A directory named boot.log: shutil.copy2 raises, retention must not.
            os.makedirs(os.path.join(rundir, "boot.log"))
            records = self.tool.retain_run_files(pathlib.Path(rundir),
                                                 pathlib.Path(tmp))
            boot = [r for r in records if r["name"] == "boot.log"][0]
            # `is_file()` is False for a directory, so this particular shape lands
            # in `absent`; what matters is that nothing propagated.
            self.assertIn(boot["status"], ("absent", "error"))

    def test_the_flag_that_declines_retention_exists_and_is_opt_in(self):
        result = subprocess.run(
            [sys.executable, TOOL, "--help"], text=True, capture_output=True,
            check=True, timeout=120)
        self.assertIn("--no-retain-logs", result.stdout)
        # argparse rewraps, so match a fragment that survives any wrap width.
        self.assertIn("measurement (#1349)", result.stdout)


class EnvFileTest(unittest.TestCase):
    """#1608: zsh does not word-split an unquoted `$E`, so a string of `--env` pairs
    reached argparse as ONE token and failed with a bare "unrecognized arguments"."""

    @classmethod
    def setUpClass(cls):
        cls.tool = load_tool()

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="visual-env-")
        self.addCleanup(self.temp.cleanup)
        self.root = pathlib.Path(self.temp.name)

    def write(self, body):
        path = self.root / "arm.env"
        path.write_text(body, encoding="utf-8")
        return path

    def run_tool(self, *args):
        out = self.root / "out"
        return out, subprocess.run(
            [sys.executable, TOOL, "--label", "x", "--profile", "p", "--prefs", "q",
             "--out", str(out), *args],
            text=True, capture_output=True, timeout=HANG_S)

    def test_pairs_are_read_verbatim_with_comments_and_blanks_ignored(self):
        path = self.write("# arm B\n\nNS_TIME_SCALE=4\n  NS_M18_ATA_IMAGE=/Users/Shared/My Disk.dsk  \n"
                          "NS_EMPTY=\nNS_EQ=a=b\n")
        self.assertEqual(self.tool.parse_env_file(path),
                         ["NS_TIME_SCALE=4", "NS_M18_ATA_IMAGE=/Users/Shared/My Disk.dsk",
                          "NS_EMPTY=", "NS_EQ=a=b"])

    def test_a_malformed_line_is_refused_with_its_line_number(self):
        path = self.write("NS_OK=1\nnot a pair\n")
        with self.assertRaisesRegex(ValueError, r"arm\.env:2: expected KEY=VALUE"):
            self.tool.parse_env_file(path)

    def test_file_pairs_precede_cli_pairs_one_flag_each(self):
        cmd = self.tool.boot_command(pathlib.Path("/r"), "prof", 30,
                                     ["NS_A=file", "NS_B=has space", "NS_A=cli"],
                                     pathlib.Path("/p"), "lab", ["--exclusive"])
        env_values = [cmd[i + 1] for i, tok in enumerate(cmd) if tok == "--env"]
        self.assertEqual(env_values, ["NS_A=file", "NS_B=has space", "NS_A=cli"])
        self.assertEqual(cmd[-5:], ["--prefs", "/p", "--label", "lab", "--exclusive"])

    def test_gui_relays_gui_with_vnc_before_the_passthrough_separator(self):
        """#1701: the watchable mode must keep the VNC keys this tool's client needs, and
        must reach sheep as a DECLARED flag -- after the `--` it would be a passthrough
        positional, whose handling is not this tool's to assume."""
        cmd = self.tool.boot_command(pathlib.Path("/r"), "prof", 30, [],
                                     pathlib.Path("/p"), "lab", [], gui=True)
        self.assertIn("--gui-with-vnc", cmd)
        self.assertNotIn("--gui", cmd, "plain --gui strips vncserver: the capture would blind")
        self.assertLess(cmd.index("--gui-with-vnc"), cmd.index("--"))

    def test_no_gui_flag_leaves_the_argv_untouched(self):
        plain = self.tool.boot_command(pathlib.Path("/r"), "prof", 30, [],
                                       pathlib.Path("/p"), "lab", [])
        self.assertNotIn("--gui-with-vnc", plain)

    def test_the_cli_refuses_a_malformed_env_file_before_any_side_effect(self):
        out, proc = self.run_tool("--env-file", str(self.write("oops\n")))
        self.assertEqual(proc.returncode, 2)
        self.assertIn("--env-file:", proc.stderr)
        self.assertFalse(out.exists(), "refusal must precede creating --out")

    def test_pin_timeout_must_be_finite_positive_and_bounded(self):
        for value in ("0", "-1", "nan", "inf", "7261"):
            with self.subTest(value=value):
                out, proc = self.run_tool("--pin-timeout", value)
                self.assertEqual(proc.returncode, 2)
                self.assertIn("pin timeout must be finite", proc.stderr)
                self.assertFalse(out.exists())

    def test_one_env_holding_two_pairs_is_refused(self):
        """sheep relays each --env as ONE --setenv, so this used to set NS_A='1 NS_B=2'."""
        out, proc = self.run_tool("--env", "NS_A=1 NS_B=2")
        self.assertEqual(proc.returncode, 2)
        self.assertIn("holds more than one KEY=VALUE pair", proc.stderr)
        self.assertFalse(out.exists())

    def test_a_value_with_a_plain_space_is_still_accepted_by_validation(self):
        """Control for the refusal above: a spaced path is one pair, not two."""
        self.assertIsNone(self.tool.EMBEDDED_PAIR.search("/Users/Shared/My Disk.dsk"))

    def test_the_unsplit_zsh_word_gets_a_hint(self):
        _, proc = self.run_tool("--env NS_A=1 --env NS_B=2")
        self.assertEqual(proc.returncode, 2)
        self.assertIn("unrecognized arguments", proc.stderr)
        self.assertIn("hint: the single argument", proc.stderr)
        self.assertIn("use --env-file FILE", proc.stderr)

    def test_an_unrelated_unrecognized_argument_gets_no_hint(self):
        _, proc = self.run_tool("--bogus")
        self.assertEqual(proc.returncode, 2)
        self.assertIn("unrecognized arguments", proc.stderr)
        self.assertNotIn("hint:", proc.stderr)


class InterpreterSelectionTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="visual-python-")
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name).resolve()
        # Use the actual tool bytes in an isolated empty repository shape.
        # Even a broken handoff cannot find a real launcher/guest here.
        self.tool = self.root / "repo/SheepShaver/tools/ss-visual-capture.py"
        self.tool.parent.mkdir(parents=True)
        shutil.copyfile(TOOL, self.tool)
        self.out = self.root / "must not exist"
        self.marker = self.root / "selected.json"
        self.args = ["--label", "label with spaces", "--profile", "unused",
                     "--prefs", "prefs with spaces", "--out", str(self.out),
                     "--boot-arg=--venv-python", "--env", "LITERAL=a b"]

    def run_tool(self, extra):
        return subprocess.run([sys.executable, str(self.tool), *self.args, *extra],
                              capture_output=True, text=True, timeout=HANG_S)

    def interpreter(self, body):
        path = self.root / "selected python"
        path.write_text("#!" + sys.executable + "\n" + body)
        path.chmod(0o755)
        return path

    def test_handoff_preserves_arguments_and_selected_exit(self):
        selected = self.interpreter(
            "import json,sys\nfrom pathlib import Path\n"
            f"Path({str(self.marker)!r}).write_text(json.dumps(sys.argv[1:]))\n"
            "sys.exit(23)\n")
        result = self.run_tool(["--venv-python", str(selected)])
        self.assertEqual(result.returncode, 23, result.stderr)
        self.assertEqual(json.loads(self.marker.read_text()),
                         [str(self.tool.resolve()), *self.args])
        self.assertFalse(self.out.exists(), "handoff must precede output creation")

    def test_repeated_equals_and_abbreviated_selectors_are_removed(self):
        selected = self.interpreter(
            "import json,sys\nfrom pathlib import Path\n"
            f"Path({str(self.marker)!r}).write_text(json.dumps(sys.argv[1:]))\n")
        result = self.run_tool(["--venv-python=/missing/first", "--venv-p", str(selected)])
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(self.marker.read_text()), [str(self.tool.resolve()), *self.args])
        self.assertFalse(self.out.exists())

    def test_unusable_interpreter_fails_before_side_effects(self):
        not_executable = self.root / "not executable"
        not_executable.write_text("unused")
        for selected in ("", str(self.root / "missing"), str(not_executable)):
            with self.subTest(selected=selected):
                result = self.run_tool(["--venv-python=" + selected])
                self.assertEqual(result.returncode, 2, result.stderr)
                self.assertIn("--venv-python", result.stderr)
                self.assertFalse(self.out.exists())

    def test_selected_python_failure_is_not_reclassified(self):
        selected = self.interpreter("import nonexistent_visual_fixture_dependency\n")
        result = self.run_tool(["--venv-python", str(selected)])
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("ModuleNotFoundError", result.stderr)
        self.assertNotIn("cannot execute --venv-python", result.stderr)
        self.assertFalse(self.out.exists())

    def test_real_venv_symlink_keeps_its_environment(self):
        venv = self.root / "actual venv"
        subprocess.run([sys.executable, "-m", "venv", "--without-pip", "--symlinks", str(venv)],
                       check=True, capture_output=True, text=True, timeout=HANG_S)
        selected = venv / "bin/python"
        self.assertTrue(selected.is_symlink())
        self.assertTrue(os.path.samefile(selected, sys.executable))
        # If a mutant flattens the venv path, stop the copied tool before any
        # profile/launcher subprocess. The good handoff exits in the owned hook.
        self.args += ["--schedule", "not-a-number-fixture-guard"]
        sites = list((venv / "lib").glob("python*/site-packages"))
        self.assertEqual(len(sites), 1)
        # This owned startup hook is the no-boot boundary: observe the actual
        # selected Python environment, then exit before capture can start.
        (sites[0] / "visual_fixture_startup.py").write_text(
            "import json,os,sys\nfrom pathlib import Path\n"
            f"Path({str(self.marker)!r}).write_text(json.dumps({{'prefix':sys.prefix,'argv':sys.argv}}))\n"
            "os._exit(29)\n")
        (sites[0] / "visual-fixture.pth").write_text("import visual_fixture_startup\n")
        result = self.run_tool(["--venv-python", str(selected)])
        self.assertEqual(result.returncode, 29, result.stderr)
        receipt = json.loads(self.marker.read_text())
        self.assertEqual(receipt["prefix"], str(venv))
        self.assertEqual(receipt["argv"], [str(self.tool.resolve()), *self.args])
        self.assertFalse(self.out.exists())


# A stand-in slot wrapper for RunIdentityTest. It does what ss-slot-boot.sh does that
# the capture's run identity depends on, in the same order: mkdir the run dir
# `<slot>/runs/<stamp>.<own pid>`, write the slot lease (label, wrapper_pid, start,
# rundir), write the per-run `launch` and `prefs`, append emu_pid, and on release
# append exit_status. It is started through a relay process, so the wrapper is a
# DESCENDANT of the process the capture launched, as under the real `sheep boot`.
FAKE_WRAPPER = r"""
import os, sys, time, subprocess
from pathlib import Path
root, slot, label = Path(sys.argv[1]), sys.argv[2], sys.argv[3]
hold, delay = (float(v) for v in sys.argv[4:6])
# An optional rollover SIGNAL path, not a delay: the capture side touches it at a
# chosen point in its own loop, so the rollover is ordered against the frames
# rather than raced against them on the wall clock.
rollover = sys.argv[6]
time.sleep(delay)
slotdir = root / f"slot{slot}"
run = slotdir / "runs" / (time.strftime("%Y%m%d-%H%M%S") + f".{os.getpid()}")
run.mkdir(parents=True)
lease = slotdir / "lease"
lease.write_text(f"dry_run=0\nslot={slot}\nlabel={label}\nwrapper_pid={os.getpid()}\n"
                 f"start={int(time.time())}\nrundir={run}\nbinary=/bin/echo\n")
(run / "launch").write_text(f"label={label}\nboot_sig=feedfacecafe\n")
(run / "prefs").write_text("vncserver true\nvncport 1\n")
(run / "boot.log").write_text(f"fresh boot {run.name}\n")
emu = subprocess.Popen([sys.executable, "-c", "import time; time.sleep(60)"])
with lease.open("a") as fh:
    fh.write(f"emu_pid={emu.pid}\n")
if rollover:
    # A successor takes the slot while THIS wrapper is still running: the lease now
    # names a different wrapper and run dir, the same label, and a later start.
    go = Path(rollover)
    deadline = time.monotonic() + 60
    while not go.exists():
        if time.monotonic() >= deadline:
            raise RuntimeError("capture never signalled the fixture rollover")
        time.sleep(0.01)
    succ = slotdir / "runs" / "20990101-000000.4242"
    succ.mkdir()
    (succ / "launch").write_text(f"label={label}\n")
    (succ / "boot.log").write_text("successor boot\n")
    lease.write_text(f"dry_run=0\nslot={slot}\nlabel={label}\nwrapper_pid=4242\n"
                     f"start={int(time.time()) + 1}\nrundir={succ}\n")
    Path(rollover + ".done").touch()
if len(sys.argv) > 7:
    # An explicit capture-side release orders wrapper exit without a sleep race.
    finish = Path(sys.argv[7])
    deadline = time.monotonic() + 60
    while not finish.exists():
        if time.monotonic() >= deadline:
            raise RuntimeError("capture never released fixture wrapper")
        time.sleep(0.01)
else:
    time.sleep(hold)
emu.terminate()
emu.wait()
if not rollover:
    with lease.open("a") as fh:
        fh.write(f"exit_status=0\nend={int(time.time())}\n")
"""

FAKE_RELAY = r"""
import subprocess, sys
sys.exit(subprocess.run([sys.executable, *sys.argv[1:]]).returncode)
"""


class _FakeVnc:
    """Stand-in for sse2e.vnc.Vnc: writes a distinct fake frame, opens no socket."""
    count = 0
    on_capture = None       # optional hook(capture_number): runs INSIDE a capture

    def __init__(self, port):
        self.port = port

    def capture(self, path):
        _FakeVnc.count += 1
        if _FakeVnc.on_capture is not None:
            _FakeVnc.on_capture(_FakeVnc.count)
        Path(path).write_bytes(b"fake-frame-%d" % _FakeVnc.count)

    def close(self, shutdown_reactor=True):
        pass


class RunIdentityTest(unittest.TestCase):
    """The capture binds to the run IT launched, never to a run that merely shares
    its --label (#1936).

    Before this, the tool globbed every slot's runs/*/launch for `label=<label>`.
    Two stale same-label dirs refused a healthy run (#1760 Q1b: a 900 s run with no
    frames). ONE stale same-label dir that already existed before our wrapper
    published was returned at once (#1882 phase 2d V: another agent's older run
    dir). These tests drive the real main() against a temporary slots root and a
    real process tree (relay -> fake wrapper). Only the VNC client and the verdict
    subprocess are stubbed. No emulator, no socket, no /tmp/ss-slots.
    """

    LABEL = "vmon-finder"

    def setUp(self):
        self.tool = load_tool()
        self.tmp = Path(tempfile.mkdtemp(prefix="ss-visual-identity-"))
        self.root = self.tmp / "slots"
        self.root.mkdir()
        self.out = self.tmp / "out"
        self.prefs = self.tmp / "template.prefs"
        self.prefs.write_text("vncserver true\n")
        (self.tmp / "wrapper.py").write_text(FAKE_WRAPPER)
        (self.tmp / "relay.py").write_text(FAKE_RELAY)
        self.tool.SLOTS_ROOT = self.root
        self.tool.resolved_profile_keys = lambda repo, profile: {}
        self.verdict_calls = []
        self.tool.screen_verdict = lambda *a, **k: self.verdict_calls.append(a) or 0
        self._saved_modules = {k: sys.modules.get(k) for k in ("sse2e", "sse2e.vnc", "sse2e.session")}
        self._saved_path = list(sys.path)
        pkg = types.ModuleType("sse2e")
        pkg.__path__ = []
        vnc = types.ModuleType("sse2e.vnc")
        vnc.Vnc = _FakeVnc
        pkg.vnc = vnc
        session_mod = types.ModuleType("sse2e.session")
        session_mod.resolve_console_transport = lambda **_kwargs: "vnc"
        session_mod.open_console_for_log = (
            lambda *_args, legacy_port=None, **_kwargs: _FakeVnc(legacy_port)
        )
        pkg.session = session_mod
        sys.modules["sse2e"] = pkg
        sys.modules["sse2e.vnc"] = vnc
        sys.modules["sse2e.session"] = session_mod
        self._saved_env = os.environ.pop("NS_SLOTS_ROOT", None)
        self.foreign = []
        _FakeVnc.count, _FakeVnc.on_capture = 0, None

    def tearDown(self):
        _FakeVnc.on_capture = None
        for proc in self.foreign:
            proc.kill()
            proc.wait(timeout=30)
        for name, module in self._saved_modules.items():
            if module is None:
                sys.modules.pop(name, None)
            else:
                sys.modules[name] = module
        sys.path[:] = self._saved_path
        if self._saved_env is not None:
            os.environ["NS_SLOTS_ROOT"] = self._saved_env
        shutil.rmtree(self.tmp, ignore_errors=True)

    def stale_run(self, slot, name):
        run = self.root / f"slot{slot}" / "runs" / name
        run.mkdir(parents=True)
        (run / "launch").write_text(f"label={self.LABEL}\nboot_sig=0ldrun000000\n")
        (run / "prefs").write_text("vncserver true\nvncport 5999\n")
        (run / "boot.log").write_text(f"STALE boot {name}\n")
        return run

    def foreign_live_lease(self, slot):
        """Another agent's LIVE run with the same label: its wrapper is alive but is
        not a descendant of this capture's launch."""
        other = subprocess.Popen([sys.executable, "-c", "import time; time.sleep(60)"])
        self.foreign.append(other)
        run = self.stale_run(slot, f"20260923-131236.{other.pid}")
        (self.root / f"slot{slot}" / "lease").write_text(
            f"dry_run=0\nslot={slot}\nlabel={self.LABEL}\nwrapper_pid={other.pid}\n"
            f"start={int(time.time())}\nrundir={run}\nemu_pid={other.pid}\n")
        return run

    def run_capture(self, *, slot=1, hold=1.5, delay=0.0, rollover="",
                    schedule="0.4,0.8", pin_timeout=None, finish=None):
        self.tool.boot_command = lambda *a, **k: [
            sys.executable, str(self.tmp / "relay.py"), str(self.tmp / "wrapper.py"),
            str(self.root), str(slot), self.LABEL, str(hold), str(delay), str(rollover),
            *([str(finish)] if finish is not None else [])]
        argv = ["ss-visual-capture.py", "--label", self.LABEL, "--profile", "fixture",
                "--prefs", str(self.prefs), "--out", str(self.out), "--schedule", schedule]
        if pin_timeout is not None:
            argv += ["--pin-timeout", str(pin_timeout)]
        saved = sys.argv
        sys.argv = argv
        try:
            rc = self.tool.main()
        finally:
            sys.argv = saved
        manifest = json.loads((self.out / "manifest.json").read_text())
        return rc, manifest

    def run_capture_pair(self, **kwargs):
        # These test the sampling epoch, not early guest exit. A 1.2-second
        # wrapper lifetime raced Linux process admission and VNC readiness,
        # so keep this stand-in alive until both real capture callbacks run.
        # The existing bounded finish wait still refuses a missing capture;
        # production timeouts and the separate early-exit controls are unchanged.
        finish = self.tmp / "finish-scheduled-captures"
        _FakeVnc.on_capture = lambda n: finish.touch() if n == 2 else None
        return self.run_capture(finish=finish, **kwargs)

    def release_wrapper_when_capture_ends(self, *, after_check=None):
        """Keep the fake wrapper alive until the capture loop itself stops.

        Why: these controls test what the capture does when the emulator exits or
        the lease rolls over while OUR wrapper still runs. A fixed wrapper lifetime
        (hold=) raced the capture's own pin + VNC-ready latency, which is several
        `ps` censuses and 0.25 s polls: on the loaded self-hosted Linux runner that
        latency reached ~1 s and the wrapper exited before the first frame (CI
        tool-units, 2026-11-06). The release is the first non-"live" answer or the
        refusal from the REAL run_state, so the wrapper is provably still alive at
        every check the assertions depend on. This wraps run_state, it does not
        replace it: every state and refusal asserted below is production's own.
        `after_check(n, state)` runs after the n-th live check, for ordering a
        fixture event between two checks. It does not bound production timeouts.
        """
        finish = self.tmp / "finish-after-capture-ends"
        real = self.tool.run_state
        calls = 0

        def run_state(*args, **kwargs):
            nonlocal calls
            try:
                state = real(*args, **kwargs)
            except BaseException:
                finish.touch()
                raise
            calls += 1
            if state != "live":
                finish.touch()
            elif after_check is not None:
                after_check(calls, state)
            return state

        self.tool.run_state = run_state
        return finish

    def fresh_runs(self, slot=1):
        return [p for p in (self.root / f"slot{slot}" / "runs").iterdir()
                if not p.name.startswith("2099")]

    def test_two_stale_same_label_dirs_do_not_void_the_run_it_launched(self):
        # #1760 Q1b's slot0 contents: A1 and the #1882 phase-2d run, same label.
        self.stale_run(0, "20260923-124101.21199")
        self.stale_run(0, "20260923-131236.33101")
        rc, manifest = self.run_capture_pair()
        [fresh] = self.fresh_runs()
        self.assertEqual(rc, 0, manifest)
        self.assertEqual(manifest["rundir"], str(fresh))
        lease = self.tool.read_key_values(fresh.parent.parent / "lease")
        self.assertEqual(manifest["run_identity"]["emu_pid"], int(lease["emu_pid"]))
        self.assertEqual(manifest["run_identity"]["rundir"], str(fresh))
        self.assertEqual(manifest["run_identity"]["label"], self.LABEL)
        self.assertNotIn("identity_refusal", manifest)
        self.assertEqual(len([f for f in manifest["frames"] if "sha256" in f]), 2)
        self.assertEqual((self.out / "boot.log").read_text(), f"fresh boot {fresh.name}\n")
        self.assertEqual(len(self.verdict_calls), 1)

    def test_emulator_exit_during_capture_retains_its_authenticated_records(self):
        def exit_emulator(n):
            [path] = list(self.root.glob("slot*/lease"))
            pid = int(self.tool.read_key_values(path)["emu_pid"])
            os.kill(pid, 15)
            deadline = time.monotonic() + HANG_S
            while pid in self.tool.host_processes() and time.monotonic() < deadline:
                time.sleep(0.01)
            self.assertNotIn(pid, self.tool.host_processes())
        _FakeVnc.on_capture = exit_emulator
        # The wrapper outlives the emulator until the capture reports "released",
        # so this is the emulator-exit-before-wrapper-cleanup regime, not a race.
        finish = self.release_wrapper_when_capture_ends()
        rc, manifest = self.run_capture(finish=finish, schedule="0.3,0.7")
        self.assertEqual(rc, 0, manifest)
        self.assertNotIn("identity_refusal", manifest)
        self.assertEqual(len(manifest["frames"]), 1)
        self.assertTrue((self.out / "boot.log").is_file())
        self.assertIn("emu_pid", manifest["run_identity"])
        self.assertEqual(len(self.verdict_calls), 1)

    def test_an_older_same_label_run_is_never_adopted_even_as_the_only_match(self):
        # #1882 phase 2d V: one older same-label dir already exists when the capture
        # starts polling, and our own wrapper publishes a little later. Adopting it is
        # worse than refusing: its port, frames and boot.log would be scored as ours.
        stale = self.stale_run(0, "20260923-124101.21199")
        # LOAD (#2988 review): the wrapper lives until the second frame is taken, not for a
        # fixed 1.8 s (that raced pin + VNC-ready latency: 1 of 5 failed under load).  What
        # this proves is unchanged: the other run exists before ours publishes (delay=0.6).
        rc, manifest = self.run_capture_pair(delay=0.6, schedule="1.0,1.4")
        [fresh] = self.fresh_runs()
        self.assertNotEqual(manifest.get("rundir"), str(stale))
        self.assertEqual(manifest.get("rundir"), str(fresh))
        self.assertEqual(manifest["vncport"], 1)
        self.assertEqual((self.out / "boot.log").read_text(), f"fresh boot {fresh.name}\n")
        self.assertEqual(rc, 0, manifest)

    def test_late_admission_still_spaces_samples_from_authenticated_run(self):
        # A short synthetic admission delay exceeds both sample targets. The old
        # launch-relative schedule took both frames immediately after pinning.
        # LOAD (2026-11-07): pin_timeout is only a failure bound for this fixture,
        # so it is generous; at 1.5 s a loaded host (load5 > 20) pinned late and
        # scored a refusal as a regression. Every timing assertion below is a LOWER
        # bound, because a loaded host can only make a sample later, not earlier.
        rc, manifest = self.run_capture_pair(delay=0.7,
                                             schedule="0.15,0.5", pin_timeout=10)
        self.assertEqual(rc, 0, manifest)
        self.assertEqual(manifest["schedule_origin"], "authenticated-run-vnc-ready")
        self.assertGreaterEqual(manifest["pin_elapsed_s"], 0.6)
        self.assertEqual(len(manifest["frames"]), 2)
        first, second = manifest["frames"]
        self.assertGreaterEqual(first["capture_elapsed_s"], 0.12)
        # The bug this guards took both frames at pin time (capture_elapsed ~0).
        # Each frame must honour its own scheduled offset from the authenticated
        # origin. The former spacing check (second - first >= 0.25) read 0.22 on a
        # loaded host when only the FIRST sample was late (2026-11-07 coherent-1).
        self.assertGreaterEqual(second["capture_elapsed_s"], 0.45)
        self.assertGreaterEqual(first["elapsed_s"], manifest["pin_elapsed_s"])
        self.assertNotIn("identity_refusal", manifest)

    def test_vnc_readiness_uses_a_fresh_window_after_pin(self):
        # Delay visibility of an otherwise valid VNC setting. The capture epoch
        # must follow readiness, even after the wrapper has published its lease.
        original = self.tool.pref_value
        first_lookup = None

        def delayed_port(path, key):
            nonlocal first_lookup
            if first_lookup is None:
                first_lookup = time.monotonic()
            return original(path, key) if time.monotonic() - first_lookup >= 0.4 else None

        self.tool.pref_value = delayed_port
        # pin_timeout is a fixture failure bound, generous for a loaded host (it
        # refused with rc=4 at 1.5 s on 2026-11-06); the readiness assertion below
        # is a lower bound and does not depend on it.
        rc, manifest = self.run_capture_pair(delay=0.3,
                                             schedule="0.15,0.45", pin_timeout=10)
        self.assertEqual(rc, 0, manifest)
        self.assertGreaterEqual(manifest["schedule_origin_launch_s"] -
                                manifest["pin_elapsed_s"], 0.2)
        self.assertEqual(len(manifest["frames"]), 2, manifest)
        self.assertGreaterEqual(manifest["frames"][0]["capture_elapsed_s"], 0.12)

    def test_pin_timeout_refuses_without_attributing_a_later_run(self):
        # TIMING ASSERTION, made by ORDER with wide separation. The wrapper would publish
        # a lease only after a 20 s fake delay; the pin deadline is 0.5 s. Load can
        # stretch the 0.5 s but cannot bring the 20 s inside it, so the refusal can only
        # come from the deadline expiring first. (Before: 0.3 s vs 0.7 s, which a
        # starved capture process read as the lease having appeared.) Nothing waits
        # for the 20 s: the refusal handler below kills the fake wrapper as soon as the
        # pin has refused, because main() would otherwise sit in proc.wait() for it.
        real_pin = self.tool.pin_own_run
        pin_outcomes = []

        def pin_then_reap(*args, proc=None, **kwargs):
            try:
                return real_pin(*args, proc=proc, **kwargs)
            except self.tool.RunIdentityError:
                pin_outcomes.append("refused")
                # The relay's one child is the fake wrapper: signal exactly that pid.
                kids = subprocess.run(["pgrep", "-P", str(proc.pid)], capture_output=True,
                                      text=True, timeout=60).stdout.split()
                for kid in kids:
                    os.kill(int(kid), 9)
                raise

        self.tool.pin_own_run = pin_then_reap
        rc, manifest = self.run_capture(delay=20.0, hold=0.1,
                                        schedule="0.1", pin_timeout=0.5)
        self.assertEqual(pin_outcomes, ["refused"])
        self.assertEqual(rc, 4, manifest)
        self.assertIn("no slot lease pinned before the deadline", manifest["identity_refusal"])
        self.assertEqual(manifest["frames"], [])
        self.assertFalse((self.out / "boot.log").exists())
        self.assertEqual(self.verdict_calls, [])

    def test_rollover_then_wrapper_exit_inside_capture_still_refuses(self):
        # Force the retained gate failure's ordering: pin a real live descendant,
        # replace its lease inside VNC capture, then observe its actual exit BEFORE
        # production run_state rechecks. The deadline only bounds a broken fixture;
        # process disappearance, rather than elapsed time, releases the capture.
        finish = self.tmp / "finish-wrapper"
        observed = []

        def rollover_and_exit(n):
            if n != 2:
                return
            [lease] = list(self.root.glob("slot*/lease"))
            wrapper = int(self.tool.read_key_values(lease)["wrapper_pid"])
            self.assertIn(wrapper, self.tool.host_processes())
            successor = lease.parent / "runs" / "20990101-000000.4242"
            successor.mkdir()
            (successor / "launch").write_text(f"label={self.LABEL}\n")
            lease.write_text(f"label={self.LABEL}\nwrapper_pid=4242\n"
                             f"start={int(time.time()) + 1}\nrundir={successor}\n")
            finish.touch()
            deadline = time.monotonic() + HANG_S
            while wrapper in self.tool.host_processes():
                self.assertLess(time.monotonic(), deadline, "wrapper did not exit")
                time.sleep(0.01)
            observed.append("successor lease and original wrapper exited")

        _FakeVnc.on_capture = rollover_and_exit
        rc, manifest = self.run_capture(finish=finish, schedule="0.1,1.1,2.1")
        self.assertEqual(observed, ["successor lease and original wrapper exited"])
        self.assertEqual(manifest["launcher_exit"], 0)
        self.assertEqual(rc, 4, manifest)
        self.assertIn("rolled over", manifest["identity_refusal"])
        first, second = manifest["frames"]
        self.assertIn("sha256", first)
        self.assertNotIn("sha256", second)
        self.assertIn("discarded", second)
        self.assertFalse((self.out / second["file"]).exists())
        self.assertFalse((self.out / "boot.log").exists())
        self.assertIn("identity refusal", manifest["retained_run_files"])
        self.assertEqual(_FakeVnc.count, 2)
        self.assertEqual(self.verdict_calls, [])

    def test_another_agents_live_same_label_run_is_never_adopted(self):
        # A LIVE same-label lease in another slot, whose wrapper is not a descendant
        # of this capture's launch, is someone else's run however current it is.
        foreign = self.foreign_live_lease(2)
        # LOAD (#2988 review): the wrapper lives until the second frame is taken, not for a
        # fixed 1.8 s (that raced pin + VNC-ready latency: 1 of 5 failed under load).  What
        # this proves is unchanged: the other run exists before ours publishes (delay=0.6).
        rc, manifest = self.run_capture_pair(delay=0.6, schedule="1.0,1.4")
        [fresh] = self.fresh_runs()
        self.assertNotEqual(manifest.get("rundir"), str(foreign))
        self.assertEqual(manifest.get("rundir"), str(fresh))
        self.assertEqual(rc, 0, manifest)

    def test_a_successor_lease_while_our_wrapper_runs_refuses_and_retains_nothing(self):
        self.stale_run(0, "20260923-124101.21199")
        # Roll over strictly BETWEEN frames: after the check that closes the first
        # capture (check 2) and before the check that opens the second. A 1.5 s
        # wrapper timer used to place it there, until runner admission latency
        # pushed the first capture past it (CI tool-units, 2026-11-06).
        go = self.tmp / "rollover-go"

        def roll_after_first_frame(n, _state):
            if n != 2:
                return
            go.touch()
            done = Path(str(go) + ".done")
            deadline = time.monotonic() + HANG_S
            while not done.exists():
                self.assertLess(time.monotonic(), deadline, "fixture never rolled over")
                time.sleep(0.01)

        finish = self.release_wrapper_when_capture_ends(after_check=roll_after_first_frame)
        rc, manifest = self.run_capture(rollover=str(go), finish=finish,
                                        schedule="0.3,0.6,0.9")
        self.assertEqual(rc, 4, manifest)
        self.assertIn("rolled over", manifest["identity_refusal"])
        # The frame taken while the lease was still ours is kept. Nothing after the
        # rollover is captured, and no run record is published as this run's.
        kept = [f for f in manifest["frames"] if "sha256" in f]
        self.assertEqual([f["target_s"] for f in kept], [0.3])
        # Refused BEFORE the second capture was attempted, not after it.
        self.assertEqual(len(manifest["frames"]), 1, manifest["frames"])
        self.assertFalse((self.out / "boot.log").exists())
        self.assertIn("identity refusal", str(manifest["retained_run_files"]))
        self.assertEqual(self.verdict_calls, [])

    def test_a_rollover_inside_a_capture_discards_that_frame_and_refuses(self):
        # The lease flips to a successor WHILE the second frame is being taken, and
        # our wrapper is still running. That frame may show the successor's guest,
        # so it is dropped, not kept; the check after a capture is what sees this.
        def rollover(n):
            if n != 2:
                return
            [lease] = list(self.root.glob("slot*/lease"))
            succ = lease.parent / "runs" / "20990101-000000.4242"
            succ.mkdir()
            (succ / "launch").write_text(f"label={self.LABEL}\n")
            lease.write_text(f"label={self.LABEL}\nwrapper_pid=4242\n"
                             f"start={int(time.time()) + 1}\nrundir={succ}\n")
        _FakeVnc.on_capture = rollover
        # Our wrapper must still run at the check after frame 2 (that is the case
        # under test); a 2.0 s hold raced it on a slow host, so release on refusal.
        finish = self.release_wrapper_when_capture_ends()
        rc, manifest = self.run_capture(finish=finish, schedule="0.3,0.7,1.1")
        self.assertEqual(rc, 4, manifest)
        self.assertIn("rolled over", manifest["identity_refusal"])
        frames = manifest["frames"]
        self.assertEqual([f["target_s"] for f in frames], [0.3, 0.7])
        self.assertIn("sha256", frames[0])
        self.assertNotIn("sha256", frames[1])
        self.assertIn("discarded", frames[1])
        self.assertEqual(_FakeVnc.count, 2)     # no capture after the refusal
        self.assertEqual(self.verdict_calls, [])


class PinOwnRunTest(unittest.TestCase):
    """pin_own_run on a synthetic process table. Every way the lease naming our
    wrapper can fail to prove it is THIS run refuses; nothing is guessed."""

    INVOCATION = 5000
    WRAPPER = 5002
    EMULATOR = 5003
    START = 1_800_000_000

    def setUp(self):
        self.tool = load_tool()
        self.tmp = Path(tempfile.mkdtemp(prefix="ss-visual-pin-"))
        # relay 5000 -> sheep 5001 -> wrappers 5002 and 7002; 7000 is another agent's.
        self.procs = {self.INVOCATION: {"ppid": 1}, 5001: {"ppid": self.INVOCATION},
                      self.WRAPPER: {"ppid": 5001}, 7000: {"ppid": 1},
                      7002: {"ppid": 5001}, self.EMULATOR: {"ppid": self.WRAPPER},
                      7003: {"ppid": 7002}}

    def tearDown(self):
        shutil.rmtree(self.tmp, ignore_errors=True)

    def lease(self, slot, *, wrapper=WRAPPER, label="vmon-finder", start=START,
              run_name=None, run_slot=None, launch_label="vmon-finder", emu="default"):
        run_slot = slot if run_slot is None else run_slot
        run = self.tmp / f"slot{run_slot}" / "runs" / (run_name or f"20270115-080000.{wrapper}")
        run.mkdir(parents=True, exist_ok=True)
        (run / "launch").write_text(f"label={launch_label}\n")
        slotdir = self.tmp / f"slot{slot}"
        slotdir.mkdir(exist_ok=True)
        emu = wrapper + 1 if emu == "default" else emu
        emu_line = "" if emu is None else f"emu_pid={emu}\n"
        (slotdir / "lease").write_text(
            f"slot={slot}\nlabel={label}\nwrapper_pid={wrapper}\nstart={start}\nrundir={run}\n" + emu_line)
        return run

    # deadline_s is a HANG BOUND for every positive pin: the fixture publishes its lease
    # before the call, so a healthy pin returns on the first poll. A 0.3 s default made a
    # pin that was merely starved of CPU before its first poll read as a refusal. The one
    # test whose claim IS the deadline (no lease of ours) passes its own short value.
    def pin(self, deadline_s=HANG_S):
        return self.tool.pin_own_run(
            "vmon-finder", self.INVOCATION, self.START, time.monotonic() + deadline_s,
            root=self.tmp, processes=lambda: self.procs, poll=0.01)

    def assertRefuses(self, fragment, deadline_s=HANG_S):
        with self.assertRaises(self.tool.RunIdentityError) as ctx:
            self.pin(deadline_s)
        self.assertIn(fragment, str(ctx.exception))

    def test_pins_the_lease_whose_wrapper_descends_from_our_launch(self):
        self.lease(0, wrapper=7000)                 # another agent's, same label, live
        run = self.lease(1)
        identity = self.pin()
        self.assertEqual(identity.rundir, run)
        self.assertEqual(identity.wrapper_pid, self.WRAPPER)
        self.assertEqual(identity.emu_pid, self.EMULATOR)

    def test_missing_emulator_pid_waits_for_wrapper_publication(self):
        run = self.lease(1, emu=None)
        path = run.parent.parent / "lease"
        self.assertEqual(self.tool._judge_lease(
            path, "vmon-finder", self.INVOCATION, self.START, self.procs)[0], "wait")
        with path.open("a") as fh:
            fh.write(f"emu_pid={self.EMULATOR}\n")
        self.assertEqual(self.pin().emu_pid, self.EMULATOR)

    def test_emulator_publication_after_discovery_census_uses_fresh_table(self):
        run = self.lease(1, emu=None)
        path = run.parent.parent / "lease"
        initial = {pid: value for pid, value in self.procs.items() if pid != self.EMULATOR}
        calls = []
        def census():
            calls.append(True)
            if len(calls) == 1:
                # Publication occurs after this census was taken but before lease read.
                with path.open("a") as fh:
                    fh.write(f"emu_pid={self.EMULATOR}\n")
                return initial
            return self.procs
        identity = self.tool.pin_own_run(
            "vmon-finder", self.INVOCATION, self.START, time.monotonic() + HANG_S,
            root=self.tmp, processes=census, poll=0.01)
        self.assertEqual(identity.emu_pid, self.EMULATOR)
        self.assertEqual(len(calls), 2)

    def test_wrapper_exiting_between_discovery_and_fresh_census_refuses(self):
        self.lease(1)
        initial = dict(self.procs)
        fresh = {pid: value for pid, value in self.procs.items() if pid != self.WRAPPER}
        calls = iter((initial, fresh))
        with self.assertRaisesRegex(self.tool.RunIdentityError, "wrapper is no longer live"):
            self.tool.pin_own_run(
                "vmon-finder", self.INVOCATION, self.START, time.monotonic() + HANG_S,
                root=self.tmp, processes=lambda: next(calls), poll=0.01)

    def test_fresh_census_rejects_dead_or_unrelated_published_emulator(self):
        for state, fragment in (("dead", "not live"), ("unrelated", "not descended")):
            with self.subTest(state=state):
                self.lease(1)
                fresh = dict(self.procs)
                if state == "dead":
                    del fresh[self.EMULATOR]
                else:
                    fresh[self.EMULATOR] = {"ppid": 7000}
                calls = []
                def census():
                    calls.append(True)
                    return self.procs if len(calls) == 1 else fresh
                with self.assertRaisesRegex(self.tool.RunIdentityError, fragment):
                    self.tool.pin_own_run(
                        "vmon-finder", self.INVOCATION, self.START, time.monotonic() + HANG_S,
                        root=self.tmp, processes=census, poll=0.01)
                self.assertEqual(len(calls), 2)  # Refuse once freshly checked; no indefinite retry.

    def test_lease_rollover_during_fresh_census_refuses(self):
        run = self.lease(1)
        path = run.parent.parent / "lease"
        calls = []
        def census():
            calls.append(True)
            if len(calls) == 2:
                path.write_text(path.read_text().replace(f"emu_pid={self.EMULATOR}",
                                                        "emu_pid=7003"))
            return self.procs
        with self.assertRaisesRegex(self.tool.RunIdentityError, "lease changed"):
            self.tool.pin_own_run(
                "vmon-finder", self.INVOCATION, self.START, time.monotonic() + HANG_S,
                root=self.tmp, processes=census, poll=0.01)

    def test_malformed_published_emulator_pid_refuses(self):
        for bad in ("", "abc", "-3", "0", "1", "²"):
            with self.subTest(pid=bad):
                self.lease(1, emu=bad)
                self.assertRefuses("not a valid PID")

    def test_dead_published_emulator_refuses_despite_live_wrapper(self):
        self.lease(1)
        del self.procs[self.EMULATOR]
        self.assertRefuses("not live")

    def test_unrelated_or_wrapper_emulator_pid_refuses(self):
        for pid in (7000, self.WRAPPER):
            with self.subTest(pid=pid):
                self.lease(1, emu=pid)
                self.assertRefuses("not descended")

    def test_live_recheck_and_normal_emulator_exit_keep_run_identity(self):
        self.lease(1)
        identity = self.pin()
        self.assertEqual(self.tool.run_state(identity, self.INVOCATION,
                                              processes=lambda: self.procs), "live")
        del self.procs[self.EMULATOR]
        self.assertEqual(self.tool.run_state(identity, self.INVOCATION,
                                              processes=lambda: self.procs), "released")
        self.assertTrue(self.tool.rundir_intact(identity))

    def test_changed_emulator_pid_refuses_after_pin(self):
        run = self.lease(1)
        identity = self.pin()
        path = run.parent.parent / "lease"
        path.write_text(path.read_text().replace(f"emu_pid={self.EMULATOR}", "emu_pid=7000"))
        with self.assertRaisesRegex(self.tool.RunIdentityError, "rolled over"):
            self.tool.run_state(identity, self.INVOCATION, processes=lambda: self.procs)

    def test_reused_emulator_pid_outside_wrapper_tree_refuses(self):
        self.lease(1)
        identity = self.pin()
        self.procs[self.EMULATOR] = {"ppid": 7000}
        with self.assertRaisesRegex(self.tool.RunIdentityError, "left our wrapper tree"):
            self.tool.run_state(identity, self.INVOCATION, processes=lambda: self.procs)

    def test_our_wrapper_declaring_another_label_refuses(self):
        self.lease(1, label="someone-else")
        self.assertRefuses("label")

    def test_a_lease_that_predates_the_launch_refuses(self):
        self.lease(1, start=self.START - 5)
        self.assertRefuses("predates")

    def test_a_rundir_not_named_for_its_wrapper_refuses(self):
        self.lease(1, run_name="20270115-080000.21199")
        self.assertRefuses("not named for")

    def test_a_rundir_in_another_slot_refuses(self):
        self.lease(1, run_slot=0)
        self.assertRefuses("not this slot")

    def test_a_launch_record_with_another_label_refuses(self):
        self.lease(1, launch_label="someone-else")
        self.assertRefuses("launch")

    def test_two_leases_owned_by_our_launch_refuse_as_ambiguous(self):
        self.lease(1)
        self.lease(2, wrapper=7002)
        self.assertRefuses("ambiguous")

    def test_no_lease_of_ours_times_out_as_a_refusal(self):
        self.lease(0, wrapper=7000)
        # The claim is that expiry (not an exception from the foreign lease) is the
        # refusal; a short deadline is correct here and a slow host only delays it.
        self.assertRefuses("no slot lease", deadline_s=0.3)

    def test_a_symlinked_rundir_refuses(self):
        real = self.tmp / "elsewhere"
        real.mkdir()
        (real / "launch").write_text("label=vmon-finder\n")
        runs = self.tmp / "slot1" / "runs"
        runs.mkdir(parents=True)
        link = runs / f"20270115-080000.{self.WRAPPER}"
        link.symlink_to(real)
        (self.tmp / "slot1" / "lease").write_text(
            f"label=vmon-finder\nwrapper_pid={self.WRAPPER}\nstart={self.START}\nrundir={link}\n")
        self.assertRefuses("symlink")


if __name__ == "__main__":
    unittest.main()
