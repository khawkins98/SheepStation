#!/usr/bin/env python3
"""Source contract tests for the #634 existing-VM display policy boundary."""

from pathlib import Path
import subprocess
import tempfile
import unittest

from source_audit import SourceAuditCase, read_source


ROOT = Path(__file__).resolve().parents[2]
PREFS = ROOT / "SheepShaver" / "src" / "prefs_items.cpp"
SDL3 = ROOT / "shared" / "SDL" / "video_sdl3.cpp"
VM = ROOT / "SheepStation" / "src-tauri" / "src" / "vm.rs"
# The UI half searches the whole TypeScript tree instead of one file. It used to pin
# SheepStation/src/main.ts; #815 split that file and #828 moved the policy into
# settings/sections.ts, so the assertion failed as "literal not found in <the whole file>".
# That reads as stale-test maintenance, and the genuine regression underneath it (#855) rode
# in behind it. Locate the subject by content, and fail loudly and specifically when it
# cannot be located at all.
UI_SRC = ROOT / "SheepStation" / "src"
# The one module allowed to decide what an absent preference means, and its behavioural tests.
POLICY = UI_SRC / "settings" / "pref-policy.ts"
POLICY_TEST = UI_SRC / "settings" / "pref-policy.test.ts"


def ui_sources():
    return sorted(p for p in UI_SRC.rglob("*.ts") if p.is_file())


def policy_function(name):
    """The code lines of one exported function in pref-policy.ts, comments dropped.

    Comments are stripped because a rationale comment naming `video_mode_list` would otherwise
    trip the assertion that the mode list cannot reach this decision -- and the rationale is
    exactly where that name belongs.
    """
    if not POLICY.exists():
        raise AssertionError(
            "COULD NOT FIND THE CODE UNDER TEST -- this is not a stale literal.\n"
            "  missing: {}\n"
            "If the absent-key policy moved, re-point this test at it. If it was inlined back "
            "into the renderers, that is the #855 shape returning.".format(POLICY.relative_to(ROOT))
        )
    lines = [text for _, text in code_lines(POLICY.read_text())]
    start = next((i for i, t in enumerate(lines) if "export function {}(".format(name) in t), None)
    if start is None:
        raise AssertionError(
            "COULD NOT FIND THE CODE UNDER TEST -- this is not a stale literal.\n"
            "  looking for: export function {}(\n"
            "  in:          {}\n"
            "If it was renamed, re-point this test. If it was DELETED, the absent-key rule it "
            "carried went with it -- see #855.".format(name, POLICY.relative_to(ROOT))
        )
    end = next((i for i in range(start + 1, len(lines)) if lines[i].startswith("}")), len(lines))
    return "\n".join(lines[start:end + 1])


def code_lines(text):
    """(1-based lineno, line) for code lines only, comments and blanks dropped.

    Comments are stripped so an explanatory comment cannot pad a fallback outside the
    window an assertion looks at -- which is precisely how the #855 coupling stayed hidden.
    """
    out = []
    in_block = False
    for lineno, raw in enumerate(text.splitlines(), 1):
        line = raw.strip()
        if in_block:
            if "*/" in line:
                in_block = False
            continue
        if line.startswith("/*"):
            if "*/" not in line:
                in_block = True
            continue
        if not line or line.startswith("//") or line.startswith("*") or line.startswith("<!--"):
            continue
        out.append((lineno, raw))
    return out


class VideoModePolicySourceTests(SourceAuditCase):
    @classmethod
    def setUpClass(cls):
        cls.prefs = read_source(PREFS)
        cls.sdl3 = read_source(SDL3)
        cls.vm = read_source(VM)
        cls.ui_files = {p: read_source(p) for p in ui_sources()}

    def ui_lines_containing(self, needle, subject):
        """Every UI source line containing `needle`, or a loud failure naming the subject."""
        hits = [
            (path, lineno, line)
            for path, text in self.ui_files.items()
            for lineno, line in code_lines(text)
            if needle in line
        ]
        if not hits:
            self.fail(
                "COULD NOT FIND THE CODE UNDER TEST -- this is not a stale literal.\n"
                "  looking for: {}\n"
                "  which is:    {}\n"
                "  searched:    {} TypeScript files under {}\n"
                "If that code moved or was renamed, re-point this test at it. If it was "
                "DELETED, the display policy it enforced went with it -- see #855.".format(
                    needle, subject, len(self.ui_files), UI_SRC
                )
            )
        return hits

    def test_core_defaults_preserve_existing_behavior(self):
        self.assertIn('PrefsAddBool("dynamic_resize", false);', self.prefs)
        self.assertIn('PrefsAddString("video_mode_list", "legacy");', self.prefs)

    def test_legacy_table_ids_are_resolved_before_publication(self):
        """Execute each backend's real add_mode with legacy and catalogue callers.

        The policy-list unit cannot catch mismatched IDs introduced downstream
        in add_mode. Stub only host mode admission and the output vector here.
        """
        header = read_source(ROOT / "SheepShaver/src/include/video.h")
        start = header.index("enum {\t// viAppleID")
        apple_ids = header[start:header.index("};", start) + 2]

        def function(source, signature):
            start = source.index(signature)
            end = source.index("\n}", start) + 2
            return source[start:end]

        harness = r"""
#include <vector>
#include <cassert>
#define SHEEPSHAVER 1
typedef int video_depth;
struct VIDEO_MODE { int viType, x, y, resolution, row_bytes, depth; };
std::vector<VIDEO_MODE> VideoModes;
#define VIDEO_MODE_X mode.x
#define VIDEO_MODE_Y mode.y
#define VIDEO_MODE_RESOLUTION mode.resolution
#define VIDEO_MODE_ROW_BYTES mode.row_bytes
#define VIDEO_MODE_DEPTH mode.depth
static bool has_mode(int, int, int, int) { return true; }
"""
        checks = r"""
int main() {
    add_mode(1, 640, 480, 0x80, 2560, 6);
    assert(VideoModes.back().resolution == APPLE_640x480);
    assert(VideoModes.back().resolution >= APPLE_ID_MIN);
    add_mode(1, 800, 600, 0x82, 3200, 6);
    assert(VideoModes.back().resolution == APPLE_800x600);
    add_mode(1, 1920, 1080, APPLE_1920x1080, 7680, 6);
    assert(VideoModes.back().resolution == APPLE_1920x1080);
    add_mode(1, 1470, 956, 0x80, 5880, 6);
    assert(VideoModes.back().resolution == APPLE_CUSTOM);
}
"""
        with tempfile.TemporaryDirectory() as directory:
            fixture = Path(directory) / "mode_ids.cpp"
            binary = Path(directory) / "mode_ids"
            for backend in ("video_sdl.cpp", "video_sdl2.cpp", "video_sdl3.cpp"):
                with self.subTest(backend=backend):
                    source = read_source(ROOT / "shared/SDL" / backend)
                    fixture.write_text(harness + apple_ids + "\n" +
                        function(source, "static int find_apple_resolution(") + "\n" +
                        function(source, "static void add_mode(") + checks)
                    compiled = subprocess.run(
                        ["c++", "-std=c++11", str(fixture), "-o", str(binary)],
                        capture_output=True, text=True, timeout=120)
                    self.assertEqual(compiled.returncode, 0, compiled.stderr)
                    subprocess.run([str(binary)], check=True, capture_output=True, timeout=5)

    def test_environment_override_is_validated_and_precedes_preference(self):
        policy = self.sdl3[
            self.sdl3.index('const char *pref_policy = PrefsFindString("video_mode_list")') :
            self.sdl3.index('if (display_type == DISPLAY_WINDOW && classic)')
        ]
        self.assertIn('getenv("NS_VIDEO_MODE_LIST")', policy)
        self.assertIn('strcmp(mode_policy, "full") == 0', policy)
        self.assertIn('strcmp(mode_policy, "legacy") != 0', policy)
        self.assertIn('using legacy mode list', policy)

    def test_new_vm_creation_uses_full_modes_with_driver_backed_follow(self):
        defaults = self.vm[
            self.vm.index("const NEWWORLD_USER_PREF_DEFAULTS") :
            self.vm.index("fn make_vm_id")
        ]
        self.assertNotIn("dynamic_resize", defaults)
        self.assertNotIn("video_mode_list", defaults)
        creation = self.vm[self.vm.index("pub fn create_profile") : self.vm.index("pub fn import_from_prefs_file")]
        # New managed Ps Macs follow the host through their live driver catalogue;
        # the generated Default Display catalogue remains a separate setting.
        self.assertIn('prefs.push_str("dynamic_resize true\\n")', creation)
        self.assertIn('prefs.push_str("video_mode_list full\\n")', creation)

    def test_intermediate_follow_profiles_are_migrated_to_full(self):
        normalize = self.vm[
            self.vm.index("pub fn normalize_newworld_prefs") :
            self.vm.index("fn normalize_newworld_prefs_for_profile")
        ]
        self.assertIn('pf.get("dynamic_resize") == Some("true")', normalize)
        self.assertIn('pf.get("video_mode_list").is_none()', normalize)
        self.assertIn('pf.set("video_mode_list", "full")', normalize)

    def test_ui_absent_key_policy_is_decided_in_one_tested_place(self):
        """Every UI read of these keys must hand the raw value to pref-policy.ts.

        What this protects, for whoever moves this code next: prefs_items.cpp defaults
        dynamic_resize to false and VideoRequestDynamicMode() drops every request when it is
        off, and SheepStation deliberately does NOT seed the key into existing profiles. So
        the Macs an absent-key fallback would apply to are exactly the Macs the emulator will
        not follow for. #828 inferred On from `video_mode_list == "full"`, which made the
        settings screen report a policy the emulator was not using and made the Console snap
        the window back over a drag the guest never honoured.

        The SEMANTIC ("" -> off, decided without the mode list) is now asserted behaviourally in
        pref-policy.test.ts, which cannot be disabled by moving code. What is left here is the
        half vitest cannot see: that no call site re-derives the answer for itself. A renderer
        that inlines its own ternary again would pass every unit test in the suite.

        TWO rules, because the first alone is not enough -- proven, not assumed. Requiring only
        that the raw value reach a policy function still admits

            followWindowSizeOn(getPref("dynamic_resize")) || videoModeListIsFull(getPref("video_mode_list"))

        which is #855 exactly, reassembled at the call site out of the compliant parts. So a line
        that calls a policy function must ALSO be uncontaminated: one pref key, and no combinator
        to join a second answer onto it.
        """
        # Rule 1 -- every read is handed straight across the boundary. Accepted sinks per key:
        # the policy function itself, or the named field of the input object one of them takes.
        # Both pass the RAW string; what must not appear is a comparison at the call site.
        for key, sinks in (
            ("dynamic_resize", ("followWindowSizeOn(", "storedDynamicResize:")),
            ("video_mode_list", ("videoModeListIsFull(", "videoModeListPolicy(")),
            ("hardcursor", ("hardwareCursorOn(",)),
        ):
            needle = 'getPref("{}")'.format(key)
            for path, lineno, line in self.ui_lines_containing(
                needle, "the {} absent-key policy".format(key)
            ):
                if path in (POLICY, POLICY_TEST):
                    continue  # the policy module decides; its own tests may exercise it freely
                self.assertTrue(
                    any(sink in line for sink in sinks),
                    "{}:{}: {} must be handed to pref-policy.ts ({}), not resolved here. One "
                    "place decides what an absent key means, and that place has behavioural "
                    "tests (see #855).\n{}".format(
                        path.relative_to(ROOT), lineno, needle,
                        " or ".join(s.rstrip("(:") for s in sinks), line.strip()
                    ),
                )

        # Rule 2 -- a policy call stands alone. Its answer is the answer.
        for call, own_key in (
            ("followWindowSizeOn(", "dynamic_resize"),
            ("videoModeListPolicy(", "video_mode_list"),
            ("hardwareCursorOn(", "hardcursor"),
        ):
            for path, lineno, line in self.ui_lines_containing(
                call, "a call to {}...)".format(call.rstrip("("))
            ):
                if path in (POLICY, POLICY_TEST):
                    continue  # ditto: pref-policy.test.ts calls these to assert on them
                where = "{}:{}".format(path.relative_to(ROOT), lineno)
                foreign = sorted(
                    k for k in ("dynamic_resize", "video_mode_list", "hardcursor")
                    if k != own_key and 'getPref("{}")'.format(k) in line
                )
                self.assertEqual(
                    [], foreign,
                    "{}: a {}...) call must decide from {} alone -- it also reads {} here. "
                    "Deciding Follow Window Size from the mode list is #855 itself; assembling "
                    "it out of two compliant policy calls is the same bug in a new "
                    "costume.\n{}".format(
                        where, call.rstrip("("), own_key, ", ".join(foreign), line.strip()
                    ),
                )
                # `?.` is optional chaining, not a ternary; drop it before looking for one.
                combinators = [c for c in ("||", "&&", "?") if c in line.replace("?.", "")]
                self.assertEqual(
                    [], combinators,
                    "{}: a {}...) call must not be combined with {} -- the policy function IS "
                    "the decision, and widening it here puts the rule back outside the only "
                    "place that has behavioural tests for it (see #855).\n"
                    "  If the extra condition belongs to the rule, add it to pref-policy.ts "
                    "with a test.\n"
                    "  If it is presentation (disabled, hidden, a label), assign this call to a "
                    "local first and combine THAT.\n{}".format(
                        where, call.rstrip("("), " / ".join(combinators), line.strip()
                    ),
                )

        self.ui_lines_containing('id="setting-dynamic_resize"', "the Follow Window Size control")
        self.ui_lines_containing('id="setting-video_mode_list"', "the Available Resolutions control")

    def test_absent_dynamic_resize_is_off_and_ignores_the_mode_list(self):
        """The policy module itself: absent -> off, and the mode list cannot reach the answer."""
        body = policy_function("followWindowSizeOn")
        self.assertIn(
            '=== "true"', body,
            "followWindowSizeOn must resolve by comparing the stored value to \"true\", so an "
            "absent key ('') is off.\n{}".format(body),
        )
        self.assertNotIn(
            "video_mode_list", body,
            "Follow Window Size must not be decided from video_mode_list -- the two settings are "
            "independent (see #855).\n{}".format(body),
        )
        self.assertNotIn(
            "isNewWorld", body,
            "Unlike hardcursor, dynamic_resize is never seeded into existing profiles, so the Mac "
            "generation must not be used to infer it (see #855).\n{}".format(body),
        )

    def test_the_behavioural_gate_still_exists(self):
        """The unit tests need a runner, so this always-available test guards their presence.

        `make test-sheep` is stdlib-only and runs anywhere; `pnpm test:unit` needs an install and
        is therefore skippable. If the vitest suite is deleted or emptied, nothing else in the
        offline gates would notice.
        """
        self.assertTrue(
            POLICY_TEST.exists(),
            "{} is missing: the behavioural half of this gate. Restore it, or this file is once "
            "again the only thing standing between #855 and a release.".format(
                POLICY_TEST.relative_to(ROOT)
            ),
        )
        suite = POLICY_TEST.read_text()
        for name in ("followWindowSizeOn", "hardwareCursorOn", "videoModeListIsFull",
                     "consoleShouldFollowGuestSize", "graphicsAdapterDisplayPolicy",
                     "sheepstation"):
            self.assertIn(
                name, suite,
                "{} is no longer exercised by {}.".format(name, POLICY_TEST.relative_to(ROOT)),
            )
        policy_src = POLICY.read_text()
        self.assertIn(
            '"sheepstation"',
            policy_src,
            "pref-policy.ts must keep typed 'sheepstation' GraphicsAdapterChoice support.",
        )


if __name__ == "__main__":
    unittest.main()
