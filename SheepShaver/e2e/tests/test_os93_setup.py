"""Offline harness contracts only: these tests make no live product claim."""
import json
from pathlib import Path
from types import SimpleNamespace

import pytest
import run_os93_setup as setup


@pytest.mark.parametrize("existing", [None, Path("/stopped.dsk")])
def test_product_request_has_separate_installer_and_native_intent(existing):
    req = setup.create_request(Path("/universal.iso"), existing)
    assert req["os93Installer"] == "/universal.iso"
    assert req["machineCapability"] == "enhanced"
    assert req["nativeNvram"] is True
    assert req["ramMb"] == 256
    assert req["osTarget"] == "macos922"
    assert req["romPath"] == req["romOverride"] == ""
    assert req["systemDiskGib"] == req["targetDiskSizeGb"] == 4
    assert req["targetDiskMode"] == ("existing" if existing else "create")
    assert req["targetDiskPath"] == (str(existing) if existing else "")
    assert req["confirmedFullCopy"] == bool(existing)
    assert "stageGuestTools" not in req


def test_environment_cannot_inject_companion_or_user_state(tmp_path, monkeypatch):
    binary = tmp_path / "silicon-sheep"
    binary.touch()
    monkeypatch.setenv("NS_M18_DISK_CLASSIC_IMAGE", "/untrusted.img")
    monkeypatch.setenv("NS_OS93_STARTUP", "installer")
    monkeypatch.setenv("NS_M18_OFCI_BOOTPATH", "/pci/mac-io/ata-3/ata-disk@0:6")
    monkeypatch.setenv("NS_SHEEPSSL_DIR", "/user/Library")
    adapter = setup.Product(binary, tmp_path / "private" / "Library", emulator=binary, disc=tmp_path)
    env = adapter.environment()
    assert "NS_M18_DISK_CLASSIC_IMAGE" not in env
    assert "NS_OS93_STARTUP" not in env and "NS_M18_OFCI_BOOTPATH" not in env
    assert env["TMPDIR"] == str(adapter.library.parent)
    assert env["NS_UPGRADE_DISC_BUNDLE"] == str(tmp_path)
    assert env["NS_GUEST_TOOLS_BUNDLE"] == str(tmp_path)
    assert env["NS_SHEEPSSL_DIR"] == str(tmp_path / "private" / "sheepssl")
    assert adapter.command("create")[3:] == ["--library", str(adapter.library)]


def test_private_paths_reject_escape_and_symlink(tmp_path):
    home = tmp_path / "private"
    home.mkdir()
    outside = tmp_path / "user.dsk"
    outside.touch()
    (home / "system.dsk").symlink_to(outside)
    for path in (outside, home / "system.dsk", home):
        with pytest.raises(RuntimeError, match="escapes"):
            setup.contained(path, home)


def test_disc_verifies_image_and_catalog_pins(tmp_path):
    image = tmp_path / "disc.img"
    image.write_bytes(b"fixture, not guest media")
    catalog = tmp_path / "upgrade-disc.json"
    catalog.write_text(json.dumps({"media": {"image_sha256": setup.engine.digest(image)}}))
    pin = dict(image_filename=image.name, image_sha256=setup.engine.digest(image),
               catalog_sha256=setup.engine.digest(catalog))
    (tmp_path / "upgrade-disc-pin.json").write_text(json.dumps(pin))
    assert setup.verify_disc(tmp_path)[0] == image
    image.write_bytes(b"changed")
    with pytest.raises(RuntimeError, match="pin mismatch"):
        setup.verify_disc(tmp_path)


@pytest.mark.parametrize("phase", ["pending", "checking", None])
def test_profile_state_requires_exact_phase(phase):
    setup.setup_state({"os93_setup": phase}, phase)
    for wrong in ("incomplete", "unexpected"):
        with pytest.raises(RuntimeError, match="expected setup"):
            setup.setup_state({"os93_setup": wrong}, phase)
    if phase is not None:
        with pytest.raises(RuntimeError):
            setup.setup_state({}, phase)


def test_stored_library_profile_supports_current_and_legacy_envelopes(tmp_path):
    profile = {"id": "private.sheepvm", "os93_setup": "checking"}
    for content in ([profile], {"profiles": [profile]}):
        (tmp_path / "vms.json").write_text(json.dumps(content))
        assert setup.stored_profile(tmp_path, profile["id"]) == profile
    (tmp_path / "vms.json").write_text(json.dumps([profile, profile]))
    with pytest.raises(RuntimeError, match="duplicate"):
        setup.stored_profile(tmp_path, profile["id"])


def receipt_fixture(tmp_path):
    fields = dict(data_fork_sha256="d", resource_fork_sha256="r", data_fork_bytes=4,
                  resource_fork_bytes=8)
    payload = dict(install_path="/App", finder_metadata=dict(file_type="APPL", creator="test"), **fields)
    packages = [dict(package_id=p, version="9.3", payloads=[payload]) for p in
                ("org.sheepstation.os", "org.sheepstation.sheepbatchimage")]
    catalog = tmp_path / "catalog.json"
    catalog.write_text(json.dumps(dict(packages=packages)))
    directory = tmp_path / "sheeppkg-v2-installed"
    directory.mkdir()
    for package in packages:
        receipt = dict(vmId="private.sheepvm", diskName="system.dsk", packageId=package["package_id"],
                       version="9.3", imageSha256="pin", payloads=[{setup.camel(k): v for k, v in dict(install_path="/App",
                       file_type="APPL", creator="test", **fields).items()}])
        (directory / (package["package_id"] + ".json")).write_text(json.dumps(receipt))
    return catalog, dict(id="private.sheepvm", system_disk=str(tmp_path / "system.dsk")), dict(image_sha256="pin")


@pytest.mark.parametrize("mutation", ["vmId", "diskName", "imageSha256", "fork", "missing", "duplicate"])
def test_adoption_receipts_bind_private_disk_and_every_fork(tmp_path, mutation):
    catalog, profile, pin = receipt_fixture(tmp_path)
    assert len(setup.verify_receipts(tmp_path, profile, catalog, pin)) == 2
    path = tmp_path / "sheeppkg-v2-installed/org.sheepstation.os.json"
    receipt = json.loads(path.read_text())
    if mutation == "fork":
        receipt["payloads"][0]["resourceForkSha256"] = "wrong"
    elif mutation == "missing":
        receipt["payloads"] = []
    elif mutation == "duplicate":
        receipt["payloads"] *= 2
    else:
        receipt[mutation] = "other"
    path.write_text(json.dumps(receipt))
    with pytest.raises(RuntimeError):
        setup.verify_receipts(tmp_path, profile, catalog, pin)


@pytest.mark.parametrize("unwind", [setup.session.CUDA_UNWIND_MARKER, setup.session.PMU_UNWIND_MARKER])
def test_live_state_cannot_clear_on_desktop_or_restart_alone(unwind):
    engine = setup.engine
    choice = ("[OF-BOOTDEV] /chosen bootpath from NVRAM common boot-device='target' "
              "-> '/pci/mac-io/ata-3/ata-disk@0:8'")
    desktop = "\n".join((unwind, choice, engine.SYSTEM, engine.READY))
    target = desktop + "\n" + engine.HD_SYSTEM
    for text in (engine.READY, unwind, target):
        setup.verify_live_state({"os93_setup": "pending"}, text, 8)
        with pytest.raises(RuntimeError):
            setup.verify_live_state({}, text, 8)
    checking = {"os93_setup": "checking"}
    for text in (engine.READY, desktop, target.replace("drive=8", "drive=4"),
                 target.replace("generation=2", "generation=1"),
                 target.replace("ata-disk@0", "atapi-disk@1"),
                 target.replace("ata-disk@0", "ata-disk@1"), choice + "\n" + unwind + engine.SYSTEM):
        with pytest.raises(RuntimeError):
            setup.verify_live_state(checking, text, 8)
    with pytest.raises(RuntimeError):
        setup.verify_live_state(checking, target, 6)
    setup.verify_live_state(checking, target, 8)


def test_unified_disc_constants_match_installer_resources():
    assert setup.engine.DISC == setup.UNIFIED_DISC == "SheepStation"
    assert setup.engine.GT_PREINSTALL_LABEL == (
        "Pre-install Guest Tools (Pointer, Hibernate, Webcam, Settings, Dock)"
    )
