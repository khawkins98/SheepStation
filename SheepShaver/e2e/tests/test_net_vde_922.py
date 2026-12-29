"""Offline checks for the two private AppleTalk/VDE witness joins."""

from contextlib import contextmanager
import json
import shutil
import struct
from types import SimpleNamespace

import pytest

import run_net_vde_922 as lane


LABEL = "i3580-vde-abcdef-g0"
SOCKET = "/tmp/private/switch"
NONCE = bytes(range(40))
TARGET = [65280, 128]
ATTACH = {"event": "peer-attached", "label": LABEL, "socket": SOCKET}


def frame(nonce=NONCE, *, reply=False):
    guest = bytes.fromhex("525400123456")
    peer = bytes.fromhex("525400123457")
    llc = bytes.fromhex("aaaa03080007809b")
    ethernet = (peer + guest) if reply else (guest + peer)
    nodes = (203, 128, 221, 4) if reply else (128, 203, 4, 221)
    length = 14 + len(nonce)
    ddp = struct.pack(">HHHHBBBBB", length, 0, 65280, 65280, *nodes, 4)
    return (ethernet + struct.pack(">H", len(llc) + length) + llc + ddp
            + bytes([2 if reply else 1]) + nonce).ljust(60, b"\0")


def events(nonce=NONCE):
    return [ATTACH.copy(),
            {"event": "AEP-request", "target": TARGET, "frame": frame(nonce).hex()},
            {"event": "AEP-PASS", "target": TARGET, "nonce": nonce.hex(),
             "frame": frame(nonce, reply=True).hex()}]


def test_both_legs_have_exact_requests_and_replies():
    for nonce in (NONCE, bytes(range(56)), b"0" * 16):  # also keep the older peer's padded frame
        receipt = lane.score_echo(events(nonce), nonce, LABEL, SOCKET)
        assert receipt["nonce"] == nonce.hex()
        assert receipt["reply"] == frame(nonce, reply=True).hex()
        assert receipt["target"] == TARGET


@pytest.mark.parametrize("index", [0, 6, 13, 21, 22, 23, 27, 29, 30, 31, 32, 33, 34, 35, 75])
def test_mismatched_address_length_socket_function_or_payload_refuses(index):
    rows = events()
    reply = bytearray.fromhex(rows[-1]["frame"])
    reply[index] ^= 1
    rows[-1]["frame"] = reply.hex()
    with pytest.raises(lane.CustodyError):
        lane.score_echo(rows, NONCE, LABEL, SOCKET)


def test_wrong_run_epoch_socket_and_replayed_receipts_refuse():
    rows = events()
    for changed in (
        rows[1:], [rows[1], rows[0], rows[2]], [rows[0], rows[2]], [rows[0], rows[0], *rows[1:]]
    ):
        with pytest.raises(lane.CustodyError):
            lane.score_echo(changed, NONCE, LABEL, SOCKET)
    for nonce, label, endpoint in (
        (NONCE, LABEL[:-1] + "1", SOCKET),
        (NONCE, LABEL, SOCKET + "-other"),
        (NONCE[::-1], LABEL, SOCKET),
    ):
        with pytest.raises(lane.CustodyError):
            lane.score_echo(rows, nonce, label, endpoint)


GMAC_LOG = (
    "[GMAC-NET] backend=vde attached=1 tx={offered=2 sent=2 q-full=0} rx={host=3 delivered=3}\n"
    "[GMAC-FRAME] tx n=3 t=1.002 len=76 dst=ucast ddp type=4\n"
    "[GMAC-FRAME] rx n=2 t=1.001 len=76 dst=ucast ddp type=4\n"
)
GMAC_CAP_ROW = "[GMAC-FRAME] {direction} n=64 t=79.903 len=371 dst=bcast ip udp 68>67 [cap reached]\n"


def test_gmac_requires_both_directions_at_epoch_length_with_vde_and_delivered_frames():
    log = GMAC_LOG
    assert lane.gmac_path(log, 76)
    assert not lane.gmac_path(log, 92)
    for old, new in ((" type=4", " type=6"), ("tx n=", "tx-other n="), ("vde", "slirp"),
                     ("sent=2", "sent=0"), ("delivered=3", "delivered=0"), ("attached=1", "attached=0")):
        assert not lane.gmac_path(log.replace(old, new), 76)


def gmac_match_at_cap(direction):
    index = {"tx": 3, "rx": 2}[direction]
    log = GMAC_LOG.replace(f"{direction} n={index}", f"{direction} n=64")
    return "\n".join(line + " [cap reached]" if f"{direction} n=64" in line else line
                     for line in log.splitlines()) + "\n"


def without_gmac_witness(log, direction):
    return "".join(line for line in log.splitlines(keepends=True)
                   if not line.startswith(f"[GMAC-FRAME] {direction} "))


@pytest.mark.parametrize("direction", ["tx", "rx"])
def test_gmac_frame_64_can_supply_the_witness(direction):
    log = gmac_match_at_cap(direction)
    assert lane.gmac_path(log, 76)
    lane.await_gmac_path(lambda: log, 0, 76, 0, timeout=0)


@pytest.mark.parametrize("capped,uncapped", [("tx", "rx"), ("rx", "tx")])
@pytest.mark.parametrize("capped_has_witness", [False, True])
def test_active_uncapped_miss_is_guest_failure_with_opposite_cap(capped, uncapped, capped_has_witness):
    log = gmac_match_at_cap(capped)
    if not capped_has_witness:
        log = without_gmac_witness(log, capped) + GMAC_CAP_ROW.format(direction=capped)
    log = without_gmac_witness(log, uncapped)
    with pytest.raises(RuntimeError, match="lacked a fresh GMAC/VDE") as failure:
        lane.await_gmac_path(lambda: log, 0, 76, 0, timeout=0)
    assert type(failure.value) is RuntimeError


@pytest.mark.parametrize("direction", ["tx", "rx"])
@pytest.mark.parametrize("capped_before_window", [False, True])
def test_exhausted_gmac_frame_observation_without_witness_is_unmeasured(direction, capped_before_window):
    cap = GMAC_CAP_ROW.format(direction=direction)
    prefix = cap if capped_before_window else ""
    log = prefix + without_gmac_witness(GMAC_LOG, direction)
    log += "" if capped_before_window else cap
    with pytest.raises(lane.Unavailable, match=f"GMAC frame observation exhausted for {direction}"):
        lane.await_gmac_path(lambda: log, len(prefix), 76, 1, timeout=0)


def test_missing_gmac_witness_with_uncapped_observation_is_guest_failure():
    misleading = "[GMAC] #512 W txdma+0x0 size=2 val=0xc [cap reached; totals at exit]\n"
    with pytest.raises(RuntimeError, match="lacked a fresh GMAC/VDE") as failure:
        lane.await_gmac_path(lambda: misleading + GMAC_LOG, 0, 92, 0, timeout=0)
    assert type(failure.value) is RuntimeError


def test_switch_control_socket_replacement_refuses(monkeypatch, tmp_path):
    control = tmp_path / "ctl"
    proc = SimpleNamespace(pid=321, poll=lambda: None)
    changes = iter([(321, 1, 5), (321, 1, 6)])
    monkeypatch.setattr(lane, "switch_identity", lambda *args: next(changes))
    identity = lane.switch_identity(proc, control)
    with pytest.raises(lane.CustodyError, match="replaced"):
        lane.check_switch(proc, control, identity)


def test_missing_disk_is_unmeasured(tmp_path):
    with pytest.raises(lane.Unavailable, match="owned installed"):
        lane.prerequisites(tmp_path / "absent.dsk")


def test_launch_binds_binary_profile_lease_default_gmac_and_owned_paths(monkeypatch, tmp_path):
    import hashlib

    binary = tmp_path / "engine"
    binary.write_bytes(b"engine")
    sha = hashlib.sha256(b"engine").hexdigest()
    medium = tmp_path / "system.dsk"
    endpoint = tmp_path / "switch"
    launch = {
        "binary_md5": hashlib.md5(b"engine").hexdigest(),
        "label": LABEL,
        "profile": lane.PROFILE,
        "test_boot": "1",
        "args": f"--ether vde:{endpoint} --fastappletalk false --noclipboard true",
        "env": f"NS_NW_GMAC=1 NS_2853_ETHER_NDRV=0 NS_M18_ATA_IMAGE={medium}",
    }
    guest = SimpleNamespace(lease_identity=SimpleNamespace(label=LABEL))
    provenance = {"binary_sha256": sha}
    monkeypatch.setattr(lane.journey, "validate_provenance", lambda _: (binary, provenance, launch))
    assert lane.bind_launch(guest, sha, endpoint, medium) == (provenance, launch)

    for key, wrong in (
        ("binary_md5", "stale"), ("label", "prior-run"), ("profile", "wrong-profile"),
        ("test_boot", "0"),
        ("args", launch["args"].replace(str(endpoint), str(endpoint) + "-other")),
        ("args", launch["args"].removesuffix(" --noclipboard true")),
        ("args", launch["args"].replace("--noclipboard true", "--noclipboard false")),
        ("env", launch["env"].replace("NS_2853_ETHER_NDRV=0", "NS_2853_ETHER_NDRV=1")),
        ("env", launch["env"].replace(str(medium), str(medium) + ".other")),
    ):
        with monkeypatch.context() as patch:
            patch.setitem(launch, key, wrong)
            with pytest.raises(lane.CustodyError):
                lane.bind_launch(guest, sha, endpoint, medium)
    with pytest.raises(lane.CustodyError):
        lane.bind_launch(guest, "stale", endpoint, medium)


def test_missing_rom_is_unmeasured_before_any_launch(monkeypatch, tmp_path):
    image = tmp_path / "system.dsk"
    image.touch()
    monkeypatch.setattr(lane.shutil, "which", lambda _: "/usr/local/bin/vde_switch")
    monkeypatch.setattr(lane.ctypes.util, "find_library", lambda _: "libvdeplug.dylib")
    monkeypatch.setattr(lane.ctypes, "CDLL", lambda _: object())

    def unavailable(asset):
        assert asset == "rom-newworld-922"
        raise RuntimeError("no owned ROM asset")

    monkeypatch.setattr(lane.session, "resolve_sheep_asset", unavailable)
    with pytest.raises(lane.Unavailable, match="required v02.28 ROM unavailable"):
        lane.prerequisites(image)


def test_shutdown_reads_pinned_log_only_after_the_wrapper_has_exited(monkeypatch, tmp_path):
    calls = []

    def select(*args):
        calls.append(("menu", args))
        raise lane.session.LifecycleLeaseExited("emulator exited after the menu release")

    runner = SimpleNamespace(
        proc=SimpleNamespace(),
        wait=lambda timeout: calls.append(("wait", timeout)) or 0,
        read_scored_boot_log=lambda: calls.append(("read-completed",)) or "completed-log",
        slot_outcome=lambda: {"exit": 0, "lease_exit_status": "0"},
    )
    guest = SimpleNamespace(runner=runner, boot_log=tmp_path / "boot.log")
    monkeypatch.setattr(lane, "finder", lambda _: object())
    monkeypatch.setattr(lane.hilite, "special_item_y", lambda *_: 140)
    monkeypatch.setattr(lane.shutdown_wait, "popen_poll", lambda _: lambda: 0)
    monkeypatch.setattr(lane.shutdown_wait, "wait_for_shutdown", lambda **_: SimpleNamespace(
        to_dict=lambda: {"exit": 0},
    ))

    final, outcome = lane.shutdown_from_finder(guest, SimpleNamespace(menu_select=select))
    assert final == "completed-log"
    assert outcome["slot_outcome"]["lease_exit_status"] == "0"
    assert calls == [("menu", (230, 270, 140)), ("wait", 60), ("read-completed",)]


@pytest.fixture
def offline_run(monkeypatch, tmp_path):
    image = tmp_path / "source.dsk"
    image.write_bytes(b"fixture")
    binary = tmp_path / "engine"
    binary.write_bytes(b"engine")
    args = SimpleNamespace(artifact_dir=tmp_path / "run", system=image)
    monkeypatch.setattr(lane.session, "EMULATOR", binary)
    def clone_fixture(src, dst):
        shutil.copyfile(src, dst)
        return dst

    monkeypatch.setattr(lane.session, "clone_disk", clone_fixture)
    monkeypatch.setattr(lane.session, "apply_su_schedule", lambda *_: None)
    monkeypatch.setattr(lane.hilite, "boot_volume_name", lambda _: "fixture")
    monkeypatch.setattr(lane.drive, "reactor_shutdown", lambda: None)
    monkeypatch.setattr(lane, "subprocess", SimpleNamespace(
        check_output=lambda *_args, **_kw: "libvdeplug",
        run=lambda *_args, **_kw: None,
    ))

    @contextmanager
    def fake_child(*_):
        yield object()

    def fake_switch_wait(_predicate, _seconds, reason, **_kw):
        assert reason == "private switch did not publish its socket"

    monkeypatch.setattr(lane, "child", fake_child)
    monkeypatch.setattr(lane, "wait_for", fake_switch_wait)
    monkeypatch.setattr(lane, "switch_identity", lambda *_: (42, 1, 2))
    return args, binary


@pytest.mark.parametrize("has_admission", [False, True])
def test_missing_owned_slot_is_unmeasured(monkeypatch, offline_run, has_admission):
    args, _ = offline_run
    monkeypatch.delenv("NS_BOOT_ADMITTED", raising=False)
    if has_admission:
        monkeypatch.setattr(lane.session, "_shared_boot_admission", lambda **_: {"mode": "shared"})

        def absent_lease(_):
            raise lane.session.LifecycleLeaseNotPublished("no slot lease from this invocation")

        monkeypatch.setattr(lane.session.SlotRunner, "start", absent_lease)
    else:
        def unexpected_launch(_):
            pytest.fail("guest launch attempted without boot admission")

        monkeypatch.setattr(lane.session.SlotRunner, "start", unexpected_launch)

    assert lane.run(args, "unused") == 3
    result = json.loads((args.artifact_dir / "result.json").read_text())
    assert result["verdict"] == "UNMEASURED"
    assert "no owned guest slot admitted" in result["reason"]


def test_mismatched_launch_revision_is_fatal_harness(monkeypatch, offline_run):
    args, binary = offline_run
    monkeypatch.setattr(lane.session, "_shared_boot_admission", lambda **_: {"mode": "shared"})
    monkeypatch.setattr(lane.session, "git_revision", lambda: "a" * 40)

    def mock_start(runner):
        runner.run_dir = args.artifact_dir
        runner.guard = SimpleNamespace(identity=SimpleNamespace(to_dict=lambda: {"label": runner.label}))

    monkeypatch.setattr(lane.session.SlotRunner, "start", mock_start)
    monkeypatch.setattr(lane.session.SlotRunner, "launch_metadata", lambda _: {
        "binary": str(binary), "git_head": "b" * 40,
    })
    assert lane.run(args, "unused") == 4
    result = json.loads((args.artifact_dir / "result.json").read_text())
    assert result["verdict"] == "FATAL-HARNESS"
    assert "did not match the repository revision" in result["reason"]
