"""Shared format cases also run by the WebView decoder; no app or guest."""
import json
from pathlib import Path

import pytest

from sse2e.library_manifest import decode_manifest, read_manifest
import run_golden_path as golden


CASES = json.loads((Path(__file__).parent / "fixtures/library-manifests.json").read_text())


@pytest.mark.parametrize("case", CASES, ids=lambda case: case["name"])
def test_rust_manifest_format_contract(case, tmp_path):
    value = case["value"]
    (tmp_path / "vms.json").write_text(json.dumps(value))
    if case["valid"]:
        expected = value if isinstance(value, list) else value["profiles"]
        assert decode_manifest(value) == expected
        assert read_manifest(tmp_path) == expected
    else:
        with pytest.raises(ValueError):
            read_manifest(tmp_path)


@pytest.mark.parametrize("schema2", [False, True])
def test_real_golden_selection_and_home_resolution(schema2, tmp_path):
    profile = {"id": "own.sheepvm"}
    value = {"schema": 2, "revision": "a" * 32, "profiles": [profile],
             "incarnations": {profile["id"]: "b" * 32}} if schema2 else [profile]
    (tmp_path / "vms.json").write_text(json.dumps(value))
    assert golden.vm_id_from(tmp_path) == profile["id"]
    assert golden._library_homes(tmp_path) == {tmp_path / profile["id"]}


@pytest.mark.parametrize("case", [c for c in CASES if not c["valid"]],
                         ids=lambda case: case["name"])
def test_invalid_ownership_never_reaches_process_enumeration(case, tmp_path, monkeypatch):
    (tmp_path / "vms.json").write_text(json.dumps(case["value"]))
    monkeypatch.setattr(golden.subprocess, "run", lambda *_a, **_kw:
                        pytest.fail("invalid manifest reached process census"))
    monkeypatch.setattr(golden.os, "kill", lambda *_a:
                        pytest.fail("invalid manifest signaled a process"))
    golden.reap_stage_leftovers(tmp_path, settle=0)
    with pytest.raises(golden.GoldenPathError, match="invalid library manifest"):
        golden.vm_id_from(tmp_path)


def test_schema2_does_not_override_cleanup_home_containment(tmp_path):
    foreign = tmp_path / "foreign.sheepvm"
    foreign.mkdir()
    library = tmp_path / "VMs"
    library.mkdir()
    (library / "own.sheepvm").symlink_to(foreign)
    (library / "vms.json").write_text(json.dumps({
        "schema": 2, "revision": "a" * 32, "profiles": [{"id": "own.sheepvm"}],
        "incarnations": {"own.sheepvm": "b" * 32},
    }))
    with pytest.raises(ValueError, match="ambiguous VM ownership"):
        golden._library_homes(library)


@pytest.mark.parametrize("raw", [b"{", b"undefined", b'[{"id":"own.sheepvm","future":NaN}]',
                                 b'[{"id":"own.sheepvm","future":Infinity}]',
                                 b'[{"id":"bad\xff.sheepvm"}]'])
def test_malformed_json_or_utf8_never_authorizes_cleanup(raw, tmp_path, monkeypatch):
    (tmp_path / "vms.json").write_bytes(raw)
    with pytest.raises(ValueError):
        read_manifest(tmp_path)
    monkeypatch.setattr(golden.os, "kill", lambda *_a:
                        pytest.fail("malformed manifest signaled a process"))
    golden.reap_stage_leftovers(tmp_path, settle=0)
