"""Offline harness contract checks for Stage 2 Unified CD acceptance scenarios."""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys

import pytest

import run_unified_cd_stage2 as stage2
from sse2e import session


CLEAN_LOG = "\n".join([
    "[ARCHITECTURE] architecture=coherent rom=v02.28",
    "[UI-AUTH] AF0-LIVE t_ms=0 phase=0 from=none to=0000",
    "[SYSV] osVersion=0x0922",
    "[READY] desktop settled",
    session.CUDA_UNWIND_MARKER,
    "[UI-AUTH] AF0-LIVE t_ms=30 phase=0 from=ffff to=0000",
    "[SYSV] osVersion=0x0922",
    "[READY] desktop settled",
    session.POWERDOWN_ACK_MARKER,
])


def test_verify_unified_bundle_checks_pins_and_volume_name(tmp_path):
    img = tmp_path / "SheepStation.img"
    img.write_bytes(b"synthetic")
    img_sha = hashlib.sha256(b"synthetic").hexdigest()
    catalog = tmp_path / "upgrade-disc.json"
    catalog.write_text(json.dumps({"media": {"image_sha256": img_sha}}))
    cat_sha = hashlib.sha256(catalog.read_bytes()).hexdigest()
    (tmp_path / "upgrade-disc-pin.json").write_text(json.dumps({
        "image_filename": img.name,
        "image_sha256": img_sha,
        "catalog_sha256": cat_sha,
    }))
    (tmp_path / "manifest.json").write_text(json.dumps({
        "volume_name": "SheepStation",
        "disc_version": 18,
    }))

    info = stage2.verify_unified_bundle(tmp_path)
    assert info["disc_version"] == 18

    (tmp_path / "manifest.json").write_text(json.dumps({"volume_name": "SheepStation Guest Tools"}))
    with pytest.raises(stage2.Stage2ContractError, match="SheepStation"):
        stage2.verify_unified_bundle(tmp_path)


def test_scenario1_enhanced_two_disc_requires_single_restart_and_no_second_boot_staging():
    receipt = {"install_record": {"creator": "SSOS"}}
    res = stage2.verify_scenario1_evidence(
        boot_log_text=CLEAN_LOG,
        final_profile={"os93_setup": None, "stage_guest_tools_on_next_boot": False},
        receipt_verify_result=receipt,
        ro_disk_refusal_observed=True,
    )
    assert res["resets"] == 1
    assert res["dserr"] == "clean"

    with pytest.raises(stage2.Stage2ContractError, match="stage_guest_tools_on_next_boot|second-boot"):
        stage2.verify_scenario1_evidence(
            boot_log_text=CLEAN_LOG,
            final_profile={"os93_setup": None, "stage_guest_tools_on_next_boot": True},
            receipt_verify_result=receipt,
            ro_disk_refusal_observed=True,
        )


def test_scenario2_faithful_atapi_retention_across_update():
    single_boot = CLEAN_LOG.replace(session.CUDA_UNWIND_MARKER + "\n", "")
    res = stage2.verify_scenario2_evidence(
        boot_log_text=single_boot,
        first_insert_event={"route": "atapi", "stamp": {"disc_version": 17}},
        second_insert_event={"route": "atapi", "stamp": {"disc_version": 18}},
        updated_profile={
            "machine_capability": "faithful",
            "runtime_optical_media": "/tmp/guest-tools/sheepstation-guest-tools-1234.img",
        },
    )
    assert res["disc_version_after"] == 18

    with pytest.raises(stage2.Stage2ContractError, match="ATAPI"):
        stage2.verify_scenario2_evidence(
            boot_log_text=single_boot,
            first_insert_event={"route": "atapi", "stamp": {"disc_version": 17}},
            second_insert_event={"route": "transient-disk", "stamp": {"disc_version": 18}},
            updated_profile={"machine_capability": "faithful", "runtime_optical_media": "/tmp/x.img"},
        )


def test_scenario3_occupied_atapi_disk_fallback_fingerprints_and_suspend_refusal():
    running_log = CLEAN_LOG.replace("\n" + session.POWERDOWN_ACK_MARKER, "")
    res = stage2.verify_scenario3_evidence(
        boot_log_text=running_log,
        insert_event={"route": "transient-disk", "disc": "/tmp/sheepstation-disc.img"},
        pre_attach_listing=[{"path": "/tmp/work.dsk", "installed": True, "mount_state": "mounted"}],
        live_fingerprints={
            "timezone": "Australia/Sydney",
            "tz_dialog_text": "Host: AEDT (GMT+11:00, DST on)",
            "NS_GS_FLAG_SHEEPSSL_EFFECTIVE": "1",
            "sheepssl_guide_url": "http://10.0.2.2:4430/",
        },
        suspend_while_attached_error="Detach SheepStation Disc before saving a snapshot or suspending (hle_disk_0 .Disk read-only).",
        detach_event={"event": "sheepstationDiscDetached", "disc": "/tmp/sheepstation-disc.img"},
        post_detach_resume_boot_log=CLEAN_LOG,
    )
    assert res["resume_boot"]["shutdown"] == "clean"

    with pytest.raises(stage2.Stage2ContractError, match="DST-on"):
        stage2.verify_scenario3_evidence(
            boot_log_text=running_log,
            insert_event={"route": "transient-disk", "disc": "/tmp/sheepstation-disc.img"},
            pre_attach_listing=[{"path": "/tmp/work.dsk", "installed": True, "mount_state": "mounted"}],
            live_fingerprints={
                "timezone": "Australia/Sydney",
                "tz_dialog_text": "Host: AEST (GMT+10:00, DST off)",
                "NS_GS_FLAG_SHEEPSSL_EFFECTIVE": "1",
                "sheepssl_guide_url": "http://10.0.2.2:4430/",
            },
            suspend_while_attached_error="Detach SheepStation Disc",
            detach_event={"disc": "/tmp/sheepstation-disc.img"},
            post_detach_resume_boot_log=CLEAN_LOG,
        )

    with pytest.raises(stage2.Stage2ContractError, match="Spike 3"):
        stage2.verify_scenario3_evidence(
            boot_log_text=running_log,
            insert_event={"route": "transient-disk", "disc": "/tmp/sheepstation-disc.img"},
            pre_attach_listing=[{"path": "/tmp/work.dsk", "installed": True, "mount_state": "not-mounted"}],
            live_fingerprints={
                "timezone": "UTC",
                "NS_GS_FLAG_SHEEPSSL_EFFECTIVE": "1",
                "sheepssl_guide_url": "http://10.0.2.2:4430/",
            },
            suspend_while_attached_error="Detach SheepStation Disc",
            detach_event={"disc": "/tmp/sheepstation-disc.img"},
            post_detach_resume_boot_log=CLEAN_LOG,
        )


def test_scenario4_locked_cd_boot_guard():
    res = stage2.verify_scenario4_evidence(
        boot_log_text=CLEAN_LOG,
        guard_report={"boot_volume_is_writable": False, "refused_cleanly": True},
    )
    assert res["dserr"] == "clean"

    with pytest.raises(stage2.Stage2ContractError, match="gt_boot_volume_is_writable"):
        stage2.verify_scenario4_evidence(
            boot_log_text=CLEAN_LOG,
            guard_report={"boot_volume_is_writable": True, "refused_cleanly": True},
        )


def test_stage2_env_strips_ambient_ns_vars_and_requires_product_profile(tmp_path, monkeypatch):
    monkeypatch.setenv("NS_M18_DISK_CLASSIC_IMAGE", "/ambient.img")
    env = stage2.build_stage2_profile_env(tmp_path / "VMs", tmp_path / "SheepShaver", tmp_path / "disc")
    assert "NS_M18_DISK_CLASSIC_IMAGE" not in env
    assert env["NS_GUEST_TOOLS_BUNDLE"] == env["NS_UPGRADE_DISC_BUNDLE"]

    args = stage2.parse_args([
        "--scenario", "scenario1-enhanced-two-disc",
        "--package-binary", "/bin/true",
        "--emulator", "/bin/true",
        "--iso", "/a.iso",
        "--disc", "/disc",
        "--out", "/out",
    ])
    assert args.profile == "newworld-native-product-v0228"


def test_verify_clean_922_boot_log_handles_restored_snapshots():
    restored_log = "\n".join([
        "[SNAPSHOT-RESTORE] status=ok path=/tmp/snap digest=abcd ms=100",
        "[DESKTOP-RESTORED] guest_desktop_ready=1",
        "[UI-AUTH] AF0-LIVE t_ms=10 phase=0 from=none to=0000",
        stage2.session.POWERDOWN_ACK_MARKER,
    ])
    res = stage2.verify_clean_922_boot_log(restored_log, require_shutdown=True, allow_restored=True)
    assert res["restored"] is True
    assert res["dserr"] == "clean"
    assert "bootLogReceipts" in res
    with pytest.raises(stage2.Stage2ContractError, match="rom=v02.28"):
        stage2.verify_clean_922_boot_log(restored_log, require_shutdown=True, allow_restored=False)
    with pytest.raises(stage2.Stage2ContractError, match="READY"):
        stage2.verify_clean_922_boot_log(
            "rom=v02.28\nosVersion=0x0922\n" + restored_log,
            require_shutdown=True,
            allow_restored=False,
        )


def test_simulate_updated_bundle_produces_valid_bumped_bundle(tmp_path):
    src = tmp_path / "src-disc"
    src.mkdir()
    img = src / "sheepstation-disc.img"
    img.write_bytes(b"\x00" * 1024)
    img_sha = hashlib.sha256(img.read_bytes()).hexdigest()
    gt_manifest = {
        "schema": "sheepstation-guest-tools/1",
        "disc_version": 21,
        "volume_name": "SheepStation",
        "components": [{"id": "pointer", "version": 1}],
    }
    gt_bytes = (json.dumps(gt_manifest, indent=2) + "\n").encode("utf-8")
    (src / "guest-tools.json").write_bytes(gt_bytes)
    artifacts = {"pointer": "deadbeef"}
    (src / "guest-tools-bundle.json").write_text(json.dumps({
        "schema": "sheepstation-guest-tools-bundle/1",
        "disc_version": 21,
        "components": {"pointer": 1},
        "manifest_sha256": hashlib.sha256(gt_bytes).hexdigest(),
        "template": img.name,
        "template_sha256": img_sha,
        "artifacts": artifacts,
        "tools_digest": stage2.compute_tools_digest(gt_manifest, artifacts),
    }))
    catalog = {
        "media": {"image_sha256": img_sha},
        "guest_tools": {"disc_version": 21},
    }
    cat_bytes = (json.dumps(catalog, indent=2) + "\n").encode("utf-8")
    (src / "upgrade-disc.json").write_bytes(cat_bytes)
    (src / "upgrade-disc-pin.json").write_text(json.dumps({
        "image_filename": img.name,
        "image_sha256": img_sha,
        "catalog_sha256": hashlib.sha256(cat_bytes).hexdigest(),
    }))

    dst = tmp_path / "updated-disc"
    updated = stage2.simulate_updated_bundle(src, dst)
    assert updated["disc_version"] == 22
    assert updated["image_sha256"] != img_sha

    verified = stage2.verify_unified_bundle(dst)
    assert verified["disc_version"] == 22
    assert verified["image_sha256"] == updated["image_sha256"]
    rec = json.loads((dst / "guest-tools-bundle.json").read_text())
    assert rec["disc_version"] == 22
    assert rec["template_sha256"] == updated["image_sha256"]
    assert rec["manifest_sha256"] == hashlib.sha256((dst / "guest-tools.json").read_bytes()).hexdigest()
    new_gt = json.loads((dst / "guest-tools.json").read_text())
    assert rec["tools_digest"] == stage2.compute_tools_digest(new_gt, artifacts)


def test_stage2_product_passes_tz_and_strips_ns_env(tmp_path, monkeypatch):
    binary = tmp_path / "SheepStation"
    emu = tmp_path / "SheepShaver"
    binary.touch()
    emu.touch()
    monkeypatch.setenv("NS_M18_DISK_CLASSIC", "1")
    adapter = stage2.Stage2Product(
        binary, tmp_path / "VMs", emulator=emu, disc=tmp_path / "disc", tz="Australia/Sydney"
    )
    env = adapter.environment()
    assert "NS_M18_DISK_CLASSIC" not in env
    assert env["TZ"] == "Australia/Sydney"


def test_create_requests_match_native_nvram_eligibility(tmp_path):
    iso = tmp_path / "macos922.iso"
    disk = tmp_path / "system.dsk"

    locked_req = stage2._create_locked_cd_request(iso, name="Locked CD")
    assert locked_req["targetDiskMode"] == "none"
    assert locked_req["diskPath"] == str(iso)
    assert locked_req["nativeNvram"] is False

    import_req = stage2._create_import_request(disk, name="Import", machine_capability="enhanced")
    assert import_req["targetDiskMode"] == "existing"
    assert import_req["targetDiskPath"] == str(disk)
    assert import_req["nativeNvram"] is True


def test_run_unified_cd_stage2_runs_directly_without_pythonpath():
    script = Path(stage2.__file__).resolve()
    env = {k: v for k, v in os.environ.items() if k != "PYTHONPATH"}
    proc = subprocess.run(
        [sys.executable, str(script), "--help"],
        env=env,
        capture_output=True,
        text=True,
        check=False,
        timeout=30,
    )
    assert proc.returncode == 0, proc.stderr
    assert "Stage 2 Unified SheepStation CD acceptance witnesses" in proc.stdout


def test_wait_unified_cd_auto_open_returns_on_auto_open_and_falls_back_on_timeout(tmp_path, monkeypatch):
    class FakeGuard:
        def action(self, fn):
            return fn()

    sentinel_auto = object()
    sentinel_fallback = object()
    calls = []

    def fake_wait_for_window(dump_dir, *, title=None, title_contains=None, window_class=None,
                             require_front_window=False, timeout=30.0, poll=0.5):
        calls.append((dump_dir, title, require_front_window, timeout))
        return sentinel_auto

    monkeypatch.setattr(stage2.uidump, "wait_for_window", fake_wait_for_window)
    monkeypatch.setattr(
        stage2,
        "_open_finder_sequence",
        lambda *args, **kwargs: sentinel_fallback,
    )

    res = stage2._wait_unified_cd_auto_open(FakeGuard(), tmp_path, None, None, timeout=5.0)
    assert res is sentinel_auto
    assert calls == [(tmp_path, "SheepStation", True, 5.0)]

    def fake_wait_timeout(*args, **kwargs):
        raise TimeoutError("timed out")

    monkeypatch.setattr(stage2.uidump, "wait_for_window", fake_wait_timeout)
    res_fallback = stage2._wait_unified_cd_auto_open(FakeGuard(), tmp_path, None, None, timeout=5.0)
    assert res_fallback is sentinel_fallback


def test_launch_session_uses_new_boot_log_when_last_run_exists(tmp_path, monkeypatch):
    home = tmp_path / "vm"
    logs_dir = home / "logs"
    logs_dir.mkdir(parents=True)
    leg1_log = logs_dir / "1001.log"
    leg1_log.write_text("[READY] desktop settled\n")
    leg2_log = logs_dir / "1002.log"
    leg2_log.write_text("[DESKTOP-RESTORED] guest_desktop_ready=1\n[RPC] socket=/tmp/s.sock\n")

    calls = []

    class FakeProc:
        def poll(self):
            return None

    class FakeAdapter:
        console_owner_pid = None

        def launch(self, vm_id, overlays, *, restore_snapshot=None):
            return FakeProc()

    class FakeClient:
        def close(self):
            pass

    class FakeConsole:
        def close(self):
            pass

    monkeypatch.setattr(stage2.apple, "ACTIVE_LAUNCHES", [])
    monkeypatch.setattr(stage2.apple, "cleanup_active_launches", lambda: None)
    monkeypatch.setattr(stage2.apple, "managed_emulator_lease", lambda h: (4242, None))
    monkeypatch.setattr(
        stage2.apple,
        "wait_for_packaged_boot_log",
        lambda h, proc, timeout=120: calls.append(("first", h, timeout)) or leg1_log,
    )
    monkeypatch.setattr(
        stage2.apple,
        "wait_for_new_packaged_boot_log",
        lambda h, prev, proc, timeout=120, expected_generation=2: calls.append(
            ("new", h, prev, timeout, expected_generation)
        ) or leg2_log,
    )
    monkeypatch.setattr(stage2.rpc, "socket_path_from_log", lambda text: "/tmp/s.sock")
    monkeypatch.setattr(stage2.rpc.RpcClient, "connect", lambda sock, timeout=10: FakeClient())
    monkeypatch.setattr(stage2.session, "attach_console", lambda client, expected_peer_pid, timeout=10: FakeConsole())

    # Leg 1: no last_run.log yet -> wait_for_packaged_boot_log
    with stage2._launch_session(FakeAdapter(), "vm1", home, tmp_path / "leg1") as ctx:
        assert ctx.boot_log == leg1_log
    assert calls == [("first", home, 120)]

    # Leg 2: last_run.log points to leg1_log -> wait_for_new_packaged_boot_log(..., expected_generation=1)
    (home / "last_run.log").symlink_to(leg1_log)
    calls.clear()
    with stage2._launch_session(
        FakeAdapter(), "vm1", home, tmp_path / "leg2", restore_snapshot="snap-s2-faithful"
    ) as ctx:
        assert ctx.boot_log == leg2_log
    assert calls == [("new", home, leg1_log.resolve(), 120, 1)]


def test_stage2_owned_launch_retries_transient_lease_miss(tmp_path, monkeypatch, virtual_time):
    virtual_time(stage2)
    boot_log = tmp_path / "boot.log"
    boot_log.write_text("hi\n")

    class FakeProc:
        def __init__(self, rc=None):
            self.rc = rc

        def poll(self):
            return self.rc

    attempts = {"n": 0}

    def flaky_lease(home):
        attempts["n"] += 1
        if attempts["n"] < 3:
            raise stage2.siliconsheep.AcceptanceError("lease not published yet")
        return 9999, None

    monkeypatch.setattr(stage2.apple, "managed_emulator_lease", flaky_lease)
    guard = stage2.Stage2OwnedLaunch(tmp_path, FakeProc(), boot_log)
    assert guard.pid == 9999
    assert attempts["n"] == 3

    # Exited child must propagate immediately without burning the retry window.
    monkeypatch.setattr(
        stage2.apple,
        "managed_emulator_lease",
        lambda home: (_ for _ in ()).throw(stage2.siliconsheep.AcceptanceError("no lease")),
    )
    with pytest.raises(stage2.siliconsheep.AcceptanceError, match="no lease"):
        stage2.Stage2OwnedLaunch(tmp_path, FakeProc(rc=1), boot_log)


def test_wait_app_window_guards_click_and_retries_until_dismissed(tmp_path, monkeypatch, virtual_time):
    virtual_time(stage2)

    class FakeGuard:
        def __init__(self):
            self.actions = 0

        def action(self, fn):
            self.actions += 1
            return fn()

    class FakeConsole:
        def __init__(self):
            self.captures = []

        def capture(self, path):
            self.captures.append(path)

    def make_snap(*, open_app=True):
        from types import SimpleNamespace
        bounds = {"left": 0, "top": 20, "right": 400, "bottom": 300}
        if open_app:
            snap = stage2.uidump.Snapshot({
                "frontWindowIndex": 0,
                "windows": [{
                    "index": 0,
                    "title": "",
                    "visible": True,
                    "active": True,
                    "isDialog": True,
                    "contentBounds": bounds,
                    "structBounds": bounds,
                    "items": [
                        {
                            "index": 1,
                            "type": "staticText",
                            "text": "SheepStation OS 9.3 requires an Enhanced Mac.",
                            "rect": {"left": 10, "top": 10, "right": 300, "bottom": 30},
                        },
                        {
                            "index": 2,
                            "type": "button",
                            "text": "OK",
                            "enabled": True,
                            "rect": {"left": 10, "top": 50, "right": 70, "bottom": 70},
                        },
                    ],
                }],
            })
            snap.foreground_process = SimpleNamespace(
                name="Install SheepStation OS",
                type_hex="4150504c",
                signature_hex="53533933",
            )
            return snap
        snap = stage2.uidump.Snapshot({
            "frontWindowIndex": 0,
            "windows": [{
                "index": 0,
                "title": "Desktop",
                "role": "desktop",
                "visible": True,
                "contentBounds": bounds,
                "structBounds": bounds,
                "items": [],
            }],
        })
        snap.foreground_process = SimpleNamespace(
            name="Finder",
            type_hex="464e4452",
            signature_hex="4d414353",
        )
        return snap

    # Dismisses only after the second click attempt.
    click_count = {"n": 0}
    snapshots = [make_snap(open_app=True)]

    def fake_click_item(console, snap, win, **kwargs):
        click_count["n"] += 1
        assert kwargs == {"text": "OK", "type": "button"}

    def fake_snapshot(guard, ui_dir):
        if snapshots:
            return snapshots.pop(0)
        return make_snap(open_app=(click_count["n"] < 2))

    monkeypatch.setattr(stage2.uidump, "click_item", fake_click_item)
    monkeypatch.setattr(stage2, "_snapshot", fake_snapshot)

    guard = FakeGuard()
    console = FakeConsole()
    res = stage2._wait_app_window(
        guard,
        console,
        tmp_path / "ui",
        tmp_path,
        "os93-faithful-refusal",
        signature_hex="53533933",
        button_text="OK",
        required_substrings=("SheepStation OS 9.3 requires an Enhanced Mac.",),
    )
    assert "SheepStation OS 9.3 requires an Enhanced Mac." in res["text"]
    assert click_count["n"] == 2
    assert guard.actions == 2

    # Refuses to dismiss across all 3 attempts -> raises Stage2ContractError.
    click_count["n"] = 0
    monkeypatch.setattr(stage2, "_snapshot", lambda g, d: make_snap(open_app=True))
    with pytest.raises(stage2.Stage2ContractError, match="did not dismiss"):
        stage2._wait_app_window(
            FakeGuard(),
            FakeConsole(),
            tmp_path / "ui",
            tmp_path,
            "os93-faithful-refusal",
            signature_hex="53533933",
            button_text="OK",
        )
    assert click_count["n"] == 3


def test_wait_runtime_optical_media_polls_until_committed(monkeypatch, virtual_time):
    virtual_time(stage2)
    calls = {"n": 0}

    class FakeAdapter:
        def profile(self, vm_id):
            calls["n"] += 1
            media = None if calls["n"] < 3 else "/tmp/vm/snapshot-optical/abc.img"
            return {"profile": {"id": vm_id, "runtime_optical_media": media}}

    prof = stage2._wait_runtime_optical_media(FakeAdapter(), "vm-1", timeout=5.0)
    assert calls["n"] == 3
    assert prof["runtime_optical_media"] == "/tmp/vm/snapshot-optical/abc.img"


def test_verify_no_os93_writes_closes_real_hfs_reader(tmp_path, monkeypatch):
    disk = tmp_path / "target.dsk"
    disk.write_bytes(b"\x00" * 512)
    opened_readers = []

    real_reader_cls = stage2.hfs.Reader

    def track_reader(path):
        r = real_reader_cls(path)
        opened_readers.append(r)
        return r

    class FakeVolume:
        def __init__(self, paths):
            self._paths = paths

        def catalog_inventory(self):
            return [
                {"parentCNID": 2, "name": Path(p).name, "path": p}
                for p in self._paths
            ]

    monkeypatch.setattr(stage2.hfs, "Reader", track_reader)
    monkeypatch.setattr(stage2.hfs, "parse_apm", lambda reader: [{"type": "Apple_HFS"}])

    monkeypatch.setattr(
        stage2.hfs,
        "select_volume",
        lambda reader, parts: (parts[0], FakeVolume(["/System Folder/Finder"]), []),
    )
    stage2._verify_no_os93_writes(disk)
    assert len(opened_readers) == 1
    assert not hasattr(opened_readers[0], "__exit__")
    assert opened_readers[0].fp.closed

    monkeypatch.setattr(
        stage2.hfs,
        "select_volume",
        lambda reader, parts: (
            parts[0],
            FakeVolume(["/System Folder/Preferences/SheepStation OS Receipt"]),
            [],
        ),
    )
    with pytest.raises(stage2.Stage2ContractError, match="Faithful Mac must not contain OS 9.3 artifact"):
        stage2._verify_no_os93_writes(disk)
    assert len(opened_readers) == 2
    assert opened_readers[1].fp.closed


def test_first_setup_checkbox_value_ignores_scrollbar_and_buttons():
    setup_raw = {
        "frontWindowIndex": 0,
        "windows": [{
            "items": [
                # Scrollbar at smaller top on the right (value=0) must be ignored.
                {
                    "type": "control",
                    "value": 0,
                    "rect": {"left": 388, "top": 47, "right": 404, "bottom": 210},
                },
                # Push button (width > 32) must be ignored.
                {
                    "type": "control",
                    "value": 0,
                    "rect": {"left": 280, "top": 230, "right": 360, "bottom": 250},
                },
                # Second row checkbox (unchecked) at larger top.
                {
                    "type": "control",
                    "rect": {"left": 24, "top": 84, "right": 40, "bottom": 100},
                    "live": {"value": 0},
                },
                # First row checkbox (checked) at top=50, left=24.
                {
                    "type": "control",
                    "rect": {"left": 24, "top": 50, "right": 40, "bottom": 66},
                    "live": {"value": 1},
                },
            ],
        }],
    }
    assert stage2._first_setup_checkbox_value(setup_raw) == 1


def test_check_sheepssl_guide_in_ie5_dismisses_error_dialog_and_quit_prompt(tmp_path, monkeypatch, virtual_time):
    from types import SimpleNamespace

    virtual_time(stage2)
    bounds = {"left": 0, "top": 20, "right": 600, "bottom": 450}

    def snap_ie5_error():
        s = stage2.uidump.Snapshot({
            "frontWindowIndex": 0,
            "windows": [
                {
                    "index": 0,
                    "title": "Error",
                    "visible": True,
                    "active": True,
                    "isDialog": True,
                    "contentBounds": bounds,
                    "structBounds": bounds,
                    "items": [{
                        "index": 1,
                        "type": "button",
                        "text": "OK",
                        "enabled": True,
                        "rect": {"left": 10, "top": 10, "right": 60, "bottom": 30},
                    }],
                },
                {
                    "index": 1,
                    "title": "Install the SheepStation certificate",
                    "visible": True,
                    "active": False,
                    "isDialog": False,
                    "contentBounds": bounds,
                    "structBounds": bounds,
                    "items": [],
                },
            ],
        })
        s.foreground_process = SimpleNamespace(name="Internet Explorer", type_hex="4150504c", signature_hex="4d534945")
        return s

    def snap_ie5_guide():
        s = stage2.uidump.Snapshot({
            "frontWindowIndex": 0,
            "windows": [{
                "index": 0,
                "title": "Install the SheepStation certificate",
                "visible": True,
                "active": True,
                "isDialog": False,
                "contentBounds": bounds,
                "structBounds": bounds,
                "items": [],
            }],
        })
        s.foreground_process = SimpleNamespace(name="Internet Explorer", type_hex="4150504c", signature_hex="4d534945")
        return s

    def snap_ie5_quit_dialog():
        s = stage2.uidump.Snapshot({
            "frontWindowIndex": 0,
            "frontWindowIsDialogRecord": True,
            "windows": [{
                "index": 0,
                "title": "",
                "visible": True,
                "active": True,
                "isDialog": True,
                "contentBounds": bounds,
                "structBounds": bounds,
                "items": [],
            }],
        })
        s.foreground_process = SimpleNamespace(name="Internet Explorer", type_hex="4150504c", signature_hex="4d534945")
        return s

    def snap_finder():
        s = stage2.uidump.Snapshot({
            "frontWindowIndex": 0,
            "windows": [{
                "index": 0,
                "title": "Desktop",
                "role": "desktop",
                "visible": True,
                "contentBounds": bounds,
                "structBounds": bounds,
                "items": [],
            }],
        })
        s.foreground_process = SimpleNamespace(name="Finder", type_hex="464e4452", signature_hex="4d414353")
        return s

    class FakeGuard:
        def action(self, fn):
            return fn()

        def read_text(self, path):
            return "[SHEEPSSL] conn=1 plain_request=\"GET 10.0.2.2 /\" served=index bytes=3773\n"

    class FakeConsole:
        def __init__(self):
            self.keys = []
            self.captures = []

        def key(self, k):
            self.keys.append(k)

        def type_text(self, t, delay=0.04):
            pass

        def capture(self, path):
            self.captures.append(path)

    clicks = []
    snaps = [snap_ie5_error(), snap_ie5_error(), snap_ie5_guide(), snap_ie5_quit_dialog(), snap_finder()]

    monkeypatch.setattr(stage2, "_open_finder_sequence", lambda *a, **kw: None)
    monkeypatch.setattr(stage2, "_snapshot", lambda g, d: snaps.pop(0))
    monkeypatch.setattr(stage2.uidump, "click_item", lambda c, s, w, **kw: clicks.append((w.title, kw)))
    monkeypatch.setattr(stage2.uidump, "qualified_finder_owner", lambda s: s.foreground_process.signature_hex == "4d414353")

    ctx = SimpleNamespace(
        guard=FakeGuard(),
        console=FakeConsole(),
        ui_dir=tmp_path / "ui",
        proc=None,
        boot_log=tmp_path / "boot.log",
        leg_dir=tmp_path,
    )
    res = stage2._check_sheepssl_guide_in_ie5(ctx, "AA:BB", "CC:DD")
    assert res == {"ie5_checked": "verified", "sha1_tbs": "AA:BB", "md5_der": "CC:DD"}
    assert clicks == [("Error", {"text": "OK", "type": "button"})]
    assert "return" in ctx.console.keys
    assert ctx.console.captures == [tmp_path / "sheepssl-guide-ie5.png"]


def test_close_finder_windows_activates_and_closes_windows_behind_desktop(tmp_path, monkeypatch, virtual_time):
    from types import SimpleNamespace

    virtual_time(stage2)
    bounds = {"left": 0, "top": 20, "right": 800, "bottom": 600}
    folder_bounds = {"left": 100, "top": 80, "right": 420, "bottom": 320}

    def finder_snap(windows):
        s = stage2.uidump.Snapshot({
            "frontWindowIndex": 0,
            "windows": windows,
        })
        s.foreground_process = SimpleNamespace(name="Finder", type_hex="464e4452", signature_hex="4d414353")
        return s

    desktop = {
        "index": 0,
        "title": "Desktop",
        "role": "desktop",
        "visible": True,
        "active": True,
        "contentBounds": bounds,
        "structBounds": bounds,
        "items": [],
    }
    folder = {
        "index": 1,
        "title": "Internet Explorer 5",
        "visible": True,
        "active": False,
        "contentBounds": folder_bounds,
        "structBounds": folder_bounds,
        "items": [],
    }
    folder_front = {**folder, "index": 0, "active": True}
    desktop_back = {**desktop, "index": 1, "active": False}

    # Iteration 1: Desktop frontmost above folder -> clicks folder to activate.
    # Iteration 2: folder frontmost -> sends super-w to close folder.
    # Iteration 3: Desktop-only -> returns cleanly.
    snaps = [
        finder_snap([desktop, folder]),
        finder_snap([folder_front, desktop_back]),
        finder_snap([desktop]),
    ]
    events = []

    class FakeGuard:
        def action(self, fn):
            return fn()

    class FakeConsole:
        def key(self, k):
            events.append(("key", k))

    monkeypatch.setattr(stage2, "_snapshot", lambda g, d: snaps.pop(0))
    monkeypatch.setattr(stage2.uidump, "qualified_finder_owner", lambda s: True)
    monkeypatch.setattr(
        stage2.uidump,
        "click_window",
        lambda c, s, w: events.append(("click_window", w.title)),
    )

    stage2._close_finder_windows(FakeGuard(), FakeConsole(), tmp_path / "ui")
    assert events == [("click_window", "Internet Explorer 5"), ("key", "super-w")]


def test_run_live_resolves_symlinked_iso_path(tmp_path, monkeypatch):
    real_iso = tmp_path / "real.iso"
    real_iso.write_bytes(b"iso")
    link_iso = tmp_path / "link.iso"
    link_iso.symlink_to(real_iso)
    disc = tmp_path / "disc"
    disc.mkdir()
    out = tmp_path / "out"

    seen = {}

    monkeypatch.setattr(
        stage2,
        "verify_unified_bundle",
        lambda d: {"bundle_dir": str(d), "image": "x", "image_sha256": "y", "disc_version": 1},
    )
    monkeypatch.setattr(stage2, "run_scenario3", lambda a: seen.setdefault("iso", a.iso))

    args = stage2.parse_args([
        "--scenario", "scenario3-occupied-atapi-disk-fallback",
        "--package-binary", "/bin/true",
        "--emulator", "/bin/true",
        "--iso", str(link_iso),
        "--disc", str(disc),
        "--out", str(out),
    ])
    stage2.run_live(args)
    assert seen["iso"] == real_iso.resolve()


def test_check_sheepssl_guide_in_ie5_retries_once_and_propagates_failure(tmp_path, monkeypatch, virtual_time):
    from types import SimpleNamespace

    virtual_time(stage2)
    bounds = {"left": 0, "top": 20, "right": 600, "bottom": 450}

    def make_snap(sig, title, *, is_dialog=False, role=None):
        s = stage2.uidump.Snapshot({
            "frontWindowIndex": 0,
            "windows": [{
                "index": 0,
                "title": title,
                **({"role": role} if role else {}),
                "visible": True,
                "active": True,
                "isDialog": is_dialog,
                "contentBounds": bounds,
                "structBounds": bounds,
                "items": [],
            }],
        })
        s.foreground_process = SimpleNamespace(name="App", type_hex="4150504c", signature_hex=sig)
        return s

    class FakeGuard:
        def action(self, fn):
            return fn()

        def read_text(self, path):
            return "[SHEEPSSL] conn=1 plain_request=\"GET 10.0.2.2 /\" served=index bytes=3773\n"

    class FakeConsole:
        def key(self, k):
            pass

        def type_text(self, t, delay=0.04):
            pass

        def capture(self, path):
            pass

    ctx = SimpleNamespace(
        guard=FakeGuard(),
        console=FakeConsole(),
        ui_dir=tmp_path / "ui",
        proc=None,
        boot_log=tmp_path / "boot.log",
        leg_dir=tmp_path,
    )

    events = []
    snaps = [
        make_snap("4d534945", "Start"),
        make_snap("4d534945", "Install the SheepStation certificate"),
        make_snap("4d414353", "Desktop", role="desktop"),
    ]

    def flaky_open(*args, **kwargs):
        events.append("open")
        if len(events) == 1:
            raise TimeoutError("transient finder race")

    monkeypatch.setattr(stage2, "_open_finder_sequence", flaky_open)
    monkeypatch.setattr(stage2, "_close_finder_windows", lambda *a, **kw: events.append("close"))
    monkeypatch.setattr(stage2, "_snapshot", lambda g, d: snaps.pop(0))
    monkeypatch.setattr(stage2.uidump, "qualified_finder_owner", lambda s: s.foreground_process.signature_hex == "4d414353")

    res = stage2._check_sheepssl_guide_in_ie5(ctx, "AA:BB", "CC:DD")
    assert res["ie5_checked"] == "verified"
    assert events == ["open", "close", "open"]

    # If the retry also fails, the exception propagates (never returns skipped-not-found).
    monkeypatch.setattr(
        stage2,
        "_open_finder_sequence",
        lambda *a, **kw: (_ for _ in ()).throw(stage2.Stage2ContractError("IE5 missing")),
    )
    with pytest.raises(stage2.Stage2ContractError, match="IE5 missing"):
        stage2._check_sheepssl_guide_in_ie5(ctx, "AA:BB", "CC:DD")


def test_run_scenario1_accepts_finish_93_setup_snapshot_refusal(tmp_path, monkeypatch):
    out = tmp_path / "out"
    s1_dir = out / "scenario1"
    s1_dir.mkdir(parents=True)
    (s1_dir / "boot.log").write_text(CLEAN_LOG)
    (s1_dir / "final.json").write_text(json.dumps({
        "os93_setup": None,
        "stage_guest_tools_on_next_boot": False,
    }))
    (s1_dir / "result.json").write_text(json.dumps({
        "files": {
            "install_record": {"creator": "SSOS"},
            "guest_tools": {k: "ok" for k in ("pointer", "hibernate", "webcam", "settings", "dock")},
        },
        "roDiskSnapshotRefusal": {
            "ok": False,
            "error": "Finish 9.3 setup before saving or suspending a session.",
        },
    }))

    monkeypatch.setattr(stage2.subprocess, "run", lambda cmd, **_kwargs: None)
    args = stage2.parse_args([
        "--scenario", "scenario1-enhanced-two-disc",
        "--package-binary", "/bin/true",
        "--emulator", "/bin/true",
        "--iso", "/a.iso",
        "--disc", "/disc",
        "--out", str(out),
    ])
    verdict = stage2.run_scenario1(args)
    assert verdict["scenario"] == "scenario1-enhanced-two-disc"
    assert verdict["resets"] == 1
    assert (out / "scenario1-verdict.json").is_file()
