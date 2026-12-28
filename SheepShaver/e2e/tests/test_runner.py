import sys
import time
import os
import subprocess
from pathlib import Path

from sse2e import runner as runner_mod
from sse2e.makefile_text import read_makefile_text
from sse2e.runner import Runner


def test_make_clean_never_kills_emulators_by_name():
    makefile = read_makefile_text(Path(__file__).resolve().parents[2] / "Makefile")
    assert "pkill -9 -x SheepShaver" not in makefile
    assert "clean: kill" not in makefile
    assert "Refusing to kill SheepShaver processes by name." in makefile


def test_binary_build_info_missing(tmp_path):
    msg = runner_mod.binary_build_info(str(tmp_path / "SheepShaver-nope"))
    assert "not found" in msg and "make build-ss" in msg


def test_binary_build_info_present_reports_build_time(tmp_path):
    p = tmp_path / "SheepShaver"
    p.write_text("x")  # stand-in binary; its mtime is "now"
    msg = runner_mod.binary_build_info(str(p))
    assert msg.startswith("emulator: built ") and "ago)" in msg
    # No real source tree next to a tmp file -> no false staleness warning.
    assert "WARNING" not in msg


def test_binary_freshness_covers_compiled_header_and_objective_c_inputs(tmp_path):
    unix = tmp_path / "SheepShaver" / "src" / "Unix"
    unix.mkdir(parents=True)
    binary = unix / "SheepShaver"
    binary.write_bytes(b"binary")
    old = time.time() - 20
    os.utime(binary, (old, old))
    for relative in ("kpx_cpu/ppc-operands.hpp", "MacOSX/console.mm", "core/helper.c", "asm/entry.S"):
        source = unix.parent / relative
        source.parent.mkdir(parents=True, exist_ok=True)
        source.write_text("changed")
        assert runner_mod.binary_freshness_error(binary) is not None
        source.unlink()


def test_preflight_never_kills_unrelated_emulators(tmp_path, monkeypatch):
    image = tmp_path / "boot.hfv"
    image.write_bytes(b"")
    monkeypatch.setattr(runner_mod, "disk_holders", lambda _path: [])

    def forbid_process_command(*_args, **_kwargs):
        raise AssertionError("preflight must not invoke process-wide pgrep/pkill commands")

    monkeypatch.setattr(runner_mod.subprocess, "run", forbid_process_command)
    assert runner_mod.preflight(str(image)) is None


def test_preflight_rejects_busy_explicit_media(tmp_path, monkeypatch):
    image = tmp_path / "boot.hfv"
    image.write_bytes(b"")
    monkeypatch.setattr(runner_mod, "disk_holders", lambda _path: [1234])

    problem = runner_mod.preflight(str(image))
    assert problem is not None
    assert "held open by pid(s) [1234]" in problem


def test_preflight_lets_read_only_media_be_shared(tmp_path, monkeypatch):
    image = tmp_path / "smoke.iso"
    image.write_bytes(b"")
    monkeypatch.setattr(runner_mod, "disk_holders", lambda _path: [1234])
    assert runner_mod.preflight(str(image), read_only=True) is None
    assert runner_mod.preflight(str(image)) is not None   # writable default still refuses


def test_runner_captures_stderr_and_exit_code():
    # A tiny python program stands in for the emulator.
    prog = "import sys; sys.stderr.write('hello\\n'); sys.stderr.flush(); sys.exit(0)"
    r = Runner(argv=[sys.executable, "-c", prog])
    r.start()
    code = r.wait(timeout=10)
    assert code == 0
    assert "hello" in r.log_text()


def test_runner_request_shutdown_sends_sigusr1():
    # Stand-in for the emulator: exit 0 when SIGUSR1 arrives (the harness's clean-shutdown signal).
    prog = (
        "import signal, sys, time\n"
        "signal.signal(signal.SIGUSR1, lambda *a: sys.exit(0))\n"
        "time.sleep(30)\n"
    )
    r = Runner(argv=[sys.executable, "-c", prog])
    r.start()
    time.sleep(0.5)  # let the handler install
    r.request_shutdown()
    assert r.wait(timeout=5) == 0


def test_runner_request_restart_sends_sighup():
    # Stand-in for the emulator: exit 0 when SIGHUP arrives (the harness's clean-restart signal).
    prog = (
        "import signal, sys, time\n"
        "signal.signal(signal.SIGHUP, lambda *a: sys.exit(0))\n"
        "time.sleep(30)\n"
    )
    r = Runner(argv=[sys.executable, "-c", prog])
    r.start()
    time.sleep(0.5)  # let the handler install
    r.request_restart()
    assert r.wait(timeout=5) == 0


def test_runner_force_kill_on_timeout_is_failure():
    prog = "import time; time.sleep(30)"
    r = Runner(argv=[sys.executable, "-c", prog])
    r.start()
    code = r.wait(timeout=1)  # should time out
    assert code is None  # None == timed out / had to be killed
    r.terminate()
    assert r.was_killed is True


def test_runner_terminate_sends_sigterm_before_escalating():
    prog = (
        "import signal, sys, time\n"
        "signal.signal(signal.SIGTERM, lambda *a: sys.exit(23))\n"
        "time.sleep(30)\n"
    )
    r = Runner(argv=[sys.executable, "-c", prog])
    r.start()
    time.sleep(0.5)
    r.terminate()
    assert r.was_killed is True
    assert r._proc is not None and r._proc.returncode == 23


# --- window title (#849) ---------------------------------------------------------------
# An e2e boot used to be indistinguishable on screen from a slot boot or the user's own
# instance. That is not only cosmetic: the reap tooling must never touch an e2e run (it holds
# no slot lease), so "which window is the e2e one?" is a question with consequences.

def test_runner_titles_the_window_with_the_launching_script(monkeypatch):
    monkeypatch.delenv("NS_WINDOW_TITLE", raising=False)
    monkeypatch.setattr(sys, "argv", ["/x/y/run_smoke.py"])
    env = runner_mod.window_title_env(["/path/SheepShaver", "--config", "p"], None)
    assert env["NS_WINDOW_TITLE"] == "e2e · #? · run_smoke"


def test_runner_title_names_the_binarys_branch_and_issue(monkeypatch, tmp_path):
    # Same shape as a slot window, so a mixed screen traces back to the worktree behind each.
    monkeypatch.delenv("NS_WINDOW_TITLE", raising=False)
    monkeypatch.setattr(sys, "argv", ["/x/y/run_smoke.py"])
    git = ["git", "-C", str(tmp_path), "-c", "user.name=t", "-c", "user.email=t@t"]
    subprocess.run([*git, "init", "-q", "-b", "fix/1937-blockmove"], check=True, timeout=30)
    subprocess.run([*git, "commit", "-q", "--allow-empty", "-m", "x"], check=True, timeout=30)
    env = runner_mod.window_title_env([str(tmp_path / "SheepShaver")], None)
    assert env["NS_WINDOW_TITLE"] == "e2e · #1937 · fix/1937-blockmove · run_smoke"


def test_issue_ref_ignores_versions_dates_and_timeouts():
    # Same cases as test_window_title: bare numbers in names are Mac OS versions, dates and
    # timeouts far more often than issues, so only explicit markers count outside a branch.
    for name in ("run_qemu_922_visual_route", "newworld-native-atapi-921", "copland-753-boot",
                 "x-2026-09-29", "heavy-finder-v0227-vmon"):
        assert runner_mod._issue_ref(name) is None, name
    assert runner_mod._issue_ref("i2043-wdef") == "#2043"
    assert runner_mod._issue_ref("pr2200") == "#2200"
    assert runner_mod._issue_ref("fix/904-input", branch=True) == "#904"
    assert runner_mod._issue_ref("qemu-922-visual", branch=True) is None
    assert runner_mod._issue_ref("bench/base-fixture-20260925", branch=True) is None


def test_runner_title_ignores_a_callers_git_dir(monkeypatch, tmp_path):
    # A launch from inside a git hook exports GIT_DIR, which overrides `git -C`.
    other = tmp_path / "other"
    other.mkdir()
    git = ["git", "-C", str(other), "-c", "user.name=t", "-c", "user.email=t@t"]
    subprocess.run([*git, "init", "-q", "-b", "fix/1111-elsewhere"], check=True, timeout=30)
    subprocess.run([*git, "commit", "-q", "--allow-empty", "-m", "x"], check=True, timeout=30)
    monkeypatch.delenv("NS_WINDOW_TITLE", raising=False)
    monkeypatch.setenv("GIT_DIR", str(other / ".git"))
    monkeypatch.setattr(sys, "argv", ["/x/y/run_smoke.py"])
    env = runner_mod.window_title_env([str(tmp_path / "SheepShaver")], None)
    assert env["NS_WINDOW_TITLE"] == "e2e · #? · run_smoke"


def test_runner_never_overrides_an_explicit_title(monkeypatch):
    monkeypatch.delenv("NS_WINDOW_TITLE", raising=False)
    env = runner_mod.window_title_env(["/path/SheepShaver"], {"NS_WINDOW_TITLE": "mine"})
    assert env["NS_WINDOW_TITLE"] == "mine"


def test_runner_defers_to_an_inherited_title(monkeypatch):
    monkeypatch.setenv("NS_WINDOW_TITLE", "from-the-operator")
    assert runner_mod.window_title_env(["/path/SheepShaver"], None) is None


def test_runner_leaves_slot_wrapper_launches_alone(monkeypatch):
    # ss-slot-boot.sh derives its own title from --label and stamps the slot number on it.
    # Injecting here would inherit into the wrapper and outrank that.
    monkeypatch.delenv("NS_WINDOW_TITLE", raising=False)
    monkeypatch.setattr(sys, "argv", ["/x/y/run_newworld.py"])
    argv = ["/repo/SheepShaver/tools/ss-slot-boot.sh", "--label", "heavy"]
    assert runner_mod.window_title_env(argv, None) is None


def test_runner_preserves_a_caller_supplied_env_otherwise(monkeypatch):
    monkeypatch.delenv("NS_WINDOW_TITLE", raising=False)
    monkeypatch.setattr(sys, "argv", ["/x/y/run_benchmark.py"])
    env = runner_mod.window_title_env(["/path/SheepShaver"], {"NS_E2E_MEDIUM": "disk"})
    assert env["NS_E2E_MEDIUM"] == "disk"
    assert env["NS_WINDOW_TITLE"] == "e2e · #? · run_benchmark"


def test_runner_wires_the_title_into_the_launched_process(monkeypatch):
    # The helper is only useful if Runner actually applies it to the child env.
    monkeypatch.delenv("NS_WINDOW_TITLE", raising=False)
    monkeypatch.delenv("NS_THREAD_QOS", raising=False)
    monkeypatch.setattr(sys, "argv", ["/x/y/run_smoke.py"])
    r = Runner(argv=["/path/SheepShaver", "--config", "p"])
    assert r.env is not None and r.env["NS_WINDOW_TITLE"] == "e2e · #? · run_smoke"
    assert r.env["NS_THREAD_QOS"] == "interactive"


def test_runner_preserves_explicit_thread_qos_and_skips_slot_wrapper(monkeypatch):
    monkeypatch.delenv("NS_WINDOW_TITLE", raising=False)
    monkeypatch.setenv("NS_THREAD_QOS", "off")
    r_amb = Runner(argv=["/path/SheepShaver", "--config", "p"])
    assert r_amb.env is not None and r_amb.env["NS_THREAD_QOS"] == "off"

    r_explicit = Runner(argv=["/path/SheepShaver", "--config", "p"],
                        env={"NS_THREAD_QOS": "observe"})
    assert r_explicit.env is not None and r_explicit.env["NS_THREAD_QOS"] == "observe"

    monkeypatch.delenv("NS_THREAD_QOS", raising=False)
    assert runner_mod.thread_qos_env(
        ["/repo/SheepShaver/tools/ss-slot-boot.sh", "--label", "heavy"], None) is None


def test_bounded_log_keeps_small_logs_whole(tmp_path):
    out = tmp_path / "r" / "emulator.log"
    kept = runner_mod.write_bounded_log("[GCLK] ARMED mode=cpu\nPASS\n", out, max_bytes=1024)
    assert kept["truncated"] is False and kept["bytes_kept"] == kept["bytes_total"]
    assert out.read_text() == "[GCLK] ARMED mode=cpu\nPASS\n"
    assert runner_mod.TRUNCATION_MARKER not in out.read_text()


def test_bounded_log_keeps_head_and_tail_receipts_and_names_the_cut(tmp_path):
    # #1938: arming receipts are at the head, exit receipts at the tail; the middle is dropped.
    lines = ["[GCLK] ARMED mode=clamp\n"] + [f"noise {i:06d}\n" for i in range(5000)] + \
            ["[TICK-HEALTH] domain=host clock=clamp late_max_us=1\n"]
    text = "".join(lines)
    out = tmp_path / "emulator.log"
    kept = runner_mod.write_bounded_log(text, out, max_bytes=4096)
    body = out.read_text()
    assert kept["truncated"] is True and kept["bytes_total"] == len(text.encode())
    assert body.startswith("[GCLK] ARMED mode=clamp\n")
    assert body.endswith("[TICK-HEALTH] domain=host clock=clamp late_max_us=1\n")
    assert body.count(runner_mod.TRUNCATION_MARKER) == 1
    assert len(body.encode()) < 4096 + 200
    # Cut at line boundaries: every retained line is whole.
    for line in body.splitlines():
        assert line.startswith(("[GCLK]", "noise ", "[TICK-HEALTH]", runner_mod.TRUNCATION_MARKER))
        if line.startswith("noise "):
            assert len(line) == len("noise 000000")


def test_runner_save_log_writes_the_captured_log(tmp_path):
    r = Runner(argv=[sys.executable, "-c", "print('[AUDIO] underruns=0 refills=1')"])
    r.start()
    assert r.wait(timeout=10) == 0
    r._reader.join(timeout=5)
    kept = r.save_log(tmp_path / "emulator.log")
    assert kept["truncated"] is False
    assert "[AUDIO] underruns=0" in (tmp_path / "emulator.log").read_text()


def _pid_alive(pid: int) -> bool:
    try:
        os.kill(pid, 0)
        return True
    except ProcessLookupError:
        return False


def _read_pid_file(path, timeout=30.0):
    """Wait for the child's PID: the file exists, empty, before its content is written."""
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        text = path.read_text() if path.exists() else ""
        if text:
            return int(text)
        time.sleep(0.05)
    raise AssertionError(f"no PID in {path} after {timeout}s")


def test_runner_terminate_reaps_process_group_grandchild(tmp_path):
    grandchild_pid_file = tmp_path / "grandchild.pid"
    prog = (
        "import pathlib, subprocess, sys, time\n"
        f"gc = subprocess.Popen([sys.executable, '-c', 'import time; time.sleep(30)'])\n"
        f"pathlib.Path({str(grandchild_pid_file)!r}).write_text(str(gc.pid))\n"
        "time.sleep(30)\n"
    )
    r = Runner(argv=[sys.executable, "-c", prog])
    r.start()
    gc_pid = _read_pid_file(grandchild_pid_file)
    assert r._pgid == r._proc.pid
    assert _pid_alive(gc_pid)
    r.terminate()
    deadline = time.monotonic() + 2.0
    while _pid_alive(gc_pid) and time.monotonic() < deadline:
        time.sleep(0.05)
    assert not _pid_alive(gc_pid)


def test_runner_context_manager_cleans_up_group_on_exception(tmp_path):
    grandchild_pid_file = tmp_path / "grandchild.pid"
    prog = (
        "import pathlib, subprocess, sys, time\n"
        f"gc = subprocess.Popen([sys.executable, '-c', 'import time; time.sleep(30)'])\n"
        f"pathlib.Path({str(grandchild_pid_file)!r}).write_text(str(gc.pid))\n"
        "time.sleep(30)\n"
    )
    gc_pid = None
    try:
        with Runner(argv=[sys.executable, "-c", prog]) as r:
            r.start()
            gc_pid = _read_pid_file(grandchild_pid_file)
            raise RuntimeError("abort mid-run")
    except RuntimeError:
        pass
    assert gc_pid is not None
    deadline = time.monotonic() + 2.0
    while _pid_alive(gc_pid) and time.monotonic() < deadline:
        time.sleep(0.05)
    assert not _pid_alive(gc_pid)


def test_runner_inherits_env_with_console_owner_when_window_title_inherited(monkeypatch):
    monkeypatch.delenv("NS_E2E_CONSOLE_TRANSPORT", raising=False)
    monkeypatch.setenv("NS_WINDOW_TITLE", "from-the-operator")
    r = Runner(argv=["/path/SheepShaver"])
    assert r.env is not None
    assert r.env["NS_WINDOW_TITLE"] == "from-the-operator"
    assert r.env["NS_CONSOLE_MANAGED"] == "1"
    assert r.env["NS_CONSOLE_OWNER_PID"] == str(os.getpid())


def test_scenario_benchmark_and_workload_attach_shm_console_without_vncdotool(tmp_path, monkeypatch):
    from sse2e import scenario as scenario_mod

    monkeypatch.delenv("NS_E2E_CONSOLE_TRANSPORT", raising=False)
    monkeypatch.setattr(scenario_mod, "_await_boot_ready", lambda *_a, **_k: object())
    monkeypatch.setattr(scenario_mod, "_await_ready", lambda *_a, **_k: True)
    monkeypatch.setattr(scenario_mod, "_await_app", lambda *_a, **_k: True)
    monkeypatch.setattr(scenario_mod.time, "sleep", lambda _s: None)

    attached = []

    class FakeConsole:
        def __init__(self, name):
            self.name = name
            self.closed = False

        def key(self, *_a, **_k):
            pass

        def click(self, *_a, **_k):
            pass

        def type_text(self, *_a, **_k):
            pass

        def capture(self, path):
            Path(path).write_bytes(b"png")

        def close(self):
            self.closed = True

    class FakeRunner:
        def __init__(self, argv, env=None):
            self.argv = argv
            self.env = env
            self.started = False
            self.terminated = False

        def start(self):
            self.started = True

        def attach_console(self, *, timeout=15.0, legacy_port=None):
            c = FakeConsole(f"shm:{legacy_port}:{timeout}")
            attached.append(c)
            return c

        def log_text(self):
            return "[APP] frontApp='Finder' title='E2E'\nShutdown complete.\nPPC-JIT-A64: session finished\n"

        def request_shutdown(self):
            pass

        def wait(self, _timeout):
            return 0

        def terminate(self):
            self.terminated = True

    monkeypatch.setattr(scenario_mod, "Runner", FakeRunner)
    monkeypatch.setattr(scenario_mod, "_drive_until", lambda *_a, **_k: 0.1)
    monkeypatch.setattr(scenario_mod, "_await_since", lambda *_a, **_k: 1.0)
    monkeypatch.setattr(scenario_mod.uidump, "snapshot",
                        lambda *_a, **_k: type("S", (), {"front_dialog": lambda self: None,
                                                         "front_window": lambda self: None})())
    monkeypatch.setattr(scenario_mod, "_save_text_report", lambda *_a, **_k: True)
    monkeypatch.setattr(scenario_mod, "_quit_to_finder", lambda *_a, **_k: True)
    monkeypatch.setattr(scenario_mod, "_request_and_await_shutdown",
                        lambda *_a, **_k: type("W", (), {"exit_code": 0})())
    monkeypatch.setattr(scenario_mod.guest_clock, "qualify",
                        lambda *_a, **_k: type("C", (), {"to_dict": lambda self: {"valid": True}})())
    monkeypatch.setattr(scenario_mod.drive, "clean_shutdown", lambda *_a, **_k: True)
    monkeypatch.setattr(scenario_mod.drive, "reactor_shutdown", lambda: None)

    (tmp_path / "bench").mkdir()
    bench = scenario_mod.run_benchmark(
        emulator="/bin/true", prefs="/tmp/prefs", vncport=0, artifact_dir=tmp_path / "bench"
    )
    assert bench.ok is True
    assert len(attached) == 1 and attached[0].closed is True

    monkeypatch.setattr(FakeRunner, "is_running", lambda self: True, raising=False)
    monkeypatch.setattr(scenario_mod.finder, "close_to_desktop", lambda ui: None)
    monkeypatch.setattr(scenario_mod.finder, "open_volume", lambda ui, title, **kw: None)
    monkeypatch.setattr(scenario_mod.finder, "dispatch_open", lambda ui, name, **kw: kw["cursor"]())
    monkeypatch.setattr(scenario_mod.imagecmp, "phash_masked", lambda _p: 0)
    monkeypatch.setattr(scenario_mod.imagecmp, "region_phash", lambda _p: 0)
    monkeypatch.setattr(scenario_mod, "_await_launch", lambda *_a, **_k: (1.0, None))
    monkeypatch.setattr(scenario_mod, "_await_render_stable", lambda *_a, **_k: (1.0, True))
    monkeypatch.setattr(scenario_mod, "_quit_workload", lambda *_a, **_k: None)

    (tmp_path / "wl").mkdir()
    spec = scenario_mod.WorkloadSpec(name="demo", volume="E2E", app="Demo")
    wl = scenario_mod.run_workload(
        emulator="/bin/true", prefs="/tmp/prefs", vncport=0, spec=spec,
        artifact_dir=tmp_path / "wl",
    )
    assert wl.ok is True
    assert len(attached) == 2 and attached[1].closed is True
