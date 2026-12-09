"""Offline host preparation and staging checks for Classic Software."""

import hashlib
import json
import struct
import subprocess
import sys
from dataclasses import replace
from pathlib import Path
from unittest import mock

import pytest

TOOLS = Path(__file__).resolve().parents[2] / "tools"
sys.path.insert(0, str(TOOLS))

import apm  # noqa: E402
from sheeplib import classic_software as classic  # noqa: E402
from sheeplib import media  # noqa: E402

pytestmark = pytest.mark.skipif(sys.platform != "darwin", reason="requires macOS forks and Finder info")

ARCHIVE = b"synthetic publisher download"
ARCHIVE_SHA256 = hashlib.sha256(ARCHIVE).hexdigest()
SUPPORT_FINDER_INFO = bytes.fromhex("5445585474747874") + bytes(24)

EXPECTED_LIST_KEYS = {
    "id", "title", "kind", "credit", "description", "default_selected",
    "license", "size_bytes", "source", "url", "selectable",
}


def write_classic_file(path: Path, finder_info: bytes, *,
                       data: bytes = b"data fork", rsrc: bytes = b"resource fork") -> None:
    path.write_bytes(data)
    (path / "..namedfork" / "rsrc").write_bytes(rsrc)
    subprocess.run(["/usr/bin/xattr", "-wx", "com.apple.FinderInfo", finder_info.hex(), str(path)],
                   check=True, timeout=10)


def make_resource_fork_with_custom_icon() -> bytes:
    """Build a minimal valid Mac resource fork carrying ICN# (-16455)."""
    data_off = 256
    data_len = 0
    # Resource map: 24-byte header + type_list_rel(2) + name_list_rel(2)
    # + num_types-1(2) + 1 type entry(8) + 1 ref entry(12) = 50 bytes.
    map_off = data_off + data_len
    type_list_rel = 28
    name_list_rel = 50
    rmap = bytearray(50)
    struct.pack_into(">HH", rmap, 24, type_list_rel, name_list_rel)
    struct.pack_into(">H", rmap, 28, 0)  # 1 type (count - 1)
    rmap[30:34] = b"ICN#"
    struct.pack_into(">HH", rmap, 34, 0, 10)  # 1 ref, ref_rel = 2 + 8 = 10
    struct.pack_into(">h", rmap, 38, -16455)  # kCustomIconResource

    header = bytearray(data_off)
    struct.pack_into(">IIII", header, 0, data_off, map_off, data_len, len(rmap))
    return bytes(header) + bytes(rmap)


def make_macbinary(*, name: str = "GetClassicSoftware",
                   ftype: bytes = b"APPL", creator: bytes = b"NSGT",
                   flags_hi: int = 0, flags_lo: int = 0,
                   data_fork: bytes = b"pef-launcher-data",
                   rsrc_fork: bytes = b"launcher-rsrc-fork") -> bytes:
    hdr = bytearray(128)
    encoded_name = name.encode("mac_roman")
    hdr[0] = 0
    hdr[1] = len(encoded_name)
    hdr[2:2 + len(encoded_name)] = encoded_name
    hdr[65:69] = ftype
    hdr[69:73] = creator
    hdr[73] = flags_hi
    struct.pack_into(">II", hdr, 83, len(data_fork), len(rsrc_fork))
    hdr[101] = flags_lo
    hdr[122] = 129
    hdr[123] = 129

    def pad128(blob: bytes) -> bytes:
        rem = len(blob) % 128
        return blob if rem == 0 else blob + bytes(128 - rem)

    return bytes(hdr) + pad128(data_fork) + pad128(rsrc_fork)


def make_synthetic_template_image(*, data_fork: bytes = b"template-pef-data",
                                  rsrc_fork: bytes = b"template-rsrc-fork",
                                  fd_flags: int = 0x0400,
                                  include_launcher: bool = True) -> bytes:
    """Build a minimal APM+HFS guest-tools template image readable by apm + sheeplib.hfs."""
    block = 512
    alloc_size = 512
    alloc_start_block = 8
    alloc_blocks = 24
    catalog_start = 0
    data_run = 4
    rsrc_run = 6
    root_cnid = 2
    folder_cnid = 100
    file_cnid = 101

    def ckey(parent: int, name: str) -> bytes:
        enc = name.encode("mac_roman")
        body = struct.pack(">BIB", 0, parent, len(enc)) + enc
        return bytes([len(body)]) + body

    def even(blob: bytes) -> bytes:
        return blob if len(blob) % 2 == 0 else blob + b"\0"

    def folder_rec(parent: int, name: str, cnid: int) -> bytes:
        data = struct.pack(">BBHHI", 1, 0, 0, 0, cnid) + b"\0" * 60
        return even(ckey(parent, name)) + data

    def file_rec(parent: int, name: str, cnid: int) -> bytes:
        data = bytearray(102)
        data[0] = 2
        data[4:8] = b"APPL"
        data[8:12] = b"NSGT"
        struct.pack_into(">H", data, 12, fd_flags)
        struct.pack_into(">I", data, 20, cnid)
        struct.pack_into(">I", data, 26, len(data_fork))
        struct.pack_into(">I", data, 36, len(rsrc_fork))
        struct.pack_into(">HH", data, 74, data_run, 1)
        struct.pack_into(">HH", data, 86, rsrc_run, 1)
        return even(ckey(parent, name)) + bytes(data)

    def header_node() -> bytes:
        node = bytearray(block)
        struct.pack_into(">b", node, 8, 1)
        struct.pack_into(">H", node, 10, 3)
        struct.pack_into(">H", node, 14, 1)
        struct.pack_into(">I", node, 16, 1)
        struct.pack_into(">I", node, 24, 1)
        struct.pack_into(">I", node, 28, 1)
        struct.pack_into(">H", node, 32, block)
        return bytes(node)

    def leaf_node(records: list[bytes]) -> bytes:
        node = bytearray(block)
        struct.pack_into(">b", node, 8, -1)
        node[9] = 1
        struct.pack_into(">H", node, 10, len(records))
        cursor = 14
        offsets = [cursor]
        for rec in records:
            node[cursor:cursor + len(rec)] = rec
            cursor += len(rec)
            offsets.append(cursor)
        for idx, off in enumerate(offsets):
            struct.pack_into(">H", node, block - 2 * (idx + 1), off)
        return bytes(node)

    records = [
        folder_rec(1, "SheepStation Guest Tools", root_cnid),
        folder_rec(root_cnid, "Get Classic Software", folder_cnid),
    ]
    if include_launcher:
        records.append(file_rec(folder_cnid, "Get Classic Software", file_cnid))

    hfs_buf = bytearray((alloc_start_block + alloc_blocks) * block)
    mdb_off = 2 * block
    struct.pack_into(">H", hfs_buf, mdb_off, 0x4244)  # 'BD'
    struct.pack_into(">H", hfs_buf, mdb_off + 18, alloc_blocks)
    struct.pack_into(">I", hfs_buf, mdb_off + 20, alloc_size)
    struct.pack_into(">H", hfs_buf, mdb_off + 28, alloc_start_block)
    struct.pack_into(">I", hfs_buf, mdb_off + 30, 200)
    vol_name = b"SheepStation Guest Tools"
    hfs_buf[mdb_off + 36] = len(vol_name)
    hfs_buf[mdb_off + 37:mdb_off + 37 + len(vol_name)] = vol_name
    # Catalog file: 2 blocks (header + 1 leaf) at allocation block 0
    struct.pack_into(">I", hfs_buf, mdb_off + 146, 2 * block)
    struct.pack_into(">HH", hfs_buf, mdb_off + 150, catalog_start, 2)

    cat_off = (alloc_start_block + catalog_start) * block
    hfs_buf[cat_off:cat_off + block] = header_node()
    hfs_buf[cat_off + block:cat_off + 2 * block] = leaf_node(records)

    data_off = (alloc_start_block + data_run) * block
    hfs_buf[data_off:data_off + len(data_fork)] = data_fork
    rsrc_off = (alloc_start_block + rsrc_run) * block
    hfs_buf[rsrc_off:rsrc_off + len(rsrc_fork)] = rsrc_fork

    return apm.wrap_hfs_data_only(bytes(hfs_buf), name=vol_name)


@pytest.fixture
def archives(monkeypatch):
    packages = tuple(
        replace(pkg, sha256=ARCHIVE_SHA256) if pkg.selectable else pkg
        for pkg in classic.PACKAGES
    )
    monkeypatch.setattr(classic, "PACKAGES", packages)
    monkeypatch.setattr(classic.software_stage, "_require", lambda _: "fake-unar")

    def unpack(archive: Path, into: Path) -> Path:
        package = next(
            pkg for pkg in classic.PACKAGES
            if pkg.selectable and archive.name.endswith(pkg.url.rsplit("/", 1)[-1])
        )
        folder = into / package.folder
        folder.mkdir()

        if package.subpath:
            target_root = folder / package.subpath
            target_root.mkdir(parents=True)
            (folder / "Outer ReadMe.txt").write_text("outside promoted subpath")
        else:
            target_root = folder

        if package.kind in ("control-panel", "extension", "theme"):
            write_classic_file(target_root / package.app, package.finder_identity + bytes(24))
            (folder / "Read Me").write_text("single-file package docs")
            (folder / "Extras").mkdir()
            (folder / "Extras" / "Bonus").touch()
            return folder

        write_classic_file(target_root / package.app, package.finder_identity + bytes(24))
        if package.support is not None:
            for item in package.support:
                if item in {"Edges", "Plug-Ins", "Examples", "Fetch Example Scripts", "ASCII Fonts"}:
                    (target_root / item).mkdir()
                    write_classic_file(target_root / item / "Support", SUPPORT_FINDER_INFO)
                    (target_root / item / ".DS_Store").touch()
                else:
                    (target_root / item).touch()
            for extra in ("TWAIN Support for Classic MacOS", "Goodies", "Unwanted Extras"):
                (target_root / extra).mkdir()
                (target_root / extra / "Installer").touch()
            if package.id == "tattletech":
                debug_dir = target_root / "Debug Support"
                debug_dir.mkdir()
                (debug_dir / "bad\x01name").touch()
        else:
            # Unfiltered curated subfolder (e.g., Classilla): keep everything except .DS_Store.
            (target_root / "Components").mkdir()
            write_classic_file(target_root / "Components" / "Lib", SUPPORT_FINDER_INFO)
            (target_root / "Components" / ".DS_Store").touch()
            (target_root / "ReadMe.txt").write_text("keep me")

        (target_root / ".DS_Store").touch()
        return folder

    def fake_download(url: str, destination: Path, *, progress=None) -> None:
        if progress:
            progress("fetch", completed=0, total=len(ARCHIVE))
        destination.write_bytes(ARCHIVE)
        if progress:
            progress("fetch", completed=len(ARCHIVE), total=len(ARCHIVE))

    download = mock.Mock(side_effect=fake_download)
    monkeypatch.setattr(classic.catalog, "_download", download)
    monkeypatch.setattr(classic.software_stage, "_unpack", mock.Mock(side_effect=unpack))
    return download, classic.software_stage._unpack


ALL_LINKOUT_IDS = (
    "carbonlib", "liteswitch", "bbedit-lite",
    "snitch", "default-folder", "kaleidoscope", "dragthing",
    "action-files", "action-menus", "scrollability", "popchar", "snapz-pro-2",
)


def test_list_json_schema_and_linkout_entries():
    result = subprocess.run(
        [sys.executable, "-m", "sheeplib.classic_software", "list", "--json"],
        capture_output=True, text=True, cwd=TOOLS, timeout=10,
    )
    assert result.returncode == 0, result.stderr
    items = json.loads(result.stdout)
    assert len(items) == 37
    by_id = {item["id"]: item for item in items}
    assert set(by_id) == {
        # Apps (10)
        "graphicconverter", "audion", "maczip", "soundapp", "icab", "classilla",
        "resedit", "tattletech", "fetch", "tex-edit",
        # Themes (6)
        "theme-glassworks-granite", "theme-aerial", "theme-tubular-sky",
        "theme-blueberry-paper", "theme-canditech", "theme-dsg",
        # Control panels (8)
        "finderpop", "power-windows", "smoothtype",
        "smart-scroll", "window-monkey", "behierarchic", "dialog-view", "okey-dokey-pro",
        # Extensions (1)
        "smaller-font-smoothing",
        # Link-outs (12)
        *ALL_LINKOUT_IDS,
    }
    for item in items:
        assert set(item) == EXPECTED_LIST_KEYS

    defaults = [item["id"] for item in items if item["default_selected"]]
    assert defaults == ["graphicconverter", "audion", "maczip", "soundapp"]

    themes = [item for item in items if item["kind"] == "theme"]
    assert {item["id"] for item in themes} == {
        "theme-glassworks-granite", "theme-aerial", "theme-tubular-sky",
        "theme-blueberry-paper", "theme-canditech", "theme-dsg",
    }
    assert all(item["selectable"] and not item["default_selected"] for item in themes)

    control_panels = [item for item in items if item["kind"] == "control-panel"]
    assert {item["id"] for item in control_panels} == {
        "finderpop", "power-windows", "smoothtype",
        "smart-scroll", "window-monkey", "behierarchic", "dialog-view", "okey-dokey-pro",
    }
    assert all(item["selectable"] and not item["default_selected"] for item in control_panels)

    extensions = [item for item in items if item["kind"] == "extension"]
    assert {item["id"] for item in extensions} == {"smaller-font-smoothing"}
    assert all(item["selectable"] and not item["default_selected"] for item in extensions)

    linkouts = [item for item in items if item["kind"] == "link-out"]
    assert {item["id"] for item in linkouts} == set(ALL_LINKOUT_IDS)
    assert all(
        not item["selectable"] and not item["default_selected"]
        and item["source"] == "macintosh-garden"
        and item["size_bytes"] is None
        for item in linkouts
    )

    plain = subprocess.run(
        [sys.executable, "-m", "sheeplib.classic_software", "list"],
        capture_output=True, text=True, cwd=TOOLS, timeout=10,
    )
    assert plain.returncode == 0
    assert "graphicconverter" in plain.stdout
    assert "theme-aerial" in plain.stdout
    assert "smaller-font-smoothing" in plain.stdout
    assert "carbonlib" in plain.stdout


def test_all_catalog_metadata_encodes_cleanly_for_macroman_index():
    seen_ids: set[str] = set()
    for pkg in classic.PACKAGES:
        assert pkg.id not in seen_ids, f"duplicate package id: {pkg.id}"
        seen_ids.add(pkg.id)

        for field_name in ("title", "credit", "description", "license"):
            value = getattr(pkg, field_name)
            assert value, f"{pkg.id}.{field_name} must be non-empty"
            assert not any(ch in value for ch in ("|", "\r", "\n")), (
                f"{pkg.id}.{field_name} contains index delimiter/newline: {value!r}"
            )
            value.encode("mac_roman")

        for opt_name in ("publish_name", "app"):
            value = getattr(pkg, opt_name)
            if value is not None:
                assert not any(ch in value for ch in ("|", "\r", "\n")), (
                    f"{pkg.id}.{opt_name} contains index delimiter/newline: {value!r}"
                )
                value.encode("mac_roman")

        if pkg.selectable:
            assert pkg.kind in ("app", "theme", "control-panel", "extension")
            assert pkg.sha256 and len(pkg.sha256) == 64
            int(pkg.sha256, 16)
            assert isinstance(pkg.size_bytes, int) and pkg.size_bytes > 0
            assert pkg.finder_identity and len(pkg.finder_identity) == 8
            assert pkg.folder and pkg.app
            if pkg.kind == "app":
                published = pkg.publish_name or (
                    Path(pkg.subpath).name if pkg.subpath else pkg.folder
                )
            else:
                published = pkg.publish_name or pkg.app
            classic._validate_basename(published, pkg.title)
            classic._validate_basename(pkg.app, pkg.title)
        else:
            assert pkg.kind == "link-out"
            assert not pkg.default_selected
            assert pkg.size_bytes is None


@pytest.mark.parametrize("bad_id", [*ALL_LINKOUT_IDS, "not-a-package"])
def test_linkout_and_unknown_ids_never_download(tmp_path, archives, bad_id):
    download, unpack = archives
    destination = tmp_path / "Classic Software"
    with pytest.raises(classic.catalog.CatalogError):
        classic.prepare(destination, ids=[bad_id])
    download.assert_not_called()
    unpack.assert_not_called()
    assert not destination.exists()


def test_prepared_index_curation_and_forks(tmp_path, archives):
    destination = tmp_path / "Classic Software"
    assert classic.prepare(destination) == destination
    index = (destination / "Classic Software Index").read_bytes().decode("mac_roman")
    header, *rows = index.splitlines()
    assert header == "SHEEPSTATION-CLASSIC-SOFTWARE/1"
    default_packages = [pkg for pkg in classic.PACKAGES if pkg.selectable and pkg.default_selected]
    assert len(rows) == len(default_packages) == 4
    assert {path.name for path in destination.iterdir()} == {
        "Classic Software Index",
        *(pkg.publish_name or pkg.folder for pkg in default_packages),
    }
    for row, package in zip(rows, default_packages):
        selected, kind, basename, title, credit, description = row.split("|")
        assert (selected, kind, title, credit) == ("1", "app", package.title, package.credit)
        assert 0 < len(basename.encode("mac_roman")) <= 31
        assert all(separator not in basename for separator in "/:\\")
        assert description
        folder = destination / basename
        assert {file.name for file in folder.iterdir()} == {package.app, *package.support}
        assert not list(folder.rglob(".DS_Store"))
        app = folder / package.app
        assert app.read_bytes() == b"data fork"
        assert (app / "..namedfork" / "rsrc").read_bytes() == b"resource fork"
        assert classic.software_stage._finder_info(app) == package.finder_identity + bytes(24)

    for folder_name, support_dir in (
        ("GraphicConverter US Classic", "Edges"),
        ("Audion 3.0.2a 9", "Plug-Ins"),
    ):
        support_file = destination / folder_name / support_dir / "Support"
        assert support_file.read_bytes() == b"data fork"
        assert (support_file / "..namedfork" / "rsrc").read_bytes() == b"resource fork"
        assert classic.software_stage._finder_info(support_file) == SUPPORT_FINDER_INFO

    assert [call.args[0] for call in archives[0].call_args_list] == [
        pkg.url for pkg in default_packages
    ]
    with pytest.raises(FileExistsError):
        classic.prepare(destination)
    assert archives[0].call_count == 4
    assert list(tmp_path.iterdir()) == [destination]


def test_control_panel_single_file_extraction(tmp_path, archives):
    destination = tmp_path / "Control Panels"
    cp_ids = [
        "finderpop", "power-windows", "smoothtype",
        "smart-scroll", "window-monkey", "behierarchic", "dialog-view", "okey-dokey-pro",
    ]
    classic.prepare(destination, ids=cp_ids)

    index = (destination / "Classic Software Index").read_bytes().decode("mac_roman")
    header, *rows = index.splitlines()
    assert header == "SHEEPSTATION-CLASSIC-SOFTWARE/1"
    assert len(rows) == len(cp_ids)
    assert {path.name for path in destination.iterdir()} == {
        "Classic Software Index",
        "FinderPop", "Power Windows", "SmoothType",
        "Smart Scroll", "Window Monkey", "BeHierarchic", "Dialog View", "Okey Dokey Pro",
    }

    by_id = {pkg.id: pkg for pkg in classic.PACKAGES}
    for row, pkg_id in zip(rows, cp_ids):
        pkg = by_id[pkg_id]
        selected, kind, basename, title, credit, description = row.split("|")
        assert (selected, kind, basename, title, credit) == (
            "1", "control-panel", pkg.app, pkg.title, pkg.credit)
        assert description == pkg.description
        item = destination / basename
        assert item.is_file()
        assert item.read_bytes() == b"data fork"
        assert (item / "..namedfork" / "rsrc").read_bytes() == b"resource fork"
        assert classic.software_stage._finder_info(item) == pkg.finder_identity + bytes(24)


def test_theme_single_file_extraction_and_nested_subpath(tmp_path, archives):
    destination = tmp_path / "Themes"
    theme_ids = [
        "theme-glassworks-granite", "theme-aerial", "theme-tubular-sky",
        "theme-blueberry-paper", "theme-canditech", "theme-dsg",
    ]
    classic.prepare(destination, ids=theme_ids)

    index = (destination / "Classic Software Index").read_bytes().decode("mac_roman")
    header, *rows = index.splitlines()
    assert header == "SHEEPSTATION-CLASSIC-SOFTWARE/1"
    assert len(rows) == len(theme_ids)
    assert {path.name for path in destination.iterdir()} == {
        "Classic Software Index",
        "GlassWorks Granite", "Aerial", "Tubular Sky Paper",
        "Blueberry Paper", "CandiTech", "DSG Theme",
    }

    by_id = {pkg.id: pkg for pkg in classic.PACKAGES}
    for row, pkg_id in zip(rows, theme_ids):
        pkg = by_id[pkg_id]
        selected, kind, basename, title, credit, description = row.split("|")
        # Native Appearance Manager themes require no restart or system patching,
        # so they are pre-selected ("1") in the index when explicitly staged.
        assert (selected, kind, basename, title, credit) == (
            "1", "theme", pkg.app, pkg.title, pkg.credit)
        assert description == pkg.description
        item = destination / basename
        assert item.is_file()
        assert item.read_bytes() == b"data fork"
        assert (item / "..namedfork" / "rsrc").read_bytes() == b"resource fork"
        assert classic.software_stage._finder_info(item) == pkg.finder_identity + bytes(24)


def test_extension_single_file_extraction(tmp_path, archives):
    destination = tmp_path / "Extensions"
    classic.prepare(destination, ids=["smaller-font-smoothing"])

    index = (destination / "Classic Software Index").read_bytes().decode("mac_roman")
    header, *rows = index.splitlines()
    assert header == "SHEEPSTATION-CLASSIC-SOFTWARE/1"
    assert len(rows) == 1
    selected, kind, basename, title, credit, description = rows[0].split("|")
    assert (selected, kind, basename, title, credit) == (
        "1", "extension", "SmallerFontSmoothing",
        "SmallerFontSmoothing 1.0.1", "Steven Bytnar (via Internet Archive)",
    )
    assert "font smoothing" in description
    assert {path.name for path in destination.iterdir()} == {
        "Classic Software Index", "SmallerFontSmoothing",
    }
    item = destination / "SmallerFontSmoothing"
    assert item.is_file()
    assert item.read_bytes() == b"data fork"
    assert (item / "..namedfork" / "rsrc").read_bytes() == b"resource fork"
    assert classic.software_stage._finder_info(item) == b"INITFntH" + bytes(24)


def test_theme_rejects_missing_resource_fork_without_publishing(tmp_path, archives, monkeypatch):
    destination = tmp_path / "Bad Theme"
    fork_bytes = classic.software_stage._resource_fork_bytes
    monkeypatch.setattr(classic.software_stage, "_resource_fork_bytes",
                        lambda path: 0 if path.name == "Aerial" else fork_bytes(path))
    with pytest.raises(classic.software_stage.StageError, match=r"Aerial.*resource fork"):
        classic.prepare(destination, ids=["theme-aerial"])
    assert not list(tmp_path.iterdir())


def test_single_file_subpath_supported_for_control_panels_and_extensions(tmp_path, archives, monkeypatch):
    patched = tuple(
        replace(pkg, subpath="nested/subdir") if pkg.id == "smaller-font-smoothing" else pkg
        for pkg in classic.PACKAGES
    )
    monkeypatch.setattr(classic, "PACKAGES", patched)
    destination = tmp_path / "Nested Extension"
    classic.prepare(destination, ids=["smaller-font-smoothing"])
    index = (destination / "Classic Software Index").read_bytes().decode("mac_roman")
    assert "1|extension|SmallerFontSmoothing|" in index
    assert (destination / "SmallerFontSmoothing").is_file()


def test_wave2_apps_curation_and_tattletech_omits_debug_support(tmp_path, archives):
    destination = tmp_path / "Wave2 Apps"
    app_ids = ["resedit", "tattletech", "fetch", "tex-edit"]
    classic.prepare(destination, ids=app_ids)

    index = (destination / "Classic Software Index").read_bytes().decode("mac_roman")
    header, *rows = index.splitlines()
    assert header == "SHEEPSTATION-CLASSIC-SOFTWARE/1"
    assert [row.split("|")[:3] for row in rows] == [
        ["1", "app", "Apple ResEdit 2.1.3"],
        ["1", "app", "TattleTech 2.84"],
        ["1", "app", "Fetch 4.0.3"],
        ["1", "app", "Tex-Edit 2.7.2"],
    ]
    assert {path.name for path in destination.iterdir()} == {
        "Classic Software Index",
        "Apple ResEdit 2.1.3", "TattleTech 2.84", "Fetch 4.0.3", "Tex-Edit 2.7.2",
    }

    tattle_dir = destination / "TattleTech 2.84"
    assert {p.name for p in tattle_dir.iterdir()} == {
        "TattleTech 2.84", "TattleTech 2.84 READ ME",
    }
    assert not (tattle_dir / "Debug Support").exists()
    assert classic.software_stage._finder_info(tattle_dir / "TattleTech 2.84")[:8] == b"APPLTt\x83k"

    resedit_dir = destination / "Apple ResEdit 2.1.3"
    assert {p.name for p in resedit_dir.iterdir()} == {
        "ResEdit 2.1.3", "About ResEdit 2.1.3", "Examples",
    }
    assert classic.software_stage._finder_info(resedit_dir / "ResEdit 2.1.3")[:8] == b"APPLRSED"

    fetch_dir = destination / "Fetch 4.0.3"
    assert {p.name for p in fetch_dir.iterdir()} == {
        "Fetch 4.0.3", "Fetch 4.0.3 ReadMe", "Fetch Example Scripts",
    }
    assert classic.software_stage._finder_info(fetch_dir / "Fetch 4.0.3")[:8] == b"APPLFTCh"

    tex_dir = destination / "Tex-Edit 2.7.2"
    assert {p.name for p in tex_dir.iterdir()} == {
        "Tex-Edit", "ASCII Fonts", "Revision History",
        "Tex-Edit Reference", "Welcome to Tex-Edit!",
    }
    assert classic.software_stage._finder_info(tex_dir / "Tex-Edit")[:8] == b"APPLTBB5"


def test_subpath_promotion_and_publish_name_rename(tmp_path, archives):
    destination = tmp_path / "Browsers"
    classic.prepare(destination, ids=["icab", "classilla"])

    index = (destination / "Classic Software Index").read_bytes().decode("mac_roman")
    header, *rows = index.splitlines()
    assert header == "SHEEPSTATION-CLASSIC-SOFTWARE/1"
    assert [row.split("|")[:3] for row in rows] == [
        ["1", "app", "iCab 3.0.5"],
        ["1", "app", "Classilla"],
    ]
    assert {path.name for path in destination.iterdir()} == {
        "Classic Software Index", "iCab 3.0.5", "Classilla",
    }

    icab_dir = destination / "iCab 3.0.5"
    assert {p.name for p in icab_dir.iterdir()} == {"iCab", "Contact", "iCab 3.0.5 (E).html"}
    assert not list(icab_dir.rglob(".DS_Store"))

    classilla_dir = destination / "Classilla"
    assert {p.name for p in classilla_dir.iterdir()} == {"Classilla", "Components", "ReadMe.txt"}
    assert not (classilla_dir / "Outer ReadMe.txt").exists()
    assert not list(classilla_dir.rglob(".DS_Store"))
    assert classic.software_stage._finder_info(classilla_dir / "Classilla")[:8] == b"APPLMOZZ"


def test_download_cache_reuses_verified_archive_and_emits_progress(tmp_path, archives):
    download, _unpack = archives
    cache_dir = tmp_path / "cache"
    events: list[tuple] = []

    def record(phase: str, *, completed=None, total=None) -> None:
        events.append((phase, completed, total))

    classic.prepare(tmp_path / "run1", ids=["maczip"], cache_dir=cache_dir, progress=record)
    assert download.call_count == 1
    assert any(phase == "fetch" for phase, _, _ in events)
    assert any(phase == "verify" for phase, _, _ in events)
    cached_file = (
        cache_dir / "classic-software-downloads"
        / f"maczip-{ARCHIVE_SHA256[:12]}-maczip.sit"
    )
    assert cached_file.is_file()

    events.clear()
    classic.prepare(tmp_path / "run2", ids=["maczip"], cache_dir=cache_dir, progress=record)
    assert download.call_count == 1  # cache hit skipped _download
    assert ("cache-hit", None, None) in events

    # Corrupting the cached archive forces a clean re-download.
    cached_file.write_bytes(b"corrupted")
    classic.prepare(tmp_path / "run3", ids=["maczip"], cache_dir=cache_dir)
    assert download.call_count == 2
    assert cached_file.read_bytes() == ARCHIVE


def test_checksum_failure_cleans_private_workspace_and_allows_retry(tmp_path, archives):
    destination = tmp_path / "Classic Software"
    download, unpack = archives
    good_download = download.side_effect
    download.side_effect = lambda url, path, **kw: path.write_bytes(b"changed publisher archive")
    with pytest.raises(classic.catalog.CatalogError, match="checksum mismatch"):
        classic.prepare(destination, ids=["graphicconverter", "audion"])
    unpack.assert_not_called()
    assert not list(tmp_path.iterdir())
    download.side_effect = good_download
    assert classic.prepare(destination, ids=["graphicconverter", "audion"]).is_dir()


def test_missing_metadata_in_second_package_never_publishes_first(tmp_path, archives, monkeypatch):
    destination = tmp_path / "Classic Software"
    fork_bytes = classic.software_stage._resource_fork_bytes
    monkeypatch.setattr(classic.software_stage, "_resource_fork_bytes",
                        lambda path: 0 if path.name == "Audion 3" else fork_bytes(path))
    with pytest.raises(classic.software_stage.StageError, match=r"Audion.*resource fork"):
        classic.prepare(destination, ids=["graphicconverter", "audion"])
    assert archives[1].call_count == 2
    assert not list(tmp_path.iterdir())


def test_racing_empty_destination_is_not_replaced(tmp_path, archives, monkeypatch):
    destination = tmp_path / "Classic Software"
    publish = classic._publish

    def race(payload, target):
        target.mkdir()
        publish(payload, target)

    monkeypatch.setattr(classic, "_publish", race)
    with pytest.raises(FileExistsError):
        classic.prepare(destination, ids=["maczip"])
    assert list(tmp_path.iterdir()) == [destination]
    assert not list(destination.iterdir())


def test_self_contained_disc_with_macbinary_launcher(tmp_path, archives):
    rsrc_with_icon = make_resource_fork_with_custom_icon()
    launcher_bin = tmp_path / "GetClassicSoftware.bin"
    launcher_bin.write_bytes(make_macbinary(
        flags_hi=0x00,
        data_fork=b"pef-code-bytes",
        rsrc_fork=rsrc_with_icon,
    ))

    disc_dir = tmp_path / "Classic Software Disc"
    classic.prepare(disc_dir, ids=["maczip", "finderpop"], launcher=launcher_bin)

    assert {p.name for p in disc_dir.iterdir()} == {
        "Get Classic Software", "Classic Software Payload", "Read Me",
    }

    launcher_out = disc_dir / "Get Classic Software"
    assert launcher_out.read_bytes() == b"pef-code-bytes"
    assert (launcher_out / "..namedfork" / "rsrc").read_bytes() == rsrc_with_icon
    # kHasCustomIcon (0x0400) derived from ICN# (-16455) in the resource fork.
    assert classic.software_stage._finder_info(launcher_out) == (
        b"APPLNSGT\x04\x00" + bytes(22)
    )

    read_me = disc_dir / "Read Me"
    read_me_bytes = read_me.read_bytes()
    assert b"\n" not in read_me_bytes and b"\r" in read_me_bytes
    assert b"MacZip 1.06" in read_me_bytes
    assert b"FinderPop 1.9.2" in read_me_bytes
    assert classic.software_stage._finder_info(read_me) == classic.TEXT_FINDER_INFO

    payload = disc_dir / "Classic Software Payload"
    index = (payload / "Classic Software Index").read_bytes().decode("mac_roman")
    header, *rows = index.splitlines()
    assert header == "SHEEPSTATION-CLASSIC-SOFTWARE/1"
    assert [row.split("|")[:3] for row in rows] == [
        ["1", "app", "MacZip 1.06 final"],
        ["1", "control-panel", "FinderPop"],
    ]
    assert (payload / "MacZip 1.06 final" / "MacZip (FAT)").is_file()
    assert (payload / "FinderPop").is_file()


def test_self_contained_disc_with_guest_tools_template(tmp_path, archives):
    template_img = tmp_path / "sheepstation-guest-tools-template.img"
    template_img.write_bytes(make_synthetic_template_image(
        data_fork=b"hfs-launcher-pef",
        rsrc_fork=b"hfs-launcher-rsrc",
        fd_flags=0x2400,
    ))

    disc_dir = tmp_path / "Template Disc"
    classic.prepare(disc_dir, ids=["soundapp"], guest_tools_template=template_img)

    launcher_out = disc_dir / "Get Classic Software"
    assert launcher_out.read_bytes() == b"hfs-launcher-pef"
    assert (launcher_out / "..namedfork" / "rsrc").read_bytes() == b"hfs-launcher-rsrc"
    assert classic.software_stage._finder_info(launcher_out) == (
        b"APPLNSGT\x24\x00" + bytes(22)
    )

    payload = disc_dir / "Classic Software Payload"
    assert (payload / "Classic Software Index").is_file()
    assert (payload / "SoundAppPPC Folder" / "SoundApp PPC").is_file()


def test_stage_command_outputs_staged_media_json_and_progress(tmp_path, archives, monkeypatch, capsys):
    launcher_bin = tmp_path / "GetClassicSoftware.bin"
    launcher_bin.write_bytes(make_macbinary())
    cache_dir = tmp_path / "cache"
    fake_img = cache_dir / "abc123.img"
    observed_disc: dict[str, object] = {}

    def fake_stage(source: Path, *, cache_dir: Path, volume_name=None,
                   renamed=None, progress=None):
        observed_disc["entries"] = {p.name for p in source.iterdir()}
        observed_disc["payload_index"] = (
            source / "Classic Software Payload" / "Classic Software Index"
        ).read_bytes().decode("mac_roman")
        observed_disc["volume_name"] = volume_name
        if progress:
            progress("prepare")
            progress("finalize")
        fake_img.parent.mkdir(parents=True, exist_ok=True)
        fake_img.write_bytes(b"fake-staged-image")
        return fake_img, False

    def fake_inspect(path: Path) -> media.MediaInfo:
        return media.MediaInfo(
            path=Path(path),
            kind="apm-hfsplus-data",
            size=4096,
            hfs_start=64,
            hfs_blocks=8,
            volume=str(observed_disc["volume_name"]),
            blessed_dir=0,
        )

    monkeypatch.setattr(classic.software_stage, "stage", fake_stage)
    monkeypatch.setattr(classic.media, "inspect", fake_inspect)

    parser = classic.argparse.ArgumentParser(prog="classic-software")
    classic.add_commands(parser)
    args = parser.parse_args([
        "stage",
        "--ids", "maczip", "smoothtype",
        "--cache-dir", str(cache_dir),
        "--launcher", str(launcher_bin),
        "--volume-name", "Classic Software",
        "--json",
        "--progress-json",
    ])
    rc = args.func(args)
    assert rc == 0

    captured = capsys.readouterr()
    payload = json.loads(captured.out)
    assert payload == {
        "path": str(fake_img),
        "volume": "Classic Software",
        "cached": False,
        "kind": "apm-hfsplus-data",
        "renamed": [],
    }
    assert observed_disc["entries"] == {
        "Get Classic Software", "Classic Software Payload", "Read Me",
    }
    assert "1|control-panel|SmoothType|" in str(observed_disc["payload_index"])

    progress_lines = [
        json.loads(line.removeprefix("SHEEP_PROGRESS "))
        for line in captured.err.splitlines()
        if line.startswith("SHEEP_PROGRESS ")
    ]
    phases = [ev["phase"] for ev in progress_lines]
    assert all(ev["version"] == 1 for ev in progress_lines)
    assert "fetch" in phases
    assert "verify" in phases
    assert "prepare" in phases
    assert "finalize" in phases
    item_events = [ev for ev in progress_lines if "item" in ev]
    assert any(
        ev["item"] == "MacZip 1.06" and ev["itemIndex"] == 1 and ev["itemTotal"] == 2
        for ev in item_events
    )
    assert any(
        ev["item"] == "SmoothType 2.3.1" and ev["itemIndex"] == 2 and ev["itemTotal"] == 2
        for ev in item_events
    )


def test_stage_fails_cleanly_when_no_launcher_is_available(tmp_path, archives, monkeypatch):
    monkeypatch.setattr(classic, "_resolve_launcher", mock.Mock(
        side_effect=classic.software_stage.StageError("Get Classic Software launcher not found")))
    with pytest.raises(classic.software_stage.StageError, match="launcher not found"):
        classic.stage(["maczip"], cache_dir=tmp_path / "cache")


def test_cached_flat_archive_unpacks_with_original_archive_filename(tmp_path, archives, monkeypatch):
    """Cached downloads carry an `<id>-<sha12>-` prefix; flat archives like iCab rely on
    `unar` deriving its synthetic wrapper folder from the original archive filename stem."""
    _download, _unpack = archives
    seen_unpack_names: list[str] = []

    def flat_unpack(archive: Path, destination: Path) -> Path:
        seen_unpack_names.append(archive.name)
        folder = destination / archive.stem
        folder.mkdir()
        classic._write_classic_file(folder / "iCab", b"data", b"rsrc", b"APPLiCAB" + bytes(24))
        (folder / "Contact").write_text("contact")
        (folder / "iCab 3.0.5 (E).html").write_text("readme")
        return folder

    monkeypatch.setattr(classic.software_stage, "_unpack", flat_unpack)
    cache_dir = tmp_path / "cache"
    dest = tmp_path / "out"
    classic.prepare(dest, ids=["icab"], cache_dir=cache_dir)
    assert seen_unpack_names == ["iCab305_PPC_E.sit"]
    assert (dest / "iCab 3.0.5" / "iCab").is_file()


def test_package_errors_always_prefix_package_title(tmp_path, archives, monkeypatch):
    monkeypatch.setattr(
        classic.software_stage,
        "_unpack",
        mock.Mock(side_effect=classic.software_stage.StageError("unar exited with status 1")),
    )
    with pytest.raises(classic.software_stage.StageError, match=r"^MacZip 1\.06: unar exited with status 1$"):
        classic.prepare(tmp_path / "out", ids=["maczip"], cache_dir=tmp_path / "cache")


def test_host_global_oserror_is_not_prefixed_with_package_title(tmp_path, archives, monkeypatch):
    import errno
    monkeypatch.setattr(
        classic.software_stage,
        "_unpack",
        mock.Mock(side_effect=OSError(errno.ENOSPC, "No space left on device")),
    )
    with pytest.raises(OSError) as exc_info:
        classic.prepare(tmp_path / "out", ids=["maczip"], cache_dir=tmp_path / "cache")
    assert exc_info.value.errno == errno.ENOSPC
    assert not str(exc_info.value).startswith("MacZip 1.06:")


def test_resolve_launcher_auto_discovery_order(tmp_path, monkeypatch):
    fake_module = tmp_path / "SheepShaver" / "tools" / "sheeplib" / "classic_software.py"
    fake_module.parent.mkdir(parents=True)
    fake_module.touch()
    monkeypatch.setattr(classic, "__file__", str(fake_module))
    monkeypatch.setattr(classic.software_stage, "_app_contents_dir", lambda: None)

    with pytest.raises(classic.software_stage.StageError, match="launcher not found"):
        classic._resolve_launcher()

    template = (
        tmp_path / "SheepShaver" / "build" / "guest-tools" / "bundle"
        / "sheepstation-guest-tools-template.img"
    )
    template.parent.mkdir(parents=True)
    template.write_bytes(b"template")
    assert classic._resolve_launcher() == (None, template)

    dev_bin = (
        tmp_path / "SheepShaver" / "build" / "guest-tools" / "launcher"
        / "GetClassicSoftware.bin"
    )
    dev_bin.parent.mkdir(parents=True)
    dev_bin.write_bytes(b"bin")
    assert classic._resolve_launcher() == (dev_bin, None)


def test_download_cache_cleans_partial_on_checksum_failure(tmp_path, archives):
    download, _unpack = archives
    cache_dir = tmp_path / "cache"
    download.side_effect = lambda url, path, **kw: path.write_bytes(b"bad bytes")
    with pytest.raises(classic.catalog.CatalogError, match="checksum mismatch"):
        classic.prepare(tmp_path / "out", ids=["maczip"], cache_dir=cache_dir)
    downloads_dir = cache_dir / "classic-software-downloads"
    assert downloads_dir.is_dir()
    assert list(downloads_dir.iterdir()) == []


def test_sheep_cli_list_json():
    result = subprocess.run(
        [sys.executable, str(TOOLS / "sheep"), "classic-software", "list", "--json"],
        capture_output=True, text=True, timeout=10,
    )
    assert result.returncode == 0, result.stderr
    items = json.loads(result.stdout)
    assert len(items) == 37
    assert all(set(item) == EXPECTED_LIST_KEYS for item in items)


def test_cli_refuses_existing_destination(tmp_path):
    result = subprocess.run([sys.executable, "-m", "sheeplib.classic_software", "prepare", str(tmp_path)],
                            capture_output=True, text=True, cwd=TOOLS, timeout=10)
    assert result.returncode == 1
    assert result.stderr.startswith("sheep classic-software prepare: ")
    assert "destination already exists" in result.stderr


def test_sheep_cli_stage_error_uses_sheep_prefix(tmp_path):
    missing_launcher = tmp_path / "missing-launcher.bin"
    result = subprocess.run(
        [
            sys.executable, str(TOOLS / "sheep"), "classic-software", "stage",
            "--ids", "maczip", "--launcher", str(missing_launcher),
        ],
        capture_output=True, text=True, timeout=10,
    )
    assert result.returncode == 1
    assert result.stderr.startswith("sheep classic-software stage: ")
    assert "launcher not found" in result.stderr
