"""The ATI diagnostic may dirty its copy, never its caller's image or run."""
from pathlib import Path
import io
import stat
import subprocess
from types import SimpleNamespace

import pytest
import run_ati_video as ati


@pytest.fixture(autouse=True)
def media_roots(tmp_path, monkeypatch):
    mkdtemp = ati.tempfile.mkdtemp
    monkeypatch.setattr(ati.tempfile, "mkdtemp", lambda **kw: mkdtemp(dir=tmp_path, **kw))


def test_readonly_seed_produces_distinct_writable_copies(tmp_path):
    seed = tmp_path / "seed.dsk"
    seed.write_bytes(b"original guest volume")
    seed.chmod(0o444)
    first = ati.private_system_copy(seed)
    second = ati.private_system_copy(seed)
    assert first != second
    first.write_bytes(b"guest left this volume dirty")
    assert seed.read_bytes() == second.read_bytes() == b"original guest volume"
    assert stat.S_IMODE(seed.stat().st_mode) == 0o444
    assert first.stat().st_mode & stat.S_IWUSR


def test_alias_is_refused_before_source_permissions_change(tmp_path, monkeypatch):
    seed = tmp_path / "seed.dsk"
    seed.write_bytes(b"protected")
    seed.chmod(0o444)
    monkeypatch.setattr(ati, "copy_pristine", lambda source, _: source)
    with pytest.raises(ValueError, match="aliases"):
        ati.private_system_copy(seed)
    assert stat.S_IMODE(seed.stat().st_mode) == 0o444
    assert seed.read_bytes() == b"protected"


def test_foreign_copy_path_cannot_be_made_writable(tmp_path, monkeypatch):
    seed = tmp_path / "seed.dsk"
    seed.write_bytes(b"source")
    foreign = tmp_path / "foreign.dsk"
    foreign.write_bytes(b"another owner's media")
    foreign.chmod(0o444)
    monkeypatch.setattr(ati, "copy_pristine", lambda *_: foreign)
    with pytest.raises(ValueError, match="owned media"):
        ati.private_system_copy(seed)
    assert stat.S_IMODE(foreign.stat().st_mode) == 0o444


PRODUCT_VM = (
    "[VM-STATE] policy=guest-controlled source=default(scope=exact-v02.28/coherent/256MiB) "
    "(#1897, #3451)\n"
    "[VM-STATE] state=guest-controlled source=default(scope=exact-v02.28/coherent/256MiB) "
    "(#1897)\n"
)


def fake_run(tmp_path, monkeypatch, *, refuse_actions=False, exit_actions=False, vm_log=PRODUCT_VM):
    monkeypatch.delenv("NS_M18_GUEST_VM_OFF", raising=False)
    source = tmp_path / "supplied.dsk"
    source.write_bytes(b"original source")
    owned = tmp_path / "owned-slot"
    owned.mkdir()
    (owned / "prefs").write_text("screen win/640/480\nvncport 5998\n")
    text = ("[READY] desktop settled frontApp='Finder' menubar=20 modal=0\n"
            "[ATI-RAGE128PS-SPIKE] identity only: authored ATY,Rage128Ps no user NDRV\n"
            "launches=1 gart_fail=0 malformed=0\n"
            "cursor={w4@264:1,w2@264:0,w2@266:0,other:0}\n[DUMP-DONE]\n")
    text += "".join(f"[SDL-CURSOR] test -> {x},{x} delta=1\n" for x in range(0, 400, 50))
    (owned / "boot.log").write_text(vm_log + text)
    state = {"input": [], "bound": [], "system": None}
    real_popen = subprocess.Popen

    class Proc:
        pid = 123456
        returncode = None
        # These plausible foreign launch lines must never choose our run or port.
        stdout = io.StringIO("assigned per-slot port 5999\nlaunching fake → /foreign/boot.log\n")
        def poll(self):
            return self.returncode
        def wait(self, timeout):
            self.returncode = 0
            return 0

    def popen(command, *args, **kwargs):
        if command[0] != str(ati.SHEEP):
            return real_popen(command, *args, **kwargs)
        private = Path(command[command.index("--system") + 1])
        assert private.read_bytes() == b"original source"
        private.write_bytes(b"guest writes to its supplied system disk")
        state["system"] = private
        state["label"] = command[command.index("--label") + 1]
        return Proc()

    identity = SimpleNamespace(run_dir=owned, emulator_pid=654321,
                               to_dict=lambda: {"rundir": str(owned), "emu_pid": 654321})
    def bind(proc, **kwargs):
        state["bound"].append(kwargs)
        assert kwargs["expected_label"] == state["label"]
        assert kwargs["expected_binary"] == (ati.SHEEPSHAVER / "src/Unix/SheepShaver").resolve()
        return identity

    class Guard:
        def __init__(self, identity, *args):
            self.identity = identity
        def read_text(self, path, **kwargs):
            assert path.parent == owned
            return path.read_text()
        def action(self, callback, **kwargs):
            if exit_actions:
                raise ati.LifecycleLeaseExited("guest exited")
            if refuse_actions:
                raise ati.LifecycleLeaseError("successor lease")
            return callback()

    def sweep(port, width, height, guard, **_kw):
        guard.action(lambda: state["input"].append((port, width, height)))
        return {"x": (0, 639), "y": (0, 479), "events": 8, "button_transitions": 2}

    native = SimpleNamespace(mode="off", env=[], trailing=(), pass_fds=(), record=lambda: {"mode": "off"})
    monkeypatch.setattr(ati.native_nvram, "launch_inputs", lambda _: native)
    monkeypatch.setattr(ati.native_nvram, "witness", lambda *args: {"ok": True})
    monkeypatch.setattr(ati.subprocess, "Popen", popen)
    monkeypatch.setattr(ati, "wait_for_lifecycle_lease", bind)
    monkeypatch.setattr(ati, "LifecycleLeaseGuard", Guard)
    monkeypatch.setattr(ati, "sweep_pointer", sweep)
    monkeypatch.setattr(ati.time, "sleep", lambda _: None)
    monkeypatch.setattr("sys.argv", ["run_ati_video.py", "--system", str(source), "--native-nvram", "off"])
    return source, state


def test_main_handoff_is_private_and_ignores_foreign_stdout(tmp_path, monkeypatch):
    source, state = fake_run(tmp_path, monkeypatch)
    assert ati.main() == 0
    assert source.read_bytes() == b"original source"
    assert state["system"] != source
    assert state["system"].read_bytes() == b"guest writes to its supplied system disk"
    assert state["input"] == [(5998, 640, 480)]
    assert len(state["bound"]) == 1


def test_foreign_vm_receipts_cannot_qualify_display(tmp_path, monkeypatch, capsys):
    fake_run(tmp_path, monkeypatch, vm_log="")
    (tmp_path / "boot.log").write_text(PRODUCT_VM)
    assert ati.main() == 1
    assert "missing [VM-STATE] policy=" in capsys.readouterr().out


def test_replaced_lease_refuses_input(tmp_path, monkeypatch):
    source, state = fake_run(tmp_path, monkeypatch, refuse_actions=True)
    assert ati.main() == 4
    assert state["input"] == []
    assert source.read_bytes() == b"original source"


def test_early_owned_guest_exit_is_a_failure(tmp_path, monkeypatch, capsys):
    source, state = fake_run(tmp_path, monkeypatch, exit_actions=True, vm_log="")
    assert ati.main() == 1
    output = capsys.readouterr().out
    assert "guest exited before ATI observation completed" in output
    assert "missing [VM-STATE]" not in output
    assert state["input"] == []
    assert source.read_bytes() == b"original source"


def test_copy_failure_cannot_launch(tmp_path, monkeypatch):
    source, state = fake_run(tmp_path, monkeypatch)
    def broken(*args):
        raise OSError("copy failed")
    monkeypatch.setattr(ati, "copy_pristine", broken)
    assert ati.main() == 4
    assert state["system"] is None
    assert source.read_bytes() == b"original source"


@pytest.mark.parametrize("refuse_at,moves", [(1, 0), (4, 2)])
def test_real_sweep_stops_at_lease_refusal(tmp_path, monkeypatch, refuse_at, moves):
    from sse2e import vnc
    packets = []
    closed = []
    class Client:
        def mouseDown(self, button):
            packets.append(("down", button))
        def mouseUp(self, button):
            packets.append(("up", button))
    class Vnc:
        _client = Client()
        def __init__(self, port):
            packets.append(("connect", port))
        def move(self, x, y, **kwargs):
            packets.append(("move", x, y))
        def close(self):
            closed.append(True)
    class Guard:
        calls = 0
        def action(self, callback):
            self.calls += 1
            if self.calls >= refuse_at:
                raise ati.LifecycleLeaseError("successor lease")
            return callback()
    monkeypatch.setattr(vnc, "Vnc", Vnc)
    with pytest.raises(ati.LifecycleLeaseError):
        ati.sweep_pointer(5998, 640, 480, Guard(), passes=1)
    assert len([p for p in packets if p[0] == "move"]) == moves
    assert closed == ([] if refuse_at == 1 else [True])


def test_sweep_pointer_drives_rpc_console_buttons_without_vnc_client(tmp_path, monkeypatch):
    from sse2e import session
    events = []
    closed = []

    class RpcStub:
        def move(self, x, y, **kwargs):
            events.append(("move", x, y))

        def mouse_down(self, button=1):
            events.append(("down", button))

        def mouse_up(self, button=1):
            events.append(("up", button))

        def close(self):
            closed.append(True)

    class Guard:
        identity = SimpleNamespace(emulator_pid=4242)

        def action(self, callback):
            return callback()

    monkeypatch.setattr(
        session,
        "open_console_for_log",
        lambda log, expected_peer_pid, legacy_port: RpcStub(),
    )
    out = ati.sweep_pointer(5998, 640, 480, Guard(), passes=1, boot_log=tmp_path / "boot.log")
    btn_events = [e for e in events if e[0] in ("down", "up")]
    assert out["button_transitions"] > 0
    assert len(btn_events) == out["button_transitions"]
    assert btn_events.count(("down", 1)) == btn_events.count(("up", 1))
    assert btn_events[-1] == ("up", 1)
    assert closed == [True]


def test_old_finder_event_does_not_authorize_sweep(monkeypatch):
    texts = iter(["[APP] frontApp='Finder' modal=0\n",
                  "[BOOT] idle frontApp='Finder' modal=0\n",
                  "[READY] desktop settled frontApp='Finder' menubar=20 modal=0\n"])
    reads = []
    class Guard:
        identity = SimpleNamespace(run_dir=Path("/owned"))
        def read_text(self, path):
            assert path == Path("/owned/boot.log")
            reads.append(path)
            return next(texts)
    monkeypatch.setattr(ati.time, "sleep", lambda _: None)
    assert ati.wait_for_desktop(Guard(), 1)
    assert len(reads) == 3
