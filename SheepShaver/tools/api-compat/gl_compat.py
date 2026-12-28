"""OpenGL compatibility pilot model and per-capture checks (issue #205 Section 9A).

Kept in its own module and hooked cleanly into ``api_compat.py`` to minimize
merge overlap with sibling compatibility probes. Enforces:

* Exact analytic pixel models for the three deterministic 64x64 offscreen AGL
  rendering cases (``clear_scissor``, ``ortho_quads``, ``clipped_triangles``)
  plus their 64-byte sentinel tail guards;
* Exact OpenGL 1.1/1.2 ``glGetError()`` transitions (``GL_NO_ERROR``,
  ``GL_INVALID_ENUM``, ``GL_INVALID_VALUE``) and drain-back-to-zero checks;
* ``glReadPixels`` RGBA and BGRA readback integrity (raw dump SHA-256 and tail
  guard integrity on every profile; on ``sheepstation-accelerated``, accepts
  either the full analytic RGBA/BGRA model or an untouched sentinel buffer when
  ``F_glReadPixels`` is omitted from ``opengl_spike.cpp`` so the comparator and
  difference catalogue track that real difference explicitly);
* Strict separation of ``renderer.*`` identity strings (``GL_VENDOR``,
  ``GL_RENDERER``, ``GL_VERSION``, ``GL_EXTENSIONS``, ``agl_version``,
  ``accelerated``) from cross-profile portable comparisons, while keeping them
  checked for presence and within-profile repeatability.
"""
from __future__ import annotations

import copy
import functools
import hashlib
from dataclasses import dataclass
from typing import Any

GL_PROBE_ID = "gl-offscreen-compat-v1"

RENDERER_IDENTITY_FIELDS = frozenset(
    {
        "renderer.gl_vendor",
        "renderer.gl_renderer",
        "renderer.gl_version",
        "renderer.gl_extensions",
        "renderer.agl_version",
        "renderer.accelerated",
    }
)

GL_PROTECTED_PATTERNS = (
    "*gl_err*",
    "*_rgb",
    "*_rgba",
    "*changed_bytes",
    "gl_strings_nonempty",
    "renderer.*",
)


@dataclass(frozen=True)
class GlSurfaceCaseSpec:
    name: str
    width: int
    height: int
    tail_guard: int
    center_rgb: str
    bg_rgb: str


@dataclass(frozen=True)
class GlReadPixelsSpec:
    name: str
    width: int
    height: int
    tail_guard: int
    pixel_rgba: tuple[int, int, int, int]

    @property
    def row_bytes(self) -> int:
        return self.width * 4

    @property
    def image_bytes(self) -> int:
        return self.height * self.row_bytes

    @property
    def center_hex(self) -> str:
        return bytes(self.pixel_rgba).hex()


@dataclass(frozen=True)
class GlProbeSpec:
    probe_id: str
    input_seed: int
    surf_w: int
    surf_h: int
    tail_guard: int
    read_x: int
    read_y: int
    read_w: int
    read_h: int
    surfaces: tuple[GlSurfaceCaseSpec, ...]
    readpixels: tuple[GlReadPixelsSpec, ...]
    route_contract_version: int = 1
    required_routes: tuple[str, ...] = (
        "hardware-ppc-922",
        "sheepstation-guest-fallback",
        "sheepstation-accelerated",
    )
    route_contract_note: str = "Hosted OpenGL route exists (NS_OPENGL_SPIKE=1)"


# Mirrors api_compat_gl_probe.c constants; test_api_compat_gl.py checks parity.
GL_PROBE_SPECS: dict[str, GlProbeSpec] = {
    GL_PROBE_ID: GlProbeSpec(
        probe_id=GL_PROBE_ID,
        input_seed=0x5EED6101,
        surf_w=64,
        surf_h=64,
        tail_guard=64,
        read_x=24,
        read_y=24,
        read_w=16,
        read_h=16,
        surfaces=(
            GlSurfaceCaseSpec("clear_scissor", 64, 64, 64, "ff0000", "0000ff"),
            GlSurfaceCaseSpec("ortho_quads", 64, 64, 64, "00ffff", "000000"),
            GlSurfaceCaseSpec("clipped_triangles", 64, 64, 64, "ffff00", "ff00ff"),
        ),
        readpixels=(
            GlReadPixelsSpec("readpixels_rgba", 16, 16, 64, (0xFF, 0xFF, 0x00, 0xFF)),
            GlReadPixelsSpec("readpixels_bgra", 16, 16, 64, (0x00, 0xFF, 0xFF, 0xFF)),
        ),
        route_contract_version=1,
        required_routes=(
            "hardware-ppc-922",
            "sheepstation-guest-fallback",
            "sheepstation-accelerated",
        ),
        route_contract_note="Hosted OpenGL route exists (NS_OPENGL_SPIKE=1)",
    )
}

REQUIRED_GL_FIELDS = (
    "gl_strings_nonempty",
    "case_count",
    "renderer.gl_vendor",
    "renderer.gl_renderer",
    "renderer.gl_version",
    "renderer.agl_version",
    "renderer.accelerated",
    "case.ortho_quads.quad_red_rgb",
    "case.ortho_quads.quad_green_rgb",
    "case.ortho_quads.quad_cyan_rgb",
    "case.gl_errors.valid_err",
    "case.gl_errors.bad_enum_err",
    "case.gl_errors.bad_enum_drain_err",
    "case.gl_errors.bad_viewport_err",
    "case.gl_errors.bad_viewport_drain_err",
    "case.gl_errors.bad_scissor_err",
    "case.gl_errors.bad_scissor_drain_err",
    "case.gl_errors.bad_gentex_err",
    "case.gl_errors.bad_gentex_drain_err",
)

REQUIRED_SURFACE_FIELDS = (
    "width",
    "height",
    "gl_err_before",
    "gl_err_after",
    "center_rgb",
    "bg_rgb",
    "rgb_sha256",
    "tail_guard_sha256",
    "self_tail_guard_changed_bytes",
)

REQUIRED_READPIXELS_FIELDS = (
    "width",
    "height",
    "gl_err",
    "changed_bytes",
    "center_rgba",
    "pixels_sha256",
    "tail_guard_sha256",
    "self_tail_guard_changed_bytes",
)

EXPECTED_GL_ERRORS = {
    "case.gl_errors.valid_err": "0x0000",
    "case.gl_errors.bad_enum_err": "0x0500",
    "case.gl_errors.bad_enum_drain_err": "0x0000",
    "case.gl_errors.bad_viewport_err": "0x0501",
    "case.gl_errors.bad_viewport_drain_err": "0x0000",
    "case.gl_errors.bad_scissor_err": "0x0501",
    "case.gl_errors.bad_scissor_drain_err": "0x0000",
    "case.gl_errors.bad_gentex_err": "0x0501",
    "case.gl_errors.bad_gentex_drain_err": "0x0000",
}


def _sentinel_byte(offset: int) -> int:
    return ((offset * 0x9D) ^ 0xC3) & 0xFF


def _first_difference(a: bytes, b: bytes) -> int | None:
    for i, (x, y) in enumerate(zip(a, b)):
        if x != y:
            return i
    return None if len(a) == len(b) else min(len(a), len(b))


@functools.lru_cache(maxsize=None)
def gl_surface_model_buffer(spec: GlProbeSpec, case_name: str) -> bytes:
    """Expected [packed RGB rows][64-byte tail guard] bytes for one 64x64 offscreen case."""
    w, h = spec.surf_w, spec.surf_h
    rgb = bytearray(w * h * 3)
    for y in range(h):
        gl_y = h - 1 - y
        for x in range(w):
            if case_name == "clear_scissor":
                if 16 <= x < 48 and 16 <= gl_y < 48:
                    r, g, b = 255, 0, 0
                else:
                    r, g, b = 0, 0, 255
            elif case_name == "ortho_quads":
                if 8 <= x < 28 and 8 <= gl_y < 28:
                    r, g, b = 255, 0, 0
                elif 36 <= x < 56 and 8 <= gl_y < 28:
                    r, g, b = 0, 255, 0
                elif 8 <= x < 56 and 36 <= gl_y < 56:
                    r, g, b = 0, 255, 255
                else:
                    r, g, b = 0, 0, 0
            elif case_name == "clipped_triangles":
                if 20 <= x < 44 and 20 <= gl_y < 44:
                    r, g, b = 255, 255, 0
                else:
                    r, g, b = 255, 0, 255
            else:
                raise ValueError(f"unknown GL surface case: {case_name}")
            off = (y * w + x) * 3
            rgb[off] = r
            rgb[off + 1] = g
            rgb[off + 2] = b
    xrgb_image_bytes = h * w * 4
    tail = bytes(_sentinel_byte(xrgb_image_bytes + i) for i in range(spec.tail_guard))
    return bytes(rgb) + tail


@functools.lru_cache(maxsize=None)
def gl_readpixels_model_buffer(rp: GlReadPixelsSpec, *, unhandled: bool = False) -> bytes:
    """Expected [16x16 RGBA/BGRA payload][64-byte tail guard] bytes."""
    if unhandled:
        payload = bytes(_sentinel_byte(i) for i in range(rp.image_bytes))
    else:
        payload = bytes(rp.pixel_rgba) * (rp.width * rp.height)
    tail = bytes(_sentinel_byte(rp.image_bytes + i) for i in range(rp.tail_guard))
    return payload + tail


def gl_surface_classify(case: GlSurfaceCaseSpec, buf: bytes) -> dict[str, bytes]:
    img = case.width * case.height * 3
    want = img + case.tail_guard
    if len(buf) != want:
        raise ValueError(f"case {case.name}: dump has {len(buf)} bytes, expected {want}")
    return {"rgb": buf[:img], "tail_guard": buf[img:]}


def gl_readpixels_classify(rp: GlReadPixelsSpec, buf: bytes) -> dict[str, bytes]:
    want = rp.image_bytes + rp.tail_guard
    if len(buf) != want:
        raise ValueError(f"case {rp.name}: dump has {len(buf)} bytes, expected {want}")
    return {"pixels": buf[: rp.image_bytes], "tail_guard": buf[rp.image_bytes :]}


def _surface_buf_to_dump(case: GlSurfaceCaseSpec, buf: bytes) -> dict[str, Any]:
    row_bytes = case.width * 3
    img = case.height * row_bytes
    rows = [buf[r * row_bytes : (r + 1) * row_bytes].hex() for r in range(case.height)]
    return {"rows": rows, "tail": buf[img:].hex()}


def _readpixels_buf_to_dump(rp: GlReadPixelsSpec, buf: bytes) -> dict[str, Any]:
    rows = [buf[r * rp.row_bytes : (r + 1) * rp.row_bytes].hex() for r in range(rp.height)]
    return {"rows": rows, "tail": buf[rp.image_bytes :].hex()}


def _write_surface_fields(
    probe: dict[str, str], spec: GlProbeSpec, case: GlSurfaceCaseSpec, buf: bytes
) -> None:
    p = f"case.{case.name}."
    regions = gl_surface_classify(case, buf)
    model_tail = gl_surface_classify(case, gl_surface_model_buffer(spec, case.name))["tail_guard"]
    row_bytes = case.width * 3

    def px(x: int, y: int) -> str:
        off = y * row_bytes + x * 3
        return regions["rgb"][off : off + 3].hex()

    sample_coords = {
        "clear_scissor": ((32, 32), (4, 4)),
        "ortho_quads": ((32, 18), (2, 2)),
        "clipped_triangles": ((32, 32), (10, 10)),
    }[case.name]
    probe[p + "width"] = str(case.width)
    probe[p + "height"] = str(case.height)
    probe.setdefault(p + "gl_err_before", "0x0000")
    probe.setdefault(p + "gl_err_after", "0x0000")
    probe[p + "center_rgb"] = px(*sample_coords[0])
    probe[p + "bg_rgb"] = px(*sample_coords[1])
    if case.name == "ortho_quads":
        probe[p + "quad_red_rgb"] = px(18, 46)
        probe[p + "quad_green_rgb"] = px(46, 46)
        probe[p + "quad_cyan_rgb"] = px(32, 18)
    probe[p + "rgb_sha256"] = hashlib.sha256(regions["rgb"]).hexdigest()
    probe[p + "tail_guard_sha256"] = hashlib.sha256(regions["tail_guard"]).hexdigest()
    tail_changed = sum(1 for a, b in zip(regions["tail_guard"], model_tail) if a != b)
    probe[p + "self_tail_guard_changed_bytes"] = str(tail_changed)


def _write_readpixels_fields(probe: dict[str, str], rp: GlReadPixelsSpec, buf: bytes) -> None:
    p = f"case.{rp.name}."
    regions = gl_readpixels_classify(rp, buf)
    sentinel_payload = bytes(_sentinel_byte(i) for i in range(rp.image_bytes))
    sentinel_tail = bytes(_sentinel_byte(rp.image_bytes + i) for i in range(rp.tail_guard))
    changed = sum(1 for a, b in zip(regions["pixels"], sentinel_payload) if a != b)
    tail_changed = sum(1 for a, b in zip(regions["tail_guard"], sentinel_tail) if a != b)
    ctr_off = (rp.height // 2) * rp.row_bytes + (rp.width // 2) * 4
    probe[p + "width"] = str(rp.width)
    probe[p + "height"] = str(rp.height)
    probe.setdefault(p + "gl_err", "0x0000")
    probe[p + "changed_bytes"] = str(changed)
    probe[p + "center_rgba"] = regions["pixels"][ctr_off : ctr_off + 4].hex()
    probe[p + "pixels_sha256"] = hashlib.sha256(regions["pixels"]).hexdigest()
    probe[p + "tail_guard_sha256"] = hashlib.sha256(regions["tail_guard"]).hexdigest()
    probe[p + "self_tail_guard_changed_bytes"] = str(tail_changed)


def synthesize_gl_capture(
    profile: str,
    spec: GlProbeSpec,
    *,
    capture_schema: str,
    probe_schema: str,
    environment: dict[str, str] | None = None,
    unhandled_readpixels: bool = False,
) -> dict[str, Any]:
    """Build a clean synthetic OpenGL capture matching the analytic model."""
    is_hosted = profile == "sheepstation-accelerated"
    probe: dict[str, str] = {
        "schema": probe_schema,
        "probe_id": spec.probe_id,
        "probe_sha256": "0" * 64,
        "input_seed": f"0x{spec.input_seed:08x}",
        "ticks_start": "1000",
        "gestalt_machine": "406",
        "os_version": "0x0922",
        "rom_version": "0x077d",
        "vm_state": "on",
        "extensions": "count:1,sha256:" + "1" * 64,
        "display_pixel_format": "32bpp/type16/cmp3x8",
        "machine_model": "PowerMac3,1",
        "video_model": "SheepStation,Display",
        "active_route": profile,
        "route_basis": (
            "nr-display+gl-vendor:SheepStation"
            if is_hosted
            else ("nr-display+gl-vendor:apple-sw" if profile == "sheepstation-guest-fallback" else "synthetic")
        ),
        "declared_route": profile,
        "renderer.gl_vendor": "SheepStation" if is_hosted else "Apple Computer, Inc.",
        "renderer.gl_renderer": "SheepStation Hosted OpenGL" if is_hosted else "Apple Software Renderer",
        "renderer.gl_version": "1.1" if is_hosted else "1.2.1",
        "renderer.gl_extensions": (
            "GL_EXT_compiled_vertex_array" if is_hosted else "GL_ARB_multitexture GL_EXT_bgra"
        ),
        "renderer.agl_version": "1.1" if is_hosted else "1.2",
        "renderer.accelerated": "1" if is_hosted else "0",
        "gl_strings_nonempty": "1",
        "case_count": "6",
        "offscreen_base_addr": "0x12000000",
        "readpixels_rgba_addr": "0x12010000",
        "readpixels_bgra_addr": "0x12011000",
        **EXPECTED_GL_ERRORS,
    }
    probe.update(environment or {})
    dumps: dict[str, dict[str, Any]] = {}
    for case in spec.surfaces:
        buf = gl_surface_model_buffer(spec, case.name)
        _write_surface_fields(probe, spec, case, buf)
        dumps[case.name] = _surface_buf_to_dump(case, buf)
    for rp in spec.readpixels:
        buf = gl_readpixels_model_buffer(rp, unhandled=unhandled_readpixels)
        _write_readpixels_fields(probe, rp, buf)
        dumps[rp.name] = _readpixels_buf_to_dump(rp, buf)
    probe["ticks_end"] = "1015"
    probe["self_check"] = "pass"
    probe["probe_status"] = "complete"
    return {"schema": capture_schema, "profile": profile, "probe": probe, "dumps": dumps, "host": {}}


def mutate_gl_capture_byte(
    capture: dict[str, Any],
    spec: GlProbeSpec,
    case_name: str,
    region: str,
    index: int = 0,
    *,
    dump_bytes_fn: Any,
    keep_probe_digests: bool = False,
) -> dict[str, Any]:
    """Flip one byte in a GL surface or glReadPixels dump (negative control)."""
    out = copy.deepcopy(capture)
    surfaces = {c.name: c for c in spec.surfaces}
    rps = {r.name: r for r in spec.readpixels}
    buf = bytearray(dump_bytes_fn(out, case_name))
    if case_name in surfaces:
        case = surfaces[case_name]
        img = case.width * case.height * 3
        if region in ("rgb", "pixels"):
            offsets = list(range(0, img))
        elif region == "tail_guard":
            offsets = list(range(img, len(buf)))
        else:
            raise ValueError(f"unknown GL surface region: {region}")
        buf[offsets[index % len(offsets)]] ^= 0x01
        out["dumps"][case_name] = _surface_buf_to_dump(case, bytes(buf))
        if not keep_probe_digests:
            _write_surface_fields(out["probe"], spec, case, bytes(buf))
        return out
    if case_name in rps:
        rp = rps[case_name]
        if region in ("pixels", "rgba", "bgra"):
            offsets = list(range(0, rp.image_bytes))
        elif region == "tail_guard":
            offsets = list(range(rp.image_bytes, len(buf)))
        else:
            raise ValueError(f"unknown GL readpixels region: {region}")
        buf[offsets[index % len(offsets)]] ^= 0x01
        out["dumps"][case_name] = _readpixels_buf_to_dump(rp, bytes(buf))
        if not keep_probe_digests:
            _write_readpixels_fields(out["probe"], rp, bytes(buf))
        return out
    raise ValueError(f"unknown GL case: {case_name}")


def check_gl_capture(
    capture: dict[str, Any],
    spec: GlProbeSpec,
    *,
    profile: str,
    hardware_profile: str,
    accelerated_profile: str,
    dump_bytes_fn: Any,
    bad: Any,
) -> None:
    """Per-capture integrity and analytic model verification for the GL pilot."""
    probe = capture.get("probe", {})
    hw_advisory = profile == hardware_profile

    for key in REQUIRED_GL_FIELDS:
        if probe.get(key) in (None, ""):
            bad("MISSING_PROVENANCE", key, "required GL probe field absent")
    if "renderer.gl_extensions" not in probe:
        bad("MISSING_PROVENANCE", "renderer.gl_extensions", "required GL extensions identity field absent")

    if probe.get("case_count") != "6":
        bad("LAYOUT_MISMATCH", "case_count", f"value={probe.get('case_count')!r} pinned='6'")
    if probe.get("gl_strings_nonempty") != "1":
        bad(
            "MODEL_MISMATCH",
            "gl_strings_nonempty",
            f"observed={probe.get('gl_strings_nonempty')!r} model='1'",
            advisory=hw_advisory,
        )

    vendor = probe.get("renderer.gl_vendor", "")
    if profile == accelerated_profile and vendor != "SheepStation":
        bad(
            "STORE_ROUTE_MISMATCH",
            "renderer.gl_vendor",
            f"accelerated GL store expects vendor 'SheepStation', observed={vendor!r}",
        )
    if profile == "sheepstation-guest-fallback" and vendor == "SheepStation":
        bad(
            "STORE_ROUTE_MISMATCH",
            "renderer.gl_vendor",
            "guest-fallback GL store carries Hosted OpenGL vendor 'SheepStation'",
        )

    for case in spec.surfaces:
        p = f"case.{case.name}."
        for key in REQUIRED_SURFACE_FIELDS:
            if probe.get(p + key) in (None, ""):
                bad("MISSING_PROVENANCE", p + key, "required GL surface field absent")
        for key, want in (("width", str(case.width)), ("height", str(case.height))):
            if p + key in probe and probe.get(p + key) != want:
                bad("LAYOUT_MISMATCH", p + key, f"value={probe.get(p + key)!r} pinned={want!r}")
        for key, want in (
            ("gl_err_before", "0x0000"),
            ("gl_err_after", "0x0000"),
            ("center_rgb", case.center_rgb),
            ("bg_rgb", case.bg_rgb),
            ("self_tail_guard_changed_bytes", "0"),
        ):
            obs = probe.get(p + key)
            if obs is not None and obs != want:
                bad("MODEL_MISMATCH", p + key, f"observed={obs!r} model={want!r}", advisory=hw_advisory)
        try:
            buf = dump_bytes_fn(capture, case.name)
            regions = gl_surface_classify(case, buf)
        except ValueError as exc:
            bad("DUMP_INVALID", f"dump.{case.name}", str(exc))
            continue
        for key, digest in (
            ("rgb_sha256", hashlib.sha256(regions["rgb"]).hexdigest()),
            ("tail_guard_sha256", hashlib.sha256(regions["tail_guard"]).hexdigest()),
        ):
            if probe.get(p + key) != digest:
                bad(
                    "SELF_DIGEST_MISMATCH",
                    p + key,
                    f"probe reported {probe.get(p + key)} but dump hashes to {digest}",
                )
        model = gl_surface_model_buffer(spec, case.name)
        if buf != model:
            off = _first_difference(buf, model)
            assert off is not None
            bad(
                "MODEL_MISMATCH",
                f"dump.{case.name}",
                f"first differing byte offset={off} observed=0x{buf[off]:02x} model=0x{model[off]:02x}",
                advisory=hw_advisory,
            )

    for key, want in (
        ("case.ortho_quads.quad_red_rgb", "ff0000"),
        ("case.ortho_quads.quad_green_rgb", "00ff00"),
        ("case.ortho_quads.quad_cyan_rgb", "00ffff"),
    ):
        obs = probe.get(key)
        if obs is not None and obs != want:
            bad("MODEL_MISMATCH", key, f"observed={obs!r} model={want!r}", advisory=hw_advisory)

    for rp in spec.readpixels:
        p = f"case.{rp.name}."
        for key in REQUIRED_READPIXELS_FIELDS:
            if probe.get(p + key) in (None, ""):
                bad("MISSING_PROVENANCE", p + key, "required GL readpixels field absent")
        for key, want in (("width", str(rp.width)), ("height", str(rp.height))):
            if p + key in probe and probe.get(p + key) != want:
                bad("LAYOUT_MISMATCH", p + key, f"value={probe.get(p + key)!r} pinned={want!r}")
        for key, want in (("gl_err", "0x0000"), ("self_tail_guard_changed_bytes", "0")):
            obs = probe.get(p + key)
            if obs is not None and obs != want:
                bad("MODEL_MISMATCH", p + key, f"observed={obs!r} model={want!r}", advisory=hw_advisory)
        try:
            buf = dump_bytes_fn(capture, rp.name)
            regions = gl_readpixels_classify(rp, buf)
        except ValueError as exc:
            bad("DUMP_INVALID", f"dump.{rp.name}", str(exc))
            continue
        for key, digest in (
            ("pixels_sha256", hashlib.sha256(regions["pixels"]).hexdigest()),
            ("tail_guard_sha256", hashlib.sha256(regions["tail_guard"]).hexdigest()),
        ):
            if probe.get(p + key) != digest:
                bad(
                    "SELF_DIGEST_MISMATCH",
                    p + key,
                    f"probe reported {probe.get(p + key)} but dump hashes to {digest}",
                )
        model_rendered = gl_readpixels_model_buffer(rp, unhandled=False)
        model_unhandled = gl_readpixels_model_buffer(rp, unhandled=True)
        # Tail guard must NEVER be modified on any profile.
        if regions["tail_guard"] != model_rendered[rp.image_bytes :]:
            off = _first_difference(regions["tail_guard"], model_rendered[rp.image_bytes :])
            assert off is not None
            bad(
                "MODEL_MISMATCH",
                f"dump.{rp.name}.tail",
                f"tail guard modified at byte {off}",
                advisory=hw_advisory,
            )
        # On Hosted OpenGL (sheepstation-accelerated), F_glReadPixels may be omitted
        # from opengl_spike.cpp's dispatch allowlist (leaving the sentinel buffer
        # intact). Allow either the rendered model or intact sentinel here so the
        # comparator and difference catalogue track that gap explicitly; any third
        # (corrupted) buffer still fails MODEL_MISMATCH.
        valid_bufs = (model_rendered, model_unhandled) if profile == accelerated_profile else (model_rendered,)
        if buf not in valid_bufs:
            off = _first_difference(buf, model_rendered)
            assert off is not None
            bad(
                "MODEL_MISMATCH",
                f"dump.{rp.name}",
                f"first differing byte offset={off} observed=0x{buf[off]:02x} model=0x{model_rendered[off]:02x}",
                advisory=hw_advisory,
            )

    for key, want in EXPECTED_GL_ERRORS.items():
        obs = probe.get(key)
        if obs is not None and obs != want:
            bad("MODEL_MISMATCH", key, f"observed={obs!r} model={want!r}", advisory=hw_advisory)
