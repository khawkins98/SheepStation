#!/usr/bin/env python3
"""Source contract tests for the #634 existing-VM display policy boundary."""

from pathlib import Path
import subprocess
import tempfile
import unittest

from source_audit import SourceAuditCase, read_source


ROOT = Path(__file__).resolve().parents[3]
PREFS = ROOT / "SheepShaver" / "src" / "prefs_items.cpp"
SDL3 = ROOT / "SheepShaver" / "src" / "SDL" / "video_sdl3.cpp"
VM = ROOT / "SheepStation" / "core" / "src" / "vm.rs"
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
            for backend in ("video_sdl3.cpp",):
                with self.subTest(backend=backend):
                    source = read_source(ROOT / "SheepShaver/src/SDL" / backend)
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

    def test_startup_size_is_the_default_mode_of_an_unnamed_monitor(self):
        """Both halves are needed, measured on 9.2.2: a sense code naming a 21-inch multiscan
        monitor opens 1152x900 whatever the flags say, and with no code but no default flag the
        Display Manager picks the largest mode offered."""
        video = read_source(ROOT / "SheepShaver" / "src" / "video.cpp")
        connection = video.split("case cscGetConnection:						// GetConnection", 1)[1].split("return noErr;", 1)[0]
        self.assertIn("WriteMacInt8(param + csConnectTaggedType, 0);", connection)
        self.assertIn("WriteMacInt8(param + csConnectTaggedData, 0);", connection)
        timing = video.split('D(bug("GetModeTiming mode', 1)[1].split("return paramErr;", 1)[0]
        self.assertRegex(timing, r"if \(VModes\[i\]\.viAppleID == VModes\[0\]\.viAppleID\)\s*"
                                 r"flags \|= \(1<<kModeSafe\) \| \(1<<kModeDefault\);")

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

    def test_sdl3_catalogue_and_add_mode_refuse_bar0_and_14bit_rowbytes_overflows(self):
        """Verify 3840x2160x32 (BAR0 > 16 MiB) and 4096x32 (rowBytes > 0x3fff) refusal while keeping valid modes."""
        header = read_source(ROOT / "SheepShaver/src/include/video.h")
        start = header.index("enum {\t// viAppleID")
        apple_ids = header[start:header.index("};", start) + 2]
        depth_start = header.index("enum {\t// viAppleMode")
        apple_depths = header[depth_start:header.index("inline bool IsDirectMode", depth_start)]
        bpr_start = header.index("inline uint32 TrivialBytesPerRow(")
        bpr_fn = header[bpr_start:header.index("\n}", bpr_start) + 2]

        def extract_fn(source, signature):
            idx = source.index(signature)
            brace = source.index("{", idx)
            depth = 0
            for pos in range(brace, len(source)):
                if source[pos] == "{":
                    depth += 1
                elif source[pos] == "}":
                    depth -= 1
                    if depth == 0:
                        return source[idx:pos + 1]
            raise AssertionError(f"unclosed {signature}")

        harness = r"""
#include <vector>
#include <cassert>
#include <cstdint>
#include "display_modes.h"
#define SHEEPSHAVER 1
using uint32 = uint32_t;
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
static bool present(int w, int h, int depth_mode) {
    for (const auto &m : VideoModes)
        if (m.x == w && m.y == h && m.depth == depth_mode)
            return true;
    return false;
}
int main() {
    // 3840x2160: 32-bit exceeds 16 MiB BAR0 (33,177,600 > 16,777,216), 1..16-bit fit.
    for (int d = APPLE_1_BIT; d <= APPLE_32_BIT; ++d)
        add_mode(1, 3840, 2160, 0x80, TrivialBytesPerRow(3840, d), d);
    assert(!present(3840, 2160, APPLE_32_BIT));
    assert(present(3840, 2160, APPLE_16_BIT));
    assert(present(3840, 2160, APPLE_8_BIT));
    assert(present(3840, 2160, APPLE_1_BIT));

    // 4096x1024: 32-bit rowBytes=16384 > 0x3fff (14-bit PixMap mask), 1..16-bit fit.
    for (int d = APPLE_1_BIT; d <= APPLE_32_BIT; ++d)
        add_mode(1, 4096, 1024, 0x80, TrivialBytesPerRow(4096, d), d);
    assert(!present(4096, 1024, APPLE_32_BIT));
    assert(present(4096, 1024, APPLE_16_BIT));
    assert(present(4096, 1024, APPLE_8_BIT));

    // 4096x2160: 32-bit exceeds 0x3fff rowBytes and 16-bit exceeds 16 MiB BAR0; 1..8-bit fit.
    for (int d = APPLE_1_BIT; d <= APPLE_32_BIT; ++d)
        add_mode(1, 4096, 2160, 0x80, TrivialBytesPerRow(4096, d), d);
    assert(!present(4096, 2160, APPLE_32_BIT));
    assert(!present(4096, 2160, APPLE_16_BIT));
    assert(present(4096, 2160, APPLE_8_BIT));

    // Standard catalogue + custom valid modes remain intact at 8/16/32-bit.
    NSDisplayModeEntry cat[NS_DISPLAY_MAX_MODES];
    const int n = NSDisplayBuildModeList(960, 600, 3840, 2160, cat, NS_DISPLAY_MAX_MODES);
    assert(n >= 10 && cat[0].width == 960 && cat[0].height == 600 && cat[0].apple_id == APPLE_CUSTOM);
    for (int i = 0; i < n; ++i) {
        for (int d = APPLE_8_BIT; d <= APPLE_32_BIT; ++d)
            add_mode(1, cat[i].width, cat[i].height, cat[i].apple_id, TrivialBytesPerRow(cat[i].width, d), d);
        assert(present(cat[i].width, cat[i].height, APPLE_8_BIT));
        assert(present(cat[i].width, cat[i].height, APPLE_16_BIT));
        assert(present(cat[i].width, cat[i].height, APPLE_32_BIT));
    }

    // Configured 3840x2160 is preserved in NSDisplayBuildModeList for its valid lower depths,
    // whereas an impossible geometry (65536x480) falls back to 640x480.
    const int n4k = NSDisplayBuildModeList(3840, 2160, 3840, 2160, cat, NS_DISPLAY_MAX_MODES);
    assert(n4k >= 1 && cat[0].width == 3840 && cat[0].height == 2160);
    const int nbad = NSDisplayBuildModeList(65536, 480, 3840, 2160, cat, NS_DISPLAY_MAX_MODES);
    assert(nbad >= 1 && cat[0].width == 640 && cat[0].height == 480);
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as directory:
            fixture = Path(directory) / "mode_filter.cpp"
            binary = Path(directory) / "mode_filter"
            fixture.write_text(
                harness + apple_depths + "\n" + bpr_fn + "\n" + apple_ids + "\n" +
                extract_fn(self.sdl3, "static int find_apple_resolution(") + "\n" +
                extract_fn(self.sdl3, "static void add_mode(") + "\n" + checks
            )
            compiled = subprocess.run(
                [
                    "c++", "-std=c++17",
                    "-I", str(ROOT / "SheepShaver/src/include"),
                    str(fixture),
                    str(ROOT / "SheepShaver/src/machine/display_modes.cpp"),
                    "-o", str(binary),
                ],
                capture_output=True, text=True, timeout=120,
            )
            self.assertEqual(compiled.returncode, 0, compiled.stderr)
            subprocess.run([str(binary)], check=True, capture_output=True, timeout=10)

    def test_sdl3_transactional_mode_switch_and_reopen_recovery_without_exit(self):
        """Compile verbatim SDL3 switch/reopen recovery and prove failure recovers without QuitEmulator()/exit()."""
        video_cpp = read_source(ROOT / "SheepShaver/src/video.cpp")

        def extract_fn(source, signature):
            idx = source.index(signature)
            brace = source.index("{", idx)
            depth = 0
            for pos in range(brace, len(source)):
                if source[pos] == "{":
                    depth += 1
                elif source[pos] == "}":
                    depth -= 1
                    if depth == 0:
                        return source[idx:pos + 1]
            raise AssertionError(f"unclosed {signature}")

        sdl_fns = "\n\n".join(
            extract_fn(self.sdl3, sig)
            for sig in (
                "static int mac_depth_of_video_depth(",
                "static bool ns_video_reopen_should_fail(",
                "static bool vmode_index_valid(",
                "static int find_safe_fallback_vmode(",
                "static bool pause_redraw_for_mode_switch(",
                "bool SDL_monitor_desc::try_switch_to_mode(",
                "int16 video_mode_change(",
                "void SDL_monitor_desc::switch_to_current_mode(",
                "bool VideoSwitchToCurrentModeForSnapshot(",
            )
        )
        gen_block = video_cpp[
            video_cpp.index("static NSDisplayResizeControl display_resize_control;") :
            video_cpp.index("static uint64 display_resize_now()")
        ]

        harness = r"""
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>
#include "display_modes.h"
#include "display_resize_control.h"

#define SHEEPSHAVER 1
using uint8 = uint8_t;
using uint16 = uint16_t;
using uint32 = uint32_t;
using uint64 = uint64_t;
using int16 = int16_t;
using int32 = int32_t;

static const int16 noErr = 0;
static const int16 paramErr = -50;
static const int16 controlErr = -17;
enum {
    APPLE_1_BIT = 0x80, APPLE_2_BIT, APPLE_4_BIT, APPLE_8_BIT, APPLE_16_BIT, APPLE_32_BIT
};
enum {
    VIDEO_DEPTH_1BIT = APPLE_1_BIT, VIDEO_DEPTH_2BIT = APPLE_2_BIT,
    VIDEO_DEPTH_4BIT = APPLE_4_BIT, VIDEO_DEPTH_8BIT = APPLE_8_BIT,
    VIDEO_DEPTH_16BIT = APPLE_16_BIT, VIDEO_DEPTH_32BIT = APPLE_32_BIT
};
enum {
    APPLE_640x480 = 0x81, APPLE_800x600 = 0x83, APPLE_1024x768 = 0x85,
    APPLE_1280x800 = 0x8b, APPLE_1440x900 = 0x8c
};
enum { DIS_INVALID = 0, DIS_WINDOW = 2 };
enum { csMode = 0, csData = 2, csPage = 6, csBaseAddr = 8 };
#define NS_VMODES_CAPACITY 256

struct VideoInfo {
    int viType;
    uint32 viRowBytes;
    uint16 viXsize, viYsize;
    uint32 viAppleMode;
    uint32 viAppleID;
};
using VIDEO_MODE = VideoInfo;
static VideoInfo VModes[NS_VMODES_CAPACITY];
static int cur_mode = 0;
static uint32 screen_base = 0x81000000u;

struct VidLocals {
    uint16 saveMode = 0;
    uint32 saveData = 0;
    uint16 savePage = 0;
    uint32 saveBaseAddr = 0;
};

static uint8 guest_mem[256];
static uint16 ReadMacInt16(uint32 p) { return (uint16(guest_mem[p]) << 8) | guest_mem[p + 1]; }
static uint32 ReadMacInt32(uint32 p) { return (uint32(ReadMacInt16(p)) << 16) | ReadMacInt16(p + 2); }
static void WriteMacInt16(uint32 p, uint16 v) { guest_mem[p] = v >> 8; guest_mem[p + 1] = v & 0xff; }
static void WriteMacInt32(uint32 p, uint32 v) { WriteMacInt16(p, v >> 16); WriteMacInt16(p + 2, v & 0xffff); }

// If QuitEmulator() is ever called on reopen failure, abort immediately.
static void QuitEmulator(void) { std::abort(); }
static void ErrorAlert(int) { std::abort(); }
enum { STR_OPEN_WINDOW_ERR = 1 };

static int g_irq_disable_depth = 0;
static void DisableInterrupt(void) { ++g_irq_disable_depth; }
static void EnableInterrupt(void) { --g_irq_disable_depth; assert(g_irq_disable_depth >= 0); }

static int g_events_lock_depth = 0;
#define LOCK_EVENTS (++g_events_lock_depth)
#define UNLOCK_EVENTS do { --g_events_lock_depth; assert(g_events_lock_depth >= 0); } while (0)

static bool redraw_thread_active = true;
static volatile bool redraw_thread_cancel = false;
static std::atomic<bool> thread_stop_req{false};
static std::atomic<bool> thread_stop_ack{false};
static bool g_simulate_ack_timeout = false;
static uint64 g_fake_now_us = 1000;
static uint64 GetTicks_usec(void) { return g_fake_now_us; }
static void Delay_usec(uint32 us) {
    g_fake_now_us += us;
    if (!g_simulate_ack_timeout && thread_stop_req.load(std::memory_order_acquire))
        thread_stop_ack.store(true, std::memory_order_release);
}

struct DriverMock {
    int mode_idx = -1;
    int palette_updates = 0;
    void update_palette(void) { ++palette_updates; }
};
static DriverMock *drv = nullptr;
static int g_palette_sets = 0, g_gamma_applies = 0;
static void video_set_palette(void) { ++g_palette_sets; }
static void ApplyGammaRamp(void) { ++g_gamma_applies; }

static int s_last_working_vmode = -1;
static VidLocals *g_live_cssave_observer = nullptr;
static uint16 g_expected_staged_mode = 0;
static uint32 g_expected_staged_data = 0;
static bool g_verify_staging_in_open = false;
static int g_open_calls = 0, g_close_calls = 0;

class monitor_desc {
public:
    virtual ~monitor_desc() {}
    virtual void switch_to_current_mode(void) = 0;
};

class SDL_monitor_desc : public monitor_desc {
public:
    virtual void switch_to_current_mode(void) override;
    bool try_switch_to_mode(int target_mode, int prior_mode,
                            int *out_active_mode, bool *out_target_opened);
    bool video_open(void) {
        ++g_open_calls;
        if (g_verify_staging_in_open && g_live_cssave_observer) {
            // Live csSave must NOT have been mutated yet while video_open() runs!
            assert(g_live_cssave_observer->saveMode == g_expected_staged_mode);
            assert(g_live_cssave_observer->saveData == g_expected_staged_data);
            assert(g_live_cssave_observer->savePage == 0);
        }
        delete drv;
        drv = new DriverMock{cur_mode, 0};
        redraw_thread_cancel = false;
        redraw_thread_active = true;
        s_last_working_vmode = cur_mode;
        return true;
    }
    void video_close(void) {
        ++g_close_calls;
        redraw_thread_active = false;
        delete drv;
        drv = nullptr;
    }
};
static std::vector<monitor_desc *> VideoMonitors;
"""
        main_fn = r"""
int main() {
    VModes[0] = {DIS_WINDOW, 2560, 640, 480, APPLE_32_BIT, APPLE_640x480};
    VModes[1] = {DIS_WINDOW, 3200, 800, 600, APPLE_32_BIT, APPLE_800x600};
    VModes[2] = {DIS_WINDOW, 4096, 1024, 768, APPLE_32_BIT, APPLE_1024x768};
    VModes[3] = {DIS_WINDOW, 5120, 1280, 800, APPLE_32_BIT, APPLE_1280x800};
    VModes[4] = {DIS_WINDOW, 5760, 1440, 900, APPLE_32_BIT, APPLE_1440x900};
    VModes[5] = {DIS_WINDOW, 800, 800, 600, APPLE_8_BIT, APPLE_800x600};
    VModes[6] = {DIS_INVALID, 0, 0, 0, 0, 0};

    SDL_monitor_desc mon;
    VideoMonitors.push_back(&mon);
    cur_mode = 1; // Booted at 800x600x32
    assert(mon.video_open());
    VideoRecordConfirmedModeSwitch(APPLE_800x600, APPLE_32_BIT, 32, 32, 3200, 800, 600, screen_base);
    const uint64_t gen0 = VideoDisplayModeGeneration();
    assert(gen0 == 1);

    VidLocals cs;
    cs.saveMode = APPLE_32_BIT;
    cs.saveData = APPLE_800x600;
    cs.savePage = 0;
    cs.saveBaseAddr = screen_base;
    g_live_cssave_observer = &cs;

    // 1. Normal switch 800x600x32 -> 1024x768x32: verify csSave is staged until reopen succeeds.
    unsetenv("NS_VIDEO_REOPEN_FAIL_TEST");
    ns_video_reopen_should_fail(0, 0, true);
    g_verify_staging_in_open = true;
    g_expected_staged_mode = APPLE_32_BIT;
    g_expected_staged_data = APPLE_800x600;
    WriteMacInt16(0x20 + csMode, APPLE_32_BIT);
    WriteMacInt32(0x20 + csData, APPLE_1024x768);
    WriteMacInt16(0x20 + csPage, 0);
    WriteMacInt32(0x20 + csBaseAddr, 0);
    assert(video_mode_change(&cs, 0x20) == noErr);
    g_verify_staging_in_open = false;
    assert(cur_mode == 2 && drv != nullptr && drv->mode_idx == 2);
    assert(cs.saveData == APPLE_1024x768 && cs.saveMode == APPLE_32_BIT);
    assert(ReadMacInt32(0x20 + csBaseAddr) == screen_base);
    assert(!thread_stop_req.load() && redraw_thread_active && g_irq_disable_depth == 0 && g_events_lock_depth == 0);
    const uint64_t gen1 = VideoDisplayModeGeneration();
    assert(gen1 > gen0);
    assert(display_resize_control.snapshot().stride == 4096);
    assert(display_resize_control.snapshot().applied_mode == APPLE_1024x768);

    // 2. Target reopen failure (1280x800:once): rolls back to 1024x768x32 without QuitEmulator()!
    //    Reopen recovery to prior_mode must still bump VideoDisplayModeGeneration().
    setenv("NS_VIDEO_REOPEN_FAIL_TEST", "1280x800:once", 1);
    ns_video_reopen_should_fail(0, 0, true);
    WriteMacInt16(0x20 + csMode, APPLE_32_BIT);
    WriteMacInt32(0x20 + csData, APPLE_1280x800);
    WriteMacInt16(0x20 + csPage, 7);
    assert(video_mode_change(&cs, 0x20) == controlErr);
    assert(cur_mode == 2 && drv != nullptr && drv->mode_idx == 2);
    assert(cs.saveData == APPLE_1024x768 && cs.saveMode == APPLE_32_BIT && cs.savePage == 0);
    assert(!thread_stop_req.load() && redraw_thread_active && g_irq_disable_depth == 0 && g_events_lock_depth == 0);
    assert(display_resize_control.snapshot().reopen_failed && display_resize_control.snapshot().reopen_recovered);
    assert(display_resize_control.snapshot().stride == 4096);
    const uint64_t gen_reopen_prior = VideoDisplayModeGeneration();
    assert(gen_reopen_prior > gen1);

    // Retry 1280x800x32 now that :once is consumed -> succeeds!
    WriteMacInt16(0x20 + csPage, 0);
    assert(video_mode_change(&cs, 0x20) == noErr);
    assert(cur_mode == 3 && drv != nullptr && drv->mode_idx == 3);
    assert(cs.saveData == APPLE_1280x800 && display_resize_control.snapshot().stride == 5120);
    const uint64_t gen2 = VideoDisplayModeGeneration();
    assert(gen2 > gen_reopen_prior);

    // 3. Double reopen failure (1440x900:twice -> both target 1440x900 and prior 1280x800 fail):
    //    recovers to safe 640x480x32 fallback without QuitEmulator()!
    setenv("NS_VIDEO_REOPEN_FAIL_TEST", "1440x900:twice", 1);
    ns_video_reopen_should_fail(0, 0, true);
    WriteMacInt16(0x20 + csMode, APPLE_32_BIT);
    WriteMacInt32(0x20 + csData, APPLE_1440x900);
    assert(video_mode_change(&cs, 0x20) == controlErr);
    assert(cur_mode == 0 && drv != nullptr && drv->mode_idx == 0);
    assert(cs.saveData == APPLE_640x480 && cs.saveMode == APPLE_32_BIT);
    assert(!thread_stop_req.load() && redraw_thread_active && g_irq_disable_depth == 0);
    const uint64_t gen3 = VideoDisplayModeGeneration();
    assert(gen3 > gen2);
    assert(display_resize_control.snapshot().stride == 2560);

    // 4. Snapshot mode switch reopen failure recovers to prior working mode, advances generation, and returns false.
    setenv("NS_VIDEO_REOPEN_FAIL_TEST", "once", 1);
    ns_video_reopen_should_fail(0, 0, true);
    cur_mode = 2; // Snapshot caller requested 1024x768 while last_working_vmode == 0 (640x480)
    assert(!VideoSwitchToCurrentModeForSnapshot());
    assert(cur_mode == 0 && drv != nullptr && drv->mode_idx == 0);
    assert(!thread_stop_req.load() && redraw_thread_active);
    const uint64_t gen4 = VideoDisplayModeGeneration();
    assert(gen4 > gen3);

    // 5. Redraw pause timeout refuses cleanly before closing drv or mutating csSave/cur_mode or bumping gen.
    unsetenv("NS_VIDEO_REOPEN_FAIL_TEST");
    ns_video_reopen_should_fail(0, 0, true);
    g_simulate_ack_timeout = true;
    const int closes_before = g_close_calls;
    WriteMacInt16(0x20 + csMode, APPLE_32_BIT);
    WriteMacInt32(0x20 + csData, APPLE_1024x768);
    assert(video_mode_change(&cs, 0x20) == controlErr);
    g_simulate_ack_timeout = false;
    assert(g_close_calls == closes_before);
    assert(cur_mode == 0 && cs.saveData == APPLE_640x480);
    assert(!thread_stop_req.load() && g_irq_disable_depth == 0);
    assert(VideoDisplayModeGeneration() == gen4);

    delete drv;
    drv = nullptr;
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as directory:
            fixture = Path(directory) / "reopen_recovery.cpp"
            binary = Path(directory) / "reopen_recovery"
            fixture.write_text(harness + "\n" + gen_block + "\n" + sdl_fns + "\n" + main_fn)
            compiled = subprocess.run(
                [
                    "c++", "-std=c++17", "-Wall", "-Wextra",
                    "-I", str(ROOT / "SheepShaver/src/include"),
                    str(fixture), "-o", str(binary),
                ],
                capture_output=True, text=True, timeout=120,
            )
            self.assertEqual(compiled.returncode, 0, compiled.stderr)
            subprocess.run([str(binary)], check=True, capture_output=True, timeout=10)

    def test_mode_generation_invalidates_display_mode_geometry_and_gfxaccel_cache(self) -> None:
        gfxaccel_cpp = (ROOT / "SheepShaver/src/gfxaccel.cpp").read_text()
        fb_struct_start = gfxaccel_cpp.index("struct NqdActiveFramebuffer {")
        fb_struct_end = gfxaccel_cpp.index("};", fb_struct_start) + 2
        fb_struct = gfxaccel_cpp[fb_struct_start:fb_struct_end]

        fb_fn_start = gfxaccel_cpp.index("static bool nqd_validate_active_framebuffer(")
        fb_fn_end = gfxaccel_cpp.index("static bool spans_overlap(", fb_fn_start)
        fb_validate_fn = gfxaccel_cpp[fb_fn_start:fb_fn_end]

        fixture_code = f"""
#include <cassert>
#include <cstdint>
#include <cstdio>
#include "opengl_spike/quickdraw_target.h"

#define NS_VMODES_CAPACITY 256
enum {{ DIS_INVALID = 0, DIS_WINDOW = 2 }};
enum {{ APPLE_8_BIT = 0x83, APPLE_16_BIT = 0x84, APPLE_32_BIT = 0x85 }};
struct VideoInfo {{
    int viType;
    uint32_t viRowBytes;
    uint16_t viXsize, viYsize;
    uint32_t viAppleMode;
    uint32_t viAppleID;
}};
static VideoInfo VModes[NS_VMODES_CAPACITY];
static int cur_mode = 0;
static uint32_t screen_base = 0x81000000u;
static uint32_t fb_scanout_base = 0x81000000u;
static uint32_t fb_aperture_base = 0x81000000u;
static uint32_t fb_aperture_size = 0x01000000u;
static bool fb_aperture_mapped = true;
static bool ns_m11_fb = true;
static bool g_native_display = true;
static bool g_ati_probe = false;
static uint64_t g_mode_gen = 0;
static uint32_t g_boot_gen = 1;

static bool MachineNativeDisplayEnabled() {{ return g_native_display; }}
static bool MachineAtiDisplayProbeEnabled() {{ return g_ati_probe; }}
static uint64_t VideoDisplayModeGeneration() {{ return g_mode_gen; }}
static uint32_t current_boot_generation() {{ return g_boot_gen; }}
static bool g_accel16 = false;
static bool nqd_accel_16bit_enabled() {{ return g_accel16; }}

{fb_struct}

static NqdActiveFramebuffer s_cached_fb = {{}};
static bool s_cached_fb_valid = false;
static uint64_t s_cached_fb_mode_gen = 0;
static uint32_t s_cached_fb_boot_gen = 0;
static uint64_t s_pending_fill_mode_gen = 0;
static uint64_t s_pending_bitblt_mode_gen = 0;

static void nqd_invalidate_cached_accel_state(void)
{{
    s_cached_fb_valid = false;
    s_cached_fb = {{}};
    s_cached_fb_mode_gen = 0;
    s_cached_fb_boot_gen = 0;
    s_pending_fill_mode_gen = 0;
    s_pending_bitblt_mode_gen = 0;
}}

{fb_validate_fn}

int main() {{
    // 1. DisplayModeGeometry includes mode_generation in valid() and ==/!=.
    opengl_spike::DisplayModeGeometry zero_gen{{0x81000000u, 0, 800, 600, 3200, 32, 0}};
    assert(!zero_gen.valid());
    opengl_spike::DisplayModeGeometry g1{{0x81000000u, 0, 800, 600, 3200, 32, 1}};
    opengl_spike::DisplayModeGeometry g1_copy{{0x81000000u, 0, 800, 600, 3200, 32, 1}};
    opengl_spike::DisplayModeGeometry g2_same_dims{{0x81000000u, 0, 800, 600, 3200, 32, 2}};
    assert(g1.valid() && g1 == g1_copy);
    assert(g1 != g2_same_dims);

    // 2. gfxaccel framebuffer cache tracks and invalidates on VideoDisplayModeGeneration().
    VModes[0] = {{DIS_WINDOW, 3200, 800, 600, APPLE_32_BIT, 0x83}};
    VModes[1] = {{DIS_WINDOW, 1600, 800, 600, APPLE_16_BIT, 0x83}};
    VModes[2] = {{DIS_WINDOW, 4096, 1024, 768, APPLE_32_BIT, 0x85}};
    NqdActiveFramebuffer fb = {{}};

    g_mode_gen = 0;
    assert(!nqd_validate_active_framebuffer(&fb));
    assert(!s_cached_fb_valid);

    g_mode_gen = 1;
    assert(nqd_validate_active_framebuffer(&fb));
    assert(s_cached_fb_valid && fb.mode_generation == 1 && fb.stride == 3200);

    // Pending Stage-1 -> Stage-2 generation clears immediately when generation bumps.
    s_pending_fill_mode_gen = 1;
    g_mode_gen = 2;
    cur_mode = 2;
    assert(nqd_validate_active_framebuffer(&fb));
    assert(fb.mode_generation == 2 && fb.stride == 4096);
    assert(s_pending_fill_mode_gen == 0);

    // Non-32-bit depth switch invalidates cached accel state immediately.
    g_mode_gen = 3;
    cur_mode = 1;
    assert(!nqd_validate_active_framebuffer(&fb));
    assert(!s_cached_fb_valid);

    // Recovery back to 32-bit repopulates with new generation.
    g_mode_gen = 4;
    cur_mode = 0;
    assert(nqd_validate_active_framebuffer(&fb));
    assert(s_cached_fb_valid && fb.mode_generation == 4 && fb.stride == 3200);
    assert(fb.bytes_per_pixel == 4);

    // With 16-bit acceleration on, Thousands is admitted at 2 bytes per pixel; other depths are not.
    g_accel16 = true;
    g_mode_gen = 5;
    cur_mode = 1;
    assert(nqd_validate_active_framebuffer(&fb));
    assert(fb.bytes_per_pixel == 2 && fb.stride == 1600 && fb.scanout_size == 1600u * 600u);
    g_mode_gen = 6;
    VModes[1].viAppleMode = APPLE_8_BIT;
    assert(!nqd_validate_active_framebuffer(&fb));
    return 0;
}}
"""
        with tempfile.TemporaryDirectory() as directory:
            fixture = Path(directory) / "mode_gen_sync.cpp"
            binary = Path(directory) / "mode_gen_sync"
            fixture.write_text(fixture_code)
            compiled = subprocess.run(
                [
                    "c++", "-std=c++17", "-Wall", "-Wextra",
                    "-I", str(ROOT / "SheepShaver/src"),
                    "-I", str(ROOT / "SheepShaver/src/include"),
                    str(fixture), "-o", str(binary),
                ],
                capture_output=True, text=True, timeout=120,
            )
            self.assertEqual(compiled.returncode, 0, compiled.stderr)
            subprocess.run([str(binary)], check=True, capture_output=True, timeout=10)

    def test_gfxaccel_stage2_fallback_and_snapshot_restore(self) -> None:
        """Compile real SheepShaver/src/gfxaccel.cpp (-DEMULATED_PPC=1) and verify:
        (a) NQD_fillrect_ctx / NQD_bitblt_ctx return true with valid fb_out (never
            dropping pixels via return false) when VideoBumpDisplayModeGeneration()
            occurs between hook and draw or when driver disarms before draw;
        (b) NQDInitResidentBridge() + NQDOnSnapshotRestore() re-arm cleanly under
            ACCEL=on and stay disarmed (active=0, pef_data_ptr=0) under ACCEL=off.
        """
        with tempfile.TemporaryDirectory() as directory:
            tmp = Path(directory)
            stub_inc = tmp / "stub_inc"
            (stub_inc / "cpu").mkdir(parents=True)

            # Minimal cpu/vm.hpp stub mapping guest addresses >= 0x10000 inside a
            # host buffer so real gfxaccel.cpp compiles and executes with EMULATED_PPC=1.
            (stub_inc / "cpu" / "vm.hpp").write_text(r"""
#ifndef STUB_CPU_VM_HPP
#define STUB_CPU_VM_HPP
#include <cstdint>
#include <cstring>
#include <cstdlib>
extern uint8_t *g_test_guest_mem;
extern uint32_t g_test_guest_base;
extern uint32_t g_test_guest_size;
static inline uint8_t *vm_do_get_real_address(uint32_t addr) {
    if (addr < g_test_guest_base || addr >= g_test_guest_base + g_test_guest_size)
        return g_test_guest_mem;
    return g_test_guest_mem + (addr - g_test_guest_base);
}
static inline uint32_t vm_do_get_virtual_address(uint8_t *ptr) {
    return g_test_guest_base + (uint32_t)(ptr - g_test_guest_mem);
}
static inline bool vm_is_mmio(uint32_t) { return false; }
static inline uint32_t vm_read_memory_1(uint32_t a) { return *vm_do_get_real_address(a); }
static inline void vm_write_memory_1(uint32_t a, uint32_t v) { *vm_do_get_real_address(a) = (uint8_t)v; }
static inline uint32_t vm_read_memory_2(uint32_t a) {
    const uint8_t *p = vm_do_get_real_address(a);
    return ((uint32_t)p[0] << 8) | p[1];
}
static inline void vm_write_memory_2(uint32_t a, uint32_t v) {
    uint8_t *p = vm_do_get_real_address(a);
    p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v;
}
static inline uint32_t vm_read_memory_4(uint32_t a) {
    const uint8_t *p = vm_do_get_real_address(a);
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
static inline void vm_write_memory_4(uint32_t a, uint32_t v) {
    uint8_t *p = vm_do_get_real_address(a);
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}
static inline uint64_t vm_read_memory_8(uint32_t a) {
    return ((uint64_t)vm_read_memory_4(a) << 32) | vm_read_memory_4(a + 4);
}
static inline void vm_write_memory_8(uint32_t a, uint64_t v) {
    vm_write_memory_4(a, (uint32_t)(v >> 32)); vm_write_memory_4(a + 4, (uint32_t)v);
}
static inline void *vm_memset(uint32_t a, int c, size_t n) { return std::memset(vm_do_get_real_address(a), c, n); }
static inline void *vm_memcpy(void *d, uint32_t s, size_t n) { return std::memcpy(d, vm_do_get_real_address(s), n); }
static inline void *vm_memcpy(uint32_t d, const void *s, size_t n) { return std::memcpy(vm_do_get_real_address(d), s, n); }
static inline void *vm_memcpy(uint32_t d, uint32_t s, size_t n) { return std::memcpy(vm_do_get_real_address(d), vm_do_get_real_address(s), n); }
#endif
""")

            driver_cpp = tmp / "test_gfxaccel_driver.cpp"
            driver_cpp.write_text(r"""
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "sysdeps.h"
#include "cpu_emulation.h"
#include "main.h"
#include "macos_util.h"
#include "thunks.h"
#include "video.h"
#include "video_defs.h"
#include "video_ndrv_abi.h"
#include "machine_profile.h"
#include "guest_xlate.h"
#include "gfxaccel.h"

// Backing guest memory window [0x00010000 .. 0x00210000) + BAR0 at [0x81000000 .. 0x81100000)
static uint8_t g_ram_buf[2u * 1024u * 1024u];
static uint8_t g_vram_buf[1u * 1024u * 1024u];
uint8_t *g_test_guest_mem = g_ram_buf;
uint32_t g_test_guest_base = 0x00010000u;
uint32_t g_test_guest_size = sizeof(g_ram_buf);

extern "C" volatile uint32_t g_ns_boot_generation = 1;
uint32 RAMBase = 0x00010000u;
uint32 RAMSize = sizeof(g_ram_buf);
uint8 *RAMBaseHost = g_ram_buf;
uint32 ROMBase = 0x50000000u;
uint8 *ROMBaseHost = nullptr;
volatile uint32_t ns_xlate_armed = 1;
bool ns_m11_fb = true;
bool fb_aperture_mapped = true;
uint32_t fb_aperture_base = 0x81000000u;
uint32_t fb_aperture_size = 0x01000000u;
uint32_t fb_scanout_base = 0x81000000u;
uint32 screen_base = 0x81000000u;
int cur_mode = 0;
struct VideoInfo VModes[NS_VMODES_CAPACITY] = {};
static uint64_t g_mode_gen = 1;
static bool g_desktop_ready = true;

uint32 SheepMem::page_size = 4096u;
uintptr SheepMem::zero_page = 0u;
uintptr SheepMem::base = 0x00020000u;
uintptr SheepMem::data = 0x00030000u;
uintptr SheepMem::proc = 0x00020000u;

const char *PrefsFindString(const char *name, int) {
    if (name && std::strcmp(name, "machine") == 0) return "newworld";
    return nullptr;
}
bool PrefsFindBool(const char *) { return false; }
bool EmulOpGuestDesktopReady(void) { return g_desktop_ready; }
void FlushCodeCache(uintptr, uintptr) {}
uint32 NativeOpcode(int selector) { return 0x18000000u | (uint32)selector; }
void video_set_dirty_area(int, int, int, int) {}
void mmio_mac2host_abort(uint32) { std::abort(); }
uint64_t VideoDisplayModeGeneration(void) { return g_mode_gen; }
uint64_t VideoBumpDisplayModeGeneration(void) { return ++g_mode_gen; }

guest_xlate_status_t guest_xlate_data(uint32_t ea, uint32_t size, bool, uint32_t,
                                      uint8_t **out_host, uint32_t *, uint32_t *) {
    if (ea >= 0x00010000u && (uint64_t)ea + size <= 0x00010000u + sizeof(g_ram_buf)) {
        *out_host = g_ram_buf + (ea - 0x00010000u);
        return GUEST_XLATE_OK;
    }
    if (ea >= 0x81000000u && (uint64_t)ea + size <= 0x81000000u + sizeof(g_vram_buf)) {
        *out_host = g_vram_buf + (ea - 0x81000000u);
        return GUEST_XLATE_OK;
    }
    *out_host = nullptr;
    return GUEST_XLATE_FAULT;
}

static void be32_w(uint32_t ea, uint32_t v) { WriteMacInt32(ea, v); }
static void be16_w(uint32_t ea, uint16_t v) { WriteMacInt16(ea, v); }

static void init_fill_params(uint32_t p, uint32_t dst_base, int32_t row_bytes,
                             int16_t l, int16_t t, int16_t r, int16_t b, uint32_t color) {
    std::memset(vm_do_get_real_address(p), 0, 0x290u);
    be32_w(p + acclDestPixelType, 16u);
    be32_w(p + acclDestPixelSize, 32u);
    be32_w(p + acclDestCmpCount, 3u);
    be32_w(p + acclDestCmpSize, 8u);
    be32_w(p + 0x284u, 1u); // solid_pat
    be32_w(p + acclTransferMode, 8u);
    be32_w(p + acclPenMode, 8u);
    be16_w(p + acclDestRect + 0u, (uint16_t)t);
    be16_w(p + acclDestRect + 2u, (uint16_t)l);
    be16_w(p + acclDestRect + 4u, (uint16_t)b);
    be16_w(p + acclDestRect + 6u, (uint16_t)r);
    be16_w(p + acclDestBoundsRect + 0u, 0);
    be16_w(p + acclDestBoundsRect + 2u, 0);
    be16_w(p + acclDestBoundsRect + 4u, 480);
    be16_w(p + acclDestBoundsRect + 6u, 640);
    be32_w(p + acclDestBaseAddr, dst_base);
    be32_w(p + acclDestRowBytes, (uint32_t)row_bytes);
    be32_w(p + acclForePen, color);
}

static void init_bitblt_params(uint32_t p, uint32_t src_base, int32_t src_rb,
                               uint32_t dst_base, int32_t dst_rb,
                               int16_t l, int16_t t, int16_t r, int16_t b) {
    std::memset(vm_do_get_real_address(p), 0, 0x290u);
    be32_w(p + acclSrcPixelType, 16u);
    be32_w(p + acclSrcPixelSize, 32u);
    be32_w(p + acclSrcCmpCount, 3u);
    be32_w(p + acclSrcCmpSize, 8u);
    be32_w(p + acclDestPixelType, 16u);
    be32_w(p + acclDestPixelSize, 32u);
    be32_w(p + acclDestCmpCount, 3u);
    be32_w(p + acclDestCmpSize, 8u);
    be32_w(p + 0x15cu, 1u); // route_count
    be32_w(p + acclTransferMode, 0u); // srcCopy
    be16_w(p + acclSrcRect + 0u, (uint16_t)t);
    be16_w(p + acclSrcRect + 2u, (uint16_t)l);
    be16_w(p + acclSrcRect + 4u, (uint16_t)b);
    be16_w(p + acclSrcRect + 6u, (uint16_t)r);
    be16_w(p + acclDestRect + 0u, (uint16_t)t);
    be16_w(p + acclDestRect + 2u, (uint16_t)l);
    be16_w(p + acclDestRect + 4u, (uint16_t)b);
    be16_w(p + acclDestRect + 6u, (uint16_t)r);
    be32_w(p + acclSrcBaseAddr, src_base);
    be32_w(p + acclSrcRowBytes, (uint32_t)src_rb);
    be32_w(p + acclDestBaseAddr, dst_base);
    be32_w(p + acclDestRowBytes, (uint32_t)dst_rb);
}

static uint32_t ndrv_off(uint32_t import_table, uint32_t off) {
    return import_table + off - NS_VIDEO_NDRV_IMPORT_HEADER_OFFSET;
}

int main() {
    setenv("NS_SHEEPSTATION_DISPLAY", "1", 1);
    setenv("NS_SHEEPSTATION_DISPLAY_ACCEL", "on", 1);
    MachineConfigInit();

    VModes[0] = {DIS_WINDOW, 3200, 800, 600, APPLE_32_BIT, APPLE_800x600};
    VModes[1] = {DIS_INVALID, 0, 0, 0, 0, 0};

    // 1. NQDInitResidentBridge allocates deterministic SheepMem state with active=0, pef_data_ptr=0.
    assert(NQDInitResidentBridge());
    const uint32_t bridge_addr = 0x00020000u;
    assert(ReadMacInt32(bridge_addr + 0u) == 0u);
    assert(ReadMacInt32(bridge_addr + 4u) == 0u);

    const uint32_t import_table = 0x00080000u;
    NQDOnNativeDriverIO(import_table, kControlCommand, 0, 0);
    const uint32_t recorded_bridge = ReadMacInt32(
        ndrv_off(import_table, NS_VIDEO_NDRV_NQD_RESIDENT_BRIDGE_PTR_OFFSET));
    assert(recorded_bridge == bridge_addr);
    // Simulate guest PEF arming: NQD_PROBE_ACTIVE=1, bridge.pef_data_ptr=import_table, bridge.active=1.
    WriteMacInt32(ndrv_off(import_table, NS_VIDEO_NDRV_NQD_PROBE_ACTIVE_OFFSET), 1u);
    WriteMacInt32(bridge_addr + 4u, import_table);
    WriteMacInt32(bridge_addr + 0u, 1u);

    // 2. Stage-1 -> Stage-2 FillRect fallback when VideoBumpDisplayModeGeneration() fires mid-op.
    const uint32_t fill_pb = 0x00090000u;
    const uint32_t dst_offscreen = 0x00100000u;
    init_fill_params(fill_pb, dst_offscreen, 256, 4, 2, 20, 18, 0x11223344u);
    const uint32_t msr = 0x00000010u; // MSR[DR]=1
    assert(NQD_fillrect_hook_ctx(fill_pb, msr));
    VideoBumpDisplayModeGeneration();
    NqdGuestFallbackRegs fb = {};
    assert(NQD_fillrect_ctx(fill_pb, msr, &fb)); // MUST return true (fallback) with valid fb_out!
    assert(fb.r4 == dst_offscreen + 2u * 256u + 4u * 4u);
    assert(fb.r5 == 256u);
    assert(fb.r6 == 16u * 4u);
    assert(fb.r7 == 16u);
    assert(fb.r8 == 0x11223344u);

    // 3. Stage-1 -> Stage-2 BitBlt fallback when driver disarms (kCloseCommand) between hook & draw.
    const uint32_t blit_pb = 0x00091000u;
    const uint32_t src_offscreen = 0x00120000u;
    init_bitblt_params(blit_pb, src_offscreen, 256, dst_offscreen, 256, 2, 3, 18, 19);
    assert(NQD_bitblt_hook_ctx(blit_pb, msr));
    NQDOnNativeDriverIO(import_table, kCloseCommand, 0, 0);
    assert(ReadMacInt32(bridge_addr + 0u) == 0u);
    fb = {};
    assert(NQD_bitblt_ctx(blit_pb, msr, &fb)); // MUST return true (fallback), never drop pixels!
    assert(fb.r4 == src_offscreen + 3u * 256u + 2u * 4u);
    assert(fb.r5 == dst_offscreen + 3u * 256u + 2u * 4u);
    assert(fb.r6 == 256u && fb.r7 == 256u);
    assert(fb.r8 == 16u * 4u && fb.r9 == 16u);

    // 4. Snapshot restore re-arm under ACCEL=on vs disarm under ACCEL=off.
    WriteMacInt32(ndrv_off(import_table, NS_VIDEO_NDRV_NQD_PROBE_ACTIVE_OFFSET), 1u);
    WriteMacInt32(ndrv_off(import_table, NS_VIDEO_NDRV_NQD_RESIDENT_BRIDGE_PTR_OFFSET), bridge_addr);
    NQDOnSnapshotRestore(import_table);
    assert(ReadMacInt32(bridge_addr + 0u) == 1u);
    assert(ReadMacInt32(bridge_addr + 4u) == import_table);
    assert(NQD_fillrect_hook_ctx(fill_pb, msr));
    fb = {};
    assert(!NQD_fillrect_ctx(fill_pb, msr, &fb)); // Completed on host cleanly after restore!

    // Restore same snapshot state under ACCEL=off -> must disarm bridge (active=0, pef_data_ptr=0).
    // (Reset standalone env via fresh process or simulate NQD_PROBE_ACTIVE=0 / ACCEL=off check:)
    WriteMacInt32(ndrv_off(import_table, NS_VIDEO_NDRV_NQD_PROBE_ACTIVE_OFFSET), 0u);
    NQDOnSnapshotRestore(import_table);
    assert(ReadMacInt32(bridge_addr + 0u) == 0u);
    assert(ReadMacInt32(bridge_addr + 4u) == 0u);
    return 0;
}
""")

            # Also verify ACCEL=off restores an ACCEL=on snapshot with bridge active=0 in a clean process.
            driver_src = driver_cpp.read_text()
            driver_head = driver_src[: driver_src.index("int main() {")]
            driver_off_cpp = tmp / "test_gfxaccel_off_restore.cpp"
            driver_off_cpp.write_text(
                driver_head
                + r"""int main() {
    setenv("NS_SHEEPSTATION_DISPLAY", "1", 1);
    setenv("NS_SHEEPSTATION_DISPLAY_ACCEL", "off", 1);
    MachineConfigInit();
    assert(NQDInitResidentBridge());
    const uint32_t bridge_addr = 0x00020000u;
    const uint32_t import_table = 0x00080000u;
    // Simulate snapshot taken with ACCEL=on (bridge & NDRV PEF had active=1).
    WriteMacInt32(ndrv_off(import_table, NS_VIDEO_NDRV_NQD_PROBE_ACTIVE_OFFSET), 1u);
    WriteMacInt32(ndrv_off(import_table, NS_VIDEO_NDRV_NQD_RESIDENT_BRIDGE_PTR_OFFSET), bridge_addr);
    WriteMacInt32(bridge_addr + 0u, 1u);
    WriteMacInt32(bridge_addr + 4u, import_table);
    NQDOnSnapshotRestore(import_table);
    assert(ReadMacInt32(bridge_addr + 0u) == 0u);
    assert(ReadMacInt32(bridge_addr + 4u) == 0u);
    return 0;
}
"""
            )

            common_sources = [
                str(ROOT / "SheepShaver/src/gfxaccel.cpp"),
                str(ROOT / "SheepShaver/src/machine/machine_profile.cpp"),
                str(ROOT / "SheepShaver/src/machine/ns_exit_dumps.cpp"),
                str(ROOT / "SheepShaver/src/machine/ns_trace_buffer.cpp"),
            ]
            common_flags = [
                "c++", "-std=c++17", "-Wall", "-Wextra",
                "-DEMULATED_PPC=1",
                "-DNS_EXIT_DUMPS_NO_DLADDR",
                "-I", str(stub_inc),
                "-I", str(ROOT / "SheepShaver/src/include"),
                "-I", str(ROOT / "SheepShaver/src/Unix"),
            ]
            bin_on = tmp / "test_gfxaccel_on"
            comp_on = subprocess.run(
                common_flags + [str(driver_cpp)] + common_sources + ["-o", str(bin_on)],
                capture_output=True, text=True, timeout=120,
            )
            self.assertEqual(comp_on.returncode, 0, comp_on.stderr)
            run_on = subprocess.run([str(bin_on)], capture_output=True, text=True, timeout=10)
            self.assertEqual(run_on.returncode, 0, run_on.stderr)

            bin_off = tmp / "test_gfxaccel_off"
            comp_off = subprocess.run(
                common_flags + [str(driver_off_cpp)] + common_sources + ["-o", str(bin_off)],
                capture_output=True, text=True, timeout=120,
            )
            self.assertEqual(comp_off.returncode, 0, comp_off.stderr)
            run_off = subprocess.run([str(bin_off)], capture_output=True, text=True, timeout=10)
            self.assertEqual(run_off.returncode, 0, run_off.stderr)


if __name__ == "__main__":
    unittest.main()
