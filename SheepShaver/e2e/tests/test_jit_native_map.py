import pytest

from sse2e import jit_native_map


def test_attributes_single_address_unknown_frames(tmp_path):
    native_map = tmp_path / "map.tsv"
    native_map.write_text(
        "# generation=2 records=2 address_unique=1\n"
        "# native_start\tnative_end\tguest_pc\tguest_insns\n"
        "0x1000\t0x1100\t0x50001000\t4\n"
        "0x2000\t0x2020\t0x12345678\t2\n")
    sample = tmp_path / "sample.txt"
    sample.write_text(
        "    +       17 ???  (in <unknown binary>)  [0x1004]\n"
        "    +        3 ???  (in <unknown binary>)  [0x201c]\n"
        "    +        5 ???  (in <unknown binary>)  [0x3000]\n")

    got = jit_native_map.attribute(sample, native_map)

    assert got["map_generation"] == 2
    assert got["unknown_samples"] == 25
    assert got["attributed_samples"] == 20
    assert got["coverage_pct"] == 80.0
    assert got["top_guest_blocks"][0]["guest_pc"] == "0x50001000"
    assert got["top_guest_blocks"][0]["samples"] == 17
    assert got["top_unmapped_native"] == [
        {"native_pc": "0x3000", "samples": 5}]


def test_rejects_overlapping_ranges(tmp_path):
    native_map = tmp_path / "map.tsv"
    native_map.write_text(
        "# generation=0 records=2 address_unique=1\n"
        "# native_start\tnative_end\tguest_pc\tguest_insns\n"
        "0x1000\t0x1100\t0x50001000\t4\n"
        "0x1080\t0x1200\t0x50002000\t4\n")

    with pytest.raises(RuntimeError, match="overlapping"):
        jit_native_map.read_map(native_map)


def test_rejects_reused_native_addresses(tmp_path):
    native_map = tmp_path / "map.tsv"
    native_map.write_text(
        "# generation=3 records=1 address_unique=0\n"
        "# native_start\tnative_end\tguest_pc\tguest_insns\n"
        "0x1000\t0x1100\t0x50001000\t4\n")

    with pytest.raises(RuntimeError, match="reused"):
        jit_native_map.read_map(native_map)
