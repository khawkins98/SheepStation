"""Offline gate for ss-screen-verdict.py — the classifier that replaced a human
opening PNG files.

WHY AN OFFLINE TEST AT ALL: the classifier's whole value is that you can trust its
one line without looking at the pictures. A rule that is only ever exercised by a
110-second boot is a rule nobody re-checks after editing it. These cases run in
milliseconds and include the two REAL archived runs the classifier has to separate:
the v02.28 arm that bombs and the v02.27 arm that parks, both of which end on a
settled 640x480 frame and are therefore indistinguishable to any "did it change"
test. If those fixtures are not on this machine those two cases SKIP loudly rather
than passing vacuously -- a green run that silently tested nothing is the failure
mode this project has been bitten by before.
"""
import hashlib
import importlib.util
import json
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

TOOLS = Path(__file__).resolve().parents[1]
VERDICT = TOOLS / "core/ss-screen-verdict.py"
_spec = importlib.util.spec_from_file_location("ss_screen_verdict", VERDICT)
SCREEN = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(SCREEN)
if str(TOOLS) not in sys.path:
    sys.path.insert(0, str(TOOLS))
from sheeplib.dumps import dumps_root  # noqa: E402
# Retained evidence under the developer dumps root (#3646); absent elsewhere -> loud SKIP.
EVIDENCE = dumps_root() / "i1300-evidence-20260911"


def absent(path) -> str:
    """Skip reason that names the resolved dumps root, so a skip is never mistaken for a pass
    on a host whose root is unset or wrong (#3646 review)."""
    return (f"evidence absent: {path} (dumps root {dumps_root()}; set NS_DUMPS_DIR or "
            "[dirs] dumps in ~/.config/sheep/assets.toml to the folder that holds it)")

BOMB = "b2303479fba7ff35a0a1503f10a6380f3dc899644133526f6eb722ff815b7d5d"
PARK_WELCOME = "21be039ec42ec5e8513f4b8f426090fc88d88a23d000e6c298eae3d5983890e0"
# The masked pins for the v02.27 VM-on live-paint rect (#1370). MASKED_BOMB is the
# value ss-screen-verdict.py pins; MASKED_PARK is what all 26 re-baseline frames
# produced. They must never be equal -- that inequality is what keeps a bomb on the
# repainting arm from reading as a pass.
MASKED_BOMB = "c3df303f08c1446e5e46a82db090d88bd03ee29811beadcf0c598faf6d2b041e"
MASKED_PARK = "e68e240641874bd318b095d5d2fdce207352bb8a6d2ba68b6f7e7a3b92543d59"
LIVE_RECT = [[96, 89, 448, 126]]
HASHED = 0.81625


def run(manifest: Path, *args):
    proc = subprocess.run([sys.executable, str(VERDICT), str(manifest), *args],
                          capture_output=True, text=True, timeout=120)
    line = next((l for l in proc.stdout.splitlines()
                 if l.startswith("SCREEN-VERDICT:")), None)
    verdict = line.split(":", 1)[1].strip() if line else None
    return verdict, proc.returncode, proc.stderr


class ClassifierRules(unittest.TestCase):
    def write(self, frames, **extra):
        tmp = Path(tempfile.mkdtemp()) / "manifest.json"
        tmp.write_text(json.dumps({"frames": frames, **extra}))
        return tmp

    @staticmethod
    def series(*hashes):
        return [{"file": f"t{i:03d}.png", "sha256": h} for i, h in enumerate(hashes)]

    def test_settled_non_bomb_frames_are_park(self):
        m = self.write(self.series(PARK_WELCOME, PARK_WELCOME, PARK_WELCOME))
        self.assertEqual(run(m)[0], "PARK")

    def test_settled_bomb_frames_are_bomb(self):
        m = self.write(self.series(BOMB, BOMB, BOMB))
        self.assertEqual(run(m)[0], "BOMB")

    def test_only_the_tail_decides(self):
        """A boot that passes THROUGH the clean Welcome frame and then bombs is a BOMB.

        This is the v02.28 shape (clean at t=8, bomb from t=15) and the reason the rule
        reads the trailing window rather than any-frame-matches.
        """
        m = self.write(self.series(PARK_WELCOME, BOMB, BOMB, BOMB))
        self.assertEqual(run(m)[0], "BOMB")

    def test_still_moving_is_changing_not_park(self):
        m = self.write(self.series(PARK_WELCOME, BOMB, PARK_WELCOME))
        self.assertEqual(run(m)[0], "CHANGING")

    def test_too_few_frames_is_changing(self):
        """Two captures cannot satisfy a 3-frame settle rule, and must not be rounded up."""
        m = self.write(self.series(PARK_WELCOME, PARK_WELCOME))
        self.assertEqual(run(m)[0], "CHANGING")

    def test_capture_errors_do_not_count_as_settled_frames(self):
        """A VNC failure is an absent measurement, never evidence of a stable picture."""
        m = self.write([{"file": "t000.png", "sha256": PARK_WELCOME},
                        {"file": "t015.png", "error": "ConnectionRefusedError: x"},
                        {"file": "t025.png", "error": "ConnectionRefusedError: x"}])
        self.assertEqual(run(m)[0], "CHANGING")

    def test_finder_comes_from_the_log_and_outranks_settled_pixels(self):
        tmp = Path(tempfile.mkdtemp())
        log = tmp / "boot.log"
        log.write_text("[SYSV] osVersion=0x0921 ...\n[READY] desktop settled\n")
        m = self.write(self.series(BOMB, BOMB, BOMB))
        self.assertEqual(run(m, "--log", str(log))[0], "FINDER")

    def test_partial_finder_markers_are_not_finder(self):
        """[SYSV] without [READY] is a boot in progress, not a desktop."""
        tmp = Path(tempfile.mkdtemp())
        log = tmp / "boot.log"
        log.write_text("[SYSV] osVersion=0x0921 ...\n")
        m = self.write(self.series(PARK_WELCOME, PARK_WELCOME, PARK_WELCOME))
        self.assertEqual(run(m, "--log", str(log))[0], "PARK")


class ReplayLogDiscovery(unittest.TestCase):
    """Real-file lookup controls; classification rules themselves do not change."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name).resolve()
        self.capture = self.root / "retained"
        self.slot = self.root / "old-slot"
        self.capture.mkdir()
        self.slot.mkdir()
        self.manifest = self.capture / "manifest.json"
        self.manifest.write_text(json.dumps({"rundir": str(self.slot), "frames":
            [{"sha256": PARK_WELCOME}] * 3}))
        self.finder = "[SYSV] osVersion=0x0921\n[READY] desktop settled\n"

    def replay(self, *args):
        verdict, code, stderr = run(self.manifest, "--json", *args)
        self.assertEqual(code, 0, stderr)
        record = json.loads(stderr[stderr.index("{"):])
        self.assertIn("SCREEN-VERDICT-LOG:", stderr)
        return verdict, record, stderr

    def test_adjacent_log_survives_pruned_slot(self):
        self.slot.rmdir()
        adjacent = self.capture / "boot.log"
        adjacent.write_text(self.finder)
        verdict, record, _ = self.replay()
        self.assertEqual(verdict, "FINDER")
        self.assertEqual(record["log"], str(adjacent))
        self.assertEqual(record["log_status"], "read")

    def test_adjacent_log_wins_over_conflicting_slot(self):
        adjacent = self.capture / "boot.log"
        adjacent.write_text("retained run never reported Finder\n")
        (self.slot / "boot.log").write_text(self.finder)
        verdict, record, _ = self.replay()
        self.assertEqual(verdict, "PARK")
        self.assertEqual(record["log"], str(adjacent))

    def test_explicit_log_wins_over_both_defaults(self):
        (self.capture / "boot.log").write_text("adjacent no Finder\n")
        (self.slot / "boot.log").write_text("slot no Finder\n")
        explicit = self.root / "chosen.log"
        explicit.write_text(self.finder)
        verdict, record, _ = self.replay("--log", str(explicit))
        self.assertEqual(verdict, "FINDER")
        self.assertEqual(record["log"], str(explicit))

    def test_missing_explicit_log_does_not_fall_back(self):
        (self.capture / "boot.log").write_text(self.finder)
        (self.slot / "boot.log").write_text(self.finder)
        missing = self.root / "missing.log"
        verdict, record, stderr = self.replay("--log", str(missing))
        self.assertEqual(verdict, "PARK")
        self.assertIsNone(record["log"])
        self.assertEqual(record["log_status"], "missing")
        self.assertIn(f"requested={missing}", stderr)
        self.assertIn("UNMEASURED", stderr)

    def test_empty_adjacent_log_is_not_replaced_by_finder_from_slot(self):
        adjacent = self.capture / "boot.log"
        adjacent.touch()
        (self.slot / "boot.log").write_text(self.finder)
        verdict, record, stderr = self.replay()
        self.assertEqual(verdict, "PARK")
        self.assertEqual(record["log"], str(adjacent))
        self.assertEqual(record["log_status"], "empty")
        self.assertIn("UNMEASURED", stderr)

    def test_older_manifest_falls_back_to_original_slot(self):
        old = self.slot / "boot.log"
        old.write_text(self.finder)
        verdict, record, _ = self.replay()
        self.assertEqual(verdict, "FINDER")
        self.assertEqual(record["log"], str(old))

    def test_missing_both_locations_reports_missing(self):
        verdict, record, stderr = self.replay()
        self.assertEqual(verdict, "PARK")
        self.assertIsNone(record["log"])
        self.assertEqual(record["log_status"], "missing")
        self.assertIn("UNMEASURED", stderr)

    def test_adjacent_log_needs_no_historical_rundir(self):
        self.manifest.write_text('{"frames": []}')
        (self.capture / "boot.log").write_text(self.finder)
        verdict, _, _ = self.replay()
        self.assertEqual(verdict, "FINDER")


class LivePaintRect(unittest.TestCase):
    """PARK_LIVE (#1370): parked, but the framebuffer repaints.

    #1369 fixed the VM-on video bridge, so the canonical arm's frames stopped being
    byte-identical and CHANGING -- which exits 4 and is never a pass -- became the only
    verdict it could get. These cases pin the replacement AND the property that made
    CHANGING safe: nothing here may be reachable by a capture that is too short or by a
    mask wide enough to hide the boot.
    """

    def write(self, frames, **extra):
        tmp = Path(tempfile.mkdtemp()) / "manifest.json"
        tmp.write_text(json.dumps({"frames": frames, **extra}))
        return tmp

    @staticmethod
    def live(*pairs, hashed=HASHED):
        """(whole_sha, masked_sha) per frame, as ss-visual-capture.py records them."""
        return [{"file": f"t{i:03d}.png", "sha256": w, "region_sha256": m,
                 "region_exclude_rects": LIVE_RECT,
                 "region_hashed_pixel_fraction": hashed}
                for i, (w, m) in enumerate(pairs)]

    def test_repainting_inside_the_rect_is_park_live_and_passes(self):
        m = self.write(self.live(("aa" * 32, MASKED_PARK), ("bb" * 32, MASKED_PARK),
                                 ("cc" * 32, MASKED_PARK)))
        self.assertEqual(run(m)[0], "PARK_LIVE")
        self.assertEqual(run(m, "--expect", "PARK_LIVE")[1], 0)

    def test_a_still_tail_on_a_declared_arm_is_still_park_live(self):
        """The repaint has its own schedule: measured, 3 CONSECUTIVE samples of 13 in
        one 290 s boot were byte-identical (a2 t110/140/170, and a3 t025/040/060).
        The verdict must not flip with the sampling phase, or whichever expectation the
        profile declares fails a correct boot -- #1373's reason for choosing the
        comparison basis per RUN. The capture as a whole did repaint, so #1380's
        liveness clause does not touch this case."""
        m = self.write(self.live(("aa" * 32, MASKED_PARK), (PARK_WELCOME, MASKED_PARK),
                                 (PARK_WELCOME, MASKED_PARK), (PARK_WELCOME, MASKED_PARK)))
        self.assertEqual(run(m)[0], "PARK_LIVE")
        self.assertEqual(run(m, "--expect", "PARK_LIVE")[1], 0)

    def test_a_frozen_capture_on_a_declared_arm_is_park_not_park_live(self):
        """THE #1380 CASE, and the one that would have caught the original defect.

        A dead video bridge freezes the framebuffer; declaring a live-paint rect must
        not let that frozen picture read as "parked, but repainting". Measured in #1379
        on ONE binary with only the inline escape word withheld: bridge dead (39
        `video_doio`, 514 ISI at 0x5058ffc8, frame frozen at 21be039ec42e) and bridge
        fixed (2,811 `video_doio`, 0 ISI, repainting) both returned PARK_LIVE, exit 0.
        """
        m = self.write(self.live((PARK_WELCOME, MASKED_PARK), (PARK_WELCOME, MASKED_PARK),
                                 (PARK_WELCOME, MASKED_PARK)))
        self.assertEqual(run(m)[0], "PARK")
        self.assertEqual(run(m, "--expect", "PARK_LIVE")[1], 3)
        self.assertEqual(run(m, "--expect", "PARK")[1], 0)

    def test_a_frozen_capture_stays_park_even_under_an_over_wide_mask(self):
        """Mask width governs whether "unchanged OUTSIDE the rect" means anything. A
        whole frame that never changed at all needs no mask to be judged still, so the
        answer must not degrade to CHANGING (which reads as "no evidence")."""
        m = self.write(self.live((PARK_WELCOME, MASKED_PARK), (PARK_WELCOME, MASKED_PARK),
                                 (PARK_WELCOME, MASKED_PARK), hashed=0.40))
        self.assertEqual(run(m)[0], "PARK")

    def test_a_frozen_bomb_through_the_mask_is_bomb_not_park(self):
        """The liveness clause must not become a route for a settled bomb to read PARK:
        BOMB is not a pass, so it is decided before liveness. (The whole-frame hash
        here is not the pinned one, so only the masked pin can fire.)"""
        m = self.write(self.live(("aa" * 32, MASKED_BOMB), ("aa" * 32, MASKED_BOMB),
                                 ("aa" * 32, MASKED_BOMB)))
        self.assertEqual(run(m)[0], "BOMB")

    def test_movement_outside_the_rect_is_changing_not_a_pass(self):
        """A boot that is actually progressing repaints somewhere the rect does not
        cover, and must not be able to buy a pass with the live-rect rule."""
        m = self.write(self.live(("aa" * 32, MASKED_PARK), ("bb" * 32, MASKED_PARK),
                                 ("cc" * 32, "dd" * 32)))
        self.assertEqual(run(m)[0], "CHANGING")
        self.assertEqual(run(m, "--expect", "PARK_LIVE")[1], 4)

    def test_too_few_frames_still_cannot_reach_park_live(self):
        """The #1321 safety property, restated for the new verdict."""
        m = self.write(self.live(("aa" * 32, MASKED_PARK), ("bb" * 32, MASKED_PARK)))
        self.assertEqual(run(m)[0], "CHANGING")

    def test_an_over_wide_mask_cannot_buy_a_pass(self):
        """A mask can be shopped for until nothing that moves is left inside it."""
        m = self.write(self.live(("aa" * 32, MASKED_PARK), ("bb" * 32, MASKED_PARK),
                                 ("cc" * 32, MASKED_PARK), hashed=0.40))
        self.assertEqual(run(m)[0], "CHANGING")

    def test_bomb_is_still_detected_through_the_mask(self):
        """#1370 item 4: with the background repainting, the whole-frame bomb pin can
        never fire on this arm. The masked pin is what keeps a bomb from reading as a
        park -- if this test goes, bomb detection on the arm goes with it."""
        m = self.write(self.live(("aa" * 32, MASKED_BOMB), ("bb" * 32, MASKED_BOMB),
                                 ("cc" * 32, MASKED_BOMB)))
        verdict, _, reason = run(m)
        self.assertEqual(verdict, "BOMB")
        self.assertIn("masked-frame pixels match a known bomb-dialog reference", reason)
        self.assertIn("displayed text and error number inside the excluded rectangle "
                      "are not classified", reason)
        self.assertNotIn("error type 226", reason)
        self.assertEqual(run(m, "--expect", "PARK_LIVE")[1], 3)

    def test_masked_bomb_and_masked_park_are_different_pictures(self):
        self.assertNotEqual(MASKED_BOMB, MASKED_PARK)

    def test_whole_frame_bomb_pin_outranks_a_declared_rect(self):
        """Declaring a rect must not be able to hide a settled, whole-frame-pinned bomb
        (a run masking some OTHER rect has no masked pin that can fire)."""
        m = self.write(self.live((BOMB, "ee" * 32), (BOMB, "ee" * 32), (BOMB, "ee" * 32)))
        self.assertEqual(run(m)[0], "BOMB")

    def test_no_declared_rect_means_no_park_live(self):
        """An undeclared run behaves exactly as it did before #1370."""
        m = self.write([{"file": f"t{i:03d}.png", "sha256": h}
                        for i, h in enumerate(("aa" * 32, "bb" * 32, "cc" * 32))])
        self.assertEqual(run(m)[0], "CHANGING")


class ExitCodeContract(unittest.TestCase):
    """0/3/4 must mean what ss-slot-boot.sh's BOOT-VERDICT already makes them mean."""

    def write(self, hashes):
        tmp = Path(tempfile.mkdtemp()) / "manifest.json"
        tmp.write_text(json.dumps({"frames": [
            {"file": f"t{i:03d}.png", "sha256": h} for i, h in enumerate(hashes)]}))
        return tmp

    def test_match_exits_zero(self):
        m = self.write([PARK_WELCOME] * 3)
        self.assertEqual(run(m, "--expect", "PARK")[1], 0)

    def test_different_definite_verdict_exits_three(self):
        m = self.write([BOMB] * 3)
        self.assertEqual(run(m, "--expect", "PARK")[1], 3)

    def test_unsettled_is_inconclusive_four_never_a_pass(self):
        m = self.write([PARK_WELCOME, BOMB, PARK_WELCOME])
        self.assertEqual(run(m, "--expect", "PARK")[1], 4)

    def test_no_expectation_never_fails(self):
        m = self.write([BOMB] * 3)
        self.assertEqual(run(m)[1], 0)

    def test_settle_of_one_is_refused(self):
        """One frame cannot be 'unchanged'; allowing --settle 1 would make every
        single-capture run report a terminal state."""
        m = self.write([PARK_WELCOME])
        self.assertNotEqual(run(m, "--settle", "1")[1], 0)


class UnreadableManifest(unittest.TestCase):
    """A manifest that cannot be used is UNMEASURED with exit 5, never a traceback
    (exit 1) and never one of the 0/3/4 verdict codes."""

    def check(self, manifest, *args):
        verdict, code, stderr = run(manifest, *args)
        self.assertEqual(verdict, "UNMEASURED")
        self.assertEqual(code, 5)
        self.assertIn("SCREEN-VERDICT-REASON: manifest", stderr)
        self.assertIn("says nothing about the guest", stderr)
        self.assertNotIn("Traceback", stderr)
        return stderr

    def test_missing_manifest(self):
        missing = Path(tempfile.mkdtemp()) / "manifest.json"
        self.assertIn("cannot read it", self.check(missing))

    def test_empty_manifest(self):
        m = Path(tempfile.mkdtemp()) / "manifest.json"
        m.write_text("")
        self.assertIn("it is empty", self.check(m))

    def test_truncated_manifest(self):
        m = Path(tempfile.mkdtemp()) / "manifest.json"
        whole = json.dumps({"frames": [
            {"file": f"t{i:03d}.png", "sha256": PARK_WELCOME} for i in range(3)]})
        m.write_text(whole[: len(whole) // 2])
        self.assertIn("not valid JSON", self.check(m))

    def test_wrong_shape_manifest(self):
        m = Path(tempfile.mkdtemp()) / "manifest.json"
        m.write_text("[]")
        self.assertIn("not an object", self.check(m))
        m.write_text(json.dumps({"frames": "t000.png"}))
        self.assertIn("not a list of objects", self.check(m))

    def test_expectation_does_not_turn_it_into_a_verdict_code(self):
        missing = Path(tempfile.mkdtemp()) / "manifest.json"
        for expect in ("PARK", "BOMB", "CHANGING"):
            self.check(missing, "--expect", expect)

    def test_readable_manifest_keeps_its_exit_codes(self):
        m = Path(tempfile.mkdtemp()) / "manifest.json"
        m.write_text(json.dumps({"frames": []}))
        verdict, code, _ = run(m, "--expect", "PARK")
        self.assertEqual((verdict, code), ("CHANGING", 4))


class ArchivedRealRuns(unittest.TestCase):
    """The two real boots the classifier exists to tell apart (#1300, 2026-09-11)."""

    def check(self, stem, expected):
        manifest = EVIDENCE / f"{stem}-manifest.json"
        if not manifest.is_file():
            self.skipTest(absent(manifest))
        logs = sorted(EVIDENCE.glob(f"{stem}-*.boot.log"))
        args = ("--log", str(logs[0])) if logs else ()
        verdict, code, _ = run(manifest, *args)
        self.assertEqual(verdict, expected)

    def test_v0228_arm_is_classified_bomb(self):
        self.check("t1a-v0228", "BOMB")

    def test_v0227_arm_is_classified_park(self):
        self.check("t1b-v0227", "PARK")


class ArchivedLiveRun(unittest.TestCase):
    """The #1370 re-baseline, against the real captures it was measured on.

    The unit cases above drive the classifier with hand-written hashes; these cases run
    it over PNGs that came off the rig, so a change to the masking scheme (which the
    hash domain covers) or to the pinned rect fails here rather than silently making
    the pins unreachable. Loud SKIP, never a vacuous pass, if the evidence is not on
    this machine.
    """
    LIVE = dumps_root() / "i1370-screen-verdict-20260912"
    RECT = (96, 89, 448, 126)

    @staticmethod
    def region_digest():
        """Borrow ss-visual-capture.py's masker rather than reimplementing it."""
        import importlib.util
        spec = importlib.util.spec_from_file_location(
            "ss_visual_capture", TOOLS / "core/ss-visual-capture.py")
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        return module.region_digest

    def test_the_repainting_vm_on_arm_reads_park_live_end_to_end(self):
        manifest = self.LIVE / "a3" / "manifest.json"
        if not manifest.is_file():
            self.skipTest(absent(manifest))
        verdict, code, _ = run(manifest, "--expect", "PARK_LIVE")
        self.assertEqual(verdict, "PARK_LIVE")
        self.assertEqual(code, 0)

    def test_a_frozen_real_frame_through_the_live_rect_reads_park_not_park_live(self):
        """#1380, over real archived pixels rather than hand-written hashes.

        `a3/t008.png` IS the frozen picture a dead bridge leaves: its whole-frame
        sha256 is `21be039ec42e...`, the pre-#1369 park hash that #1379's bridge-dead
        control (R1: 39 `video_doio`, 514 ISI) sat on for its entire capture. Three
        captures of it, masked by the arm's own declared rect, must be PARK -- and must
        FAIL (exit 3) the profile's `SCREEN_EXPECT=PARK_LIVE`, because on this arm a
        stopped repaint is a finding. R1 itself archived no manifest; this reconstructs
        its frame shape from the same picture, which is the archived evidence there is.
        """
        frozen = self.LIVE / "a3" / "t008.png"
        if not frozen.is_file():
            self.skipTest(absent(frozen))
        blob = frozen.read_bytes()
        whole = hashlib.sha256(blob).hexdigest()
        self.assertEqual(whole, PARK_WELCOME)
        digest = self.region_digest()(blob, [self.RECT])
        self.assertEqual(digest["region_sha256"], MASKED_PARK)
        frames = [{"file": f"t{i:03d}.png", "sha256": whole,
                   "region_sha256": digest["region_sha256"],
                   "region_exclude_rects": [list(self.RECT)],
                   "region_hashed_pixel_fraction":
                       digest["region_hashed_pixel_fraction"]}
                  for i in range(3)]
        tmp = Path(tempfile.mkdtemp()) / "manifest.json"
        tmp.write_text(json.dumps({"frames": frames}))
        verdict, code, _ = run(tmp, "--expect", "PARK_LIVE")
        self.assertEqual(verdict, "PARK")
        self.assertEqual(code, 3)

    def test_the_archived_bomb_still_reads_bomb_through_the_live_rect(self):
        """The pinned MASKED bomb hash is derived from this PNG; if masking it stops
        producing that value, bomb detection on the repainting arm is gone."""
        bomb = EVIDENCE / "t1a-v0228-t015.png"
        if not bomb.is_file():
            self.skipTest(absent(bomb))
        digest = self.region_digest()(bomb.read_bytes(), [self.RECT])
        self.assertEqual(digest["region_sha256"], MASKED_BOMB)
        frames = [{"file": f"t{i:03d}.png", "sha256": BOMB,
                   "region_sha256": digest["region_sha256"],
                   "region_exclude_rects": [list(self.RECT)],
                   "region_hashed_pixel_fraction":
                       digest["region_hashed_pixel_fraction"]}
                  for i in range(3)]
        tmp = Path(tempfile.mkdtemp()) / "manifest.json"
        tmp.write_text(json.dumps({"frames": frames}))
        verdict, code, _ = run(tmp, "--expect", "PARK_LIVE")
        self.assertEqual(verdict, "BOMB")
        self.assertEqual(code, 3)

    def test_the_park_frames_masked_hash_is_not_the_bomb_one(self):
        """Both pictures are the 9.2 Welcome splash outside the rect; only the dialog
        separates them, and it must survive the mask."""
        park = self.LIVE / "a3" / "t140.png"
        if not park.is_file():
            self.skipTest(absent(park))
        digest = self.region_digest()(park.read_bytes(), [self.RECT])
        self.assertEqual(digest["region_sha256"], MASKED_PARK)
        self.assertNotEqual(digest["region_sha256"], MASKED_BOMB)




class LiveLinesFallback(unittest.TestCase):
    """#2245: a run whose UI-AUTH exit block is ABSENT (TERM drain; 9 of 21 armed
    runs on 2026-09-30) keeps its $AF0 record in AF0-LIVE lines (#2244). Rule 0 must
    read them for an error, and must never read them as clean."""

    FIX = TOOLS / "fixtures" / "ss-screen-verdict" / "t2-ready-clean"

    @staticmethod
    def live(*pairs, first="none", cap=False, holds=()):
        prev, out = first, ["[UI-AUTH] ARMED first-eligible-DR-callback"]
        for t_ms, to in pairs:
            out.append(f"[UI-AUTH] AF0-LIVE t_ms={t_ms} phase=1 from={prev} to={to}")
            prev = to
        out += [f"[UI-AUTH] AF0-LIVE HOLD t_ms={t} phase=1 value={prev} samples=600" for t in holds]
        if cap:
            out.append("[UI-AUTH] AF0-LIVE CAP lines=256 further transitions only in the exit block")
        return "\n".join(out) + "\n"

    def test_an_error_in_live_lines_is_an_error(self):
        d = SCREEN.dserr_from_log(self.live((0, "0000"), (100, "ffff"), (536100, "0002"), (536200, "0000")))
        self.assertEqual((d["status"], d["code"], d["source"]), ("error", "0002", "live"))
        self.assertAlmostEqual(d["onset_s"], 536.1)
        self.assertEqual(d["transitions"], ["0000", "ffff", "0002", "0000"])
        self.assertIn("source=AF0-LIVE lines (exit block absent)", SCREEN.dserr_summary(d))
        self.assertIn("first_error=0002 (dsAddressErr)", SCREEN.dserr_summary(d))

    def test_no_error_in_live_lines_is_never_clean(self):
        # A bare VM-on boot sampled only its first 0.1 s; the change stream cannot
        # prove coverage, so "no error seen" is unmeasured with the span stated.
        d = SCREEN.dserr_from_log(self.live((0, "0000"), (100, "ffff"), holds=(60100, 120100)))
        self.assertEqual(d["status"], "unmeasured")
        summary = SCREEN.dserr_summary(d)
        self.assertIn("up to 120s after the first sample", summary)
        self.assertIn("never certify clean", summary)

    def test_a_cap_or_a_truncated_start_never_hides_an_error(self):
        d = SCREEN.dserr_from_log(self.live((0, "0000"), (100, "000a"), cap=True))
        self.assertEqual((d["status"], d["code"]), ("error", "000a"))
        self.assertIn("live lines capped", SCREEN.dserr_summary(d))
        # A log whose first surviving line is the error CLEARING still counts it.
        d = SCREEN.dserr_from_log(self.live((9000, "0000"), first="0003"))
        self.assertEqual((d["status"], d["code"]), ("error", "0003"))
        self.assertEqual(d["transitions"], ["0003", "0000"])

    def test_a_truncated_exit_block_falls_back_to_live_lines(self):
        # BEGIN printed, killed before END: its error records are gone, the live lines
        # are not. (Trigger is END absent, not BEGIN absent.)
        text = self.live((0, "0000"), (7000, "000b")) + \
            "[UI-AUTH] BEGIN end=CPU_SNAPSHOT ns=1\n[UI-AUTH] PHASE shadow_active=0 witness=1\n"
        d = SCREEN.dserr_from_log(text)
        self.assertEqual((d["status"], d["code"], d["source"]), ("error", "000b", "live"))
        complete = text + "[UI-AUTH] END end=CPU_SNAPSHOT delivery=UNVERIFIED\n"
        self.assertEqual(SCREEN.dserr_from_log(complete)["status"], "unmeasured")

    def test_a_post_cap_hold_line_can_carry_the_error(self):
        text = self.live((0, "0000"), (100, "ffff"), cap=True) + \
            "[UI-AUTH] AF0-LIVE HOLD t_ms=90000 phase=1 value=0002 samples=600\n"
        d = SCREEN.dserr_from_log(text)
        self.assertEqual((d["status"], d["code"]), ("error", "0002"))
        self.assertAlmostEqual(d["onset_s"], 90.0)

    def test_onset_is_the_earliest_error(self):
        d = SCREEN.dserr_from_log(self.live((0, "0000"), (3000, "0001"), (9000, "000a")))
        self.assertEqual((d["code"], d["onset_s"]), ("0001", 3.0))

    def test_malformed_from_is_not_an_error(self):
        self.assertIsNone(SCREEN._dserr_from_live(
            "[UI-AUTH] AF0-LIVE t_ms=1 phase=0 from=abc_ to=0000\n"))

    def test_a_cut_off_exit_block_is_never_clean(self):
        # #2251: BEGIN, surviving non-error STATE samples, no FIRST_ERROR records, no END.
        state = ("[UI-AUTH] BEGIN end=CPU_SNAPSHOT ns=1\n"
                 "[UI-AUTH] RECORD phase=0 kind=STATE index=0 ns=1000000000 witness=1\n"
                 "[UI-AUTH] BYTES field=candidate_AF0 address=00000af0 length=2 status=1 domain=1 hex=0000\n"
                 "[UI-AUTH] RECORD phase=0 kind=STATE index=1 ns=2000000000 witness=2\n"
                 "[UI-AUTH] BYTES field=candidate_AF0 address=00000af0 length=2 status=1 domain=1 hex=ffff\n")
        d = SCREEN.dserr_from_log(state)
        self.assertEqual((d["status"], d["exit_block"]), ("unmeasured", "incomplete"))
        self.assertIn("exit_block=incomplete", SCREEN.dserr_summary(d))
        self.assertIn("not a clean reading", SCREEN.dserr_summary(d))
        # A live error rescues the reading; a complete block keeps today's answer.
        d = SCREEN.dserr_from_log(self.live((0, "0000"), (8000, "000a")) + state)
        self.assertEqual((d["status"], d["code"], d["exit_block"]), ("error", "000a", "incomplete"))
        self.assertIn("exit block cut off", SCREEN.dserr_summary(d))
        self.assertNotIn("absent", SCREEN.dserr_summary(d))
        done = state + "[UI-AUTH] END end=CPU_SNAPSHOT delivery=UNVERIFIED\n"
        self.assertEqual(SCREEN.dserr_from_log(done)["status"], "clean")
        # Two blocks in one log: a complete one then a cut one (either order) is still cut.
        self.assertEqual(SCREEN.dserr_from_log(done + state)["exit_block"], "incomplete")
        self.assertEqual(SCREEN.dserr_from_log(done + state)["status"], "unmeasured")
        # BEGIN with no readable sample at all is also reported as cut off.
        d = SCREEN.dserr_from_log("[UI-AUTH] BEGIN end=CPU_SNAPSHOT ns=1\n")
        self.assertEqual((d["status"], d.get("exit_block")), ("unmeasured", "incomplete"))
        # A surviving error in a cut block is still an error, marked as from a cut block.
        cut_err = state.replace("hex=ffff", "hex=0003")
        d = SCREEN.dserr_from_log(cut_err)
        self.assertEqual((d["status"], d["code"], d["exit_block"]), ("error", "0003", "incomplete"))
        self.assertIn("exit_block=incomplete", SCREEN.dserr_summary(d))

    def test_the_exit_block_wins_when_present(self):
        # Live lines are a fallback only: a log with an exit block is read exactly as
        # before, whatever its live lines say.
        # (The committed fixture is an excerpt: it keeps the exit block's candidate_AF0
        # samples but not its BEGIN line. Readable exit samples alone suffice.)
        exit_block = self.FIX.joinpath("boot.log").read_text(errors="replace")
        self.assertIn("BYTES field=candidate_AF0", exit_block)
        before = SCREEN.dserr_from_log(exit_block)
        after = SCREEN.dserr_from_log(self.live((0, "0000"), (5, "000a")) + exit_block)
        self.assertEqual(before, after)
        self.assertNotIn("source", after)

    def run_with_log(self, text):
        tmp = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, tmp, ignore_errors=True)
        shutil.copy(self.FIX / "manifest.json", tmp / "manifest.json")
        (tmp / "boot.log").write_text(text)
        return run(tmp / "manifest.json")

    def test_end_to_end_a_live_error_vetoes_the_pixels(self):
        original = self.FIX.joinpath("boot.log").read_text(errors="replace")
        no_exit = "".join(l for l in original.splitlines(True) if not l.startswith("[UI-AUTH]"))
        baseline, _, _ = run(self.FIX / "manifest.json")
        self.assertNotEqual(baseline, "BOMB")
        clean_live, _, err = self.run_with_log(no_exit + self.live((0, "0000"), (100, "ffff")))
        self.assertEqual(clean_live, baseline, "live lines without an error must not move the pixel verdict")
        self.assertIn("never certify clean", err)
        bombed, rc, err = self.run_with_log(no_exit + self.live((0, "0000"), (100, "ffff"), (5000, "0002")))
        self.assertEqual(bombed, "BOMB")
        self.assertIn("source=AF0-LIVE lines", err)


class UnauthenticatedProfile(unittest.TestCase):
    """#1653: on a profile where the pixel verdict has been MEASURED to be noise,
    the tool refuses to emit one rather than emitting it with a caveat.

    Counter-identical control runs on heavy-finder-v0227-vmon returned PARK vs
    CHANGING -- every counter agreed and the pixels did not. A warning does not
    survive contact with a fast number on stdout; withholding the number does.
    """

    def _manifest(self, tmp):
        """Two identical frames: on any authenticated profile this is a clean PARK."""
        d = Path(tmp)
        sha = PARK_WELCOME
        frames = [{"t": 30, "png": "a.png", "sha256": sha},
                  {"t": 60, "png": "b.png", "sha256": sha}]
        m = d / "manifest.json"
        m.write_text(json.dumps({"frames": frames}) + "\n")
        return m

    def test_refuses_on_a_recorded_profile(self):
        with tempfile.TemporaryDirectory() as tmp:
            m = self._manifest(tmp)
            verdict, rc, err = run(m, "--profile", "heavy-finder-v0227-vmon")
            self.assertEqual(verdict, "NOT-AUTHENTICATED")
            self.assertEqual(rc, 4, "refusal is INCONCLUSIVE, not a pass and not a fail")
            self.assertIn("#1653", err)
            self.assertIn("$AF0", err, "must redirect the reader to a real instrument")

    def test_unknown_profile_still_gets_a_verdict(self):
        """Refuse only where a matched pair actually failed -- never on suspicion."""
        with tempfile.TemporaryDirectory() as tmp:
            m = self._manifest(tmp)
            verdict, _rc, _err = run(m, "--profile", "some-other-profile")
            self.assertNotEqual(verdict, "NOT-AUTHENTICATED")

    def test_absent_profile_still_gets_a_verdict(self):
        """Callers that pass no profile are unaffected -- no silent downgrade."""
        with tempfile.TemporaryDirectory() as tmp:
            m = self._manifest(tmp)
            verdict, _rc, _err = run(m)
            self.assertNotEqual(verdict, "NOT-AUTHENTICATED")


class DSErrCodeVeto(unittest.TestCase):
    """#1969: a run whose DSErrCode [$AF0] went to an error code is BOMB, whatever
    the pixels say.

    The pixel matcher pins whole alert frames, and a "Sorry, a system error
    occurred" alert that never finished drawing matches no pin. On 2026-09-23 it
    missed every #1937 bomb: each of the six retained negatives below ends on a
    half-drawn alert and was scored PARK_LIVE -- a PASS against the profile's
    SCREEN_EXPECT=PARK_LIVE. The fixtures are the real manifests' frame hashes and
    the boot-log lines the verdict reads (see each boot.log's header for its source).

    DSErrCode records transitions, and 0000 -> ffff is the ROM initialising it, not
    an error; the positives are real [READY] runs whose $AF0 went 0000 -> ffff -> 0000.
    """
    FIX = TOOLS / "fixtures" / "ss-screen-verdict"
    # fixture -> (code, the name the reason must carry)
    NEGATIVES = {
        "n1-0002-pre-sysv": ("0002", "dsAddressErr"),
        "o1-0002-pre-sysv": ("0002", "dsAddressErr"),
        "q1c-0002-pre-sysv": ("0002", "dsAddressErr"),
        "b2-0002-pre-sysv": ("0002", "dsAddressErr"),
        "vc-0002-pre-sysv": ("0002", "dsAddressErr"),
        "a1-0003-pre-sysv": ("0003", "dsIllInstErr"),
    }
    # Onset seconds after the first UI-AUTH sample, as the #1937 census
    # (i1937-onset-20260923/af0_times.py) printed them for the same logs.
    ONSET = {"n1-0002-pre-sysv": "269.2s", "o1-0002-pre-sysv": "168.5s",
             "q1c-0002-pre-sysv": "340.5s", "b2-0002-pre-sysv": "218.1s",
             "vc-0002-pre-sysv": "490.6s", "a1-0003-pre-sysv": "320.5s"}
    PROFILE = "heavy-finder-v0227-vmon"

    def manifest(self, name):
        m = self.FIX / name / "manifest.json"
        self.assertTrue(m.is_file(), f"committed fixture missing: {m}")
        # The log IS the measurement here; without it every case silently becomes a
        # pixel-only run. `*.log` is gitignored, so these were force-added.
        log = m.parent / "boot.log"
        self.assertTrue(log.is_file(), f"committed fixture log missing: {log}")
        return m

    @staticmethod
    def log_run(text, frames):
        tmp = Path(tempfile.mkdtemp())
        (tmp / "boot.log").write_text(text)
        m = tmp / "manifest.json"
        m.write_text(json.dumps({"frames": frames}))
        return m

    @staticmethod
    def af0(*codes, ns0=1_000_000_000_000, step_s=10):
        out = []
        for i, c in enumerate(codes):
            out.append(f"[UI-AUTH] RECORD phase=0 kind=STATE index={i} "
                       f"ns={ns0 + i * step_s * 1_000_000_000} witness={i + 1}")
            out.append("[UI-AUTH] BYTES field=candidate_AF0 address=00000af0 "
                       f"length=2 status=1 domain=1 hex={c}")
        return "\n".join(out) + "\n"

    def test_first_error_records_are_ordered_by_sample_time(self):
        first = self.af0("0000", "0002", "0000", ns0=1_000_000_000_000)
        last = ("[UI-AUTH] RECORD phase=0 kind=LAST_SAMPLED_STATE index=0 "
                "ns=1040000000000 witness=5\n"
                "[UI-AUTH] BYTES field=candidate_AF0 address=00000af0 "
                "length=2 status=1 domain=1 hex=000a\n")
        retained = ("[UI-AUTH] RECORD phase=0 kind=FIRST_ERROR_CODE index=2 "
                    "ns=1010000000000 witness=2\n"
                    "[UI-AUTH] BYTES field=candidate_AF0 address=00000af0 "
                    "length=2 status=1 domain=1 hex=0002\n")
        result = SCREEN.dserr_from_log(first + last + retained)
        self.assertEqual(result["transitions"], ["0000", "0002", "0000", "000a"])

    def test_retained_half_drawn_bombs_are_bomb_not_park_live(self):
        for name, (code, label) in self.NEGATIVES.items():
            with self.subTest(run=name):
                verdict, rc, err = run(self.manifest(name), "--expect", "PARK_LIVE")
                self.assertEqual(verdict, "BOMB")
                self.assertEqual(rc, 3, "a bomb must FAIL a PARK_LIVE expectation")
                self.assertIn(code, err)
                self.assertIn(label, err)
                self.assertIn(self.ONSET[name], err)

    def test_the_veto_is_not_withheld_on_an_unauthenticated_profile(self):
        """The refusal withholds a PIXEL verdict; DSErrCode is not pixels. The
        i1650 baseline bomb was reported NOT-AUTHENTICATED and never as a bomb."""
        for name in self.NEGATIVES:
            with self.subTest(run=name):
                verdict, rc, _err = run(self.manifest(name), "--profile", self.PROFILE,
                                        "--expect", "PARK_LIVE")
                self.assertEqual(verdict, "BOMB")
                self.assertEqual(rc, 3)

    def test_ready_then_an_error_code_is_not_finder(self):
        """Q1b logged [SYSV] and [READY] and then $AF0 went to 0002 (and flapped)."""
        verdict, rc, err = run(self.manifest("q1b-ready-then-0002"), "--expect", "FINDER")
        self.assertEqual(verdict, "BOMB")
        self.assertEqual(rc, 3)
        self.assertIn("495.1s", err)
        self.assertIn("[READY]", err, "the reason must say the log also reached [READY]")

    def test_clean_ready_runs_stay_finder(self):
        for name in ("t4-ready-clean", "t2-ready-clean"):
            with self.subTest(run=name):
                verdict, rc, err = run(self.manifest(name), "--expect", "FINDER")
                self.assertEqual(verdict, "FINDER")
                self.assertEqual(rc, 0)
                self.assertIn("SCREEN-VERDICT-DSERR: status=clean", err)
                self.assertIn("0000>ffff>0000", err)

    def test_initialisation_alone_is_not_an_error(self):
        m = self.log_run(self.af0("0000", "ffff"), [{"sha256": PARK_WELCOME}] * 3)
        verdict, _rc, err = run(m)
        self.assertEqual(verdict, "PARK")
        self.assertIn("SCREEN-VERDICT-DSERR: status=clean", err)

    def test_line_f_is_named(self):
        m = self.log_run(self.af0("0000", "ffff", "000a"), [{"sha256": PARK_WELCOME}] * 3)
        verdict, _rc, err = run(m)
        self.assertEqual(verdict, "BOMB")
        self.assertIn("dsLineFErr", err)
        self.assertIn("20.0s", err)

    def test_an_unnamed_code_still_vetoes(self):
        """Any value other than 0000/ffff is an error; the name table is for readers."""
        m = self.log_run(self.af0("0000", "ffff", "0071"), [{"sha256": PARK_WELCOME}] * 3)
        self.assertEqual(run(m)[0], "BOMB")

    def test_a_transient_error_still_vetoes(self):
        """T1's shape: 0003 then back to 0000. The code was raised; the run is not healthy."""
        log = "[SYSV] osVersion=0x0922\n[READY] desktop settled\n" + \
            self.af0("0000", "ffff", "0000", "0003", "0000")
        m = self.log_run(log, [])
        self.assertEqual(run(m)[0], "BOMB")

    def test_samples_without_timestamps_still_veto(self):
        """An excerpt with no RECORD lines has no onset time; that is reported, not guessed."""
        log = "\n".join("[UI-AUTH] BYTES field=candidate_AF0 address=00000af0 length=2 "
                        f"status=1 domain=1 hex={c}" for c in ("0000", "ffff", "0002")) + "\n"
        m = self.log_run(log, [{"sha256": PARK_WELCOME}] * 3)
        verdict, _rc, err = run(m)
        self.assertEqual(verdict, "BOMB")
        self.assertIn("time unknown", err)

    def test_unreadable_samples_are_not_measurements(self):
        """status!=1 means the read failed; it can neither veto nor clear."""
        log = ("[UI-AUTH] BYTES field=candidate_AF0 address=00000af0 length=2 "
               "status=5 domain=1 hex=\n")
        m = self.log_run(log, [{"sha256": PARK_WELCOME}] * 3)
        verdict, _rc, err = run(m)
        self.assertEqual(verdict, "PARK")
        self.assertIn("SCREEN-VERDICT-DSERR: status=unmeasured", err)

    def test_no_ui_auth_is_reported_unmeasured_and_pixels_decide(self):
        m = self.log_run("[SYSV] osVersion=0x0922\n", [{"sha256": BOMB}] * 3)
        verdict, _rc, err = run(m)
        self.assertEqual(verdict, "BOMB")
        self.assertIn("SCREEN-VERDICT-DSERR: status=unmeasured", err)
        m = self.log_run("[SYSV] osVersion=0x0922\n", [{"sha256": PARK_WELCOME}] * 3)
        self.assertEqual(run(m)[0], "PARK")

    def test_unmeasured_or_clean_dserr_does_not_lift_the_refusal(self):
        """Only a MEASURED error overrides NOT-AUTHENTICATED; absence proves nothing."""
        m = self.log_run("", [{"sha256": PARK_WELCOME}] * 3)
        self.assertEqual(run(m, "--profile", self.PROFILE)[0], "NOT-AUTHENTICATED")
        m = self.log_run(self.af0("0000", "ffff"), [{"sha256": PARK_WELCOME}] * 3)
        self.assertEqual(run(m, "--profile", self.PROFILE)[0], "NOT-AUTHENTICATED")


def _encode_png(width: int, height: int, color_type: int, rows: list[bytes]) -> bytes:
    """Minimal stdlib 8-bit PNG writer (color types: 0=Gray, 2=RGB, 4=LA, 6=RGBA)."""
    import struct
    import zlib

    def chunk(kind: bytes, data: bytes) -> bytes:
        return (struct.pack(">I", len(data)) + kind + data
                + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF))

    raw = b"".join(b"\x00" + r for r in rows)
    ihdr = struct.pack(">IIBBBBB", width, height, 8, color_type, 0, 0, 0)
    return (b"\x89PNG\r\n\x1a\n"
            + chunk(b"IHDR", ihdr)
            + chunk(b"IDAT", zlib.compress(raw))
            + chunk(b"IEND", b""))


class IconSearchBomb(unittest.TestCase):
    """Icon-search BOMB rule (Copland-Revamped technique) with $AF0 veto strictly first."""

    @staticmethod
    def _render_frame(width: int, height: int, *, color_type: int = 2,
                      bg: tuple[int, ...] = (221, 221, 221),
                      fg: tuple[int, ...] = (0, 0, 0),
                      stamp_bomb_at: tuple[int, int] | None = None,
                      stripes: bool = False) -> bytes:
        ch = {0: 1, 2: 3, 4: 2, 6: 4}[color_type]
        bg_px = bytes(bg[:ch])
        fg_px = bytes(fg[:ch])
        rows = [bytearray(bg_px * width) for _ in range(height)]
        if stripes:
            for y in range(0, height, 4):
                for x in range(10, width - 10, 6):
                    rows[y][x * ch:(x + 2) * ch] = fg_px * 2
        if stamp_bomb_at is not None:
            ox, oy = stamp_bomb_at
            for ty, line in enumerate(SCREEN.BOMB_ICON_32X32):
                for tx, bit in enumerate(line):
                    px = fg_px if bit == "#" else bg_px
                    rows[oy + ty][(ox + tx) * ch:(ox + tx + 1) * ch] = px
        return _encode_png(width, height, color_type, [bytes(r) for r in rows])

    def _write_run(self, pngs: list[tuple[str, bytes]], log_text: str = "",
                   *, live_rect: bool = False) -> Path:
        tmp = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, tmp, ignore_errors=True)
        frames = []
        for idx, (name, blob) in enumerate(pngs):
            (tmp / name).write_bytes(blob)
            entry: dict[str, object] = {
                "file": name,
                "sha256": hashlib.sha256(blob).hexdigest(),
            }
            if live_rect:
                entry["region_sha256"] = f"unpinned-region-{idx // 2}"
                entry["region_exclude_rects"] = LIVE_RECT
                entry["region_hashed_pixel_fraction"] = 0.85
            frames.append(entry)
        manifest = tmp / "manifest.json"
        manifest.write_text(json.dumps({"frames": frames}))
        (tmp / "boot.log").write_text(log_text)
        return manifest

    def test_dserr_veto_stays_strictly_first_over_icon_search(self):
        """When $AF0 is an error AND the bomb icon appears on screen, Rule 0 wins."""
        blob = self._render_frame(160, 120, color_type=2, stamp_bomb_at=(40, 30))
        log = ("\n".join("[UI-AUTH] BYTES field=candidate_AF0 address=00000af0 length=2 "
                         f"status=1 domain=1 hex={c}" for c in ("0000", "ffff", "0002"))
               + "\n")
        m = self._write_run([("t000.png", blob), ("t001.png", blob), ("t002.png", blob)], log)
        verdict, rc, out = run(m)
        self.assertEqual(verdict, "BOMB")
        self.assertEqual(rc, 0)
        self.assertIn("DSErrCode [$AF0] veto:", out)
        # Verify the underlying non-veto reason still detected icon search as well:
        self.assertIn("bomb icon matched", out)

    def test_icon_search_detects_unpinned_bomb_across_depths_and_positions(self):
        """An unpinned bomb icon at arbitrary coordinates/depth reads BOMB without $AF0."""
        for color_type, bg, fg, pos in (
            (0, (240,), (10,), (12, 8)),                 # 8-bit grayscale on near-white
            (4, (221, 255), (0, 255), (90, 60)),         # Gray + alpha on Platinum gray
            (2, (221, 221, 221), (0, 0, 0), (110, 75)),  # 24-bit RGB
            (6, (255, 255, 255, 255), (15, 15, 15, 255), (5, 5)),  # 32-bit RGBA
        ):
            blob = self._render_frame(160, 120, color_type=color_type, bg=bg, fg=fg,
                                      stamp_bomb_at=pos, stripes=True)
            m = self._write_run([("t000.png", blob), ("t001.png", blob), ("t002.png", blob)])
            verdict, rc, out = run(m, "--expect", "PARK")
            self.assertEqual(verdict, "BOMB", f"color_type={color_type} failed: {out}")
            self.assertEqual(rc, 3)
            self.assertIn("bomb icon", out)

    def test_icon_search_catches_unsettled_or_live_rect_bomb(self):
        """Even with fewer than --settle frames or a live-paint mask, a bomb icon reads BOMB."""
        clean = self._render_frame(120, 100, color_type=2, stripes=True)
        bomb = self._render_frame(120, 100, color_type=2, stamp_bomb_at=(44, 34))
        m_short = self._write_run([("t000.png", bomb)])
        self.assertEqual(run(m_short)[0], "BOMB")

        m_live = self._write_run([("t000.png", clean), ("t001.png", clean), ("t002.png", bomb)],
                                 live_rect=True)
        self.assertEqual(run(m_live)[0], "BOMB")

    def test_normal_screens_without_bomb_icon_do_not_false_positive(self):
        """Plain/striped/checkerboard PNGs without the bomb icon settle to PARK, not BOMB."""
        normal = self._render_frame(160, 120, color_type=2, stripes=True)
        m = self._write_run([("t000.png", normal), ("t001.png", normal), ("t002.png", normal)])
        verdict, rc, _out = run(m)
        self.assertEqual(verdict, "PARK")
        self.assertEqual(rc, 0)

    def test_truncated_png_does_not_crash_icon_search(self):
        """A truncated PNG chunk raising struct.error is ignored cleanly rather than crashing."""
        valid = self._render_frame(160, 120, color_type=2, stripes=True)
        # PNG signature + truncated 2-byte IHDR chunk triggers struct.error during chunk unpacking.
        truncated = b"\x89PNG\r\n\x1a\n\x00\x00"
        m = self._write_run([("t000.png", valid), ("t001.png", valid), ("t002.png", truncated)])
        self.assertIsNone(SCREEN._find_bomb_icon_in_frames(
            [{"file": "t002.png", "sha256": hashlib.sha256(truncated).hexdigest()}], m.parent
        ))
        verdict, rc, _out = run(m)
        self.assertEqual(verdict, "CHANGING")
        self.assertEqual(rc, 0)


if __name__ == "__main__":
    unittest.main()
