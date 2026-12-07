import pytest

from sse2e import guards, system_alert, uidump
from sse2e.driver import UiDriver
from sse2e.process_census import Process


class Run:
    lease_identity = "first"
    log_text = "[READY] desktop settled\n"
    refused = False
    epoch = 0

    def verify(self, **kwargs):
        if self.refused:
            raise RuntimeError("lease refused")


def record(app="Editor", ptr=1):
    return f"[APP] frontApp='{app}' modal=1 win={ptr:#x} title='Save' ticks=6\n"


def sample(driver, dialog):
    bounds = {"left": 0, "top": 0, "right": 100, "bottom": 80}
    snap = uidump.Snapshot({"ticks": 9, "frontWindowIsDialogRecord": dialog, "frontWindowIndex": 0, "windows": [{
        "index": 0, "title": "Save", "ptr": "0x00000001", "visible": True,
        "isDialog": dialog, "contentBounds": bounds, "structBounds": bounds}]})
    name = "Editor".encode().hex()
    snap.foreground_process = Process((0, 7), name, "4150504c", "54455354", 1, -1, 2, name)
    driver._snapshot_run = (driver.session.lease_identity, driver.session.epoch)
    driver._last_snapshot = snap
    return snap


@pytest.fixture
def driver():
    guard = guards.SystemAlertGuard(expected_dialogs=(system_alert.Allowed("Editor", "Save", "test"),))
    return UiDriver(Run(), guard_pipeline=guards.GuardPipeline([guard]), capture_bundle_on_failure=False)


def opened(driver):
    before = sample(driver, False)
    before.raw["ticks"] = 5
    driver._observe_opening_boundary(before)
    driver.session.log_text += record()
    snap = sample(driver, True)
    driver._observe_opening_boundary(snap)
    return driver._before_file_dialog_action(snap, snap.front_window())


def test_repeated_owned_close_and_retired_prefix(driver):
    for cursor in (2, 3):
        witness = opened(driver)
        assert witness
        driver._dialog_closed(witness, sample(driver, False))
        assert driver.alert_log_cursor == cursor
    driver.session.log_text = "[READY] desktop settled\n" + record("Finder")
    with pytest.raises(guards.GuardTrippedError):
        driver.enforce_guards()
    assert driver.alert_log_cursor == 0


@pytest.mark.parametrize("when", ["before", "during", "after"])
def test_other_record_survives(driver, when):
    with pytest.raises(guards.GuardTrippedError):
        if when == "before":
            driver.session.log_text += record("Finder")
        witness = opened(driver)
        if when == "during":
            driver.session.log_text += record("Finder")
        driver._dialog_closed(witness, sample(driver, False))
        if when == "after":
            driver.session.log_text += record("Finder")
        driver.enforce_guards()


def test_lease_refusal_before_commit(driver):
    witness = opened(driver)
    driver.session.refused = True
    with pytest.raises(RuntimeError, match="lease refused"):
        driver._dialog_closed(witness, sample(driver, False))
    assert driver.alert_log_cursor == 0

def test_restart_refuses_previous_witness(driver):
    witness = opened(driver)
    driver.session.epoch += 1
    with pytest.raises(guards.GuardTrippedError):
        driver._dialog_closed(witness, sample(driver, False))
    assert driver.alert_log_cursor == 0


@pytest.mark.parametrize("fault", [
    None, "already_logged", "delayed_old_tick", "no_opening", "record_true",
    "record_unknown", "record_unknown_last", "wrong_owner", "wrong_lease", "wrong_epoch",
])
def test_file_dialog_discard_retires_owned_record(driver, fault):
    from sse2e import file_dialog

    prompt = sample(driver, True)
    window = prompt.raw["windows"][0]
    window["items"] = [
        {"index": i, "type": "button", "text": label, "enabled": True,
         "actionable": True, "rect": window["contentBounds"]}
        for i, label in enumerate(["Save", "Don't Save", "Cancel"], start=1)
    ]
    prompt.windows = [uidump.Window(window)]
    closed = sample(driver, False)
    closed.front_window()._d["ptr"] = "0x00000002"
    before = sample(driver, False)
    before.raw["ticks"] = 6 if fault == "delayed_old_tick" else 5
    if fault == "already_logged":
        driver.session.log_text += record()
    driver.session.snapshot = lambda **kwargs: before
    if fault != "no_opening":
        driver.snapshot(enforce_guards=False)
    first_closed = uidump.Snapshot(closed.raw)
    first_closed.foreground_process = closed.foreground_process
    if fault == "record_true":
        first_closed.front_window_is_dialog_record = True
    if fault == "record_unknown":
        first_closed.front_window_is_dialog_record = None
    if fault == "wrong_owner":
        from dataclasses import replace
        first_closed.foreground_process = replace(closed.foreground_process, psn=(0, 8))
    if fault == "record_unknown_last":
        closed.front_window_is_dialog_record = None
    frames = iter([prompt, first_closed, closed])
    def snapshot(**kwargs):
        frame = next(frames)
        driver.session.lease_identity = "other" if fault == "wrong_lease" and frame is first_closed else "first"
        driver.session.epoch = int(fault == "wrong_epoch" and frame is first_closed)
        return frame
    driver.session.snapshot = snapshot
    clicks = []
    driver.click = lambda *args, **kwargs: clicks.append(args)
    if fault != "already_logged":
        driver.session.log_text += record()
    if fault:
        with pytest.raises((guards.GuardTrippedError, file_dialog.FileDialogError)):
            file_dialog.dismiss_save_changes(driver, poll=0.001)
        assert driver.alert_log_cursor == 0
        assert bool(clicks) == (fault not in ("already_logged", "delayed_old_tick", "no_opening"))
        return
    assert file_dialog.dismiss_save_changes(driver, poll=0.001) is closed
    assert len(clicks) == 1
    assert driver.alert_log_cursor == 2


@pytest.mark.parametrize("middle_ptr,middle_title,consumed", [
    ("0x00000002", "Save", False),
    ("0x00000001", "Other", False),
    ("0x00000001", "Save", True),
])
def test_intervening_front_window_before_discard(driver, middle_ptr, middle_title, consumed):
    from sse2e import file_dialog

    def frame(tick, dialog, ptr, title):
        snap = sample(driver, dialog)
        snap.raw["ticks"] = tick
        data = snap.raw["windows"][0]
        data.update(ptr=ptr, title=title)
        if dialog:
            data["items"] = [
                {"index": i, "type": "button", "text": label, "enabled": True,
                 "actionable": True, "rect": data["contentBounds"]}
                for i, label in enumerate(["Save", "Don't Save", "Cancel"], start=1)
            ]
        snap.windows = [uidump.Window(data)]
        return snap

    frames = iter([
        frame(5, False, "0x00000003", "Document"),
        frame(6, True, "0x00000001", "Save"),
        frame(8, True, middle_ptr, middle_title),
        frame(9, True, "0x00000001", "Save"),
        frame(10, False, "0x00000003", "Document"),
        frame(11, False, "0x00000003", "Document"),
    ])
    driver.session.snapshot = lambda **kwargs: next(frames)
    clicks = []
    driver.click = lambda *args, **kwargs: clicks.append(args)
    driver.snapshot(enforce_guards=False)
    driver.session.log_text += record()
    driver.snapshot(enforce_guards=False)
    driver.snapshot(enforce_guards=False)
    if consumed:
        file_dialog.dismiss_save_changes(driver, poll=0.001)
        assert len(clicks) == 1
        assert driver.alert_log_cursor == 2
    else:
        with pytest.raises(guards.GuardTrippedError):
            file_dialog.dismiss_save_changes(driver, poll=0.001)
        assert not clicks
        assert driver.alert_log_cursor == 0
        with pytest.raises(guards.GuardTrippedError):
            driver.enforce_guards()


def test_non_modal_pipeline_keeps_nm_reader_and_custom_guard():
    seen = []
    def custom(ctx):
        seen.append(ctx.step)
        return []

    base = guards.GuardPipeline([custom, guards.SystemAlertGuard(
        readers=("nm_queue",),
        expected_dialogs=(system_alert.Allowed("Editor", "Save", "requested save"),),
    )])
    findings = guards.non_modal_pipeline(base).check(guards.GuardContext(step="file dialog"))
    assert seen == ["file dialog"]
    assert any(f.code == "system-alert-unmeasured" for f in findings)

@pytest.mark.parametrize("scoped", [False, True])
def test_file_dialog_wait_after_historical_modal(scoped):
    text = "[READY] desktop settled\n" + record("Other") + (
        "[APP] frontApp='Editor' modal=0 win=0x2 title='Document' ticks=7\n"
    )
    rules = (system_alert.Allowed("Editor", "Save", "requested save"),) if scoped else ()
    base = guards.default_pipeline(expected_dialogs=rules)
    ctx = guards.GuardContext(step="file_dialog_wait_open", log_text=text)
    findings = guards.non_modal_pipeline(base).check(ctx)
    assert any(f.code == "system-alert" for f in findings) == scoped
    # The full pipeline must still see the history after the structural wait.
    assert any(f.code == "system-alert" for f in base.check(ctx))
