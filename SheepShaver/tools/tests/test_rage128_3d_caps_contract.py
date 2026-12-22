#!/usr/bin/env python3
"""Static contract for bounded R100 PM4 primitive execution."""

from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
DEVICE = (ROOT / "src/machine/dev_ati_rage128_probe.cpp").read_text()
HEADER = (ROOT / "src/include/dev_ati_rage128_probe.h").read_text()
HOST_RENDERER = (ROOT / "src/include/ati_pm4_host_renderer.h").read_text()
MAIN = (ROOT / "src/Unix/ati_pm4_runtime.cpp").read_text()
MAIN_UNIX = (ROOT / "src/Unix/main_unix.cpp").read_text()
BUS_WIRING = (ROOT / "src/Unix/newworld_bus_wiring.cpp").read_text()
METAL = (ROOT / "src/MacOSX/ati_pm4_metal.mm").read_text()
MACOS_PLATFORM = (ROOT / "src/MacOSX/ati_pm4_host_platform_macos.mm").read_text()
CENSUS = (ROOT / "tools/diagnostics/ss-rage128ps-game-census.py").read_text()

for token in (
    "pm4_3d_vertex_packet_overflow",
    "pm4_3d_vertex_words_dropped",
    "pm4_3d_vertex_alloc_failures",
    "pm4_malformed_invalid_size",
    "pm4_malformed_wrap",
    "pm4_malformed_packet",
    "pm4_indsize_high_water",
    "pm4_indsize_hist_count",
    "pm4_first_packet_overrun_header",
):
    assert token in HEADER and token in DEVICE, token

assert "vertex_words[512]" not in DEVICE
assert "new (std::nothrow) uint32_t[vertex_word_count]" in DEVICE
assert "packet_words > available_words" in DEVICE
assert "ATI_RAGE128_PM4_MAX_IB_WORDS" not in HEADER
assert "d->pm4_indsize == 0u || (d->pm4_indsize & 1u) != 0u" in DEVICE
assert "last_indirect_byte > UINT32_MAX" in DEVICE
assert "pm4_record_indsize(d)" in DEVICE
assert "ATI_RAGE128_PM4_SCAN_WORDS" not in HEADER and "ATI_RAGE128_PM4_SCAN_WORDS" not in DEVICE

start = MAIN.index("static bool ati_pm4_prim32")
end = MAIN.index("static ", start + 20)
prim = MAIN[start:end]
assert "Vertex3D verts[64]" not in prim
assert "max_v" not in prim
assert "i + 2u < vertex_count" in prim
assert "ati_live_framebuffer_width.load" in prim
assert "ati_live_framebuffer_height.load" in prim
assert "sc_right >= dst_pitch_pixels" in prim
assert "AtiRage128ZSurfaceFitsScissor" in prim and "z_pitch_pixels < render_width" in HEADER
assert "ATI_RAGE128_TEX_CNTL_TEX_ALPHA_CUTOUT" in prim
assert "AtiRage128AlphaCompare" in prim
assert "AtiRage128LookupFogTable" in prim
assert "ATI_RAGE128_FOG_TABLE_INDEX" in HEADER and "ATI_RAGE128_FOG_TABLE_DATA" in DEVICE
assert "480u" not in prim and ">= 480" not in prim
assert "copy_words % dwords_per_vertex != 0u" in prim
assert "ATI_RAGE128_681_VC_FORMAT_ALPHA_ST" in prim
assert "ATI_RAGE128_681_VC_FORMAT_BGR_ALPHA_ST" in prim

hostdata_start = DEVICE.index("static bool pm4_execute_2d_hostdata")
hostdata_end = DEVICE.index("static bool pm4_execute_3d_prim", hostdata_start)
hostdata = DEVICE[hostdata_start:hostdata_end]
for token in (
    "packet_words != 8202u",
    "gui != 0x53cc33fau",
    # The 8,202-word family now admits only exact 8,192-word 128x128 or gated
    # measured 256x64 descriptors; the old blanket count rejection is obsolete.
    "raster_word_count == 8192u",
    "ATI_RAGE128_HOST_BIG_ENDIAN_EN",
    "ATI_RAGE128_HOSTDATA_REJECT_STATE",
    "ATI_RAGE128_HOSTDATA_REJECT_GEOMETRY",
	"pm4_hostdata94_observed",
	"pm4_hostdata94_layout_samples",
	"AtiRage128PM4HostdataLayoutSample",
	"ATI_RAGE128_PM4_HOSTDATA_GENERAL_SAMPLES",
	"ATI_RAGE128_PM4_HOSTDATA_CANDIDATE_SAMPLES",
	"packet_words == 2058u",
	"(descriptor.base & 0xffu) != 0u",
	"descriptor.extent_end != (uint64_t)descriptor.base + 8192u",
	"ATI_RAGE128_HOSTDATA64_REJECT_SHAPE",
	"ATI_RAGE128_HOSTDATA64_REJECT_PITCH",
	"ATI_RAGE128_HOSTDATA64_REJECT_TILE",
	"ATI_RAGE128_HOSTDATA64_REJECT_BOUNDS",
	"packet_words == 522u",
	"ATI_RAGE128_C208_HISTORY_SLOTS",
	"pm4_c208_history",
	"candidate.read_complete",
	"pm4_observe_c208_draw",
	"pm4_3d_prim_tex_seq",
	"width_log2 != 5u || height_log2 != 5u",
	"pm4_c208_draw_seen",
	"pm4_c208_state_rejected",
	"candidate->seq >= event.tex5_seq",
	"ATI_RAGE128_C208_INVALID_CANDIDATE",
):
    assert token in hostdata, token
assert "pm4_dp_datatype_valid" in HEADER and "ATI_RAGE128_DP_DATATYPE" in HEADER
assert "AtiRage128TiledByteOffset" in HEADER
assert "AtiRage128SelectMips(tex_size_pitch, lambda" in prim
assert "tex_offsets[mip.first_index] >> 30u" in prim
assert "encoded_offset & 0x03ffffffu" in HEADER
assert "sample_bilinear(mip.first_index" in prim
assert "sample_bilinear(mip.second_index" in prim
assert "AtiRage128LerpRGBA(first, second, mip.blend)" in prim
assert "AtiRage128CombineTextureWithConstant(prim_tex_combine" in prim
assert "AtiRage128CombineSupported(prim_tex_combine)" in prim and "0x0418d043u" in HEADER
assert "tex_min_filter == 0u && tex_mag_filter == 0u" in prim
assert "AtiRage128TexFilterDecode(prim_tex_cntl)" in prim and "min_filter == 5u && mag_filter == 5u" in HEADER
assert "sample_nearest" in prim
assert "AtiRage128SelectLargestMip" in prim
assert "tap < first_provenance.tap_count" in prim
for token in (
	"ati_nearest00_admitted", "ati_nearest00_attempted",
	"ati_nearest00_valid", "ati_nearest00_nonzero", "ati_nearest00_oob",
	"ati_nearest00_invalid",
	"ati_nearest00_joined", "ati_nearest00_nojoin",
	"[ATI-NEAREST00]",
	"prim=%08x", "largest={slot=%u encoded=%08x mode=%u whp=%u/%u/%u}",
	"tap={count=%u xy=%u,%u address=%08llx raw=%08x",
	"surface={valid=%u hash=%016llx",
	"nonzero=%u words=%u oob=%u}",
	"join={seq=%llu age=%llu base=%08x",
	"extent=%08llx-%08llx source=%016llx/%u",
	"readback=%016llx/%u valid=%u equal=%u",
):
	assert token in prim, token
assert "[ATI-NEAREST00-SUMMARY]" in MAIN
assert "snapshot=live-atomic" in MAIN
assert "texture_draw" not in prim[prim.index("const uint64_t nearest00_draw"):
	prim.index("auto u2f", prim.index("const uint64_t nearest00_draw"))]
assert "(int8_t)(texture_cntl >> 24u) / 16.0f" in prim
assert "AtiRage128ResolveTextureCoordinate(interpolated_s" in prim
assert "AtiRage128ResolveTextureCoordinate(interpolated_t" in prim
assert "l0 * (v0.u * v0.rhw)" not in prim
assert "tex_perspective_disabled" in prim
assert "AtiRage128TexAddressModeSupported(prim_tex_cntl)" in prim and "AtiRage128TexAddressModeSupported" in HEADER
assert "[ATI-TEX-SAMPLE]" in prim
assert "texture_draw <= 16u" in prim
assert "ATI_TEXTURE_UPLOAD_HISTORY_CAP = 1024u" in MAIN
assert "AtiRage128StoreTextureUpload" in MAIN
assert "AtiRage128CensusHostdata16" in MAIN
assert "AtiRage128CensusUploadSurface16" in MAIN
assert "capture_provenance" in prim
assert "AtiRage128CensusTextureSurface16" in prim
assert "first_provenance.address[tap]" in prim
assert "AtiRage128FindNewestCoveringUpload" in prim
assert "join=nojoin" in prim
assert "*raw = samples[0][0]" in prim
assert "*color = AtiRage128LerpRGBA(top, bottom, fy)" in prim
assert "for (unsigned mip = 0u; mip < ATI_RAGE128_TEXTURE_PAIR_MIPS" not in prim
assert "AtiRage128BlendRGBA(texture_cntl, misc_3d_state" in prim
assert "const uint32_t base = largest_exp - min_exp" in HEADER
assert "const uint32_t first_index = base - first_level" in HEADER
assert "Checkerboarding/SURFACE translation is omitted" in MAIN
assert "packet_words != 8202u" in DEVICE
assert "capture_layout();" in DEVICE
assert "pm4_hostdata94_observed ==" in DEVICE
assert "hostdata94={total:" in DEVICE
assert "texture_offset_overlap" in DEVICE
assert "sample.candidate = packet_words == 10u + sample.raster_word_count" in DEVICE
assert "gui_datatype == 3u" in DEVICE
assert "pm4_hostdata94_candidate_duplicate" in DEVICE
assert "d->hostdata32" not in hostdata[hostdata.index("if (packet_words == 522u"):hostdata.index("/* SDK F.7/F.11", hostdata.index("if (packet_words == 522u"))]
assert "d->pm4_c208_total++" in hostdata
assert "descriptor.extent_end == (uint64_t)descriptor.base + 2048u" in hostdata
assert "candidate->seq >= event.tex5_seq" in DEVICE
assert "newest->payload_nonzero == 0u" in DEVICE
assert "pm4_c208_join_outcome[event.outcome]++" in DEVICE
assert "descriptor.base != 0x002b4e00u" not in hostdata
assert "descriptor.extent_end > 0x02000000u" in hostdata
assert "d->pm4_c208_draw_seen++" in DEVICE
assert "d->pm4_c208_draw_total++" in DEVICE
assert "pm4_dp_datatype_provenance != ATI_RAGE128_DP_DATATYPE_TYPE0" in hostdata
assert "width == 64u && height == 64u" in MAIN
assert "width == 32u && height == 32u" in MAIN
assert "raster_word_count == 512u" in MAIN
assert "pm4_hostdata32_reject_reason" in HEADER and "hostdata32={total:" in DEVICE
assert "descriptor.extent_end != (uint64_t)descriptor.base + 2048u" in hostdata
assert "dst_base == 0x002b4e00u" not in MAIN

# Presentation chronology follows the newest sink-accepted target. The former
# fixed #681 back-buffer address must not return as either admission or evidence.
for token in (
	"AtiRage128ProbeBindPM4Presentation",
	"pm4_present_tick(d, packet_seq)",
	"pm4_present_source_relation",
	"pm4_present_destination_relation",
	"pm4_present_copy_events",
	"pm4_present_intervals",
	"pm4_present_capture_armed",
	"source_relation == ATI_RAGE128_PRESENT_REL_EXACT",
	"destination_relation == ATI_RAGE128_PRESENT_DST_EXACT",
	"present_intervals={",
):
	assert token in HEADER or token in DEVICE, token
assert "ATI_RAGE128_681_PRESENT_SOURCE" not in HEADER
assert "0x0a036200u" not in DEVICE
copy = DEVICE[DEVICE.index("static bool pm4_execute_2d_copy"):
	DEVICE.index("static bool pm4_execute_2d_hostdata")]
assert "source_relation != ATI_RAGE128_PRESENT_REL_EXACT" not in copy
assert "destination_relation != ATI_RAGE128_PRESENT_DST_EXACT" not in copy

for token in (
	"ati_pm4_presentation_now_seconds",
	"CLOCK_MONOTONIC",
	"ati_pm4_presentation_census",
	"ati_pm4_presentation_capture_copy",
	"source_row_hash[480]",
	"before.source_before_hash",
	"before.destination_before_hash",
	"result->destination_after_hash",
	"result->row_equal",
	"result->rows_compared++",
	"AtiRage128ProbeBindPM4Presentation(",
):
	assert token in MAIN, token
assert "NS_EXPERIMENTAL_ATI_RAGE128PS_IDENTITY" in MAIN_UNIX
presentation_start = MAIN.index("static bool ati_pm4_presentation_capture_copy")
presentation_end = MAIN.index("static const uint32_t ATI_TEXTURE_UPLOAD_HISTORY_CAP", presentation_start)
presentation = MAIN[presentation_start:presentation_end]
assert "ati_pm4_copy32(" not in presentation
assert "memmove(" not in presentation
assert "width != 640u || height != 480u" in presentation

# The production primitive callback has one observation-only failure ledger.
# Fourteen stable families cover every existing false return; texture modes are
# separated while exact filter 0/0 and 5/5 remain the only admitted modes.
prim_start = MAIN.index("enum AtiPrimRejectReason")
prim_end = MAIN.index("static void nw_ati_cursor_edge", prim_start)
prim_sink = MAIN[prim_start:prim_end]
prim_reason_names = (
	"precondition", "context", "topology", "scissor", "dst-format",
	"vc-format", "vertex-shape", "dst-surface", "z-state",
	"blend-state", "texture-state", "texture-mode", "vertex-85",
	"vertex-87",
)
for name in prim_reason_names:
	assert f'"{name}"' in prim_sink, name
stable_reason_tokens = (
	"ATI_PRIM_REJECT_PRECONDITION", "ATI_PRIM_REJECT_CONTEXT",
	"ATI_PRIM_REJECT_TOPOLOGY", "ATI_PRIM_REJECT_SCISSOR",
	"ATI_PRIM_REJECT_DST_FORMAT", "ATI_PRIM_REJECT_VC_FORMAT",
	"ATI_PRIM_REJECT_VERTEX_SHAPE", "ATI_PRIM_REJECT_DST_SURFACE",
	"ATI_PRIM_REJECT_Z_STATE", "ATI_PRIM_REJECT_BLEND_STATE",
	"ATI_PRIM_REJECT_TEXTURE_STATE", "ATI_PRIM_REJECT_TEXTURE_MODE",
	"ATI_PRIM_REJECT_VERTEX_85", "ATI_PRIM_REJECT_VERTEX_87",
)
last_reason = -1
enum_text = prim_sink[prim_sink.index("enum AtiPrimRejectReason"):
	prim_sink.index("ATI_PRIM_REJECT_COUNT")]
for token in stable_reason_tokens:
	position = enum_text.index(token)
	assert position > last_reason, token
	last_reason = position
	assert prim_sink.count(token) >= 2, token
for token in (
	"AtiRage128PrimSinkAccept(&ati_prim_sink_ledger)",
	"AtiRage128PrimSinkReject(&ati_prim_sink_ledger",
	"atexit(ati_prim_sink_report)",
	"reason_sum",
	"conserve=%u",
	"mutation_sum",
	"mutation_conserve=%u",
	"texture_sub_sum",
	"texture_conserve=%u",
	"entered=%llu completed=%llu inflight=%llu",
	"device_parity=unknown-atexit",
	"ati_prim_sink_ledger_mutex",
	"ati_prim_reject_first",
	"[ATI-PRIM-SINK-FIRST]",
	"texture_address_bad",
	"texture_filter_bad",
	"texture_combine_bad",
	"ATI_PRIM_TEXTURE_REJECT_ADDRESS_MODE",
	"ATI_PRIM_TEXTURE_REJECT_FILTER",
	"ATI_PRIM_TEXTURE_REJECT_COMBINE",
	"ATI_PRIM_TEXTURE_REJECT_BOTH",
	"sink_color_written",
	"sink_z_written",
	"ati_prim_sink_ledger.mutation",
):
	assert token in prim_sink, token
assert "AtiRage128PrimSinkBegin" not in prim_sink
assert HEADER.count("ledger->calls++") == 2
assert prim_sink.index("texture_address_bad ? ATI_PRIM_TEXTURE_REJECT_ADDRESS_MODE") < \
	prim_sink.index("texture_filter_bad && texture_combine_bad")
assert "AtiRage128TexFilterDecode(prim_tex_cntl)" in prim_sink and "tex_filter_kind < 0" in prim_sink
assert "tex_min_filter == 0u && tex_mag_filter == 0u" in prim_sink

# Synthetic truth table for the source-gated classifier: every texture family
# has a positive control, and multiple simultaneous causes produce one reject.
def texture_reason(address_bad: bool, filter_bad: bool, combine_bad: bool):
	if address_bad:
		return "texture-address-mode"
	if filter_bad and combine_bad:
		return "texture-both"
	if filter_bad:
		return "texture-filter"
	if combine_bad:
		return "texture-combine"
	return None

assert texture_reason(True, False, False) == "texture-address-mode"
assert texture_reason(False, True, False) == "texture-filter"
assert texture_reason(False, False, True) == "texture-combine"
assert texture_reason(True, True, True) == "texture-address-mode"
assert texture_reason(False, True, True) == "texture-both"
assert texture_reason(False, False, False) is None

# Depth census is observation-only at the existing decision and delayed commit
# seams. Ordering is the contract: a counter must not move a reject later or a
# depth write earlier merely to make telemetry easier to collect.
for token in (
    "ati_depth_covered",
    "ati_depth_tested",
    "ati_depth_passed",
    "ati_depth_rejected",
    "ati_depth_written",
    "ati_depth_stored_zero",
    "ati_depth_stored_ffff",
    "ati_depth_stored_other",
    "[ATI-DEPTH] summary",
    "[ATI-DEPTH] test=",
):
    assert token in MAIN, token
assert "count != 0u && (count & (count - 1u)) == 0u" in MAIN
assert "if (stored == 0u)" in MAIN
assert "else if (stored == z_mask)" in MAIN
finite_z = prim.index("if (!AtiRage128FloatFinite(z))")
covered = prim.index("ati_depth_covered.fetch_add", finite_z)
read_stored = prim.index("const uint32_t z_buf = AtiRage128ReadZ(", covered)
compare = prim.index("AtiRage128DepthCompare(", read_stored)
observe = prim.index("ati_depth_observe_test(", compare)
texture = prim.index("const float interpolated_rhw", observe)
write_z = prim.index("AtiRage128WriteZ(vram + z_address", texture)
write_count = prim.index("ati_depth_written.fetch_add", write_z)
assert finite_z < covered < read_stored < compare < observe < texture
assert texture < write_z < write_count
assert prim.count("AtiRage128DepthCompare(") == 1
assert "atexit(ati_depth_report)" in prim
assert "AtiRage128DecodeZState" in prim
assert "AtiRage128ZSurfaceFits" in prim

depth_clear_start = DEVICE.index(
    "static AtiRage128ProbeDepthClearDisposition pm4_execute_depth_clear(")
depth_clear_end = DEVICE.index("static bool pm4_execute_2d_paint", depth_clear_start)
depth_clear = DEVICE[depth_clear_start:depth_clear_end]
for token in (
    "ATI_RAGE128_PAINT_MULTI_CLIPPED_DST",
    "sample->header != 0xc0069a00u",
    "sample->packet_words != 8u",
    "sample->gui != 0x12f033dau && sample->gui != 0x12f036dau",
    "clip_left > clip_right || clip_top > clip_bottom",
    "clip_right >= sample->z_pitch",
    "sample->z_exact",
    "pm4_depth_clear",
    "pm4_depth_clear16",
):
    assert token in depth_clear, token
assert "fill32" not in depth_clear
assert "ATI_RAGE128_DEPTH_CLEAR_REJECTED" in depth_clear
assert "return disposition;" in depth_clear
assert "depth_clear_disposition == ATI_RAGE128_DEPTH_CLEAR_DEFERRED" in DEVICE

clear_helper_start = HEADER.index("static inline bool AtiRage128ClearDepth16(")
clear_helper_end = HEADER.index("\n}\n", clear_helper_start) + 3
clear_helper = HEADER[clear_helper_start:clear_helper_end]
assert clear_helper.count("for (uint32_t tile_row") == 2
assert clear_helper.count("for (uint32_t row") == 2
assert clear_helper.index("return false;") < clear_helper.index("vram[address]")
assert "AtiRage128TiledByteOffset(" in clear_helper
assert "!tiled" in clear_helper
assert "memset(vram + byte_offset + relative" in clear_helper
assert clear_helper.index("1024u > aperture_size") < clear_helper.index("memset(")

bind_start = MAIN.index("AtiRage128ProbeBindPM4DepthClear(")
bind = MAIN[bind_start:bind_start + 500]
assert "ati_rage128ps_execution" in bind
identity_start = MAIN.index("const bool ati_rage128ps_execution")
identity = MAIN[identity_start:identity_start + 350]
assert "ati_pm4_2d && ati_apertures_on && ati_rage128ps_identity" in identity
assert "!ati_r100_identity" in identity
bind_3d_start = MAIN.index("AtiRage128ProbeBindPM43D(")
bind_3d = MAIN[bind_3d_start:bind_3d_start + 220]
assert "ati_rage128ps_execution" in bind_3d
assert "ati_pm4_2d && ati_apertures_on" not in bind_3d
assert "fragment_write=%llu" in MAIN

# The availability-gated ordered queue owns borrowed commands, flushes before
# synchronous CPU work, and fails loud rather than forging an accepted command.
for token in (
    'getenv("NS_M18_RAGE128PS_3D_DEFER")',
    "AtiPM4HostPreflight(",
    "ati_pm4_host_defer_enqueue(request)",
    "AtiRage128ProbeBindPM43DFlush(",
    "ati_pm4_host_execute_deferred",
    "AtiPM4HostRenderBatch(",
    "AtiPM4HostRenderCommands(",
    "ati_pm4_prim32_cpu(NULL",
    "FATAL cpu oracle rejected queued command",
):
    assert token in MAIN, token
for token in (
    "AtiRage128ProbeFormatPM4Census(",
    '"[ATI-PM4] %s\\n"',
):
    assert token in BUS_WIRING, token
assert '"NS_M18_RAGE128PS_3D_DEFER"' in CENSUS
assert '"NS_M18_RAGE128PS_3D_DEFER_COMPARE"' in CENSUS
assert 'line.startswith("[ATI-PM4]")' in CENSUS
for token in (
    "batch_compat=",
    "batch_union=",
    "preflight_resource_ranges(request,",
    "METAL_BATCH_BOUNDS",
    "mixed=",
    "id<MTLBlitCommandEncoder> blit = [command blitCommandEncoder]",
    "[blit fillBuffer:depth range:NSMakeRange(0u, depth_bytes)",
    "value:fill_byte]",
    "rage128_depth_clear",
    "AtiRage128DecodeZState",
    "AtiRage128ZSurfaceFits",
    "clear.byte_offset != preflight.resource.z_offset",
    "clear.pitch_pixels != preflight.resource.z_pitch_pixels",
    "z_write_enabled || mixed_depth_clear",
    "const uint32_t draw_vc_format = draw_request->format & 0xffu",
    "const uint32_t draw_dwords_per_vertex =",
    "(i + j) * draw_dwords_per_vertex",
    "draw_request->context[ATI_RAGE128_CTX_TEX_CNTL]",
    "draw_request->context[ATI_RAGE128_CTX_MISC_3D_STATE]",
    "word != ATI_RAGE128_CTX_TEX_CNTL",
    "word != ATI_RAGE128_CTX_MISC_3D_STATE",
    "mixed_texture_buffers[draw] = acquire_mixed_texture_buffer",
    "requests[draw], draw_resource, pool_slot++",
    "? mixed_texture_buffers[draw_index++] : texture",
    "const MetalResourcePreflight &draw_resource",
    "draw_resource.z_test_enabled ? 4u : 0u",
    "draw_resource.z_write_enabled ? 8u : 0u",
    "mixed_preflights[draw].render_width",
    "mixed_preflights[draw].render_height",
    "&mixed_preflights[draw].resource",
    "mixed_texture_snapshots=",
    "g_mixed_texture_unique + g_mixed_texture_reused !=",
    "g_mixed_texture_snapshot_bytes += chunk",
    "mixed_texture_pool=",
    "g_mixed_texture_pool_failures != g_mixed_texture_pool_acquires",
    "uint32_t *decoded = (uint32_t *)[selected contents]",
    "AtiRage128DecodeTexel(source + byte, resource.tex_format)",
    "mixed_texture_decode=",
    "g_mixed_texture_direct_decode_texels * sizeof(uint32_t)",
    "depth_direct_upload=",
    "if (uploaded != depth_bytes)",
    "texture_direct_decode=",
    "texture_cache_buffer=",
    "g_texture_cache_compare_bytes += chunk",
    "acquire_texture_buffer(request, resource_preflight, texture_key)",
):
    assert token in METAL, token
assert "private_vram" not in METAL
mixed_buffer_begin = METAL.index("static id<MTLBuffer> acquire_mixed_texture_buffer")
mixed_buffer_end = METAL.index("static AtiPM4HostRenderOutcome fallback", mixed_buffer_begin)
assert "std::vector<uint32_t>" not in METAL[mixed_buffer_begin:mixed_buffer_end]
assert "std::vector<uint8_t>" not in METAL[mixed_buffer_begin:mixed_buffer_end]
assert "memcpy" not in METAL[mixed_buffer_begin:mixed_buffer_end]
assert "g_depth_decode_scratch" not in METAL
assert "std::vector<uint16_t>" not in METAL
assert "g_texture_decode_scratch" not in METAL
texture_buffer_begin = METAL.index("static id<MTLBuffer> acquire_texture_buffer")
texture_buffer_end = METAL.index(
    "static id<MTLBuffer> acquire_mixed_texture_buffer", texture_buffer_begin)
assert "std::vector<uint32_t>" not in METAL[texture_buffer_begin:texture_buffer_end]
assert "std::vector<uint8_t>" not in METAL[texture_buffer_begin:texture_buffer_end]
assert "g_texture_cache_raw;" not in METAL
assert "g_texture_cache_raw_offset == decoded_bytes" in METAL
assert "retained_bytes = decoded_bytes + resource.raw_texture_size" in METAL
assert "g_texture_cache_buffer_reuses" in METAL[texture_buffer_begin:texture_buffer_end]
assert "g_texture_cache_bypass_allocations" in METAL[texture_buffer_begin:texture_buffer_end]
assert "[ATI-HOST-3D-ASYNC-CENSUS]" in MAIN
assert "ati_pm4_host_async_open_capacity_window" in MAIN
assert "source=capacity-flush; rendering remains synchronous" in MAIN
assert "ati_pm4_host_async_sources == ati_pm4_host_async_closed + open" in MAIN
assert "NS_M18_RAGE128PS_3D_ASYNC_CENSUS" in CENSUS
assert "ATI_PM4_HOST_SUBMIT_PENDING" in HOST_RENDERER
assert "AtiPM4MetalSubmitCommands" in METAL
assert "AtiPM4HostPlatformSubmitCommands" in MACOS_PLATFORM
assert "AtiPM4MetalSubmitCommands(commands, count, reason)" in MACOS_PLATFORM
assert "if (g_pending.command_count != 0u && !append_only)" in METAL
assert "Guest VRAM remains the complete replay authority until retirement" in METAL
assert "[g_pending.commands[i] waitUntilCompleted]" in METAL
assert "AtiPM4HostPlatformSubmitCommands" in (ROOT / "src/dummy/ati_pm4_host_platform_dummy.cpp").read_text()
assert "AtiPM4HostPlatformAppendCommands" in (ROOT / "src/dummy/ati_pm4_host_platform_dummy.cpp").read_text()
assert "NS_M18_RAGE128PS_3D_ASYNC" in CENSUS
assert "ati_pm4_host_async_pending.swap(ati_pm4_host_defer_queue)" in MAIN
assert "ati_pm4_host_async_retire_pending();" in MAIN
assert "ownership_us=%llu retire_us=%llu" in MAIN
assert "NS_M18_RAGE128PS_3D_ASYNC_COMPARE" in CENSUS
assert "[ATI-HOST-3D-ASYNC-COMPARE]" in MAIN
assert "oracle=sync-metal snapshot=full-vram authority=async" in MAIN
assert "ati_pm4_host_async_compare_retired(handled);" in MAIN
assert "views[i].vram = ati_pm4_host_async_compare_clone.data();" in MAIN
assert "NS_M18_RAGE128PS_3D_ASYNC_CHAIN_CENSUS" in CENSUS
assert "[ATI-HOST-3D-ASYNC-CHAIN]" in MAIN
# Prefix only: the startup line later gained `lazygates=` (#2079); this contract owns the host3d
# fields, not the whole line, so an unrelated appended field must not break it.
assert '"68k=%s network=%s timescale=%u host3d=%s/%s/%s' in MAIN_UNIX
assert 'ati_pm4_host_route_applicable = ati_rage128ps_execution' in MAIN
assert '"host={requested:%s,platform:%s,resolved:%s,' in MAIN
assert "AtiPM4HostReset(ati_pm4_host_backend)" in MAIN
assert "AtiPM4HostShutdown();" in MAIN
assert "ati_pm4_host_async_chain_record(true);" in MAIN
assert "observer=handled-consecutive-capacity" in MAIN
assert "NS_M18_RAGE128PS_3D_ASYNC_CHAIN" in CENSUS
assert "AtiPM4HostAppendCommands" in HOST_RENDERER
assert "ATI_PM4_HOST_ASYNC_CHAIN_MAX = 4u" in MAIN
assert "g_mixed_texture_pool[256]" in METAL
assert "id<MTLCommandBuffer> commands[4]" in METAL
assert "command_conserve=%u" in MAIN
assert "(async_submitted + async_appended) * ATI_PM4_HOST_DEFER_MAX" in MAIN

# Every assertion above runs at import, so a stale contract fails the import itself.
# This flag is only reached when all of them held.
_CONTRACT_COMPLETE = True
print("PASS: Rage 128 PM4 framing, vertex, and framebuffer bounds are explicit and fail-closed")


import unittest  # noqa: E402


class Rage128CapsContractTest(unittest.TestCase):
    """Expose the import-time contract as one unittest result.

    Why: test-tools-ci and the gates.sh tool-unit accounting require every planned module to
    report a completed test; a module with only module-level asserts reported none, which made
    every observer tier UNMEASURED once #2515 wired it in. This case passes only if the import
    above completed, i.e. every contract assertion held. It adds no new contract checks.
    """

    def test_contract_assertions_completed(self):
        self.assertTrue(_CONTRACT_COMPLETE)


if __name__ == "__main__":
    unittest.main()
