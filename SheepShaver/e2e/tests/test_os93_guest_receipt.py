"""Asset-free checks against the offline reader's synthetic HFS+ volume."""
import hashlib
from io import BytesIO
import json
from pathlib import Path
import struct

import pytest

from sse2e import os93_guest_receipt as receipt
import test_ns_hfs_disk_receipt as fixture


@pytest.fixture
def target(monkeypatch, tmp_path):
    image = fixture.image()
    fixture.apm_entry(image, 5, 5, fixture.PROBE, 64, "Free", "Apple_Free")
    bs, base = fixture.BS, fixture.BASE
    vh = (base + 2) * bs
    struct.pack_into(">I", image, vh + 4, 0x100)
    fixture.fork(image, vh + 272, 8 * bs, 8, 5, 8)

    def put(block, data):
        offset = (base + block) * bs
        image[offset:offset + len(data)] = data

    put(5, fixture.header_node(first_leaf=2, last_leaf=7, total_nodes=8, root=1))
    put(6, fixture.node(0, [b"index"]))
    put(7, fixture.node(-1, [fixture.catalog_folder_record(2, 1, "Disk"),
                             fixture.catalog_folder_record(10, 2, "System Folder")], flink=3))
    for n, name in enumerate(("System", "Finder", "Mac OS ROM", "StartupScreen", "App")):
        record = bytearray(fixture.catalog_record(
            cnid=100 + n, name_text=name, parent=10, extent_start=20 + n,
            size=1, resource_size=2, resource_total=1, resource_start=30 + n,
        ))
        at = len(record) - 248 + 48
        record[at:at + 10] = b"TEXTttxt\x01\x00"  # Finder has already set a flag.
        put(8 + n, fixture.node(-1, [record], flink=4 + n if n < 4 else 0, blink=2 + n))
        put(20 + n, b"d")
        put(30 + n, b"rs")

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
