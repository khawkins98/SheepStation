#!/usr/bin/env python3
"""Offline exit-status contract for the #2958 SIGTERM route through ``ss-slot-boot.sh``.

The emulator now takes SIGTERM on a dedicated sigwait thread (``src/include/ns_term_route.h``)
and ends the process by directing SIGTERM at that thread. The claim this pins: a parent still
sees a death BY SIGTERM, so the wrapper's watchdog end is still ``EXIT=124 TIMED_OUT=1`` (143
remapped), with no crash-report wait, exactly as for the historical default action
(``NS_TERM_ROUTE=0``).

The fake emulator is a small C++ program compiled from the real header: it prints the banner the
wrapper requires, installs the route the way ``main()`` does (or not, for the legacy arm), and
keeps two threads busy until the wrapper's TERM. No emulator, guest or Mach fault is involved,
so this says nothing about the SIGBUS race itself (the offline model in the #2958 evidence
covers that) -- only that the route is status-compatible with the wrapper.
"""

import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


TOOLS = Path(__file__).resolve().parents[1]
SLOT_BOOT = TOOLS / "core/ss-slot-boot.sh"
INCLUDE = TOOLS.parent / "src" / "include"
BANNER = "PowerPC CPU emulator by term-route-fixture"

FAKE_EMULATOR_C = r"""
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include "ns_term_route.h"
static volatile unsigned long n;
static void *spin(void *a) { (void)a; for (;;) ++n; return NULL; }
int main(void) {
    NsTermRouteMode m = ns_term_route_parse(getenv("NS_TERM_ROUTE"));
    if (m == NS_TERM_ROUTE_INVALID) { fprintf(stderr, "[TERM-ROUTE] REFUSED\n"); return 2; }
    if (m == NS_TERM_ROUTE_ON && !ns_term_route_install()) return 90;
    printf("%s\n", BANNER); fflush(stdout);
    pthread_t t; pthread_create(&t, NULL, spin, NULL);
    for (;;) ++n;
}
"""


def _compiler():
    for cc in ("c++", "clang++", "g++"):   # the header is C++ (bool, unnamed parameters)
        path = shutil.which(cc)
        if path:
            return path
    return None


class TermRouteThroughSlotWrapper(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cc = _compiler()
        if cc is None:
            raise unittest.SkipTest("no C++ compiler: fixture cannot be built (UNMEASURED)")
        cls._tmp = tempfile.TemporaryDirectory()
        root = Path(cls._tmp.name)
        src = root / "fake.cpp"
        src.write_text(FAKE_EMULATOR_C.replace("BANNER", '"' + BANNER + '"'), encoding="utf-8")
        cls.binary = root / "fake-emulator"
        subprocess.run([cc, "-O1", "-pthread", f"-I{INCLUDE}", "-o", str(cls.binary), str(src)],
                       check=True, capture_output=True, text=True, timeout=120)

    @classmethod
    def tearDownClass(cls):
        cls._tmp.cleanup()

    def _run(self, *extra_env):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            template = root / "t.prefs"
            template.write_text("machine newworld\n", encoding="utf-8")
            reports = root / "reports"
            reports.mkdir()
            env = {**os.environ,
                   "NS_SLOTS_ROOT": str(root / "slots"),
                   # Private host-lease root: the wrapper otherwise waits on the shared
                   # /tmp/ss-host-exclusive lock and queues behind another agent's boot (#2953).
                   "NS_HOST_EXCLUSIVE_ROOT": str(root / "slots") + "-hostx",
                   "NS_SLOT_CRASH_REPORT_DIRS": str(reports),
                   "NS_SLOT_CRASH_REPORT_WAIT": "30"}
            cmd = [str(SLOT_BOOT), "--slot", "0", "--timeout", "1",
                   "--binary", str(self.binary), "--prefs", str(template)]
            for kv in extra_env:
                cmd += ["--setenv", kv]
            result = subprocess.run(cmd, text=True, capture_output=True, check=False, env=env,
                                    timeout=120)
            line = [ln for ln in result.stdout.splitlines() if ln.startswith("SLOT=")]
            self.assertTrue(line, f"no SLOT= line:\n{result.stdout}\n{result.stderr}")
            fields = dict(part.split("=", 1) for part in line[-1].split())
            rundir = Path(fields["RUNDIR"])
            log = (rundir / "boot.log").read_text(errors="replace")
            launch = (rundir / "launch").read_text(errors="replace")
            return result, fields, log, launch

    def _assert_watchdog_term_end(self, result, fields, launch):
        self.assertEqual(fields.get("EXIT"), "124", result.stdout)
        self.assertEqual(fields.get("TIMED_OUT"), "1", result.stdout)
        # Our own TERM is not a crash: no report wait, no crash_report line for it.
        self.assertNotIn("no macOS crash report found", result.stderr)
        self.assertNotIn("crash_report=", launch)

    def test_route_default_ends_as_watchdog_term(self):
        result, fields, log, launch = self._run()
        self._assert_watchdog_term_end(result, fields, launch)
        self.assertIn("[TERM-ROUTE] SIGTERM taken on the dedicated thread", log)

    def test_legacy_switch_ends_identically(self):
        result, fields, log, launch = self._run("NS_TERM_ROUTE=0")
        self._assert_watchdog_term_end(result, fields, launch)
        self.assertNotIn("[TERM-ROUTE] SIGTERM taken", log)

    def test_invalid_switch_is_refused_before_the_banner(self):
        result, fields, log, _ = self._run("NS_TERM_ROUTE=yes")
        self.assertIn("[TERM-ROUTE] REFUSED", log)
        self.assertNotEqual(fields.get("EXIT"), "124", result.stdout)


if __name__ == "__main__":
    unittest.main()
