/*
 * dev_ati_rage128_probe.h - Rage 128 BAR2 traffic census for issue #331.
 *
 * The disk ATY,Rage128Pk driver was measured scanning `assigned-addresses`
 * for PCI config register 0x18 (BAR2).  NewSheep exposed only BAR0/BAR1, so
 * the driver's fallback returned effective address 0x00060000 and real
 * register writes landed in identity-mapped RAM.  This default-off device
 * gives that measured BAR2 lookup a real, non-destructive 16 KiB aperture.
 *
 * This is deliberately NOT a general Rage 128 register model. The default
 * census returns all-ones absent-device values, observes writes without
 * readback, and raises no interrupt. Source-backed bounded semantics below
 * never imply neighboring register state.
 * It retains a bounded first-access trace plus per-dword counts and last-write
 * values; it is not a complete ordered bus trace.
 * The production NewSheep display ABI remains on its existing BAR1.
 *
 * The 0x88000000 base and 16 KiB span are capture-topology choices, not
 * measured real-iMac resource values. The base is outside NewSheep's RAM,
 * framebuffer, and machine-I/O ranges; the QEMU ati-vga experiment uses the
 * same base/span, but QEMU is not a Mac OS 9 Rage128Pro behavioral oracle.
 * Real-hardware validation remains required before promoting this resource.
 */

#ifndef DEV_ATI_RAGE128_PROBE_H
#define DEV_ATI_RAGE128_PROBE_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define ATI_RAGE128_BAR2_BASE 0x88000000u
#define ATI_RAGE128_BAR2_SIZE 0x00004000u
#define ATI_RAGE128_BAR2_DWORDS (ATI_RAGE128_BAR2_SIZE / 4u)
#define ATI_RAGE128_TRACE_CAP 64u
#define ATI_RAGE128_ACCESS_RING_CAP 256u
#define ATI_RAGE128_PLL_XCLK_CNTL 0x0du
#define ATI_RAGE128_GEN_INT_CNTL 0x0040u
#define ATI_RAGE128_GEN_INT_STATUS 0x0044u
#define ATI_RAGE128_CRTC_VBLANK_INT 0x00000001u
#define ATI_RAGE128_CONFIG_REG_1_BASE 0x010cu
#define ATI_RAGE128_CONFIG_REG_APER_SIZE 0x0110u
#define ATI_RAGE128_REGISTER_APERTURE_SIZE 0x00002000u
#define ATI_RAGE128_BM_QUEUE_STATUS 0x0a10u
#define ATI_RAGE128_BM_QUEUE_STATUS_RESET 0x00802222u
#define ATI_RAGE128_PM4_STAT 0x07b8u
#define ATI_RAGE128_PM4_STAT_IDLE 0x000000c0u
#define ATI_RAGE128_PM4_VC_FPU_SETUP 0x071cu
#define ATI_RAGE128_PM4_VC_FPU_SETUP_BOTH_GOURAUD 0x0000415eu
#define ATI_RAGE128_FPU_SETUP_3D_EN 0x00000002u
#define ATI_RAGE128_FPU_SETUP_COLOR_MASK 0x0000000cu
#define ATI_RAGE128_FPU_SETUP_SUBPIX_8 0x00000010u
#define ATI_RAGE128_FPU_SETUP_FRONT_MASK 0x00000060u
#define ATI_RAGE128_FPU_SETUP_FRONT_SOLID 0x00000040u
#define ATI_RAGE128_FPU_SETUP_ALPHA_GOURAUD 0x00000100u
#define ATI_RAGE128_FPU_SETUP_BACK_MASK 0x00006000u
#define ATI_RAGE128_FPU_SETUP_BACK_SOLID 0x00004000u
#define ATI_RAGE128_COMBINE_PS_REPLACE_RGB_MOD_A 0x0418d040u
#define ATI_RAGE128_COMBINE_MODULATE 0x0418d043u
#define ATI_RAGE128_COMBINE_REPLACE 0x0400d040u
#define ATI_RAGE128_COMBINE_DECAL 0x0000d404u
#define ATI_RAGE128_COMBINE_GL_DECAL 0x04189049u
#define ATI_RAGE128_COMBINE_BLEND_CONST 0x0418c105u
#define ATI_RAGE128_COMBINE_MODULATE_CONST 0x0418d143u
#define ATI_RAGE128_COMBINE_MODULATE_CONST_ALL 0x1418d143u
#define ATI_RAGE128_GUI_STAT 0x1740u
#define ATI_RAGE128_GUI_STAT_IDLE 0x00000040u
#define ATI_RAGE128_PC_GUI_CTLSTAT 0x1748u
#define ATI_RAGE128_PC_GUI_CTLSTAT_RESET 0x00000000u
#define ATI_RAGE128_PC_PURGE_GUI 0x00000100u
#define ATI_RAGE128_FLUSH_7 0x171cu
#define ATI_RAGE128_SCALE_3D_CNTL 0x1a00u
#define ATI_RAGE128_SCALE_TEX_MAP_AEN 0x40000000u
#define ATI_RAGE128_SCALE_SRC_3D_SEL 0x80000000u
#define ATI_RAGE128_FOG_TABLE_INDEX 0x1a14u
#define ATI_RAGE128_FOG_TABLE_DATA 0x1a18u
#define ATI_RAGE128_FOG_TABLE_ENTRIES 256u
#define ATI_RAGE128_DP_WRITE_MSK 0x16ccu
#define ATI_RAGE128_DP_WRITE_MSK_ALL 0xffffffffu
#define ATI_RAGE128_MC_SRC1_CNTL 0x19d8u
#define ATI_RAGE128_MC_SRC1_SECONDARY_TEX_EN (1u << 29u)
#define ATI_RAGE128_SETUP_CNTL_PM4 0x1bd4u
#define ATI_RAGE128_CONSTANT_COLOR_C 0x1d34u
#define ATI_RAGE128_SEC_TEX_CNTL_C 0x1d00u
#define ATI_RAGE128_STEN_REF_MASK_C 0x1d40u
#define ATI_RAGE128_PLANE_3D_MASK_C 0x1d44u
#define ATI_RAGE128_STEN_DISABLED_MASK 0xff000000u
#define ATI_RAGE128_PLANE_3D_ALL 0xffffffffu
#define ATI_RAGE128_PCI_GART_PAGE 0x017cu
#define ATI_RAGE128_PM4_IW_INDOFF 0x0738u
#define ATI_RAGE128_PM4_IW_INDSIZE 0x073cu
#define ATI_RAGE128_PM4_FIFO_LO 0x1000u
#define ATI_RAGE128_PM4_FIFO_HI 0x1004u
/* Exact sizes are more useful than broad buckets when a new Apple NDRV family
 * appears. Bound retained telemetry, not the guest's valid command stream. */
#define ATI_RAGE128_PM4_INDSIZE_HIST_SLOTS 16u
#define ATI_RAGE128_DEFAULT_OFFSET 0x16e0u
#define ATI_RAGE128_DEFAULT_PITCH 0x16e4u
#define ATI_RAGE128_DEFAULT_SC_BOTTOM_RIGHT 0x16e8u
#define ATI_RAGE128_CLR_CMP_CNTL 0x15c0u
#define ATI_RAGE128_CLR_CMP_CLR 0x15c4u
#define ATI_RAGE128_CLR_CMP_DST 0x15c8u
#define ATI_RAGE128_CLR_CMP_MSK 0x15ccu
#define ATI_RAGE128_SC_LEFT 0x1640u
#define ATI_RAGE128_SC_RIGHT 0x1644u
#define ATI_RAGE128_SC_TOP 0x1648u
#define ATI_RAGE128_SC_BOTTOM 0x164cu
#define ATI_RAGE128_SC_TOP_LEFT 0x16ecu
#define ATI_RAGE128_SC_BOTTOM_RIGHT 0x16f0u
#define ATI_RAGE128_DP_DATATYPE 0x16c4u
#define ATI_RAGE128_HOST_BIG_ENDIAN_EN (1u << 29)
#define ATI_RAGE128_DST_PITCH_OFFSET_C 0x1c80u
#define ATI_RAGE128_3D_CONTEXT_DWORDS 12u
#define ATI_RAGE128_PRIM_TEX_CNTL_C 0x1cb0u
#define ATI_RAGE128_PRIM_TEX_DWORDS 14u
#define ATI_RAGE128_SEC_TEX_CNTL_C 0x1d00u
#define ATI_RAGE128_SEC_TEX_DWORDS 13u
#define ATI_RAGE128_681_VC_FORMAT_ALPHA_ST 0x00000085u
#define ATI_RAGE128_681_VC_FORMAT_BGR_ALPHA_ST 0x00000087u
#define ATI_RAGE128_681_VC_FORMAT_BGR_ALPHA 0x00000006u
#define ATI_RAGE128_681_VC_FORMAT_BGR_ALPHA_FOG 0x00000026u
#define ATI_RAGE128_681_VC_FORMAT_BGR_ALPHA_FOG_ST 0x000000a7u
#define ATI_RAGE128_TEX_CNTL_TEXTURE_EN 0x00000010u
#define ATI_RAGE128_TEX_CNTL_FOG_EN 0x00000080u
#define ATI_RAGE128_TEX_CNTL_ALPHA_EN 0x00000200u
#define ATI_RAGE128_TEX_CNTL_ALPHA_TEST_EN 0x00000400u
#define ATI_RAGE128_TEX_CNTL_TEX_ALPHA_CUTOUT 0x00002000u
#define ATI_RAGE128_MISC_FOG_TABLE 0x00004000u
#define ATI_RAGE128_681_VC_CNTL_TRI_LIST3_RING 0x00030034u
#define ATI_RAGE128_PM4_TRI_SHAPE_SLOTS 16u
#define ATI_RAGE128_PM4_SAMPLE_SLOTS 5u
#define ATI_RAGE128_PM4_SAMPLE_WORDS 12u
#define ATI_RAGE128_PM4_PAINT_MAX_RECTS 64u
#define ATI_RAGE128_PM4_PAINT_DECISION_SLOTS 128u
#define ATI_RAGE128_PM4_PAINT_DECISION_FORMAT_CAP 65536u
#define ATI_RAGE128_TEXTURE_PAIR_MIPS 11u
#define ATI_RAGE128_TEXTURE_PAIR_SAMPLES 4u
#define ATI_RAGE128_PM4_PAINT_MULTI_LENGTH_SLOTS 8u
/* The first explicit/default examples are sufficient positive controls. Keep
 * this small because the device is embedded in a stack-heavy standalone test;
 * family/length histograms retain every later packet without sample growth. */
#define ATI_RAGE128_PM4_PAINT_MULTI_SAMPLES 2u
#define ATI_RAGE128_PM4_HOSTDATA_LENGTH_SLOTS 64u
#define ATI_RAGE128_PM4_HOSTDATA_LAYOUT_SAMPLES 12u
#define ATI_RAGE128_PM4_HOSTDATA_GENERAL_SAMPLES 8u
#define ATI_RAGE128_PM4_HOSTDATA_CANDIDATE_SAMPLES 4u
#define ATI_RAGE128_PM4_HOSTDATA_PREFIX_WORDS 12u
#define ATI_RAGE128_PM4_HOSTDATA_LARGE_SAMPLES 8u
#define ATI_RAGE128_PM4_HOSTDATA_TAIL522_SAMPLES 4u
#define ATI_RAGE128_PM4_HOSTDATA2058_REJECT_SAMPLES 8u
#define ATI_RAGE128_PM4_HOSTDATA8202_REJECT_SAMPLES 8u
/* Compact FormatStats is an 8-KiB interface. Device rings retain more evidence;
 * disclose the bounded oldest-retained view rather than silently truncating it. */
#define ATI_RAGE128_PM4_HOSTDATA_LARGE_FORMAT_SAMPLES 4u
#define ATI_RAGE128_PM4_HOSTDATA_TAIL522_FORMAT_SAMPLES 2u
#define ATI_RAGE128_LOWER_HOSTDATA_FAMILIES 2u
#define ATI_RAGE128_LOWER_HOSTDATA_RING_SLOTS 16u
#define ATI_RAGE128_LOWER_HOSTDATA_MAX_WORDS 138u
#define ATI_RAGE128_LOWER_TEX_WRITE_SLOTS 64u
#define ATI_RAGE128_LOWER_TEX_TIMEOUT_PACKETS 4096u
#define ATI_RAGE128_LOWER_HOSTDATA_FORMAT_CAP 65536u
#define ATI_RAGE128_C208_HISTORY_SLOTS 32u
#define ATI_RAGE128_C208_JOIN_SAMPLES 16u
#define ATI_RAGE128_PRESENT_COPY_SLOTS 32u
#define ATI_RAGE128_PRESENT_INTERVAL_SLOTS 16u
#define ATI_RAGE128_PRIM_SINK_REASONS 14u

struct AtiRage128PrimSinkLedger {
	uint64_t calls, accepted, rejected;
	uint64_t reason[ATI_RAGE128_PRIM_SINK_REASONS];
	uint64_t mutation[ATI_RAGE128_PRIM_SINK_REASONS][4];
	uint16_t first_reason_mask;
};

static inline void AtiRage128PrimSinkAccept(AtiRage128PrimSinkLedger *ledger)
{
	if (ledger == NULL)
		return;
	if (ledger->accepted != UINT64_MAX)
		ledger->accepted++;
	/* calls is a completion count, not an entry count. An atexit observer may
	 * overlap rendering; it must not classify that in-flight callback as lost. */
	if (ledger->calls != UINT64_MAX)
		ledger->calls++;
}

static inline bool AtiRage128PrimSinkReject(
	AtiRage128PrimSinkLedger *ledger, unsigned reason, unsigned mutation,
	bool *first)
{
	if (first != NULL)
		*first = false;
	if (ledger == NULL || reason >= ATI_RAGE128_PRIM_SINK_REASONS)
		return false;
	if (ledger->rejected != UINT64_MAX)
		ledger->rejected++;
	if (ledger->reason[reason] != UINT64_MAX)
		ledger->reason[reason]++;
	if (ledger->mutation[reason][mutation & 3u] != UINT64_MAX)
		ledger->mutation[reason][mutation & 3u]++;
	const uint16_t bit = (uint16_t)(1u << reason);
	if ((ledger->first_reason_mask & bit) == 0u) {
		ledger->first_reason_mask |= bit;
		if (first != NULL)
			*first = true;
	}
	/* Publish completion only after the reject reason and mutation class exist,
	 * so every counted call has exactly one terminal classification. */
	if (ledger->calls != UINT64_MAX)
		ledger->calls++;
	return false;
}

static inline bool AtiRage128PrimSinkConserves(
	const AtiRage128PrimSinkLedger *ledger)
{
	if (ledger == NULL || ledger->calls != ledger->accepted + ledger->rejected)
		return false;
	uint64_t reasons = 0u, mutations = 0u;
	for (unsigned reason = 0u; reason < ATI_RAGE128_PRIM_SINK_REASONS; ++reason) {
		reasons += ledger->reason[reason];
		for (unsigned mutation = 0u; mutation < 4u; ++mutation)
			mutations += ledger->mutation[reason][mutation];
	}
	return reasons == ledger->rejected && mutations == ledger->rejected;
}

enum AtiRage128DPDatatypeProvenance {
	ATI_RAGE128_DP_DATATYPE_RESET = 0,
	ATI_RAGE128_DP_DATATYPE_MMIO = 1,
	ATI_RAGE128_DP_DATATYPE_TYPE0 = 2
};
#define ATI_R100_CP_TRACE_WORDS 32u
#define ATI_R100_CP_IB_CAPTURE_WORDS 1024u
#define ATI_R100_CP_LAUNCH_TRACE_SLOTS 16u
#define ATI_R100_CP_GART_SNAPSHOT_PAGES 8u
#define ATI_R100_CP_GART_RUNS 4u
#define ATI_R100_CP_LAUNCH_PREFIX_WORDS 16u
#define ATI_R100_CP_FENCE_TIMELINE_SLOTS 64u
#define ATI_R100_DECISION_TIMELINE_SLOTS 256u
#define ATI_R100_DECISION_TIMELINE_FORMAT_CAP 131072u
#define ATI_R100_SIZE20_TIMELINE_SLOTS 128u
#define ATI_R100_SIZE20_TIMELINE_FORMAT_CAP 32768u
#define ATI_R100_TRIPLET_FAMILY_SLOTS 64u
#define ATI_R100_CP_REJECT_SLOTS 64u
#define ATI_R100_CP_REJECT_PREFIX_WORDS 16u
#define ATI_R100_CP_IB46_WORDS 46u
#define ATI_R100_CP_IB42_WORDS 42u
#define ATI_R100_CP_IB18_WORDS 18u
#define ATI_R100_CP_IB20_WORDS 20u
#define ATI_R100_CP_IB20_SLOTS 16u
#define ATI_R100_CP_IB102_WORDS 102u
#define ATI_R100_CP_IB8_WORDS 8u
#define ATI_R100_CP_IB522_WORDS 522u
#define ATI_R100_CP_IB3910_WORDS 3910u
#define ATI_R100_CP_IB3910_CONTROL_SLOTS 64u
#define ATI_R100_CP_IB3910_CONTROL_WORDS 11u
#define ATI_R100_CP_OVERSIZE_MAX_WORDS 4096u
#define ATI_R100_CP_OVERSIZE_SLOTS 32u
#define ATI_R100_CP_OVERSIZE_EDGE_WORDS 16u
/* The observed clipped HOSTDATA header plus nine controls occupy words 0..9.
 * Keying them keeps changing pixels in one diagnostic family; this is not a
 * claim that every HOSTDATA layout uses the same prefix. */
#define ATI_R100_CP_OVERSIZE_KEY_WORDS 10u
#define ATI_R100_PAINT_REJECT_REASONS 7u
#define ATI_R100_PAINT_REJECT_GUI 0u
#define ATI_R100_PAINT_REJECT_DST 1u
#define ATI_R100_PAINT_REJECT_COLOR 2u
#define ATI_R100_PAINT_REJECT_RECT 3u
#define ATI_R100_PAINT_REJECT_STATE 4u
#define ATI_R100_PAINT_REJECT_NO_SINK 5u
#define ATI_R100_PAINT_REJECT_SINK_FALSE 6u

/* Diagnostic-only size-8 rejection causes. Multiple malformed fields may be
 * present, so these are bits rather than a synthetic first-failure enum. */
#define ATI_R100_COPY8_REASON_CONTROL       0x0001u
#define ATI_R100_COPY8_REASON_SURFACE       0x0002u
#define ATI_R100_COPY8_REASON_SURFACE_RANGE 0x0004u
#define ATI_R100_COPY8_REASON_ROP           0x0008u
#define ATI_R100_COPY8_REASON_TRAILER       0x0010u
#define ATI_R100_COPY8_REASON_ZERO_GEOMETRY 0x0020u
#define ATI_R100_COPY8_REASON_SOURCE_BOUNDS 0x0040u
#define ATI_R100_COPY8_REASON_DEST_BOUNDS   0x0080u
#define ATI_R100_COPY8_REASON_GUI           0x0100u
#define ATI_R100_COPY8_REASON_SRC_ENDIAN    0x0200u
#define ATI_R100_COPY8_REASON_DST_ENDIAN    0x0400u
#define ATI_R100_COPY8_REASON_NO_SINK       0x0800u
#define ATI_R100_COPY8_REASON_SINK_FALSE    0x1000u

/* Diagnostic-only size-20 causes. Structural validity and catalog membership
 * are deliberately separate: a new well-formed close band is evidence to
 * review, not permission to widen the six measured execution families. */
#define ATI_R100_SIZE20_REASON_HEADER        0x0001u
#define ATI_R100_SIZE20_REASON_CONTROL       0x0002u
#define ATI_R100_SIZE20_REASON_SURFACE       0x0004u
#define ATI_R100_SIZE20_REASON_SURFACE_RANGE 0x0008u
#define ATI_R100_SIZE20_REASON_STATE         0x0010u
#define ATI_R100_SIZE20_REASON_TRAILER       0x0020u
#define ATI_R100_SIZE20_REASON_GUI           0x0040u
#define ATI_R100_SIZE20_REASON_SRC_ENDIAN    0x0080u
#define ATI_R100_SIZE20_REASON_DST_ENDIAN    0x0100u
#define ATI_R100_SIZE20_REASON_STRUCTURE     0x0200u
#define ATI_R100_SIZE20_REASON_CATALOG       0x0400u
#define ATI_R100_SIZE20_REASON_NO_SINK       0x0800u
#define ATI_R100_SIZE20_REASON_SINK_FALSE    0x1000u

typedef void (*AtiRage128ProbeIRQFn)(void *opaque, bool asserted);
typedef void (*AtiRage128ProbeCursorFn)(void *opaque, int16_t x, int16_t y, bool visible);
typedef bool (*AtiRage128ProbeReadLE32Fn)(void *opaque, uint32_t phys_addr,
                                          uint32_t *value);
typedef bool (*AtiRage128ProbeWriteLE32Fn)(void *opaque, uint32_t phys_addr,
                                           uint32_t value);
typedef bool (*AtiRage128ProbeGartBaseFn)(void *opaque, uint32_t *phys_addr);
typedef bool (*AtiR100Hostdata15BltFn)(
    void *opaque, uint32_t dst_vram_offset, uint32_t dst_pitch_bytes,
    uint16_t dst_x, uint16_t dst_y, uint16_t width, uint16_t height,
    const uint32_t *cp_logical_words, uint32_t word_count,
    uint32_t write_mask, uint8_t host_data_swap, uint8_t dst_endian);
typedef bool (*AtiR100Hostdata32BltFn)(
    void *opaque, uint32_t dst_vram_offset, uint32_t dst_pitch_bytes,
    uint16_t dst_x, uint16_t dst_y, uint16_t width, uint16_t height,
    const uint32_t *cp_logical_words, uint32_t word_count,
    uint32_t write_mask, uint8_t host_data_swap, uint8_t dst_endian);
typedef bool (*AtiR100Mono15BltFn)(
    void *opaque, uint32_t dst_vram_offset, uint32_t dst_pitch_bytes,
    uint16_t dst_x, uint16_t dst_y, uint16_t width, uint16_t height,
    const uint32_t *row_words, uint32_t row_count, uint16_t foreground,
    uint16_t background, uint8_t host_data_swap, uint8_t dst_endian);
typedef bool (*AtiR100Mono32BltFn)(
    void *opaque, uint32_t dst_vram_offset, uint32_t dst_pitch_bytes,
    uint16_t dst_x, uint16_t dst_y, uint16_t width, uint16_t height,
    const uint32_t *row_words, uint32_t row_count, uint32_t foreground,
    uint32_t background, uint8_t host_data_swap, uint8_t dst_endian);
typedef bool (*AtiR100Paint15Fn)(
    void *opaque, uint32_t dst_vram_offset, uint32_t dst_pitch_bytes,
    uint16_t dst_x, uint16_t dst_y, uint16_t width, uint16_t height,
    uint16_t color);
typedef bool (*AtiR100Paint32Fn)(
    void *opaque, uint32_t dst_vram_offset, uint32_t dst_pitch_bytes,
    uint16_t dst_x, uint16_t dst_y, uint16_t width, uint16_t height,
    uint32_t color);
struct AtiR100PaintRect15 {
	uint16_t x, y, width, height;
};
typedef bool (*AtiR100PaintMulti15Fn)(
    void *opaque, uint32_t dst_vram_offset, uint32_t dst_pitch_bytes,
    uint16_t color, const AtiR100PaintRect15 *rects, uint32_t rect_count);
struct AtiR100PaintRect32 {
	uint16_t x, y, width, height;
};
typedef bool (*AtiR100PaintMulti32Fn)(
    void *opaque, uint32_t dst_vram_offset, uint32_t dst_pitch_bytes,
    uint32_t color, const AtiR100PaintRect32 *rects, uint32_t rect_count);
typedef bool (*AtiR100HiddenClear32Fn)(
    void *opaque, uint32_t dst_vram_offset, uint32_t dst_pitch_bytes,
    uint16_t width, uint16_t height, uint32_t color);
typedef bool (*AtiR100HiddenCopy32Fn)(
    void *opaque, uint32_t src_vram_offset, uint32_t src_pitch_bytes,
    uint32_t dst_vram_offset, uint32_t dst_pitch_bytes,
    uint16_t src_x, uint16_t src_y, uint16_t dst_x, uint16_t dst_y,
    uint16_t width, uint16_t height, uint8_t src_endian,
    uint8_t dst_endian);
typedef bool (*AtiR100TransBlt15Fn)(
    void *opaque, uint32_t src_vram_offset, uint32_t src_pitch_bytes,
    uint32_t dst_vram_offset, uint32_t dst_pitch_bytes,
    uint16_t src_x, uint16_t src_y, uint16_t dst_x, uint16_t dst_y,
    uint16_t width, uint16_t height, uint32_t compare_mask,
    uint32_t source_reference, uint8_t src_endian, uint8_t dst_endian);
typedef bool (*AtiR100TransBlt32Fn)(
    void *opaque, uint32_t src_vram_offset, uint32_t src_pitch_bytes,
    uint32_t dst_vram_offset, uint32_t dst_pitch_bytes,
    uint16_t src_x, uint16_t src_y, uint16_t dst_x, uint16_t dst_y,
    uint16_t width, uint16_t height, uint32_t compare_mask,
    uint32_t source_reference, uint8_t src_endian, uint8_t dst_endian);
typedef bool (*AtiR100BulkHostdataFn)(
    void *opaque, uint32_t dst_vram_offset, uint32_t dst_pitch_bytes,
    uint16_t dst_x, uint16_t dst_y, uint16_t width, uint16_t height,
    uint16_t clip_left, uint16_t clip_top, uint16_t clip_right,
    uint16_t clip_bottom, uint8_t bytes_per_pixel,
    const uint32_t *cp_logical_words, uint32_t word_count,
    uint8_t host_data_swap, uint8_t dst_endian);
/* #2660 generalised solid fill: any DEFAULT_PITCH stride, 1/2/4 bytes per
 * pixel. `color` is the logical pixel (8-bit index, xRGB1555, 00RRGGBB). */
typedef bool (*AtiRage128ProbeFillAnyFn)(void *opaque, uint32_t byte_offset,
                                         uint32_t pitch_pixels,
                                         uint32_t bytes_per_pixel, uint32_t x,
                                         uint32_t y, uint32_t width,
                                         uint32_t height, uint32_t color);
/* #2660 Dn mono 8x8 brush at any depth (see AtiPM4MonoInvert). */
typedef bool (*AtiRage128ProbeMonoInvertAnyFn)(void *opaque, uint32_t offset,
                                               uint32_t pitch_pixels,
                                               uint32_t bytes_per_pixel,
                                               uint32_t x, uint32_t y,
                                               uint32_t width, uint32_t height,
                                               uint32_t bitmap0, uint32_t bitmap1);
/* #2660 general raster sink: hands the device the guest-visible VRAM
 * aperture (APER0, shared with scanout) so ati_r128_raster.h can execute ROP3,
 * mono-pattern PAINT and mono/colour HOST_DATA blits. False when the aperture
 * is not mapped; the device then refuses the operation as "sink". */
typedef bool (*AtiRage128ProbeVramFn)(void *opaque, uint8_t **base, size_t *size);
typedef bool (*AtiRage128ProbeFill32Fn)(void *opaque, uint32_t byte_offset,
                                        uint32_t pitch_pixels, uint32_t x,
                                        uint32_t y, uint32_t width,
                                        uint32_t height, uint32_t color);
enum AtiRage128ProbeDepthClearDisposition {
	ATI_RAGE128_DEPTH_CLEAR_REJECTED = 0,
	ATI_RAGE128_DEPTH_CLEAR_EXECUTED,
	ATI_RAGE128_DEPTH_CLEAR_DEFERRED
};
typedef AtiRage128ProbeDepthClearDisposition (*AtiRage128ProbeDepthClear16Fn)(
    void *opaque, uint32_t byte_offset, uint32_t pitch_pixels, bool tiled,
    uint16_t x, uint16_t y, uint16_t width, uint16_t height,
    uint16_t depth);
typedef AtiRage128ProbeDepthClearDisposition (*AtiRage128ProbeDepthClearFn)(
    void *opaque, uint32_t byte_offset, uint32_t pitch_pixels,
    uint32_t bytes_per_pixel, bool tiled,
    uint16_t x, uint16_t y, uint16_t width, uint16_t height,
    uint32_t depth);
typedef bool (*AtiRage128ProbeCopy32Fn)(void *opaque, uint32_t src_offset,
                                        uint32_t src_pitch_pixels,
                                        uint32_t dst_offset,
                                        uint32_t dst_pitch_pixels,
                                        uint32_t bytes_per_pixel,
                                        uint32_t src_x, uint32_t src_y,
                                        uint32_t dst_x, uint32_t dst_y,
                                        uint32_t width, uint32_t height);
enum AtiRage128HostdataProducer {
	ATI_RAGE128_HOSTDATA_PRODUCER_REGULAR = 0,
	ATI_RAGE128_HOSTDATA_PRODUCER_LOWER_138_EXPERIMENT,
	ATI_RAGE128_HOSTDATA_PRODUCER_LARGE_BODY_EXPERIMENT,
	ATI_RAGE128_HOSTDATA_PRODUCER_LARGE_TAIL_EXPERIMENT,
	ATI_RAGE128_HOSTDATA_PRODUCER_LARGE_PAIR_EXPERIMENT,
	ATI_RAGE128_HOSTDATA_PRODUCER_LARGE_256_BODY_EXPERIMENT,
	ATI_RAGE128_HOSTDATA_PRODUCER_LARGE_256_TAIL_EXPERIMENT,
	ATI_RAGE128_HOSTDATA_PRODUCER_LARGE_256_PAIR_EXPERIMENT,
	ATI_RAGE128_HOSTDATA_PRODUCER_LINEAR_32X128_EXPERIMENT,
	ATI_RAGE128_HOSTDATA_PRODUCER_TILED_256X64_EXPERIMENT,
	/* #2852 G3D-E1: any complete explicit-destination ARGB1555 upload (see
	 * pm4_execute_2d_hostdata). Off in a bare device; the emulator arms it by
	 * default on the Ps lane (#2862, =0 opts out). Never selected by the exact
	 * families above, which keep their own producers and history. */
	ATI_RAGE128_HOSTDATA_PRODUCER_GENERAL16_EXPERIMENT
};
static inline bool AtiRage128IsLinear32x128Hostdata(
    uint32_t dst_pitch_offset, uint32_t width, uint32_t height,
    uint32_t raster_word_count, uint8_t producer_kind, uint64_t vram_size)
{
	const uint32_t pitch_pixels =
	    ((dst_pitch_offset >> 21u) & 0x03ffu) * 8u;
	const uint64_t base = (uint64_t)(dst_pitch_offset & 0x001fffffu) * 32u;
	return producer_kind ==
	           ATI_RAGE128_HOSTDATA_PRODUCER_LINEAR_32X128_EXPERIMENT &&
	    width == 32u && height == 128u && raster_word_count == 2048u &&
	    pitch_pixels == 32u && (dst_pitch_offset & 0x80000000u) == 0u &&
	    (base & 0xffu) == 0u && base <= vram_size &&
	    UINT64_C(8192) <= vram_size - base;
}
static inline bool AtiRage128IsTiled256x64Hostdata(
    uint32_t dst_pitch_offset, uint32_t width, uint32_t height,
    uint32_t raster_word_count, uint8_t producer_kind, uint64_t vram_size)
{
	const uint32_t pitch_pixels =
	    ((dst_pitch_offset >> 21u) & 0x03ffu) * 8u;
	const uint64_t base = (uint64_t)(dst_pitch_offset & 0x001fffffu) * 32u;
	return producer_kind ==
	           ATI_RAGE128_HOSTDATA_PRODUCER_TILED_256X64_EXPERIMENT &&
	    width == 256u && height == 64u && raster_word_count == 8192u &&
	    pitch_pixels == 256u && (dst_pitch_offset & 0x80000000u) != 0u &&
	    (base & 0xffu) == 0u && base <= vram_size &&
	    UINT64_C(32768) <= vram_size - base;
}
typedef bool (*AtiRage128ProbeHostDataFn)(
    void *opaque, uint32_t dst_pitch_offset, uint32_t dst_x, uint32_t dst_y,
    uint32_t width, uint32_t height, const uint32_t *raster_words,
    uint32_t raster_word_count, bool host_big_endian, uint64_t producer_seq,
    uint8_t producer_kind);

struct AtiRage128DefaultHostdataResult {
	uint64_t expected_hash, before_hash, after_hash;
	uint64_t bytes_compared, bytes_changed, mismatched_bytes;
};

typedef bool (*AtiRage128ProbeDefaultHostdataFn)(
    void *opaque, uint32_t dst_offset, uint32_t dst_pitch_pixels,
    uint32_t dst_x, uint32_t dst_y, uint32_t width, uint32_t height,
    uint32_t clip_left, uint32_t clip_top, uint32_t clip_right,
    uint32_t clip_bottom, uint8_t bytes_per_pixel,
    const uint32_t *raster_words, uint32_t raster_word_count,
    uint8_t host_swap, AtiRage128DefaultHostdataResult *result);

struct AtiRage128PresentationSurfaceCensus {
	uint64_t hash;
	uint64_t nonzero_bytes;
	uint64_t bytes;
};

struct AtiRage128PresentationCaptureResult {
	uint64_t source_before_hash, destination_before_hash;
	uint64_t destination_after_hash;
	uint64_t source_nonzero_bytes;
	uint32_t rows_compared;
	bool row_equal, valid;
};

typedef uint64_t (*AtiRage128ProbeNowSecondsFn)(void *opaque);
typedef bool (*AtiRage128ProbeSurfaceCensusFn)(
	void *opaque, uint32_t offset, uint32_t pitch_pixels,
	uint32_t bytes_per_pixel, bool tiled, uint32_t width, uint32_t height,
	AtiRage128PresentationSurfaceCensus *result);
typedef bool (*AtiRage128ProbePresentCaptureFn)(
	void *opaque, bool after_copy, uint32_t src_offset,
	uint32_t src_pitch_pixels, uint32_t dst_offset,
	uint32_t dst_pitch_pixels, uint32_t bytes_per_pixel,
	uint32_t width, uint32_t height,
	AtiRage128PresentationCaptureResult *result);

/* Bounded precursor window for one accepted copy-present. This retains what the
 * command stream actually decided just before the copy; it never reconstructs a
 * packet, a vertex, or an ordering that was not observed at execution time. */
#define ATI_RAGE128_PRECURSOR_DECISIONS 16u

enum AtiRage128PrecursorDisposition {
	/* The packet was framed and walked but no executor claimed it. */
	ATI_RAGE128_PRECURSOR_DISP_OBSERVED = 0,
	ATI_RAGE128_PRECURSOR_DISP_ACCEPTED = 1,
	ATI_RAGE128_PRECURSOR_DISP_REJECTED = 2,
	/* One packet can drive more than one executor. Report that honestly rather
	 * than picking whichever outcome happens to be read first. */
	ATI_RAGE128_PRECURSOR_DISP_MIXED = 3,
	ATI_RAGE128_PRECURSOR_DISPOSITIONS = 4
};

/* Reject reasons are read back from the device's own existing reason counters,
 * so a reason can never be asserted for a packet that did not increment one. */
enum AtiRage128PrecursorReject {
	ATI_RAGE128_PRECURSOR_REJECT_NONE = 0,
	ATI_RAGE128_PRECURSOR_REJECT_UNCLASSIFIED,
	ATI_RAGE128_PRECURSOR_REJECT_PRIM_TOPOLOGY,
	ATI_RAGE128_PRECURSOR_REJECT_PRIM_CONTEXT,
	ATI_RAGE128_PRECURSOR_REJECT_PRIM_SINK,
	ATI_RAGE128_PRECURSOR_REJECT_PRIM_OVERFLOW,
	ATI_RAGE128_PRECURSOR_REJECT_PRIM_ALLOC,
	ATI_RAGE128_PRECURSOR_REJECT_COPY,
	ATI_RAGE128_PRECURSOR_REJECT_PAINT,
	ATI_RAGE128_PRECURSOR_REJECT_HOSTDATA,
	ATI_RAGE128_PRECURSOR_REJECTS
};

struct AtiRage128PrecursorDecision {
	uint64_t packet_seq, launch;
	uint64_t target_generation_before, target_generation_after;
	uint32_t header, cursor, packet_words;
	uint8_t type, opcode, disposition, reject;
};

/* The render-target primitive named by the copy. Texture evidence is retained
 * only when the selected base falls inside a measured upload; an unlicensed
 * source is reported as unlicensed, never as a plausible hash. */
struct AtiRage128PrecursorTarget {
	uint64_t packet_seq, launch, generation;
	uint64_t vertex_word_hash;
	uint32_t format, control, vertex_words;
	uint32_t dst_packed, dst_base, dst_pitch_pixels, bytes_per_pixel;
	uint32_t bounds_left, bounds_top, bounds_right, bounds_bottom;
	/* Authored texture state as registers. Deliberately no decoded base and no
	 * "selected" mip: the packed offsets need the documented decoder, and the
	 * level is a per-fragment LOD result, not a property of the packet. */
	uint32_t tex_cntl, tex_combine, tex_size_pitch, tex_format;
	uint16_t tex_offset_valid;
	bool valid;
};

struct AtiRage128FrameLifecyclePrecursor {
	uint64_t first_seq, last_seq, dropped_before;
	uint32_t count;
	/* Sequence continuity is measured, not assumed: a window that lost a packet
	 * to eviction cannot support a target-through-copy claim. */
	bool gap_free, target_in_window, valid;
	AtiRage128PrecursorDecision decisions[ATI_RAGE128_PRECURSOR_DECISIONS];
	AtiRage128PrecursorTarget target;
};

/* Exact identity of one accepted copy-present. The observer receives this only
 * after the real copy sink succeeds, so packet order cannot be reconstructed
 * later from unrelated host clocks. */
struct AtiRage128FrameLifecycleIdentity {
	uint64_t copy_packet_seq, target_packet_seq, target_generation;
	uint32_t src_offset, src_pitch_pixels, dst_offset, dst_pitch_pixels;
	uint32_t bytes_per_pixel, width, height;
	AtiRage128FrameLifecyclePrecursor precursor;
};

/* Phases of one candidate primitive. The host observer needs the exact packet
 * sequence at sink time; deriving it later from call order would be adjacency. */
enum AtiRage128PrecursorPrimPhase {
	ATI_RAGE128_PRECURSOR_PRIM_PRE = 0,
	ATI_RAGE128_PRECURSOR_PRIM_ACCEPTED = 1,
	ATI_RAGE128_PRECURSOR_PRIM_REJECTED = 2
};
typedef void (*AtiRage128ProbePrecursorPrimFn)(
	void *opaque, unsigned phase, uint64_t packet_seq,
	const AtiRage128PrecursorTarget *target);
typedef bool (*AtiRage128ProbeFrameLifecycleFn)(
	void *opaque, const AtiRage128FrameLifecycleIdentity *identity);

/* SDK F.24's LOAD_3D_CONTEXT packet is a fixed register run beginning at
 * DST_PITCH_OFFSET_C. Keep the packet's authored validity beside named slots:
 * positional aliases previously turned SC_TOP_LEFT_C into "alpha control" and
 * fused the three independent Z registers into two invented values. */
enum AtiRage128ContextIndex {
	ATI_RAGE128_CTX_DST_PITCH_OFFSET = 0,
	ATI_RAGE128_CTX_GUI_MASTER_CNTL,
	ATI_RAGE128_CTX_SC_TOP_LEFT,
	ATI_RAGE128_CTX_SC_BOTTOM_RIGHT,
	ATI_RAGE128_CTX_Z_OFFSET,
	ATI_RAGE128_CTX_Z_PITCH,
	ATI_RAGE128_CTX_Z_STEN_CNTL,
	ATI_RAGE128_CTX_TEX_CNTL,
	ATI_RAGE128_CTX_MISC_3D_STATE,
	ATI_RAGE128_CTX_CLR_CMP_CLR,
	ATI_RAGE128_CTX_CLR_CMP_MSK,
	ATI_RAGE128_CTX_FOG_COLOR
};

#define ATI_RAGE128_CONTEXT_BASE_REQUIRED_MASK ((uint16_t)( \
	(1u << ATI_RAGE128_CTX_DST_PITCH_OFFSET) | \
	(1u << ATI_RAGE128_CTX_GUI_MASTER_CNTL) | \
	(1u << ATI_RAGE128_CTX_SC_TOP_LEFT) | \
	(1u << ATI_RAGE128_CTX_SC_BOTTOM_RIGHT) | \
	(1u << ATI_RAGE128_CTX_TEX_CNTL) | \
	(1u << ATI_RAGE128_CTX_MISC_3D_STATE)))
#define ATI_RAGE128_CONTEXT_Z_REQUIRED_MASK ((uint16_t)( \
	(1u << ATI_RAGE128_CTX_Z_OFFSET) | \
	(1u << ATI_RAGE128_CTX_Z_PITCH) | \
	(1u << ATI_RAGE128_CTX_Z_STEN_CNTL)))

static inline uint32_t AtiRage128ModulateRGBA(uint32_t texture,
                                             uint32_t fragment);
static inline uint64_t AtiRage128TiledByteOffset(uint32_t pitch_bytes,
                                                 uint32_t x_bytes,
                                                 uint32_t y);

typedef bool (*AtiRage128ProbePrim32Fn)(void *opaque,
                                        uint32_t format,
                                        uint32_t control,
                                        const uint32_t *vertex_words,
                                        uint32_t vertex_word_count,
                                        const uint32_t *context,
                                        uint16_t context_valid,
                                        uint32_t scale_3d_cntl,
	                                    uint32_t fpu_setup,
	                                    bool fpu_setup_valid,
	                                    uint32_t constant_color,
	                                    bool constant_color_valid,
	                                    uint32_t mc_src1_cntl,
	                                    bool mc_src1_cntl_valid,
                                        uint32_t prim_tex_cntl,
                                        uint32_t prim_tex_combine,
                                        uint32_t tex_size_pitch,
                                        const uint32_t *tex_offsets,
                                        uint16_t tex_offset_valid,
                                        const uint8_t *fog_table,
                                        bool fog_table_valid);

enum AtiRage128ProbePrimFlushReason {
	ATI_RAGE128_PRIM_FLUSH_PACKET = 0,
	ATI_RAGE128_PRIM_FLUSH_REJECT = 1,
	ATI_RAGE128_PRIM_FLUSH_LAUNCH_EXIT = 2,
	ATI_RAGE128_PRIM_FLUSH_REASONS = 3
};

struct AtiRage128ProbePrimFlushPacket {
	uint32_t type;
	uint32_t header;
	uint32_t payload_dwords;
	uint32_t first_value;
	uint32_t second_value;
	uint32_t last_value;
};

/* This callback names ordering boundaries only. packet is non-null only for a
 * packet boundary and is valid for the callback duration. A deferred renderer
 * must own queued-request copies and complete or faithfully fall back every
 * draw before returning; the parser cannot recover ephemeral arguments. */
typedef void (*AtiRage128ProbePrimFlushFn)(
	void *opaque, AtiRage128ProbePrimFlushReason reason,
	const AtiRage128ProbePrimFlushPacket *packet);

static inline bool AtiRage128ContextReady(const uint32_t *context,
                                          uint16_t context_valid)
{
	if (context == NULL ||
	    (context_valid & ATI_RAGE128_CONTEXT_BASE_REQUIRED_MASK) !=
	        ATI_RAGE128_CONTEXT_BASE_REQUIRED_MASK)
		return false;
	/* TEX_CNTL_C owns both Z enables. Requiring all three Z slots only when
	 * either operation is active keeps absent state distinct from authored zero. */
	if ((context[ATI_RAGE128_CTX_TEX_CNTL] & 0x00000003u) != 0u &&
	    (context_valid & ATI_RAGE128_CONTEXT_Z_REQUIRED_MASK) !=
	        ATI_RAGE128_CONTEXT_Z_REQUIRED_MASK)
		return false;
	if ((context[ATI_RAGE128_CTX_TEX_CNTL] & ATI_RAGE128_TEX_CNTL_FOG_EN) != 0u &&
	    (context_valid & (1u << ATI_RAGE128_CTX_FOG_COLOR)) == 0u)
		return false;
	return true;
}

static inline uint32_t AtiRage128VCFormatDwords(uint32_t vc_format)
{
	switch (vc_format) {
	case ATI_RAGE128_681_VC_FORMAT_ALPHA_ST: return 7u;
	case ATI_RAGE128_681_VC_FORMAT_BGR_ALPHA_ST: return 10u;
	case ATI_RAGE128_681_VC_FORMAT_BGR_ALPHA: return 7u;
	case ATI_RAGE128_681_VC_FORMAT_BGR_ALPHA_FOG: return 8u;
	case ATI_RAGE128_681_VC_FORMAT_BGR_ALPHA_FOG_ST: return 11u;
	default: return 0u;
	}
}

static inline bool AtiRage128Scale3DStateSupported(uint32_t scale_3d_cntl)
{
	/* The authentic Ps core-state family selects interpolator/texture input and
	 * optionally enables texture alpha. Every other bit controls unimplemented
	 * dither, rounding, cache, scaling, or legacy texture semantics. */
	return scale_3d_cntl == ATI_RAGE128_SCALE_SRC_3D_SEL ||
	       scale_3d_cntl == (ATI_RAGE128_SCALE_SRC_3D_SEL |
	                         ATI_RAGE128_SCALE_TEX_MAP_AEN);
}

static inline bool AtiRage128FpuSetupStateSupported(uint32_t fpu_setup)
{
	/* Explicitly validated subset of PM4_VC_FPU_SETUP: 3D mode (bit 1 or bit 0
	 * round/flat enable, refusing 0x0) + 8-bit subpixel must stay active,
	 * front/back polygon modes allow only solid (2) or cull (0), color allows
	 * flat (v0/v1/v2) or Gouraud (3), and alpha allows flat or Gouraud.
	 * Measured from ATY,Rage128Ps OpenGLLibrary: 0x0000415f (Gouraud + bit 0)
	 * and 0x00004159 (flat v2 + bit 0). Wireframe/point/AA/specular/reserved
	 * bits continue to fail closed. */
	return (fpu_setup & ~(ATI_RAGE128_PM4_VC_FPU_SETUP_BOTH_GOURAUD |
	                      0x00000001u)) == 0u &&
	       (fpu_setup & (ATI_RAGE128_FPU_SETUP_3D_EN | 0x00000001u)) != 0u &&
	       (fpu_setup & ATI_RAGE128_FPU_SETUP_SUBPIX_8) ==
	           ATI_RAGE128_FPU_SETUP_SUBPIX_8;
}

static inline bool AtiRage128TriangleCulled(uint32_t fpu_setup, float area)
{
	if (area == 0.0f)
		return true;
	if (area > 0.0f)
		return (fpu_setup & ATI_RAGE128_FPU_SETUP_FRONT_MASK) == 0u;
	return (fpu_setup & ATI_RAGE128_FPU_SETUP_BACK_MASK) == 0u;
}

static inline bool AtiRage128CombineSupported(uint32_t combine)
{
	return combine == ATI_RAGE128_COMBINE_PS_REPLACE_RGB_MOD_A ||
	       combine == ATI_RAGE128_COMBINE_MODULATE ||
	       combine == ATI_RAGE128_COMBINE_REPLACE ||
	       combine == ATI_RAGE128_COMBINE_DECAL ||
	       combine == ATI_RAGE128_COMBINE_GL_DECAL ||
	       combine == ATI_RAGE128_COMBINE_BLEND_CONST ||
	       combine == ATI_RAGE128_COMBINE_MODULATE_CONST ||
	       combine == ATI_RAGE128_COMBINE_MODULATE_CONST_ALL;
}

static inline bool AtiRage128CombineIgnoresConstantColor(uint32_t combine)
{
	/* Zero is the established untextured lane, where the combine unit is off.
	 * Supported combine equations that select only texture/interpolator inputs
	 * ignore CONSTANT_COLOR_C; constant-factor modes and unknown words do not. */
	return combine == 0u ||
	       combine == ATI_RAGE128_COMBINE_PS_REPLACE_RGB_MOD_A ||
	       combine == ATI_RAGE128_COMBINE_MODULATE ||
	       combine == ATI_RAGE128_COMBINE_REPLACE ||
	       combine == ATI_RAGE128_COMBINE_DECAL ||
	       combine == ATI_RAGE128_COMBINE_GL_DECAL;
}

static inline bool AtiRage128CombineUsesConstantColor(uint32_t combine)
{
	return combine == ATI_RAGE128_COMBINE_BLEND_CONST ||
	       combine == ATI_RAGE128_COMBINE_MODULATE_CONST ||
	       combine == ATI_RAGE128_COMBINE_MODULATE_CONST_ALL;
}

static inline bool AtiRage128TexAddressModeSupported(uint32_t prim_tex_cntl)
{
	const uint32_t clamp_s = (prim_tex_cntl >> 8u) & 3u;
	const uint32_t clamp_t = (prim_tex_cntl >> 11u) & 3u;
	const bool cyl_s = (prim_tex_cntl & (1u << 10u)) != 0u;
	const bool cyl_t = (prim_tex_cntl & (1u << 13u)) != 0u;
	/* 0 = WRAP, 1 = MIRROR, 2 = CLAMP_TO_EDGE; 3 (CLAMP_TO_BORDER) and
	 * cylindrical wrapping stay fail-closed until border color is wired. */
	return !cyl_s && !cyl_t && clamp_s <= 2u && clamp_t <= 2u;
}

static inline uint32_t AtiRage128TexelIndex(int32_t coord, uint32_t dim,
                                            uint32_t clamp_mode)
{
	if (dim == 0u)
		return 0u;
	if (clamp_mode == 2u) {
		if (coord <= 0)
			return 0u;
		if ((uint32_t)coord >= dim)
			return dim - 1u;
		return (uint32_t)coord;
	}
	if (clamp_mode == 1u) {
		const int32_t period = (int32_t)dim * 2;
		int32_t m = coord % period;
		if (m < 0)
			m += period;
		return (uint32_t)(m < (int32_t)dim ? m : period - 1 - m);
	}
	int32_t w = coord % (int32_t)dim;
	if (w < 0)
		w += (int32_t)dim;
	return (uint32_t)w;
}

static inline uint32_t AtiRage128RenderTexelBytes(uint32_t format)
{
	if (format == 3u || format == 4u || format == 15u)
		return 2u;
	return format == 6u ? 4u : 0u;
}

static inline uint32_t AtiRage128DecodeTexel(const uint8_t *texel, uint32_t format)
{
	if (format == 15u) {
		/* R128 SDK table 6-3 stores A:R:G:B from high to low nibble.
		 * Expand each component before filtering so alpha keeps all 16 steps. */
		const uint32_t packed = texel[0] | ((uint32_t)texel[1] << 8u);
		const uint32_t channels = ((packed & 0xf000u) << 12u) |
		    ((packed & 0x0f00u) << 8u) | ((packed & 0x00f0u) << 4u) |
		    (packed & 0x000fu);
		return channels * 17u;
	}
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
/* 0/1 sample the largest map, 2 blends mip levels, 3 bilinearly samples
 * the nearest mip level, and -1 leaves unsupported register tuples rejected. */
static inline int AtiRage128TexFilterDecode(uint32_t prim_tex_cntl)
{
	const uint32_t min_filter = (prim_tex_cntl >> 1u) & 7u;
	const uint32_t mag_filter = (prim_tex_cntl >> 4u) & 7u;
	if (min_filter == 0u && mag_filter == 0u)
		return 0;
	if ((min_filter == 1u && mag_filter == 1u) ||
	    (min_filter == 2u && mag_filter == 2u))
		return 1;
	/* SDK tables 6-4/6-5: min=3 selects the nearest mip with bilinear
	 * sampling, while mag=1 is bilinear in the largest map. */
	if (min_filter == 3u && mag_filter == 1u && (prim_tex_cntl & (1u << 7u)) == 0u)
		return 3;
	if ((min_filter == 5u && mag_filter == 5u) ||
	    (min_filter == 5u && mag_filter == 1u))
		return 2;
	return -1;
}

static inline bool AtiRage128ConstantColorPacketCrossable(
	uint32_t payload, bool one_reg_wr, uint32_t second, uint32_t last)
{
	/* The two trailing dwords are undocumented holes before STEN_REF_MASK_C.
	 * The live stream proves only the exact zero-tail ordinary packet; keeping
	 * shape here makes that limit testable without inventing neighboring state. */
	return payload == 3u && !one_reg_wr && second == 0u && last == 0u;
}

static inline bool AtiRage128SecondaryTextureEnabled(uint32_t mc_src1_cntl)
{
	/* RRG MC_SRC1_CNTL bit 29 is the actual stage enable. SEC_TEX_CNTL_C
	 * describes the sampler; treating one of its format/coordinate bits as an
	 * enable turns stale configuration into invented multitexturing. */
	return (mc_src1_cntl & ATI_RAGE128_MC_SRC1_SECONDARY_TEX_EN) != 0u;
}

/* XFree86 r128_reg.h (primary-source packet seal-ati-primary-sources-20261004)
 * names SCALE_3D_CNTL bit 9 R128_TEX_CACHE_SPLIT: it partitions the on-chip
 * texel cache between the two texture stages. Deus Ex writes 0x80000200 and
 * 0xc0000200 (the two admitted core forms plus this bit), and every such draw
 * failed AtiRage128Scale3DStateSupported. That accounted for all 11,348 sink
 * `context` rejects in G3D-E1 boot 6 (#2852).
 *
 * This emulator has no texel cache, so a cache-partition bit has nothing to
 * change. The strip is still bounded to the measured regime:
 *   - only when the caller's default-off gate is on
 *     (NS_M18_RAGE128PS_TEX_CACHE_SPLIT);
 *   - only when the remainder is exactly an admitted core form;
 *   - only when MC_SRC1_CNTL is authored and the secondary stage is known
 *     disabled. Boot 6 measured sec3d active=0 on all 299,735 draws.
 * It does NOT establish ATI's own name for bit 9 (the register-manual text
 * dump has no SCALE_3D_CNTL table), nor any meaning under active
 * multitexturing. Those draws keep the full value and stay rejected. */
#define ATI_RAGE128_SCALE_TEX_CACHE_SPLIT 0x00000200u

static inline uint32_t AtiRage128AdmitTexCacheSplit(uint32_t scale_3d_cntl,
	bool gate_on, uint32_t mc_src1_cntl, bool mc_src1_cntl_valid)
{
	if (!gate_on || (scale_3d_cntl & ATI_RAGE128_SCALE_TEX_CACHE_SPLIT) == 0u ||
	    !mc_src1_cntl_valid ||
	    AtiRage128SecondaryTextureEnabled(mc_src1_cntl))
		return scale_3d_cntl;
	const uint32_t core = scale_3d_cntl & ~ATI_RAGE128_SCALE_TEX_CACHE_SPLIT;
	return AtiRage128Scale3DStateSupported(core) ? core : scale_3d_cntl;
}

static inline bool AtiRage128FullDestinationWriteMaskPacketCrossable(
	uint32_t payload, bool one_reg_wr, uint32_t value)
{
	/* The register gates destination bits; only the ordinary one-word all-ones
	 * form is semantically transparent to a renderer that does not model masks. */
	return payload == 1u && !one_reg_wr &&
	    value == ATI_RAGE128_DP_WRITE_MSK_ALL;
}

static inline bool AtiRage128InactiveSecondaryTexturePacketCrossable(
	uint32_t payload, bool one_reg_wr, uint32_t control, uint32_t combine,
	uint32_t mc_src1_cntl, bool mc_src1_cntl_valid)
{
	/* This is the only two-word secondary sampler tuple observed in the
	 * authenticated Deus Ex lane. It is harmless only while the separately
	 * documented stage enable is known clear; active/unknown multitexturing is
	 * intentionally not implemented by the current CPU/Metal contract. */
	return payload == 2u && !one_reg_wr && control == 0x01038081u &&
	    combine == 0x0818e04fu && mc_src1_cntl_valid &&
	    !AtiRage128SecondaryTextureEnabled(mc_src1_cntl);
}

static inline uint32_t AtiRage128ApplyTextureAlphaState(
	uint32_t scale_3d_cntl, uint32_t texture)
{
	return (scale_3d_cntl & ATI_RAGE128_SCALE_TEX_MAP_AEN) != 0u
	    ? texture : texture | 0xff000000u;
}

/* ATI Rage 128 Pro alpha test, alpha blend, and 1-bit ARGB1555 cutout helpers.
 * Clean-room implementation against ATI Rage 128 register semantics (RRG / r128_reg.h);
 * scenario leads: codingncaffeine/OpenPowerMac, amcchord/ClassicMac d5ca30c534. */
static inline bool AtiRage128AlphaCompare(uint32_t function,
                                          uint8_t alpha, uint8_t ref)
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

static inline uint32_t AtiRage128BlendFactorValue(
	uint32_t factor, uint32_t s, uint32_t d, uint32_t sa, uint32_t da,
	bool is_alpha)
{
	switch (factor) {
	case 0u: return 0u;                           /* ZERO */
	case 1u: return 255u;                         /* ONE */
	case 2u: return s;                            /* SRC_COLOR */
	case 3u: return 255u - s;                     /* INV_SRC_COLOR */
	case 4u: return sa;                           /* SRC_ALPHA */
	case 5u: return 255u - sa;                    /* INV_SRC_ALPHA */
	case 6u: return da;                           /* DST_ALPHA */
	case 7u: return 255u - da;                    /* INV_DST_ALPHA */
	case 8u: return d;                            /* DST_COLOR */
	case 9u: return 255u - d;                     /* INV_DST_COLOR */
	case 10u:                                     /* SRC_ALPHA_SATURATE */
		if (is_alpha)
			return 255u;
		return sa < (255u - da) ? sa : (255u - da);
	default: return 0u;
	}
}

static inline bool AtiRage128BlendStateSupported(uint32_t texture_cntl,
                                                 uint32_t misc_3d_state)
{
	/* TEX_CNTL bit 10 (0x0400) enables alpha test using MISC_3D_STATE bits 26:24
	 * (ALPHA_TEST 0..7) and 7:0 (REF_ALPHA), all of which are implemented. */
	if ((texture_cntl & ATI_RAGE128_TEX_CNTL_ALPHA_EN) == 0u)
		return true;
	/* Bits 13:12 select the blend equation (0 = ADD); bits 19:16 and 23:20 select
	 * hardware source and destination blend factors 0..10. Keep equation != 0 and
	 * reserved factor codes 11..15 fail-closed. */
	if ((misc_3d_state & 0x00003000u) != 0u)
		return false;
	const uint32_t src_factor = (misc_3d_state >> 16u) & 0x0fu;
	const uint32_t dst_factor = (misc_3d_state >> 20u) & 0x0fu;
	return src_factor <= 10u && dst_factor <= 10u;
}

static inline bool AtiRage128BlendRGBA(uint32_t texture_cntl,
	                                   uint32_t misc_3d_state,
	                                   uint32_t source, uint32_t destination,
	                                   uint32_t *result)
{
	if (result == NULL ||
	    !AtiRage128BlendStateSupported(texture_cntl, misc_3d_state))
		return false;
	if ((texture_cntl & ATI_RAGE128_TEX_CNTL_ALPHA_EN) == 0u) {
		*result = source;
		return true;
	}
	const uint32_t src_factor = (misc_3d_state >> 16u) & 0x0fu;
	const uint32_t dst_factor = (misc_3d_state >> 20u) & 0x0fu;
	const uint32_t sa = (source >> 24u) & 0xffu;
	const uint32_t da = (destination >> 24u) & 0xffu;
	uint32_t out = 0u;
	for (unsigned shift = 0u; shift <= 24u; shift += 8u) {
		const uint32_t s = (source >> shift) & 0xffu;
		const uint32_t d = (destination >> shift) & 0xffu;
		const bool is_alpha = shift == 24u;
		const uint32_t sf = AtiRage128BlendFactorValue(
		    src_factor, s, d, sa, da, is_alpha);
		const uint32_t df = AtiRage128BlendFactorValue(
		    dst_factor, s, d, sa, da, is_alpha);
		uint32_t value = (s * sf + d * df) / 255u;
		if (value > 255u)
			value = 255u;
		out |= value << shift;
	}
	*result = out;
	return true;
}

static inline bool AtiRage128DepthCompare(uint32_t function,
                                          uint32_t source, uint32_t stored)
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

/* Clean-room ATI Rage 128 Pro Z_STEN_CNTL (0x1c98) decoder per R128 register
 * spec and live Mac OS 9.2.2 Graphing Calculator capture (Z_STEN_CNTL=0x14):
 *   bits 2:1 = Z_PIX_WIDTH (0=16b, 1=24b, 2=32b; 3=reserved/rejected)
 *   bits 6:4 = Z_FUNC (1..7; 0=never/rejected)
 * Stencil enable (bit 0) and all unknown bits (~0x76u) remain fail-closed. */
static inline bool AtiRage128DecodeZState(uint32_t z_sten_cntl,
                                          uint32_t *z_func,
                                          uint32_t *z_pix_width,
                                          uint32_t *z_bytes,
                                          uint32_t *z_mask)
{
	if ((z_sten_cntl & ~0x00000076u) != 0u)
		return false;
	const uint32_t func = (z_sten_cntl >> 4u) & 0x07u;
	const uint32_t pix_width = (z_sten_cntl >> 1u) & 0x03u;
	if (func == 0u || pix_width == 3u)
		return false;
	if (z_func != NULL)
		*z_func = func;
	if (z_pix_width != NULL)
		*z_pix_width = pix_width;
	if (z_bytes != NULL)
		*z_bytes = pix_width == 0u ? 2u : 4u;
	if (z_mask != NULL)
		*z_mask = pix_width == 0u ? 0x0000ffffu
		    : (pix_width == 1u ? 0x00ffffffu : 0xffffffffu);
	return true;
}

static inline uint64_t AtiRage128ZByteOffset(uint32_t pitch_pixels,
                                           uint32_t z_bytes, bool tiled,
                                           uint32_t x, uint32_t y)
{
	const uint32_t pitch_bytes = pitch_pixels * z_bytes;
	const uint32_t x_bytes = x * z_bytes;
	return tiled
	    ? AtiRage128TiledByteOffset(pitch_bytes, x_bytes, y)
	    : (uint64_t)y * pitch_bytes + x_bytes;
}

static inline bool AtiRage128ZSurfaceFits(uint32_t z_offset,
                                          uint32_t z_pitch_pixels,
                                          uint32_t z_bytes, bool z_tiled,
                                          uint32_t render_width,
                                          uint32_t render_height,
                                          uint64_t vram_size)
{
	if (render_width == 0u || render_height == 0u ||
	    (z_bytes != 2u && z_bytes != 4u) ||
	    z_pitch_pixels < render_width ||
	    z_pitch_pixels > UINT32_MAX / z_bytes ||
	    (uint64_t)z_offset > vram_size)
		return false;
	const uint32_t z_pitch_bytes = z_pitch_pixels * z_bytes;
	const uint32_t max_z_x_bytes = (render_width - 1u) * z_bytes;
	const uint32_t max_z_y = render_height - 1u;
	uint64_t max_z_rel = z_tiled
	    ? AtiRage128TiledByteOffset(z_pitch_bytes, max_z_x_bytes, max_z_y)
	    : (uint64_t)max_z_y * z_pitch_bytes + max_z_x_bytes;
	if (z_tiled && max_z_y >= 16u) {
		const uint64_t prev_tile_bottom = AtiRage128TiledByteOffset(
		    z_pitch_bytes, max_z_x_bytes, (max_z_y / 16u) * 16u - 1u);
		if (prev_tile_bottom > max_z_rel)
			max_z_rel = prev_tile_bottom;
	}
	return max_z_rel <= vram_size - z_offset &&
	       z_bytes <= vram_size - z_offset - max_z_rel;
}

static inline bool AtiRage128ZSurfaceFitsScissor(uint32_t z_offset,
                                                 uint32_t z_pitch_pixels,
                                                 uint32_t z_bytes, bool z_tiled,
                                                 uint32_t sc_left,
                                                 uint32_t sc_top,
                                                 uint32_t sc_right,
                                                 uint32_t sc_bottom,
                                                 uint64_t vram_size)
{
	if (sc_left > sc_right || sc_top > sc_bottom)
		return false;
	const uint32_t render_width = sc_right + 1u;
	const uint32_t render_height = sc_bottom + 1u;
	if (z_pitch_pixels >= render_width)
		return AtiRage128ZSurfaceFits(z_offset, z_pitch_pixels, z_bytes,
		    z_tiled, render_width, render_height, vram_size);
	/* ATI 3DRage QD3D Rave Engine allocates a window-sized linear Z buffer
	 * (z_pitch_pixels == scissor_width) and biases Z_OFFSET down by
	 * (sc_top * z_pitch_pixels + sc_left) * z_bytes so screen-space addresses
	 * inside the scissor land inside the allocation. Keep tiled/origin-0
	 * bounds strict above; admit linear window-relative Z only when both the
	 * first and last scissor pixels fit cleanly in VRAM. */
	const uint32_t scissor_width = sc_right - sc_left + 1u;
	if (z_tiled || (z_bytes != 2u && z_bytes != 4u) ||
	    z_pitch_pixels < scissor_width ||
	    z_pitch_pixels > UINT32_MAX / z_bytes ||
	    (uint64_t)z_offset > vram_size)
		return false;
	const uint64_t min_rel = AtiRage128ZByteOffset(
	    z_pitch_pixels, z_bytes, false, sc_left, sc_top);
	const uint64_t max_rel = AtiRage128ZByteOffset(
	    z_pitch_pixels, z_bytes, false, sc_right, sc_bottom);
	if (min_rel > vram_size - z_offset || max_rel > vram_size - z_offset)
		return false;
	return max_rel + z_bytes <= vram_size - z_offset;
}

static inline uint32_t AtiRage128QuantizeZ(float z, uint32_t z_mask)
{
	if (z <= 0.0f)
		return 0u;
	if (z >= 1.0f)
		return z_mask;
	return (uint32_t)(z * (float)z_mask);
}

/* 16-bit Z keeps the existing little-endian VRAM byte contract; 24/32-bit Z
 * stores big-endian 32-bit words matching guest PPC VRAM and 32-bpp op=9a
 * depth clears. */
static inline uint32_t AtiRage128ReadZ(const uint8_t *p, uint32_t z_bytes,
                                       uint32_t z_mask)
{
	if (z_bytes == 4u)
		return (((uint32_t)p[0] << 24u) | ((uint32_t)p[1] << 16u) |
		        ((uint32_t)p[2] << 8u) | (uint32_t)p[3]) & z_mask;
	return ((uint32_t)p[0] | ((uint32_t)p[1] << 8u)) & z_mask;
}

static inline void AtiRage128WriteZ(uint8_t *p, uint32_t z_bytes,
                                    uint32_t value)
{
	if (z_bytes == 4u) {
		p[0] = (uint8_t)(value >> 24u);
		p[1] = (uint8_t)(value >> 16u);
		p[2] = (uint8_t)(value >> 8u);
		p[3] = (uint8_t)value;
		return;
	}
	p[0] = (uint8_t)value;
	p[1] = (uint8_t)(value >> 8u);
}

static inline bool AtiRage128CombineTextureWithConstant(
    uint32_t combine, uint32_t texture, uint32_t fragment,
    uint32_t constant_color, uint32_t *result)
{
	if (result == NULL)
		return false;
	if (combine == ATI_RAGE128_COMBINE_MODULATE) {
		*result = AtiRage128ModulateRGBA(texture, fragment);
		return true;
	}
	if (combine == ATI_RAGE128_COMBINE_PS_REPLACE_RGB_MOD_A) {
		/* Measured Ps combine 0x40 replaces RGB with Ct while retaining the
		 * documented At*Af alpha product. It is not an all-channel replace. */
		const uint32_t alpha = ((((texture >> 24u) & 0xffu) *
		                         ((fragment >> 24u) & 0xffu)) + 127u) / 255u;
		*result = (alpha << 24u) | (texture & 0x00ffffffu);
		return true;
	}
	if (combine == ATI_RAGE128_COMBINE_REPLACE) {
		*result = texture;
		return true;
	}
	if (combine == ATI_RAGE128_COMBINE_DECAL ||
	    combine == ATI_RAGE128_COMBINE_GL_DECAL) {
		const uint32_t at = (texture >> 24u) & 0xffu;
		uint32_t out = combine == ATI_RAGE128_COMBINE_GL_DECAL
		    ? ((((at * ((fragment >> 24u) & 0xffu)) + 127u) / 255u) << 24u)
		    : (fragment & 0xff000000u);
		for (uint32_t shift = 0u; shift < 24u; shift += 8u) {
			const uint32_t fc = (fragment >> shift) & 0xffu;
			const uint32_t tc = (texture >> shift) & 0xffu;
			out |= ((fc * (255u - at) + tc * at + 127u) / 255u) << shift;
		}
		*result = out;
		return true;
	}
	if (combine == ATI_RAGE128_COMBINE_BLEND_CONST) {
		const uint32_t alpha = ((((texture >> 24u) & 0xffu) *
		                         ((fragment >> 24u) & 0xffu)) + 127u) / 255u;
		uint32_t out = alpha << 24u;
		for (uint32_t shift = 0u; shift < 24u; shift += 8u) {
			const uint32_t fc = (fragment >> shift) & 0xffu;
			const uint32_t cc = (constant_color >> shift) & 0xffu;
			const uint32_t tc = (texture >> shift) & 0xffu;
			out |= ((fc * (255u - tc) + cc * tc + 127u) / 255u) << shift;
		}
		*result = out;
		return true;
	}
	if (combine == ATI_RAGE128_COMBINE_MODULATE_CONST) {
		const uint32_t alpha = ((((texture >> 24u) & 0xffu) *
		                         ((fragment >> 24u) & 0xffu)) + 127u) / 255u;
		const uint32_t rgb = AtiRage128ModulateRGBA(texture, constant_color) & 0x00ffffffu;
		*result = (alpha << 24u) | rgb;
		return true;
	}
	if (combine == ATI_RAGE128_COMBINE_MODULATE_CONST_ALL) {
		*result = AtiRage128ModulateRGBA(texture, constant_color);
		return true;
	}
	return false;
}

static inline bool AtiRage128CombineTexture(uint32_t combine,
                                            uint32_t texture,
                                            uint32_t fragment,
                                            uint32_t *result)
{
	if (!AtiRage128CombineIgnoresConstantColor(combine))
		return false;
	return AtiRage128CombineTextureWithConstant(combine, texture, fragment, 0u, result);
}

static inline bool AtiRage128TextureByteAddress(uint32_t encoded_offset,
                                                uint32_t pitch_texels,
                                                uint32_t texel_bytes,
                                                uint32_t x, uint32_t y,
                                                uint64_t *address)
{
	if (address == NULL || pitch_texels == 0u || texel_bytes == 0u ||
	    x >= pitch_texels)
		return false;
	const uint32_t mode = encoded_offset >> 30u;
	/* Bits 25:0 are address, not 24:0. Mode 1 is not licensed as linear;
	 * modes 2/3 retain the current paired-storage transform until the RRG's
	 * undocumented checkerboard/SURFACE stage has a stronger oracle. */
	if (mode == 1u)
		return false;
	const uint64_t base = encoded_offset & 0x03ffffffu;
	const uint64_t relative = mode == 0u
	    ? (uint64_t)y * pitch_texels * texel_bytes +
	          (uint64_t)x * texel_bytes
	    : AtiRage128TiledByteOffset(pitch_texels * texel_bytes,
	                                x * texel_bytes, y);
	if (UINT64_MAX - base < relative)
		return false;
	*address = base + relative;
	return true;
}

struct AtiRage128MipSelection {
	uint8_t base_index, nearest_index, first_index, second_index;
	uint8_t first_level, second_level;
	uint16_t first_width, first_height, first_pitch;
	uint16_t second_width, second_height, second_pitch;
	float blend;
};

struct AtiRage128LargestMipSelection {
	uint32_t index;
	uint32_t width;
	uint32_t height;
	uint32_t pitch;
};

static inline bool AtiRage128SelectLargestMip(uint32_t tex_size_pitch,
	uint32_t tex_offset_valid, AtiRage128LargestMipSelection *selection)
{
	if (!selection)
		return false;

	const uint32_t pitch_exp = tex_size_pitch & 0x0fu;
	const uint32_t largest_exp = (tex_size_pitch >> 4) & 0x0fu;
	const uint32_t height_exp = (tex_size_pitch >> 8) & 0x0fu;
	const uint32_t min_exp = (tex_size_pitch >> 12) & 0x0fu;
	if (largest_exp < min_exp || largest_exp - min_exp >= 11u ||
	    largest_exp > 10u || height_exp > 10u || pitch_exp > 10u ||
	    largest_exp != (pitch_exp > height_exp ? pitch_exp : height_exp))
		return false;

	const uint32_t index = largest_exp - min_exp;
	// Ps stores mip offsets in reverse size order. Requiring only this physical
	// slot prevents an unused smaller level from disabling exact nearest mode.
	if ((tex_offset_valid & (1u << index)) == 0)
		return false;

	selection->index = index;
	/* Mesa 6.5.3's r128SetTexImages writes WidthLog2 into TEX_PITCH and
	 * max(WidthLog2, HeightLog2) into TEX_SIZE. Treating SIZE as width made
	 * the live 0x0551 descriptor look 32-wide/2-pitch and silently untextured. */
	selection->width = 1u << pitch_exp;
	selection->height = 1u << height_exp;
	selection->pitch = 1u << pitch_exp;
	return true;
}

static inline bool AtiRage128SelectMips(uint32_t tex_size_pitch, float lod,
                                       uint16_t offset_valid,
                                       AtiRage128MipSelection *selection,
                                       bool nearest_only = false)
{
	if (selection == NULL || !(lod > -1048576.0f) || !(lod < 1048576.0f))
		return false;
	const uint32_t pitch_exp = tex_size_pitch & 0x0fu;
	const uint32_t largest_exp = (tex_size_pitch >> 4u) & 0x0fu;
	const uint32_t height_exp = (tex_size_pitch >> 8u) & 0x0fu;
	const uint32_t min_exp = (tex_size_pitch >> 12u) & 0x0fu;
	if (pitch_exp > 10u || largest_exp > 10u || height_exp > 10u ||
	    min_exp > largest_exp ||
	    largest_exp != (pitch_exp > height_exp ? pitch_exp : height_exp))
		return false;
	const uint32_t base = largest_exp - min_exp;
	if (base >= ATI_RAGE128_TEXTURE_PAIR_MIPS)
		return false;
	float clamped = lod;
	if (clamped < 0.0f) clamped = 0.0f;
	if (clamped > (float)base) clamped = (float)base;
	const uint32_t nearest_level = (uint32_t)(clamped + 0.5f);
	const uint32_t first_level = nearest_only ? nearest_level : (uint32_t)clamped;
	/* Magnification and exact LOD zero use only the largest map. Requiring the
	 * next register there would reject a valid one-level texture even though its
	 * trilinear weight is zero. Positive minification selects both neighbors. */
	const uint32_t second_level = !nearest_only && lod > 0.0f && first_level < base
	    ? first_level + 1u : first_level;
	const uint32_t first_index = base - first_level;
	const uint32_t second_index = base - second_level;
	const uint32_t nearest_index = base - nearest_level;
	if ((offset_valid & (1u << first_index)) == 0u ||
	    (offset_valid & (1u << second_index)) == 0u ||
	    (offset_valid & (1u << nearest_index)) == 0u)
		return false;
	selection->base_index = (uint8_t)base;
	selection->nearest_index = (uint8_t)nearest_index;
	selection->first_index = (uint8_t)first_index;
	selection->second_index = (uint8_t)second_index;
	selection->first_level = (uint8_t)first_level;
	selection->second_level = (uint8_t)second_level;
	selection->first_width = (uint16_t)(1u << (pitch_exp > first_level
	    ? pitch_exp - first_level : 0u));
	selection->first_height = (uint16_t)(1u << (height_exp > first_level
	    ? height_exp - first_level : 0u));
	selection->second_width = (uint16_t)(1u << (pitch_exp > second_level
	    ? pitch_exp - second_level : 0u));
	selection->second_height = (uint16_t)(1u << (height_exp > second_level
	    ? height_exp - second_level : 0u));
	/* The eight-texel minimum in Mesa's r128_texmem.c belongs to the HOST_DATA
	 * blitter only; its comment explicitly distinguishes that upload geometry
	 * from the texture walker. Sampling uses the authored WidthLog2 here. */
	const uint32_t first_pitch_exp = pitch_exp > first_level
	    ? pitch_exp - first_level : 0u;
	const uint32_t second_pitch_exp = pitch_exp > second_level
	    ? pitch_exp - second_level : 0u;
	selection->first_pitch = (uint16_t)(1u << first_pitch_exp);
	selection->second_pitch = (uint16_t)(1u << second_pitch_exp);
	selection->blend = nearest_only ? 0.0f : clamped - (float)first_level;
	return true;
}

static inline uint32_t AtiRage128LerpRGBA(uint32_t a, uint32_t b, float t)
{
	if (t < 0.0f) t = 0.0f;
	if (t > 1.0f) t = 1.0f;
	uint32_t out = 0u;
	for (unsigned shift = 0u; shift < 32u; shift += 8u) {
		const float av = (float)((a >> shift) & 0xffu);
		const float bv = (float)((b >> shift) & 0xffu);
		out |= (uint32_t)(av + (bv - av) * t + 0.5f) << shift;
	}
	return out;
}

static inline uint32_t AtiRage128ModulateRGBA(uint32_t texture,
                                             uint32_t fragment)
{
	uint32_t out = 0u;
	for (unsigned shift = 0u; shift < 32u; shift += 8u) {
		const uint32_t product = ((texture >> shift) & 0xffu) *
		                         ((fragment >> shift) & 0xffu);
		out |= ((product + 127u) / 255u) << shift;
	}
	return out;
}

/* Rage 128 per-vertex fog (TEX_CNTL bit 7 = 0x80 FOG_ENABLE, FOG_COLOR_C = 0x00RRGGBB,
 * vertex specular/fog factor f in [0..1] where 1.0 is un-fogged and 0.0 is full fog).
 * Scenario leads: Cronocide (3402b69947), RandoOnSteam, Alexei Svitkine (asvitkine),
 * and Sierra Burkhart (sierra760, PocketShaver); clean-room implementation verified
 * against Mac OS 9.2.2 QuickDraw 3D RAVE Apple Software Rasterizer pixel captures. */
static inline uint32_t AtiRage128ApplyFogRGBA(uint32_t color,
                                              uint32_t fog_color,
                                              float fog_factor)
{
	if (fog_factor < 0.0f) fog_factor = 0.0f;
	if (fog_factor > 1.0f) fog_factor = 1.0f;
	uint32_t out = color & 0xff000000u;
	for (unsigned shift = 0u; shift < 24u; shift += 8u) {
		const float cv = (float)((color >> shift) & 0xffu);
		const float fv = (float)((fog_color >> shift) & 0xffu);
		const float mixed = fv + (cv - fv) * fog_factor;
		const int iv = (int)(mixed + 0.5f);
		const uint32_t clamped = iv <= 0 ? 0u : iv >= 255 ? 255u : (uint32_t)iv;
		out |= clamped << shift;
	}
	return out;
}

/* ATI Rage 128 Pro 256-entry FOG_TABLE lookup (MISC_3D_STATE bit 14 = 0x4000,
 * FOG_TABLE_INDEX 0x1a14, FOG_TABLE_DATA 0x1a18). Clean-room implementation
 * against ATI Rage 128 register semantics; scenario lead: codingncaffeine/OpenPowerMac. */
static inline float AtiRage128LookupFogTable(const uint8_t *fog_table, float z)
{
	if (fog_table == NULL || !(z > -1048576.0f) || !(z < 1048576.0f))
		return 1.0f;
	float clamped = z;
	if (clamped < 0.0f) clamped = 0.0f;
	if (clamped > 1.0f) clamped = 1.0f;
	const float pos = clamped * 255.0f;
	const uint32_t idx0 = (uint32_t)pos;
	const uint32_t idx1 = idx0 < 255u ? idx0 + 1u : 255u;
	const float frac = pos - (float)idx0;
	const float v0 = (float)fog_table[idx0];
	const float v1 = (float)fog_table[idx1];
	return (v0 + (v1 - v0) * frac) / 255.0f;
}

struct AtiRage128ProbeAccess {
	uint16_t offset;
	uint8_t size;
	bool write;
	uint32_t value;
};

struct AtiR100CPRejectFamily {
	uint32_t last_fail;
	uint32_t ib_size;
	uint32_t header;
	uint32_t cursor;
	uint64_t count;
	/* First/last share r100_cp_launches with APP logs. This bounded aggregate
	 * proves a family's time span, not exact ordering or counts within that span. */
	uint64_t first_seq;
	uint64_t last_seq;
	uint32_t prefix[ATI_R100_CP_REJECT_PREFIX_WORDS];
	uint8_t prefix_count;
	uint32_t rbbm_guicntl;
	uint32_t dp_src_endian;
	uint32_t dp_dst_endian;
};

struct AtiR100CPFenceEvent {
	uint64_t tick;
	uint64_t seq;
	uint32_t fail;
	uint32_t ib_size;
	uint32_t header;
	uint32_t cursor;
	uint32_t reg;
	uint32_t value;
	uint32_t tail;
	uint64_t hash;
	uint32_t prefix[10];
	uint8_t prefix_count;
	/* A=accepted launch, X=rejected launch, C=completion, S=suppressed
	 * fence, W=writeback failure. These are observed outcomes, not inferred
	 * packet semantics. */
	char kind;
};

struct AtiR100Copy8Event {
	uint64_t tick;
	uint64_t seq;
	uint32_t surface;
	uint16_t src_x, src_y;
	uint16_t dst_x, dst_y;
	uint16_t width, height;
	/* Decision 1 is reject and 2 is accept. Fail is the executor's public
	 * failure code, so the chronology never invents a finer reason than the
	 * command path actually exposes. */
	uint8_t decision;
	uint8_t guicntl;
	uint8_t src_endian;
	uint8_t dst_endian;
	uint8_t fail;
	uint16_t reasons;
};

struct AtiR100Size20Event {
	uint64_t tick;
	uint64_t seq;
	uint32_t header, control, descriptor, state, trailer;
	uint16_t reasons;
	uint16_t src_y, src_height;
	uint16_t dst_x, dst_y, dst_width, dst_height;
	uint8_t decision, fail;
	uint8_t guicntl, src_endian, dst_endian;
	uint8_t structural_valid, catalog_match, box_overlap;
};

struct AtiR100TripletEvent {
	uint64_t tick;
	uint64_t seq;
	uint32_t descriptor;
	/* Kind bits are mask=1, upload=2, copy=4. observed_stages proves packet
	 * chronology only; accepted_stages is kept separate from that evidence. */
	uint8_t kind;
	uint8_t decision;
	uint8_t fail;
	uint8_t observed_stages;
	uint8_t accepted_stages;
	uint16_t dst_x, dst_y;
	uint16_t width, height;
};

struct AtiR100TripletFamily {
	bool valid;
	uint32_t descriptor;
	uint8_t observed_stages;
	uint8_t accepted_stages;
};

enum AtiRage128PM4PaintDecisionReason {
	ATI_RAGE128_PAINT_REASON_LAYOUT = 1u << 0,
	ATI_RAGE128_PAINT_REASON_STATE_MISSING = 1u << 1,
	ATI_RAGE128_PAINT_REASON_STATE_VALUE = 1u << 2,
	ATI_RAGE128_PAINT_REASON_READ = 1u << 3,
	ATI_RAGE128_PAINT_REASON_GUI = 1u << 4,
	ATI_RAGE128_PAINT_REASON_COLOR = 1u << 5,
	ATI_RAGE128_PAINT_REASON_RECT = 1u << 6,
	ATI_RAGE128_PAINT_REASON_SINK = 1u << 7,
};

enum AtiRage128PM4HostdataRejectReason {
	ATI_RAGE128_HOSTDATA_REJECT_LAYOUT = 0,
	ATI_RAGE128_HOSTDATA_REJECT_STATE,
	ATI_RAGE128_HOSTDATA_REJECT_GUI,
	ATI_RAGE128_HOSTDATA_REJECT_GEOMETRY,
	ATI_RAGE128_HOSTDATA_REJECT_READ,
	ATI_RAGE128_HOSTDATA_REJECT_SINK,
	ATI_RAGE128_HOSTDATA_REJECT_REASONS
};

enum AtiRage128PM4Hostdata64RejectReason {
	ATI_RAGE128_HOSTDATA64_REJECT_STATE = 0,
	ATI_RAGE128_HOSTDATA64_REJECT_GUI,
	ATI_RAGE128_HOSTDATA64_REJECT_SHAPE,
	ATI_RAGE128_HOSTDATA64_REJECT_PITCH,
	ATI_RAGE128_HOSTDATA64_REJECT_TILE,
	ATI_RAGE128_HOSTDATA64_REJECT_BOUNDS,
	ATI_RAGE128_HOSTDATA64_REJECT_READ,
	ATI_RAGE128_HOSTDATA64_REJECT_SINK,
	ATI_RAGE128_HOSTDATA64_REJECT_REASONS
};
enum AtiRage128PM4Hostdata32RejectReason {
	ATI_RAGE128_HOSTDATA32_REJECT_LAYOUT = 0,
	ATI_RAGE128_HOSTDATA32_REJECT_STATE,
	ATI_RAGE128_HOSTDATA32_REJECT_GUI,
	ATI_RAGE128_HOSTDATA32_REJECT_DESCRIPTOR,
	ATI_RAGE128_HOSTDATA32_REJECT_CLIP,
	ATI_RAGE128_HOSTDATA32_REJECT_COLOR,
	ATI_RAGE128_HOSTDATA32_REJECT_RECT,
	ATI_RAGE128_HOSTDATA32_REJECT_READ,
	ATI_RAGE128_HOSTDATA32_REJECT_SINK,
	ATI_RAGE128_HOSTDATA32_REJECT_REASONS
};

struct AtiRage128PM4HostdataLength {
	uint32_t packet_words;
	uint16_t reason_mask;
	uint64_t first_seq, last_seq;
	uint64_t observed;
	uint64_t accepted;
	uint64_t layout_rejected;
	uint64_t other;
};

struct AtiRage128PM4HostdataLayoutSample {
	uint64_t seq;
	uint32_t header, packet_words;
	uint32_t payload[ATI_RAGE128_PM4_HOSTDATA_PREFIX_WORDS];
	uint16_t raw_valid;
	uint8_t header_valid, setup_valid, candidate, predicted_valid, tiled;
	/* Layout 1 is the observed F.11 default-destination form. Raster start is
	 * retained because conditional SETTINGS make a fixed nine-word assumption
	 * silently reinterpret the first pixel as the transfer count. */
	uint8_t conditional_layout, raster_start;
	uint8_t texture_offset_overlap;
	uint64_t body_hash;
	uint32_t body_nonzero, body_words_read, body_read_failures;
	uint64_t payload_hash;
	uint32_t payload_nonzero, payload_words_read, payload_read_failures;
	uint32_t gui, descriptor, clip_top_left, clip_bottom_right;
	uint32_t xy, wh, raster_word_count, expected_raster_word_count;
	uint32_t dp_datatype;
	uint16_t reason_mask;
	uint32_t predicted_base, predicted_pitch;
	uint16_t predicted_x, predicted_y, predicted_width, predicted_height;
	uint64_t predicted_extent_begin, predicted_extent_end;
};

/* Every rejected 2058-word packet enters this bounded ring. Unlike the generic
 * layout sampler, it never uses power-of-two retention: losing the four label
 * atlas packets would make "predicate missed" indistinguishable from "never
 * observed." Raw SETTINGS retain the source/color words as well as geometry. */
struct AtiRage128PM4Hostdata2058RejectSample {
	uint64_t seq;
	uint32_t header, packet_words;
	uint32_t setup[9];
	uint32_t dp_datatype;
	uint16_t raw_valid;
	uint8_t reject_stage, dp_datatype_valid, dp_datatype_provenance;
};

/* 8202 words cover both executable 128x128 uploads and a suspected 256x64
 * atlas. Retain every reject; decoding is evidence and never admission. */
struct AtiRage128PM4Hostdata8202RejectSample {
	uint64_t seq;
	uint32_t header, packet_words, setup[9];
	uint32_t dp_datatype, base, pitch, raster_word_count;
	uint16_t raw_valid, x, y, width, height;
	uint8_t reject_stage, dp_datatype_valid, dp_datatype_provenance;
	uint8_t decoded_valid, tiled;
};

#define ATI_RAGE128_REJECT_TEX_CANDIDATES 128u
struct AtiRage128RejectedTexCandidate {
	uint64_t seq, payload_hash, extent_begin, extent_end, row_span_hash;
	uint32_t header, packet_words, setup[9], base, pitch, payload_nonzero;
	uint32_t payload_words_read, payload_read_failures, raster_word_count;
	uint16_t x, y, width, height;
	uint8_t reject_stage, tiled, decoded_valid, payload_complete;
};

struct AtiRage128RejectedTexJoin {
	uint64_t trigger_seq, candidate_seq, candidate_extent_begin;
	uint64_t candidate_extent_end;
	uint32_t candidate_base, tex_size_pitch;
	uint16_t mip_overlap, matching_candidates;
	uint8_t trigger_kind, accepted_intervening, rejected_intervening, ambiguous;
};
struct AtiRage128AcceptedTexWriter {
	uint64_t seq, extent_begin, extent_end;
};

enum AtiRage128LowerHostdataDisposition {
	ATI_RAGE128_LOWER_DISP_PRIMITIVE_WITH_TEX = 0,
	ATI_RAGE128_LOWER_DISP_PRIMITIVE_NO_TEX,
	ATI_RAGE128_LOWER_DISP_SUPERSEDED,
	ATI_RAGE128_LOWER_DISP_TIMEOUT,
	ATI_RAGE128_LOWER_DISP_READ_FAILURE,
	ATI_RAGE128_LOWER_DISP_SCAN_FAILURE,
	ATI_RAGE128_LOWER_DISPOSITIONS
};

enum AtiRage128LowerHostdataJoinOutcome {
	ATI_RAGE128_LOWER_JOIN_MATCH_UNCOVERED = 0,
	ATI_RAGE128_LOWER_JOIN_INVALID_SETUP,
	ATI_RAGE128_LOWER_JOIN_TEXTURE_DISABLED,
	ATI_RAGE128_LOWER_JOIN_FILTER_UNSUPPORTED,
	ATI_RAGE128_LOWER_JOIN_MIP_UNRESOLVED,
	ATI_RAGE128_LOWER_JOIN_TEX_NOT_AFTER_UPLOAD,
	ATI_RAGE128_LOWER_JOIN_SURFACE_MISMATCH,
	ATI_RAGE128_LOWER_JOIN_OUTCOMES
};

enum AtiRage128LowerSurfaceMismatch {
	ATI_RAGE128_LOWER_MISMATCH_BASE = 1u << 0,
	ATI_RAGE128_LOWER_MISMATCH_MODE = 1u << 1,
	ATI_RAGE128_LOWER_MISMATCH_STORAGE = 1u << 2,
	ATI_RAGE128_LOWER_MISMATCH_BEGIN = 1u << 3,
	ATI_RAGE128_LOWER_MISMATCH_END = 1u << 4
};

/* Packet length is not a texture contract. Preserve the complete two small Ps
 * families so their SETTINGS boundary and payload can be derived from guest
 * bytes rather than the tempting 8x8/16x16 arithmetic coincidence. */
struct AtiRage128LowerHostdataPacket {
	uint64_t seq, hash;
	uint32_t packet_words, words_read, nonzero, read_failures;
	uint32_t packets_elapsed, tex_writes;
	uint32_t surface_base, pitch_pixels, pitch_bytes;
	uint64_t surface_extent_begin, surface_extent_end;
	uint64_t primitive_seq, selected_tex_seq;
	uint32_t selected_tex_raw, tex_size_pitch, tex_offset_valid;
	uint16_t x, y, width, height;
	uint16_t selected_width, selected_height, selected_pitch;
	uint8_t bytes_per_pixel, tiled, complete, setup_valid, disposition;
	uint8_t join_outcome, selected_mip, min_filter, mag_filter;
	uint8_t surface_mismatch_mask, writer_coverage_complete;
	uint8_t execution_licensed, execution_attempted, execution_succeeded;
	uint32_t words[ATI_RAGE128_LOWER_HOSTDATA_MAX_WORDS];
};

/* Decode only fields authored by the Apple N+10 packet. This does not identify
 * a texture consumer: keeping that separate prevents a plausible rectangle
 * from becoming an executor merely because its byte count happens to fit. */
static inline bool AtiRage128DecodeLowerHostdata(
    AtiRage128LowerHostdataPacket *packet)
{
	if (!packet || !packet->complete ||
	    (packet->packet_words != 42u && packet->packet_words != 138u) ||
	    packet->words_read != packet->packet_words)
		return false;
	const uint32_t payload_words = packet->packet_words - 10u;
	const uint32_t expected_header =
	    0xc0009400u | ((payload_words + 8u) << 16u);
	const uint32_t gui = packet->words[1];
	const uint32_t descriptor = packet->words[2];
	const uint32_t datatype = (gui >> 8u) & 0x0fu;
	const uint32_t bytes_per_pixel = datatype == 3u ? 2u : 0u;
	const uint32_t pitch_pixels = ((descriptor >> 21u) & 0x03ffu) * 8u;
	const uint32_t x = packet->words[7] & 0xffffu;
	const uint32_t y = packet->words[7] >> 16u;
	const uint32_t width = packet->words[8] & 0xffffu;
	const uint32_t height = packet->words[8] >> 16u;
	const uint64_t base = (uint64_t)(descriptor & 0x001fffffu) * 32u;
	const uint64_t pitch_bytes = (uint64_t)pitch_pixels * bytes_per_pixel;
	const uint64_t begin = base + (uint64_t)y * pitch_bytes +
	    (uint64_t)x * bytes_per_pixel;
	const uint64_t end = base + (uint64_t)(y + height - 1u) * pitch_bytes +
	    (uint64_t)(x + width) * bytes_per_pixel;
	if (packet->words[0] != expected_header ||
	    packet->words[3] != 0u || packet->words[4] != 0x08000800u ||
	    packet->words[5] != 0u || packet->words[6] != 0u ||
	    packet->words[9] != payload_words || bytes_per_pixel == 0u ||
	    (descriptor & 0x80000000u) != 0u || pitch_pixels == 0u ||
	    width == 0u || height == 0u || x + width > pitch_pixels ||
	    (uint64_t)width * height * bytes_per_pixel != payload_words * 4u ||
	    begin < base || end < begin || end > UINT32_MAX)
		return false;
	packet->surface_base = (uint32_t)base;
	packet->pitch_pixels = pitch_pixels;
	packet->pitch_bytes = (uint32_t)pitch_bytes;
	packet->surface_extent_begin = begin;
	packet->surface_extent_end = end;
	packet->x = (uint16_t)x;
	packet->y = (uint16_t)y;
	packet->width = (uint16_t)width;
	packet->height = (uint16_t)height;
	packet->bytes_per_pixel = (uint8_t)bytes_per_pixel;
	packet->tiled = 0u;
	packet->setup_valid = 1u;
	return true;
}

/* A raw Type-0 provenance record distinguishes a genuine TEX offset write
 * from an apparent address created by decoding the wrong packet range. */
struct AtiRage128LowerTexWrite {
	uint64_t upload_seq, write_seq;
	uint32_t type0_header, base_reg, payload_count, payload_index;
	uint32_t reg, value;
	uint8_t family, tex_index;
};

/* c208 is retained as chronology evidence, not an executable upload. Keeping
 * the complete guest-authored setup beside payload-read status prevents a
 * later texture match from silently promoting a partial or synthetic packet. */
struct AtiRage128C208Candidate {
	uint64_t seq;
	uint32_t header, descriptor, base, pitch_pixels;
	uint64_t extent_begin, extent_end, payload_hash;
	uint32_t payload_nonzero, payload_words_read, read_failures;
	uint32_t gui, clip_top_left, clip_bottom_right, foreground, background;
	uint32_t xy, wh, raster_word_count, dp_datatype;
	uint8_t tiled, dp_datatype_provenance, read_complete;
};

enum AtiRage128C208JoinOutcome {
	ATI_RAGE128_C208_JOINED = 0,
	ATI_RAGE128_C208_NO_PRECEDING,
	ATI_RAGE128_C208_INVALID_STATE,
	ATI_RAGE128_C208_INVALID_CANDIDATE,
	ATI_RAGE128_C208_AMBIGUOUS,
	ATI_RAGE128_C208_JOIN_OUTCOMES
};

enum AtiRage128C208StateRejectReason {
	ATI_RAGE128_C208_STATE_TEXTURE_DISABLED = 0,
	ATI_RAGE128_C208_STATE_TEX5_MISSING,
	ATI_RAGE128_C208_STATE_SEQUENCE,
	ATI_RAGE128_C208_STATE_MODE,
	ATI_RAGE128_C208_STATE_FORMAT,
	ATI_RAGE128_C208_STATE_DIMENSIONS,
	ATI_RAGE128_C208_STATE_REJECT_REASONS
};

struct AtiRage128C208JoinEvent {
	uint64_t draw_seq, tex5_seq, candidate_seq, age;
	uint32_t tex5_raw, base;
	uint64_t extent_begin, extent_end;
	uint32_t overwritten_at_draw, superseded;
	uint8_t outcome, future_only;
};

enum AtiRage128PresentationRelation {
	ATI_RAGE128_PRESENT_REL_EXACT = 0,
	ATI_RAGE128_PRESENT_REL_PARTIAL,
	ATI_RAGE128_PRESENT_REL_UNRELATED,
	ATI_RAGE128_PRESENT_REL_INVALID,
	ATI_RAGE128_PRESENT_RELATIONS
};

enum AtiRage128PresentationDestination {
	ATI_RAGE128_PRESENT_DST_EXACT = 0,
	ATI_RAGE128_PRESENT_DST_PARTIAL,
	ATI_RAGE128_PRESENT_DST_OFFSCREEN,
	ATI_RAGE128_PRESENT_DST_INVALID,
	ATI_RAGE128_PRESENT_DESTINATIONS
};

struct AtiRage128PresentationTargetCommit {
	uint64_t packet_seq, count, generation;
	uint32_t packed, base, pitch_pixels, bytes_per_pixel;
	uint32_t width, height;
	uint64_t pixels;
	uint16_t dirty_left, dirty_top, dirty_right, dirty_bottom;
	bool tiled, valid;
};

struct AtiRage128PresentationCopyEvent {
	uint64_t packet_seq, target_generation;
	uint32_t gui, src_packed, dst_packed;
	uint32_t src_base, src_pitch, dst_base, dst_pitch;
	uint32_t bytes_per_pixel;
	uint16_t src_x, src_y, dst_x, dst_y, width, height;
	uint8_t source_relation, destination_relation, outcome;
};

struct AtiRage128PresentationInterval {
	uint64_t second, packet_seq;
	uint64_t launches_delta, op25_delta, accepted_delta;
	uint64_t target_generation, target_hash, target_nonzero_bytes;
	uint64_t target_bytes;
	bool target_hash_valid;
};

struct AtiRage128PresentationCapture {
	uint64_t armed_second, copy_packet_seq, target_generation;
	AtiRage128PresentationCaptureResult result;
	bool attempted, nonvacuous;
};

/* RRG-G04500-C documents 64-byte-wide, 16-line tiles. It explicitly gives
 * the pre-checkerboard address as tile-row + tile-column + row-in-tile + byte.
 * Keep that sourced transform shared by uploads and sampling; deliberately do
 * not invent the undocumented checkerboard/SURFACE translation. */
static inline uint64_t AtiRage128TiledByteOffset(uint32_t pitch_bytes,
                                                 uint32_t x_bytes,
                                                 uint32_t y)
{
	return (uint64_t)(y / 16u) * pitch_bytes * 16u +
	       (uint64_t)(x_bytes / 64u) * 1024u +
	       (uint64_t)(y % 16u) * 64u + (x_bytes % 64u);
}

static inline bool AtiRage128ClearDepth16(
    uint8_t *vram, uint64_t aperture_size, uint32_t byte_offset,
    uint32_t pitch_pixels, bool tiled, uint16_t x, uint16_t y,
    uint16_t width, uint16_t height, uint16_t depth)
{
	/* The Ps clear is tiled. Validate the complete rectangle before the first
	 * byte changes so a bad final address cannot leave a plausible partial Z
	 * clear. The second pass uses the same RRG-sourced transform as sampling. */
	if (vram == NULL || !tiled || pitch_pixels == 0u ||
	    pitch_pixels > UINT32_MAX / 2u || width == 0u ||
	    height == 0u || (uint32_t)x + width > pitch_pixels)
		return false;
	const uint32_t pitch_bytes = pitch_pixels * 2u;
	const bool complete_tiles = (pitch_pixels % 32u) == 0u &&
	    (x % 32u) == 0u && (y % 16u) == 0u &&
	    (width % 32u) == 0u && (height % 16u) == 0u &&
	    (uint8_t)depth == (uint8_t)(depth >> 8u);
	if (complete_tiles) {
		const uint32_t tile_columns = width / 32u;
		const uint32_t tile_rows = height / 16u;
		/* A full Rage tile is exactly 1 KiB. Validate every destination tile
		 * before the first memset, preserving the same all-or-nothing aperture
		 * contract as the fallback while avoiding 307,200 address calculations
		 * per pass for the measured 640x480 clear. */
		for (uint32_t tile_row = 0u; tile_row < tile_rows; ++tile_row) {
			for (uint32_t tile_column = 0u;
			     tile_column < tile_columns; ++tile_column) {
				const uint64_t relative = AtiRage128TiledByteOffset(
				    pitch_bytes,
				    ((uint32_t)x + tile_column * 32u) * 2u,
				    (uint32_t)y + tile_row * 16u);
				if (byte_offset > aperture_size ||
				    relative > aperture_size - byte_offset ||
				    1024u > aperture_size - byte_offset - relative)
					return false;
			}
		}
		for (uint32_t tile_row = 0u; tile_row < tile_rows; ++tile_row) {
			for (uint32_t tile_column = 0u;
			     tile_column < tile_columns; ++tile_column) {
				const uint64_t relative = AtiRage128TiledByteOffset(
				    pitch_bytes,
				    ((uint32_t)x + tile_column * 32u) * 2u,
				    (uint32_t)y + tile_row * 16u);
				memset(vram + byte_offset + relative, (uint8_t)depth, 1024u);
			}
		}
		return true;
	}
	for (uint32_t row = 0u; row < height; ++row) {
		for (uint32_t column = 0u; column < width; ++column) {
			const uint64_t relative = AtiRage128TiledByteOffset(
			    pitch_bytes, ((uint32_t)x + column) * 2u,
			    (uint32_t)y + row);
			if ((uint64_t)byte_offset + relative + 2u > aperture_size)
				return false;
		}
	}
	for (uint32_t row = 0u; row < height; ++row) {
		for (uint32_t column = 0u; column < width; ++column) {
			const uint64_t relative = AtiRage128TiledByteOffset(
			    pitch_bytes, ((uint32_t)x + column) * 2u,
			    (uint32_t)y + row);
			const uint64_t address = (uint64_t)byte_offset + relative;
			vram[address] = (uint8_t)depth;
			vram[address + 1u] = (uint8_t)(depth >> 8u);
		}
	}
	return true;
}

/* Generalized 16/32-bpp, tiled/linear atomic depth clear for op=9a
 * PAINT_MULTI_CLIPPED_DST (both 0x12f033da 16-bpp and 0x12f036da 32-bpp).
 * Preflights the full destination extent before mutating a single byte. */
static inline bool AtiRage128ClearDepth(
    uint8_t *vram, uint64_t aperture_size, uint32_t byte_offset,
    uint32_t pitch_pixels, uint32_t bytes_per_pixel, bool tiled,
    uint16_t x, uint16_t y, uint16_t width, uint16_t height, uint32_t depth)
{
	if (vram == NULL ||
	    (bytes_per_pixel != 2u && bytes_per_pixel != 4u) ||
	    pitch_pixels == 0u ||
	    pitch_pixels > UINT32_MAX / bytes_per_pixel ||
	    width == 0u || height == 0u ||
	    (uint32_t)x + width > pitch_pixels)
		return false;
	if (bytes_per_pixel == 2u && tiled)
		return AtiRage128ClearDepth16(vram, aperture_size, byte_offset,
		    pitch_pixels, true, x, y, width, height, (uint16_t)depth);
	const uint32_t pitch_bytes = pitch_pixels * bytes_per_pixel;
	if (!tiled) {
		const uint64_t first = (uint64_t)byte_offset +
		    (uint64_t)y * pitch_bytes + (uint64_t)x * bytes_per_pixel;
		const uint64_t last_end = (uint64_t)byte_offset +
		    (uint64_t)(y + height - 1u) * pitch_bytes +
		    ((uint64_t)x + width) * bytes_per_pixel;
		if (first > aperture_size || last_end > aperture_size)
			return false;
		const bool byte_uniform = bytes_per_pixel == 2u
		    ? ((uint8_t)depth == (uint8_t)(depth >> 8u))
		    : (((uint8_t)depth * 0x01010101u) == depth);
		for (uint32_t row = 0u; row < height; ++row) {
			uint8_t *dst = vram + byte_offset +
			    (uint64_t)(y + row) * pitch_bytes +
			    (uint64_t)x * bytes_per_pixel;
			if (byte_uniform) {
				memset(dst, (uint8_t)depth, (size_t)width * bytes_per_pixel);
				continue;
			}
			for (uint32_t column = 0u; column < width; ++column)
				AtiRage128WriteZ(dst + (size_t)column * bytes_per_pixel,
				                 bytes_per_pixel, depth);
		}
		return true;
	}
	/* 32-bpp tiled: 64 bytes/tile row == 16 pixels wide x 16 rows high (1 KiB). */
	const bool complete_tiles = (pitch_pixels % 16u) == 0u &&
	    (x % 16u) == 0u && (y % 16u) == 0u &&
	    (width % 16u) == 0u && (height % 16u) == 0u &&
	    (((uint8_t)depth * 0x01010101u) == depth);
	if (complete_tiles) {
		const uint32_t tile_columns = width / 16u;
		const uint32_t tile_rows = height / 16u;
		for (uint32_t tile_row = 0u; tile_row < tile_rows; ++tile_row) {
			for (uint32_t tile_column = 0u;
			     tile_column < tile_columns; ++tile_column) {
				const uint64_t relative = AtiRage128TiledByteOffset(
				    pitch_bytes,
				    ((uint32_t)x + tile_column * 16u) * 4u,
				    (uint32_t)y + tile_row * 16u);
				if (byte_offset > aperture_size ||
				    relative > aperture_size - byte_offset ||
				    1024u > aperture_size - byte_offset - relative)
					return false;
			}
		}
		for (uint32_t tile_row = 0u; tile_row < tile_rows; ++tile_row) {
			for (uint32_t tile_column = 0u;
			     tile_column < tile_columns; ++tile_column) {
				const uint64_t relative = AtiRage128TiledByteOffset(
				    pitch_bytes,
				    ((uint32_t)x + tile_column * 16u) * 4u,
				    (uint32_t)y + tile_row * 16u);
				memset(vram + byte_offset + relative, (uint8_t)depth, 1024u);
			}
		}
		return true;
	}
	for (uint32_t row = 0u; row < height; ++row) {
		for (uint32_t column = 0u; column < width; ++column) {
			const uint64_t relative = AtiRage128TiledByteOffset(
			    pitch_bytes, ((uint32_t)x + column) * 4u,
			    (uint32_t)y + row);
			if (byte_offset > aperture_size ||
			    relative > aperture_size - byte_offset ||
			    4u > aperture_size - byte_offset - relative)
				return false;
		}
	}
	for (uint32_t row = 0u; row < height; ++row) {
		for (uint32_t column = 0u; column < width; ++column) {
			const uint64_t relative = AtiRage128TiledByteOffset(
			    pitch_bytes, ((uint32_t)x + column) * 4u,
			    (uint32_t)y + row);
			AtiRage128WriteZ(vram + byte_offset + relative, 4u, depth);
		}
	}
	return true;
}

/* O(1) exact aperture-fit preflight matching AtiRage128ClearDepth for both
 * linear and 64x16 tiled surfaces (16-bpp and 32-bpp). For narrow tiled
 * pitches (< 64 bytes/row), the last row of the penultimate 16-line tile
 * (prev_tile_bottom) can sit at a higher offset than y_bottom, so both rows
 * are checked at the rightmost pixel. */
static inline bool AtiRage128DepthClearFits(
    uint64_t aperture_size, uint32_t byte_offset,
    uint32_t pitch_pixels, uint32_t bytes_per_pixel, bool tiled,
    uint16_t x, uint16_t y, uint16_t width, uint16_t height)
{
	if ((bytes_per_pixel != 2u && bytes_per_pixel != 4u) ||
	    pitch_pixels == 0u ||
	    pitch_pixels > UINT32_MAX / bytes_per_pixel ||
	    width == 0u || height == 0u ||
	    (uint32_t)x + width > pitch_pixels ||
	    byte_offset > aperture_size)
		return false;
	const uint32_t pitch_bytes = pitch_pixels * bytes_per_pixel;
	const uint32_t y_bottom = (uint32_t)y + (uint32_t)height - 1u;
	if (!tiled) {
		const uint64_t first = (uint64_t)byte_offset +
		    (uint64_t)y * pitch_bytes + (uint64_t)x * bytes_per_pixel;
		const uint64_t last_end = (uint64_t)byte_offset +
		    (uint64_t)y_bottom * pitch_bytes +
		    ((uint64_t)x + width) * bytes_per_pixel;
		return first <= aperture_size && last_end <= aperture_size;
	}
	const uint32_t x_last_bytes =
	    ((uint32_t)x + (uint32_t)width - 1u) * bytes_per_pixel;
	const uint64_t bottom_rel =
	    AtiRage128TiledByteOffset(pitch_bytes, x_last_bytes, y_bottom);
	if (bottom_rel > aperture_size - byte_offset ||
	    bytes_per_pixel > aperture_size - byte_offset - bottom_rel)
		return false;
	if ((y_bottom / 16u) > ((uint32_t)y / 16u)) {
		const uint32_t prev_tile_bottom = (y_bottom & ~15u) - 1u;
		const uint64_t prev_rel =
		    AtiRage128TiledByteOffset(pitch_bytes, x_last_bytes, prev_tile_bottom);
		if (prev_rel > aperture_size - byte_offset ||
		    bytes_per_pixel > aperture_size - byte_offset - prev_rel)
			return false;
	}
	return true;
}

static inline uint16_t AtiRage128Hostdata16(uint16_t value,
                                            bool host_big_endian)
{
	/* RRG-G04500-C: bit 29 swaps bytes within each 15/16-bpp word. */
	return host_big_endian
	    ? (uint16_t)((value << 8u) | (value >> 8u)) : value;
}

struct AtiRage128TextureWordCensus {
	uint64_t hash;
	uint32_t nonzero16;
	uint32_t words16;
	uint32_t oob16;
};

struct AtiRage128TextureUploadDescriptor {
	uint32_t base, pitch_pixels;
	uint64_t extent_begin, extent_end;
	bool tiled;
};

struct AtiRage128TextureUploadHistoryRecord {
	uint64_t seq;
	/* Sink order and PM4 producer order are different clocks. Retain both so an
	 * authentic tap can name the exact lower packet instead of inferring origin
	 * from a coincidental 32x8 transfer shape. */
	uint64_t producer_seq;
	uint32_t base, pitch_pixels;
	uint64_t extent_begin, extent_end;
	uint64_t source_hash, readback_hash;
	uint32_t source_nonzero16, source_words16, readback_nonzero16;
	bool tiled, host_big_endian, readback_valid, equal;
	uint8_t producer_kind;
};

static inline uint64_t AtiRage128TextureHash16(uint64_t hash, uint16_t value)
{
	/* Canonical little-endian bytes make source and VRAM comparable without
	 * depending on the host CPU's uint16_t representation. */
	hash ^= (uint8_t)value;
	hash *= UINT64_C(1099511628211);
	hash ^= (uint8_t)(value >> 8u);
	hash *= UINT64_C(1099511628211);
	return hash;
}

static inline bool AtiRage128CensusHostdata16(
    const uint32_t *raster_words, uint32_t raster_word_count,
    uint32_t pixel_count, bool host_big_endian,
    AtiRage128TextureWordCensus *census)
{
	if (raster_words == NULL || census == NULL || pixel_count == 0u ||
	    raster_word_count != (pixel_count + 1u) / 2u)
		return false;
	AtiRage128TextureWordCensus result = {};
	result.hash = UINT64_C(14695981039346656037);
	result.words16 = pixel_count;
	for (uint32_t pixel = 0u; pixel < pixel_count; ++pixel) {
		const uint32_t word = raster_words[pixel / 2u];
		uint16_t value = (pixel & 1u) != 0u
		    ? (uint16_t)(word >> 16u) : (uint16_t)word;
		value = AtiRage128Hostdata16(value, host_big_endian);
		result.hash = AtiRage128TextureHash16(result.hash, value);
		result.nonzero16 += value != 0u ? 1u : 0u;
	}
	*census = result;
	return true;
}

static inline bool AtiRage128DecodeHostdata16Descriptor(
    uint32_t encoded, uint32_t width, uint32_t height,
    AtiRage128TextureUploadDescriptor *descriptor)
{
	if (descriptor == NULL || width == 0u || height == 0u)
		return false;
	AtiRage128TextureUploadDescriptor result = {};
	result.base = (encoded & 0x001fffffu) * 32u;
	result.pitch_pixels = ((encoded >> 21u) & 0x03ffu) * 8u;
	result.tiled = (encoded & 0x80000000u) != 0u;
	if (result.pitch_pixels == 0u || width > result.pitch_pixels)
		return false;
	const uint32_t pitch_bytes = result.pitch_pixels * 2u;
	uint64_t min_relative = UINT64_MAX, max_relative = 0u;
	for (uint32_t y = 0u; y < height; ++y) {
		for (uint32_t x = 0u; x < width; ++x) {
			const uint64_t relative = result.tiled
			    ? AtiRage128TiledByteOffset(pitch_bytes, x * 2u, y)
			    : (uint64_t)y * pitch_bytes + (uint64_t)x * 2u;
			if (relative < min_relative) min_relative = relative;
			if (relative > max_relative) max_relative = relative;
		}
	}
	result.extent_begin = (uint64_t)result.base + min_relative;
	result.extent_end = (uint64_t)result.base + max_relative + 2u;
	if (result.extent_end <= result.extent_begin)
		return false;
	*descriptor = result;
	return true;
}

static inline bool AtiRage128CensusTextureSurface16(
    const uint8_t *vram, uint64_t vram_size, uint32_t encoded_offset,
    uint32_t pitch_pixels, uint32_t width, uint32_t height,
    AtiRage128TextureWordCensus *census)
{
	if (vram == NULL || census == NULL || pitch_pixels == 0u || width == 0u ||
	    height == 0u || width > pitch_pixels)
		return false;
	AtiRage128TextureWordCensus result = {};
	result.hash = UINT64_C(14695981039346656037);
	result.words16 = width * height;
	for (uint32_t y = 0u; y < height; ++y) {
		for (uint32_t x = 0u; x < width; ++x) {
			uint64_t address = 0u;
			if (!AtiRage128TextureByteAddress(encoded_offset, pitch_pixels,
			        2u, x, y, &address) || address + 2u > vram_size) {
				result.oob16++;
				continue;
			}
			const uint16_t value = (uint16_t)(vram[address] |
			    ((uint16_t)vram[address + 1u] << 8u));
			result.hash = AtiRage128TextureHash16(result.hash, value);
			result.nonzero16 += value != 0u ? 1u : 0u;
		}
	}
	*census = result;
	return true;
}

static inline const AtiRage128TextureUploadHistoryRecord *
AtiRage128FindNewestCoveringUpload(
    const AtiRage128TextureUploadHistoryRecord *records, uint32_t count,
    uint64_t address, uint32_t byte_count)
{
	if (records == NULL || byte_count == 0u)
		return NULL;
	const AtiRage128TextureUploadHistoryRecord *newest = NULL;
	for (uint32_t i = 0u; i < count; ++i) {
		const AtiRage128TextureUploadHistoryRecord *record = &records[i];
		if (record->seq == 0u || address < record->extent_begin ||
		    address > record->extent_end ||
		    byte_count > record->extent_end - address)
			continue;
		if (newest == NULL || record->seq > newest->seq)
			newest = record;
	}
	return newest;
}

static inline void AtiRage128StoreTextureUpload(
    AtiRage128TextureUploadHistoryRecord *records, uint32_t capacity,
    uint64_t *total, uint64_t *overwritten,
    AtiRage128TextureUploadHistoryRecord record)
{
	if (records == NULL || capacity == 0u || total == NULL || overwritten == NULL)
		return;
	record.seq = ++*total;
	const uint32_t slot = (uint32_t)((record.seq - 1u) % capacity);
	if (records[slot].seq != 0u)
		++*overwritten;
	records[slot] = record;
}

static inline bool AtiRage128CensusUploadSurface16(
    const uint8_t *vram, uint64_t vram_size,
    const AtiRage128TextureUploadDescriptor *descriptor,
    uint32_t width, uint32_t height,
    AtiRage128TextureWordCensus *census)
{
	if (vram == NULL || descriptor == NULL || census == NULL ||
	    descriptor->pitch_pixels == 0u || width == 0u || height == 0u ||
	    width > descriptor->pitch_pixels)
		return false;
	AtiRage128TextureWordCensus result = {};
	result.hash = UINT64_C(14695981039346656037);
	result.words16 = width * height;
	const uint32_t pitch_bytes = descriptor->pitch_pixels * 2u;
	for (uint32_t y = 0u; y < height; ++y) {
		for (uint32_t x = 0u; x < width; ++x) {
			const uint64_t relative = descriptor->tiled
			    ? AtiRage128TiledByteOffset(pitch_bytes, x * 2u, y)
			    : (uint64_t)y * pitch_bytes + (uint64_t)x * 2u;
			const uint64_t address = (uint64_t)descriptor->base + relative;
			if (address > vram_size || vram_size - address < 2u) {
				result.oob16++;
				continue;
			}
			const uint16_t value = (uint16_t)(vram[address] |
			    ((uint16_t)vram[address + 1u] << 8u));
			result.hash = AtiRage128TextureHash16(result.hash, value);
			result.nonzero16 += value != 0u ? 1u : 0u;
		}
	}
	*census = result;
	return true;
}

static inline bool AtiRage128ReadTextureRaw(
    const uint8_t *vram, uint64_t vram_size, uint64_t address,
    uint32_t texel_bytes, uint32_t *raw)
{
	if (vram == NULL || raw == NULL || (texel_bytes != 2u && texel_bytes != 4u) ||
	    address > vram_size || vram_size - address < texel_bytes)
		return false;
	uint32_t value = (uint32_t)vram[address] |
	    ((uint32_t)vram[address + 1u] << 8u);
	if (texel_bytes == 4u)
		value |= ((uint32_t)vram[address + 2u] << 16u) |
		    ((uint32_t)vram[address + 3u] << 24u);
	*raw = value;
	return true;
}

/* SDK F.24 names 0x00030034 as the ring-walk triangle-list form. The software
 * rasterizer consumes independent triples, so adjacent strip/fan controls are
 * not equivalent even when a captured payload happens to have three vertices. */
static inline bool AtiRage128IsTriangleListControl(uint32_t control)
{
	return control == ATI_RAGE128_681_VC_CNTL_TRI_LIST3_RING;
}

/* SDK F.24 Table F-44 VC_CNTL: bits 3:0 VC_PRIM_TYPE (4 list, 5 fan, 6 strip),
 * bits 5:4 PRIM_WALK (3 = ring buffer, FTLVERTEX data inline), bits 31:16
 * NUM_VERTEX. F.25.4-F.25.6 define the triangles: list (3k,3k+1,3k+2), fan
 * (1,i,i+1), strip (i,i+1,i+2).
 *
 * #2852 G3D-E2: the renderer only admits the exact 3-vertex ring list
 * 0x00030034, but Deus Ex also sends longer lists, fans and strips. Expanding
 * one of those into an independent-triangle vertex list under that exact
 * control reuses the admitted renderer unchanged. For triangle strips
 * (prim_type == 6), odd triangles swap the first two vertices (t+1, t, t+2)
 * to preserve both winding orientation under active face culling and the
 * provoking vertex (t+2) for flat shading.
 * Returns the expanded word count, or 0 when the packet does not have the
 * exact ring-walk shape (NUM_VERTEX must equal the inline vertex count).
 * Type-2 triangles, indexed/list walks and partial vertices stay rejected. */
static inline uint32_t AtiRage128ExpandRingTopology(
	uint32_t control, uint32_t dwords_per_vertex,
	const uint32_t *words, uint32_t word_count,
	uint32_t *out, uint32_t out_capacity_words)
{
	const uint32_t prim_type = control & 0x0fu;
	if ((control & 0x0000fff0u) != 0x00000030u || dwords_per_vertex == 0u ||
	    word_count % dwords_per_vertex != 0u || words == NULL || out == NULL)
		return 0u;
	const uint32_t n = word_count / dwords_per_vertex;
	if ((control >> 16u) != n || n < 3u)
		return 0u;
	uint32_t triangles = 0u;
	if (prim_type == 4u) {
		if (n % 3u != 0u)
			return 0u;
		triangles = n / 3u;
	} else if (prim_type == 5u || prim_type == 6u) {
		triangles = n - 2u;
	} else {
		return 0u;
	}
	const uint64_t need = (uint64_t)triangles * 3u * dwords_per_vertex;
	if (need > out_capacity_words)
		return 0u;
	uint32_t used = 0u;
	for (uint32_t t = 0u; t < triangles; ++t) {
		uint32_t v[3];
		if (prim_type == 4u) {
			v[0] = 3u * t; v[1] = 3u * t + 1u; v[2] = 3u * t + 2u;
		} else if (prim_type == 5u) {
			v[0] = 0u; v[1] = t + 1u; v[2] = t + 2u;
		} else if ((t & 1u) != 0u) {
			/* Swap first two vertices on odd strip triangles to preserve winding
			 * while keeping v[2] = t + 2 as the flat-shading provoking vertex. */
			v[0] = t + 1u; v[1] = t; v[2] = t + 2u;
		} else {
			v[0] = t; v[1] = t + 1u; v[2] = t + 2u;
		}
		for (unsigned k = 0u; k < 3u; ++k)
			for (uint32_t w = 0u; w < dwords_per_vertex; ++w)
				out[used++] = words[v[k] * dwords_per_vertex + w];
	}
	return used;
}

static inline bool AtiRage128FloatFinite(float value)
{
	/* Keep the shared C/C++ header independent of libm classification macros. */
	return value == value && value <= 3.402823466e+38F &&
	       value >= -3.402823466e+38F;
}

enum AtiRage128VertexRejectMask {
	ATI_RAGE128_VERTEX_REJECT_X = 1u << 0,
	ATI_RAGE128_VERTEX_REJECT_Y = 1u << 1,
	ATI_RAGE128_VERTEX_REJECT_Z = 1u << 2,
	ATI_RAGE128_VERTEX_REJECT_RHW = 1u << 3,
	ATI_RAGE128_VERTEX_REJECT_S = 1u << 4,
	ATI_RAGE128_VERTEX_REJECT_T = 1u << 5,
	ATI_RAGE128_VERTEX_REJECT_RHW_NONPOSITIVE = 1u << 6,
	ATI_RAGE128_VERTEX_REJECT_COMPONENT_NONFINITE = 1u << 7,
	ATI_RAGE128_VERTEX_REJECT_COMPONENT_RANGE = 1u << 8
};

static inline uint32_t AtiRage128Vertex3DRejectMask(
    float x, float y, float z, float rhw, float s, float t,
    const float *components, uint32_t component_count)
{
	uint32_t mask = 0u;
	if (!AtiRage128FloatFinite(x)) mask |= ATI_RAGE128_VERTEX_REJECT_X;
	if (!AtiRage128FloatFinite(y)) mask |= ATI_RAGE128_VERTEX_REJECT_Y;
	if (!AtiRage128FloatFinite(z)) mask |= ATI_RAGE128_VERTEX_REJECT_Z;
	if (!AtiRage128FloatFinite(rhw)) mask |= ATI_RAGE128_VERTEX_REJECT_RHW;
	if (!AtiRage128FloatFinite(s)) mask |= ATI_RAGE128_VERTEX_REJECT_S;
	if (!AtiRage128FloatFinite(t)) mask |= ATI_RAGE128_VERTEX_REJECT_T;
	if (!(rhw > 0.0f)) mask |= ATI_RAGE128_VERTEX_REJECT_RHW_NONPOSITIVE;
	for (uint32_t i = 0u; i < component_count; ++i) {
		if (components == NULL || !AtiRage128FloatFinite(components[i]))
			mask |= ATI_RAGE128_VERTEX_REJECT_COMPONENT_NONFINITE;
		else if (components[i] < 0.0f || components[i] > 1.0f)
			mask |= ATI_RAGE128_VERTEX_REJECT_COMPONENT_RANGE;
	}
	return mask;
}

static inline bool AtiRage128ValidateVertex3D(
    float x, float y, float z, float rhw, float s, float t,
    const float *components, uint32_t component_count)
{
	/* F.24's B/G/R/A float form is normalized. Classify before the
	 * float-to-byte conversion so hostile NaNs cannot invoke undefined casts. */
	return AtiRage128Vertex3DRejectMask(
	    x, y, z, rhw, s, t, components, component_count) == 0u;
}

static inline bool AtiRage128ClipTriangleBounds(
    float min_x, float max_x, float min_y, float max_y,
    uint32_t width, uint32_t height, int32_t *left, int32_t *right,
    int32_t *top, int32_t *bottom)
{
	/* IEEE floats represent every integer only through 2^24. Real Rage pitches
	 * are far smaller; this ceiling keeps floor/ceil-to-int defined if a corrupt
	 * mode reaches the renderer. Clip in float space before converting. */
	if (left == NULL || right == NULL || top == NULL || bottom == NULL ||
	    width == 0u || height == 0u || width > 0x01000000u ||
	    height > 0x01000000u || !AtiRage128FloatFinite(min_x) ||
	    !AtiRage128FloatFinite(max_x) || !AtiRage128FloatFinite(min_y) ||
	    !AtiRage128FloatFinite(max_y) || min_x > max_x ||
	    min_y > max_y || max_x < 0.0f || max_y < 0.0f ||
	    min_x > (float)(width - 1u) || min_y > (float)(height - 1u))
		return false;
	if (min_x < 0.0f) min_x = 0.0f;
	if (min_y < 0.0f) min_y = 0.0f;
	if (max_x > (float)(width - 1u)) max_x = (float)(width - 1u);
	if (max_y > (float)(height - 1u)) max_y = (float)(height - 1u);
	*left = (int32_t)min_x;
	*right = (int32_t)max_x;
	if ((float)*right < max_x) (*right)++;
	*top = (int32_t)min_y;
	*bottom = (int32_t)max_y;
	if ((float)*bottom < max_y) (*bottom)++;
	return *left <= *right && *top <= *bottom;
}

static inline bool AtiRage128ClipTriangleScissor(
    float min_x, float max_x, float min_y, float max_y,
    uint32_t width, uint32_t height, uint32_t sc_top_left,
    uint32_t sc_bottom_right, int32_t *left, int32_t *right,
    int32_t *top, int32_t *bottom)
{
	const uint32_t sc_left = sc_top_left & 0x3fffu;
	const uint32_t sc_top = (sc_top_left >> 16u) & 0x3fffu;
	const uint32_t sc_right = sc_bottom_right & 0x3fffu;
	const uint32_t sc_bottom = (sc_bottom_right >> 16u) & 0x3fffu;
	if (sc_left > sc_right || sc_top > sc_bottom)
		return false;
	const uint32_t clip_width = sc_right < width ? sc_right + 1u : width;
	const uint32_t clip_height = sc_bottom < height ? sc_bottom + 1u : height;
	if (!AtiRage128ClipTriangleBounds(min_x, max_x, min_y, max_y,
	        clip_width, clip_height, left, right, top, bottom))
		return false;
	if (*left < (int32_t)sc_left) *left = (int32_t)sc_left;
	if (*top < (int32_t)sc_top) *top = (int32_t)sc_top;
	return *left <= *right && *top <= *bottom;
}

static inline bool AtiRage128UploadHostdata16(
    uint8_t *vram, uint64_t vram_size, uint32_t dst_pitch_offset,
    uint32_t width, uint32_t height, const uint32_t *raster_words,
    uint32_t raster_word_count, bool host_big_endian)
{
	if (vram == NULL || raster_words == NULL || width == 0u || height == 0u)
		return false;
	const uint64_t pixels = (uint64_t)width * height;
	if (pixels > UINT32_MAX || raster_word_count != (pixels + 1u) / 2u)
		return false;
	const uint32_t pitch_pixels = ((dst_pitch_offset >> 21u) & 0x03ffu) * 8u;
	const uint32_t pitch_bytes = pitch_pixels * 2u;
	const uint64_t base = (uint64_t)(dst_pitch_offset & 0x001fffffu) * 32u;
	const bool tiled = (dst_pitch_offset & 0x80000000u) != 0u;
	if (pitch_pixels == 0u || width > pitch_pixels)
		return false;
	uint64_t min_relative = UINT64_MAX, max_relative = 0u;
	for (uint32_t y = 0u; y < height; ++y) {
		for (uint32_t x = 0u; x < width; ++x) {
			const uint64_t relative = tiled
			    ? AtiRage128TiledByteOffset(pitch_bytes, x * 2u, y)
			    : (uint64_t)y * pitch_bytes + (uint64_t)x * 2u;
			if (relative < min_relative)
				min_relative = relative;
			if (relative > max_relative)
				max_relative = relative;
		}
	}
	/* Preflight the full sourced transform before the first store. Otherwise a
	 * near-end tiled packet mutates earlier tiles and then reports rejection. */
	if (vram_size < 2u || base > vram_size || min_relative > max_relative ||
	    min_relative > vram_size - base || max_relative > vram_size - base ||
	    min_relative + base > vram_size - 2u ||
	    max_relative + base > vram_size - 2u)
		return false;
	for (uint32_t y = 0u; y < height; ++y) {
		for (uint32_t x = 0u; x < width; ++x) {
			const uint32_t pixel = y * width + x;
			const uint32_t word = raster_words[pixel / 2u];
			uint16_t value = (pixel & 1u) != 0u
			    ? (uint16_t)(word >> 16u) : (uint16_t)word;
			value = AtiRage128Hostdata16(value, host_big_endian);
			const uint64_t relative = tiled
			    ? AtiRage128TiledByteOffset(pitch_bytes, x * 2u, y)
			    : (uint64_t)y * pitch_bytes + (uint64_t)x * 2u;
			vram[base + relative] = (uint8_t)value;
			vram[base + relative + 1u] = (uint8_t)(value >> 8u);
		}
	}
	return true;
}

static inline bool AtiRage128UploadHostdata16Rect(
    uint8_t *vram, uint64_t vram_size, uint32_t dst_pitch_offset,
    uint32_t dst_x, uint32_t dst_y, uint32_t width, uint32_t height,
    const uint32_t *raster_words, uint32_t raster_word_count,
    bool host_big_endian)
{
	/* Keep the long-standing origin path byte-identical. Apple splits its
	 * 256x128 texture only because one PM4 packet cannot hold every row; the
	 * tail still uses the same RRG tile transform, not a second layout. */
	if (dst_x == 0u && dst_y == 0u)
		return AtiRage128UploadHostdata16(vram, vram_size, dst_pitch_offset,
		    width, height, raster_words, raster_word_count, host_big_endian);
	if (vram == NULL || raster_words == NULL || width == 0u || height == 0u)
		return false;
	const uint64_t pixels = (uint64_t)width * height;
	if (pixels > UINT32_MAX || raster_word_count != (pixels + 1u) / 2u)
		return false;
	const uint32_t pitch_pixels =
	    ((dst_pitch_offset >> 21u) & 0x03ffu) * 8u;
	const uint32_t pitch_bytes = pitch_pixels * 2u;
	const uint64_t base =
	    (uint64_t)(dst_pitch_offset & 0x001fffffu) * 32u;
	const bool tiled = (dst_pitch_offset & 0x80000000u) != 0u;
	if (pitch_pixels == 0u || (uint64_t)dst_x + width > pitch_pixels)
		return false;
	uint64_t min_relative = UINT64_MAX, max_relative = 0u;
	for (uint32_t y = 0u; y < height; ++y) {
		for (uint32_t x = 0u; x < width; ++x) {
			const uint32_t absolute_x = dst_x + x;
			const uint32_t absolute_y = dst_y + y;
			const uint64_t relative = tiled
			    ? AtiRage128TiledByteOffset(
			          pitch_bytes, absolute_x * 2u, absolute_y)
			    : (uint64_t)absolute_y * pitch_bytes +
			          (uint64_t)absolute_x * 2u;
			if (relative < min_relative) min_relative = relative;
			if (relative > max_relative) max_relative = relative;
		}
	}
	/* Preflight every transformed byte before storing the first tail texel. A
	 * rejected tail must not leave a convincing partial row in VRAM. */
	if (vram_size < 2u || base > vram_size || min_relative > max_relative ||
	    min_relative > vram_size - base || max_relative > vram_size - base ||
	    min_relative + base > vram_size - 2u ||
	    max_relative + base > vram_size - 2u)
		return false;
	for (uint32_t y = 0u; y < height; ++y) {
		for (uint32_t x = 0u; x < width; ++x) {
			const uint32_t pixel = y * width + x;
			const uint32_t word = raster_words[pixel / 2u];
			uint16_t value = (pixel & 1u) != 0u
			    ? (uint16_t)(word >> 16u) : (uint16_t)word;
			value = AtiRage128Hostdata16(value, host_big_endian);
			const uint32_t absolute_x = dst_x + x;
			const uint32_t absolute_y = dst_y + y;
			const uint64_t relative = tiled
			    ? AtiRage128TiledByteOffset(
			          pitch_bytes, absolute_x * 2u, absolute_y)
			    : (uint64_t)absolute_y * pitch_bytes +
			          (uint64_t)absolute_x * 2u;
			vram[base + relative] = (uint8_t)value;
			vram[base + relative + 1u] = (uint8_t)(value >> 8u);
		}
	}
	return true;
}

static inline bool AtiRage128NormalizedWrapTexel(float coordinate,
                                                 uint32_t dimension,
                                                 uint32_t clamp_mode,
                                                 bool cylindrical_wrap,
                                                 uint32_t *texel)
{
	/* SDK 6.6.3 defines S/T in normalized 0..1 space and clamp mode 0 as
	 * repeating wrap. Convert to texel space before flooring: truncating the
	 * normalized float itself collapses almost every sample onto texel zero.
	 * Mirror/clamp/border and cylindrical wrap remain fail-closed until a live
	 * Ps draw and their documented edge rules can be pinned independently. */
	if (texel == NULL || dimension == 0u ||
	    (dimension & (dimension - 1u)) != 0u || clamp_mode != 0u ||
	    cylindrical_wrap || !(coordinate > -1048576.0f) ||
	    !(coordinate < 1048576.0f))
		return false;
	const double scaled = (double)coordinate * (double)dimension;
	int64_t cell = (int64_t)scaled;
	if ((double)cell > scaled)
		--cell;
	int64_t wrapped = cell % (int64_t)dimension;
	if (wrapped < 0)
		wrapped += dimension;
	*texel = (uint32_t)wrapped;
	return true;
}

static inline bool AtiRage128ResolveTextureCoordinate(float supplied_st,
                                                      float interpolated_rhw,
                                                      bool perspective_disabled,
                                                      float *normalized)
{
	/* SDK F.24 supplies S/T alongside RHW, and live Ps vertices carry the
	 * perspective-weighted numerator (S is approximately RHW near S=1). The
	 * texture unit divides that interpolated numerator once when perspective is
	 * enabled. Multiplying S/T by RHW again collapses real 32x32 textures onto
	 * texel zero. Affine mode deliberately bypasses the divide. */
	if (normalized == NULL || !(supplied_st > -1048576.0f) ||
	    !(supplied_st < 1048576.0f))
		return false;
	if (perspective_disabled) {
		*normalized = supplied_st;
		return true;
	}
	if (!(interpolated_rhw > 0.0f) ||
	    !(interpolated_rhw < 1048576.0f))
		return false;
	const float resolved = supplied_st / interpolated_rhw;
	if (!(resolved > -1048576.0f) || !(resolved < 1048576.0f))
		return false;
	*normalized = resolved;
	return true;
}

struct AtiRage128PM4PaintDecision {
	/* Keep the ring identity beside the decoded decision: otherwise a later
	 * repaint can look like guest intent without proving which packet supplied
	 * the color and rectangle. These fields observe only; they never steer PM4. */
	uint64_t launch, seq, packet_seq;
	uint32_t indirect_offset, cursor, header;
	uint32_t default_offset, default_pitch, gui, color;
	uint32_t first_rect_tl, first_rect_br;
	uint16_t union_left, union_top, union_right, union_bottom;
	uint16_t packet_words, rect_count, reasons;
	/* state_valid bits are offset/pitch; raw_valid bits are GUI/color/rects.
	 * Artifact bits identify overlap with the two measured #863 boxes. */
	uint8_t state_valid, raw_valid, artifact_overlap, decision;
};

typedef bool (*AtiRage128ProbeMonoInvert32Fn)(void *, uint32_t offset,
    uint32_t pitch_pixels, uint32_t x, uint32_t y, uint32_t width,
    uint32_t height, uint32_t bitmap0, uint32_t bitmap1);

enum AtiRage128PM4PaintMultiFamily {
	ATI_RAGE128_PAINT_MULTI_OTHER = 0,
	ATI_RAGE128_PAINT_MULTI_DEFAULT_DST = 1,
	ATI_RAGE128_PAINT_MULTI_EXPLICIT_DST = 2,
	ATI_RAGE128_PAINT_MULTI_CLIPPED_DST = 3
};

enum AtiRage128PM4DepthClearRejectReason {
	ATI_RAGE128_DEPTH_CLEAR_REJECT_LAYOUT = 0,
	ATI_RAGE128_DEPTH_CLEAR_REJECT_STATE,
	ATI_RAGE128_DEPTH_CLEAR_REJECT_GUI,
	ATI_RAGE128_DEPTH_CLEAR_REJECT_DESCRIPTOR,
	ATI_RAGE128_DEPTH_CLEAR_REJECT_CLIP,
	ATI_RAGE128_DEPTH_CLEAR_REJECT_COLOR,
	ATI_RAGE128_DEPTH_CLEAR_REJECT_RECT,
	ATI_RAGE128_DEPTH_CLEAR_REJECT_SINK,
	ATI_RAGE128_DEPTH_CLEAR_REJECT_REASONS
};

struct AtiRage128PM4PaintMultiSample {
	uint64_t seq;
	uint32_t header, gui, pitch_offset, clip_tl, clip_br, color, xy, wh;
	uint32_t dst_base, dst_pitch, z_base, z_pitch;
	uint16_t packet_words, x, y, width, height;
	/* raw_valid names words read after the header. Z comparison is valid only
	 * when both independently authored context words are present. */
	uint8_t family, dst_datatype, dst_tiled, dst_valid;
	uint8_t z_valid, z_tiled, z_overlap, z_exact, raw_valid;
};

struct AtiRage128TexturePairEvent {
	uint64_t upload_seq, primitive_seq;
	uint32_t packets_elapsed, words_elapsed;
	uint32_t upload_base, upload_end, upload_pitch_bytes;
	uint32_t dp_datatype, payload_nonzero;
	uint64_t payload_hash;
	uint32_t tex_size_pitch;
	uint32_t tex_offset[ATI_RAGE128_TEXTURE_PAIR_MIPS];
	uint16_t mip_overlap, mode_mismatch;
	uint8_t upload_tile, dp_datatype_provenance;
};

typedef void (*AtiRage128ProbePaintDecisionFn)(
    void *opaque, const AtiRage128PM4PaintDecision *event);

struct AtiR100CPOversizeFamily {
	uint32_t ib_size;
	uint32_t base;
	uint32_t prefix[ATI_R100_CP_OVERSIZE_EDGE_WORDS];
	uint32_t suffix[ATI_R100_CP_OVERSIZE_EDGE_WORDS];
	uint8_t prefix_count;
	uint8_t suffix_count;
	uint64_t hash;
	uint64_t count;
	uint64_t fetch_ok;
	uint64_t fetch_fail;
	uint64_t different;
};

struct AtiR100CP3910ControlFamily {
	uint32_t words[ATI_R100_CP_IB3910_CONTROL_WORDS];
	uint64_t count;
};

/* #2509 overrun map. Classification of one address or IB span against the
 * configured physical window: inside, outside, or not resolvable through the
 * GART at launch time (an unresolved address is not counted as outside). */
#define ATI_RAGE128_OVERRUN_SPAN_INSIDE 0u
#define ATI_RAGE128_OVERRUN_SPAN_OUTSIDE 1u
#define ATI_RAGE128_OVERRUN_SPAN_UNRESOLVED 2u
#define ATI_RAGE128_OVERRUN_REASON_INVALID_SIZE 0u
#define ATI_RAGE128_OVERRUN_REASON_WRAP 1u
#define ATI_RAGE128_OVERRUN_REASON_PACKET 2u
/* First N malformed events retained verbatim; later ones are only counted. */
#define ATI_RAGE128_PM4_OVERRUN_RECORDS 16u

struct AtiRage128PM4OverrunRecord {
	uint64_t launch;      /* pm4_launches ordinal of the IB */
	uint32_t indoff;      /* IB start as a GART (GPU) offset */
	uint32_t ib_phys;     /* guest physical address of the IB's first dword */
	uint32_t indsize;     /* IB size in dwords */
	uint32_t cursor;      /* dword index of the offending header */
	uint32_t header_phys; /* guest physical address of that header */
	uint32_t header;      /* header value as the card read it */
	uint8_t reason;       /* ATI_RAGE128_OVERRUN_REASON_* */
	uint8_t span;         /* ATI_RAGE128_OVERRUN_SPAN_* of the whole IB */
	bool ib_phys_valid;
	bool header_valid;    /* false for invalid_size/wrap: no header was read */
};

#define ATI_RAGE128_2D_REJECT_KEYS 48u
enum {
	ATI_RAGE128_2D_REJECT_STATE = 0,
	ATI_RAGE128_2D_REJECT_GUI,
	ATI_RAGE128_2D_REJECT_COLOR,
	ATI_RAGE128_2D_REJECT_RECT,
	ATI_RAGE128_2D_REJECT_SINK,
	ATI_RAGE128_2D_REJECT_LAYOUT,
	ATI_RAGE128_2D_REJECT_SHAPE,
	ATI_RAGE128_2D_REJECT_UNIMPLEMENTED,
	ATI_RAGE128_2D_REJECT_REASON_COUNT
};
struct AtiRage128TwoDReject {
	uint8_t opcode;
	uint8_t reason;
	uint32_t gui;
	uint32_t pitch;      /* stride in pixels as the op decodes it; 0 if none */
	uint32_t words;
	uint64_t count;
};

class DeviceStateWriter;
class DeviceStateReader;

struct Pm4GartLaunchCache;

struct AtiRage128ProbeDevice {
	uint32_t base;
	bool initialized;
	/* Only documented writable fields in MEM_CNTL's low byte persist after a
	 * guest write. Fresh state remains unknown; reserved bit 2 keeps the
	 * census-one policy rather than gaining readback. */
	bool mem_cntl_low_byte_valid;
	uint8_t mem_cntl_low_byte_value;
	/* Coherent topology supplies only its three self-describing resource
	 * values: APER1 base, register-aperture base, and register-aperture size.
	 * Physical callback words are byte-swapped because the live Apple helper
	 * converts the little-endian PCI registers to logical PPC values. No
	 * neighboring register or runtime status is implied. */
	bool coherent_apertures;
	/* The R100 identity has different configuration-register dependencies from
	 * Rage128. Keep this separate from coherent_apertures so the shared BAR
	 * topology alone cannot silently change the established Rage128 contract. */
	bool r100_identity;
	/* The NDRV reads MC_AGP_LOCATION before its first write and caches the
	 * aperture start for every CP submission. Preserve later guest writes, but
	 * keep unwritten state distinguishable from the topology-derived firmware
	 * value so reset starts a fresh generation rather than replaying old state. */
	bool r100_mc_agp_location_written;
	uint32_t r100_mc_agp_location;
	/* R100 GUI scratch registers can shadow into a guest-authored 32-byte
	 * memory area. Keep this separate from the Rage128 PM4 observer: the Mac
	 * NDRV uses the shadow as its completion contract even before accelerated
	 * drawing is supported. */
	bool r100_scratch_writeback_enabled;
	bool r100_scratch_umsk_valid;
	bool r100_scratch_addr_valid;
	uint32_t r100_scratch_umsk;
	uint32_t r100_scratch_addr;
	uint32_t r100_rbbm_guicntl;
	uint32_t r100_dp_dst_endian;
	uint32_t r100_dp_src_endian;
	AtiRage128ProbeWriteLE32Fn write_guest_le32;
	void *write_guest_opaque;
	uint64_t r100_scratch_writebacks;
	uint64_t r100_scratch_writeback_failures;
	/* ATY,Rage6ag submits through the R100 PIO command queue, whose Type-0
	 * packet format differs from Rage128 PM4. This state is deliberately
	 * separate so enabling R100 cannot reinterpret the established device. */
	bool r100_cp_enabled;
	bool r100_cp_prior_ok;
	bool r100_cp_fifo_type0;
	uint32_t r100_cp_fifo_words_left;
	uint32_t r100_cp_fifo_reg;
	uint32_t r100_cp_fifo_reg_index;
	uint32_t r100_cp_ib_base;
	uint32_t r100_cp_ib_size;
	uint64_t r100_cp_launches;
	uint64_t r100_cp_completed;
	uint64_t r100_cp_failures;
	uint32_t r100_cp_last_fail;
	uint32_t r100_cp_last_header;
	uint32_t r100_cp_last_cursor;
	uint32_t r100_cp_last_reg;
	uint32_t r100_cp_last_value;
	/* Count rejected submissions once at their IB boundary. The legacy failure
	 * total also counts the two suppressed scratch writes which follow a bad IB,
	 * so it cannot identify how many command buffers actually failed. */
	AtiR100CPRejectFamily r100_cp_reject[ATI_R100_CP_REJECT_SLOTS];
	uint64_t r100_cp_reject_total;
	uint64_t r100_cp_reject_overflow;
	/* Default-off rolling chronology joins a rejection to its own missing
	 * fence and keeps nearby accepted completions as positive controls. The
	 * aggregate family table cannot establish that ordering. */
	bool r100_cp_fence_timeline_enabled;
	uint64_t r100_cp_fence_timeline_total;
	AtiR100CPFenceEvent
	    r100_cp_fence_timeline[ATI_R100_CP_FENCE_TIMELINE_SLOTS];
	/* Staged only from an already completed fetch. Rejection census must never
	 * turn a bad size or translation into additional guest-memory reads. */
	uint32_t r100_cp_reject_prefix[ATI_R100_CP_REJECT_PREFIX_WORDS];
	uint8_t r100_cp_reject_prefix_count;
	uint32_t r100_cp_reject_tail;
	uint64_t r100_cp_packet_hash;
	/* Capture only the first complete live mono-mask candidate. Keeping this
	 * fixed-size observer separate prevents recognition from becoming execution. */
	bool r100_cp_ib46_valid;
	uint8_t r100_cp_ib46_count;
	uint32_t r100_cp_ib46[ATI_R100_CP_IB46_WORDS];
	/* These one-shot buffers preserve complete fetched command families after
	 * queue-page reuse. Capture is diagnostic evidence only: none widens the
	 * 1024-word executor or licenses a packet opcode. */
	bool r100_cp_ib42_valid;
	uint8_t r100_cp_ib42_count;
	uint64_t r100_cp_ib42_seen;
	uint64_t r100_cp_ib42_different;
	uint32_t r100_cp_ib42[ATI_R100_CP_IB42_WORDS];
	bool r100_cp_ib18_valid;
	uint8_t r100_cp_ib18_count;
	uint64_t r100_cp_ib18_seen;
	uint64_t r100_cp_ib18_different;
	uint32_t r100_cp_ib18[ATI_R100_CP_IB18_WORDS];
	/* BITBLT_MULTI first appeared during the owner's stationary-pointer Finder
	 * close. Preserve its complete body before queue reuse; capture is not an
	 * execution license and remains keyed to its exact size and opcode. */
	uint8_t r100_cp_ib20_families;
	uint64_t r100_cp_ib20_total;
	uint64_t r100_cp_ib20_overflow;
	uint64_t r100_cp_ib20_count[ATI_R100_CP_IB20_SLOTS];
	uint32_t r100_cp_ib20[ATI_R100_CP_IB20_SLOTS][ATI_R100_CP_IB20_WORDS];
	/* Producer coverage and its per-band completion sequence advance only after
	 * the sink succeeds; a recognized packet alone never marks backing ready. */
	uint64_t r100_hidden_producer_candidates[4];
	uint64_t r100_hidden_producer_completed[4];
	uint64_t r100_hidden_producer_rejected[4];
	uint64_t r100_hidden_producer_last_seq[4];
	uint64_t r100_hidden_producer_band_last_seq[4][4];
	uint8_t r100_hidden_producer_band_coverage[4];
	uint64_t r100_hidden_consumer20_entries[4];
	uint64_t r100_hidden_consumer20_shape_valid[4];
	uint64_t r100_hidden_consumer20_completed[4];
	uint64_t r100_hidden_consumer20_last_entry_seq[4];
	uint8_t r100_hidden_consumer20_coverage_snapshot[4];
	/* Filtered overwrite ring: kind 1/2/3 is producer candidate/success/reject;
	 * kind 4/5/6 is consumer entry/shape-valid/success. Value is family 0..5;
	 * an entry not yet matched to a consumer family uses ff. */
	uint64_t r100_hidden_event_total;
	uint64_t r100_hidden_event_seq[64];
	uint8_t r100_hidden_event_kind[64];
	uint8_t r100_hidden_event_surface[64];
	uint8_t r100_hidden_event_value[64];
	bool r100_cp_ib102_valid;
	uint8_t r100_cp_ib102_count;
	uint64_t r100_cp_ib102_seen;
	uint64_t r100_cp_ib102_different;
	uint32_t r100_cp_ib102[ATI_R100_CP_IB102_WORDS];
	/* State-2 uses distinct 32-bpp PAINT_MULTI bodies, not an endian variant of
	 * the state-1 ARGB1555 family above. Retain them independently so evidence
	 * cannot accidentally widen the executable 15-bpp grammar. */
	bool r100_cp_s2_paint18_valid;
	uint64_t r100_cp_s2_paint18_seen;
	uint64_t r100_cp_s2_paint18_different;
	uint32_t r100_cp_s2_paint18[ATI_R100_CP_IB18_WORDS];
	uint32_t r100_cp_s2_paint18_guicntl;
	uint32_t r100_cp_s2_paint18_src_endian;
	uint32_t r100_cp_s2_paint18_dst_endian;
	bool r100_cp_s2_paint102_valid;
	uint64_t r100_cp_s2_paint102_seen;
	uint64_t r100_cp_s2_paint102_different;
	uint32_t r100_cp_s2_paint102[ATI_R100_CP_IB102_WORDS];
	uint32_t r100_cp_s2_paint102_guicntl;
	uint32_t r100_cp_s2_paint102_src_endian;
	uint32_t r100_cp_s2_paint102_dst_endian;
	/* Exact-size, opcode-keyed snapshots are evidence, not execution licenses.
	 * Queue pages are recycled before exit, so only a bounded in-device copy can
	 * preserve the commands which actually reached the rejection cursor. */
	bool r100_cp_ib8_valid;
	uint8_t r100_cp_ib8_count;
	uint64_t r100_cp_ib8_seen;
	uint64_t r100_cp_ib8_different;
	uint32_t r100_cp_ib8[ATI_R100_CP_IB8_WORDS];
	uint32_t r100_cp_ib8_guicntl;
	uint32_t r100_cp_ib8_src_endian;
	uint32_t r100_cp_ib8_dst_endian;
	/* Final outcomes for the exact size-8 BITBLT_MULTI family. A bounded
	 * overwrite ring retains time order without turning diagnostics into an
	 * unbounded cost during long Finder sessions. */
	uint64_t r100_copy8_event_total;
	AtiR100Copy8Event r100_copy8_events[64];
	/* The compact stats ledger above remains compatibility output. This larger
	 * explicitly gated ring survives the 193-event close burst and is formatted
	 * independently so the aggregate stats buffer cannot erase its evidence. */
	uint64_t r100_copy8_decision_total;
	AtiR100Copy8Event
	    r100_copy8_decisions[ATI_R100_DECISION_TIMELINE_SLOTS];
	/* Rejects have their own ring: a later burst of valid desktop copies must not
	 * overwrite the evidence needed to explain why an earlier packet failed. */
	uint64_t r100_copy8_reject_total;
	AtiR100Copy8Event
	    r100_copy8_rejects[ATI_R100_DECISION_TIMELINE_SLOTS];
	/* Size-20 chronology is independent from the busier size-8 ledger, and
	 * rejects get a second ring so later positive controls cannot erase them. */
	uint64_t r100_size20_event_total;
	uint64_t r100_size20_reject_total;
	AtiR100Size20Event
	    r100_size20_events[ATI_R100_SIZE20_TIMELINE_SLOTS];
	AtiR100Size20Event
	    r100_size20_rejects[ATI_R100_SIZE20_TIMELINE_SLOTS];
	uint64_t r100_triplet_event_total;
	uint64_t r100_triplet_family_overflow;
	AtiR100TripletEvent
	    r100_triplet_events[ATI_R100_DECISION_TIMELINE_SLOTS];
	AtiR100TripletFamily
	    r100_triplet_families[ATI_R100_TRIPLET_FAMILY_SLOTS];
	bool r100_cp_ib522_valid;
	uint16_t r100_cp_ib522_count;
	uint64_t r100_cp_ib522_seen;
	uint64_t r100_cp_ib522_different;
	uint32_t r100_cp_ib522[ATI_R100_CP_IB522_WORDS];
	/* Dedicated evidence for the family hidden by a saturated generic oversize
	 * table. Edges plus a full-stream hash preserve identity without retaining
	 * or executing the 15-KiB command buffer. */
	bool r100_cp_ib3910_valid;
	uint64_t r100_cp_ib3910_seen;
	uint64_t r100_cp_ib3910_different;
	uint64_t r100_cp_ib3910_hash;
	uint32_t r100_cp_ib3910_prefix[ATI_R100_CP_OVERSIZE_EDGE_WORDS];
	uint32_t r100_cp_ib3910_suffix[ATI_R100_CP_OVERSIZE_EDGE_WORDS];
	uint32_t r100_cp_ib3910_guicntl;
	uint32_t r100_cp_ib3910_src_endian;
	uint32_t r100_cp_ib3910_dst_endian;
	AtiR100CP3910ControlFamily
	    r100_cp_ib3910_controls[ATI_R100_CP_IB3910_CONTROL_SLOTS];
	uint64_t r100_cp_ib3910_controls_overflow;
	/* Every oversize buffer is fingerprinted after a complete fetch. Only the
	 * separately enumerated exact HOSTDATA families may then execute; all other
	 * buffers remain diagnostic-only. Above the ceiling causes zero reads. */
	AtiR100CPOversizeFamily r100_cp_oversize[ATI_R100_CP_OVERSIZE_SLOTS];
	uint64_t r100_cp_oversize_overflow;
	uint32_t r100_cp_trace[ATI_R100_CP_TRACE_WORDS];
	uint32_t r100_cp_trace_count;
	uint64_t r100_cp_trace_dropped;
	uint32_t r100_cp_last_ib[ATI_R100_CP_IB_CAPTURE_WORDS];
	uint32_t r100_cp_last_ib_count;
	uint32_t r100_cp_last_ib_base;
	uint64_t r100_cp_last_ib_launch;
	uint64_t r100_cp_launch_trace_seq[ATI_R100_CP_LAUNCH_TRACE_SLOTS];
	uint32_t r100_cp_launch_trace_base[ATI_R100_CP_LAUNCH_TRACE_SLOTS];
	uint32_t r100_cp_launch_trace_size[ATI_R100_CP_LAUNCH_TRACE_SLOTS];
	uint32_t r100_cp_launch_trace_masked_base[ATI_R100_CP_LAUNCH_TRACE_SLOTS];
	uint32_t r100_cp_launch_trace_masked_size[ATI_R100_CP_LAUNCH_TRACE_SLOTS];
	uint32_t r100_cp_launch_trace_gart_base[ATI_R100_CP_LAUNCH_TRACE_SLOTS];
	/* 0 = unavailable, 1 = Rage PCI_GART_PAGE, 2 = UniNorth provider. */
	uint8_t r100_cp_launch_trace_gart_source[ATI_R100_CP_LAUNCH_TRACE_SLOTS];
	uint8_t r100_cp_launch_trace_gart_runs[ATI_R100_CP_LAUNCH_TRACE_SLOTS];
	uint32_t r100_cp_launch_trace_gart_dropped[ATI_R100_CP_LAUNCH_TRACE_SLOTS];
	uint32_t r100_cp_launch_trace_run_gpu[ATI_R100_CP_LAUNCH_TRACE_SLOTS]
	                                           [ATI_R100_CP_GART_RUNS];
	uint32_t r100_cp_launch_trace_run_pte[ATI_R100_CP_LAUNCH_TRACE_SLOTS]
	                                           [ATI_R100_CP_GART_RUNS];
	uint16_t r100_cp_launch_trace_run_pages[ATI_R100_CP_LAUNCH_TRACE_SLOTS]
	                                             [ATI_R100_CP_GART_RUNS];
	/* 0 = PTE unreadable, 1 = raw PTE captured but invalid, 2 = translated. */
	uint8_t r100_cp_launch_trace_run_state[ATI_R100_CP_LAUNCH_TRACE_SLOTS]
	                                            [ATI_R100_CP_GART_RUNS];
	uint32_t r100_cp_launch_trace_first[ATI_R100_CP_LAUNCH_TRACE_SLOTS];
	uint32_t r100_cp_launch_trace_last[ATI_R100_CP_LAUNCH_TRACE_SLOTS];
	/* Bit 0/1 says the first/last word was actually fetched by the executor. */
	uint8_t r100_cp_launch_trace_edges[ATI_R100_CP_LAUNCH_TRACE_SLOTS];
	/* Sixteen words retain the complete reached 14-word TRANS_BITBLT as well as
	 * every six-word paint packet before the guest recycles its queue page.
	 * Exit-time RAM dumps otherwise report a later packet and falsely identify
	 * what the CP consumed; the fixed prefix remains deliberately bounded. */
	uint32_t r100_cp_launch_trace_prefix[ATI_R100_CP_LAUNCH_TRACE_SLOTS]
	                                          [ATI_R100_CP_LAUNCH_PREFIX_WORDS];
	uint8_t r100_cp_launch_trace_prefix_count[ATI_R100_CP_LAUNCH_TRACE_SLOTS];
	/* 0 = fetch not attempted, 1 = complete, 2 = GART/read failure. */
	uint8_t r100_cp_launch_trace_fetch[ATI_R100_CP_LAUNCH_TRACE_SLOTS];
	uint32_t r100_cp_launch_trace_count;
	uint64_t r100_cp_launch_trace_dropped;
	AtiR100Hostdata15BltFn r100_hostdata15;
	void *r100_hostdata15_opaque;
	AtiR100Hostdata32BltFn r100_hostdata32;
	void *r100_hostdata32_opaque;
	AtiR100Paint15Fn r100_paint15;
	void *r100_paint15_opaque;
	AtiR100Paint32Fn r100_paint32;
	void *r100_paint32_opaque;
	AtiR100PaintMulti15Fn r100_paint_multi15;
	void *r100_paint_multi15_opaque;
	AtiR100PaintMulti32Fn r100_paint_multi32;
	void *r100_paint_multi32_opaque;
	AtiR100HiddenClear32Fn r100_hidden_clear32;
	void *r100_hidden_clear32_opaque;
	AtiR100HiddenCopy32Fn r100_hidden_copy32;
	void *r100_hidden_copy32_opaque;
	AtiR100Mono15BltFn r100_mono15;
	void *r100_mono15_opaque;
	AtiR100Mono32BltFn r100_mono32;
	void *r100_mono32_opaque;
	AtiR100TransBlt15Fn r100_trans_blt15;
	void *r100_trans_blt15_opaque;
	AtiR100TransBlt32Fn r100_trans_blt32;
	void *r100_trans_blt32_opaque;
	/* A state-2 transparent copy is safe only after both independently submitted
	 * cursor planes reached their sinks. The initialized hidden surface is reused
	 * by later moves; only Reset clears these generation-local validity facts. */
	uint8_t r100_cursor32_stages;
	uint64_t r100_cursor32_mask_accepted;
	uint64_t r100_cursor32_upload_accepted;
	uint64_t r100_cursor32_copy_accepted;
	AtiR100BulkHostdataFn r100_bulk_hostdata;
	void *r100_bulk_hostdata_opaque;
	uint64_t r100_bulk_hostdata_completed;
	uint64_t r100_bulk_hostdata_rejected;
	/* Fail-8 used to collapse malformed packets, missing state, and host sink
	 * failures. Keep first-failure reasons mutually exclusive and retain one
	 * exact packet plus its latches so a zero is a proved live observation. */
	uint64_t r100_paint_reject_count[ATI_R100_PAINT_REJECT_REASONS];
	uint32_t r100_paint_reject_packet[ATI_R100_PAINT_REJECT_REASONS][6];
	uint32_t r100_paint_reject_guicntl[ATI_R100_PAINT_REJECT_REASONS];
	uint32_t r100_paint_reject_dst_endian[ATI_R100_PAINT_REJECT_REASONS];
	uint32_t r100_paint_reject_src_endian[ATI_R100_PAINT_REJECT_REASONS];
	/* RRG-G04500-C pp. 8-1--8-4: the bounded VBLANK interrupt pair.
	 * GEN_INT_CNTL bit 0 enables delivery; each vertical blank latches
	 * GEN_INT_STATUS bit 0, and writing one to that status bit acknowledges it.
	 * No neighboring interrupt source or CRTC timing register is implied. */
	bool vblank_irq_registers;
	uint32_t gen_int_cntl;
	uint32_t gen_int_status;
	bool irq_asserted;
	AtiRage128ProbeIRQFn irq_fn;
	void *irq_opaque;
	AtiRage128ProbeCursorFn cursor_fn;
	void *cursor_opaque;
	/* RRG-G04500-C pp.3-81--3-83: the five hardware-cursor dwords at
	 * 0x0260..0x0270 reset to zero and are ordinary RW registers. Keep logical
	 * images because the NDRV authors colors bytewise and position as two
	 * halfwords; last_write[] intentionally retains only the latest raw bus
	 * fragment and therefore cannot provide coherent readback. */
	uint32_t cursor_regs_logical[5];
	/* The live NDRV authors the dword as two halfwords. Hold host publication
	 * until both halves have arrived so consumers never observe X-new/Y-old (or
	 * the reverse); the logical register shadow itself still updates per write. */
	uint8_t cursor_posn_half_mask;
	/*
	 * #681 cursor instrument. The guest may author the position as a dword or as
	 * either 16-bit half, and those forms do not share a decode -- so count them
	 * separately. This is what caught the original defect: the decode was right
	 * for the dword form, the guest only ever used the half forms, and every
	 * aggregate "cursor callbacks fired" counter read as healthy regardless.
	 *
	 * The range is the decode's own pass condition: values inside the screen
	 * bounds mean the reconstruction is sane, and the out-of-range x[7..2047] it
	 * originally reported on a 640x480 screen is what a transposed decode looks
	 * like. Instrument only -- nothing here is fed to the guest.
	 */
	uint64_t cursor_w4_264;
	uint64_t cursor_w2_264;
	uint64_t cursor_w2_266;
	uint64_t cursor_w_other;
	int32_t cursor_min_x, cursor_max_x, cursor_min_y, cursor_max_y;
	uint64_t vblank_ticks;
	/* #860: distinguishes "the guest never wrote the ack" from "it wrote and our
	 * W1C decode dropped it". Without these, a latched line has two very
	 * different causes and no way to tell them apart. */
	uint32_t crtc_gen_cntl_latch;   /* #681: reset-seeded CRTC_GEN_CNTL RW state */
	bool     crtc_gen_cntl_seen;
	uint64_t gen_int_cntl_writes;
	uint64_t gen_int_status_writes;
	uint64_t irq_assertions;
	uint64_t irq_deassertions;
	/*
	 * RAGE 128 Pro XCLK_CNTL is PLL index 0x0d. The Apple driver's helper
	 * takes byte offset 0x34 and divides it by four before programming
	 * CLOCK_CNTL_INDEX, which is why the earlier experiments called this
	 * "PLL34". Keep the correction next to the state: 0x34 is a software
	 * helper argument, not a hardware PLL register number.
	 *
	 * Live A/B measurement proves persistent readback only after the guest
	 * authors an implemented byte with PLL_WR_EN. Therefore validity is tracked
	 * per implemented byte: fresh/unwritten and undocumented lanes retain the
	 * all-ones census result instead of acquiring an inferred reset value. It
	 * intentionally supplies no clocks, lock indication, or neighboring indexed
	 * registers.
	 */
	uint8_t xclk_cntl_valid_lanes;
	uint16_t xclk_cntl;
	uint8_t pll_selector;
	/*
	 * Helper argument 0x28 selects index 0x0a, X_MPLL_REF_FB_DIV. The live
	 * driver authors its low X_MPLL_REF_DIV byte through selector 0x8a and
	 * consumes that byte nine times through selector 0x0a in the measured
	 * execution. Round 99 measured all those later consumers, replacing the
	 * historical first-read-only replay.
	 *
	 * Keep this byte-only: no live transfer licenses the remaining fields,
	 * lanes, widths, reset value, or neighboring indexed registers. Fresh and
	 * invalidated state therefore retains the all-ones census result.
	 */
	bool x_mpll_ref_div_valid;
	uint8_t x_mpll_ref_div;
	/* EXT_MEM_CNTL is vendor-defined RW state, but live evidence currently
	 * covers only the driver's exact dword author. Preserve that value for all
	 * later exact dword reads; fresh state and other widths remain census ff. */
	bool ext_mem_cntl_valid;
	uint32_t ext_mem_cntl_bus_value;
	/* Round 103: follow only the observed MEM_SDRAM_MODE_REG dword
	 * author through its exact clear/set/clear reset pulse and later reads.
	 * The stage machine keeps a real guest-authored value from being lost while
	 * preventing one successful sequence from becoming generic register echo. */
	uint8_t sdram_mode_stage;
	uint32_t sdram_mode_bus_value;
	/* CONFIG_CNTL's low byte contains documented writable endian controls but
	 * reserved bits 7:5. Follow only the measured zero/e4/e8 sequence; remembering
	 * the guest's selection does not make this census device swap aperture data. */
	uint8_t config_cntl_low_stage;
	uint8_t config_cntl_low_bus_value;
	/* Physical +51 carries documented CRTC_PIX_WIDTH. Follow only the measured
	 * 15bpp-to-32bpp RMWs so remembering the driver's
	 * choice cannot be mistaken for creating a mode or driving scanout. */
	uint8_t crtc_pix_width_stage;
	uint8_t crtc_pix_width_bus_value;
	/* DAC_CNTL mixes guest-writable setup with read-only DAC_CMP_OUTPUT bit 7.
	 * This exact sequence retains the measured setup and composes the
	 * census-one status bit; it lets the driver inspect its work without
	 * pretending that a monitor or DAC generated a signal. */
	uint8_t dac_cntl_stage;
	uint32_t dac_cntl_bus_value;
	/* Round 27 follows one exact guest-authored PPLL_REF_DIV dword into the
	 * first matching halfword read. The saved value is in physical PCI lane
	 * order (0x3b00); the live post-helper probe measured logical divider
	 * 0x003b. This remains a one-shot, not a PLL register file. */
	bool ppll_ref_div_writeback;
	bool ppll_ref_div_latched;
	bool ppll_ref_div_served;
	uint16_t ppll_ref_div_bus_value;
	uint64_t generation;
	uint64_t reads;
	uint64_t writes;
	uint64_t invalid_accesses;
	uint32_t read_count[ATI_RAGE128_BAR2_DWORDS];
	uint32_t write_count[ATI_RAGE128_BAR2_DWORDS];
	uint32_t last_write[ATI_RAGE128_BAR2_DWORDS];
	AtiRage128ProbeAccess trace[ATI_RAGE128_TRACE_CAP];
	uint32_t trace_count;
	uint64_t trace_dropped;
	/* The ordinary trace preserves startup chronology. This optional rolling
	 * ring instead preserves the latest accesses, because a game can submit
	 * work minutes after initialization and the first-access trace is then
	 * looking at the wrong end of the run. It is observation only. */
	bool access_ring_enabled;
	AtiRage128ProbeAccess access_ring[ATI_RAGE128_ACCESS_RING_CAP];
	uint64_t access_ring_total;
	/* Optional PM4 observation follows the active Rage PCI or UniNorth AGP GART
	 * into guest RAM. It
	 * counts packet headers only; it neither executes commands nor changes an
	 * idle result. In plain terms, this tells us what work the game asked for,
	 * not that NewSheep performed it. */
	bool pm4_trace_enabled;
	AtiRage128ProbeReadLE32Fn read_guest_le32;
	void *read_guest_opaque;
	const uint8_t *guest_ram_host;
	uint32_t guest_ram_base;
	uint32_t guest_ram_size;
	AtiRage128ProbeGartBaseFn get_agp_gart_base;
	void *agp_gart_opaque;
	bool pci_gart_page_valid;
	uint32_t pci_gart_page;
	bool agp_gart_page_valid;
	uint32_t agp_gart_page;
	uint32_t pm4_fifo_words_left;
	uint32_t pm4_fifo_reg;
	uint32_t pm4_fifo_reg_index;
	bool pm4_fifo_type0;
	bool pm4_fifo_one_reg_wr;
	uint32_t pm4_indoff;
	uint32_t pm4_indsize;
	uint32_t pm4_indsize_high_water;
	uint32_t pm4_indsize_hist_size[ATI_RAGE128_PM4_INDSIZE_HIST_SLOTS];
	uint64_t pm4_indsize_hist_count[ATI_RAGE128_PM4_INDSIZE_HIST_SLOTS];
	uint64_t pm4_indsize_hist_dropped;
	uint64_t pm4_launches;
	uint64_t pm4_gart_failures;
	uint64_t pm4_words_scanned;
	uint64_t pm4_type3_3d_prim;
	uint64_t pm4_type3_hostdata_blt;
	uint64_t pm4_type3_other;
	uint64_t pm4_type3_opcodes[256];
	bool pm4_default_offset_valid;
	bool pm4_default_pitch_valid;
	uint32_t pm4_default_offset;
	uint32_t pm4_default_pitch;
	uint32_t pm4_default_sc_bottom_right;
	bool pm4_default_sc_valid;
	/* RRG-G04500-C gives DP_DATATYPE an all-zero reset and ordinary RW
	 * semantics. Provenance keeps that sourced reset distinct from subsequent
	 * MMIO and command-buffer authorship. */
	bool pm4_dp_datatype_valid;
	uint32_t pm4_dp_datatype;
	uint8_t pm4_dp_datatype_provenance;
	uint16_t pm4_3d_context_valid;
	uint32_t pm4_3d_context[ATI_RAGE128_3D_CONTEXT_DWORDS];
	uint64_t pm4_3d_tri_alpha_st;
	uint64_t pm4_3d_tri_bgr_alpha_st;
	uint64_t pm4_3d_tri_other;
	uint32_t pm4_3d_shape_words[ATI_RAGE128_PM4_TRI_SHAPE_SLOTS];
	uint32_t pm4_3d_shape_format[ATI_RAGE128_PM4_TRI_SHAPE_SLOTS];
	uint32_t pm4_3d_shape_control[ATI_RAGE128_PM4_TRI_SHAPE_SLOTS];
	uint64_t pm4_3d_shape_count[ATI_RAGE128_PM4_TRI_SHAPE_SLOTS];
	uint64_t pm4_3d_shape_dropped;
	uint16_t pm4_3d_prim_tex_valid;
	uint32_t pm4_3d_prim_tex[ATI_RAGE128_PRIM_TEX_DWORDS];
	uint64_t pm4_3d_prim_tex_seq[ATI_RAGE128_PRIM_TEX_DWORDS];
	uint16_t pm4_3d_sec_tex_valid;
	uint32_t pm4_3d_sec_tex[ATI_RAGE128_SEC_TEX_DWORDS];
	uint32_t pm4_mc_src1_cntl;
	bool pm4_mc_src1_cntl_valid;
	uint64_t pm4_3d_prim_tex_base_draws_active;
	uint64_t pm4_3d_prim_tex_base_draws_inactive;
	uint64_t pm4_3d_prim_tex_base_draws;
	uint64_t pm4_3d_sec_tex_base_draws;
	uint64_t pm4_3d_sec_tex_base_draws_active;
	uint64_t pm4_3d_sec_tex_base_draws_inactive;
	uint64_t pm4_3d_sec_tex_base_draws_unknown;
	uint64_t pm4_3d_hostdata_near_tex_base;
	bool pm4_3d_tex_upload_near_base_pending;
	uint64_t pm4_3d_tex_upload_near_base_draws;
	/* Opcode 0x9a is SDK F.17 CNTL_PAINT_MULTI. Retain structure and its
	 * relationship to authored Z state; do not relabel it as a texture upload. */
	uint64_t pm4_paint_multi_total;
	uint64_t pm4_paint_multi_family[4];
	uint64_t pm4_paint_multi_dst_datatype[16];
	uint64_t pm4_paint_multi_explicit_pitch;
	uint64_t pm4_paint_multi_tiled;
	uint64_t pm4_paint_multi_z_valid;
	uint64_t pm4_paint_multi_z_overlap; /* decoded address envelopes overlap */
	uint64_t pm4_paint_multi_z_exact;
	uint64_t pm4_paint_multi_read_fail;
	uint16_t pm4_paint_multi_length_words[
	    ATI_RAGE128_PM4_PAINT_MULTI_LENGTH_SLOTS];
	uint64_t pm4_paint_multi_length_count[
	    ATI_RAGE128_PM4_PAINT_MULTI_LENGTH_SLOTS];
	uint64_t pm4_paint_multi_length_dropped;
	uint8_t pm4_paint_multi_sample_count;
	AtiRage128PM4PaintMultiSample pm4_paint_multi_samples[
	    ATI_RAGE128_PM4_PAINT_MULTI_SAMPLES];
	/* Execution is deliberately separate from color paint. Only the exact Ps
	 * c006 tuple joined to authored Z state may reach this callback. */
	bool pm4_depth_clear_enabled;
	AtiRage128ProbeDepthClear16Fn pm4_depth_clear16;
	void *pm4_depth_clear16_opaque;
	AtiRage128ProbeDepthClearFn pm4_depth_clear;
	void *pm4_depth_clear_opaque;
	uint64_t pm4_depth_clear_accepted;
	/* Counts one excluded PAINT_MULTI packet, never rasterized fragments. The
	 * packet need not have been guest-intended as a depth clear; [ATI-DEPTH]
	 * owns the separate per-fragment test/pass/reject ledger. */
	uint64_t pm4_depth_clear_rejected;
	uint64_t pm4_depth_clear_reject_reason[
	    ATI_RAGE128_DEPTH_CLEAR_REJECT_REASONS];
	uint64_t pm4_3d_tex_fmt[16];
	uint64_t pm4_3d_tex_u[16];
	uint64_t pm4_3d_tex_v[16];
	/* Diagnostic-only causal upload/draw pairing. Ps may author texture state or
	 * NOPs between the upload and draw, so retain the newest accepted upload until
	 * the first primitive while leaving renderer texture selection untouched. */
	bool pm4_texture_pair_armed;
	uint64_t pm4_packet_seq;
	uint64_t pm4_texture_uploads;
	uint64_t pm4_texture_paired;
	uint64_t pm4_texture_unpaired;
	uint64_t pm4_texture_superseded;
	uint64_t pm4_texture_mip_match[ATI_RAGE128_TEXTURE_PAIR_MIPS];
	uint64_t pm4_texture_mode_mismatch;
	uint32_t pm4_texture_pair_sample_count;
	AtiRage128TexturePairEvent pm4_texture_pending;
	AtiRage128TexturePairEvent
	    pm4_texture_pair_samples[ATI_RAGE128_TEXTURE_PAIR_SAMPLES];
	uint8_t pm4_sample_opcode[ATI_RAGE128_PM4_SAMPLE_SLOTS];
	uint8_t pm4_sample_len[ATI_RAGE128_PM4_SAMPLE_SLOTS];
	uint32_t pm4_sample_default_offset[ATI_RAGE128_PM4_SAMPLE_SLOTS];
	uint32_t pm4_sample_default_pitch[ATI_RAGE128_PM4_SAMPLE_SLOTS];
	uint32_t pm4_sample[ATI_RAGE128_PM4_SAMPLE_SLOTS]
	                    [ATI_RAGE128_PM4_SAMPLE_WORDS];
	/* The first execution seam is intentionally narrower than observation:
	 * only source-backed linear xRGB PAINT batches are eligible. In plain terms,
	 * unknown commands stay no-ops instead of becoming guessed pixels. */
	bool pm4_2d_enabled;
	AtiR100Paint15Fn fill15;
	void *fill15_opaque;
	AtiRage128ProbeFill32Fn fill32;
	AtiRage128ProbeMonoInvert32Fn mono_invert32;
	void *mono_invert32_opaque;
	void *fill32_opaque;
	AtiRage128ProbeCopy32Fn copy32;
	void *copy32_opaque;
	AtiRage128ProbeHostDataFn hostdata32;
	void *hostdata32_opaque;
	AtiRage128ProbeDefaultHostdataFn default_hostdata;
	void *default_hostdata_opaque;
	uint64_t pm4_2d_paint_accepted;
	uint64_t pm4_2d_paint_rejected;
	uint64_t pm4_2d_reject_layout;
	uint64_t pm4_2d_reject_state;
	uint64_t pm4_2d_reject_gui;
	uint64_t pm4_2d_reject_color;
	uint64_t pm4_2d_reject_rect;
	uint64_t pm4_2d_reject_sink;
	/* Accepted and rejected paints have independent overwrite rings so a healthy
	 * desktop burst cannot erase the state-rejected close evidence. Sequence is
	 * shared log order; launch identifies the containing indirect buffer. */
	uint64_t pm4_paint_decision_seq;
	uint64_t pm4_paint_accept_total;
	uint64_t pm4_paint_reject_total;
	AtiRage128PM4PaintDecision
	    pm4_paint_accepts[ATI_RAGE128_PM4_PAINT_DECISION_SLOTS];
	AtiRage128PM4PaintDecision
	    pm4_paint_rejects[ATI_RAGE128_PM4_PAINT_DECISION_SLOTS];
	AtiRage128ProbePaintDecisionFn pm4_paint_decision_fn;
	void *pm4_paint_decision_opaque;
	uint64_t pm4_2d_copy_accepted;
	uint64_t pm4_2d_copy_rejected;
	/* #2660 2D reject ledger: one bucket per (opcode, reason, GUI, pitch,
	 * packet length), so a boot log names exactly which drawing operations the
	 * fail-closed executor refused, at which depth and stride. Bounded; a
	 * bucket that does not fit is counted in _dropped, never silently lost. */
	AtiRage128TwoDReject pm4_2d_reject_ledger[ATI_RAGE128_2D_REJECT_KEYS];
	uint32_t pm4_2d_reject_ledger_used;
	uint64_t pm4_2d_reject_ledger_dropped;
	/* Direct-MMIO 2D engine writes (QEMU's only drawing path). The PM4 model
	 * does not execute them; these counts say whether a driver ever used it:
	 * [0] DST_Y_X 0x1438, [1] DST_HEIGHT_WIDTH 0x143c, [2] DP_GUI_MASTER_CNTL
	 * 0x146c, [3] any other write in the 0x1400..0x17ff GUI block. */
	uint64_t mmio_2d_writes[4];
	/* #2660: which 2D-block registers (0x1400..0x17ff) Type-0 packets author,
	 * with the last value, so a later 2D packet's implicit state (DP_CNTL
	 * direction, brush and source colours, mix) is named, not guessed. */
	uint16_t pm4_type0_2d_reg[32];
	uint32_t pm4_type0_2d_last[32];
	uint64_t pm4_type0_2d_count[32];
	uint32_t pm4_type0_2d_used;
	uint64_t pm4_type0_2d_dropped;
	uint32_t pm4_2d_reject_cursor;	/* packet cursor for the raw-word receipt */
	/* #2660 generalised 2D engine (default on; NS_ATI_2D_GENERAL=0 restores
	 * the exact measured admission). See AtiRage128ProbeBindPM4General. */
	bool pm4_2d_general;
	AtiRage128ProbeFillAnyFn fill_any;
	void *fill_any_opaque;
	AtiRage128ProbeMonoInvertAnyFn mono_invert_any;
	void *mono_invert_any_opaque;
	/* #2660 raster sink (AtiRage128ProbeBindPM4Raster) and what it ran. */
	AtiRage128ProbeVramFn raster_vram;
	void *raster_vram_opaque;
	uint64_t pm4_2d_raster_paint_accepted;
	uint64_t pm4_2d_raster_hostdata_accepted;
	uint64_t pm4_2d_paint_multi_accepted, pm4_2d_paint_multi_rejected;
	/* Minimal 2D register file authored by Type-0 packets, consumed by a
	 * Type-0 write to DST_HEIGHT_WIDTH (the hardware's draw trigger) and by
	 * BITBLT packets for DP_CNTL. Bit i of r2d_valid marks field i authored. */
	uint32_t r2d_gui, r2d_dst_y_x, r2d_src_y_x, r2d_brush_frgd, r2d_dp_cntl;
	uint32_t r2d_valid;
	/* Persistent Type-0 color-key/write-mask registers. GUI bits 28/30 are
	 * write-time reset commands, not a draw-time bypass of later authors. */
	uint32_t r2d_cmp_control, r2d_cmp_src, r2d_cmp_dst, r2d_cmp_mask;
	uint32_t r2d_write_mask;
	uint32_t r2d_cmp_valid;
	uint32_t r2d_sc_left, r2d_sc_right, r2d_sc_top, r2d_sc_bottom;
	uint32_t r2d_sc_valid;
	uint64_t r2d_trigger_accepted, r2d_trigger_rejected;
	uint64_t pm4_2d_blit_accepted, pm4_2d_blit_rejected;
	uint64_t pm4_2d_scale_accepted, pm4_2d_scale_rejected; /* CNTL_SCALING */
	uint64_t pm4_2d_general_hostdata_accepted;
	/* Presentation is joined to the newest successfully rendered target, never
	 * to a historical address literal. This prevents a moved allocator surface
	 * from looking like a missing present merely because an old base matched. */
	AtiRage128PresentationTargetCommit pm4_present_target;
	uint64_t pm4_present_source_class[ATI_RAGE128_PRESENT_RELATIONS];
	uint64_t pm4_present_destination_class[ATI_RAGE128_PRESENT_DESTINATIONS];
	uint64_t pm4_present_copy_observed, pm4_present_copy_event_total;
	uint64_t pm4_present_direct_observed, pm4_present_pageflip_observed;
	AtiRage128PresentationCopyEvent
	    pm4_present_copy_events[ATI_RAGE128_PRESENT_COPY_SLOTS];
	AtiRage128ProbeNowSecondsFn pm4_present_now;
	void *pm4_present_now_opaque;
	AtiRage128ProbeSurfaceCensusFn pm4_present_surface_census;
	void *pm4_present_surface_opaque;
	AtiRage128ProbePresentCaptureFn pm4_present_capture_fn;
	void *pm4_present_capture_opaque;
	AtiRage128ProbeFrameLifecycleFn pm4_frame_lifecycle_fn;
	void *pm4_frame_lifecycle_opaque;
	uint64_t pm4_frame_lifecycle_attempted;
	uint64_t pm4_frame_lifecycle_published;
	uint64_t pm4_frame_lifecycle_rejected;
	/* Precursor retention is bound to the lifecycle observer and costs nothing
	 * while that default-off observer is unbound. */
	AtiRage128ProbePrecursorPrimFn pm4_precursor_prim_fn;
	void *pm4_precursor_prim_opaque;
	AtiRage128PrecursorDecision
	    pm4_precursor_ring[ATI_RAGE128_PRECURSOR_DECISIONS];
	uint64_t pm4_precursor_total;
	uint64_t pm4_precursor_windows_gapped;
	uint64_t pm4_precursor_windows_targetless;
	AtiRage128PrecursorTarget pm4_precursor_target;
	bool pm4_present_clock_initialized;
	uint64_t pm4_present_last_second;
	uint64_t pm4_present_last_launches, pm4_present_last_op25;
	uint64_t pm4_present_last_accepted;
	uint64_t pm4_present_interval_total;
	AtiRage128PresentationInterval
	    pm4_present_intervals[ATI_RAGE128_PRESENT_INTERVAL_SLOTS];
	bool pm4_present_capture_armed;
	uint64_t pm4_present_capture_armed_second;
	uint64_t pm4_present_capture_armed_target_generation;
	AtiRage128PresentationCapture pm4_present_capture;
	uint32_t pm4_present_poll_skip;
	uint32_t pm4_present_poll_stride;
	uint32_t pm4_present_same_second_streak;
	uint64_t pm4_present_last_target_generation;
	Pm4GartLaunchCache *active_gart_cache;
	uint64_t pm4_2d_hostdata_accepted;
	uint64_t pm4_2d_hostdata_rejected;
	uint64_t pm4_2d_hostdata_reject_sink;
	uint64_t pm4_2d_hostdata_reject_reason
	    [ATI_RAGE128_HOSTDATA_REJECT_REASONS];
	uint64_t pm4_hostdata64_total, pm4_hostdata64_accepted;
	uint64_t pm4_hostdata64_reject_reason[
	    ATI_RAGE128_HOSTDATA64_REJECT_REASONS];
	uint64_t pm4_hostdata2058_reject_total;
	uint64_t pm4_hostdata2058_reject_overwritten;
	AtiRage128PM4Hostdata2058RejectSample pm4_hostdata2058_reject_samples[
	    ATI_RAGE128_PM4_HOSTDATA2058_REJECT_SAMPLES];
	/* These stages identify where the bounded linear-label executor stopped.
	 * They do not license new geometry or imply that an attempted sink wrote. */
	uint64_t pm4_linear32x128_considered;
	uint64_t pm4_linear32x128_predicate_match;
	uint64_t pm4_linear32x128_executed;
	uint64_t pm4_linear32x128_sink_write;
	uint64_t pm4_linear32x128_history_append;
	uint64_t pm4_hostdata8202_reject_total, pm4_hostdata8202_reject_overwritten;
	AtiRage128PM4Hostdata8202RejectSample pm4_hostdata8202_reject_samples[
	    ATI_RAGE128_PM4_HOSTDATA8202_REJECT_SAMPLES];
	/* These stages keep packet observation, execution, sink acceptance, and
	 * history admission distinct; a matched shape alone proves no VRAM write. */
	uint64_t pm4_tiled256x64_considered, pm4_tiled256x64_predicate_match;
	uint64_t pm4_tiled256x64_executed, pm4_tiled256x64_sink_write;
	uint64_t pm4_tiled256x64_history_append;
	/* Observation-only rejected-writer/TEX chronology. Formula fields in each
	 * record are a lossless per-row span description; no packet is executed. */
	uint64_t pm4_reject_tex_considered, pm4_reject_tex_decoded;
	uint64_t pm4_reject_tex_overlap, pm4_reject_tex_no_overlap;
	uint64_t pm4_reject_tex_ambiguous, pm4_reject_tex_fired;
	uint64_t pm4_reject_tex_accepted_intervening;
	uint64_t pm4_reject_tex_rejected_intervening;
	uint64_t pm4_reject_tex_total, pm4_reject_tex_overwritten;
	uint64_t pm4_reject_tex_last_state_seq, pm4_reject_tex_last_primitive_state;
	AtiRage128RejectedTexCandidate pm4_reject_tex_candidates[
	    ATI_RAGE128_REJECT_TEX_CANDIDATES];
	uint64_t pm4_accept_tex_total, pm4_accept_tex_overwritten;
	AtiRage128AcceptedTexWriter pm4_accept_tex_writers[
	    ATI_RAGE128_REJECT_TEX_CANDIDATES];
	uint8_t pm4_reject_tex_join_count;
	AtiRage128RejectedTexJoin pm4_reject_tex_joins[16];
	uint64_t pm4_hostdata32_total, pm4_hostdata32_accepted;
	uint64_t pm4_hostdata32_reject_reason[
	    ATI_RAGE128_HOSTDATA32_REJECT_REASONS];
	/* Opcode 0x94 remains fail-closed. This census proves which exact lengths
	 * reached the existing decoder and why they stopped, while bounded raw
	 * samples prevent a repeated family from growing device state without limit. */
	uint64_t pm4_hostdata94_observed;
	/* Exact F.7/F.11 default-destination decoder census. Invalid is a subset of
	 * observed; observation never licenses the separately gated executor below. */
	uint64_t pm4_hostdata_default_observed;
	uint64_t pm4_hostdata_default_invalid;
	/* Default-destination execution is deliberately independent from texture
	 * HOSTDATA. These counters prove each gate, sink, and immediate readback
	 * outcome without implying that observation alone changed framebuffer data. */
	bool pm4_default_hostdata_execute_enabled;
	uint64_t pm4_default_hostdata_considered;
	uint64_t pm4_default_hostdata_accepted;
	uint64_t pm4_default_hostdata_rejected;
	uint64_t pm4_default_hostdata_sink_rejected;
	uint64_t pm4_default_hostdata_readback_packets;
	uint64_t pm4_default_hostdata_readback_mismatch;
	uint64_t pm4_default_hostdata_bytes_compared;
	uint64_t pm4_default_hostdata_bytes_changed;
	uint64_t pm4_default_hostdata_mismatched_bytes;
	uint64_t pm4_default_hostdata_expected_hash;
	uint64_t pm4_default_hostdata_before_hash;
	uint64_t pm4_default_hostdata_after_hash;
	uint64_t pm4_hostdata94_accepted;
	uint64_t pm4_hostdata94_layout_rejected;
	uint64_t pm4_hostdata94_other;
	uint64_t pm4_hostdata94_hist_overflow[4]; /* observed/accepted/layout/other */
	uint8_t pm4_hostdata94_length_count;
	AtiRage128PM4HostdataLength pm4_hostdata94_lengths[
	    ATI_RAGE128_PM4_HOSTDATA_LENGTH_SLOTS];
	uint8_t pm4_hostdata94_layout_sample_count;
	uint64_t pm4_hostdata94_layout_sample_overflow;
	uint8_t pm4_hostdata94_general_sample_count;
	uint8_t pm4_hostdata94_candidate_sample_count;
	uint64_t pm4_hostdata94_general_total;
	uint64_t pm4_hostdata94_general_duplicate;
	uint64_t pm4_hostdata94_general_overflow;
	uint64_t pm4_hostdata94_candidate_total;
	uint64_t pm4_hostdata94_candidate_duplicate;
	uint64_t pm4_hostdata94_candidate_overflow;
	/* Apple splits tiled producers as 126+2 or 126+126+4 rows. Observation stays
	 * bounded; execution of only those exact protocols has a separate Ps gate. */
	uint64_t pm4_hostdata94_large_total;
	uint64_t pm4_hostdata94_large_overwritten;
	AtiRage128PM4HostdataLayoutSample pm4_hostdata94_large_samples[
	    ATI_RAGE128_PM4_HOSTDATA_LARGE_SAMPLES];
	/* Packet length 522 is overloaded: ordinary 32x32 linear uploads execute,
	 * while Apple's tiled 256x4 final rows remain observation-only. */
	uint64_t pm4_hostdata94_tail522_total;
	uint64_t pm4_hostdata94_tail522_overwritten;
	AtiRage128PM4HostdataLayoutSample pm4_hostdata94_tail522_samples[
	    ATI_RAGE128_PM4_HOSTDATA_TAIL522_SAMPLES];
	uint64_t pm4_hostdata94_read_failures;
	AtiRage128PM4HostdataLayoutSample pm4_hostdata94_layout_samples[
	    ATI_RAGE128_PM4_HOSTDATA_LAYOUT_SAMPLES];
	/* Independent reserved rings prevent early unrelated HOSTDATA lengths from
	 * hiding the exact 42/138-byte-stream evidence needed for lower mips. */
	uint64_t pm4_lower_hostdata_total[ATI_RAGE128_LOWER_HOSTDATA_FAMILIES];
	uint64_t pm4_lower_hostdata_complete[ATI_RAGE128_LOWER_HOSTDATA_FAMILIES];
	uint64_t pm4_lower_hostdata_read_fail[ATI_RAGE128_LOWER_HOSTDATA_FAMILIES];
	uint64_t pm4_lower_hostdata_overwritten[ATI_RAGE128_LOWER_HOSTDATA_FAMILIES];
	uint64_t pm4_lower_hostdata_disposition[ATI_RAGE128_LOWER_HOSTDATA_FAMILIES]
	    [ATI_RAGE128_LOWER_DISPOSITIONS];
	uint64_t pm4_lower_hostdata_join[ATI_RAGE128_LOWER_HOSTDATA_FAMILIES]
	    [ATI_RAGE128_LOWER_JOIN_OUTCOMES];
	AtiRage128LowerHostdataPacket pm4_lower_hostdata_ring
	    [ATI_RAGE128_LOWER_HOSTDATA_FAMILIES]
	    [ATI_RAGE128_LOWER_HOSTDATA_RING_SLOTS];
	bool pm4_lower_hostdata_pending;
	bool pm4_lower_hostdata_execute_enabled;
	bool pm4_large_hostdata_execute_enabled;
	bool pm4_split_hostdata_execute_enabled;
	/* #2852 general explicit-form HOSTDATA16 executor (default on in the
	 * emulator's Ps lane since #2862; off in a bare device) and
	 * its conservation counters: considered = reached the former layout
	 * reject; admitted = passed the full-form predicate; refused = did not;
	 * executed = the host sink stored every texel. */
	bool pm4_general_hostdata_execute_enabled;
	/* #2852 G3D-E2 default-off ring-walk topology expansion. considered =
	 * reached the former topology reject; by_type[] splits it by VC_PRIM_TYPE
	 * (bits 3:0); expanded = rewritten to an independent-triangle list and
	 * handed to the sink; refused = failed the shape check and still rejected. */
	bool pm4_3d_topology_expand_enabled;
	uint64_t pm4_3d_topology_considered, pm4_3d_topology_expanded,
	    pm4_3d_topology_refused, pm4_3d_topology_triangles;
	uint64_t pm4_3d_topology_by_type[16];
	uint64_t pm4_general_hostdata_considered, pm4_general_hostdata_admitted,
	    pm4_general_hostdata_refused, pm4_general_hostdata_executed;
	bool pm4_large_hostdata_body_pending;
	uint8_t pm4_lower_hostdata_pending_family;
	uint8_t pm4_lower_hostdata_pending_slot;
	uint16_t pm4_large_hostdata_next_y;
	uint16_t pm4_large_hostdata_rows;
	uint32_t pm4_large_hostdata_descriptor;
	uint64_t pm4_large_hostdata_body_seq;
	uint64_t pm4_large_hostdata_source_hash;
	uint32_t pm4_large_hostdata_source_nonzero16;
	uint32_t pm4_large_hostdata_source_words16;
	uint64_t pm4_lower_hostdata_execute_attempted;
	uint64_t pm4_lower_hostdata_execute_succeeded;
	uint64_t pm4_lower_tex_write_total, pm4_lower_tex_write_overwritten;
	AtiRage128LowerTexWrite
	    pm4_lower_tex_writes[ATI_RAGE128_LOWER_TEX_WRITE_SLOTS];
	/* Exact 32x32 candidates are observed before the generic layout rejection.
	 * The ring may overwrite old evidence but never drops the newest packet. */
	uint64_t pm4_c208_total, pm4_c208_overwritten, pm4_c208_dropped;
	uint64_t pm4_c208_zero, pm4_c208_nonzero, pm4_c208_read_fail;
	AtiRage128C208Candidate pm4_c208_history[ATI_RAGE128_C208_HISTORY_SLOTS];
	uint32_t pm4_c208_distinct_base[ATI_RAGE128_C208_HISTORY_SLOTS];
	uint8_t pm4_c208_distinct_base_count;
	uint64_t pm4_c208_distinct_base_overflow;
	uint64_t pm4_c208_draw_seen, pm4_c208_draw_total;
	uint64_t pm4_c208_state_rejected[ATI_RAGE128_C208_STATE_REJECT_REASONS];
	uint64_t pm4_c208_join_outcome[ATI_RAGE128_C208_JOIN_OUTCOMES];
	uint64_t pm4_c208_future_only, pm4_c208_superseded;
	uint64_t pm4_c208_join_age_total, pm4_c208_join_age_max;
	uint32_t pm4_c208_joined_base[ATI_RAGE128_C208_HISTORY_SLOTS];
	uint8_t pm4_c208_joined_base_count;
	uint64_t pm4_c208_joined_base_overflow;
	uint64_t pm4_c208_join_event_total;
	AtiRage128C208JoinEvent pm4_c208_join_events[ATI_RAGE128_C208_JOIN_SAMPLES];
	bool pm4_3d_enabled;
	AtiRage128ProbePrim32Fn prim32;
	void *prim32_opaque;
	AtiRage128ProbePrimFlushFn prim32_flush;
	void *prim32_flush_opaque;
	uint64_t pm4_3d_prim_accepted;
	uint64_t pm4_3d_prim_rejected;
	uint64_t pm4_3d_prim_reject_sink;
	uint64_t pm4_3d_prim_reject_topology;
	uint64_t pm4_3d_prim_reject_context;
	uint32_t pm4_scale_3d_cntl;
	bool pm4_scale_3d_cntl_valid;
	uint32_t pm4_vc_fpu_setup;
	bool pm4_vc_fpu_setup_valid;
	uint32_t pm4_constant_color;
	bool pm4_constant_color_valid;
	uint8_t pm4_fog_table[ATI_RAGE128_FOG_TABLE_ENTRIES];
	uint32_t pm4_fog_table_index;
	bool pm4_fog_table_valid;
	/* Accepted primitives are only batch-adjacent while no PM4 packet or
	 * rejected sink separates them. This is an upper bound on host batching,
	 * not permission to defer guest-visible writes across the named breaks. */
	uint64_t pm4_3d_adjacent_runs;
	uint64_t pm4_3d_adjacent_primitives;
	uint64_t pm4_3d_adjacent_multi_runs;
	uint64_t pm4_3d_adjacent_multi_primitives;
	uint64_t pm4_3d_adjacent_run_max;
	uint64_t pm4_3d_adjacent_break_packet;
	uint64_t pm4_3d_adjacent_break_reject;
	uint64_t pm4_3d_adjacent_break_launch_exit;
	/* A second upper bound may cross Type-0 packets wholly inside the copied
	 * context/primary-texture blocks and Type-2 NOPs. Unknown registers, Type-1,
	 * and every non-draw Type-3 remain mandatory visibility barriers. */
	uint64_t pm4_3d_batch_runs;
	uint64_t pm4_3d_batch_primitives;
	uint64_t pm4_3d_batch_multi_runs;
	uint64_t pm4_3d_batch_multi_primitives;
	uint64_t pm4_3d_batch_run_max;
	uint64_t pm4_3d_batch_break_packet;
	uint64_t pm4_3d_batch_break_reject;
	uint64_t pm4_3d_batch_break_launch_exit;
	uint64_t pm4_3d_batch_cross_purge_gui;
	uint64_t pm4_3d_batch_cross_flush7;
	uint64_t pm4_3d_batch_cross_scale3d;
	uint64_t pm4_3d_batch_cross_full_masks;
	uint64_t pm4_3d_batch_cross_setup_pm4;
	uint64_t pm4_3d_batch_cross_fpu_setup;
	uint64_t pm4_3d_batch_cross_constant_color;
	uint64_t pm4_3d_batch_cross_sec_tex_inactive;
	uint64_t pm4_3d_batch_cross_dp_write_mask_all;
	uint64_t pm4_3d_batch_inflight;
	uint64_t pm4_3d_vertex_packet_overflow;
	uint64_t pm4_3d_vertex_words_dropped;
	uint64_t pm4_3d_vertex_alloc_failures;
	uint64_t pm4_malformed;
	uint64_t pm4_malformed_invalid_size;
	uint64_t pm4_malformed_wrap;
	uint64_t pm4_malformed_packet;
	/* Retain the first framing failure so malformed=1 is actionable without an
	 * unbounded packet trace. Remaining includes the header at cursor. */
	bool pm4_first_packet_overrun_valid;
	uint32_t pm4_first_packet_overrun_indsize;
	uint32_t pm4_first_packet_overrun_cursor;
	uint32_t pm4_first_packet_overrun_header;
	uint32_t pm4_first_packet_overrun_words;
	uint32_t pm4_first_packet_overrun_remaining;
	/* #2509 default-off overrun map (NS_ATI_PM4_OVERRUN_MAP). Addresses are
	 * guest PHYSICAL (what the GART resolves and the card reads), never guest
	 * effective. See AtiRage128ProbeSetPM4OverrunMap for what it establishes. */
	bool pm4_overrun_map_enabled;
	uint32_t pm4_overrun_window_lo;
	uint32_t pm4_overrun_window_hi;
	uint8_t pm4_overrun_cur_span; /* ATI_RAGE128_OVERRUN_SPAN_* of the live IB */
	uint32_t pm4_overrun_cur_ib_phys;
	bool pm4_overrun_cur_ib_phys_valid;
	uint64_t pm4_overrun_ibs;
	uint64_t pm4_overrun_ib_span[3];
	uint64_t pm4_overrun_clean_ibs;
	uint64_t pm4_overrun_clean_span[3];
	uint64_t pm4_overrun_other_exit_ibs;
	uint64_t pm4_overrun_malformed;
	uint64_t pm4_overrun_malformed_header[3];
	uint64_t pm4_overrun_malformed_span[3];
	uint32_t pm4_overrun_record_count;
	AtiRage128PM4OverrunRecord
	    pm4_overrun_records[ATI_RAGE128_PM4_OVERRUN_RECORDS];

	bool SaveState(DeviceStateWriter &w) const;
	bool LoadState(DeviceStateReader &r);
};

void AtiRage128ProbeObserveRejectedTexJoin(AtiRage128ProbeDevice *d,
                                           uint64_t trigger_seq,
                                           uint8_t trigger_kind);

extern void AtiRage128ProbeInit(AtiRage128ProbeDevice *d);
extern void AtiRage128ProbeReset(AtiRage128ProbeDevice *d);
extern void AtiRage128ProbeSetCoherentApertures(AtiRage128ProbeDevice *d,
                                                bool enabled);
extern void AtiRage128ProbeSetR100Identity(AtiRage128ProbeDevice *d,
                                           bool enabled);
extern void AtiRage128ProbeBindR100ScratchWriteback(
    AtiRage128ProbeDevice *d, bool enabled,
    AtiRage128ProbeWriteLE32Fn write_fn, void *write_opaque);
extern void AtiRage128ProbeBindR100CP(
    AtiRage128ProbeDevice *d, bool enabled,
    AtiRage128ProbeReadLE32Fn read_fn, void *read_opaque,
    AtiRage128ProbeGartBaseFn gart_fn, void *gart_opaque,
    AtiR100Hostdata15BltFn hostdata_fn, void *hostdata_opaque,
    AtiR100Paint15Fn paint_fn, void *paint_opaque,
    AtiR100Mono15BltFn mono_fn, void *mono_opaque);
extern void AtiRage128ProbeSetR100FenceTimeline(
    AtiRage128ProbeDevice *d, bool enabled);
extern void AtiRage128ProbeBindR100Mono32(
    AtiRage128ProbeDevice *d, AtiR100Mono32BltFn mono_fn,
    void *mono_opaque);
extern void AtiRage128ProbeBindR100Hostdata32(
    AtiRage128ProbeDevice *d, AtiR100Hostdata32BltFn hostdata_fn,
    void *hostdata_opaque);
extern void AtiRage128ProbeBindR100TransBlt15(
    AtiRage128ProbeDevice *d, AtiR100TransBlt15Fn trans_fn,
    void *trans_opaque);
extern void AtiRage128ProbeBindR100TransBlt32(
    AtiRage128ProbeDevice *d, AtiR100TransBlt32Fn trans_fn,
    void *trans_opaque);
extern void AtiRage128ProbeBindR100Paint32(
    AtiRage128ProbeDevice *d, AtiR100Paint32Fn paint_fn,
    void *paint_opaque);
extern void AtiRage128ProbeBindR100BulkHostdata(
    AtiRage128ProbeDevice *d, AtiR100BulkHostdataFn bulk_fn,
    void *bulk_opaque);
extern void AtiRage128ProbeBindR100PaintMulti15(
    AtiRage128ProbeDevice *d, AtiR100PaintMulti15Fn paint_fn,
    void *paint_opaque);
extern void AtiRage128ProbeBindR100PaintMulti32(
    AtiRage128ProbeDevice *d, AtiR100PaintMulti32Fn paint_fn,
    void *paint_opaque);
extern void AtiRage128ProbeBindR100HiddenClear32(
    AtiRage128ProbeDevice *d, AtiR100HiddenClear32Fn clear_fn,
    void *clear_opaque);
extern void AtiRage128ProbeBindR100HiddenCopy32(
    AtiRage128ProbeDevice *d, AtiR100HiddenCopy32Fn copy_fn,
    void *copy_opaque);
extern void AtiRage128ProbeSetVBlankIRQRegisters(AtiRage128ProbeDevice *d,
                                                 bool enabled);
extern void AtiRage128ProbeBindIRQOutput(AtiRage128ProbeDevice *d,
                                         AtiRage128ProbeIRQFn fn,
                                         void *opaque);
extern void AtiRage128ProbeBindCursorOutput(AtiRage128ProbeDevice *d,
                                            AtiRage128ProbeCursorFn fn,
                                            void *opaque);
extern void AtiRage128ProbeVBlankTick(AtiRage128ProbeDevice *d);
extern void AtiRage128ProbeQuiesce(AtiRage128ProbeDevice *d);
extern void AtiRage128ProbeSetPpllRefDivWriteback(AtiRage128ProbeDevice *d,
                                                  bool enabled);
extern void AtiRage128ProbeSetAccessRing(AtiRage128ProbeDevice *d,
                                         bool enabled);
extern void AtiRage128ProbeBindPM4Observer(AtiRage128ProbeDevice *d,
                                           bool enabled,
                                           AtiRage128ProbeReadLE32Fn read_fn,
                                           void *read_opaque,
                                           AtiRage128ProbeGartBaseFn gart_fn,
                                           void *gart_opaque);
extern void AtiRage128ProbeSetGuestRAMWindow(AtiRage128ProbeDevice *d,
                                             const uint8_t *ram_host,
                                             uint32_t ram_base,
                                             uint32_t ram_size);
extern void AtiRage128ProbeBindPM42D(AtiRage128ProbeDevice *d,
                                     bool enabled,
                                     AtiRage128ProbeFill32Fn fill_fn,
                                     void *fill_opaque,
                                     AtiRage128ProbeCopy32Fn copy_fn,
                                     void *copy_opaque,
                                     AtiRage128ProbeHostDataFn hostdata_fn,
                                     void *hostdata_opaque);
extern void AtiRage128ProbeBindPM4Paint15(AtiRage128ProbeDevice *d,
                                           bool enabled,
                                           AtiR100Paint15Fn fill_fn,
                                           void *fill_opaque);
extern void AtiRage128ProbeBindMonoInvert32(AtiRage128ProbeDevice *d,
    AtiRage128ProbeMonoInvert32Fn fn, void *opaque);
extern void AtiRage128ProbeBindDefaultHostdata(
    AtiRage128ProbeDevice *d, bool enabled,
    AtiRage128ProbeDefaultHostdataFn hostdata_fn, void *hostdata_opaque);
extern void AtiRage128ProbeSetLowerHostdataExecution(
    AtiRage128ProbeDevice *d, bool enabled);
extern void AtiRage128ProbeSetLargeHostdataExecution(
    AtiRage128ProbeDevice *d, bool enabled);
extern void AtiRage128ProbeSetSplitHostdataExecution(
    AtiRage128ProbeDevice *d, bool enabled);
extern void AtiRage128ProbeSetGeneralHostdataExecution(
    AtiRage128ProbeDevice *d, bool enabled);
extern void AtiRage128ProbeSetTopologyExpansion(
    AtiRage128ProbeDevice *d, bool enabled);
extern void AtiRage128ProbeBindPM4PaintDecision(
    AtiRage128ProbeDevice *d, AtiRage128ProbePaintDecisionFn fn,
    void *opaque);
extern void AtiRage128ProbeBindPM4DepthClear16(
    AtiRage128ProbeDevice *d, bool enabled,
    AtiRage128ProbeDepthClear16Fn fn, void *opaque);
extern void AtiRage128ProbeBindPM4DepthClear(
    AtiRage128ProbeDevice *d, bool enabled,
    AtiRage128ProbeDepthClearFn fn, void *opaque);
extern void AtiRage128ProbeBindPM43D(AtiRage128ProbeDevice *d,
                                     bool enabled,
                                     AtiRage128ProbePrim32Fn prim_fn,
                                     void *prim_opaque);
extern void AtiRage128ProbeBindPM43DFlush(
    AtiRage128ProbeDevice *d, AtiRage128ProbePrimFlushFn flush_fn,
    void *flush_opaque);
extern void AtiRage128ProbeBindPM4Presentation(
	AtiRage128ProbeDevice *d, AtiRage128ProbeNowSecondsFn now_fn,
	void *now_opaque, AtiRage128ProbeSurfaceCensusFn census_fn,
	void *census_opaque, AtiRage128ProbePresentCaptureFn capture_fn,
	void *capture_opaque);
extern void AtiRage128ProbeBindPM4FrameLifecycle(
	AtiRage128ProbeDevice *d, bool enabled,
	AtiRage128ProbeFrameLifecycleFn fn, void *opaque);
extern void AtiRage128ProbeBindPM4PrecursorPrim(
	AtiRage128ProbeDevice *d, bool enabled,
	AtiRage128ProbePrecursorPrimFn fn, void *opaque);
extern uint64_t AtiRage128ProbeRead(void *opaque, uint32_t addr, unsigned size);
extern void AtiRage128ProbeWrite(void *opaque, uint32_t addr, unsigned size,
                                 uint64_t value);

/* Bounded, atexit-safe summary; never called from the MMIO fault callback. */
extern bool AtiRage128ProbeFormatStats(const AtiRage128ProbeDevice *d,
                                        char *buf, size_t len);
/* Stable, compact PM4 census for harnesses. The aggregate stats line contains
 * optional evidence rings and can outgrow its diagnostic buffer; consumers
 * must not lose the launch/primitive conservation controls with that detail. */
extern bool AtiRage128ProbeFormatPM4Census(const AtiRage128ProbeDevice *d,
                                           char *buf, size_t len);
/* #2509: default-off map of malformed PM4 indirect buffers against a guest
 * PHYSICAL window [lo, hi). Disabled (the default) it records nothing and the
 * formatter returns false, so the caller prints no line. */
extern void AtiRage128ProbeSetPM4OverrunMap(AtiRage128ProbeDevice *d,
                                            bool enabled, uint32_t window_lo,
                                            uint32_t window_hi);
extern bool AtiRage128ProbeFormatPM4OverrunMap(const AtiRage128ProbeDevice *d,
                                               char *buf, size_t len);
extern bool AtiRage128ProbeFormatLowerHostdata(
    const AtiRage128ProbeDevice *d, char *buf, size_t len);
extern bool AtiRage128ProbeFormatR100FenceTimeline(
    const AtiRage128ProbeDevice *d, char *buf, size_t len);
extern bool AtiRage128ProbeFormatR100DecisionTimeline(
    const AtiRage128ProbeDevice *d, char *buf, size_t len);
extern bool AtiRage128ProbeFormatR100Size20Timeline(
    const AtiRage128ProbeDevice *d, char *buf, size_t len);
extern bool AtiRage128ProbeFormatPM4PaintDecisionTimeline(
    const AtiRage128ProbeDevice *d, char *buf, size_t len);
/* #2660: one reject bucket per line item; false when nothing was rejected
 * and no direct-MMIO 2D write was seen (the caller still prints a zero line). */
/* #2660: enable the generalised 2D engine (any DEFAULT_PITCH stride, 8/15/32
 * bpp solid fills, BITBLT screen-to-screen copies, Type-0 DST_HEIGHT_WIDTH
 * triggered fills/copies, default-destination HOSTDATA at any stride) and
 * bind its fill sink. Copies use the copy32 sink (1/2/4 bytes per pixel). */
extern void AtiRage128ProbeBindPM4General(AtiRage128ProbeDevice *d, bool enabled,
                                          AtiRage128ProbeFillAnyFn fill_fn,
                                          void *fill_opaque,
                                          AtiRage128ProbeMonoInvertAnyFn mono_fn,
                                          void *mono_opaque);
/* #2660: bind the general raster sink used for mono-pattern and non-copy
 * ROP PAINT packets and for mono-expand / row-padded HOSTDATA blits. Only
 * effective with the generalised engine; NULL unbinds. */
extern void AtiRage128ProbeBindPM4Raster(AtiRage128ProbeDevice *d,
                                         AtiRage128ProbeVramFn vram_fn,
                                         void *vram_opaque);
extern bool AtiRage128ProbeFormat2DRejects(const AtiRage128ProbeDevice *d,
                                           char *buf, size_t len);
/* Pure helper shared with the formatter and tests: bits per pixel for a
 * Rage 128 DP_GUI_MASTER_CNTL destination datatype (bits 11:8); 0 if unknown.
 * RRG-G04500-C / QEMU ati_2d.c: 2=8, 3=15, 4=16, 6=32 bpp. */
extern unsigned AtiRage128GuiDstBpp(uint32_t gui);

#endif /* DEV_ATI_RAGE128_PROBE_H */
