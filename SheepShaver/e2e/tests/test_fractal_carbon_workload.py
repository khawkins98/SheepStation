"""Fast offline unit tests for ``run_fractal_carbon_workload.py`` and RPC options."""
from __future__ import annotations

import ast
import json
import struct
from pathlib import Path
from types import SimpleNamespace
from typing import Any

from PIL import Image, ImageDraw
from pyflakes import api as pyflakes_api
from pyflakes.reporter import Reporter
import pytest

import run_fractal_carbon_workload as fc
from sse2e import app_runner, driver as driver_mod, ocr, process_census, uidump

E2E_DIR = Path(__file__).resolve().parents[1]


def _owner_block(
    *,
    nonce: str,
    name: str,
    psn: tuple[int, int],
    type_hex: str,
    sig_hex: str,
    status: str = "QUALIFIED",
) -> dict[str, Any]:
    name_hex = name.encode("mac_roman").hex()
    return {
        "schemaVersion": 1,
        "source": "ProcessManager",
        "nonce": nonce,
        "status": status,
        "reason": "stable-foreground" if status == "QUALIFIED" else "disabled",
        "ticksBegin": 100,
        "ticksEnd": 100,
        "currentBefore": {"psn": list(psn), "err": 0},
        "frontBefore": {"psn": list(psn), "err": 0},
        "currentAfter": {"psn": list(psn), "err": 0},
        "frontAfter": {"psn": list(psn), "err": 0},
        "infoErr": 0,
        "process": {
            "psn": list(psn),
            "name": name,
            "nameHex": name_hex,
            "typeHex": type_hex,
            "signatureHex": sig_hex,
            "launchDate": 500,
            "appSpec": {
                "vRefNum": -3,
                "parID": 2,
                "name": name,
                "nameHex": name_hex,
            },
        },
        "guestBuffer": {
            "mode": "guest-owned-full",
            "ptrHex": "00b80f10",
            "size": 240,
            "allocationReturned": True,
            "allocationErr": 0,
            "spanValid": True,
            "queryCalls": 5,
            "exportChunks": 50,
            "guardsValid": True,
            "disposalAttempted": True,
            "disposalReturned": True,
            "disposalErr": 0,
            "dserrBefore": 0,
            "dserrAfter": 0,
        },
    }


def _census_reply(nonce: str) -> dict[str, Any]:
    return {
        "schemaVersion": 1,
        "backend": "A",
        "nonce": nonce,
        "ticks": 200,
        "modalActive": False,
        "frontWindowIsDialogRecord": False,
        "dserrCode": {
            "address": "0x00000af0",
            "source": "typed guest READ2",
            "view": "guest-low-memory",
            "status": "readable",
            "valueHex": "0000",
        },
        "processCensus": {
            "schemaVersion": 1,
            "source": "ProcessManager",
            "nonce": nonce,
            "sequence": 1,
            "status": "COMPLETE",
            "complete": True,
            "reason": "end-of-list",
            "ticksBegin": 200,
            "ticksEnd": 201,
            "limit": 64,
            "current": {"err": 0, "psn": [0, 200]},
            "front": {"err": 0, "psn": [0, 200]},
            "enumeration": {
                "nextCalls": 3,
                "infoCalls": 2,
                "lastInfoErr": 0,
                "terminalErr": -600,
                "terminalPSN": [0, 0],
            },
            "guestBuffer": {
                "mode": "guest-owned-full",
                "ptrHex": "00b81000",
                "size": 240,
                "allocationReturned": True,
                "allocationErr": 0,
                "spanValid": True,
                "queryCalls": 7,
                "exportChunks": 70,
                "guardsValid": True,
                "disposalAttempted": True,
                "disposalReturned": True,
                "disposalErr": 0,
                "dserrBefore": 0,
                "dserrAfter": 0,
            },
            "processes": [
                {
                    "psn": [0, 100],
                    "name": "Finder",
                    "nameHex": "Finder".encode("mac_roman").hex(),
                    "typeHex": "464e4452",
                    "signatureHex": "4d414353",
                    "launchDate": 100,
                    "appSpec": {
                        "vRefNum": -1,
                        "parID": 30,
                        "name": "Finder",
                        "nameHex": "Finder".encode("mac_roman").hex(),
                    },
                },
                {
                    "psn": [0, 200],
                    "name": fc.APP_NAME,
                    "nameHex": fc.APP_NAME.encode("mac_roman").hex(),
                    "typeHex": "4150504c",
                    "signatureHex": fc.APP_SIGNATURE_HEX,
                    "launchDate": 150,
                    "appSpec": {
                        "vRefNum": -3,
                        "parID": 2,
                        "name": fc.APP_NAME,
                        "nameHex": fc.APP_NAME.encode("mac_roman").hex(),
                    },
                },
            ],
        },
        "windows": [],
    }


def _make_fractal_sample(path: Path, label: str = "sample") -> Path:
    img = Image.new("RGB", (640, 480), (16, 32, 64))
    draw = ImageDraw.Draw(img)
    draw.rectangle((4, 42, 636, 440), fill=(255, 0, 128) if label == "sample" else (0, 200, 100))
    img.save(path, format="PNG")
    return path


def _healthy_fc_log(*, av_delta: int = 123456, skip_opc4: bool = False, cpu_model: str | None = None) -> str:
    extra: list[str] = []
    if cpu_model == "g3":
        extra.extend(
            [
                "[CPU-MODEL] NS_CPU_MODEL=g3 PVR=0x00080000 /cpus/PowerPC,750@0",
                "[OFCI] Gestalt('ppcf')=0x00000003",
            ]
        )
    shut_total = 100 + av_delta
    top_line = (
        "[ALTIVEC-CENSUS] top rank=1 form=vmaddfp route=explicit encoding=4/46 hits=120000 pct_altivec=67.0 pct_bridge=62.0 first_pc=0f75d0dc"
        if (skip_opc4 or av_delta > 0)
        else "[ALTIVEC-CENSUS] top rank=1 form=lvewx route=native-forced encoding=31/71 hits=1 pct_altivec=1.0 pct_bridge=0.5 first_pc=00f113dc"
    )
    return "\n".join(
        [
            "[UI-AUTH] AF0-LIVE t_ms=10 phase=0 from=0000 to=0000",
            "[READY] desktop settled frontApp='Finder' menubar=20 modal=0 ticks=90 (1.5s)",
            "[APP] frontApp='Finder' modal=0 win=0x0001 title='Desktop' ticks=95",
            "[ARCHITECTURE] architecture=coherent vm=on",
            "[VM-STATE] policy=guest-controlled source=default(scope=exact-v02.28/coherent/256MiB) (#1897, #3451)",
            "[VM-STATE] state=guest-controlled source=default(scope=exact-v02.28/coherent/256MiB) (#1897)",
            "[XLATE] VM-SHADOW DECLINED",
            "[JIT-FASTPATH] when=exit state=LIVE probe_hits=100 probe_miss_mask=0 mask_miss_pct=0.0 held_now=none held_while_off=none off_checks=0",
            "[ALTIVEC-CENSUS] armed version=1 pid=9001",
            "[ALTIVEC-CENSUS] phase=ready epoch=0 bridge_total=1000 altivec_total=100 explicit=50 implicit=10 native_forced=40 unknown_op4=0 distinct_forms=10 cpu_ns=100 cpu_time_valid=1 ri_instructions=1000 ri_valid=1",
            f"[ALTIVEC-CENSUS] phase=shutdown-request epoch=0 bridge_total={1000 + av_delta} altivec_total={shut_total} explicit={50 + av_delta} implicit=10 native_forced=40 unknown_op4=0 distinct_forms=20 cpu_ns=500 cpu_time_valid=1 ri_instructions=5000 ri_valid=1",
            top_line,
            *extra,
        ]
    )


# ---- Driver + RPC #3603 options tests --------------------------------------


def test_driver_rpc_transport_options_and_fail_closed_validation(tmp_path):
    calls: list[dict[str, Any]] = []

    class _MockRpc:
        def ui_snapshot(self, nonce=None, **kwargs):
            calls.append({"nonce": nonce, "kwargs": dict(kwargs)})
            raw: dict[str, Any] = {
                "schemaVersion": 1,
                "backend": "A",
                "nonce": nonce or "rpc-1",
                "ticks": 100,
                "dserrCode": {
                    "address": "0x00000af0",
                    "source": "typed guest READ2",
                    "view": "guest-low-memory",
                    "status": "readable",
                    "valueHex": "0000",
                },
                "screen": {"width": 640, "height": 480, "depth": 32},
                "windows": [],
            }
            if kwargs.get("ownership") == "foreground-v1":
                raw["uiOwnership"] = _owner_block(
                    nonce=nonce,
                    name=fc.APP_NAME,
                    psn=(0, 200),
                    type_hex="4150504c",
                    sig_hex=fc.APP_SIGNATURE_HEX,
                )
            if kwargs.get("dialog_text") == "static-v1":
                raw["dialogText"] = {"schemaVersion": 1, "status": "COMPLETE", "nonce": nonce}
            if kwargs.get("contract_phase"):
                raw["contractPhase"] = {"schemaVersion": 1, "phase": kwargs["contract_phase"]}
            return raw

    class _FakeVnc:
        _guest_geometry = None

        def set_guest_geometry(self, w: int, h: int) -> None:
            self._guest_geometry = (w, h)

        def close(self) -> None:
            pass

    class _FakeSess:
        foreground_qualified = True

        def __init__(self) -> None:
            self.snapshot_transport = None

    # 1. Qualified session sets ownership="foreground-v1" and authenticates foreground_process.
    sess = _FakeSess()
    drv = driver_mod.UiDriver(sess, vnc=_FakeVnc(), dump_dir=tmp_path)
    drv.use_rpc_snapshots(_MockRpc())
    snap_fg = drv.snapshot(enforce_guards=False)
    assert calls[-1]["kwargs"] == {
        "ownership": "foreground-v1",
        "backends": ["A"],
        "screenshot": False,
    }
    assert snap_fg.foreground_process is not None
    assert snap_fg.foreground_process.signature_hex == fc.APP_SIGNATURE_HEX

    # 2. dialog_text_snapshots context passes dialog_text="static-v1".
    with uidump.foreground_snapshots(), uidump.dialog_text_snapshots():
        snap_dt = drv.snapshot(enforce_guards=False)
    assert calls[-1]["kwargs"]["dialog_text"] == "static-v1"
    assert snap_dt.raw["dialogText"]["status"] == "COMPLETE"

    # 3. contract_phase parameter propagates cleanly.
    drv.use_rpc_snapshots(_MockRpc(), contract_phase="wp3-stage1-v1")
    snap_cp = drv.snapshot(enforce_guards=False)
    assert calls[-1]["kwargs"]["contract_phase"] == "wp3-stage1-v1"
    assert snap_cp.raw["contractPhase"]["phase"] == "wp3-stage1-v1"

    # 4. Unqualified RPC answer when qualified=True fails closed with CensusUnmeasured.
    class _UnqualifiedRpc:
        def ui_snapshot(self, nonce=None, **kwargs):
            del kwargs
            return {
                "schemaVersion": 1,
                "backend": "A",
                "nonce": nonce,
                "screen": {"width": 640, "height": 480, "depth": 32},
                "windows": [],
                "uiOwnership": {"schemaVersion": 1, "nonce": nonce, "status": "UNQUALIFIED"},
            }

    drv.use_rpc_snapshots(_UnqualifiedRpc(), qualified=True)
    with pytest.raises(process_census.CensusUnmeasured):
        drv.snapshot(enforce_guards=False)


# ---- Parsing, staging, and CarbonLib prep helpers ---------------------------


def test_parse_render_title_canvas_digest_and_census_helpers(tmp_path):
    assert fc.parse_render_title("To run this in parallel, see http://daugerresearch.com/") is None
    assert fc.parse_render_title(
        "Elapsed Time: 14.3 seconds - Achieving 941.7 MegaFlops"
    ) == (14.3, 941.7)

    png_a = _make_fractal_sample(tmp_path / "a.png", "sample")
    png_b = _make_fractal_sample(tmp_path / "b.png", "sample")
    png_c = _make_fractal_sample(tmp_path / "c.png", "other")
    dig_a = fc.compute_canvas_digest(png_a)
    dig_b = fc.compute_canvas_digest(png_b)
    dig_c = fc.compute_canvas_digest(png_c)
    assert dig_a["sha256"] == dig_b["sha256"]
    assert dig_a["sha256"] != dig_c["sha256"]
    assert dig_a["size"] == [632, 398]

    parsed = fc.extract_cpu_and_altivec_receipts(_healthy_fc_log(av_delta=5000, cpu_model="g3"))
    assert parsed["armed"] is True
    assert parsed["unknownOp4"] == 0
    assert parsed["deltaReadyToShutdown"]["altivec_total"] == 5000
    assert len(parsed["appPcForms"]) == 1
    assert any("PVR=0x00080000" in line for line in parsed["cpuIdentityLines"])


def test_prepare_carbonlib16_and_stage_fractal_disc_and_missing_assets(tmp_path):
    with pytest.raises(app_runner.MissingWorkloadAsset):
        fc.prepare_carbonlib16_disk(tmp_path / "no.dsk", tmp_path / "no.bin", tmp_path / "out.dsk")
    src_dsk = tmp_path / "src.dsk"
    src_dsk.write_bytes(b"disk-bytes")
    with pytest.raises(app_runner.MissingWorkloadAsset):
        fc.prepare_carbonlib16_disk(src_dsk, tmp_path / "no.bin", tmp_path / "out.dsk")
    with pytest.raises(app_runner.MissingWorkloadAsset):
        fc.stage_fractal_disc(tmp_path / "no.hqx", tmp_path / "out.img")

    cl_bin = tmp_path / "CarbonLib_1.6_extension.bin"
    header = bytearray(128)
    header[1:11] = b"\x09CarbonLib"
    header[83:91] = struct.pack(">II", 4, 3)
    cl_bin.write_bytes(bytes(header) + b"cl16".ljust(128, b"\0") + b"rsr")
    hqx = tmp_path / "altivecfractalcarbon.hqx"
    hqx.write_bytes(b"hqx")

    replaced: list[tuple] = []

    def fake_run(cmd, **kwargs):
        del kwargs
        assert cmd[0] == "cp", "guest disk images are never mounted on the host"
        Path(cmd[3]).write_bytes(Path(cmd[2]).read_bytes())
        return SimpleNamespace(stdout=b"")

    prep_res = fc.prepare_carbonlib16_disk(
        src_dsk,
        cl_bin,
        tmp_path / "prep.dsk",
        run_fn=fake_run,
        replace_fn=lambda *call: replaced.append(call),
        verify_hfs=False,
    )
    assert prep_res["version"] == "1.6.0"
    assert (tmp_path / "prep.dsk").is_file()
    assert replaced == [(tmp_path / "prep.dsk", fc.CARBONLIB_PATH, b"cl16", b"rsr")]

    staged_src = tmp_path / "cached with spaces.img"
    staged_src.write_bytes(b"apm-hfs")
    dest_img = tmp_path / "fractal-carbon.img"
    st_res = fc.stage_fractal_disc(
        hqx,
        dest_img,
        cache_dir=tmp_path / "cache",
        stage_fn=lambda _src, cache_dir, volume_name: (staged_src, True),
        run_fn=fake_run,
    )
    assert st_res["cacheHit"] is True
    assert dest_img.read_bytes() == b"apm-hfs"


def test_prepare_carbonlib16_skips_replace_when_already_cl16(monkeypatch, tmp_path):
    src_dsk = tmp_path / "ref.dsk"
    src_dsk.write_bytes(b"ref-disk")
    cl_bin = tmp_path / "CarbonLib_1.6_extension.bin"
    cl_bin.write_bytes(b"unused")
    replaced: list[tuple] = []

    def fake_run(cmd, **kwargs):
        del kwargs
        Path(cmd[3]).write_bytes(Path(cmd[2]).read_bytes())
        return SimpleNamespace(stdout=b"")

    monkeypatch.setattr(
        fc,
        "_read_carbonlib_hashes",
        lambda _disk: (
            {
                "dataFork": (10, fc.CARBONLIB16_SHA256),
                "resourceFork": (20, fc.CARBONLIB16_RSRC_SHA256),
            },
            True,
        ),
    )
    res = fc.prepare_carbonlib16_disk(
        src_dsk,
        cl_bin,
        tmp_path / "out.dsk",
        run_fn=fake_run,
        replace_fn=lambda *call: replaced.append(call),
        verify_hfs=True,
    )
    assert res["skippedReplace"] is True
    assert replaced == []
    assert res["sha256"] == fc.CARBONLIB16_SHA256
    assert res["rsrcSha256"] == fc.CARBONLIB16_RSRC_SHA256


# ---- Full build_workload_spec + 3-arm matrix + OCR policy ------------------


def _make_mock_runtime(
    tmp_path: Path,
    *,
    log_text: str,
    use_altivec_enabled: bool = True,
    confirm_title: bool = True,
    raise_ocr_unmeasured: bool = False,
):
    tmp_path.mkdir(parents=True, exist_ok=True)
    disk = tmp_path / "cl16.dsk"
    disk.write_bytes(b"disk")
    disc = tmp_path / "fractal.img"
    disc.write_bytes(b"disc")

    class _FakeRpc:
        def ui_snapshot(self, nonce: str | None = None, **kwargs):
            if kwargs.get("processes") == "census-v1":
                return _census_reply(nonce or "fc-census-1")
            raise AssertionError(f"unexpected direct rpc call: {kwargs}")

    def _window(title: str, *, is_dialog: bool = False) -> dict[str, Any]:
        return {
            "index": 0,
            "title": title,
            "windowClass": "document",
            "isDialog": is_dialog,
            "active": True,
            "visible": True,
            "collapsed": False,
            "contentBounds": {"left": 0, "top": 20, "right": 640, "bottom": 480},
            "structBounds": {"left": 0, "top": 20, "right": 640, "bottom": 480},
            "ptr": "0x0e40de30",
            "items": [
                {
                    "index": 4,
                    "type": "staticText",
                    "rect": {"left": 10, "top": 10, "right": 200, "bottom": 30},
                }
            ],
        }

    def _menubar() -> dict[str, Any]:
        return {
            "height": 20,
            "lastRight": 400,
            "menus": [
                {
                    "id": 128,
                    "role": "apple",
                    "title": "\uf8ff",
                    "enabled": True,
                    "menuLeft": 10,
                    "menuTitleRight": 38,
                    "items": [{"index": 1, "text": "About Parallel Fractal Demo…", "enabled": True}],
                },
                {
                    "id": 129,
                    "title": "File",
                    "enabled": True,
                    "menuLeft": 38,
                    "menuTitleRight": 80,
                    "items": [{"index": 4, "text": "Use AltiVec", "enabled": use_altivec_enabled}],
                },
            ],
            "submenus": [],
        }

    state = {"phase": "launch", "ticks": 0}

    def _make_snap(title: str, *, is_dialog: bool = False, with_dialog_text: bool = False) -> uidump.Snapshot:
        nonce = "snap-n"
        raw: dict[str, Any] = {
            "schemaVersion": 1,
            "backend": "A",
            "nonce": nonce,
            "modalActive": is_dialog,
            "frontWindowIsDialogRecord": is_dialog,
            "frontWindowIndex": 0,
            "windows": [_window(title, is_dialog=is_dialog)],
            "menuBar": _menubar(),
            "screen": {"width": 640, "height": 480, "depth": 32},
        }
        if with_dialog_text:
            raw["dialogText"] = {"schemaVersion": 1, "status": "COMPLETE", "nonce": nonce}
        snap = uidump.Snapshot(raw)
        snap.foreground_process = process_census.Process.parse(_census_reply(nonce)["processCensus"]["processes"][1])
        return snap

    class _Sess:
        def __init__(self, _src, _dump, **kw) -> None:
            self.clone_dest = Path(kw["clone_dest"])
            self.extra_env = dict(kw["extra_env"])
            self.runner = SimpleNamespace(guest_exit_outcome=lambda: {"exit": 0})

        def start(self):
            self.clone_dest.parent.mkdir(parents=True, exist_ok=True)
            self.clone_dest.write_bytes(b"clone")
            return SimpleNamespace(to_dict=lambda: {"emu_pid": 9001, "start": 100})

        def attach_vnc(self, timeout: float = 15.0):
            del timeout
            return SimpleNamespace(close=lambda: None)

        def attach_rpc(self):
            return _FakeRpc()

        def shutdown(self, timeout: float = 90.0):
            del timeout
            return {"exit_code": 0, "powerdown": True}

        def close(self) -> None:
            pass

        def log_text(self) -> str:
            return log_text

    class _Driver:
        def __init__(self, sess, **_kw) -> None:
            self.session = sess

        def use_rpc_snapshots(self, _client) -> None:
            pass

        def capture_screen(self, path: Path) -> Path:
            _make_fractal_sample(Path(path), "sample")
            return Path(path)

        def snapshot(self, enforce_guards: bool = True):
            del enforce_guards
            return _make_snap("Elapsed Time: 14.3 seconds - Achieving 941.7 MegaFlops")

        def key(self, name: str) -> None:
            if name == "return":
                state["phase"] = "done"

        def wait_for(
            self,
            predicate,
            *,
            step: str = "",
            timeout: float = 10.0,
            poll: float = 0.25,
            enforce_guards: bool = True,
        ):
            del timeout, poll
            if step == "fractal_about_dialog_text":
                assert enforce_guards is False
                snap = _make_snap("", is_dialog=True, with_dialog_text=True)
            else:
                assert enforce_guards is True
                snap = _make_snap("Elapsed Time: 14.3 seconds - Achieving 941.7 MegaFlops")
            assert predicate(snap), step
            return snap

        def close(self, close_session: bool = False) -> None:
            del close_session

    class _Finder:
        def __init__(self, _drv) -> None:
            pass

        # No open_volume: it cannot get past Finder windows saved open on the system disk.
        def open_path(self, components, timeout: float = 30.0) -> None:
            assert components == [fc.VOLUME_NAME] and timeout > 0

        def open_app(self, name: str, **_kw):
            assert name == fc.APP_NAME
            return _make_snap("To run this in parallel, see http://daugerresearch.com/")

        def quit_to_finder(self, app_name: str, **_kw) -> None:
            assert app_name == fc.APP_NAME

    def _confirm_ocr(path, region, expected, **_kw):
        if raise_ocr_unmeasured:
            raise ocr.OcrUnmeasured("tesseract unreadable")
        confirmed = confirm_title or ("Parallel" in (expected or ""))
        txt = "Elapsed Time: 14.3 seconds" if (expected == "Elapsed Time:" and confirmed) else "other"
        if "Parallel" in (expected or ""):
            txt = "Parallel Fractal Code Demonstration"
        return ocr.RegionConfirmResult(
            confirmed=confirmed,
            expected=expected,
            result=ocr.RegionOcrResult(text=txt, region=region, raw_result=txt, psm=None, scale=4),
            reason="" if confirmed else "OCR text did not match; confirmed=False is non-refuting",
        )

    prep_receipts = {
        "carbonLib16": {"version": "1.6.0", "sha256": fc.CARBONLIB16_SHA256, "dataSize": 3521150},
        "stagedMedia": {"volumeName": fc.VOLUME_NAME, "cacheHit": True},
    }
    return {
        "disk": disk,
        "disc": disc,
        "prep_receipts": prep_receipts,
        "session_factory": _Sess,
        "driver_factory": lambda s, **kw: _Driver(s, **kw),
        "finder_factory": _Finder,
        "confirm_ocr_fn": _confirm_ocr,
        "select_menu_fn": lambda *_a, **_kw: None,
        "validate_dialog_text_fn": lambda _s, _d: [
            "Parallel Fractal Code Demonstration",
            "by Dean Dauger",
            "http://daugerresearch.com/",
        ],
    }


@pytest.mark.parametrize(
    ("cpu_model", "skip_opc4", "av_delta", "expected_verdict", "expected_exit"),
    [
        (None, False, 400000000, "PASS", 0),   # Arm 1: G4 NEON JIT
        ("g4", True, 800000000, "PASS", 0),     # Arm 2: G4 NS_JIT_SKIP_OPC=4 oracle
        ("g3", False, 0, "PASS", 0),            # Arm 3: G3 scalar zero AltiVec delta
        ("g3", False, 10, "FAIL", 1),           # Arm 3 fail-closed if AltiVec delta != 0
        ("g4", True, 0, "FAIL", 1),             # Arm 2 fail-closed if AltiVec delta == 0
    ],
)
def test_fractal_carbon_arms_pass_and_fail_closed(
    tmp_path, cpu_model, skip_opc4, av_delta, expected_verdict, expected_exit
):
    cfg = fc.FractalCarbonConfig(cpu_model=cpu_model, skip_opc4=skip_opc4)
    rt = _make_mock_runtime(
        tmp_path,
        log_text=_healthy_fc_log(av_delta=av_delta, skip_opc4=skip_opc4, cpu_model=cpu_model),
    )
    spec = fc.build_workload_spec(
        cfg,
        disc_img=rt["disc"],
        prep_receipts=rt["prep_receipts"],
        finder_factory=rt["finder_factory"],
        confirm_ocr_fn=rt["confirm_ocr_fn"],
        select_menu_fn=rt["select_menu_fn"],
        validate_dialog_text_fn=rt["validate_dialog_text_fn"],
    )
    if skip_opc4:
        assert spec.extra_env["NS_JIT_SKIP_OPC"] == "4"
    if cpu_model:
        assert spec.extra_env["NS_CPU_MODEL"] == cpu_model

    res = app_runner.run_app_workload(
        spec,
        tmp_path / f"art-{cpu_model}-{skip_opc4}-{av_delta}",
        source_disk=rt["disk"],
        session_factory=rt["session_factory"],
        driver_factory=rt["driver_factory"],
        await_boot_ready_fn=lambda *_a, **_kw: True,
        await_ready_fn=lambda *_a, **_kw: True,
    )
    assert res["verdict"] == expected_verdict, res.get("error")
    assert res["exit_code"] == expected_exit, res.get("error")
    if expected_verdict == "PASS":
        assert res["render"]["guestElapsedSeconds"] == 14.3
        assert res["render"]["guestMegaFlops"] == 941.7
        assert len(res["render"]["canvas"]["sha256"]) == 64
        assert res["rpcCensus"]["processCount"] == 2
        assert "Parallel Fractal Code Demonstration" in res["aboutDialogText"]["items"]
        assert res["ocrConfirmations"]["renderTitle"]["confirmed"] is True


def test_fractal_carbon_ocr_confirm_never_refute_and_inconclusive(tmp_path):
    # 1. Unmatched OCR (confirmed=False) never refutes a passing run.
    cfg = fc.FractalCarbonConfig()
    rt_miss = _make_mock_runtime(tmp_path / "miss", log_text=_healthy_fc_log(), confirm_title=False)
    spec_miss = fc.build_workload_spec(
        cfg,
        disc_img=rt_miss["disc"],
        prep_receipts=rt_miss["prep_receipts"],
        finder_factory=rt_miss["finder_factory"],
        confirm_ocr_fn=rt_miss["confirm_ocr_fn"],
        select_menu_fn=rt_miss["select_menu_fn"],
        validate_dialog_text_fn=rt_miss["validate_dialog_text_fn"],
    )
    res_miss = app_runner.run_app_workload(
        spec_miss,
        tmp_path / "art-miss",
        source_disk=rt_miss["disk"],
        session_factory=rt_miss["session_factory"],
        driver_factory=rt_miss["driver_factory"],
        await_boot_ready_fn=lambda *_a, **_kw: True,
        await_ready_fn=lambda *_a, **_kw: True,
    )
    assert res_miss["verdict"] == "PASS", res_miss.get("error")
    assert res_miss["ocrConfirmations"]["renderTitle"]["confirmed"] is False

    # 2. OcrUnmeasured scores INCONCLUSIVE (exit 4), never FAIL.
    rt_unm = _make_mock_runtime(tmp_path / "unm", log_text=_healthy_fc_log(), raise_ocr_unmeasured=True)
    spec_unm = fc.build_workload_spec(
        cfg,
        disc_img=rt_unm["disc"],
        prep_receipts=rt_unm["prep_receipts"],
        finder_factory=rt_unm["finder_factory"],
        confirm_ocr_fn=rt_unm["confirm_ocr_fn"],
        select_menu_fn=rt_unm["select_menu_fn"],
        validate_dialog_text_fn=rt_unm["validate_dialog_text_fn"],
    )
    res_unm = app_runner.run_app_workload(
        spec_unm,
        tmp_path / "art-unm",
        source_disk=rt_unm["disk"],
        session_factory=rt_unm["session_factory"],
        driver_factory=rt_unm["driver_factory"],
        await_boot_ready_fn=lambda *_a, **_kw: True,
        await_ready_fn=lambda *_a, **_kw: True,
    )
    assert res_unm["verdict"] == "INCONCLUSIVE"
    assert res_unm["exit_code"] == 4


def test_cli_missing_asset_and_static_contracts(tmp_path):
    art = tmp_path / "cli-art"
    jout = tmp_path / "cli-out.json"
    rc = fc.main(
        [
            "--disk",
            str(tmp_path / "absent.dsk"),
            "--artifacts-dir",
            str(art),
            "--json-out",
            str(jout),
        ]
    )
    assert rc == 4
    assert json.loads((art / "result.json").read_text())["verdict"] == "UNMEASURED"
    assert json.loads(jout.read_text())["exit_code"] == 4

    # Layer-4 runner never imported by sse2e and zero pyflakes issues.
    runner_path = E2E_DIR / "run_fractal_carbon_workload.py"
    for mod_path in (E2E_DIR / "sse2e").rglob("*.py"):
        tree = ast.parse(mod_path.read_text(encoding="utf-8"))
        for node in ast.walk(tree):
            if isinstance(node, ast.Import):
                assert all(alias.name != "run_fractal_carbon_workload" for alias in node.names)
            elif isinstance(node, ast.ImportFrom):
                assert node.module != "run_fractal_carbon_workload"

    class _Collector(Reporter):
        def __init__(self) -> None:
            self.issues: list[str] = []

        def unexpectedError(self, filename, msg):
            self.issues.append(f"{filename}: {msg}")

        def syntaxError(self, filename, msg, lineno, offset, text):
            self.issues.append(f"{filename}:{lineno}: {msg}")

        def flake(self, message):
            self.issues.append(str(message))

    collector = _Collector()
    for target in (runner_path, Path(__file__)):
        pyflakes_api.checkPath(str(target), collector)
    assert collector.issues == []


def test_fractal_cannot_score_render_with_unrelated_foreground(tmp_path):
    rt = _make_mock_runtime(tmp_path, log_text=_healthy_fc_log())

    class LostFocus(rt["finder_factory"]):
        def open_app(self, name, **kwargs):
            snap = super().open_app(name, **kwargs)
            snap.foreground_process = None
            return snap

    spec = fc.build_workload_spec(
        fc.FractalCarbonConfig(), disc_img=rt["disc"], prep_receipts=rt["prep_receipts"],
        finder_factory=LostFocus, confirm_ocr_fn=rt["confirm_ocr_fn"],
        select_menu_fn=rt["select_menu_fn"], validate_dialog_text_fn=rt["validate_dialog_text_fn"])
    result = app_runner.run_app_workload(
        spec, tmp_path / "lost-focus", source_disk=rt["disk"],
        session_factory=rt["session_factory"], driver_factory=rt["driver_factory"],
        await_boot_ready_fn=lambda *_a, **_kw: True, await_ready_fn=lambda *_a, **_kw: True)
    assert result["verdict"] == "FAIL"
    assert "unexpected foreground owner" in result["error"]
    assert not result.get("render")
