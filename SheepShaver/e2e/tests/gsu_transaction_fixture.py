"""Synthetic APM/HFS-wrapper setting image shared by focused Python/Rust tests."""
import struct
import sys
from pathlib import Path

def _fork(record: bytes) -> bytes:
    """A minimal resource fork holding 'scpp' 1756 = record (same map layout as the real file)."""
    data = struct.pack(">I", len(record)) + record
    doff = 256
    types = struct.pack(">H", 0) + b"scpp" + struct.pack(">HH", 0, 10)
    refs = struct.pack(">hHI", 1756, 0xFFFF, 0) + b"\0\0\0\0"
    rmap = bytearray(28) + types + refs
    struct.pack_into(">HH", rmap, 24, 28, len(rmap))
    moff = doff + len(data)
    head = struct.pack(">IIII", doff, moff, len(data), len(rmap))
    return head + bytes(doff - 16) + data + bytes(rmap)


def write_image(path, record=bytes.fromhex("0000c000004007ea000b00060012002900180006")):
    """Real tiny APM/HFS-wrapper catalog; no proprietary disk or mocked locator."""
    tools = Path(__file__).resolve().parents[2] / "tools"
    if str(tools / "tests") not in sys.path:
        sys.path.insert(0, str(tools / "tests"))
    if str(tools / "diagnostics") not in sys.path:
        sys.path.insert(0, str(tools / "diagnostics"))
    import test_ns_hfs_disk_receipt as hf
    body = hf.image()
    base, bs = hf.BASE, hf.BS
    hf.fork(body, (base + 2) * bs + 272, 4 * bs, 4, 5, 4)
    body[(base + 5)*bs:(base + 6)*bs] = hf.header_node(2, 3, 4, root=1)
    body[(base + 6)*bs:(base + 7)*bs] = hf.node(0, [b"index"])
    body[(base + 7)*bs:(base + 8)*bs] = hf.node(-1, [
        hf.catalog_folder_record(2, 1, "untitled"),
        hf.catalog_folder_record(10, 2, "System Folder"),
        hf.catalog_folder_record(11, 10, "Preferences")], flink=3)
    fork = _fork(record)
    body[(base + 8)*bs:(base + 9)*bs] = hf.node(-1, [hf.catalog_record(
        100, 0, 0, 0, "Software Update Preferences", parent=11,
        resource_size=len(fork), resource_total=1, resource_start=30)], blink=2)
    body[(base + 30)*bs:(base + 30)*bs + len(fork)] = fork
    Path(path).write_bytes(body)
    return (base + 30)*bs + 260


if __name__ == "__main__":
    print(write_image(sys.argv[1]))
