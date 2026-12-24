"""Cleanup ownership regressions: no real processes or signals."""
import json
import signal
from datetime import datetime
from types import SimpleNamespace

import pytest
import run_golden_path as golden


@pytest.fixture(params=["legacy", "schema2"])
def slot(tmp_path, monkeypatch, request):
    library = tmp_path / "journey with spaces" / "VMs"
    home = library / "own.sheepvm"
    home.mkdir(parents=True)
    profiles = [{"id": home.name}]
    manifest = (profiles if request.param == "legacy" else {
        "schema": 2, "revision": "a" * 32, "profiles": profiles,
        "incarnations": {home.name: "b" * 32},
    })
    (library / "vms.json").write_text(json.dumps(manifest))
    run = tmp_path / "slots" / "slot0" / "runs" / "generation"
    run.mkdir(parents=True)
    lease = run.parents[1] / "lease"
    now = datetime.now().replace(microsecond=0)
    fields = {"emu_pid": "4242", "wrapper_pid": "4000", "start": str(int(now.timestamp())),
              "emu_start": str(int(now.timestamp())), "rundir": str(run), "label": "owned-stage"}
    launch = {"binary": "/test/SheepShaver", "prefs": str(run / "prefs"),
              "env": f"NS_M18_ASSET=/ROM with spaces HOME={home} NS_INPUT_LOCKOUT=1"}
    state = SimpleNamespace(library=library, home=home, run=run, lease=lease,
                            fields=fields, launch=launch, now=now,
                            args=f"/test/SheepShaver --config {run}/prefs")
    def save():
        lease.write_text("".join(f"{k}={v}\n" for k, v in fields.items()))
        (run / "launch").write_text("".join(f"{k}={v}\n" for k, v in launch.items()))
    state.save = save
    save()
    def ps(command, **kwargs):
        if command == ["ps", "-Ao", "pid=,args="]:
            return SimpleNamespace(returncode=0, stdout=f"4242 {state.args}\n")
        assert command == ["ps", "-p", "4242", "-o", "lstart="]
        return SimpleNamespace(returncode=0, stdout=state.now.strftime("%a %b %d %H:%M:%S %Y"))
    monkeypatch.setattr(golden.subprocess, "run", ps)
    return state


def test_owned_vm_home_and_exact_live_lease_are_selected(slot):
    # Actual slot launch records repeat advisory ata_identity before/after cloning.
    with (slot.run / "launch").open("a") as out:
        out.write("ata_identity=\nata_identity=final-media-identity\n")
    assert golden.stage_leftovers(slot.library) == [4242]


def test_foreign_media_reference_cannot_confer_ownership(slot, monkeypatch):
    # R59 matched R60's legacy ISO reference despite R60's private HOME/ATA.
    foreign = slot.library.parent.parent / "other-run" / "home"
    slot.launch["env"] = (f"NS_M18_DISK_ISO={slot.home}/disks/target.dsk "
                          f"HOME={foreign} NS_M18_ATA_IMAGE={foreign}/target.dsk")
    slot.save()
    signals = []
    monkeypatch.setattr(golden.os, "kill", lambda *args: signals.append(args))
    assert golden.stage_leftovers(slot.library) == []
    golden.reap_stage_leftovers(slot.library, settle=0)
    assert signals == []


@pytest.mark.parametrize("mutation", ["duplicate-home", "missing-home", "foreign-home-prefix",
                                      "wrong-pid", "wrong-run", "missing-start", "reused-pid",
                                      "wrong-config", "wrong-binary", "duplicate-lease",
                                      "missing-label", "empty-label", "duplicate-label"])
def test_ambiguous_or_stale_authority_is_refused(slot, mutation):
    if mutation == "duplicate-home":
        slot.launch["env"] += f" HOME={slot.home}"
    elif mutation == "missing-home":
        slot.launch["env"] = f"NS_M18_ATA_IMAGE={slot.home}/target.dsk"
    elif mutation == "foreign-home-prefix":
        slot.launch["env"] = f"HOME={slot.home}-foreign"
    elif mutation == "wrong-pid":
        slot.fields["emu_pid"] = "99"
    elif mutation == "wrong-run":
        slot.fields["rundir"] = str(slot.run.parent / "previous")
    elif mutation == "missing-start":
        del slot.fields["emu_start"]
    elif mutation == "reused-pid":
        slot.fields["emu_start"] = str(int(slot.now.timestamp()) - 60)
    elif mutation == "missing-label":
        del slot.fields["label"]
    elif mutation == "empty-label":
        slot.fields["label"] = " "
    elif mutation == "wrong-config":
        slot.args = slot.args.replace("/prefs", "/other-config")
    elif mutation == "wrong-binary":
        slot.args = slot.args.replace("/test/SheepShaver", "/other/SheepShaver")
    slot.save()
    if mutation == "duplicate-lease":
        with slot.lease.open("a") as out:
            out.write("emu_pid=4242\n")
    if mutation == "duplicate-label":
        with slot.lease.open("a") as out:
            out.write("label=owned-stage\n")
    assert golden.stage_leftovers(slot.library) == []


@pytest.mark.parametrize("field", ["start", "label"])
def test_slot_turnover_during_settle_refuses_termination(slot, monkeypatch, field):
    signals = []
    def kill(pid, sig):
        signals.append((pid, sig))
        if sig == signal.SIGUSR1:
            slot.fields[field] = (str(int(slot.fields["start"]) + 1)
                                  if field == "start" else "replacement-stage")
            slot.save()
    monkeypatch.setattr(golden.os, "kill", kill)
    monkeypatch.setattr(golden, "process_is_alive", lambda _: True)
    golden.reap_stage_leftovers(slot.library, settle=0)
    assert signals == [(4242, signal.SIGUSR1)]


def test_missing_library_manifest_never_signals(slot, monkeypatch):
    (slot.library / "vms.json").unlink()
    monkeypatch.setattr(golden.os, "kill", lambda *_: pytest.fail("ambiguous cleanup signaled"))
    golden.reap_stage_leftovers(slot.library, settle=0)


@pytest.fixture
def direct_guest(tmp_path, monkeypatch):
    library = (tmp_path / "journey with spaces" / "VMs").resolve()
    home = library / "own.sheepvm"
    home.mkdir(parents=True)
    (library / "vms.json").write_text(json.dumps([{"id": home.name}]))
    now = datetime.now().replace(microsecond=0)
    receipt = {
        "schema": 1,
        "vmId": home.name,
        "macName": "Own Mac",
        "profile": "newworld-native-product-v0228",
        "launcherPid": 4000,
        "launcherUid": 501,
        "launcherBirth": int(now.timestamp() * 1000),
        "emulatorPid": 5151,
        "emulatorPath": "/test/SheepShaver",
        "startedUnixMs": int(now.timestamp() * 1000),
    }
    state = SimpleNamespace(
        library=library,
        home=home,
        now=now,
        receipt=receipt,
        args=f"/test/SheepShaver --config {home}/prefs --nvram-id abc",
    )

    def save():
        (home / "launch-receipt.json").write_text(json.dumps(state.receipt))

    state.save = save
    save()

    def ps(command, **kwargs):
        if command == ["ps", "-Ao", "pid=,args="]:
            return SimpleNamespace(returncode=0, stdout=f"5151 {state.args}\n")
        assert command == ["ps", "-p", "5151", "-o", "lstart="]
        return SimpleNamespace(returncode=0, stdout=state.now.strftime("%a %b %d %H:%M:%S %Y"))

    monkeypatch.setattr(golden.subprocess, "run", ps)
    return state


def test_direct_rust_owned_guest_is_selected_with_and_without_receipt(direct_guest):
    assert golden.stage_leftovers(direct_guest.library) == [5151]
    (direct_guest.home / "launch-receipt.json").unlink()
    assert golden.stage_leftovers(direct_guest.library) == [5151]


@pytest.mark.parametrize("mutation", [
    "foreign-home-prefix", "wrong-config", "wrong-binary",
    "receipt-wrong-pid", "receipt-wrong-vm", "receipt-wrong-binary", "receipt-reused-pid",
])
def test_direct_rust_ambiguous_or_foreign_authority_is_refused(direct_guest, mutation):
    if mutation == "foreign-home-prefix":
        direct_guest.args = f"/test/SheepShaver --config {direct_guest.home}-foreign/prefs"
    elif mutation == "wrong-config":
        direct_guest.args = f"/test/SheepShaver --config {direct_guest.home}/prefs-other"
    elif mutation == "wrong-binary":
        direct_guest.args = f"/test/other_tool --config {direct_guest.home}/prefs"
    elif mutation == "receipt-wrong-pid":
        direct_guest.receipt["emulatorPid"] = 9999
    elif mutation == "receipt-wrong-vm":
        direct_guest.receipt["vmId"] = "other.sheepvm"
    elif mutation == "receipt-wrong-binary":
        direct_guest.receipt["emulatorPath"] = "/other/SheepShaver"
    elif mutation == "receipt-reused-pid":
        direct_guest.receipt["startedUnixMs"] = int((direct_guest.now.timestamp() - 60) * 1000)
    direct_guest.save()
    assert golden.stage_leftovers(direct_guest.library) == []


def test_direct_rust_receipt_turnover_during_settle_refuses_termination(direct_guest, monkeypatch):
    signals = []

    def kill(pid, sig):
        signals.append((pid, sig))
        if sig == signal.SIGUSR1:
            direct_guest.receipt["startedUnixMs"] += 10_000
            direct_guest.save()

    monkeypatch.setattr(golden.os, "kill", kill)
    monkeypatch.setattr(golden, "process_is_alive", lambda _: True)
    golden.reap_stage_leftovers(direct_guest.library, settle=0)
    assert signals == [(5151, signal.SIGUSR1)]
