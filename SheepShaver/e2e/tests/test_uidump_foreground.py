"""Refusal controls for foreground UI authority; synthetic receipts are not boots."""
import copy
import json

import pytest

from sse2e import uidump
from sse2e.process_census import CensusUnmeasured


def reply(nonce="owned"):
    process = {"psn": [0, 100], "name": "Finder", "nameHex": "46696e646572",
               "typeHex": "464e4452", "signatureHex": "4d414353", "launchDate": 10,
               "appSpec": {"vRefNum": -1, "parID": 30, "name": "Finder", "nameHex": "46696e646572"}}
    control = {"psn": [0, 100], "err": 0}
    owner = {"schemaVersion": 1, "source": "ProcessManager", "nonce": nonce,
             "status": "QUALIFIED", "reason": "stable-foreground", "ticksBegin": 10,
             "ticksEnd": 12, "infoErr": 0, "process": process,
             **{key: copy.deepcopy(control) for key in
                ("currentBefore", "frontBefore", "frontAfter", "currentAfter")},
             "guestBuffer": {"mode": "guest-owned-full", "ptrHex": "00060000", "size": 240,
                             "allocationReturned": True, "allocationErr": 0, "spanValid": True,
                             "queryCalls": 5, "exportChunks": 50, "guardsValid": True,
                             "disposalAttempted": True, "disposalReturned": True, "disposalErr": 0,
                             "dserrBefore": 0, "dserrAfter": 0}}
    return {"schemaVersion": 1, "backend": "A", "nonce": nonce, "ticks": 11,
            "uiOwnership": owner, "windows": [],
            "dserrCode": {"status": "readable", "valueHex": "0000", "source": "ReadMacInt16",
                          "view": "guest-low-memory", "address": "0x00000af0"}}


def test_stable_foreground_identity_accepts_its_own_receipt():
    assert uidump.validate_foreground(reply(), "owned").named("Finder")


@pytest.mark.parametrize("source", ["ReadMacInt16", "typed guest READ2"])
def test_guest_error_source_supports_legacy_and_typed_read_receipts(source):
    data = reply()
    data["dserrCode"]["source"] = source
    assert uidump.validate_foreground(data, "owned").named("Finder")


def test_unknown_guest_error_source_refuses_foreground_authority():
    data = reply()
    data["dserrCode"]["source"] = "unregistered alias"
    with pytest.raises(CensusUnmeasured):
        uidump.validate_foreground(data, "owned")


@pytest.mark.parametrize("field,value", [
    ("nonce", "old"), ("schemaVersion", True), ("status", "UNAVAILABLE"),
    ("reason", "background-context"), ("infoErr", -50), ("ticksEnd", 9),
])
def test_foreground_refuses_wrong_or_partial_authority(field, value):
    data = reply()
    data["uiOwnership"][field] = value
    with pytest.raises(CensusUnmeasured):
        uidump.validate_foreground(data, "owned")


@pytest.mark.parametrize("control", ["currentBefore", "frontBefore", "frontAfter", "currentAfter"])
def test_each_identity_boundary_must_match(control):
    data = reply()
    data["uiOwnership"][control]["psn"] = [0, 200]
    with pytest.raises(CensusUnmeasured):
        uidump.validate_foreground(data, "owned")


@pytest.mark.parametrize("field,value", [
    ("guardsValid", False), ("disposalReturned", False), ("disposalErr", -110),
    ("allocationReturned", False), ("dserrAfter", 2), ("exportChunks", 49),
    ("queryCalls", 4), ("ptrHex", "ffffffff"),
])
def test_memory_receipt_failures_never_authorize_input(field, value):
    data = reply()
    data["uiOwnership"]["guestBuffer"][field] = value
    with pytest.raises(CensusUnmeasured):
        uidump.validate_foreground(data, "owned")


def test_original_budget_refusal_counts_as_timeout_without_partial_authority():
    data = reply()
    data["uiOwnership"].update(status="UNQUALIFIED", reason="foreground-budget")
    with pytest.raises(uidump.ForegroundBudgetExpired) as caught:
        uidump.validate_foreground(data, "owned")
    assert isinstance(caught.value, TimeoutError)
    assert caught.value.nonce == "owned"
    assert caught.value.receipt == data


@pytest.mark.parametrize("change", ["wrong-envelope-nonce", "wrong-owner-nonce", "wrong-status",
                                   "wrong-source", "guest-error", "unreadable-error"])
def test_budget_refusal_is_retryable_only_with_current_clean_receipt(change):
    data = reply()
    data["uiOwnership"].update(status="UNQUALIFIED", reason="foreground-budget")
    if change == "wrong-envelope-nonce":
        data["nonce"] = "old"
    elif change == "wrong-owner-nonce":
        data["uiOwnership"]["nonce"] = "old"
    elif change == "wrong-status":
        data["uiOwnership"]["status"] = "UNAVAILABLE"
    elif change == "wrong-source":
        data["uiOwnership"]["source"] = "unregistered"
    elif change == "guest-error":
        data["dserrCode"]["valueHex"] = "0002"
    else:
        data["dserrCode"]["status"] = "unreadable"
    with pytest.raises(CensusUnmeasured):
        uidump.validate_foreground(data, "owned")


@pytest.mark.parametrize("field,value", [
    ("nonce", "stale"), ("source", "unregistered"), ("schemaVersion", True),
    ("status", "QUALIFIED"), ("reason", "background-context"),
])
def test_budget_refusal_with_malformed_identity_is_not_retryable(field, value):
    data = reply()
    data["uiOwnership"].update(status="UNQUALIFIED", reason="foreground-budget")
    data["uiOwnership"][field] = value
    with pytest.raises(CensusUnmeasured):
        uidump.validate_foreground(data, "owned")


def test_budget_refusal_with_wrong_outer_nonce_is_not_retryable():
    data = reply()
    data["uiOwnership"].update(status="UNQUALIFIED", reason="foreground-budget")
    data["nonce"] = "stale"
    with pytest.raises(CensusUnmeasured):
        uidump.validate_foreground(data, "owned")


def test_request_scope_arms_only_the_explicit_journey_and_resets(monkeypatch, tmp_path):
    requests = []

    def service(_):
        request = json.loads((tmp_path / "ns_ui.req").read_text())
        requests.append(request)
        data = reply(request["nonce"])
        (tmp_path / "ns_ui.A.json").write_text(json.dumps(data))
        (tmp_path / "ns_ui.done").write_text(json.dumps({"nonce": request["nonce"]}))

    monkeypatch.setattr(uidump.time, "sleep", service)
    with uidump.foreground_snapshots():
        assert uidump.snapshot(tmp_path).foreground_process.named("Finder")
    assert uidump.snapshot(tmp_path).foreground_process is None
    assert requests[0]["ownership"] == "foreground-v1"
    assert "ownership" not in requests[1]

class Input:
    def __init__(self):
        self.events = []

    def type_text(self, text, **kwargs):
        self.events.append(("type", text))

    def key(self, key):
        self.events.append(("key", key))


def navigation_snapshot(name="Finder", target=False):
    from types import SimpleNamespace
    owner = SimpleNamespace(named=lambda expected: name == expected, psn=(0, 100),
                            type_hex="464e4452", signature_hex="4d414353")
    front = SimpleNamespace(title="Desktop", active=True, visible=True, is_dialog=False,
                            _d={"ptr": "0x100"})
    return SimpleNamespace(foreground_process=owner, modal_active=False,
                           nonce=str(id(owner)), raw={"ticks": 10}, front_window=lambda: front,
                           front_window_is_dialog_record=False,
                           find=lambda **kwargs: [object()] if target else [])


def test_open_timeout_never_retypes_even_while_finder_still_owns_input(monkeypatch):
    finder = navigation_snapshot()
    editor = navigation_snapshot("SimpleText", target=True)
    requests = []
    monkeypatch.setattr(uidump, "snapshot", lambda *a, **kw: navigation_snapshot())
    monkeypatch.setattr(uidump.time, "sleep", lambda _: None)

    def observed(*args, **kwargs):
        requests.append(kwargs)
        if len(requests) == 1:
            raise TimeoutError("launch pending, Finder still frontmost")
        return editor

    monkeypatch.setattr(uidump, "wait_for_window", observed)
    vnc = Input()
    with uidump.foreground_snapshots():
        result = uidump.finder_open_and_wait(vnc, "/unused", "document", attempts=2)
    assert result is editor and len(requests) == 2
    assert vnc.events == [("type", "document"), ("key", "super-o")]


@pytest.mark.parametrize("modal,dialog,front_target", [
    (True, False, True), (False, True, True), (False, False, False),
    (None, False, True), (False, None, True),
])
def test_front_document_readiness_refuses_background_or_unknown_dialog(modal, dialog, front_target):
    from types import SimpleNamespace
    document = object()
    snap = SimpleNamespace(find=lambda **kw: [document], modal_active=modal,
                           front_window_is_dialog_record=dialog,
                           front_window=lambda: document if front_target else object())
    assert uidump.window_ready(snap, title="document")
    assert not uidump.window_ready(snap, title="document", require_front_window=True)


def test_document_observation_waits_for_front_without_more_open_input(monkeypatch):
    from types import SimpleNamespace
    document = object()
    finder = navigation_snapshot()
    blocked = SimpleNamespace(find=lambda **kw: [document], modal_active=True,
                              front_window_is_dialog_record=True,
                              front_window=lambda: object())
    ready = SimpleNamespace(find=lambda **kw: [document], modal_active=False,
                            front_window_is_dialog_record=False,
                            front_window=lambda: document)
    samples = iter([finder, navigation_snapshot(), blocked, ready])
    monkeypatch.setattr(uidump, "snapshot", lambda *a, **kw: next(samples))
    monkeypatch.setattr(uidump.time, "sleep", lambda _: None)
    vnc = Input()
    with uidump.foreground_snapshots():
        result = uidump.finder_open_and_wait(vnc, "/unused", "document",
                                            require_front_window=True)
    assert result is ready
    assert vnc.events == [("type", "document"), ("key", "super-o")]


def test_open_refuses_editor_before_any_filename_input(monkeypatch):
    monkeypatch.setattr(uidump, "snapshot", lambda *a, **kw: navigation_snapshot("SimpleText"))
    vnc = Input()
    with uidump.foreground_snapshots(), pytest.raises(AssertionError, match="keyboard owner"):
        uidump.finder_open_and_wait(vnc, "/unused", "document")
    assert vnc.events == []


def test_delayed_finder_authority_shares_original_open_budget(monkeypatch):
    clock = [0.0]
    monkeypatch.setattr(uidump.time, "monotonic", lambda: clock[0])

    def delayed_reply(*args, timeout):
        assert timeout == 10.0
        clock[0] += 4.0
        return navigation_snapshot()

    def open_item(vnc, name, **kwargs):
        vnc.type_text(name)
        clock[0] += 1.0

    def observed_window(*args, timeout, **kwargs):
        assert timeout == 5.0
        return navigation_snapshot(target=True)

    monkeypatch.setattr(uidump, "snapshot", delayed_reply)
    monkeypatch.setattr(uidump, "finder_open", open_item)
    monkeypatch.setattr(uidump, "wait_for_window", observed_window)
    vnc = Input()
    with uidump.foreground_snapshots():
        result = uidump.finder_open_and_wait(vnc, "/unused", "Unix", timeout=10.0)
    assert result.find() and vnc.events == [("type", "Unix")]


def test_missing_finder_authority_exhausts_attempts_without_input(monkeypatch):
    clock = [0.0]
    requests = []
    monkeypatch.setattr(uidump.time, "monotonic", lambda: clock[0])

    def unavailable(*args, timeout):
        requests.append(timeout)
        clock[0] += timeout
        raise TimeoutError("no nonce reply")

    monkeypatch.setattr(uidump, "snapshot", unavailable)
    vnc = Input()
    with uidump.foreground_snapshots(), pytest.raises(TimeoutError, match="unavailable"):
        uidump.finder_open_and_wait(vnc, "/unused", "Unix", attempts=2, timeout=10.0)
    # Two bounded attempts, then the existing final diagnostic observation.
    assert requests == [10.0, 10.0, 5.0]
    assert vnc.events == []


def test_duplicate_refuses_changed_owner_before_input(monkeypatch, tmp_path):
    import run_siliconsheep_shared_folder as shared
    monkeypatch.setattr(shared, "require_unix_owner", lambda *a, **kw: (_ for _ in ()).throw(AssertionError("wrong owner")))
    vnc = Input()
    with pytest.raises(AssertionError, match="wrong owner"):
        shared.duplicate_with_convergence(vnc, tmp_path, ui=tmp_path)
    assert vnc.events == []


def test_restart_checks_completion_before_requalification():
    import run_newworld_restart as restart
    vnc = Input()
    restart._finder_restart_select(vnc, confirm=lambda: True,
                                   authorize=lambda _: pytest.fail("already restarting"))
    assert vnc.events == []


def test_restart_refusal_sends_no_menu_input():
    import run_newworld_restart as restart
    vnc = Input()
    with pytest.raises(AssertionError, match="wrong owner"):
        restart._finder_restart_select(vnc, confirm=lambda: False,
            authorize=lambda _: (_ for _ in ()).throw(AssertionError("wrong owner")))
    assert vnc.events == []


def test_restart_declares_guest_geometry_before_first_drag(monkeypatch, tmp_path):
    from types import SimpleNamespace
    import run_newworld_restart as restart
    snap = navigation_snapshot()
    snap.raw = {"screen": {"width": 640, "height": 480}}
    monkeypatch.setattr(uidump, "snapshot", lambda *a, **kw: snap)
    monkeypatch.setattr(uidump, "find_menu_item", lambda *a, **kw: SimpleNamespace(enabled=True))
    class Pointer:
        geometry = None
        def set_guest_geometry(self, width, height):
            self.geometry = (width, height)
        def menu_select(self, *args):
            assert self.geometry == (640, 480)
    restart._finder_restart(Pointer(), tmp_path)


@pytest.mark.parametrize("next_owner,modal,allows_restart", [
    ("Finder", False, True),
    ("Control Strip Extension", True, False),
    ("SimpleText", False, False),
    ("Finder", True, False),
])
def test_restart_waits_out_only_nonmodal_control_strip(
    monkeypatch, tmp_path, next_owner, modal, allows_restart,
):
    from types import SimpleNamespace
    import run_newworld_restart as restart

    def snap(name, modal=False):
        state = navigation_snapshot(name)
        state.raw = {"screen": {"width": 640, "height": 480}}
        state.modal_active = modal
        state.render = lambda: name
        return state

    states = iter([snap("Finder"), snap("Control Strip Extension"), snap(next_owner, modal)])
    monkeypatch.setattr(uidump, "snapshot", lambda *a, **kw: next(states))
    monkeypatch.setattr(uidump, "find_menu_item", lambda *a, **kw: SimpleNamespace(enabled=True))
    monkeypatch.setattr(restart.time, "sleep", lambda _: None)
    drags = []
    vnc = SimpleNamespace(set_guest_geometry=lambda *_: None, menu_select=lambda *args: drags.append(args))
    with uidump.foreground_snapshots():
        if allows_restart:
            restart._finder_restart(vnc, tmp_path)
        else:
            with pytest.raises(AssertionError, match="foreground authority changed"):
                restart._finder_restart(vnc, tmp_path)
    assert drags == ([(230, 270, 120)] if allows_restart else [])


def test_restart_review_uses_fresh_finder_after_acknowledgement(monkeypatch, tmp_path):
    from types import SimpleNamespace
    import run_newworld_restart as restart

    before, alert, after = [navigation_snapshot() for _ in range(3)]
    for snap in (before, alert, after):
        snap.raw = {"screen": {"width": 640, "height": 480}}
    alert.front_window_is_dialog_record = True
    states = iter([before, alert, after])
    monkeypatch.setattr(uidump, "snapshot", lambda *a, **kw: next(states))
    monkeypatch.setattr(uidump, "find_menu_item", lambda *a, **kw: SimpleNamespace(enabled=True))
    monkeypatch.setattr(restart.time, "sleep", lambda _: None)
    calls = []

    def acknowledge(snap):
        if snap is alert:
            calls.append("OK")
            return True
        return False

    def select(_driver, menu, item, *, snapshot, **_):
        assert snapshot is after
        calls.append((menu, item))

    monkeypatch.setattr(restart.menus, "select_menu", select)
    restart._finder_restart(Input(), tmp_path, acknowledge_alert=acknowledge, review_menu=True)
    assert calls == ["OK", ("Special", "Restart")]


@pytest.mark.parametrize("owner,expected_message,shutdown,expected", [
    ("Finder", True, True, True),
    ("Finder", False, True, False),
    ("Finder", True, False, False),
    ("SimpleText", True, True, False),
])
def test_powerbook_sleep_recovery_requires_exact_dialog(owner, expected_message, shutdown, expected):
    from types import SimpleNamespace
    import run_siliconsheep_shared_folder as shared

    def button(text, default=False):
        return SimpleNamespace(type="button", hidden=False, text=text,
                               is_default=default, actionable=True)

    message = SimpleNamespace(type="staticText", hidden=False,
                              authored=SimpleNamespace(text="^0"),
                              text=(shared.POWERBOOK_SLEEP_ALERT if expected_message else "Disk error"))
    items = [button("OK", default=True), message]
    if shutdown:
        items.append(button("Shut Down"))
    dialog = SimpleNamespace(title="", active=True, is_dialog=True, items=items)
    snap = navigation_snapshot(owner)
    snap.front_window_is_dialog_record = True
    snap.front_window = lambda: dialog
    snap.clickable = lambda _: True
    assert shared.powerbook_sleep_dialog(snap) is (dialog if expected else None)


def test_guest_read_refusal_cannot_become_empty_desktop():
    payload = {"nonce": "owned", "snapshotStatus": "UNAVAILABLE",
               "snapshotReason": "guest-read-refused"}
    with pytest.raises(uidump.SnapshotUnavailable, match="guest UI snapshot unavailable") as caught:
        uidump.Snapshot(payload)
    assert isinstance(caught.value, RuntimeError)
    assert caught.value.reason == "guest-read-refused"
    assert caught.value.raw == payload


def test_front_matching_window_reply_after_deadline_is_not_success(monkeypatch):
    from types import SimpleNamespace
    clock = [0.0]
    document = object()
    ready = SimpleNamespace(find=lambda **kw: [document], modal_active=False,
                            front_window_is_dialog_record=False,
                            front_window=lambda: document)
    monkeypatch.setattr(uidump.time, 'monotonic', lambda: clock[0])
    def late(*args, **kwargs):
        clock[0] = 2.0
        return ready
    monkeypatch.setattr(uidump, 'snapshot', late)
    with pytest.raises(TimeoutError, match='no window'):
        uidump.wait_for_window('/unused', title='document', timeout=1.0,
                               require_front_window=True)


@pytest.mark.parametrize("unknown", [False, True])
def test_unix_owner_waits_only_for_finder_copy_progress(monkeypatch, tmp_path, unknown):
    from types import SimpleNamespace
    import run_siliconsheep_shared_folder as shared
    clock = [0.0]
    unix = SimpleNamespace(title="Unix")
    progress = SimpleNamespace(title="Other window" if unknown else 'Copy to “Unix” ')
    pending = SimpleNamespace(front_window=lambda: progress, find=lambda **kw: [unix],
                              render=lambda: "pending")
    ready = SimpleNamespace(front_window=lambda: unix, render=lambda: "ready")
    samples = iter([pending, ready])
    monkeypatch.setattr(shared, "finder_owns_keyboard", lambda snap: True)
    monkeypatch.setattr(uidump, "snapshot", lambda *a, **kw: next(samples))
    monkeypatch.setattr(shared.time, "monotonic", lambda: clock[0])
    monkeypatch.setattr(shared.time, "sleep", lambda seconds: clock.__setitem__(0, clock[0]+seconds))
    if unknown:
        with pytest.raises(shared.siliconsheep.AcceptanceError, match="foreground Finder"):
            shared.require_unix_owner(tmp_path)
        assert next(samples) is ready
    else:
        shared.require_unix_owner(tmp_path)
        assert clock[0] == 0.2
