"""Offline lane controls; codec agreement executes real C++ code, no Apple assets."""
import fcntl
import json
import os
from pathlib import Path
import shutil
import subprocess
from types import SimpleNamespace

import pytest

from sse2e import nvram_storage as store
from sse2e.nvram_lane import handoff, GuardedVnc
from sse2e.nvram_app import app_restart_proof, cold_inject
from sse2e import nvram_golden as golden
import run_nvram

IDENTITY = "0123456789abcdef0123456789abcdef"
REPO = Path(__file__).resolve().parents[3]


@pytest.mark.parametrize("fatal", [False, True])
def test_lane_preserves_unmeasured_stage_and_runs_independent_successor(monkeypatch, tmp_path, fatal):
    binary, app, disk = [tmp_path / name for name in ("engine", "app", "source.dsk")]
    for path in (binary, app, disk):
        path.write_bytes(b"host fixture, no guest")
    monkeypatch.setattr(run_nvram, "BINARY", binary)
    monkeypatch.setattr(run_nvram.subprocess, "check_output",
                        lambda command, **_: "" if "status" in command else "fixture-head")
    calls = []
    def run(command, **_):
        if command[0].endswith("check-build-fresh.sh"):
            return SimpleNamespace(returncode=0)
        stage = command[command.index("--stage")+1]
        calls.append(stage)
        if stage == "green" and fatal:
            artifact = Path(command[command.index("--artifacts")+1])
            log = artifact / "leases/0/run/boot.log"
            log.parent.mkdir(parents=True)
            log.write_text("[UI-AUTH] AF0-LIVE t_ms=10 phase=1 from=0000 to=000a\n")
        return SimpleNamespace(returncode=3 if stage == "green" else 0)
    monkeypatch.setattr(run_nvram.subprocess, "run", run)
    root = tmp_path / "evidence"
    assert run_nvram.main(["--system", str(disk), "--app", str(app), "--artifacts", str(root),
                           "--stages", "green", "black"]) == (1 if fatal else 3)
    record = json.loads((root / "result.json").read_text())
    assert calls == (["green"] if fatal else ["green", "black"])
    assert record["verdict"] == ("FAIL" if fatal else "UNMEASURED")


@pytest.fixture(scope="module")
def oracle(tmp_path_factory):
    compiler = shutil.which("c++")
    if compiler is None:
        pytest.skip("cross-language Store witness needs c++")
    root = tmp_path_factory.mktemp("native-store-oracle")
    output = root / "oracle"
    source = REPO / "SheepShaver/src"
    subprocess.run([compiler, "-std=c++17", "-I", str(source / "include"),
                    str(Path(__file__).parent / "fixtures/nvram_storage_oracle.cpp"),
                    *[str(source / "machine" / name) for name in
                      ("nvram_image.cpp", "nvram_firmware_format.cpp", "nvram_firmware_transaction.cpp")],
                    "-o", str(output)], check=True, capture_output=True, timeout=60)
    return output


@pytest.fixture
def wire(oracle):
    return subprocess.check_output([str(oracle)], timeout=10)


def cpp(oracle, tmp_path, raw):
    path = tmp_path / "state.v1"
    path.write_bytes(raw)
    return subprocess.check_output([str(oracle), str(path)], timeout=10, text=True).strip()


def test_independent_witness_matches_actual_cpp_codec_and_bank_policy(oracle, wire, tmp_path):
    result = store.decode(wire, IDENTITY)
    assert cpp(oracle, tmp_path, wire) == "selected 0 3"
    assert result["selected_bank"] == 0 and result["selected_guest_generation"] == 3
    assert result["hiliteRGB"] == run_nvram.GREEN
    assert result["host_generation"] == 9
    assert result["banks"][0]["valid"] and result["banks"][1]["valid"]
    one = store.corrupt_for_test(wire, IDENTITY, "one-bank")
    assert cpp(oracle, tmp_path, one) == "selected 1 2"
    fallback = store.decode(one, IDENTITY)
    assert fallback["hiliteRGB"] == "9999ccccffff"
    assert not fallback["banks"][0]["valid"] and fallback["banks"][1]["valid"]
    both = store.corrupt_for_test(wire, IDENTITY, "both-banks")
    assert cpp(oracle, tmp_path, both) == "banks invalid"
    assert store.decode(both, IDENTITY)["selected_bank"] is None
    host = store.corrupt_for_test(wire, IDENTITY, "host-corruption")
    assert cpp(oracle, tmp_path, host) == "codec 2"
    with pytest.raises(ValueError, match="digest"):
        store.decode(host, IDENTITY)


@pytest.mark.parametrize("cut", [0, 127, 128, 191, store.STORE_BYTES-1])
def test_truncation_and_trailing_bytes_cannot_be_storage_witness(wire, cut):
    for raw in (wire[:cut], wire + b"x"):
        with pytest.raises(ValueError):
            store.decode(raw, IDENTITY)


def test_different_identity_is_not_this_devices_witness(wire):
    with pytest.raises(ValueError, match="identity"):
        store.decode(wire, "f" * 32)


def test_native_readback_requires_a_readable_nonzero_service():
    run_nvram.native_reading({"native_service": {"status": "readable", "valueHex": "000f00a8"},
                             "dserr": "0000"})
    for service in ({}, {"status": "readable", "valueHex": "00000000"},
                    {"status": "unreadable", "valueHex": "000f00a8"}):
        with pytest.raises(run_nvram.hilite.HarnessRefusal):
            run_nvram.native_reading({"native_service": service, "dserr": "0000"})


def test_transport_requires_exact_inherited_lock_not_just_fd_presence(tmp_path):
    bundle = tmp_path / "vm.sheepvm"
    bundle.mkdir()
    lock = os.open(bundle / ".storage.lock", os.O_RDWR | os.O_CREAT, 0o600)
    fd = fcntl.fcntl(lock, fcntl.F_DUPFD_CLOEXEC, 64)
    fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    record = {"schema": 1, "bundle": str(bundle), "device": IDENTITY,
              "engine_args": ["--nvram-id", IDENTITY, "--nvram-context-sha256", store.CONTEXT,
                              "--nvram-store-dir", str(bundle / "nvram-state"),
                              "--nvram-transition-fd", str(fd)]}
    try:
        assert handoff(json.dumps(record)) == record
        (bundle / ".storage.lock").unlink()
        (bundle / ".storage.lock").write_bytes(b"replacement")
        with pytest.raises(ValueError, match="lease"):
            handoff(json.dumps(record))
    finally:
        os.close(fd)
        os.close(lock)


def test_guarded_vnc_refuses_action_after_identity_change():
    calls = []
    class Guard:
        def action(self, callback):
            raise RuntimeError("lease changed")
    class Vnc:
        def key(self, key):
            calls.append(key)
        def close(self):
            calls.append("close")
    vnc = GuardedVnc(Vnc(), Guard())
    with pytest.raises(RuntimeError, match="lease changed"):
        vnc.key("meta-q")
    assert not calls
    vnc.close()  # disconnect is allowed after the guest exits
    assert calls == ["close"]


def test_app_restart_needs_guest_reset_and_exact_old_slot_exit_record(tmp_path):
    verdict = {"schema": "ss-slot-verdict/1", "boot_log": str(tmp_path / "boot.log"), "exit": "75"}
    assert all(app_restart_proof(run_nvram.hilite.RESET_ACK, verdict, tmp_path).values())
    assert not all(app_restart_proof("", verdict, tmp_path).values())
    for key, value in (("exit", "0"), ("boot_log", "/another-run/boot.log"), ("schema", "unknown")):
        assert not all(app_restart_proof(run_nvram.hilite.RESET_ACK, {**verdict, key: value}, tmp_path).values())


def test_test_fault_cannot_mutate_a_bundle_with_a_live_owner(tmp_path, wire):
    bundle = tmp_path / "private.sheepvm"
    state = bundle / "nvram-state/state.v1"
    state.parent.mkdir(parents=True)
    state.write_bytes(wire)
    fd = os.open(bundle / ".storage.lock", os.O_RDWR | os.O_CREAT, 0o600)
    try:
        fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        with pytest.raises(BlockingIOError):
            cold_inject(bundle, "both-banks", IDENTITY, tmp_path)
        assert state.read_bytes() == wire
    finally:
        os.close(fd)
    cold_inject(bundle, "one-bank", IDENTITY, tmp_path)
    assert store.decode(state.read_bytes(), IDENTITY)["selected_bank"] == 1


def service_packet(root, on=True):
    samples = [{"leg": leg, "verdict": "PASS", "expectedOn": on,
                "snapshotNonce": f"request-{index}", "bootLog": str(root / f"run{index}/boot.log"),
                "serviceValue": "000f00a8" if on else "00000000"}
               for index, leg in enumerate(("before-restart", "after-restart"))]
    return {"schema": 1, "nonce": "stage-attempt", "vmId": "fixture.sheepvm", "expectedOn": on,
            "samples": samples}


def test_golden_witness_rejects_stale_or_partial_restart_evidence(tmp_path):
    log = tmp_path / "run0/boot.log"
    packet = _same_pid_packet(log, 100, 250)
    kwargs = {"nonce": "stage-attempt", "vm_id": "fixture.sheepvm", "expected_on": True}
    assert len(golden.service_packet(packet, **kwargs)) == 2
    direct_log = tmp_path / "fixture.sheepvm/logs/1700000000.log"
    assert len(golden.service_packet(_same_pid_packet(direct_log, 100, 250), **kwargs)) == 2
    foreign_direct = tmp_path / "other.sheepvm/logs/1700000000.log"
    with pytest.raises(golden.WitnessUnmeasured):
        golden.service_packet(_same_pid_packet(foreign_direct, 100, 250), **kwargs)
    for bad in ({**packet, "nonce": "previous-stage"}, {**packet, "samples": packet["samples"][:1]}):
        with pytest.raises(golden.WitnessUnmeasured):
            golden.service_packet(bad, **kwargs)
    packet["samples"][1]["bootLog"] = str(tmp_path / "run1/boot.log")
    with pytest.raises(golden.WitnessUnmeasured):
        golden.service_packet(packet, **kwargs)


def test_golden_receipt_generation_is_genesis_not_current_store_generation(monkeypatch, tmp_path, wire):
    library, artifacts = tmp_path / "VMs", tmp_path / "artifacts"
    artifacts.mkdir()
    bundle = library / "fixture.sheepvm"
    state = bundle / "nvram-state"
    state.mkdir(parents=True)
    (bundle / ".storage.lock").write_bytes(b"")
    fixtures = REPO / "docs/newworld-boot/fixtures"
    identity = json.loads((fixtures / "nvram-identity-v1.json").read_text())
    journal = json.loads((fixtures / "nvram-creation-v1.json").read_text())
    assert identity["id"] == IDENTITY
    # Synthetic schema input, not an engine attestation or guest measurement.
    receipt = {"schema": 1, "id": IDENTITY, "transaction": journal["transaction"],
        "machine_contract": identity["machine_contract"], "format_version": 1,
        "context_sha256": store.CONTEXT, "store_generation": 1, "store_payload_sha256": "1" * 64}
    for name, value in (("identity.json", identity), ("creation.json", journal),
                        ("creation-committed.json", receipt)):
        (state / name).write_text(json.dumps(value))
    (state / "state.v1").write_bytes(wire)
    log = tmp_path / "run0/boot.log"
    log.parent.mkdir()
    pre = "[NVRAM-NATIVE-WIRE] OWNER admitted generation=1 raw-hardware carrier\n[READY] desktop settled\n"
    post = (
        "[CUDA] authentic guest RESET acknowledged\n"
        "[RESTART] machine reset/rebind complete\n"
        "[NVRAM-NATIVE-WIRE] RESTART reset to firmware phase; owner lock retained\n"
        "[READY] desktop settled\n"
    )
    log.write_text(pre + post)
    packet = _same_pid_packet(log, len(pre.encode()), len((pre + post).encode()))
    (artifacts / "native-nvram-lifecycle.json").write_text(json.dumps(packet))
    monkeypatch.setattr(golden, "read_manifest", lambda _: [{"id": "fixture.sheepvm",
        "native_nvram_device": IDENTITY}])
    result = golden.verify(library, artifacts, nonce="stage-attempt", expected_on=True)
    assert result["verdict"] == "PASS"
    assert result["creation_receipt"]["store_generation"] == 1
    assert result["storage"]["host_generation"] == 9
    receipt["id"] = "f" * 32
    (state / "creation-committed.json").write_text(json.dumps(receipt))
    before = (state / "state.v1").read_bytes()
    with pytest.raises(ValueError, match="receipt"):
        golden.verify(library, artifacts, nonce="stage-attempt", expected_on=True)
    assert (state / "state.v1").read_bytes() == before


def test_golden_off_does_not_read_a_retained_damaged_store(monkeypatch, tmp_path):
    library, artifacts = tmp_path / "VMs", tmp_path / "artifacts"
    state = library / "fixture.sheepvm/nvram-state"
    state.mkdir(parents=True)
    os.mkfifo(state / "state.v1")
    artifacts.mkdir()
    log = tmp_path / "run0/boot.log"
    log.parent.mkdir()
    pre = "[READY] desktop settled\n"
    post = (
        "[CUDA] authentic guest RESET acknowledged\n"
        "[RESTART] machine reset/rebind complete\n"
        "[READY] desktop settled\n"
    )
    log.write_text(pre + post)
    packet = _same_pid_packet(log, len(pre.encode()), len((pre + post).encode()), on=False)
    (artifacts / "native-nvram-lifecycle.json").write_text(json.dumps(packet))
    monkeypatch.setattr(golden, "read_manifest", lambda _: [{"id": "fixture.sheepvm",
        "native_nvram_device": IDENTITY, "native_nvram_disabled": True}])
    result = golden.verify(library, artifacts, nonce="stage-attempt", expected_on=False)
    assert result["verdict"] == "PASS" and result["retained_native_state_not_read"]


def _same_pid_packet(log_path, b0, b1, on=True, boot_log_1=None):
    samples = [
        {"leg": "before-restart", "verdict": "PASS", "expectedOn": on,
         "snapshotNonce": "request-0", "bootLog": str(log_path),
         "bootLogBytes": b0, "serviceValue": "000f00a8" if on else "00000000"},
        {"leg": "after-restart", "verdict": "PASS", "expectedOn": on,
         "snapshotNonce": "request-1", "bootLog": str(boot_log_1 or log_path),
         "bootLogBytes": b1, "serviceValue": "000f00a8" if on else "00000000"},
    ]
    return {"schema": 1, "nonce": "stage-attempt", "vmId": "fixture.sheepvm",
            "expectedOn": on, "restartMode": "same-pid", "samples": samples}


def _populate_golden_bundle(library, wire):
    bundle = library / "fixture.sheepvm"
    state = bundle / "nvram-state"
    state.mkdir(parents=True)
    (bundle / ".storage.lock").write_bytes(b"")
    fixtures = REPO / "docs/newworld-boot/fixtures"
    identity = json.loads((fixtures / "nvram-identity-v1.json").read_text())
    journal = json.loads((fixtures / "nvram-creation-v1.json").read_text())
    receipt = {"schema": 1, "id": IDENTITY, "transaction": journal["transaction"],
        "machine_contract": identity["machine_contract"], "format_version": 1,
        "context_sha256": store.CONTEXT, "store_generation": 1, "store_payload_sha256": "1" * 64}
    for name, value in (("identity.json", identity), ("creation.json", journal),
                        ("creation-committed.json", receipt)):
        (state / name).write_text(json.dumps(value))
    (state / "state.v1").write_bytes(wire)


def test_golden_same_pid_service_packet_validation(tmp_path):
    log = tmp_path / "run0/boot.log"
    kwargs = {"nonce": "stage-attempt", "vm_id": "fixture.sheepvm", "expected_on": True}
    assert len(golden.service_packet(_same_pid_packet(log, 100, 250), **kwargs)) == 2
    # Mismatched bootLog under same-pid must be rejected
    with pytest.raises(golden.WitnessUnmeasured):
        golden.service_packet(_same_pid_packet(log, 100, 250, boot_log_1=tmp_path / "run1/boot.log"), **kwargs)
    # b0 >= b1, b0 <= 0, missing, and bool values must all be rejected
    for b0, b1 in ((250, 250), (300, 250), (0, 250), (-1, 250), (True, 250), (1, True), (False, True), (None, 250)):
        with pytest.raises(golden.WitnessUnmeasured):
            golden.service_packet(_same_pid_packet(log, b0, b1), **kwargs)
    # Unknown restartMode must be rejected
    bad_mode = {**_same_pid_packet(log, 100, 250), "restartMode": "bogus"}
    with pytest.raises(golden.WitnessUnmeasured):
        golden.service_packet(bad_mode, **kwargs)


@pytest.mark.parametrize("controller", ["CUDA", "PMU"])
def test_golden_same_pid_verify_pass_and_reset_marker_enforcement(monkeypatch, tmp_path, wire, controller):
    library, artifacts = tmp_path / "VMs", tmp_path / "artifacts"
    artifacts.mkdir()
    _populate_golden_bundle(library, wire)
    monkeypatch.setattr(golden, "read_manifest", lambda _: [{"id": "fixture.sheepvm",
        "native_nvram_device": IDENTITY}])
    log = tmp_path / "run0/boot.log"
    log.parent.mkdir()
    pre = "[NVRAM-NATIVE-WIRE] OWNER admitted generation=5 raw-hardware carrier\n[RESTART-POLICY] mode=same-pid source=default\n"
    post = (
        f"[{controller}] authentic guest RESET acknowledged; unwinding CPU\n"
        "[NVRAM-NATIVE-WIRE] RESTART reset to firmware phase; owner lock retained\n"
        "[RESTART] machine reset/rebind complete; host resources preserved\n"
    )
    tail = f"[{controller}] authentic guest POWERDOWN acknowledged; Shutdown complete.\n"
    raw = (pre + post + tail).encode("utf-8")
    log.write_bytes(raw)
    b0 = len(pre.encode("utf-8"))
    b1 = len((pre + post).encode("utf-8"))
    (artifacts / "native-nvram-lifecycle.json").write_text(json.dumps(_same_pid_packet(log, b0, b1)))
    result = golden.verify(library, artifacts, nonce="stage-attempt", expected_on=True)
    assert result["verdict"] == "PASS"
    assert result["restartMode"] == "same-pid"
    assert result["owner_generations"] == [5]
    assert (artifacts / "native-owner-0.log").exists()

    # Pre-b0 reset marker (forged/stale b0 after reset) must be rejected
    forged_pre = pre + "[RESTART] machine reset/rebind complete; host resources preserved\n"
    log.write_bytes((forged_pre + post).encode("utf-8"))
    (artifacts / "native-nvram-lifecycle.json").write_text(
        json.dumps(_same_pid_packet(log, len(forged_pre.encode()), len((forged_pre + post).encode()))))
    with pytest.raises(golden.WitnessUnmeasured, match="reset/rebind"):
        golden.verify(library, artifacts, nonce="stage-attempt", expected_on=True)

    # Missing reset, missing rebind, or missing NVRAM owner-retention must be rejected.
    for missing_post in (
        "[NVRAM-NATIVE-WIRE] RESTART reset to firmware phase; owner lock retained\n[RESTART] machine reset/rebind complete\n",
        f"[{controller}] authentic guest RESET acknowledged; unwinding CPU\n[NVRAM-NATIVE-WIRE] RESTART reset to firmware phase; owner lock retained\n",
        f"[{controller}] authentic guest RESET acknowledged; unwinding CPU\n[RESTART] machine reset/rebind complete\n",
    ):
        log.write_bytes((pre + missing_post).encode("utf-8"))
        (artifacts / "native-nvram-lifecycle.json").write_text(
            json.dumps(_same_pid_packet(log, len(pre.encode()), len((pre + missing_post).encode()))))
        with pytest.raises(golden.WitnessUnmeasured):
            golden.verify(library, artifacts, nonce="stage-attempt", expected_on=True)


def test_golden_same_pid_off_checks_boot_log_without_reading_store_fifo(monkeypatch, tmp_path):
    library, artifacts = tmp_path / "VMs", tmp_path / "artifacts"
    state = library / "fixture.sheepvm/nvram-state"
    state.mkdir(parents=True)
    os.mkfifo(state / "state.v1")
    artifacts.mkdir()
    monkeypatch.setattr(golden, "read_manifest", lambda _: [{"id": "fixture.sheepvm",
        "native_nvram_device": IDENTITY, "native_nvram_disabled": True}])
    log = tmp_path / "run0/boot.log"
    log.parent.mkdir()
    pre = "[RESTART-POLICY] mode=same-pid source=default\n"
    post = (
        "[CUDA] authentic guest RESET acknowledged; unwinding CPU\n"
        "[RESTART] machine reset/rebind complete; host resources preserved\n"
    )
    log.write_bytes((pre + post).encode("utf-8"))
    b0, b1 = len(pre.encode()), len((pre + post).encode())
    (artifacts / "native-nvram-lifecycle.json").write_text(
        json.dumps(_same_pid_packet(log, b0, b1, on=False)))
    result = golden.verify(library, artifacts, nonce="stage-attempt", expected_on=False)
    assert result["verdict"] == "PASS" and result["retained_native_state_not_read"]
    assert result["restartMode"] == "same-pid"

    # Missing reset marker must STILL fail even when expected_on=False (without opening state.v1)
    bad_post = "no reset markers here\n"
    log.write_bytes((pre + bad_post).encode("utf-8"))
    (artifacts / "native-nvram-lifecycle.json").write_text(
        json.dumps(_same_pid_packet(log, len(pre.encode()), len((pre + bad_post).encode()), on=False)))
    with pytest.raises(golden.WitnessUnmeasured):
        golden.verify(library, artifacts, nonce="stage-attempt", expected_on=False)


def test_storage_witness_refuses_fifo_in_a_bounded_subprocess(tmp_path):
    path = tmp_path / "state.v1"
    os.mkfifo(path)
    code = "from pathlib import Path; from sse2e.nvram_storage import inspect; inspect(Path(__import__('sys').argv[1]), __import__('sys').argv[2])"
    import sys
    result = subprocess.run([sys.executable, "-c", code, str(path), IDENTITY],
                            cwd=REPO / "SheepShaver/e2e", capture_output=True, text=True, timeout=5)
    assert result.returncode != 0 and "bounded regular file" in result.stderr


@pytest.mark.parametrize("backend,expected", [([], "shared"), (["--stages", "health"], "shared"), (["--stages", "reset"], "shared"), (["--backend", "app"], "shared"),
                                              (["--backend=app"], "shared")])
def test_admission_query_is_bounded_and_creates_no_guest_state(tmp_path, backend, expected):
    import sys
    artifacts = tmp_path / "must-not-exist"
    completed = subprocess.run([sys.executable, str(REPO / "SheepShaver/e2e/run_nvram.py"),
        "--admission-mode", "--system", str(tmp_path / "absent.dsk"),
        "--artifacts", str(artifacts), *backend], capture_output=True, text=True, timeout=10)
    assert completed.returncode == 0
    assert completed.stdout.strip() == expected
    assert not artifacts.exists()


@pytest.mark.parametrize("backend", ["sheep", "app"])
def test_reset_stage_always_dispatches_the_real_app_backend(monkeypatch, tmp_path, backend):
    binary, app, disk = [tmp_path / name for name in ("engine", "app", "source.dsk")]
    for path in (binary, app, disk):
        path.write_bytes(b"host dispatch fixture, no guest")
    monkeypatch.setattr(run_nvram, "BINARY", binary)
    monkeypatch.setattr(run_nvram.subprocess, "check_output",
                        lambda command, **_: "" if "status" in command else "fixture-head")
    commands = []
    def run(command, **_):
        if command[0].endswith("check-build-fresh.sh"):
            return SimpleNamespace(returncode=0)
        commands.append(command)
        return SimpleNamespace(returncode=0)
    monkeypatch.setattr(run_nvram.subprocess, "run", run)
    root = tmp_path / "reset-evidence"
    assert run_nvram.main(["--system", str(disk), "--app", str(app), "--artifacts", str(root),
                           "--stages", "reset", "--backend", backend]) == 0
    assert len(commands) == 1
    assert commands[0][commands[0].index("--backend")+1] == "app"
    assert json.loads((root / "result.json").read_text())["stages"][0]["backend"] == "app"


def test_observed_worker_contradiction_is_fail_not_unmeasured(monkeypatch, tmp_path):
    import sse2e.nvram_app
    def contradict(*_):
        raise run_nvram.hilite.GuestFailure("observed mismatch")
    monkeypatch.setattr(sse2e.nvram_app, "worker", contradict)
    assert run_nvram.main(["--system", str(tmp_path / "disk"), "--app", str(tmp_path / "app"),
                           "--artifacts", str(tmp_path), "--stage", "reset"]) == 1
    assert json.loads((tmp_path / "error.json").read_text())["verdict"] == "FAIL"


def reset_fixture(tmp_path):
    from sse2e.nvram_reset_lane import inventory
    bundle = tmp_path / "mac.sheepvm"
    old = bundle / "nvram-state"
    old.mkdir(parents=True)
    (old / "state.v1").write_bytes(b"synthetic damaged old store")
    before = inventory(old)
    nonce = "e"*32
    archive = bundle / ".nvram-resets" / nonce
    archive.mkdir(parents=True)
    old.rename(archive / "native")
    old.mkdir()
    identity = {"id": IDENTITY}
    (old / "identity.json").write_text(json.dumps(identity))
    (old / "creation.json").write_text(json.dumps({"identity": identity, "transaction": "d"*32}))
    (old / "creation.intent.v1").write_bytes(b"synthetic intent; this test does not attest genesis")
    event = {"event": "nativeNvramReset", "reset": {"oldDevice": "a"*32, "newDevice": IDENTITY,
        "nonce": nonce, "archive": str(archive)}, "profile": {"native_nvram_device": IDENTITY}}
    return bundle, before, event


def test_reset_witness_requires_fresh_identity_and_exact_archived_bytes(tmp_path):
    from sse2e.nvram_reset_lane import reset_proof
    bundle, before, event = reset_fixture(tmp_path)
    proof = reset_proof(bundle, "a"*32, before, event)
    assert proof["new_device"] == IDENTITY
    same = {**event, "reset": {**event["reset"], "newDevice": "a"*32}}
    with pytest.raises(run_nvram.hilite.GuestFailure, match="fresh"):
        reset_proof(bundle, "a"*32, before, same)
    (Path(proof["archive"]) / "native/state.v1").write_bytes(b"different bytes")
    with pytest.raises(run_nvram.hilite.GuestFailure, match="preserve"):
        reset_proof(bundle, "a"*32, before, event)


def test_reset_genesis_receipt_is_bound_to_new_transaction_and_not_current_generation(tmp_path, wire):
    from sse2e.nvram_reset_lane import reset_proof, genesis_proof
    bundle, before, event = reset_fixture(tmp_path)
    proof = reset_proof(bundle, "a"*32, before, event)
    state = bundle / "nvram-state"
    (state / "state.v1").write_bytes(wire)
    # Schema-only synthetic receipt, never claimed as an engine attestation.
    receipt = {"schema": 1, "id": IDENTITY, "transaction": proof["transaction"],
               "store_generation": 1, "context_sha256": store.CONTEXT, "store_payload_sha256": "1"*64}
    (state / "creation-committed.json").write_text(json.dumps(receipt))
    reading = {"native_service": {"status": "readable", "valueHex": "000f00a8"},
               "dserr": "0000", "hiliteRGB": run_nvram.GREEN}
    assert genesis_proof(bundle, proof, reading, run_nvram, lavender=False)["current_store"]["host_generation"] == 9
    for change in ({"transaction": "f"*32}, {"store_generation": 9}):
        (state / "creation-committed.json").write_text(json.dumps({**receipt, **change}))
        with pytest.raises(run_nvram.hilite.GuestFailure, match="genesis"):
            genesis_proof(bundle, proof, reading, run_nvram, lavender=False)


def test_lane_refuses_changed_app_creator_at_completion(monkeypatch, tmp_path):
    binary, app, disk = [tmp_path / name for name in ("engine", "app", "source.dsk")]
    for path in (binary, app, disk): path.write_bytes(b"initial source")
    monkeypatch.setattr(run_nvram, "BINARY", binary)
    monkeypatch.setattr(run_nvram.subprocess, "check_output", lambda cmd, **_: "" if "status" in cmd else "fixture-head")
    def run(command, **_):
        if not command[0].endswith("check-build-fresh.sh"): app.write_bytes(b"changed creator")
        return SimpleNamespace(returncode=0)
    monkeypatch.setattr(run_nvram.subprocess, "run", run)
    root = tmp_path / "evidence"
    assert run_nvram.main(["--system", str(disk), "--app", str(app), "--artifacts", str(root), "--stages", "reset"]) == 3
    assert json.loads((root / "result.json").read_text())["reason"] == "source/binary/input changed"


@pytest.mark.parametrize("failed_arm", [None, "persisted-green"])
def test_reset_arms_use_fresh_worker_processes_and_stop_on_failure(monkeypatch, tmp_path, failed_arm):
    from sse2e import nvram_reset_lane as reset
    calls = []
    def run(command, **_):
        arm = command[command.index("--reset-arm")+1]
        calls.append(arm)
        assert command[0] == __import__("sys").executable
        assert command[command.index("--backend")+1] == "app"
        return SimpleNamespace(returncode=1 if arm == failed_arm else 0)
    monkeypatch.setattr(reset.subprocess, "run", run)
    args = SimpleNamespace(reset_arm=None, artifacts=tmp_path, system=tmp_path/"disk", app=tmp_path/"app")
    assert reset.worker(args, run_nvram) == (1 if failed_arm else 0)
    assert calls == (["persisted-green"] if failed_arm else ["persisted-green", "clean-preferences"])
    assert json.loads((tmp_path / "reset-result.json").read_text())["verdict"] == ("FAIL" if failed_arm else "PASS")


def test_stage_judge_preserves_observed_product_failure_type():
    assert run_nvram.stage_judge({"stage_complete": True, "harness_errors": ["GuestFailure: wrong bank"]})[0] == "FAIL"
    assert run_nvram.stage_judge({"stage_complete": True, "harness_errors": ["HarnessRefusal: lease missing"]})[0] == "UNMEASURED"


@pytest.mark.parametrize("mutate", [False, True])
def test_packaged_engine_propagates_and_owns_immutability_check(monkeypatch, tmp_path, mutate):
    checkout, packaged, app, disk = [tmp_path / name for name in
                                     ("checkout-engine", "packaged-engine", "app", "disk")]
    for path in (checkout, packaged, app, disk):
        path.write_bytes(path.name.encode())
    original = store.sha(packaged.read_bytes())
    monkeypatch.setattr(run_nvram, "BINARY", checkout)
    monkeypatch.setattr(run_nvram.subprocess, "check_output",
                        lambda command, **_: "" if "status" in command else "fixture-head")
    calls = []
    def execute(command, **_):
        if command[0].endswith("check-build-fresh.sh"):
            return SimpleNamespace(returncode=0)
        calls.append(command)
        if mutate and command[command.index("--stage") + 1] == "black":
            packaged.write_bytes(b"changed selected engine")
        return SimpleNamespace(returncode=0)
    monkeypatch.setattr(run_nvram.subprocess, "run", execute)
    root = tmp_path / "packet"
    code = run_nvram.main(["--backend", "app", "--system", str(disk), "--app", str(app),
                          "--engine", str(packaged), "--artifacts", str(root),
                          "--stages", "green", "black"])
    assert code == (3 if mutate else 0)
    assert len(calls) == 2
    assert all(command[command.index("--engine") + 1] == str(packaged) for command in calls)
    plan = json.loads((root / "plan.json").read_text())
    assert plan["engine"] == str(packaged) and plan["binary_sha256"] == original
    result = json.loads((root / "result.json").read_text())
    assert result["verdict"] == ("UNMEASURED" if mutate else "PASS")


def test_packaged_engine_rejected_for_cli_backend(tmp_path):
    with pytest.raises(SystemExit) as failure:
        run_nvram.main(["--system", str(tmp_path / "disk"), "--engine", "/engine",
                        "--admission-mode"])
    assert failure.value.code == 2


def test_reset_child_workers_keep_packaged_engine(monkeypatch, tmp_path):
    from sse2e import nvram_reset_lane as reset
    engine = tmp_path / "bundled-engine"
    args = SimpleNamespace(artifacts=tmp_path, reset_arm=None, engine=engine,
                           system=tmp_path / "disk", app=tmp_path / "app")
    calls = []
    def execute(command, **_):
        calls.append(command)
        return SimpleNamespace(returncode=0)
    monkeypatch.setattr(reset.subprocess, "run", execute)
    assert reset.worker(args, run_nvram) == 0
    assert len(calls) == 2
    assert all(command[command.index("--engine") + 1] == str(engine) for command in calls)


def test_monitor_watch_treats_exiting_parenthesized_comm_as_exited_not_refusal(monkeypatch, tmp_path):
    from sse2e import nvram_lane, session

    binary = tmp_path / "SheepShaver"
    binary.write_text("#!/bin/sh\n")
    resolved = binary.resolve()
    lease_path = tmp_path / "slots" / "slot3" / "lease"
    run_dir = lease_path.parent / "runs" / "run-1"
    run_dir.mkdir(parents=True)
    (run_dir / "boot.log").write_text("[READY] desktop settled\n")
    lease_path.write_text(
        "\n".join([
            f"rundir={run_dir}",
            "wrapper_pid=102",
            "emu_pid=103",
            "start=100",
            "label=nvram-test",
            f"binary={resolved}",
        ]) + "\n",
        encoding="utf-8",
    )
    processes = {
        101: {"ppid": 1, "stat": "S", "command": "python3"},
        102: {"ppid": 101, "stat": "S", "command": "ss-slot-wrapper"},
        103: {"ppid": 102, "stat": "S", "command": "(SheepShaver)"},
    }
    monkeypatch.setattr(session, "_host_processes", lambda: dict(processes))
    identity = session.LifecycleLeaseIdentity(
        lease_path=lease_path,
        run_dir=run_dir,
        rundir_text=str(run_dir),
        wrapper_pid=102,
        emulator_pid=103,
        start=100,
        label="nvram-test",
        binary=resolved,
    )
    guard = session.LifecycleLeaseGuard(identity, 101, 100, binary, "nvram-test")
    artifacts = tmp_path / "artifacts"
    monitor = nvram_lane.Monitor(artifacts, binary)
    folder = artifacts / "0"
    folder.mkdir()
    row = {"guard": guard, "folder": folder, "retained": False, "ended": False, "stop_sent": False}
    monitor.rows.append(row)

    ticks = iter([False, False, True])
    monkeypatch.setattr(monitor.done, "wait", lambda _sec: next(ticks, True))

    calls = 0
    def stepped_processes():
        nonlocal calls
        calls += 1
        snap = dict(processes)
        # Wrapper finishes on later poll after emulator already transitioned to (SheepShaver).
        if calls >= 3:
            processes.clear()
            processes[101] = {"ppid": 1, "stat": "S", "command": "python3"}
        return snap

    monkeypatch.setattr(session, "_host_processes", stepped_processes)
    monitor._watch()
    assert monitor.errors == []
    assert row["retained"] is True
    assert row["ended"] is True
    assert (folder / "run" / "boot.log").read_text() == "[READY] desktop settled\n"
