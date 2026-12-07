"""Offline controls and mutants for the CLI legacy-no-import NVRAM stage (#3065).

No live guest boots and no Apple assets: exercises real run_nvram.worker(),
run_hilite_persistence.main(), run_installed_target_check.judge(),
sse2e.native_nvram.witness(), sse2e.nvram_storage.inspect(), and sse2e.fast_path.
"""
from __future__ import annotations

from contextlib import nullcontext
import json
from pathlib import Path
import shutil
import struct
from types import SimpleNamespace
import zlib

import pytest

import run_nvram as lane
from sse2e import nvram_storage as store

DEVICE = "0123456789abcdef0123456789abcdef"
FASTPATH_LIVE = (
    "[JIT-FASTPATH] when=exit state=LIVE probe_hits=1000 probe_miss_mask=10 "
    "mask_miss_pct=1.0 held_now=none held_while_off=none off_checks=0"
)
CLEAN_AF0_BLOCK = (
    "[UI-AUTH] AF0-EXIT dserr=0000 status=clean\n"
    "[UI-AUTH] AF0-LIVE t_ms=10 phase=1 from=0000 to=0000\n"
)


def _healthy_log(*, native_wire: bool, vm_declined: bool = True, owner_admitted: bool = True) -> str:
    lines = [
        "[SYSV] osVersion=0x0922",
        "[READY] desktop settled",
        "[VM-STATE] policy=hybrid source=NS_M18_GUEST_VM_OFF=1 (#1897, #3451)",
        "[VM-STATE] state=hybrid",
    ]
    if vm_declined:
        lines.append("[VM-STATE] decision=declined")
    if native_wire and owner_admitted:
        lines.append("[NVRAM-NATIVE-WIRE] OWNER admitted generation=1 raw-hardware carrier")
    lines.extend([
        lane.hilite.POWERDOWN_ACK,
        CLEAN_AF0_BLOCK.strip(),
        FASTPATH_LIVE,
    ])
    return "\n".join(lines) + "\n"


def _build_valid_native_store(identity: str, hilite_rgb: str) -> bytes:
    """Build a syntactically valid native Store matching nvram_storage.decode."""
    bank0 = bytearray(store.BANK_BYTES)
    # Partition 0: 32-byte bank header block (signature 0x5a, 2 * 16 bytes)
    bank0[0] = 0x5A
    bank0[2:4] = struct.pack(">H", 2)
    bank0[20:24] = struct.pack(">I", 1)  # guest generation 1

    # Partition 1: APL,MacOS75 covering the rest of the 8 KiB bank
    apl_offset = 32
    apl_blocks = (store.BANK_BYTES - apl_offset) // 16
    apl_hdr = bytearray(16)
    apl_hdr[0] = 0xA0
    apl_hdr[2:4] = struct.pack(">H", apl_blocks)
    apl_hdr[4:16] = b"APL,MacOS75\x00"
    apl_hdr[1] = store.checksum(bytes(apl_hdr))
    bank0[apl_offset:apl_offset + 16] = apl_hdr

    payload_start = apl_offset + 16
    bank0[payload_start + 0x82:payload_start + 0x88] = bytes.fromhex(hilite_rgb)

    bank0[16:20] = struct.pack(">I", zlib.adler32(bytes(bank0[20:])) & 0xFFFFFFFF)
    bank0[1] = store.checksum(bytes(bank0[:16]))

    raw = bytearray(store.STORE_BYTES)
    raw[0:8] = b"NSNVRAM1"
    raw[8:24] = struct.pack(">IIII", 1, store.HEADER, 2, store.STORE_BYTES - store.HEADER)
    raw[24:32] = (1).to_bytes(8, "big")
    raw[32:64] = identity.encode("ascii")
    raw[128:192] = store.CONTEXT.encode("ascii")
    raw[192:192 + store.BANK_BYTES] = bank0
    digest = store.sha(bytes(raw[:64]) + bytes(64) + bytes(raw[128:])).encode("ascii")
    raw[64:128] = digest
    return bytes(raw)


def _install_fake_run(monkeypatch, tmp_path: Path, config: dict):
    """Patch only the emulator/UI boundary so worker() and hilite.main() run in full."""
    events: list = []

    class FakeRun(lane.hilite.Run):
        def launch(self, ordinal: str) -> None:
            command = lane.hilite.launch_command(
                self.clone, self.profile, f"fake-{ordinal}", self.args.boot_timeout,
                self.ui, self.home, self.args.env, self.args.emulator_args,
            )
            events.append(("launch", ordinal, list(command), str(self.home)))
            log_path = self.artifacts / f"sim-{ordinal}.log"
            log_path.write_text(config["log_text"])
            self.boot_log = log_path
            self.snapshot_cache = SimpleNamespace(raw={}, front_window=lambda: None, windows=[])
            self.result["launches"].append({
                "ordinal": ordinal,
                "command": command,
                "boot_logs": [str(log_path)],
            })
            if config.get("mutate_legacy_during_boot"):
                xpram = self.home / ".sheepshaver_nvram"
                xpram.write_bytes(xpram.read_bytes() + b"mutated")

        def read(self, step: str, **extra) -> dict:
            events.append(("read", step))
            rgb = config["read_rgb"](step)
            record = {
                "step": step,
                "hiliteRGB": rgb,
                "dserr": config.get("dserr", "0000"),
                "front": "Desktop",
                "native_service": config.get("native_service"),
                "boot_log": str(self.boot_log),
                **extra,
            }
            self.result["readings"].append(record)
            return record

        def open_appearance(self):
            events.append(("open_appearance",))
            return self.snapshot_cache, None

        def select_color(self, spec: str, attempts: int = 6) -> dict:
            events.append(("select_color", spec))
            converged = config.get("converged", True)
            color_map = {"Azul": "33339999ffff", "Green": lane.GREEN}
            rgb = config.get("selected_rgb_override") or color_map.get(spec, lane.GREEN)
            entry = {"spec": spec, "name": spec, "index": 1, "converged": converged, "hiliteRGB": rgb}
            self.result["colors"].append(entry)
            return entry

        def close_appearance(self, attempts: int = 3) -> None:
            events.append(("close_appearance",))

        def shutdown(self, ordinal: str) -> None:
            events.append(("shutdown", ordinal))
            if config.get("write_legacy_xpram") is not None:
                (self.home / ".sheepshaver_nvram").write_bytes(config["write_legacy_xpram"])
            self.result.setdefault("shutdowns", []).append(
                {"ordinal": ordinal, "how": "finder-menu", "exit": 0, "powerdown": True}
            )

        def finish_text(self) -> str:
            return self.boot_log.read_text(errors="replace") if self.boot_log else ""

    original_mkdtemp = lane.hilite.tempfile.mkdtemp
    monkeypatch.setattr(
        lane.hilite.tempfile,
        "mkdtemp",
        lambda **kwargs: original_mkdtemp(**{**kwargs, "dir": tmp_path}),
    )
    monkeypatch.setattr(lane.hilite, "Run", FakeRun)
    monkeypatch.setattr(lane.hilite, "free_gib", lambda path: 100.0)
    monkeypatch.setattr(lane.hilite.vnc_driver, "shutdown", lambda: None)
    monkeypatch.setattr(lane.health, "clone_disk", lambda src, dst: shutil.copyfile(src, dst))
    monkeypatch.setattr(lane.health, "selected_profile", lambda disk: "newworld-native-product-v0228")
    monkeypatch.setattr(
        lane.health,
        "_screen_verdict",
        lambda: SimpleNamespace(
            dserr_from_log=lambda text: {"status": "clean", "code": "0000"}
            if "AF0-EXIT dserr=0000" in text else {"status": "unread"}
        ),
    )
    monkeypatch.setattr(
        lane.modal_alert,
        "classify",
        lambda snap: SimpleNamespace(alert=False, kind=None, reason=None),
    )
    monkeypatch.setattr(
        lane,
        "Monitor",
        lambda *args: nullcontext(SimpleNamespace(errors=[], launch=None)),
    )
    return events


def _run_legacy_phase(monkeypatch, tmp_path: Path, disk: Path, bundle: Path, *,
                      legacy_rgb: str = lane.GREEN,
                      legacy_xpram: bytes | None = b"\x5a" * 8192,
                      vm_declined: bool = True,
                      converged: bool = True,
                      native_wire_leak: bool = False):
    legacy_dir = tmp_path / "legacy"
    legacy_dir.mkdir(parents=True, exist_ok=True)
    monkeypatch.setattr(
        lane,
        "handoff",
        lambda: {"schema": 1, "bundle": str(bundle), "device": None, "engine_args": []},
    )
    events = _install_fake_run(monkeypatch, tmp_path, {
        "log_text": _healthy_log(native_wire=native_wire_leak, vm_declined=vm_declined),
        "read_rgb": lambda step: lane.LAVENDER if "initial" in step else legacy_rgb,
        "write_legacy_xpram": legacy_xpram,
        "converged": converged,
        "selected_rgb_override": legacy_rgb if legacy_rgb == lane.LAVENDER else None,
    })
    args = SimpleNamespace(
        stage="legacy-no-import",
        phase="legacy",
        system=disk,
        artifacts=legacy_dir,
        legacy_home=None,
        legacy_receipt=None,
    )
    rc = lane.worker(args)
    return rc, legacy_dir, events


def _run_native_phase(monkeypatch, tmp_path: Path, system: Path, bundle: Path,
                      legacy_home: Path | None, legacy_receipt: Path | None, *,
                      native_rgb: str = lane.LAVENDER,
                      store_rgb: str | None = None,
                      native_service: dict | None = None,
                      owner_admitted: bool = True,
                      vm_declined: bool = True,
                      mutate_legacy_during_boot: bool = False):
    native_dir = tmp_path / "native"
    native_dir.mkdir(parents=True, exist_ok=True)
    state_dir = bundle / "nvram-state"
    state_dir.mkdir(parents=True, exist_ok=True)
    (state_dir / "state.v1").write_bytes(
        _build_valid_native_store(DEVICE, store_rgb or native_rgb)
    )
    engine_args = [
        "--nvram-id", DEVICE,
        "--nvram-context-sha256", store.CONTEXT,
        "--nvram-store-dir", str(state_dir),
        "--nvram-transition-fd", "64",
    ]
    monkeypatch.setattr(
        lane,
        "handoff",
        lambda: {"schema": 1, "bundle": str(bundle), "device": DEVICE, "engine_args": engine_args},
    )
    service = (
        {"status": "readable", "valueHex": "000f00a8"}
        if native_service is None else native_service
    )
    events = _install_fake_run(monkeypatch, tmp_path, {
        "log_text": _healthy_log(
            native_wire=True, vm_declined=vm_declined, owner_admitted=owner_admitted
        ),
        "read_rgb": lambda step: native_rgb,
        "native_service": service,
        "mutate_legacy_during_boot": mutate_legacy_during_boot,
    })
    args = SimpleNamespace(
        stage="legacy-no-import",
        phase="native",
        system=system,
        artifacts=native_dir,
        legacy_home=legacy_home,
        legacy_receipt=legacy_receipt,
    )
    rc = lane.worker(args)
    return rc, native_dir, events


def test_parent_dispatches_exact_legacy_and_native_phase_arguments(monkeypatch, tmp_path):
    binary, app, disk = [tmp_path / n for n in ("engine", "app", "source.dsk")]
    for path in (binary, app, disk):
        path.write_bytes(b"host fixture, no guest")
    monkeypatch.setattr(lane, "BINARY", binary)
    monkeypatch.setattr(
        lane.subprocess,
        "check_output",
        lambda command, **_: "" if "status" in command else "fixture-head",
    )
    calls = []

    def fake_run(command, **_):
        if command[0].endswith("check-build-fresh.sh"):
            return SimpleNamespace(returncode=0)
        calls.append(list(command))
        return SimpleNamespace(returncode=0)

    monkeypatch.setattr(lane.subprocess, "run", fake_run)
    root = tmp_path / "evidence"
    rc = lane.main([
        "--system", str(disk),
        "--app", str(app),
        "--artifacts", str(root),
        "--stages", "legacy-no-import",
    ])
    assert rc == 0
    assert len(calls) == 2

    legacy_cmd, native_cmd = calls
    stage_dir = root / "legacy-no-import"
    bundle = stage_dir / "vm.sheepvm"

    assert legacy_cmd[:5] == [str(app), "--nvram-exec", "--bundle", str(bundle), "--legacy"]
    assert legacy_cmd[legacy_cmd.index("--phase") + 1] == "legacy"
    assert legacy_cmd[legacy_cmd.index("--system") + 1] == str(disk)
    assert legacy_cmd[legacy_cmd.index("--artifacts") + 1] == str(stage_dir / "legacy")
    assert "--legacy-home" not in legacy_cmd
    assert "--legacy-receipt" not in legacy_cmd

    assert native_cmd[:5] == [str(app), "--nvram-exec", "--bundle", str(bundle), "--create"]
    assert native_cmd[native_cmd.index("--phase") + 1] == "native"
    assert native_cmd[native_cmd.index("--system") + 1] == str(disk)
    assert native_cmd[native_cmd.index("--system") + 1] != str(stage_dir / "legacy/kept/target.dsk")
    assert native_cmd[native_cmd.index("--artifacts") + 1] == str(stage_dir / "native")
    assert native_cmd[native_cmd.index("--legacy-home") + 1] == str(stage_dir / "legacy/kept/home")
    assert native_cmd[native_cmd.index("--legacy-receipt") + 1] == str(
        stage_dir / "legacy/legacy-contrast.json"
    )


def test_parent_stops_before_native_when_legacy_phase_fails(monkeypatch, tmp_path):
    binary, app, disk = [tmp_path / n for n in ("engine", "app", "source.dsk")]
    for path in (binary, app, disk):
        path.write_bytes(b"host fixture, no guest")
    monkeypatch.setattr(lane, "BINARY", binary)
    monkeypatch.setattr(
        lane.subprocess,
        "check_output",
        lambda command, **_: "" if "status" in command else "fixture-head",
    )
    calls = []

    def fake_run(command, **_):
        if command[0].endswith("check-build-fresh.sh"):
            return SimpleNamespace(returncode=0)
        calls.append(list(command))
        return SimpleNamespace(returncode=1)

    monkeypatch.setattr(lane.subprocess, "run", fake_run)
    root = tmp_path / "evidence"
    rc = lane.main([
        "--system", str(disk),
        "--app", str(app),
        "--artifacts", str(root),
        "--stages", "legacy-no-import",
    ])
    assert rc == 1
    assert len(calls) == 1
    assert calls[0][calls[0].index("--phase") + 1] == "legacy"


def test_positive_path_contrasting_legacy_green_to_native_lavender_passes(monkeypatch, tmp_path):
    disk = tmp_path / "source.dsk"
    disk.write_bytes(b"fixture-disk")
    bundle = tmp_path / "vm.sheepvm"
    bundle.mkdir()
    xpram_bytes = b"\x42" * 8192

    rc_legacy, legacy_dir, legacy_events = _run_legacy_phase(
        monkeypatch, tmp_path, disk, bundle, legacy_rgb=lane.GREEN, legacy_xpram=xpram_bytes
    )
    assert rc_legacy == 0

    # Legacy phase must use wire-off and genuine Appearance UI interaction.
    legacy_launch = next(ev for ev in legacy_events if ev[0] == "launch")
    assert legacy_launch[1] == "boot"
    assert "NS_NVRAM_NATIVE_WIRE=0" in legacy_launch[2]
    assert "--nvram-id" not in legacy_launch[2]
    assert ("open_appearance",) in legacy_events
    assert ("select_color", "Azul") in legacy_events
    assert ("select_color", "Green") in legacy_events
    assert ("close_appearance",) in legacy_events

    receipt_path = legacy_dir / "legacy-contrast.json"
    assert receipt_path.is_file()
    receipt = json.loads(receipt_path.read_text())
    assert receipt["hiliteRGB"] == lane.GREEN
    assert receipt["legacy_sha256"] == store.sha(xpram_bytes)
    assert receipt["legacy_size"] == len(xpram_bytes)

    retained_home = legacy_dir / "kept/home"
    assert (retained_home / ".sheepshaver_nvram").read_bytes() == xpram_bytes
    legacy_json = json.loads((legacy_dir / "guest/hilite-persistence.json").read_text())
    assert legacy_json["launches"][0]["bootLogReceipts"]["jitFastPathState"] == "LIVE"

    rc_native, native_dir, native_events = _run_native_phase(
        monkeypatch, tmp_path, disk, bundle,
        retained_home, receipt_path, native_rgb=lane.LAVENDER,
    )
    assert rc_native == 0

    native_launch = next(ev for ev in native_events if ev[0] == "launch")
    assert native_launch[1] == "first-native"
    assert "NS_NVRAM_NATIVE_WIRE=1" in native_launch[2]
    assert f"HOME={retained_home.resolve()}" in native_launch[2]
    assert "--nvram-id" in native_launch[2]
    assert (retained_home / ".sheepshaver_nvram").read_bytes() == xpram_bytes

    native_json = json.loads((native_dir / "guest/hilite-persistence.json").read_text())
    assert native_json["legacy_no_import"]["legacy_hiliteRGB"] == lane.GREEN
    assert native_json["legacy_no_import"]["native_hiliteRGB"] == lane.LAVENDER
    assert native_json["legacy_no_import"]["contrasted"] is True
    assert native_json["legacy_no_import"]["legacy_bytes_unchanged"] is True
    assert native_json["launches"][0]["bootLogReceipts"]["jitFastPathState"] == "LIVE"
    witness = json.loads((native_dir / "storage-witness.json").read_text())
    assert witness["hiliteRGB"] == lane.LAVENDER


def test_import_mutant_native_returning_contrasting_legacy_color_fails(monkeypatch, tmp_path):
    """Negative control: if native boot imports the contrasting legacy Green, MUST FAIL."""
    disk = tmp_path / "source.dsk"
    disk.write_bytes(b"fixture-disk")
    bundle = tmp_path / "vm.sheepvm"
    bundle.mkdir()

    rc_legacy, legacy_dir, _ = _run_legacy_phase(
        monkeypatch, tmp_path, disk, bundle, legacy_rgb=lane.GREEN
    )
    assert rc_legacy == 0

    rc_native, native_dir, _ = _run_native_phase(
        monkeypatch, tmp_path, disk, bundle,
        legacy_dir / "kept/home", legacy_dir / "legacy-contrast.json",
        native_rgb=lane.GREEN,
    )
    assert rc_native == 1
    result = json.loads((native_dir / "guest/hilite-persistence.json").read_text())
    assert result["verdict"] == "FAIL"
    assert any("GuestFailure:" in err and lane.GREEN in err for err in result["harness_errors"])


def test_non_contrasting_legacy_mutant_staying_lavender_fails(monkeypatch, tmp_path):
    """Mutant: legacy boot stays factory lavender (no contrast) -> legacy phase MUST FAIL."""
    disk = tmp_path / "source.dsk"
    disk.write_bytes(b"fixture-disk")
    bundle = tmp_path / "vm.sheepvm"
    bundle.mkdir()

    rc_legacy, legacy_dir, _ = _run_legacy_phase(
        monkeypatch, tmp_path, disk, bundle, legacy_rgb=lane.LAVENDER
    )
    assert rc_legacy == 1
    assert not (legacy_dir / "legacy-contrast.json").exists()
    result = json.loads((legacy_dir / "guest/hilite-persistence.json").read_text())
    assert result["verdict"] == "FAIL"
    assert any("GuestFailure:" in err and "lavender" in err.lower() for err in result["harness_errors"])


def test_non_contrasting_legacy_receipt_rejected_before_native_launch(monkeypatch, tmp_path):
    """Native phase must refuse a non-contrasting lavender receipt before booting any guest."""
    disk = tmp_path / "source.dsk"
    disk.write_bytes(b"fixture-disk")
    bundle = tmp_path / "vm.sheepvm"
    bundle.mkdir()
    legacy_home = tmp_path / "legacy-home"
    legacy_home.mkdir()
    raw = b"\x11" * 8192
    (legacy_home / ".sheepshaver_nvram").write_bytes(raw)
    receipt = tmp_path / "legacy-contrast.json"
    receipt.write_text(json.dumps({
        "schema": 1,
        "hiliteRGB": lane.LAVENDER,
        "legacy_sha256": store.sha(raw),
        "legacy_size": len(raw),
    }))

    rc_native, native_dir, events = _run_native_phase(
        monkeypatch, tmp_path, disk, bundle, legacy_home, receipt, native_rgb=lane.LAVENDER
    )
    assert rc_native == 1
    assert not any(ev[0] == "launch" for ev in events)
    result = json.loads((native_dir / "guest/hilite-persistence.json").read_text())
    assert result["verdict"] == "FAIL"


def test_legacy_file_mutation_during_native_phase_fails(monkeypatch, tmp_path):
    """Mutation control: changing legacy XPRAM bytes during native phase MUST FAIL."""
    disk = tmp_path / "source.dsk"
    disk.write_bytes(b"fixture-disk")
    bundle = tmp_path / "vm.sheepvm"
    bundle.mkdir()

    rc_legacy, legacy_dir, _ = _run_legacy_phase(
        monkeypatch, tmp_path, disk, bundle, legacy_rgb=lane.GREEN
    )
    assert rc_legacy == 0

    rc_native, native_dir, _ = _run_native_phase(
        monkeypatch, tmp_path, disk, bundle,
        legacy_dir / "kept/home", legacy_dir / "legacy-contrast.json",
        native_rgb=lane.LAVENDER,
        mutate_legacy_during_boot=True,
    )
    assert rc_native == 1
    result = json.loads((native_dir / "guest/hilite-persistence.json").read_text())
    assert result["verdict"] == "FAIL"
    assert any("GuestFailure:" in err and "modified legacy XPRAM" in err for err in result["harness_errors"])


def test_legacy_file_mutation_across_transition_fails_before_native_launch(monkeypatch, tmp_path):
    """If legacy XPRAM bytes drift between legacy shutdown and native launch, refuse before boot."""
    disk = tmp_path / "source.dsk"
    disk.write_bytes(b"fixture-disk")
    bundle = tmp_path / "vm.sheepvm"
    bundle.mkdir()

    rc_legacy, legacy_dir, _ = _run_legacy_phase(
        monkeypatch, tmp_path, disk, bundle, legacy_rgb=lane.GREEN
    )
    assert rc_legacy == 0
    (legacy_dir / "kept/home/.sheepshaver_nvram").write_bytes(b"\x99" * 8192)

    rc_native, native_dir, events = _run_native_phase(
        monkeypatch, tmp_path, disk, bundle,
        legacy_dir / "kept/home", legacy_dir / "legacy-contrast.json",
        native_rgb=lane.LAVENDER,
    )
    assert rc_native == 1
    assert not any(ev[0] == "launch" for ev in events)


def test_missing_receipt_or_native_witnesses_are_unmeasured_and_vm_decline_fails(monkeypatch, tmp_path):
    disk = tmp_path / "source.dsk"
    disk.write_bytes(b"fixture-disk")
    bundle = tmp_path / "vm.sheepvm"
    bundle.mkdir()

    # Legacy without VM-decline -> FAIL
    rc_bad_vm, _, _ = _run_legacy_phase(
        monkeypatch, tmp_path / "no-decline", disk, bundle, vm_declined=False
    )
    assert rc_bad_vm == 1

    # Legacy without .sheepshaver_nvram written -> FAIL
    rc_no_file, _, _ = _run_legacy_phase(
        monkeypatch, tmp_path / "no-xpram", disk, bundle, legacy_xpram=None
    )
    assert rc_no_file == 1

    # Good legacy baseline for native witness controls
    base = tmp_path / "base"
    base.mkdir()
    rc_legacy, legacy_dir, _ = _run_legacy_phase(
        monkeypatch, base, disk, bundle, legacy_rgb=lane.GREEN
    )
    assert rc_legacy == 0

    # Missing receipt -> UNMEASURED (3), no guest launched
    m1 = tmp_path / "no-receipt"
    m1.mkdir()
    rc, _, events = _run_native_phase(
        monkeypatch, m1, disk, bundle,
        legacy_dir / "kept/home", None,
    )
    assert rc == 3 and not any(ev[0] == "launch" for ev in events)

    # Zero native service -> UNMEASURED (3)
    m2 = tmp_path / "zero-svc"
    m2.mkdir()
    rc, _, _ = _run_native_phase(
        monkeypatch, m2, disk, bundle,
        legacy_dir / "kept/home", legacy_dir / "legacy-contrast.json",
        native_service={"status": "readable", "valueHex": "00000000"},
    )
    assert rc == 3

    # Missing OWNER admitted -> UNMEASURED (3)
    m3 = tmp_path / "no-owner"
    m3.mkdir()
    rc, _, _ = _run_native_phase(
        monkeypatch, m3, disk, bundle,
        legacy_dir / "kept/home", legacy_dir / "legacy-contrast.json",
        owner_admitted=False,
    )
    assert rc == 3

    # Native storage bank containing legacy GREEN instead of LAVENDER -> GuestFailure
    m4 = tmp_path / "store-mutant"
    m4.mkdir()
    with pytest.raises(lane.hilite.GuestFailure, match="bank-content witness"):
        _run_native_phase(
            monkeypatch, m4, disk, bundle,
            legacy_dir / "kept/home", legacy_dir / "legacy-contrast.json",
            native_rgb=lane.LAVENDER,
            store_rgb=lane.GREEN,
        )


def test_legacy_wire_leak_and_appearance_non_convergence_fail(monkeypatch, tmp_path):
    disk = tmp_path / "source.dsk"
    disk.write_bytes(b"fixture-disk")
    bundle = tmp_path / "vm.sheepvm"
    bundle.mkdir()

    rc_leak, leak_dir, _ = _run_legacy_phase(
        monkeypatch, tmp_path / "leak", disk, bundle, native_wire_leak=True
    )
    assert rc_leak == 1
    assert not (leak_dir / "legacy-contrast.json").exists()

    rc_noconv, noconv_dir, _ = _run_legacy_phase(
        monkeypatch, tmp_path / "noconv", disk, bundle, converged=False
    )
    assert rc_noconv == 1
    assert not (noconv_dir / "legacy-contrast.json").exists()


def test_authenticate_legacy_store_rejects_empty_symlink_fifo_oversized_and_hardlink(tmp_path):
    import os

    empty_home = tmp_path / "empty"
    empty_home.mkdir()
    (empty_home / ".sheepshaver_nvram").write_bytes(b"")
    with pytest.raises(ValueError, match="non-empty regular file"):
        lane.authenticate_legacy_store(empty_home)

    sym_home = tmp_path / "symlink"
    sym_home.mkdir()
    target = tmp_path / "real.bin"
    target.write_bytes(b"x" * 16)
    (sym_home / ".sheepshaver_nvram").symlink_to(target)
    with pytest.raises(OSError):
        lane.authenticate_legacy_store(sym_home)

    fifo_home = tmp_path / "fifo"
    fifo_home.mkdir()
    os.mkfifo(fifo_home / ".sheepshaver_nvram")
    with pytest.raises(ValueError, match="non-empty regular file"):
        lane.authenticate_legacy_store(fifo_home)

    big_home = tmp_path / "oversized"
    big_home.mkdir()
    (big_home / ".sheepshaver_nvram").write_bytes(b"z" * (lane.LEGACY_XPRAM_MAX_BYTES + 1))
    with pytest.raises(ValueError, match="non-empty regular file"):
        lane.authenticate_legacy_store(big_home)

    hardlink_home = tmp_path / "hardlink"
    hardlink_home.mkdir()
    hardlink_src = tmp_path / "hardlink-src.bin"
    hardlink_src.write_bytes(b"h" * 64)
    os.link(hardlink_src, hardlink_home / ".sheepshaver_nvram")
    with pytest.raises(ValueError, match="non-empty regular file"):
        lane.authenticate_legacy_store(hardlink_home)


@pytest.mark.parametrize("raw_content", [
    "{not-valid-json",
    json.dumps(["not", "an", "object"]),
    json.dumps("not-an-object"),
])
def test_load_legacy_receipt_rejects_unreadable_or_non_object_json(tmp_path, raw_content):
    legacy_home = tmp_path / "legacy-home"
    legacy_home.mkdir()
    (legacy_home / ".sheepshaver_nvram").write_bytes(b"\x22" * 64)
    receipt = tmp_path / "legacy-contrast.json"
    receipt.write_text(raw_content)

    with pytest.raises(lane.hilite.HarnessRefusal):
        lane.load_legacy_receipt(receipt, legacy_home)


@pytest.mark.parametrize("overrides", [
    {"schema": None},
    {"schema": 2},
    {"schema": 0},
    {"schema": "1"},
    {"schema": True},
    {"schema": False},
    {"__drop__": "schema"},
    {"hiliteRGB": None},
    {"hiliteRGB": "not-hex"},
    {"hiliteRGB": lane.GREEN.upper()},
    {"__drop__": "hiliteRGB"},
    {"legacy_sha256": None},
    {"legacy_sha256": "deadbeef"},
    {"legacy_sha256": "G" * 64},
    {"__drop__": "legacy_sha256"},
    {"legacy_size": None},
    {"legacy_size": 0},
    {"legacy_size": -1},
    {"legacy_size": True},
    {"legacy_size": "8192"},
    {"__drop__": "legacy_size"},
])
def test_load_legacy_receipt_rejects_invalid_schema_and_field_types(tmp_path, overrides):
    legacy_home = tmp_path / "legacy-home"
    legacy_home.mkdir()
    raw = b"\x33" * 8192
    (legacy_home / ".sheepshaver_nvram").write_bytes(raw)
    payload = {
        "schema": 1,
        "hiliteRGB": lane.GREEN,
        "legacy_sha256": store.sha(raw),
        "legacy_size": len(raw),
    }
    drop_key = overrides.get("__drop__")
    if drop_key is not None:
        payload.pop(drop_key)
    else:
        payload.update(overrides)
    receipt = tmp_path / "legacy-contrast.json"
    receipt.write_text(json.dumps(payload))

    with pytest.raises(lane.hilite.HarnessRefusal, match="incomplete or malformed"):
        lane.load_legacy_receipt(receipt, legacy_home)


def test_unsupported_receipt_schema_is_unmeasured_before_native_launch(monkeypatch, tmp_path):
    disk = tmp_path / "source.dsk"
    disk.write_bytes(b"fixture-disk")
    bundle = tmp_path / "vm.sheepvm"
    bundle.mkdir()
    legacy_home = tmp_path / "legacy-home"
    legacy_home.mkdir()
    raw = b"\x44" * 8192
    (legacy_home / ".sheepshaver_nvram").write_bytes(raw)
    receipt = tmp_path / "legacy-contrast.json"
    receipt.write_text(json.dumps({
        "schema": 2,
        "hiliteRGB": lane.GREEN,
        "legacy_sha256": store.sha(raw),
        "legacy_size": len(raw),
    }))

    rc, _, events = _run_native_phase(
        monkeypatch, tmp_path, disk, bundle, legacy_home, receipt, native_rgb=lane.LAVENDER
    )
    assert rc == 3
    assert not any(ev[0] == "launch" for ev in events)


def test_native_phase_resolves_relative_legacy_home(monkeypatch, tmp_path):
    disk = tmp_path / "source.dsk"
    disk.write_bytes(b"fixture-disk")
    bundle = tmp_path / "vm.sheepvm"
    bundle.mkdir()
    xpram_bytes = b"\x55" * 8192

    rc_legacy, legacy_dir, _ = _run_legacy_phase(
        monkeypatch, tmp_path, disk, bundle, legacy_rgb=lane.GREEN, legacy_xpram=xpram_bytes
    )
    assert rc_legacy == 0

    expected_home = (legacy_dir / "kept/home").resolve()
    monkeypatch.chdir(tmp_path)
    rc_native, native_dir, native_events = _run_native_phase(
        monkeypatch, tmp_path, disk, bundle,
        Path("legacy/kept/home"), Path("legacy/legacy-contrast.json"),
        native_rgb=lane.LAVENDER,
    )
    assert rc_native == 0
    native_launch = next(ev for ev in native_events if ev[0] == "launch")
    assert native_launch[3] == str(expected_home)
    assert f"HOME={expected_home}" in native_launch[2]
    native_json = json.loads((native_dir / "guest/hilite-persistence.json").read_text())
    assert native_json["home"] == str(expected_home)


def test_worker_hilite_child_argv_separates_legacy_and_native_modes(monkeypatch, tmp_path):
    disk = tmp_path / "source.dsk"
    disk.write_bytes(b"fixture-disk")
    bundle = tmp_path / "vm.sheepvm"
    bundle.mkdir()

    seen: dict[str, list[str]] = {}

    def capture_main(phase: str):
        def fake_main(argv, **_):
            seen[phase] = list(argv)
            return 3
        return fake_main

    monkeypatch.setattr(lane, "Monitor", lambda *a: nullcontext(SimpleNamespace(errors=[])))

    monkeypatch.setattr(
        lane,
        "handoff",
        lambda: {"schema": 1, "bundle": str(bundle), "device": None, "engine_args": []},
    )
    monkeypatch.setattr(lane.hilite, "main", capture_main("legacy"))
    assert lane.worker(SimpleNamespace(
        stage="legacy-no-import", phase="legacy", system=disk,
        artifacts=tmp_path / "leg", legacy_home=None, legacy_receipt=None,
    )) == 3

    engine_args = ["--nvram-id", DEVICE, "--nvram-transition-fd", "64"]
    monkeypatch.setattr(
        lane,
        "handoff",
        lambda: {"schema": 1, "bundle": str(bundle), "device": DEVICE, "engine_args": engine_args},
    )
    monkeypatch.setattr(lane.hilite, "main", capture_main("native"))
    assert lane.worker(SimpleNamespace(
        stage="legacy-no-import", phase="native", system=disk,
        artifacts=tmp_path / "nat", legacy_home=tmp_path / "h", legacy_receipt=tmp_path / "r.json",
    )) == 3

    assert "NS_NVRAM_NATIVE_WIRE=0" in seen["legacy"]
    assert "--store-witness" not in seen["legacy"]
    assert seen["legacy"][-1] == "--"

    assert "NS_NVRAM_NATIVE_WIRE=1" in seen["native"]
    assert "--store-witness" in seen["native"]
    assert seen["native"][seen["native"].index("--") + 1:] == engine_args
