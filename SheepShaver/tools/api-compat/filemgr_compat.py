"""File Manager & Resource Manager model and validation for api_compat.py (issue #205 Section 9A).

Kept in its own module so File Manager probe specs, deterministic payload models,
per-capture integrity/model checks, and mutation helpers stay cleanly decoupled
from other API compatibility pilots.
"""
from __future__ import annotations

import copy
import functools
import hashlib
from dataclasses import dataclass
from typing import Any, Callable

FILEMGR_PROBE_ID = "filemgr-dual-fork-rsrc-v1"
CAPTURE_SCHEMA = "api-compat-capture-v1"
PROBE_SCHEMA = "api-compat-probe-v1"

FILEMGR_PROTECTED_PATTERNS = (
    "*fd_type*",
    "*fd_creator*",
    "*fd_flags*",
    "*lg_len*",
    "*py_len*",
    "*py_valid*",
    "*eof_*",
    "*payload_bytes*",
    "*alpha_bytes*",
    "*beta_bytes*",
    "*read_*_bytes*",
    "*count_*",
    "*isolated*",
    "*preserved*",
    "*distinct*",
    "*is_folder*",
    "*shared_res_id*",
    "*data_fork_empty*",
    "*gestalt_fs_attr*",
    "*target_vol_*",
    "*removed_alpha*",
    "*res_not_found*",
    "*timestamps_valid*",
)


@dataclass(frozen=True)
class FileMgrBufferSpec:
    name: str
    tag: int
    payload_bytes: int
    guard_bytes: int
    dump_row_bytes: int


@dataclass(frozen=True)
class FileMgrProbeSpec:
    probe_id: str
    input_seed: int
    guard_bytes: int
    dump_row_bytes: int
    shared_res_id: int
    finder_flags_mask: int
    buffers: tuple[FileMgrBufferSpec, ...]
    route_contract_version: int = 1
    required_routes: tuple[str, ...] = (
        "hardware-ppc-922",
        "sheepstation-guest-fallback",
    )
    route_contract_note: str = (
        "guest-only pilot: stock guest File/Resource Manager over emulated Core99 ATA HFS+; "
        "no host-native accelerated File Manager route"
    )


# Mirrors api_compat_filemgr_probe.c constants; test_api_compat_filemgr.py verifies parity.
FILEMGR_PROBE_SPECS: dict[str, FileMgrProbeSpec] = {
    FILEMGR_PROBE_ID: FileMgrProbeSpec(
        probe_id=FILEMGR_PROBE_ID,
        input_seed=0x5EEDF11E,
        guard_bytes=64,
        dump_row_bytes=256,
        shared_res_id=128,
        finder_flags_mask=0x2800,
        buffers=(
            FileMgrBufferSpec("dual_df_v1", 0xD1000000, 1536, 64, 256),
            FileMgrBufferSpec("dual_rf_v1", 0xF1000000, 768, 64, 256),
            FileMgrBufferSpec("dual_df_v2", 0xD2000000, 1024, 64, 256),
            FileMgrBufferSpec("rsrc_alpha", 0xA1000000, 512, 64, 256),
            FileMgrBufferSpec("rsrc_beta", 0xB2000000, 384, 64, 256),
        ),
        route_contract_version=1,
        required_routes=(
            "hardware-ppc-922",
            "sheepstation-guest-fallback",
        ),
        route_contract_note=(
            "guest-only pilot: stock guest File/Resource Manager over emulated Core99 ATA HFS+; "
            "no host-native accelerated File Manager route"
        ),
    )
}

REQUIRED_FILEMGR_FIELDS = (
    "gestalt_fs_attr",
    "target_vol_sig",
    "target_vol_alloc_blk_size",
    "case_count",
    "scratch_setup_err",
    "case.dual_fork.makespec_err",
    "case.dual_fork.create_err",
    "case.dual_fork.open_df_err",
    "case.dual_fork.write_df_err",
    "case.dual_fork.eof_df_v1_err",
    "case.dual_fork.eof_df_v1",
    "case.dual_fork.open_rf_err",
    "case.dual_fork.write_rf_err",
    "case.dual_fork.eof_rf_v1_err",
    "case.dual_fork.eof_rf_v1",
    "case.dual_fork.read_df_v1_err",
    "case.dual_fork.read_df_v1_bytes",
    "case.dual_fork.read_rf_v1_err",
    "case.dual_fork.read_rf_v1_bytes",
    "case.dual_fork.open_df_v2_err",
    "case.dual_fork.write_df_v2_err",
    "case.dual_fork.seteof_df_v2_err",
    "case.dual_fork.eof_df_v2_err",
    "case.dual_fork.eof_df_v2",
    "case.dual_fork.read_rf_after_df_overwrite_err",
    "case.dual_fork.read_rf_after_df_overwrite_bytes",
    "case.dual_fork.rf_after_df_overwrite_sha256",
    "case.dual_fork.rf_isolated_from_df_overwrite",
    "case.dual_fork.read_df_v2_err",
    "case.dual_fork.read_df_v2_bytes",
    "case.catalog_meta.initial_getfinfo_err",
    "case.catalog_meta.initial_fd_type",
    "case.catalog_meta.initial_fd_creator",
    "case.catalog_meta.setfinfo_err",
    "case.catalog_meta.updated_getfinfo_err",
    "case.catalog_meta.updated_fd_type",
    "case.catalog_meta.updated_fd_creator",
    "case.catalog_meta.updated_fd_flags",
    "case.catalog_meta.catinfo_err",
    "case.catalog_meta.cat_fd_type",
    "case.catalog_meta.cat_fd_creator",
    "case.catalog_meta.cat_fd_flags",
    "case.catalog_meta.data_lg_len",
    "case.catalog_meta.rsrc_lg_len",
    "case.catalog_meta.data_py_len",
    "case.catalog_meta.rsrc_py_len",
    "case.catalog_meta.data_py_valid",
    "case.catalog_meta.rsrc_py_valid",
    "case.catalog_meta.cr_dat",
    "case.catalog_meta.md_dat",
    "case.catalog_meta.timestamps_valid",
    "case.catalog_meta.dir_create_err",
    "case.catalog_meta.dir_id_valid",
    "case.catalog_meta.dir_catinfo_err",
    "case.catalog_meta.dir_is_folder",
    "case.catalog_meta.dir_rename_err",
    "case.catalog_meta.dir_old_name_err",
    "case.catalog_meta.dir_new_name_err",
    "case.catalog_meta.dir_renamed_catinfo_err",
    "case.catalog_meta.dir_renamed_is_folder",
    "case.catalog_meta.dir_delete_err",
    "case.catalog_meta.dir_after_delete_err",
    "case.rsrc_identity.makespec_err",
    "case.rsrc_identity.create_resfile_err",
    "case.rsrc_identity.open_resfile_err",
    "case.rsrc_identity.shared_res_id",
    "case.rsrc_identity.add_alpha_err",
    "case.rsrc_identity.write_alpha_err",
    "case.rsrc_identity.add_beta_err",
    "case.rsrc_identity.write_beta_err",
    "case.rsrc_identity.update1_err",
    "case.rsrc_identity.close1_err",
    "case.rsrc_identity.reopen_err",
    "case.rsrc_identity.count_alpha_before",
    "case.rsrc_identity.count_beta_before",
    "case.rsrc_identity.count_missing_type",
    "case.rsrc_identity.get_alpha_err",
    "case.rsrc_identity.alpha_bytes",
    "case.rsrc_identity.get_beta_err",
    "case.rsrc_identity.beta_bytes",
    "case.rsrc_identity.payloads_distinct",
    "case.rsrc_identity.remove_alpha_err",
    "case.rsrc_identity.update2_err",
    "case.rsrc_identity.count_alpha_after",
    "case.rsrc_identity.count_beta_after",
    "case.rsrc_identity.removed_alpha_null",
    "case.rsrc_identity.removed_alpha_err",
    "case.rsrc_identity.get_beta_after_err",
    "case.rsrc_identity.beta_after_sha256",
    "case.rsrc_identity.beta_preserved",
    "case.rsrc_identity.close2_err",
    "case.rsrc_identity.data_fork_empty",
    "case.error_codes.fnf_makespec_err",
    "case.error_codes.fnf_open_err",
    "case.error_codes.dup_create_err",
    "case.error_codes.eof_read_err",
    "case.error_codes.eof_read_actual",
    "case.error_codes.res_not_found_null",
    "case.error_codes.get1_missing_err",
    "case.error_codes.home_nonres_ref",
    "case.error_codes.res_not_found_err",
    "case.error_codes.bdnam_err",
    "case.error_codes.rfnum_err",
    "case.cleanup.delete_dual_err",
    "case.cleanup.delete_rsrc_err",
    "case.cleanup.delete_dir_err",
    "case.cleanup.dir_gone_err",
)

REQUIRED_FILEMGR_BUFFER_FIELDS = (
    "payload_bytes",
    "guard_bytes",
    "payload_sha256",
    "head_guard_sha256",
    "tail_guard_sha256",
)


def _mix32(x: int) -> int:
    x &= 0xFFFFFFFF
    x ^= x >> 16
    x = (x * 0x7FEB352D) & 0xFFFFFFFF
    x ^= x >> 15
    x = (x * 0x846CA68B) & 0xFFFFFFFF
    x ^= x >> 16
    return x


def _sentinel_byte(offset: int) -> int:
    return ((offset * 0x9D) ^ 0xC3) & 0xFF


@functools.lru_cache(maxsize=None)
def filemgr_model_buffer(spec: FileMgrProbeSpec, buf_spec: FileMgrBufferSpec) -> bytes:
    """Expected [head_guard][payload][tail_guard] bytes for a File Manager buffer."""
    g = buf_spec.guard_bytes
    total = g + buf_spec.payload_bytes + g
    buf = bytearray(total)
    for i in range(g):
        buf[i] = _sentinel_byte(i)
        buf[g + buf_spec.payload_bytes + i] = _sentinel_byte(g + buf_spec.payload_bytes + i)
    for i in range(buf_spec.payload_bytes):
        buf[g + i] = _mix32(spec.input_seed ^ (buf_spec.tag | i)) & 0xFF
    return bytes(buf)


def filemgr_classify_regions(
    buf_spec: FileMgrBufferSpec, buf: bytes, *, error_cls: type[Exception] = ValueError
) -> dict[str, bytes]:
    g = buf_spec.guard_bytes
    want = g + buf_spec.payload_bytes + g
    if len(buf) != want:
        raise error_cls(f"buffer {buf_spec.name}: dump has {len(buf)} bytes, expected {want}")
    return {
        "head_guard": buf[:g],
        "payload": buf[g : g + buf_spec.payload_bytes],
        "tail_guard": buf[g + buf_spec.payload_bytes :],
    }


def filemgr_region_digests(
    buf_spec: FileMgrBufferSpec, buf: bytes, *, error_cls: type[Exception] = ValueError
) -> dict[str, str]:
    return {
        f"{name}_sha256": hashlib.sha256(data).hexdigest()
        for name, data in filemgr_classify_regions(buf_spec, buf, error_cls=error_cls).items()
    }


def _filemgr_buf_to_dump(buf_spec: FileMgrBufferSpec, buf: bytes) -> dict[str, Any]:
    g = buf_spec.guard_bytes
    rows = [buf[:g].hex()]
    payload = buf[g : g + buf_spec.payload_bytes]
    step = buf_spec.dump_row_bytes
    for pos in range(0, len(payload), step):
        rows.append(payload[pos : pos + step].hex())
    return {"rows": rows, "tail": buf[g + buf_spec.payload_bytes :].hex()}


def _write_filemgr_buffer_fields(
    probe: dict[str, str], spec: FileMgrProbeSpec, buf_spec: FileMgrBufferSpec, buf: bytes
) -> None:
    p = f"case.{buf_spec.name}."
    regions = filemgr_classify_regions(buf_spec, buf)
    model = filemgr_classify_regions(buf_spec, filemgr_model_buffer(spec, buf_spec))
    probe[p + "payload_bytes"] = str(buf_spec.payload_bytes)
    probe[p + "guard_bytes"] = str(buf_spec.guard_bytes)
    for k, v in filemgr_region_digests(buf_spec, buf).items():
        probe[p + k] = v

    def changed(a: bytes, b: bytes) -> int:
        return sum(1 for x, y in zip(a, b) if x != y)

    probe[p + "self_payload_changed_bytes"] = str(changed(regions["payload"], model["payload"]))
    probe[p + "self_head_guard_changed_bytes"] = str(changed(regions["head_guard"], model["head_guard"]))
    probe[p + "self_tail_guard_changed_bytes"] = str(changed(regions["tail_guard"], model["tail_guard"]))


def synthesize_filemgr_capture(
    profile: str,
    spec: FileMgrProbeSpec,
    *,
    environment: dict[str, str] | None = None,
) -> dict[str, Any]:
    by_name = {b.name: b for b in spec.buffers}
    rf_v1_digest = filemgr_region_digests(
        by_name["dual_rf_v1"], filemgr_model_buffer(spec, by_name["dual_rf_v1"])
    )["payload_sha256"]
    beta_digest = filemgr_region_digests(
        by_name["rsrc_beta"], filemgr_model_buffer(spec, by_name["rsrc_beta"])
    )["payload_sha256"]
    probe: dict[str, str] = {
        "schema": PROBE_SCHEMA,
        "probe_id": spec.probe_id,
        "probe_sha256": "0" * 64,
        "input_seed": f"0x{spec.input_seed:08x}",
        "ticks_start": "1000",
        "gestalt_machine": "406",
        "os_version": "0x0922",
        "rom_version": "0x077d",
        "gestalt_fs_attr": "0x0000001e",
        "vm_state": "on",
        "extensions": "count:1,sha256:" + "1" * 64,
        "display_pixel_format": "32bpp/type16/cmp3x8",
        "machine_model": "PowerMac3,1",
        "video_model": "SheepStation,Display",
        "active_route": profile,
        "route_basis": "synthetic",
        "declared_route": profile,
        "target_vol_sig": "0x4244",
        "target_vol_alloc_blk_size": "32768",
        "case_count": "4",
        "scratch_setup_err": "0",
        "case.dual_fork.makespec_err": "-43",
        "case.dual_fork.create_err": "0",
        "case.dual_fork.open_df_err": "0",
        "case.dual_fork.write_df_err": "0",
        "case.dual_fork.eof_df_v1_err": "0",
        "case.dual_fork.eof_df_v1": str(by_name["dual_df_v1"].payload_bytes),
        "case.dual_fork.open_rf_err": "0",
        "case.dual_fork.write_rf_err": "0",
        "case.dual_fork.eof_rf_v1_err": "0",
        "case.dual_fork.eof_rf_v1": str(by_name["dual_rf_v1"].payload_bytes),
        "case.dual_fork.read_df_v1_err": "0",
        "case.dual_fork.read_df_v1_bytes": str(by_name["dual_df_v1"].payload_bytes),
        "case.dual_fork.read_rf_v1_err": "0",
        "case.dual_fork.read_rf_v1_bytes": str(by_name["dual_rf_v1"].payload_bytes),
        "case.dual_fork.open_df_v2_err": "0",
        "case.dual_fork.write_df_v2_err": "0",
        "case.dual_fork.seteof_df_v2_err": "0",
        "case.dual_fork.eof_df_v2_err": "0",
        "case.dual_fork.eof_df_v2": str(by_name["dual_df_v2"].payload_bytes),
        "case.dual_fork.read_rf_after_df_overwrite_err": "0",
        "case.dual_fork.read_rf_after_df_overwrite_bytes": str(by_name["dual_rf_v1"].payload_bytes),
        "case.dual_fork.rf_after_df_overwrite_sha256": rf_v1_digest,
        "case.dual_fork.rf_isolated_from_df_overwrite": "1",
        "case.dual_fork.read_df_v2_err": "0",
        "case.dual_fork.read_df_v2_bytes": str(by_name["dual_df_v2"].payload_bytes),
        "case.catalog_meta.initial_getfinfo_err": "0",
        "case.catalog_meta.initial_fd_type": "0x464d4454",
        "case.catalog_meta.initial_fd_creator": "0x464d5054",
        "case.catalog_meta.setfinfo_err": "0",
        "case.catalog_meta.updated_getfinfo_err": "0",
        "case.catalog_meta.updated_fd_type": "0x464d4d32",
        "case.catalog_meta.updated_fd_creator": "0x4e53464d",
        "case.catalog_meta.updated_fd_flags": f"0x{spec.finder_flags_mask:04x}",
        "case.catalog_meta.catinfo_err": "0",
        "case.catalog_meta.cat_fd_type": "0x464d4d32",
        "case.catalog_meta.cat_fd_creator": "0x4e53464d",
        "case.catalog_meta.cat_fd_flags": f"0x{spec.finder_flags_mask:04x}",
        "case.catalog_meta.data_lg_len": str(by_name["dual_df_v2"].payload_bytes),
        "case.catalog_meta.rsrc_lg_len": str(by_name["dual_rf_v1"].payload_bytes),
        "case.catalog_meta.data_py_len": "4096",
        "case.catalog_meta.rsrc_py_len": "4096",
        "case.catalog_meta.data_py_valid": "1",
        "case.catalog_meta.rsrc_py_valid": "1",
        "case.catalog_meta.cr_dat": "0xe7361200",
        "case.catalog_meta.md_dat": "0xe7361201",
        "case.catalog_meta.timestamps_valid": "1",
        "case.catalog_meta.dir_create_err": "0",
        "case.catalog_meta.dir_id_valid": "1",
        "case.catalog_meta.dir_catinfo_err": "0",
        "case.catalog_meta.dir_is_folder": "1",
        "case.catalog_meta.dir_rename_err": "0",
        "case.catalog_meta.dir_old_name_err": "-43",
        "case.catalog_meta.dir_new_name_err": "0",
        "case.catalog_meta.dir_renamed_catinfo_err": "0",
        "case.catalog_meta.dir_renamed_is_folder": "1",
        "case.catalog_meta.dir_delete_err": "0",
        "case.catalog_meta.dir_after_delete_err": "-43",
        "case.rsrc_identity.makespec_err": "-43",
        "case.rsrc_identity.create_resfile_err": "0",
        "case.rsrc_identity.open_resfile_err": "0",
        "case.rsrc_identity.shared_res_id": str(spec.shared_res_id),
        "case.rsrc_identity.add_alpha_err": "0",
        "case.rsrc_identity.write_alpha_err": "0",
        "case.rsrc_identity.add_beta_err": "0",
        "case.rsrc_identity.write_beta_err": "0",
        "case.rsrc_identity.update1_err": "0",
        "case.rsrc_identity.close1_err": "0",
        "case.rsrc_identity.reopen_err": "0",
        "case.rsrc_identity.count_alpha_before": "1",
        "case.rsrc_identity.count_beta_before": "1",
        "case.rsrc_identity.count_missing_type": "0",
        "case.rsrc_identity.get_alpha_err": "0",
        "case.rsrc_identity.alpha_bytes": str(by_name["rsrc_alpha"].payload_bytes),
        "case.rsrc_identity.get_beta_err": "0",
        "case.rsrc_identity.beta_bytes": str(by_name["rsrc_beta"].payload_bytes),
        "case.rsrc_identity.payloads_distinct": "1",
        "case.rsrc_identity.remove_alpha_err": "0",
        "case.rsrc_identity.update2_err": "0",
        "case.rsrc_identity.count_alpha_after": "0",
        "case.rsrc_identity.count_beta_after": "1",
        "case.rsrc_identity.removed_alpha_null": "1",
        "case.rsrc_identity.removed_alpha_err": "0",
        "case.rsrc_identity.get_beta_after_err": "0",
        "case.rsrc_identity.beta_after_sha256": beta_digest,
        "case.rsrc_identity.beta_preserved": "1",
        "case.rsrc_identity.close2_err": "0",
        "case.rsrc_identity.data_fork_empty": "1",
        "case.error_codes.fnf_makespec_err": "-43",
        "case.error_codes.fnf_open_err": "-43",
        "case.error_codes.dup_create_err": "-48",
        "case.error_codes.eof_read_err": "-39",
        "case.error_codes.eof_read_actual": "0",
        "case.error_codes.res_not_found_null": "1",
        "case.error_codes.get1_missing_err": "0",
        "case.error_codes.home_nonres_ref": "-1",
        "case.error_codes.res_not_found_err": "-192",
        "case.error_codes.bdnam_err": "-37",
        "case.error_codes.rfnum_err": "-51",
        "case.cleanup.delete_dual_err": "0",
        "case.cleanup.delete_rsrc_err": "0",
        "case.cleanup.delete_dir_err": "0",
        "case.cleanup.dir_gone_err": "-43",
    }
    probe.update(environment or {})
    dumps = {}
    for bspec in spec.buffers:
        buf = filemgr_model_buffer(spec, bspec)
        _write_filemgr_buffer_fields(probe, spec, bspec, buf)
        dumps[bspec.name] = _filemgr_buf_to_dump(bspec, buf)
    probe["ticks_end"] = "1025"
    probe["self_check"] = "pass"
    probe["probe_status"] = "complete"
    return {"schema": CAPTURE_SCHEMA, "profile": profile, "probe": probe, "dumps": dumps, "host": {}}


def mutate_filemgr_capture_byte(
    capture: dict[str, Any],
    case_name: str,
    region: str,
    index: int = 0,
    *,
    keep_probe_digests: bool = False,
    dump_bytes_fn: Callable[[dict[str, Any], str], bytes],
) -> dict[str, Any]:
    out = copy.deepcopy(capture)
    spec = FILEMGR_PROBE_SPECS[out["probe"]["probe_id"]]
    bspec = next(b for b in spec.buffers if b.name == case_name)
    buf = bytearray(dump_bytes_fn(out, case_name))
    g = bspec.guard_bytes
    if region == "head_guard":
        offsets = list(range(0, g))
    elif region == "payload":
        offsets = list(range(g, g + bspec.payload_bytes))
    elif region == "tail_guard":
        offsets = list(range(g + bspec.payload_bytes, len(buf)))
    else:
        raise ValueError(f"unknown filemgr buffer region: {region}")
    target = offsets[index % len(offsets)]
    buf[target] ^= 0x01
    out["dumps"][case_name] = _filemgr_buf_to_dump(bspec, bytes(buf))
    if not keep_probe_digests:
        _write_filemgr_buffer_fields(out["probe"], spec, bspec, bytes(buf))
    return out


def check_filemgr_capture(
    capture: dict[str, Any],
    spec: FileMgrProbeSpec,
    *,
    profile: str,
    hardware_profile: str,
    bad: Callable[..., None],
    dump_bytes_fn: Callable[[dict[str, Any], str], bytes],
    first_difference_fn: Callable[[bytes, bytes], int | None],
    capture_error_cls: type[Exception],
) -> None:
    probe = capture.get("probe", {})
    hw_advisory = profile == hardware_profile
    for key in REQUIRED_FILEMGR_FIELDS:
        if probe.get(key) in (None, ""):
            bad("MISSING_PROVENANCE", key, "required filemgr probe field absent")

    by_name = {b.name: b for b in spec.buffers}
    pinned_layout = {
        "case_count": "4",
        "case.rsrc_identity.shared_res_id": str(spec.shared_res_id),
    }
    for key, want in pinned_layout.items():
        if key in probe and probe.get(key) != want:
            bad("LAYOUT_MISMATCH", key, f"value={probe.get(key)!r} pinned={want!r}")

    for bspec in spec.buffers:
        p = f"case.{bspec.name}."
        for key in REQUIRED_FILEMGR_BUFFER_FIELDS:
            if probe.get(p + key) in (None, ""):
                bad("MISSING_PROVENANCE", p + key, "required filemgr buffer field absent")
        for key, want in (("payload_bytes", str(bspec.payload_bytes)), ("guard_bytes", str(bspec.guard_bytes))):
            if p + key in probe and probe.get(p + key) != want:
                bad("LAYOUT_MISMATCH", p + key, f"value={probe.get(p + key)!r} pinned={want!r}")
        try:
            buf = dump_bytes_fn(capture, bspec.name)
            recomputed = filemgr_region_digests(bspec, buf, error_cls=capture_error_cls)
        except capture_error_cls as exc:
            bad("DUMP_INVALID", f"dump.{bspec.name}", str(exc))
            continue
        for key, digest in recomputed.items():
            if probe.get(p + key) != digest:
                bad(
                    "SELF_DIGEST_MISMATCH",
                    p + key,
                    f"probe reported {probe.get(p + key)} but dump hashes to {digest}",
                )
        model = filemgr_model_buffer(spec, bspec)
        if buf != model:
            off = first_difference_fn(buf, model)
            assert off is not None
            bad(
                "MODEL_MISMATCH",
                f"dump.{bspec.name}",
                f"first differing byte offset={off} observed=0x{buf[off]:02x} model=0x{model[off]:02x}",
                advisory=hw_advisory,
            )

    rf_v1_model_sha = filemgr_region_digests(
        by_name["dual_rf_v1"], filemgr_model_buffer(spec, by_name["dual_rf_v1"])
    )["payload_sha256"]
    beta_model_sha = filemgr_region_digests(
        by_name["rsrc_beta"], filemgr_model_buffer(spec, by_name["rsrc_beta"])
    )["payload_sha256"]

    expected_exact = {
        "scratch_setup_err": "0",
        "case.dual_fork.create_err": "0",
        "case.dual_fork.open_df_err": "0",
        "case.dual_fork.write_df_err": "0",
        "case.dual_fork.eof_df_v1_err": "0",
        "case.dual_fork.eof_df_v1": str(by_name["dual_df_v1"].payload_bytes),
        "case.dual_fork.open_rf_err": "0",
        "case.dual_fork.write_rf_err": "0",
        "case.dual_fork.eof_rf_v1_err": "0",
        "case.dual_fork.eof_rf_v1": str(by_name["dual_rf_v1"].payload_bytes),
        "case.dual_fork.read_df_v1_err": "0",
        "case.dual_fork.read_df_v1_bytes": str(by_name["dual_df_v1"].payload_bytes),
        "case.dual_fork.read_rf_v1_err": "0",
        "case.dual_fork.read_rf_v1_bytes": str(by_name["dual_rf_v1"].payload_bytes),
        "case.dual_fork.open_df_v2_err": "0",
        "case.dual_fork.write_df_v2_err": "0",
        "case.dual_fork.seteof_df_v2_err": "0",
        "case.dual_fork.eof_df_v2_err": "0",
        "case.dual_fork.eof_df_v2": str(by_name["dual_df_v2"].payload_bytes),
        "case.dual_fork.read_rf_after_df_overwrite_err": "0",
        "case.dual_fork.read_rf_after_df_overwrite_bytes": str(by_name["dual_rf_v1"].payload_bytes),
        "case.dual_fork.rf_after_df_overwrite_sha256": rf_v1_model_sha,
        "case.dual_fork.rf_isolated_from_df_overwrite": "1",
        "case.dual_fork.read_df_v2_err": "0",
        "case.dual_fork.read_df_v2_bytes": str(by_name["dual_df_v2"].payload_bytes),
        "case.catalog_meta.initial_getfinfo_err": "0",
        "case.catalog_meta.initial_fd_type": "0x464d4454",
        "case.catalog_meta.initial_fd_creator": "0x464d5054",
        "case.catalog_meta.setfinfo_err": "0",
        "case.catalog_meta.updated_getfinfo_err": "0",
        "case.catalog_meta.updated_fd_type": "0x464d4d32",
        "case.catalog_meta.updated_fd_creator": "0x4e53464d",
        "case.catalog_meta.updated_fd_flags": f"0x{spec.finder_flags_mask:04x}",
        "case.catalog_meta.catinfo_err": "0",
        "case.catalog_meta.cat_fd_type": "0x464d4d32",
        "case.catalog_meta.cat_fd_creator": "0x4e53464d",
        "case.catalog_meta.cat_fd_flags": f"0x{spec.finder_flags_mask:04x}",
        "case.catalog_meta.data_lg_len": str(by_name["dual_df_v2"].payload_bytes),
        "case.catalog_meta.rsrc_lg_len": str(by_name["dual_rf_v1"].payload_bytes),
        "case.catalog_meta.data_py_valid": "1",
        "case.catalog_meta.rsrc_py_valid": "1",
        "case.catalog_meta.timestamps_valid": "1",
        "case.catalog_meta.dir_create_err": "0",
        "case.catalog_meta.dir_id_valid": "1",
        "case.catalog_meta.dir_catinfo_err": "0",
        "case.catalog_meta.dir_is_folder": "1",
        "case.catalog_meta.dir_rename_err": "0",
        "case.catalog_meta.dir_old_name_err": "-43",
        "case.catalog_meta.dir_new_name_err": "0",
        "case.catalog_meta.dir_renamed_catinfo_err": "0",
        "case.catalog_meta.dir_renamed_is_folder": "1",
        "case.catalog_meta.dir_delete_err": "0",
        "case.catalog_meta.dir_after_delete_err": "-43",
        "case.rsrc_identity.create_resfile_err": "0",
        "case.rsrc_identity.open_resfile_err": "0",
        "case.rsrc_identity.add_alpha_err": "0",
        "case.rsrc_identity.write_alpha_err": "0",
        "case.rsrc_identity.add_beta_err": "0",
        "case.rsrc_identity.write_beta_err": "0",
        "case.rsrc_identity.update1_err": "0",
        "case.rsrc_identity.close1_err": "0",
        "case.rsrc_identity.reopen_err": "0",
        "case.rsrc_identity.count_alpha_before": "1",
        "case.rsrc_identity.count_beta_before": "1",
        "case.rsrc_identity.count_missing_type": "0",
        "case.rsrc_identity.get_alpha_err": "0",
        "case.rsrc_identity.alpha_bytes": str(by_name["rsrc_alpha"].payload_bytes),
        "case.rsrc_identity.get_beta_err": "0",
        "case.rsrc_identity.beta_bytes": str(by_name["rsrc_beta"].payload_bytes),
        "case.rsrc_identity.payloads_distinct": "1",
        "case.rsrc_identity.remove_alpha_err": "0",
        "case.rsrc_identity.update2_err": "0",
        "case.rsrc_identity.count_alpha_after": "0",
        "case.rsrc_identity.count_beta_after": "1",
        "case.rsrc_identity.removed_alpha_null": "1",
        "case.rsrc_identity.removed_alpha_err": "0",
        "case.rsrc_identity.get_beta_after_err": "0",
        "case.rsrc_identity.beta_after_sha256": beta_model_sha,
        "case.rsrc_identity.beta_preserved": "1",
        "case.rsrc_identity.close2_err": "0",
        "case.rsrc_identity.data_fork_empty": "1",
        "case.error_codes.fnf_makespec_err": "-43",
        "case.error_codes.fnf_open_err": "-43",
        "case.error_codes.dup_create_err": "-48",
        "case.error_codes.eof_read_err": "-39",
        "case.error_codes.eof_read_actual": "0",
        "case.error_codes.res_not_found_null": "1",
        "case.error_codes.get1_missing_err": "0",
        "case.error_codes.home_nonres_ref": "-1",
        "case.error_codes.res_not_found_err": "-192",
        "case.error_codes.bdnam_err": "-37",
        "case.error_codes.rfnum_err": "-51",
        "case.cleanup.delete_dual_err": "0",
        "case.cleanup.delete_rsrc_err": "0",
        "case.cleanup.delete_dir_err": "0",
        "case.cleanup.dir_gone_err": "-43",
    }
    for key, want in expected_exact.items():
        obs = probe.get(key)
        if obs is not None and obs != want:
            bad("MODEL_MISMATCH", key, f"observed={obs!r} model={want!r}", advisory=hw_advisory)

    # Physical fork lengths must be >= logical lengths and 512-byte sector aligned
    # (PBHGetVInfoSync scales ioVAlBlkSiz upward on HFS+ volumes > 2 GiB per Apple TN1150,
    # while ioFlPyLen/ioFlRPyLen report true HFS+ allocation-block multiples).
    try:
        blk = int(probe.get("target_vol_alloc_blk_size", "0"))
        df_lg = int(probe.get("case.catalog_meta.data_lg_len", "-1"))
        df_py = int(probe.get("case.catalog_meta.data_py_len", "-1"))
        rf_lg = int(probe.get("case.catalog_meta.rsrc_lg_len", "-1"))
        rf_py = int(probe.get("case.catalog_meta.rsrc_py_len", "-1"))
    except ValueError:
        bad("MODEL_MISMATCH", "case.catalog_meta.data_py_len", "non-integer fork/block length", advisory=hw_advisory)
        return
    if blk <= 0 or (blk % 512) != 0 or df_py < df_lg or df_py <= 0 or (df_py % 512) != 0:
        bad(
            "MODEL_MISMATCH",
            "case.catalog_meta.data_py_len",
            f"data_py_len={df_py} invalid for data_lg_len={df_lg} blk={blk}",
            advisory=hw_advisory,
        )
    if blk <= 0 or (blk % 512) != 0 or rf_py < rf_lg or rf_py <= 0 or (rf_py % 512) != 0:
        bad(
            "MODEL_MISMATCH",
            "case.catalog_meta.rsrc_py_len",
            f"rsrc_py_len={rf_py} invalid for rsrc_lg_len={rf_lg} blk={blk}",
            advisory=hw_advisory,
        )
