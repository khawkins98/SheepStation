"""Offline tests for run_g96_1_two_macs.py. No guest, ROM or disk is needed."""
from __future__ import annotations

from dataclasses import replace
import json
from pathlib import Path
import shutil
import struct
import subprocess
import threading

import pytest

import run_g96_1_two_macs as two


def _plans(tmp_path: Path) -> tuple[Path, two.MacPlan, two.MacPlan]:
    source = tmp_path / "source.dsk"
    source.write_bytes(b"\0" * 1024)
    plans = []
    for name in ("A", "B"):
        home = tmp_path / name
        home.mkdir()
        (home / "system.dsk").write_bytes(b"\0" * 1024)
        plans.append(two.MacPlan(name, home / "system.dsk", home / "rpc" / "endpoint", home / "ui"))
    return source, plans[0], plans[1]


def test_separate_macs_are_accepted(tmp_path: Path) -> None:
    source, a, b = _plans(tmp_path)
    assert two.check_plan(source, (a, b))["macs"] == ["A", "B"]


def test_every_negative_control_is_refused_for_its_own_reason(tmp_path: Path) -> None:
    out = two.run_controls(tmp_path / "controls")
    assert out["accepted"] == ["A", "B"]
    assert len(out["refused"]) == 7
    # A shared cause would mean most of the controls never reached the rule they name.
    assert len(set(out["refused"].values())) == 7


def test_a_control_refused_for_another_reason_does_not_count(
        tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    def always(*_args):
        raise two.IsolationRefused("unrelated")
    monkeypatch.setattr(two, "check_plan", always)
    with pytest.raises(RuntimeError, match="refused for another reason"):
        two.run_controls(tmp_path / "controls")


def test_a_plan_check_that_accepts_everything_fails_the_controls(
        tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.setattr(two, "check_plan", lambda *_args: {"macs": []})
    with pytest.raises(RuntimeError, match="negative control failed"):
        two.run_controls(tmp_path / "controls")


def _live(name: str, n: int) -> two.LiveMac:
    root = f"/slots/{n}"
    return two.LiveMac(name, 100 + n, 200 + n, f"{root}/lease", f"{root}/run", f"{root}/run",
                       f"{root}/run/prefs", f"{root}/run/.sheepshaver_nvram", f"/work/{name}.dsk",
                       (1, 50 + n), f"/work/{name}/endpoint", f"/sock/{n}", 100 + n)


def test_live_guests_must_differ_in_every_private_fact() -> None:
    a, b = _live("A", 1), _live("B", 2)
    assert two.check_live((a, b))["peer_pids_match_leases"] is True
    for field in ("lease", "rundir", "home", "prefs", "nvram", "image", "image_id", "discovery",
                  "socket"):
        with pytest.raises(two.IsolationRefused, match=f"share {field}"):
            two.check_live((a, replace(b, **{field: getattr(a, field)})))
    with pytest.raises(two.IsolationRefused, match="missing prefs"):
        two.check_live((a, replace(b, prefs="")))


def test_an_endpoint_owned_by_the_other_guest_is_refused() -> None:
    a, b = _live("A", 1), _live("B", 2)
    with pytest.raises(two.IsolationRefused, match="belongs to pid 102, lease says 101"):
        two.check_live((replace(a, peer_pid=b.emu_pid), b))


WATCH = "[CLASSIC-WATCH] hanging=1 reason=masked_dec_10s pc=0x01 msr=0x02\n"


MENU = {"control_changed": True, "hung_changed": False}


def _samples(n: int, *, dec_step: int = 0, ee: bool = False, cpu: float = 1.0,
             tick_step: int = 60) -> list[two.HangSample]:
    return [two.HangSample(float(i), "CAPTURED", 0x1000, ee, 900 + i * dec_step, 1000 + i,
                           500 + i * tick_step, i * cpu) for i in range(n)]


CONTROL = _samples(3, dec_step=150, ee=True)


def test_a_masked_spinning_guest_is_hung_even_though_ticks_advance() -> None:
    out = two.assess_hang(CONTROL, _samples(12), WATCH, MENU)
    assert (out["verdict"], out["reasons"]) == ("HUNG", [])
    # The host thread keeps writing $016A in a dead guest, so a moving counter proves no life.
    assert out["ticks_not_a_witness"] == [500, 500 + 11 * 60]


@pytest.mark.parametrize("window, log, menu, reason", [
    (_samples(12, dec_step=150), WATCH, MENU, "took a timer interrupt"),
    (_samples(12, ee=True), WATCH, MENU, "interrupts were enabled"),
    (_samples(12, cpu=0.0), WATCH, MENU, "of a core"),
    (_samples(12), "", MENU, "no standing"),
    (_samples(12), WATCH + "[CLASSIC-WATCH] hanging=0 cleared reason=dec\n", MENU, "no standing"),
    (_samples(12), WATCH, {"control_changed": True, "hung_changed": True}, "menu press"),
    (_samples(12), WATCH, {"control_changed": True}, "menu press"),
])
def test_one_healthy_sign_is_enough_to_refuse_hung(window, log, menu, reason) -> None:
    out = two.assess_hang(CONTROL, window, log, menu)
    assert out["verdict"] == "NOT_HUNG"
    assert any(reason in r for r in out["reasons"])


def test_missing_evidence_is_unmeasured_not_hung() -> None:
    lost = _samples(12)
    lost[5] = replace(lost[5], status="UNAVAILABLE", dec=None)
    stopped_printer = [replace(s, clock_us=1000) for s in _samples(12)]
    for control, window, menu in (
            (_samples(3), _samples(12), MENU), ([], _samples(12), MENU), (CONTROL, lost, MENU),
            (CONTROL, [], MENU), (CONTROL, _samples(5), MENU), (CONTROL, stopped_printer, MENU),
            (CONTROL, _samples(12), {"control_changed": False, "hung_changed": False})):
        assert two.assess_hang(control, window, WATCH, menu)["verdict"] == "UNMEASURED"


def test_a_stopped_guest_is_never_a_clean_shutdown() -> None:
    for verdict in ("HUNG", "NOT_HUNG", "UNMEASURED"):
        for code in (None, 0, 143):
            for signals in ((), ("SIGTERM",), ("SIGTERM", "SIGKILL")):
                for powerdown in (False, True):
                    out = two.classify_stopped(hang_verdict=verdict, exit_code=code,
                                               signals=signals, powerdown=powerdown)
                    assert out["clean_shutdown"] is False
                    assert out["expected"] == (verdict == "HUNG" and code is not None
                                               and bool(signals) and not powerdown)


def test_progress_must_fall_inside_a_gap_free_hang_window() -> None:
    hang = _samples(30)
    good = [{"step": "typed", "t": 5.0}, {"step": "saved", "t": 20.0}]
    assert two.progress_inside_hang(good, hang)["inside"] is True
    late = two.progress_inside_hang([*good, {"step": "shut down", "t": 31.0}], hang)
    assert (late["inside"], late["outside"]) == (False, ["shut down"])
    assert two.progress_inside_hang(good, hang[:3] + hang[20:])["inside"] is False
    assert two.progress_inside_hang([], hang)["inside"] is False


def _fork(types: list[tuple[bytes, list[int]]]) -> bytes:
    """A resource fork holding empty resources, laid out by the published format."""
    refs_at = 2 + 8 * len(types)
    table, refs = struct.pack(">H", len(types) - 1), b""
    for rtype, ids in types:
        table += struct.pack(">4sHH", rtype, len(ids) - 1, refs_at + len(refs))
        refs += b"".join(struct.pack(">hHII", i, 0xFFFF, 0, 0) for i in ids)
    body = table + refs
    fork_map = b"\0" * 24 + struct.pack(">HH", 28, 28 + len(body)) + body
    return struct.pack(">4I", 256, 260, 4, len(fork_map)) + b"\0" * 240 + b"\0" * 4 + fork_map


def test_resource_map_reads_types_and_ids() -> None:
    assert two.resource_map(_fork([(b"styl", [128]), (b"vers", [1, 2])])) == {
        "styl": [128], "vers": [1, 2]}
    assert two.resource_map(b"") == {}
    with pytest.raises(ValueError):
        two.resource_map(b"\0" * 8)
    with pytest.raises(ValueError):
        two.resource_map(struct.pack(">4I", 256, 9000, 0, 50) + b"\0" * 300)


def _item(path: str, size: int) -> dict:
    return {"path": path, "dataFork": {"size": size, "extents": [[1, 1]]}, "resourceFork": None}


def test_catalog_changes_by_path() -> None:
    out = two.catalog_changes([_item("/a", 1), _item("/b", 1), _item("/c", 1)],
                              [_item("/a", 1), _item("/b", 2), _item("/d", 1)])
    assert out == {"added": ["/d"], "removed": ["/c"], "changed": ["/b"]}


def test_launch_env_keeps_values_with_spaces() -> None:
    text = "slot=3\nenv=HOME=/tmp/run NS_ROM=/x/Mac OS ROM.rom NS_M18_DISK_ISO=/w/a.dsk\nargs=\n"
    assert two.launch_env(text) == {"HOME": "/tmp/run", "NS_ROM": "/x/Mac OS ROM.rom",
                                    "NS_M18_DISK_ISO": "/w/a.dsk"}
    assert two.launch_env("slot=3\n") == {}


def test_the_probe_patch_still_matches_the_checked_in_source() -> None:
    import run_g93_4_watchdog_spike as watchdog
    source = (watchdog.PROBE_SRC_DIR / "watchdog_probe.c").read_text(encoding="utf-8")
    patched = two.patch_probe_source(source)
    assert two.PROBE_LONG_CALL in patched and two.PROBE_STOCK_CALL not in patched
    with pytest.raises(two.Unmeasured):
        two.patch_probe_source(patched)


def test_apfs_and_lock_instruments_read_a_plain_file(tmp_path: Path) -> None:
    if two.sys.platform != "darwin":
        pytest.skip("macOS instruments")
    path = tmp_path / "x"
    path.write_bytes(b"ab" * 100_000)
    assert two.apfs_private_bytes(path) >= 200_000
    assert two.count_bytes(path, b"ba") == 99_999
    assert two.image_lock_held(path) is False
    with path.open("rb") as holder:
        two.fcntl.flock(holder, two.fcntl.LOCK_EX)
        assert two.image_lock_held(path) is True


# --------------------------------------------------------------------------- the live run, simulated
#
# run_live and main decide the verdict, so they need tests too. The two Macs below are stand-ins:
# files, pictures and log text that change when the runner acts on them. They say nothing about
# Mac OS or the emulator. They prove that one bad fact reaches the verdict and the exit code.

SAVED = "NSSTSmoke"
FRONT = "[APP] frontApp='{}' modal={} win={} title='{}' ticks=1"
# The same lines, in the same order, as a real boot prints them.
BOOT = ["[VM-STATE] policy=guest-controlled source=default(scope=exact-v02.28/coherent/256MiB) (#1897, #3451)",
        "[ARCHITECTURE] architecture=coherent source=default rom=v02.28 vm=on xlate=requested -- Coherent Memory",
        "[UI-AUTH] AF0-LIVE t_ms=0 phase=0 from=none to=0000",
        "[UI-AUTH] AF0-LIVE t_ms=3348 phase=0 from=0000 to=ffff",
        "[VM-STATE] state=guest-controlled source=default(scope=exact-v02.28/coherent/256MiB) (#1897)",
        "[UI-AUTH] AF0-LIVE t_ms=13947 phase=0 from=ffff to=0000",
        "[SYSV] osVersion=0x0922 (9.2.2)", "[READY] desktop settled"]


class Sim:
    """One simulated run. `faults` names what goes wrong; an empty set is a good run."""

    def __init__(self, faults: set[str]) -> None:
        self.faults, self.now, self.macs, self.sampling = faults, 1000.0, {}, None
        self.a_disk_touched = False

    # time: only the runner's own sleeps and B's work move it
    def monotonic(self) -> float:
        return self.now

    def sleep(self, seconds: float) -> None:
        while seconds > 0:
            self.now += min(1.0, seconds)
            seconds -= 1.0
            if self.sampling:
                self.sampling.take()

    strftime = staticmethod(two.time.strftime)

    def b_works(self) -> None:
        if "A's disk changes at B's first step" in self.faults and not self.a_disk_touched:
            self.a_disk_touched = True
            with self.macs["A"].plan.image.open("ab") as fh:
                fh.write(b"stray write")
        self.sleep(3.0)


class Mac:
    """A stand-in for the guest session, its slot runner and its console in one object."""

    def __init__(self, sim: Sim, plan: two.MacPlan) -> None:
        self.sim, self.plan, self.boot_log = sim, plan, plan.dump_dir.with_name("boot.log")
        self.pid = {"A": 101, "B": 102}[plan.name]
        self.lines, self.hung, self.pressed, self.screen = list(BOOT), False, False, "finder"
        if plan.name == "B" and "B runs another ROM" in sim.faults:
            self.lines = [line.replace("rom=v02.28", "rom=v02.27") for line in BOOT]
        self.runner, self.typed = self, ""

    def log_text(self) -> str:
        return "\n".join(self.lines) + "\n"

    def read_run_file(self, _name: str) -> str:
        return self.log_text()

    def attach_console(self) -> "Mac":
        return self

    def copy_artifacts(self, _to: Path) -> None: ...
    def move(self, *_at, settle: float = 0.0) -> None: ...

    def mouse_down(self) -> None:
        self.pressed = True

    def mouse_up(self) -> None:
        self.pressed = False

    def capture(self, path: str) -> None:
        from PIL import Image
        image = Image.new("RGB", (640, 480), "white")
        if self.pressed and not self.hung:
            image.paste("black", (36, 22, 160, 60))
        image.save(path)
        Path(path).with_suffix(".screen").write_text(self.screen)

    def type_text(self, text: str, delay: float = 0.0) -> None:
        self.sim.b_works()
        self.typed = text


class Sampler:
    """Answers for the Mac whose PID it was given, as the real one does."""

    def __init__(self, sim: Sim, pid: int) -> None:
        self.sim, self.mac = sim, next(m for m in sim.macs.values() if m.pid == pid)
        self.samples: list[two.HangSample] = []
        self.error: str | None = None

    def take(self) -> None:
        t, hung = self.sim.now, self.mac.hung
        if "A recovers while B saves" in self.sim.faults and self.sim.macs["B"].screen != "finder":
            hung = False
        self.samples.append(two.HangSample(t, "CAPTURED", 0x1000, not hung, 900 if hung else int(t * 150),
                                           int(t * 1e6), 0, t))

    def start(self) -> None:
        self.sim.sampling = self

    def stop(self) -> None:
        self.sim.sampling = None
        if "the sampler dies" in self.sim.faults:
            self.error = "RpcError: gone"


def _simulate(tmp_path: Path, monkeypatch: pytest.MonkeyPatch, *faults: str) -> tuple[int, dict]:
    """Run main() against the stand-ins. Returns the exit code and result.json."""
    pytest.importorskip("PIL")
    import types
    import run_apps_922 as apps
    import run_g93_4_watchdog_spike as watchdog
    import run_g93_5_depot_spike as depot
    from sse2e import driver, finder, guards, guest_software_update, ocr, rpc, session

    sim = Sim(set(faults))
    source, probe = tmp_path / "source.dsk", tmp_path / "probe.bin"
    source.write_bytes(b"clean disk")
    probe.write_bytes(b"probe")

    def patch(owner, **names) -> None:
        for name, value in names.items():
            monkeypatch.setattr(owner, name, value)

    def start_mac(plan, _stack, _extra, *, scored):
        assert scored is (plan.name == "B")
        sim.macs[plan.name] = Mac(sim, plan)
        return sim.macs[plan.name], sim.now

    def live_facts(plan, guest):
        n = guest.pid
        return two.LiveMac(plan.name, n, n + 100, f"lease{n}", f"run{n}", f"home{n}", f"prefs{n}", f"nv{n}",
                           str(plan.image), (1, n), str(plan.discovery), f"/sock/{n}", n)

    def hang(_keys, key):
        assert key == two.HANG_KEY
        sim.macs["A"].hung = True
        sim.macs["A"].lines.append(two.HANG_WATCH_MARK)

    def launch_simpletext(guest, *_args, **_kw):
        assert guest is sim.macs["B"]
        sim.b_works()
        guest.screen = "simpletext"
        guest.lines.append(FRONT.format("SimpleText", 0, "0xd", "untitled"))
        return object()

    def save_and_quit(guest, *_args, **_kw):
        sim.b_works()
        text = "something else" if "the file has other text" in sim.faults else guest.typed
        with guest.plan.image.open("ab") as fh:
            fh.write(text.encode())
        if "the text reaches the source disk" in sim.faults:
            source.write_bytes(source.read_bytes() + text.encode())
        guest.lines += [FRONT.format("SimpleText", 1, "0xs", ""), FRONT.format("SimpleText", 0, "0xd", SAVED)]
        if "a second dialog at the same address" in sim.faults:
            guest.lines.append(FRONT.format("SimpleText", 1, "0xs", ""))
        guest.lines.append(FRONT.format("Finder", 0, "0xf", "Applications"))
        guest.screen = "black" if "B's last picture is black" in sim.faults else "finder"

    def shut_down(guest, _console, _snapshot):
        sim.b_works()
        if "a system error at shutdown" in sim.faults:
            guest.lines.append("[UI-AUTH] AF0-LIVE t_ms=9 phase=0 from=0000 to=0002")
        dirty = "B stops without a shutdown" in sim.faults
        if not dirty:
            guest.lines += [session.POWERDOWN_ACK_MARKER, "Shutdown complete.", "PPC-JIT-A64: session 1"]
        return guest.log_text(), {"exit_code": 1 if dirty else 0, "powerdown": not dirty}

    def confirm(frame, _region, text):
        seen = {"finder": f"File Edit View Window Special Help {SAVED}", "black": ""}[
            Path(frame).with_suffix(".screen").read_text()]
        return ocr.RegionConfirmResult(text in seen, text, ocr.RegionOcrResult(seen, _region, seen))

    def read_volume(image: Path):
        extra = [_item(f"/{SAVED}", 1) | {"name": SAVED}] if Path(image).read_bytes().count(b"G96-1") else []
        return {"partition": "p", "inventory": [_item("/a", 1) | {"name": "a"}, *extra], "counters": {},
                "attributes": "0x100", "cleanly_unmounted": True}

    def judge_picture(_manifest, _log):
        return {"ok": "the log verdict is not Finder" not in sim.faults}

    def document(image: Path, name: str):
        return {"path": f"/{name}", "same_name_paths": [f"/{name}"], "type": "TEXT", "creator": "ttxt",
                "data": Path(image).read_bytes().removeprefix(b"clean disk"),
                "resource": _fork([(b"styl", [128])])}

    guard = types.SimpleNamespace(since=None)

    class Driver:
        def __init__(self, *, guard_pipeline=None, **_kw) -> None: ...
        def use_rpc_snapshots(self, _client) -> None: ...
        snapshot = None

    client = types.SimpleNamespace(close=lambda: None, invoke_int32=lambda *_a: None)
    connection = type("C", (), {"__enter__": lambda self: client, "__exit__": lambda *_a: None,
                                "close": lambda self: None})
    use = {"seconds": 1.0, "core_share": 1.0}
    patch(two, time=sim, start_mac=start_mac, live_facts=live_facts, read_volume=read_volume,
          read_document=document, HangSampler=lambda _socket, pid, _log: Sampler(sim, pid),
          admit_second_guest=lambda *_a: "acquired", await_finder=lambda *_a: 1.0,
          check_routing=lambda *_a: {}, cpu_share=lambda *_a: dict(use), phys_footprint=lambda _p: {"bytes": 1},
          apfs_private_bytes=lambda _p: 1, guests_left=lambda _w: [],
          image_openers=lambda p: [next(m.pid for m in sim.macs.values() if m.plan.image == p)],
          image_lock_held=lambda p: "a disk is not locked" not in sim.faults,
          stop_hung=lambda g: {"pid": g.pid, "signals": ["SIGTERM"], "seconds": 0.1, "exit_code": 143})
    patch(session, clone_disk=lambda src, dst, **_kw: shutil.copyfile(src, dst))
    patch(guest_software_update, apply_off=lambda *_a, **_kw: None)
    patch(rpc, socket_path_from_log=lambda _t: "/sock")
    patch(rpc.RpcClient, connect=lambda *_a, **_kw: connection())
    patch(driver, UiDriver=Driver)
    patch(finder, open_app=lambda *_a, **_kw: None)
    patch(ocr, confirm_region_text=confirm)
    patch(depot, _run_screen_verdict=judge_picture)
    patch(watchdog, build_testout_disk=lambda *_a: probe, _send_mac_key=hang, _shutdown_from_finder=shut_down)
    patch(apps, _launch_simpletext=launch_simpletext, _wait_simpletext_typed_settle=lambda *_a, **_kw: None,
          _require_ocr_text=lambda *_a: "", _simpletext_save_and_quit=save_and_quit)
    pipeline = guards.default_pipeline

    def watched(*args, since_line=0, **kwargs):
        guard.since = since_line
        return pipeline(*args, since_line=since_line, **kwargs)
    patch(guards, default_pipeline=watched)

    out = tmp_path / "out"
    code = two.main(["--artifact-dir", str(out), "--system", str(source), "--probe-bin", str(probe)])
    result = json.loads((out / "result.json").read_text())
    result["guard_starts_at"] = guard.since
    result["b_log"] = sim.macs["B"].lines if "B" in sim.macs else []
    return code, result


def test_a_good_run_passes_and_leaves_no_disks(tmp_path, monkeypatch, capsys) -> None:
    code, result = _simulate(tmp_path, monkeypatch)
    assert (code, result["verdict"]) == (0, "PASS"), result.get("error")
    assert all(c["ok"] for c in result["checks"].values()) and len(result["checks"]) >= 17
    assert "G96-1-VERDICT: PASS B=[PASS shutdown=clean dserr=clean]" in capsys.readouterr().out
    assert not Path(result["work"]).exists()
    # The later alert guard starts on the line after the saved document came back.
    assert SAVED in result["b_log"][result["guard_starts_at"] - 1]


@pytest.mark.parametrize("fault, code, reason", [
    ("the sampler dies", 1, "A stayed hung"),
    ("A recovers while B saves", 1, "A stayed hung"),
    ("A's disk changes at B's first step", 1, "A's disk did not change"),
    ("a second dialog at the same address", 1, "Save dialog and no other"),
    ("the file has other text", 1, "B's document has the typed text"),
    ("the text reaches the source disk", 1, "nowhere on A's or the source"),
    ("B stops without a shutdown", 1, "B: screen verdict, clean shutdown"),
    ("a system error at shutdown", 1, "B: screen verdict, clean shutdown"),
    ("the log verdict is not Finder", 1, "B: screen verdict, clean shutdown"),
    ("a disk is not locked", 1, "one-writer lock"),
    ("B runs another ROM", 1, "B ran Mac OS 9.2.2 on ROM v02.28"),
    ("B's last picture is black", 4, "could not read Finder's Special menu"),
])
def test_one_bad_fact_is_enough_to_lose_the_pass(tmp_path, monkeypatch, capsys, fault, code, reason) -> None:
    got, result = _simulate(tmp_path, monkeypatch, fault)
    assert (got, result["verdict"]) == (code, {1: "FAIL", 4: "UNMEASURED"}[code])
    assert reason in result["error"]
    assert f"G96-1-VERDICT: {result['verdict']} " in capsys.readouterr().out


# --------------------------------------------------------------------------- stopping and cleaning up


def test_dialogs_are_judged_by_line_not_by_window() -> None:
    save = [FRONT.format("SimpleText", 0, "0xd", "untitled"), FRONT.format("SimpleText", 1, "0xs", ""),
            FRONT.format("SimpleText", 1, "0xs", "")]
    back = FRONT.format("SimpleText", 0, "0xd", SAVED)
    ok, detail = two.only_the_save_dialog("\n".join([*save, back]), "SimpleText", SAVED)
    assert ok and detail["saved_line"] == 3
    for log in (save,                                                    # the document never came back
                [*save, back, save[1]],                                  # same address, after the save
                [*save, back, FRONT.format("Finder", 1, "0xq", "")],
                [FRONT.format("Finder", 1, "0xq", ""), *save, back],     # another program's, before it
                [back]):                                                 # no Save dialog at all
        assert not two.only_the_save_dialog("\n".join(log), "SimpleText", SAVED)[0]


def test_a_clock_receipt_that_stops_is_no_evidence_of_a_hang() -> None:
    window = _samples(60)
    stuck = [s if i < 2 else replace(s, clock_us=window[1].clock_us) for i, s in enumerate(window)]
    out = two.assess_hang(CONTROL, stuck, WATCH, MENU)
    assert out["verdict"] == "UNMEASURED" and out["clock_stall_s"] == 58.0
    # A clock that stopped in the middle and came back leaves the same hole, also when a later
    # sample repeats one line, as real logs do.
    hole = [replace(s, clock_us=window[20].clock_us) if 20 <= i < 40 else s for i, s in enumerate(window)]
    hole[50] = replace(hole[50], clock_us=hole[49].clock_us)
    out = two.assess_hang(CONTROL, hole, WATCH, MENU)
    assert out["verdict"] == "UNMEASURED" and out["clock_stall_s"] == 19.0
    # It prints once a second, so two samples may see the same line.
    late = [replace(s, clock_us=window[i // 2 * 2].clock_us) for i, s in enumerate(window)]
    assert two.assess_hang(CONTROL, late, WATCH, MENU)["verdict"] == "HUNG"


def test_the_sampler_records_its_own_death(monkeypatch, tmp_path) -> None:
    from sse2e import rpc
    monkeypatch.setattr(rpc.RpcClient, "connect", lambda *_a, **_kw: None)
    monkeypatch.setattr(two.wss, "sample_cpu_state", lambda _c: (_ for _ in ()).throw(OSError("gone")))
    sampler = two.HangSampler(tmp_path / "s", 1, tmp_path / "log")
    sampler.start()
    sampler.join(timeout=10)
    assert sampler.error == "OSError: gone" and sampler.samples == []


class _Guest:
    def __init__(self, proc: subprocess.Popen, lease_ok: bool) -> None:
        self.lease_identity = type("L", (), {"emulator_pid": proc.pid})
        self.proc, self.lease_ok = proc, lease_ok
        self.runner = type("R", (), {"proc": proc, "wait": staticmethod(lambda t: proc.wait(t))})

    def verify(self) -> None:
        if not self.lease_ok:
            raise RuntimeError("lease names another process")


@pytest.mark.parametrize("lease_ok", [True, False])
def test_a_hung_guest_is_signalled_only_under_a_valid_lease(lease_ok) -> None:
    proc = subprocess.Popen(["sleep", "60"])
    threading.Thread(target=proc.wait, daemon=True).start()  # reaps it, as the slot launcher would
    try:
        if lease_ok:
            assert two.stop_hung(_Guest(proc, True))["signals"] == ["SIGTERM"]
        else:
            with pytest.raises(RuntimeError, match="another process"):
                two.stop_hung(_Guest(proc, False))
            assert proc.poll() is None
    finally:
        proc.kill()


def _main_with(monkeypatch, tmp_path, body) -> tuple[int, dict]:
    pytest.importorskip("PIL")
    def live(_args, artifacts, result):
        work = artifacts / "work"
        work.mkdir()
        (work / "system.dsk").write_bytes(b"x")
        result["work"] = str(work)
        body(work)
    monkeypatch.setattr(two, "run_live", live)
    code = two.main(["--artifact-dir", str(tmp_path / "out")])
    return code, json.loads((tmp_path / "out" / "result.json").read_text())


def _raise(exc: BaseException):
    def body(_work):
        raise exc
    return body


@pytest.mark.parametrize("error, code, verdict", [
    (RuntimeError("check failed"), 1, "FAIL"), (two.IsolationRefused("shared"), 1, "FAIL"),
    (two.Unmeasured("no tool"), 4, "UNMEASURED"), (FileNotFoundError("no disk"), 4, "UNMEASURED"),
    (two.Terminated("SIGTERM"), 4, "UNMEASURED"),
])
def test_every_kind_of_stop_has_its_verdict_and_exit_code(monkeypatch, tmp_path, error, code, verdict) -> None:
    monkeypatch.setattr(two, "guests_left", lambda _work: [])  # tested below; ps and lsof are slow
    got, result = _main_with(monkeypatch, tmp_path, _raise(error))
    assert (got, result["verdict"]) == (code, verdict)
    assert not Path(result["work"]).exists()


def test_unreadable_text_is_unmeasured(monkeypatch, tmp_path) -> None:
    pytest.importorskip("PIL")
    from sse2e.ocr import OcrUnmeasured
    monkeypatch.setattr(two, "guests_left", lambda _work: [])
    code, result = _main_with(monkeypatch, tmp_path, _raise(OcrUnmeasured("no 'saved while'")))
    assert (code, result["verdict"]) == (4, "UNMEASURED") and "no 'saved while'" in result["error"]


def test_a_guest_that_may_still_run_keeps_its_disk(monkeypatch, tmp_path) -> None:
    left = []

    def child_survives(_work):
        left.append(subprocess.Popen(["sleep", "60"], start_new_session=True))
        raise RuntimeError("some step failed")
    try:
        code, result = _main_with(monkeypatch, tmp_path, child_survives)
        assert code == 1 and (Path(result["work"]) / "system.dsk").exists()
        assert any(f"process {left[0].pid} still runs" in sign for sign in result["work_kept"])
    finally:
        left[0].kill()
        left[0].wait()


def test_open_files_and_failed_looks_also_count_as_a_guest(monkeypatch, tmp_path) -> None:
    disk = tmp_path / "system.dsk"
    disk.write_bytes(b"x")
    if shutil.which("lsof"):
        # Another test in this pytest worker may have left a helper running (multiprocessing's resource
        # tracker does), so only processes that were already there are allowed, and no open file.
        before = two.guests_left(tmp_path)
        assert [sign for sign in before if " still runs: " not in sign] == []
        with disk.open("rb"):
            assert [sign for sign in two.guests_left(tmp_path) if sign not in before] == [
                f"process {two.os.getpid()} has a file in the work folder open"]
    monkeypatch.setenv("PATH", "/nonexistent")
    assert [sign.split(":")[0] for sign in two.guests_left(tmp_path)] == [
        "could not list processes", "could not list open files"]


@pytest.mark.parametrize("name", ["SIGTERM", "SIGHUP", "SIGINT"])
def test_a_signal_still_runs_cleanup_and_writes_the_result(tmp_path, name) -> None:
    pytest.importorskip("PIL")
    script = f"""
import sys, time
sys.path.insert(0, {str(Path(two.__file__).parent)!r})
import run_g96_1_two_macs as two
def live(args, artifacts, result):
    work = artifacts / 'work'; work.mkdir(); result['work'] = str(work)
    with two.ExitStack() as stack:
        stack.callback(lambda: (time.sleep(0.5), print('guests stopped', flush=True)))
        print('up', flush=True)
        time.sleep(60)
two.run_live = live
sys.exit(two.main(['--artifact-dir', {str(tmp_path / 'out')!r}]))
"""
    proc = subprocess.Popen([two.sys.executable, "-c", script], stdout=subprocess.PIPE, text=True)
    while "up" != proc.stdout.readline().strip():
        assert proc.poll() is None
    number = getattr(two.signal, name)
    proc.send_signal(number)
    two.time.sleep(0.2)
    proc.send_signal(number)  # an impatient second signal must not cut the cleanup short
    out = proc.communicate(timeout=60)[0]
    result = json.loads((tmp_path / "out" / "result.json").read_text())
    assert proc.returncode == 4 and "guests stopped" in out
    assert (result["verdict"], result["error"]) == ("UNMEASURED", f"stopped by {name}")
    assert not (tmp_path / "out" / "work").exists()


def test_no_second_place_says_why_and_does_not_wait_long(monkeypatch, tmp_path) -> None:
    pytest.importorskip("PIL")
    from sse2e import session
    monkeypatch.setattr(session, "HOST_EXCLUSIVE_ROOT", tmp_path / "locks")
    monkeypatch.setattr(two.subprocess, "Popen", lambda argv, **_kw: argvs.append(argv) or Gone())
    argvs: list[list[str]] = []

    class Gone:
        def poll(self): return 1
        def terminate(self): ...
        def wait(self, timeout=None): return 1
    with two.ExitStack() as stack, pytest.raises(two.Unmeasured, match="exclusive gate is queued"):
        two.admit_second_guest(tmp_path, stack)
    assert argvs[0][argvs[0].index("--wait") + 1] == str(two.ADMISSION_WAIT_S)
    assert two.ADMISSION_WAIT_S <= 60
