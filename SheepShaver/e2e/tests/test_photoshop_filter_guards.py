"""Host controls for private Photoshop endpoint and evidence guards."""
import importlib.util
import json
import sys
from pathlib import Path
from types import SimpleNamespace

from PIL import Image, TiffImagePlugin
import pytest

from sse2e import uidump
from test_uidump_foreground import reply
from test_uidump_dialog_text import question_receipt

import run_photoshop_smoke as smoke


def window(title, *, active=True, dialog=False, items=None):
    return {"index": 0, "ptr": "0x00004000", "title": title, "active": active, "visible": True,
            "windowClass": "dialog" if dialog else "document", "isDialog": dialog,
            "contentBounds": {"left": 80, "top": 100, "right": 560, "bottom": 340},
            "structBounds": {"left": 74, "top": 74, "right": 566, "bottom": 346},
            "items": items or []}


def snapshot(*, owner="Adobe Photoshop 7.0", document=True, active=True, progress=False,
             unsharp=False, title=None, save=False, question=None, no=False, unknown=False, nonce="owned"):
    data = reply(nonce)
    p = data["uiOwnership"]["process"]
    p.update(name=owner, nameHex=owner.encode("mac_roman").hex())
    p["appSpec"].update(name=owner, nameHex=owner.encode("mac_roman").hex())
    data.update(screen={"width": 640, "height": 480, "depth": 32}, modalActive=False,
                frontWindowIsDialogRecord=False, frontWindowIndex=0)
    windows = []
    if save:
        text = question or f'Save changes to the Adobe Photoshop document "{smoke.PRIVATE_TIFF_NAME}" before closing?'
        items = [{"index": 5, "type": "staticText", "text": text,
                  "rect": {"left": 90, "top": 110, "right": 280, "bottom": 130},
                  "liveState": "unavailable", "textSource": "DITL"}]
        for index, label in enumerate(("No" if no else "Don't Save", "Cancel", "Yes" if no else "Save")):
            rect = {"left": 100+index*130, "top": 250, "right": 210+index*130, "bottom": 280}
            items.append({"index": index+1, "type": "button", "text": label,
                          "rect": rect, "enabled": True, "hidden": False, "onScreen": True,
                          "actionable": True, "liveState": "live", "rectSource": "ControlRecord",
                          "textSource": "ControlRecord", "live": {"source": "ControlRecord", "rect": rect,
                          "visible": True, "hilite": 0, "title": label}})
        windows.append(window("Adobe Photoshop", dialog=True, items=items))
        windows[-1]['ptr']='0x00004000'
        data['dialogText']=question_receipt(text)
        data.update(modalActive=True, frontWindowIsDialogRecord=True)
    if unknown:
        windows.append(window("Custom Save Prompt"))
        data.update(modalActive=True)
    if progress:
        windows.append(window("Progress", dialog=True))
        data.update(modalActive=True, frontWindowIsDialogRecord=True)
    if unsharp:
        windows.append(window("Unsharp Mask", dialog=True))
        data.update(modalActive=True, frontWindowIsDialogRecord=True)
    if document:
        windows.append(window(title or smoke.PRIVATE_TIFF_NAME + " @ 6.25% (RGB)", active=active))
    for index, w in enumerate(windows):
        w["index"] = index
    data["windows"] = windows
    result = uidump.Snapshot(data)
    result.foreground_process = uidump.validate_foreground(data, nonce)
    return result


def refusal():
    data = reply()
    data["uiOwnership"].update(status="UNQUALIFIED", reason="foreground-budget")
    try:
        uidump.validate_foreground(data, "owned")
    except uidump.ForegroundBudgetExpired as exc:
        return exc
    raise AssertionError("fixture did not refuse")


@pytest.fixture
def driver(monkeypatch, tmp_path):
    state = SimpleNamespace(now=0.0, values=[], calls=[], clicks=[], actions=[], deadline=60.0,
                            rpc_events=[], rpc_plans={}, pointer=(0, 0))
    monkeypatch.setattr(smoke.time, "monotonic", lambda: state.now)
    def sleep(seconds):
        assert 0 <= seconds <= state.deadline-state.now
        state.now += seconds
    monkeypatch.setattr(smoke.time, "sleep", sleep)
    def read(_dump, *, timeout):
        assert uidump._foreground_requests.get()
        assert 0 < timeout <= state.deadline-state.now
        state.calls.append(timeout)
        value = state.values.pop(0) if len(state.values) > 1 else state.values[0]
        duration = 0.1
        if isinstance(value, tuple):
            value, duration = value
        state.now += duration
        if isinstance(value, BaseException):
            raise value
        return value
    monkeypatch.setattr(uidump, "snapshot", read)
    def action(callback):
        state.actions.append("before")
        result = callback()
        state.actions.append("after")
        return result
    state.runner = SimpleNamespace(dump_dir=tmp_path, action=action, is_running=lambda: True)
    class Client:
        timeout = 30.0
        def rpc(self, name, *args):
            entry = {"method": name, "started": state.now, "timeout": self.timeout}
            state.rpc_events.append(entry)
            assert 0 < self.timeout <= state.deadline - state.now
            plans = state.rpc_plans.get(name, [])
            duration, error = plans.pop(0) if plans else (0.0, None)
            state.now += duration
            entry["finished"] = state.now
            if error is not None:
                raise error
        def mouseMove(self, *point):
            self.rpc("mouseMove", *point)
            state.pointer = point
        def mouseDown(self, button):
            state.clicks.append(state.pointer)
            self.rpc("mouseDown", button)
        def mouseUp(self, button):
            self.rpc("mouseUp", button)
        def captureScreen(self, path):
            self.rpc("captureScreen", path)
            Image.new("RGB", (640, 480), (23, 45, 67)).save(path)
    state.client = Client()
    state.vnc = SimpleNamespace(_client=state.client, canvas_point=lambda *point: point,
                                capture=lambda path: state.client.captureScreen(path))
    state.complete = lambda: smoke._wait_private_filter_complete(state.runner, tmp_path, state.deadline)
    state.discard = lambda: smoke._discard_private_filter_document(
        state.runner, state.vnc, tmp_path, state.deadline)
    state.ledger = lambda name: json.loads((tmp_path / (name + ".json")).read_text())
    return state


def test_background_finder_false_absence_is_refused(driver):
    driver.values.append(snapshot(owner="Finder", document=False))
    with pytest.raises(smoke.ReadinessUnmeasured, match="no qualified Photoshop owner"):
        driver.complete()
    assert len(driver.calls) == 1


def test_progress_with_inactive_document_is_not_completion(driver):
    driver.values.append(snapshot(progress=True, active=False))
    driver.deadline = 3.0
    with pytest.raises(smoke.ReadinessUnmeasured):
        driver.complete()
    assert driver.now >= 3.0
    assert driver.ledger("09-filter-completion")["status"] != "COMPLETED"


def test_progress_then_later_qualified_active_document_completes(driver):
    driver.values.extend([snapshot(progress=True, active=False), snapshot()])
    result = driver.complete()
    assert result.find(title=smoke.PRIVATE_TIFF_NAME + " @ 6.25% (RGB)")
    assert len(driver.calls) == 2
    assert driver.ledger("09-filter-completion")["status"] == "COMPLETED"


def test_late_qualified_reply_never_completes(driver):
    driver.values.append((snapshot(), 60.1))
    with pytest.raises(smoke.ReadinessUnmeasured, match="after its phase deadline"):
        driver.complete()
    assert len(driver.calls) == 1


def test_wrong_fixture_never_completes(driver):
    driver.values.append(snapshot(title=smoke.PRIVATE_TIFF_NAME + ".backup"))
    driver.deadline = 3.0
    with pytest.raises(smoke.ReadinessUnmeasured):
        driver.complete()


def test_completed_refusal_still_gets_post_query_lease_verification(driver):
    driver.values.extend([refusal(), snapshot()])
    def postcheck(callback):
        callback()
        raise smoke.LifecycleLeaseError("owned lease changed after completed refusal")
    driver.runner.action = postcheck
    with pytest.raises(smoke.LifecycleLeaseError):
        driver.complete()
    assert len(driver.calls) == 1


def test_host_timeout_never_replaces_outstanding_query(driver):
    driver.values.extend([(TimeoutError("pending guest query"), 10.0), snapshot()])
    with pytest.raises(smoke.ReadinessUnmeasured, match="no replacement request"):
        driver.complete()
    assert driver.calls == [60.0]


def test_completed_refusal_resets_two_second_absence_candidate(driver):
    driver.values.extend([snapshot(), refusal(), snapshot()])
    driver.deadline = 6.0
    driver.complete()
    assert driver.now >= 2.8
    assert driver.actions.count("before") == driver.actions.count("after")


def test_discard_wrong_owner_never_clicks(driver):
    driver.values.append(snapshot(owner="Finder", save=True, active=False))
    with pytest.raises(smoke.ReadinessUnmeasured):
        driver.discard()
    assert driver.clicks == []


@pytest.mark.parametrize("question", [
    'Delete "NewSheep Filter Bench.tif"?',
    'Save changes to "Other File.tif" before closing?',
    'Save changes to "NewSheep Filter Bench.tif.backup" before closing?',
])
def test_discard_no_in_unrelated_dialog_never_clicks(driver, question):
    driver.values.append(snapshot(save=True, no=True, active=False, question=question))
    with pytest.raises(smoke.ReadinessUnmeasured):
        driver.discard()
    assert driver.clicks == []


def test_unknown_custom_save_dialog_is_refused_without_click(driver):
    driver.values.append(snapshot(unknown=True, active=False))
    with pytest.raises(smoke.ReadinessUnmeasured, match="unknown blocking custom dialog"):
        driver.discard()
    assert driver.clicks == []


def test_discard_click_is_not_a_document_absence_witness(driver):
    driver.values.extend([snapshot(save=True, active=False), snapshot()])
    driver.deadline = 20.0
    with pytest.raises(smoke.ReadinessUnmeasured):
        driver.discard()
    assert len(driver.clicks) == 1
    assert len(driver.calls) > 2
    assert driver.ledger("10-filter-discard")["status"] != "DISCARDED"


def test_discard_requires_later_qualified_absence(driver):
    driver.values.extend([snapshot(save=True, active=False), snapshot(), snapshot(document=False)])
    driver.discard()
    assert len(driver.clicks) == 1
    assert len(driver.calls) == 3
    assert driver.ledger("10-filter-discard")["status"] == "DISCARDED"


def test_discard_without_prompt_still_needs_qualified_absence(driver):
    driver.values.append(snapshot(document=False))
    driver.discard()
    assert driver.clicks == []
    assert driver.ledger("10-filter-discard")["status"] == "DISCARDED"


def test_decoded_changed_pixels_fail_after_shutdown(tmp_path):
    path = tmp_path / "fixture.tif"
    image = Image.new("RGB", (4096, 4096), (20, 40, 60))
    image.save(path, compression="tiff_lzw")
    record = {"decoded_rgb_before": smoke._decoded_tiff_rgb(path)}
    image.putpixel((100, 200), (21, 40, 60))
    image.save(path, compression="tiff_lzw")
    with pytest.raises(RuntimeError, match="persisted changed decoded TIFF pixels"):
        smoke._verify_private_tiff_rgb(record, path)
    assert record["decoded_rgb_unchanged"] is False


def test_metadata_only_change_preserves_decoded_rgb(tmp_path):
    path = tmp_path / "fixture.tif"
    image = Image.new("RGB", (4096, 4096), (20, 40, 60))
    image.save(path, compression="tiff_lzw")
    record = {"decoded_rgb_before": smoke._decoded_tiff_rgb(path)}
    before_encoded = smoke.file_sha256(path)
    tags = TiffImagePlugin.ImageFileDirectory_v2()
    tags[270] = "Metadata changed without changing decoded RGB"
    image.save(path, compression="tiff_lzw", tiffinfo=tags)
    assert smoke.file_sha256(path) != before_encoded
    smoke._verify_private_tiff_rgb(record, path)
    assert record["decoded_rgb_unchanged"] is True


def test_completion_rejects_unrecognized_named_window(driver):
    value = snapshot()
    value.raw["windows"].append(window("Unknown Alert"))
    value = uidump.Snapshot(value.raw)
    value.foreground_process = uidump.validate_foreground(value.raw, "owned")
    driver.values.append(value)
    driver.deadline = 3.0
    with pytest.raises(smoke.ReadinessUnmeasured):
        driver.complete()


def test_discard_incomplete_save_question_never_authorizes_click(driver):
    value = snapshot(save=True, active=False)
    value.raw["dialogText"]["items"][0]["complete"] = False
    driver.values.append(value)
    with pytest.raises(smoke.ReadinessUnmeasured):
        driver.discard()
    assert driver.clicks == []


def test_hidden_fixture_is_not_proven_closed(driver):
    value = snapshot()
    value.windows[0].visible = False
    driver.values.append(value)
    driver.deadline = 3.0
    with pytest.raises(smoke.ReadinessUnmeasured):
        driver.discard()
    assert driver.clicks == []


def test_late_save_prompt_cannot_start_discard_gesture(driver):
    driver.values.append((snapshot(save=True, active=False), 19.0))
    driver.deadline = 20.0
    with pytest.raises(smoke.ReadinessUnmeasured, match="gesture exhausted"):
        driver.discard()
    assert driver.clicks == []


@pytest.mark.parametrize("name", ["Other NewSheep Filter Bench.tif", "NewSheep Filter Bench.tif Copy"])
def test_complete_quoted_filename_operand_must_equal_fixture(driver, name):
    driver.values.append(snapshot(save=True, no=True, active=False,
        question=f'Save changes to the Adobe Photoshop document "{name}" before closing?'))
    with pytest.raises(smoke.ReadinessUnmeasured):
        driver.discard()
    assert driver.clicks == []
    assert all(event["method"] == "captureScreen" for event in driver.rpc_events)


@pytest.mark.parametrize("question", [
    'Save changes to "NewSheep Filter Bench.tif" and "Other.tif" before closing?',
    'Save changes to "NewSheep Filter Bench.tif before closing?',
    'Please save changes to "NewSheep Filter Bench.tif" before closing?',
])
def test_multiple_or_unknown_save_question_variants_never_click(driver, question):
    driver.values.append(snapshot(save=True, active=False, question=question))
    with pytest.raises(smoke.ReadinessUnmeasured):
        driver.discard()
    assert driver.clicks == []
    assert all(event["method"] == "captureScreen" for event in driver.rpc_events)


@pytest.mark.parametrize("question", [
    'Save changes to "NewSheep Filter Bench.tif" before closing?',
    'Save changes to the Adobe Photoshop document “NewSheep Filter Bench.tif” before closing?',
])
def test_supported_complete_save_question_forms(driver, question):
    driver.values.extend([snapshot(save=True, active=False, question=question), snapshot(document=False)])
    driver.deadline = 20.0
    driver.discard()
    assert len(driver.clicks) == 1


def test_delayed_move_never_sends_late_down(driver):
    driver.values.append(snapshot(save=True, active=False))
    driver.deadline = 20.0
    driver.rpc_plans["mouseMove"] = [(17.0, None)]
    with pytest.raises(smoke.ReadinessUnmeasured):
        driver.discard()
    assert [entry["method"] for entry in driver.rpc_events] == ["mouseMove"]
    assert driver.clicks == []
    assert driver.client.timeout == 30.0


@pytest.mark.parametrize("failed", ["mouseDown", "mouseUp"])
def test_pointer_timeout_cleanup_never_rescues_acceptance(driver, failed):
    original = TimeoutError(f"original {failed} timeout")
    driver.values.append(snapshot(save=True, active=False))
    driver.deadline = 20.0
    driver.rpc_plans[failed] = [(0.1, original)]
    with pytest.raises(smoke.ReadinessUnmeasured, match="RPC completion unknown") as caught:
        driver.discard()
    assert caught.value.__cause__ is original
    gesture = driver.ledger("10-filter-discard")["discard_action"]["gesture"]
    assert gesture["release_uncertain"] is True
    assert gesture["pending_rpc"] is True
    assert driver.rpc_events[-1]["method"] == "mouseUp"
    assert len(driver.calls) == 1
    assert driver.client.timeout == 30.0


def test_cleanup_error_preserves_primary_down_failure(driver):
    original = TimeoutError("original Down timeout")
    driver.values.append(snapshot(save=True, active=False))
    driver.deadline = 20.0
    driver.rpc_plans["mouseDown"] = [(0.1, original)]
    driver.rpc_plans["mouseUp"] = [(0.1, TimeoutError("cleanup Up timeout"))]
    with pytest.raises(smoke.ReadinessUnmeasured) as caught:
        driver.discard()
    assert caught.value.__cause__ is original
    gesture = driver.ledger("10-filter-discard")["discard_action"]["gesture"]
    assert "cleanup Up timeout" in gesture["cleanup_release"]


def test_move_timeout_never_releases_button_that_was_not_pressed(driver):
    driver.values.append(snapshot(save=True, active=False))
    driver.deadline = 20.0
    driver.rpc_plans["mouseMove"] = [(0.1, TimeoutError("Move pending"))]
    with pytest.raises(smoke.ReadinessUnmeasured):
        driver.discard()
    assert [entry["method"] for entry in driver.rpc_events] == ["mouseMove"]


def test_discard_preserves_actual_hold_budget(driver):
    driver.values.extend([snapshot(save=True, active=False), snapshot(document=False)])
    driver.deadline = 20.0
    driver.discard()
    down = next(entry for entry in driver.rpc_events if entry["method"] == "mouseDown")
    up = next(entry for entry in driver.rpc_events if entry["method"] == "mouseUp")
    assert up["started"] - down["finished"] == pytest.approx(0.35)


def test_down_latency_cannot_consume_required_hold_budget(driver):
    driver.values.append(snapshot(save=True, active=False))
    driver.deadline = 20.0
    driver.rpc_plans["mouseDown"] = [(16.7, None)]
    with pytest.raises(smoke.ReadinessUnmeasured):
        driver.discard()
    assert [entry["method"] for entry in driver.rpc_events] == ["mouseMove", "mouseDown", "mouseUp"]
    assert driver.ledger("10-filter-discard")["status"] != "DISCARDED"


@pytest.mark.parametrize("phase", ["completion", "discard"])
@pytest.mark.parametrize("when", ["observation", "terminal"])
def test_slow_evidence_write_never_returns_late_success(driver, monkeypatch, phase, when):
    original = smoke._PrivateFilterObservations.persist
    driver.values.extend([snapshot(progress=True, active=False), snapshot()] if phase == "completion"
                         else [snapshot(document=False)])
    driver.deadline = 4.0
    def delayed(self):
        if when == "observation" and self.record["status"] == "OBSERVING":
            driver.now = 4.1
        if when == "terminal" and self.record["status"] in ("COMPLETED", "DISCARDED"):
            driver.now = 4.1
        original(self)
    monkeypatch.setattr(smoke._PrivateFilterObservations, "persist", delayed)
    with pytest.raises(smoke.ReadinessUnmeasured, match="evidence"):
        (driver.complete if phase == "completion" else driver.discard)()


def test_private_document_wait_never_returns_after_slow_success_write(driver, monkeypatch, tmp_path):
    driver.values.append(snapshot())
    driver.deadline = 30.0
    original = Path.write_text
    def delayed(path, text, *args, **kwargs):
        if path.name == "doc-wait.json.partial":
            driver.now = 30.1
        return original(path, text, *args, **kwargs)
    monkeypatch.setattr(Path, "write_text", delayed)
    with pytest.raises(smoke.ReadinessUnmeasured, match="evidence exceeded"):
        smoke._wait_private_photoshop_window(driver.runner, tmp_path,
            title_contains=smoke.PRIVATE_TIFF_NAME, window_class="document", timeout=30.0,
            evidence_stem="doc-wait")


def test_private_baseline_one_pair_keeps_pre_context_and_returns_fresh_authority(driver, tmp_path):
    post = snapshot(nonce="post")
    driver.values.append(post)
    driver.deadline = 30.0
    record = {}
    returned = smoke._observe_private_filter_baseline(driver.runner, driver.vnc, tmp_path,
        driver.deadline, snapshot(nonce="pre"), record)
    assert returned is post and len(record["samples"]) == 1 and len(driver.calls) == 1
    assert len(driver.rpc_events) == 1 and driver.now < 30.0
    assert record["deadline_monotonic"] == 30.0 and record["max_pairs"] == 1
    assert record["status"] == "UNMEASURED" and record["tracker"] == "#3081"
    assert record["input_authority"] == "QUALIFIED" and record["post_nonce"] == "post"
    assert (tmp_path / "06-filter-source.png").read_bytes() == (tmp_path / record["last_frame"]).read_bytes()
    assert (tmp_path / "06-filter-source.json").read_bytes() == (tmp_path / record["last_context"]).read_bytes()
    assert json.loads((tmp_path / "06-filter-source.json").read_text())["nonce"] == "pre"
    assert json.loads((tmp_path / record["post_authority"]).read_text())["nonce"] == "post"
    assert record["samples"][0]["zoom"] == "6.25%" and record["samples"][0]["pixel_status"] == "UNMEASURED"


def test_baseline_late_ready_actual_r2_first_pair_has_room_for_post_authority(driver, tmp_path):
    driver.now = 23.32979662506841
    driver.deadline = 30.0
    driver.rpc_plans["captureScreen"] = [(0.3895, None)]
    post = snapshot(nonce="post")
    driver.values.append((post, 0.9824))
    record = {}
    assert smoke._observe_private_filter_baseline(driver.runner, driver.vnc, tmp_path,
        30.0, snapshot(nonce="pre"), record) is post
    assert driver.now == pytest.approx(24.70169662506841)
    assert len(driver.calls) == 1 and len(driver.rpc_events) == 1
    assert driver.calls[0] <= 30.0 - 23.71929662506841
    assert record["status"] == "UNMEASURED" and record["input_authority"] == "QUALIFIED"


def test_baseline_channel_timeout_is_not_deferred_render_uncertainty(driver, tmp_path):
    driver.deadline = 30.0
    driver.rpc_plans["captureScreen"] = [(0.1, TimeoutError("capture pending"))]
    with pytest.raises(smoke.ReadinessUnmeasured, match="framebuffer request completion unknown"):
        smoke._observe_private_filter_baseline(driver.runner, driver.vnc, tmp_path,
            driver.deadline, snapshot(), {})
    assert len(driver.rpc_events) == 1
    assert driver.calls == []


def test_baseline_lease_precheck_consuming_budget_prevents_frame_request(driver, tmp_path):
    driver.deadline = 30.0
    def delayed(callback):
        driver.now = 30.0
        return callback()
    driver.runner.action = delayed
    with pytest.raises(smoke.ReadinessUnmeasured, match="expired before framebuffer"):
        smoke._observe_private_filter_baseline(driver.runner, driver.vnc, tmp_path,
            driver.deadline, snapshot(), {})
    assert driver.clicks == []
    assert all(event["method"] == "captureScreen" for event in driver.rpc_events)


def test_baseline_final_refusal_never_authorizes_menu_from_old_context(driver, tmp_path):
    driver.deadline = 30.0
    driver.values.append(refusal())
    with pytest.raises(smoke.ReadinessUnmeasured, match="post-capture foreground refused"):
        smoke._observe_private_filter_baseline(driver.runner, driver.vnc, tmp_path,
            driver.deadline, snapshot(), {})
    assert len(driver.calls) == 1
    assert len(driver.rpc_events) == 1


def test_baseline_unreadable_required_capture_is_not_render_deferral(driver, tmp_path):
    driver.deadline = 30.0
    driver.vnc.capture = lambda _path: None
    with pytest.raises(FileNotFoundError):
        smoke._observe_private_filter_baseline(driver.runner, driver.vnc, tmp_path,
            driver.deadline, snapshot(), {})


@pytest.mark.parametrize("color", [(0, 0, 0), (255, 255, 255)])
def test_high_or_low_raw_pixel_change_never_qualifies_or_refutes_private_pixels(tmp_path, color):
    before, after = tmp_path / "before.png", tmp_path / "after.png"
    Image.new("RGB", (640, 480), (0, 0, 0)).save(before)
    Image.new("RGB", (640, 480), color).save(after)
    evidence = smoke._private_filter_pixel_evidence(before, after)
    assert evidence["status"] == "UNMEASURED"
    assert evidence["scope"] == "DIAGNOSTIC_ONLY"
    assert evidence["diagnostic_pixel_rms"] == (0.0 if color == (0, 0, 0) else 255.0)
    assert evidence["diagnostic_changed_fraction"] == (0.0 if color == (0, 0, 0) else 1.0)


def test_unreadable_pixel_capture_remains_actual_earlier_error(tmp_path):
    with pytest.raises(FileNotFoundError):
        smoke._private_filter_pixel_evidence(tmp_path / "absent.png", tmp_path / "other.png")


def test_pixel_capture_geometry_inconsistency_is_not_render_deferral(tmp_path):
    before, after = tmp_path / "before.png", tmp_path / "after.png"
    Image.new("RGB", (640, 480)).save(before)
    Image.new("RGB", (800, 600)).save(after)
    with pytest.raises(smoke.ReadinessUnmeasured, match="viewport geometry"):
        smoke._private_filter_pixel_evidence(before, after)


def completed_evidence(tmp_path):
    Image.new("RGB", (640, 480)).save(tmp_path / "last.png")
    (tmp_path / "last.json").write_text(json.dumps(snapshot().raw))
    endpoint_statuses = {
        "settings": "STRICT_SAME_FRAME_SETTINGS_OBSERVED",
        "filter_dialog_completion": "QUALIFIED_COMPLETION_OBSERVED",
        "discard": "QUALIFIED_FIXTURE_ABSENCE_OBSERVED",
        "quit": "UI_QUIT_HELPER_RETURNED",
        "shutdown": "AUTHENTIC_CLEAN_SHUTDOWN_OBSERVED",
        "nonpersistence": "DECODED_RGB_IDENTICAL_AFTER_CLEAN_SHUTDOWN"}
    result = {"clean_shutdown": True, "filter_workload": {
        "settings": dict(smoke.UNSHARP_SETTINGS),
        "pixel_evidence": {"status": "UNMEASURED", "scope": "DIAGNOSTIC_ONLY", "tracker": "#3081"},
        "endpoints": {name: {"status": status} for name, status in endpoint_statuses.items()}}}
    pixels = {"dimensions": [4096, 4096], "mode": "RGB", "sha256": "a" * 64}
    transport = {"decoded_rgb_unchanged": True, "decoded_rgb_before": pixels,
                 "decoded_rgb_after": dict(pixels), "render_evidence": {
        "status": "UNMEASURED", "tracker": "#3081", "samples": [{"frame": "last.png"}],
        "last_frame": "last.png", "last_context": "last.json"}}
    return result, transport


def test_only_completed_functional_endpoints_reach_dedicated_render_unknown(tmp_path):
    result, transport = completed_evidence(tmp_path)
    with pytest.raises(smoke.FilterEvidenceUnmeasured, match="functional endpoints completed"):
        smoke._defer_private_filter_evidence(result, transport, tmp_path)


@pytest.mark.parametrize("bad", ["workload", "pixel-status", "forged-positive", "render-status",
                                 "settings", "completion", "discard", "quit", "shutdown", "nonpersistence"])
def test_missing_endpoint_or_pixel_status_never_falls_through_to_pass(tmp_path, bad):
    result, transport = completed_evidence(tmp_path)
    workload = result["filter_workload"]
    if bad == "workload":
        del result["filter_workload"]
    elif bad == "pixel-status":
        del workload["pixel_evidence"]["status"]
    elif bad == "forged-positive":
        workload["pixel_evidence"]["status"] = "QUALIFIED"
    elif bad == "render-status":
        del transport["render_evidence"]["status"]
    else:
        key = "filter_dialog_completion" if bad == "completion" else bad
        del workload["endpoints"][key]
    with pytest.raises(RuntimeError) as caught:
        smoke._defer_private_filter_evidence(result, transport, tmp_path)
    assert not isinstance(caught.value, smoke.FilterEvidenceUnmeasured)


@pytest.mark.parametrize("cause", ["lease", "shutdown", "persistence"])
def test_real_terminal_causes_outweigh_deferred_render_unknown(tmp_path, cause):
    result, transport = completed_evidence(tmp_path)
    if cause == "lease":
        result["lease_refusal"] = "owned lease changed"
    elif cause == "shutdown":
        result["clean_shutdown"] = False
    else:
        transport["decoded_rgb_unchanged"] = False
    with pytest.raises(RuntimeError) as caught:
        smoke._defer_private_filter_evidence(result, transport, tmp_path)
    assert not isinstance(caught.value, smoke.FilterEvidenceUnmeasured)


def test_private_render_uncertainty_has_no_environment_pass_override(tmp_path, monkeypatch):
    result, transport = completed_evidence(tmp_path)
    monkeypatch.setenv("NS_E2E_PHOTOSHOP_PIXEL_PASS", "1")
    with pytest.raises(smoke.FilterEvidenceUnmeasured):
        smoke._defer_private_filter_evidence(result, transport, tmp_path)


@pytest.mark.parametrize("raw", [None, 0.0, 255.0])
def test_missing_low_or_high_diagnostics_all_defer_only_after_endpoints(tmp_path, raw):
    result, transport = completed_evidence(tmp_path)
    if raw is not None:
        result["filter_workload"]["pixel_evidence"].update(
            diagnostic_pixel_rms=raw, diagnostic_changed_fraction=0.0 if raw == 0.0 else 1.0)
    with pytest.raises(smoke.FilterEvidenceUnmeasured):
        smoke._defer_private_filter_evidence(result, transport, tmp_path)


def test_final_deferred_call_is_after_rgb_and_before_pass_recording():
    import ast
    tree = ast.parse(Path(smoke.__file__).read_text())
    run = next(node for node in tree.body if isinstance(node, ast.FunctionDef) and node.name == "_run_smoke")
    calls = [(node.func.id, node.lineno) for node in ast.walk(run)
             if isinstance(node, ast.Call) and isinstance(node.func, ast.Name)]
    rgb = max(line for name, line in calls if name == "_verify_private_tiff_rgb")
    deferred = max(line for name, line in calls if name == "_defer_private_filter_evidence")
    passed = max(line for name, line in calls if name == "_record_pass")
    assert rgb < deferred < passed


@pytest.mark.parametrize("name", ["NewSheep  Filter Bench.tif", "NewSheep\tFilter Bench.tif",
                                  "NewSheep Filter Bench.tif ", "NewSheep\u00a0Filter Bench.tif"])
def test_filename_operand_whitespace_is_not_normalized_into_fixture(driver, name):
    driver.values.append(snapshot(save=True, no=True, active=False,
        question=f'Save changes to the Adobe Photoshop document "{name}" before closing?'))
    with pytest.raises(smoke.ReadinessUnmeasured):
        driver.discard()
    assert driver.clicks == []
    assert all(event["method"] == "captureScreen" for event in driver.rpc_events)


def test_whole_original_document_wait_replays_late_ready_without_sampling_exhaustion(driver, tmp_path):
    # Completed refusals can consume most of the original30s. Once ready at
    # the retained r2 time, one frame and one fresh authority read still fit.
    driver.deadline = 30.0
    driver.values.extend([(refusal(), 4.0) for _ in range(5)])
    pre, post = snapshot(nonce="pre"), snapshot(nonce="post")
    driver.values.extend([(pre, 2.07979662506841), (post, 0.9824)])
    driver.rpc_plans["captureScreen"] = [(0.3895, None)]
    record = {}
    returned = smoke._wait_private_photoshop_window(driver.runner, tmp_path,
        title_contains=smoke.PRIVATE_TIFF_NAME, window_class="document", timeout=30.0,
        evidence_stem="doc-wait", baseline_vnc=driver.vnc, baseline_record=record)
    assert returned is post and driver.now == pytest.approx(24.70169662506841)
    assert len(driver.calls) == 7 and len(driver.rpc_events) == 1
    assert record["samples"][0]["started_monotonic"] == pytest.approx(23.32979662506841)
    assert json.loads((tmp_path / "06-filter-source.json").read_text())["nonce"] == "pre"
    assert json.loads((tmp_path / record["post_authority"]).read_text())["nonce"] == "post"


@pytest.mark.parametrize("change", ["psn", "title", "zoom", "pointer", "missing-pointer", "bounds",
                                    "screen", "depth", "inactive", "collapsed", "modal", "same-nonce"])
def test_baseline_newer_changed_context_never_falls_back_to_pre_context(driver, tmp_path, change):
    driver.deadline = 30.0
    pre, value = snapshot(nonce="pre"), snapshot(nonce="post")
    raw = value.raw
    if change == "psn":
        ownership = raw["uiOwnership"]
        ownership["process"]["psn"] = [0, 101]
        for key in ("currentBefore", "frontBefore", "currentAfter", "frontAfter"):
            ownership[key]["psn"] = [0, 101]
    elif change == "title": raw["windows"][0]["title"] = "Other.tif @ 6.25% (RGB)"
    elif change == "zoom": raw["windows"][0]["title"] = smoke.PRIVATE_TIFF_NAME + " @ 12.5% (RGB)"
    elif change == "pointer": raw["windows"][0]["ptr"] = "0x00004002"
    elif change == "missing-pointer": raw["windows"][0].pop("ptr")
    elif change == "bounds": raw["windows"][0]["contentBounds"]["left"] += 1
    elif change == "screen": raw["screen"]["width"] = 800
    elif change == "depth": raw["screen"]["depth"] = 16
    elif change == "inactive": raw["windows"][0]["active"] = False
    elif change == "collapsed": raw["windows"][0]["collapsed"] = True
    elif change == "modal": raw["modalActive"] = True
    elif change == "same-nonce":
        raw["nonce"] = raw["uiOwnership"]["nonce"] = "pre"
    value = uidump.Snapshot(raw)
    value.foreground_process = uidump.validate_foreground(raw, raw["nonce"])
    driver.values.append(value)
    record = {}
    with pytest.raises(smoke.ReadinessUnmeasured):
        smoke._observe_private_filter_baseline(driver.runner, driver.vnc, tmp_path, 30.0, pre, record)
    assert len(driver.calls) == 1 and len(driver.rpc_events) == 1
    assert record["input_authority"] == "REFUSED"
    assert json.loads((tmp_path / "06-filter-source.json").read_text())["nonce"] == "pre"
    assert not (tmp_path / "06-baseline-post-authority.json").exists()


def test_baseline_newer_unqualified_receipt_stops_after_one_query(driver, tmp_path):
    driver.deadline = 30.0
    driver.values.extend([refusal(), snapshot(nonce="post")])
    with pytest.raises(smoke.ReadinessUnmeasured, match="post-capture foreground refused"):
        smoke._observe_private_filter_baseline(driver.runner, driver.vnc, tmp_path, 30.0,
                                              snapshot(nonce="pre"), {})
    assert len(driver.calls) == 1 and len(driver.values) == 1
    assert driver.actions == ["before", "after", "before", "after"]


def test_baseline_unknown_post_query_completion_never_replaced(driver, tmp_path):
    driver.deadline = 30.0
    driver.values.extend([TimeoutError("pending guest request"), snapshot(nonce="post")])
    with pytest.raises(smoke.ReadinessUnmeasured, match="completion is unknown"):
        smoke._observe_private_filter_baseline(driver.runner, driver.vnc, tmp_path, 30.0,
                                              snapshot(nonce="pre"), {})
    assert len(driver.calls) == 1 and len(driver.values) == 1
    assert not (tmp_path / "06-baseline-post-authority.json").exists()


def test_baseline_post_lease_failure_propagates_without_old_authority(driver, tmp_path):
    driver.deadline = 30.0
    driver.values.append(snapshot(nonce="post"))
    actions = []
    failure = RuntimeError("post-query exact lease changed")
    def action(callback):
        value = callback()
        actions.append("completed")
        if len(actions) == 2: raise failure
        return value
    driver.runner.action = action
    with pytest.raises(RuntimeError, match="post-query exact lease changed") as caught:
        smoke._observe_private_filter_baseline(driver.runner, driver.vnc, tmp_path, 30.0,
                                              snapshot(nonce="pre"), {})
    assert caught.value is failure and len(driver.calls) == 1
    assert not (tmp_path / "06-baseline-post-authority.json").exists()


def test_baseline_post_lease_precheck_expiry_issues_no_query(driver, tmp_path):
    driver.deadline = 30.0
    driver.values.append(snapshot(nonce="post"))
    count = []
    def action(callback):
        count.append(True)
        if len(count) == 2: driver.now = 30.0
        return callback()
    driver.runner.action = action
    with pytest.raises(smoke.ReadinessUnmeasured, match="deadline expired before query"):
        smoke._observe_private_filter_baseline(driver.runner, driver.vnc, tmp_path, 30.0,
                                              snapshot(nonce="pre"), {})
    assert driver.calls == [] and len(driver.rpc_events) == 1


def test_baseline_late_post_reply_never_returns_input_authority(driver, tmp_path):
    driver.deadline = 30.0
    driver.values.append((snapshot(nonce="post"), 30.1))
    with pytest.raises(smoke.ReadinessUnmeasured, match="after its phase deadline"):
        smoke._observe_private_filter_baseline(driver.runner, driver.vnc, tmp_path, 30.0,
                                              snapshot(nonce="pre"), {})
    assert len(driver.calls) == 1 and not (tmp_path / "06-baseline-post-authority.json").exists()


@pytest.mark.parametrize("late_file", ["06-baseline-00.json", "06-baseline-post-authority.json",
                                       "06-baseline-render-evidence.json"])
def test_baseline_slow_persistence_cannot_return_late_authority(driver, tmp_path, monkeypatch, late_file):
    driver.deadline = 30.0
    driver.values.append(snapshot(nonce="post"))
    original = Path.write_text
    def delayed(path, *args, **kwargs):
        result = original(path, *args, **kwargs)
        if path.name == late_file: driver.now = 30.1
        return result
    monkeypatch.setattr(Path, "write_text", delayed)
    record = {}
    with pytest.raises(smoke.ReadinessUnmeasured, match="exceeded original document deadline"):
        smoke._observe_private_filter_baseline(driver.runner, driver.vnc, tmp_path, 30.0,
                                              snapshot(nonce="pre"), record)
    assert record["input_authority"] == "REFUSED"
    assert len(driver.calls) == (0 if late_file == "06-baseline-00.json" else 1)


def test_baseline_post_guest_error_propagates_not_render_uncertainty(driver, tmp_path):
    driver.deadline = 30.0
    bad = snapshot(nonce="post")
    bad.raw["dserrCode"]["valueHex"] = "0002"
    driver.values.append(bad)
    with pytest.raises(smoke.CensusUnmeasured, match="guest-error"):
        smoke._observe_private_filter_baseline(driver.runner, driver.vnc, tmp_path, 30.0,
                                              snapshot(nonce="pre"), {})
    assert len(driver.calls) == 1 and not (tmp_path / "06-baseline-post-authority.json").exists()


def test_unsharp_settings_default_and_benchmark_override():
    from sse2e.photoshop_evidence import unsharp_settings

    assert unsharp_settings(None) == {"amount": "50", "radius": "1.0", "threshold": "0"}
    assert unsharp_settings("150/5.0/0") == {"amount": "150", "radius": "5.0", "threshold": "0"}
    for bad in ("150", "150/5/0", "150/5.0/0; rm", "a/b/c"):
        with pytest.raises(ValueError):
            unsharp_settings(bad)
