"""HTTP receipt controls and native arm isolation; no OCR or guest boots required."""
from urllib.request import urlopen
from types import SimpleNamespace
import hashlib
import json
from pathlib import Path
import time

from sse2e.process_census import Process

import pytest
import run_net_fetch_922 as net

TOKEN = "12345678"
DIGEST = "a" * 64
ROW = {"method": "GET", "status": 200, "path": f"/fetch-{TOKEN}",
       "response_sent": True, "response_token": TOKEN, "body_sha256": DIGEST, "bytes": 132}


def test_exact_request_and_completed_matching_response_are_both_required():
    assert net.score_fetch([ROW], TOKEN, DIGEST, 132)
    assert not net.score_fetch([], TOKEN, DIGEST, 132)
    for change in ({"method": "HEAD"}, {"status": 404}, {"path": "/health"},
                   {"path": f"/fetch-{TOKEN}?stale=1"}, {"path": "/fetch-87654321"},
                   {"response_sent": False}, {"response_sent": None},
                   {"response_token": "87654321"}, {"body_sha256": "b" * 64}, {"bytes": 131}):
        assert not net.score_fetch([{**ROW, **change}], TOKEN, DIGEST, 132)
    for key in ROW:
        assert not net.score_fetch([{k: v for k, v in ROW.items() if k != key}], TOKEN, DIGEST, 132)
    assert not net.score_fetch([ROW], "", DIGEST, 132)
    assert not net.score_fetch([ROW], TOKEN, "", 132)


def test_control_needs_current_guest_error_not_silent_no_request():
    error = f"Internet Explorer could not connect to the server. http://10.0.2.2/fetch-{TOKEN}"
    assert net.score_disconnected([], error, TOKEN)
    target = f"Error http://10.0.2.2:55563/fetch-{TOKEN}' failed. The attempt to load 'Accessing URL:"
    assert net.score_disconnected([], target, TOKEN)
    for text in ("", error.replace(TOKEN, "87654321"), target.replace("failed", "loaded"),
                 "The specified server could not be found."):
        assert not net.score_disconnected([], text, TOKEN)
    assert not net.score_disconnected([ROW], error, TOKEN)


@pytest.mark.parametrize("error", ("could not connect to the server", "server could not be found",
                                   "a connection failure occurred"))
def test_control_error_token_is_exact(error):
    assert net.score_disconnected([], f"{error} /fetch-{TOKEN}", TOKEN)
    for stale in ("87654321", "9" + TOKEN, TOKEN + "9"):
        assert not net.score_disconnected([], f"{error} /fetch-{stale}", TOKEN)


def test_fixture_receipt_includes_sent_body_identity_and_health_cannot_pass(tmp_path):
    with net.Fixture(tmp_path, TOKEN) as fixture:
        assert fixture.receipts() == []
        assert not net.score_fetch(fixture.rows, TOKEN, fixture.body_sha256, len(fixture.body))
        with urlopen(f"http://127.0.0.1:{fixture.port}{fixture.path}") as response:
            body = response.read()
            assert body == fixture.body and TOKEN.encode() in body
            assert response.status == 200
        deadline = time.monotonic() + 2
        while not fixture.receipts() and time.monotonic() < deadline:
            time.sleep(.01)
        rows = fixture.receipts()
        assert len(rows) == 1 and rows[0]["response_sent"] is True
        assert rows[0]["body_sha256"] == hashlib.sha256(body).hexdigest()
        assert net.score_fetch(rows, TOKEN, fixture.body_sha256, len(body))
        fixture.health()
    assert '"path": "/health"' in (tmp_path / "server.jsonl").read_text()


@pytest.mark.parametrize("failure", ("broken-pipe", "short-write"))
def test_get_with_incomplete_response_cannot_pass(tmp_path, failure):
    fixture = net.Fixture(tmp_path, TOKEN)
    try:
        handler = object.__new__(fixture.server.RequestHandlerClass)
        handler.path, handler.headers, handler.client_address = fixture.path, {}, ("127.0.0.1", 1234)
        handler.send_response = lambda status: None
        handler.send_header = lambda *args: None
        handler.end_headers = lambda: None
        def write(body):
            if failure == "broken-pipe":
                raise BrokenPipeError("peer closed")
            return len(body) - 1
        handler.wfile = SimpleNamespace(write=write, flush=lambda: None)
        handler.do_GET()
        rows = fixture.receipts()
        assert len(rows) == 1 and rows[0]["method"] == "GET"
        assert rows[0]["response_sent"] is False and rows[0]["response_error"]
        assert not net.score_fetch(rows, TOKEN, fixture.body_sha256, len(fixture.body))
    finally:
        fixture.server.server_close()


def test_url_input_echo_records_completed_forward_slash_and_shift_calls(virtual_time):
    clock = virtual_time(net)
    class Wire:
        def __init__(self): self.keys = []
        def key(self, value): self.keys.append(value)
        def key_up(self, value): self.keys.append("up:" + value)
    wire = Wire()
    url = "http://10.0.2.2:1234/fetch-12345678"
    echo = net.type_url(wire, url)
    assert echo["complete"] and echo["url"] == url
    assert echo["keys"] == wire.keys[:-2]
    assert clock.sleeps == [0.08] * len(url)
    from sse2e.console_frame import resolve_mac_key_chord
    assert all(resolve_mac_key_chord(k) for k in echo["keys"])
    assert resolve_mac_key_chord("/") == ([], 0x2C)
    assert wire.keys.count("/") == 3 and wire.keys.count("shift-;") == 2
    assert "slash" not in wire.keys and wire.keys[-2:] == ["up:shift", "up:super"]
    assert "not guest readback" in echo["source"]


def _guest(monkeypatch, tmp_path, items=(), **window):
    calls = []
    front = SimpleNamespace(items=list(items), active=True, visible=True, suspect=False,
                            is_dialog=False, title="IE")
    for key, value in window.items(): setattr(front, key, value)
    snap = SimpleNamespace(raw={"nonce": "fresh-nonce", "ticks": 123}, front_window=lambda: front)
    monkeypatch.setattr(net.uidump, "snapshot", lambda *args, **kw: snap)
    runner = SimpleNamespace(dump_dir=tmp_path, verify=lambda **kw: calls.append(kw))
    return net.guest_observation(runner, tmp_path, "guest"), calls


def _edit(text, **overrides):
    item = SimpleNamespace(type="editText", live_state="live", hidden=False, on_screen=True,
        live=SimpleNamespace(source="TERecord", focused=True, text=text, complete=True), text=text)
    for key, value in overrides.items(): setattr(item, key, value)
    return item


def test_guest_address_is_only_a_unique_live_focused_edit(monkeypatch, tmp_path):
    url = "http://10.0.2.2:1234/fetch-12345678"
    record, checks = _guest(monkeypatch, tmp_path, [_edit(url)])
    assert record["address"] == url and record["nonce"] == "fresh-nonce"
    assert len(checks) == 2 and all(c["require_live"] for c in checks)
    for items in ([], [_edit(url), _edit("other")], [_edit(url, hidden=True)],
                  [_edit(url, live_state="unavailable")]):
        record, _ = _guest(monkeypatch, tmp_path, items)
        assert record["address"] is None
    record, _ = _guest(monkeypatch, tmp_path, [_edit(url)], suspect=True)
    assert record["address"] is None


def test_guest_error_uses_current_live_dialog_text(monkeypatch, tmp_path):
    error = f"The attempt to load Accessing URL: /fetch-{TOKEN} failed"
    item = _edit(error)
    item.live.source = "ParamText"
    record, _ = _guest(monkeypatch, tmp_path, [item], is_dialog=True, title="Error")
    assert net.score_disconnected([], record["error_text"], TOKEN)
    item.live.complete = False
    record, _ = _guest(monkeypatch, tmp_path, [item], is_dialog=True)
    assert not net.score_disconnected([], record["error_text"], TOKEN)
    item.live.complete = True
    record, _ = _guest(monkeypatch, tmp_path, [item], active=False, is_dialog=True)
    assert not record["error_text"]


def test_missing_uidump_is_explicit_fallback_but_lease_change_is_fatal(monkeypatch, tmp_path):
    def timeout(*args, **kwargs): raise TimeoutError("no guest response")
    monkeypatch.setattr(net.uidump, "snapshot", timeout)
    runner = SimpleNamespace(dump_dir=tmp_path, verify=lambda **kw: None)
    record = net.guest_observation(runner, tmp_path, "missing")
    assert record["status"] == "unavailable" and record["address"] is None
    def changed(*args, **kwargs): raise net.LifecycleLeaseError("lease changed")
    monkeypatch.setattr(net.uidump, "snapshot", changed)
    with pytest.raises(net.LifecycleLeaseError):
        net.guest_observation(runner, tmp_path, "wrong-run")


def test_shared_slot_refuses_unadmitted_launch(monkeypatch, tmp_path):
    monkeypatch.delenv("NS_E2E_PHOTOSHOP_VMON", raising=False)
    monkeypatch.delenv("NS_BOOT_ADMITTED", raising=False)
    with pytest.raises(ValueError, match="shared slot launch requires"):
        net.SlotRunner(tmp_path / "disk", tmp_path / "ui", 6, slot_exclusive=False)


def test_default_on_missing_creator_is_unmeasured_without_boot(monkeypatch, tmp_path, capsys):
    monkeypatch.setattr(net, "run", lambda args: pytest.fail("must not boot without creator"))
    assert net.main(["--system", str(tmp_path / "disk"),
                     "--artifact-dir", str(tmp_path / "run")]) == 4
    assert "nvram-creator" in capsys.readouterr().out


def test_default_on_wraps_whole_runner_with_pinned_artifacts(monkeypatch, tmp_path):
    seen = {}
    def wrap(argv, script, root):
        seen.update(argv=argv, script=script, root=root)
        return 2  # typed creator refusal must never become a passing fetch
    monkeypatch.setattr(net.native_nvram, "wrap", wrap)
    monkeypatch.setattr(net, "run", lambda args: pytest.fail("parent must not boot"))
    artifacts = tmp_path / "run"
    assert net.main(["--system", str(tmp_path / "disk"), "--artifact-dir", str(artifacts)]) == 4
    assert seen["root"] == artifacts / "native-nvram"
    assert seen["script"] == net.Path(net.__file__).resolve()
    assert seen["argv"][-2:] == ["--artifact-dir", str(artifacts)]


def test_off_switch_keeps_direct_legacy_runner(monkeypatch, tmp_path):
    seen = {}
    def run(args):
        seen.update(mode=args.native_nvram, gmac_off=args.gmac_off)
        return 0
    monkeypatch.setattr(net, "run", run)
    monkeypatch.setattr(net.native_nvram, "wrap", lambda *a: pytest.fail("OFF must not create"))
    assert net.main(["--system", str(tmp_path / "disk"), "--native-nvram", "off",
                     "--gmac-off"]) == 0
    assert seen == {"mode": "off", "gmac_off": True}


@pytest.mark.parametrize("log,store,exception", (
    ("[READY] desktop settled", None, net.native_nvram.Unavailable),
    ("[NVRAM-NATIVE-WIRE] REFUSED bad state", None, net.native_nvram.Unavailable),
    ("[NVRAM-NATIVE-WIRE] OWNER admitted generation=3", {"ok": True}, None),
    ("[NVRAM-NATIVE-WIRE] OWNER admitted generation=3",
     {"ok": False, "readable": True, "reason": "invalid bank"}, RuntimeError),
    ("[NVRAM-NATIVE-WIRE] OWNER admitted generation=3",
     {"ok": False, "readable": False, "reason": "missing Store"}, net.native_nvram.Unavailable),
))
def test_native_http_needs_own_arm_and_stopped_bank(monkeypatch, log, store, exception):
    def stored(inputs):
        assert store is not None, "unproven arm must not read Store"
        return store
    monkeypatch.setattr(net.native_nvram, "store_witness", stored)
    result = {}
    native = net.native_nvram.LaunchInputs("on", device="d" * 32)
    if exception:
        with pytest.raises(exception):
            net._native_check(native, log, result)
    else:
        net._native_check(native, log, result)
        assert result["native_nvram"]["store"]["ok"]
    assert result["native_nvram"]["mode"] == "on"


def test_off_witness_does_not_inspect_store_and_refuses_wrong_arm(monkeypatch):
    monkeypatch.setattr(net.native_nvram, "store_witness", lambda n: pytest.fail("OFF Store read"))
    native = net.native_nvram.LaunchInputs("off")
    result = {}
    net._native_check(native, "[READY] desktop settled", result)
    assert result["native_nvram"]["witness"]["ok"]
    with pytest.raises(net.native_nvram.Unavailable):
        net._native_check(native, "[NVRAM-NATIVE-WIRE] OWNER admitted generation=1", {})


def test_wrapped_child_passes_native_inputs_to_real_slotrunner(monkeypatch, tmp_path):
    from types import SimpleNamespace
    import json
    system = tmp_path / "disk"
    system.write_bytes(b"private fixture")
    artifacts = tmp_path / "run"
    (artifacts / "native-nvram").mkdir(parents=True)
    native = net.native_nvram.LaunchInputs("on", ["NS_NVRAM_NATIVE_WIRE=1"],
        ["--nvram-transition-fd", "64"], (64,), "d" * 32,
        artifacts / "native-nvram/vm.sheepvm")
    monkeypatch.setattr(net.native_nvram, "wrapped", lambda: True)
    monkeypatch.setattr(net.native_nvram, "launch_inputs", lambda mode: native)
    monkeypatch.setattr(net, "_shared_boot_admission", lambda: {})
    monkeypatch.setattr(net, "_clone_disk", lambda src, dst: dst.write_bytes(src.read_bytes()))
    monkeypatch.setattr(net.shutil, "which", lambda name: pytest.fail("OCR dependency consulted"))
    # Only the constructor is real. This sentinel stops before any launcher;
    # the suite's missing-creator guard independently prevents subprocess escape.
    monkeypatch.setenv("NS_E2E_PHOTOSHOP_VMON", "1")
    seen = []
    def no_launch(runner):
        seen.append(runner.native)
        raise RuntimeError("offline transport sentinel")
    monkeypatch.setattr(net.SlotRunner, "start", no_launch)
    monkeypatch.setattr(net.SlotRunner, "terminate", lambda self: None)
    monkeypatch.setattr(net.SlotRunner, "report_log", lambda *a, **kw: "")
    monkeypatch.setattr(net.SlotRunner, "read_run_file", lambda *a: "")
    monkeypatch.setattr(net.SlotRunner, "wrapper_text", lambda *a: "")
    monkeypatch.setattr(net.subprocess, "Popen", lambda *a, **kw:
                        SimpleNamespace(terminate=lambda: None, wait=lambda **kw: 0))
    monkeypatch.setattr(net.subprocess, "run", lambda *a, **kw:
                        SimpleNamespace(stdout="", stderr="", returncode=0))
    args = SimpleNamespace(artifact_dir=artifacts, system=system, browser_path="unused",
                           gmac_off=False, slot=6, native_nvram="on",
                           # The fixture disk has no SU schedule or IE home page to edit; this test
                           # is about the native NVRAM handoff, so boot the clone as installed.
                           guest_su_schedule="as-installed", ie_home_page="as-installed")
    assert net.run(args) == 1
    assert seen == [native]
    assert json.loads((artifacts / "result.json").read_text())["error"] == "offline transport sentinel"
    # A wrapped child cannot reuse a completed packet, even with its own bundle present.
    with pytest.raises(FileExistsError):
        net.run(args)




def test_screenshot_failure_is_advisory_but_lease_failure_refuses(tmp_path):
    def missing(path): raise RuntimeError("capture unavailable")
    assert net.capture_evidence(SimpleNamespace(capture=missing), tmp_path, "frame.png") is False
    assert (tmp_path / "frame.png.capture-error.json").is_file()
    def changed(path): raise net.LifecycleLeaseError("wrong run")
    with pytest.raises(net.LifecycleLeaseError):
        net.capture_evidence(SimpleNamespace(capture=changed), tmp_path, "wrong.png")


def test_coherent_vmon_arm_witnesses_are_opt_in_and_fail_closed():
    # An explicitly pinned hybrid run must show the decline (this disk asks for VM).
    default_log = ("[SYSV] osVersion=0x0922\n"
                   "[VM-STATE] policy=hybrid source=NS_M18_GUEST_VM_OFF=1 (#1897, #3451)\n"
                   "[VM-STATE] state=hybrid\n[VM-STATE] decision=declined\n")
    assert net.arm_witness_failures(default_log, coherent_vmon=False) == []
    assert net.arm_witness_failures("[SYSV] osVersion=0x0922\n", coherent_vmon=False)
    assert net.arm_witness_failures(default_log.replace("[VM-STATE] decision=declined", ""),
                                    coherent_vmon=False)

    vmon_log = "\n".join([
        "[SYSV] osVersion=0x0922",
        "[ARCHITECTURE] architecture=coherent source=default rom=v02.28 vm=on",
        "[VM-STATE] policy=guest-controlled source=NS_M18_GUEST_VM_OFF=0 (#1897, #3451)",
        "[VM-STATE] state=guest-controlled",
        "[WP3-EDP] ARMED route=aperture-redirect",
        "[XLATE] VM-SHADOW DECLINED ea=0 pa=0 pages=3ff00",
    ])
    assert net.arm_witness_failures(vmon_log, coherent_vmon=True) == []
    # #3451: the default arm follows the scoped default; a guest-controlled default run needs
    # the same Coherent VM-on witnesses as the explicit arm.
    default_vmon = vmon_log.replace("source=NS_M18_GUEST_VM_OFF=0",
                                    "source=default(scope=exact-v02.28/coherent/256MiB)")
    assert net.arm_witness_failures(default_vmon, coherent_vmon=False) == []
    assert net.arm_witness_failures(default_vmon.replace("[WP3-EDP]", "X"), coherent_vmon=False)
    assert net.arm_witness_failures(default_log, coherent_vmon=True)   # explicit arm needs VM on
    for needle in (
        "[SYSV] osVersion=0x0922",
        "[ARCHITECTURE] architecture=coherent",
        "[VM-STATE] state=guest-controlled",
        "[WP3-EDP]",
        "[XLATE] VM-SHADOW DECLINED",
    ):
        assert net.arm_witness_failures(vmon_log.replace(needle, "X"), coherent_vmon=True)
    assert net.arm_witness_failures(
        vmon_log + "\n[VM-STATE] decision=declined\n", coherent_vmon=True
    )


def test_coherent_vmon_cli_flag_defaults_off_and_opts_in(monkeypatch, tmp_path):
    seen = []
    monkeypatch.setattr(net, "run", lambda args: seen.append(args.coherent_vmon) or 0)
    assert net.main(["--system", str(tmp_path / "disk"), "--native-nvram", "off"]) == 0
    assert net.main(["--system", str(tmp_path / "disk"), "--native-nvram", "off", "--coherent-vmon"]) == 0
    assert seen == [False, True]


# #3473: the lane clears the PRIVATE clone's Software Update schedule by default (#3011), so a
# weekly Software Update check cannot make the guest abandon the Shut Down this lane certifies.
def test_su_schedule_defaults_off_and_edits_only_the_clone(monkeypatch, tmp_path):
    calls = []

    def fake_apply_off(clone, *, source):
        calls.append((clone, source))
        return {"changed": True, "after_sha256": "c" * 12}

    monkeypatch.setattr(net.gsu, "apply_off", fake_apply_off)
    result = {}
    source, clone = tmp_path / "source.dsk", tmp_path / "work" / "system.dsk"
    net._apply_su_schedule("off", source, clone, result)
    assert calls == [(clone, source)]
    assert result["guest_su_schedule"] == "off"
    assert net.su_token(result) == f"su_schedule=disabled-on-clone(sha={'c' * 12})"


def test_su_schedule_as_installed_leaves_the_clone_alone(monkeypatch, tmp_path):
    monkeypatch.setattr(net.gsu, "apply_off", lambda *a, **k: pytest.fail("must not edit"))
    result = {}
    net._apply_su_schedule("as-installed", tmp_path / "s", tmp_path / "c", result)
    assert result["su_schedule_edit"] is None
    assert net.su_token(result) == "su_schedule=as-installed"


def test_su_schedule_unverifiable_edit_is_unmeasured_not_applied(monkeypatch, tmp_path):
    def refuse(*a, **k):
        raise net.gsu.ScheduleError("unexpected scpp shape")

    monkeypatch.setattr(net.gsu, "apply_off", refuse)
    result = {}
    with pytest.raises(net.ObservationUnavailable):
        net._apply_su_schedule("off", tmp_path / "s", tmp_path / "c", result)
    assert net.su_token(result) == "su_schedule=off-not-applied"


def test_su_schedule_flag_defaults_off():
    import inspect
    assert 'default="off"' in inspect.getsource(net.main).split("--guest-su-schedule", 1)[1][:120]


def test_net_fetch_922_has_zero_cross_runner_imports_and_retains_admission_shim(monkeypatch):
    import ast
    from pathlib import Path
    from sse2e import session

    path = Path(net.__file__).resolve()
    tree = ast.parse(path.read_text(encoding="utf-8"), filename=str(path))
    imported = []
    for node in ast.walk(tree):
        if isinstance(node, ast.Import):
            imported.extend(alias.name.split(".")[0] for alias in node.names)
        elif isinstance(node, ast.ImportFrom) and node.module:
            imported.append(node.module.split(".")[0])
    assert not [m for m in imported if m.startswith("run_")]
    assert net.BootAdmissionError is session.BootAdmissionError
    calls = []
    monkeypatch.setattr(session, "_shared_boot_admission",
                        lambda **kwargs: calls.append(kwargs) or {"mode": "shared"})
    # #62 review: the outcome lanes always allow exclusive, marker or not.
    for marker in ("shared", "exclusive", None):
        if marker is None:
            monkeypatch.delenv("NS_BOOT_ADMITTED", raising=False)
        else:
            monkeypatch.setenv("NS_BOOT_ADMITTED", marker)
        assert net._shared_boot_admission() == {"mode": "shared"}
    assert calls == [{"allow_exclusive": True}] * 3


def test_open_browser_folders_uses_finder_primitives_and_captures_evidence(monkeypatch, tmp_path):
    from pathlib import Path
    events = []

    def fake_close(driver, **kwargs):
        events.append(("close", kwargs))

    def fake_open_item(driver, component, **kwargs):
        events.append(("open", component, kwargs.get("selection_name"), kwargs.get("parent_title")))

    monkeypatch.setattr(net.finder_mod, "close_to_desktop", fake_close)
    monkeypatch.setattr(net.finder_mod, "open_item", fake_open_item)
    runner = SimpleNamespace(dump_dir=tmp_path)
    vnc = SimpleNamespace(capture=lambda path: Path(path).write_bytes(b"png"))
    net.open_browser_folders(
        runner, vnc, tmp_path, ["untitled", "Applications (Mac OS 9)", "Internet Explorer 5"]
    )
    assert events == [
        ("close", {"timeout": 60.0}),
        ("open", "untitled", "untitled", "Desktop"),
        ("open", "Applications (Mac OS 9)", "Applications", "untitled"),
        ("open", "Internet Explorer 5", "Internet Explorer 5", "Applications (Mac OS 9)"),
    ]
    assert (tmp_path / "folder-0.png").is_file()
    assert (tmp_path / "folder-1.png").is_file()
    assert (tmp_path / "folder-2.png").is_file()


def _request_kind(transport, monkeypatch) -> str | None:
    """What one snapshot() through ``transport`` would ask the guest for."""
    seen = []

    def fake_snapshot(dump_dir, timeout=5.0):
        seen.append("foreground-v1" if net.uidump._foreground_requests.get() else None)
        return net.uidump.Snapshot({"nonce": "n", "windows": []})

    monkeypatch.setattr(net.uidump, "snapshot", fake_snapshot)
    transport.snapshot(timeout=1.0)
    return seen[0]


def test_finder_navigation_is_foreground_qualified_when_the_boot_armed_it(monkeypatch, tmp_path):
    # #64: ordinary replies describe the *current* process (Control Strip Extension
    # for >20 s while Finder was front); armed boots must ask for foreground-v1.
    runner = SimpleNamespace(dump_dir=tmp_path, extra_env={"NS_UI_FOREGROUND_SNAPSHOT": "1"})
    transport = net.finder_snapshot_transport(runner)
    assert transport.qualified is True
    assert _request_kind(transport, monkeypatch) == "foreground-v1"
    driver = net.finder_navigation_driver(runner, SimpleNamespace(), tmp_path)
    assert driver._explicit_transport.qualified is True


@pytest.mark.parametrize("env", [None, {}, {"NS_UI_FOREGROUND_SNAPSHOT": "0"}])
def test_finder_navigation_stays_ordinary_without_the_guest_gate(monkeypatch, tmp_path, env):
    # Negative control: an unarmed guest refuses foreground-v1, so never request it.
    runner = SimpleNamespace(dump_dir=tmp_path)
    if env is not None:
        runner.extra_env = env
    transport = net.finder_snapshot_transport(runner)
    assert transport.qualified is False
    assert _request_kind(transport, monkeypatch) is None


def _capture_folder_driver(monkeypatch, runner, tmp_path):
    drivers = []
    monkeypatch.setattr(net.finder_mod, "close_to_desktop", lambda d, **_kw: drivers.append(d))
    monkeypatch.setattr(net.finder_mod, "open_item", lambda *_a, **_kw: None)
    monkeypatch.setattr(net, "capture_evidence", lambda *_a, **_kw: True)
    net.open_browser_folders(runner, SimpleNamespace(), tmp_path, ["untitled"])
    return drivers[0]


def test_open_browser_folders_drives_finder_over_the_qualified_transport(monkeypatch, tmp_path):
    # Reverting open_browser_folders to the ordinary UiDriver must fail here (#64 review).
    armed = SimpleNamespace(dump_dir=tmp_path, extra_env={"NS_UI_FOREGROUND_SNAPSHOT": "1"})
    driver = _capture_folder_driver(monkeypatch, armed, tmp_path)
    assert isinstance(driver._explicit_transport, net.session.FilePollSnapshotTransport)
    assert driver._explicit_transport.qualified is True
    unarmed = SimpleNamespace(dump_dir=tmp_path, extra_env={})
    assert _capture_folder_driver(monkeypatch, unarmed, tmp_path)._explicit_transport.qualified is False


def test_gate_detection_prefers_the_recorded_launch_env(tmp_path):
    def runner(recorded, extra):
        def metadata():
            if isinstance(recorded, Exception):
                raise recorded
            return {} if recorded is None else {"env": recorded}
        return SimpleNamespace(dump_dir=tmp_path, launch_metadata=metadata, extra_env=extra)

    armed_env = {"NS_UI_FOREGROUND_SNAPSHOT": "1"}
    launched = "HOME=/x NS_UI_AUTH=1 NS_UI_FOREGROUND_SNAPSHOT=1 NS_WINDOW_TITLE=slot 5 · x"
    assert net._foreground_gate_armed(runner(launched, {})) is True
    # The emulator never received the gate: the request env cannot override the record.
    assert net._foreground_gate_armed(runner("HOME=/x NS_UI_AUTH=1", armed_env)) is False
    assert net._foreground_gate_armed(runner("NS_UI_FOREGROUND_SNAPSHOT=10", armed_env)) is False
    # No readable record: fall back to the requested env.
    assert net._foreground_gate_armed(runner(None, armed_env)) is True
    assert net._foreground_gate_armed(runner(OSError("no run dir"), armed_env)) is True
    assert net._foreground_gate_armed(runner(OSError("no run dir"), {})) is False
    # A lost lease is a harness fault, never a silent fallback to the requested env.
    with pytest.raises(net.LifecycleLeaseError):
        net._foreground_gate_armed(runner(net.LifecycleLeaseError("slot run has no bound lease"), armed_env))


def test_unauthenticated_finder_owner_is_unmeasured_but_a_finder_timeout_is_not(monkeypatch, tmp_path):
    runner = SimpleNamespace(dump_dir=tmp_path, extra_env={"NS_UI_FOREGROUND_SNAPSHOT": "1"})
    monkeypatch.setattr(net.finder_mod, "close_to_desktop", lambda *_a, **_kw: None)
    monkeypatch.setattr(net, "capture_evidence", lambda *_a, **_kw: True)

    def refused(*_a, **_kw):
        raise net.CensusUnmeasured("foreground identity changed around UI read")

    monkeypatch.setattr(net.finder_mod, "open_item", refused)
    with pytest.raises(net.ObservationUnavailable, match="owner unmeasured") as info:
        net.open_browser_folders(runner, SimpleNamespace(), tmp_path, ["untitled"])
    assert isinstance(info.value.__cause__, net.CensusUnmeasured)

    # Negative control: an authenticated Finder that never opened the folder stays a failure.
    def timed_out(*_a, **_kw):
        raise net.finder_mod.FinderOpenError("Finder did not open 'untitled' within 20.00s",
                                             step="finder_open_untitled", timeout=20.0, attempts=2)

    monkeypatch.setattr(net.finder_mod, "open_item", timed_out)
    with pytest.raises(net.finder_mod.FinderOpenError):
        net.open_browser_folders(runner, SimpleNamespace(), tmp_path, ["untitled"])


def test_both_lanes_arm_the_gate_their_finder_navigation_relies_on():
    # Qualification follows the launch env, so dropping the gate from either lane would
    # silently return its Finder waits to ordinary replies.
    here = Path(net.__file__).parent
    assert 'env["NS_UI_FOREGROUND_SNAPSHOT"] = "1"' in (here / "run_net_fetch_922.py").read_text()
    assert '"NS_UI_FOREGROUND_SNAPSHOT": "1"' in (here / "run_sheepssl_922.py").read_text()


def _make_snap(
    title: str,
    *,
    menu_titles=("File", "Edit", "Special"),
    modal: bool = False,
    dialog: bool = False,
    nonce: str = "n1",
    ptr: str = "0x1000",
    fg: dict | None = None,
):
    raw = {
        "nonce": nonce,
        "ticks": 100,
        "screen": {"width": 640, "height": 480},
        "modalActive": modal,
        "frontWindowIsDialogRecord": dialog,
        "frontWindowIndex": 0,
        "windows": [{
            "index": 0,
            "ptr": ptr,
            "title": title,
            "visible": True,
            "active": True,
            "collapsed": False,
            "suspect": False,
            "isDialog": dialog,
            "windowClass": "dialog" if dialog else "document",
            "contentBounds": {"left": 0, "top": 20, "right": 640, "bottom": 480},
            "structBounds": {"left": 0, "top": 20, "right": 640, "bottom": 480},
            "items": [],
        }],
        "menuBar": {"menus": [{"title": t, "items": []} for t in menu_titles]},
    }
    snap = net.uidump.Snapshot(raw)
    name = (fg or {}).get("name", "Finder" if "Special" in menu_titles else "Internet Explorer")
    encoded = name.encode("mac_roman").hex()
    snap.foreground_process = Process((0, 7), encoded, "464e4452" if name == "Finder" else "4150504c",
                                      "4d534945" if name == "Internet Explorer" else "4d414353",
                                      91, -1, 1441, encoded)
    return snap


@pytest.mark.parametrize("surface", ("document", "wrong-window", "pre-launch", "stale-tick", "error", "legacy-modal", "foreign", "unowned", "collapsed", "replaced-log",
                                    "partial-tick", "partial-tag", "tail-recovers"))
def test_launch_ie5_initial_window_input(monkeypatch, tmp_path, surface):
    monkeypatch.setattr(
        net.finder_mod,
        "open_app",
        lambda *a, **kw: pytest.fail("IE5 launch must not call finder_mod.open_app"),
    )
    clock = [0.0]
    monkeypatch.setattr(net.time, "monotonic", lambda: clock[0])
    monkeypatch.setattr(net.time, "sleep", lambda seconds: clock.__setitem__(0, clock[0] + seconds))

    document = surface not in ("error", "legacy-modal")
    title = "about:blank" if document else "Error" if surface == "error" else ""
    pointer = "0x0eb07b50" if surface == "error" else "0x2000"
    initial = _make_snap(
        title, menu_titles=("File", "Edit"), modal=not document, dialog=not document,
        nonce="s2", ptr="0x3000" if surface == "wrong-window" else pointer,
    )
    initial.raw["ticks"] = 110
    if surface == "foreign":
        initial.foreground_process = _make_snap("Desktop").foreground_process
    if surface == "unowned":
        initial.foreground_process = None
    if surface == "collapsed":
        initial.front_window().collapsed = True
    if surface == "error":
        # The retained IE Error had a single OK, with no qualified prompt text.
        initial.raw["windows"][0]["items"] = [{"type": "button", "text": "OK", "enabled": True}]
        initial.raw["dialogText"] = {"status": "UNAVAILABLE", "reason": "text-extent"}
    snapshots = [_make_snap("Internet Explorer 5", nonce="s0"),
                 _make_snap("Internet Explorer 5", nonce="s1"), initial]
    if not document:
        snapshots.append(_make_snap(
            "about:blank", menu_titles=("File", "Edit"), nonce="s3", ptr="0x2001",
        ))
    snaps = iter(snapshots)
    log_lines = ["[APP] frontApp='Finder' modal=0 win=0x1000 title='Internet Explorer 5' ticks=90\n"]
    actions = []
    app_tick = 80 if surface == "stale-tick" else 110
    initial_app = (
        f"[APP] frontApp='Internet Explorer' modal={int(not document)} "
        f"win={pointer} title='{title}' ticks={app_tick}\n"
    )

    class FakeTransport:
        def snapshot(self, timeout=5.0):
            sample = next(snaps, initial)
            if sample is initial and surface == "tail-recovers" and clock[0] > net.uidump.FINDER_SELECT_SETTLE:
                log_lines.append("P] frontApp='Internet Explorer' modal=0 win=0x2000 title='about:blank' ticks=110\n")
            return sample

    class FakeVnc:
        def type_text(self, text, **_kw):
            actions.append(("type", text))
            if surface == "pre-launch":
                log_lines.append(initial_app)

        def key(self, k):
            actions.append(("key", k))
            if k == "super-o" and surface != "pre-launch":
                if surface == "replaced-log":
                    log_lines[0] = "[OTHER] log replaced\n"
                log_lines.append(initial_app.rstrip("\n") if surface == "partial-tick" else initial_app)
                if surface in ("tail-recovers", "partial-tag"):
                    log_lines.append("[AP")

        def key_up(self, k):
            actions.append(("up", k))

        def capture(self, path):
            net.Path(path).write_bytes(b"png")

    class FakeRunner:
        dump_dir = tmp_path / "ui"
        artifacts_dir = tmp_path

        def __init__(self):
            self.dump_dir.mkdir(exist_ok=True)

        def is_running(self):
            return True

        def verify(self, **_kw):
            pass

        def action(self, cb):
            return cb()

        def log_text(self):
            return "".join(log_lines)

    runner = FakeRunner()
    vnc = FakeVnc()
    # Exercise the production startup pipeline through a recording VNC client.
    driver = net.UiDriver(
        session=runner,
        vnc=vnc,
        snapshot_transport=FakeTransport(),
        dump_dir=runner.dump_dir,
        artifacts_dir=tmp_path,
        clock=lambda: clock[0],
        sleep=net.time.sleep,
    )
    non_modal = net.guards.GuardPipeline(
        [net.guards.DSErrGuard(), net.guards.DiskRepairGuard(), net.guards.SoftwareUpdateGuard()]
    )

    def launch():
        net.launch_ie5(
            driver, runner, vnc, tmp_path,
            folder_title="Internet Explorer 5", guards_pipeline=non_modal,
        )

    if surface in ("wrong-window", "foreign", "unowned", "collapsed", "replaced-log", "partial-tick", "partial-tag"):
        with pytest.raises(net.ObservationUnavailable, match="window|log"):
            launch()
    elif not document:
        with pytest.raises(net.ObservationUnavailable, match="modal"):
            launch()
    elif surface in ("pre-launch", "stale-tick"):
        with pytest.raises(RuntimeError, match="IE did not launch"):
            launch()
    else:
        launch()
    expected = [
        ("type", "Internet Explorer"),
        ("key", "super-o"),
        ("up", "super"),
    ]
    if surface == "tail-recovers":
        assert log_lines[-1].endswith("ticks=110\n")
    assert actions == expected
    assert (tmp_path / "ie-launched.png").is_file() == (surface in ("document", "error", "legacy-modal", "tail-recovers"))


def test_quit_ie5_does_not_suppress_dserr_guard(monkeypatch, tmp_path):
    monkeypatch.setattr(net.time, "sleep", lambda _s: None)
    non_modal = net.guards.GuardPipeline(
        [net.guards.DSErrGuard(), net.guards.DiskRepairGuard(), net.guards.SoftwareUpdateGuard()]
    )

    class FakeTransport:
        def snapshot(self, timeout=5.0):
            return _make_snap("about:blank", menu_titles=("File", "Edit"), fg={"name": "Internet Explorer"})

    class FakeRunner:
        dump_dir = tmp_path

        def is_running(self):
            return True

        def verify(self, **_kw):
            pass

        def action(self, cb):
            return cb()

        def log_text(self):
            return "[UI-AUTH] AF0-LIVE from=0000 to=000a ticks=100\n"

    class FakeVnc:
        def key(self, _k):
            pass

        def key_up(self, _k):
            pass

    runner = FakeRunner()
    vnc = FakeVnc()
    driver = net.UiDriver(
        session=runner,
        vnc=vnc,
        snapshot_transport=FakeTransport(),
        dump_dir=tmp_path,
        artifacts_dir=tmp_path,
        guard_pipeline=non_modal,
    )

    with pytest.raises(net.guards.GuardTrippedError, match="dserr"):
        net.quit_ie5(driver, runner, vnc, tmp_path, guards_pipeline=non_modal)

    # FinderQuitError timeout remains tolerated so authentic shutdown can still run.
    def raise_quit_timeout(*_a, **_kw):
        raise net.finder_mod.FinderQuitError("timed out", step="finder_quit_to_finder", timeout=15.0, attempts=1)

    monkeypatch.setattr(net.finder_mod, "quit_to_finder", raise_quit_timeout)
    net.quit_ie5(driver, runner, vnc, tmp_path, guards_pipeline=non_modal)


def test_quit_ie5_uses_single_log_read_for_post_quit_cursor(monkeypatch, tmp_path):
    monkeypatch.setattr(net.time, "sleep", lambda _s: None)
    non_modal = net.guards.GuardPipeline(
        [net.guards.DSErrGuard(), net.guards.DiskRepairGuard(), net.guards.SoftwareUpdateGuard()]
    )

    ie_line = "[APP] frontApp='Internet Explorer' modal=0 win=0x2000 title='about:blank' ticks=110\n"
    finder_line = "[APP] frontApp='Finder' modal=0 win=0x1000 title='Internet Explorer 5' ticks=120\n"
    # Read 1: quit_since; Read 2: quit_lines (still IE); Read 3: wait_for_app_event (Finder arrived).
    reads = [
        "[READY] desktop settled\n",
        "[READY] desktop settled\n" + ie_line,
        "[READY] desktop settled\n" + ie_line + finder_line,
    ]

    class SeqRunner:
        dump_dir = tmp_path

        def is_running(self):
            return True

        def log_text(self):
            return reads.pop(0) if len(reads) > 1 else reads[0]

    monkeypatch.setattr(net.finder_mod, "quit_to_finder", lambda *_a, **_kw: None)
    clock = [0.0]

    def fake_monotonic():
        clock[0] += 0.1
        return clock[0]

    monkeypatch.setattr(net.time, "monotonic", fake_monotonic)
    net.quit_ie5(
        SimpleNamespace(),
        SeqRunner(),
        SimpleNamespace(key=lambda _k: None, key_up=lambda _k: None),
        tmp_path,
        guards_pipeline=non_modal,
    )


def test_launch_ie5_retries_transient_snapshot_unavailable_and_fails_closed_when_persistent(
    monkeypatch, tmp_path
):
    monkeypatch.setattr(net.time, "sleep", lambda _s: None)

    def no_file_producer(*_args, **_kwargs):
        raise net.uidump.SnapshotUnavailable("fixture has no file-poll snapshot producer")

    monkeypatch.setattr(net.uidump, "snapshot", no_file_producer)
    non_modal = net.guards.GuardPipeline(
        [net.guards.DSErrGuard(), net.guards.DiskRepairGuard(), net.guards.SoftwareUpdateGuard()]
    )

    class FakeVnc:
        def __init__(self):
            self.actions = []

        def type_text(self, text, **_kw):
            self.actions.append(("type", text))

        def key(self, k):
            self.actions.append(("key", k))
            if k == "super-o":
                log_lines.append("[APP] frontApp='Internet Explorer' modal=0 win=0x2000 title='about:blank' ticks=110\n")

        def key_up(self, k):
            self.actions.append(("up", k))

        def capture(self, path):
            net.Path(path).write_bytes(b"png")

    class FakeRunner:
        dump_dir = tmp_path / "ui"
        artifacts_dir = tmp_path

        def __init__(self):
            self.dump_dir.mkdir(exist_ok=True)

        def is_running(self):
            return True

        def verify(self, **_kw):
            pass

        def action(self, cb):
            return cb()

        def log_text(self):
            return "".join(log_lines)

    # Case 1: poll 1 raises SnapshotUnavailable("guest-read-refused"), poll 2 succeeds.
    log_lines = ["[UI-AUTH] AF0-LIVE from=0000 to=0000 ticks=90\n"]
    clock = [0.0]

    def clock_fn():
        return clock[0]

    def sleep_fn(seconds: float) -> None:
        clock[0] += max(0.0, seconds)

    snaps = iter([
        net.uidump.SnapshotUnavailable("guest-read-refused"),
        _make_snap("Internet Explorer 5", nonce="s0"),
        _make_snap("Internet Explorer 5", nonce="s1"),
        _make_snap("about:blank", menu_titles=("File", "Edit"), nonce="s2", ptr="0x2000"),
    ])

    class TransientUnavailableTransport:
        def snapshot(self, timeout=5.0):
            del timeout
            item = next(snaps)
            if isinstance(item, Exception):
                raise item
            if item.nonce == "s2":
                item.raw["ticks"] = 110
            return item

    runner = FakeRunner()
    vnc = FakeVnc()
    driver = net.UiDriver(
        session=runner,
        vnc=vnc,
        snapshot_transport=TransientUnavailableTransport(),
        dump_dir=runner.dump_dir,
        artifacts_dir=tmp_path,
        clock=clock_fn,
        sleep=sleep_fn,
    )
    net.launch_ie5(
        driver,
        runner,
        vnc,
        tmp_path,
        folder_title="Internet Explorer 5",
        guards_pipeline=non_modal,
    )
    assert ("type", "Internet Explorer") in vnc.actions
    assert ("key", "super-o") in vnc.actions

    # Case 2: persistent SnapshotUnavailable fails closed via WaitTimeoutError -> RuntimeError.
    clock2 = [0.0]

    class PersistentUnavailableTransport:
        def snapshot(self, timeout=5.0):
            del timeout
            clock2[0] += 5.0
            raise net.uidump.SnapshotUnavailable("guest-read-refused")

    vnc2 = FakeVnc()
    driver2 = net.UiDriver(
        session=runner,
        vnc=vnc2,
        snapshot_transport=PersistentUnavailableTransport(),
        dump_dir=runner.dump_dir,
        artifacts_dir=tmp_path,
        clock=lambda: clock2[0],
        sleep=lambda s: clock2.__setitem__(0, clock2[0] + max(0.0, s)),
    )
    with pytest.raises(RuntimeError, match="IE did not launch"):
        net.launch_ie5(
            driver2,
            runner,
            vnc2,
            tmp_path,
            folder_title="Internet Explorer 5",
            guards_pipeline=non_modal,
        )
    assert vnc2.actions == []

@pytest.mark.parametrize("change", ["none", "modal", "owner", "pointer", "nonce"])
def test_location_input_requires_the_same_document(change):
    original = _make_snap("Microsoft Internet Explorer", menu_titles=("File",), nonce="a")
    current = _make_snap("Microsoft Internet Explorer", menu_titles=("File",),
                         nonce="a" if change == "nonce" else "b",
                         modal=change == "modal", dialog=change == "modal",
                         ptr="0x9876" if change == "pointer" else "0x1000")
    if change == "owner":
        current.foreground_process = _make_snap("Desktop").foreground_process

    def wait(predicate, **kwargs):
        assert predicate(current)
        return current

    row = "[APP] frontApp='Internet Explorer' modal=0 win=0x1000 title='Microsoft Internet Explorer' ticks=100\n"
    driver = SimpleNamespace(wait_for=wait, session=SimpleNamespace(log_text=lambda: row))
    original = net.IeDocument(original, row)
    if change == "none":
        assert net._require_same_ie_document(driver, original, None, "submit").snapshot is current
    else:
        with pytest.raises(net.ObservationUnavailable, match="document changed"):
            net._require_same_ie_document(driver, original, None, "submit")

@pytest.mark.parametrize("step", ["ie_before_location", "ie_before_url", "ie_before_submit"])
@pytest.mark.parametrize("fragment", ["partial-tick", "partial-tag"])
def test_input_waits_for_complete_document_log(step, fragment):
    snap = _make_snap("IE", menu_titles=("File",), nonce="a")
    current = _make_snap("IE", menu_titles=("File",), nonce="b")
    row = "[APP] frontApp='Internet Explorer' modal=0 win=0x1000 title='IE' ticks=100\n"
    log = row + (row.rstrip("\n") if fragment == "partial-tick" else "[AP")

    def wait(predicate, **kwargs):
        nonlocal log
        assert not predicate(current)
        log += "\n" if fragment == "partial-tick" else row[3:]
        assert predicate(current)
        return current

    driver = SimpleNamespace(wait_for=wait, session=SimpleNamespace(log_text=lambda: log))
    observed = net._require_same_ie_document(driver, net.IeDocument(snap, row), None, step)
    assert observed.confirmed_log == row + row


def test_ie_home_defaults_blank_and_edits_only_the_clone(monkeypatch, tmp_path):
    calls = []

    def fake_apply(clone, *, source):
        calls.append((clone, source))
        return {"after_sha256": "d" * 16}

    monkeypatch.setattr(net.ie_home, "apply_blank", fake_apply)
    result = {}
    source, clone = tmp_path / "source.dsk", tmp_path / "work" / "system.dsk"
    net._apply_ie_home("blank", source, clone, result)
    assert calls == [(clone, source)]
    assert net.ie_home_token(result) == f"ie_home=blank-on-clone(sha={'d' * 16})"
    import inspect
    assert 'default="blank"' in inspect.getsource(net.main).split("--ie-home-page", 1)[1][:120]


def test_ie_home_as_installed_leaves_the_clone_alone(monkeypatch, tmp_path):
    monkeypatch.setattr(net.ie_home, "apply_blank", lambda *a, **k: pytest.fail("must not edit"))
    result = {}
    net._apply_ie_home("as-installed", tmp_path / "s", tmp_path / "c", result)
    assert net.ie_home_token(result) == "ie_home=as-installed"


def test_ie_home_unverifiable_edit_is_unmeasured_not_applied(monkeypatch, tmp_path):
    def refuse(*a, **k):
        raise net.ie_home.HomePageError("unexpected home page")

    monkeypatch.setattr(net.ie_home, "apply_blank", refuse)
    result = {}
    with pytest.raises(net.ObservationUnavailable):
        net._apply_ie_home("blank", tmp_path / "s", tmp_path / "c", result)
    assert net.ie_home_token(result) == "ie_home=blank-not-applied"


AUTOCOMPLETE = Path(__file__).parent / "fixtures" / "uidump-922-ie-autocomplete-front.json"
AUTOCOMPLETE_LOG = ("[APP] frontApp='Internet Explorer' modal=0 win=0xe984660 title='about:blank' ticks=3589\n"
                    "[APP] frontApp='Internet Explorer' modal=0 win=0xe9905b0 title='' ticks=3889\n")


def _autocomplete_pair(mutate=None):
    """The live submit-time snapshot (#3634) and the document qualified before typing."""
    raw = json.loads(AUTOCOMPLETE.read_text())
    current = net.uidump.Snapshot(json.loads(json.dumps(raw)))
    current.foreground_process = net.uidump.validate_foreground(raw, raw["nonce"])
    before = json.loads(json.dumps(raw))
    before.update(nonce="before", ticks=3600, windows=before["windows"][1:])
    before["windows"][0]["index"] = 0
    document = net.uidump.Snapshot(before)
    document.foreground_process = current.foreground_process
    if mutate:
        mutate(current)
    return net.IeDocument(document, AUTOCOMPLETE_LOG.splitlines(True)[0]), current


def _submit(previous, current, **kw):
    def wait(predicate, **kwargs):
        assert predicate(current)
        return current

    driver = SimpleNamespace(wait_for=wait, session=SimpleNamespace(log_text=lambda: AUTOCOMPLETE_LOG))
    return net._require_same_ie_document(driver, previous, None, "ie_before_submit", **kw)


def test_submit_accepts_the_live_autocomplete_list_over_the_same_document():
    previous, current = _autocomplete_pair()
    assert _submit(previous, current, allow_autocomplete=True).snapshot is current
    # Only the submit step opts in: location and URL checks still refuse it.
    with pytest.raises(net.ObservationUnavailable, match="document changed"):
        _submit(previous, current)


def _set(index, **fields):
    def mutate(snap):
        snap.windows[index]._d.update(fields)
        snap.windows[index] = net.uidump.Window(snap.windows[index]._d)
    return mutate


@pytest.mark.parametrize("mutate", [
    _set(0, title="Security"),                                          # titled window
    _set(0, isDialog=True, windowClass="dialog"),                       # dialog
    _set(0, structBounds={"left": 0, "top": 0, "right": 640, "bottom": 480}),  # not inside doc
    _set(1, ptr="0x0e000000"),                                          # another document behind
    _set(1, title="Other"),                                             # retitled document
], ids=["titled", "dialog", "outside", "other-document", "retitled"])
def test_submit_refuses_anything_but_the_autocomplete_shape(mutate):
    previous, current = _autocomplete_pair(mutate)
    with pytest.raises(net.ObservationUnavailable, match="document changed"):
        _submit(previous, current, allow_autocomplete=True)


@pytest.mark.parametrize("mutate", [
    _set(0, modality="movable-modal"),                                  # not plain non-modal
    _set(0, ptr="0x0e984660"),                                          # popup is the document itself
    _set(1, visible=False),                                             # document behind hidden
    _set(1, isDialog=True),                                             # dialog behind
    _set(0, structBounds={"left": 75, "top": 300, "right": 503, "bottom": 321}),  # below address band
], ids=["modality", "same-ptr", "behind-hidden", "behind-dialog", "outside-address-band"])
def test_submit_autocomplete_refusals_per_clause(mutate):
    previous, current = _autocomplete_pair()
    assert net._ie_autocomplete_over(current, previous.snapshot)
    previous, current = _autocomplete_pair(mutate)
    assert not net._ie_autocomplete_over(current, previous.snapshot)


def test_submit_autocomplete_requires_the_list_to_be_the_front_window():
    # Popup and document intact at windows[0..1], but a third document is the front window.
    def mutate(snap):
        other = dict(snap.windows[1]._d, ptr="0x0e000010", title="Other", index=2)
        snap.windows.append(net.uidump.Window(other))
        snap.front_index = 2
    previous, current = _autocomplete_pair(mutate)
    assert not net._ie_autocomplete_over(current, previous.snapshot)


def test_same_document_refuses_another_ie_process_and_older_ticks():
    import dataclasses
    previous, current = _autocomplete_pair()
    current.foreground_process = dataclasses.replace(current.foreground_process, psn=(0, 99))
    with pytest.raises(net.ObservationUnavailable, match="document changed"):
        _submit(previous, current, allow_autocomplete=True)
    previous, current = _autocomplete_pair()
    current.raw["ticks"] = previous.snapshot.raw["ticks"] - 1
    with pytest.raises(net.ObservationUnavailable, match="document changed"):
        _submit(previous, current, allow_autocomplete=True)


def test_document_log_title_must_match_front_window():
    previous, current = _autocomplete_pair()
    log = AUTOCOMPLETE_LOG.replace("title='' ticks=3889", "title='Other' ticks=3889")
    assert not net._document_app_matches(current, log)
    assert net._document_app_matches(current, AUTOCOMPLETE_LOG)


def _run_calls():
    """(lineno, callee, first string arg, keyword names) for every call inside run()."""
    import ast
    import inspect
    import textwrap
    tree = ast.parse(textwrap.dedent(inspect.getsource(net.run)))
    calls = []
    for node in ast.walk(tree):
        if isinstance(node, ast.Call):
            f = node.func
            name = f.attr if isinstance(f, ast.Attribute) else getattr(f, "id", None)
            strings = [a.value for a in node.args if isinstance(a, ast.Constant) and isinstance(a.value, str)]
            kws = {k.arg: getattr(k.value, "value", None) for k in node.keywords}
            calls.append((node.lineno, name, strings, kws))
    return sorted(calls, key=lambda c: c[0])


def test_run_checks_the_document_before_each_ie_input_and_allows_autocomplete_only_at_submit():
    calls = _run_calls()
    checks = [c for c in calls if c[1] == "_require_same_ie_document"]
    assert [c[2] for c in checks] == [["ie_before_location"], ["ie_before_url"], ["ie_before_submit"]]
    assert [c[3].get("allow_autocomplete") for c in checks] == [None, None, True]
    line = {name: next(c[0] for c in calls if c[1] == name and (not want or want in c[2]))
            for name, want in (("launch_ie5", None), ("type_url", None))}
    super_l = next(c[0] for c in calls if c[1] == "chord" and "super-l" in c[2])
    submit = next(c[0] for c in calls if c[1] == "key" and "return" in c[2])
    loc, url, sub = (c[0] for c in checks)
    assert line["launch_ie5"] < loc < super_l < url < line["type_url"] < sub < submit


def test_run_applies_the_home_page_edit_to_the_clone_before_boot():
    calls = _run_calls()
    first = {name: next(c[0] for c in calls if c[1] == name)
             for name in ("_clone_disk", "_apply_su_schedule", "_apply_ie_home", "SlotRunner")}
    assert first["_clone_disk"] < first["_apply_ie_home"] < first["SlotRunner"]


# #3643: the --gmac-off control reads IE's connection error through the
# authentic static-text reader. The fixture is the REAL refused reply from the
# probe run /Users/Shared/macemu/dumps/ns3634-dialogtext-probe.0kSx/run/
# (fetch-24.uidump.json, token 17857911): item 4 was read in full, then hidden
# empty item 6 refused the whole reply with text-extent.
ERROR_DUMP = Path(__file__).parent / "fixtures/net-fetch-922-gmacoff-error-dialogtext.uidump.json"
PROBE_TOKEN = "17857911"


# The REAL COMPLETE reply from the fixed producer's live control run,
# /Users/Shared/macemu/dumps/ns3643-control.21op/run/fetch-01.uidump.json (token 75399225).
COMPLETE_DUMP = Path(__file__).parent / "fixtures/net-fetch-922-gmacoff-error-dialogtext-complete.uidump.json"
COMPLETE_TOKEN = "75399225"


def _complete() -> dict:
    return json.loads(COMPLETE_DUMP.read_text())


def _probe_observation(monkeypatch, tmp_path, raw, *, dialog_text=True):
    seen = []

    def snapshot(*args, **kwargs):
        seen.append((net.uidump._foreground_requests.get(), net.uidump._dialog_text_requests.get()))
        snap = net.uidump.Snapshot(raw)
        if net.uidump._foreground_requests.get():
            snap.foreground_process = net.uidump.validate_foreground(raw, raw["nonce"])
        return snap

    monkeypatch.setattr(net.uidump, "snapshot", snapshot)
    runner = SimpleNamespace(dump_dir=tmp_path, verify=lambda **kw: None)
    return net.guest_observation(runner, tmp_path, "fetch", dialog_text=dialog_text), seen


def test_probe_refused_reply_stays_unmeasured_and_records_reason(monkeypatch, tmp_path):
    raw = json.loads(ERROR_DUMP.read_text())
    record, seen = _probe_observation(monkeypatch, tmp_path, raw)
    assert seen == [(True, True)]
    assert record["dialog_text"]["status"] == "UNAVAILABLE"
    assert record["dialog_text"]["reason"] == "text-extent"
    assert record["dialog_text"]["qualified"] is False and record["dialog_text"]["refusal"]
    assert not net.score_disconnected([], record["error_text"], PROBE_TOKEN)


def test_complete_nonce_bound_front_dialog_text_scores_the_control(monkeypatch, tmp_path):
    raw = _complete()
    record, _ = _probe_observation(monkeypatch, tmp_path, raw)
    assert record["dialog_text"]["qualified"] is True
    assert record["dialog_text"]["texts"] == [
        "The attempt to load 'Accessing URL: http://10.0.2.2:57678/fetch-75399225' failed."]
    assert net.score_disconnected([], record["error_text"], COMPLETE_TOKEN)
    assert not net.score_disconnected([ROW], record["error_text"], COMPLETE_TOKEN)
    # The probe's token is not this reply's: a stale run's token never scores.
    assert not net.score_disconnected([], record["error_text"], PROBE_TOKEN)


@pytest.mark.parametrize("mutate", [
    lambda d: d["dialogText"].update(status="PARTIAL"),
    lambda d: d["dialogText"].update(complete=False),
    lambda d: d["dialogText"]["items"][0].update(complete=False),
    lambda d: d["dialogText"].update(windowPtr="0x0e984480"),
    # Same DialogPtr, but the front dialog is no longer active: the runner's own
    # front-dialog check must refuse (the reader's binding alone would not).
    lambda d: d["windows"][0].update(active=False),
    lambda d: d["dialogText"].update(nonce="00000000"),
    lambda d: d.pop("dialogText"),
    # The front window is not the reply's dialog: the document window leads.
    lambda d: d["windows"].insert(0, d["windows"].pop(1)),
], ids=["partial", "incomplete", "item-incomplete", "other-dialogptr", "inactive-front",
        "other-nonce", "absent", "not-front"])
def test_refused_or_unbound_dialog_text_stays_unmeasured(monkeypatch, tmp_path, mutate):
    raw = _complete()
    mutate(raw)
    record, _ = _probe_observation(monkeypatch, tmp_path, raw)
    assert record["dialog_text"]["qualified"] is False
    assert not net.score_disconnected([], record["error_text"], COMPLETE_TOKEN)


def test_complete_text_without_this_runs_token_stays_unmeasured(monkeypatch, tmp_path):
    raw = _complete()
    record, _ = _probe_observation(monkeypatch, tmp_path, raw)
    assert record["dialog_text"]["qualified"] is True
    assert not net.score_disconnected([], record["error_text"], "87654321")


def test_positive_arm_never_requests_or_arms_dialog_text(monkeypatch, tmp_path):
    raw = _complete()
    record, seen = _probe_observation(monkeypatch, tmp_path, raw, dialog_text=False)
    assert seen == [(False, False)] and "dialog_text" not in record
    assert not net.score_disconnected([], record["error_text"], COMPLETE_TOKEN)
    positive = net.arm_launch_env(False, False)
    control = net.arm_launch_env(True, False)
    assert positive == {"NS_UI_AUTH": "1", "NS_INPUT_LOCKOUT": "1", "NS_M18_ATAPI_DEVICE": "1",
                        "NS_UI_FOREGROUND_SNAPSHOT": "1", "NS_SHEEPSSL": "0",
                        "NS_SLIRP_ALLOW_HOST_LOOPBACK": "1"}
    assert control == {**positive, "NS_NW_GMAC": "0", "NS_UI_DIALOG_TEXT": "1"}
    sheepssl_on = net.arm_launch_env(False, False, sheepssl="on", sheepssl_dir=tmp_path / "ssl")
    assert sheepssl_on["NS_SHEEPSSL"] == "1"
    assert sheepssl_on["NS_SHEEPSSL_DIR"] == str(tmp_path / "ssl")
    assert "NS_UI_DIALOG_TEXT" not in net.arm_launch_env(False, True)
    # Only the post-submit loop passes the arm's flag; the typed-URL read does not.
    source = Path(net.__file__).read_text()
    assert source.count("dialog_text=args.gmac_off") == 1
    assert 'guest_observation(runner, artifacts, "typed-url")' in source


@pytest.mark.parametrize(("gmac_off", "env", "ok"), [
    (True, {"NS_UI_DIALOG_TEXT": "1"}, True),
    (False, {}, True),
    (True, {}, False),                          # control launched without the reader gate
    (False, {"NS_UI_DIALOG_TEXT": "1"}, False),  # positive arm armed with it
    (True, {"NS_UI_DIALOG_TEXT": "0"}, False),
])
def test_launch_dialog_text_gate_must_match_the_arm(gmac_off, env, ok):
    if ok:
        net._check_dialog_text_gate(env, gmac_off)
    else:
        with pytest.raises(RuntimeError, match="dialog-text gate"):
            net._check_dialog_text_gate(env, gmac_off)


def test_quit_ie5_uses_foreground_snapshots_and_records_timeout_receipt(monkeypatch, tmp_path):
    monkeypatch.setattr(net.time, "sleep", lambda _s: None)
    non_modal = net.guards.GuardPipeline(
        [net.guards.DSErrGuard(), net.guards.DiskRepairGuard(), net.guards.SoftwareUpdateGuard()]
    )

    class FakeRunner:
        dump_dir = tmp_path
        extra_env = {"NS_UI_FOREGROUND_SNAPSHOT": "1"}

        def is_running(self):
            return True

        def log_text(self):
            return "[APP] frontApp='Finder' modal=0 win=0x1000 title='Desktop' ticks=50\n"

    calls = []

    def fake_quit_ok(*_a, **kwargs):
        calls.append({
            "fg": bool(net.uidump._foreground_requests.get()),
            "qualified": kwargs.get("qualified"),
        })
        return None

    monkeypatch.setattr(net.finder_mod, "quit_to_finder", fake_quit_ok)
    receipt_ok = net.quit_ie5(
        SimpleNamespace(), FakeRunner(), SimpleNamespace(), tmp_path, guards_pipeline=non_modal
    )
    assert calls == [{"fg": True, "qualified": True}]
    assert receipt_ok == {"outcome": "settled", "qualified": True}

    def raise_wait_timeout(*_a, **_kw):
        raise net.waits.WaitTimeoutError("timed out", step="finder_quit_to_finder", timeout=15.0, attempts=1)

    monkeypatch.setattr(net.finder_mod, "quit_to_finder", raise_wait_timeout)
    receipt_timeout = net.quit_ie5(
        SimpleNamespace(), FakeRunner(), SimpleNamespace(), tmp_path, guards_pipeline=non_modal
    )
    assert receipt_timeout["outcome"] == "timeout"
    assert receipt_timeout["qualified"] is True
    assert receipt_timeout["error_type"] == "WaitTimeoutError"
    saved = json.loads((tmp_path / "ie-quit-receipt.json").read_text())
    assert saved == receipt_timeout
