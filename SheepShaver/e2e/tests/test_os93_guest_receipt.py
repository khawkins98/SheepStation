"""Asset-free checks against the offline reader's synthetic HFS+ volume."""
import hashlib
from io import BytesIO
import json
from pathlib import Path
import struct

import pytest

from sse2e import os93_guest_receipt as receipt
import test_ns_hfs_disk_receipt as fixture


def install_record(
    image,
    *,
    data=b"SHEEPSTATION-OS-RECEIPT/1\rOS=9.3\rAPP=1\rGT_PREINSTALLED=0\r",
    resource=b"",
    creator=b"SSOS",
    file_type=b"TEXT",
    parent=11,
    name="SheepStation OS Receipt",
):
    record = bytearray(fixture.catalog_record(
        cnid=200, name_text=name, parent=parent, extent_start=40, size=len(data),
        resource_size=len(resource), resource_total=1 if resource else 0,
        resource_start=41 if resource else 0))
    at = len(record) - 248 + 48
    record[at:at + 8] = file_type + creator
    offset = (fixture.BASE + 19) * fixture.BS
    image[offset:offset + fixture.BS] = fixture.node(-1, [record], blink=13)
    for block, body in ((40, data), (41, resource)):
        offset = (fixture.BASE + block) * fixture.BS
        image[offset:offset + len(body)] = body


def _make_file_record(
    *,
    cnid: int,
    name: str,
    parent: int,
    file_type: bytes,
    creator: bytes,
    extent_start: int,
    size: int = 1,
    resource_size: int = 2,
    resource_start: int = 0,
):
    record = bytearray(fixture.catalog_record(
        cnid=cnid, name_text=name, parent=parent, extent_start=extent_start,
        size=size, resource_size=resource_size,
        resource_total=1 if resource_size else 0,
        resource_start=resource_start,
    ))
    at = len(record) - 248 + 48
    record[at:at + 10] = file_type + creator + b"\x01\x00"
    return record


@pytest.fixture
def target(monkeypatch, tmp_path):
    image = fixture.image()
    fixture.apm_entry(image, 5, 5, fixture.PROBE, 64, "Free", "Apple_Free")
    bs, base = fixture.BS, fixture.BASE
    vh = (base + 2) * bs
    struct.pack_into(">I", image, vh + 4, 0x100)
    fixture.fork(image, vh + 272, 15 * bs, 15, 5, 15)

    def put(block, data):
        offset = (base + block) * bs
        image[offset:offset + len(data)] = data

    put(5, fixture.header_node(first_leaf=2, last_leaf=14, total_nodes=15, root=1))
    put(6, fixture.node(0, [b"index"]))
    put(7, fixture.node(-1, [fixture.catalog_folder_record(2, 1, "Disk"),
                             fixture.catalog_folder_record(10, 2, "System Folder"),
                             fixture.catalog_folder_record(11, 10, "Preferences"),
                             fixture.catalog_folder_record(12, 10, "Extensions")], flink=3))
    put(8, fixture.node(-1, [fixture.catalog_folder_record(13, 10, "Control Panels"),
                             fixture.catalog_folder_record(14, 2, "Applications (Mac OS 9)")],
                        flink=4, blink=2))
    for n, name in enumerate(("System", "Finder", "Mac OS ROM", "StartupScreen", "App")):
        record = _make_file_record(
            cnid=100 + n, name=name, parent=10,
            file_type=b"TEXT", creator=b"ttxt",
            extent_start=20 + n, size=1, resource_size=2, resource_start=30 + n,
        )
        put(9 + n, fixture.node(-1, [record], flink=5 + n, blink=3 + n))
        put(20 + n, b"d")
        put(30 + n, b"rs")

    gt_defs = (
        (12, "SheepStation Pointer", b"INIT", b"NSGT"),
        (12, "SheepStation Hibernate", b"INIT", b"NSGT"),
        (12, "SheepStation Webcam", b"INIT", b"NSGT"),
        (13, "SheepStation Settings", b"APPL", b"NSGT"),
        (14, "SheepStation Dock", b"APPL", b"NSGT"),
    )
    for n, (parent_id, name, ftype, creator) in enumerate(gt_defs):
        record = _make_file_record(
            cnid=150 + n, name=name, parent=parent_id,
            file_type=ftype, creator=creator,
            extent_start=25 + n, size=1, resource_size=2, resource_start=35 + n,
        )
        put(14 + n, fixture.node(-1, [record], flink=10 + n, blink=8 + n))
        put(25 + n, b"d")
        put(35 + n, b"rs")

    install_record(image)

    class Reader(receipt.hfs.Reader):
        def __init__(self, path):
            self.size = len(image)
            self.fp = BytesIO(image)

    monkeypatch.setattr(receipt.hfs, "Reader", Reader)
    packages = []
    for package_id, name in [(receipt.OS_PACKAGE, "StartupScreen"), (receipt.APP_PACKAGE, "App")]:
        packages.append({"package_id": package_id, "payloads": [{
            "install_path": f"/System Folder/{name}",
            "finder_metadata": {"file_type": "TEXT", "creator": "ttxt", "fd_flags": 0},
            "data_fork_bytes": 1, "data_fork_sha256": hashlib.sha256(b"d").hexdigest(),
            "resource_fork_bytes": 2, "resource_fork_sha256": hashlib.sha256(b"rs").hexdigest(),
        }]})

    def verify(**kwargs):
        catalog = tmp_path / "upgrade-disc.json"
        catalog.write_text(json.dumps({"schema": "sheepstation-upgrade-disc/1",
                                       "target_os_version": "9.3", "packages": packages}))
        return receipt.verify_install(Path("in-memory"), catalog, **kwargs)

    return verify, packages, image


def test_selected_packages_and_clean_unmount(target):
    verify, packages, image = target
    assert set(verify()["packages"]) == {receipt.OS_PACKAGE, receipt.APP_PACKAGE}
    packages.pop()
    with pytest.raises(ValueError, match="sheepbatchimage"):
        verify()
    install_record(image, data=receipt.expected_os_receipt_bytes(include_app=False, gt_preinstalled=False))
    assert list(verify(include_app=False)["packages"]) == [receipt.OS_PACKAGE]
    image[(fixture.BASE + 2) * fixture.BS + 6] = 0
    with pytest.raises(ValueError, match="cleanly unmounted"):
        verify(include_app=False)


@pytest.mark.parametrize(("field", "replacement", "error"), [
    ("install_path", "/Unknown/StartupScreen", "missing installed file"),
    ("finder_metadata", {"file_type": "TEXT", "creator": "xxxx"}, "creator"),
    ("finder_metadata", {"file_type": "PICT", "creator": "ttxt"}, "file_type"),
    ("data_fork_bytes", 0, "data fork length"),
    ("resource_fork_bytes", 0, "resource fork length"),
    ("data_fork_sha256", "0" * 64, "data fork SHA-256"),
    ("resource_fork_sha256", "0" * 64, "resource fork SHA-256"),
])
def test_wrong_file_rejected(target, field, replacement, error):
    verify, packages, _ = target
    packages[0]["payloads"][0][field] = replacement
    with pytest.raises(ValueError, match=error):
        verify()


@pytest.mark.parametrize("include_app", [True, False])
@pytest.mark.parametrize("gt_preinstalled", [True, False])
def test_exact_install_record(target, include_app, gt_preinstalled):
    verify, _, image = target
    data = receipt.expected_os_receipt_bytes(
        include_app=include_app,
        gt_preinstalled=gt_preinstalled,
    )
    install_record(image, data=data)
    record = verify(include_app=include_app, gt_preinstalled=gt_preinstalled)["install_record"]
    assert record["install_path"] == receipt.INSTALL_RECORD
    assert record["file_type"] == "TEXT"
    assert record["creator"] == "SSOS"
    assert record["data_fork_sha256"] == hashlib.sha256(data).hexdigest()
    assert record["resource_fork_bytes"] == 0


@pytest.mark.parametrize(("kwargs", "error"), [
    ({"data": b"SHEEPSTATION-OS-RECEIPT/1\rOS=9.3\rAPP=1\rGT_PREINSTALLED=0\n"}, "data fork SHA-256"),
    ({"data": b"SHEEPSTATION-OS-RECEIPT/1\rOS=9.3\rAPP=1\rGT_PREINSTALLED=0\r\n"}, "data fork length"),
    ({"data": b"SHEEPSTATION-OS-RECEIPT/2\rOS=9.3\rAPP=1\rGT_PREINSTALLED=0\r"}, "data fork SHA-256"),
    ({"resource": b"x"}, "resource fork length"),
    ({"file_type": b"APPL"}, "file_type"),
    ({"creator": b"SS93"}, "creator"),
    ({"parent": 10}, "missing installed file"),
    ({"name": "SheepStation 9.3 Install"}, "missing installed file"),
])
def test_invalid_install_record(target, kwargs, error):
    verify, _, image = target
    install_record(image, **kwargs)
    with pytest.raises(ValueError, match=error):
        verify()


@pytest.mark.parametrize("include_app", [True, False])
def test_record_selection_discrepancy(target, include_app):
    verify, _, image = target
    install_record(
        image,
        data=receipt.expected_os_receipt_bytes(include_app=not include_app, gt_preinstalled=False),
    )
    with pytest.raises(ValueError, match="data fork SHA-256"):
        verify(include_app=include_app)


def test_gt_preinstalled_verifies_files_and_rejects_missing(target):
    verify, _, image = target
    install_record(
        image,
        data=receipt.expected_os_receipt_bytes(include_app=True, gt_preinstalled=True),
    )
    res = verify(include_app=True, gt_preinstalled=True)
    assert len(res["guest_tools"]) == len(receipt.PREINSTALLED_GUEST_TOOLS)
    assert res["guest_tools"]["/System Folder/Extensions/SheepStation Pointer"]["file_type"] == "INIT"
    assert res["guest_tools"]["/Applications (Mac OS 9)/SheepStation Dock"]["file_type"] == "APPL"

    # Drop the last pre-installed Guest Tool leaf node (SheepStation Dock at block 18)
    image[(fixture.BASE + 18) * fixture.BS:(fixture.BASE + 19) * fixture.BS] = fixture.node(
        -1, [], flink=14, blink=12
    )
    with pytest.raises(ValueError, match="SheepStation Dock"):
        verify(include_app=True, gt_preinstalled=True)
