import importlib.util
import json
from pathlib import Path
import struct

import pytest


SCRIPT = Path(__file__).parents[2] / "tools" / "core" / "install-hfs-tree.py"
SPEC = importlib.util.spec_from_file_location("install_hfs_tree", SCRIPT)
assert SPEC is not None and SPEC.loader is not None
installer = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(installer)


def test_macbinary_crc_matches_standard_vector():
    assert installer._crc16(b"123456789") == 0x31C3


@pytest.mark.parametrize("name", ["", "a" * 32, "bad:name", "snowman-☃"])
def test_hfs_name_rejects_unrepresentable_names(name):
    with pytest.raises(ValueError):
        installer._mac_name(name)


# --- Shortening names to fit, and the table shared with volumes.rs -----------

CASES = json.loads((SCRIPT.parents[1] / "testdata" / "hfs-fitted-names.json").read_text())


def _case_id(case):
    return case["why"]


@pytest.mark.parametrize("case", CASES["fitted"], ids=_case_id)
def test_fitted_name_matches_the_shared_table(case):
    # The SAME table volumes.rs's `the_shared_case_table_is_answered_identically`
    # reads. Two implementations of one rule can only be trusted while a single
    # source of expected answers gates both -- see the file's own "why".
    taken = set(case["taken"])
    assert installer._fitted_name(case["name"], taken) == case["expect"]
    assert len(installer._fitted_name(case["name"], taken)) <= installer.HFS_NAME_MAX


@pytest.mark.parametrize("case", CASES["refused"], ids=_case_id)
def test_fitted_name_refuses_what_the_shared_table_refuses(case):
    with pytest.raises(ValueError):
        installer._fitted_name(case["name"], set(case["taken"]))


def test_fitted_name_still_refuses_a_name_macroman_cannot_carry():
    # Out of scope for shortening and deliberately so (#1017): truncating a CJK name
    # produces a shorter name that still cannot be written to an HFS volume.
    with pytest.raises(ValueError):
        installer._fitted_name("ファイル.txt", set())


@pytest.mark.parametrize("case", CASES["macroman"], ids=_case_id)
def test_macroman_contract_names_every_unsupported_character(case):
    if not case["offending"]:
        assert installer._macroman(case["name"])
        return
    with pytest.raises(ValueError) as raised:
        installer._macroman(case["name"])
    message = str(raised.value)
    for character in case["offending"]:
        assert f"'{character}' (U+{ord(character):04X})" in message
    assert "Shortening cannot fix unsupported characters" in message
    assert "Rename the file or folder" in message


def _fit(paths):
    """The rename plan for a set of source-relative paths, as install() computes it.
    Parents must come before their children, which is the order _walk_tree yields."""
    return installer._fit_tree([(tuple(p.split("/")), False) for p in paths])


def test_collisions_are_de_duplicated_per_directory_not_across_the_tree():
    # THE ONE THAT LOSES A FILE IF IT REGRESSES, in the shape the guest sees. Two
    # names that truncate to the same thing IN ONE FOLDER are one file on the volume;
    # the same name in two different folders is not a collision at all, and renaming
    # it would be a rename for no reason.
    long_a = "A" * 40 + ".txt"
    long_b = "A" * 40 + "-two.txt"
    fitted, changes = _fit(["Docs", long_a, long_b, f"Docs/{long_a}"])

    root_names = {fitted[(long_a,)][-1], fitted[(long_b,)][-1]}
    assert len(root_names) == 2, "two long names in one folder must not become one file"
    # The nested copy shares a folder with nothing, so it keeps the unsuffixed form --
    # the same name the root's first file got, which is correct and not a collision.
    assert fitted[("Docs", long_a)][-1] == fitted[(long_a,)][-1]
    assert len(changes) == 3
    assert {c["folder"] for c in changes} == {"", "Docs"}


def test_a_shortened_folder_name_is_used_for_everything_inside_it():
    long_dir = "D" * 40
    fitted, changes = _fit([long_dir, f"{long_dir}/readme.txt"])
    assert fitted[(long_dir,)] == ("D" * 31,)
    # The child keeps its own (already legal) name, under the folder's NEW one.
    assert fitted[(long_dir, "readme.txt")] == ("D" * 31, "readme.txt")
    assert [c["to"] for c in changes] == ["D" * 31]
    # Reported under the folder path the user will actually see, not the host one.
    assert changes[0]["folder"] == ""


def test_macbinary_preserves_forks_and_finder_identity(tmp_path, monkeypatch):
    source = tmp_path / "Demo"
    output = tmp_path / "Demo.bin"
    source.write_bytes(b"DATA")
    finder = b"APPLPBJ!" + bytes(24)
    monkeypatch.setattr(installer, "_finder_info", lambda _path: finder)
    monkeypatch.setattr(installer, "_resource_fork", lambda _path: b"RSRC")

    installer._write_macbinary(source, output)
    payload = output.read_bytes()

    assert payload[65:69] == b"APPL"
    assert payload[69:73] == b"PBJ!"
    assert struct.unpack_from(">I", payload, 83)[0] == 4
    assert struct.unpack_from(">I", payload, 87)[0] == 4
    assert payload[128:132] == b"DATA"
    assert payload[256:260] == b"RSRC"
