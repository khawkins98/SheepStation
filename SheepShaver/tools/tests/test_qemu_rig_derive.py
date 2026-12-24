#!/usr/bin/env python3
"""Offline contracts for ``qemu-rig.sh``'s disk modes.

``QEMU_DISK_IMAGE`` attaches a caller's medium ``snapshot=on`` so the rig cannot
alter it -- which also discards everything the guest wrote.  An experiment that
must read back the guest's writes cannot use that mode, and a zero-sector delta
taken from such a run would be a vacuous pass rather than a measurement.
``QEMU_DISK_DERIVE`` closes that gap without handing the caller a writable
target: the rig clones the named source into its own run directory and attaches
only that clone.

These tests pin both halves of the contract -- that derivation behaves, and that
the pre-existing modes did not move.  No QEMU is launched: ``QEMU_BIN`` points at
a stub that records the argv it was handed, which is also how "QEMU was never
launched" is asserted for the fail-closed cases.
"""

import hashlib
import os
import json
import select
import shlex
import signal
import stat
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path


TOOLS = Path(__file__).resolve().parents[1]
RIG = TOOLS / "qemu_oracle/qemu-rig.sh"

# The stub answers --version without recording, because the rig legitimately
# queries it while composing the provenance record; a version query is not a
# launch.  Every other invocation is recorded, so an empty/absent argv log means
# emulation never started.
STUB = """#!/bin/bash
if [[ "$1" == "--version" ]]; then
    echo "QEMU emulator version 0.0.0 (qemu-rig-test-stub)"
    exit 0
fi
# Write-then-rename (#1336): the reader polls for this file's EXISTENCE, so a
# plain `>` redirect would let it observe an empty or half-written log and read
# that as "QEMU was launched with no arguments". rename(2) within one directory
# is atomic, so the path appears only once the whole argv is on disk.
printf '%s\\n' "$@" > "$QEMU_ARGV_LOG.partial"
mv -f "$QEMU_ARGV_LOG.partial" "$QEMU_ARGV_LOG"
# Stands in for a guest that writes outside its own disk. Used to prove the rig
# detects a mutated source rather than assuming immutability.
if [[ -n "${QEMU_MUTATE_SOURCE:-}" ]]; then
    printf 'MUTATED-BY-STUB' >> "$QEMU_MUTATE_SOURCE"
fi
if [[ "${QEMU_FAKE_QMP:-0}" == "1" ]]; then
    qmp=""
    previous=""
    for argument in "$@"; do
        if [[ "$previous" == "-qmp" ]]; then
            qmp="${argument#unix:}"
            qmp="${qmp%%,*}"
            break
        fi
        previous="$argument"
    done
    exec python3 - "$qmp" "$QEMU_QMP_COMMAND_LOG" <<'PYEOF'
import json
import os
import socket
import sys

path, command_log = sys.argv[1:]
try:
    os.unlink(path)
except FileNotFoundError:
    pass
server = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
server.bind(path)
server.listen(1)
connection, _ = server.accept()
with connection, open(command_log, "w", encoding="utf-8") as log:
    connection.sendall((json.dumps({"QMP": {"version": {}, "capabilities": []}}) + "\\n").encode())
    reader = connection.makefile("rb")
    while True:
        raw = reader.readline()
        if not raw:
            break
        request = json.loads(raw)
        log.write(request["execute"] + "\\n")
        log.flush()
        connection.sendall((json.dumps({"return": {}, "id": request["id"]}) + "\\n").encode())
        if request["execute"] == "cont":
            break
server.close()
PYEOF
fi
sleep "${QEMU_STUB_SLEEP:-30}" &
echo $! > "$QEMU_ARGV_LOG.child"
wait $!
"""


# `cp -c` (APFS clonefile) and BSD `stat -f` are macOS-only, so derivation itself
# is macOS-only by construction. The validation and golden-command tests below run
# anywhere; the ones that actually clone are skipped off Darwin rather than
# reported as failures of a contract the platform cannot express.
requires_clonefile = unittest.skipUnless(
    sys.platform == "darwin", "cp -c / stat -f are macOS-only")


# The rig's --timeout is how long it waits for the MONITOR, not a promise that
# QEMU has started: on expiry it prints "(monitor not ready at Ns)" / "Done. QEMU
# PID N still running." and returns 0, leaving the process detached. So "the rig
# returned" does not imply "the stub has recorded its argv", and reading argv.log
# straight after the call is a race, not a measurement.
#
# MEASURED (#1336, 2026-09-11, darwin arm64): under 24 CPU burners plus a
# concurrent `make test-tools-ci` on a 10-core box, one run in ~7 came back rc=0
# with "QEMU PID 20715" on stdout, an empty stderr, a populated rundir -- and no
# argv.log at all, not even the stub's `.child` marker. The forked bash had not
# reached its first `printf` inside the 1s the rig waited. Idle, this never
# happened in 18 runs, which is why the old code looked correct. It is a fixture
# race, not a rig defect and not a wrong invariant.
#
# The wait below is deliberately NOT a sleep and NOT a retry of the assertion:
# it returns the instant the observable lands, and the deadline exists only to
# turn a genuine never-launched into a failure instead of a hang. So the number
# is not load-bearing -- raising it cannot convert a red into a green, it can
# only convert a hang into a red. The launch/no-launch discriminator is the
# rig's own "QEMU PID" line, so the fail-closed cases (which assert argv is
# None) still return immediately and still fail if QEMU ever does launch.
ARGV_LOG_DEADLINE_SECS = 60.0


def _reap_detached_qemu(result, run_path):
    """Kill the stub the rig left running, BEFORE the tempdir is torn down.

    The rig detaches on purpose ("Done. QEMU PID N still running."), so each
    `_run` leaves a bash stub sleeping 30 s inside the test's TemporaryDirectory
    and still writing into it (`argv.log.child`). Two consequences, both seen
    under load on 2026-09-11 (#1336): that write can land in the middle of
    `rmtree`, which then raises `OSError: [Errno 66] Directory not empty` as an
    ERROR unrelated to anything the test asserts; and a 32-test module leaves 32
    sleeping processes behind, which is a share of the very load it flakes
    under. Reaping makes teardown ordered instead of racy.
    """
    pid = None
    try:
        pid = int((run_path / "qemu.pid").read_text(encoding="utf-8").strip())
    except (OSError, ValueError):
        for line in (result.stdout or "").splitlines():
            if line.startswith("QEMU PID "):
                try:
                    pid = int(line.split()[-1])
                except ValueError:
                    pid = None
                break
    if not pid or pid <= 1:
        return
    try:
        os.kill(pid, signal.SIGKILL)
    except (ProcessLookupError, PermissionError):
        return
    # Not our child (the rig forked it), so waitpid is unavailable; poll until
    # the pid is gone, so no write can follow. Bounded so a pid that will not
    # die cannot hang the suite -- a leaked process is a nuisance, a hung gate
    # is a stopped gate.
    deadline = time.monotonic() + 10.0
    while time.monotonic() < deadline:
        try:
            os.kill(pid, 0)
        except OSError:
            return
        time.sleep(0.02)


def _await_argv(result, argv_log):
    """Read the stub's argv log, waiting only when the rig says it launched QEMU."""
    if "QEMU PID " not in (result.stdout or ""):
        # The rig reported no launch. Nothing will ever appear, and waiting here
        # would hide a launch the fail-closed tests exist to forbid.
        return (argv_log.read_text(encoding="utf-8").splitlines()
                if argv_log.exists() else None)
    deadline = time.monotonic() + ARGV_LOG_DEADLINE_SECS
    while not argv_log.exists() and time.monotonic() < deadline:
        time.sleep(0.02)
    if not argv_log.exists():
        return None  # caller's assertIsNotNone reports it, with stderr attached
    return argv_log.read_text(encoding="utf-8").splitlines()


class QemuRigDiskModeCase(unittest.TestCase):
    def _stub(self, root: Path) -> Path:
        stub = root / "fake-qemu"
        stub.write_text(STUB, encoding="utf-8")
        stub.chmod(0o755)
        return stub

    def _run(self, root: Path, env_extra: dict, *, rundir: str = "run",
             args=(), vnc=False):
        argv_log = root / "argv.log"
        run_path = root / rundir
        env = {
            **os.environ,
            "QEMU_BIN": str(self._stub(root)),
            "QEMU_ARGV_LOG": str(argv_log),
            "QEMU_QMP_COMMAND_LOG": str(root / "qmp-commands.log"),
            # Keep the rig away from the real asset tree in every mode.
            "NS_QEMU_ASSETS_DIR": str(root / "assets"),
        }
        env.update(env_extra)
        result = subprocess.run(
            [str(RIG), "--rundir", str(run_path), "--timeout", "1",
             "--ladder", "", *(args if vnc else ("--no-vnc", *args))],
            text=True, capture_output=True, check=False, env=env, timeout=180,
        )
        argv = _await_argv(result, argv_log)
        # Synchronous, and after the argv log has landed: the tempdir this run
        # wrote into is removed by the caller's `with` block, which runs BEFORE
        # any addCleanup, so the reap has to happen here to be ordered ahead of
        # it. Nothing in the test bodies reads the live process -- every receipt
        # the rig produces is already on disk by the time it returns.
        _reap_detached_qemu(result, run_path)
        return result, run_path, argv

    @staticmethod
    def _image(path: Path, payload: bytes = b"APM-fixture-image\n" * 64) -> Path:
        path.write_bytes(payload)
        return path

    @staticmethod
    def _pinned_cd(root: Path) -> tuple[Path, Path]:
        """Tiny fixture plus a scoped shasum wrapper for the 655 MiB CD identity."""
        cd = root / "macos_921_ppc.iso"
        cd.write_bytes(b"offline pinned-CD composition fixture\n")
        tools = root / "fake-tools"
        tools.mkdir()
        shasum = tools / "shasum"
        shasum.write_text(
            "#!/bin/bash\n"
            "if [[ \"${@: -1}\" == *macos_921_ppc.iso ]]; then\n"
            "  echo '279d29d84366c13ea3f3a808f82b306f109d85681d27c60a4c4c0109f87d00d0  '\"${@: -1}\"\n"
            "else\n"
            "  exec /usr/bin/shasum \"$@\"\n"
            "fi\n",
            encoding="utf-8")
        shasum.chmod(0o755)
        return cd, tools

    @staticmethod
    def _drive_arg(argv):
        return [a for a in argv if a.startswith("file=")]

    @staticmethod
    def _record(rundir: Path) -> dict:
        raw = (rundir / "derive-record.txt").read_text(encoding="utf-8")
        return dict(ln.split("=", 1) for ln in raw.splitlines() if "=" in ln)

    @staticmethod
    def _policy(rundir: Path) -> dict:
        raw = (rundir / "run-policy.txt").read_text(encoding="utf-8")
        return dict(ln.split("=", 1) for ln in raw.splitlines() if "=" in ln)

    @staticmethod
    def _post_record(rundir: Path) -> dict:
        raw = (rundir / "derive-post-record.txt").read_text(encoding="utf-8")
        return dict(ln.split("=", 1) for ln in raw.splitlines() if "=" in ln)

    # ------------------------------------------------------- existing modes

    def test_disk_image_mode_composes_the_golden_snapshot_on_drive(self):
        """The pre-existing read-only mode must not move, byte for byte."""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            img = self._image(root / "apm.dsk")
            result, _, argv = self._run(root, {"QEMU_DISK_IMAGE": str(img)})
            self.assertIsNotNone(argv, f"QEMU not launched:\n{result.stderr}")
            self.assertEqual(
                self._drive_arg(argv),
                [f"file={img},format=raw,media=disk,snapshot=on"])
            self.assertIn("-boot", argv)
            self.assertEqual(argv[argv.index("-boot") + 1], "c")
            self.assertEqual(argv[:4], ["-M", "mac99", "-m", "512"])
            self.assertEqual(self._policy(root / "run")["guest_ram_mib"], "512")
            self.assertNotIn("-S", argv)

    def test_ram_selection_changes_exact_argv_and_policy(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            img = self._image(root / "apm.dsk")
            result, rundir, argv = self._run(
                root, {"QEMU_DISK_IMAGE": str(img)},
                args=("--ram-mib", "256"))
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(argv[:4], ["-M", "mac99", "-m", "256"])
            self.assertEqual(self._policy(rundir)["guest_ram_mib"], "256")
            executable = json.loads((rundir / "qemu-executable.json").read_text())
            self.assertEqual(executable["argv"][1:5], argv[:4])

    def test_bad_ram_selection_refuses_before_clone_or_launch(self):
        for arguments in (("--ram-mib", "0"), ("--ram-mib", "257"),
                          ("--ram-mib", "1024"), ("--ram-mib", "256M"),
                          ("--ram-mib", ""), ("--ram-mib",),
                          ("--ram-mib", "256", "--ram-mib", "512")):
            with self.subTest(arguments=arguments), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                src = self._image(root / "src.dsk")
                result, rundir, argv = self._run(
                    root, {"QEMU_DISK_DERIVE": str(src)}, args=arguments)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("--ram-mib", result.stderr)
                self.assertIsNone(argv)
                self.assertFalse((rundir / "derived-src.dsk").exists())

    def test_explicit_ram_refuses_extra_m_override_before_clone(self):
        for extra in ("-m 512", "-m=512", "-m512"):
            with self.subTest(extra=extra), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                src = self._image(root / "src.dsk")
                result, rundir, argv = self._run(
                    root, {"QEMU_DISK_DERIVE": str(src), "QEMU_EXTRA_ARGS": extra},
                    args=("--ram-mib", "256"))
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("QEMU_EXTRA_ARGS -m", result.stderr)
                self.assertIsNone(argv)
                self.assertFalse((rundir / "derived-src.dsk").exists())

    def test_pinned_922_ram_refuses_512_before_media_or_clone(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = self._image(root / "src.dsk")
            iso = self._image(root / "installer.iso")
            rom = self._image(root / "rom.bin")
            result, rundir, argv = self._run(
                root, {"QEMU_DISK_DERIVE": str(src),
                       "QEMU_922_INSTALLER_ISO": str(iso), "QEMU_922_ROM": str(rom)},
                args=("--ram-mib", "512"))
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("requires 256 MiB", result.stderr)
            self.assertIsNone(argv)
            self.assertFalse((rundir / "derived-src.dsk").exists())

    def test_disk_image_mode_writes_no_derive_artifacts(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            img = self._image(root / "apm.dsk")
            _, rundir, _ = self._run(root, {"QEMU_DISK_IMAGE": str(img)})
            self.assertFalse((rundir / "derive-record.txt").exists())
            self.assertEqual(sorted(rundir.glob("derived-*")), [])
            log = (rundir / "qemu.log").read_text(encoding="utf-8")
            self.assertIn("(snapshot=on)", log)
            self.assertIn("ROM=from-disk", log)
            self.assertNotIn("from-derived-disk", log)

    # ------------------------------------------------------ mutual exclusion

    def test_derive_refuses_to_combine_with_disk_image(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = self._image(root / "src.dsk")
            other = self._image(root / "other.dsk")
            result, _, argv = self._run(root, {
                "QEMU_DISK_DERIVE": str(src), "QEMU_DISK_IMAGE": str(other)})
            self.assertNotEqual(result.returncode, 0)
            self.assertIsNone(argv, "QEMU must not launch on a refused combination")
            self.assertIn("cannot be combined with QEMU_DISK_IMAGE", result.stderr)

    def test_derive_refuses_to_combine_with_cd_image(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = self._image(root / "src.dsk")
            cd = self._image(root / "retail.toast")
            result, _, argv = self._run(root, {
                "QEMU_DISK_DERIVE": str(src), "CD_IMAGE": str(cd)})
            self.assertNotEqual(result.returncode, 0)
            self.assertIsNone(argv, "QEMU must not launch on a refused combination")
            self.assertIn("cannot be combined with CD_IMAGE", result.stderr)

    # --------------------------------------------------------- fail-closed

    def test_missing_derive_source_fails_without_launching(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            result, _, argv = self._run(
                root, {"QEMU_DISK_DERIVE": str(root / "absent.dsk")})
            self.assertNotEqual(result.returncode, 0)
            self.assertIsNone(argv)
            self.assertIn("source not found", result.stderr)

    def test_non_regular_derive_source_fails_without_launching(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "adir").mkdir()
            result, _, argv = self._run(root, {"QEMU_DISK_DERIVE": str(root / "adir")})
            self.assertNotEqual(result.returncode, 0)
            self.assertIsNone(argv)
            self.assertIn("not a regular file", result.stderr)

    def test_installer_cd_requires_a_derived_target(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            cd = self._image(root / "macos_921_ppc.iso")
            result, _, argv = self._run(root, {"QEMU_921_INSTALLER_CD": str(cd)})
            self.assertNotEqual(result.returncode, 0)
            self.assertIsNone(argv)
            self.assertIn("requires QEMU_DISK_DERIVE", result.stderr)

    def test_installer_cd_identity_mismatch_fails_before_clone_or_launch(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = self._image(root / "src.dsk")
            cd = self._image(root / "macos_921_ppc.iso", b"wrong installer\n")
            result, rundir, argv = self._run(root, {
                "QEMU_DISK_DERIVE": str(src), "QEMU_921_INSTALLER_CD": str(cd)})
            self.assertNotEqual(result.returncode, 0)
            self.assertIsNone(argv)
            self.assertIn("identity mismatch", result.stderr)
            self.assertFalse(rundir.exists())

    def test_refuses_to_reuse_an_existing_derived_clone(self):
        """A retained clone must never be continued as a writable image: the
        earlier guest's writes would contaminate this run's disk delta."""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = self._image(root / "src.dsk")
            rundir = root / "run"
            rundir.mkdir()
            (rundir / "derived-src.dsk").write_bytes(b"stale clone")
            result, _, argv = self._run(root, {"QEMU_DISK_DERIVE": str(src)})
            self.assertNotEqual(result.returncode, 0)
            self.assertIsNone(argv)
            self.assertIn("refusing to reuse", result.stderr)
            self.assertEqual((rundir / "derived-src.dsk").read_bytes(), b"stale clone")

    # -------------------------------------------------------------- derive

    @requires_clonefile
    def test_derive_attaches_only_a_distinct_clone_inside_the_rundir(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = self._image(root / "src.dsk")
            result, rundir, argv = self._run(root, {"QEMU_DISK_DERIVE": str(src)})
            self.assertIsNotNone(argv, f"QEMU not launched:\n{result.stderr}")
            clone = rundir / "derived-src.dsk"
            self.assertTrue(clone.exists())
            # snapshot=off, and the attached file is the clone -- never the source.
            self.assertEqual(
                self._drive_arg(argv),
                [f"file={clone},format=raw,media=disk,snapshot=off"])
            self.assertNotIn(str(src), argv)
            # Inside RUNDIR, and a genuinely different file.
            self.assertEqual(clone.parent, rundir)
            self.assertNotEqual(clone.stat().st_ino, src.stat().st_ino)
            self.assertEqual(clone.read_bytes(), src.read_bytes())

    @requires_clonefile
    def test_derived_ram_256_agrees_across_prelaunch_receipts(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = self._image(root / "src.dsk")
            result, rundir, argv = self._run(
                root, {"QEMU_DISK_DERIVE": str(src),
                       "QEMU_EXTRA_ARGS": "-plugin fixture-plugin"},
                args=("--ram-mib", "256"))
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(argv[:4], ["-M", "mac99", "-m", "256"])
            self.assertEqual(argv[-2:], ["-plugin", "fixture-plugin"])
            self.assertEqual(self._policy(rundir)["guest_ram_mib"], "256")
            self.assertEqual(self._record(rundir)["guest_ram_mib"], "256")
            executable = json.loads((rundir / "qemu-executable.json").read_text())
            self.assertEqual(executable["argv"][1:5], argv[:4])

    @requires_clonefile
    def test_pinned_installer_cd_composes_read_only_dual_media(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = self._image(root / "src.dsk")
            cd, fake_tools = self._pinned_cd(root)
            result, rundir, argv = self._run(root, {
                "QEMU_DISK_DERIVE": str(src), "QEMU_921_INSTALLER_CD": str(cd),
                "PATH": f"{fake_tools}:{os.environ['PATH']}"})
            self.assertIsNotNone(argv, result.stderr)
            clone = rundir / "derived-src.dsk"
            self.assertEqual(self._drive_arg(argv), [
                f"file={clone},format=raw,media=disk,snapshot=off,id=install-target-drive,node-name=install-target",
                f"file={cd},format=raw,media=cdrom,readonly=on,id=installer-cd-drive,node-name=installer-cd"])
            qemu_command = " ".join(argv)
            self.assertNotIn("id=install-target,node-name=install-target", qemu_command)
            self.assertNotIn("id=installer-cd,node-name=installer-cd", qemu_command)
            self.assertEqual(argv[argv.index("-boot") + 1], "d")
            record = self._record(rundir)
            self.assertEqual(record["installer_cd_path"], str(cd))
            self.assertEqual(record["installer_cd_sha256"],
                             "279d29d84366c13ea3f3a808f82b306f109d85681d27c60a4c4c0109f87d00d0")
            self.assertEqual(record["installer_cd_read_only"], "yes")
            self.assertNotEqual(record["installer_cd_ident"], record["clone_ident"])
            log = (rundir / "qemu.log").read_text(encoding="utf-8")
            self.assertIn("FIRMWARE=QEMU-OpenBIOS", log)
            self.assertIn("BOOT_MEDIA=installer-cd", log)
            self.assertIn("SYSTEM_CD=macos_921_ppc.iso", log)

    @requires_clonefile
    def test_derive_record_carries_both_identities_and_the_command(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = self._image(root / "src.dsk")
            _, rundir, argv = self._run(root, {"QEMU_DISK_DERIVE": str(src)})
            rec = self._record(rundir)
            executable = json.loads((rundir / "qemu-executable.json").read_text())
            self.assertEqual(rec["qemu_executable_receipt"], "qemu-executable.json")
            self.assertEqual(rec["qemu_executable_receipt_sha256"], hashlib.sha256((rundir / "qemu-executable.json").read_bytes()).hexdigest())
            self.assertEqual(executable["argv"], [executable["resolved_path"], *argv])
            self.assertEqual(executable["identity_status"], "AVAILABLE")
            clone = rundir / "derived-src.dsk"
            self.assertEqual(rec["schema"], "qemu-rig-derive/1")
            self.assertEqual(rec["source_path"], str(src))
            self.assertEqual(rec["source_size"], str(src.stat().st_size))
            self.assertEqual(rec["source_ident"],
                             f"{src.stat().st_dev}:{src.stat().st_ino}")
            self.assertEqual(rec["clone_path"], str(clone))
            self.assertEqual(rec["clone_method"], "cp-c")
            self.assertEqual(rec["clone_ident"],
                             f"{clone.stat().st_dev}:{clone.stat().st_ino}")
            self.assertEqual(rec["clone_snapshot"], "off")
            # Identical content, distinct objects.
            self.assertEqual(rec["source_sha256"], rec["clone_sha256"])
            self.assertNotEqual(rec["source_ident"], rec["clone_ident"])
            self.assertEqual(len(rec["source_sha256"]), 64)
            # Exact composed command and version, so disk evidence is reproducible.
            self.assertIn("qemu-rig-test-stub", rec["qemu_version"])
            self.assertIn("snapshot=off", rec["qemu_command_composed"])
            self.assertIn("-M mac99 -m 512", rec["qemu_command_composed"])
            self.assertEqual(rec["guest_ram_mib"], "512")
            self.assertEqual(self._policy(rundir)["guest_ram_mib"], "512")
            # The record must say what it does and does not attest.
            self.assertEqual(rec["record_phase"], "pre-launch")
            self.assertEqual(rec["post_check"], "pending")
            self.assertEqual(rec["post_record"], "derive-post-record.txt")

    @requires_clonefile
    def test_derive_leaves_the_source_byte_identical(self):
        """The property the whole mode exists to preserve."""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = self._image(root / "src.dsk")
            before = (src.read_bytes(), src.stat().st_ino, src.stat().st_size)
            _, rundir, _ = self._run(root, {"QEMU_DISK_DERIVE": str(src)})
            after = (src.read_bytes(), src.stat().st_ino, src.stat().st_size)
            self.assertEqual(before, after)
            rec = self._record(rundir)
            self.assertEqual(rec["source_ident"],
                             f"{src.stat().st_dev}:{src.stat().st_ino}")

    @requires_clonefile
    def test_each_invocation_derives_a_fresh_clone(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = self._image(root / "src.dsk")
            _, rundir_a, _ = self._run(root, {"QEMU_DISK_DERIVE": str(src)},
                                       rundir="run-a")
            _, rundir_b, _ = self._run(root, {"QEMU_DISK_DERIVE": str(src)},
                                       rundir="run-b")
            clone_a = rundir_a / "derived-src.dsk"
            clone_b = rundir_b / "derived-src.dsk"
            self.assertTrue(clone_a.exists() and clone_b.exists())
            self.assertNotEqual(clone_a.stat().st_ino, clone_b.stat().st_ino)
            self.assertNotEqual(clone_a, clone_b)

    @requires_clonefile
    def test_derive_provenance_banner_names_the_source_not_the_clone(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = self._image(root / "src.dsk")
            _, rundir, _ = self._run(root, {"QEMU_DISK_DERIVE": str(src)})
            log = (rundir / "qemu.log").read_text(encoding="utf-8")
            self.assertIn("ROM=from-derived-disk", log)
            self.assertIn("SYSTEM_DISK=src.dsk", log)
            self.assertIn("DERIVED_CLONE=derived-src.dsk", log)
            self.assertIn("ss_delta=unverified", log)
            self.assertIn("snapshot=off", log)


    # ------------------------------------------------------------- QMP flag

    def test_default_composes_no_qmp_socket(self):
        """Default behaviour must not move: no -qmp unless asked."""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            img = self._image(root / "apm.dsk")
            result, rundir, argv = self._run(root, {"QEMU_DISK_IMAGE": str(img)})
            self.assertIsNotNone(argv, result.stderr)
            self.assertNotIn("-qmp", argv)
            self.assertIn("-monitor", argv)
            self.assertEqual(argv[argv.index("-monitor") + 1],
                             f"unix:{rundir}/mon.sock,server,nowait")

    def test_qmp_adds_exactly_one_socket_under_rundir(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            img = self._image(root / "apm.dsk")
            result, rundir, argv = self._run(
                root, {"QEMU_DISK_IMAGE": str(img)}, args=["--qmp"])
            self.assertIsNotNone(argv, result.stderr)
            self.assertEqual(argv.count("-qmp"), 1)
            self.assertEqual(argv[argv.index("-qmp") + 1],
                             f"unix:{rundir}/qmp.sock,server,nowait")
            # The HMP monitor is untouched: qemu-mon.py and the ladder need it.
            self.assertEqual(argv[argv.index("-monitor") + 1],
                             f"unix:{rundir}/mon.sock,server,nowait")
            # And the drive mode is unaffected by the flag.
            self.assertEqual(self._drive_arg(argv),
                             [f"file={img},format=raw,media=disk,snapshot=on"])

    def test_repeated_qmp_flag_is_idempotent(self):
        """This parser has no duplicate rejection for singleton flags
        (--gdbstub/--vnc/--quit all set-to-1), so --qmp follows that convention
        and must still compose exactly one socket rather than two."""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            img = self._image(root / "apm.dsk")
            _, _, argv = self._run(root, {"QEMU_DISK_IMAGE": str(img)},
                                   args=["--qmp", "--qmp"])
            self.assertIsNotNone(argv)
            self.assertEqual(argv.count("-qmp"), 1)

    def test_disk_image_mode_records_no_qmp_provenance(self):
        """Provenance stays out of the default path entirely."""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            img = self._image(root / "apm.dsk")
            _, rundir, _ = self._run(root, {"QEMU_DISK_IMAGE": str(img)},
                                     args=["--qmp"])
            self.assertFalse((rundir / "derive-record.txt").exists())

    @requires_clonefile
    def test_derive_records_qmp_socket_only_when_enabled(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = self._image(root / "src.dsk")
            _, off_dir, _ = self._run(root, {"QEMU_DISK_DERIVE": str(src)},
                                      rundir="run-off")
            self.assertNotIn("qmp_socket", self._record(off_dir))
            _, on_dir, argv = self._run(root, {"QEMU_DISK_DERIVE": str(src)},
                                        rundir="run-on", args=["--qmp"])
            record = self._record(on_dir)
            self.assertEqual(record["qmp_socket"], f"{on_dir}/qmp.sock")
            # DERIVE and --qmp compose together without disturbing either.
            self.assertEqual(argv.count("-qmp"), 1)
            self.assertEqual(
                self._drive_arg(argv),
                [f"file={on_dir / 'derived-src.dsk'},format=raw,media=disk,snapshot=off"])

    @requires_clonefile
    def test_derive_binds_selected_loopback_vnc_endpoint(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp); src = self._image(root / "src.dsk")
            _, rundir, argv = self._run(
                root, {"QEMU_DISK_DERIVE": str(src)},
                args=("--vnc-port", "5997"), vnc=True)
            record = self._record(rundir)
            self.assertEqual(record["vnc_enabled"], "yes")
            self.assertEqual(record["vnc_host"], "127.0.0.1")
            self.assertEqual(record["vnc_port"], "5997")
            self.assertEqual(record["vnc_display"], "97")
            self.assertEqual(argv[argv.index("-vnc") + 1], "127.0.0.1:97")

    @requires_clonefile
    def test_derive_records_vnc_disabled_without_endpoint_fields(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp); src = self._image(root / "src.dsk")
            _, rundir, _ = self._run(root, {"QEMU_DISK_DERIVE": str(src)})
            record = self._record(rundir)
            self.assertEqual(record["vnc_enabled"], "no")
            self.assertNotIn("vnc_host", record)
            self.assertNotIn("vnc_port", record)
            self.assertNotIn("vnc_display", record)

    # --------------------------------------- paused derive authorization

    @requires_clonefile
    def test_authorized_derive_is_paused_until_callback_then_continued(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = self._image(root / "src.dsk")
            authorizer = root / "authorize"
            authorizer.write_text(
                "#!/bin/bash\n"
                "test -f \"$1\" || exit 9\n"
                "test -f \"$(dirname \"$1\")/qemu.pid\" || exit 10\n"
                "grep -q 'launch_paused=yes' \"$1\" || exit 11\n"
                "grep -q -- ' -S' \"$1\" || exit 12\n"
                "cp \"$1\" \"${AUTH_CAPTURE}\"\n",
                encoding="utf-8")
            authorizer.chmod(0o755)
            capture = root / "captured-record.txt"
            result, rundir, argv = self._run(
                root,
                {"QEMU_DISK_DERIVE": str(src), "QEMU_FAKE_QMP": "1",
                 "AUTH_CAPTURE": str(capture)},
                args=["--derive-authorizer", str(authorizer)])
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(argv.count("-S"), 1)
            self.assertEqual(argv.count("-qmp"), 1)
            self.assertEqual(capture.read_bytes(),
                             (rundir / "derive-record.txt").read_bytes())
            self.assertEqual((root / "qmp-commands.log").read_text().splitlines(),
                             ["qmp_capabilities", "cont"])
            receipt = (rundir / "derive-cont-receipt.txt").read_text()
            self.assertIn('"authorization": "accepted"', receipt)
            self.assertIn('"command": "cont"', receipt)
            receipt_record = json.loads(receipt)
            self.assertEqual(receipt_record["qmp_command_id"], "cmd-2")
            self.assertEqual(receipt_record["qemu_pid"],
                             int((rundir / "qemu.pid").read_text()))
            self.assertEqual(
                receipt_record["derive_record_sha256"],
                __import__("hashlib").sha256(
                    (rundir / "derive-record.txt").read_bytes()).hexdigest())

    @requires_clonefile
    def test_refused_derive_never_sends_cont(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = self._image(root / "src.dsk")
            authorizer = root / "refuse"
            authorizer.write_text("#!/bin/bash\nexit 7\n", encoding="utf-8")
            authorizer.chmod(0o755)
            result, rundir, argv = self._run(
                root,
                {"QEMU_DISK_DERIVE": str(src), "QEMU_FAKE_QMP": "1"},
                args=["--derive-authorizer", str(authorizer)])
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("terminating paused QEMU", result.stderr)
            self.assertIn("-S", argv)
            self.assertFalse((rundir / "derive-cont-receipt.txt").exists())
            self.assertFalse((root / "qmp-commands.log").exists(),
                             "callback refusal must precede QMP cont")

    @requires_clonefile
    def test_authorized_run_without_qmp_socket_fails_without_cont_receipt(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = self._image(root / "src.dsk")
            authorizer = root / "authorize"
            authorizer.write_text("#!/bin/bash\nexit 0\n", encoding="utf-8")
            authorizer.chmod(0o755)
            result, rundir, argv = self._run(
                root,
                {"QEMU_DISK_DERIVE": str(src), "QEMU_STUB_SLEEP": "0.1"},
                args=["--derive-authorizer", str(authorizer)])
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("exited before the authorized QMP release", result.stderr)
            self.assertIn("-S", argv)
            self.assertFalse((rundir / "derive-cont-receipt.txt").exists())

    @requires_clonefile
    def test_authorizer_cannot_change_record_or_clone_before_cont(self):
        for target in ("record", "clone", "executable-receipt"):
            with self.subTest(target=target), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                src = self._image(root / "src.dsk")
                authorizer = root / "mutate"
                if target == "record":
                    mutation = "printf '\\nforged=yes\\n' >> \"$1\""
                elif target == "executable-receipt":
                    mutation = "printf 'forged' >> \"$(dirname \"$1\")/qemu-executable.json\""
                else:
                    mutation = (
                        "clone=$(sed -n 's/^clone_path=//p' \"$1\")\n"
                        "printf 'callback-write' >> \"$clone\"")
                authorizer.write_text(
                    f"#!/bin/bash\n{mutation}\n", encoding="utf-8")
                authorizer.chmod(0o755)
                result, rundir, argv = self._run(
                    root,
                    {"QEMU_DISK_DERIVE": str(src), "QEMU_FAKE_QMP": "1"},
                    args=["--derive-authorizer", str(authorizer)])
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("changed pre-execution provenance", result.stderr)
                self.assertIn("-S", argv)
                self.assertFalse((rundir / "derive-cont-receipt.txt").exists())
                self.assertFalse((root / "qmp-commands.log").exists())

    def test_authorizer_requires_derive_and_executable(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            img = self._image(root / "apm.dsk")
            executable = root / "authorize"
            executable.write_text("#!/bin/bash\nexit 0\n", encoding="utf-8")
            executable.chmod(0o755)
            result, _, argv = self._run(
                root, {"QEMU_DISK_IMAGE": str(img)},
                args=["--derive-authorizer", str(executable)])
            self.assertNotEqual(result.returncode, 0)
            self.assertIsNone(argv)
            self.assertIn("requires QEMU_DISK_DERIVE", result.stderr)

            result, _, argv = self._run(
                root, {"QEMU_DISK_DERIVE": str(img)}, rundir="run-two",
                args=["--derive-authorizer", str(root / "missing")])
            self.assertNotEqual(result.returncode, 0)
            self.assertIsNone(argv)
            self.assertIn("executable regular file", result.stderr)

    # ------------------------------------------------- post-exit source check

    @requires_clonefile
    def test_post_record_reports_source_unchanged_after_qemu_exits(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = self._image(root / "src.dsk")
            result, rundir, _ = self._run(
                root, {"QEMU_DISK_DERIVE": str(src), "QEMU_STUB_SLEEP": "1"},
                args=["--quit"])
            self.assertEqual(result.returncode, 0, result.stderr)
            post = self._post_record(rundir)
            self.assertEqual(post["record_phase"], "post-exit")
            self.assertEqual(post["pre_record"], "derive-record.txt")
            self.assertEqual(post["post_check"], "completed")
            self.assertEqual(post["source_unchanged"], "yes")
            self.assertEqual(post["source_post_sha256"], post["source_pre_sha256"])
            self.assertEqual(post["source_post_ident"], post["source_pre_ident"])

    @requires_clonefile
    def test_mutated_source_is_a_loud_failure_that_retains_evidence(self):
        """If the source changed under us, disk evidence from the run is
        untrustworthy -- say so non-zero, and do not destroy the evidence."""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = self._image(root / "src.dsk")
            result, rundir, _ = self._run(
                root, {"QEMU_DISK_DERIVE": str(src), "QEMU_STUB_SLEEP": "1",
                       "QEMU_MUTATE_SOURCE": str(src)},
                args=["--quit"])
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("SOURCE MUTATED", result.stderr)
            post = self._post_record(rundir)
            self.assertEqual(post["post_check"], "completed")
            self.assertEqual(post["source_unchanged"], "no")
            self.assertNotEqual(post["source_post_sha256"], post["source_pre_sha256"])
            # Evidence retained, not cleaned up.
            self.assertTrue((rundir / "derived-src.dsk").exists())
            self.assertTrue((rundir / "derive-record.txt").exists())
            self.assertTrue((rundir / "qemu.log").exists())

    @requires_clonefile
    def test_post_check_is_honest_when_qemu_is_still_running(self):
        """Absence of a completed check must never be reported as unchanged."""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = self._image(root / "src.dsk")
            result, rundir, _ = self._run(root, {"QEMU_DISK_DERIVE": str(src)})
            self.assertEqual(result.returncode, 0, result.stderr)
            post = self._post_record(rundir)
            self.assertEqual(post["post_check"], "not-completed")
            self.assertEqual(post["post_check_reason"], "qemu-still-running")
            self.assertEqual(post["source_unchanged"], "unknown")
            self.assertEqual(post["source_post_sha256"], "unavailable")
            # Kill the stub we deliberately left running.
            child = Path(str(root / "argv.log") + ".child")
            if child.exists():
                subprocess.run(["kill", child.read_text().strip()], check=False, timeout=60)

    # ------------------------------------------------------ platform contract

    @requires_clonefile
    def test_cp_c_n_refuses_and_preserves_an_existing_destination(self):
        """The rig's TOCTOU guard rests on this exact macOS behaviour: `cp -c -n`
        onto an existing file must exit non-zero and leave it byte-untouched.
        Plain `cp -c` exits 0 and overwrites -- pinned here so a platform change
        is caught by a test rather than by a clobbered clone."""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = self._image(root / "src.dsk", b"SOURCE\n")
            dst = root / "dst.dsk"
            dst.write_bytes(b"EXISTING\n")
            refused = subprocess.run(["cp", "-c", "-n", str(src), str(dst)],
                                     capture_output=True, timeout=60)
            self.assertNotEqual(refused.returncode, 0)
            self.assertEqual(dst.read_bytes(), b"EXISTING\n")
            clobbered = subprocess.run(["cp", "-c", str(src), str(dst)],
                                       capture_output=True, timeout=60)
            self.assertEqual(clobbered.returncode, 0)
            self.assertEqual(dst.read_bytes(), b"SOURCE\n")

    @requires_clonefile
    def test_symlinked_source_records_both_lexical_and_resolved_paths(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            real = self._image(root / "real.dsk")
            link = root / "link.dsk"
            link.symlink_to(real)
            _, rundir, argv = self._run(root, {"QEMU_DISK_DERIVE": str(link)})
            rec = self._record(rundir)
            self.assertEqual(rec["source_path_lexical"], str(link))
            self.assertEqual(rec["source_path_resolved"], os.path.realpath(real))
            self.assertNotEqual(rec["source_path_lexical"],
                                rec["source_path_resolved"])
            # The clone is named for the link the caller used, and is still a
            # distinct file from the real source.
            clone = rundir / "derived-link.dsk"
            self.assertTrue(clone.exists())
            self.assertNotEqual(clone.stat().st_ino, real.stat().st_ino)
            self.assertIsNotNone(argv)


class QemuRigReceiptPublicationCase(unittest.TestCase):
    """Run the real producer blocks, with private synthetic facts and barriers.

    Extracting through the final hash/PID publication tests the caller as well
    as rename. No fork/launch/policy/input code from the rig is executed here.
    The pipe barrier holds a writer at a known partial write, without relying
    on scheduler luck or observing only a helper's mirrored implementation.
    """

    @staticmethod
    def _source(kind):
        source = RIG.read_text(encoding="utf-8")
        helper = source.split("_publish_closed_receipt() {\n", 1)[1].split(
            "\n}\n", 1)[0]
        helper = "_publish_closed_receipt() {\n" + helper + "\n}\n"
        if kind == "derive":
            block = source.split('    DERIVE_RECORD_TEMP=', 1)[1].split(
                '\nfi\n', 1)[0]
            block = '    DERIVE_RECORD_TEMP=' + block
        else:
            block = source.split('QEMU_PID_TEMP=', 1)[1].split(
                '\n\n# t0 =', 1)[0]
            block = 'QEMU_PID_TEMP=' + block
        return helper + block

    def _script(self, root, kind, injection="", *, installer=False):
        executable = root / "qemu-executable.json"
        executable.write_text(json.dumps({
            "version": {"status": "AVAILABLE", "stdout": "fixture version\n"}}))
        media = root / "media.json"
        media.write_text(json.dumps({"sourceIso": {"sha256": "iso-sha"},
                                     "sourceRom": {"sha256": "rom-sha"}}))
        values = {
            "RUNDIR": str(root), "DERIVE_SOURCE": "source.dsk",
            "DERIVE_SOURCE_LEXICAL": "source.dsk",
            "DERIVE_SOURCE_RESOLVED": "source.dsk", "DERIVE_SOURCE_SIZE": "18",
            "DERIVE_SOURCE_MTIME": "123", "DERIVE_SOURCE_IDENT": "1:2",
            "DERIVE_SOURCE_SHA": "source-sha", "DERIVED_CLONE": "clone.dsk",
            "DERIVED_CLONE_IDENT": "1:3", "DERIVED_CLONE_SHA": "clone-sha",
            "GUEST_RAM_MIB": "256", "DERIVE_922_ISO": "iso" if installer else "",
            "DERIVE_922_ROM": "rom", "DERIVE_922_MEDIA_RECEIPT": str(media),
            "DERIVE_INSTALLER_CD": "", "DERIVE_AUTHORIZER": "authorizer",
            "QMP_ENABLED": "1", "VNC_ENABLED": "0", "QEMU_BIN": "fake-qemu",
            "QEMU_EXECUTABLE_SHA": "executable-sha",
            "QEMU_EXECUTABLE_RECEIPT": str(executable), "QPID": "4242",
        }
        setup = "\n".join(f"{key}={shlex.quote(value)}" for key, value in values.items())
        return ("set -euo pipefail\numask 022\n" + setup + r"""
QEMU_ARGS=(-M mac99 -m 256 -S)
_file_size() { builtin printf '18'; }
_file_sha() { command shasum -a 256 "$1" | cut -d ' ' -f 1; }
""" + injection + "\n" + self._source(kind) + r"""
builtin printf 'continued\n' > "$RUNDIR/continued"
if [[ -n "${DERIVE_RECORD_SHA:-}" ]]; then
    builtin printf '%s' "$DERIVE_RECORD_SHA" > "$RUNDIR/published-sha"
fi
""")

    @staticmethod
    def _run(script):
        return subprocess.run(["bash", "-c", script], text=True,
                              capture_output=True, timeout=5, check=False)

    def _blocked(self, root, kind):
        if kind == "derive":
            injection = r"""
_file_size() {
    builtin printf 'blocked\n' >&2
    IFS= read -r release
    builtin printf '18'
}
"""
        else:
            injection = r"""
printf() {
    builtin printf '42'
    builtin printf 'blocked\n' >&2
    IFS= read -r release
    builtin printf '42\n'
}
"""
        script = self._script(root, kind, injection)
        process = subprocess.Popen(["bash", "-c", script], text=True,
                                   stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                   stderr=subprocess.PIPE)
        try:
            self.assertTrue(select.select([process.stderr], [], [], 5)[0],
                            "writer never reached the barrier")
            self.assertEqual(process.stderr.readline(), "blocked\n")
            final = root / ("derive-record.txt" if kind == "derive" else "qemu.pid")
            self.assertFalse(final.exists(), "unfinished receipt became visible")
            temps = list(root.glob("." + final.name + ".*"))
            self.assertEqual(len(temps), 1)
            partial = temps[0].read_bytes()
            self.assertTrue(partial)
            self.assertEqual(stat.S_IMODE(temps[0].stat().st_mode), 0o600)
            inode = temps[0].stat().st_ino
            out, err = process.communicate("\n", timeout=5)
            self.assertEqual(process.returncode, 0, out + err)
            self.assertTrue((root / "continued").exists())
            self.assertFalse(temps[0].exists())
            self.assertEqual(final.stat().st_ino, inode)
            self.assertEqual(stat.S_IMODE(final.stat().st_mode), 0o600)
            return final.read_bytes(), partial
        finally:
            if process.poll() is None:
                # Release the exact child's pipe barrier before timeout fallback;
                # no process-name/group signal or unrelated child is involved.
                try:
                    process.communicate("\n", timeout=5)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.communicate(timeout=5)
            process.stdin.close()
            process.stdout.close()
            process.stderr.close()

    def test_derive_final_absent_during_real_size_substitution(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            completed, partial = self._blocked(root, "derive")
            expected = (
                "schema=qemu-rig-derive/1\nrecord_phase=pre-launch\n"
                "post_check=pending\npost_record=derive-post-record.txt\n"
                "source_path=source.dsk\nsource_path_lexical=source.dsk\n"
                "source_path_resolved=source.dsk\nsource_size=18\nsource_mtime=123\n"
                "source_ident=1:2\nsource_sha256=source-sha\nclone_path=clone.dsk\n"
                "clone_method=cp-c\nclone_size=18\nclone_ident=1:3\n"
                "clone_sha256=clone-sha\nclone_snapshot=off\nguest_ram_mib=256\n"
                "launch_paused=yes\nauthorization_required=yes\n"
                f"authorizer_path=authorizer\nqmp_socket={root}/qmp.sock\n"
                "vnc_enabled=no\nqemu_bin=fake-qemu\n"
                "qemu_executable_receipt=qemu-executable.json\n"
                "qemu_executable_receipt_sha256=executable-sha\n"
                "qemu_version=fixture version\n"
                "qemu_command_composed=fake-qemu -M mac99 -m 256 -S\n")
            self.assertEqual(completed, expected.encode())
            self.assertEqual((root / "published-sha").read_text(),
                             hashlib.sha256(completed).hexdigest())
            self.assertTrue(completed.startswith(partial))

    def test_pid_final_absent_during_partial_write(self):
        with tempfile.TemporaryDirectory() as tmp:
            completed, partial = self._blocked(Path(tmp), "pid")
            self.assertEqual(partial, b"42")
            self.assertEqual(completed, b"4242\n")

    def test_failed_publication_never_continues_and_retains_temp(self):
        injections = {
            "allocation": "mktemp() { return 17; }",
            "writer": r"""
printf() { builtin printf 'partial'; return 18; }
""",
            "rename": r"""
python3() {
    if [[ "$#" == 3 && "$1" == - && "$2" == "$RUNDIR"/.* ]]; then
        builtin printf '%s\n' "$2" > "$RUNDIR/publisher-attempt"
        return 19
    fi
    command python3 "$@"
}
""",
            "directory": "",
        }
        for kind in ("derive", "pid"):
            for failure, injection in injections.items():
                with self.subTest(kind=kind, failure=failure), tempfile.TemporaryDirectory() as tmp:
                    root = Path(tmp)
                    final = root / ("derive-record.txt" if kind == "derive" else "qemu.pid")
                    if failure == "directory":
                        final.mkdir()
                    result = self._run(self._script(root, kind, injection))
                    self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
                    self.assertFalse((root / "continued").exists())
                    self.assertFalse(final.is_file())
                    temps = list(root.glob("." + final.name + ".*"))
                    self.assertEqual(len(temps), 0 if failure == "allocation" else 1)
                    if temps:
                        self.assertEqual(stat.S_IMODE(temps[0].stat().st_mode), 0o600)
                        self.assertTrue(temps[0].read_bytes())
                        if failure == "writer":
                            self.assertEqual(temps[0].read_bytes(), b"partial")
                    if failure == "rename":
                        self.assertEqual((root / "publisher-attempt").read_text(),
                                         str(temps[0]) + "\n")
                        if kind == "derive":
                            self.assertTrue(temps[0].read_bytes().endswith(
                                b"qemu_command_composed=fake-qemu -M mac99 -m 256 -S\n"))
                        else:
                            self.assertEqual(temps[0].read_bytes(), b"4242\n")
                    if failure == "directory":
                        self.assertEqual(list(final.iterdir()), [])

    def test_installer_receipt_keeps_complete_existing_fields(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            result = self._run(self._script(root, "derive", installer=True))
            self.assertEqual(result.returncode, 0, result.stderr)
            completed = (root / "derive-record.txt").read_bytes()
            record = dict(line.split("=", 1) for line in completed.decode().splitlines())
            self.assertEqual(record["installer_source_iso_sha256"], "iso-sha")
            self.assertEqual(record["installer_source_rom_sha256"], "rom-sha")
            self.assertEqual(record["installer_media_receipt_sha256"],
                             hashlib.sha256((root / "media.json").read_bytes()).hexdigest())
            self.assertEqual((root / "published-sha").read_text(),
                             hashlib.sha256(completed).hexdigest())

    def test_failed_derive_substitutions_do_not_publish(self):
        # printf itself succeeds on these cases; an assignment must propagate
        # the producer failure, rather than relying on set-e inside printf.
        for failure in ("size", "version", "iso", "rom", "media-hash"):
            with self.subTest(failure=failure), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                injection = ""
                if failure == "size":
                    injection = "_file_size() { return 20; }"
                elif failure == "media-hash":
                    injection = "_file_sha() { return 21; }"
                script = self._script(root, "derive", injection, installer=True)
                if failure == "version":
                    (root / "qemu-executable.json").write_text("{}")
                elif failure in ("iso", "rom"):
                    media = json.loads((root / "media.json").read_text())
                    del media["sourceIso" if failure == "iso" else "sourceRom"]
                    (root / "media.json").write_text(json.dumps(media))
                result = self._run(script)
                self.assertNotEqual(result.returncode, 0)
                self.assertFalse((root / "derive-record.txt").exists())
                self.assertFalse((root / "continued").exists())
                temps = list(root.glob(".derive-record.txt.*"))
                self.assertEqual(len(temps), 1)
                self.assertIn(b"record_phase=pre-launch\n", temps[0].read_bytes())


if __name__ == "__main__":
    unittest.main()
