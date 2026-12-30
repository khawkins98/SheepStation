"""Synthetic schema/transport tests, not a live Process Manager ABI witness."""
import copy
import json

import pytest

from sse2e.process_census import Census, CensusUnmeasured, QuitWitness
from sse2e.uidump import ProcessCensusRequest
from test_photoshop_smoke import _launch_evidence_rig, _run_main_with_runner


def process(name, serial, signature, kind="4150504c"):
    return {"psn": [0, serial], "name": name, "nameHex": name.encode().hex(),
            "typeHex": kind, "signatureHex": signature, "launchDate": serial * 10,
            "appSpec": {"vRefNum": -1, "parID": 123,
                        "name": name, "nameHex": name.encode().hex()}}


FINDER = process("Finder", 3, "4d414353", "464e4452")
PHOTOSHOP = process("Adobe Photoshop 7.0", 8, "3842494d")


CONTROL_STRIP = process("Control Strip Extension", 5, "73646576")


def payload(nonce, sequence, *, photoshop=False, front=None, current=None,
            background=False):
    entries = [copy.deepcopy(FINDER)]
    if photoshop:
        entries.append(copy.deepcopy(PHOTOSHOP))
    if background:
        entries.append(copy.deepcopy(CONTROL_STRIP))
    return {"schemaVersion": 1, "backend": "A", "nonce": nonce,
            "ticks": sequence * 100, "modalActive": False,
            "frontWindowIsDialogRecord": False,
            "dserrCode": {"address": "0x00000af0", "source": "ReadMacInt16",
                          "view": "guest-low-memory", "status": "readable", "valueHex": "0000"},
            "processCensus": {
                "schemaVersion": 1, "source": "ProcessManager", "nonce": nonce,
                "sequence": sequence, "status": "COMPLETE", "complete": True,
                "reason": "end-of-list", "limit": 64,
                "ticksBegin": sequence * 100, "ticksEnd": sequence * 100 + 1,
                "current": {"err": 0, "psn": current or [0, 3]},
                "front": {"err": 0, "psn": front or [0, 8 if photoshop else 3]},
                "enumeration": {"nextCalls": len(entries) + 1, "infoCalls": len(entries),
                                "lastInfoErr": 0, "terminalErr": -600, "terminalPSN": [0, 0]},
                "guestBuffer": {"mode": "guest-owned-full", "ptrHex": "00721c90",
                                "size": 240, "allocationReturned": True,
                                "allocationErr": 0, "spanValid": True,
                                "queryCalls": 2 * len(entries) + 3,
                                "exportChunks": (2 * len(entries) + 3) * 10,
                                "guardsValid": True, "disposalAttempted": True,
                                "disposalReturned": True, "disposalErr": 0,
                                "dserrBefore": 0, "dserrAfter": 0},
                "processes": entries}}


def census(sequence, **kwargs):
    return Census.parse(payload(str(sequence), sequence, **kwargs), str(sequence))


def test_safety_requires_finder_front_not_current():
    # W30 shape: a background process is current while Finder is front.
    QuitWitness(census(1, background=True, current=[0, 5]), "Adobe Photoshop 7.0")
    with pytest.raises(Exception, match="Finder is not front"):
        QuitWitness(census(1, background=True, front=[0, 5]), "Adobe Photoshop 7.0")


def test_two_complete_post_walks_required_with_live_surviving_finder():
    witness = QuitWitness(census(1), "Adobe Photoshop 7.0")
    witness.before_quit(census(2, photoshop=True))
    assert not witness.after_quit(census(3))
    assert witness.after_quit(census(4))


@pytest.mark.parametrize("path,value", [
    (("nonce",), "old"), (("backend",), "B"), (("schemaVersion",), True),
    (("dserrCode", "valueHex"), "000a"), (("dserrCode", "valueHex"), "ffff"),
    (("dserrCode", "status"), "unavailable"), (("modalActive",), True),
    (("frontWindowIsDialogRecord",), None), (("processCensus",), None),
    (("processCensus", "status"), "PARTIAL"), (("processCensus", "complete"), 1),
    (("processCensus", "nonce"), "old"), (("processCensus", "source"), "WindowList"),
    (("processCensus", "reason"), "process-limit"), (("processCensus", "limit"), 128),
    (("processCensus", "sequence"), True), (("processCensus", "ticksEnd"), 5),
    (("processCensus", "current", "err"), -600),
    (("processCensus", "front", "psn"), [0, 2]),
    (("processCensus", "front", "psn"), [0, 9]),
    (("processCensus", "enumeration", "nextCalls"), 1),
    (("processCensus", "enumeration", "infoCalls"), 0),
    (("processCensus", "enumeration", "lastInfoErr"), -50),
    (("processCensus", "enumeration", "terminalErr"), 0),
    (("processCensus", "enumeration", "terminalPSN"), [0, False]),
    (("processCensus", "enumeration", "terminalPSN"), [0, 3]),
    (("processCensus", "guestBuffer"), None),
    (("processCensus", "guestBuffer", "mode"), "host-pointer"),
    (("processCensus", "guestBuffer", "ptrHex"), "00000000"),
    (("processCensus", "guestBuffer", "ptrHex"), "00721c91"),
    (("processCensus", "guestBuffer", "size"), 24),
    (("processCensus", "guestBuffer", "allocationReturned"), False),
    (("processCensus", "guestBuffer", "allocationErr"), -108),
    (("processCensus", "guestBuffer", "spanValid"), False),
    (("processCensus", "guestBuffer", "queryCalls"), 4),
    (("processCensus", "guestBuffer", "exportChunks"), 40),
    (("processCensus", "guestBuffer", "guardsValid"), False),
    (("processCensus", "guestBuffer", "disposalAttempted"), False),
    (("processCensus", "guestBuffer", "disposalReturned"), False),
    (("processCensus", "guestBuffer", "disposalErr"), -50),
    (("processCensus", "guestBuffer", "dserrBefore"), 3),
    (("processCensus", "guestBuffer", "dserrBefore"), None),
    (("processCensus", "guestBuffer", "dserrAfter"), 3),
    (("processCensus", "guestBuffer", "dserrAfter"), None),
    (("processCensus", "processes"), []),
    (("processCensus", "processes", 0, "nameHex"), "ff"),
    (("processCensus", "processes", 0, "appSpec", "nameHex"), "aa"),
    (("processCensus", "processes", 0, "appSpec", "vRefNum"), 65535),
    (("processCensus", "processes", 0, "launchDate"), -1),
])
def test_incomplete_unsafe_or_malformed_evidence_refused(path, value):
    data = payload("fresh", 1)
    target = data
    for key in path[:-1]:
        target = target[key]
    target[path[-1]] = value
    with pytest.raises(CensusUnmeasured):
        Census.parse(data, "fresh")


def test_duplicate_psn_is_not_complete():
    data = payload("fresh", 1, photoshop=True)
    data["processCensus"]["processes"][1]["psn"] = [0, 3]
    with pytest.raises(CensusUnmeasured, match="duplicate"):
        Census.parse(data, "fresh")


@pytest.mark.parametrize("field,value", [("sequence", 2), ("ticksBegin", 201),
                                          ("nonce", "2")])
def test_post_reply_must_advance_beyond_pre_quit(field, value):
    witness = QuitWitness(census(1), "Adobe Photoshop 7.0")
    witness.before_quit(census(2, photoshop=True))
    data = payload("3", 3)
    data["processCensus"][field] = value
    if field == "nonce":
        data["nonce"] = value
    if field == "ticksBegin":
        data["ticks"] = value
    with pytest.raises(CensusUnmeasured, match="advance"):
        witness.after_quit(Census.parse(data, data["nonce"]))


def test_tick_wrap_accepted_but_regression_not_liveness():
    before = Census("a", 1, 0xfffffffe, 0xffffffff, (0, 3), (0, 3), ())
    after = Census("b", 2, 0, 1, (0, 3), (0, 3), ())
    after.after(before)
    with pytest.raises(CensusUnmeasured):
        before.after(after)


@pytest.mark.parametrize("replacement", ["photoshop", "psn-reuse", "finder"])
def test_replacement_identity_cannot_prove_exit(replacement):
    witness = QuitWitness(census(1), "Adobe Photoshop 7.0")
    witness.before_quit(census(2, photoshop=True))
    data = payload("3", 3, photoshop=replacement != "finder", front=[0, 3])
    if replacement == "finder":
        data["processCensus"]["processes"][0]["launchDate"] += 1
    elif replacement == "photoshop":
        data["processCensus"]["processes"][1]["psn"] = [0, 9]
    else:
        data["processCensus"]["processes"][1]["appSpec"]["parID"] += 1
    with pytest.raises(CensusUnmeasured, match="identity|replacement"):
        witness.after_quit(Census.parse(data, "3"))


def test_still_running_resets_absent_pair_and_front_must_be_finder():
    witness = QuitWitness(census(1), "Adobe Photoshop 7.0")
    witness.before_quit(census(2, photoshop=True))
    assert not witness.after_quit(census(3))
    assert not witness.after_quit(census(4, photoshop=True))
    assert not witness.after_quit(census(5))
    assert witness.after_quit(census(6))


def test_other_front_process_breaks_absent_pair():
    witness = QuitWitness(census(1), "Adobe Photoshop 7.0")
    witness.before_quit(census(2, photoshop=True))
    assert not witness.after_quit(census(3))
    data = payload("4", 4)
    data["processCensus"]["processes"].append(process("Other", 10, "54657374"))
    data["processCensus"]["front"]["psn"] = [0, 10]
    data["processCensus"]["enumeration"].update(nextCalls=3, infoCalls=2)
    data["processCensus"]["guestBuffer"].update(queryCalls=7, exportChunks=70)
    assert not witness.after_quit(Census.parse(data, "4"))
    assert not witness.after_quit(census(5))
    assert witness.after_quit(census(6))


def test_request_exclusivity_and_three_nonce_layers(tmp_path):
    first, second = ProcessCensusRequest(tmp_path), ProcessCensusRequest(tmp_path)
    first.submit()
    with pytest.raises(FileExistsError):
        second.submit()
    second.cancel_unconsumed()
    assert json.loads((tmp_path / "ns_ui.req").read_text()) == first.request
    (tmp_path / "ns_ui.done").write_text(json.dumps({"nonce": first.nonce}))
    (tmp_path / "ns_ui.A.json").write_text(json.dumps(payload("old", 1)))
    assert first.poll() is None
    data = payload(first.nonce, 1)
    data["processCensus"]["nonce"] = "old"
    (tmp_path / "ns_ui.A.json").write_text(json.dumps(data))
    done, received = first.poll()
    assert done["nonce"] == received["nonce"] == first.nonce
    with pytest.raises(CensusUnmeasured, match="nonce"):
        Census.parse(received, first.nonce)
    first.cancel_unconsumed()
    assert not (tmp_path / "ns_ui.req").exists()


@pytest.mark.parametrize("stale", ["done", "payload"])
def test_each_reply_file_must_carry_this_requests_nonce(stale, tmp_path):
    query = ProcessCensusRequest(tmp_path)
    done, data = {"nonce": query.nonce}, payload(query.nonce, 1)
    (tmp_path / "ns_ui.done").write_text(json.dumps(done))
    (tmp_path / "ns_ui.A.json").write_text(json.dumps(data))
    assert query.poll() == (done, data)
    if stale == "done":
        (tmp_path / "ns_ui.done").write_text(json.dumps({"nonce": "previous"}))
    else:
        (tmp_path / "ns_ui.A.json").write_text(json.dumps(payload("previous", 1)))
    assert query.poll() is None


def test_duplicate_json_key_refused(tmp_path):
    query = ProcessCensusRequest(tmp_path)
    (tmp_path / "ns_ui.done").write_text(
        '{"nonce":"old","nonce":' + json.dumps(query.nonce) + '}')
    with pytest.raises(ValueError, match="duplicate"):
        query.poll()


def _rig(tmp_path, monkeypatch, mutate=lambda _data, _number: None):
    smoke, clock, runner, vnc, lines = _launch_evidence_rig(tmp_path, monkeypatch)
    monkeypatch.setattr(smoke, "VMON_QUIT_OBSERVATION_TIMEOUT", 3.0)
    monkeypatch.setattr(smoke, "VMON_PROCESS_POST_QUIT_TIMEOUT", 4.0)
    monkeypatch.setattr(smoke, "VMON_PROCESS_PRE_QUIT_TIMEOUT", 2.0)
    monkeypatch.setattr(smoke, "VMON_PROCESS_SAFETY_TIMEOUT", 2.0)
    requests = []

    def reply():
        path = runner.dump_dir / "ns_ui.req"
        if not path.exists():
            return
        request = json.loads(path.read_text())
        assert request["processes"] == "census-v1"
        requests.append(request)
        path.unlink()
        data = payload(request["nonce"], len(requests), photoshop=len(requests) == 2)
        mutate(data, len(requests))
        (runner.dump_dir / "ns_ui.A.json").write_text(json.dumps(data))
        (runner.dump_dir / "ns_ui.done").write_text(json.dumps({"nonce": request["nonce"]}))

    clock.on_sleep = reply
    return smoke, clock, runner, vnc, lines, requests


def test_runner_safety_pre_and_two_posts_one_action_then_exit_eligibility(tmp_path, monkeypatch):
    smoke, clock, runner, vnc, _lines, requests = _rig(tmp_path, monkeypatch)
    safety, evidence = {}, {}
    witness = smoke._process_census_safety(runner, vnc, tmp_path, safety)
    assert safety["live_trap_return"] == "COMPLETE_REPLY_OBSERVED"
    assert not [event for event in vnc.events if event[0] == "key"]
    elapsed = smoke._quit_photoshop(runner, vnc, vm_on=True, artifacts=tmp_path,
                                    evidence=evidence, process_witness=witness)
    assert 0 < elapsed < 3.0
    assert [event for event in vnc.events if event[0] == "key"] == [("key", "super-q")]
    assert len(requests) == len({r["nonce"] for r in requests}) == 4
    assert evidence["process_exit"] == "WITNESSED_ABSENT_TWICE"
    assert evidence["shutdown"] == "ELIGIBLE_SEPARATE_GATE"
    assert evidence["action"]["guest_consumption"] == "UNMEASURED"
    assert evidence["bound_s"] == 4.0  # distinct from ordinary VM-on's 3 s fixture
    assert (tmp_path / "05-quit-final.png").exists()
    assert json.loads((tmp_path / "05-quit-evidence.json").read_text()) == evidence
    assert len(list(tmp_path.glob("*-ui-*.request.json"))) == 4
    assert len(list(tmp_path.glob("*-ui-*.done.json"))) == 4


@pytest.mark.parametrize("fault", ["partial", "wrong-front", "dserr", "missing", "nonce"])
def test_pre_query_refusal_sends_no_quit(tmp_path, monkeypatch, fault):
    def mutate(data, number):
        if number != 2:
            return
        if fault == "partial":
            data["processCensus"]["status"] = "PARTIAL"
        elif fault == "wrong-front":
            data["processCensus"]["front"]["psn"] = [0, 3]
        elif fault == "dserr":
            data["dserrCode"]["valueHex"] = "000a"
        elif fault == "missing":
            data.pop("processCensus")
        else:
            data["processCensus"]["nonce"] = "stale"
    smoke, _clock, runner, vnc, _lines, _requests = _rig(tmp_path, monkeypatch, mutate)
    witness = smoke._process_census_safety(runner, vnc, tmp_path, {})
    with pytest.raises(CensusUnmeasured):
        smoke._quit_photoshop(runner, vnc, vm_on=True, artifacts=tmp_path,
                              evidence={}, process_witness=witness)
    assert not [event for event in vnc.events if event[0] == "key"]
    assert (tmp_path / "05-process-pre-final.png").exists()


def test_one_post_reply_then_missing_cannot_prove_exit(tmp_path, monkeypatch):
    smoke, clock, runner, vnc, _lines, requests = _rig(tmp_path, monkeypatch)
    original = clock.on_sleep

    def stop_after_first_post():
        if len(requests) < 3:
            original()

    clock.on_sleep = stop_after_first_post
    witness = smoke._process_census_safety(runner, vnc, tmp_path, {})
    evidence = {}
    with pytest.raises(CensusUnmeasured, match="two complete"):
        smoke._quit_photoshop(runner, vnc, vm_on=True, artifacts=tmp_path,
                              evidence=evidence, process_witness=witness)
    assert evidence["process_exit"] == "UNMEASURED"
    assert evidence["shutdown"] == "NOT_ATTEMPTED"
    assert len(evidence["requests"]) == 2  # the second stays pending until the bound
    assert evidence["ui_service"] == "UI_REQUEST_UNSERVICED"
    assert [event for event in vnc.events if event[0] == "key"] == [("key", "super-q")]
    assert (tmp_path / "05-quit-final.png").exists()


@pytest.mark.parametrize("bad_second", [False, True])
def test_partial_post_refuses_even_after_one_good_absence(tmp_path, monkeypatch, bad_second):
    def mutate(data, number):
        if number == (4 if bad_second else 3):
            data["processCensus"]["status"] = "PARTIAL"
    smoke, _clock, runner, vnc, _lines, requests = _rig(tmp_path, monkeypatch, mutate)
    witness = smoke._process_census_safety(runner, vnc, tmp_path, {})
    evidence = {}
    with pytest.raises(CensusUnmeasured, match="incomplete"):
        smoke._quit_photoshop(runner, vnc, vm_on=True, artifacts=tmp_path,
                              evidence=evidence, process_witness=witness)
    assert len(requests) == (4 if bad_second else 3)
    assert evidence["process_exit"] == "UNMEASURED"
    assert evidence["requests"][-1]["validation"] == "REFUSED"
    assert (tmp_path / "05-quit-final.png").exists()
    assert [event for event in vnc.events if event[0] == "key"] == [("key", "super-q")]


def test_census_transport_lease_change_cannot_license_quit(tmp_path, monkeypatch):
    smoke, clock, runner, vnc, _lines, _requests = _rig(tmp_path, monkeypatch)
    original = clock.on_sleep

    def replacement():
        original()
        def refuse(**_kwargs):
            raise smoke.LifecycleLeaseError("lease was replaced")
        runner.verify = refuse

    clock.on_sleep = replacement
    with pytest.raises(smoke.LifecycleLeaseError, match="replaced"):
        smoke._process_census_safety(runner, vnc, tmp_path, {})
    assert not [event for event in vnc.events if event[0] == "key"]
    assert not list(tmp_path.glob("*-ui-*.done.json"))


def test_initial_missing_service_retains_unmeasured_and_no_input(tmp_path, monkeypatch):
    smoke, clock, runner, vnc, _lines, _requests = _rig(tmp_path, monkeypatch)
    clock.on_sleep = lambda: None
    evidence = {}
    with pytest.raises(CensusUnmeasured, match="unavailable"):
        smoke._process_census_safety(runner, vnc, tmp_path, evidence)
    assert clock.now == 2.0
    assert evidence["live_trap_return"] == "UNMEASURED"
    assert len(evidence["requests"]) == 1
    assert (tmp_path / "00-process-safety-final.png").exists()
    assert not [event for event in vnc.events if event[0] == "key"]


def test_census_refusal_reaches_main_as_inconclusive_without_shutdown(tmp_path, monkeypatch):
    import run_photoshop_smoke as smoke
    from run_newworld_benchmark import SlotRunner

    class Refused(SlotRunner):
        def start(self):
            raise CensusUnmeasured("synthetic unsafe reply")

        def report_log(self, result, *, refresh=False):
            return ""

        def request_shutdown(self):
            pytest.fail("unsafe census must not license shutdown")

        def terminate(self):
            pass

    code, result, _artifacts = _run_main_with_runner(monkeypatch, tmp_path, Refused)
    assert code == 4
    assert result["verdict"] == "INCONCLUSIVE"
    assert result["quit_completion"] == "UNMEASURED"
    assert result["shutdown"] == "NOT_ATTEMPTED"
    assert result["process_census_refusal"] == "synthetic unsafe reply"


@pytest.mark.parametrize("advertised", ["both", "missing-base", "missing-full",
                                        "duplicate-full", "conflict-current-only"])
def test_main_arms_provider_and_safety_follows_actionable_desktop_before_disk_input(
        tmp_path, monkeypatch, advertised):
    import run_photoshop_smoke as smoke
    from run_newworld_benchmark import SlotRunner
    events = []

    class Runner(SlotRunner):
        def start(self):
            events.append("launch")
            assert self.extra_env["NS_UI_PROCESS_CENSUS"] == "1"
            assert self.extra_env["NS_UI_PROCESS_CENSUS_GUEST_FULL"] == "1"

        def launch_metadata(self):
            env = dict(self.extra_env, NS_M18_GUEST_VM_OFF="0",
                       NS_UI_AUTH="1", NS_M18_ATA_IMAGE=str(self.media))
            if advertised == "missing-base":
                env.pop("NS_UI_PROCESS_CENSUS")
            elif advertised == "missing-full":
                env.pop("NS_UI_PROCESS_CENSUS_GUEST_FULL")
            elif advertised == "conflict-current-only":
                env["NS_UI_PROCESS_CENSUS_GUEST_PSN"] = "1"
            text = " ".join(f"{k}={v}" for k, v in env.items())
            if advertised == "duplicate-full":
                text += " NS_UI_PROCESS_CENSUS_GUEST_FULL=1"
            return {"profile": self.profile, "timeout": str(self.timeout),
                    "env": text}

        def vnc_port(self):
            return 5999

        def attach_console(self, *_args, **_kwargs):
            return type("Client", (), {"close": lambda s: None})()

        def log_text(self):
            return "[NW-VM-SHADOW] INSTALLED test fixture\n"

        def report_log(self, result, *, refresh=False):
            return ""

        def terminate(self):
            events.append("teardown")

        def request_shutdown(self):
            pytest.fail("unmeasured safety query must stop before shutdown")

    def ready(*_args, **_kwargs):
        events.append("ready")
        return True

    def safety(*_args, **_kwargs):
        assert events == ["launch", "ready", "ready-frame", "actionable-desktop"]
        events.append("safety")
        raise CensusUnmeasured("safety fixture ends here")

    def desktop(*_args, **_kwargs):
        events.append("actionable-desktop")
        return object()

    monkeypatch.setattr(smoke, "DEFAULT_DISK", tmp_path / "source.dsk")
    monkeypatch.setattr(smoke, "_shared_boot_admission", lambda: {"fixture": True})
    monkeypatch.setattr(smoke, "wait_for_port", lambda _port: True)
    monkeypatch.setattr(smoke, "Vnc", lambda **_kwargs: type("Client", (), {"close": lambda s: None})())
    monkeypatch.setattr(smoke.drive, "_await_ready", ready)
    monkeypatch.setattr(smoke.time, "sleep", lambda _seconds: None)
    monkeypatch.setattr(smoke, "_process_census_safety", safety)
    monkeypatch.setattr(smoke, "_capture_state", lambda *_args: events.append("ready-frame"))
    monkeypatch.setattr(smoke, "_vmon_wait_actionable_desktop", desktop)
    monkeypatch.setattr(smoke, "_vmon_open_boot_volume",
                        lambda *_args: pytest.fail("disk input before safety receipt"))
    code, result, _artifacts = _run_main_with_runner(monkeypatch, tmp_path, Runner, env={
        "NS_E2E_PHOTOSHOP_VMON": "1", "NS_E2E_PHOTOSHOP_PROCESS_CENSUS": "1"})
    assert code == 4 and result["verdict"] == "INCONCLUSIVE"
    assert result["process_census"]["live_trap_return"] == "UNMEASURED"
    assert events == (["launch", "ready", "ready-frame", "actionable-desktop", "safety", "teardown"]
                     if advertised == "both" else
                      ["launch", "teardown"])


@pytest.mark.parametrize("vmon,flag", [(False, "1"), (True, "0"), (True, "yes")])
def test_opt_in_never_arms_vm_off_or_nonexact_flag(tmp_path, monkeypatch, vmon, flag):
    import run_photoshop_smoke as smoke
    from run_newworld_benchmark import SlotRunner

    class Runner(SlotRunner):
        def start(self):
            assert "NS_UI_PROCESS_CENSUS" not in self.extra_env
            assert "NS_UI_PROCESS_CENSUS_GUEST_FULL" not in self.extra_env
            raise CensusUnmeasured("fixture ends before launch")

        def report_log(self, result, *, refresh=False):
            return ""

        def terminate(self):
            pass

    monkeypatch.setattr(smoke, "DEFAULT_DISK", tmp_path / "source.dsk")
    monkeypatch.setattr(smoke, "_shared_boot_admission", lambda: {"fixture": True})
    code, result, _artifacts = _run_main_with_runner(monkeypatch, tmp_path, Runner, env={
        "NS_E2E_PHOTOSHOP_VMON": "1" if vmon else "0",
        "NS_E2E_PHOTOSHOP_PROCESS_CENSUS": flag})
    assert code == 4
    assert "process_census" not in result


@pytest.mark.parametrize("source", ["ReadMacInt16", "typed guest READ2"])
def test_safety_accepts_clear_same_request_sample_from_known_reader(source):
    data = payload("fresh", 1)
    data["dserrCode"]["source"] = source
    QuitWitness(Census.parse(data, "fresh"), "Adobe Photoshop 7.0")


@pytest.mark.parametrize("source", [None, "", "host physical", "READ2", [], {}])
def test_safety_refuses_unknown_or_malformed_reader_label(source):
    data = payload("fresh", 1)
    data["dserrCode"]["source"] = source
    with pytest.raises(CensusUnmeasured, match="DSErrCode clear sample unavailable"):
        Census.parse(data, "fresh")


@pytest.mark.parametrize("field,value", [
    ("status", "unavailable"), ("valueHex", "000a"),
    ("valueHex", "ffff"), ("valueHex", None),
    ("address", "0x00000af2"), ("view", "host-physical"),
])
def test_typed_reader_label_does_not_replace_clear_sample_contract(field, value):
    data = payload("fresh", 1)
    data["dserrCode"]["source"] = "typed guest READ2"
    data["dserrCode"][field] = value
    with pytest.raises(CensusUnmeasured, match="DSErrCode clear sample unavailable"):
        Census.parse(data, "fresh")
