#!/usr/bin/env python3
"""Launch-record contract for `ss-slot-boot.sh --dry-run` (#1362, from #1357).

WHY THIS SUITE EXISTS. #1357 added four run-provenance fields to the per-run launch
record (`src_tree_hash`, `src_tree_from`, `git_dirty`, `instr_env_hash`). Checking that
they were actually written meant taking a REAL SLOT LEASE on a shared host with
`--binary /bin/echo` -- one of eight slots, held to verify string formatting. `--dry-run`
writes the record and exits, and this module is the runner that consumes it.

The suite is deliberately built around two failure modes this project has paid for:

  * PRESENCE IS NOT ACCURACY. A field that is always written and always wrong passes any
    "is the key there?" assertion. So every provenance field is checked against an
    independently computed truth (`git rev-parse HEAD:SheepShaver/src`, `git status
    --porcelain`) or by a DIFFERENTIAL -- change one input, the field must move; change
    only an isolation coordinate, it must not.

  * A FLAG THAT SKIPS PREFLIGHT IS A GATE THAT VERIFIES NOTHING. `--dry-run` must refuse
    every config a boot would refuse. `RefusalsStillFire` pins all five refusals and
    asserts no record is left behind, so the flag cannot quietly become an escape hatch.

`test_boot_signature_provenance.py` (#1357) covers boot-signature.sh's sign and compare
modes directly; this module covers the ss-slot-boot.sh path that FEEDS them, which is
where the fields actually reach an archived evidence directory.

Asset-free and binary-free by construction (it runs in the assets-less
`make -C SheepShaver test-tools-ci` lane): every case supplies its own stub `--binary`.
"""

import hashlib
import json
import select
import shlex
import os
import re
import shutil
import shlex
import subprocess
import signal
import sys
import tempfile
import threading
import time
import unittest
import uuid
from pathlib import Path

TOOLS = Path(__file__).resolve().parents[1]
SLOT_BOOT = TOOLS / "core/ss-slot-boot.sh"
BOOT_SIG = TOOLS / "diagnostics/boot-signature.sh"
REPO = TOOLS.parent.parent

# HANG BOUND, not an assertion: only turns a stuck child or fixture into a failure
# instead of a hung suite. A fixed 10 s "exclusive run never started" deadline was missed
# by ~50 ms at load5 ~80 with nothing wrong (baseline 9/10). No test below claims that
# anything is fast; the sleeps that remain are fixture inputs (a foreign emulator that
# must outlive a drain), asserted by ORDER and lower bounds only.
HANG_S = 120

SHORT_HASH = re.compile(r"^[0-9a-f]{12}$")
GIT_OID = re.compile(r"^[0-9a-f]{40}$")


def git(*args: str, cwd: Path = REPO) -> str:
    proc = subprocess.run(("git", *args), cwd=cwd,
                          capture_output=True, text=True, timeout=60)
    return proc.stdout.strip() if proc.returncode == 0 else ""


def parse_record(path: Path) -> dict:
    """Parse a launch record. Later keys win, matching how the readers treat it."""
    out = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        key, sep, value = line.partition("=")
        if sep:
            out[key] = value
    return out


class DryRunCase(unittest.TestCase):
    """Base: a scratch tree, a stub binary, and a slots root nothing may touch."""

    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="i1362-"))
        self.addCleanup(shutil.rmtree, self.tmp, ignore_errors=True)
        # A stub that WOULD leave a mark if it were ever executed. Used as the
        # in-band control for "nothing launched": an assertion that no emulator ran
        # is worthless unless the stub demonstrably marks the filesystem when it does
        # run -- see test_nothing_is_launched, which proves both halves.
        self.marker = self.tmp / "LAUNCHED"
        self.binary = self.tmp / "stub-emulator"
        self.binary.write_text(
            f"#!/bin/sh\necho ran > {self.marker}\n", encoding="utf-8")
        self.binary.chmod(0o755)
        # A slots root of our own, so "no slot was taken" is checkable and a stray
        # write cannot land in the shared /tmp/ss-slots other agents are using.
        self.slots_root = self.tmp / "slots"

    def dry_run(self, *args: str, out: str = "run", expect_rc: int = 0):
        rundir = self.tmp / out
        env = dict(os.environ,
                   NS_SLOTS_ROOT=str(self.slots_root),
                   NS_HOST_EXCLUSIVE_ROOT=str(self.tmp / "hostx"))
        proc = subprocess.run(
            [str(SLOT_BOOT), f"--dry-run={rundir}",
             "--binary", str(self.binary), *args],
            capture_output=True, text=True, env=env, timeout=120)
        self.assertEqual(proc.returncode, expect_rc,
                         f"rc={proc.returncode}\nstdout:{proc.stdout}\nstderr:{proc.stderr}")
        return rundir, proc

    def record(self, *args: str, out: str = "run") -> dict:
        rundir, _ = self.dry_run(*args, out=out)
        return parse_record(rundir / "launch")


class RecordIsWrittenWithoutALease(DryRunCase):

    def test_nothing_is_launched(self):
        """The stub marks the filesystem when run; a dry run must leave no mark.

        Both halves are asserted here. The positive control (running the stub directly)
        is what stops this from being a zero that proves nothing -- without it, a stub
        that could never write the marker would report success by being absent.
        """
        rundir, _ = self.dry_run()
        self.assertFalse(self.marker.exists(),
                         "--dry-run executed the emulator binary")
        subprocess.run([str(self.binary)], check=True, timeout=30)
        self.assertTrue(self.marker.exists(),
                        "positive control failed: the stub never marks anything, so "
                        "the assertion above could not have detected a launch")
        self.assertFalse((rundir / "boot.log").exists(),
                         "a dry run must not produce a boot log")

    def test_no_slot_is_acquired(self):
        self.dry_run()
        self.assertFalse(self.slots_root.exists(),
                         f"--dry-run created state under {self.slots_root}")

    def test_record_announces_itself_on_the_first_line(self):
        """`dry_run=1` must be the FIRST line: a dry-run record has the same shape as a
        boot's, so an archived one read as a boot receipt would be a forged provenance."""
        rundir, proc = self.dry_run()
        first = (rundir / "launch").read_text(encoding="utf-8").splitlines()[0]
        self.assertEqual(first, "dry_run=1")
        self.assertIn("DRY_RUN=1", proc.stdout)
        self.assertIn(f"LAUNCH={rundir}/launch", proc.stdout)
        # The lease is written beside the record, not into a shared slot directory.
        self.assertEqual(parse_record(rundir / "lease")["dry_run"], "1")

    def test_no_verdict_file(self):
        """Nothing ran, so nothing was adjudicated; a verdict would be an invention."""
        rundir, _ = self.dry_run()
        self.assertFalse((rundir / "verdict").exists())

    def test_record_carries_the_resolved_env_and_label(self):
        rec = self.record("--label", "i1362-check",
                          "--env", "NS_M18_DEV_ATA=0 NS_VM_SELECTOR_CENSUS=1")
        self.assertEqual(rec["label"], "i1362-check")
        self.assertEqual(rec["binary"], str(self.binary))
        self.assertIn("NS_VM_SELECTOR_CENSUS=1", rec["env"])
        # Per-slot isolation coordinates are resolved, not left as placeholders.
        self.assertIn(f"HOME={self.tmp / 'run'}", rec["env"])


class ProvenanceFieldsAreCorrect(DryRunCase):
    """#1357's four fields, checked against independently computed truth."""

    def test_src_tree_hash_equals_the_real_source_tree(self):
        rec = self.record()
        self.assertRegex(rec["src_tree_hash"], GIT_OID)
        # The stub binary lives in /tmp, outside any checkout, so the LAUNCHER's repo is
        # the one described -- and the record must say so rather than letting a reader
        # attribute the hash to the binary.
        self.assertEqual(rec["src_tree_from"], "launcher-repo")
        self.assertEqual(rec["src_tree_scope"], "ss-src-shared-v2")
        if not git("status", "--porcelain", "--", "SheepShaver/src"):
            empty_tree = subprocess.check_output(["git", "mktree"], cwd=REPO,
                                                 input="", text=True, timeout=60).strip()
            shared_tree = empty_tree
            if (REPO / "shared").exists():
                shared_tree = git("rev-parse", "HEAD:shared")
            entries = (f"040000 tree {git('rev-parse', 'HEAD:SheepShaver/src')}\tSheepShaver-src\n"
                       f"040000 tree {shared_tree}\tshared\n")
            expected = subprocess.check_output(["git", "mktree"], cwd=REPO,
                                               input=entries, text=True, timeout=60).strip()
            self.assertEqual(rec["src_tree_hash"], expected,
                             "clean source roots must hash to the versioned composite tree")
            self.assertEqual(rec["src_tree_dirty"], "no")
        else:
            self.assertEqual(rec["src_tree_dirty"], "yes")

    def test_src_tree_from_names_the_binarys_repo_when_there_is_one(self):
        """A binary inside a checkout must be attributed to THAT checkout (#1351: the
        measured binary was built in a different worktree from the launcher)."""
        # The launcher checkout is shared by the parallel shards. Putting the
        # stub in its source tree changes the hash observed by the clean-tree test.
        binary_repo = self.tmp / "binary-repo"
        binary = binary_repo / "SheepShaver/src/Unix/stub-emulator"
        binary.parent.mkdir(parents=True)
        binary.write_text("#!/bin/sh\nexit 0\n", encoding="utf-8")
        binary.chmod(0o755)
        shared = binary_repo / "shared/fixture.c"
        shared.parent.mkdir()
        shared.write_text("int fixture_source;\n", encoding="utf-8")
        for args in (
            ("init", "-q"),
            ("add", "--", "SheepShaver/src", "shared"),
            ("-c", "user.name=Test", "-c", "user.email=test@example.invalid",
             "-c", "commit.gpgsign=false", "commit", "-qm", "fixture"),
        ):
            subprocess.run(("git", *args), cwd=binary_repo, check=True, timeout=60)

        rec = self.record("--binary", str(binary), out="inrepo")
        self.assertEqual(rec["src_tree_from"], "binary-repo")
        self.assertRegex(rec["src_tree_hash"], GIT_OID)
        self.assertEqual(rec["src_tree_dirty"], "no")

    def test_git_dirty_agrees_with_the_working_tree(self):
        rec = self.record()
        porcelain = git("status", "--porcelain")
        if porcelain:
            self.assertEqual(rec["git_dirty"], "yes")
            self.assertEqual(int(rec["git_dirty_files"]),
                             len(porcelain.splitlines()))
            self.assertRegex(rec["git_dirty_hash"], SHORT_HASH)
        else:
            self.assertEqual(rec["git_dirty"], "no")
            self.assertNotIn("git_dirty_hash", rec)
        self.assertEqual(rec["git_head"], git("rev-parse", "HEAD"))

    def test_instr_env_hash_moves_with_the_instruments(self):
        """An instrument delta between two campaigns is exactly what #1351 had to
        reconstruct by hand. If arming a census does not move this hash, the field
        cannot answer the question it was added for."""
        base = self.record(out="a")
        armed = self.record("--env", "NS_VM_SELECTOR_CENSUS=1", out="b")
        self.assertRegex(base["instr_env_hash"], SHORT_HASH)
        self.assertNotEqual(base["instr_env_hash"], armed["instr_env_hash"])
        self.assertIn("NS_VM_SELECTOR_CENSUS=1", armed["instr_env"])

    def test_instr_env_hash_ignores_where_the_run_wrote(self):
        """Two dry runs of the same config in different directories armed the same
        instruments. A hash that moved with the run directory would report a false
        instrument delta on every pair of archived boots."""
        a = self.record("--env", "NS_VM_SELECTOR_CENSUS=1", out="a")
        b = self.record("--env", "NS_VM_SELECTOR_CENSUS=1", out="b")
        self.assertNotEqual(a["prefs"], b["prefs"])   # different run dirs, really
        self.assertEqual(a["instr_env_hash"], b["instr_env_hash"])
        self.assertEqual(a["boot_sig"], b["boot_sig"])

    def test_real_wrapper_records_normalized_and_raw_prefs_digests_separately(self):
        """The wrapper must expose both contracts from its real boot-signature helper.

        The generated prefs contain a run-local path.  Equal behavior across two slots
        therefore keeps prefs_md5 stable, while the raw file digest must differ and
        must equal the actual generated bytes used by that run.
        """
        disk = self.tmp / "fixture.dsk"
        disk.write_bytes(b"fixture disk")
        template = self.tmp / "prefs-template"
        template.write_text(f"disk {disk}\n", encoding="utf-8")
        a = self.record("--prefs", str(template), out="a")
        b = self.record("--prefs", str(template), out="b")
        self.assertRegex(a["prefs_md5"], r"^[0-9a-f]{32}$")
        self.assertRegex(a["prefs_file_md5"], r"^[0-9a-f]{32}$")
        self.assertEqual(a["prefs_md5"], b["prefs_md5"])
        self.assertNotEqual(a["prefs_file_md5"], b["prefs_file_md5"])
        for record in (a, b):
            raw = hashlib.md5(Path(record["prefs"]).read_bytes()).hexdigest()
            self.assertEqual(record["prefs_file_md5"], raw)
            self.assertNotEqual(record["prefs_md5"], raw,
                                "fixture must exercise real run-directory normalization")

    def test_record_is_consumable_by_boot_signature_compare(self):
        """The record is only useful if the adjudicator can read it. Close the loop."""
        self.dry_run("--env", "NS_VM_SELECTOR_CENSUS=1", out="a")
        self.dry_run("--env", "NS_VM_SELECTOR_CENSUS=0", out="b")
        proc = subprocess.run(
            [str(BOOT_SIG), "--compare", str(self.tmp / "a"), str(self.tmp / "b")],
            capture_output=True, text=True, check=True, timeout=120)
        self.assertIn("SAME CODE", proc.stdout)
        self.assertIn("NS_VM_SELECTOR_CENSUS", proc.stdout,
                      "the instrument delta must be reported key by key")


class ExclusiveLease(DryRunCase):
    """`--exclusive` takes the machine-wide lease for one ordinary arm and releases it.

    Lives in this module (not a new one) so it runs in both automatic runners without a
    runner-registry edit. The wrapper runs for real against a stub binary that is NOT an
    emulator; slot and host-lease roots are private temp dirs, and the foreign-emulator
    process names are overridden to unique names, so live boots on a shared host neither
    block these tests nor are observed by them.
    """

    def setUp(self):
        super().setUp()
        tag = uuid.uuid4().hex[:8]
        self.proc_name = f"nsx{tag}"          # <= 15 chars, so a truncated name still matches
        # Stand-in for qemu-system-ppc: the wrapper's QEMU check is overridden to the NAME
        # pattern "<qemu_name>.*", the same shape as the default "qemu-system-ppc.*".
        # 12 chars, so the Linux 15-char comm holds it whole.
        self.qemu_name = f"nq{tag[:6]}-ppc"
        self.hostx = self.tmp / "hostx"
        self.events = self.tmp / "events"
        # The stub records, while it runs, the active boot-flock holder PIDs.
        self.binary.write_text(
            "#!/bin/sh\n"
            f"holders=\"$(ls {self.hostx}/holders 2>/dev/null | tr '\\n' ',' | sed 's/,$//')\"\n"
            f"echo \"start $(date +%s) holders=${{holders}} admitted=${{NS_BOOT_ADMITTED:-}}\" >> {self.events}\n"
            "if [ -n \"${STUB_RELEASE:-}\" ]; then\n"
            f"  _end=$(( $(date +%s) + ${{STUB_SLEEP:-{HANG_S}}} ))\n"
            "  while [ ! -f \"$STUB_RELEASE\" ] && [ \"$(date +%s)\" -lt \"$_end\" ]; do sleep 0.1; done\n"
            "else\n"
            "  sleep \"${STUB_SLEEP:-0}\"\n"
            "fi\n"
            f"echo \"end $(date +%s)\" >> {self.events}\n"
            "echo 'PowerPC CPU emulator by exclusive-lease-test'\n",
            encoding="utf-8")

    def env(self, **extra):
        env = dict(os.environ,
                   NS_SLOTS_ROOT=str(self.slots_root),
                   NS_BOOT_FLOCK_ROOT=str(self.hostx),
                   NS_BOOT_SHARED_ROOT=str(self.hostx),
                   NS_HOST_EXCLUSIVE_ROOT=str(self.hostx),
                   NS_HOST_EXCLUSIVE_PGREP_NAME=self.proc_name,
                   NS_HOST_EXCLUSIVE_PGREP_QEMU=f"{self.qemu_name}.*",
                   NS_HOST_EXCLUSIVE_TOKEN="",
                   NS_BOOT_LOCK_ROOT=str(self.tmp / "bootlock"))
        env.pop("NS_BOOT_ADMITTED", None)
        env.update(extra)
        return env

    def boot_flock_free(self) -> bool:
        probe = subprocess.run(
            [sys.executable, str(SLOT_BOOT.with_name("ns_flock.py")), "run",
             "--root", str(self.hostx), "--mode", "exclusive", "--wait", "0", "--", "true"],
            capture_output=True, text=True, timeout=30,
        )
        return probe.returncode == 0

    def hold_exclusive_flock(self) -> subprocess.Popen:
        ready = self.tmp / f"ex-ready-{uuid.uuid4().hex[:6]}"
        proc = subprocess.Popen(
            [sys.executable, str(SLOT_BOOT.with_name("ns_flock.py")), "run",
             "--root", str(self.hostx), "--mode", "exclusive", "--cap", "1", "--",
             sys.executable, "-c",
             "import pathlib, sys, time; pathlib.Path(sys.argv[1]).write_text('1'); time.sleep(120)",
             str(ready)],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        )
        self.addCleanup(self._cleanup_proc, proc)
        deadline = time.monotonic() + HANG_S
        while not ready.exists() and time.monotonic() < deadline:
            time.sleep(0.05)
        self.assertTrue(ready.exists(), "exclusive flock fixture never acquired")
        return proc

    def wrapper(self, *args):
        return [str(SLOT_BOOT), "--timeout", "0", "--binary", str(self.binary), *args]

    def run_wrapper(self, *args, **extra):
        return subprocess.run(self.wrapper(*args), capture_output=True, text=True,
                              env=self.env(**extra), timeout=HANG_S)


    def false_success_claim_env(self):
        bindir = self.tmp / "claim-commands"
        bindir.mkdir()
        interpreter = shutil.which("python3")
        real_mkdir = shutil.which("mkdir")
        (bindir / "mkdir").write_text(
            '#!/bin/sh\nif [ "$1" = -p ]; then exec '+shlex.quote(real_mkdir)+' "$@"; fi\n'
            'exec '+shlex.quote(interpreter)+' - "$1" <<\'PY_FALSE\'\n'
            'import os, sys\n'
            'try: os.mkdir(sys.argv[1])\n'
            'except FileExistsError: pass\nPY_FALSE\n')
        for command in bindir.iterdir():
            command.chmod(0o755)
        return {"PATH": f"{bindir}:{os.environ['PATH']}"}

    def retain_claim_boundary(self, proc, lock):
        dest = os.environ.get("NS_SLOT_CLAIM_TEST_RECEIPTS")
        if dest:
            Path(dest).mkdir(parents=True, exist_ok=True)
            record = dict(test=self.id(), rc=proc.returncode, stdout=proc.stdout, stderr=proc.stderr,
                          source_sha256=hashlib.sha256(SLOT_BOOT.read_bytes()).hexdigest(),
                          foreign_owner=os.getpid(), owners={p.name: p.read_text() for p in lock.iterdir()
                                                           if p.is_file()} if lock.exists() else {})
            with (Path(dest) / "identities.jsonl").open("a") as stream:
                stream.write(json.dumps(record, sort_keys=True)+"\n")

    def test_whole_wrapper_slot_loser_preserves_owner_under_false_success_cli(self):
        lock = self.slots_root / "slot0/lock"
        lock.mkdir(parents=True)
        (lock / "wrapper_pid").write_text(f"{os.getpid()}\n")
        proc = self.run_wrapper("--slot", "0", **self.false_success_claim_env())
        self.retain_claim_boundary(proc, lock)
        self.assertEqual(proc.returncode, 2, proc.stderr)
        self.assertIn("slot 0 is busy", proc.stderr)
        self.assertFalse(self.events.exists(), "loser launched the private stub payload")
        self.assertEqual((lock / "wrapper_pid").read_text(), f"{os.getpid()}\n")

    def gnu_stat_env(self, *, fallback: str, remove_lock: bool = False) -> dict:
        """Emulate GNU `stat -f %m`: failed stdout must not poison fallback output."""
        bindir = self.tmp / "gnu-stat"
        bindir.mkdir(exist_ok=True)
        remover = 'rmdir "$3" 2>/dev/null || true\n' if remove_lock else ''
        (bindir / "stat").write_text(
            "#!/bin/sh\n"
            "if [ \"$1\" = -f ] && [ \"$2\" = %m ]; then\n"
            f"  {remover}"
            "  printf '  File: \"%s\"\\n' \"$3\"\n"
            "  exit 1\n"
            "fi\n"
            "if [ \"$1\" = -c ] && [ \"$2\" = %Y ]; then\n"
            f"  {fallback}\n"
            "fi\n"
            "exec /usr/bin/stat \"$@\"\n",
            encoding="utf-8")
        (bindir / "stat").chmod(0o755)
        return {"PATH": f"{bindir}:{os.environ['PATH']}"}

    def rundir_of(self, proc) -> Path:
        return Path(re.search(r"RUNDIR=(\S+)", proc.stdout).group(1))

    def foreign_emulator(self, seconds: int, name: str | None = None,
                         *, release: Path | None = None) -> subprocess.Popen:
        name = name or self.proc_name
        # The name `pgrep -x` matches differs by host, so BOTH must carry it:
        #  * Linux reads `comm`, the basename of the path passed to execve (symlinks are not
        #    resolved), so exec a symlink named proc_name.
        #  * macOS matches the basename of argv[0] (measured: exec'ing such a symlink with
        #    argv[0]="sleep" is invisible; a #! script shows as its interpreter).
        # The target must also not care what it is called. The original symlink to `sleep`
        # failed that on the Linux CI host, whose `sleep` is a multicall coreutils binary
        # dispatching on argv[0]: it exited 1 at once ("coreutils: unknown program
        # 'nsx...'", PR #1611 run 35122372854). bash ignores argv[0]. `; exit 0` stops bash
        # exec'ing sleep in place, which would rename the process mid-run. A new session
        # lets cleanup kill the child sleep too, so no orphan outlives the test.
        link = self.tmp / name
        link.symlink_to(shutil.which("bash"))
        if release is None:
            argv = [name, "-c", 'sleep "$1"; exit 0', name, str(seconds)]
        else:
            argv = [
                name, "-c",
                'end=$(( $(date +%s) + $1 )); while [ ! -f "$2" ] && [ "$(date +%s)" -lt "$end" ]; do sleep 0.1; done; exit 0',
                name, str(seconds), str(release),
            ]
        proc = subprocess.Popen(argv, executable=str(link), start_new_session=True)

        # Reap the fixture the moment it exits. Linux `pgrep` lists zombies, so an exited
        # but unreaped fixture still looks like a running emulator: the wait test then
        # drained for its whole timeout (PR #1611 run 35154464883). A real emulator's
        # parent reaps it, so the fixture must behave the same way.
        reaper = threading.Thread(target=proc.wait, daemon=True)
        reaper.start()

        def reap():
            if proc.returncode is None:
                try:
                    os.killpg(proc.pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass
            reaper.join(timeout=HANG_S)
        self.addCleanup(reap)
        deadline = time.monotonic() + HANG_S
        while subprocess.run(["pgrep", "-x", name],
                             capture_output=True, timeout=60).returncode != 0:
            self.assertLess(time.monotonic(), deadline, "fixture process never visible")
            time.sleep(0.05)
        # "Visible" once did not prove "running": in run 35122372854 the fixture died at
        # once and its zombie kept two drain cases passing vacuously. The reaper sets
        # returncode when the process exits, so require it still unset here.
        self.assertIsNone(proc.returncode, "fixture process exited instead of running")
        return proc

    def test_acquires_for_the_run_and_releases_after(self):
        proc = self.run_wrapper("--exclusive")
        self.assertEqual(proc.returncode, 0, proc.stderr)
        events = self.events.read_text().splitlines()
        wrapper_pid = parse_record(self.rundir_of(proc).parent.parent / "lease")["wrapper_pid"]
        self.assertIn(f"holders={wrapper_pid}", events[0],
                      "the unified exclusive lock must be held BY THIS WRAPPER while running")
        self.assertIn("admitted=exclusive", events[0])
        self.assertTrue(self.boot_flock_free(), "the lease must be released after the run")
        self.assertEqual(parse_record(self.rundir_of(proc) / "launch")["host_exclusive"],
                         "acquired")

    def test_without_the_flag_no_exclusive_lease_is_taken(self):
        """Control: a plain run takes shared admission, not exclusive."""
        proc = self.run_wrapper()
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertIn("admitted=shared", self.events.read_text())
        self.assertEqual(parse_record(self.rundir_of(proc) / "launch")["host_exclusive"], "off")

    def _cleanup_proc(self, proc: subprocess.Popen):
        if proc.poll() is None:
            proc.kill()
            proc.wait(timeout=HANG_S)
        for stream in (proc.stdout, proc.stderr):
            if stream:
                stream.close()

    def _start_waiting_wrapper(self, name: str, marker: str, *args: str,
                               timeout_message: str, **env_extra: str) -> tuple[subprocess.Popen, Path]:
        stderr_path = self.tmp / f"{name}.stderr"
        stderr_file = stderr_path.open("w+", encoding="utf-8")
        self.addCleanup(stderr_file.close)
        proc = subprocess.Popen(
            self.wrapper(*args), stdout=subprocess.PIPE, stderr=stderr_file,
            text=True, env=self.env(**env_extra),
        )
        self.addCleanup(self._cleanup_proc, proc)
        deadline = time.monotonic() + HANG_S
        while marker not in stderr_path.read_text(encoding="utf-8") and proc.poll() is None:
            self.assertLess(time.monotonic(), deadline, timeout_message)
            time.sleep(0.05)
        return proc, stderr_path

    def test_a_plain_launcher_queues_behind_an_exclusive_run(self):
        release = self.tmp / "release-first"
        first = subprocess.Popen(self.wrapper("--exclusive"), stdout=subprocess.PIPE,
                                 stderr=subprocess.PIPE, text=True,
                                 env=self.env(STUB_RELEASE=str(release), STUB_SLEEP=str(HANG_S)))
        self.addCleanup(self._cleanup_proc, first)
        deadline = time.monotonic() + HANG_S
        while not self.events.exists():
            self.assertIsNone(first.poll(), "exclusive run exited before writing start event")
            self.assertLess(time.monotonic(), deadline, "exclusive run never started")
            time.sleep(0.05)
        second = subprocess.Popen(self.wrapper(), stdout=subprocess.PIPE,
                                  stderr=subprocess.PIPE, text=True,
                                  env=self.env())
        self.addCleanup(self._cleanup_proc, second)
        time.sleep(1.0)
        self.assertIsNone(second.poll(), "second wrapper exited while exclusive run was held")
        self.assertEqual(len(self.events.read_text().splitlines()), 1,
                         "second stub launched while first exclusive lease was held")
        release.touch()
        _, first_err = first.communicate(timeout=HANG_S)
        _, second_err = second.communicate(timeout=HANG_S)
        self.assertEqual(first.returncode, 0, first_err)
        self.assertEqual(second.returncode, 0, second_err)
        rows = [line.split() for line in self.events.read_text().splitlines()]
        first_end = int(rows[1][1])
        second_start = int(rows[2][1])
        self.assertEqual([rows[0][0], rows[1][0], rows[2][0]], ["start", "end", "start"],
                         f"the runs overlapped: {rows}")
        self.assertGreaterEqual(second_start, first_end)

    def test_gnu_stat_stdout_falls_back_for_an_ownerless_slot_lock(self):
        """The slot stale-lock path shares the same portability boundary."""
        slot_lock = self.slots_root / "slot0" / "lock"
        slot_lock.mkdir(parents=True)
        (slot_lock.parent / "lease").write_text(
            "wrapper_pid=99999999\nemu_pid=99999998\n", encoding="utf-8")
        proc = self.run_wrapper("--slot", "0", **self.gnu_stat_env(
            fallback="printf '0\\n'; exit 0"))
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertIn("slot0 lock is stale", proc.stderr)
        self.assertTrue(self.events.exists())
        self.assertFalse(slot_lock.exists())

    def test_live_exclusive_flock_holder_blocks_and_sigkill_releases_immediately(self):
        holder = self.hold_exclusive_flock()
        proc = self.run_wrapper("--exclusive", NS_HOST_EXCLUSIVE_WAIT_SECONDS="1")
        self.assertEqual(proc.returncode, 2, proc.stderr)
        self.assertIn("timed out acquiring exclusive boot lock", proc.stderr)
        self.assertFalse(self.events.exists(), "launched while exclusive flock held")
        holder.kill()
        holder.wait(timeout=30)
        proc2 = self.run_wrapper("--exclusive", NS_HOST_EXCLUSIVE_WAIT_SECONDS="5")
        self.assertEqual(proc2.returncode, 0, proc2.stderr)
        self.assertTrue(self.events.exists())

    def test_its_own_admitted_exclusive_run_passes(self):
        self.hold_exclusive_flock()
        proc = self.run_wrapper("--exclusive", NS_HOST_EXCLUSIVE_WAIT_SECONDS="5",
                                NS_BOOT_ADMITTED="exclusive")
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertEqual(parse_record(self.rundir_of(proc) / "launch")["host_exclusive"],
                         "inherited")
        self.assertTrue(self.events.exists())

    def test_exclusive_under_a_shared_admission_is_refused(self):
        proc = self.run_wrapper("--exclusive", NS_HOST_EXCLUSIVE_WAIT_SECONDS="30",
                                NS_BOOT_ADMITTED="shared")
        self.assertEqual(proc.returncode, 2, proc.stderr)
        self.assertIn("SHARED", proc.stderr)
        self.assertFalse(self.events.exists())

    def test_it_waits_for_a_running_emulator_to_exit_before_launching(self):
        release = self.tmp / "release-foreign"
        foreign = self.foreign_emulator(HANG_S + 60, release=release)
        proc, stderr_path = self._start_waiting_wrapper(
            "wait-emulator", "waiting for running SheepShaver/QEMU processes to exit",
            "--exclusive", timeout_message="wrapper never reached emulator drain loop",
            NS_HOST_EXCLUSIVE_WAIT_SECONDS="120",
        )
        stderr = stderr_path.read_text(encoding="utf-8")
        self.assertIsNone(proc.poll(), f"wrapper exited while foreign emulator ran: {stderr}")
        self.assertIsNone(foreign.poll(), "foreign emulator exited prematurely")
        self.assertFalse(self.boot_flock_free(), "wrapper should hold exclusive flock while draining")
        self.assertFalse(self.events.exists(), "stub launched while foreign emulator was alive")
        released_at = int(time.time())
        release.touch()
        self.assertEqual(foreign.wait(timeout=HANG_S), 0)
        proc.communicate(timeout=HANG_S)
        stderr = stderr_path.read_text(encoding="utf-8")
        self.assertEqual(proc.returncode, 0, stderr)
        self.assertIn("waiting for running SheepShaver/QEMU processes to exit", stderr)
        self.assertTrue(self.events.exists())
        start = int(self.events.read_text().split()[1])
        self.assertGreaterEqual(start, released_at - 1,
                                "the stub launched before the foreign emulator exited")
        self.assertTrue(self.boot_flock_free())

    def mentions_qemu_waiter(self, seconds: int) -> subprocess.Popen:
        proc = subprocess.Popen(["bash", "-c", f'sleep "$1"; exit 0 # {self.qemu_name} --rig',
                                 "waiter", str(seconds)], start_new_session=True)
        reaper = threading.Thread(target=proc.wait, daemon=True)
        reaper.start()

        def reap():
            if proc.returncode is None:
                try:
                    os.killpg(proc.pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass
            reaper.join(timeout=HANG_S)
        self.addCleanup(reap)
        deadline = time.monotonic() + HANG_S
        while str(proc.pid) not in subprocess.run(["pgrep", "-f", self.qemu_name],
                                                  capture_output=True, text=True, timeout=60).stdout.split():
            self.assertLess(time.monotonic(), deadline, "waiter fixture never visible")
            time.sleep(0.05)
        self.assertIsNone(proc.returncode, "waiter fixture exited instead of running")
        return proc

    def test_a_process_that_only_mentions_qemu_does_not_block_the_drain(self):
        self.mentions_qemu_waiter(300)
        proc = self.run_wrapper("--exclusive", NS_HOST_EXCLUSIVE_WAIT_SECONDS="10")
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertNotIn("waiting for running SheepShaver/QEMU processes", proc.stderr)
        self.assertTrue(self.events.exists(), "the stub never launched")
        self.assertTrue(self.boot_flock_free())

    def test_a_process_whose_executable_is_qemu_blocks_the_drain(self):
        """Not weakened: a real QEMU (by executable name) still holds the drain."""
        self.mentions_qemu_waiter(300)
        self.foreign_emulator(300, name=self.qemu_name)
        proc = self.run_wrapper("--exclusive", NS_HOST_EXCLUSIVE_WAIT_SECONDS="2")
        self.assertEqual(proc.returncode, 2, proc.stderr)
        self.assertIn("timed out waiting for other emulators", proc.stderr)
        self.assertFalse(self.events.exists())
        self.assertTrue(self.boot_flock_free(), "a refused run must not keep the host locked")

    def test_a_drain_timeout_releases_the_lease(self):
        self.foreign_emulator(300)
        proc = self.run_wrapper("--exclusive", NS_HOST_EXCLUSIVE_WAIT_SECONDS="2")
        self.assertEqual(proc.returncode, 2, proc.stderr)
        self.assertIn("timed out waiting for other emulators", proc.stderr)
        self.assertFalse(self.events.exists())
        self.assertTrue(self.boot_flock_free(), "a refused run must not keep the host locked")

    def test_dry_run_records_the_request_without_acquiring(self):
        rundir = self.tmp / "dry"
        proc = subprocess.run(
            [str(SLOT_BOOT), f"--dry-run={rundir}", "--exclusive",
             "--binary", str(self.binary)],
            capture_output=True, text=True, env=self.env(), timeout=120)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertEqual(parse_record(rundir / "launch")["host_exclusive"],
                         "dry-run-not-acquired")
        self.assertFalse(self.hostx.exists())

    def test_shared_pool_timeout_still_refuses_loudly(self):
        """A real shared-pool contention refusal must fail loudly, not retry or bypass."""
        self.hold_exclusive_flock()
        proc = self.run_wrapper(NS_HOST_EXCLUSIVE_WAIT_SECONDS="0")
        self.assertEqual(proc.returncode, 2, proc.stderr)
        self.assertIn("timed out waiting for shared boot pool", proc.stderr)
        self.assertFalse(self.events.exists(), "refused run launched the stub payload")

    def test_non_exec_python3_shim_keeps_holder_live_and_releases(self):
        """#85: a non-exec python3 wrapper makes ns_flock.py a grandchild of ss-slot-boot.sh.

        hold-for-parent must recognize the live ancestor rather than exiting rc=0 at once
        and dropping the boot flock (or racing wait_for_host_exclusive into rc=0).
        """
        bindir = self.tmp / "non-exec-py"
        bindir.mkdir()
        real_py = shutil.which("python3")
        self.assertIsNotNone(real_py)
        shim = bindir / "python3"
        shim.write_text(
            "#!/bin/bash\n"
            f"if {shlex.quote(real_py)} \"$@\"; then rc=0; else rc=$?; fi\n"
            "exit \"$rc\"\n",
            encoding="utf-8",
        )
        shim.chmod(0o755)
        for mode_args in ((), ("--exclusive",)):
            with self.subTest(mode_args=mode_args):
                self.events.unlink(missing_ok=True)
                proc = self.run_wrapper(
                    *mode_args,
                    PATH=f"{bindir}{os.pathsep}{os.environ['PATH']}",
                )
                self.assertEqual(proc.returncode, 0, proc.stderr)
                wrapper_pid = parse_record(
                    self.rundir_of(proc).parent.parent / "lease")["wrapper_pid"]
                events = self.events.read_text(encoding="utf-8").splitlines()
                self.assertIn(
                    f"holders={wrapper_pid}", events[0],
                    f"boot flock holder exited prematurely under non-exec shim: {events}",
                )
                self.assertEqual(
                    list((self.hostx / "holders").iterdir()), [],
                    "non-exec shim holder lingered in holders/ after wrapper exit",
                )
                self.assertTrue(self.boot_flock_free(),
                                "boot flock stayed held after shimmed wrapper exit")

    def test_premature_holder_exit_refused_loudly(self):
        """#85: if hold-for-parent exits rc=0 (before or after writing 'acquired'),
        ss-slot-boot.sh must refuse loudly with nonzero status, never admit unguarded."""
        real_py = shutil.which("python3")
        self.assertIsNotNone(real_py)
        for after_acquired in (False, True):
            for mode_args in ((), ("--exclusive",)):
                with self.subTest(after_acquired=after_acquired, mode_args=mode_args):
                    self.events.unlink(missing_ok=True)
                    bindir = self.tmp / f"premature-{int(after_acquired)}-{len(mode_args)}"
                    bindir.mkdir(exist_ok=True)
                    shim = bindir / "python3"
                    write_st = (
                        '  printf "acquired\\n" > "$stfile"\n' if after_acquired else ""
                    )
                    shim.write_text(
                        "#!/bin/bash\n"
                        'if [[ "${4:-}" == "hold-for-parent" ]]; then\n'
                        '  stfile=""\n'
                        '  prev=""\n'
                        '  for arg in "$@"; do\n'
                        '    if [[ "$prev" == "--status-file" ]]; then stfile="$arg"; break; fi\n'
                        '    prev="$arg"\n'
                        '  done\n'
                        f"{write_st}"
                        "  exit 0\n"
                        "fi\n"
                        f"exec {shlex.quote(real_py)} \"$@\"\n",
                        encoding="utf-8",
                    )
                    shim.chmod(0o755)
                    proc = self.run_wrapper(
                        *mode_args,
                        PATH=f"{bindir}{os.pathsep}{os.environ['PATH']}",
                    )
                    self.assertEqual(proc.returncode, 2, proc.stderr)
                    self.assertIn("exited prematurely", proc.stderr)
                    expected_phase = "after acquiring" if after_acquired else "without acquiring"
                    self.assertIn(expected_phase, proc.stderr)
                    self.assertFalse(
                        self.events.exists(),
                        "wrapper launched stub after lock holder exited prematurely",
                    )

    def test_delayed_premature_holder_exit_refused_without_zombie_admission(self):
        """#85: a holder exiting rc=0 right after writing 'acquired' at the 0.05s poll
        boundary becomes an unreaped zombie (Z) where `kill -0` still returns 0.
        ss-slot-boot.sh must detect the zombie/exited state and refuse loudly."""
        real_py = shutil.which("python3")
        self.assertIsNotNone(real_py)
        for mode_args in ((), ("--exclusive",)):
            with self.subTest(mode_args=mode_args):
                self.events.unlink(missing_ok=True)
                bindir = self.tmp / f"zombie-boundary-{len(mode_args)}"
                bindir.mkdir(exist_ok=True)
                shim = bindir / "python3"
                shim.write_text(
                    "#!/bin/bash\n"
                    'if [[ "${4:-}" == "hold-for-parent" ]]; then\n'
                    '  stfile=""\n'
                    '  prev=""\n'
                    '  for arg in "$@"; do\n'
                    '    if [[ "$prev" == "--status-file" ]]; then stfile="$arg"; break; fi\n'
                    '    prev="$arg"\n'
                    '  done\n'
                    '  sleep "${ZOMBIE_DELAY:-0.05}"\n'
                    '  printf "acquired\\n" > "$stfile"\n'
                    "  exit 0\n"
                    "fi\n"
                    f"exec {shlex.quote(real_py)} \"$@\"\n",
                    encoding="utf-8",
                )
                shim.chmod(0o755)
                # Sweep across the 0.05s poll boundary (6 attempts per mode) to cover
                # both pre-fix zombie-window hits and normal early exits.
                for delay in ("0.04", "0.045", "0.05", "0.05", "0.05", "0.055"):
                    proc = self.run_wrapper(
                        *mode_args,
                        PATH=f"{bindir}{os.pathsep}{os.environ['PATH']}",
                        ZOMBIE_DELAY=delay,
                    )
                    self.assertEqual(proc.returncode, 2, f"delay={delay}\n{proc.stderr}")
                    self.assertIn("exited prematurely", proc.stderr)
                    self.assertIn("after acquiring", proc.stderr)
                    self.assertFalse(
                        self.events.exists(),
                        f"wrapper admitted stub on zombie holder at delay={delay}",
                    )

    def test_hold_for_parent_refuses_non_ancestor_parent_pid(self):
        """hold-for-parent must refuse a dead or non-ancestor --parent-pid before acquiring."""
        stfile = self.tmp / "non-ancestor.status"
        stfile.write_text("", encoding="utf-8")
        sleeper = subprocess.Popen(["sleep", "30"])
        self.addCleanup(self._cleanup_proc, sleeper)
        # sleeper is a child of this test process, NOT an ancestor of ns_flock.py.
        for bad_pid in (sleeper.pid, 99999999):
            with self.subTest(bad_pid=bad_pid):
                proc = subprocess.run(
                    [sys.executable, "-I", "-S", str(SLOT_BOOT.with_name("ns_flock.py")),
                     "hold-for-parent", "--root", str(self.hostx), "--mode", "shared",
                     "--cap", "6", "--parent-pid", str(bad_pid),
                     "--status-file", str(stfile), "--wait", "5"],
                    capture_output=True, text=True, timeout=30,
                )
                self.assertEqual(proc.returncode, 2, proc.stderr)
                self.assertIn("not a live ancestor", proc.stderr)
                self.assertEqual(stfile.read_text(encoding="utf-8"), "")
                self.assertTrue(self.boot_flock_free())



class StrictDirectoryClaims(unittest.TestCase):
    """Execute the production claim bodies against private roots, without a guest.

    Dependency stubs only bypass admission/draining outside the claim boundary.
    The adversarial mkdir models the measured false-success CLI; it must never
    authorize owner publication. Optional receipts retain identities before cleanup.
    """

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="slot-claim-")
        self.addCleanup(self.temp.cleanup)
        self.tmp = Path(self.temp.name)
        source = Path(os.environ.get("NS_SLOT_CLAIM_TEST_SOURCE", SLOT_BOOT))
        self.source = source.read_text()
        self.bindir = self.tmp / "bin"
        self.bindir.mkdir()
        self.real_mkdir = shutil.which("mkdir")
        self.python = shutil.which("python3")
        # A losing external mkdir reports success. Parent-directory creation is
        # delegated unchanged; this fixture cannot access any real host lock.
        self.command("mkdir", f'exec {shlex.quote(self.python)} - "$@" <<\'PY_MKDIR\'\n'
                     'import os, sys\n'
                     'if sys.argv[1] == "-p":\n'
                     '    os.execv('+repr(self.real_mkdir)+', '
                     '['+repr(self.real_mkdir)+'] + sys.argv[1:])\n'
                     'try: os.mkdir(sys.argv[1])\n'
                     'except FileExistsError: pass\n'
                     'PY_MKDIR\n')
        # Extracted host release resolves the shipped lease helper through CORE_DIR.
        self.env = dict(os.environ, PATH=f"{self.bindir}:{os.environ['PATH']}",
                        SCRIPT_DIR=str(TOOLS),
                        CORE_DIR=str(SLOT_BOOT.parent),
                        SLOTS_ROOT=str(self.tmp / "slots"),
                        BOOT_FLOCK_ROOT=str(self.tmp / "hostx"),
                        NS_HOST_EXCLUSIVE_WAIT_SECONDS="0", NS_HOST_EXCLUSIVE_TOKEN="", NS_BOOT_ADMITTED="",
                        NS_SLOT_TEST_CLAIM_DELAY="")
        # A private boundary harness executes the unmodified production bodies.
        # Dependencies outside this claim are intentionally not host observations.
        names = ["strict_mkdir", "lease_pid_alive", "lease_get", "try_acquire",
                 "release_host_exclusive", "acquire_host_exclusive"]
        bodies = []
        for name in names:
            match = re.search(r"^"+name+r"\(\).*?^}\n", self.source, re.M | re.S)
            if match:
                bodies.append(match.group())
            elif name != "strict_mkdir":
                self.fail(f"missing production body {name}")
        self.harness = self.tmp / "claims.sh"
        self.harness.write_text('set -euo pipefail\n'
                                'die() { echo "ss-slot-boot: ERROR: $*" >&2; exit 2; }\n'
                                'log() { echo "$*" >&2; }\n'
                                'wait_for_host_exclusive() { :; }\n'
                                'host_emulator_running() { return 1; }\n'
                                'lease_lock_mtime() { printf "0\\n"; }\n'
                                'SLOT="" SLOTDIR="" LOCKDIR=""\n'
                                'HOST_EXCLUSIVE_STATE=off HOST_EXCLUSIVE_HOLDER_PID=""\n'
                                + '\n'.join(bodies))

    def command(self, name, body):
        path = self.bindir / name
        path.write_text("#!/bin/sh\n"+body)
        path.chmod(0o755)

    def run_claim(self, body, **env):
        return subprocess.run([shutil.which("bash"), "-c", 'source "$1"; '+body, "claim", str(self.harness)],
                              env=dict(self.env, **env), capture_output=True, text=True, timeout=HANG_S)

    def retain(self, record):
        record.update(test=self.id(), source_sha256=hashlib.sha256(self.source.encode()).hexdigest())
        dest = os.environ.get("NS_SLOT_CLAIM_TEST_RECEIPTS")
        if dest:
            Path(dest).mkdir(parents=True, exist_ok=True)
            with (Path(dest) / "identities.jsonl").open("a") as stream:
                stream.write(json.dumps(record, sort_keys=True)+"\n")

    def snapshot(self, lock):
        return {p.name: p.read_text() for p in lock.iterdir() if p.is_file()} if lock.exists() else {}

    def test_slot_contenders_false_success_cli_cannot_publish_loser(self):
        self.contenders("slot")

    def contenders(self, kind):
        lock = (self.tmp / "slots/slot0/lock" if kind == "slot" else self.tmp / "hostx/lock")
        claim = "try_acquire 0" if kind == "slot" else "acquire_host_exclusive"
        body = ('read -r start; if '+claim+'; then printf "CLAIMED %s\\n" "$$"; '
                'read -r release; else printf "BUSY %s\\n" "$$"; fi')
        # die exits host losers before an else can run: an outer shell retains
        # their status. Successful claimants hold their own stdin until observed.
        shell = ('bash -c '+shlex.quote('source "$1"; '+body)+' claim "$1" <&0 & '
                 'claim_pid=$!; wait "$claim_pid"; rc=$?; printf "EXIT %s %s\\n" "$claim_pid" "$rc"')
        procs = [subprocess.Popen(["bash", "-c", shell, "driver", str(self.harness)],
                                 env=self.env, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                 stderr=subprocess.PIPE, text=True) for _ in range(3)]
        def cleanup():
            for proc in procs:
                if proc.poll() is None:
                    proc.kill()
                try: proc.communicate(timeout=HANG_S)
                except subprocess.TimeoutExpired: self.fail("claim fixture did not exit")
        self.addCleanup(cleanup)
        for proc in procs:
            proc.stdin.write("start\n")
            proc.stdin.flush()
        rows = []
        for proc in procs:
            self.assertTrue(select.select([proc.stdout], [], [], HANG_S)[0], "claim never produced a receipt")
            rows.append(proc.stdout.readline().strip())
        owners = self.snapshot(lock)
        self.retain(dict(kind=kind, launchers=[p.pid for p in procs],
                         contenders=[row.split()[1] for row in rows], rows=rows, owners=owners))
        winners = [row.split()[1] for row in rows if row.startswith("CLAIMED ")]
        self.assertEqual(len(winners), 1, f"multiple creator claims: {rows}; {owners}")
        key = "wrapper_pid" if kind == "slot" else "owner_pid"
        self.assertEqual(owners[key].strip(), winners[0])
        # Cancelling a losing private fixture cannot alter the winner's owner.
        for proc, row in zip(procs, rows):
            if not row.startswith("CLAIMED ") and proc.poll() is None:
                proc.terminate()
        self.assertEqual(self.snapshot(lock), owners)
        for proc, row in zip(procs, rows):
            if row.startswith("CLAIMED "):
                proc.stdin.write("release\n")
                proc.stdin.flush()
        for proc in procs:
            proc.communicate(timeout=HANG_S)

    def test_operational_error_refuses_slot_and_host(self):
        for kind in ("slot", "host"):
            with self.subTest(kind=kind):
                root = self.tmp / ("slots/slot0" if kind == "slot" else "hostx")
                root.mkdir(parents=True, exist_ok=True)
                self.command("mkdir", 'exit 0\n')
                root.rmdir()
                root.write_text("not a directory")
                claim = "try_acquire 0" if kind == "slot" else "acquire_host_exclusive"
                proc = self.run_claim(claim+'; echo UNEXPECTED-ADMISSION')
                self.retain(dict(kind=kind+"-ENOTDIR", rc=proc.returncode, stderr=proc.stderr))
                self.assertEqual(proc.returncode, 2, proc.stderr)
                self.assertNotIn("UNEXPECTED-ADMISSION", proc.stdout)

    def test_python_startup_failure_is_not_contention_or_fallback(self):
        self.command("python3", 'echo startup-failed >&2; exit 1\n')
        for claim in ("try_acquire 0", "acquire_host_exclusive"):
            with self.subTest(claim=claim):
                proc = self.run_claim(claim+'; echo UNEXPECTED-ADMISSION')
                self.assertEqual(proc.returncode, 2, proc.stderr)
                self.assertIn("startup-failed", proc.stderr)
                self.assertNotIn("UNEXPECTED-ADMISSION", proc.stdout)
                self.assertFalse((self.tmp / "slots/slot0/lock").exists())
                self.assertFalse((self.tmp / "hostx/lock").exists())

    def test_missing_python_refuses_without_external_mkdir_fallback(self):
        # Real command lookup fails, while parent creation still works through
        # the adversarial mkdir fixture's absolute interpreter path.
        for command in ("date", "cat", "sleep", "sed", "head", "tail", "tr", "mktemp", "rm"):
            (self.bindir / command).symlink_to(shutil.which(command))
        for claim in ("try_acquire 0", "acquire_host_exclusive"):
            with self.subTest(claim=claim):
                proc = self.run_claim(claim+'; echo UNEXPECTED-ADMISSION', PATH=str(self.bindir))
                self.assertEqual(proc.returncode, 2, proc.stderr)
                self.assertIn("python3: command not found", proc.stderr)
                self.assertNotIn("UNEXPECTED-ADMISSION", proc.stdout)
                self.assertFalse((self.tmp / "slots/slot0/lock").exists())
                self.assertFalse((self.tmp / "hostx/lock").exists())

    def test_dead_lock_owner_cannot_reclaim_live_lease_process(self):
        lock = self.tmp / "slots/slot0/lock"
        lock.mkdir(parents=True)
        (lock / "wrapper_pid").write_text("99999999\n")
        before = self.snapshot(lock)
        for live_key in ("wrapper_pid", "emu_pid"):
            with self.subTest(live_key=live_key):
                lease = dict(wrapper_pid="99999999", emu_pid="99999998")
                lease[live_key] = str(os.getpid())
                (lock.parent / "lease").write_text(''.join(f"{k}={v}\n" for k, v in lease.items()))
                proc = self.run_claim('if try_acquire 0; then echo UNEXPECTED-ADMISSION; else echo BUSY; fi')
                self.assertEqual(proc.returncode, 0, proc.stderr)
                self.assertEqual(proc.stdout.strip(), "BUSY")
                self.assertEqual(self.snapshot(lock), before)

    def test_stale_slot_reacquires_after_both_lease_pids_die(self):
        lock = self.tmp / "slots/slot0/lock"
        lock.mkdir(parents=True)
        (lock / "wrapper_pid").write_text("99999999\n")
        (lock.parent / "lease").write_text("wrapper_pid=99999999\nemu_pid=99999998\n")
        proc = self.run_claim('try_acquire 0; printf "CLAIMED %s\\n" "$$"')
        owners = self.snapshot(lock)
        self.retain(dict(kind="reclaim", rc=proc.returncode, stdout=proc.stdout, owners=owners))
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertIn("lock is stale", proc.stderr)
        self.assertEqual(owners["wrapper_pid"].strip(), proc.stdout.split()[1])

    def reclaim_successor(self, failure=False):
        lock = self.tmp / "slots/slot0/lock"
        lock.mkdir(parents=True)
        (lock / "wrapper_pid").write_text("99999999\n")
        (lock.parent / "lease").write_text("wrapper_pid=99999999\nemu_pid=99999998\n")
        if failure:
            suffix = f'exec {shlex.quote(self.python)} - "$1" <<\'PY_REPLACE\'\nimport pathlib, sys\np=pathlib.Path(sys.argv[1]).parent; p.rename(p.with_name("retained-stale"))\np.write_text("blocked")\nPY_REPLACE\n'
        else:
            suffix = f'exec {shlex.quote(self.python)} - "$1" <<\'PY_REPLACE\'\nimport os, pathlib, sys\np=pathlib.Path(sys.argv[1]); os.mkdir(p)\n(p/"wrapper_pid").write_text({str(os.getpid())!r}+"\\n")\n(p/"generation").write_text("successor\\n")\nPY_REPLACE\n'
        # Inject a new generation after the permitted stale removal, before the
        # real production reacquisition. Do not broaden or prove reclaim races.
        self.command("rmdir", '/bin/rmdir "$1" || exit $?\n'+suffix)
        proc = self.run_claim('if try_acquire 0; then echo UNEXPECTED-ADMISSION; else echo BUSY; fi')
        return proc, lock

    def test_reclaim_loser_does_not_publish_or_cleanup_successor(self):
        proc, lock = self.reclaim_successor()
        owners = self.snapshot(lock)
        self.retain(dict(kind="reclaim-successor", rc=proc.returncode, stdout=proc.stdout, owners=owners))
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertEqual(proc.stdout.strip(), "BUSY")
        self.assertEqual(owners, {"wrapper_pid": f"{os.getpid()}\n", "generation": "successor\n"})

    def test_reclaim_operational_error_is_fatal(self):
        proc, lock = self.reclaim_successor(failure=True)
        self.assertEqual(proc.returncode, 2, proc.stderr)
        self.assertIn("cannot reclaim", proc.stderr)
        self.assertNotIn("UNEXPECTED-ADMISSION", proc.stdout)
        self.assertFalse(lock.exists())


def parse_host_conditions(path: Path) -> dict:
    """Section name -> {key: [values...]} for the wrapper's host-conditions file."""
    sections: dict = {}
    current = None
    for line in path.read_text(encoding="utf-8").splitlines():
        if line.startswith("[") and line.endswith("]"):
            current = sections.setdefault(line[1:-1], {})
            continue
        key, sep, value = line.partition("=")
        if sep and current is not None:
            current.setdefault(key, []).append(value)
    return sections


class HostConditionsAreRecorded(DryRunCase):
    """#1608: thermal/battery throttling changed boot outcomes on 2026-09-16, and no run
    directory recorded which host state an arm had seen.

    PRESENCE IS NOT ACCURACY: the fixture puts fake `pmset`/`uptime` first on PATH with
    distinctive values, so a field that is written but not taken from the command fails.
    """

    def fake_host_tools(self, *, low_power: str = "1") -> dict:
        bindir = self.tmp / "fakebin"
        bindir.mkdir(exist_ok=True)
        (bindir / "uptime").write_text(
            "#!/bin/sh\necho ' 9:99  up 1 day, load averages: 7.77 6.66 5.55'\n",
            encoding="utf-8")
        (bindir / "pmset").write_text(
            "#!/bin/sh\n"
            "case \"$2\" in\n"
            "  batt) printf \"Now drawing from 'Battery Power'\\n -InternalBattery-0\\t41%%; discharging\\n\" ;;\n"
            "  therm) echo 'CPU_Speed_Limit = 70' ;;\n"
            f"  *) printf ' lowpowermode         {low_power}\\n' ;;\n"
            "esac\n", encoding="utf-8")
        for tool in ("uptime", "pmset"):
            (bindir / tool).chmod(0o755)
        return {"PATH": f"{bindir}:{os.environ['PATH']}"}

    def run_wrapper(self, extra_env: dict, *args: str, out: str = "run"):
        rundir = self.tmp / out
        env = dict(os.environ,
                   NS_SLOTS_ROOT=str(self.slots_root),
                   NS_HOST_EXCLUSIVE_ROOT=str(self.tmp / "hostx"),
                   **extra_env)
        proc = subprocess.run(
            [str(SLOT_BOOT), *args, "--binary", str(self.binary)],
            capture_output=True, text=True, env=env, timeout=120)
        return rundir, proc

    def test_dry_run_records_the_before_snapshot_from_the_real_commands(self):
        rundir, proc = self.run_wrapper(self.fake_host_tools(), f"--dry-run={self.tmp / 'run'}")
        self.assertEqual(proc.returncode, 0, proc.stderr)
        sections = parse_host_conditions(rundir / "host-conditions")
        self.assertEqual(list(sections), ["before"],
                         "a dry run launches nothing, so there is no after-snapshot")
        before = sections["before"]
        self.assertEqual(before["low_power_mode"], ["1"])
        self.assertIn("load averages: 7.77 6.66 5.55", before["uptime"][0])
        self.assertIn("Now drawing from 'Battery Power'", before["batt"])
        self.assertIn("-InternalBattery-0 41%; discharging", before["batt"])
        self.assertEqual(before["therm"], ["CPU_Speed_Limit = 70"])
        self.assertRegex(before["at"][0], r"^[0-9]+$")

    def test_the_value_moves_with_the_host(self):
        """Differential: a field hard-coded to one value would pass the test above."""
        rundir, proc = self.run_wrapper(self.fake_host_tools(low_power="0"),
                                        f"--dry-run={self.tmp / 'run'}")
        self.assertEqual(proc.returncode, 0, proc.stderr)
        before = parse_host_conditions(rundir / "host-conditions")["before"]
        self.assertEqual(before["low_power_mode"], ["0"])

    def test_missing_commands_are_recorded_as_unavailable_not_omitted(self):
        """An absent line must not read as 'no throttling' (e.g. a Linux host)."""
        bindir = self.tmp / "nopmset"
        bindir.mkdir()
        # Only what the wrapper itself needs; deliberately no pmset and no uptime.
        for tool in ("bash", "sh", "date", "sed", "awk", "tr", "cat", "mkdir", "dirname",
                     "git", "md5", "md5sum", "cut", "wc", "grep", "sort", "head", "tail",
                     "mktemp", "basename", "stat", "env", "printf", "shasum", "find",
                     "xargs", "python3", "readlink", "realpath", "uname", "tee", "ls",
                     "chmod", "cp", "rm", "od", "hexdump", "xxd", "tar", "seq", "id"):
            found = shutil.which(tool)
            if found:
                (bindir / tool).symlink_to(found)
        rundir, proc = self.run_wrapper({"PATH": str(bindir)}, f"--dry-run={self.tmp / 'run'}")
        self.assertEqual(proc.returncode, 0, proc.stderr)
        before = parse_host_conditions(rundir / "host-conditions")["before"]
        for key in ("uptime", "low_power_mode", "batt", "therm"):
            self.assertEqual(before[key], ["unavailable"], key)

    def test_a_real_run_records_before_and_after(self):
        """The stub is not an emulator; the wrapper still takes its own slot root."""
        self.binary.write_text(
            "#!/bin/sh\necho 'PowerPC CPU emulator by host-conditions-test'\n",
            encoding="utf-8")
        _, proc = self.run_wrapper(self.fake_host_tools(), "--timeout", "0")
        self.assertEqual(proc.returncode, 0, proc.stderr)
        summary = proc.stdout.strip().splitlines()[-1]
        rundir = Path(re.search(r"RUNDIR=(\S+)", summary).group(1))
        sections = parse_host_conditions(rundir / "host-conditions")
        self.assertEqual(list(sections), ["before", "after"])
        self.assertEqual(sections["after"]["therm"], ["CPU_Speed_Limit = 70"])
        self.assertLessEqual(int(sections["before"]["at"][0]),
                             int(sections["after"]["at"][0]))


class RepeatedKeysCollapseToTheValueThatRuns(DryRunCase):
    """Inheritance overlays by appending, so a flipped parent gate used to be recorded twice
    (`NS_M18_NW_DISK_AUTOMOUNT=0 ... =1` in heavy-finder-v0227-vmon). env(1) applied the last;
    the record now carries only that one, and every hash stays what it was."""

    @staticmethod
    def env_tokens(value: str) -> list:
        return [t for t in value.split(" ") if "=" in t]

    def test_raw_ata_driver_switch_is_recorded_and_cli_wins(self):
        key = "NS_ATA_DRIVER_OVERLAY"
        for extra, expected in (([], "0"), (["--setenv", key + "=1"], "1")):
            proc = subprocess.run(
                [str(SLOT_BOOT), "--print-resolved", "--profile", "newworld-native-product-v0228", *extra],
                env={**os.environ, key: "0"}, capture_output=True, text=True, check=True, timeout=120)
            env = next(line[4:] for line in proc.stdout.splitlines() if line.startswith("env="))
            self.assertEqual([t for t in env.split() if t.startswith(key + "=")], [key + "=" + expected])

    def test_inherited_flip_is_resolved_once_to_the_childs_value(self):
        proc = subprocess.run(
            [str(SLOT_BOOT), "--print-resolved", "--profile", "heavy-finder-v0227-vmon"],
            capture_output=True, text=True, check=True, timeout=120)
        env = [line[4:] for line in proc.stdout.splitlines() if line.startswith("env=")][0]
        hits = [t for t in env.split() if t.startswith("NS_M18_NW_DISK_AUTOMOUNT=")]
        self.assertEqual(hits, ["NS_M18_NW_DISK_AUTOMOUNT=1"])
        # Control: the parent still holds its own =0, so the child really is a flip.
        parent = subprocess.run(
            [str(SLOT_BOOT), "--print-resolved", "--profile", "heavy-ata-aim-addbus"],
            capture_output=True, text=True, check=True, timeout=120).stdout
        self.assertIn("NS_M18_NW_DISK_AUTOMOUNT=0", parent)

    def test_cli_still_wins_and_appears_once(self):
        rec = self.record("--env", "NS_TIME_SCALE=4 NS_X_DUP=0", "--env", "NS_X_DUP=1")
        tokens = self.env_tokens(rec["env"])
        keys = [t.split("=", 1)[0] for t in tokens]
        self.assertEqual(len(keys), len(set(keys)), f"repeated keys remain: {tokens}")
        self.assertIn("NS_TIME_SCALE=4", tokens)      # overrides the wrapper default of 1
        self.assertNotIn("NS_TIME_SCALE=1", tokens)
        self.assertIn("NS_X_DUP=1", tokens)

    def test_a_spaced_value_survives_the_collapse(self):
        rec = self.record("--setenv", "NS_SPACED=a b  c", "--label", "two words")
        self.assertIn("NS_SPACED=a b  c", rec["env"])
        self.assertIn("NS_WINDOW_TITLE=slot 0 \u00b7 #? \u00b7 two words", rec["env"])

    def test_hashes_equal_those_of_the_already_unique_config(self):
        """Signatures already applied last-wins; the collapse must not move them."""
        dup = self.record("--env", "NS_VM_SELECTOR_CENSUS=0", "--env", "NS_VM_SELECTOR_CENSUS=1",
                          out="dup")
        one = self.record("--env", "NS_VM_SELECTOR_CENSUS=1", out="one")
        for field in ("boot_sig", "env_hash", "instr_env_hash"):
            self.assertEqual(dup[field], one[field], field)


class AtaCloneIsValidatedButNotCopied(DryRunCase):

    def test_source_is_validated_and_identified_without_copying(self):
        src = self.tmp / "boot.dsk"
        src.write_bytes(b"x" * 4096)
        rec = self.record("--env", f"NS_M18_ATA_IMAGE={src}", "--clone-ata")
        self.assertEqual(rec["ata_clone_source"], str(src))
        self.assertEqual(rec["ata_clone_method"], "dry-run-not-cloned",
                         "the record must not claim a clone that was never made")
        self.assertEqual(rec["ata_clone_source_size"], "4096")
        self.assertRegex(rec["ata_clone_source_file_id"], r"^\d+:\d+$")
        # ata_identity is the SOURCE's identity, so the signature a dry run produces is
        # the one a real boot of the same media would produce.
        self.assertIn(str(src), rec["ata_identity"])
        self.assertEqual(
            list((self.tmp / "run").glob("ata-clone-*")), [],
            "--dry-run must not create the multi-GB private copy")


class RefusalsStillFire(DryRunCase):
    """--dry-run must reject every config a boot would reject, and leave no record.

    Each case here is a refusal that exists to stop a bad boot. A flag that quietly
    bypassed them would be a check that passes having verified nothing -- the defect
    class this repository has spent the most effort removing.
    """

    def assert_refused(self, *args: str, expect: str):
        rundir, proc = self.dry_run(*args, out="refused", expect_rc=2)
        self.assertIn(expect, proc.stderr)
        self.assertFalse((rundir / "launch").exists(),
                         "a refused dry run must not leave a launch record behind")

    def test_missing_binary(self):
        rundir = self.tmp / "refused"
        env = dict(os.environ, NS_SLOTS_ROOT=str(self.slots_root))
        proc = subprocess.run(
            [str(SLOT_BOOT), f"--dry-run={rundir}", "--binary", "/nonexistent/emu"],
            capture_output=True, text=True, env=env, timeout=120)
        self.assertEqual(proc.returncode, 2)
        self.assertIn("emulator binary not executable", proc.stderr)

    def test_non_integer_timeout(self):
        self.assert_refused("--timeout", "soon",
                            expect="--timeout must be an integer")

    def test_missing_prefs_template(self):
        self.assert_refused("--prefs", str(self.tmp / "absent.prefs"),
                            expect="template not found")

    def test_clone_ata_without_a_resolved_image(self):
        self.assert_refused("--clone-ata",
                            expect="--clone-ata requires a resolved NS_M18_ATA_IMAGE")

    def test_clone_ata_with_a_missing_source(self):
        self.assert_refused("--env", f"NS_M18_ATA_IMAGE={self.tmp}/gone.dsk",
                            "--clone-ata",
                            expect="source is missing or not a regular file")

    def test_ata_device_enabled_with_no_medium(self):
        """#1191: an ATA device with no medium boots to a blinking question mark that
        looks like an unrelated wall. The refusal is config-derived, so it is exactly
        the kind a dry run must keep."""
        self.assert_refused("--env", "NS_M18_DEV_ATA=1",
                            expect="no bootable disk configured for this launch")

    def test_out_of_range_slot(self):
        self.assert_refused("--slot", "16", expect="--slot must be 0..15")

    def test_setenv_packing_a_second_assignment(self):
        """#1938: --setenv is one unsplit token, so `A=x B=y` would set A to 'x B=y' and
        never set B -- the shape `sheep boot --env "A=.. B=.."` relayed here voided a
        pre-registered run. Refused for direct callers too."""
        self.assert_refused(
            "--setenv", "NS_DETLOG=detlog.bin NS_DETLOG_BUDGET=800000",
            expect="packs a second assignment")


class SetenvKeepsSpacedValues(DryRunCase):
    """#1938's refusal must not eat the reason --setenv exists: values with real spaces.

    The positive control for test_setenv_packing_a_second_assignment: without it, a
    regex that refused every space would pass the refusal test and break every asset path.
    """

    def test_rom_filename_with_spaces_is_one_token(self):
        value = "NS_SLOT_ROM_NOTE=/Users/Shared/macemu/2001-12-19 - Mac OS ROM 9.0.1.rom"
        rec = self.record("--setenv", value)
        self.assertIn(value, rec["env"])

    def test_application_support_path_is_one_token(self):
        value = "NS_DETLOG=~/Library/Application Support/NewSheep/detlog.bin"
        rec = self.record("--setenv", value)
        self.assertIn(value, rec["env"])

    def test_env_repeatable_single_assignment_preserves_spaces(self):
        """#98 5D: --env accepts repeatable single-assignment K=V and preserves spaces without warning."""
        rom_val = "NS_SLOT_ROM_NOTE=/Users/Shared/macemu/2001-12-19 - Mac OS ROM 9.0.1.rom"
        app_val = "NS_DETLOG=~/Library/Application Support/NewSheep/detlog.bin"
        rundir, proc = self.dry_run("--env", rom_val, "--env", app_val)
        self.assertNotIn("DEPRECATED", proc.stderr)
        rec = parse_record(rundir / "launch")
        self.assertIn(rom_val, rec["env"])
        self.assertIn(app_val, rec["env"])

    def test_legacy_multi_var_env_warns_deprecated_and_splits(self):
        """Legacy space-separated multi-var --env emits a deprecation warning while still splitting."""
        rundir, proc = self.dry_run("--env", "NS_VM_SELECTOR_CENSUS=1 NS_DETLOG_BUDGET=800000")
        self.assertIn("DEPRECATED", proc.stderr)
        rec = parse_record(rundir / "launch")
        self.assertIn("NS_VM_SELECTOR_CENSUS=1", rec["env"])
        self.assertIn("NS_DETLOG_BUDGET=800000", rec["env"])


class SlotOwnerPublicationRefusal(DryRunCase):
    """Private actual-creator failures; no emulator or host-wide locks (#2374)."""

    def fixture(self, *, stale=False, fail=False):
        root = Path(tempfile.mkdtemp(prefix="publication-", dir=self.tmp))
        slots = root / "slots"
        lock = slots / "slot0" / "lock"
        if stale:
            lock.mkdir(parents=True)
            (lock / "wrapper_pid").write_text("999999999\n")
            (lock.parent / "lease").write_text(
                "wrapper_pid=999999999\nemu_pid=999999998\n")
        bindir = root / "bin"
        bindir.mkdir()
        # These interceptors run the real directory creator FIRST only when
        # injecting a publication fault on $PUBLICATION_LOCK; every other call
        # execs directly so background children (ns_flock.py hold-for-parent)
        # keep ss-slot-boot.sh as their direct parent. Both CLI and
        # syscall-helper boundaries are covered so strict claims (#2370) cannot
        # silently disable this control.
        for name, real, operand in (("mkdir", shutil.which("mkdir"), "$1"),
                                    ("python3", shutil.which("python3"), "${2:-}")):
            self.assertIsNotNone(real)
            shim = bindir / name
            shim.write_text(
                "#!/bin/bash\n"
                f'if [[ "$PUBLICATION_FAIL" != 1 || "{operand}" != "$PUBLICATION_LOCK" ]]; then\n'
                f"  exec {shlex.quote(real)} \"$@\"\n"
                "fi\n"
                f"if {shlex.quote(real)} \"$@\"; then rc=0; else rc=$?; fi\n"
                "if [[ $rc == 0 ]]; then\n"
                f"  {shlex.quote(shutil.which('mkdir'))} \"$PUBLICATION_LOCK/wrapper_pid\" || exit 3\n"
                # Production suppresses claim stderr; retain the reached fault
                # outside the lock instead of mistaking a hidden log for zero.
                "  printf '%s\\n' \"$PPID\" > \"$PUBLICATION_RECEIPT\" || exit 3\n"
                "fi\nexit \"$rc\"\n")
            shim.chmod(0o755)
        env = dict(os.environ, PATH=f"{bindir}{os.pathsep}{os.environ['PATH']}",
                   NS_SLOTS_ROOT=str(slots),
                   NS_BOOT_FLOCK_ROOT=str(root / "hostx"),
                   NS_BOOT_SHARED_ROOT=str(root / "hostx"),
                   NS_HOST_EXCLUSIVE_ROOT=str(root / "hostx"),
                   NS_HOST_EXCLUSIVE_TOKEN="", NS_HOST_EXCLUSIVE_EVIDENCE="",
                   NS_BOOT_LOCK_ROOT=str(root / "bootlock"), NS_BOOT_ADMITTED="",
                   NS_SLOT_TEST_CLAIM_DELAY="", NS_SLOT_ALLOW_NO_DISK="1",
                   PUBLICATION_LOCK=str(lock), PUBLICATION_FAIL=str(int(fail)),
                   PUBLICATION_RECEIPT=str(root / "CREATOR-FAULT"))
        return root, slots, lock, env

    def run_body(self, *, stale, automatic, fail):
        root, slots, lock, env = self.fixture(stale=stale, fail=fail)
        source = SLOT_BOOT.read_text()
        names = ("lease_lock_mtime", "lease_pid_alive", "lease_get", "try_acquire")
        if "strict_mkdir()" in source:
            names = ("strict_mkdir",) + names
        bodies = []
        for name in names:
            match = re.search(rf"^{name}\(\).*?^}}\n", source, re.M | re.S)
            self.assertIsNotNone(match, f"production function missing: {name}")
            bodies.append(match.group(0))
        script = "set -euo pipefail\n"
        script += "die() { echo \"ERROR: $*\" >&2; exit 2; }\nlog() { echo \"$*\" >&2; }\n"
        script += f"SLOTS_ROOT={shlex.quote(str(slots))}\nSLOT='' SLOTDIR='' LOCKDIR=''\n"
        script += "trap 'printf \"FINAL_SLOT=%s|%s|%s\\n\" \"$SLOT\" \"$SLOTDIR\" \"$LOCKDIR\"' EXIT\n"
        script += "\n".join(bodies)
        script += ("for n in 0; do try_acquire \"$n\" && break; done\n"
                   "[[ -n \"$SLOT\" ]] || die busy\n" if automatic else
                   "try_acquire 0 || die busy\n")
        script += "printf 'ADMITTED owner=%s caller=%s\\n' \"$(cat \"$LOCKDIR/wrapper_pid\")\" \"$$\"\n"
        return subprocess.run(["/bin/bash", "-c", script], env=env, capture_output=True,
                              text=True, timeout=HANG_S), lock

    def assert_body_refuses(self, *, stale):
        for automatic in (False, True):
            with self.subTest(stale=stale, automatic=automatic):
                proc, lock = self.run_body(stale=stale, automatic=automatic, fail=True)
                self.assertEqual(proc.returncode, 2, proc.stderr)
                self.assertTrue((lock.parents[2] / "CREATOR-FAULT").read_text().strip().isdigit())
                self.assertIn("cannot publish slot0", proc.stderr)
                self.assertIn("FINAL_SLOT=||", proc.stdout)
                self.assertNotIn("ADMITTED", proc.stdout)
                self.assertTrue((lock / "wrapper_pid").is_dir())

    def test_initial_body_refuses_under_both_conditional_callers(self):
        self.assert_body_refuses(stale=False)

    def test_reclaimed_body_refuses_under_both_conditional_callers(self):
        self.assert_body_refuses(stale=True)

    def test_valid_body_publication_admits_under_both_callers(self):
        for stale in (False, True):
            for automatic in (False, True):
                with self.subTest(stale=stale, automatic=automatic):
                    proc, _ = self.run_body(stale=stale, automatic=automatic, fail=False)
                    self.assertEqual(proc.returncode, 0, proc.stderr)
                    owner, caller = re.search(r"ADMITTED owner=(\d+) caller=(\d+)", proc.stdout).groups()
                    self.assertEqual(owner, caller)
                    self.assertIn("FINAL_SLOT=0|", proc.stdout)

    def run_wrapper(self, *, stale, automatic, fail):
        root, slots, lock, env = self.fixture(stale=stale, fail=fail)
        marker = root / "PAYLOAD"
        stub = root / "stub"
        stub.write_text(
            "#!/bin/sh\n"
            f"cat {shlex.quote(str(lock / 'wrapper_pid'))} > {shlex.quote(str(marker))}\n"
            "echo 'PowerPC CPU emulator by publication-fixture'\n")
        stub.chmod(0o755)
        prefs = root / "fixture.prefs"
        prefs.write_text("machine newworld\n")
        args = [str(SLOT_BOOT), "--binary", str(stub), "--prefs", str(prefs), "--timeout", "0"]
        if not automatic:
            args.extend(("--slot", "0"))
        return (subprocess.run(args, env=env, capture_output=True, text=True, timeout=HANG_S),
                marker, slots, lock)

    def assert_wrapper_refuses(self, *, stale):
        for automatic in (False, True):
            with self.subTest(stale=stale, automatic=automatic):
                proc, marker, slots, lock = self.run_wrapper(stale=stale, automatic=automatic, fail=True)
                self.assertEqual(proc.returncode, 2, proc.stderr)
                self.assertTrue((lock.parents[2] / "CREATOR-FAULT").read_text().strip().isdigit())
                self.assertIn("cannot publish slot0", proc.stderr)
                self.assertFalse(marker.exists(), "invalid ownership admitted the stub payload")
                self.assertFalse(any(slots.glob("slot*/runs/*/launch")))
                self.assertNotIn("acquired slot", proc.stderr)
                self.assertTrue((lock / "wrapper_pid").is_dir())

    def test_initial_wrapper_refuses_before_payload_or_launch_publication(self):
        self.assert_wrapper_refuses(stale=False)

    def test_reclaimed_wrapper_refuses_before_payload_or_launch_publication(self):
        self.assert_wrapper_refuses(stale=True)

    def test_valid_wrapper_publication_executes_stub_with_its_own_owner(self):
        for stale in (False, True):
            for automatic in (False, True):
                with self.subTest(stale=stale, automatic=automatic):
                    proc, marker, slots, lock = self.run_wrapper(stale=stale, automatic=automatic, fail=False)
                    self.assertEqual(proc.returncode, 0, proc.stderr)
                    self.assertTrue(marker.exists(), "positive control never launched its stub")
                    self.assertEqual(marker.read_text().strip(), parse_record(slots / "slot0/lease")["wrapper_pid"])
                    self.assertTrue(any(slots.glob("slot0/runs/*/launch")))
                    self.assertFalse(lock.exists(), "valid control failed to release its own claim")


class NoGitOutsideACheckout(DryRunCase):
    """#2556: the release app's bundled copy must run no git, and a dev checkout still must.

    On a Mac without the Command Line Tools, /usr/bin/git is the xcrun stub and executing it can
    raise the "install developer tools" dialog. The assertion is on INVOCATIONS, not output: a
    PATH shim named `git` logs every call. Each zero is paired with a control that runs the same
    shim from a checkout and sees it called, so "no log" cannot mean "the shim was unreachable".
    """

    def setUp(self):
        super().setUp()
        self.shim = self.tmp / "shim"
        self.shim.mkdir()
        self.git_log = self.tmp / "git-calls.log"
        git_shim = self.shim / "git"
        git_shim.write_text(f'#!/bin/sh\necho "$PWD $*" >> {self.git_log}\nexit 1\n',
                            encoding="utf-8")
        git_shim.chmod(0o755)

    def bundle_copy(self) -> Path:
        """Copy ss-slot-boot.sh and its companion files into an isolated bundle-shaped non-checkout."""
        tools = self.tmp / "SheepStation.app/Contents/Resources/launcher/SheepShaver/tools"
        (tools / "core").mkdir(parents=True, exist_ok=True)
        (tools / "diagnostics").mkdir(parents=True, exist_ok=True)
        for rel in (
            "core/ss-slot-boot.sh",
            "diagnostics/boot-signature.sh",
            "core/build-identity",
            "core/ss-reap.sh",
            "core/ns_flock.py",
            "diagnostics/ss-media-release.py",
            "diagnostics/ss-arming-receipts.py",
            "diagnostics/chrp-transition-custody.py",
            "assets.toml",
        ):
            shutil.copy2(TOOLS / rel, tools / rel)
        for sub in ("boot-profiles", "prefs-templates", "sheeplib"):
            shutil.copytree(TOOLS / sub, tools / sub, dirs_exist_ok=True)
        self.assertTrue((tools / "core/ss-slot-boot.sh").exists())
        self.assertTrue((tools / "diagnostics/boot-signature.sh").exists())
        self.assertEqual(git("rev-parse", "--show-toplevel", cwd=tools), "",
                         "the bundle copy landed inside a git checkout")
        return tools

    def run_wrapper(self, wrapper: Path, out: str, **extra_env: str) -> dict:
        rundir = self.tmp / out
        env = dict(os.environ, PATH=f"{self.shim}:{os.environ['PATH']}",
                   NS_SLOTS_ROOT=str(self.slots_root),
                   NS_HOST_EXCLUSIVE_ROOT=str(self.tmp / "hostx"), **extra_env)
        env.pop("GIT_DIR", None)
        env.pop("GIT_WORK_TREE", None)
        proc = subprocess.run([str(wrapper), f"--dry-run={rundir}", "--binary", str(self.binary)],
                              capture_output=True, text=True, env=env, cwd=str(self.tmp), timeout=120)
        self.assertEqual(proc.returncode, 0, f"stdout:{proc.stdout}\nstderr:{proc.stderr}")
        return parse_record(rundir / "launch")

    def calls(self) -> str:
        return self.git_log.read_text(encoding="utf-8") if self.git_log.exists() else ""

    def test_bundle_copy_runs_no_git(self):
        rec = self.run_wrapper(self.bundle_copy() / "core/ss-slot-boot.sh", "bundle")
        self.assertEqual(self.calls(), "", "the bundled wrapper ran git outside a checkout")
        self.assertEqual(rec["git_head"], "unknown(app-bundle)")
        self.assertEqual(rec["git_dirty"], "unknown(app-bundle)")
        self.assertEqual(rec["src_tree_hash"], "unknown")
        # Control: the checkout's own wrapper reaches the same shim, so the zero above is real.
        self.run_wrapper(SLOT_BOOT, "checkout")
        self.assertIn("rev-parse HEAD", self.calls(),
                      "control failed: the git shim is never reached from a checkout")

    def test_bundle_inside_checkout_runs_no_git_for_external_engine(self):
        tools = self.bundle_copy()
        # Both the bundle and its external engine now have an enclosing checkout.
        # The shim would record even an unsuccessful git call, as the control proves.
        (self.tmp / ".git").mkdir()
        env = dict(os.environ, PATH=f"{self.shim}:{os.environ['PATH']}",
                   NS_SLOT_BINARY=str(self.binary))
        env.pop("GIT_DIR", None)
        env.pop("GIT_WORK_TREE", None)
        resolved = subprocess.run(
            [str(tools / "core/ss-slot-boot.sh"), "--print-resolved", "--profile",
             "newworld-native-product-v0228"],
            capture_output=True, text=True, env=env, timeout=20,
        )
        self.assertEqual(resolved.returncode, 0, resolved.stderr)
        self.assertIn("profile=newworld-native-product-v0228", resolved.stdout)
        self.assertEqual(self.calls(), "")
        rec = self.run_wrapper(tools / "core/ss-slot-boot.sh", "bundle-in-checkout")
        self.assertEqual(self.calls(), "")
        self.assertEqual(rec["git_head"], "unknown(app-bundle)")
        self.assertEqual(rec["git_dirty"], "unknown(app-bundle)")
        self.assertEqual(rec["src_tree_hash"], "unknown")
        self.run_wrapper(SLOT_BOOT, "checkout-control")
        self.assertIn("rev-parse HEAD", self.calls())

    def test_stub_git_without_command_line_tools_runs_no_git(self):
        if os.uname().sysname != "Darwin":
            self.skipTest("the CLT stub check is macOS-only")
        xcs = self.shim / "xcode-select"
        xcs.write_text("#!/bin/sh\nexit 2\n", encoding="utf-8")
        xcs.chmod(0o755)
        stub = str(self.shim / "git")
        rec = self.run_wrapper(SLOT_BOOT, "no-clt", NS_SLOT_GIT_STUB=stub)
        self.assertEqual(self.calls(), "", "the stub git ran with no developer directory")
        self.assertEqual(rec["git_head"], "unknown(no-clt)")
        # Control: the same stub with a developer directory present is run as before.
        xcs.write_text(f"#!/bin/sh\necho {self.tmp}\n", encoding="utf-8")
        self.run_wrapper(SLOT_BOOT, "with-clt", NS_SLOT_GIT_STUB=stub)
        self.assertIn("rev-parse HEAD", self.calls())

    def test_checkout_labels_are_unchanged(self):
        rec = self.record()
        self.assertEqual(rec["git_head"], git("rev-parse", "HEAD"))
        self.assertIn(rec["git_dirty"], ("yes", "no"))


class ClassicDiskStagingPrefersClone(DryRunCase):
    """Classic disk image staging (e.g. macos86.dsk) in non-dry-run slot launches.

    Verifies that disk staging tries APFS clonefile (`cp -c`) first, falls back to
    `cp --reflink=auto`, and finally falls back to standard `cp`, cleaning up any
    partial destination file before each attempt.
    """

    def _setup_fixture(self):
        source = self.tmp / "test_classic.dsk"
        source.write_bytes(b"classic disk bytes")
        template = self.tmp / "test.prefs"
        template.write_text(f"disk {source}\n", encoding="utf-8")
        bin_dir = self.tmp / "bin"
        bin_dir.mkdir(exist_ok=True)
        cp_log = self.tmp / "cp_invocations.log"
        emulator = self.tmp / "fake-emulator"
        emulator.write_text("#!/bin/sh\necho 'PowerPC CPU emulator by test'\n", encoding="utf-8")
        emulator.chmod(0o755)
        return source, template, bin_dir, cp_log, emulator

    def _run_slot(self, template: Path, bin_dir: Path, emulator: Path):
        env = {
            **os.environ,
            "NS_SLOTS_ROOT": str(self.slots_root),
            "NS_BOOT_FLOCK_ROOT": str(self.tmp / "hostx"),
            "NS_BOOT_SHARED_ROOT": str(self.tmp / "hostx"),
            "NS_HOST_EXCLUSIVE_ROOT": str(self.tmp / "hostx"),
            "PATH": f"{bin_dir}:{os.environ.get('PATH', '')}",
        }
        return subprocess.run(
            [str(SLOT_BOOT), "--slot", "0", "--timeout", "0",
             "--binary", str(emulator), "--prefs", str(template)],
            capture_output=True, text=True, env=env, timeout=120,
        )

    def test_staging_attempts_apfs_clonefile_first(self):
        source, template, bin_dir, cp_log, emulator = self._setup_fixture()
        shim_cp = bin_dir / "cp"
        real_cp = shutil.which("cp")
        shim_cp.write_text(
            f"#!/bin/sh\n"
            f"echo \"$*\" >> {shlex.quote(str(cp_log))}\n"
            f"exec {shlex.quote(real_cp)} \"$@\"\n",
            encoding="utf-8",
        )
        shim_cp.chmod(0o755)

        proc = self._run_slot(template, bin_dir, emulator)
        self.assertEqual(proc.returncode, 0, f"stdout: {proc.stdout}\nstderr: {proc.stderr}")
        log_lines = cp_log.read_text(encoding="utf-8").strip().splitlines()
        disk_calls = [line for line in log_lines if "test_classic.dsk" in line]
        self.assertTrue(len(disk_calls) >= 1)
        # The very first invocation for the disk image must be `cp -c <src> <dst>`
        self.assertTrue(disk_calls[0].startswith("-c "), f"first cp call should be -c: {disk_calls[0]}")

    def test_staging_falls_back_to_reflink_and_plain_cp(self):
        source, template, bin_dir, cp_log, emulator = self._setup_fixture()
        shim_cp = bin_dir / "cp"
        real_cp = shutil.which("cp")
        # Fail -c, then fail --reflink=auto (leaving a marker file to test rm -f), then allow plain cp
        shim_cp.write_text(
            f"#!/bin/sh\n"
            f"echo \"$*\" >> {shlex.quote(str(cp_log))}\n"
            f"if [ \"$1\" = \"-c\" ]; then\n"
            f"    # simulate partial file left by failed clone\n"
            f"    touch \"$3\"\n"
            f"    exit 1\n"
            f"elif [ \"$1\" = \"--reflink=auto\" ]; then\n"
            f"    # verify cleanup removed partial file before this attempt\n"
            f"    [ ! -f \"$3\" ] || echo \"CLEANUP_FAILED_BEFORE_REFLINK\" >> {shlex.quote(str(cp_log))}\n"
            f"    touch \"$3\"\n"
            f"    exit 1\n"
            f"fi\n"
            f"# verify cleanup removed partial file before plain cp\n"
            f"[ ! -f \"$2\" ] || echo \"CLEANUP_FAILED_BEFORE_PLAIN\" >> {shlex.quote(str(cp_log))}\n"
            f"exec {shlex.quote(real_cp)} \"$@\"\n",
            encoding="utf-8",
        )
        shim_cp.chmod(0o755)

        proc = self._run_slot(template, bin_dir, emulator)
        self.assertEqual(proc.returncode, 0, f"stdout: {proc.stdout}\nstderr: {proc.stderr}")
        log_text = cp_log.read_text(encoding="utf-8")
        self.assertNotIn("CLEANUP_FAILED", log_text)
        disk_calls = [line for line in log_text.strip().splitlines() if "test_classic.dsk" in line]
        self.assertEqual(len(disk_calls), 3, f"disk_calls: {disk_calls}")
        self.assertTrue(disk_calls[0].startswith("-c "))
        self.assertTrue(disk_calls[1].startswith("--reflink=auto "))
        self.assertFalse(disk_calls[2].startswith("-"))
        # Destination file must exist and contain source content
        summary = proc.stdout.strip().splitlines()[-1]
        fields = dict(part.split("=", 1) for part in summary.split() if "=" in part)
        rundir = Path(fields["RUNDIR"])
        staged_disk = rundir / source.name
        self.assertTrue(staged_disk.is_file())
        self.assertEqual(staged_disk.read_bytes(), b"classic disk bytes")


class JitRingDumpPathDefault(DryRunCase):
    """#3499: ss-slot-boot.sh defaults NS_JIT_RING_DUMP_PATH to <rundir>/ns_jit_ring.txt
    when unset, preserves explicit overrides, and treats it as a per-run isolation coordinate."""

    def _env_map(self, rec: dict) -> dict:
        out = {}
        for token in shlex.split(rec.get("env", "")):
            k, sep, v = token.partition("=")
            if sep:
                out[k] = v
        return out

    def test_defaults_to_rundir_and_preserves_signature_invariance(self):
        env = dict(os.environ,
                   NS_SLOTS_ROOT=str(self.slots_root),
                   NS_HOST_EXCLUSIVE_ROOT=str(self.tmp / "hostx"))
        env.pop("NS_JIT_RING_DUMP_PATH", None)
        recs = []
        for name in ("run-a", "run-b"):
            rundir = self.tmp / name
            proc = subprocess.run(
                [str(SLOT_BOOT), f"--dry-run={rundir}", "--binary", str(self.binary)],
                capture_output=True, text=True, env=env, timeout=120)
            self.assertEqual(proc.returncode, 0, proc.stderr)
            rec = parse_record(rundir / "launch")
            self.assertEqual(self._env_map(rec).get("NS_JIT_RING_DUMP_PATH"),
                             str(rundir / "ns_jit_ring.txt"))
            recs.append(rec)
        # Isolation coordinate: different RUNDIR paths must keep identical hashes.
        self.assertEqual(recs[0]["env_hash"], recs[1]["env_hash"])
        self.assertEqual(recs[0]["instr_env_hash"], recs[1]["instr_env_hash"])

    def test_explicit_cli_env_override_wins(self):
        custom = str(self.tmp / "custom_ring.txt")
        rec = self.record("--env", f"NS_JIT_RING_DUMP_PATH={custom}", out="run-cli")
        self.assertEqual(self._env_map(rec).get("NS_JIT_RING_DUMP_PATH"), custom)

    def test_inherited_env_preserved_unless_overridden(self):
        inherited = str(self.tmp / "inherited_ring.txt")
        rundir = self.tmp / "run-inh"
        env = dict(os.environ,
                   NS_SLOTS_ROOT=str(self.slots_root),
                   NS_HOST_EXCLUSIVE_ROOT=str(self.tmp / "hostx"),
                   NS_JIT_RING_DUMP_PATH=inherited)
        proc = subprocess.run(
            [str(SLOT_BOOT), f"--dry-run={rundir}", "--binary", str(self.binary)],
            capture_output=True, text=True, env=env, timeout=120)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        rec = parse_record(rundir / "launch")
        self.assertEqual(self._env_map(rec).get("NS_JIT_RING_DUMP_PATH"), inherited)

    def test_ppc_jit_dump_trace_ring_uses_env_var_and_prints_resolved_path(self):
        src = (REPO / "SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp").read_text(encoding="utf-8")
        start = src.index('extern "C" void ppc_jit_dump_trace_ring(void) {')
        end = src.index("\n}\n", start)
        body = src[start:end + 2]
        self.assertIn('getenv("NS_JIT_RING_DUMP_PATH")', body)
        self.assertIn('"/tmp/ns_jit_ring.txt"', body)
        self.assertIn('fopen(ring_path, "w")', body)
        self.assertIn('dumped to %s\\n', body)
        self.assertNotIn('fopen("/tmp/ns_jit_ring.txt"', body)


class HostClipboardSharingDefaultsOff(DryRunCase):
    """#3741 (maintainer decisions 2026-12-04): TEST boots default host clipboard sharing OFF.

    The emulator default is sharing ON (prefs_items.cpp), so a harness template that omits the
    key used to import whatever the host had just copied (#561, #3741). Only a launch marked
    `--test-boot` is touched: hands-on `sheep boot` keeps sharing ON like the app. Only an
    absent column-0 key is filled; an explicit template choice and SheepStation's own launches
    are left alone. Argv precedence over the prefs file (the clipboard lane's opt-in) and the
    emulator ignoring an indented key are pinned against the real parser in
    e2e/tests/test_jit_cache_prefs.py::test_noclipboard_prefs_and_argv_precedence.
    """

    def launch(self, template_text: str | None, *args: str) -> tuple[list[str], dict]:
        out = f"clip-{uuid.uuid4().hex}"
        extra: tuple[str, ...] = ()
        if template_text is not None:
            template = self.tmp / f"{out}.prefs"
            template.write_text(template_text, encoding="utf-8")
            extra = ("--prefs", str(template))
        rec = self.record(*extra, *args, out=out)
        lines = Path(rec["prefs"]).read_text(encoding="utf-8").splitlines()
        return [line for line in lines if line.lstrip().startswith("noclipboard")], rec

    def test_harness_boot_without_the_key_gets_sharing_off(self):
        lines, rec = self.launch("machine newworld\nnosound true\n", "--test-boot")
        self.assertEqual(lines, ["noclipboard true"])
        self.assertEqual(rec["test_boot"], "1")

    def test_harness_boot_on_built_in_prefs_gets_sharing_off(self):
        lines, _ = self.launch(None, "--env", "NS_SLOT_NO_CDROM=1", "--test-boot")
        self.assertEqual(lines, ["noclipboard true"])

    def test_hands_on_boot_is_unchanged(self):
        # Ken's scope: a bare `sheep boot` / direct slot launch keeps the emulator default.
        for template in ("machine newworld\n", None):
            lines, rec = self.launch(template, "--env", "NS_SLOT_NO_CDROM=1")
            self.assertEqual(lines, [], template)
            self.assertEqual(rec["test_boot"], "0")

    def test_explicit_template_opt_in_is_kept(self):
        lines, _ = self.launch("machine newworld\nnoclipboard false\n", "--test-boot")
        self.assertEqual(lines, ["noclipboard false"])

    def test_explicit_template_off_is_not_duplicated(self):
        lines, _ = self.launch("noclipboard true\nmachine newworld\n", "--test-boot")
        self.assertEqual(lines, ["noclipboard true"])

    def test_indented_key_does_not_count_as_set(self):
        # LoadPrefsFromStream ignores an indented line, so sharing would stay ON.
        lines, _ = self.launch("machine newworld\n  noclipboard false\n", "--test-boot")
        self.assertEqual(lines, ["  noclipboard false", "noclipboard true"])

    def test_argv_opt_in_reaches_the_emulator_after_the_prefs(self):
        # The clipboard lane passes `--noclipboard false` as emulator argv. The wrapper execs
        # `$BINARY --config $PREFS <args>`, so it lands after the prefs file, where PrefsInit
        # applies it last; the launch record's args= is that tail.
        lines, rec = self.launch("machine newworld\n", "--test-boot",
                                 "--", "--noclipboard", "false")
        self.assertEqual(lines, ["noclipboard true"])
        self.assertEqual(rec["args"].split(), ["--noclipboard", "false"])
        self.assertIn('"$BINARY" --config "$PREFS" ${EXTRA_ARGS[@]+"${EXTRA_ARGS[@]}"}',
                      SLOT_BOOT.read_text(encoding="utf-8"))

    def test_sheepstation_launch_keeps_its_own_prefs(self):
        # The app tags every launch with this marker and writes `noclipboard false` itself;
        # even a harness-driven app launch whose prefs predate the key is left alone.
        lines, _ = self.launch("machine newworld\n", "--test-boot",
                               "--setenv", "NS_SILICONSHEEP_CONSOLE=1")
        self.assertEqual(lines, [])

    def test_sheepstation_exemption_reads_the_effective_value(self):
        # Last assignment wins, as in the emulator's environment; only an exact "1" exempts.
        # Explicit NS_CONSOLE_MANAGED overrides legacy NS_SILICONSHEEP_CONSOLE (#3813).
        cases = ((("NS_SILICONSHEEP_CONSOLE=1", "NS_SILICONSHEEP_CONSOLE=0"), ["noclipboard true"]),
                 (("NS_SILICONSHEEP_CONSOLE=0", "NS_SILICONSHEEP_CONSOLE=1"), []),
                 (("NS_SILICONSHEEP_CONSOLE=0",), ["noclipboard true"]),
                 (("NS_CONSOLE_MANAGED=1",), []),
                 (("NS_CONSOLE_MANAGED=0",), ["noclipboard true"]),
                 (("NS_SILICONSHEEP_CONSOLE=1", "NS_CONSOLE_MANAGED=0"), ["noclipboard true"]),
                 (("NS_SILICONSHEEP_CONSOLE=0", "NS_CONSOLE_MANAGED=1"), []),
                 (("NS_SILICONSHEEP_CONSOLE=1", "NS_CONSOLE_MANAGED="), []))
        for values, expected in cases:
            setenv = [token for value in values for token in ("--setenv", value)]
            lines, _ = self.launch("machine newworld\n", "--test-boot", *setenv)
            self.assertEqual(lines, expected, values)

    def test_only_hands_on_templates_turn_sharing_on(self):
        """A committed template line `noclipboard false` would re-share for every lane using it.

        newworld-play.prefs is the interactive surface (README-slots) and keeps sharing on.
        """
        sharing = sorted(
            path.name for path in (TOOLS / "prefs-templates").glob("*.prefs")
            if any(line.split()[:2] == ["noclipboard", "false"]
                   for line in path.read_text(encoding="utf-8").splitlines()))
        self.assertEqual(sharing, ["newworld-play.prefs"])


class LiveBootThreadQosDefault(DryRunCase):
    """#219: ss-slot-boot.sh defaults NS_THREAD_QOS=interactive for live boots,
    including product profiles (HARNESS_DIAGNOSTICS=0), while preserving overrides."""

    def _env_map(self, rec: dict, key: str = "env") -> dict:
        out = {}
        for token in shlex.split(rec.get(key, "")):
            k, sep, v = token.partition("=")
            if sep:
                out[k] = v
        return out

    def _base_env(self) -> dict:
        env = dict(os.environ,
                   NS_SLOTS_ROOT=str(self.slots_root),
                   NS_HOST_EXCLUSIVE_ROOT=str(self.tmp / "hostx"),
                   NS_SLOT_ALLOW_NO_DISK="1")
        env.pop("NS_THREAD_QOS", None)
        return env

    def test_defaults_interactive_for_diagnostic_and_product_profiles(self):
        # 1. Default diagnostic launch via --dry-run (asset-free).
        rundir_diag = self.tmp / "qos-diag"
        proc_diag = subprocess.run(
            [str(SLOT_BOOT), f"--dry-run={rundir_diag}", "--binary", str(self.binary)],
            capture_output=True, text=True, env=self._base_env(), timeout=120)
        self.assertEqual(proc_diag.returncode, 0, proc_diag.stderr)
        env_diag = self._env_map(parse_record(rundir_diag / "launch"))
        self.assertEqual(env_diag.get("NS_THREAD_QOS"), "interactive")
        self.assertEqual(env_diag.get("NS_TERM_DUMP"), "1")

        # 2. Committed product profile via --print-resolved (asset-free: does not
        #    resolve @asset:rom-newworld-922@ in the template).
        proc_prod = subprocess.run(
            [str(SLOT_BOOT), "--print-resolved", "--profile", "newworld-native-product-v0228"],
            capture_output=True, text=True, env=self._base_env(), timeout=120)
        self.assertEqual(proc_prod.returncode, 0, proc_prod.stderr)
        resolved = {}
        for line in proc_prod.stdout.splitlines():
            k, sep, v = line.partition("=")
            if sep:
                resolved[k] = v
        self.assertEqual(resolved.get("harness_diagnostics"), "0")
        resolved_defaults = self._env_map(resolved, "env_defaults")
        resolved_env = self._env_map(resolved, "env")
        self.assertEqual(resolved_defaults.get("NS_THREAD_QOS"), "interactive")
        self.assertNotIn("NS_TERM_DUMP", resolved_defaults)
        self.assertNotIn("NS_TERM_DUMP", resolved_env)

        # 3. Scratch asset-free HARNESS_DIAGNOSTICS=0 profile via --dry-run.
        scratch_profile = self.tmp / "scratch-product.profile"
        scratch_profile.write_text("HARNESS_DIAGNOSTICS=0\nLABEL=scratch-product\n",
                                   encoding="utf-8")
        scratch_prefs = self.tmp / "scratch-product.prefs"
        scratch_prefs.write_text("machine newworld\n", encoding="utf-8")
        rundir_prod = self.tmp / "qos-prod-dry"
        proc_prod_dry = subprocess.run(
            [str(SLOT_BOOT), f"--dry-run={rundir_prod}", "--binary", str(self.binary),
             "--profile", str(scratch_profile), "--prefs", str(scratch_prefs)],
            capture_output=True, text=True, env=self._base_env(), timeout=120)
        self.assertEqual(proc_prod_dry.returncode, 0, proc_prod_dry.stderr)
        env_prod = self._env_map(parse_record(rundir_prod / "launch"))
        self.assertEqual(env_prod.get("NS_THREAD_QOS"), "interactive")
        self.assertNotIn("NS_TERM_DUMP", env_prod)

    def test_explicit_cli_and_ambient_overrides_and_unset_preserved(self):
        rundir_cli = self.tmp / "qos-cli"
        proc = subprocess.run(
            [str(SLOT_BOOT), f"--dry-run={rundir_cli}", "--binary", str(self.binary),
             "--setenv", "NS_THREAD_QOS=observe"],
            capture_output=True, text=True, env=self._base_env(), timeout=120)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertEqual(self._env_map(parse_record(rundir_cli / "launch")).get("NS_THREAD_QOS"),
                         "observe")

        rundir_amb = self.tmp / "qos-amb"
        env_amb = {**self._base_env(), "NS_THREAD_QOS": "off"}
        proc = subprocess.run(
            [str(SLOT_BOOT), f"--dry-run={rundir_amb}", "--binary", str(self.binary)],
            capture_output=True, text=True, env=env_amb, timeout=120)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertEqual(self._env_map(parse_record(rundir_amb / "launch")).get("NS_THREAD_QOS"),
                         "off")

        rundir_unset = self.tmp / "qos-unset"
        proc = subprocess.run(
            [str(SLOT_BOOT), f"--dry-run={rundir_unset}", "--binary", str(self.binary),
             "--unset", "NS_THREAD_QOS"],
            capture_output=True, text=True, env=self._base_env(), timeout=120)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertNotIn("NS_THREAD_QOS", self._env_map(parse_record(rundir_unset / "launch")))


if __name__ == "__main__":
    unittest.main()
