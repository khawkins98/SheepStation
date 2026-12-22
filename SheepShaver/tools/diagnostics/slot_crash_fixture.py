"""Private causal crash fixture; the production fork-based watchdog is never gated."""
import datetime
import json
import hashlib
import shutil
import os
from pathlib import Path
import shlex
import signal
import subprocess
import sys
import threading
import time
import uuid


def _parse_proc_stat(text: str) -> tuple[int, str, str]:
    """Parse Linux /proc/<pid>/stat into (ppid, starttime_token, state).

    Splits on the last ')' so comm values containing spaces or parentheses
    do not shift field offsets (proc(5): field 3 state -> rest[0], field 4
    ppid -> rest[1], field 22 starttime -> rest[19]).
    """
    _, sep, after = text.rpartition(")")
    rest = after.split()
    if not sep or len(rest) < 20 or not rest[0] or not rest[1].isdigit() or not rest[19].isdigit():
        raise AssertionError("cannot observe exact fixture generation")
    return int(rest[1]), f"proc-starttime:{rest[19]}", rest[0]


class CausalCrashFixture:
    def __init__(self, root, spec, banner):
        self.root, self.spec, self.banner = root, spec, banner
        assert spec["mode"] in ("term", "ignore", "kill")
        self.nonce = uuid.uuid4().hex
        self.ready, self.term = root / "fixture-ready", root / "fixture-term"
        self.fifo = root / "fixture-idle"
        os.mkfifo(self.fifo, 0o600)
        self.fd = os.open(self.fifo, os.O_RDWR | os.O_NONBLOCK)
        self.stop, self.done = threading.Event(), threading.Event()
        self.events, self.errors, self.thread = [], [], None
        self.pid, self.birth = None, None
        self.failure_packet = None
        self.scans = root / "fixture-scans"
        self.path = None

    def program(self):
        # Disposition is the first command. FIFO read is idle work, not a readiness gate:
        # the parent already holds its writer open, and never changes the watchdog clock.
        receipt = f'printf "%s %s\\n" {self.nonce} "$$" > {shlex.quote(str(self.term))}; exit 138'
        disposition = f"trap {shlex.quote(receipt)} TERM" if self.spec["mode"] == "term" else (
            "trap '' TERM" if self.spec["mode"] == "ignore" else "trap - TERM")
        return (f"#!/bin/bash\n{disposition}\nexec 7< {shlex.quote(str(self.fifo))}\n"
                f'printf "%s %s\\n" {self.nonce} "$$" > {shlex.quote(str(self.ready))}\n'
                f"echo {shlex.quote(self.banner)}\nwhile :; do IFS= read -r _ <&7; done\n")

    @staticmethod
    def identity(pid):
        # On Linux, reading /proc/<pid>/stat avoids spawning `ps`, which lost the
        # short watchdog race under Contabo 6-vCPU fanout load (run 47368989208).
        if sys.platform.startswith("linux"):
            try:
                text = Path(f"/proc/{pid}/stat").read_text(encoding="ascii", errors="strict")
            except (FileNotFoundError, ProcessLookupError):
                return None
            except OSError:
                raise AssertionError("cannot observe exact fixture generation")
            return _parse_proc_stat(text)
        p = subprocess.run(["ps", "-p", str(pid), "-o", "ppid=,lstart=,stat="],
                           capture_output=True, text=True, timeout=15)
        if p.returncode == 1 and not p.stdout.strip() and not p.stderr.strip():
            return None
        if p.returncode or not p.stdout.strip():
            raise AssertionError("cannot observe exact fixture generation")
        fields = p.stdout.split()
        return int(fields[0]), " ".join(fields[1:-1]), fields[-1]

    def _receipt(self, path):
        try:
            fields = path.read_text().split()
        except FileNotFoundError:
            return False
        if not fields:
            return False  # one builtin printf can still be between open and write
        if fields != [self.nonce, str(self.pid)]:
            raise AssertionError("stale/wrong fixture nonce or PID")
        return True

    def _current(self):
        current = self.identity(self.pid)
        if current and (current[0] != self.proc.pid or current[1] != self.birth):
            raise AssertionError("fixture process generation changed")
        return current

    def _exists(self):
        # Existence is only a polling hint, never authority to signal a PID.
        # Spawning ps on every tick perturbs the same short watchdog window this
        # fixture observes. Bind once, then recheck generation before signalling.
        try:
            os.kill(self.pid, 0)
        except ProcessLookupError:
            return False
        return True  # permission and other observation errors must stay loud

    def _wait(self, predicate):
        until = time.monotonic() + 60  # harness failure bound, never a watchdog origin
        while not self.stop.is_set():
            if predicate():
                return
            if time.monotonic() >= until:
                raise AssertionError("fixture witness missing")
            self.stop.wait(0.01)
        raise AssertionError("fixture observer cancelled before its witness")

    def _lease(self):
        try:
            lease = dict(line.split("=", 1) for line in
                         (self.root / "slots/slot0/lease").read_text().splitlines() if "=" in line)
        except FileNotFoundError:
            return False
        if not {"wrapper_pid", "start", "emu_pid", "emu_start", "rundir"} <= lease.keys():
            return False
        if (int(lease["wrapper_pid"]) != self.proc.pid or int(lease["start"]) < int(self.invoked)
                or int(lease["emu_start"]) < int(self.invoked)
                or Path(lease["rundir"]).parent != self.root / "slots/slot0/runs"):
            raise AssertionError("lease is not this explicit private wrapper/run")
        self.pid = int(lease["emu_pid"])
        current = self.identity(self.pid)
        if not current:
            if self._receipt(self.term) or self.proc.poll() is not None:
                raise AssertionError("fake ended before a live generation could be bound")
            return False
        if current[0] != self.proc.pid or current[2].startswith("Z"):
            raise AssertionError("fake ended before a live generation could be bound")
        self.birth, self.lease = current[1], lease
        return True

    def _ready(self):
        if self._receipt(self.ready):
            return True
        if not self._exists():
            if self._receipt(self.ready): return True
            raise AssertionError("fake exited before readiness")
        return False

    def _terminated(self):
        if self._receipt(self.term):
            return True
        if not self._exists():
            if self._receipt(self.term): return True
            raise AssertionError("initialized fake exited without its TERM receipt")
        return False

    def _exited(self):
        # ESRCH follows the wrapper's reap; a zombie alone is not this witness.
        return not self._exists()

    def _publish(self, item, exited):
        delay = item["delay"]
        if self.stop.wait(max(0, exited + delay - time.monotonic())):
            raise AssertionError("report publication cancelled")
        if time.monotonic() < exited + delay or not self._exited():
            raise AssertionError("report precedes exact exit or its real delay")
        when = item.get("when") or datetime.datetime.now().astimezone().strftime("%Y-%m-%d %H:%M:%S.00 %z")
        header = item.get("header", {"app_name": "SheepShaver", "timestamp": when})
        body = {"pid": self.pid + item.get("pid_delta", 0), **item.get("body", {})}
        if item.get("capture", True):
            body["captureTime"] = when
        path = self.root / "reports" / ("SheepShaver-" + item["tag"] + ".ips")
        path.write_text(json.dumps(header) + "\n" + json.dumps(body, indent=2, separators=(",", " : ")) + "\n")
        self.events.append(("report", time.monotonic(), delay))

    def _observe(self):
        try:
            self._wait(self._lease)
            self._wait(self._ready)
            self.events.append(("ready", time.monotonic()))
            if self.spec["mode"] == "kill":
                if not self._current():
                    raise AssertionError("cannot signal an absent fixture")
                os.kill(self.pid, signal.SIGKILL)  # exact live generation, private owned fake
            elif self.spec["mode"] == "term":
                self._wait(self._terminated)
                self.events.append(("term", time.monotonic()))
            self._wait(self._exited)
            exited = time.monotonic()
            self.events.append(("exit", exited))
            for item in self.spec.get("reports", ()):
                self._publish(item, exited)
        except BaseException as error:
            self.failure_packet = self.snapshot()
            self.errors.append(error)
        finally:
            self.done.set()

    def snapshot(self):
        files = {}
        for name, path in (("ready", self.ready), ("term", self.term),
                           ("lease", self.root / "slots/slot0/lease"),
                           ("program", self.root / "fake-emulator")):
            try: files[name] = path.read_text()[:4096]
            except OSError: files[name] = None
        if hasattr(self, "lease"):
            try: files["bootlog"] = (Path(self.lease["rundir"]) / "boot.log").read_text()[:4096]
            except OSError: files["bootlog"] = None
        return {"nonce": self.nonce, "pid": self.pid, "birth": self.birth,
                "events": list(self.events), "files": files,
                "interpreter": getattr(self, "interpreter", None)}

    def environment(self, env):
        if not self.spec.get("reports"):
            return {}  # witness observer only; no report producer/scanner instrumentation
        bindir = self.root / "fixture-bin"
        bindir.mkdir()
        self.interpreter = shutil.which("python3", path=env.get("PATH"))
        if not self.interpreter: raise AssertionError("original python3 is unavailable")
        source = (Path(__file__).resolve().parents[1] / "core" / "ss-slot-boot.sh").read_text()
        marker = "CRASH_REPORT_PY <<'PY' || true\n"
        if source.count(marker) != 1: raise AssertionError("scanner declaration changed")
        scanner = source.split(marker, 1)[1].split("\nPY\n", 1)[0].strip()
        anchor = "        if not isinstance(header, dict):"
        if scanner.count(anchor) != 1: raise AssertionError("completed parse seam changed")
        self.scanner_sha = hashlib.sha256(scanner.encode()).hexdigest()
        # Only successful original read+JSON loads produce this witness. Original
        # normalization/filter decisions and all return values remain unchanged.
        record = (f'        try:\n            with open({str(self.scans)!r}, "a") as _f:\n'
                  f'                _f.write(json.dumps({{"nonce":{self.nonce!r},"path":path,'
                  '"pid":str(pid),"rundir":rundir,"header_type":type(header).__name__,'
                  '"decoded":repr(body)[:256]})+"\\n")\n'
                  '        except OSError:\n            pass\n')
        instrumented = scanner.replace(anchor, record + anchor)
        launcher = bindir / "python3"
        launcher.write_text("\n".join([
            f"#!{self.interpreter}", "import os,sys", "args=sys.argv[1:]",
            f'if len(args)>1 and args[0]=="-c" and args[1]=={scanner!r}:',
            f'    if len(args)!=6 or not args[2].isdigit() or not args[3].isdigit() or os.path.dirname(args[4])!={str(self.root / "slots/slot0/runs")!r} or args[5]!={env["NS_SLOT_CRASH_REPORT_DIRS"]!r}: raise SystemExit("wrong private scanner invocation")',
            f'    args[1]={instrumented!r}',
            f'os.execv({self.interpreter!r}, [{self.interpreter!r}, *args])', ""]))
        launcher.chmod(0o755)
        return {"PATH": str(bindir) + os.pathsep + env.get("PATH", "")}

    def start(self, proc, invoked):
        self.proc, self.invoked = proc, invoked
        self.thread = threading.Thread(target=self._observe, name="private-crash-observer")
        self.thread.start()

    def collect(self):
        until = time.monotonic() + 120
        while True:
            if self.errors:
                raise AssertionError(f"fixture observer failed: {self.errors!r}; packet={self.failure_packet!r}")
            try:
                return self.proc.communicate(timeout=0.1)
            except subprocess.TimeoutExpired:
                if time.monotonic() >= until:
                    raise

    def finish(self):
        if not self.done.wait(5):
            raise AssertionError("fixture observer/producer did not finish")
        self.thread.join(5)
        if self.thread.is_alive() or self.errors:
            raise AssertionError(f"fixture observer failed: {self.errors!r}; packet={self.failure_packet!r}")
        scans = [json.loads(line) for line in self.scans.read_text().splitlines()] if self.scans.exists() else []
        published = [e for e in self.events if e[0] == "report"]
        exited = next(e[1] for e in self.events if e[0] == "exit")
        if len(published) != len(self.spec.get("reports", ())):
            raise AssertionError("planned report publication missing")
        for item, event in zip(self.spec.get("reports", ()), published):
            if event[2] != item["delay"] or event[1] < exited + item["delay"]:
                raise AssertionError("report did not honor its original real delay")
            expected = str(self.root / "reports" / ("SheepShaver-" + item["tag"] + ".ips"))
            if not any(s["nonce"] == self.nonce and s["path"] == expected and
                       s["pid"] == str(self.pid) and s["rundir"] == self.lease["rundir"] for s in scans):
                raise AssertionError("planned report was never parsed by this run scanner")

    def close(self):
        self.stop.set()
        try:
            # Stop only positively owned handles/generations on an exceptional path.
            try:
                if hasattr(self, "proc") and self.proc.poll() is None:
                    if self.pid and self.birth:
                        current = self._current()
                        if current:
                            os.kill(self.pid, signal.SIGKILL)
            finally:
                # An identity refusal must still drain our Popen handle. Its
                # ownership is independent of authority over the child PID.
                if hasattr(self, "proc") and self.proc.poll() is None:
                    self.proc.terminate()
                    try:
                        self.proc.communicate(timeout=15)
                    except subprocess.TimeoutExpired:
                        self.proc.kill()
                        self.proc.communicate(timeout=5)
        finally:
            # Joining is required even when observation or signalling failed;
            # otherwise a reporter could outlive its TemporaryDirectory.
            try:
                if self.thread:
                    self.thread.join(5)
                    if self.thread.is_alive():
                        raise AssertionError("fixture observer leaked")
            finally:
                os.close(self.fd)
