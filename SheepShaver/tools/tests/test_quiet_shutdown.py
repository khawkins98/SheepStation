#!/usr/bin/env python3
"""test_quiet_shutdown.py - verify quiet shutdown gate and muting logic (#2560).

When automated host shutdown (host_shutdown_requested) or restart
(host_restart_requested) is initiated in SheepShaver/src/emul_op.cpp, Mac OS 9
receives the ADB Power key (0x7f), displays its confirmation ALRT dialog, and
plays Sound 1 ("Simple Beep") via native AWACS.

Quiet shutdown silences host audio output (audio_set_host_quiet(true)) while this
Power-key modal dialog is being handled, matching physical Mac menu shutdown.
This test verifies:
  1. Default-ON gate with opt-out via NS_QUIET_SHUTDOWN=0.
  2. Muting engagement upon entering PH_HOLD_POWER from host request.
  3. Informational logging on stderr.
  4. State cleanup:
     - Unmuting if the dialog is cancelled or cleared without powering down.
     - Unmuting when paused at modal (NS_E2E_SHUTDOWN_PAUSE_AT_MODAL / PH_PAUSED).
     - Resetting mute state on warm reset / re-entry (e2e_reset_shutdown_state).
  5. Source audit: ensures emul_op.cpp adheres to the quiet shutdown contract.
"""

from pathlib import Path
import os
import subprocess
import sys
import tempfile
import unittest

TOOLS_DIR = Path(__file__).resolve().parents[1]
REPO_ROOT = TOOLS_DIR.parents[1]
SHEEP_DIR = REPO_ROOT / "SheepShaver"

for _sub in (TOOLS_DIR, TOOLS_DIR / "core"):
    if str(_sub) not in sys.path:
        sys.path.insert(0, str(_sub))
from source_audit import SourceAuditCase, read_source


FIXTURE_CPP = r"""#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cassert>

static bool g_main_muted = false;
static int g_mute_count = 0;
static int g_unmute_count = 0;

// The guest's own Sound Manager mute. Quiet shutdown must never write it (#2560 review):
// the guest reads it back, and cleanup would otherwise clobber a mute the user set.
static bool g_guest_mute = false;
static int g_guest_mute_writes = 0;
void audio_set_main_mute(bool mute) { g_guest_mute = mute; g_guest_mute_writes++; }

void audio_set_host_quiet(bool mute)
{
    g_main_muted = mute;
    if (mute)
        g_mute_count++;
    else
        g_unmute_count++;
}

static bool s_quiet_shutdown_muted = false;

static bool is_quiet_shutdown_enabled(void)
{
    const char *e = getenv("NS_QUIET_SHUTDOWN");
    if (e && strcmp(e, "0") == 0)
        return false;
    return true;
}

static void quiet_shutdown_engage(void)
{
    if (is_quiet_shutdown_enabled()) {
        audio_set_host_quiet(true);
        s_quiet_shutdown_muted = true;
        fprintf(stderr, "[BOOT] quiet shutdown: audio output muted for Power-key dialog\n");
        fflush(stderr);
    }
}

static void quiet_shutdown_cleanup(void)
{
    if (s_quiet_shutdown_muted) {
        audio_set_host_quiet(false);
        s_quiet_shutdown_muted = false;
    }
}

enum {
    PH_IDLE, PH_HOLD_POWER, PH_WAIT_DIALOG, PH_SETTLE_DIALOG,
    PH_PAUSED, PH_VERIFY, PH_DONE
};

static int s_shutdown_phase = 0;
static int s_shutdown_counter = 0;
static int s_returns_sent = 0;
static int s_action_kind = 0;

static void e2e_reset_shutdown_state(void)
{
    quiet_shutdown_cleanup();
    s_shutdown_phase = 0;
    s_shutdown_counter = 0;
    s_returns_sent = 0;
    s_action_kind = 0;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: fixture <scenario>\n");
        return 1;
    }
    const char *mode = argv[1];

    if (strcmp(mode, "gate_check") == 0) {
        quiet_shutdown_engage();
        if (is_quiet_shutdown_enabled()) {
            assert(g_main_muted == true);
            assert(s_quiet_shutdown_muted == true);
            assert(g_mute_count == 1);
            quiet_shutdown_cleanup();
            assert(g_main_muted == false);
            assert(s_quiet_shutdown_muted == false);
            assert(g_unmute_count == 1);
        } else {
            assert(g_main_muted == false);
            assert(s_quiet_shutdown_muted == false);
            assert(g_mute_count == 0);
        }
        printf("OK gate_check\n");
        return 0;
    }

    if (strcmp(mode, "flow_complete") == 0) {
        assert(s_shutdown_phase == PH_IDLE);
        quiet_shutdown_engage();
        s_shutdown_phase = PH_HOLD_POWER;
        assert(g_main_muted == true);

        s_shutdown_phase = PH_WAIT_DIALOG;
        assert(g_main_muted == true);

        s_shutdown_phase = PH_SETTLE_DIALOG;
        assert(g_main_muted == true);

        s_shutdown_phase = PH_VERIFY;
        assert(g_main_muted == true);

        quiet_shutdown_cleanup();
        s_shutdown_phase = PH_DONE;
        assert(g_main_muted == false);
        assert(s_quiet_shutdown_muted == false);

        printf("OK flow_complete\n");
        return 0;
    }

    if (strcmp(mode, "flow_cancelled") == 0) {
        quiet_shutdown_engage();
        s_shutdown_phase = PH_SETTLE_DIALOG;
        assert(g_main_muted == true);

        // Dialog disappeared / cancelled before readiness
        quiet_shutdown_cleanup();
        s_shutdown_phase = PH_WAIT_DIALOG;
        assert(g_main_muted == false);
        assert(s_quiet_shutdown_muted == false);

        printf("OK flow_cancelled\n");
        return 0;
    }

    if (strcmp(mode, "flow_paused") == 0) {
        quiet_shutdown_engage();
        s_shutdown_phase = PH_SETTLE_DIALOG;
        assert(g_main_muted == true);

        // Confirmation paused at modal for manual VNC input
        quiet_shutdown_cleanup();
        s_shutdown_phase = PH_PAUSED;
        assert(g_main_muted == false);
        assert(s_quiet_shutdown_muted == false);

        printf("OK flow_paused\n");
        return 0;
    }

    if (strcmp(mode, "warm_reset") == 0) {
        quiet_shutdown_engage();
        s_shutdown_phase = PH_HOLD_POWER;
        assert(g_main_muted == true);
        assert(s_quiet_shutdown_muted == true);

        e2e_reset_shutdown_state();
        assert(s_shutdown_phase == PH_IDLE);
        assert(g_main_muted == false);
        assert(s_quiet_shutdown_muted == false);

        printf("OK warm_reset\n");
        return 0;
    }

    if (strcmp(mode, "guest_mute_preserved") == 0) {
        audio_set_main_mute(true);          // the user muted the Mac before shutting down
        int writes_before = g_guest_mute_writes;
        quiet_shutdown_engage();
        quiet_shutdown_cleanup();
        assert(g_guest_mute == true);       // their mute survives the dialog
        assert(g_guest_mute_writes == writes_before);
        assert(g_main_muted == false);      // host-only quiet released
        printf("OK guest_mute_preserved\n");
        return 0;
    }

    fprintf(stderr, "unknown scenario: %s\n", mode);
    return 1;
}
"""


class QuietShutdownTest(SourceAuditCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp_dir = tempfile.TemporaryDirectory(prefix="ns-quiet-shutdown-")
        cls.fixture_src = Path(cls.tmp_dir.name) / "fixture.cpp"
        cls.fixture_bin = Path(cls.tmp_dir.name) / "fixture"
        cls.fixture_src.write_text(FIXTURE_CPP, encoding="utf-8")
        res = subprocess.run(
            ["c++", "-std=c++11", "-Wall", "-Wextra", "-Werror",
             str(cls.fixture_src), "-o", str(cls.fixture_bin)],
            capture_output=True, text=True, timeout=120,
        )
        if res.returncode != 0:
            raise RuntimeError(f"Failed to compile fixture: {res.stderr}")

    @classmethod
    def tearDownClass(cls):
        cls.tmp_dir.cleanup()

    def run_fixture(self, mode: str, env_overrides: dict | None = None) -> subprocess.CompletedProcess:
        env = os.environ.copy()
        if env_overrides:
            env.update(env_overrides)
        return subprocess.run(
            [str(self.fixture_bin), mode],
            env=env,
            capture_output=True,
            text=True, timeout=30,
        )

    def test_gate_default_on(self):
        env = os.environ.copy()
        env.pop("NS_QUIET_SHUTDOWN", None)
        res = subprocess.run([str(self.fixture_bin), "gate_check"], env=env, capture_output=True, text=True, timeout=30)
        self.assertEqual(res.returncode, 0, res.stderr)
        self.assertIn("OK gate_check", res.stdout)
        self.assertIn("[BOOT] quiet shutdown: audio output muted for Power-key dialog", res.stderr)

    def test_gate_opt_out(self):
        res = self.run_fixture("gate_check", {"NS_QUIET_SHUTDOWN": "0"})
        self.assertEqual(res.returncode, 0, res.stderr)
        self.assertIn("OK gate_check", res.stdout)
        self.assertNotIn("quiet shutdown", res.stderr)

    def test_gate_explicit_on(self):
        res = self.run_fixture("gate_check", {"NS_QUIET_SHUTDOWN": "1"})
        self.assertEqual(res.returncode, 0, res.stderr)
        self.assertIn("OK gate_check", res.stdout)
        self.assertIn("[BOOT] quiet shutdown: audio output muted for Power-key dialog", res.stderr)

    def test_flow_complete(self):
        res = self.run_fixture("flow_complete")
        self.assertEqual(res.returncode, 0, res.stderr)
        self.assertIn("OK flow_complete", res.stdout)
        self.assertIn("[BOOT] quiet shutdown: audio output muted for Power-key dialog", res.stderr)

    def test_flow_cancelled(self):
        res = self.run_fixture("flow_cancelled")
        self.assertEqual(res.returncode, 0, res.stderr)
        self.assertIn("OK flow_cancelled", res.stdout)

    def test_flow_paused(self):
        res = self.run_fixture("flow_paused")
        self.assertEqual(res.returncode, 0, res.stderr)
        self.assertIn("OK flow_paused", res.stdout)

    def test_warm_reset(self):
        res = self.run_fixture("warm_reset")
        self.assertEqual(res.returncode, 0, res.stderr)
        self.assertIn("OK warm_reset", res.stdout)

    def test_guest_mute_preserved(self):
        res = self.run_fixture("guest_mute_preserved")
        self.assertEqual(res.returncode, 0, res.stderr)
        self.assertIn("OK guest_mute_preserved", res.stdout)

    def test_emul_op_source_audit(self):
        emul_op = read_source(SHEEP_DIR / "src/emul_op.cpp")
        self.assertIn('getenv("NS_QUIET_SHUTDOWN")', emul_op)
        self.assertIn('audio_set_host_quiet(true)', emul_op)
        self.assertIn('audio_set_host_quiet(false)', emul_op)
        # The guest-visible mute must never be driven by quiet shutdown (#2560 review).
        quiet = emul_op[emul_op.index("static bool s_quiet_shutdown_muted"):emul_op.index("static void e2e_reset_shutdown_state")]
        self.assertNotIn("audio_set_main_mute(", quiet)
        for backend in ("SheepShaver/src/SDL/audio_sdl3.cpp",):
            src = read_source(REPO_ROOT / backend)
            self.assertIn("void audio_set_host_quiet(bool quiet)", src)
            self.assertIn("host_quiet.load(", src)
        self.assertIn(
            '[BOOT] quiet shutdown: audio output muted for Power-key dialog\\n',
            emul_op,
        )

        # Engagement on both host shutdown and host restart in PH_IDLE
        idle_block = emul_op[emul_op.index("if (s_shutdown_phase == PH_IDLE)"):emul_op.index("case PH_WAIT_DIALOG:")]
        self.assertSourceCount(idle_block, "quiet_shutdown_engage();", 2)
        self.assertIn("host_restart_requested", idle_block)
        self.assertIn("host_shutdown_requested", idle_block)

        # Cleanup in reset, disappear/cancel, pause, and dialog cleared, plus #2502's
        # microbug-nmi receipt: in MicroBug the dialog never comes, so the heartbeat
        # receipt is the only place host audio can be given back.
        self.assertSourceCount(emul_op, "quiet_shutdown_cleanup();", 6)
        heartbeat = emul_op[emul_op.index("static void power_receipt_heartbeat(void)\n{"):]
        heartbeat = heartbeat[:heartbeat.index("\n}\n")]
        self.assertSourceCount(heartbeat, "quiet_shutdown_cleanup();", 1)
        self.assertIn("power_receipt(when) && s_quiet_shutdown_muted", heartbeat)


if __name__ == "__main__":
    unittest.main()
