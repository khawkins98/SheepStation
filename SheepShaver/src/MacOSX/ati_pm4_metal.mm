/*
 * Clean-room Rage 128 Pro 2D/3D completion and in-guest RAVE/OpenGL pixel-witness.
 * Technique / contract inspiration (zero code imported): Ptolemy v1.0-gold
 * (dadanobel/ptolemy, commit 0f2112f4686204bd01d5a381d0adaee706b013ab,
 * src/optics/frontend.c, guest/antiochus/os9/main.c, rave.c, gl.c, PROTOCOL.md,
 * GPL-2.0-or-later):
 *   - Pre-commit "FAIL interrupted" + FlushVol journal protocol before synchronous
 *     3D calls so guest crashes self-attribute to the exact sub-test;
 *   - Dynamic CFM GetSharedLibrary/FindSymbol binding for QuickDraw 3D RAVE and
 *     OpenGLLibrary with independent CPU KAT + software-vs-hardware comparison and
 *     a mandatory 1-pixel negative control.
 */
#include "ati_pm4_host_renderer.h"
#include "ati_pm4_host_platform_macos.h"
#include "dev_ati_rage128_probe.h"

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include <algorithm>
#include <chrono>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>

#if __has_feature(objc_arc)
#define ATI_PM4_AUTORELEASE(value) (value)
#define ATI_PM4_RETAIN(value) (value)
#define ATI_PM4_RELEASE(value) do { } while (0)
#else
#define ATI_PM4_AUTORELEASE(value) [(value) autorelease]
#define ATI_PM4_RETAIN(value) [(value) retain]
#define ATI_PM4_RELEASE(value) [(value) release]
#endif

namespace {

struct MetalTriangleParams {
	float x0, y0, x1, y1, x2, y2;
	float z0, z1, z2;
	float rhw0, rhw1, rhw2;
	float s0, s1, s2;
	float t0, t1, t2;
	uint32_t color0, color1, color2;
	int32_t min_x, min_y;
	uint32_t width, height, pitch_pixels;
	uint32_t framebuffer_width, texture_width, texture_height;
	uint32_t staging_origin_x, staging_origin_y;
	uint32_t texture_cntl, misc_3d_state, texture_combine, scale_3d_cntl, z_func;
	uint32_t z_bytes, z_mask;
	uint32_t flags, pixel_bytes;
	uint32_t mip_offsets[ATI_RAGE128_TEXTURE_PAIR_MIPS];
	uint32_t mip_widths[ATI_RAGE128_TEXTURE_PAIR_MIPS];
	uint32_t mip_heights[ATI_RAGE128_TEXTURE_PAIR_MIPS];
	float dsdx, dsdy, dtdx, dtdy, drdx, drdy, lod_bias;
	uint32_t mip_base, texture_filter;
	float f0, f1, f2;
	uint32_t fog_color;
	uint32_t clamp_s, clamp_t, constant_color, fpu_setup;
	uint8_t fog_table[ATI_RAGE128_FOG_TABLE_ENTRIES];
};

struct MetalDepthClearParams {
	uint32_t x, y, width, height;
	uint32_t staging_origin_x, staging_origin_y, pitch_pixels, z_bytes;
	uint32_t value;
};

static id<MTLDevice> g_device = nil;
static id<MTLCommandQueue> g_queue = nil;
static id<MTLComputePipelineState> g_pipeline = nil;
static id<MTLComputePipelineState> g_depth_clear_pipeline = nil;
static bool g_initialized = false;
static bool g_available = false;

struct MetalPendingCommit {
	id<MTLCommandBuffer> commands[4];
	size_t command_count;
	id<MTLBuffer> surface;
	id<MTLBuffer> depth;
	uint8_t *vram;
	size_t vram_size;
	size_t dst_byte_offset;
	uint32_t dst_pitch_pixels;
	uint32_t pixel_bytes;
	int32_t staging_left, staging_top, staging_right, staging_bottom;
	bool commit_depth;
	uint32_t z_offset, z_pitch_pixels, z_bytes;
	bool z_tiled;
	size_t texture_slots;
};

static MetalPendingCommit g_pending = {};

struct MetalTextureCacheKey {
	uint32_t format, filter, mip_base, texture_width, texture_height;
	uint32_t mip_offsets[ATI_RAGE128_TEXTURE_PAIR_MIPS];
	uint32_t mip_widths[ATI_RAGE128_TEXTURE_PAIR_MIPS];
	uint32_t mip_heights[ATI_RAGE128_TEXTURE_PAIR_MIPS];
};

static id<MTLBuffer> g_surface_buffer = nil;
static size_t g_surface_capacity = 0u;
static id<MTLBuffer> g_depth_buffer = nil;
static size_t g_depth_capacity = 0u;
static id<MTLBuffer> g_dummy_texture_buffer = nil;
static size_t g_dummy_texture_capacity = 0u;
static id<MTLBuffer> g_mixed_texture_pool[256] = {};
static size_t g_mixed_texture_pool_capacity[256] = {};
static size_t g_mixed_texture_pool_slots = 0u;
static size_t g_mixed_texture_pool_bytes = 0u;
static id<MTLBuffer> g_texture_cache_buffer = nil;
static size_t g_texture_cache_capacity = 0u;
static MetalTextureCacheKey g_texture_cache_key = {};
static size_t g_texture_cache_raw_offset = 0u;
static size_t g_texture_cache_raw_size = 0u;
static bool g_texture_cache_valid = false;
static bool g_resource_report_registered = false;
static uint64_t g_texture_cache_hits = 0u;
static uint64_t g_texture_cache_misses = 0u;
static uint64_t g_texture_cache_buffer_acquires = 0u;
static uint64_t g_texture_cache_allocations = 0u;
static uint64_t g_texture_cache_buffer_reuses = 0u;
static uint64_t g_texture_cache_bypass_allocations = 0u;
static uint64_t g_texture_cache_allocation_failures = 0u;
static uint64_t g_texture_cache_allocation_conservation_failures = 0u;
static uint64_t g_texture_cache_compare_bytes = 0u;
static uint64_t g_texture_direct_decode_calls = 0u;
static uint64_t g_texture_direct_decode_texels = 0u;
static uint64_t g_texture_direct_decode_bytes = 0u;
static uint64_t g_texture_direct_decode_conservation_failures = 0u;
static uint64_t g_texture_linear_chunks = 0u;
static uint64_t g_texture_tiled_chunks = 0u;
static uint64_t g_texture_snapshot_bytes = 0u;
static uint64_t g_depth_tiled_chunks = 0u;
static uint64_t g_depth_snapshot_bytes = 0u;
static uint64_t g_depth_direct_upload_calls = 0u;
static uint64_t g_depth_direct_upload_bytes = 0u;
static uint64_t g_depth_direct_upload_conservation_failures = 0u;
static uint64_t g_depth_commit_chunks = 0u;
static uint64_t g_depth_commit_bytes = 0u;
static uint64_t g_staging_reuses = 0u;
static uint64_t g_staging_grows = 0u;
static bool g_resource_cache_configured = false;
static bool g_resource_cache_enabled = true;
static bool g_timing_configured = false;
static bool g_timing_enabled = false;
static uint64_t g_timing_calls = 0u;
static uint64_t g_timing_elapsed_ns = 0u;
static uint64_t g_timing_handled_calls = 0u;
static uint64_t g_timing_handled_elapsed_ns = 0u;
static uint64_t g_timing_fallback_calls = 0u;
static uint64_t g_timing_fallback_elapsed_ns = 0u;
static uint64_t g_timing_unclassified_calls = 0u;
enum MetalTimingPhase {
	METAL_TIMING_PREPARE = 0,
	METAL_TIMING_UPLOAD,
	METAL_TIMING_ENCODE,
	METAL_TIMING_WAIT,
	METAL_TIMING_COMMIT,
	METAL_TIMING_PHASE_COUNT
};
static uint64_t g_timing_phase_calls = 0u;
static uint64_t g_timing_phase_elapsed_ns[METAL_TIMING_PHASE_COUNT] = {};
enum MetalBatchCompatibility {
	METAL_BATCH_PREFLIGHT = 0,
	METAL_BATCH_STORAGE,
	METAL_BATCH_RASTER,
	METAL_BATCH_CONTEXT,
	METAL_BATCH_TEXTURE,
	METAL_BATCH_BOUNDS,
	METAL_BATCH_COMPATIBILITY_COUNT
};
static uint64_t g_batch_attempts = 0u;
static uint64_t g_batch_compatible = 0u;
static uint64_t g_batch_incompatible[METAL_BATCH_COMPATIBILITY_COUNT] = {};
static uint64_t g_batch_timed = 0u;
static uint64_t g_batch_union_bounds = 0u;
static uint64_t g_mixed_attempts = 0u;
static uint64_t g_mixed_handled = 0u;
static uint64_t g_mixed_commands = 0u;
static uint64_t g_mixed_clears = 0u;
static uint64_t g_mixed_fallback = 0u;
static uint64_t g_mixed_format_diffs = 0u;
static uint64_t g_mixed_texture_binding_unique = 0u;
static uint64_t g_mixed_texture_binding_reused = 0u;
static uint64_t g_mixed_texture_descriptors = 0u;
static uint64_t g_mixed_texture_unique = 0u;
static uint64_t g_mixed_texture_reused = 0u;
static uint64_t g_mixed_texture_linear_chunks = 0u;
static uint64_t g_mixed_texture_tiled_chunks = 0u;
static uint64_t g_mixed_texture_snapshot_bytes = 0u;
static uint64_t g_mixed_texture_snapshot_conservation_failures = 0u;
static uint64_t g_mixed_texture_pool_acquires = 0u;
static uint64_t g_mixed_texture_pool_allocations = 0u;
static uint64_t g_mixed_texture_pool_reuses = 0u;
static uint64_t g_mixed_texture_pool_bypass = 0u;
static uint64_t g_mixed_texture_pool_failures = 0u;
static uint64_t g_mixed_texture_pool_conservation_failures = 0u;
static uint64_t g_mixed_texture_direct_decode_calls = 0u;
static uint64_t g_mixed_texture_direct_decode_texels = 0u;
static uint64_t g_mixed_texture_direct_decode_bytes = 0u;
static uint64_t g_mixed_texture_direct_decode_conservation_failures = 0u;
static uint64_t g_mixed_incompatible[METAL_BATCH_COMPATIBILITY_COUNT] = {};
static uint64_t g_mixed_fallback_reasons[ATI_PM4_HOST_FALLBACK_COUNT] = {};
static uint64_t g_mixed_context_diffs[ATI_PM4_HOST_CONTEXT_DWORDS] = {};
static uint32_t g_mixed_context_mask = 0u;
static uint32_t g_mixed_context_first_index = UINT32_MAX;
static uint32_t g_mixed_context_first_base = 0u;
static uint32_t g_mixed_context_first_candidate = 0u;
static uint32_t g_mixed_context_first_base_by_word[ATI_PM4_HOST_CONTEXT_DWORDS] = {};
static uint32_t g_mixed_context_first_candidate_by_word[ATI_PM4_HOST_CONTEXT_DWORDS] = {};
static bool g_mixed_context_first_seen[ATI_PM4_HOST_CONTEXT_DWORDS] = {};
enum MetalMixedRasterMismatch {
	METAL_MIXED_RASTER_WIDTH = 0,
	METAL_MIXED_RASTER_HEIGHT,
	METAL_MIXED_RASTER_FORMAT,
	METAL_MIXED_RASTER_CONTROL,
	METAL_MIXED_RASTER_MISMATCH_COUNT
};
static uint64_t g_mixed_raster_mismatch[METAL_MIXED_RASTER_MISMATCH_COUNT] = {};
static uint32_t g_mixed_raster_first_field = UINT32_MAX;
static uint32_t g_mixed_raster_first_base = 0u;
static uint32_t g_mixed_raster_first_candidate = 0u;
enum MetalMixedTextureMismatch {
	METAL_MIXED_TEXTURE_CNTL = 0,
	METAL_MIXED_TEXTURE_COMBINE,
	METAL_MIXED_TEXTURE_SIZE,
	METAL_MIXED_TEXTURE_VALID,
	METAL_MIXED_TEXTURE_OFFSETS,
	METAL_MIXED_TEXTURE_MISMATCH_COUNT
};
static uint64_t g_mixed_texture_mismatch[METAL_MIXED_TEXTURE_MISMATCH_COUNT] = {};
static uint32_t g_mixed_texture_first_field = UINT32_MAX;
static uint32_t g_mixed_texture_first_base = 0u;
static uint32_t g_mixed_texture_first_candidate = 0u;
enum MetalMixedClearMismatch {
	METAL_MIXED_CLEAR_STORAGE = 0,
	METAL_MIXED_CLEAR_TILED,
	METAL_MIXED_CLEAR_OFFSET,
	METAL_MIXED_CLEAR_PITCH,
	METAL_MIXED_CLEAR_RECT,
	METAL_MIXED_CLEAR_DEPTH,
	METAL_MIXED_CLEAR_MISMATCH_COUNT
};
static uint64_t g_mixed_clear_mismatch[METAL_MIXED_CLEAR_MISMATCH_COUNT] = {};

static bool resource_cache_enabled(void)
{
	if (!g_resource_cache_configured) {
		const char *value = getenv("NS_M18_RAGE128PS_3D_RESOURCE_CACHE");
		g_resource_cache_enabled = value == NULL || strcmp(value, "0") != 0;
		g_resource_cache_configured = true;
	}
	return g_resource_cache_enabled;
}

static bool timing_enabled(void)
{
	if (!g_timing_configured) {
		const char *value = getenv("NS_M18_RAGE128PS_3D_TIMING");
		g_timing_enabled = value != NULL && strcmp(value, "0") != 0;
		g_timing_configured = true;
	}
	return g_timing_enabled;
}

static void metal_resource_report(void)
{
	uint64_t phase_elapsed_ns = 0u;
	for (unsigned phase = 0u; phase < METAL_TIMING_PHASE_COUNT; ++phase)
		phase_elapsed_ns += g_timing_phase_elapsed_ns[phase];
	const uint64_t phase_unattributed_ns =
	    g_timing_handled_elapsed_ns >= phase_elapsed_ns
	        ? g_timing_handled_elapsed_ns - phase_elapsed_ns : 0u;
	fprintf(stderr,
	        "[ATI-HOST-3D-RESOURCE] enabled=%u texture_hits=%llu texture_misses=%llu "
	        "exact_compare_bytes=%llu cached_bytes=%llu "
	        "texture_cache_buffer=%llu/%llu/%llu/%llu/%llu/%llu/%zu "
	        "texture_direct_decode=%llu/%llu/%llu/%llu "
	        "texture_linear_chunks=%llu texture_tiled_chunks=%llu "
	        "texture_snapshot_bytes=%llu depth_tiled_chunks=%llu "
	        "depth_snapshot_bytes=%llu depth_direct_upload=%llu/%llu/%llu "
	        "depth_commit_chunks=%llu "
	        "depth_commit_bytes=%llu staging_reuses=%llu "
	        "staging_grows=%llu capacities=%zu/%zu timing=%u "
	        "timing_calls=%llu timing_elapsed_us=%llu timing_us_per_call=%.3f "
	        "timing_handled_calls=%llu timing_handled_elapsed_us=%llu "
	        "timing_handled_us_per_call=%.3f timing_fallback_calls=%llu "
	        "timing_fallback_elapsed_us=%llu timing_unclassified_calls=%llu "
	        "timing_phase_calls=%llu timing_prepare_elapsed_us=%llu "
	        "timing_upload_elapsed_us=%llu timing_encode_elapsed_us=%llu "
	        "timing_wait_elapsed_us=%llu timing_commit_elapsed_us=%llu "
	        "timing_phase_unattributed_us=%llu timing_batch_calls=%llu "
	        "batch_compat=%llu/%llu/%llu/%llu/%llu/%llu/%llu/%llu/%llu "
	        "batch_union=%llu mixed=%llu/%llu/%llu/%llu/%llu "
	        "mixed_compat=%llu/%llu/%llu/%llu/%llu/%llu "
	        "mixed_reason=%llu/%llu/%llu/%llu/%llu/%llu/%llu/%llu/%llu/"
	        "%llu/%llu/%llu/%llu/%llu/%llu/%llu "
	        "mixed_format_diffs=%llu mixed_texture_bindings=%llu/%llu "
	        "mixed_texture_snapshots=%llu/%llu/%llu/%llu/%llu/%llu/%llu "
	        "mixed_texture_pool=%llu/%llu/%llu/%llu/%llu/%llu/%zu/%zu "
	        "mixed_texture_decode=%llu/%llu/%llu/%llu "
	        "mixed_context=%03x/%u/%08x/%08x "
	        "mixed_context78=%08x/%08x/%08x/%08x "
	        "mixed_context_counts=%llu/%llu/%llu/%llu/%llu/%llu/%llu/%llu/"
	        "%llu/%llu/%llu/%llu mixed_raster=%llu/%llu/%llu/%llu/%u/%08x/%08x "
	        "mixed_texture=%llu/%llu/%llu/%llu/%llu/%u/%08x/%08x "
	        "mixed_clear=%llu/%llu/%llu/%llu/%llu/%llu\n",
	        resource_cache_enabled() ? 1u : 0u,
	        (unsigned long long)g_texture_cache_hits,
	        (unsigned long long)g_texture_cache_misses,
	        (unsigned long long)g_texture_cache_compare_bytes,
	        (unsigned long long)g_texture_cache_raw_size,
	        (unsigned long long)g_texture_cache_buffer_acquires,
	        (unsigned long long)g_texture_cache_allocations,
	        (unsigned long long)g_texture_cache_buffer_reuses,
	        (unsigned long long)g_texture_cache_bypass_allocations,
	        (unsigned long long)g_texture_cache_allocation_failures,
	        (unsigned long long)g_texture_cache_allocation_conservation_failures,
	        g_texture_cache_capacity,
	        (unsigned long long)g_texture_direct_decode_calls,
	        (unsigned long long)g_texture_direct_decode_texels,
	        (unsigned long long)g_texture_direct_decode_bytes,
	        (unsigned long long)g_texture_direct_decode_conservation_failures,
	        (unsigned long long)g_texture_linear_chunks,
	        (unsigned long long)g_texture_tiled_chunks,
	        (unsigned long long)g_texture_snapshot_bytes,
	        (unsigned long long)g_depth_tiled_chunks,
	        (unsigned long long)g_depth_snapshot_bytes,
	        (unsigned long long)g_depth_direct_upload_calls,
	        (unsigned long long)g_depth_direct_upload_bytes,
	        (unsigned long long)g_depth_direct_upload_conservation_failures,
	        (unsigned long long)g_depth_commit_chunks,
	        (unsigned long long)g_depth_commit_bytes,
	        (unsigned long long)g_staging_reuses,
	        (unsigned long long)g_staging_grows,
	        g_surface_capacity, g_depth_capacity,
	        timing_enabled() ? 1u : 0u,
	        (unsigned long long)g_timing_calls,
	        (unsigned long long)(g_timing_elapsed_ns / 1000u),
	        g_timing_calls != 0u
	            ? (double)g_timing_elapsed_ns / 1000.0 / (double)g_timing_calls
	            : 0.0,
	        (unsigned long long)g_timing_handled_calls,
	        (unsigned long long)(g_timing_handled_elapsed_ns / 1000u),
	        g_timing_handled_calls != 0u
	            ? (double)g_timing_handled_elapsed_ns / 1000.0 /
	                  (double)g_timing_handled_calls
	            : 0.0,
	        (unsigned long long)g_timing_fallback_calls,
	        (unsigned long long)(g_timing_fallback_elapsed_ns / 1000u),
	        (unsigned long long)g_timing_unclassified_calls,
	        (unsigned long long)g_timing_phase_calls,
	        (unsigned long long)(g_timing_phase_elapsed_ns[METAL_TIMING_PREPARE] / 1000u),
	        (unsigned long long)(g_timing_phase_elapsed_ns[METAL_TIMING_UPLOAD] / 1000u),
	        (unsigned long long)(g_timing_phase_elapsed_ns[METAL_TIMING_ENCODE] / 1000u),
	        (unsigned long long)(g_timing_phase_elapsed_ns[METAL_TIMING_WAIT] / 1000u),
	        (unsigned long long)(g_timing_phase_elapsed_ns[METAL_TIMING_COMMIT] / 1000u),
	        (unsigned long long)(phase_unattributed_ns / 1000u),
	        (unsigned long long)g_batch_timed,
	        (unsigned long long)g_batch_attempts,
	        (unsigned long long)g_batch_compatible,
	        (unsigned long long)g_batch_incompatible[METAL_BATCH_PREFLIGHT],
	        (unsigned long long)g_batch_incompatible[METAL_BATCH_STORAGE],
	        (unsigned long long)g_batch_incompatible[METAL_BATCH_RASTER],
	        (unsigned long long)g_batch_incompatible[METAL_BATCH_CONTEXT],
	        (unsigned long long)g_batch_incompatible[METAL_BATCH_TEXTURE],
	        (unsigned long long)g_batch_incompatible[METAL_BATCH_BOUNDS],
	        0ull,
	        (unsigned long long)g_batch_union_bounds,
	        (unsigned long long)g_mixed_attempts,
	        (unsigned long long)g_mixed_handled,
	        (unsigned long long)g_mixed_commands,
	        (unsigned long long)g_mixed_clears,
	        (unsigned long long)g_mixed_fallback,
	        (unsigned long long)g_mixed_incompatible[METAL_BATCH_PREFLIGHT],
	        (unsigned long long)g_mixed_incompatible[METAL_BATCH_STORAGE],
	        (unsigned long long)g_mixed_incompatible[METAL_BATCH_RASTER],
	        (unsigned long long)g_mixed_incompatible[METAL_BATCH_CONTEXT],
	        (unsigned long long)g_mixed_incompatible[METAL_BATCH_TEXTURE],
	        (unsigned long long)g_mixed_incompatible[METAL_BATCH_BOUNDS],
	        (unsigned long long)g_mixed_fallback_reasons[0],
	        (unsigned long long)g_mixed_fallback_reasons[1],
	        (unsigned long long)g_mixed_fallback_reasons[2],
	        (unsigned long long)g_mixed_fallback_reasons[3],
	        (unsigned long long)g_mixed_fallback_reasons[4],
	        (unsigned long long)g_mixed_fallback_reasons[5],
	        (unsigned long long)g_mixed_fallback_reasons[6],
	        (unsigned long long)g_mixed_fallback_reasons[7],
	        (unsigned long long)g_mixed_fallback_reasons[8],
	        (unsigned long long)g_mixed_fallback_reasons[9],
	        (unsigned long long)g_mixed_fallback_reasons[10],
	        (unsigned long long)g_mixed_fallback_reasons[11],
	        (unsigned long long)g_mixed_fallback_reasons[12],
	        (unsigned long long)g_mixed_fallback_reasons[13],
	        (unsigned long long)g_mixed_fallback_reasons[14],
	        (unsigned long long)g_mixed_fallback_reasons[15],
	        (unsigned long long)g_mixed_format_diffs,
	        (unsigned long long)g_mixed_texture_binding_unique,
	        (unsigned long long)g_mixed_texture_binding_reused,
	        (unsigned long long)g_mixed_texture_descriptors,
	        (unsigned long long)g_mixed_texture_unique,
	        (unsigned long long)g_mixed_texture_reused,
	        (unsigned long long)g_mixed_texture_linear_chunks,
	        (unsigned long long)g_mixed_texture_tiled_chunks,
	        (unsigned long long)g_mixed_texture_snapshot_bytes,
	        (unsigned long long)g_mixed_texture_snapshot_conservation_failures,
	        (unsigned long long)g_mixed_texture_pool_acquires,
	        (unsigned long long)g_mixed_texture_pool_allocations,
	        (unsigned long long)g_mixed_texture_pool_reuses,
	        (unsigned long long)g_mixed_texture_pool_bypass,
	        (unsigned long long)g_mixed_texture_pool_failures,
	        (unsigned long long)g_mixed_texture_pool_conservation_failures,
	        g_mixed_texture_pool_slots, g_mixed_texture_pool_bytes,
	        (unsigned long long)g_mixed_texture_direct_decode_calls,
	        (unsigned long long)g_mixed_texture_direct_decode_texels,
	        (unsigned long long)g_mixed_texture_direct_decode_bytes,
	        (unsigned long long)
	            g_mixed_texture_direct_decode_conservation_failures,
	        g_mixed_context_mask, g_mixed_context_first_index,
	        g_mixed_context_first_base, g_mixed_context_first_candidate,
	        g_mixed_context_first_base_by_word[ATI_RAGE128_CTX_TEX_CNTL],
	        g_mixed_context_first_candidate_by_word[ATI_RAGE128_CTX_TEX_CNTL],
	        g_mixed_context_first_base_by_word[ATI_RAGE128_CTX_MISC_3D_STATE],
	        g_mixed_context_first_candidate_by_word[ATI_RAGE128_CTX_MISC_3D_STATE],
	        (unsigned long long)g_mixed_context_diffs[0],
	        (unsigned long long)g_mixed_context_diffs[1],
	        (unsigned long long)g_mixed_context_diffs[2],
	        (unsigned long long)g_mixed_context_diffs[3],
	        (unsigned long long)g_mixed_context_diffs[4],
	        (unsigned long long)g_mixed_context_diffs[5],
	        (unsigned long long)g_mixed_context_diffs[6],
	        (unsigned long long)g_mixed_context_diffs[7],
	        (unsigned long long)g_mixed_context_diffs[8],
	        (unsigned long long)g_mixed_context_diffs[9],
	        (unsigned long long)g_mixed_context_diffs[10],
	        (unsigned long long)g_mixed_context_diffs[11],
	        (unsigned long long)g_mixed_raster_mismatch[METAL_MIXED_RASTER_WIDTH],
	        (unsigned long long)g_mixed_raster_mismatch[METAL_MIXED_RASTER_HEIGHT],
	        (unsigned long long)g_mixed_raster_mismatch[METAL_MIXED_RASTER_FORMAT],
	        (unsigned long long)g_mixed_raster_mismatch[METAL_MIXED_RASTER_CONTROL],
	        g_mixed_raster_first_field, g_mixed_raster_first_base,
	        g_mixed_raster_first_candidate,
	        (unsigned long long)g_mixed_texture_mismatch[METAL_MIXED_TEXTURE_CNTL],
	        (unsigned long long)g_mixed_texture_mismatch[METAL_MIXED_TEXTURE_COMBINE],
	        (unsigned long long)g_mixed_texture_mismatch[METAL_MIXED_TEXTURE_SIZE],
	        (unsigned long long)g_mixed_texture_mismatch[METAL_MIXED_TEXTURE_VALID],
	        (unsigned long long)g_mixed_texture_mismatch[METAL_MIXED_TEXTURE_OFFSETS],
	        g_mixed_texture_first_field, g_mixed_texture_first_base,
	        g_mixed_texture_first_candidate,
	        (unsigned long long)g_mixed_clear_mismatch[METAL_MIXED_CLEAR_STORAGE],
	        (unsigned long long)g_mixed_clear_mismatch[METAL_MIXED_CLEAR_TILED],
	        (unsigned long long)g_mixed_clear_mismatch[METAL_MIXED_CLEAR_OFFSET],
	        (unsigned long long)g_mixed_clear_mismatch[METAL_MIXED_CLEAR_PITCH],
	        (unsigned long long)g_mixed_clear_mismatch[METAL_MIXED_CLEAR_RECT],
	        (unsigned long long)g_mixed_clear_mismatch[METAL_MIXED_CLEAR_DEPTH]);
}

static void register_resource_report(void);

class MetalRenderTimer {
public:
	explicit MetalRenderTimer(AtiPM4HostFallbackReason *reason)
	    : enabled_(timing_enabled()), reason_(reason), started_(), last_(),
	      phase_count_(0u), phase_elapsed_ns_()
	{
		if (enabled_) {
			register_resource_report();
			started_ = std::chrono::steady_clock::now();
			last_ = started_;
		}
	}

	void mark(MetalTimingPhase phase)
	{
		if (!enabled_ || (unsigned)phase != phase_count_)
			return;
		const std::chrono::steady_clock::time_point now =
		    std::chrono::steady_clock::now();
		phase_elapsed_ns_[phase_count_] = (uint64_t)
		    std::chrono::duration_cast<std::chrono::nanoseconds>(now - last_).count();
		last_ = now;
		++phase_count_;
	}

	~MetalRenderTimer()
	{
		if (!enabled_)
			return;
		const std::chrono::steady_clock::duration elapsed =
		    std::chrono::steady_clock::now() - started_;
		const uint64_t elapsed_ns = (uint64_t)
		    std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count();
		++g_timing_calls;
		g_timing_elapsed_ns += elapsed_ns;
		if (reason_ == NULL) {
			++g_timing_unclassified_calls;
		} else if (*reason_ == ATI_PM4_HOST_FALLBACK_NONE) {
			++g_timing_handled_calls;
			g_timing_handled_elapsed_ns += elapsed_ns;
			if (phase_count_ == METAL_TIMING_PHASE_COUNT) {
				++g_timing_phase_calls;
				for (unsigned phase = 0u; phase < METAL_TIMING_PHASE_COUNT; ++phase)
					g_timing_phase_elapsed_ns[phase] += phase_elapsed_ns_[phase];
			}
		} else {
			++g_timing_fallback_calls;
			g_timing_fallback_elapsed_ns += elapsed_ns;
		}
	}

private:
	bool enabled_;
	AtiPM4HostFallbackReason *reason_;
	std::chrono::steady_clock::time_point started_;
	std::chrono::steady_clock::time_point last_;
	unsigned phase_count_;
	uint64_t phase_elapsed_ns_[METAL_TIMING_PHASE_COUNT];
};

static void register_resource_report(void)
{
	if (!g_resource_report_registered) {
		g_resource_report_registered = true;
		atexit(metal_resource_report);
	}
}

static id<MTLBuffer> acquire_staging_buffer(id<MTLBuffer> &buffer,
	                                         size_t &capacity, size_t length)
{
	register_resource_report();
	if (!resource_cache_enabled()) {
		++g_staging_grows;
		return ATI_PM4_AUTORELEASE([g_device newBufferWithLength:length
		    options:MTLResourceStorageModeShared]);
	}
	if (buffer != nil && capacity >= length) {
		++g_staging_reuses;
		return buffer;
	}
	/* Grow geometrically because clipped draw extents vary frame to frame. The
	 * command is complete before this buffer can be reused, so spare capacity is
	 * inert; exact-size replacement would turn harmless extent changes into host
	 * allocations on the draw path. */
	size_t replacement_capacity = capacity != 0u ? capacity : length;
	while (replacement_capacity < length) {
		if (replacement_capacity > SIZE_MAX / 2u) {
			replacement_capacity = length;
			break;
		}
		replacement_capacity *= 2u;
	}
	id<MTLBuffer> replacement = [g_device newBufferWithLength:replacement_capacity
	    options:MTLResourceStorageModeShared];
	if (replacement == nil)
		return nil;
	ATI_PM4_RELEASE(buffer);
	buffer = replacement;
	capacity = replacement_capacity;
	++g_staging_grows;
	return buffer;
}

static NSString *const kRasterSource = @R"METAL(
#include <metal_stdlib>
using namespace metal;

struct TriangleParams {
    float x0, y0, x1, y1, x2, y2;
    float z0, z1, z2;
    float rhw0, rhw1, rhw2;
    float s0, s1, s2;
    float t0, t1, t2;
    uint color0, color1, color2;
    int min_x, min_y;
    uint width, height, pitch_pixels;
    uint framebuffer_width, texture_width, texture_height;
    uint staging_origin_x, staging_origin_y;
    uint texture_cntl, misc_3d_state, texture_combine, scale_3d_cntl, z_func;
    uint z_bytes, z_mask;
    uint flags, pixel_bytes;
    uint mip_offsets[11];
    uint mip_widths[11];
    uint mip_heights[11];
    float dsdx, dsdy, dtdx, dtdy, drdx, drdy, lod_bias;
    uint mip_base, texture_filter;
    float f0, f1, f2;
    uint fog_color;
    uint clamp_s, clamp_t, constant_color, fpu_setup;
    uchar fog_table[256];
};

struct DepthClearParams {
    uint x, y, width, height;
    uint staging_origin_x, staging_origin_y, pitch_pixels, z_bytes;
    uint value;
};

static uint channel(uint color, uint shift) { return (color >> shift) & 255u; }

static uint modulate(uint texture, uint fragment_color)
{
    uint out = 0u;
    for (uint shift = 0u; shift < 32u; shift += 8u)
        out |= ((channel(texture, shift) * channel(fragment_color, shift) + 127u) /
                255u) << shift;
    return out;
}

static uint combine_texture(uint combine, uint texture, uint fragment_color,
                            uint constant_color)
{
    if (combine == 0x0418d043u)
        return modulate(texture, fragment_color);
    if (combine == 0x0418d040u) {
        const uint alpha = (channel(texture, 24u) * channel(fragment_color, 24u) +
                            127u) / 255u;
        return (alpha << 24u) | (texture & 0x00ffffffu);
    }
    if (combine == 0x0400d040u)
        return texture;
    if (combine == 0x0000d404u || combine == 0x04189049u) {
        const uint at = channel(texture, 24u);
        uint out = combine == 0x04189049u
            ? (((at * channel(fragment_color, 24u) + 127u) / 255u) << 24u)
            : (fragment_color & 0xff000000u);
        for (uint shift = 0u; shift < 24u; shift += 8u) {
            const uint fc = channel(fragment_color, shift);
            const uint tc = channel(texture, shift);
            out |= ((fc * (255u - at) + tc * at + 127u) / 255u) << shift;
        }
        return out;
    }
    if (combine == 0x0418c105u) {
        const uint alpha = (channel(texture, 24u) * channel(fragment_color, 24u) +
                            127u) / 255u;
        uint out = alpha << 24u;
        for (uint shift = 0u; shift < 24u; shift += 8u) {
            const uint fc = channel(fragment_color, shift);
            const uint cc = channel(constant_color, shift);
            const uint tc = channel(texture, shift);
            out |= ((fc * (255u - tc) + cc * tc + 127u) / 255u) << shift;
        }
        return out;
    }
    if (combine == 0x0418d143u) {
        const uint alpha = (channel(texture, 24u) * channel(fragment_color, 24u) +
                            127u) / 255u;
        const uint rgb = modulate(texture, constant_color) & 0x00ffffffu;
        return (alpha << 24u) | rgb;
    }
    if (combine == 0x1418d143u)
        return modulate(texture, constant_color);
    return fragment_color;
}

static uint resolve_texel_coord(int coord, uint dim, uint clamp_mode)
{
    if (clamp_mode == 2u) {
        if (coord <= 0)
            return 0u;
        if (uint(coord) >= dim)
            return dim - 1u;
        return uint(coord);
    }
    if (clamp_mode == 1u) {
        const int period = int(dim) * 2;
        int m = coord % period;
        if (m < 0)
            m += period;
        return uint(m < int(dim) ? m : (period - 1 - m));
    }
    int w = coord % int(dim);
    if (w < 0)
        w += int(dim);
    return uint(w);
}

static uint lerp_rgba(uint first, uint second, float blend)
{
    blend = clamp(blend, 0.0f, 1.0f);
    uint out = 0u;
    for (uint shift = 0u; shift < 32u; shift += 8u) {
        const float a = float(channel(first, shift));
        const float b = float(channel(second, shift));
        out |= uint(a + (b - a) * blend + 0.5f) << shift;
    }
    return out;
}

static uint sample_bilinear(device const uint *texture,
                            constant TriangleParams &p, uint mip,
                            float u, float v)
{
    const uint width = p.mip_widths[mip];
    const uint height = p.mip_heights[mip];
    const float sx = u * float(width) - 0.5f;
    const float sy = v * float(height) - 0.5f;
    const int x0 = int(floor(sx));
    const int y0 = int(floor(sy));
    const float fx = sx - float(x0);
    const float fy = sy - float(y0);
    uint samples[2][2];
    for (uint dy = 0u; dy < 2u; ++dy) {
        for (uint dx = 0u; dx < 2u; ++dx) {
            const uint x = resolve_texel_coord(x0 + int(dx), width, p.clamp_s);
            const uint y = resolve_texel_coord(y0 + int(dy), height, p.clamp_t);
            samples[dy][dx] = texture[p.mip_offsets[mip] + y * width + x];
        }
    }
    return lerp_rgba(lerp_rgba(samples[0][0], samples[0][1], fx),
                     lerp_rgba(samples[1][0], samples[1][1], fx), fy);
}

/* Clean-room Rage 128 alpha test, unified blend, 1-bit ARGB1555 cutout, and
 * 256-entry fog LUT shaders; scenario leads: codingncaffeine/OpenPowerMac,
 * amcchord/ClassicMac d5ca30c534. */
static bool alpha_compare(uint function, uint alpha, uint ref)
{
    switch (function) {
    case 1u: return alpha < ref;
    case 2u: return alpha <= ref;
    case 3u: return alpha == ref;
    case 4u: return alpha >= ref;
    case 5u: return alpha > ref;
    case 6u: return alpha != ref;
    case 7u: return true;
    default: return false;
    }
}

static uint blend_factor_value(uint factor, uint s, uint d, uint sa, uint da,
                               bool is_alpha)
{
    switch (factor) {
    case 0u: return 0u;
    case 1u: return 255u;
    case 2u: return s;
    case 3u: return 255u - s;
    case 4u: return sa;
    case 5u: return 255u - sa;
    case 6u: return da;
    case 7u: return 255u - da;
    case 8u: return d;
    case 9u: return 255u - d;
    case 10u:
        if (is_alpha)
            return 255u;
        return sa < (255u - da) ? sa : (255u - da);
    default: return 0u;
    }
}

static uint blend_pixel(uint state, uint source, uint destination)
{
    const uint src_factor = (state >> 16u) & 0x0fu;
    const uint dst_factor = (state >> 20u) & 0x0fu;
    const uint sa = channel(source, 24u);
    const uint da = channel(destination, 24u);
    uint out = 0u;
    for (uint shift = 0u; shift < 32u; shift += 8u) {
        const uint s = channel(source, shift);
        const uint d = channel(destination, shift);
        const bool is_alpha = shift == 24u;
        const uint sf = blend_factor_value(src_factor, s, d, sa, da, is_alpha);
        const uint df = blend_factor_value(dst_factor, s, d, sa, da, is_alpha);
        const uint value = min(255u, (s * sf + d * df) / 255u);
        out |= value << shift;
    }
    return out;
}

static bool depth_compare(uint function, uint source, uint stored)
{
    switch (function) {
    case 1u: return source < stored;
    case 2u: return source <= stored;
    case 3u: return source == stored;
    case 4u: return source >= stored;
    case 5u: return source > stored;
    case 6u: return source != stored;
    case 7u: return true;
    default: return false;
    }
}

static float lookup_fog_table(constant TriangleParams &p, float z)
{
    const float clamped = clamp(z, 0.0f, 1.0f);
    const float pos = clamped * 255.0f;
    const uint idx0 = uint(pos);
    const uint idx1 = idx0 < 255u ? idx0 + 1u : 255u;
    const float frac = pos - float(idx0);
    const float v0 = float(p.fog_table[idx0]);
    const float v1 = float(p.fog_table[idx1]);
    return (v0 + (v1 - v0) * frac) / 255.0f;
}

/* Rage 128 per-vertex fog (TEX_CNTL bit 7 = 0x80, FOG_COLOR_C = 0x00RRGGBB).
 * Scenario leads: Cronocide (3402b69947), RandoOnSteam, Alexei Svitkine (asvitkine),
 * and Sierra Burkhart (sierra760, PocketShaver); clean-room implementation verified
 * against Mac OS 9.2.2 QuickDraw 3D RAVE Apple Software Rasterizer pixel captures. */
static uint apply_fog(uint color, uint fog_color, float fog_factor)
{
    const float f = clamp(fog_factor, 0.0f, 1.0f);
    uint out = color & 0xff000000u;
    for (uint shift = 0u; shift < 24u; shift += 8u) {
        const float cv = float((color >> shift) & 0xffu);
        const float fv = float((fog_color >> shift) & 0xffu);
        const uint mixed = uint(clamp(fv + (cv - fv) * f, 0.0f, 255.0f) + 0.5f);
        out |= mixed << shift;
    }
    return out;
}

static float canonical_edge(float ax, float ay, float bx, float by,
                            float sx, float sy)
{
    if (ay < by || (ay == by && ax <= bx))
        return (bx - ax) * (sy - ay) - (by - ay) * (sx - ax);
    return -((ax - bx) * (sy - by) - (ay - by) * (sx - bx));
}

kernel void rage128_untextured_triangle(
    device uchar *surface [[buffer(0)]],
    constant TriangleParams &p [[buffer(1)]],
    device uchar *depth [[buffer(2)]],
    device const uint *texture [[buffer(3)]],
    uint2 gid [[thread_position_in_grid]])
{
    if (gid.x >= p.width || gid.y >= p.height)
        return;
    const int px = p.min_x + int(gid.x);
    const int py = p.min_y + int(gid.y);
    const float sample_x = float(px) + 0.5f;
    const float sample_y = float(py) + 0.5f;
    const float w0 = canonical_edge(p.x1, p.y1, p.x2, p.y2, sample_x, sample_y);
    const float w1 = canonical_edge(p.x2, p.y2, p.x0, p.y0, sample_x, sample_y);
    const float w2 = canonical_edge(p.x0, p.y0, p.x1, p.y1, sample_x, sample_y);
    if (!((w0 >= 0.0f && w1 >= 0.0f && w2 >= 0.0f) ||
          (w0 <= 0.0f && w1 <= 0.0f && w2 <= 0.0f)))
        return;
    const float area = (p.x1 - p.x0) * (p.y2 - p.y0) -
                       (p.y1 - p.y0) * (p.x2 - p.x0);
    if (area == 0.0f)
        return;
    if (area > 0.0f && (p.fpu_setup & 0x60u) == 0u)
        return;
    if (area < 0.0f && (p.fpu_setup & 0x6000u) == 0u)
        return;
    const float inv_area = 1.0f / area;
    const float l0 = w0 * inv_area;
    const float l1 = w1 * inv_area;
    const float l2 = w2 * inv_area;

    const uint linear_pixel =
        (uint(py) - p.staging_origin_y) * p.framebuffer_width +
        (uint(px) - p.staging_origin_x);
    float z = 0.0f;
    uint fragment_z = 0u;
    bool write_depth = false;
    if ((p.flags & (2u | 256u)) != 0u) {
        z = l0 * p.z0 + l1 * p.z1 + l2 * p.z2;
        if (!isfinite(z))
            return;
    }
    if ((p.flags & 2u) != 0u) {
        fragment_z = z <= 0.0f ? 0u :
            (z >= 1.0f ? p.z_mask : uint(z * float(p.z_mask)));
        if ((p.flags & 4u) != 0u) {
            const uint zb = linear_pixel * p.z_bytes;
            uint stored_z = 0u;
            if (p.z_bytes == 4u) {
                stored_z = ((uint(depth[zb + 0u]) << 24u) |
                            (uint(depth[zb + 1u]) << 16u) |
                            (uint(depth[zb + 2u]) << 8u) |
                            uint(depth[zb + 3u])) & p.z_mask;
            } else {
                stored_z = (uint(depth[zb + 0u]) |
                            (uint(depth[zb + 1u]) << 8u)) & p.z_mask;
            }
            if (!depth_compare(p.z_func, fragment_z, stored_z))
                return;
        }
        write_depth = (p.flags & 8u) != 0u;
    }
    const uint color_mode = (p.fpu_setup >> 2u) & 3u;
    uint r, g, b, a;
    if (color_mode == 3u) {
        r = uint(clamp(l0 * float(channel(p.color0, 16u)) +
                       l1 * float(channel(p.color1, 16u)) +
                       l2 * float(channel(p.color2, 16u)), 0.0f, 255.0f) + 0.5f);
        g = uint(clamp(l0 * float(channel(p.color0, 8u)) +
                       l1 * float(channel(p.color1, 8u)) +
                       l2 * float(channel(p.color2, 8u)), 0.0f, 255.0f) + 0.5f);
        b = uint(clamp(l0 * float(channel(p.color0, 0u)) +
                       l1 * float(channel(p.color1, 0u)) +
                       l2 * float(channel(p.color2, 0u)), 0.0f, 255.0f) + 0.5f);
    } else {
        const uint flat_c = color_mode == 1u ? p.color1
                          : (color_mode == 2u ? p.color2 : p.color0);
        r = channel(flat_c, 16u);
        g = channel(flat_c, 8u);
        b = channel(flat_c, 0u);
    }
    if ((p.fpu_setup & 0x100u) != 0u) {
        a = uint(clamp(l0 * float(channel(p.color0, 24u)) +
                       l1 * float(channel(p.color1, 24u)) +
                       l2 * float(channel(p.color2, 24u)), 0.0f, 255.0f) + 0.5f);
    } else {
        const uint flat_a = color_mode == 1u ? p.color1
                          : (color_mode == 2u ? p.color2 : p.color0);
        a = channel(flat_a, 24u);
    }
    uint color = (a << 24u) | (r << 16u) | (g << 8u) | b;
    if ((p.flags & 1u) != 0u) {
        const float rhw = l0 * p.rhw0 + l1 * p.rhw1 + l2 * p.rhw2;
        const float supplied_s = l0 * p.s0 + l1 * p.s1 + l2 * p.s2;
        const float supplied_t = l0 * p.t0 + l1 * p.t1 + l2 * p.t2;
        if (!isfinite(rhw) || !isfinite(supplied_s) || !isfinite(supplied_t) ||
            !(rhw > 0.0f) || !(rhw < 1048576.0f))
            return;
        const float u = supplied_s / rhw;
        const float v = supplied_t / rhw;
        if (!isfinite(u) || !isfinite(v) || fabs(u) >= 1048576.0f ||
            fabs(v) >= 1048576.0f)
            return;
        uint texture_color = 0u;
        if (p.texture_filter == 0u) {
            const uint tx = resolve_texel_coord(
                int(floor(u * float(p.texture_width))), p.texture_width, p.clamp_s);
            const uint ty = resolve_texel_coord(
                int(floor(v * float(p.texture_height))), p.texture_height, p.clamp_t);
            texture_color = texture[ty * p.texture_width + tx];
        } else if (p.texture_filter == 1u || p.texture_filter == 2u) {
            texture_color = sample_bilinear(texture, p, p.mip_base, u, v);
        } else {
            float dudx = p.dsdx;
            float dudy = p.dsdy;
            float dvdx = p.dtdx;
            float dvdy = p.dtdy;
            const float rr = rhw * rhw;
            if (!(rr > 0.000000000001f))
                return;
            dudx = (p.dsdx * rhw - supplied_s * p.drdx) / rr;
            dudy = (p.dsdy * rhw - supplied_s * p.drdy) / rr;
            dvdx = (p.dtdx * rhw - supplied_t * p.drdx) / rr;
            dvdy = (p.dtdy * rhw - supplied_t * p.drdy) / rr;
            const float rho_x = sqrt((dudx * float(p.texture_width)) *
                                     (dudx * float(p.texture_width)) +
                                     (dvdx * float(p.texture_height)) *
                                     (dvdx * float(p.texture_height)));
            const float rho_y = sqrt((dudy * float(p.texture_width)) *
                                     (dudy * float(p.texture_width)) +
                                     (dvdy * float(p.texture_height)) *
                                     (dvdy * float(p.texture_height)));
            const float lambda = log2(max(max(rho_x, rho_y), 0.00000001f)) +
                                 p.lod_bias;
            if (!isfinite(lambda))
                return;
            const float clamped = clamp(lambda, 0.0f, float(p.mip_base));
            const uint first_level = uint(clamped);
            const uint second_level = lambda > 0.0f && first_level < p.mip_base
                ? first_level + 1u : first_level;
            const uint first = sample_bilinear(
                texture, p, p.mip_base - first_level, u, v);
            const uint second = sample_bilinear(
                texture, p, p.mip_base - second_level, u, v);
            texture_color = lambda <= 0.0f ? first :
                lerp_rgba(first, second, clamped - float(first_level));
        }
        if ((p.flags & 64u) != 0u && channel(texture_color, 24u) == 0u)
            return;
        if ((p.scale_3d_cntl & 0x40000000u) == 0u)
            texture_color |= 0xff000000u;
        color = combine_texture(p.texture_combine, texture_color, color,
                                p.constant_color);
    }
    if ((p.flags & 32u) != 0u) {
        const float fog_factor = (p.flags & 256u) != 0u
            ? lookup_fog_table(p, z)
            : (l0 * p.f0 + l1 * p.f1 + l2 * p.f2);
        if (!isfinite(fog_factor))
            return;
        color = apply_fog(color, p.fog_color, fog_factor);
    }
    if ((p.flags & 128u) != 0u &&
        !alpha_compare((p.misc_3d_state >> 24u) & 7u,
                       channel(color, 24u), p.misc_3d_state & 0xffu))
        return;
    const uint byte_offset = linear_pixel * p.pixel_bytes;
    if ((p.flags & 16u) != 0u) {
        uint destination = 0u;
        if (p.pixel_bytes == 4u) {
            destination = (uint(surface[byte_offset + 0u]) << 24u) |
                (uint(surface[byte_offset + 1u]) << 16u) |
                (uint(surface[byte_offset + 2u]) << 8u) |
                uint(surface[byte_offset + 3u]);
        } else {
            const uint old = (uint(surface[byte_offset]) << 8u) |
                uint(surface[byte_offset + 1u]);
            destination = ((old & 0x8000u) != 0u ? 0xff000000u : 0u) |
                (((old >> 10u) & 31u) * 255u / 31u << 16u) |
                (((old >> 5u) & 31u) * 255u / 31u << 8u) |
                ((old & 31u) * 255u / 31u);
        }
        color = blend_pixel(p.misc_3d_state & 0x00ff3000u,
                            color, destination);
    }
    if (write_depth) {
        const uint zb = linear_pixel * p.z_bytes;
        if (p.z_bytes == 4u) {
            depth[zb + 0u] = uchar(fragment_z >> 24u);
            depth[zb + 1u] = uchar(fragment_z >> 16u);
            depth[zb + 2u] = uchar(fragment_z >> 8u);
            depth[zb + 3u] = uchar(fragment_z);
        } else {
            depth[zb + 0u] = uchar(fragment_z);
            depth[zb + 1u] = uchar(fragment_z >> 8u);
        }
    }
    if (p.pixel_bytes == 4u) {
        surface[byte_offset + 0u] = 0u;
        surface[byte_offset + 1u] = uchar(color >> 16u);
        surface[byte_offset + 2u] = uchar(color >> 8u);
        surface[byte_offset + 3u] = uchar(color);
    } else {
        const uint packed = ((channel(color, 16u) >> 3u) << 10u) |
            ((channel(color, 8u) >> 3u) << 5u) |
            (channel(color, 0u) >> 3u);
        surface[byte_offset + 0u] = uchar(packed >> 8u);
        surface[byte_offset + 1u] = uchar(packed);
    }
}

kernel void rage128_depth_clear(
    device uchar *depth [[buffer(0)]],
    constant DepthClearParams &p [[buffer(1)]],
    uint2 gid [[thread_position_in_grid]])
{
    if (gid.x >= p.width || gid.y >= p.height)
        return;
    const uint px = p.x + gid.x;
    const uint py = p.y + gid.y;
    const uint linear_pixel =
        (py - p.staging_origin_y) * p.pitch_pixels +
        (px - p.staging_origin_x);
    const uint zb = linear_pixel * p.z_bytes;
    if (p.z_bytes == 4u) {
        depth[zb + 0u] = uchar(p.value >> 24u);
        depth[zb + 1u] = uchar(p.value >> 16u);
        depth[zb + 2u] = uchar(p.value >> 8u);
        depth[zb + 3u] = uchar(p.value);
    } else {
        depth[zb + 0u] = uchar(p.value);
        depth[zb + 1u] = uchar(p.value >> 8u);
    }
}
)METAL";

static void initialize_metal(void)
{
	if (g_initialized)
		return;
	g_initialized = true;
	@autoreleasepool {
		g_device = MTLCreateSystemDefaultDevice();
		if (g_device == nil)
			return;
		g_queue = [g_device newCommandQueue];
		if (g_queue == nil)
			return;
		NSError *error = nil;
		MTLCompileOptions *options = ATI_PM4_AUTORELEASE(
		    [[MTLCompileOptions alloc] init]);
		/* The CPU rasterizer is the byte-level oracle. Metal's default fast math
		 * may fuse barycentric interpolation and move a 16-bit depth result by one
		 * LSB, so preserve the source operation boundaries used by that oracle. */
#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 150000
		if (@available(macOS 15.0, *)) {
			options.mathMode = MTLMathModeSafe;
		} else
#endif
		{
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
			/* fastMathEnabled is the same contract on pre-macOS 15 Metal. */
			options.fastMathEnabled = NO;
#pragma clang diagnostic pop
		}
		id<MTLLibrary> library = ATI_PM4_AUTORELEASE(
		    [g_device newLibraryWithSource:kRasterSource options:options error:&error]);
		if (library == nil) {
			fprintf(stderr, "[ATI-HOST-3D] Metal shader unavailable: %s\n",
			        error != nil ? [[error localizedDescription] UTF8String] : "unknown error");
			return;
		}
		id<MTLFunction> function = ATI_PM4_AUTORELEASE(
		    [library newFunctionWithName:@"rage128_untextured_triangle"]);
		if (function == nil)
			return;
		g_pipeline = [g_device newComputePipelineStateWithFunction:function error:&error];
		if (g_pipeline == nil) {
			fprintf(stderr, "[ATI-HOST-3D] Metal pipeline unavailable: %s\n",
			        error != nil ? [[error localizedDescription] UTF8String] : "unknown error");
			return;
		}
		id<MTLFunction> clear_function = ATI_PM4_AUTORELEASE(
		    [library newFunctionWithName:@"rage128_depth_clear"]);
		if (clear_function == nil)
			return;
		g_depth_clear_pipeline = [g_device
		    newComputePipelineStateWithFunction:clear_function error:&error];
		if (g_depth_clear_pipeline == nil) {
			fprintf(stderr, "[ATI-HOST-3D] Metal clear pipeline unavailable: %s\n",
			        error != nil ? [[error localizedDescription] UTF8String] : "unknown error");
			return;
		}
		g_available = true;
	}
}

static float word_float(uint32_t word)
{
	float value;
	memcpy(&value, &word, sizeof(value));
	return value;
}

struct MetalVertexPreflight {
	int32_t staging_left, staging_top, staging_right, staging_bottom;
	bool all_culled;
};

struct MetalResourcePreflight {
	uint32_t texture_width, texture_height;
	uint32_t texture_cntl, misc_3d_state, z_func;
	uint32_t z_offset, z_pitch_pixels, z_bytes, z_mask;
	bool z_test_enabled, z_write_enabled, z_tiled, texture_trilinear, texture_bilinear;
	uint32_t mip_base;
	uint32_t mip_offsets[ATI_RAGE128_TEXTURE_PAIR_MIPS];
	uint32_t mip_widths[ATI_RAGE128_TEXTURE_PAIR_MIPS];
	uint32_t mip_heights[ATI_RAGE128_TEXTURE_PAIR_MIPS];
	uint32_t tex_format, texel_bytes;
	size_t raw_texture_size;
};

struct MetalRenderPreflight {
	uint32_t vc_format, dwords_per_vertex, vertex_count;
	bool full_texture_state, tex_enabled;
	uint32_t pixel_bytes, dst_pitch_pixels;
	uint32_t render_width, render_height;
	size_t dst_byte_offset, destination_surface_size;
	uint32_t sc_top_left, sc_bottom_right;
	MetalVertexPreflight vertex;
	uint32_t staging_width, staging_height;
	size_t staging_surface_size;
	MetalResourcePreflight resource;
};

static bool preflight_vertices(const AtiPM4HostRenderRequest *request,
	uint32_t vc_format, uint32_t dwords_per_vertex, bool full_texture_state,
	uint32_t render_width, uint32_t render_height,
	uint32_t sc_top_left, uint32_t sc_bottom_right,
	MetalVertexPreflight *preflight)
{
	const uint32_t vertex_count =
	    request->vertex_word_count / dwords_per_vertex;
	preflight->staging_left = INT32_MAX;
	preflight->staging_top = INT32_MAX;
	preflight->staging_right = -1;
	preflight->staging_bottom = -1;
	preflight->all_culled = false;
	bool clipped_any = false;
	/* Preserve the established fallback classification: an entirely clipped draw
	 * is SCISSOR even if fields that the old encoder never reached are malformed. */
	for (uint32_t i = 0u; i + 2u < vertex_count; i += 3u) {
		float x[3], y[3];
		for (uint32_t j = 0u; j < 3u; ++j) {
			const uint32_t *words = request->vertex_words +
			    (i + j) * dwords_per_vertex;
			x[j] = word_float(words[0]);
			y[j] = word_float(words[1]);
			if (!isfinite(x[j]) || !isfinite(y[j]))
				return false;
		}
		const float area = (x[1] - x[0]) * (y[2] - y[0]) -
		                   (y[1] - y[0]) * (x[2] - x[0]);
		if (!isfinite(area))
			return false;
		if (AtiRage128TriangleCulled(request->fpu_setup, area))
			continue;
		int32_t left, right, top, bottom;
		if (!AtiRage128ClipTriangleScissor(
		        fminf(x[0], fminf(x[1], x[2])),
		        fmaxf(x[0], fmaxf(x[1], x[2])),
		        fminf(y[0], fminf(y[1], y[2])),
		        fmaxf(y[0], fmaxf(y[1], y[2])),
		        render_width, render_height,
		        sc_top_left, sc_bottom_right, &left, &right, &top, &bottom)) {
			clipped_any = true;
			continue;
		}
		if (left < preflight->staging_left) preflight->staging_left = left;
		if (right > preflight->staging_right) preflight->staging_right = right;
		if (top < preflight->staging_top) preflight->staging_top = top;
		if (bottom > preflight->staging_bottom) preflight->staging_bottom = bottom;
	}
	if (preflight->staging_right < preflight->staging_left ||
	    preflight->staging_bottom < preflight->staging_top) {
		preflight->all_culled = !clipped_any;
		if (clipped_any)
			return true;
	}

	for (uint32_t i = 0u; i + 2u < vertex_count; i += 3u) {
		float x[3], y[3], u[3], v[3], rhw[3];
		for (uint32_t j = 0u; j < 3u; ++j) {
			const uint32_t *words = request->vertex_words +
			    (i + j) * dwords_per_vertex;
			x[j] = word_float(words[0]);
			y[j] = word_float(words[1]);
			const float z = word_float(words[2]);
			float f_val = 1.0f;
			float components[4];
			const float *component_ptr = NULL;
			uint32_t component_count = 0u;
			if (vc_format == ATI_RAGE128_681_VC_FORMAT_BGR_ALPHA_ST) {
				rhw[j] = word_float(words[3]);
				for (unsigned component = 0u; component < 4u; ++component)
					components[component] = word_float(words[4u + component]);
				u[j] = word_float(words[8]);
				v[j] = word_float(words[9]);
				component_ptr = components;
				component_count = 4u;
			} else if (vc_format == ATI_RAGE128_681_VC_FORMAT_BGR_ALPHA_FOG_ST) {
				rhw[j] = word_float(words[3]);
				for (unsigned component = 0u; component < 4u; ++component)
					components[component] = word_float(words[4u + component]);
				f_val = word_float(words[8]);
				u[j] = word_float(words[9]);
				v[j] = word_float(words[10]);
				component_ptr = components;
				component_count = 4u;
			} else if (vc_format == ATI_RAGE128_681_VC_FORMAT_BGR_ALPHA_FOG) {
				rhw[j] = 1.0f;
				for (unsigned component = 0u; component < 4u; ++component)
					components[component] = word_float(words[3u + component]);
				f_val = word_float(words[7]);
				u[j] = 0.0f;
				v[j] = 0.0f;
				component_ptr = components;
				component_count = 4u;
			} else if (vc_format == ATI_RAGE128_681_VC_FORMAT_BGR_ALPHA) {
				rhw[j] = 1.0f;
				for (unsigned component = 0u; component < 4u; ++component)
					components[component] = word_float(words[3u + component]);
				u[j] = 0.0f;
				v[j] = 0.0f;
				component_ptr = components;
				component_count = 4u;
			} else {
				rhw[j] = word_float(words[3]);
				u[j] = word_float(words[5]);
				v[j] = word_float(words[6]);
			}
			if (AtiRage128Vertex3DRejectMask(x[j], y[j], z, rhw[j],
			        u[j], v[j], component_ptr, component_count) != 0u ||
			    !AtiRage128FloatFinite(f_val))
				return false;
			if (full_texture_state &&
			    (!(rhw[j] > 0.0f) || !(rhw[j] < 1048576.0f) ||
			     !(u[j] / rhw[j] > -1048576.0f) ||
			     !(u[j] / rhw[j] < 1048576.0f) ||
			     !(v[j] / rhw[j] > -1048576.0f) ||
			     !(v[j] / rhw[j] < 1048576.0f)))
				return false;
		}
		const float area = (x[1] - x[0]) * (y[2] - y[0]) -
		                   (y[1] - y[0]) * (x[2] - x[0]);
		if (!isfinite(area))
			return false;
		if (AtiRage128TriangleCulled(request->fpu_setup, area))
			continue;
		const float inv_area = 1.0f / area;
		const float dl0dx = -(y[2] - y[1]) * inv_area;
		const float dl1dx = -(y[0] - y[2]) * inv_area;
		const float dl2dx = -(y[1] - y[0]) * inv_area;
		const float dl0dy = (x[2] - x[1]) * inv_area;
		const float dl1dy = (x[0] - x[2]) * inv_area;
		const float dl2dy = (x[1] - x[0]) * inv_area;
		if (!isfinite(inv_area) ||
		    !isfinite(dl0dx * u[0] + dl1dx * u[1] + dl2dx * u[2]) ||
		    !isfinite(dl0dy * u[0] + dl1dy * u[1] + dl2dy * u[2]) ||
		    !isfinite(dl0dx * v[0] + dl1dx * v[1] + dl2dx * v[2]) ||
		    !isfinite(dl0dy * v[0] + dl1dy * v[1] + dl2dy * v[2]) ||
		    !isfinite(dl0dx * rhw[0] + dl1dx * rhw[1] + dl2dx * rhw[2]) ||
		    !isfinite(dl0dy * rhw[0] + dl1dy * rhw[1] + dl2dy * rhw[2]))
			return false;
	}
	return true;
}

static bool preflight_resource_ranges(const AtiPM4HostRenderRequest *request,
	bool full_texture_state, uint32_t render_width, uint32_t render_height,
	int32_t staging_left, int32_t staging_top,
	int32_t staging_right, int32_t staging_bottom, size_t dst_byte_offset,
	size_t destination_surface_size, MetalResourcePreflight *preflight)
{
	MetalResourcePreflight empty = {};
	*preflight = empty;
	preflight->texture_width = 1u;
	preflight->texture_height = 1u;
	if (!AtiRage128Scale3DStateSupported(request->scale_3d_cntl))
		return false;
	preflight->texture_cntl = request->context[ATI_RAGE128_CTX_TEX_CNTL];
	preflight->misc_3d_state = request->context[ATI_RAGE128_CTX_MISC_3D_STATE];
	if (!AtiRage128BlendStateSupported(preflight->texture_cntl,
	        preflight->misc_3d_state))
		return false;
	/* Fail closed when hardware fog LUT is active without a valid 256-entry
	 * FOG_TABLE snapshot instead of falling back to linear fog vertex values. */
	if ((preflight->texture_cntl & ATI_RAGE128_TEX_CNTL_FOG_EN) != 0u &&
	    (preflight->misc_3d_state & ATI_RAGE128_MISC_FOG_TABLE) != 0u &&
	    (!request->fog_table_valid || request->fog_table == NULL))
		return false;
	if (!full_texture_state)
		return true;

	preflight->z_test_enabled = (preflight->texture_cntl & 1u) != 0u;
	preflight->z_write_enabled = (preflight->texture_cntl & 2u) != 0u;
	const bool tex_enabled =
	    (preflight->texture_cntl & ATI_RAGE128_TEX_CNTL_TEXTURE_EN) != 0u;
	const uint32_t z_pitch_reg = request->context[ATI_RAGE128_CTX_Z_PITCH];
	const uint32_t z_sten_cntl = request->context[ATI_RAGE128_CTX_Z_STEN_CNTL];
	preflight->z_offset = request->context[ATI_RAGE128_CTX_Z_OFFSET];
	preflight->z_pitch_pixels = (z_pitch_reg & 0xffffu) * 8u;
	preflight->z_tiled = (z_pitch_reg & 0x00010000u) != 0u;
	const uint32_t sc_tl = request->context[ATI_RAGE128_CTX_SC_TOP_LEFT];
	const uint32_t sc_br = request->context[ATI_RAGE128_CTX_SC_BOTTOM_RIGHT];
	const uint32_t z_sc_left = sc_tl & 0x3fffu;
	const uint32_t z_sc_top = (sc_tl >> 16u) & 0x3fffu;
	const uint32_t z_sc_right = sc_br & 0x3fffu;
	const uint32_t z_sc_bottom = (sc_br >> 16u) & 0x3fffu;
	if ((!preflight->z_test_enabled && !preflight->z_write_enabled) ||
	    !AtiRage128DecodeZState(z_sten_cntl, &preflight->z_func, NULL,
	        &preflight->z_bytes, &preflight->z_mask) ||
	    !AtiRage128ZSurfaceFitsScissor(preflight->z_offset,
	        preflight->z_pitch_pixels, preflight->z_bytes, preflight->z_tiled,
	        z_sc_left, z_sc_top, z_sc_right, z_sc_bottom,
	        request->vram_size))
		return false;

	uint64_t texture_min = UINT64_MAX, texture_max = 0u;
	if (tex_enabled) {
		const int filter_mode = AtiRage128TexFilterDecode(request->prim_tex_cntl);
		preflight->tex_format = (request->prim_tex_cntl >> 16u) & 0xfu;
		preflight->texel_bytes =
		    preflight->tex_format == 3u || preflight->tex_format == 4u ? 2u :
		    preflight->tex_format == 6u ? 4u : 0u;
		preflight->texture_trilinear = filter_mode == 2;
		preflight->texture_bilinear = filter_mode == 1;
		AtiRage128LargestMipSelection largest_mip = {};
		if (request->tex_offsets == NULL ||
		    filter_mode < 0 ||
		    !AtiRage128TexAddressModeSupported(request->prim_tex_cntl) ||
		    preflight->texel_bytes == 0u ||
		    (request->prim_tex_cntl & (1u << 14u)) != 0u ||
		    !AtiRage128CombineSupported(request->prim_tex_combine) ||
		    !AtiRage128SelectLargestMip(request->tex_size_pitch,
		        request->tex_offset_valid, &largest_mip) ||
		    (request->tex_offsets[largest_mip.index] >> 30u) == 1u)
			return false;

		preflight->texture_width = largest_mip.width;
		preflight->texture_height = largest_mip.height;
		const uint32_t pitch_exp = request->tex_size_pitch & 0x0fu;
		const uint32_t largest_exp = (request->tex_size_pitch >> 4u) & 0x0fu;
		const uint32_t height_exp = (request->tex_size_pitch >> 8u) & 0x0fu;
		const uint32_t min_exp = (request->tex_size_pitch >> 12u) & 0x0fu;
		preflight->mip_base = largest_exp - min_exp;
		const uint32_t last_level = preflight->texture_trilinear
		    ? preflight->mip_base : 0u;
		for (uint32_t level = 0u; level <= last_level; ++level) {
			const uint32_t index = preflight->mip_base - level;
			if ((request->tex_offset_valid & (1u << index)) == 0u ||
			    (request->tex_offsets[index] >> 30u) == 1u)
				return false;
			const uint32_t width = 1u << (pitch_exp > level
			    ? pitch_exp - level : 0u);
			const uint32_t height = 1u << (height_exp > level
			    ? height_exp - level : 0u);
			preflight->mip_offsets[index] =
			    (uint32_t)(preflight->raw_texture_size / preflight->texel_bytes);
			preflight->mip_widths[index] = width;
			preflight->mip_heights[index] = height;
			preflight->raw_texture_size +=
			    (size_t)width * height * preflight->texel_bytes;
			const uint32_t encoded_offset = request->tex_offsets[index];
			const uint32_t mode = encoded_offset >> 30u;
			const uint64_t base = encoded_offset & 0x03ffffffu;
			const uint32_t row_bytes = width * preflight->texel_bytes;
			for (uint32_t y = 0u; y < height; ++y) {
				for (uint32_t x_bytes = 0u; x_bytes < row_bytes;) {
					const uint32_t chunk = mode == 0u ? row_bytes :
					    std::min(64u - (x_bytes % 64u), row_bytes - x_bytes);
					const uint64_t relative = mode == 0u
					    ? (uint64_t)y * row_bytes + x_bytes
					    : AtiRage128TiledByteOffset(row_bytes, x_bytes, y);
					if (UINT64_MAX - base < relative)
						return false;
					const uint64_t address = base + relative;
					if (address > request->vram_size ||
					    chunk > request->vram_size - address)
						return false;
					if (address < texture_min) texture_min = address;
					if (address + chunk > texture_max) texture_max = address + chunk;
					x_bytes += chunk;
				}
			}
		}
	}

	uint64_t depth_min = UINT64_MAX, depth_max = 0u;
	const uint32_t z_bytes = preflight->z_bytes;
	const uint32_t z_pitch_bytes = preflight->z_pitch_pixels * z_bytes;
	const uint32_t row_begin = (uint32_t)staging_left * z_bytes;
	const uint32_t row_end = ((uint32_t)staging_right + 1u) * z_bytes;
	const uint32_t row_bytes = row_end - row_begin;
	for (int32_t y = staging_top; y <= staging_bottom; ++y) {
		if (!preflight->z_tiled) {
			const uint64_t relative =
			    (uint64_t)(uint32_t)y * z_pitch_bytes + row_begin;
			if ((uint64_t)preflight->z_offset > request->vram_size ||
			    relative > request->vram_size - preflight->z_offset ||
			    row_bytes > request->vram_size - preflight->z_offset - relative)
				return false;
			const uint64_t address = (uint64_t)preflight->z_offset + relative;
			if (address < depth_min) depth_min = address;
			if (address + row_bytes > depth_max) depth_max = address + row_bytes;
			continue;
		}
		for (uint32_t x_bytes = row_begin; x_bytes < row_end;) {
			const uint32_t chunk =
			    std::min(64u - (x_bytes % 64u), row_end - x_bytes);
			const uint64_t relative = AtiRage128TiledByteOffset(
			    z_pitch_bytes, x_bytes, (uint32_t)y);
			if ((uint64_t)preflight->z_offset > request->vram_size ||
			    relative > request->vram_size - preflight->z_offset ||
			    chunk > request->vram_size - preflight->z_offset - relative)
				return false;
			const uint64_t address = (uint64_t)preflight->z_offset + relative;
			if (address < depth_min) depth_min = address;
			if (address + chunk > depth_max) depth_max = address + chunk;
			x_bytes += chunk;
		}
	}
	const uint64_t color_begin = dst_byte_offset;
	const uint64_t color_end = dst_byte_offset + destination_surface_size;
	auto overlaps = [](uint64_t a_begin, uint64_t a_end,
	                   uint64_t b_begin, uint64_t b_end) {
		return a_begin < b_end && b_begin < a_end;
	};
	/* Separate staging gives atomic fallback, but aliased guest surfaces require
	 * ordered read-after-write visibility. Reject that unmeasured family before
	 * scratch changes rather than silently changing triangle ordering. */
	return (!tex_enabled ||
	        (!overlaps(texture_min, texture_max, color_begin, color_end) &&
	         !overlaps(texture_min, texture_max, depth_min, depth_max))) &&
	       !overlaps(depth_min, depth_max, color_begin, color_end);
}

static AtiPM4HostFallbackReason preflight_render(
	AtiPM4HostBackend backend, const AtiPM4HostRenderRequest *request,
	MetalRenderPreflight *preflight)
{
	MetalRenderPreflight empty = {};
	*preflight = empty;
	if (backend != ATI_PM4_HOST_BACKEND_AUTO &&
	    backend != ATI_PM4_HOST_BACKEND_METAL)
		return ATI_PM4_HOST_FALLBACK_BACKEND;
	if (request == NULL)
		return ATI_PM4_HOST_FALLBACK_INPUT;
	initialize_metal();
	if (!g_available)
		return ATI_PM4_HOST_FALLBACK_UNAVAILABLE;
	if (request->vram == NULL || request->context == NULL ||
	    request->vertex_words == NULL)
		return ATI_PM4_HOST_FALLBACK_INPUT;
	/* Setup controls culling and shading before rasterization. The Metal lane
	 * implements only the measured solid-both-windings Gouraud contract; absent
	 * or alternate state must reach the CPU fallback before any VRAM mutation. */
	if (!request->fpu_setup_valid ||
	    !AtiRage128FpuSetupStateSupported(request->fpu_setup))
		return ATI_PM4_HOST_FALLBACK_SETUP;
	/* CONSTANT_COLOR_C is owned even though today's two exact combine words do
	 * not select it. Requiring an author prevents a later constant-factor mode
	 * from inheriting guessed reset state through an otherwise compatible batch. */
	const uint32_t tex_cntl_pre =
	    request->context[ATI_RAGE128_CTX_TEX_CNTL];
	const bool tex_requested_pre =
	    (tex_cntl_pre & ATI_RAGE128_TEX_CNTL_TEXTURE_EN) != 0u;
	if (!request->constant_color_valid ||
	    (tex_requested_pre &&
	     !AtiRage128CombineIgnoresConstantColor(request->prim_tex_combine) &&
	     !AtiRage128CombineSupported(request->prim_tex_combine)))
		return ATI_PM4_HOST_FALLBACK_STATE;
	/* The current shader has one sampler. Preserve the documented second-stage
	 * enable per draw and decline before mutation unless it is known disabled. */
	if (!request->mc_src1_cntl_valid ||
	    AtiRage128SecondaryTextureEnabled(request->mc_src1_cntl))
		return ATI_PM4_HOST_FALLBACK_STATE;

	/* Admit a complete measured state family. Partial texture/depth acceptance
	 * can produce plausible color while silently losing guest Z coherence. */
	if (!AtiRage128ContextReady(request->context, request->context_valid))
		return ATI_PM4_HOST_FALLBACK_CONTEXT;
	if (!AtiRage128IsTriangleListControl(request->control))
		return ATI_PM4_HOST_FALLBACK_TOPOLOGY;
	preflight->vc_format = request->format & 0xffu;
	preflight->dwords_per_vertex =
	    preflight->vc_format == ATI_RAGE128_681_VC_FORMAT_ALPHA_ST ? 7u :
	    preflight->vc_format == ATI_RAGE128_681_VC_FORMAT_BGR_ALPHA_ST ? 10u :
	    AtiRage128VCFormatDwords(preflight->vc_format);
	if (preflight->dwords_per_vertex == 0u)
		return ATI_PM4_HOST_FALLBACK_FORMAT;
	if (request->vertex_word_count < preflight->dwords_per_vertex * 3u ||
	    request->vertex_word_count % preflight->dwords_per_vertex != 0u)
		return ATI_PM4_HOST_FALLBACK_VERTEX_SHAPE;
	const uint32_t state_mask = AtiPM4HostUnsupportedStateMask(request);
	const bool has_depth = (state_mask & ATI_PM4_HOST_STATE_DEPTH) != 0u;
	const bool has_texture = (state_mask & ATI_PM4_HOST_STATE_TEXTURE) != 0u;
	const bool has_perspective = (state_mask & ATI_PM4_HOST_STATE_PERSPECTIVE) != 0u;
	preflight->tex_enabled = has_texture;
	preflight->full_texture_state = has_depth && has_perspective;
	if (state_mask != 0u && !preflight->full_texture_state)
		return ATI_PM4_HOST_FALLBACK_STATE;

	const uint32_t dst_pitch_offset =
	    request->context[ATI_RAGE128_CTX_DST_PITCH_OFFSET];
	const uint32_t gui_master_cntl =
	    request->context[ATI_RAGE128_CTX_GUI_MASTER_CNTL];
	const uint32_t dst_datatype = (gui_master_cntl >> 8u) & 0x0fu;
	preflight->pixel_bytes =
	    dst_datatype == 3u ? 2u : dst_datatype == 6u ? 4u : 0u;
	if (preflight->pixel_bytes == 0u)
		return ATI_PM4_HOST_FALLBACK_DST_FORMAT;
	preflight->sc_top_left = request->context[ATI_RAGE128_CTX_SC_TOP_LEFT];
	preflight->sc_bottom_right = request->context[ATI_RAGE128_CTX_SC_BOTTOM_RIGHT];
	const uint32_t sc_left = preflight->sc_top_left & 0x3fffu;
	const uint32_t sc_top = (preflight->sc_top_left >> 16u) & 0x3fffu;
	const uint32_t sc_right = preflight->sc_bottom_right & 0x3fffu;
	const uint32_t sc_bottom = (preflight->sc_bottom_right >> 16u) & 0x3fffu;
	if (sc_left > sc_right || sc_top > sc_bottom)
		return ATI_PM4_HOST_FALLBACK_SCISSOR;
	preflight->render_width = sc_right + 1u;
	preflight->render_height = sc_bottom + 1u;

	/* Clean-room Rage 128 Pro offscreen render target support (per hardware
	 * DST_PITCH_OFFSET + SC_* contract; scenario lead codingncaffeine/OpenPowerMac):
	 * offscreen VRAM targets size their pitch/bounds by the scissor extent,
	 * which can be narrower than the display framebuffer or lie high in VRAM. */
	preflight->dst_byte_offset =
	    (size_t)(dst_pitch_offset & 0x001fffffu) * 32u;
	preflight->dst_pitch_pixels =
	    ((dst_pitch_offset >> 21u) & 0x03ffu) * 8u;
	const uint64_t dst_surface_bytes =
	    (uint64_t)preflight->dst_pitch_pixels * preflight->pixel_bytes *
	    preflight->render_height;
	preflight->destination_surface_size = (size_t)dst_surface_bytes;
	if (preflight->dst_pitch_pixels == 0u ||
	    sc_right >= preflight->dst_pitch_pixels ||
	    preflight->dst_byte_offset > request->vram_size ||
	    dst_surface_bytes > request->vram_size - preflight->dst_byte_offset)
		return ATI_PM4_HOST_FALLBACK_DST_SURFACE;

	preflight->vertex_count =
	    request->vertex_word_count / preflight->dwords_per_vertex;
	if (!preflight_vertices(request, preflight->vc_format,
	        preflight->dwords_per_vertex, preflight->full_texture_state,
	        preflight->render_width, preflight->render_height,
	        preflight->sc_top_left, preflight->sc_bottom_right,
	        &preflight->vertex))
		return ATI_PM4_HOST_FALLBACK_VERTEX;
	if (preflight->vertex.all_culled) {
		preflight->staging_width = 0u;
		preflight->staging_height = 0u;
		preflight->staging_surface_size = 0u;
		if (!preflight_resource_ranges(request, preflight->full_texture_state,
		        preflight->render_width, preflight->render_height,
		        0, 0, 0, 0,
		        preflight->dst_byte_offset, preflight->destination_surface_size,
		        &preflight->resource))
			return ATI_PM4_HOST_FALLBACK_STATE;
		return ATI_PM4_HOST_FALLBACK_NONE;
	}
	if (preflight->vertex.staging_right < preflight->vertex.staging_left ||
	    preflight->vertex.staging_bottom < preflight->vertex.staging_top)
		return ATI_PM4_HOST_FALLBACK_SCISSOR;
	preflight->staging_width = (uint32_t)(preflight->vertex.staging_right -
	    preflight->vertex.staging_left + 1);
	preflight->staging_height = (uint32_t)(preflight->vertex.staging_bottom -
	    preflight->vertex.staging_top + 1);
	preflight->staging_surface_size =
	    (size_t)preflight->staging_width * preflight->staging_height *
	    preflight->pixel_bytes;
	if (!preflight_resource_ranges(request, preflight->full_texture_state,
	        preflight->render_width, preflight->render_height,
	        preflight->vertex.staging_left, preflight->vertex.staging_top,
	        preflight->vertex.staging_right, preflight->vertex.staging_bottom,
	        preflight->dst_byte_offset, preflight->destination_surface_size,
	        &preflight->resource))
		return ATI_PM4_HOST_FALLBACK_STATE;
	return ATI_PM4_HOST_FALLBACK_NONE;
}

static uint8_t color_component(float value)
{
	if (value <= 0.0f)
		return 0u;
	if (value >= 1.0f)
		return 255u;
	return (uint8_t)(value * 255.0f + 0.5f);
}

static uint32_t decode_texel(const uint8_t *texel, uint32_t format)
{
	if (format == 3u || format == 4u) {
		const uint16_t packed = (uint16_t)(texel[0] |
		    ((uint16_t)texel[1] << 8u));
		const uint32_t green_mask = format == 4u ? 0x3fu : 0x1fu;
		const uint32_t red_shift = format == 4u ? 11u : 10u;
		const uint8_t r = (uint8_t)(((packed >> red_shift) & 0x1fu) * 255u / 31u);
		const uint8_t g = (uint8_t)(((packed >> 5u) & green_mask) * 255u /
		                            green_mask);
		const uint8_t b = (uint8_t)((packed & 0x1fu) * 255u / 31u);
		const uint8_t a = format == 3u && (packed & 0x8000u) == 0u ? 0u : 255u;
		return ((uint32_t)a << 24u) | ((uint32_t)r << 16u) |
		       ((uint32_t)g << 8u) | b;
	}
	return (uint32_t)texel[0] | ((uint32_t)texel[1] << 8u) |
	       ((uint32_t)texel[2] << 16u) | ((uint32_t)texel[3] << 24u);
}

static bool texture_cache_key_equal(const MetalTextureCacheKey &a,
	                                 const MetalTextureCacheKey &b)
{
	return a.format == b.format && a.filter == b.filter &&
	       a.mip_base == b.mip_base &&
	       a.texture_width == b.texture_width &&
	       a.texture_height == b.texture_height &&
	       memcmp(a.mip_offsets, b.mip_offsets, sizeof(a.mip_offsets)) == 0 &&
	       memcmp(a.mip_widths, b.mip_widths, sizeof(a.mip_widths)) == 0 &&
	       memcmp(a.mip_heights, b.mip_heights, sizeof(a.mip_heights)) == 0;
}

static id<MTLBuffer> acquire_texture_buffer(
	const AtiPM4HostRenderRequest *request,
	const MetalResourcePreflight &resource,
	const MetalTextureCacheKey &key)
{
	register_resource_report();
	const uint32_t texel_bytes = resource.texel_bytes;
	if (request == NULL || request->vram == NULL || texel_bytes == 0u ||
	    resource.raw_texture_size % texel_bytes != 0u)
		return nil;
	const size_t texel_count = resource.raw_texture_size / texel_bytes;
	if (texel_count > SIZE_MAX / sizeof(uint32_t))
		return nil;
	const size_t decoded_bytes = texel_count * sizeof(uint32_t);
	if (decoded_bytes > SIZE_MAX - resource.raw_texture_size)
		return nil;
	const size_t retained_bytes = decoded_bytes + resource.raw_texture_size;
	const bool cache_enabled = resource_cache_enabled();
	const bool comparable = g_texture_cache_valid &&
	    texture_cache_key_equal(g_texture_cache_key, key) &&
	    g_texture_cache_raw_size == resource.raw_texture_size &&
	    g_texture_cache_raw_offset == decoded_bytes;
	if (cache_enabled && comparable) {
		/* Every selected byte is compared on every hit. This is deliberately not
		 * a hash or producer generation: direct aperture stores and 2D/HOSTDATA
		 * writes must invalidate reuse even when they bypass a named dirty seam. */
		bool exact = true;
		const uint8_t *cached_raw =
		    (const uint8_t *)[g_texture_cache_buffer contents] +
		    g_texture_cache_raw_offset;
		const uint32_t last_level = resource.texture_trilinear
		    ? resource.mip_base : 0u;
		for (uint32_t level = 0u; level <= last_level; ++level) {
			const uint32_t index = resource.mip_base - level;
			const uint32_t width = resource.mip_widths[index];
			const uint32_t height = resource.mip_heights[index];
			const uint32_t encoded_offset = request->tex_offsets[index];
			const uint32_t mode = encoded_offset >> 30u;
			const uint64_t base = encoded_offset & 0x03ffffffu;
			const uint32_t row_bytes = width * texel_bytes;
			const size_t logical_base =
			    (size_t)resource.mip_offsets[index] * texel_bytes;
			for (uint32_t y = 0u; y < height; ++y) {
				for (uint32_t x_bytes = 0u; x_bytes < row_bytes;) {
					const uint32_t chunk = mode == 0u ? row_bytes :
					    std::min(64u - (x_bytes % 64u), row_bytes - x_bytes);
					const uint64_t relative = mode == 0u
					    ? (uint64_t)y * row_bytes + x_bytes
					    : AtiRage128TiledByteOffset(row_bytes, x_bytes, y);
					const size_t logical = logical_base +
					    (size_t)y * row_bytes + x_bytes;
					if (memcmp(cached_raw + logical,
					        request->vram + base + relative, chunk) != 0)
						exact = false;
					g_texture_cache_compare_bytes += chunk;
					x_bytes += chunk;
				}
			}
		}
		if (exact) {
			++g_texture_cache_hits;
			return g_texture_cache_buffer;
		}
	}

	++g_texture_cache_buffer_acquires;
	id<MTLBuffer> selected = nil;
	if (!cache_enabled) {
		selected = [g_device newBufferWithLength:decoded_bytes
		    options:MTLResourceStorageModeShared];
		if (selected != nil) {
			++g_texture_cache_bypass_allocations;
			selected = ATI_PM4_AUTORELEASE(selected);
		}
	} else if (g_texture_cache_buffer != nil &&
	           g_texture_cache_capacity >= retained_bytes) {
		/* The call waits before returning, so a miss may rewrite the completed
		 * buffer in place. Exact raw bytes remain the cache authority; capacity
		 * alone never licenses a hit or skips decode. */
		selected = g_texture_cache_buffer;
		++g_texture_cache_buffer_reuses;
	} else {
		size_t replacement_capacity = g_texture_cache_capacity != 0u
		    ? g_texture_cache_capacity : retained_bytes;
		while (replacement_capacity < retained_bytes) {
			if (replacement_capacity > SIZE_MAX / 2u) {
				replacement_capacity = retained_bytes;
				break;
			}
			replacement_capacity *= 2u;
		}
		selected = [g_device newBufferWithLength:replacement_capacity
		    options:MTLResourceStorageModeShared];
		if (selected != nil) {
			ATI_PM4_RELEASE(g_texture_cache_buffer);
			g_texture_cache_buffer = selected;
			g_texture_cache_capacity = replacement_capacity;
			++g_texture_cache_allocations;
		}
	}
	if (selected == nil) {
		++g_texture_cache_allocation_failures;
		if (g_texture_cache_allocations + g_texture_cache_buffer_reuses +
		        g_texture_cache_bypass_allocations +
		        g_texture_cache_allocation_failures !=
		    g_texture_cache_buffer_acquires)
			++g_texture_cache_allocation_conservation_failures;
		return nil;
	}
	uint32_t *decoded = (uint32_t *)[selected contents];
	uint8_t *retained_raw = cache_enabled
	    ? (uint8_t *)[selected contents] + decoded_bytes : NULL;
	const uint32_t last_level = resource.texture_trilinear
	    ? resource.mip_base : 0u;
	for (uint32_t level = 0u; level <= last_level; ++level) {
		const uint32_t index = resource.mip_base - level;
		const uint32_t width = resource.mip_widths[index];
		const uint32_t height = resource.mip_heights[index];
		const uint32_t encoded_offset = request->tex_offsets[index];
		const uint32_t mode = encoded_offset >> 30u;
		const uint64_t base = encoded_offset & 0x03ffffffu;
		const uint32_t row_bytes = width * texel_bytes;
		const size_t logical_byte_base =
		    (size_t)resource.mip_offsets[index] * texel_bytes;
		const size_t logical_texel_base = resource.mip_offsets[index];
		for (uint32_t y = 0u; y < height; ++y) {
			for (uint32_t x_bytes = 0u; x_bytes < row_bytes;) {
				const uint32_t chunk = mode == 0u ? row_bytes :
				    std::min(64u - (x_bytes % 64u), row_bytes - x_bytes);
				const uint64_t relative = mode == 0u
				    ? (uint64_t)y * row_bytes + x_bytes
				    : AtiRage128TiledByteOffset(row_bytes, x_bytes, y);
				const uint8_t *source = request->vram + base + relative;
				const size_t logical_byte = logical_byte_base +
				    (size_t)y * row_bytes + x_bytes;
				const size_t logical_texel = logical_texel_base +
				    (size_t)y * width + x_bytes / texel_bytes;
				if (cache_enabled)
					memcpy(retained_raw + logical_byte,
					    source, chunk);
				for (uint32_t byte = 0u; byte < chunk; byte += texel_bytes)
					decoded[logical_texel + byte / texel_bytes] =
					    decode_texel(source + byte, key.format);
				if (mode == 0u)
					++g_texture_linear_chunks;
				else
					++g_texture_tiled_chunks;
				g_texture_snapshot_bytes += chunk;
				x_bytes += chunk;
			}
		}
	}
	++g_texture_direct_decode_calls;
	g_texture_direct_decode_texels += texel_count;
	g_texture_direct_decode_bytes += decoded_bytes;
	if (g_texture_direct_decode_bytes !=
	    g_texture_direct_decode_texels * sizeof(uint32_t))
		++g_texture_direct_decode_conservation_failures;
	if (!cache_enabled) {
		++g_texture_cache_misses;
		if (g_texture_cache_allocations + g_texture_cache_buffer_reuses +
		        g_texture_cache_bypass_allocations +
		        g_texture_cache_allocation_failures !=
		    g_texture_cache_buffer_acquires)
			++g_texture_cache_allocation_conservation_failures;
		return selected;
	}
	g_texture_cache_key = key;
	g_texture_cache_raw_offset = decoded_bytes;
	g_texture_cache_raw_size = resource.raw_texture_size;
	g_texture_cache_valid = true;
	++g_texture_cache_misses;
	if (g_texture_cache_allocations + g_texture_cache_buffer_reuses +
	        g_texture_cache_bypass_allocations +
	        g_texture_cache_allocation_failures !=
	    g_texture_cache_buffer_acquires)
		++g_texture_cache_allocation_conservation_failures;
	return g_texture_cache_buffer;
}

static id<MTLBuffer> acquire_mixed_texture_buffer(
	const AtiPM4HostRenderRequest *request,
	const MetalResourcePreflight &resource, size_t pool_slot)
{
	const uint32_t texel_bytes = resource.texel_bytes;
	if (request == NULL || request->vram == NULL || texel_bytes == 0u ||
	    resource.raw_texture_size % texel_bytes != 0u)
		return nil;
	const size_t texel_count = resource.raw_texture_size / texel_bytes;
	if (texel_count > SIZE_MAX / sizeof(uint32_t))
		return nil;
	const size_t length = texel_count * sizeof(uint32_t);
	++g_mixed_texture_pool_acquires;
	id<MTLBuffer> selected = nil;
	if (!resource_cache_enabled()) {
		selected = [g_device newBufferWithLength:length
		    options:MTLResourceStorageModeShared];
		if (selected == nil) {
			++g_mixed_texture_pool_failures;
			return nil;
		}
		++g_mixed_texture_pool_bypass;
		selected = ATI_PM4_AUTORELEASE(selected);
	} else if (pool_slot >= sizeof(g_mixed_texture_pool) /
	        sizeof(g_mixed_texture_pool[0])) {
		++g_mixed_texture_pool_failures;
		return nil;
	} else if (g_mixed_texture_pool[pool_slot] != nil &&
	    g_mixed_texture_pool_capacity[pool_slot] >= length) {
		/* Submission completion is synchronous, so the slot has no GPU owner.
		 * Spare capacity is not guest texture cache authority; the exact raw
		 * snapshot is decoded directly into shared storage on every call. */
		++g_mixed_texture_pool_reuses;
		selected = g_mixed_texture_pool[pool_slot];
	} else {
		size_t replacement_capacity =
		    g_mixed_texture_pool_capacity[pool_slot] != 0u
		    ? g_mixed_texture_pool_capacity[pool_slot] : length;
		while (replacement_capacity < length) {
			if (replacement_capacity > SIZE_MAX / 2u) {
				replacement_capacity = length;
				break;
			}
			replacement_capacity *= 2u;
		}
		id<MTLBuffer> replacement =
		    [g_device newBufferWithLength:replacement_capacity
		        options:MTLResourceStorageModeShared];
		if (replacement == nil) {
			++g_mixed_texture_pool_failures;
			return nil;
		}
		g_mixed_texture_pool_bytes -= g_mixed_texture_pool_capacity[pool_slot];
		g_mixed_texture_pool_bytes += replacement_capacity;
		ATI_PM4_RELEASE(g_mixed_texture_pool[pool_slot]);
		g_mixed_texture_pool[pool_slot] = replacement;
		g_mixed_texture_pool_capacity[pool_slot] = replacement_capacity;
		g_mixed_texture_pool_slots = std::max(g_mixed_texture_pool_slots,
		    pool_slot + 1u);
		++g_mixed_texture_pool_allocations;
		selected = replacement;
	}
	uint32_t *decoded = (uint32_t *)[selected contents];
	const uint32_t last_level = resource.texture_trilinear
	    ? resource.mip_base : 0u;
	for (uint32_t level = 0u; level <= last_level; ++level) {
		const uint32_t index = resource.mip_base - level;
		const uint32_t width = resource.mip_widths[index];
		const uint32_t height = resource.mip_heights[index];
		const uint32_t encoded_offset = request->tex_offsets[index];
		const uint32_t mode = encoded_offset >> 30u;
		const uint64_t base = encoded_offset & 0x03ffffffu;
		const uint32_t row_bytes = width * texel_bytes;
		const size_t logical_base = resource.mip_offsets[index];
		for (uint32_t y = 0u; y < height; ++y) {
			for (uint32_t x_bytes = 0u; x_bytes < row_bytes;) {
				const uint32_t chunk = mode == 0u ? row_bytes :
				    std::min(64u - (x_bytes % 64u), row_bytes - x_bytes);
				const uint64_t relative = mode == 0u
				    ? (uint64_t)y * row_bytes + x_bytes
				    : AtiRage128TiledByteOffset(row_bytes, x_bytes, y);
				const uint8_t *source = request->vram + base + relative;
				const size_t destination = logical_base +
				    (size_t)y * width + x_bytes / texel_bytes;
				for (uint32_t byte = 0u; byte < chunk; byte += texel_bytes)
					decoded[destination + byte / texel_bytes] =
					    decode_texel(source + byte, resource.tex_format);
				if (mode == 0u)
					++g_mixed_texture_linear_chunks;
				else
					++g_mixed_texture_tiled_chunks;
				g_mixed_texture_snapshot_bytes += chunk;
				x_bytes += chunk;
			}
		}
	}
	++g_mixed_texture_direct_decode_calls;
	g_mixed_texture_direct_decode_texels += texel_count;
	g_mixed_texture_direct_decode_bytes += length;
	if (g_mixed_texture_direct_decode_bytes !=
	    g_mixed_texture_direct_decode_texels * sizeof(uint32_t))
		++g_mixed_texture_direct_decode_conservation_failures;
	return selected;
}

static AtiPM4HostRenderOutcome fallback(
	AtiPM4HostFallbackReason *reported, AtiPM4HostFallbackReason reason)
{
	if (reported != NULL)
		*reported = reason;
	return ATI_PM4_HOST_RENDER_FALLBACK;
}

static AtiPM4HostRenderOutcome batch_incompatible(
	bool count_batch, MetalBatchCompatibility detail,
	AtiPM4HostFallbackReason *reported,
	AtiPM4HostFallbackReason reason)
{
	if (count_batch)
		++g_batch_incompatible[detail];
	else
		++g_mixed_incompatible[detail];
	return fallback(reported, reason);
}

static bool normalize_depth_clear_command(const AtiPM4HostCommand &cmd,
	AtiPM4HostDepthClearRequest *out)
{
	if (cmd.kind == ATI_PM4_HOST_COMMAND_DEPTH_CLEAR) {
		*out = cmd.depth_clear;
		return true;
	}
	if (cmd.kind == ATI_PM4_HOST_COMMAND_DEPTH_CLEAR16) {
		out->vram = cmd.depth_clear16.vram;
		out->vram_size = cmd.depth_clear16.vram_size;
		out->byte_offset = cmd.depth_clear16.byte_offset;
		out->pitch_pixels = cmd.depth_clear16.pitch_pixels;
		out->bytes_per_pixel = 2u;
		out->tiled = cmd.depth_clear16.tiled;
		out->x = cmd.depth_clear16.x;
		out->y = cmd.depth_clear16.y;
		out->width = cmd.depth_clear16.width;
		out->height = cmd.depth_clear16.height;
		out->depth = cmd.depth_clear16.depth;
		return true;
	}
	return false;
}

static uint64_t transfer_depth_staging(uint8_t *vram, uint8_t *staging,
	uint32_t z_offset, uint32_t z_pitch_pixels, uint32_t z_bytes,
	bool z_tiled, int32_t staging_left, int32_t staging_top,
	int32_t staging_right, int32_t staging_bottom, bool to_staging)
{
	const uint32_t staging_width = (uint32_t)(staging_right - staging_left + 1);
	const uint32_t z_pitch_bytes = z_pitch_pixels * z_bytes;
	const uint32_t row_begin = (uint32_t)staging_left * z_bytes;
	const uint32_t row_end = ((uint32_t)staging_right + 1u) * z_bytes;
	const uint32_t row_bytes = row_end - row_begin;
	uint64_t transferred = 0u;
	for (int32_t y = staging_top; y <= staging_bottom; ++y) {
		uint8_t *staging_row = staging +
		    (size_t)(y - staging_top) * staging_width * z_bytes;
		if (!z_tiled) {
			const uint64_t address = (uint64_t)z_offset +
			    (uint64_t)(uint32_t)y * z_pitch_bytes + row_begin;
			if (to_staging) {
				memcpy(staging_row, vram + address, row_bytes);
				g_depth_snapshot_bytes += row_bytes;
			} else {
				memcpy(vram + address, staging_row, row_bytes);
				++g_depth_commit_chunks;
				g_depth_commit_bytes += row_bytes;
			}
			transferred += row_bytes;
			continue;
		}
		for (uint32_t x_bytes = row_begin; x_bytes < row_end;) {
			const uint32_t chunk = std::min(
			    64u - (x_bytes % 64u), row_end - x_bytes);
			const uint64_t relative = AtiRage128TiledByteOffset(
			    z_pitch_bytes, x_bytes, (uint32_t)y);
			const uint64_t address = (uint64_t)z_offset + relative;
			uint8_t *staging_chunk = staging_row + (x_bytes - row_begin);
			if (to_staging) {
				memcpy(staging_chunk, vram + address, chunk);
				++g_depth_tiled_chunks;
				g_depth_snapshot_bytes += chunk;
			} else {
				memcpy(vram + address, staging_chunk, chunk);
				++g_depth_commit_chunks;
				g_depth_commit_bytes += chunk;
			}
			transferred += chunk;
			x_bytes += chunk;
		}
	}
	return transferred;
}

} // namespace

const char *AtiPM4MetalRendererName(void)
{
	/* The main backend banner is emitted before its deferred-queue atexit hook is
	 * registered. Register this report now so reverse atexit order prints it only
	 * after the queue's terminal census; otherwise a final concurrent flush can
	 * make the compatibility totals look conserved while omitting real draws. */
	register_resource_report();
	return "metal";
}

bool AtiPM4MetalRendererAvailable(void)
{
	initialize_metal();
	return g_available;
}

bool AtiPM4MetalDeferredQueueSupported(void)
{
	/* Ordered/async qualification belongs to the Metal implementation. A future
	 * GL renderer must opt in only after proving its own context and fence model. */
	return true;
}

AtiPM4HostPreflightOutcome AtiPM4MetalPreflight(
	const AtiPM4HostRenderRequest *request,
	AtiPM4HostFallbackReason *reason)
{
	MetalRenderPreflight preflight;
	const AtiPM4HostFallbackReason result =
	    preflight_render(ATI_PM4_HOST_BACKEND_METAL, request, &preflight);
	if (reason != NULL)
		*reason = result;
	return result == ATI_PM4_HOST_FALLBACK_NONE
	    ? ATI_PM4_HOST_PREFLIGHT_ELIGIBLE
	    : ATI_PM4_HOST_PREFLIGHT_FALLBACK;
}

static AtiPM4HostRenderOutcome render_requests(
	AtiPM4HostBackend backend, const AtiPM4HostRenderRequest *const *requests,
	size_t request_count, const AtiPM4HostCommand *commands,
	size_t command_count, AtiPM4HostFallbackReason *reason,
	bool submit_only = false, bool append_only = false)
{
	if (g_pending.command_count != 0u && !append_only)
		return fallback(reason, ATI_PM4_HOST_FALLBACK_RESOURCE);
	if (append_only && g_pending.command_count == 0u)
		return fallback(reason, ATI_PM4_HOST_FALLBACK_INPUT);
	if (requests == NULL || request_count == 0u || requests[0] == NULL)
		return fallback(reason, ATI_PM4_HOST_FALLBACK_INPUT);
	if (append_only) {
		/* Same-queue ordering preserves color/Z authority. Appended batches use
		 * disjoint retained texture slots, so encoding can proceed while the GPU
		 * reads earlier slots; waiting here would keep correctness but erase the
		 * very overlap this bounded chain exists to create. */
	}
	/* Timing is default-off because two monotonic clock reads per draw are an
	 * observer. When armed it covers the complete platform attempt, including
	 * validation, staging, GPU wait, readback, and every early fallback. */
	MetalRenderTimer timing(reason);
	MetalRenderPreflight preflight;
	const AtiPM4HostRenderRequest *request = requests[0];
	if (append_only && (request->vram != g_pending.vram ||
	    request->vram_size != g_pending.vram_size))
		return fallback(reason, ATI_PM4_HOST_FALLBACK_STATE);
	const AtiPM4HostFallbackReason preflight_reason =
	    preflight_render(backend, request, &preflight);
	if (preflight_reason != ATI_PM4_HOST_FALLBACK_NONE) {
		if (request_count > 1u)
			return batch_incompatible(commands == NULL,
			    METAL_BATCH_PREFLIGHT, reason, preflight_reason);
		return fallback(reason, preflight_reason);
	}
	/* Combined commands share one guest-authoritative color/depth/texture
	 * snapshot. Restrict them to identical render/resource state; vertices and
	 * their clipped rectangles may differ. The rectangle union is separately
	 * range-checked below so filling the gap cannot admit a guest alias that the
	 * individual draws did not cover. */
	int32_t staging_left = preflight.vertex.staging_left;
	int32_t staging_top = preflight.vertex.staging_top;
	int32_t staging_right = preflight.vertex.staging_right;
	int32_t staging_bottom = preflight.vertex.staging_bottom;
	bool union_bounds = false;
	bool has_non_culled_draw = !preflight.vertex.all_culled;
	const bool mixed_depth_clear_precheck = commands != NULL;
	if (!mixed_depth_clear_precheck && !submit_only && !append_only &&
	    !has_non_culled_draw && request_count == 1u) {
		return ATI_PM4_HOST_RENDER_HANDLED;
	}
	for (size_t draw = 1u; draw < request_count; ++draw) {
		const AtiPM4HostRenderRequest *candidate = requests[draw];
		MetalRenderPreflight candidate_preflight;
		const AtiPM4HostFallbackReason candidate_reason =
		    preflight_render(backend, candidate, &candidate_preflight);
		if (candidate_reason != ATI_PM4_HOST_FALLBACK_NONE)
			return batch_incompatible(commands == NULL,
			    METAL_BATCH_PREFLIGHT, reason, candidate_reason);
		if (candidate->vram != request->vram ||
		    candidate->vram_size != request->vram_size)
			return batch_incompatible(commands == NULL, METAL_BATCH_STORAGE, reason,
			    ATI_PM4_HOST_FALLBACK_STATE);
		const bool request_mixed_format =
		    request->format == ATI_RAGE128_681_VC_FORMAT_ALPHA_ST ||
		    request->format == ATI_RAGE128_681_VC_FORMAT_BGR_ALPHA_ST ||
		    AtiRage128VCFormatDwords(request->format) != 0u;
		const bool candidate_mixed_format =
		    candidate->format == ATI_RAGE128_681_VC_FORMAT_ALPHA_ST ||
		    candidate->format == ATI_RAGE128_681_VC_FORMAT_BGR_ALPHA_ST ||
		    AtiRage128VCFormatDwords(candidate->format) != 0u;
		/* Both exact layouts are independently preflighted and differ only in
		 * their owned vertex encoding. Keep all shared raster state identical,
		 * but decode each draw's stride so a clear need not split this run. */
		const bool compatible_mixed_format =
		    commands != NULL && request_mixed_format && candidate_mixed_format;
		if (compatible_mixed_format && candidate->format != request->format)
			++g_mixed_format_diffs;
		if (candidate->framebuffer_width != request->framebuffer_width ||
		    candidate->framebuffer_height != request->framebuffer_height ||
		    (!compatible_mixed_format && candidate->format != request->format) ||
		    candidate->control != request->control) {
			if (commands != NULL) {
				const uint32_t base[METAL_MIXED_RASTER_MISMATCH_COUNT] = {
				    request->framebuffer_width, request->framebuffer_height,
				    request->format, request->control};
				const uint32_t changed[METAL_MIXED_RASTER_MISMATCH_COUNT] = {
				    candidate->framebuffer_width, candidate->framebuffer_height,
				    candidate->format, candidate->control};
				for (uint32_t field = 0u;
				     field < METAL_MIXED_RASTER_MISMATCH_COUNT; ++field) {
					if (base[field] == changed[field])
						continue;
					++g_mixed_raster_mismatch[field];
					if (g_mixed_raster_first_field == UINT32_MAX) {
						g_mixed_raster_first_field = field;
						g_mixed_raster_first_base = base[field];
						g_mixed_raster_first_candidate = changed[field];
					}
				}
			}
			return batch_incompatible(commands == NULL, METAL_BATCH_RASTER, reason,
			    ATI_PM4_HOST_FALLBACK_STATE);
		}
		if (candidate->context_valid != request->context_valid ||
		    memcmp(candidate->context, request->context,
		        ATI_PM4_HOST_CONTEXT_DWORDS * sizeof(uint32_t)) != 0) {
			bool compatible_mixed_shader_state = commands != NULL &&
			    candidate->context_valid == request->context_valid &&
			    candidate->context != NULL && request->context != NULL;
			if (compatible_mixed_shader_state) {
				for (uint32_t word = 0u; word < ATI_PM4_HOST_CONTEXT_DWORDS;
				     ++word) {
					if (word != ATI_RAGE128_CTX_TEX_CNTL &&
					    word != ATI_RAGE128_CTX_MISC_3D_STATE &&
					    candidate->context[word] != request->context[word]) {
						compatible_mixed_shader_state = false;
						break;
					}
				}
				MetalResourcePreflight candidate_resource = {};
				if (compatible_mixed_shader_state &&
				    !preflight_resource_ranges(candidate,
				        candidate_preflight.full_texture_state,
				        candidate_preflight.render_width,
				        candidate_preflight.render_height,
				        candidate_preflight.vertex.staging_left,
				        candidate_preflight.vertex.staging_top,
				        candidate_preflight.vertex.staging_right,
				        candidate_preflight.vertex.staging_bottom,
				        candidate_preflight.dst_byte_offset,
				        candidate_preflight.destination_surface_size,
				        &candidate_resource))
					compatible_mixed_shader_state = false;
			}
			if (compatible_mixed_shader_state)
				goto compatible_context;
			if (commands != NULL && candidate->context != NULL &&
			    request->context != NULL) {
				for (uint32_t word = 0u; word < ATI_PM4_HOST_CONTEXT_DWORDS;
				     ++word) {
					if (candidate->context[word] == request->context[word])
						continue;
					++g_mixed_context_diffs[word];
					g_mixed_context_mask |= 1u << word;
					if (!g_mixed_context_first_seen[word]) {
						g_mixed_context_first_seen[word] = true;
						g_mixed_context_first_base_by_word[word] =
						    request->context[word];
						g_mixed_context_first_candidate_by_word[word] =
						    candidate->context[word];
					}
					if (g_mixed_context_first_index == UINT32_MAX) {
						g_mixed_context_first_index = word;
						g_mixed_context_first_base = request->context[word];
						g_mixed_context_first_candidate = candidate->context[word];
					}
				}
			}
			return batch_incompatible(commands == NULL, METAL_BATCH_CONTEXT, reason,
			    ATI_PM4_HOST_FALLBACK_STATE);
		}
	compatible_context:
		if (candidate->prim_tex_cntl != request->prim_tex_cntl ||
		    candidate->prim_tex_combine != request->prim_tex_combine ||
		    candidate->tex_size_pitch != request->tex_size_pitch ||
		    candidate->tex_offset_valid != request->tex_offset_valid ||
		    (preflight.tex_enabled &&
		     (candidate->tex_offsets == NULL || request->tex_offsets == NULL ||
		      memcmp(candidate->tex_offsets, request->tex_offsets,
		          ATI_PM4_HOST_TEXTURE_MIPS * sizeof(uint32_t)) != 0))) {
			if (commands != NULL) {
				const bool mismatch[METAL_MIXED_TEXTURE_MISMATCH_COUNT] = {
				    candidate->prim_tex_cntl != request->prim_tex_cntl,
				    candidate->prim_tex_combine != request->prim_tex_combine,
				    candidate->tex_size_pitch != request->tex_size_pitch,
				    candidate->tex_offset_valid != request->tex_offset_valid,
				    candidate->tex_offsets == NULL || request->tex_offsets == NULL ||
				        memcmp(candidate->tex_offsets, request->tex_offsets,
				            ATI_PM4_HOST_TEXTURE_MIPS * sizeof(uint32_t)) != 0};
				const uint32_t base[METAL_MIXED_TEXTURE_MISMATCH_COUNT] = {
				    request->prim_tex_cntl, request->prim_tex_combine,
				    request->tex_size_pitch, request->tex_offset_valid,
				    request->tex_offsets != NULL ? request->tex_offsets[0] : 0u};
				const uint32_t changed[METAL_MIXED_TEXTURE_MISMATCH_COUNT] = {
				    candidate->prim_tex_cntl, candidate->prim_tex_combine,
				    candidate->tex_size_pitch, candidate->tex_offset_valid,
				    candidate->tex_offsets != NULL ? candidate->tex_offsets[0] : 0u};
				for (uint32_t field = 0u;
				     field < METAL_MIXED_TEXTURE_MISMATCH_COUNT; ++field) {
					if (!mismatch[field])
						continue;
					++g_mixed_texture_mismatch[field];
					if (g_mixed_texture_first_field == UINT32_MAX) {
						g_mixed_texture_first_field = field;
						g_mixed_texture_first_base = base[field];
						g_mixed_texture_first_candidate = changed[field];
					}
				}
			}
			if (commands == NULL)
				return batch_incompatible(true, METAL_BATCH_TEXTURE, reason,
				    ATI_PM4_HOST_FALLBACK_STATE);
		}
		if (!candidate_preflight.vertex.all_culled) {
			if (!has_non_culled_draw) {
				staging_left = candidate_preflight.vertex.staging_left;
				staging_top = candidate_preflight.vertex.staging_top;
				staging_right = candidate_preflight.vertex.staging_right;
				staging_bottom = candidate_preflight.vertex.staging_bottom;
				has_non_culled_draw = true;
			} else {
				union_bounds = union_bounds ||
				    candidate_preflight.vertex.staging_left != staging_left ||
				    candidate_preflight.vertex.staging_top != staging_top ||
				    candidate_preflight.vertex.staging_right != staging_right ||
				    candidate_preflight.vertex.staging_bottom != staging_bottom;
				staging_left = std::min(
				    staging_left, candidate_preflight.vertex.staging_left);
				staging_top = std::min(
				    staging_top, candidate_preflight.vertex.staging_top);
				staging_right = std::max(
				    staging_right, candidate_preflight.vertex.staging_right);
				staging_bottom = std::max(
				    staging_bottom, candidate_preflight.vertex.staging_bottom);
			}
		}
	}
	const bool z_window_biased = preflight.resource.z_bytes != 0u &&
	    preflight.resource.z_pitch_pixels < preflight.render_width;
	const int32_t max_left = z_window_biased
	    ? (int32_t)(preflight.sc_top_left & 0x3fffu) : 0;
	const int32_t max_top = z_window_biased
	    ? (int32_t)((preflight.sc_top_left >> 16u) & 0x3fffu) : 0;
	const int32_t max_right = z_window_biased
	    ? (int32_t)(preflight.sc_bottom_right & 0x3fffu)
	    : (int32_t)preflight.render_width - 1;
	const int32_t max_bottom = z_window_biased
	    ? (int32_t)((preflight.sc_bottom_right >> 16u) & 0x3fffu)
	    : (int32_t)preflight.render_height - 1;
	bool mixed_depth_clear = false;
	if (commands != NULL) {
		if (!preflight.full_texture_state || command_count < 2u)
			return batch_incompatible(false, METAL_BATCH_CONTEXT, reason,
			    ATI_PM4_HOST_FALLBACK_STATE);
		for (size_t operation = 0u; operation < command_count; ++operation) {
			if (commands[operation].kind == ATI_PM4_HOST_COMMAND_DRAW)
				continue;
			AtiPM4HostDepthClearRequest clear = {};
			if (!normalize_depth_clear_command(commands[operation], &clear))
				return batch_incompatible(false, METAL_BATCH_CONTEXT, reason,
				    ATI_PM4_HOST_FALLBACK_INPUT);
			/* Recheck shared storage and independently decoded draw Z state
			 * so a caller cannot redirect a depth clear across surfaces. */
			const bool bad_storage = clear.vram != request->vram ||
			    clear.vram_size != request->vram_size;
			const bool bad_tiled = clear.tiled != preflight.resource.z_tiled ||
			    clear.bytes_per_pixel != preflight.resource.z_bytes;
			const bool bad_offset =
			    clear.byte_offset != preflight.resource.z_offset;
			const bool bad_pitch =
			    clear.pitch_pixels != preflight.resource.z_pitch_pixels;
			const bool bad_rect = clear.width == 0u || clear.height == 0u ||
			    (int64_t)clear.x < max_left || (int64_t)clear.y < max_top ||
			    (uint64_t)clear.x + clear.width > (uint64_t)max_right + 1u ||
			    (uint64_t)clear.y + clear.height > (uint64_t)max_bottom + 1u;
			const bool bad_depth = clear.bytes_per_pixel == 2u
			    ? (clear.depth != 0xffffu && clear.depth != 0x0000u)
			    : (clear.depth != 0xffffffffu && clear.depth != 0x00ffffffu &&
			       clear.depth != 0x00000000u);
			if (bad_storage || bad_tiled || bad_offset || bad_pitch || bad_rect ||
			    bad_depth) {
				g_mixed_clear_mismatch[METAL_MIXED_CLEAR_STORAGE] += bad_storage;
				g_mixed_clear_mismatch[METAL_MIXED_CLEAR_TILED] += bad_tiled;
				g_mixed_clear_mismatch[METAL_MIXED_CLEAR_OFFSET] += bad_offset;
				g_mixed_clear_mismatch[METAL_MIXED_CLEAR_PITCH] += bad_pitch;
				g_mixed_clear_mismatch[METAL_MIXED_CLEAR_RECT] += bad_rect;
				g_mixed_clear_mismatch[METAL_MIXED_CLEAR_DEPTH] += bad_depth;
				return batch_incompatible(false, METAL_BATCH_CONTEXT, reason,
				    ATI_PM4_HOST_FALLBACK_STATE);
			}
			mixed_depth_clear = true;
		}
		if (mixed_depth_clear) {
			union_bounds = staging_left != max_left || staging_top != max_top ||
			    staging_right != max_right || staging_bottom != max_bottom;
			staging_left = max_left;
			staging_top = max_top;
			staging_right = max_right;
			staging_bottom = max_bottom;
		}
	}
	if (!has_non_culled_draw && !mixed_depth_clear &&
	    !submit_only && !append_only) {
		return ATI_PM4_HOST_RENDER_HANDLED;
	}
	if (append_only) {
		if (staging_left < g_pending.staging_left ||
		    staging_top < g_pending.staging_top ||
		    staging_right > g_pending.staging_right ||
		    staging_bottom > g_pending.staging_bottom ||
		    preflight.dst_byte_offset != g_pending.dst_byte_offset ||
		    preflight.dst_pitch_pixels != g_pending.dst_pitch_pixels ||
		    preflight.pixel_bytes != g_pending.pixel_bytes)
			return batch_incompatible(commands == NULL, METAL_BATCH_BOUNDS, reason,
			    ATI_PM4_HOST_FALLBACK_STATE);
		staging_left = g_pending.staging_left;
		staging_top = g_pending.staging_top;
		staging_right = g_pending.staging_right;
		staging_bottom = g_pending.staging_bottom;
		union_bounds = true;
	} else if (submit_only) {
		/* A bounded continuation may touch a disjoint rectangle. The first
		 * submission therefore owns the complete admitted target/Z image
		 * (clamped to scissor bounds for window-relative biased Z buffers);
		 * retaining only its first crop would force an append to reload stale
		 * guest pixels or silently exclude later work. */
		union_bounds = staging_left != max_left || staging_top != max_top ||
		    staging_right != max_right || staging_bottom != max_bottom;
		staging_left = max_left;
		staging_top = max_top;
		staging_right = max_right;
		staging_bottom = max_bottom;
	}
	MetalResourcePreflight batch_resource_preflight = preflight.resource;
	if (union_bounds && !preflight_resource_ranges(request,
	        preflight.full_texture_state,
	        preflight.render_width, preflight.render_height,
	        staging_left, staging_top,
	        staging_right, staging_bottom, preflight.dst_byte_offset,
	        preflight.destination_surface_size, &batch_resource_preflight))
		return batch_incompatible(commands == NULL, METAL_BATCH_BOUNDS, reason,
		    ATI_PM4_HOST_FALLBACK_STATE);
	if (commands == NULL && request_count > 1u && union_bounds)
		++g_batch_union_bounds;
	if (commands == NULL && request_count > 1u)
		++g_batch_compatible;
	const bool full_texture_state = preflight.full_texture_state;
	const uint32_t pixel_bytes = preflight.pixel_bytes;
	const uint32_t dst_pitch_pixels = preflight.dst_pitch_pixels;
	const size_t dst_byte_offset = preflight.dst_byte_offset;
	const uint32_t sc_top_left = preflight.sc_top_left;
	const uint32_t sc_bottom_right = preflight.sc_bottom_right;
	const uint32_t staging_width =
	    (uint32_t)(staging_right - staging_left + 1);
	const uint32_t staging_height =
	    (uint32_t)(staging_bottom - staging_top + 1);
	const size_t staging_surface_size =
	    (size_t)staging_width * staging_height * pixel_bytes;
	const MetalResourcePreflight &resource_preflight = batch_resource_preflight;
	const uint32_t texture_width = resource_preflight.texture_width;
	const uint32_t texture_height = resource_preflight.texture_height;
	const uint32_t z_func = resource_preflight.z_func;
	const uint32_t z_offset = resource_preflight.z_offset;
	const uint32_t z_pitch_pixels = resource_preflight.z_pitch_pixels;
	const uint32_t z_bytes = resource_preflight.z_bytes;
	const uint32_t z_mask = resource_preflight.z_mask;
	const bool z_tiled = resource_preflight.z_tiled;
	if (append_only && (z_offset != g_pending.z_offset ||
	    z_pitch_pixels != g_pending.z_pitch_pixels ||
	    z_bytes != g_pending.z_bytes || z_tiled != g_pending.z_tiled))
		return batch_incompatible(commands == NULL, METAL_BATCH_STORAGE, reason,
		    ATI_PM4_HOST_FALLBACK_STATE);
	const bool z_write_enabled = resource_preflight.z_write_enabled;
	const bool texture_trilinear = resource_preflight.texture_trilinear;
	const bool texture_bilinear = resource_preflight.texture_bilinear;
	const uint32_t mip_base = resource_preflight.mip_base;
	const uint32_t (&mip_offsets)[ATI_RAGE128_TEXTURE_PAIR_MIPS] =
	    resource_preflight.mip_offsets;
	const uint32_t (&mip_widths)[ATI_RAGE128_TEXTURE_PAIR_MIPS] =
	    resource_preflight.mip_widths;
	const uint32_t (&mip_heights)[ATI_RAGE128_TEXTURE_PAIR_MIPS] =
	    resource_preflight.mip_heights;
	const uint32_t tex_format = resource_preflight.tex_format;
	std::vector<MetalRenderPreflight> mixed_preflights;
	std::vector<id<MTLBuffer> > mixed_texture_buffers;
	std::vector<size_t> mixed_texture_owner;
	size_t mixed_pool_slots_used = append_only ? g_pending.texture_slots : 0u;
	if (commands != NULL) {
		mixed_preflights.resize(request_count);
		mixed_texture_buffers.resize(request_count, nil);
		mixed_texture_owner.resize(request_count);
		for (size_t draw = 0u; draw < request_count; ++draw) {
			mixed_texture_owner[draw] = draw;
			if (preflight_render(backend, requests[draw],
			        &mixed_preflights[draw]) != ATI_PM4_HOST_FALLBACK_NONE)
				return batch_incompatible(false, METAL_BATCH_TEXTURE, reason,
				    ATI_PM4_HOST_FALLBACK_STATE);
			if (!preflight_resource_ranges(requests[draw],
			        mixed_preflights[draw].full_texture_state,
			        mixed_preflights[draw].render_width,
			        mixed_preflights[draw].render_height,
			        staging_left, staging_top, staging_right, staging_bottom,
			        mixed_preflights[draw].dst_byte_offset,
			        mixed_preflights[draw].destination_surface_size,
			        &mixed_preflights[draw].resource))
				return batch_incompatible(false, METAL_BATCH_BOUNDS, reason,
				    ATI_PM4_HOST_FALLBACK_STATE);
		}
	}
	if (commands != NULL) {
		/* A mixed run may switch between independently admitted primary
		 * textures or untextured draws. Own every textured descriptor before
		 * allocation; the exact selected guest bytes are decoded into distinct
		 * retained buffers below, before any command is encoded. */
		for (size_t draw = 0u; draw < request_count; ++draw) {
			if (!mixed_preflights[draw].tex_enabled)
				continue;
			const AtiPM4HostRenderRequest *draw_request = requests[draw];
			++g_mixed_texture_descriptors;
			for (size_t earlier = 0u; earlier < draw; ++earlier) {
				if (!mixed_preflights[earlier].tex_enabled)
					continue;
				const AtiPM4HostRenderRequest *prior = requests[earlier];
				if (draw_request->prim_tex_cntl == prior->prim_tex_cntl &&
				    draw_request->prim_tex_combine == prior->prim_tex_combine &&
				    draw_request->tex_size_pitch == prior->tex_size_pitch &&
				    draw_request->tex_offset_valid == prior->tex_offset_valid &&
				    memcmp(draw_request->tex_offsets, prior->tex_offsets,
				        ATI_PM4_HOST_TEXTURE_MIPS * sizeof(uint32_t)) == 0) {
					mixed_texture_owner[draw] = mixed_texture_owner[earlier];
					break;
				}
			}
			if (mixed_texture_owner[draw] != draw) {
				++g_mixed_texture_reused;
				continue;
			}
			++g_mixed_texture_unique;
		}
		/* Keep the observer conserved at every completed mixed ownership pass, not
		 * merely at process exit; otherwise the last call could hide a missed
		 * descriptor from the next diagnostic round. */
		if (g_mixed_texture_unique + g_mixed_texture_reused !=
		    g_mixed_texture_descriptors)
			++g_mixed_texture_snapshot_conservation_failures;
	}
	MetalTextureCacheKey texture_key = {};
	texture_key.format = tex_format;
	texture_key.filter = texture_trilinear ? 5u : (texture_bilinear ? 1u : 0u);
	texture_key.mip_base = mip_base;
	texture_key.texture_width = texture_width;
	texture_key.texture_height = texture_height;
	memcpy(texture_key.mip_offsets, mip_offsets, sizeof(mip_offsets));
	memcpy(texture_key.mip_widths, mip_widths, sizeof(mip_widths));
	memcpy(texture_key.mip_heights, mip_heights, sizeof(mip_heights));
	timing.mark(METAL_TIMING_PREPARE);

	@autoreleasepool {
		id<MTLBuffer> surface = append_only ? g_pending.surface :
		    acquire_staging_buffer(
		        g_surface_buffer, g_surface_capacity, staging_surface_size);
		if (surface == nil)
			return fallback(reason, ATI_PM4_HOST_FALLBACK_RESOURCE);
		for (uint32_t row = 0u; !append_only && row < staging_height; ++row) {
			memcpy((uint8_t *)[surface contents] +
			           (size_t)row * staging_width * pixel_bytes,
			       request->vram + dst_byte_offset +
			           ((size_t)(staging_top + (int32_t)row) * dst_pitch_pixels +
			            (uint32_t)staging_left) * pixel_bytes,
			       (size_t)staging_width * pixel_bytes);
		}
		const size_t depth_bytes = full_texture_state
		    ? (size_t)staging_width * staging_height * z_bytes
		    : sizeof(uint32_t);
		id<MTLBuffer> depth = append_only ? g_pending.depth :
		    acquire_staging_buffer(g_depth_buffer, g_depth_capacity, depth_bytes);
		if (!append_only && depth != nil && full_texture_state) {
			uint8_t *linear_depth = (uint8_t *)[depth contents];
			const uint64_t uploaded = transfer_depth_staging(
			    request->vram, linear_depth, z_offset, z_pitch_pixels, z_bytes,
			    z_tiled, staging_left, staging_top, staging_right,
			    staging_bottom, true);
			++g_depth_direct_upload_calls;
			g_depth_direct_upload_bytes += uploaded;
			if (uploaded != depth_bytes)
				++g_depth_direct_upload_conservation_failures;
		} else if (!append_only && depth != nil) {
			memset([depth contents], 0, depth_bytes);
		}
		id<MTLBuffer> dummy_texture = (!preflight.tex_enabled || commands != NULL)
		    ? acquire_staging_buffer(g_dummy_texture_buffer,
		          g_dummy_texture_capacity, sizeof(uint32_t))
		    : nil;
		if (dummy_texture != nil)
			memset([dummy_texture contents], 0, sizeof(uint32_t));
		id<MTLBuffer> texture = commands != NULL ? nil : preflight.tex_enabled
		    ? acquire_texture_buffer(request, resource_preflight, texture_key)
		    : dummy_texture;
		if (depth == nil || (commands == NULL && texture == nil))
			return fallback(reason, ATI_PM4_HOST_FALLBACK_RESOURCE);
		if (commands != NULL) {
			size_t pool_slot = mixed_pool_slots_used;
			for (size_t draw = 0u; draw < request_count; ++draw) {
				if (!mixed_preflights[draw].tex_enabled) {
					if (dummy_texture == nil)
						return fallback(reason, ATI_PM4_HOST_FALLBACK_RESOURCE);
					mixed_texture_buffers[draw] = dummy_texture;
					continue;
				}
				if (mixed_texture_owner[draw] != draw) {
					mixed_texture_buffers[draw] =
					    mixed_texture_buffers[mixed_texture_owner[draw]];
					++g_mixed_texture_binding_reused;
					continue;
				}
				const MetalResourcePreflight &draw_resource =
				    mixed_preflights[draw].resource;
				mixed_texture_buffers[draw] = acquire_mixed_texture_buffer(
				    requests[draw], draw_resource, pool_slot++);
				++g_mixed_texture_binding_unique;
				if (g_mixed_texture_pool_allocations +
				        g_mixed_texture_pool_reuses + g_mixed_texture_pool_bypass +
				        g_mixed_texture_pool_failures != g_mixed_texture_pool_acquires)
					++g_mixed_texture_pool_conservation_failures;
				if (mixed_texture_buffers[draw] == nil)
					return fallback(reason, ATI_PM4_HOST_FALLBACK_RESOURCE);
			}
			mixed_pool_slots_used = pool_slot;
		}
		id<MTLCommandBuffer> command = [g_queue commandBuffer];
		if (command == nil)
			return fallback(reason, ATI_PM4_HOST_FALLBACK_RESOURCE);
		timing.mark(METAL_TIMING_UPLOAD);

		const size_t operation_count = commands != NULL
		    ? command_count : request_count;
		size_t draw_index = 0u;
		for (size_t operation = 0u; operation < operation_count; ++operation) {
			if (commands != NULL &&
			    (commands[operation].kind == ATI_PM4_HOST_COMMAND_DEPTH_CLEAR16 ||
			     commands[operation].kind == ATI_PM4_HOST_COMMAND_DEPTH_CLEAR)) {
				AtiPM4HostDepthClearRequest clear = {};
				(void)normalize_depth_clear_command(commands[operation], &clear);
				const uint8_t fill_byte = (uint8_t)clear.depth;
				const bool uniform_bytes = clear.bytes_per_pixel == 2u
				    ? ((uint16_t)clear.depth == (uint16_t)(fill_byte * 0x0101u))
				    : (clear.depth == fill_byte * 0x01010101u);
				const bool full_staging = clear.x == 0u && clear.y == 0u &&
				    clear.width == preflight.render_width &&
				    clear.height == preflight.render_height;
				if (full_staging && uniform_bytes) {
					id<MTLBlitCommandEncoder> blit = [command blitCommandEncoder];
					if (blit == nil)
						return fallback(reason, ATI_PM4_HOST_FALLBACK_RESOURCE);
					[blit fillBuffer:depth range:NSMakeRange(0u, depth_bytes)
					           value:fill_byte];
					[blit endEncoding];
				} else {
					id<MTLComputeCommandEncoder> clear_enc =
					    [command computeCommandEncoder];
					if (clear_enc == nil)
						return fallback(reason, ATI_PM4_HOST_FALLBACK_RESOURCE);
					MetalDepthClearParams clear_params = {};
					clear_params.x = clear.x;
					clear_params.y = clear.y;
					clear_params.width = clear.width;
					clear_params.height = clear.height;
					clear_params.staging_origin_x = (uint32_t)staging_left;
					clear_params.staging_origin_y = (uint32_t)staging_top;
					clear_params.pitch_pixels = staging_width;
					clear_params.z_bytes = clear.bytes_per_pixel;
					clear_params.value = clear.depth;
					[clear_enc setComputePipelineState:g_depth_clear_pipeline];
					[clear_enc setBuffer:depth offset:0 atIndex:0];
					[clear_enc setBytes:&clear_params length:sizeof(clear_params)
					            atIndex:1];
					const MTLSize threads = MTLSizeMake(8u, 8u, 1u);
					const MTLSize groups = MTLSizeMake(
					    (clear.width + 7u) / 8u,
					    (clear.height + 7u) / 8u, 1u);
					[clear_enc dispatchThreadgroups:groups
					          threadsPerThreadgroup:threads];
					[clear_enc endEncoding];
				}
				continue;
			}
			const AtiPM4HostRenderRequest *draw_request = commands != NULL
			    ? commands[operation].draw : requests[operation];
			const MetalResourcePreflight &draw_resource = commands != NULL
			    ? mixed_preflights[draw_index].resource : resource_preflight;
			id<MTLBuffer> draw_texture = commands != NULL
			    ? mixed_texture_buffers[draw_index++] : texture;
			const uint32_t draw_vc_format = draw_request->format & 0xffu;
			const uint32_t draw_dwords_per_vertex =
			    AtiRage128VCFormatDwords(draw_vc_format);
			const uint32_t draw_vertex_count =
			    draw_request->vertex_word_count / draw_dwords_per_vertex;
			id<MTLComputeCommandEncoder> encoder = [command computeCommandEncoder];
			if (encoder == nil)
				return fallback(reason, ATI_PM4_HOST_FALLBACK_RESOURCE);
			[encoder setComputePipelineState:g_pipeline];
			[encoder setBuffer:surface offset:0 atIndex:0];
			[encoder setBuffer:depth offset:0 atIndex:2];
			[encoder setBuffer:draw_texture offset:0 atIndex:3];
			for (uint32_t i = 0u; i + 2u < draw_vertex_count; i += 3u) {
				MetalTriangleParams params = {};
				float x[3], y[3], z[3], rhw[3], u[3], v[3], f[3];
				uint32_t color[3];
				for (uint32_t j = 0u; j < 3u; ++j) {
					const uint32_t *words = draw_request->vertex_words +
					    (i + j) * draw_dwords_per_vertex;
					x[j] = word_float(words[0]);
					y[j] = word_float(words[1]);
					z[j] = word_float(words[2]);
					f[j] = 1.0f;
					float components[4];
					if (draw_vc_format ==
					    ATI_RAGE128_681_VC_FORMAT_BGR_ALPHA_ST) {
						rhw[j] = word_float(words[3]);
						for (unsigned component = 0u; component < 4u; ++component)
							components[component] = word_float(words[4u + component]);
						u[j] = word_float(words[8]);
						v[j] = word_float(words[9]);
						const uint8_t b = color_component(components[0]);
						const uint8_t g = color_component(components[1]);
						const uint8_t r = color_component(components[2]);
						const uint8_t a = color_component(components[3]);
						color[j] = ((uint32_t)a << 24u) | ((uint32_t)r << 16u) |
						           ((uint32_t)g << 8u) | b;
					} else if (draw_vc_format ==
					    ATI_RAGE128_681_VC_FORMAT_BGR_ALPHA_FOG_ST) {
						rhw[j] = word_float(words[3]);
						for (unsigned component = 0u; component < 4u; ++component)
							components[component] = word_float(words[4u + component]);
						f[j] = word_float(words[8]);
						u[j] = word_float(words[9]);
						v[j] = word_float(words[10]);
						const uint8_t b = color_component(components[0]);
						const uint8_t g = color_component(components[1]);
						const uint8_t r = color_component(components[2]);
						const uint8_t a = color_component(components[3]);
						color[j] = ((uint32_t)a << 24u) | ((uint32_t)r << 16u) |
						           ((uint32_t)g << 8u) | b;
					} else if (draw_vc_format ==
					    ATI_RAGE128_681_VC_FORMAT_BGR_ALPHA_FOG) {
						rhw[j] = 1.0f;
						for (unsigned component = 0u; component < 4u; ++component)
							components[component] = word_float(words[3u + component]);
						f[j] = word_float(words[7]);
						u[j] = 0.0f;
						v[j] = 0.0f;
						const uint8_t b = color_component(components[0]);
						const uint8_t g = color_component(components[1]);
						const uint8_t r = color_component(components[2]);
						const uint8_t a = color_component(components[3]);
						color[j] = ((uint32_t)a << 24u) | ((uint32_t)r << 16u) |
						           ((uint32_t)g << 8u) | b;
					} else if (draw_vc_format ==
					    ATI_RAGE128_681_VC_FORMAT_BGR_ALPHA) {
						rhw[j] = 1.0f;
						for (unsigned component = 0u; component < 4u; ++component)
							components[component] = word_float(words[3u + component]);
						u[j] = 0.0f;
						v[j] = 0.0f;
						const uint8_t b = color_component(components[0]);
						const uint8_t g = color_component(components[1]);
						const uint8_t r = color_component(components[2]);
						const uint8_t a = color_component(components[3]);
						color[j] = ((uint32_t)a << 24u) | ((uint32_t)r << 16u) |
						           ((uint32_t)g << 8u) | b;
					} else {
						rhw[j] = word_float(words[3]);
						color[j] = words[4];
						u[j] = word_float(words[5]);
						v[j] = word_float(words[6]);
					}
				}
				const float area = (x[1] - x[0]) * (y[2] - y[0]) -
				                   (y[1] - y[0]) * (x[2] - x[0]);
				if (!isfinite(area) ||
				    AtiRage128TriangleCulled(draw_request->fpu_setup, area))
					continue;
				const float inv_area = 1.0f / area;
				const float dl0dx = -(y[2] - y[1]) * inv_area;
				const float dl1dx = -(y[0] - y[2]) * inv_area;
				const float dl2dx = -(y[1] - y[0]) * inv_area;
				const float dl0dy = (x[2] - x[1]) * inv_area;
				const float dl1dy = (x[0] - x[2]) * inv_area;
				const float dl2dy = (x[1] - x[0]) * inv_area;
				float min_x = fminf(x[0], fminf(x[1], x[2]));
				float max_x = fmaxf(x[0], fmaxf(x[1], x[2]));
				float min_y = fminf(y[0], fminf(y[1], y[2]));
				float max_y = fmaxf(y[0], fmaxf(y[1], y[2]));
				int32_t clipped_min_x, clipped_max_x, clipped_min_y, clipped_max_y;
				const uint32_t draw_sc_bottom_right =
				    draw_request->context[ATI_RAGE128_CTX_SC_BOTTOM_RIGHT];
				const uint32_t draw_render_width =
				    (draw_sc_bottom_right & 0x3fffu) + 1u;
				const uint32_t draw_render_height =
				    ((draw_sc_bottom_right >> 16u) & 0x3fffu) + 1u;
				if (!AtiRage128ClipTriangleScissor(min_x, max_x, min_y, max_y,
				        draw_render_width, draw_render_height,
				        sc_top_left, sc_bottom_right, &clipped_min_x, &clipped_max_x,
				        &clipped_min_y, &clipped_max_y))
					continue;
				params.x0 = x[0]; params.y0 = y[0];
				params.x1 = x[1]; params.y1 = y[1];
				params.x2 = x[2]; params.y2 = y[2];
				params.color0 = color[0]; params.color1 = color[1];
				params.color2 = color[2];
				params.z0 = z[0]; params.z1 = z[1]; params.z2 = z[2];
				params.rhw0 = rhw[0]; params.rhw1 = rhw[1]; params.rhw2 = rhw[2];
				params.s0 = u[0]; params.s1 = u[1]; params.s2 = u[2];
				params.t0 = v[0]; params.t1 = v[1]; params.t2 = v[2];
				params.min_x = clipped_min_x; params.min_y = clipped_min_y;
				params.width = (uint32_t)(clipped_max_x - clipped_min_x + 1);
				params.height = (uint32_t)(clipped_max_y - clipped_min_y + 1);
				params.pitch_pixels = staging_width;
				params.framebuffer_width = staging_width;
				params.texture_width = draw_resource.texture_width;
				params.texture_height = draw_resource.texture_height;
				params.staging_origin_x = (uint32_t)staging_left;
				params.staging_origin_y = (uint32_t)staging_top;
				params.texture_cntl =
				    draw_request->context[ATI_RAGE128_CTX_TEX_CNTL];
				params.misc_3d_state =
				    draw_request->context[ATI_RAGE128_CTX_MISC_3D_STATE];
				params.texture_combine = draw_request->prim_tex_combine;
				params.scale_3d_cntl = draw_request->scale_3d_cntl;
				params.z_func = z_func;
				params.z_bytes = z_bytes;
				params.z_mask = z_mask;
				const bool draw_tex_enabled =
				    (params.texture_cntl & ATI_RAGE128_TEX_CNTL_TEXTURE_EN) != 0u;
				const bool draw_alpha_enabled =
				    (params.texture_cntl & ATI_RAGE128_TEX_CNTL_ALPHA_EN) != 0u;
				const bool draw_fog_enabled =
				    (params.texture_cntl & ATI_RAGE128_TEX_CNTL_FOG_EN) != 0u;
				const bool draw_cutout_enabled =
				    draw_resource.tex_format == 3u &&
				    (params.texture_cntl &
				     ATI_RAGE128_TEX_CNTL_TEX_ALPHA_CUTOUT) != 0u;
				const bool draw_alpha_test_enabled =
				    (params.texture_cntl & ATI_RAGE128_TEX_CNTL_ALPHA_TEST_EN) != 0u;
				const bool draw_fog_table_enabled = draw_fog_enabled &&
				    (params.misc_3d_state & ATI_RAGE128_MISC_FOG_TABLE) != 0u;
				params.flags =
				    (draw_tex_enabled ? 1u : 0u) |
				    (full_texture_state ? 2u : 0u) |
				    (full_texture_state && draw_resource.z_test_enabled ? 4u : 0u) |
				    (full_texture_state && draw_resource.z_write_enabled ? 8u : 0u) |
				    (draw_alpha_enabled ? 16u : 0u) |
				    (draw_fog_enabled ? 32u : 0u) |
				    (draw_cutout_enabled ? 64u : 0u) |
				    (draw_alpha_test_enabled ? 128u : 0u) |
				    (draw_fog_table_enabled ? 256u : 0u);
				params.pixel_bytes = pixel_bytes;
				memcpy(params.mip_offsets, draw_resource.mip_offsets,
				    sizeof(params.mip_offsets));
				memcpy(params.mip_widths, draw_resource.mip_widths,
				    sizeof(params.mip_widths));
				memcpy(params.mip_heights, draw_resource.mip_heights,
				    sizeof(params.mip_heights));
				params.dsdx = dl0dx * u[0] + dl1dx * u[1] + dl2dx * u[2];
				params.dsdy = dl0dy * u[0] + dl1dy * u[1] + dl2dy * u[2];
				params.dtdx = dl0dx * v[0] + dl1dx * v[1] + dl2dx * v[2];
				params.dtdy = dl0dy * v[0] + dl1dy * v[1] + dl2dy * v[2];
				params.drdx = dl0dx * rhw[0] + dl1dx * rhw[1] + dl2dx * rhw[2];
				params.drdy = dl0dy * rhw[0] + dl1dy * rhw[1] + dl2dy * rhw[2];
				params.lod_bias = (float)(int8_t)(params.texture_cntl >> 24u) / 16.0f;
				params.mip_base = draw_resource.mip_base;
				params.texture_filter = draw_resource.texture_trilinear ? 5u
				    : (draw_resource.texture_bilinear ? 1u : 0u);
				params.clamp_s = (draw_request->prim_tex_cntl >> 8u) & 3u;
				params.clamp_t = (draw_request->prim_tex_cntl >> 11u) & 3u;
				params.constant_color = draw_request->constant_color;
				params.fpu_setup = draw_request->fpu_setup;
				params.f0 = f[0]; params.f1 = f[1]; params.f2 = f[2];
				params.fog_color =
				    draw_request->context[ATI_RAGE128_CTX_FOG_COLOR];
				if (draw_fog_table_enabled && draw_request->fog_table != NULL)
					memcpy(params.fog_table, draw_request->fog_table,
					    sizeof(params.fog_table));
				else
					memset(params.fog_table, 0, sizeof(params.fog_table));
				[encoder setBytes:&params length:sizeof(params) atIndex:1];
				const MTLSize threads = MTLSizeMake(8u, 8u, 1u);
				const MTLSize groups = MTLSizeMake(
				    (params.width + 7u) / 8u, (params.height + 7u) / 8u, 1u);
				[encoder dispatchThreadgroups:groups threadsPerThreadgroup:threads];
			}
			[encoder endEncoding];
		}
		timing.mark(METAL_TIMING_ENCODE);
		[command commit];
		if (submit_only) {
			/* Guest VRAM remains the complete replay authority until retirement.
			 * Pin the shared resources and reject all further platform rendering so
			 * no cache/staging owner can overwrite this in-flight submission. */
			if (append_only) {
				if (g_pending.command_count >= 4u)
					return fallback(reason, ATI_PM4_HOST_FALLBACK_RESOURCE);
				g_pending.commands[g_pending.command_count++] =
				    ATI_PM4_RETAIN(command);
				g_pending.commit_depth = g_pending.commit_depth ||
				    (full_texture_state && (z_write_enabled || mixed_depth_clear));
				g_pending.texture_slots = mixed_pool_slots_used;
			} else {
				g_pending.commands[0] = ATI_PM4_RETAIN(command);
				g_pending.command_count = 1u;
				g_pending.surface = ATI_PM4_RETAIN(surface);
				g_pending.depth = ATI_PM4_RETAIN(depth);
			}
			if (!append_only) {
			g_pending.vram = request->vram;
			g_pending.vram_size = request->vram_size;
			g_pending.dst_byte_offset = dst_byte_offset;
			g_pending.dst_pitch_pixels = dst_pitch_pixels;
			g_pending.pixel_bytes = pixel_bytes;
			g_pending.staging_left = staging_left;
			g_pending.staging_top = staging_top;
			g_pending.staging_right = staging_right;
			g_pending.staging_bottom = staging_bottom;
			g_pending.commit_depth =
			    full_texture_state && (z_write_enabled || mixed_depth_clear);
			g_pending.z_offset = z_offset;
			g_pending.z_pitch_pixels = z_pitch_pixels;
			g_pending.z_bytes = z_bytes;
			g_pending.z_tiled = z_tiled;
			g_pending.texture_slots = mixed_pool_slots_used;
			}
			if (reason != NULL)
				*reason = ATI_PM4_HOST_FALLBACK_NONE;
			return ATI_PM4_HOST_RENDER_HANDLED;
		}
		[command waitUntilCompleted];
		/* The GPU only touched staging so any command failure still satisfies the
		 * no-mutation fallback promise and the CPU can execute the draw once. */
		if ([command status] != MTLCommandBufferStatusCompleted)
			return fallback(reason, ATI_PM4_HOST_FALLBACK_COMMAND);
		timing.mark(METAL_TIMING_WAIT);
		for (uint32_t row = 0u; row < staging_height; ++row) {
			memcpy(request->vram + dst_byte_offset +
			           ((size_t)(staging_top + (int32_t)row) * dst_pitch_pixels +
			            (uint32_t)staging_left) * pixel_bytes,
			       (const uint8_t *)[surface contents] +
			           (size_t)row * staging_width * pixel_bytes,
			       (size_t)staging_width * pixel_bytes);
		}
		if (full_texture_state && (z_write_enabled || mixed_depth_clear)) {
			transfer_depth_staging(
			    request->vram, (uint8_t *)[depth contents], z_offset,
			    z_pitch_pixels, z_bytes, z_tiled, staging_left, staging_top,
			    staging_right, staging_bottom, false);
		}
		timing.mark(METAL_TIMING_COMMIT);
	}
	if (reason != NULL)
		*reason = ATI_PM4_HOST_FALLBACK_NONE;
	return ATI_PM4_HOST_RENDER_HANDLED;
}

AtiPM4HostRenderOutcome AtiPM4MetalRender(
	const AtiPM4HostRenderRequest *request,
	AtiPM4HostFallbackReason *reason)
{
	const AtiPM4HostRenderRequest *requests[1] = {request};
	return render_requests(ATI_PM4_HOST_BACKEND_METAL, requests, 1u, NULL, 0u, reason);
}

AtiPM4HostRenderOutcome AtiPM4MetalRenderBatch(
	const AtiPM4HostRenderRequest *const *requests,
	size_t request_count, AtiPM4HostFallbackReason *reason)
{
	register_resource_report();
	++g_batch_attempts;
	/* A combined command has one upload/encode/wait/commit lifecycle, so its
	 * truthful timing unit is the submission, not each contained draw. Keeping
	 * that unit allows the default-off observer to measure the graduated queue
	 * without silently replacing it with synchronous single-draw replay. */
	if (timing_enabled())
		++g_batch_timed;
	return render_requests(
	    ATI_PM4_HOST_BACKEND_METAL, requests, request_count, NULL, 0u, reason);
}

AtiPM4HostRenderOutcome AtiPM4MetalRenderCommands(
	const AtiPM4HostCommand *commands,
	size_t command_count, AtiPM4HostFallbackReason *reason)
{
	if (commands == NULL || command_count < 2u)
		return fallback(reason, ATI_PM4_HOST_FALLBACK_INPUT);
	const AtiPM4HostRenderRequest *first_draw = NULL;
	const AtiPM4HostRenderRequest *draws[64] = {};
	size_t draw_count = 0u, clear_count = 0u;
	for (size_t i = 0u; i < command_count; ++i) {
		if (commands[i].kind == ATI_PM4_HOST_COMMAND_DRAW) {
			if (draw_count == 64u) {
				++g_mixed_fallback;
				return fallback(reason, ATI_PM4_HOST_FALLBACK_INPUT);
			}
			if (first_draw == NULL)
				first_draw = commands[i].draw;
			draws[draw_count++] = commands[i].draw;
		} else if (commands[i].kind == ATI_PM4_HOST_COMMAND_DEPTH_CLEAR16 ||
		           commands[i].kind == ATI_PM4_HOST_COMMAND_DEPTH_CLEAR) {
			++clear_count;
		}
	}
	if (first_draw == NULL || first_draw->vram == NULL)
		return fallback(reason, ATI_PM4_HOST_FALLBACK_INPUT);
	register_resource_report();
	++g_mixed_attempts;
	const AtiPM4HostRenderOutcome outcome = render_requests(
	    ATI_PM4_HOST_BACKEND_METAL, draws, draw_count, commands, command_count, reason);
	if (outcome == ATI_PM4_HOST_RENDER_HANDLED) {
		++g_mixed_handled;
		g_mixed_commands += command_count;
		g_mixed_clears += clear_count;
	} else {
		++g_mixed_fallback;
		if (reason != NULL && *reason < ATI_PM4_HOST_FALLBACK_COUNT)
			++g_mixed_fallback_reasons[*reason];
	}
	return outcome;
}

AtiPM4HostSubmitOutcome AtiPM4MetalSubmitCommands(
	const AtiPM4HostCommand *commands,
	size_t command_count,
	AtiPM4HostFallbackReason *reason)
{
	if (commands == NULL || command_count < 2u ||
	    g_pending.command_count != 0u ||
	    timing_enabled()) {
		if (reason != NULL)
			*reason = ATI_PM4_HOST_FALLBACK_RESOURCE;
		return ATI_PM4_HOST_SUBMIT_FALLBACK;
	}
	const AtiPM4HostRenderRequest *first_draw = NULL;
	const AtiPM4HostRenderRequest *draws[64] = {};
	size_t draw_count = 0u;
	bool has_clear = false;
	for (size_t i = 0u; i < command_count; ++i) {
		if (commands[i].kind != ATI_PM4_HOST_COMMAND_DRAW) {
			has_clear = true;
			continue;
		}
		if (draw_count == 64u) {
			if (reason != NULL)
				*reason = ATI_PM4_HOST_FALLBACK_INPUT;
			return ATI_PM4_HOST_SUBMIT_FALLBACK;
		}
		if (first_draw == NULL)
			first_draw = commands[i].draw;
		draws[draw_count++] = commands[i].draw;
	}
	if (first_draw == NULL || first_draw->vram == NULL) {
		if (reason != NULL)
			*reason = ATI_PM4_HOST_FALLBACK_INPUT;
		return ATI_PM4_HOST_SUBMIT_FALLBACK;
	}
	register_resource_report();
	if (has_clear)
		++g_mixed_attempts;
	else
		++g_batch_attempts;
	const AtiPM4HostRenderOutcome outcome = render_requests(
	    ATI_PM4_HOST_BACKEND_METAL, draws, draw_count, has_clear ? commands : NULL,
	    has_clear ? command_count : 0u, reason, true);
	if (outcome != ATI_PM4_HOST_RENDER_HANDLED) {
		if (has_clear) {
			++g_mixed_fallback;
			if (reason != NULL && *reason < ATI_PM4_HOST_FALLBACK_COUNT)
				++g_mixed_fallback_reasons[*reason];
		}
		return ATI_PM4_HOST_SUBMIT_FALLBACK;
	}
	if (has_clear) {
		++g_mixed_handled;
		g_mixed_commands += command_count;
		for (size_t i = 0u; i < command_count; ++i)
			g_mixed_clears +=
			    commands[i].kind == ATI_PM4_HOST_COMMAND_DEPTH_CLEAR16 ||
			    commands[i].kind == ATI_PM4_HOST_COMMAND_DEPTH_CLEAR;
	}
	return ATI_PM4_HOST_SUBMIT_PENDING;
}

AtiPM4HostSubmitOutcome AtiPM4MetalAppendCommands(
	const AtiPM4HostCommand *commands,
	size_t command_count, AtiPM4HostFallbackReason *reason)
{
	if (commands == NULL || command_count < 2u ||
	    g_pending.command_count == 0u || g_pending.command_count >= 4u ||
	    timing_enabled()) {
		if (reason != NULL)
			*reason = ATI_PM4_HOST_FALLBACK_RESOURCE;
		return ATI_PM4_HOST_SUBMIT_FALLBACK;
	}
	const AtiPM4HostRenderRequest *first_draw = NULL;
	const AtiPM4HostRenderRequest *draws[64] = {};
	size_t draw_count = 0u;
	bool has_clear = false;
	for (size_t i = 0u; i < command_count; ++i) {
		if (commands[i].kind != ATI_PM4_HOST_COMMAND_DRAW) {
			has_clear = true;
			continue;
		}
		if (draw_count == 64u) {
			if (reason != NULL)
				*reason = ATI_PM4_HOST_FALLBACK_INPUT;
			return ATI_PM4_HOST_SUBMIT_FALLBACK;
		}
		if (first_draw == NULL)
			first_draw = commands[i].draw;
		draws[draw_count++] = commands[i].draw;
	}
	if (first_draw == NULL || first_draw->vram == NULL) {
		if (reason != NULL)
			*reason = ATI_PM4_HOST_FALLBACK_INPUT;
		return ATI_PM4_HOST_SUBMIT_FALLBACK;
	}
	register_resource_report();
	if (has_clear)
		++g_mixed_attempts;
	else
		++g_batch_attempts;
	const AtiPM4HostRenderOutcome outcome = render_requests(
	    ATI_PM4_HOST_BACKEND_METAL, draws, draw_count, commands, command_count,
	    reason, true, true);
	if (outcome != ATI_PM4_HOST_RENDER_HANDLED) {
		if (has_clear) {
			++g_mixed_fallback;
			if (reason != NULL && *reason < ATI_PM4_HOST_FALLBACK_COUNT)
				++g_mixed_fallback_reasons[*reason];
		}
		return ATI_PM4_HOST_SUBMIT_FALLBACK;
	}
	if (has_clear) {
		++g_mixed_handled;
		g_mixed_commands += command_count;
		for (size_t i = 0u; i < command_count; ++i)
			g_mixed_clears +=
			    commands[i].kind == ATI_PM4_HOST_COMMAND_DEPTH_CLEAR16 ||
			    commands[i].kind == ATI_PM4_HOST_COMMAND_DEPTH_CLEAR;
	}
	return ATI_PM4_HOST_SUBMIT_PENDING;
}

AtiPM4HostRenderOutcome AtiPM4MetalRetireCommands(
	AtiPM4HostFallbackReason *reason)
{
	if (g_pending.command_count == 0u)
		return fallback(reason, ATI_PM4_HOST_FALLBACK_INPUT);
	bool completed = true;
	for (size_t i = 0u; i < g_pending.command_count; ++i) {
		[g_pending.commands[i] waitUntilCompleted];
		completed = completed && [g_pending.commands[i] status] ==
		    MTLCommandBufferStatusCompleted;
	}
	if (completed) {
		const uint32_t width = (uint32_t)(
		    g_pending.staging_right - g_pending.staging_left + 1);
		for (int32_t y = g_pending.staging_top;
		     y <= g_pending.staging_bottom; ++y) {
			memcpy(g_pending.vram + g_pending.dst_byte_offset +
			           ((size_t)y * g_pending.dst_pitch_pixels +
			            (uint32_t)g_pending.staging_left) * g_pending.pixel_bytes,
			       (const uint8_t *)[g_pending.surface contents] +
			           (size_t)(y - g_pending.staging_top) * width *
			               g_pending.pixel_bytes,
			       (size_t)width * g_pending.pixel_bytes);
		}
		if (g_pending.commit_depth) {
			transfer_depth_staging(
			    g_pending.vram, (uint8_t *)[g_pending.depth contents],
			    g_pending.z_offset, g_pending.z_pitch_pixels,
			    g_pending.z_bytes, g_pending.z_tiled, g_pending.staging_left,
			    g_pending.staging_top, g_pending.staging_right,
			    g_pending.staging_bottom, false);
		}
	}
	for (size_t i = 0u; i < g_pending.command_count; ++i)
		ATI_PM4_RELEASE(g_pending.commands[i]);
	ATI_PM4_RELEASE(g_pending.surface);
	ATI_PM4_RELEASE(g_pending.depth);
	g_pending = MetalPendingCommit();
	if (!completed)
		return fallback(reason, ATI_PM4_HOST_FALLBACK_COMMAND);
	if (reason != NULL)
		*reason = ATI_PM4_HOST_FALLBACK_NONE;
	return ATI_PM4_HOST_RENDER_HANDLED;
}

bool AtiPM4MetalReset(void)
{
	/* A reset must never abandon a command that still owns the old generation's
	 * VRAM pointer. The emulator retires that work first; fail closed if a future
	 * caller violates the ordering instead of publishing into reset guest state. */
	if (g_pending.command_count != 0u)
		return false;
	ATI_PM4_RELEASE(g_surface_buffer);
	ATI_PM4_RELEASE(g_depth_buffer);
	ATI_PM4_RELEASE(g_dummy_texture_buffer);
	ATI_PM4_RELEASE(g_texture_cache_buffer);
	g_surface_buffer = nil;
	g_depth_buffer = nil;
	g_dummy_texture_buffer = nil;
	g_texture_cache_buffer = nil;
	g_surface_capacity = 0u;
	g_depth_capacity = 0u;
	g_dummy_texture_capacity = 0u;
	g_texture_cache_capacity = 0u;
	g_texture_cache_raw_offset = 0u;
	g_texture_cache_raw_size = 0u;
	g_texture_cache_valid = false;
	for (size_t i = 0u; i < 256u; ++i) {
		ATI_PM4_RELEASE(g_mixed_texture_pool[i]);
		g_mixed_texture_pool[i] = nil;
		g_mixed_texture_pool_capacity[i] = 0u;
	}
	g_mixed_texture_pool_slots = 0u;
	g_mixed_texture_pool_bytes = 0u;
	return true;
}

void AtiPM4MetalShutdown(void)
{
	if (!AtiPM4MetalReset())
		return;
	ATI_PM4_RELEASE(g_depth_clear_pipeline);
	ATI_PM4_RELEASE(g_pipeline);
	ATI_PM4_RELEASE(g_queue);
	ATI_PM4_RELEASE(g_device);
	g_depth_clear_pipeline = nil;
	g_pipeline = nil;
	g_queue = nil;
	g_device = nil;
	g_available = false;
	g_initialized = false;
}
