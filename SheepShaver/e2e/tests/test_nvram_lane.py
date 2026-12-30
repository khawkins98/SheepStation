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


def _make_direct_fixture(tmp_path, *, started_ms=1_700_000_000_000, log_name="1700000000.log"):
    vm_home = tmp_path / "VMs" / "mac-direct.sheepvm"
    logs_dir = vm_home / "logs"
    logs_dir.mkdir(parents=True)
    binary = tmp_path / "SheepShaver"
    binary.write_text("#!/bin/sh\n")
    resolved_bin = binary.resolve()
    boot_log = logs_dir / log_name
    boot_log.write_text("[READY] desktop settled\n", encoding="utf-8")
    link = vm_home / "last_run.log"
    if link.exists() or link.is_symlink():
        link.unlink()
    link.symlink_to(boot_log)
    receipt = {
        "schema": 1,
        "vmId": vm_home.name,
        "macName": "Direct Mac",
        "profile": "newworld-native-product-v0228",
        "launcherPid": 202,
        "launcherUid": os.geteuid(),
        "launcherBirth": 1700000000,
        "emulatorPid": 203,
        "emulatorPath": str(resolved_bin),
        "startedUnixMs": started_ms,
    }
    receipt_path = vm_home / "launch-receipt.json"
    receipt_path.write_text(json.dumps(receipt), encoding="utf-8")
    processes = {
        201: {"ppid": 1, "stat": "S", "command": "python3"},
        202: {"ppid": 201, "stat": "S", "command": "SheepStation --acceptance launch"},
        203: {"ppid": 202, "stat": "S", "command": f"{resolved_bin} --id mac-direct.sheepvm"},
    }
    return vm_home, binary, boot_log, receipt_path, receipt, processes


def test_direct_launch_identity_validation_and_refusals(monkeypatch, tmp_path):
    from sse2e import nvram_lane, session

    vm_home, binary, boot_log, receipt_path, receipt, processes = _make_direct_fixture(tmp_path)
    other_bin = tmp_path / "other-bin"
    other_bin.write_text("#!/bin/sh\n")
    monkeypatch.setattr(session.HostExclusiveLease, "_pid_alive", staticmethod(lambda _pid: True))
    kwargs = dict(
        invocation_pid=201,
        invocation_start=1_700_000_000,
        expected_binary=binary,
        expected_label="siliconsheep",
        processes=processes,
    )
    identity = nvram_lane.direct_launch_identity(vm_home, **kwargs)
    assert identity.vm_id == vm_home.name
    assert identity.boot_log_path == boot_log.resolve()
    assert identity.wrapper_pid == 202
    assert identity.emulator_pid == 203
    assert identity.to_dict()["backend"] == "direct-rust"

    # Symlink receipt refused (ELOOP from O_NOFOLLOW).
    real_receipt = tmp_path / "real-receipt.json"
    real_receipt.write_text(json.dumps(receipt), encoding="utf-8")
    receipt_path.unlink()
    receipt_path.symlink_to(real_receipt)
    with pytest.raises(session.LifecycleLeaseError, match="unable to open launch-receipt.json"):
        nvram_lane.direct_launch_identity(vm_home, **kwargs)
    receipt_path.unlink()

    # Hardlink, FIFO, and oversized (>16 KiB) receipt refused.
    os.link(real_receipt, receipt_path)
    with pytest.raises(session.LifecycleLeaseError, match="bounded regular"):
        nvram_lane.direct_launch_identity(vm_home, **kwargs)
    receipt_path.unlink()

    os.mkfifo(receipt_path)
    with pytest.raises(session.LifecycleLeaseError, match="bounded regular"):
        nvram_lane.direct_launch_identity(vm_home, **kwargs)
    receipt_path.unlink()

    receipt_path.write_text(json.dumps({**receipt, "pad": "x" * 17000}), encoding="utf-8")
    with pytest.raises(session.LifecycleLeaseError, match="bounded regular"):
        nvram_lane.direct_launch_identity(vm_home, **kwargs)

    # Duplicate JSON key refused.
    receipt_path.write_text('{"schema":1,"schema":1}', encoding="utf-8")
    with pytest.raises(session.LifecycleLeaseError, match="duplicate JSON key"):
        nvram_lane.direct_launch_identity(vm_home, **kwargs)

    # Field validation refusals with exact error messages.
    for bad, pattern in (
        ({**receipt, "schema": True}, "unsupported schema"),
        ({**receipt, "launcherUid": os.geteuid() + 1}, "launcherUid"),
        ({**receipt, "launcherPid": True}, "launcherPid"),
        ({**receipt, "launcherPid": 1}, "launcherPid"),
        ({**receipt, "emulatorPid": 1}, "emulatorPid"),
        ({**receipt, "emulatorPid": 202}, "emulatorPid"),
        ({**receipt, "vmId": "other.sheepvm"}, "vmId"),
        ({**receipt, "vmId": ".."}, "vmId"),
        ({**receipt, "startedUnixMs": 1_699_999_999_000}, "predates"),
        ({**receipt, "startedUnixMs": 0}, "startedUnixMs"),
        ({**receipt, "startedUnixMs": 1_700_000_000_000.5}, "startedUnixMs"),
        ({**receipt, "startedUnixMs": True}, "startedUnixMs"),
        ({**receipt, "emulatorPath": "relative/SheepShaver"}, "emulatorPath"),
        ({**receipt, "emulatorPath": str(other_bin)}, "differs from expected"),
    ):
        receipt_path.write_text(json.dumps(bad), encoding="utf-8")
        with pytest.raises(session.LifecycleLeaseError, match=pattern):
            nvram_lane.direct_launch_identity(vm_home, **kwargs)

    receipt_path.write_text(json.dumps(receipt), encoding="utf-8")

    # Sub-second staleness rejected when invocation_start_ms is supplied.
    with pytest.raises(session.LifecycleLeaseError, match="predates.*ms"):
        nvram_lane.direct_launch_identity(vm_home, invocation_start_ms=1_700_000_000_500, **kwargs)

    # Symlinked vm_home leaf pointing to a differently named directory refused.
    alias_home = tmp_path / "VMs" / "alias.sheepvm"
    alias_home.symlink_to(vm_home)
    with pytest.raises(session.LifecycleLeaseError, match="not a real directory"):
        nvram_lane.direct_launch_identity(alias_home, **kwargs)

    # previous_log reuse refused (single Path and iterable of Paths).
    with pytest.raises(session.LifecycleLeaseError, match="previous run"):
        nvram_lane.direct_launch_identity(vm_home, previous_log=boot_log, **kwargs)
    with pytest.raises(session.LifecycleLeaseError, match="previous run"):
        nvram_lane.direct_launch_identity(
            vm_home, previous_log=(tmp_path / "old.log", boot_log), **kwargs
        )

    # last_run.log escaping logs/, jit_ring.log, regular file, dangling, and external bounce refused.
    link = vm_home / "last_run.log"
    escaped = vm_home / "escape.log"
    escaped.write_text("bad\n", encoding="utf-8")
    link.unlink()
    link.symlink_to(escaped)
    with pytest.raises(session.LifecycleLeaseError, match="not a valid run log|escapes"):
        nvram_lane.direct_launch_identity(vm_home, **kwargs)

    jit_ring = vm_home / "logs" / "jit_ring.log"
    jit_ring.write_text("ring\n", encoding="utf-8")
    link.unlink()
    link.symlink_to(jit_ring)
    with pytest.raises(session.LifecycleLeaseError, match="not a valid run log"):
        nvram_lane.direct_launch_identity(vm_home, **kwargs)

    bounce_dir = tmp_path / "bounce"
    bounce_dir.mkdir()
    bounce_link = bounce_dir / "1700000000.log"
    bounce_link.symlink_to(boot_log)
    link.unlink()
    link.symlink_to(bounce_link)
    with pytest.raises(session.LifecycleLeaseError, match="escapes"):
        nvram_lane.direct_launch_identity(vm_home, **kwargs)

    link.unlink()
    link.write_text("not a symlink\n", encoding="utf-8")
    with pytest.raises(session.LifecycleLeaseError, match="not a symlink"):
        nvram_lane.direct_launch_identity(vm_home, **kwargs)

    link.unlink()
    link.symlink_to(vm_home / "logs" / "9999999999.log")
    with pytest.raises(session.LifecycleLeaseError, match="open failed"):
        nvram_lane.direct_launch_identity(vm_home, **kwargs)

    # Symlinked logs directory refused.
    real_logs = tmp_path / "real-logs"
    (vm_home / "logs").rename(real_logs)
    (vm_home / "logs").symlink_to(real_logs)
    link.unlink()
    link.symlink_to(vm_home / "logs" / "1700000000.log")
    with pytest.raises(session.LifecycleLeaseError, match="logs directory unavailable"):
        nvram_lane.direct_launch_identity(vm_home, **kwargs)
    (vm_home / "logs").unlink()
    real_logs.rename(vm_home / "logs")
    link.unlink()
    link.symlink_to(boot_log)

    # 3-level LaunchCustody -> SheepStation -> SheepShaver ancestry accepted.
    three_level = {
        200: {"ppid": 1, "stat": "S", "command": "launch_custody.py"},
        201: {"ppid": 200, "stat": "S", "command": "python3"},
        202: {"ppid": 201, "stat": "S", "command": "SheepStation --acceptance launch"},
        203: {"ppid": 202, "stat": "S", "command": f"{binary.resolve()} --id mac-direct.sheepvm"},
    }
    nvram_lane.direct_launch_identity(vm_home, **{**kwargs, "invocation_pid": 200, "processes": three_level})

    # Wrong ancestry refused.
    bad_procs = dict(processes)
    bad_procs[203] = {**bad_procs[203], "ppid": 1}
    with pytest.raises(session.LifecycleLeaseError, match="descendant"):
        nvram_lane.direct_launch_identity(vm_home, **{**kwargs, "processes": bad_procs})

    # Exiting emulator and exiting wrapper cases.
    exiting_emu = dict(processes)
    exiting_emu[203] = {"ppid": 202, "stat": "S", "command": f"({binary.name})"}
    with pytest.raises(session.LifecycleLeaseExited):
        nvram_lane.direct_launch_identity(vm_home, **{**kwargs, "processes": exiting_emu})

    exiting_emu_no_wrapper = {201: processes[201], 203: {"ppid": 1, "stat": "SE", "command": f"{binary.resolve()}"}}
    exited_id = nvram_lane.direct_launch_identity(
        vm_home, **{**kwargs, "processes": exiting_emu_no_wrapper, "require_live": False}
    )
    assert exited_id.emulator_pid == 203
    with pytest.raises(session.LifecycleLeaseExited):
        nvram_lane.direct_launch_identity(
            vm_home, **{**kwargs, "processes": exiting_emu_no_wrapper, "require_live": True}
        )

    exiting_wrapper = dict(processes)
    exiting_wrapper[202] = {"ppid": 201, "stat": "SE", "command": "SheepStation"}
    with pytest.raises(session.LifecycleLeaseExited):
        nvram_lane.direct_launch_identity(vm_home, **{**kwargs, "processes": exiting_wrapper})


def test_direct_launch_guard_verify_read_and_post_exit_rollover(monkeypatch, tmp_path):
    from sse2e import nvram_lane, session

    vm_home, binary, boot_log, receipt_path, receipt, processes = _make_direct_fixture(tmp_path)
    monkeypatch.setattr(session.HostExclusiveLease, "_pid_alive", staticmethod(lambda _pid: True))
    monkeypatch.setattr(session, "_host_processes", lambda: dict(processes))
    identity = nvram_lane.direct_launch_identity(
        vm_home,
        invocation_pid=201,
        invocation_start=1_700_000_000,
        expected_binary=binary,
        expected_label="siliconsheep",
        processes=processes,
    )
    guard = nvram_lane.DirectLaunchGuard(identity, 201, 1_700_000_000, binary, "siliconsheep")
    guard.verify()
    assert guard.read_text(boot_log) == "[READY] desktop settled\n"

    # Wrong read_text path refused.
    other_log = vm_home / "logs" / "1700000001.log"
    other_log.write_text("other\n", encoding="utf-8")
    with pytest.raises(session.LifecycleLeaseError, match="does not match bound boot log"):
        guard.read_text(other_log)

    # Live rollover refused.
    receipt_path.write_text(json.dumps({**receipt, "startedUnixMs": 1_700_000_001_000}), encoding="utf-8")
    with pytest.raises(session.LifecycleLeaseError, match="rolled over"):
        guard.verify()
    receipt_path.write_text(json.dumps(receipt), encoding="utf-8")

    # Missing receipt while emulator still live refused.
    receipt_path.unlink()
    with pytest.raises(session.LifecycleLeaseError, match="missing while emulator is still live"):
        guard.verify()

    # Missing receipt while launcher still live refused even when require_live=False.
    processes.pop(203)
    with pytest.raises(session.LifecycleLeaseExited, match="launcher is still exiting"):
        guard.verify(require_live=False)

    # After emulator and launcher exit, require_live=True raises Exited, require_live=False passes.
    processes.pop(202)
    with pytest.raises(session.LifecycleLeaseExited):
        guard.verify(require_live=True)
    guard.verify(require_live=False)
    assert guard.read_text(boot_log, require_live=False) == "[READY] desktop settled\n"

    # Same-path inode swap of boot.log refused!
    boot_log.unlink()
    boot_log.write_text("swapped inode\n", encoding="utf-8")
    with pytest.raises(session.LifecycleLeaseError, match="inode changed"):
        guard.verify(require_live=False)

    # Restore original inode? Not possible once unlinked, so bind fresh for rollover/receipt checks.
    receipt_path.write_text(json.dumps(receipt), encoding="utf-8")
    processes[202] = {"ppid": 201, "stat": "S", "command": "SheepStation --acceptance launch"}
    processes[203] = {"ppid": 202, "stat": "S", "command": f"{binary.resolve()} --id mac-direct.sheepvm"}
    identity2 = nvram_lane.direct_launch_identity(
        vm_home,
        invocation_pid=201,
        invocation_start=1_700_000_000,
        expected_binary=binary,
        expected_label="siliconsheep",
        processes=processes,
    )
    guard2 = nvram_lane.DirectLaunchGuard(identity2, 201, 1_700_000_000, binary, "siliconsheep")
    receipt_path.unlink()
    processes.pop(203)
    processes.pop(202)

    # Post-exit last_run.log rollover refused.
    link = vm_home / "last_run.log"
    link.unlink()
    link.symlink_to(other_log)
    with pytest.raises(session.LifecycleLeaseError, match="rolled over"):
        guard2.verify(require_live=False)

    # Post-exit reappearance of a new launch receipt refused.
    link.unlink()
    link.symlink_to(boot_log)
    receipt_path.write_text(json.dumps({**receipt, "emulatorPid": 999}), encoding="utf-8")
    with pytest.raises(session.LifecycleLeaseError):
        guard2.verify(require_live=False)


def test_monitor_direct_launch_bind_watch_and_retain_excludes_disk(monkeypatch, tmp_path):
    from sse2e import nvram_lane, session

    vm_home, binary, boot_log, receipt_path, receipt, processes = _make_direct_fixture(tmp_path)
    (vm_home / "system.dsk").write_bytes(b"never copy disk")
    (vm_home / "rom-source.json").write_text(
        json.dumps({"launcher_pid": 203, "launcher_uid": os.geteuid(), "launched_at_ms": receipt["startedUnixMs"], "selection": {}}),
        encoding="utf-8",
    )
    monkeypatch.setenv("NS_SLOTS_ROOT", str(tmp_path / "empty-slots"))
    monkeypatch.setattr(session.HostExclusiveLease, "_pid_alive", staticmethod(lambda _pid: True))
    monkeypatch.setattr(session, "_host_processes", lambda: dict(processes))

    proc = SimpleNamespace(pid=201, poll=lambda: None)
    monitor = nvram_lane.Monitor(tmp_path / "artifacts", binary)
    guard = monitor.bind(
        proc, "siliconsheep", 1_700_000_000, timeout=5, vm_home=vm_home, previous_log=None,
    )
    assert isinstance(guard, nvram_lane.DirectLaunchGuard)
    assert guard.identity.boot_log_path == boot_log.resolve()

    # Simulate clean exit removing receipt and ending processes.
    receipt_path.unlink()
    processes.pop(203)
    processes.pop(202)
    ticks = iter([False, True])
    monkeypatch.setattr(monitor.done, "wait", lambda _sec: next(ticks, True))
    monitor._watch()
    assert monitor.errors == []
    run_dest = tmp_path / "artifacts" / "0" / "run"
    assert (run_dest / "boot.log").read_text() == "[READY] desktop settled\n"
    assert json.loads((run_dest / "rom-source.json").read_text())["launcher_pid"] == 203
    assert not (run_dest / "system.dsk").exists()
    assert monitor.rows[0]["ended"] is True


def test_monitor_direct_launch_retries_stale_refusal_log_then_binds(monkeypatch, tmp_path):
    from sse2e import nvram_lane, session

    # Simulates P0-1: clean-reset was T1, app_refusal flipped last_run.log to T2,
    # then refused-reset writes launch-receipt.json before reader_thread flips to T3.
    vm_home, binary, refusal_log, _receipt_path, receipt, processes = _make_direct_fixture(
        tmp_path, started_ms=1_700_000_005_000, log_name="1700000002.log"
    )
    clean_log = vm_home / "logs" / "1700000001.log"
    clean_log.write_text("[READY] old\n", encoding="utf-8")
    fresh_log = vm_home / "logs" / "1700000003.log"
    fresh_log.write_text("[READY] refused-reset\n", encoding="utf-8")
    monkeypatch.setenv("NS_SLOTS_ROOT", str(tmp_path / "empty-slots"))
    monkeypatch.setattr(session.HostExclusiveLease, "_pid_alive", staticmethod(lambda _pid: True))
    monkeypatch.setattr(session, "_host_processes", lambda: dict(processes))

    sleeps = {"n": 0}
    def flip_link(_sec):
        sleeps["n"] += 1
        if sleeps["n"] == 2:
            link = vm_home / "last_run.log"
            link.unlink()
            link.symlink_to(fresh_log)
    monkeypatch.setattr(nvram_lane.time, "sleep", flip_link)

    proc = SimpleNamespace(pid=201, poll=lambda: None)
    monitor = nvram_lane.Monitor(tmp_path / "artifacts", binary)
    guard = monitor.bind(
        proc,
        "siliconsheep",
        1_700_000_005,
        timeout=5,
        vm_home=vm_home,
        previous_log=(clean_log, refusal_log),
        started_ms=1_700_000_005_000,
    )
    assert guard.identity.boot_log_path == fresh_log.resolve()
    assert sleeps["n"] >= 2


def test_monitor_direct_launch_orphan_and_post_exit_tamper_not_swallowed(monkeypatch, tmp_path):
    from sse2e import nvram_lane, session

    # P0-2: wrapper dead while emulator stays live must record an error, never abandon.
    vm_home, binary, boot_log, receipt_path, receipt, processes = _make_direct_fixture(tmp_path)
    monkeypatch.setenv("NS_SLOTS_ROOT", str(tmp_path / "empty-slots"))
    monkeypatch.setattr(session.HostExclusiveLease, "_pid_alive", staticmethod(lambda _pid: True))
    monkeypatch.setattr(session, "_host_processes", lambda: dict(processes))
    proc = SimpleNamespace(pid=201, poll=lambda: None)
    monitor = nvram_lane.Monitor(tmp_path / "art-orphan", binary)
    monitor.bind(proc, "siliconsheep", 1_700_000_000, timeout=5, vm_home=vm_home)
    processes.pop(202)
    ticks = iter([False, True])
    monkeypatch.setattr(monitor.done, "wait", lambda _sec: next(ticks, True))
    monitor._watch()
    assert any("emulator remained live" in err for err in monitor.errors)
    assert monitor.rows[0]["ended"] is False

    # P1-2: post-exit receipt swapped to a symlink must NOT be swallowed as clean end.
    vm_home2, binary2, _log2, receipt_path2, _receipt2, procs2 = _make_direct_fixture(tmp_path / "t2")
    monkeypatch.setattr(session, "_host_processes", lambda: dict(procs2))
    monitor2 = nvram_lane.Monitor(tmp_path / "art-tamper", binary2)
    monitor2.bind(proc, "siliconsheep", 1_700_000_000, timeout=5, vm_home=vm_home2)
    procs2.pop(203)
    procs2.pop(202)
    target = tmp_path / "evil.json"
    target.write_text("{}", encoding="utf-8")
    receipt_path2.unlink()
    receipt_path2.symlink_to(target)
    ticks2 = iter([False, True])
    monkeypatch.setattr(monitor2.done, "wait", lambda _sec: next(ticks2, True))
    monitor2._watch()
    assert any("monitor refusal" in err for err in monitor2.errors)
    assert monitor2.rows[0]["ended"] is False


def test_monitor_retain_rom_source_attribution_and_exit_isolation(monkeypatch, tmp_path):
    from sse2e import nvram_lane, session

    vm_home, binary, _boot_log, receipt_path, receipt, processes = _make_direct_fixture(tmp_path)
    # Mismatched rom-source.json must be skipped (never copied as this run's provenance).
    (vm_home / "rom-source.json").write_text(
        json.dumps({"launcher_pid": 999, "launched_at_ms": receipt["startedUnixMs"], "selection": {}}),
        encoding="utf-8",
    )
    monkeypatch.setenv("NS_SLOTS_ROOT", str(tmp_path / "empty-slots"))
    monkeypatch.setattr(session.HostExclusiveLease, "_pid_alive", staticmethod(lambda _pid: True))
    monkeypatch.setattr(session, "_host_processes", lambda: dict(processes))
    proc = SimpleNamespace(pid=201, poll=lambda: None)
    with nvram_lane.Monitor(tmp_path / "art-rom", binary) as monitor:
        monitor.bind(proc, "siliconsheep", 1_700_000_000, timeout=5, vm_home=vm_home)
        receipt_path.unlink()
        processes.pop(203)
        processes.pop(202)
    assert monitor.errors == []
    assert not (tmp_path / "art-rom" / "0" / "run" / "rom-source.json").exists()
    assert (tmp_path / "art-rom" / "monitor.json").exists()

    # Symlink rom-source.json in __exit__ must record retention error without skipping monitor.json.
    vm_home2, binary2, _log2, receipt_path2, _receipt2, procs2 = _make_direct_fixture(tmp_path / "r2")
    monkeypatch.setattr(session, "_host_processes", lambda: dict(procs2))
    evil = tmp_path / "evil-rom.json"
    evil.write_text("{}", encoding="utf-8")
    (vm_home2 / "rom-source.json").symlink_to(evil)
    with nvram_lane.Monitor(tmp_path / "art-rom-bad", binary2) as monitor2:
        monitor2.bind(proc, "siliconsheep", 1_700_000_000, timeout=5, vm_home=vm_home2)
        receipt_path2.unlink()
        procs2.pop(203)
        procs2.pop(202)
    assert any("artifact retention refused" in err for err in monitor2.errors)
    assert (tmp_path / "art-rom-bad" / "monitor.json").exists()


def test_app_refusal_direct_rust_accepts_valid_and_rejects_bad_runs(monkeypatch, tmp_path):
    from sse2e import nvram_app

    # Put VMs inside a directory named "slot0" with a fake lease to verify no misclassification.
    vm_home = tmp_path / "slot0" / "mac-refuse.sheepvm"
    logs_dir = vm_home / "logs"
    state_dir = vm_home / "nvram-state"
    logs_dir.mkdir(parents=True)
    state_dir.mkdir(parents=True)
    (tmp_path / "slot0" / "lease").write_text("bogus=1\n", encoding="utf-8")
    (state_dir / "state.v1").write_bytes(b"corrupt-bytes")
    prev_log = logs_dir / "1700000000.log"
    prev_log.write_text("[NVRAM-NATIVE-WIRE] REFUSED old\n", encoding="utf-8")
    link = vm_home / "last_run.log"
    link.symlink_to(prev_log)
    seq = {"n": 0}

    def make_run(stdout_text, *, new_log=True, leave_receipt=False, rc=3, mutate_state=False, drop_link=False):
        artifacts = tmp_path / f"art-{os.urandom(3).hex()}"
        artifacts.mkdir()
        class FakeProc:
            pid = 301
            returncode = rc
            def communicate(self, timeout=None):
                if drop_link:
                    if link.exists() or link.is_symlink():
                        link.unlink()
                    return stdout_text, None
                if new_log:
                    seq["n"] += 1
                    fresh = logs_dir / f"17000000{seq['n']:02d}.log"
                    fresh.write_text("[NVRAM-NATIVE-WIRE] REFUSED corrupt store\n", encoding="utf-8")
                    if link.exists() or link.is_symlink():
                        link.unlink()
                    link.symlink_to(fresh)
                if leave_receipt:
                    (vm_home / "launch-receipt.json").write_text("{}\n", encoding="utf-8")
                if mutate_state:
                    (state_dir / "state.v1").write_bytes(b"mutated-bytes")
                return stdout_text, None
        adapter = SimpleNamespace(launch=lambda *_a, **_k: FakeProc())
        observer = SimpleNamespace(binary=tmp_path / "SheepShaver", launch=object())
        return SimpleNamespace(home=vm_home, vm_id=vm_home.name, adapter=adapter,
                               observer=observer, result={}), artifacts

    good_out = "\n".join([
        json.dumps({"event": "launched", "id": vm_home.name}),
        json.dumps({"event": "stopped", "id": vm_home.name, "code": 70, "admissionTimedOut": False}),
    ])
    run, artifacts = make_run(good_out)
    nvram_app.app_refusal(run, artifacts)
    assert run.result["refusal"]["identity"]["backend"] == "direct-rust"
    assert (artifacts / "refusal-slot" / "boot.log").read_text() == "[NVRAM-NATIVE-WIRE] REFUSED corrupt store\n"

    # Reused previous_log refused.
    run, artifacts = make_run(good_out, new_log=False)
    with pytest.raises(run_nvram.hilite.HarnessRefusal, match="previous run"):
        nvram_app.app_refusal(run, artifacts)

    # Missing last_run.log raises HarnessRefusal (not raw FileNotFoundError).
    run, artifacts = make_run(good_out, drop_link=True)
    with pytest.raises(run_nvram.hilite.HarnessRefusal, match="last_run.log unavailable"):
        nvram_app.app_refusal(run, artifacts)

    # Bad event streams refused: missing stopped, zero code, None code, bool code, reversed order, admissionTimedOut.
    bad_streams = [
        json.dumps({"event": "launched", "id": vm_home.name}),
        "\n".join([
            json.dumps({"event": "launched", "id": vm_home.name}),
            json.dumps({"event": "stopped", "id": vm_home.name, "code": 0}),
        ]),
        "\n".join([
            json.dumps({"event": "launched", "id": vm_home.name}),
            json.dumps({"event": "stopped", "id": vm_home.name, "code": None}),
        ]),
        "\n".join([
            json.dumps({"event": "launched", "id": vm_home.name}),
            json.dumps({"event": "stopped", "id": vm_home.name, "code": True}),
        ]),
        "\n".join([
            json.dumps({"event": "stopped", "id": vm_home.name, "code": 70}),
            json.dumps({"event": "launched", "id": vm_home.name}),
        ]),
        "\n".join([
            json.dumps({"event": "launched", "id": vm_home.name}),
            json.dumps({"event": "stopped", "id": vm_home.name, "code": 70, "admissionTimedOut": True}),
        ]),
    ]
    for bad_out in bad_streams:
        run, artifacts = make_run(bad_out)
        with pytest.raises(run_nvram.hilite.HarnessRefusal, match="launched and nonzero stopped"):
            nvram_app.app_refusal(run, artifacts)

    # Lingering launch-receipt.json refused.
    run, artifacts = make_run(good_out, leave_receipt=True)
    with pytest.raises(run_nvram.hilite.HarnessRefusal, match="launch-receipt.json"):
        nvram_app.app_refusal(run, artifacts)
    (vm_home / "launch-receipt.json").unlink()

    # Mutated nvram-state fails as GuestFailure.
    run, artifacts = make_run(good_out, mutate_state=True)
    with pytest.raises(run_nvram.hilite.GuestFailure, match="pre-guest boundary"):
        nvram_app.app_refusal(run, artifacts)
    (state_dir / "state.v1").write_bytes(b"corrupt-bytes")

    # TimeoutExpired binds with bounded timeout and signals emulator_pid.
    killed = []
    class TimeoutProc:
        pid = 301
        returncode = 3
        calls = 0
        def communicate(self, timeout=None):
            self.calls += 1
            if self.calls == 1:
                raise subprocess.TimeoutExpired(["app"], timeout)
            return "", None
    bound_kwargs = {}
    def fake_bind(proc, label, started, **kw):
        bound_kwargs.update(kw)
        return SimpleNamespace(
            verify=lambda: None,
            identity=SimpleNamespace(vm_home=vm_home, emulator_pid=4242, wrapper_pid=4241),
        )
    monkeypatch.setattr(os, "kill", lambda pid, sig: killed.append((pid, sig)))
    artifacts = tmp_path / "art-timeout"
    artifacts.mkdir()
    t_run = SimpleNamespace(
        home=vm_home,
        vm_id=vm_home.name,
        adapter=SimpleNamespace(launch=lambda *_a, **_k: TimeoutProc()),
        observer=SimpleNamespace(binary=tmp_path / "SheepShaver", launch=object(), bind=fake_bind),
        result={},
    )
    with pytest.raises(run_nvram.hilite.HarnessRefusal, match="exceeded the host bound"):
        nvram_app.app_refusal(t_run, artifacts)
    assert bound_kwargs["timeout"] == 15
    assert killed == [(4242, __import__("signal").SIGTERM)]


def test_hilite_direct_rust_stop_own_launch_and_shutdown_sigusr1(monkeypatch, tmp_path):
    from sse2e import hilite, nvram_lane, session

    vm_home, binary, boot_log, _receipt_path, _receipt, processes = _make_direct_fixture(tmp_path)
    monkeypatch.setattr(session.HostExclusiveLease, "_pid_alive", staticmethod(lambda _pid: True))
    monkeypatch.setattr(session, "_host_processes", lambda: dict(processes))
    identity = nvram_lane.direct_launch_identity(
        vm_home,
        invocation_pid=201,
        invocation_start=1_700_000_000,
        expected_binary=binary,
        expected_label="siliconsheep",
        processes=processes,
    )
    guard = nvram_lane.DirectLaunchGuard(identity, 201, 1_700_000_000, binary, "siliconsheep")
    run = hilite.Run.__new__(hilite.Run)
    run.guard = guard
    run.boot_log = boot_log
    run._wait_wrapper_before_term = True
    run.proc = SimpleNamespace(poll=lambda: None, terminate=lambda: None, wait=lambda timeout=None: 0)
    run.events = []
    run.log = lambda event, **kw: run.events.append((event, kw))

    killed = []
    # Simulate PermissionError fallback when host census raises HostExclusiveError.
    monkeypatch.setattr(session, "_host_processes", lambda: (_ for _ in ()).throw(session.HostExclusiveError("boom")))
    monkeypatch.setattr(guard, "verify", lambda **kw: None)
    def kill_side_effect(pid, sig):
        if sig == 0:
            raise PermissionError("uid reused")
        killed.append((pid, sig))
    monkeypatch.setattr(os, "kill", kill_side_effect)
    run.stop_own_launch()
    assert killed == [(203, __import__("signal").SIGTERM)]

    # shutdown() SIGUSR1 fallback uses DirectLaunchGuard emulator_pid.
    run2 = hilite.Run.__new__(hilite.Run)
    run2.guard = guard
    run2.boot_log = boot_log
    run2.args = SimpleNamespace(shutdown_timeout=5)
    run2.result = {}
    run2.events = []
    run2.log = lambda event, **kw: run2.events.append((event, kw))
    run2.alive = lambda: False
    run2.proc = SimpleNamespace(poll=lambda: 0, wait=lambda timeout=None: 0)
    run2.reader = SimpleNamespace(thread=SimpleNamespace(join=lambda timeout=None: None))
    run2.special_y = lambda labels: (_ for _ in ()).throw(RuntimeError("menu missing"))
    boot_log.write_text("[CUDA] authentic guest POWERDOWN acknowledged; Shutdown complete.\n", encoding="utf-8")
    monkeypatch.setattr(hilite.shutdown_wait, "wait_for_shutdown",
                        lambda **_kw: SimpleNamespace(to_dict=lambda: {"ok": True}))
    sigusr1 = []
    monkeypatch.setattr(os, "kill", lambda pid, sig: sigusr1.append((pid, sig)))
    run2.shutdown("test")
    assert sigusr1 == [(203, __import__("signal").SIGUSR1)]
    assert run2.result["shutdowns"][0]["how"] == "power-key-sigusr1"
