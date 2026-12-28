/*
 * dev_ati_rage128_probe.cpp - Rage 128 BAR2 census and bounded semantics
 * (#331). Modeled values are narrower than a general register file; diagnostic
 * inputs remain explicitly gated.
 *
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

#include "dev_ati_rage128_probe.h"
#include "device_state_codec.h"
#include "dev_pci_config.h"
#include "ati_r128_2d.h"
#include "ati_r128_raster.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <memory>
#include <new>
#include <utility>

static void pm4_gart_cache_invalidate(AtiRage128ProbeDevice *d);

void AtiRage128ProbeInit(AtiRage128ProbeDevice *d)
{
	if (d == NULL)
		return;
	memset(d, 0, sizeof(*d));
	d->base = ATI_RAGE128_BAR2_BASE;
	d->initialized = true;
	d->generation = 1;
	/* RRG-G04500-C pp. 3-61--3-62: every CRTC_GEN_CNTL field resets
	 * clear except active-low CRTC_DISP_REQ_EN_B (bit 26). Starting from the
	 * census value 0xffffffff poisoned the driver's first read-modify-write and
	 * falsely enabled the cursor plus reserved modes before it had programmed
	 * the CRTC. Keep the logical value here; the MMIO helpers perform the PCI
	 * little-endian lane conversion. */
	d->crtc_gen_cntl_latch = 0x04000000u;
	/* RRG-G04500-C p. 3-168 specifies reset zero for every DP_DATATYPE
	 * field. Seed real RW state now so the guest's first RMW cannot inherit the
	 * absent-device all-ones census value. */
	d->pm4_dp_datatype_valid = true;
	d->pm4_dp_datatype = 0u;
	d->pm4_dp_datatype_provenance = ATI_RAGE128_DP_DATATYPE_RESET;
	/* RRG-G04500-C p. 3-261 defines MC_SRC1_CNTL as 32-bit RW with every
	 * field, including SECONDARY_TEX_EN, reset clear. Seed only this documented
	 * register so stale secondary sampler configuration cannot imply an active
	 * second stage before the guest authors the actual enable. */
	d->pm4_mc_src1_cntl_valid = true;
	d->pm4_mc_src1_cntl = 0u;
	/* Seed the cursor-decode ranges to inverted sentinels. Leaving them at the
	 * memset zero would make "no cursor write ever arrived" print as a confident
	 * [0..0] -- the false zero this instrument exists to rule out. The sample
	 * counters below are what tell a reader the range is meaningful. */
	d->cursor_min_x = d->cursor_min_y = 0x7fffffff;
	d->cursor_max_x = d->cursor_max_y = -0x7fffffff;
}

void AtiRage128ProbeReset(AtiRage128ProbeDevice *d)
{
	if (d == NULL)
		return;
	pm4_gart_cache_invalidate(d);
	/*
	 * Device reset starts a new current-generation census. Keep an explicit
	 * generation number because MMIOBus region totals are process-cumulative;
	 * after a guest Restart the two summaries intentionally have different
	 * scopes and must not be mistaken for contradictory measurements.
	 */
	const uint64_t next_generation =
	    d->initialized ? d->generation + 1 : 1;
	const bool coherent_apertures = d->coherent_apertures;
	const bool r100_identity = d->r100_identity;
	const bool r100_scratch_writeback_enabled =
	    d->r100_scratch_writeback_enabled;
	AtiRage128ProbeWriteLE32Fn write_guest_le32 = d->write_guest_le32;
	void *write_guest_opaque = d->write_guest_opaque;
	const bool r100_cp_enabled = d->r100_cp_enabled;
	AtiR100Hostdata15BltFn r100_hostdata15 = d->r100_hostdata15;
	void *r100_hostdata15_opaque = d->r100_hostdata15_opaque;
	AtiR100Hostdata32BltFn r100_hostdata32 = d->r100_hostdata32;
	void *r100_hostdata32_opaque = d->r100_hostdata32_opaque;
	AtiR100Paint15Fn r100_paint15 = d->r100_paint15;
	void *r100_paint15_opaque = d->r100_paint15_opaque;
	AtiR100Paint32Fn r100_paint32 = d->r100_paint32;
	void *r100_paint32_opaque = d->r100_paint32_opaque;
	AtiR100PaintMulti15Fn r100_paint_multi15 = d->r100_paint_multi15;
	void *r100_paint_multi15_opaque = d->r100_paint_multi15_opaque;
	AtiR100PaintMulti32Fn r100_paint_multi32 = d->r100_paint_multi32;
	void *r100_paint_multi32_opaque = d->r100_paint_multi32_opaque;
	AtiR100HiddenClear32Fn r100_hidden_clear32 = d->r100_hidden_clear32;
	void *r100_hidden_clear32_opaque = d->r100_hidden_clear32_opaque;
	AtiR100HiddenCopy32Fn r100_hidden_copy32 = d->r100_hidden_copy32;
	void *r100_hidden_copy32_opaque = d->r100_hidden_copy32_opaque;
	AtiR100Mono15BltFn r100_mono15 = d->r100_mono15;
	void *r100_mono15_opaque = d->r100_mono15_opaque;
	AtiR100Mono32BltFn r100_mono32 = d->r100_mono32;
	void *r100_mono32_opaque = d->r100_mono32_opaque;
	AtiR100TransBlt15Fn r100_trans_blt15 = d->r100_trans_blt15;
	void *r100_trans_blt15_opaque = d->r100_trans_blt15_opaque;
	AtiR100TransBlt32Fn r100_trans_blt32 = d->r100_trans_blt32;
	void *r100_trans_blt32_opaque = d->r100_trans_blt32_opaque;
	AtiR100BulkHostdataFn r100_bulk_hostdata = d->r100_bulk_hostdata;
	void *r100_bulk_hostdata_opaque = d->r100_bulk_hostdata_opaque;
	const bool vblank_irq_registers = d->vblank_irq_registers;
	AtiRage128ProbeIRQFn irq_fn = d->irq_fn;
	void *irq_opaque = d->irq_opaque;
	const bool irq_was_asserted = d->irq_asserted;
	const bool ppll_ref_div_writeback = d->ppll_ref_div_writeback;
	const bool access_ring_enabled = d->access_ring_enabled;
	const bool pm4_trace_enabled = d->pm4_trace_enabled;
	AtiRage128ProbeReadLE32Fn read_guest_le32 = d->read_guest_le32;
	void *read_guest_opaque = d->read_guest_opaque;
	const uint8_t *guest_ram_host = d->guest_ram_host;
	const uint32_t guest_ram_base = d->guest_ram_base;
	const uint32_t guest_ram_size = d->guest_ram_size;
	AtiRage128ProbeGartBaseFn get_agp_gart_base = d->get_agp_gart_base;
	void *agp_gart_opaque = d->agp_gart_opaque;
	const bool pm4_2d_enabled = d->pm4_2d_enabled;
	AtiR100Paint15Fn fill15 = d->fill15;
	void *fill15_opaque = d->fill15_opaque;
	AtiRage128ProbeFill32Fn fill32 = d->fill32;
	AtiRage128ProbeMonoInvert32Fn mono_invert32 = d->mono_invert32;
	void *mono_invert32_opaque = d->mono_invert32_opaque;
	void *fill32_opaque = d->fill32_opaque;
	AtiRage128ProbeCopy32Fn copy32 = d->copy32;
	void *copy32_opaque = d->copy32_opaque;
	const bool pm4_2d_general = d->pm4_2d_general;
	AtiRage128ProbeFillAnyFn fill_any = d->fill_any;
	void *fill_any_opaque = d->fill_any_opaque;
	AtiRage128ProbeMonoInvertAnyFn mono_invert_any = d->mono_invert_any;
	void *mono_invert_any_opaque = d->mono_invert_any_opaque;
	AtiRage128ProbeVramFn raster_vram = d->raster_vram;
	void *raster_vram_opaque = d->raster_vram_opaque;
	AtiRage128ProbeFrameLifecycleFn frame_lifecycle =
	    d->pm4_frame_lifecycle_fn;
	void *frame_lifecycle_opaque = d->pm4_frame_lifecycle_opaque;
	AtiRage128ProbePrecursorPrimFn precursor_prim = d->pm4_precursor_prim_fn;
	void *precursor_prim_opaque = d->pm4_precursor_prim_opaque;
	AtiRage128ProbeCursorFn cursor_fn = d->cursor_fn;
	void *cursor_opaque = d->cursor_opaque;
	AtiRage128ProbeHostDataFn hostdata32 = d->hostdata32;
	void *hostdata32_opaque = d->hostdata32_opaque;
	const bool pm4_default_hostdata_execute_enabled =
	    d->pm4_default_hostdata_execute_enabled;
	AtiRage128ProbeDefaultHostdataFn default_hostdata = d->default_hostdata;
	void *default_hostdata_opaque = d->default_hostdata_opaque;
	AtiRage128ProbePaintDecisionFn pm4_paint_decision_fn =
	    d->pm4_paint_decision_fn;
	void *pm4_paint_decision_opaque = d->pm4_paint_decision_opaque;
	const bool pm4_3d_enabled = d->pm4_3d_enabled;
	AtiRage128ProbePrim32Fn prim32 = d->prim32;
	void *prim32_opaque = d->prim32_opaque;
	AtiRage128ProbePrimFlushFn prim32_flush = d->prim32_flush;
	void *prim32_flush_opaque = d->prim32_flush_opaque;
	AtiRage128ProbeNowSecondsFn pm4_present_now = d->pm4_present_now;
	void *pm4_present_now_opaque = d->pm4_present_now_opaque;
	AtiRage128ProbeSurfaceCensusFn pm4_present_surface_census =
	    d->pm4_present_surface_census;
	void *pm4_present_surface_opaque = d->pm4_present_surface_opaque;
	AtiRage128ProbePresentCaptureFn pm4_present_capture_fn =
	    d->pm4_present_capture_fn;
	void *pm4_present_capture_opaque = d->pm4_present_capture_opaque;
	const bool pm4_lower_hostdata_execute_enabled =
	    d->pm4_lower_hostdata_execute_enabled;
	const bool pm4_large_hostdata_execute_enabled =
	    d->pm4_large_hostdata_execute_enabled;
	const bool pm4_split_hostdata_execute_enabled =
	    d->pm4_split_hostdata_execute_enabled;
	const bool pm4_general_hostdata_execute_enabled =
	    d->pm4_general_hostdata_execute_enabled;
	const bool pm4_3d_topology_expand_enabled =
	    d->pm4_3d_topology_expand_enabled;
	const bool pm4_depth_clear_enabled = d->pm4_depth_clear_enabled;
	const bool pm4_overrun_map_enabled = d->pm4_overrun_map_enabled;
	const uint32_t pm4_overrun_window_lo = d->pm4_overrun_window_lo;
	const uint32_t pm4_overrun_window_hi = d->pm4_overrun_window_hi;
	AtiRage128ProbeDepthClear16Fn pm4_depth_clear16 = d->pm4_depth_clear16;
	void *pm4_depth_clear16_opaque = d->pm4_depth_clear16_opaque;
	AtiRage128ProbeDepthClearFn pm4_depth_clear = d->pm4_depth_clear;
	void *pm4_depth_clear_opaque = d->pm4_depth_clear_opaque;
	Pm4GartLaunchCache *active_gart_cache = d->active_gart_cache;
	AtiRage128ProbeInit(d);
	d->active_gart_cache = active_gart_cache;
	d->generation = next_generation;
	/* A guest reset starts a new hardware generation. Init deliberately clears
	 * register and one-shot mechanism state; preserve only process-level
	 * diagnostic selectors and external bindings. */
	d->coherent_apertures = coherent_apertures;
	d->r100_identity = r100_identity;
	d->r100_scratch_writeback_enabled = r100_scratch_writeback_enabled;
	d->write_guest_le32 = write_guest_le32;
	d->write_guest_opaque = write_guest_opaque;
	d->r100_cp_enabled = r100_cp_enabled;
	d->r100_cp_prior_ok = true;
	d->r100_hostdata15 = r100_hostdata15;
	d->r100_hostdata15_opaque = r100_hostdata15_opaque;
	d->r100_hostdata32 = r100_hostdata32;
	d->r100_hostdata32_opaque = r100_hostdata32_opaque;
	d->r100_paint15 = r100_paint15;
	d->r100_paint15_opaque = r100_paint15_opaque;
	d->r100_paint32 = r100_paint32;
	d->r100_paint32_opaque = r100_paint32_opaque;
	d->r100_paint_multi15 = r100_paint_multi15;
	d->r100_paint_multi15_opaque = r100_paint_multi15_opaque;
	d->r100_paint_multi32 = r100_paint_multi32;
	d->r100_paint_multi32_opaque = r100_paint_multi32_opaque;
	d->r100_hidden_clear32 = r100_hidden_clear32;
	d->r100_hidden_clear32_opaque = r100_hidden_clear32_opaque;
	d->r100_hidden_copy32 = r100_hidden_copy32;
	d->r100_hidden_copy32_opaque = r100_hidden_copy32_opaque;
	d->r100_mono15 = r100_mono15;
	d->r100_mono15_opaque = r100_mono15_opaque;
	d->r100_mono32 = r100_mono32;
	d->r100_mono32_opaque = r100_mono32_opaque;
	d->r100_trans_blt15 = r100_trans_blt15;
	d->r100_trans_blt15_opaque = r100_trans_blt15_opaque;
	d->r100_trans_blt32 = r100_trans_blt32;
	d->r100_trans_blt32_opaque = r100_trans_blt32_opaque;
	d->r100_bulk_hostdata = r100_bulk_hostdata;
	d->r100_bulk_hostdata_opaque = r100_bulk_hostdata_opaque;
	d->vblank_irq_registers = vblank_irq_registers;
	d->irq_fn = irq_fn;
	d->irq_opaque = irq_opaque;
	d->cursor_fn = cursor_fn;
	d->cursor_opaque = cursor_opaque;
	d->ppll_ref_div_writeback = ppll_ref_div_writeback;
	d->access_ring_enabled = access_ring_enabled;
	d->pm4_trace_enabled = pm4_trace_enabled;
	d->read_guest_le32 = read_guest_le32;
	d->read_guest_opaque = read_guest_opaque;
	d->guest_ram_host = guest_ram_host;
	d->guest_ram_base = guest_ram_base;
	d->guest_ram_size = guest_ram_size;
	d->get_agp_gart_base = get_agp_gart_base;
	d->agp_gart_opaque = agp_gart_opaque;
	d->pm4_2d_enabled = pm4_2d_enabled;
	d->fill15 = fill15;
	d->fill15_opaque = fill15_opaque;
	d->fill32 = fill32;
	d->mono_invert32 = mono_invert32;
	d->mono_invert32_opaque = mono_invert32_opaque;
	d->fill32_opaque = fill32_opaque;
	d->copy32 = copy32;
	d->copy32_opaque = copy32_opaque;
	d->pm4_2d_general = pm4_2d_general;
	d->fill_any = fill_any;
	d->fill_any_opaque = fill_any_opaque;
	d->mono_invert_any = mono_invert_any;
	d->mono_invert_any_opaque = mono_invert_any_opaque;
	d->raster_vram = raster_vram;
	d->raster_vram_opaque = raster_vram_opaque;
	d->pm4_frame_lifecycle_fn = frame_lifecycle;
	d->pm4_frame_lifecycle_opaque = frame_lifecycle_opaque;
	d->pm4_precursor_prim_fn = precursor_prim;
	d->pm4_precursor_prim_opaque = precursor_prim_opaque;
	d->hostdata32 = hostdata32;
	d->hostdata32_opaque = hostdata32_opaque;
	/* Process-level PM4 default-hostdata (op 0x94), 3D, presentation, and
	 * paint-decision bindings are installed once at cold init; dropping them on
	 * same-PID Restart rejects post-Restart HOSTDATA_BLT menu bar draws (#3360).
	 * Note: r100_cp_fence_timeline_enabled intentionally resets to false (tested
	 * by AtiRage128ProbeFormatR100Size20Timeline after Reset). */
	d->pm4_default_hostdata_execute_enabled =
	    pm4_default_hostdata_execute_enabled;
	d->default_hostdata = default_hostdata;
	d->default_hostdata_opaque = default_hostdata_opaque;
	d->pm4_paint_decision_fn = pm4_paint_decision_fn;
	d->pm4_paint_decision_opaque = pm4_paint_decision_opaque;
	d->pm4_3d_enabled = pm4_3d_enabled;
	d->prim32 = prim32;
	d->prim32_opaque = prim32_opaque;
	d->prim32_flush = prim32_flush;
	d->prim32_flush_opaque = prim32_flush_opaque;
	d->pm4_present_now = pm4_present_now;
	d->pm4_present_now_opaque = pm4_present_now_opaque;
	d->pm4_present_surface_census = pm4_present_surface_census;
	d->pm4_present_surface_opaque = pm4_present_surface_opaque;
	d->pm4_present_capture_fn = pm4_present_capture_fn;
	d->pm4_present_capture_opaque = pm4_present_capture_opaque;
	d->pm4_lower_hostdata_execute_enabled =
	    pm4_lower_hostdata_execute_enabled;
	d->pm4_large_hostdata_execute_enabled =
	    pm4_large_hostdata_execute_enabled;
	d->pm4_split_hostdata_execute_enabled =
	    pm4_split_hostdata_execute_enabled;
	d->pm4_general_hostdata_execute_enabled =
	    pm4_general_hostdata_execute_enabled;
	d->pm4_3d_topology_expand_enabled = pm4_3d_topology_expand_enabled;
	d->pm4_depth_clear_enabled = pm4_depth_clear_enabled;
	/* The #2509 selector is process-level; its counters, like malformed=,
	 * restart with the hardware generation printed beside them. */
	d->pm4_overrun_map_enabled = pm4_overrun_map_enabled;
	d->pm4_overrun_window_lo = pm4_overrun_window_lo;
	d->pm4_overrun_window_hi = pm4_overrun_window_hi;
	d->pm4_depth_clear16 = pm4_depth_clear16;
	d->pm4_depth_clear16_opaque = pm4_depth_clear16_opaque;
	d->pm4_depth_clear = pm4_depth_clear;
	d->pm4_depth_clear_opaque = pm4_depth_clear_opaque;
	/* Reset clears the hardware latch. Tell the physical shared wire about the
	 * transition only after the new generation is fully initialized. */
	if (irq_was_asserted && irq_fn != NULL)
		irq_fn(irq_opaque, false);
}

void AtiRage128ProbeSetPpllRefDivWriteback(AtiRage128ProbeDevice *d,
                                           bool enabled)
{
	if (d == NULL)
		return;
	d->ppll_ref_div_writeback = enabled;
	if (!enabled) {
		d->ppll_ref_div_latched = false;
		d->ppll_ref_div_served = false;
		d->ppll_ref_div_bus_value = 0;
		/* Intrinsic indexed state shares this selector; leave it intact. */
	}
}

void AtiRage128ProbeSetAccessRing(AtiRage128ProbeDevice *d, bool enabled)
{
	if (d == NULL)
		return;
	d->access_ring_enabled = enabled;
	d->access_ring_total = 0;
}

void AtiRage128ProbeBindPM4Observer(AtiRage128ProbeDevice *d, bool enabled,
                                    AtiRage128ProbeReadLE32Fn read_fn,
                                    void *read_opaque,
                                    AtiRage128ProbeGartBaseFn gart_fn,
                                    void *gart_opaque)
{
	if (d == NULL)
		return;
	pm4_gart_cache_invalidate(d);
	d->pm4_trace_enabled = enabled;
	d->read_guest_le32 = enabled ? read_fn : NULL;
	d->read_guest_opaque = enabled ? read_opaque : NULL;
	d->get_agp_gart_base = enabled ? gart_fn : NULL;
	d->agp_gart_opaque = enabled ? gart_opaque : NULL;
}

void AtiRage128ProbeSetGuestRAMWindow(AtiRage128ProbeDevice *d,
                                      const uint8_t *ram_host,
                                      uint32_t ram_base,
                                      uint32_t ram_size)
{
	if (d == NULL)
		return;
	pm4_gart_cache_invalidate(d);
	if (ram_host == NULL || ram_size < 4u) {
		d->guest_ram_host = NULL;
		d->guest_ram_base = 0u;
		d->guest_ram_size = 0u;
		return;
	}
	d->guest_ram_host = ram_host;
	d->guest_ram_base = ram_base;
	d->guest_ram_size = ram_size;
}

void AtiRage128ProbeBindPM42D(AtiRage128ProbeDevice *d, bool enabled,
                               AtiRage128ProbeFill32Fn fill_fn,
                               void *fill_opaque,
                               AtiRage128ProbeCopy32Fn copy_fn,
                               void *copy_opaque,
                               AtiRage128ProbeHostDataFn hostdata_fn,
                               void *hostdata_opaque)
{
	if (d == NULL)
		return;
	d->pm4_2d_enabled = enabled;
	d->fill32 = enabled ? fill_fn : NULL;
	d->fill32_opaque = enabled ? fill_opaque : NULL;
	d->copy32 = enabled ? copy_fn : NULL;
	d->copy32_opaque = enabled ? copy_opaque : NULL;
	d->hostdata32 = enabled ? hostdata_fn : NULL;
	d->hostdata32_opaque = enabled ? hostdata_opaque : NULL;
}

void AtiRage128ProbeBindPM4General(AtiRage128ProbeDevice *d, bool enabled,
                                   AtiRage128ProbeFillAnyFn fill_fn,
                                   void *fill_opaque,
                                   AtiRage128ProbeMonoInvertAnyFn mono_fn,
                                   void *mono_opaque)
{
	if (d == NULL)
		return;
	d->pm4_2d_general = enabled && fill_fn != NULL;
	d->fill_any = d->pm4_2d_general ? fill_fn : NULL;
	d->fill_any_opaque = d->pm4_2d_general ? fill_opaque : NULL;
	d->mono_invert_any = d->pm4_2d_general ? mono_fn : NULL;
	d->mono_invert_any_opaque = d->pm4_2d_general ? mono_opaque : NULL;
}

void AtiRage128ProbeBindPM4Raster(AtiRage128ProbeDevice *d,
                                  AtiRage128ProbeVramFn vram_fn,
                                  void *vram_opaque)
{
	if (d == NULL)
		return;
	pm4_gart_cache_invalidate(d);
	d->raster_vram = vram_fn;
	d->raster_vram_opaque = vram_fn != NULL ? vram_opaque : NULL;
}

void AtiRage128ProbeBindMonoInvert32(AtiRage128ProbeDevice *d,
    AtiRage128ProbeMonoInvert32Fn fn, void *opaque)
{
	if (!d) return;
	d->mono_invert32 = fn;
	d->mono_invert32_opaque = opaque;
}

void AtiRage128ProbeBindPM4Paint15(AtiRage128ProbeDevice *d, bool enabled,
                                    AtiR100Paint15Fn fill_fn,
                                    void *fill_opaque)
{
	if (d == NULL)
		return;
	/* Ps uses ARGB1555 while Finder is still establishing its final xRGB
	 * PixMap. Keep that two-byte contract independent of fill32: sharing the
	 * sink would double the row width and turn an early repaint into corruption. */
	d->fill15 = enabled ? fill_fn : NULL;
	d->fill15_opaque = enabled ? fill_opaque : NULL;
}

void AtiRage128ProbeBindDefaultHostdata(
    AtiRage128ProbeDevice *d, bool enabled,
    AtiRage128ProbeDefaultHostdataFn hostdata_fn, void *hostdata_opaque)
{
	if (d == NULL)
		return;
	d->pm4_default_hostdata_execute_enabled = enabled;
	d->default_hostdata = enabled ? hostdata_fn : NULL;
	d->default_hostdata_opaque = enabled ? hostdata_opaque : NULL;
}

void AtiRage128ProbeSetLowerHostdataExecution(
    AtiRage128ProbeDevice *d, bool enabled)
{
	if (d != NULL)
		d->pm4_lower_hostdata_execute_enabled = enabled;
}

void AtiRage128ProbeSetLargeHostdataExecution(
    AtiRage128ProbeDevice *d, bool enabled)
{
	if (d != NULL)
		d->pm4_large_hostdata_execute_enabled = enabled;
}

void AtiRage128ProbeSetSplitHostdataExecution(
    AtiRage128ProbeDevice *d, bool enabled)
{
	if (d != NULL)
		d->pm4_split_hostdata_execute_enabled = enabled;
}

void AtiRage128ProbeSetGeneralHostdataExecution(
    AtiRage128ProbeDevice *d, bool enabled)
{
	if (d != NULL)
		d->pm4_general_hostdata_execute_enabled = enabled;
}

void AtiRage128ProbeSetTopologyExpansion(
    AtiRage128ProbeDevice *d, bool enabled)
{
	if (d != NULL)
		d->pm4_3d_topology_expand_enabled = enabled;
}

void AtiRage128ProbeSetPM4OverrunMap(AtiRage128ProbeDevice *d,
                                     bool enabled, uint32_t window_lo,
                                     uint32_t window_hi)
{
	if (d == NULL)
		return;
	/* An empty or inverted window would classify everything OUTSIDE and read as
	 * a refutation; refuse to arm rather than print a misleading split. */
	d->pm4_overrun_map_enabled = enabled && window_lo < window_hi;
	d->pm4_overrun_window_lo = window_lo;
	d->pm4_overrun_window_hi = window_hi;
}

void AtiRage128ProbeBindPM4PaintDecision(
    AtiRage128ProbeDevice *d, AtiRage128ProbePaintDecisionFn fn,
    void *opaque)
{
	if (d == NULL)
		return;
	d->pm4_paint_decision_fn = fn;
	d->pm4_paint_decision_opaque = opaque;
}

void AtiRage128ProbeBindPM4DepthClear16(
    AtiRage128ProbeDevice *d, bool enabled,
    AtiRage128ProbeDepthClear16Fn fn, void *opaque)
{
	if (d == NULL)
		return;
	d->pm4_depth_clear16 = enabled ? fn : NULL;
	d->pm4_depth_clear16_opaque = enabled ? opaque : NULL;
	d->pm4_depth_clear_enabled = enabled || d->pm4_depth_clear != NULL;
}

void AtiRage128ProbeBindPM4DepthClear(
    AtiRage128ProbeDevice *d, bool enabled,
    AtiRage128ProbeDepthClearFn fn, void *opaque)
{
	if (d == NULL)
		return;
	d->pm4_depth_clear = enabled ? fn : NULL;
	d->pm4_depth_clear_opaque = enabled ? opaque : NULL;
	d->pm4_depth_clear_enabled = enabled || d->pm4_depth_clear16 != NULL;
}

void AtiRage128ProbeBindPM43D(AtiRage128ProbeDevice *d, bool enabled,
                               AtiRage128ProbePrim32Fn prim_fn,
                               void *prim_opaque)
{
	if (d == NULL)
		return;
	d->pm4_3d_enabled = enabled;
	d->prim32 = enabled ? prim_fn : NULL;
	d->prim32_opaque = enabled ? prim_opaque : NULL;
}

void AtiRage128ProbeBindPM43DFlush(
    AtiRage128ProbeDevice *d, AtiRage128ProbePrimFlushFn flush_fn,
    void *flush_opaque)
{
	if (d == NULL)
		return;
	d->prim32_flush = flush_fn;
	d->prim32_flush_opaque = flush_fn != NULL ? flush_opaque : NULL;
}

void AtiRage128ProbeBindPM4Presentation(
	AtiRage128ProbeDevice *d, AtiRage128ProbeNowSecondsFn now_fn,
	void *now_opaque, AtiRage128ProbeSurfaceCensusFn census_fn,
	void *census_opaque, AtiRage128ProbePresentCaptureFn capture_fn,
	void *capture_opaque)
{
	if (d == NULL)
		return;
	d->pm4_present_now = now_fn;
	d->pm4_present_now_opaque = now_opaque;
	d->pm4_present_surface_census = census_fn;
	d->pm4_present_surface_opaque = census_opaque;
	d->pm4_present_capture_fn = capture_fn;
	d->pm4_present_capture_opaque = capture_opaque;
	d->pm4_present_poll_skip = 0u;
	d->pm4_present_poll_stride = 0u;
	d->pm4_present_same_second_streak = 0u;
	d->pm4_present_last_target_generation = 0u;
}

void AtiRage128ProbeBindPM4FrameLifecycle(
	AtiRage128ProbeDevice *d, bool enabled,
	AtiRage128ProbeFrameLifecycleFn fn, void *opaque)
{
	if (d == NULL)
		return;
	d->pm4_frame_lifecycle_fn = enabled ? fn : NULL;
	d->pm4_frame_lifecycle_opaque = enabled ? opaque : NULL;
}

void AtiRage128ProbeBindPM4PrecursorPrim(
	AtiRage128ProbeDevice *d, bool enabled,
	AtiRage128ProbePrecursorPrimFn fn, void *opaque)
{
	if (d == NULL)
		return;
	d->pm4_precursor_prim_fn = enabled ? fn : NULL;
	d->pm4_precursor_prim_opaque = enabled ? opaque : NULL;
}

void AtiRage128ProbeSetCoherentApertures(AtiRage128ProbeDevice *d,
                                         bool enabled)
{
	if (d != NULL)
		d->coherent_apertures = enabled;
}

void AtiRage128ProbeSetR100Identity(AtiRage128ProbeDevice *d, bool enabled)
{
	if (d != NULL)
		d->r100_identity = enabled;
}

void AtiRage128ProbeBindR100ScratchWriteback(
    AtiRage128ProbeDevice *d, bool enabled,
    AtiRage128ProbeWriteLE32Fn write_fn, void *write_opaque)
{
	if (d == NULL)
		return;
	d->r100_scratch_writeback_enabled = enabled;
	d->write_guest_le32 = enabled ? write_fn : NULL;
	d->write_guest_opaque = enabled ? write_opaque : NULL;
}

void AtiRage128ProbeBindR100CP(
    AtiRage128ProbeDevice *d, bool enabled,
    AtiRage128ProbeReadLE32Fn read_fn, void *read_opaque,
    AtiRage128ProbeGartBaseFn gart_fn, void *gart_opaque,
    AtiR100Hostdata15BltFn hostdata_fn, void *hostdata_opaque,
    AtiR100Paint15Fn paint_fn, void *paint_opaque,
    AtiR100Mono15BltFn mono_fn, void *mono_opaque)
{
	if (d == NULL)
		return;
	d->r100_cp_enabled = enabled;
	d->r100_cp_prior_ok = true;
	/* Share only the memory plumbing with the observer. Packet parsing remains
	 * separate because R100 and Rage128 command semantics are not interchangeable. */
	d->read_guest_le32 = enabled ? read_fn : d->read_guest_le32;
	d->read_guest_opaque = enabled ? read_opaque : d->read_guest_opaque;
	d->get_agp_gart_base = enabled ? gart_fn : d->get_agp_gart_base;
	d->agp_gart_opaque = enabled ? gart_opaque : d->agp_gart_opaque;
	pm4_gart_cache_invalidate(d);
	d->r100_hostdata15 = enabled ? hostdata_fn : NULL;
	d->r100_hostdata15_opaque = enabled ? hostdata_opaque : NULL;
	d->r100_paint15 = enabled ? paint_fn : NULL;
	d->r100_paint15_opaque = enabled ? paint_opaque : NULL;
	d->r100_mono15 = enabled ? mono_fn : NULL;
	d->r100_mono15_opaque = enabled ? mono_opaque : NULL;
}

void AtiRage128ProbeSetR100FenceTimeline(
    AtiRage128ProbeDevice *d, bool enabled)
{
	if (d != NULL)
		d->r100_cp_fence_timeline_enabled = enabled;
}

void AtiRage128ProbeBindR100Mono32(
    AtiRage128ProbeDevice *d, AtiR100Mono32BltFn mono_fn,
    void *mono_opaque)
{
	if (d == NULL)
		return;
	d->r100_mono32 = mono_fn;
	d->r100_mono32_opaque = mono_opaque;
}

void AtiRage128ProbeBindR100Hostdata32(
    AtiRage128ProbeDevice *d, AtiR100Hostdata32BltFn hostdata_fn,
    void *hostdata_opaque)
{
	if (d == NULL)
		return;
	d->r100_hostdata32 = hostdata_fn;
	d->r100_hostdata32_opaque = hostdata_opaque;
}

void AtiRage128ProbeBindR100TransBlt15(
    AtiRage128ProbeDevice *d, AtiR100TransBlt15Fn trans_fn,
    void *trans_opaque)
{
	if (d == NULL)
		return;
	d->r100_trans_blt15 = trans_fn;
	d->r100_trans_blt15_opaque = trans_opaque;
}

void AtiRage128ProbeBindR100TransBlt32(
    AtiRage128ProbeDevice *d, AtiR100TransBlt32Fn trans_fn,
    void *trans_opaque)
{
	if (d == NULL)
		return;
	d->r100_trans_blt32 = trans_fn;
	d->r100_trans_blt32_opaque = trans_opaque;
}

void AtiRage128ProbeBindR100Paint32(
    AtiRage128ProbeDevice *d, AtiR100Paint32Fn paint_fn,
    void *paint_opaque)
{
	if (d == NULL)
		return;
	d->r100_paint32 = paint_fn;
	d->r100_paint32_opaque = paint_opaque;
}

void AtiRage128ProbeBindR100BulkHostdata(
    AtiRage128ProbeDevice *d, AtiR100BulkHostdataFn bulk_fn,
    void *bulk_opaque)
{
	if (d == NULL)
		return;
	d->r100_bulk_hostdata = bulk_fn;
	d->r100_bulk_hostdata_opaque = bulk_opaque;
}

void AtiRage128ProbeBindR100PaintMulti15(
    AtiRage128ProbeDevice *d, AtiR100PaintMulti15Fn paint_fn,
    void *paint_opaque)
{
	if (d == NULL)
		return;
	d->r100_paint_multi15 = paint_fn;
	d->r100_paint_multi15_opaque = paint_opaque;
}

void AtiRage128ProbeBindR100PaintMulti32(
    AtiRage128ProbeDevice *d, AtiR100PaintMulti32Fn paint_fn,
    void *paint_opaque)
{
	if (d == NULL)
		return;
	d->r100_paint_multi32 = paint_fn;
	d->r100_paint_multi32_opaque = paint_opaque;
}

void AtiRage128ProbeBindR100HiddenClear32(
    AtiRage128ProbeDevice *d, AtiR100HiddenClear32Fn clear_fn,
    void *clear_opaque)
{
	if (d == NULL)
		return;
	d->r100_hidden_clear32 = clear_fn;
	d->r100_hidden_clear32_opaque = clear_opaque;
}

void AtiRage128ProbeBindR100HiddenCopy32(
    AtiRage128ProbeDevice *d, AtiR100HiddenCopy32Fn copy_fn,
    void *copy_opaque)
{
	if (d == NULL)
		return;
	d->r100_hidden_copy32 = copy_fn;
	d->r100_hidden_copy32_opaque = copy_opaque;
}

static void update_vblank_irq(AtiRage128ProbeDevice *d)
{
	const bool asserted = d->vblank_irq_registers &&
	    (d->gen_int_cntl & d->gen_int_status &
	     ATI_RAGE128_CRTC_VBLANK_INT) != 0;
	if (asserted == d->irq_asserted)
		return;
	d->irq_asserted = asserted;
	if (asserted)
		d->irq_assertions++;
	else
		d->irq_deassertions++;
	if (d->irq_fn != NULL)
		d->irq_fn(d->irq_opaque, asserted);
}

void AtiRage128ProbeSetVBlankIRQRegisters(AtiRage128ProbeDevice *d,
                                          bool enabled)
{
	if (d == NULL)
		return;
	d->vblank_irq_registers = enabled;
	d->gen_int_cntl = 0;
	d->gen_int_status = 0;
	update_vblank_irq(d);
}

void AtiRage128ProbeBindIRQOutput(AtiRage128ProbeDevice *d,
                                  AtiRage128ProbeIRQFn fn, void *opaque)
{
	if (d == NULL)
		return;
	d->irq_fn = fn;
	d->irq_opaque = opaque;
	/* Binding is also a level sample. A producer may have latched status before
	 * the machine connected its output, and an edge-only notification here
	 * would strand that already-asserted level. */
	if (fn != NULL && d->irq_asserted)
		fn(opaque, true);
}

void AtiRage128ProbeBindCursorOutput(AtiRage128ProbeDevice *d,
                                     AtiRage128ProbeCursorFn fn, void *opaque)
{
	if (d == NULL)
		return;
	d->cursor_fn = fn;
	d->cursor_opaque = opaque;
}

void AtiRage128ProbeVBlankTick(AtiRage128ProbeDevice *d)
{
	if (d == NULL || !d->initialized || !d->vblank_irq_registers)
		return;
	d->vblank_ticks++;
	/* Technical reason: Sets CRTC_VBLANK_INT on 60Hz frame tick. When the guest ISR receives
	 * the interrupt, it writes to GEN_INT_STATUS (0x0044) to clear the bit, deasserting OpenPIC. */
	d->gen_int_status |= ATI_RAGE128_CRTC_VBLANK_INT;
	update_vblank_irq(d);
}

void AtiRage128ProbeQuiesce(AtiRage128ProbeDevice *d)
{
	if (d == NULL || !d->initialized)
		return;
	d->gen_int_cntl = 0;
	d->gen_int_status = 0;
	update_vblank_irq(d);
}

static bool valid_access(AtiRage128ProbeDevice *d, uint32_t addr,
                         unsigned size, uint32_t *index)
{
	if (d == NULL || !d->initialized ||
	    (size != 1 && size != 2 && size != 4) ||
	    (addr & (size - 1u)) != 0 || addr < d->base ||
	    addr - d->base + size > ATI_RAGE128_BAR2_SIZE) {
		if (d != NULL)
			d->invalid_accesses++;
		return false;
	}
	*index = (addr - d->base) / 4u;
	return true;
}

static void record_access(AtiRage128ProbeDevice *d, uint32_t addr,
                          unsigned size, bool write, uint32_t value)
{
	AtiRage128ProbeAccess access = {};
	access.offset = (uint16_t)(addr - d->base);
	access.size = (uint8_t)size;
	access.write = write;
	access.value = value;
	if (d->trace_count < ATI_RAGE128_TRACE_CAP) {
		AtiRage128ProbeAccess *a = &d->trace[d->trace_count++];
		*a = access;
	} else {
		d->trace_dropped++;
	}
	if (d->access_ring_enabled) {
		/* Overwrite the oldest entry once full. In plain terms, retain what the
		 * guest did most recently instead of filling up during boot. */
		d->access_ring[d->access_ring_total % ATI_RAGE128_ACCESS_RING_CAP] = access;
		d->access_ring_total++;
	}
}

static uint32_t xclk_read_bus_value(const AtiRage128ProbeDevice *d,
                                    uint32_t data_lane, unsigned size)
{
	/* CLOCK_CNTL_DATA is little-endian at the PCI boundary. MMIOBus values are
	 * presented in guest big-endian byte order, so assemble the requested
	 * consecutive register bytes in bus order. Only guest-authored implemented
	 * lanes acquire readback: returning zero for fresh or undocumented lanes
	 * would turn a manual reset description into an unmeasured entry-state
	 * claim. Thus logical lanes 0/1 map to physical +c/+d when valid, while all
	 * other bytes retain the census value ff. */
	uint32_t value = 0;
	for (unsigned i = 0; i < size; ++i) {
		const unsigned lane = data_lane + i;
		uint32_t byte = 0xffu;
		if (lane < 2u &&
		    (d->xclk_cntl_valid_lanes & (uint8_t)(1u << lane)) != 0)
			byte = (d->xclk_cntl >> (lane * 8u)) & 0xffu;
		value = (value << 8) | byte;
	}
	return value;
}

static uint32_t little_endian_reg_read(uint32_t reg, uint32_t lane,
	                                   unsigned size)
{
	uint32_t value = 0;
	for (unsigned i = 0; i < size; ++i)
		value = (value << 8) | ((reg >> ((lane + i) * 8u)) & 0xffu);
	return value;
}

static uint32_t little_endian_reg_write(uint32_t reg, uint32_t lane,
	                                    unsigned size, uint32_t bus_value)
{
	for (unsigned i = 0; i < size; ++i) {
		const uint32_t byte =
		    (bus_value >> ((size - 1u - i) * 8u)) & 0xffu;
		const uint32_t shift = (lane + i) * 8u;
		reg = (reg & ~(0xffu << shift)) | (byte << shift);
	}
	return reg;
}

struct Pm4GartCacheSlot {
	bool valid;
	uint32_t gpu_page;
	uint32_t phys_page;
};

/* Strictly launch-scoped GART page cache. Guest Mac OS can rewrite GART PTEs
 * in RAM between PM4 launches without touching PCI_GART_PAGE, so entries MUST
 * NOT persist across separate guest-execution intervals. RAII scopes each cache
 * to one synchronous IB execution and pops it on every exit path.
 * Stored per-device (d->active_gart_cache) instead of thread_local to avoid
 * _tlv_get_addr calls on every dword read. */
struct Pm4GartLaunchCache {
	AtiRage128ProbeDevice *dev;
	bool gart_base_resolved;
	bool gart_base_valid;
	uint32_t gart_base;
	bool from_pci;
	uint32_t pci_gart_page;
	bool last_valid;
	uint32_t last_raw_gpu_page;
	uint32_t last_phys_page;
	bool raster_vram_valid;
	uint8_t *raster_vram_ptr;
	size_t raster_vram_size;
	Pm4GartCacheSlot slots[4];
	Pm4GartLaunchCache *prev;
};

static void pm4_gart_cache_invalidate(AtiRage128ProbeDevice *d)
{
	if (d == NULL)
		return;
	for (Pm4GartLaunchCache *c = d->active_gart_cache; c != NULL; c = c->prev) {
		c->gart_base_resolved = false;
		c->gart_base_valid = false;
		c->gart_base = 0u;
		c->last_valid = false;
		c->raster_vram_valid = false;
		for (unsigned i = 0u; i < 4u; ++i)
			c->slots[i].valid = false;
	}
}

struct Pm4GartLaunchCacheScope {
	Pm4GartLaunchCache cache;
	explicit Pm4GartLaunchCacheScope(AtiRage128ProbeDevice *d)
	{
		cache.dev = d;
		cache.gart_base_resolved = false;
		cache.gart_base_valid = false;
		cache.gart_base = 0u;
		cache.from_pci = false;
		cache.pci_gart_page = 0u;
		cache.last_valid = false;
		cache.last_raw_gpu_page = 0u;
		cache.last_phys_page = 0u;
		cache.raster_vram_valid = false;
		cache.raster_vram_ptr = NULL;
		cache.raster_vram_size = 0u;
		cache.prev = d->active_gart_cache;
		d->active_gart_cache = &cache;
	}
	~Pm4GartLaunchCacheScope()
	{
		cache.dev->active_gart_cache = cache.prev;
	}
};

static inline uint32_t pm4_load_le32(const uint8_t *p)
{
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
	uint32_t value;
	memcpy(&value, p, sizeof(value));
	return value;
#else
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
#endif
}

static inline bool pm4_read_phys_le32(const AtiRage128ProbeDevice *d,
                                      uint32_t phys, uint32_t *value)
{
	if (__builtin_expect(d->guest_ram_host != NULL &&
	                     phys >= d->guest_ram_base, 1)) {
		const uint32_t off = phys - d->guest_ram_base;
		if (__builtin_expect(off <= d->guest_ram_size - 4u, 1)) {
			*value = pm4_load_le32(d->guest_ram_host + off);
			return true;
		}
	}
	return d->read_guest_le32 != NULL &&
	    d->read_guest_le32(d->read_guest_opaque, phys, value);
}

/* Resolve a GART (GPU) offset to the guest PHYSICAL address the card reads.
 * Split out of pm4_read_word unchanged so the #2509 overrun map reports the
 * exact address the executor consumed, not a re-derivation that could drift. */
static __attribute__((noinline)) bool pm4_gart_translate_slow(
    AtiRage128ProbeDevice *d, uint32_t gpu_offset, uint32_t *phys_out)
{
	const uint32_t raw_gpu_page = gpu_offset >> 12;
	/* Rage6ag's ARMQS path submits an absolute AGP address. UniNorth's table is
	 * indexed relative to the window start held in MC_AGP_LOCATION. The old
	 * executor treated the absolute address as an index; before this register
	 * had a firmware value, the guest cached all-ones and happened to wrap into
	 * a small but wrong address. Keep legacy relative offsets valid for the
	 * separately observed primary-queue packets, and normalize only addresses
	 * inside the bounded R100 AGP window. */
	if (d->r100_identity && d->coherent_apertures &&
	    gpu_offset >= PCI_ATI_R100_AGP_BASE &&
	    gpu_offset - PCI_ATI_R100_AGP_BASE < 0x02000000u)
		gpu_offset -= PCI_ATI_R100_AGP_BASE;

	Pm4GartLaunchCache *cache = d->active_gart_cache;
	if (cache != NULL && cache->dev != d)
		cache = NULL;
	if (cache != NULL && cache->gart_base_resolved &&
	    (cache->from_pci != d->pci_gart_page_valid ||
	     (d->pci_gart_page_valid && cache->pci_gart_page != d->pci_gart_page))) {
		cache->gart_base_resolved = false;
		cache->gart_base_valid = false;
		cache->last_valid = false;
		for (unsigned i = 0u; i < 4u; ++i)
			cache->slots[i].valid = false;
	}

	const uint32_t gpu_page = gpu_offset >> 12;
	const bool have_reader =
	    d->read_guest_le32 != NULL || d->guest_ram_host != NULL;
	if (cache != NULL && cache->gart_base_resolved) {
		if (!cache->gart_base_valid || !have_reader ||
		    gpu_offset >= 0x02000000u)
			return false;
		const Pm4GartCacheSlot &slot = cache->slots[gpu_page & 3u];
		if (slot.valid && slot.gpu_page == gpu_page) {
			cache->last_valid = true;
			cache->last_raw_gpu_page = raw_gpu_page;
			cache->last_phys_page = slot.phys_page;
			*phys_out = slot.phys_page | (gpu_offset & 0xfffu);
			return true;
		}
	}

	uint32_t gart_page = d->pci_gart_page;
	bool gart_valid = d->pci_gart_page_valid;
	if (cache != NULL && cache->gart_base_resolved) {
		gart_page = cache->gart_base;
		gart_valid = cache->gart_base_valid;
	} else {
		if (!d->pci_gart_page_valid && d->get_agp_gart_base != NULL) {
			d->agp_gart_page_valid = d->get_agp_gart_base(
			    d->agp_gart_opaque, &gart_page);
			d->agp_gart_page = d->agp_gart_page_valid ? gart_page : 0;
		}
		gart_valid = d->pci_gart_page_valid || d->agp_gart_page_valid;
		if (!d->pci_gart_page_valid && d->agp_gart_page_valid)
			gart_page = d->agp_gart_page;
		if (cache != NULL) {
			cache->gart_base_resolved = true;
			cache->gart_base_valid = gart_valid;
			cache->gart_base = gart_valid ? gart_page : 0u;
			cache->from_pci = d->pci_gart_page_valid;
			cache->pci_gart_page = d->pci_gart_page;
			for (unsigned i = 0u; i < 4u; ++i)
				cache->slots[i].valid = false;
		}
	}
	if (!gart_valid || !have_reader || gpu_offset >= 0x02000000u)
		return false;
	uint32_t entry = 0;
	const uint32_t entry_addr = gart_page + (gpu_page * 4u);
	if (!pm4_read_phys_le32(d, entry_addr, &entry) ||
	    (entry & 1u) == 0)
		return false;
	const uint32_t phys_page = entry & 0xfffff000u;
	if (cache != NULL) {
		Pm4GartCacheSlot &slot = cache->slots[gpu_page & 3u];
		slot.valid = true;
		slot.gpu_page = gpu_page;
		slot.phys_page = phys_page;
		cache->last_valid = true;
		cache->last_raw_gpu_page = raw_gpu_page;
		cache->last_phys_page = phys_page;
	}
	*phys_out = phys_page | (gpu_offset & 0xfffu);
	return true;
}

static inline bool pm4_gart_translate(AtiRage128ProbeDevice *d,
                                      uint32_t gpu_offset, uint32_t *phys_out)
{
	Pm4GartLaunchCache *cache = d->active_gart_cache;
	const uint32_t raw_gpu_page = gpu_offset >> 12;
	if (__builtin_expect(cache != NULL && cache->last_valid &&
	                     cache->last_raw_gpu_page == raw_gpu_page, 1)) {
		*phys_out = cache->last_phys_page | (gpu_offset & 0xfffu);
		return true;
	}
	return pm4_gart_translate_slow(d, gpu_offset, phys_out);
}

static __attribute__((noinline)) bool pm4_read_word_slow(
    AtiRage128ProbeDevice *d, uint32_t gpu_offset, uint32_t *value)
{
	uint32_t phys = 0;
	if (!pm4_gart_translate_slow(d, gpu_offset, &phys))
		return false;
	return pm4_read_phys_le32(d, phys, value);
}

static inline bool pm4_read_word(AtiRage128ProbeDevice *d,
                                 uint32_t gpu_offset, uint32_t *value)
{
	Pm4GartLaunchCache *cache = d->active_gart_cache;
	const uint32_t raw_gpu_page = gpu_offset >> 12;
	if (__builtin_expect(cache != NULL && cache->last_valid &&
	                     cache->last_raw_gpu_page == raw_gpu_page, 1)) {
		const uint32_t phys = cache->last_phys_page | (gpu_offset & 0xfffu);
		return pm4_read_phys_le32(d, phys, value);
	}
	return pm4_read_word_slow(d, gpu_offset, value);
}

static inline bool pm4_read_words_same_page(AtiRage128ProbeDevice *d,
                                            uint32_t gpu_offset,
                                            uint32_t count, uint32_t *out)
{
	Pm4GartLaunchCache *cache = d->active_gart_cache;
	const uint32_t raw_gpu_page = gpu_offset >> 12;
	const uint32_t page_off = gpu_offset & 0xfffu;
	const uint32_t bytes = count * 4u;
	if (__builtin_expect(d->guest_ram_host != NULL && cache != NULL &&
	                     cache->last_valid &&
	                     cache->last_raw_gpu_page == raw_gpu_page &&
	                     page_off + bytes <= 0x1000u &&
	                     d->guest_ram_size >= bytes, 1)) {
		const uint32_t phys = cache->last_phys_page | page_off;
		if (__builtin_expect(phys >= d->guest_ram_base, 1)) {
			const uint32_t off = phys - d->guest_ram_base;
			if (__builtin_expect(off <= d->guest_ram_size - bytes, 1)) {
				const uint8_t *p = d->guest_ram_host + off;
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
				memcpy(out, p, bytes);
#else
				for (uint32_t i = 0u; i < count; ++i) {
					const uint8_t *q = p + i * 4u;
					out[i] = (uint32_t)q[0] | ((uint32_t)q[1] << 8) |
					         ((uint32_t)q[2] << 16) | ((uint32_t)q[3] << 24);
				}
#endif
				return true;
			}
		}
	}
	for (uint32_t i = 0u; i < count; ++i) {
		if (!pm4_read_word(d, gpu_offset + i * 4u, &out[i]))
			return false;
	}
	return true;
}

static inline bool pm4_get_raster_vram(AtiRage128ProbeDevice *d,
                                       uint8_t **base_out, size_t *size_out)
{
	Pm4GartLaunchCache *cache = d->active_gart_cache;
	if (__builtin_expect(cache != NULL && cache->raster_vram_valid, 1)) {
		*base_out = cache->raster_vram_ptr;
		*size_out = cache->raster_vram_size;
		return true;
	}
	if (d->raster_vram == NULL ||
	    !d->raster_vram(d->raster_vram_opaque, base_out, size_out) ||
	    *base_out == NULL)
		return false;
	if (cache != NULL) {
		cache->raster_vram_valid = true;
		cache->raster_vram_ptr = *base_out;
		cache->raster_vram_size = *size_out;
	}
	return true;
}

static bool r100_write_scratch_logical(AtiRage128ProbeDevice *d,
                                       uint32_t reg, uint32_t logical)
{
	if (reg < 0x15e0u || reg > 0x15f4u || ((reg - 0x15e0u) & 3u) != 0)
		return false;
	const unsigned slot = (reg - 0x15e0u) / 4u;
	if (!d->r100_scratch_writeback_enabled ||
	    !d->r100_scratch_umsk_valid || !d->r100_scratch_addr_valid ||
	    d->write_guest_le32 == NULL ||
	    (d->r100_scratch_umsk & (1u << slot)) == 0)
		return false;
	/* The live NDRV programs SCRATCH_SWAP=0. The available source names but
	 * does not decode the other modes, so accepting them would silently corrupt
	 * the completion word on a big-endian guest. */
	if (((d->r100_scratch_umsk >> 16) & 3u) != 0)
		return false;
	if (!d->write_guest_le32(d->write_guest_opaque,
	        d->r100_scratch_addr + slot * 4u, logical)) {
		d->r100_scratch_writeback_failures++;
		return false;
	}
	d->r100_scratch_writebacks++;
	return true;
}

static void r100_snapshot_launch_gart(AtiRage128ProbeDevice *d,
                                      uint32_t slot)
{
	if (slot >= ATI_R100_CP_LAUNCH_TRACE_SLOTS)
		return;
	/* ATI's M6 register guide, p. 2-128, defines BASE[31:2] and
	 * BUFSZ[22:0], with BUFSZ expressed in dwords and initiating the fetch.
	 * Mask only this observer: changing the established executor here would
	 * make a diagnostic intended to expose bad launch fields repair them. */
	const uint32_t raw_base = d->r100_cp_ib_base & 0xfffffffcu;
	uint32_t base = raw_base;
	if (d->r100_identity && d->coherent_apertures &&
	    base >= PCI_ATI_R100_AGP_BASE &&
	    base - PCI_ATI_R100_AGP_BASE < 0x02000000u)
		base -= PCI_ATI_R100_AGP_BASE;
	const uint32_t size = d->r100_cp_ib_size & 0x007fffffu;
	d->r100_cp_launch_trace_masked_base[slot] = raw_base;
	d->r100_cp_launch_trace_masked_size[slot] = size;

	uint32_t gart = 0;
	if (d->pci_gart_page_valid) {
		gart = d->pci_gart_page;
		d->r100_cp_launch_trace_gart_source[slot] = 1u;
	} else if (d->get_agp_gart_base != NULL &&
	           d->get_agp_gart_base(d->agp_gart_opaque, &gart)) {
		d->r100_cp_launch_trace_gart_source[slot] = 2u;
	}
	d->r100_cp_launch_trace_gart_base[slot] = gart;
	if (d->r100_cp_launch_trace_gart_source[slot] == 0u ||
	    d->read_guest_le32 == NULL || size == 0)
		return;

	const uint64_t first_page = (uint64_t)base >> 12;
	const uint64_t last_byte = (uint64_t)base + (uint64_t)size * 4u - 1u;
	const uint64_t requested_pages = (last_byte >> 12) - first_page + 1u;
	uint64_t sampled_pages = requested_pages;
	if (sampled_pages > ATI_R100_CP_GART_SNAPSHOT_PAGES)
		sampled_pages = ATI_R100_CP_GART_SNAPSHOT_PAGES;
	d->r100_cp_launch_trace_gart_dropped[slot] =
	    (uint32_t)(requested_pages - sampled_pages);

	/* A run represents consecutive GPU pages whose valid PTEs advance by one
	 * physical page. Invalid or unreadable entries remain singletons so the
	 * compact form never invents translations. The hard page/run caps keep a
	 * corrupt BUFSZ from turning shutdown telemetry into a RAM-table walk. */
	for (uint64_t i = 0; i < sampled_pages; ++i) {
		const uint64_t gpu_page64 = (first_page + i) << 12;
		uint32_t pte = 0;
		uint8_t state = 0;
		if (first_page + i < 0x2000u &&
		    d->read_guest_le32(d->read_guest_opaque,
		        gart + (uint32_t)(first_page + i) * 4u, &pte))
			state = (pte & 1u) != 0 ? 2u : 1u;
		const uint32_t runs = d->r100_cp_launch_trace_gart_runs[slot];
		if (runs != 0 && state == 2u) {
			const uint32_t previous = runs - 1u;
			const uint16_t pages =
			    d->r100_cp_launch_trace_run_pages[slot][previous];
			if (d->r100_cp_launch_trace_run_state[slot][previous] == 2u &&
			    d->r100_cp_launch_trace_run_gpu[slot][previous] +
			        (uint32_t)pages * 0x1000u == (uint32_t)gpu_page64 &&
			    d->r100_cp_launch_trace_run_pte[slot][previous] +
			        (uint32_t)pages * 0x1000u == pte) {
				d->r100_cp_launch_trace_run_pages[slot][previous]++;
				continue;
			}
		}
		if (runs >= ATI_R100_CP_GART_RUNS) {
			d->r100_cp_launch_trace_gart_dropped[slot] +=
			    (uint32_t)(sampled_pages - i);
			break;
		}
		d->r100_cp_launch_trace_run_gpu[slot][runs] = (uint32_t)gpu_page64;
		d->r100_cp_launch_trace_run_pte[slot][runs] = pte;
		d->r100_cp_launch_trace_run_pages[slot][runs] = 1u;
		d->r100_cp_launch_trace_run_state[slot][runs] = state;
		d->r100_cp_launch_trace_gart_runs[slot]++;
	}
}

static void r100_record_paint_rejection(AtiRage128ProbeDevice *d,
                                        unsigned reason,
                                        const uint32_t *words)
{
	if (reason >= ATI_R100_PAINT_REJECT_REASONS)
		return;
	if (d->r100_paint_reject_count[reason]++ != 0)
		return;
	memcpy(d->r100_paint_reject_packet[reason], words,
	       sizeof(d->r100_paint_reject_packet[reason]));
	d->r100_paint_reject_guicntl[reason] = d->r100_rbbm_guicntl;
	d->r100_paint_reject_dst_endian[reason] = d->r100_dp_dst_endian;
	d->r100_paint_reject_src_endian[reason] = d->r100_dp_src_endian;
}

static void r100_record_oversize(AtiRage128ProbeDevice *d,
                                 uint32_t size, uint32_t base,
                                 const uint32_t *prefix, uint8_t prefix_count,
                                 const uint32_t *suffix, uint8_t suffix_count,
                                 uint64_t hash, bool fetched)
{
	for (unsigned i = 0; i < ATI_R100_CP_OVERSIZE_SLOTS; ++i) {
		AtiR100CPOversizeFamily *family = &d->r100_cp_oversize[i];
		/* Full captures key on fixed controls only. For an early fetch failure
		 * retain the shorter observed prefix in its own conservative family. */
		const bool full_keys = family->prefix_count >= ATI_R100_CP_OVERSIZE_KEY_WORDS &&
		                       prefix_count >= ATI_R100_CP_OVERSIZE_KEY_WORDS;
		const uint8_t key_words = full_keys
		    ? ATI_R100_CP_OVERSIZE_KEY_WORDS : prefix_count;
		if (family->count != 0 && family->ib_size == size &&
		    (full_keys || family->prefix_count == prefix_count) &&
		    memcmp(family->prefix, prefix,
		           key_words * sizeof(prefix[0])) == 0) {
			family->count++;
			if (fetched)
				family->fetch_ok++;
			else
				family->fetch_fail++;
			if (family->hash != hash || family->suffix_count != suffix_count ||
			    memcmp(family->suffix, suffix,
			           suffix_count * sizeof(suffix[0])) != 0)
				family->different++;
			return;
		}
		if (family->count == 0) {
			family->ib_size = size;
			family->base = base;
			family->prefix_count = prefix_count;
			family->suffix_count = suffix_count;
			memcpy(family->prefix, prefix, prefix_count * sizeof(prefix[0]));
			memcpy(family->suffix, suffix, suffix_count * sizeof(suffix[0]));
			family->hash = hash;
			family->count = 1;
			family->fetch_ok = fetched ? 1u : 0u;
			family->fetch_fail = fetched ? 0u : 1u;
			return;
		}
	}
	d->r100_cp_oversize_overflow++;
}

static void r100_record_ib3910_controls(AtiRage128ProbeDevice *d,
                                        const uint32_t *words)
{
	uint32_t key[ATI_R100_CP_IB3910_CONTROL_WORDS];
	memcpy(key, words, 10u * sizeof(key[0]));
	key[10] = words[ATI_R100_CP_IB3910_WORDS - 1u];
	/* Pixels10..3908 intentionally do not identify a command family. Keep only
	 * the clipped framing and trailer so changing artwork cannot consume bounded
	 * evidence slots or be mistaken for authorization of a new executor. */
	for (unsigned i = 0; i < ATI_R100_CP_IB3910_CONTROL_SLOTS; ++i) {
		AtiR100CP3910ControlFamily *family =
		    &d->r100_cp_ib3910_controls[i];
		if (family->count != 0u &&
		    memcmp(family->words, key, sizeof(key)) == 0) {
			family->count++;
			return;
		}
		if (family->count == 0u) {
			memcpy(family->words, key, sizeof(key));
			family->count = 1u;
			return;
		}
	}
	d->r100_cp_ib3910_controls_overflow++;
}

static bool r100_is_bulk_hostdata(const uint32_t *words, uint32_t size)
{
	return size >= 10u && (words[0] & 0xc000ffffu) == 0xc0009400u &&
	       ((words[0] >> 16) & 0x3fffu) == size - 2u;
}

static void r100_record_hidden_event(AtiRage128ProbeDevice *d,
                                     uint8_t kind, unsigned surface,
                                     uint8_t value)
{
	const unsigned slot = (unsigned)(d->r100_hidden_event_total % 64u);
	d->r100_hidden_event_total++;
	d->r100_hidden_event_seq[slot] = d->r100_cp_launches;
	d->r100_hidden_event_kind[slot] = kind;
	d->r100_hidden_event_surface[slot] = (uint8_t)surface;
	d->r100_hidden_event_value[slot] = value;
}

static bool r100_execute_paint_multi(AtiRage128ProbeDevice *d,
                                     const uint32_t *words, uint32_t size)
{
	const uint32_t rect_count = size / 6u;
	AtiR100PaintRect15 rects[17] = {};
	/* ATI's F.17 PAINT_MULTI coordinates are X-high/Y-low and dimensions are
	 * W-high/H-low, unlike the reached CNTL_PAINT corner pair. Limit this arm
	 * to the two complete live batches: accepting a generic opcode multiple
	 * would make the still-uncaptured size-eight family look supported. */
	if ((size != ATI_R100_CP_IB18_WORDS &&
	     size != ATI_R100_CP_IB102_WORDS) ||
	    d->r100_rbbm_guicntl != 1u || d->r100_dp_dst_endian != 1u ||
	    d->r100_dp_src_endian != 1u || d->r100_paint_multi15 == NULL) {
		d->r100_cp_last_fail = 13u;
		return false;
	}
	/* Validate the entire batch before exposing it to the sink. A bad trailing
	 * edge rectangle must not leave a convincing but incomplete desktop frame. */
	for (uint32_t i = 0; i < rect_count; ++i) {
		const uint32_t *packet = words + i * 6u;
		if (packet[0] != 0xc0049a00u || packet[1] != 0x52f033d2u ||
		    packet[2] != 0x05200020u || packet[3] != 0u) {
			d->r100_cp_last_fail = 13u;
			return false;
		}
		rects[i].x = (uint16_t)(packet[4] >> 16);
		rects[i].y = (uint16_t)packet[4];
		rects[i].width = (uint16_t)(packet[5] >> 16);
		rects[i].height = (uint16_t)packet[5];
		if (rects[i].width == 0u || rects[i].height == 0u ||
		    (uint32_t)rects[i].x + rects[i].width > 640u ||
		    (uint32_t)rects[i].y + rects[i].height > 480u) {
			d->r100_cp_last_fail = 13u;
			return false;
		}
	}
	/* One batch callback is the atomicity boundary. A per-rectangle callback
	 * could reject halfway through and permanently expose only half the frame. */
	if (!d->r100_paint_multi15(d->r100_paint_multi15_opaque,
	        0x00008000u, 1280u, 0u, rects, rect_count)) {
		d->r100_cp_last_fail = 13u;
		return false;
	}
	d->r100_cp_last_header = words[0];
	d->r100_cp_last_reg = 0x146cu;
	d->r100_cp_last_value = words[1];
	d->r100_cp_last_fail = 0u;
	return true;
}

static bool r100_execute_paint_multi32(AtiRage128ProbeDevice *d,
                                       const uint32_t *words, uint32_t size)
{
	const uint32_t rect_count = size / 6u;
	AtiR100PaintRect32 rects[17] = {};
	/* Round 117 proved these are distinct state-2 ARGB8888 batches, not an
	 * endian variant of the ARGB1555 family. Keep a separate callback so this
	 * exact black clear cannot generalize either format's color semantics. */
	if ((size != ATI_R100_CP_IB18_WORDS &&
	     size != ATI_R100_CP_IB102_WORDS) ||
	    d->r100_rbbm_guicntl != 2u || d->r100_dp_src_endian != 2u ||
	    d->r100_dp_dst_endian != 2u || d->r100_paint_multi32 == NULL) {
		d->r100_cp_last_fail = 16u;
		return false;
	}
	/* Validate every record before crossing the one batch boundary. A malformed
	 * trailing edge must not leave a plausible partial desktop clear. */
	for (uint32_t i = 0; i < rect_count; ++i) {
		const uint32_t *packet = words + i * 6u;
		if (packet[0] != 0xc0049a00u || packet[1] != 0x52f036d2u ||
		    packet[2] != 0x0a200020u || packet[3] != 0u) {
			d->r100_cp_last_fail = 16u;
			return false;
		}
		rects[i].x = (uint16_t)(packet[4] >> 16);
		rects[i].y = (uint16_t)packet[4];
		rects[i].width = (uint16_t)(packet[5] >> 16);
		rects[i].height = (uint16_t)packet[5];
		if (rects[i].width == 0u || rects[i].height == 0u ||
		    (uint32_t)rects[i].x + rects[i].width > 640u ||
		    (uint32_t)rects[i].y + rects[i].height > 480u) {
			d->r100_cp_last_fail = 16u;
			return false;
		}
	}
	if (!d->r100_paint_multi32(d->r100_paint_multi32_opaque,
	        0x00008000u, 2560u, 0u, rects, rect_count)) {
		d->r100_cp_last_fail = 16u;
		return false;
	}
	d->r100_cp_last_header = words[0];
	d->r100_cp_last_reg = 0x146cu;
	d->r100_cp_last_value = words[1];
	d->r100_cp_last_fail = 0u;
	return true;
}

static bool r100_execute_bulk_hostdata(AtiRage128ProbeDevice *d,
                                       const uint32_t *words, uint32_t size)
{
	const uint32_t gui = words[1];
	const uint32_t packed_dst = words[2];
	const uint32_t clip_left = words[3] & 0xffffu;
	const uint32_t clip_top = words[3] >> 16;
	const uint32_t clip_right = words[4] & 0xffffu;
	const uint32_t clip_bottom = words[4] >> 16;
	const uint32_t dst_x = words[7] & 0xffffu;
	const uint32_t dst_y = words[7] >> 16;
	const uint32_t width = words[8] & 0xffffu;
	const uint32_t height = words[8] >> 16;
	const uint32_t chunk_words = words[9];
	uint32_t pitch = 0;
	uint32_t visible_width = 0;
	uint8_t bytes_per_pixel = 0;
	uint8_t required_swap = 0;

	/* ATI's scanline helper pads each submitted row to a dword boundary and
	 * relies on destination clipping to discard that padding. Flattening these
	 * words into the 640-pixel pitch shears every following row, which is the
	 * corruption this separate bulk path exists to prevent. The two format/pitch
	 * pairs and padding widths below are the complete families measured in the
	 * R100 NDRV, not a general opcode-94 implementation. */
	if (gui == 0x53cc33fau && packed_dst == 0x05200020u) {
		pitch = 1280u;
		bytes_per_pixel = 2u;
		required_swap = 1u;
	} else if (gui == 0x53cc36fau && packed_dst == 0x0a200020u) {
		pitch = 2560u;
		bytes_per_pixel = 4u;
		required_swap = 2u;
	} else {
		d->r100_bulk_hostdata_rejected++;
		d->r100_cp_last_fail = 11u;
		return false;
	}
	const uint64_t expected_words =
	    (uint64_t)width * height * bytes_per_pixel / 4u;
	visible_width = clip_right >= dst_x ? clip_right - dst_x : 0u;
	/* The NDRV moves and resizes these scanlines; coordinates are packet data,
	 * not an opcode signature. The old measured-rectangle allowlist therefore
	 * dropped valid Finder repaints as soon as a window moved. Keep this bounded
	 * to the two measured formats and the visible 640x480 surface, and validate
	 * the complete payload/clip/endian contract before the atomic host sink runs. */
	if (width == 0u || height == 0u ||
	    (uint64_t)width * bytes_per_pixel % 4u != 0u ||
	    chunk_words != size - 10u || chunk_words != expected_words ||
	    clip_left != dst_x || visible_width == 0u || visible_width > width ||
	    clip_top != 0u || clip_bottom != 480u ||
	    dst_x >= 640u || dst_y >= 480u || dst_y + height > clip_bottom ||
	    clip_right > 640u || clip_bottom > 480u ||
	    d->r100_rbbm_guicntl != required_swap ||
	    d->r100_dp_src_endian != required_swap ||
	    d->r100_dp_dst_endian != required_swap ||
	    d->r100_bulk_hostdata == NULL ||
	    !d->r100_bulk_hostdata(d->r100_bulk_hostdata_opaque,
	        0x00008000u, pitch, (uint16_t)dst_x, (uint16_t)dst_y,
	        (uint16_t)width, (uint16_t)height, (uint16_t)clip_left,
	        (uint16_t)clip_top, (uint16_t)clip_right, (uint16_t)clip_bottom,
	        bytes_per_pixel, words + 10u, chunk_words, required_swap,
	        required_swap)) {
		d->r100_bulk_hostdata_rejected++;
		d->r100_cp_last_fail = 11u;
		return false;
	}
	d->r100_bulk_hostdata_completed++;
	d->r100_cp_last_reg = 0x16ccu;
	d->r100_cp_last_value = chunk_words;
	d->r100_cp_last_fail = 0u;
	return true;
}

struct R100LastFail12Capture {
	bool initialized;
	bool enabled;
	bool valid;
	uint64_t matches;
	uint64_t sequence;
	uint64_t hash;
	uint32_t size;
	uint32_t guicntl;
	uint32_t src_endian;
	uint32_t dst_endian;
	uint32_t words[ATI_R100_CP_OVERSIZE_MAX_WORDS];
};

static R100LastFail12Capture r100_lastfail12_capture = {};

static void r100_lastfail12_report(void)
{
	const R100LastFail12Capture *capture = &r100_lastfail12_capture;
	fprintf(stderr,
	        "[R100-LASTFAIL12] SUMMARY matches=%llu valid=%u seq=%llu size=%u "
	        "gui=%08x src-endian=%08x dst-endian=%08x hash=%016llx\n",
	        (unsigned long long)capture->matches, capture->valid ? 1u : 0u,
	        (unsigned long long)capture->sequence, capture->size,
	        capture->guicntl, capture->src_endian, capture->dst_endian,
	        (unsigned long long)capture->hash);
	if (!capture->valid)
		return;
	fprintf(stderr, "[R100-LASTFAIL12] WORDS seq=%llu size=%u words=[",
	        (unsigned long long)capture->sequence, capture->size);
	for (uint32_t i = 0; i < capture->size; ++i)
		fprintf(stderr, "%s%08x", i ? "," : "", capture->words[i]);
	fprintf(stderr, "]\n");
}

static void r100_lastfail12_init(void)
{
	R100LastFail12Capture *capture = &r100_lastfail12_capture;
	if (capture->initialized)
		return;
	capture->initialized = true;
	const char *gate = getenv("NS_R100_LASTFAIL12_CAPTURE");
	capture->enabled = gate != NULL && gate[0] != '\0' &&
	    !(gate[0] == '0' && gate[1] == '\0');
	if (!capture->enabled)
		return;
	/* A rolling slot is intentional: the terminal class-12 packet, not an early
	 * familiar 522-word tail, is the discriminator. Announce the observer before
	 * any match so zero candidates cannot be mistaken for a probe that never ran. */
	fprintf(stderr,
	        "[R100-LASTFAIL12] ARMED header=c2069400 rolling=last "
	        "max-words=%u diagnostic-only=1\n",
	        ATI_R100_CP_OVERSIZE_MAX_WORDS);
	atexit(r100_lastfail12_report);
}

static void r100_lastfail12_record(AtiRage128ProbeDevice *d,
                                   const uint32_t *words, uint32_t size)
{
	R100LastFail12Capture *capture = &r100_lastfail12_capture;
	if (!capture->enabled || words == NULL || size < 3u ||
	    size > ATI_R100_CP_OVERSIZE_MAX_WORDS || words[2] != 0xc2069400u)
		return;
	uint64_t hash = 14695981039346656037ull;
	for (uint32_t i = 0; i < size; ++i) {
		hash ^= words[i];
		hash *= 1099511628211ull;
	}
	capture->matches++;
	capture->valid = true;
	capture->sequence = d->r100_cp_launches;
	capture->hash = hash;
	capture->size = size;
	capture->guicntl = d->r100_rbbm_guicntl;
	capture->src_endian = d->r100_dp_src_endian;
	capture->dst_endian = d->r100_dp_dst_endian;
	memcpy(capture->words, words, size * sizeof(words[0]));
}

static bool r100_decode_hidden_surface(uint32_t packed, unsigned *surface,
                                       uint32_t *offset)
{
	const uint32_t first = 0x02207e44u;
	if (packed < first)
		return false;
	const uint32_t delta = packed - first;
	if ((delta & 0x3fu) != 0u || delta / 0x40u >= 4u)
		return false;
	/* R100 packs pitch in 64-byte units and offset in 1 KiB units. Rage6ag's
	 * four observed 128x128 staging allocations are consequently 64 KiB apart;
	 * decode only that bounded run so a nearby VRAM address is not authorized. */
	*surface = delta / 0x40u;
	*offset = 0x01f91000u + *surface * 0x00010000u;
	return true;
}

static bool r100_execute_hidden_hostdata(AtiRage128ProbeDevice *d,
                                         const uint32_t *words, uint32_t size)
{
	const uint32_t dst_x = words[7] & 0xffffu;
	const uint32_t dst_y = words[7] >> 16;
	const uint32_t width = words[8] & 0xffffu;
	const uint32_t height = words[8] >> 16;
	const bool band = size == 3978u && words[2] == 0xcf869400u &&
	    (dst_y == 0u || dst_y == 31u || dst_y == 62u || dst_y == 93u) &&
	    width == 128u && height == 31u && words[9] == 3968u;
	const bool short_band = size == 2826u && words[2] == 0xcb069400u &&
	    dst_y == 0u && width == 128u && height == 22u && words[9] == 2816u;
	bool compact13_payload = size == 1674u;
	if (compact13_payload) {
		for (uint32_t i = 10u; i < size; ++i)
			compact13_payload = compact13_payload && words[i] == 0x9c636300u;
	}
	/* The terminal 1,674-word capture closes exactly: Packet3 count 0x686 is
	 * seven HOSTDATA controls plus 1,664 pixels, and folding 1,664 copies of
	 * 9c636300 reproduces the measured 78acde433ff40304 hash. Keep the otherwise
	 * inactive setup residue exact as well; one complete capture licenses this
	 * packet, not a generic 13-row or uniform-fill rule. */
	const bool compact13 = size == 1674u && words[2] == 0xc6869400u &&
	    words[5] == 0x015d00f2u && words[6] == 0u && dst_y == 0u &&
	    width == 128u && height == 13u && words[9] == 1664u &&
	    compact13_payload;
	/* DP_GUI_MASTER_CNTL 0x53cc36f2 selects a color source and leaves destination
	 * clipping disabled. Rage 128's SETUP_BODY contract therefore makes words 5/6
	 * inactive for these color uploads; Rage6ag reuses those slots, and live
	 * stalls have retained unrelated coordinates or the next command there. Do
	 * not gate completion on stale residue, but keep every operative field and
	 * shape exact below. */
	const bool tail = size == 522u && words[2] == 0xc2069400u &&
	    dst_y == 124u &&
	    width == 128u && height == 4u && words[9] == 512u;
	unsigned surface = 0u;
	uint32_t dst_offset = 0u;
	const bool known_surface =
	    r100_decode_hidden_surface(words[4], &surface, &dst_offset);
	const bool primary_shape = surface == 0u &&
	    (band || short_band || compact13 || tail);
	const bool alternate_band = surface == 1u && band;
	const bool alternate_tail = surface == 1u && tail;
	const bool third_band = surface == 2u && band;
	const bool third_tail = surface == 2u && tail;
	const bool fourth_band = surface == 3u && band;
	const bool fourth_tail = surface == 3u && tail;
	const bool exact_candidate =
	    known_surface &&
	    (primary_shape || alternate_band || alternate_tail ||
	     third_band || third_tail || fourth_band || fourth_tail) &&
	    words[0] == 0x000005cbu && words[1] == 2u &&
	    words[3] == 0x53cc36f2u && dst_x == 0u;
	const unsigned producer_family = band ? dst_y / 31u
	    : short_band ? 4u : compact13 ? 6u : 5u;
	/* Round 106 proved this is one Type-0 RBBM_GUICNTL=2 write followed by an
	 * unclipped compact HOSTDATA packet. Later captures add exact 22-row and
	 * four-row shapes. Close-time evidence adds the same four 31-row bands on the
	 * second through fourth measured surfaces; all tails ignore only the two setup
	 * slots that this color-source, unclipped GUI control makes inactive.
	 * Short-band and compact forms remain primary-only.
	 * This shape/address matrix avoids a
	 * generic hidden-destination wildcard. Validate a whole measured composite
	 * before committing pixels or the latch; applying only its prefix would strand
	 * the modeled engine in a false partial state. */
	if (!exact_candidate) {
		r100_lastfail12_record(d, words, size);
		d->r100_bulk_hostdata_rejected++;
		d->r100_cp_last_fail = 12u;
		return false;
	}
	/* This counter must fire even when the sink rejects: otherwise a silent
	 * observer would look identical to a run with no hidden producer packets. */
	d->r100_hidden_producer_candidates[surface]++;
	r100_record_hidden_event(d, 1u, surface, (uint8_t)producer_family);
	if (d->r100_dp_src_endian != 2u || d->r100_dp_dst_endian != 2u ||
	    d->r100_bulk_hostdata == NULL ||
	    !d->r100_bulk_hostdata(d->r100_bulk_hostdata_opaque,
	        dst_offset, 512u, 0u, (uint16_t)dst_y, 128u, (uint16_t)height,
	        0u, (uint16_t)dst_y, 128u, (uint16_t)(dst_y + height),
	        4u, words + 10u, words[9], 2u, 2u)) {
		r100_lastfail12_record(d, words, size);
		d->r100_hidden_producer_rejected[surface]++;
		r100_record_hidden_event(d, 3u, surface, (uint8_t)producer_family);
		d->r100_bulk_hostdata_rejected++;
		d->r100_cp_last_fail = 12u;
		return false;
	}
	d->r100_hidden_producer_completed[surface]++;
	d->r100_hidden_producer_last_seq[surface] = d->r100_cp_launches;
	if (band) {
		const unsigned band_index = dst_y / 31u;
		d->r100_hidden_producer_band_coverage[surface] |=
		    (uint8_t)(1u << band_index);
		d->r100_hidden_producer_band_last_seq[surface][band_index] =
		    d->r100_cp_launches;
	}
	r100_record_hidden_event(d, 2u, surface, (uint8_t)producer_family);
	d->r100_rbbm_guicntl = 2u;
	d->r100_bulk_hostdata_completed++;
	d->r100_cp_last_header = words[2];
	d->r100_cp_last_reg = 0x172cu;
	d->r100_cp_last_value = 2u;
	d->r100_cp_last_fail = 0u;
	return true;
}

static bool r100_execute_hidden_copy_multi20(AtiRage128ProbeDevice *d,
                                              const uint32_t *words)
{
	struct Band {
		uint16_t src_y, dst_y, height, start_x, last_width;
	};
	static const Band measured[] = {
		{ 24u,  24u,   2u, 3u, 75u },
		{ 26u,  26u, 102u, 3u, 76u },
		{  0u, 128u, 128u, 3u, 76u },
		{  0u, 256u, 128u, 3u, 76u },
		{  0u, 384u,  54u, 3u, 76u },
		{ 54u, 438u,   1u, 5u, 76u }
	};
	const Band *band = NULL;
	unsigned consumer_family = 6u;
	unsigned decoded_surface = 0u;
	uint32_t source_offset = 0u;
	const bool known_surface = r100_decode_hidden_surface(
	    words[2], &decoded_surface, &source_offset);
	const int surface = known_surface ? (int)decoded_surface : -1;
	const uint16_t first_src_x = (uint16_t)(words[4] >> 16);
	const uint16_t first_src_y = (uint16_t)words[4];
	const uint16_t first_dst_x = (uint16_t)(words[5] >> 16);
	const uint16_t first_dst_y = (uint16_t)words[5];
	const uint16_t first_height = (uint16_t)words[6];
	const uint16_t last_width = (uint16_t)(words[18] >> 16);
	bool structural_valid = first_src_x == first_dst_x && first_src_x < 128u &&
	    first_height != 0u &&
	    (uint32_t)first_src_y + first_height <= 128u &&
	    (uint32_t)first_dst_y + first_height <= 480u &&
	    last_width != 0u && 512u + last_width <= 640u;
	for (unsigned i = 0; i < 5u; ++i) {
		const uint16_t src_x = (uint16_t)(words[4u + i * 3u] >> 16);
		const uint16_t src_y = (uint16_t)words[4u + i * 3u];
		const uint16_t dst_x = (uint16_t)(words[5u + i * 3u] >> 16);
		const uint16_t dst_y = (uint16_t)words[5u + i * 3u];
		const uint16_t width = (uint16_t)(words[6u + i * 3u] >> 16);
		const uint16_t height = (uint16_t)words[6u + i * 3u];
		const uint16_t expected_src_x = i == 0u ? first_src_x : 0u;
		const uint16_t expected_dst_x = i == 0u
		    ? first_src_x : (uint16_t)(i * 128u);
		const uint16_t expected_width = i == 0u
		    ? (uint16_t)(128u - first_src_x)
		    : (i == 4u ? last_width : 128u);
		structural_valid = structural_valid && src_x == expected_src_x &&
		    src_y == first_src_y && dst_x == expected_dst_x &&
		    dst_y == first_dst_y && width == expected_width &&
		    height == first_height;
	}
	/* Snapshot producer state at entry without affecting authorization. These
	 * observations establish ordering only; they do not prove pixel causation. */
	if (surface >= 0) {
		d->r100_hidden_consumer20_entries[surface]++;
		d->r100_hidden_consumer20_last_entry_seq[surface] =
		    d->r100_cp_launches;
		d->r100_hidden_consumer20_coverage_snapshot[surface] =
		    d->r100_hidden_producer_band_coverage[surface];
		r100_record_hidden_event(d, 4u, (unsigned)surface, 0xffu);
	}
	/* Round 132 captured all 12 close-time submissions: six complete bodies,
	 * each repeated twice with no catalog overflow. Match their compact band
	 * tuple rather than accepting generic BITBLT_MULTI; this prevents a future
	 * packet with different clipping or direction state from inheriting support. */
	for (unsigned candidate = 0;
	     candidate < sizeof(measured) / sizeof(measured[0]); ++candidate) {
		bool exact = true;
		for (unsigned i = 0; i < 5u; ++i) {
			const uint16_t src_x = (uint16_t)(words[4u + i * 3u] >> 16);
			const uint16_t src_y = (uint16_t)words[4u + i * 3u];
			const uint16_t dst_x = (uint16_t)(words[5u + i * 3u] >> 16);
			const uint16_t dst_y = (uint16_t)words[5u + i * 3u];
			const uint16_t width = (uint16_t)(words[6u + i * 3u] >> 16);
			const uint16_t height = (uint16_t)words[6u + i * 3u];
			const uint16_t expected_src_x = i == 0u ? measured[candidate].start_x : 0u;
			const uint16_t expected_dst_x = i == 0u
			    ? measured[candidate].start_x : (uint16_t)(i * 128u);
			const uint16_t expected_width = i == 0u
			    ? (uint16_t)(128u - measured[candidate].start_x)
			    : (i == 4u ? measured[candidate].last_width : 128u);
			exact = exact && src_x == expected_src_x &&
			    src_y == measured[candidate].src_y &&
			    dst_x == expected_dst_x && dst_y == measured[candidate].dst_y &&
			    width == expected_width && height == measured[candidate].height;
		}
		if (exact) {
			band = &measured[candidate];
			consumer_family = candidate;
			break;
		}
	}
	uint16_t reasons = 0u;
	if (words[0] != 0xc0119b00u) reasons |= ATI_R100_SIZE20_REASON_HEADER;
	if (words[1] != 0x52cc36f3u) reasons |= ATI_R100_SIZE20_REASON_CONTROL;
	if (!known_surface) reasons |= ATI_R100_SIZE20_REASON_SURFACE;
	if (known_surface && decoded_surface >= 2u)
		reasons |= ATI_R100_SIZE20_REASON_SURFACE_RANGE;
	if (words[3] != 0x0a200020u) reasons |= ATI_R100_SIZE20_REASON_STATE;
	if (words[19] != 0x80000000u) reasons |= ATI_R100_SIZE20_REASON_TRAILER;
	if (d->r100_rbbm_guicntl != 0u && d->r100_rbbm_guicntl != 2u)
		reasons |= ATI_R100_SIZE20_REASON_GUI;
	if (d->r100_dp_src_endian != 2u)
		reasons |= ATI_R100_SIZE20_REASON_SRC_ENDIAN;
	if (d->r100_dp_dst_endian != 2u)
		reasons |= ATI_R100_SIZE20_REASON_DST_ENDIAN;
	if (!structural_valid) reasons |= ATI_R100_SIZE20_REASON_STRUCTURE;
	if (band == NULL) reasons |= ATI_R100_SIZE20_REASON_CATALOG;
	if (d->r100_hidden_copy32 == NULL)
		reasons |= ATI_R100_SIZE20_REASON_NO_SINK;
	AtiR100Size20Event event = {};
	event.tick = d->vblank_ticks;
	event.seq = d->r100_cp_launches;
	event.header = words[0];
	event.control = words[1];
	event.descriptor = words[2];
	event.state = words[3];
	event.trailer = words[19];
	event.guicntl = (uint8_t)d->r100_rbbm_guicntl;
	event.src_endian = (uint8_t)d->r100_dp_src_endian;
	event.dst_endian = (uint8_t)d->r100_dp_dst_endian;
	event.structural_valid = structural_valid ? 1u : 0u;
	event.catalog_match = band != NULL ? 1u : 0u;
	event.src_y = first_src_y;
	event.src_height = first_height;
	if (structural_valid) {
		event.dst_x = first_src_x;
		event.dst_y = first_dst_y;
		event.dst_width = (uint16_t)(512u + last_width - first_src_x);
		event.dst_height = first_height;
		/* Match the visible-writer probe's fixed artifact boxes. This overlap is
		 * chronology evidence only and never affects clipping or execution. */
		const uint32_t right = event.dst_x + event.dst_width;
		const uint32_t bottom = event.dst_y + event.dst_height;
		if (event.dst_x < 367u && right > 335u && event.dst_y < 113u && bottom > 68u)
			event.box_overlap |= 1u;
		if (event.dst_x < 359u && right > 333u && event.dst_y < 230u && bottom > 169u)
			event.box_overlap |= 2u;
	}
	auto record_event = [&]() {
		if (!d->r100_cp_fence_timeline_enabled)
			return;
		const uint64_t total = d->r100_size20_event_total++;
		d->r100_size20_events[total % ATI_R100_SIZE20_TIMELINE_SLOTS] = event;
		if (event.decision == 1u) {
			const uint64_t rejected = d->r100_size20_reject_total++;
			d->r100_size20_rejects[
			    rejected % ATI_R100_SIZE20_TIMELINE_SLOTS] = event;
		}
	};
	if (reasons != 0u) {
		d->r100_cp_last_fail = 17u;
		event.decision = 1u;
		event.fail = 17u;
		event.reasons = reasons;
		record_event();
		return false;
	}
	/* Corrected box hashes place GUI0 in this exact six-family restore path.
	 * This does not license generic GUI0 BITBLT_MULTI traffic: opcode, controls,
	 * surface, endian tuple, trailing NOP, and every rectangle remain exact. */
	/* Keep this local even though the grammar above also checks the address: the
	 * completion index must never depend on a distant invariant after edits. */
	if (surface < 0 || surface >= 2) {
		d->r100_cp_last_fail = 17u;
		return false;
	}
	d->r100_hidden_consumer20_shape_valid[surface]++;
	r100_record_hidden_event(d, 5u, (unsigned)surface,
	                         (uint8_t)consumer_family);
	/* The complete grammar is validated before the first callback. The bound
	 * production sink has deterministic fixed-aperture checks, so subsequent
	 * records cannot fail after an earlier record has exposed a partial band. */
	/* The NDRV alternates between two measured 128x128 staging allocations.
	 * Packed source 0x7e44 maps to +0x1f91000 and 0x7e84 to +0x1fa1000;
	 * keeping that exact pair prevents a packed-address wildcard from exposing
	 * unrelated VRAM while allowing either legitimate backing buffer. */
	for (unsigned i = 0; i < 5u; ++i) {
		const uint16_t src_x = (uint16_t)(words[4u + i * 3u] >> 16);
		const uint16_t src_y = (uint16_t)words[4u + i * 3u];
		const uint16_t dst_x = (uint16_t)(words[5u + i * 3u] >> 16);
		const uint16_t dst_y = (uint16_t)words[5u + i * 3u];
		const uint16_t width = (uint16_t)(words[6u + i * 3u] >> 16);
		const uint16_t height = (uint16_t)words[6u + i * 3u];
		if (!d->r100_hidden_copy32(d->r100_hidden_copy32_opaque,
		        source_offset, 512u, 0x00008000u, 2560u,
		        src_x, src_y, dst_x, dst_y, width, height, 2u, 2u)) {
			d->r100_cp_last_fail = 17u;
			event.decision = 1u;
			event.fail = 17u;
			event.reasons = ATI_R100_SIZE20_REASON_SINK_FALSE;
			record_event();
			return false;
		}
	}
	d->r100_hidden_consumer20_completed[surface]++;
	r100_record_hidden_event(d, 6u, (unsigned)surface,
	                         (uint8_t)consumer_family);
	d->r100_cp_last_header = words[0];
	d->r100_cp_last_reg = 0x146cu;
	d->r100_cp_last_value = words[1];
	d->r100_cp_last_fail = 0u;
	event.decision = 2u;
	event.fail = 0u;
	event.reasons = 0u;
	record_event();
	return true;
}

static void r100_record_copy8_event(AtiRage128ProbeDevice *d,
                                    uint8_t decision, uint8_t fail,
                                    uint16_t reasons,
                                    uint32_t surface,
                                    uint32_t src_x, uint32_t src_y,
                                    uint32_t dst_x, uint32_t dst_y,
                                    uint32_t width, uint32_t height)
{
	/* r100_cp_launches is shared with APP telemetry. Store only the final
	 * dispatch result: an attempt event before the sink would falsely imply a
	 * rejection if the process exited between the two observations. */
	const unsigned slot = (unsigned)(d->r100_copy8_event_total % 64u);
	AtiR100Copy8Event *event = &d->r100_copy8_events[slot];
	event->tick = d->vblank_ticks;
	event->seq = d->r100_cp_launches;
	event->surface = surface;
	event->src_x = (uint16_t)src_x;
	event->src_y = (uint16_t)src_y;
	event->dst_x = (uint16_t)dst_x;
	event->dst_y = (uint16_t)dst_y;
	event->width = (uint16_t)width;
	event->height = (uint16_t)height;
	event->decision = decision;
	event->guicntl = (uint8_t)d->r100_rbbm_guicntl;
	event->src_endian = (uint8_t)d->r100_dp_src_endian;
	event->dst_endian = (uint8_t)d->r100_dp_dst_endian;
	event->fail = fail;
	event->reasons = reasons;
	d->r100_copy8_event_total++;
	if (d->r100_cp_fence_timeline_enabled) {
		const uint64_t total = d->r100_copy8_decision_total++;
		d->r100_copy8_decisions[
		    total % ATI_R100_DECISION_TIMELINE_SLOTS] = *event;
		if (decision == 1u) {
			const uint64_t rejected = d->r100_copy8_reject_total++;
			d->r100_copy8_rejects[
			    rejected % ATI_R100_DECISION_TIMELINE_SLOTS] = *event;
		}
	}
}

static void r100_record_triplet_event(AtiRage128ProbeDevice *d, uint8_t kind,
                                      uint32_t descriptor, uint8_t decision,
                                      uint8_t fail, uint16_t dst_x,
                                      uint16_t dst_y, uint16_t width,
                                      uint16_t height)
{
	if (!d->r100_cp_fence_timeline_enabled)
		return;
	AtiR100TripletFamily *family = NULL;
	for (unsigned i = 0; i < ATI_R100_TRIPLET_FAMILY_SLOTS; ++i) {
		if (d->r100_triplet_families[i].valid &&
		    d->r100_triplet_families[i].descriptor == descriptor) {
			family = &d->r100_triplet_families[i];
			break;
		}
		if (!d->r100_triplet_families[i].valid && family == NULL)
			family = &d->r100_triplet_families[i];
	}
	uint8_t observed_stages = kind;
	uint8_t accepted_stages = decision == 2u ? kind : 0u;
	if (family == NULL) {
		/* Event retention is independent of aggregation. Losing a family slot may
		 * reduce accumulated stage context, but must never erase the packet itself. */
		d->r100_triplet_family_overflow++;
	} else if (!family->valid) {
		family->valid = true;
		family->descriptor = descriptor;
	}
	if (family != NULL) {
		family->observed_stages |= kind;
		if (decision == 2u)
			family->accepted_stages |= kind;
		observed_stages = family->observed_stages;
		accepted_stages = family->accepted_stages;
	}
	const uint64_t total = d->r100_triplet_event_total++;
	AtiR100TripletEvent *event = &d->r100_triplet_events[
	    total % ATI_R100_DECISION_TIMELINE_SLOTS];
	event->tick = d->vblank_ticks;
	event->seq = d->r100_cp_launches;
	event->descriptor = descriptor;
	event->kind = kind;
	event->decision = decision;
	event->fail = fail;
	event->observed_stages = observed_stages;
	event->accepted_stages = accepted_stages;
	event->dst_x = dst_x;
	event->dst_y = dst_y;
	event->width = width;
	event->height = height;
}

static bool r100_execute_ib(AtiRage128ProbeDevice *d)
{
	Pm4GartLaunchCacheScope gart_cache_scope(d);
	d->r100_cp_reject_tail = 0u;
	d->r100_cp_packet_hash = 0u;
	r100_lastfail12_init();
	/* The second keyed surface first appeared only as a 16-word reject prefix.
	 * Capture its complete, already-fetched IB before any decoder arm can consume
	 * it: otherwise queue-page reuse can make missing payload words look like
	 * zeroes and invite a guessed MONO/HOSTDATA contract. This observer is
	 * deliberately process-local and diagnostic-only; it authors no latch, pixel,
	 * completion, or packet acceptance. */
	struct R100Keyed7de4Capture {
		bool initialized;
		bool enabled;
		uint64_t candidates;
		uint64_t emitted;
		uint64_t dropped;
		uint64_t size38;
		uint64_t size40;
	};
	static R100Keyed7de4Capture keyed_capture = {};
	static const unsigned keyed_capture_limit = 16u;
	if (!keyed_capture.initialized) {
		keyed_capture.initialized = true;
		const char *gate = getenv("NS_R100_KEYED_7DE4_CAPTURE");
		keyed_capture.enabled = gate != NULL && gate[0] != '\0' &&
		    !(gate[0] == '0' && gate[1] == '\0');
		if (keyed_capture.enabled) {
			fprintf(stderr,
			        "[R100-KEYED-7DE4] ARMED sizes=38,40 opcode=c0209400 "
			        "descriptor=00a07de4 limit=%u diagnostic-only=1\n",
			        keyed_capture_limit);
			atexit([]() {
				fprintf(stderr,
				        "[R100-KEYED-7DE4] SUMMARY candidates=%llu emitted=%llu "
				        "dropped=%llu size38=%llu size40=%llu\n",
				        (unsigned long long)keyed_capture.candidates,
				        (unsigned long long)keyed_capture.emitted,
				        (unsigned long long)keyed_capture.dropped,
				        (unsigned long long)keyed_capture.size38,
				        (unsigned long long)keyed_capture.size40);
			});
		}
	}
	/* The 32-word primary-CSQ trace ends before the later equal-size launch in
	 * the live sequence, while aggregate failures cannot say whether GART
	 * translation failed or a different page was reused. Keep a bounded launch
	 * ledger with only the prefix needed to distinguish those cases. */
	uint32_t trace_slot = ATI_R100_CP_LAUNCH_TRACE_SLOTS;
	d->r100_cp_last_fail = 0;
	d->r100_cp_last_header = 0;
	d->r100_cp_last_cursor = 0;
	/* A prefix is trustworthy only after its complete IB fetch succeeds. This
	 * reset makes size, wrap, and partial-translation failures explicitly emit
	 * zero words rather than stale evidence from the preceding launch. */
	d->r100_cp_reject_prefix_count = 0u;
	if (d->r100_cp_launch_trace_count < ATI_R100_CP_LAUNCH_TRACE_SLOTS) {
		trace_slot = d->r100_cp_launch_trace_count++;
		d->r100_cp_launch_trace_seq[trace_slot] = d->r100_cp_launches;
		d->r100_cp_launch_trace_base[trace_slot] = d->r100_cp_ib_base;
		d->r100_cp_launch_trace_size[trace_slot] = d->r100_cp_ib_size;
	} else {
		d->r100_cp_launch_trace_dropped++;
	}
	/* More than 4096 words remains an absolute no-read boundary. In particular,
	 * do not even snapshot GART PTEs: a corrupt size must not turn telemetry into
	 * an arbitrary guest-memory walk. */
	if (d->r100_cp_ib_size == 0 ||
	    d->r100_cp_ib_size > ATI_R100_CP_OVERSIZE_MAX_WORDS) {
		d->r100_cp_last_fail = 1;
		return false;
	}
	/* Prove the final dword is representable before GART telemetry or reads.
	 * Otherwise a high base can wrap the enlarged capture window into low RAM. */
	const uint64_t last_ib_addr = (uint64_t)d->r100_cp_ib_base +
	    ((uint64_t)d->r100_cp_ib_size - 1u) * 4u;
	if (last_ib_addr > UINT32_MAX) {
		d->r100_cp_last_fail = 1;
		return false;
	}
	if (trace_slot < ATI_R100_CP_LAUNCH_TRACE_SLOTS)
		r100_snapshot_launch_gart(d, trace_slot);
	/* Capture moderately oversize buffers first. Only the exact HOSTDATA arms
	 * below may additionally execute; every other family remains fail reason 1. */
	if (d->r100_cp_ib_size > ATI_R100_CP_IB_CAPTURE_WORDS) {
		uint32_t bulk_words[ATI_R100_CP_OVERSIZE_MAX_WORDS] = {};
		uint32_t prefix[ATI_R100_CP_OVERSIZE_EDGE_WORDS] = {};
		uint32_t suffix[ATI_R100_CP_OVERSIZE_EDGE_WORDS] = {};
		uint8_t prefix_count = 0, suffix_count = 0;
		uint64_t hash = 14695981039346656037ull;
		bool fetched = true;
		for (uint32_t i = 0; i < d->r100_cp_ib_size; ++i) {
			uint32_t word = 0;
			if (!pm4_read_word(d, d->r100_cp_ib_base + i * 4u, &word)) {
				fetched = false;
				break;
			}
			bulk_words[i] = word;
			if (prefix_count < ATI_R100_CP_OVERSIZE_EDGE_WORDS)
				prefix[prefix_count++] = word;
			if (suffix_count < ATI_R100_CP_OVERSIZE_EDGE_WORDS)
				suffix[suffix_count++] = word;
			else {
				memmove(suffix, suffix + 1,
				        (ATI_R100_CP_OVERSIZE_EDGE_WORDS - 1u) * sizeof(word));
				suffix[ATI_R100_CP_OVERSIZE_EDGE_WORDS - 1u] = word;
			}
			/* FNV-style folding of logical dwords is host-independent and deterministic. */
			hash ^= word;
			hash *= 1099511628211ull;
			if (trace_slot < ATI_R100_CP_LAUNCH_TRACE_SLOTS) {
				if (i == 0) {
					d->r100_cp_launch_trace_first[trace_slot] = word;
					d->r100_cp_launch_trace_edges[trace_slot] |= 1u;
				}
				d->r100_cp_launch_trace_last[trace_slot] = word;
				d->r100_cp_launch_trace_edges[trace_slot] |= 2u;
				if (i < ATI_R100_CP_LAUNCH_PREFIX_WORDS) {
					d->r100_cp_launch_trace_prefix[trace_slot][i] = word;
					d->r100_cp_launch_trace_prefix_count[trace_slot] =
					    (uint8_t)(i + 1u);
				}
			}
		}
		if (trace_slot < ATI_R100_CP_LAUNCH_TRACE_SLOTS)
			d->r100_cp_launch_trace_fetch[trace_slot] = fetched ? 1u : 2u;
		if (fetched) {
			d->r100_cp_packet_hash = hash;
			d->r100_cp_reject_prefix_count = prefix_count;
			memcpy(d->r100_cp_reject_prefix, prefix,
			       prefix_count * sizeof(prefix[0]));
			d->r100_cp_reject_tail = bulk_words[d->r100_cp_ib_size - 1u];
		}
		d->r100_cp_last_header = prefix_count != 0 ? prefix[0] : 0u;
		r100_record_oversize(d, d->r100_cp_ib_size, d->r100_cp_ib_base,
		                     prefix, prefix_count, suffix, suffix_count,
		                     fetched ? hash : 0u, fetched);
		/* The generic oversize catalog can saturate before this late family is
		 * reached. Reuse the completed fetch's edges and hash in a dedicated
		 * evidence slot; this observer performs no reads and licenses no opcode. */
		if (fetched && d->r100_cp_ib_size == ATI_R100_CP_IB3910_WORDS)
			r100_record_ib3910_controls(d, bulk_words);
		if (fetched && d->r100_cp_ib_size == ATI_R100_CP_IB3910_WORDS &&
		    prefix_count == ATI_R100_CP_OVERSIZE_EDGE_WORDS &&
		    suffix_count == ATI_R100_CP_OVERSIZE_EDGE_WORDS &&
		    prefix[0] == 0xcf439400u) {
			d->r100_cp_ib3910_seen++;
			if (!d->r100_cp_ib3910_valid) {
				memcpy(d->r100_cp_ib3910_prefix, prefix,
				       sizeof(d->r100_cp_ib3910_prefix));
				memcpy(d->r100_cp_ib3910_suffix, suffix,
				       sizeof(d->r100_cp_ib3910_suffix));
				d->r100_cp_ib3910_hash = hash;
				d->r100_cp_ib3910_guicntl = d->r100_rbbm_guicntl;
				d->r100_cp_ib3910_src_endian = d->r100_dp_src_endian;
				d->r100_cp_ib3910_dst_endian = d->r100_dp_dst_endian;
				d->r100_cp_ib3910_valid = true;
			} else if (d->r100_cp_ib3910_hash != hash ||
			           memcmp(d->r100_cp_ib3910_prefix, prefix,
			                  sizeof(d->r100_cp_ib3910_prefix)) != 0 ||
			           memcmp(d->r100_cp_ib3910_suffix, suffix,
			                  sizeof(d->r100_cp_ib3910_suffix)) != 0) {
				d->r100_cp_ib3910_different++;
			}
		}
		/* This state-2 cursor upload is four words larger than the bounded stack
		 * capture, so validate it here against the already complete <=4096-word
		 * fetch. Widening the ordinary capture would weaken its diagnostic bound. */
		if (fetched && d->r100_cp_ib_size == 1036u &&
		    bulk_words[0] == 0x000005b3u &&
		    bulk_words[2] == 0xc4089400u) {
			static const uint32_t fixed[9] = {
				0x13cc36fau, 0x00a07fe8u, 0x00000000u,
				0x00200020u, 0x00000000u, 0x00000000u,
				0x00000000u, 0x00200020u, 0x00000400u
			};
			d->r100_cp_last_header = bulk_words[2];
			d->r100_cp_last_cursor = 2u;
			if (bulk_words[1] != 0x00ffffffu ||
			    memcmp(bulk_words + 3, fixed, sizeof(fixed)) != 0 ||
			    d->r100_rbbm_guicntl != 2u ||
			    d->r100_dp_dst_endian != 2u ||
			    d->r100_dp_src_endian != 2u ||
			    (d->r100_cursor32_stages & 1u) == 0u ||
			    d->r100_hostdata32 == NULL ||
			    !d->r100_hostdata32(d->r100_hostdata32_opaque,
			        0x01ffa000u, 128u, 0u, 0u, 32u, 32u,
			        bulk_words + 12, 1024u, 0x00ffffffu, 2u, 2u)) {
				d->r100_cp_last_fail = 7u;
				r100_record_triplet_event(
				    d, 2u, bulk_words[4], 1u, 7u, 0u, 0u, 0u, 0u);
				return false;
			}
			/* The colour plane becomes reusable only after its complete masked
			 * write; failed uploads cannot authorize copies of stale backing. */
			d->r100_cursor32_stages |= 2u;
			d->r100_cursor32_upload_accepted++;
			r100_record_triplet_event(
			    d, 2u, bulk_words[4], 2u, 0u, 0u, 0u, 0u, 0u);
			d->r100_cp_last_reg = 0x16ccu;
			d->r100_cp_last_value = bulk_words[1];
			d->r100_cp_last_fail = 0u;
			return true;
		}
		if (fetched && r100_is_bulk_hostdata(bulk_words, d->r100_cp_ib_size)) {
			d->r100_cp_last_header = bulk_words[0];
			return r100_execute_bulk_hostdata(d, bulk_words,
			                                  d->r100_cp_ib_size);
		}
		/* Round 118 captured the missing final word: this is one exact clipped
		 * 557x7 HOSTDATA packet followed by a Type-2 NOP, not a 3900th pixel.
		 * All 50 captures use y=66..409 in steps of seven. FG/BG vary, but ATI's
		 * color-source HOSTDATA does not consume them; ignore only those two words
		 * while keeping every framing/geometry word and the trailer exact. This is
		 * not a generic HOSTDATA-plus-NOP grammar. */
		if (fetched && d->r100_cp_ib_size == 3910u &&
		    bulk_words[0] == 0xcf439400u) {
			const uint32_t dst_x = bulk_words[7] & 0xffffu;
			const uint32_t dst_y = bulk_words[7] >> 16;
			const bool exact_y = dst_y >= 66u && dst_y <= 409u &&
			                     (dst_y - 66u) % 7u == 0u;
			d->r100_cp_last_header = bulk_words[0];
			if (bulk_words[1] != 0x53cc36fau ||
			    bulk_words[2] != 0x0a200020u ||
			    bulk_words[3] != 0x00000009u ||
			    bulk_words[4] != 0x01e00236u ||
			    dst_x != 9u || !exact_y ||
			    bulk_words[8] != 0x0007022du ||
			    bulk_words[9] != 0x00000f3bu ||
			    bulk_words[3909] != 0x80000000u ||
			    !r100_is_bulk_hostdata(bulk_words, 3909u)) {
				d->r100_bulk_hostdata_rejected++;
				d->r100_cp_last_fail = 11u;
				return false;
			}
			return r100_execute_bulk_hostdata(d, bulk_words, 3909u);
		}
		if (fetched &&
		    (d->r100_cp_ib_size == 3978u ||
		     d->r100_cp_ib_size == 2826u ||
		     d->r100_cp_ib_size == 1674u) &&
		    bulk_words[0] == 0x000005cbu && bulk_words[1] == 2u) {
			d->r100_cp_last_header = bulk_words[2];
			return r100_execute_hidden_hostdata(d, bulk_words,
			                                    d->r100_cp_ib_size);
		}
		d->r100_cp_last_fail = 1;
		return false;
	}
	uint32_t words[ATI_R100_CP_IB_CAPTURE_WORDS];
	uint64_t packet_hash = 14695981039346656037ull;
	for (uint32_t i = 0; i < d->r100_cp_ib_size; ++i) {
		if (!pm4_read_word(d, d->r100_cp_ib_base + i * 4u,
		                   &words[i])) {
			if (trace_slot < ATI_R100_CP_LAUNCH_TRACE_SLOTS)
				d->r100_cp_launch_trace_fetch[trace_slot] = 2u;
			d->r100_cp_last_fail = 2;
			return false;
		}
		packet_hash ^= words[i];
		packet_hash *= 1099511628211ull;
		if (trace_slot < ATI_R100_CP_LAUNCH_TRACE_SLOTS) {
			if (i == 0) {
				d->r100_cp_launch_trace_first[trace_slot] = words[i];
				d->r100_cp_launch_trace_edges[trace_slot] |= 1u;
			}
			d->r100_cp_launch_trace_last[trace_slot] = words[i];
			d->r100_cp_launch_trace_edges[trace_slot] |= 2u;
		}
		if (trace_slot < ATI_R100_CP_LAUNCH_TRACE_SLOTS &&
		    i < ATI_R100_CP_LAUNCH_PREFIX_WORDS) {
			d->r100_cp_launch_trace_prefix[trace_slot][i] = words[i];
			d->r100_cp_launch_trace_prefix_count[trace_slot] = (uint8_t)(i + 1u);
		}
	}
	d->r100_cp_packet_hash = packet_hash;
	d->r100_cp_reject_tail = words[d->r100_cp_ib_size - 1u];
	if (trace_slot < ATI_R100_CP_LAUNCH_TRACE_SLOTS)
		d->r100_cp_launch_trace_fetch[trace_slot] = 1u;
	d->r100_cp_reject_prefix_count =
	    d->r100_cp_ib_size < ATI_R100_CP_REJECT_PREFIX_WORDS
	        ? (uint8_t)d->r100_cp_ib_size
	        : ATI_R100_CP_REJECT_PREFIX_WORDS;
	memcpy(d->r100_cp_reject_prefix, words,
	       d->r100_cp_reject_prefix_count * sizeof(words[0]));
	if (keyed_capture.enabled) {
		const bool exact38 = d->r100_cp_ib_size == 38u &&
		    words[2] == 0xc0209400u && words[4] == 0x00a07de4u;
		const bool exact40 = d->r100_cp_ib_size == 40u &&
		    words[4] == 0xc0209400u && words[6] == 0x00a07de4u;
		if (exact38 || exact40) {
			keyed_capture.candidates++;
			if (exact38)
				keyed_capture.size38++;
			else
				keyed_capture.size40++;
			if (keyed_capture.emitted < keyed_capture_limit) {
				/* Fold logical dwords, not host bytes, so captures compare across
				 * endian hosts without silently changing the evidence identity. */
				uint64_t hash = 14695981039346656037ull;
				for (uint32_t i = 0; i < d->r100_cp_ib_size; ++i) {
					hash ^= words[i];
					hash *= 1099511628211ull;
				}
				fprintf(stderr,
				        "[R100-KEYED-7DE4] CAPTURE seq=%llu size=%u "
				        "gui=%08x src-endian=%08x dst-endian=%08x "
				        "hash=%016llx words=[",
				        (unsigned long long)d->r100_cp_launches,
				        d->r100_cp_ib_size, d->r100_rbbm_guicntl,
				        d->r100_dp_src_endian, d->r100_dp_dst_endian,
				        (unsigned long long)hash);
				for (uint32_t i = 0; i < d->r100_cp_ib_size; ++i)
					fprintf(stderr, "%s%08x", i ? "," : "", words[i]);
				fprintf(stderr, "]\n");
				keyed_capture.emitted++;
			} else {
				keyed_capture.dropped++;
			}
		}
	}
	/* The size-46 launch is the reached mono-mask candidate whose middle and
	 * tail disappear when its queue page is reused. Snapshot the first complete
	 * source-matched buffer, but do not treat capture as packet support. */
	if (!d->r100_cp_ib46_valid &&
	    d->r100_cp_ib_size == ATI_R100_CP_IB46_WORDS &&
	    words[2] == 0xc0289400u) {
		memcpy(d->r100_cp_ib46, words, sizeof(d->r100_cp_ib46));
		d->r100_cp_ib46_count = ATI_R100_CP_IB46_WORDS;
		d->r100_cp_ib46_valid = true;
	}
	if (d->r100_cp_ib_size == ATI_R100_CP_IB42_WORDS &&
	    words[0] == 0xc0289400u) {
		d->r100_cp_ib42_seen++;
		if (!d->r100_cp_ib42_valid) {
			memcpy(d->r100_cp_ib42, words, sizeof(d->r100_cp_ib42));
			d->r100_cp_ib42_count = ATI_R100_CP_IB42_WORDS;
			d->r100_cp_ib42_valid = true;
		} else if (memcmp(d->r100_cp_ib42, words,
		                  sizeof(d->r100_cp_ib42)) != 0) {
			d->r100_cp_ib42_different++;
		}
	}
	if (d->r100_cp_ib_size == ATI_R100_CP_IB18_WORDS &&
	    words[0] == 0xc0049a00u) {
		d->r100_cp_ib18_seen++;
		if (!d->r100_cp_ib18_valid) {
			memcpy(d->r100_cp_ib18, words, sizeof(d->r100_cp_ib18));
			d->r100_cp_ib18_count = ATI_R100_CP_IB18_WORDS;
			d->r100_cp_ib18_valid = true;
		} else if (memcmp(d->r100_cp_ib18, words,
		                  sizeof(d->r100_cp_ib18)) != 0) {
			d->r100_cp_ib18_different++;
		}
	}
	/* The generic reject prefix stops four words short of BITBLT_MULTI. Keep a
	 * complete diagnostic body so a recycled queue page cannot make the missing
	 * copy records look like zeroes or invite guessed restore geometry. */
	if (d->r100_cp_ib_size == ATI_R100_CP_IB20_WORDS &&
	    words[0] == 0xc0119b00u) {
		d->r100_cp_ib20_total++;
		bool cataloged = false;
		for (unsigned i = 0; i < d->r100_cp_ib20_families; ++i) {
			if (memcmp(d->r100_cp_ib20[i], words,
			           sizeof(d->r100_cp_ib20[i])) == 0) {
				d->r100_cp_ib20_count[i]++;
				cataloged = true;
				break;
			}
		}
		if (!cataloged && d->r100_cp_ib20_families < ATI_R100_CP_IB20_SLOTS) {
			const unsigned slot = d->r100_cp_ib20_families++;
			memcpy(d->r100_cp_ib20[slot], words,
			       sizeof(d->r100_cp_ib20[slot]));
			d->r100_cp_ib20_count[slot] = 1u;
			cataloged = true;
		}
		if (!cataloged)
			d->r100_cp_ib20_overflow++;
	}
	if (d->r100_cp_ib_size == ATI_R100_CP_IB102_WORDS &&
	    words[0] == 0xc0049a00u) {
		d->r100_cp_ib102_seen++;
		if (!d->r100_cp_ib102_valid) {
			memcpy(d->r100_cp_ib102, words, sizeof(d->r100_cp_ib102));
			d->r100_cp_ib102_count = ATI_R100_CP_IB102_WORDS;
			d->r100_cp_ib102_valid = true;
		} else if (memcmp(d->r100_cp_ib102, words,
		                  sizeof(d->r100_cp_ib102)) != 0) {
			d->r100_cp_ib102_different++;
		}
	}
	/* Round 117 proved that the residual all-2 batches have 32-bpp controls,
	 * rather than being state variants of the executable ARGB1555 family.
	 * Capture full first bodies for recovery, but add no execution branch. */
	if ((d->r100_cp_ib_size == ATI_R100_CP_IB18_WORDS ||
	     d->r100_cp_ib_size == ATI_R100_CP_IB102_WORDS) &&
	    words[0] == 0xc0049a00u && words[1] == 0x52f036d2u &&
	    words[2] == 0x0a200020u && d->r100_rbbm_guicntl == 2u &&
	    d->r100_dp_src_endian == 2u && d->r100_dp_dst_endian == 2u) {
		bool *valid = d->r100_cp_ib_size == ATI_R100_CP_IB18_WORDS
		    ? &d->r100_cp_s2_paint18_valid : &d->r100_cp_s2_paint102_valid;
		uint64_t *seen = d->r100_cp_ib_size == ATI_R100_CP_IB18_WORDS
		    ? &d->r100_cp_s2_paint18_seen : &d->r100_cp_s2_paint102_seen;
		uint64_t *different = d->r100_cp_ib_size == ATI_R100_CP_IB18_WORDS
		    ? &d->r100_cp_s2_paint18_different
		    : &d->r100_cp_s2_paint102_different;
		uint32_t *capture = d->r100_cp_ib_size == ATI_R100_CP_IB18_WORDS
		    ? d->r100_cp_s2_paint18 : d->r100_cp_s2_paint102;
		(*seen)++;
		if (!*valid) {
			memcpy(capture, words, d->r100_cp_ib_size * sizeof(words[0]));
			if (d->r100_cp_ib_size == ATI_R100_CP_IB18_WORDS) {
				d->r100_cp_s2_paint18_guicntl = d->r100_rbbm_guicntl;
				d->r100_cp_s2_paint18_src_endian = d->r100_dp_src_endian;
				d->r100_cp_s2_paint18_dst_endian = d->r100_dp_dst_endian;
			} else {
				d->r100_cp_s2_paint102_guicntl = d->r100_rbbm_guicntl;
				d->r100_cp_s2_paint102_src_endian = d->r100_dp_src_endian;
				d->r100_cp_s2_paint102_dst_endian = d->r100_dp_dst_endian;
			}
			*valid = true;
		} else if (memcmp(capture, words,
		                  d->r100_cp_ib_size * sizeof(words[0])) != 0) {
			(*different)++;
		}
	}
	/* Preserve the two newly reached rejection families before the allocator
	 * recycles their queue page. Exact size and cursor-keyed opcodes keep this
	 * diagnostic from silently becoming broader packet recognition. */
	if (d->r100_cp_ib_size == ATI_R100_CP_IB8_WORDS &&
	    words[0] == 0xc0069a00u) {
		d->r100_cp_ib8_seen++;
		if (!d->r100_cp_ib8_valid) {
			memcpy(d->r100_cp_ib8, words, sizeof(d->r100_cp_ib8));
			d->r100_cp_ib8_count = ATI_R100_CP_IB8_WORDS;
			d->r100_cp_ib8_guicntl = d->r100_rbbm_guicntl;
			d->r100_cp_ib8_src_endian = d->r100_dp_src_endian;
			d->r100_cp_ib8_dst_endian = d->r100_dp_dst_endian;
			d->r100_cp_ib8_valid = true;
		} else if (memcmp(d->r100_cp_ib8, words,
		                  sizeof(d->r100_cp_ib8)) != 0) {
			d->r100_cp_ib8_different++;
		}
	}
	/* ATI F.1/F.17 makes this an explicitly clipped 32-bpp PAINT_MULTI, not
	 * the visible 15-bpp rectangle family. Its 1024x128 allocation occupies the
	 * exact hidden range immediately below cursor storage. Require the complete
	 * live packet and state-2 tuple so adjacency cannot turn a guessed paint into
	 * a destructive general VRAM clear. */
	if (d->r100_cp_ib_size == ATI_R100_CP_IB8_WORDS &&
	    words[0] == 0xc0069a00u) {
		static const uint32_t exact[ATI_R100_CP_IB8_WORDS] = {
			0xc0069a00u, 0x52f036dau, 0x10207decu, 0x00000000u,
			0x1fff1fffu, 0x00000000u, 0x00000000u, 0x04000080u
		};
		if (memcmp(words, exact, sizeof(exact)) != 0 ||
		    d->r100_rbbm_guicntl != 2u ||
		    d->r100_dp_src_endian != 2u ||
		    d->r100_dp_dst_endian != 2u || d->r100_hidden_clear32 == NULL ||
		    !d->r100_hidden_clear32(d->r100_hidden_clear32_opaque,
		        0x01f7b000u, 4096u, 1024u, 128u, 0u)) {
			d->r100_cp_last_fail = 14u;
			return false;
		}
		d->r100_cp_last_header = words[0];
		d->r100_cp_last_reg = 0x146cu;
		d->r100_cp_last_value = words[1];
		d->r100_cp_last_fail = 0u;
		return true;
	}
	if (d->r100_cp_ib_size == ATI_R100_CP_IB20_WORDS &&
	    words[0] == 0xc0119b00u)
		return r100_execute_hidden_copy_multi20(d, words);
	/* ATI F.18 defines this as one VRAM SRCCOPY followed by a Type-2 alignment
	 * NOP. X/Y and width/height are command data, not an artwork-coordinate
	 * allowlist: keep both surfaces and every control exact while bounding the
	 * variable rectangle to the measured 128x128 backing and 640x480 screen. */
	if (d->r100_cp_ib_size == ATI_R100_CP_IB8_WORDS &&
	    words[0] == 0xc0059b00u) {
		const uint32_t src_x = words[4] >> 16;
		const uint32_t src_y = words[4] & 0xffffu;
		const uint32_t dst_x = words[5] >> 16;
		const uint32_t dst_y = words[5] & 0xffffu;
		const uint32_t width = words[6] >> 16;
		const uint32_t height = words[6] & 0xffffu;
		unsigned surface = 0u;
		uint32_t source_offset = 0u;
		const bool known_surface = r100_decode_hidden_surface(
		    words[2], &surface, &source_offset);
		/* Close-time captures prove this SRCCOPY grammar only on surfaces 0..2.
		 * Surface 3 is a measured producer but not yet a measured copy source; keep
		 * it closed so producer evidence cannot expose unrelated VRAM as pixels. */
		uint16_t reasons = 0u;
		if (words[1] != 0x52cc36f3u) reasons |= ATI_R100_COPY8_REASON_CONTROL;
		if (!known_surface) reasons |= ATI_R100_COPY8_REASON_SURFACE;
		if (known_surface && surface >= 3u) reasons |= ATI_R100_COPY8_REASON_SURFACE_RANGE;
		if (words[3] != 0x0a200020u) reasons |= ATI_R100_COPY8_REASON_ROP;
		if (words[7] != 0x80000000u) reasons |= ATI_R100_COPY8_REASON_TRAILER;
		if (width == 0u || height == 0u) reasons |= ATI_R100_COPY8_REASON_ZERO_GEOMETRY;
		if (src_x + width > 128u || src_y + height > 128u)
			reasons |= ATI_R100_COPY8_REASON_SOURCE_BOUNDS;
		if (dst_x + width > 640u || dst_y + height > 480u)
			reasons |= ATI_R100_COPY8_REASON_DEST_BOUNDS;
		if (d->r100_rbbm_guicntl != 2u) reasons |= ATI_R100_COPY8_REASON_GUI;
		if (d->r100_dp_src_endian != 2u) reasons |= ATI_R100_COPY8_REASON_SRC_ENDIAN;
		if (d->r100_dp_dst_endian != 2u) reasons |= ATI_R100_COPY8_REASON_DST_ENDIAN;
		if (d->r100_hidden_copy32 == NULL) reasons |= ATI_R100_COPY8_REASON_NO_SINK;
		const bool sink_rejected = reasons == 0u &&
		    !d->r100_hidden_copy32(d->r100_hidden_copy32_opaque,
		        source_offset, 512u, 0x00008000u, 2560u,
		        (uint16_t)src_x, (uint16_t)src_y,
		        (uint16_t)dst_x, (uint16_t)dst_y,
		        (uint16_t)width, (uint16_t)height, 2u, 2u);
		if (sink_rejected)
			reasons |= ATI_R100_COPY8_REASON_SINK_FALSE;
		if (reasons != 0u) {
			d->r100_cp_last_fail = 15u;
			r100_record_copy8_event(d, 1u, (uint8_t)d->r100_cp_last_fail,
			                         reasons,
			                         words[2], src_x, src_y, dst_x, dst_y,
			                         width, height);
			return false;
		}
		d->r100_cp_last_header = words[0];
		d->r100_cp_last_reg = 0x146cu;
		d->r100_cp_last_value = words[1];
		d->r100_cp_last_fail = 0u;
		r100_record_copy8_event(d, 2u, (uint8_t)d->r100_cp_last_fail, 0u,
		                         words[2], src_x, src_y, dst_x, dst_y,
		                         width, height);
		return true;
	}
	/* These are the exact 8x1 and 16x1 32-bpp host-data transactions observed
	 * during Finder bring-up. Validate the complete packet and both endian
	 * contracts before calling the sink: accepting a lookalike here corrupts
	 * hidden VRAM, while changing GUI state before rejection makes failures
	 * non-atomic. */
	if (d->r100_cp_ib_size == 16u && words[0] == 0x000005cbu &&
	    words[2] == 0xc0099400u) {
		static const uint32_t exact8[16] = {
			0x000005cbu, 0x00000000u, 0xc0099400u, 0x53cc06fau,
			0x00a07de4u, 0x00000000u, 0x00010008u, 0xffffffffu,
			0x00000000u, 0x00000000u, 0x00010008u, 0x00000001u,
			0xffffffffu, 0x000005cbu, 0x00000002u, 0x80000000u
		};
		static const uint32_t exact16[16] = {
			0x000005cbu, 0x00000000u, 0xc0099400u, 0x53cc06fau,
			0x00a07de4u, 0x00000000u, 0x00010010u, 0xffffffffu,
			0x00000000u, 0x00000000u, 0x00010010u, 0x00000001u,
			0xffffc0ffu, 0x000005cbu, 0x00000002u, 0x80000000u
		};
		const bool is_exact8 = memcmp(words, exact8, sizeof(exact8)) == 0;
		const bool is_exact16 = memcmp(words, exact16, sizeof(exact16)) == 0;
		d->r100_cp_last_header = words[2];
		if ((!is_exact8 && !is_exact16) ||
		    d->r100_dp_src_endian != 2u || d->r100_dp_dst_endian != 2u ||
		    d->r100_mono32 == NULL ||
		    !d->r100_mono32(d->r100_mono32_opaque,
		        0x01f79000u, 128u, 0u, 0u, is_exact16 ? 16u : 8u, 1u,
		        words + 12, 1u,
		        0xffffffffu, 0x00000000u, 0u, 2u)) {
			d->r100_cp_last_fail = 15u;
			return false;
		}
		d->r100_rbbm_guicntl = 2u;
		d->r100_cp_last_reg = 0x172cu;
		d->r100_cp_last_value = 2u;
		d->r100_cp_last_fail = 0u;
		return true;
	}
	if (d->r100_cp_ib_size == ATI_R100_CP_IB522_WORDS &&
	    words[2] == 0xc2069400u) {
		d->r100_cp_ib522_seen++;
		if (!d->r100_cp_ib522_valid) {
			memcpy(d->r100_cp_ib522, words, sizeof(d->r100_cp_ib522));
			d->r100_cp_ib522_count = ATI_R100_CP_IB522_WORDS;
			d->r100_cp_ib522_valid = true;
		} else if (memcmp(d->r100_cp_ib522, words,
		                  sizeof(d->r100_cp_ib522)) != 0) {
			d->r100_cp_ib522_different++;
		}
	}
	if ((d->r100_cp_ib_size == ATI_R100_CP_IB18_WORDS ||
	     d->r100_cp_ib_size == ATI_R100_CP_IB102_WORDS) &&
	    words[0] == 0xc0049a00u && words[1] == 0x52f036d2u) {
		d->r100_cp_last_header = words[0];
		return r100_execute_paint_multi32(d, words, d->r100_cp_ib_size);
	}
	if ((d->r100_cp_ib_size == ATI_R100_CP_IB18_WORDS ||
	     d->r100_cp_ib_size == ATI_R100_CP_IB102_WORDS) &&
	    words[0] == 0xc0049a00u) {
		d->r100_cp_last_header = words[0];
		return r100_execute_paint_multi(d, words, d->r100_cp_ib_size);
	}
	/* Later four-dword fences can reuse an address whose old contents resemble
	 * a large packet prefix. Retain the latest largest complete guest-declared
	 * IB: the live driver submits an empty 0x20c buffer before an equal-sized
	 * HOSTDATA buffer, so strict growth would permanently hide the real packet. */
	if (d->r100_cp_ib_size >= d->r100_cp_last_ib_count) {
		memcpy(d->r100_cp_last_ib, words,
		       d->r100_cp_ib_size * sizeof(words[0]));
		d->r100_cp_last_ib_count = d->r100_cp_ib_size;
		d->r100_cp_last_ib_base = d->r100_cp_ib_base;
		d->r100_cp_last_ib_launch = d->r100_cp_launches;
	}
	if (r100_is_bulk_hostdata(words, d->r100_cp_ib_size)) {
		d->r100_cp_last_header = words[0];
		return r100_execute_bulk_hostdata(d, words, d->r100_cp_ib_size);
	}
	/* One measured scanline appends a Type-2 NOP after the count-exact clipped
	 * HOSTDATA packet. Validate the trailer before crossing the sink boundary;
	 * treating it as a 558th pixel would overrun the source row contract. */
	if (d->r100_cp_ib_size == 568u && words[0] == 0xc2359400u) {
		d->r100_cp_last_header = words[0];
		if (words[567] != 0x80000000u || !r100_is_bulk_hostdata(words, 567u)) {
			d->r100_bulk_hostdata_rejected++;
			d->r100_cp_last_fail = 11u;
			return false;
		}
		return r100_execute_bulk_hostdata(d, words, 567u);
	}
	if (d->r100_cp_ib_size == 522u && words[0] == 0x000005cbu &&
	    words[1] == 2u) {
		d->r100_cp_last_header = words[2];
		return r100_execute_hidden_hostdata(d, words, d->r100_cp_ib_size);
	}
	/* The R100 NDRV emits the same CNTL_PAINT opcode for both framebuffer
	 * formats, but the GUI control and packed destination select incompatible
	 * pixel widths. Keep the measured ARGB8888 packets separate from paint15:
	 * widening that callback would reinterpret a 32-bit color and pitch as two
	 * 15-bit pixels. Coordinates are exclusive X-low/Y-high corners. */
	if (d->r100_cp_ib_size == 6u && words[0] == 0xc0049100u &&
	    words[2] == 0x0a200020u) {
		d->r100_cp_last_header = words[0];
		const uint32_t top_left = words[4];
		const uint32_t bottom_right = words[5];
		const uint32_t left = top_left & 0xffffu;
		const uint32_t top = top_left >> 16;
		const uint32_t right = bottom_right & 0xffffu;
		const uint32_t bottom = bottom_right >> 16;
		/* ATI's CNTL_PAINT color is packet data, not a fixed Finder palette.
		 * Enumerating observed grays repeatedly stalled the next legitimate repaint
		 * shade. Keep the measured xRGB8888 high-byte invariant while the exact GUI,
		 * destination, bounds, latch, and sink contracts bound this executor. */
		if (words[1] != 0x52f036d2u ||
		    (words[3] & 0xff000000u) != 0u ||
		    left >= right || right > 640u || top >= bottom || bottom > 480u ||
		    d->r100_rbbm_guicntl != 2u || d->r100_dp_dst_endian != 2u ||
		    d->r100_dp_src_endian != 2u || d->r100_paint32 == NULL ||
		    !d->r100_paint32(d->r100_paint32_opaque,
		        0x00008000u, 2560u, (uint16_t)left, (uint16_t)top,
		        (uint16_t)(right - left), (uint16_t)(bottom - top), words[3])) {
			d->r100_cp_last_fail = 14u;
			return false;
		}
		d->r100_cp_last_reg = 0x146cu;
		d->r100_cp_last_value = words[1];
		d->r100_cp_last_fail = 0u;
		return true;
	}
	/* R100 CNTL_PAINT is not the Rage128 five-word xRGB8888 packet. Its GUI
	 * bit 1 inserts a packed destination before the color, and this NDRV emits
	 * ARGB1555 colors duplicated across both halfwords. Keep a separate exact
	 * six-word arm so widening the established Rage128 fill32 grammar cannot
	 * silently turn 16-bit coordinates or colors into 32-bit framebuffer data.
	 * X.Org's packed form is (pitch / 64) << 22 | (GPU address / 1024):
	 * 0x05200020 therefore means linear pitch 1280 and GPU 0x80008000,
	 * which the measured MC_FB_LOCATION maps to local VRAM offset 0x8000. */
	if (d->r100_cp_ib_size == 6u && words[0] == 0xc0049100u) {
		d->r100_cp_last_header = words[0];
		const uint32_t color_pair = words[3];
		const uint32_t top_left = words[4];
		const uint32_t bottom_right = words[5];
		const uint32_t left = top_left & 0xffffu;
		const uint32_t top = top_left >> 16;
		const uint32_t right = bottom_right & 0xffffu;
		const uint32_t bottom = bottom_right >> 16;
		/* Preserve the old short-circuit acceptance order while naming its first
		 * failed contract. This distinguishes malformed guest work from a missing
		 * or rejecting host sink without allowing any partial pixels. */
		unsigned reject = ATI_R100_PAINT_REJECT_REASONS;
		if (words[1] != 0x52f033d2u)
			reject = ATI_R100_PAINT_REJECT_GUI;
		else if (words[2] != 0x05200020u)
			reject = ATI_R100_PAINT_REJECT_DST;
		else if ((color_pair >> 16) != (color_pair & 0xffffu) ||
		         (color_pair & 0x80008000u) != 0u)
			reject = ATI_R100_PAINT_REJECT_COLOR;
		else if (left >= right || right > 640u ||
		         top >= bottom || bottom > 480u)
			reject = ATI_R100_PAINT_REJECT_RECT;
		else if (d->r100_rbbm_guicntl != 1u || d->r100_dp_dst_endian != 1u)
			reject = ATI_R100_PAINT_REJECT_STATE;
		else if (d->r100_paint15 == NULL)
			reject = ATI_R100_PAINT_REJECT_NO_SINK;
		else if (!d->r100_paint15(d->r100_paint15_opaque,
		             0x00008000u, 1280u, (uint16_t)left, (uint16_t)top,
		             (uint16_t)(right - left), (uint16_t)(bottom - top),
		             (uint16_t)color_pair))
			reject = ATI_R100_PAINT_REJECT_SINK_FALSE;
		if (reject != ATI_R100_PAINT_REJECT_REASONS) {
			r100_record_paint_rejection(d, reject, words);
			d->r100_cp_last_fail = 8;
			return false;
		}
		d->r100_cp_last_header = words[0];
		d->r100_cp_last_reg = 0x146cu;
		d->r100_cp_last_value = words[1];
		d->r100_cp_last_fail = 0;
		return true;
	}
	/* xf86-video-ati 248e912c RADEONCPScanlinePacket defines this exact
	 * HOSTDATA_BLT layout: nine fixed arguments followed by the declared data.
	 * The authentic NDRV uses it for one 32x32 ARGB1555 cursor upload at the top
	 * of 32 MiB VRAM. Accepting only that complete packet prevents a later agent
	 * from turning an opcode match into guessed general 2D execution. */
	if (d->r100_cp_ib_size == 524u &&
	    words[0] == 0x000005b3u && words[1] == 0x7fff7fffu &&
	    words[2] == 0xc2089400u) {
		d->r100_cp_last_header = words[2];
		d->r100_cp_last_cursor = 2u;
		static const uint32_t fixed[9] = {
			0x13cc33fau, 0x00607fecu, 0x00000000u,
			0x00200020u, 0x00000000u, 0x00000000u,
			0x00000000u, 0x00200020u, 0x00000200u
		};
		/* QEMU's real-hardware-tested R100 decode gives GPU address
		 * 0x81ffb000 and pitch 64. MC_FB_LOCATION=0x81ff8000 maps that
		 * address to VRAM+0x1ffb000; the 0x800-byte upload remains wholly
		 * inside the populated 32 MiB half of the larger PCI aperture. */
		if (memcmp(words + 3, fixed, sizeof(fixed)) != 0 ||
		    d->r100_rbbm_guicntl != 1u ||
		    d->r100_dp_dst_endian != 1u ||
		    d->r100_dp_src_endian != 1u ||
		    d->r100_hostdata15 == NULL ||
		    !d->r100_hostdata15(d->r100_hostdata15_opaque,
		        0x01ffb000u, 64u, 0u, 0u, 32u, 32u,
		        words + 12, 512u, 0x7fff7fffu, 1u, 1u)) {
			d->r100_cp_last_fail = 7;
			return false;
		}
		d->r100_cp_last_header = words[2];
		d->r100_cp_last_reg = 0x16ccu;
		d->r100_cp_last_value = words[1];
		d->r100_cp_last_fail = 0;
		return true;
	}
	/* The clean census has nine state-2 masks, one colour upload, and ten copies.
	 * Masks use the older cursor's 32-row payload shape but a different surface,
	 * format, and final GUI state; later masks fully refresh reusable backing.
	 * Keep it separate so neither packet's endian contract broadens the other. */
	if (d->r100_cp_ib_size == ATI_R100_CP_IB46_WORDS &&
	    words[3] == 0x53cc06fau) {
		static const uint32_t fixed_prefix[12] = {
			0x000005cbu, 0x00000000u, 0xc0289400u, 0x53cc06fau,
			0x00a07fe8u, 0x00000000u, 0x00200020u, 0xffffffffu,
			0x00000000u, 0x00000000u, 0x00200020u, 0x00000020u
		};
		d->r100_cp_last_header = words[2];
		d->r100_cp_last_cursor = 2u;
		if (memcmp(words, fixed_prefix, sizeof(fixed_prefix)) != 0 ||
		    words[44] != 0x000005cbu || words[45] != 0x00000002u ||
		    d->r100_dp_dst_endian != 2u || d->r100_dp_src_endian != 2u ||
		    d->r100_mono32 == NULL ||
		    !d->r100_mono32(d->r100_mono32_opaque,
		        0x01ffa000u, 128u, 0u, 0u, 32u, 32u, words + 12, 32u,
		        0xffffffffu, 0x00000000u, 0u, 2u)) {
			d->r100_cp_last_fail = 9u;
			r100_record_triplet_event(
			    d, 1u, words[4], 1u, 9u, 0u, 0u, 0u, 0u);
			return false;
		}
		/* The leading GUI_CNTL=0 is transaction-local. Publish its state-2 tail
		 * and mask readiness together only after the sink has consumed all rows. */
		d->r100_rbbm_guicntl = 2u;
		d->r100_cursor32_stages |= 1u;
		d->r100_cursor32_mask_accepted++;
		r100_record_triplet_event(
		    d, 1u, words[4], 2u, 0u, 0u, 0u, 0u, 0u);
		d->r100_cp_last_reg = 0x172cu;
		d->r100_cp_last_value = 2u;
		d->r100_cp_last_fail = 0u;
		return true;
	}
	/* xf86-video-ati 248e912c emits the cursor's 1bpp plane as one exact
	 * GUI_CNTL=0, HOSTDATA_MONO, GUI_CNTL=1 transaction. Validate the complete
	 * bracket before calling the sink: letting the generic Type-0 parser apply
	 * only the first write would strand the engine disabled on a near match. */
	if (d->r100_cp_ib_size == ATI_R100_CP_IB46_WORDS) {
		static const uint32_t fixed_prefix[12] = {
			0x000005cbu, 0x00000000u, 0xc0289400u, 0x53cc03fau,
			0x00607fecu, 0x00000000u, 0x00200020u, 0xffffffffu,
			0x00000000u, 0x00000000u, 0x00200020u, 0x00000020u
		};
		/* Preserve the actual offending opcode in the rejection census even when
		 * a fixed field or host sink fails before this packet can execute. */
		d->r100_cp_last_header = words[2];
		d->r100_cp_last_cursor = 2u;
		if (memcmp(words, fixed_prefix, sizeof(fixed_prefix)) != 0 ||
		    words[44] != 0x000005cbu || words[45] != 0x00000001u ||
		    d->r100_dp_dst_endian != 1u || d->r100_dp_src_endian != 1u ||
		    d->r100_mono15 == NULL ||
		    !d->r100_mono15(d->r100_mono15_opaque,
		        0x01ffb000u, 64u, 0u, 0u, 32u, 32u, words + 12, 32u,
		        0xffffu, 0x0000u, 0u, 1u)) {
			d->r100_cp_last_fail = 9;
			return false;
		}
		/* The later packed-color packet uses DP_WRITE_MASK=0x7fff7fff,
		 * preserving this plane as bit 15. Keep the paths separate so a 1bpp
		 * row can never be reinterpreted as two packed cursor pixels. */
		d->r100_rbbm_guicntl = 1u;
		d->r100_cp_last_header = words[2];
		d->r100_cp_last_reg = 0x172cu;
		d->r100_cp_last_value = 1u;
		d->r100_cp_last_fail = 0;
		return true;
	}
	/* The 32-bit cursor copy is admitted only after both source writers reached
	 * their sinks. RRG p. 3-178 and X.Org define comparator value 4 as
	 * SRC_CMP_EQ_COLOR: the sink copies pixels whose masked high byte equals
	 * zero and preserves the destination for high-byte-FF mask pixels. */
	if (d->r100_cp_ib_size == 14u && words[0] == 0x00000573u &&
	    words[2] == 0xc0089c00u && words[3] == 0x42cc36f3u) {
		d->r100_cp_last_header = words[2];
		d->r100_cp_last_cursor = 2u;
		/* TRANS_BITBLT carries DST_X_Y, unlike HOSTDATA's DST_Y_X: X is the
		 * high half and Y the low half. Live asymmetric Control Strip copies pack
		 * x=128,y=440; reversing the halves drew them at 440,128 and falsely
		 * rejected legitimate right-edge packets as y>480. */
		const uint32_t dst_x = words[10] >> 16;
		const uint32_t dst_y = words[10] & 0xffffu;
		if (words[1] != 0xff000000u || words[4] != 0x00a07fe8u ||
		    words[5] != 0x0a200020u || words[6] != 0x01000004u ||
		    words[7] != 0x00000000u || words[8] != 0xffffffffu ||
		    words[9] != 0x00000000u || dst_x + 32u > 640u ||
		    dst_y + 32u > 480u || words[11] != 0x00200020u ||
		    words[12] != 0x00000570u || words[13] != 0x00000000u ||
		    d->r100_rbbm_guicntl != 2u || d->r100_dp_src_endian != 2u ||
		    d->r100_dp_dst_endian != 2u ||
		    (d->r100_cursor32_stages & 3u) != 3u ||
		    d->r100_trans_blt32 == NULL ||
		    !d->r100_trans_blt32(d->r100_trans_blt32_opaque,
		        0x01ffa000u, 128u, 0x00008000u, 2560u,
		        0u, 0u, (uint16_t)dst_x, (uint16_t)dst_y, 32u, 32u,
		        0xff000000u, 0u, 2u, 2u)) {
			d->r100_cp_last_fail = 10u;
			r100_record_triplet_event(
			    d, 4u, words[4], 1u, 10u, (uint16_t)dst_x,
			    (uint16_t)dst_y, (uint16_t)(words[11] >> 16),
			    (uint16_t)words[11]);
			return false;
		}
		/* The clean census has one colour upload but ten transparent copies: the
		 * hidden cursor surface is persistent backing, not a consumable transaction.
		 * Keep both validity bits until Reset so later moves reuse initialized data. */
		d->r100_cursor32_copy_accepted++;
		r100_record_triplet_event(
		    d, 4u, words[4], 2u, 0u, (uint16_t)dst_x,
		    (uint16_t)dst_y, (uint16_t)(words[11] >> 16),
		    (uint16_t)words[11]);
		d->r100_cp_last_reg = 0x15c0u;
		d->r100_cp_last_value = 0u;
		d->r100_cp_last_fail = 0u;
		return true;
	}
	/* ATI F.19 defines TRANS_BITBLT's six data words after the three setup
	 * words. RRG p. 3-178 and X.Org define source comparator code 4 as
	 * SRC_CMP_EQ_COLOR: with mask 0x8000 and reference zero, bit-15-clear cursor
	 * pixels copy while set pixels preserve the screen. Keep this source-backed
	 * polarity beside the call because the opposite result also looks plausible.
	 * The hidden cursor and visible screen ranges are necessarily disjoint; the
	 * sink still snapshots the source so this exact arm cannot acquire an
	 * accidental traversal-order dependency if its implementation is revisited. */
	if (d->r100_cp_ib_size == 14u && words[0] == 0x00000573u &&
	    words[2] == 0xc0089c00u) {
		d->r100_cp_last_header = words[2];
		d->r100_cp_last_cursor = 2u;
		const uint32_t dst_x = words[10] & 0xffffu;
		const uint32_t dst_y = words[10] >> 16;
		if (words[1] != 0x80008000u || words[3] != 0x42cc33f3u ||
		    words[4] != 0x00607fecu || words[5] != 0x05200020u ||
		    words[6] != 0x01000004u || words[7] != 0x00000000u ||
		    words[8] != 0xffffffffu || words[9] != 0x00000000u ||
		    dst_x + 32u > 640u || dst_y + 32u > 480u ||
		    words[11] != 0x00200020u || words[12] != 0x00000570u ||
		    words[13] != 0x00000000u ||
		    d->r100_rbbm_guicntl != 1u || d->r100_dp_src_endian != 1u ||
		    d->r100_dp_dst_endian != 1u || d->r100_trans_blt15 == NULL ||
		    !d->r100_trans_blt15(d->r100_trans_blt15_opaque,
		        0x01ffb000u, 64u, 0x00008000u, 1280u,
		        0u, 0u, (uint16_t)dst_x, (uint16_t)dst_y, 32u, 32u,
		        0x80008000u, 0u, 1u, 1u)) {
			d->r100_cp_last_fail = 10;
			return false;
		}
		/* The captured tail writes CLR_CMP_CNTL=0. This model has no persistent
		 * compare latch, so validating that tail is its complete net state effect. */
		d->r100_cp_last_reg = 0x15c0u;
		d->r100_cp_last_value = 0u;
		d->r100_cp_last_fail = 0;
		return true;
	}
	/* A rejected IB is not a partially executed state transaction. Stage the
	 * three synchronous endian latches until every Type-0/Type-2 word validates;
	 * otherwise an unsupported draw after a GUI0 prefix poisons later, otherwise
	 * valid paints and makes their rejection look like a new packet grammar. */
	uint32_t staged_guicntl = d->r100_rbbm_guicntl;
	uint32_t staged_dst_endian = d->r100_dp_dst_endian;
	uint32_t staged_src_endian = d->r100_dp_src_endian;
	uint32_t cursor = 0;
	while (cursor < d->r100_cp_ib_size) {
		const uint32_t header = words[cursor];
		d->r100_cp_last_header = header;
		d->r100_cp_last_cursor = cursor;
		const uint32_t type = header >> 30;
		if (type == 2u) {
			cursor++;
			continue;
		}
		if (type != 0u || (header & 0x00008000u) != 0) {
			d->r100_cp_last_fail = 3;
			return false;
		}
		const uint32_t payload = ((header >> 16) & 0x3fffu) + 1u;
		if (payload > d->r100_cp_ib_size - cursor - 1u) {
			d->r100_cp_last_fail = 4;
			return false;
		}
		const uint32_t first_reg = (header & 0x7ffu) * 4u;
		for (uint32_t i = 0; i < payload; ++i) {
			const uint32_t value = words[cursor + i + 1u];
			const uint32_t reg = first_reg + i * 4u;
			d->r100_cp_last_reg = reg;
			d->r100_cp_last_value = value;
			/* linux-radeon-reg-v5.10.h identifies the reached pair as a
			 * destination-cache flush followed by 2D/3D/host idle-clean. The
			 * census engine has no queued work, so those exact requests complete
			 * synchronously. Unknown cache/wait modes remain unsupported. */
			if (!((reg == 0x1714u && value == 0x00000005u) ||
			      (reg == 0x1720u && value == 0x00070000u) ||
			      (reg == 0x172cu && (value & ~3u) == 0) ||
			      ((reg == 0x15d0u || reg == 0x15d4u) && value <= 3u))) {
				d->r100_cp_last_fail = 6;
				return false;
			}
			/* ATI's M6 manual defines RBBM_GUICNTL plus DP_DST/SRC_ENDIAN as
			 * the same two-bit no/16/32/half-dword swap modes. The NDRV emits
			 * all three as a six-dword configuration IB; they are synchronous
			 * latches and imply no draw or cache completion. */
			if (reg == 0x172cu)
				staged_guicntl = value & 3u;
			else if (reg == 0x15d0u)
				staged_dst_endian = value & 3u;
			else if (reg == 0x15d4u)
				staged_src_endian = value & 3u;
		}
		cursor += payload + 1u;
	}
	d->r100_rbbm_guicntl = staged_guicntl;
	d->r100_dp_dst_endian = staged_dst_endian;
	d->r100_dp_src_endian = staged_src_endian;
	d->r100_cp_last_fail = 0;
	return true;
}

static void r100_record_ib_rejection(AtiRage128ProbeDevice *d)
{
	d->r100_cp_reject_total++;
	for (unsigned i = 0; i < ATI_R100_CP_REJECT_SLOTS; ++i) {
		AtiR100CPRejectFamily *family = &d->r100_cp_reject[i];
		if (family->count != 0 && family->last_fail == d->r100_cp_last_fail &&
		    family->ib_size == d->r100_cp_ib_size &&
		    family->header == d->r100_cp_last_header &&
		    family->cursor == d->r100_cp_last_cursor) {
			family->count++;
			family->last_seq = d->r100_cp_launches;
			return;
		}
		if (family->count == 0) {
			family->last_fail = d->r100_cp_last_fail;
			family->ib_size = d->r100_cp_ib_size;
			family->header = d->r100_cp_last_header;
			family->cursor = d->r100_cp_last_cursor;
			family->count = 1;
			family->first_seq = d->r100_cp_launches;
			family->last_seq = d->r100_cp_launches;
			family->prefix_count = d->r100_cp_reject_prefix_count;
			memcpy(family->prefix, d->r100_cp_reject_prefix,
			       family->prefix_count * sizeof(family->prefix[0]));
			family->rbbm_guicntl = d->r100_rbbm_guicntl;
			family->dp_src_endian = d->r100_dp_src_endian;
			family->dp_dst_endian = d->r100_dp_dst_endian;
			return;
		}
	}
	d->r100_cp_reject_overflow++;
}

static void r100_record_fence_event(AtiRage128ProbeDevice *d, char kind,
                                    uint32_t reg, uint32_t value)
{
	if (!d->r100_cp_fence_timeline_enabled)
		return;
	const uint64_t total = d->r100_cp_fence_timeline_total++;
	AtiR100CPFenceEvent *event =
	    &d->r100_cp_fence_timeline[total % ATI_R100_CP_FENCE_TIMELINE_SLOTS];
	event->tick = d->vblank_ticks;
	event->seq = d->r100_cp_launches;
	event->fail = d->r100_cp_last_fail;
	event->ib_size = d->r100_cp_ib_size;
	event->header = d->r100_cp_last_header;
	event->cursor = d->r100_cp_last_cursor;
	event->reg = reg;
	event->value = value;
	event->tail = d->r100_cp_reject_tail;
	event->hash = d->r100_cp_packet_hash;
	event->prefix_count = d->r100_cp_reject_prefix_count < 10u
	        ? d->r100_cp_reject_prefix_count : 10u;
	memcpy(event->prefix, d->r100_cp_reject_prefix,
	       event->prefix_count * sizeof(event->prefix[0]));
	event->kind = kind;
}

static void r100_cp_fifo_word(AtiRage128ProbeDevice *d, uint32_t word)
{
	if (!d->r100_cp_enabled)
		return;
	if (d->r100_cp_trace_count < ATI_R100_CP_TRACE_WORDS)
		d->r100_cp_trace[d->r100_cp_trace_count++] = word;
	else
		d->r100_cp_trace_dropped++;
	if (d->r100_cp_fifo_words_left == 0) {
		const uint32_t type = word >> 30;
		d->r100_cp_fifo_type0 = type == 0u;
		d->r100_cp_fifo_reg = (word & 0x7ffu) * 4u;
		d->r100_cp_fifo_reg_index = 0;
		if (type == 0u && (word & 0x00008000u) == 0) {
			d->r100_cp_fifo_words_left =
			    ((word >> 16) & 0x3fffu) + 1u;
			/* Each CP_IB_BASE/BUFSZ packet starts an independent submission.
			 * A failed initialization IB must suppress its own following fence,
			 * not poison every later source-backed request in the process. */
			if (d->r100_cp_fifo_reg == 0x0738u &&
			    d->r100_cp_fifo_words_left == 2u)
				d->r100_cp_prior_ok = true;
		} else {
			d->r100_cp_prior_ok = false;
			d->r100_cp_failures++;
		}
		return;
	}
	const uint32_t reg = d->r100_cp_fifo_reg +
	    d->r100_cp_fifo_reg_index * 4u;
	if (reg == 0x0738u) {
		d->r100_cp_ib_base = word;
	} else if (reg == 0x073cu) {
		d->r100_cp_ib_size = word;
		d->r100_cp_launches++;
		const bool accepted = r100_execute_ib(d);
		r100_record_fence_event(d, accepted ? 'A' : 'X', reg, word);
		if (!accepted) {
			/* Record the rejected command buffer here, exactly once. Its two
			 * following scratch writes are consequences, not new IB families. */
			r100_record_ib_rejection(d);
			d->r100_cp_prior_ok = false;
			d->r100_cp_failures++;
		}
	} else if (reg >= 0x15e0u && reg <= 0x15f4u) {
		if (!d->r100_cp_prior_ok) {
			r100_record_fence_event(d, 'S', reg, word);
			d->r100_cp_prior_ok = false;
			d->r100_cp_failures++;
		} else if (!r100_write_scratch_logical(d, reg, word)) {
			r100_record_fence_event(d, 'W', reg, word);
			d->r100_cp_prior_ok = false;
			d->r100_cp_failures++;
		} else if (reg == 0x15e4u) {
			d->r100_cp_completed++;
			r100_record_fence_event(d, 'C', reg, word);
		}
	} else {
		d->r100_cp_prior_ok = false;
		d->r100_cp_failures++;
	}
	d->r100_cp_fifo_reg_index++;
	d->r100_cp_fifo_words_left--;
}

static int pm4_sample_slot(uint32_t opcode)
{
	static const uint8_t opcodes[ATI_RAGE128_PM4_SAMPLE_SLOTS] =
	    { 0x25u, 0x91u, 0x94u, 0x9au, 0x9bu };
	for (unsigned i = 0; i < ATI_RAGE128_PM4_SAMPLE_SLOTS; ++i)
		if (opcodes[i] == opcode)
			return (int)i;
	return -1;
}

static bool pm4_is_prim_tex_enabled(const AtiRage128ProbeDevice *d)
{
	/* SDK 6.6.3 puts the stage enable in TEX_CNTL_C, not PRIM_TEX_CNTL_C;
	 * the latter's low bits are filters. Reading bit 31 there classified every
	 * measured Deus Ex texture draw as inactive despite TEX_EN being authored. */
	if ((d->pm4_3d_context_valid &
	     (1u << ATI_RAGE128_CTX_TEX_CNTL)) == 0u ||
	    (d->pm4_3d_prim_tex_valid & 0x000fu) != 0x000fu)
		return false;
	if ((d->pm4_3d_context[ATI_RAGE128_CTX_TEX_CNTL] & 0x00000010u) == 0u)
		return false;
	const uint32_t tex_size_pitch = d->pm4_3d_prim_tex[2];
	const uint32_t tex_w_log2 = (tex_size_pitch >> 4u) & 0x0fu;
	const uint32_t tex_h_log2 = (tex_size_pitch >> 8u) & 0x0fu;
	return tex_w_log2 <= 10u && tex_h_log2 <= 10u;
}

static bool pm4_hostdata_near_prim_tex_base(const AtiRage128ProbeDevice *d,
                                            uint32_t dst_offset)
{
	if ((d->pm4_3d_prim_tex_valid & (1u << 3u)) == 0u)
		return false;
	const uint32_t tex_base = d->pm4_3d_prim_tex[3];
	const uint32_t upload_base = dst_offset & 0x01ffffffu;
	const uint32_t delta = (upload_base > tex_base)
	    ? (upload_base - tex_base) : (tex_base - upload_base);
	return delta <= 0x00100000u;
}

static void pm4_record_paint_multi_length(AtiRage128ProbeDevice *d,
                                          uint32_t packet_words)
{
	const uint16_t words = packet_words > 0xffffu ? 0xffffu
	    : (uint16_t)packet_words;
	for (unsigned i = 0; i < ATI_RAGE128_PM4_PAINT_MULTI_LENGTH_SLOTS; ++i) {
		if (d->pm4_paint_multi_length_count[i] != 0u &&
		    d->pm4_paint_multi_length_words[i] == words) {
			d->pm4_paint_multi_length_count[i]++;
			return;
		}
	}
	for (unsigned i = 0; i < ATI_RAGE128_PM4_PAINT_MULTI_LENGTH_SLOTS; ++i) {
		if (d->pm4_paint_multi_length_count[i] == 0u) {
			d->pm4_paint_multi_length_words[i] = words;
			d->pm4_paint_multi_length_count[i] = 1u;
			return;
		}
	}
	d->pm4_paint_multi_length_dropped++;
}

static bool pm4_ranges_overlap(uint64_t a_first, uint64_t a_last,
                               uint64_t b_first, uint64_t b_last)
{
	return a_first <= a_last && b_first <= b_last &&
	    a_first <= b_last && b_first <= a_last;
}

static bool pm4_observe_paint_multi(AtiRage128ProbeDevice *d,
                                    uint32_t cursor, uint32_t header,
	                                    uint32_t packet_words,
	                                    AtiRage128PM4PaintMultiSample *decoded)
{
	AtiRage128PM4PaintMultiSample sample = {};
	sample.seq = ++d->pm4_paint_multi_total;
	sample.header = header;
	sample.packet_words = packet_words > 0xffffu ? 0xffffu
	    : (uint16_t)packet_words;
	pm4_record_paint_multi_length(d, packet_words);
	/* SDK F.17 names opcode 0x9a CNTL_PAINT_MULTI. These are the three exact
	 * packet grammars seen in Apple command streams: c006 carries explicit
	 * destination clipping, c004 carries only an explicit pitch/offset, and
	 * c003 consumes DEFAULT_OFFSET/PITCH. Structure alone does not make c006 a
	 * depth clear; only the independently checked tuple below licenses that. */
	if (header == 0xc0069a00u && packet_words == 8u)
		sample.family = ATI_RAGE128_PAINT_MULTI_CLIPPED_DST;
	else if (header == 0xc0049a00u && packet_words == 6u)
		sample.family = ATI_RAGE128_PAINT_MULTI_EXPLICIT_DST;
	else if (header == 0xc0039a00u && packet_words == 5u)
		sample.family = ATI_RAGE128_PAINT_MULTI_DEFAULT_DST;
	else
		sample.family = ATI_RAGE128_PAINT_MULTI_OTHER;
	d->pm4_paint_multi_family[sample.family]++;

	if (sample.family != ATI_RAGE128_PAINT_MULTI_OTHER) {
		const uint32_t payload_words = packet_words - 1u;
		uint32_t payload[7] = {};
		for (uint32_t i = 0; i < payload_words; ++i) {
			if (!pm4_read_word(d,
			        d->pm4_indoff + (cursor + 1u + i) * 4u, &payload[i])) {
				d->pm4_paint_multi_read_fail++;
				return false;
			}
			sample.raw_valid |= (uint8_t)(1u << i);
		}
		sample.gui = payload[0];
		sample.dst_datatype = (uint8_t)((sample.gui >> 8u) & 0x0fu);
		d->pm4_paint_multi_dst_datatype[sample.dst_datatype]++;
		uint32_t geometry_index = 0u;
		if (sample.family == ATI_RAGE128_PAINT_MULTI_CLIPPED_DST) {
			sample.pitch_offset = payload[1];
			sample.clip_tl = payload[2];
			sample.clip_br = payload[3];
			sample.color = payload[4];
			geometry_index = 5u;
			sample.dst_base = (sample.pitch_offset & 0x001fffffu) * 32u;
			sample.dst_pitch =
			    ((sample.pitch_offset >> 21u) & 0x03ffu) * 8u;
			sample.dst_tiled = (sample.pitch_offset >> 31u) & 1u;
			sample.dst_valid = 1u;
			d->pm4_paint_multi_explicit_pitch++;
		} else if (sample.family == ATI_RAGE128_PAINT_MULTI_EXPLICIT_DST) {
			sample.pitch_offset = payload[1];
			sample.color = payload[2];
			geometry_index = 3u;
			sample.dst_base = (sample.pitch_offset & 0x001fffffu) * 32u;
			sample.dst_pitch =
			    ((sample.pitch_offset >> 21u) & 0x03ffu) * 8u;
			sample.dst_tiled = (sample.pitch_offset >> 31u) & 1u;
			sample.dst_valid = 1u;
			d->pm4_paint_multi_explicit_pitch++;
		} else {
			sample.color = payload[1];
			geometry_index = 2u;
			if (d->pm4_default_offset_valid)
				sample.dst_base = d->pm4_default_offset;
			if (d->pm4_default_pitch_valid)
				sample.dst_pitch = d->pm4_default_pitch * 8u;
			sample.dst_valid = d->pm4_default_offset_valid &&
			    d->pm4_default_pitch_valid;
		}
		sample.xy = payload[geometry_index];
		sample.wh = payload[geometry_index + 1u];
		/* SDK F.17 packs X/width high and Y/height low for the XY/WH
		 * pair. Clip TL/BR retain the ordinary X-low/Y-high register layout. */
		sample.x = (uint16_t)(sample.xy >> 16u);
		sample.y = (uint16_t)(sample.xy & 0xffffu);
		sample.width = (uint16_t)(sample.wh >> 16u);
		sample.height = (uint16_t)(sample.wh & 0xffffu);
		d->pm4_paint_multi_tiled += sample.dst_tiled != 0u ? 1u : 0u;

		const uint16_t z_mask = (uint16_t)(
		    (1u << ATI_RAGE128_CTX_Z_OFFSET) |
		    (1u << ATI_RAGE128_CTX_Z_PITCH));
		if (sample.dst_valid &&
		    (d->pm4_3d_context_valid & z_mask) == z_mask) {
			sample.z_valid = 1u;
			sample.z_base = d->pm4_3d_context[ATI_RAGE128_CTX_Z_OFFSET];
			const uint32_t z_pitch_reg =
			    d->pm4_3d_context[ATI_RAGE128_CTX_Z_PITCH];
			sample.z_pitch = (z_pitch_reg & 0x0000ffffu) * 8u;
			sample.z_tiled = (uint8_t)((z_pitch_reg >> 16u) & 1u);
			d->pm4_paint_multi_z_valid++;
			sample.z_exact = sample.dst_base == sample.z_base &&
			    sample.dst_pitch == sample.z_pitch &&
			    sample.dst_tiled == sample.z_tiled;
			d->pm4_paint_multi_z_exact += sample.z_exact;
			const uint32_t dst_bpp = sample.dst_datatype == 3u ? 2u :
			    sample.dst_datatype == 6u ? 4u : 0u;
			/* This is an allocation-address envelope, not a claim that tiled
			 * texels are linear. It safely discriminates disjoint allocations;
			 * z_exact below remains the stronger descriptor comparison. */
			if (dst_bpp != 0u && sample.dst_pitch != 0u &&
			    sample.z_pitch != 0u && sample.width != 0u &&
			    sample.height != 0u) {
				const uint64_t dst_first = (uint64_t)sample.dst_base +
				    ((uint64_t)sample.y * sample.dst_pitch + sample.x) * dst_bpp;
				const uint64_t dst_last = (uint64_t)sample.dst_base +
				    ((uint64_t)(sample.y + sample.height - 1u) * sample.dst_pitch +
				     sample.x + sample.width) * dst_bpp - 1u;
				const uint64_t z_first = (uint64_t)sample.z_base +
				    ((uint64_t)sample.y * sample.z_pitch + sample.x) * dst_bpp;
				const uint64_t z_last = (uint64_t)sample.z_base +
				    ((uint64_t)(sample.y + sample.height - 1u) * sample.z_pitch +
				     sample.x + sample.width) * dst_bpp - 1u;
				sample.z_overlap = pm4_ranges_overlap(
				    dst_first, dst_last, z_first, z_last);
				d->pm4_paint_multi_z_overlap += sample.z_overlap;
			}
		}
	}
	if (d->pm4_paint_multi_sample_count < ATI_RAGE128_PM4_PAINT_MULTI_SAMPLES)
		d->pm4_paint_multi_samples[d->pm4_paint_multi_sample_count++] = sample;
	if (decoded != NULL)
		*decoded = sample;
	return true;
}

static AtiRage128ProbeDepthClearDisposition pm4_execute_depth_clear(
    AtiRage128ProbeDevice *d,
    const AtiRage128PM4PaintMultiSample *sample)
{
	if (!d->pm4_depth_clear_enabled)
		return ATI_RAGE128_DEPTH_CLEAR_REJECTED;
	auto reject = [d](AtiRage128PM4DepthClearRejectReason reason) {
		d->pm4_depth_clear_rejected++;
		d->pm4_depth_clear_reject_reason[reason]++;
	};
	/* Clean-room generalized op=9a PAINT_MULTI_CLIPPED_DST depth clear per
	 * ATI Rage 128 Pro register contract and live Mac OS 9.2.2 captures
	 * (Photoshop 640x480 16-bpp tiled 0x12f033da & Graphing Calculator
	 * 576px linear 32-bpp 0x12f036da). Non-Z paints (!z_exact), c003/c004
	 * packets, invalid GUI/ROP/datatype/color, or OOB clip/rect fail closed. */
	if (sample == NULL ||
	    sample->family != ATI_RAGE128_PAINT_MULTI_CLIPPED_DST ||
	    sample->header != 0xc0069a00u || sample->packet_words != 8u ||
	    (sample->raw_valid & 0x7fu) != 0x7fu) {
		reject(ATI_RAGE128_DEPTH_CLEAR_REJECT_LAYOUT);
		return ATI_RAGE128_DEPTH_CLEAR_REJECTED;
	}
	if (!sample->dst_valid || !sample->z_valid || sample->z_pitch == 0u) {
		reject(ATI_RAGE128_DEPTH_CLEAR_REJECT_STATE);
		return ATI_RAGE128_DEPTH_CLEAR_REJECTED;
	}
	if (sample->gui != 0x12f033dau && sample->gui != 0x12f036dau) {
		reject(ATI_RAGE128_DEPTH_CLEAR_REJECT_GUI);
		return ATI_RAGE128_DEPTH_CLEAR_REJECTED;
	}
	if (!sample->z_exact) {
		reject(ATI_RAGE128_DEPTH_CLEAR_REJECT_DESCRIPTOR);
		return ATI_RAGE128_DEPTH_CLEAR_REJECTED;
	}
	const uint32_t clip_left = sample->clip_tl & 0xffffu;
	const uint32_t clip_top = sample->clip_tl >> 16u;
	const uint32_t clip_right = sample->clip_br & 0xffffu;
	const uint32_t clip_bottom = sample->clip_br >> 16u;
	if ((sample->clip_tl & 0xc000c000u) != 0u ||
	    (sample->clip_br & 0xc000c000u) != 0u ||
	    clip_left > clip_right || clip_top > clip_bottom ||
	    clip_right >= sample->z_pitch) {
		reject(ATI_RAGE128_DEPTH_CLEAR_REJECT_CLIP);
		return ATI_RAGE128_DEPTH_CLEAR_REJECTED;
	}
	const uint32_t clear_bytes = sample->gui == 0x12f036dau ? 4u : 2u;
	const bool valid_color = clear_bytes == 2u
	    ? (sample->color == 0xffffffffu || sample->color == 0x0000ffffu ||
	       sample->color == 0x00000000u)
	    : (sample->color == 0xffffffffu || sample->color == 0x00ffffffu ||
	       sample->color == 0x00000000u);
	if (!valid_color) {
		reject(ATI_RAGE128_DEPTH_CLEAR_REJECT_COLOR);
		return ATI_RAGE128_DEPTH_CLEAR_REJECTED;
	}
	const uint32_t clear_depth = clear_bytes == 2u
	    ? (sample->color & 0xffffu) : sample->color;
	if (sample->width == 0u || sample->height == 0u ||
	    sample->x > 0x3fffu || sample->y > 0x3fffu ||
	    sample->width > 0x3fffu || sample->height > 0x3fffu ||
	    (uint32_t)sample->x + sample->width > sample->z_pitch) {
		reject(ATI_RAGE128_DEPTH_CLEAR_REJECT_RECT);
		return ATI_RAGE128_DEPTH_CLEAR_REJECTED;
	}
	const uint32_t eff_left = sample->x > clip_left ? sample->x : clip_left;
	const uint32_t eff_top = sample->y > clip_top ? sample->y : clip_top;
	const uint32_t rect_right = (uint32_t)sample->x + sample->width;
	const uint32_t rect_bottom = (uint32_t)sample->y + sample->height;
	const uint32_t eff_right = rect_right < clip_right + 1u
	    ? rect_right : clip_right + 1u;
	const uint32_t eff_bottom = rect_bottom < clip_bottom + 1u
	    ? rect_bottom : clip_bottom + 1u;
	if (eff_left >= eff_right || eff_top >= eff_bottom) {
		reject(ATI_RAGE128_DEPTH_CLEAR_REJECT_RECT);
		return ATI_RAGE128_DEPTH_CLEAR_REJECTED;
	}
	const uint16_t eff_x = (uint16_t)eff_left;
	const uint16_t eff_y = (uint16_t)eff_top;
	const uint16_t eff_w = (uint16_t)(eff_right - eff_left);
	const uint16_t eff_h = (uint16_t)(eff_bottom - eff_top);
	AtiRage128ProbeDepthClearDisposition disposition =
	    ATI_RAGE128_DEPTH_CLEAR_REJECTED;
	if (d->pm4_depth_clear != NULL) {
		disposition = d->pm4_depth_clear(d->pm4_depth_clear_opaque,
		    sample->dst_base, sample->dst_pitch, clear_bytes,
		    sample->dst_tiled != 0u, eff_x, eff_y, eff_w, eff_h,
		    clear_depth);
	} else if (clear_bytes == 2u && d->pm4_depth_clear16 != NULL) {
		disposition = d->pm4_depth_clear16(d->pm4_depth_clear16_opaque,
		    sample->dst_base, sample->dst_pitch,
		    sample->dst_tiled != 0u, eff_x, eff_y, eff_w, eff_h,
		    (uint16_t)clear_depth);
	}
	if (disposition == ATI_RAGE128_DEPTH_CLEAR_REJECTED) {
		reject(ATI_RAGE128_DEPTH_CLEAR_REJECT_SINK);
		return disposition;
	}
	d->pm4_depth_clear_accepted++;
	return disposition;
}

static inline uint8_t pm4_paint_artifact_overlap(uint32_t default_pitch,
                                                uint32_t left, uint32_t top,
                                                uint32_t right, uint32_t bottom)
{
	/* The paired #863 captures present either native 640x480 or Rage128's
	 * measured 800x600 PixMap nearest-scaled into 640x480. Select only those two
	 * exact pitch contracts; an unknown mode must not manufacture overlap. */
	static const uint16_t host_boxes[2][4] = {
		{335u, 68u, 367u, 113u}, {333u, 169u, 359u, 230u}
	};
	static const uint16_t rage_boxes[2][4] = {
		{418u, 85u, 459u, 142u}, {416u, 211u, 449u, 288u}
	};
	const uint16_t (*boxes)[4] = default_pitch == 0x50u ? host_boxes
	    : default_pitch == 0x68u ? rage_boxes : NULL;
	if (boxes == NULL || left >= right || top >= bottom)
		return 0u;
	uint8_t overlap = 0u;
	for (unsigned i = 0; i < 2u; ++i)
		if (left < boxes[i][2] && right > boxes[i][0] &&
		    top < boxes[i][3] && bottom > boxes[i][1])
			overlap |= (uint8_t)(1u << i);
	return overlap;
}

unsigned AtiRage128GuiDstBpp(uint32_t gui)
{
	switch ((gui >> 8) & 0xfu) {
	case 2u: return 8u;
	case 3u: return 15u;
	case 4u: return 16u;
	case 6u: return 32u;
	default: return 0u;
	}
}

static const char *const k2DRejectReason[ATI_RAGE128_2D_REJECT_REASON_COUNT] = {
	"state", "gui", "color", "rect", "sink", "layout", "shape", "unimplemented"
};

/* #2660: count one refused 2D operation in its (op, reason, gui, pitch,
 * words) bucket and print the first occurrence of each bucket live, so a
 * user-visible drawing gap can be tied to the exact refused operation without
 * an exit-time dump. Rate limit: one line per distinct bucket, at most
 * ATI_RAGE128_2D_REJECT_KEYS lines per hardware generation. */
static void pm4_note_2d_reject(AtiRage128ProbeDevice *d, uint8_t opcode,
                               uint8_t reason, uint32_t gui, uint32_t pitch,
                               uint32_t words)
{
	for (uint32_t i = 0; i < d->pm4_2d_reject_ledger_used; ++i) {
		AtiRage128TwoDReject &r = d->pm4_2d_reject_ledger[i];
		if (r.opcode == opcode && r.reason == reason && r.gui == gui &&
		    r.pitch == pitch && r.words == words) {
			r.count++;
			return;
		}
	}
	if (d->pm4_2d_reject_ledger_used >= ATI_RAGE128_2D_REJECT_KEYS) {
		d->pm4_2d_reject_ledger_dropped++;
		return;
	}
	AtiRage128TwoDReject &r =
	    d->pm4_2d_reject_ledger[d->pm4_2d_reject_ledger_used++];
	r.opcode = opcode;
	r.reason = reason;
	r.gui = gui;
	r.pitch = pitch;
	r.words = words;
	r.count = 1u;
	/* Seventeen words hold all of CNTL_SCALING (0x96), whose
	 * steps and rectangle come last. Each word prints as at most ",%08x". */
	const uint32_t raw_words = 17u;
	char raw[raw_words * 9u + 1u];
	size_t raw_used = 0;
	raw[0] = 0;
	for (uint32_t i = 0; i < words && i < raw_words; ++i) {
		uint32_t w = 0u;
		if (!pm4_read_word(d, d->pm4_indoff + (d->pm4_2d_reject_cursor + i) * 4u, &w))
			break;
		raw_used += (size_t)snprintf(raw + raw_used, sizeof(raw) - raw_used,
		                             "%s%08x", i ? "," : "", w);
		if (raw_used >= sizeof(raw))
			break;
	}
	fprintf(stderr, "[ATI-2D] reject reason=%s op=%02x bpp=%u pitch=%u "
	        "gui=%08x words=%u raw=[%s] (first of bucket; totals at exit)\n",
	        k2DRejectReason[reason < ATI_RAGE128_2D_REJECT_REASON_COUNT
	                        ? reason : ATI_RAGE128_2D_REJECT_UNIMPLEMENTED],
	        opcode, AtiRage128GuiDstBpp(gui), pitch, gui, words, raw);
}

static uint8_t pm4_paint_reject_code(uint16_t reasons)
{
	if (reasons & ATI_RAGE128_PAINT_REASON_LAYOUT) return ATI_RAGE128_2D_REJECT_LAYOUT;
	if (reasons & (ATI_RAGE128_PAINT_REASON_STATE_MISSING |
	               ATI_RAGE128_PAINT_REASON_STATE_VALUE))
		return ATI_RAGE128_2D_REJECT_STATE;
	if (reasons & ATI_RAGE128_PAINT_REASON_GUI) return ATI_RAGE128_2D_REJECT_GUI;
	if (reasons & ATI_RAGE128_PAINT_REASON_COLOR) return ATI_RAGE128_2D_REJECT_COLOR;
	if (reasons & ATI_RAGE128_PAINT_REASON_RECT) return ATI_RAGE128_2D_REJECT_RECT;
	return ATI_RAGE128_2D_REJECT_SINK;
}

/* RRG 3-174 / SDG SETTINGS F-14: these GUI bits change the register file
 * when written. A later Type-0 CLR_CMP/DP_WRITE_MSK write takes precedence.
 * Treating the bits as permanent disables loses the Ps driver's four-pass
 * selection inversion, which tags original white pixels in the high byte. */
static void r2d_gui_write(AtiRage128ProbeDevice *d, uint32_t gui)
{
	if (gui & (1u << 28)) d->r2d_cmp_control &= ~0x707u;
	if (gui & (1u << 30)) {
		d->r2d_write_mask = 0xffffffffu;
		d->r2d_cmp_mask = 0xffffffffu;
		d->r2d_cmp_valid |= 1u << 3;
	}
}

static bool pm4_apply_aux_clip(const AtiRage128ProbeDevice *d, uint32_t gui,
                               uint32_t *clip_left, uint32_t *clip_top,
                               uint32_t *clip_right, uint32_t *clip_bottom)
{
	if ((gui & (1u << 29)) != 0u || d->r2d_sc_valid == 0u)
		return true;
	if (d->r2d_sc_valid != 0x0fu)
		return false;
	if ((d->r2d_sc_left & 0xffffc000u) != 0u ||
	    (d->r2d_sc_right & 0xffffc000u) != 0u ||
	    (d->r2d_sc_top & 0xffffc000u) != 0u ||
	    (d->r2d_sc_bottom & 0xffffc000u) != 0u ||
	    d->r2d_sc_left > d->r2d_sc_right ||
	    d->r2d_sc_top > d->r2d_sc_bottom)
		return false;
	if (d->r2d_sc_left > *clip_left) *clip_left = d->r2d_sc_left;
	if (d->r2d_sc_top > *clip_top) *clip_top = d->r2d_sc_top;
	const uint32_t aux_r = d->r2d_sc_right + 1u;
	const uint32_t aux_b = d->r2d_sc_bottom + 1u;
	if (aux_r < *clip_right) *clip_right = aux_r;
	if (aux_b < *clip_bottom) *clip_bottom = aux_b;
	return true;
}

static bool pm4_default_clip(const AtiRage128ProbeDevice *, uint32_t,
                             uint32_t *, uint32_t *);

/* #2660: one generalised 2D rectangle operation, decoded by fields as QEMU's
 * ati_2d_blt() does (see ati_r128_2d.h for the field map and the oracle).
 * Shared by the Type-0 DST_HEIGHT_WIDTH trigger and the BITBLT (0x92)
 * packet. Executes exactly two ROP families on the DEFAULT_OFFSET/PITCH
 * surface:
 *   - PATCOPY (0xf0) with a solid brush: destination color compare and
 *     DP_WRITE_MSK apply when the VRAM sink is bound (#2679);
 *   - SRCCOPY (0xcc) from memory with a colour source of the same depth:
 *     screen-to-screen copy, overlap-safe in the copy sink.
 * Deliberate limits, each a named reject so a log says which one fired:
 *   - only flags 0 (default pitch/offset and default scissor) -> "gui". Explicit
 *     pitch/offset words and scissors are not in this register file;
 *   - no other ROPs, no mono/pattern brushes, no host-data source -> "gui";
 *   - DP_CNTL must have been authored (its reset direction is right-to-left,
 *     which would silently move every rectangle) -> "state";
 *   - rectangles must lie inside the stride; the sinks bound VRAM -> "rect".
 * Returns the ledger reject code, or -1 when executed. */
static int r2d_execute_rect(AtiRage128ProbeDevice *d, uint32_t gui,
                            uint32_t dst_y_x, uint32_t src_y_x,
                            bool src_valid, uint32_t height_width,
                            uint32_t *pitch_out)
{
	*pitch_out = 0u;
	const uint32_t pitch = ati_r128_default_pitch_pixels(
	    d->pm4_default_offset_valid, d->pm4_default_offset,
	    d->pm4_default_pitch_valid, d->pm4_default_pitch);
	*pitch_out = pitch;
	if (pitch == 0u || (d->r2d_valid & (1u << 4)) == 0u)
		return ATI_RAGE128_2D_REJECT_STATE;
	const uint32_t bpp = ati_r128_gui_bytes_per_pixel(gui);
	const uint32_t rop = ati_r128_gui_rop(gui);
	if (ati_r128_gui_flags(gui) != 0u || bpp == 0u)
		return ATI_RAGE128_2D_REJECT_GUI;
	const bool fill = rop == ATI_R128_ROP_PATCOPY &&
	    ati_r128_gui_brush(gui) == ATI_R128_GUI_BRUSH_SOLID;
	const bool copy = rop == ATI_R128_ROP_SRCCOPY &&
	    ati_r128_gui_source(gui) == ATI_R128_SOURCE_MEMORY &&
	    ati_r128_gui_src_type(gui) == ATI_R128_SRC_DATATYPE_COLOR;
	if (!fill && !copy)
		return ATI_RAGE128_2D_REJECT_GUI;
	/* RRG 3-139/147: source and destination coordinates are signed 14-bit.
	 * This lane supports only nonnegative coordinates. Reject sign/reserved
	 * bits before unsigned origin arithmetic can turn -8192 into row 57344.
	 * Fill operations do not consume the source coordinate register. */
	if ((dst_y_x & 0xe000e000u) != 0u ||
	    (copy && src_valid && (src_y_x & 0xe000e000u) != 0u))
		return ATI_RAGE128_2D_REJECT_RECT;
	const uint32_t width = height_width & 0xffffu;
	const uint32_t height = height_width >> 16;
	uint32_t left = 0u, top = 0u, src_left = 0u, src_top = 0u;
	if (width == 0u || height == 0u || height > ATI_R128_2D_MAX_HEIGHT ||
	    !ati_r128_rect_origin(d->r2d_dp_cntl, dst_y_x & 0xffffu, dst_y_x >> 16,
	                          width, height, &left, &top) ||
	    (uint64_t)left + width > pitch)
		return ATI_RAGE128_2D_REJECT_RECT;
	uint32_t clip_right = 0u, clip_bottom = 0u;
	if (!pm4_default_clip(d, pitch, &clip_right, &clip_bottom))
		return ATI_RAGE128_2D_REJECT_STATE;
	/* RRG 3-172: flags 0 selects the default destination scissor. Clip only
	 * after DP_CNTL has converted reverse origins using the original extent;
	 * otherwise clipping moves a backwards copy instead of trimming its edge.
	 * This remains the positive, origin-zero default-scissor lane, not support
	 * for explicit or negative scissors. */
	const uint32_t clipped_width = left < clip_right
	    ? (width < clip_right - left ? width : clip_right - left) : 0u;
	const uint32_t clipped_height = top < clip_bottom
	    ? (height < clip_bottom - top ? height : clip_bottom - top) : 0u;
	if (fill) {
		uint32_t color = 0u;
		if ((d->r2d_valid & (1u << 3)) == 0u)
			return ATI_RAGE128_2D_REJECT_STATE;
		if (!ati_r128_brush_color(bpp, d->r2d_brush_frgd, &color))
			return ATI_RAGE128_2D_REJECT_COLOR;
		if (!ati_r128_dst_compare_supported(d->r2d_cmp_control))
			return ATI_RAGE128_2D_REJECT_GUI;
		if (clipped_width == 0u || clipped_height == 0u) return -1;
		if (d->raster_vram != NULL) {
			uint8_t *vram = NULL;
			size_t size = 0u;
			if (!pm4_get_raster_vram(d, &vram, &size) ||
			    !ati_r128_raster_extent_ok(size,
			        d->pm4_default_offset, pitch, bpp, left, top, clipped_width, clipped_height))
				return ATI_RAGE128_2D_REJECT_SINK;
			/* Scanout ignores the high byte, but the drawing engine must keep
			 * it: selection pass 2 stores 0x80000000 and pass 4 compares it.
			 * This preserves guest-authored color, including black, without
			 * changing PRAM or the software QuickDraw result. */
			if (bpp == 4u) color = d->r2d_brush_frgd;
			const uint32_t mask = d->r2d_write_mask & ati_r128_pixel_mask(bpp);
			for (uint32_t y = 0u; y < clipped_height; ++y) {
				uint8_t *p = vram + d->pm4_default_offset +
				    ((uint64_t)(top + y) * pitch + left) * bpp;
				for (uint32_t x = 0u; x < clipped_width; ++x, p += bpp) {
					const uint32_t dst = ati_r128_load_pixel(p, bpp);
					const bool eq = ((dst ^ d->r2d_cmp_dst) & d->r2d_cmp_mask &
					                 ati_r128_pixel_mask(bpp)) == 0u;
					if (d->r2d_cmp_control == 0x100u ||
					    (d->r2d_cmp_control == 0x400u && !eq) ||
					    (d->r2d_cmp_control == 0x500u && eq)) continue;
					ati_r128_store_pixel(p, bpp, (dst & ~mask) | (color & mask));
				}
			}
			return -1;
		}
		/* Old callback-only fixtures cannot implement compare/masked writes.
		 * Keep their plain-fill seam, but never report a masked fill executed. */
		if (d->r2d_cmp_control != 0u || d->r2d_write_mask != 0xffffffffu)
			return ATI_RAGE128_2D_REJECT_SINK;
		if (d->fill_any == NULL ||
		    !d->fill_any(d->fill_any_opaque, d->pm4_default_offset, pitch, bpp,
		                 left, top, clipped_width, clipped_height, color))
			return ATI_RAGE128_2D_REJECT_SINK;
		return -1;
	}
	if (d->r2d_cmp_control != 0u || d->r2d_write_mask != 0xffffffffu)
		return ATI_RAGE128_2D_REJECT_GUI;
	if (!src_valid ||
	    !ati_r128_rect_origin(d->r2d_dp_cntl, src_y_x & 0xffffu, src_y_x >> 16,
	                          width, height, &src_left, &src_top) ||
	    (uint64_t)src_left + width > pitch)
		return ATI_RAGE128_2D_REJECT_RECT;
	if (clipped_width == 0u || clipped_height == 0u) return -1;
	if (d->copy32 == NULL ||
	    !d->copy32(d->copy32_opaque, d->pm4_default_offset, pitch,
	               d->pm4_default_offset, pitch, bpp, src_left, src_top,
	               left, top, clipped_width, clipped_height))
		return ATI_RAGE128_2D_REJECT_SINK;
	return -1;
}

/* Type-0 packets write registers one dword at a time; real hardware starts a
 * 2D operation when DST_HEIGHT_WIDTH is written. Latch the operands the
 * generalised engine consumes and run it on that trigger. */
static void r2d_type0_write(AtiRage128ProbeDevice *d, uint32_t reg, uint32_t value,
                            uint32_t packet_words)
{
	switch (reg) {
	case ATI_RAGE128_DEFAULT_OFFSET:
		d->pm4_default_offset = value; d->pm4_default_offset_valid = true; return;
	case ATI_RAGE128_DEFAULT_PITCH:
		d->pm4_default_pitch = value; d->pm4_default_pitch_valid = true; return;
	case ATI_RAGE128_DEFAULT_SC_BOTTOM_RIGHT:
		d->pm4_default_sc_bottom_right = value; d->pm4_default_sc_valid = true; return;
	case 0x146cu:
		d->r2d_gui = value; d->r2d_valid |= 1u << 0;
		r2d_gui_write(d, value); return; /* DP_GUI_MASTER_CNTL */
	case 0x15c0u: d->r2d_cmp_control = value; d->r2d_cmp_valid |= 1u << 0; return;
	case 0x15c4u: d->r2d_cmp_src = value; d->r2d_cmp_valid |= 1u << 1; return;
	case 0x15c8u: d->r2d_cmp_dst = value; d->r2d_cmp_valid |= 1u << 2; return;
	case 0x15ccu: d->r2d_cmp_mask = value; d->r2d_cmp_valid |= 1u << 3; return;
	case ATI_RAGE128_SC_LEFT: d->r2d_sc_left = value; d->r2d_sc_valid |= 1u << 0; return;
	case ATI_RAGE128_SC_RIGHT: d->r2d_sc_right = value; d->r2d_sc_valid |= 1u << 1; return;
	case ATI_RAGE128_SC_TOP: d->r2d_sc_top = value; d->r2d_sc_valid |= 1u << 2; return;
	case ATI_RAGE128_SC_BOTTOM: d->r2d_sc_bottom = value; d->r2d_sc_valid |= 1u << 3; return;
	case ATI_RAGE128_SC_TOP_LEFT:
		d->r2d_sc_left = value & 0xffffu;
		d->r2d_sc_top = value >> 16;
		d->r2d_sc_valid |= (1u << 0) | (1u << 2);
		return;
	case ATI_RAGE128_SC_BOTTOM_RIGHT:
		d->r2d_sc_right = value & 0xffffu;
		d->r2d_sc_bottom = value >> 16;
		d->r2d_sc_valid |= (1u << 1) | (1u << 3);
		return;
	case 0x16ccu: d->r2d_write_mask = value; return;
	case 0x1438u: d->r2d_dst_y_x = value; d->r2d_valid |= 1u << 1; return; /* DST_Y_X */
	case 0x1434u: d->r2d_src_y_x = value; d->r2d_valid |= 1u << 2; return; /* SRC_Y_X */
	case 0x147cu: d->r2d_brush_frgd = value; d->r2d_valid |= 1u << 3; return; /* DP_BRUSH_FRGD_CLR */
	case 0x16c0u: d->r2d_dp_cntl = value; d->r2d_valid |= 1u << 4; return; /* DP_CNTL */
	case 0x143cu: break;                                                    /* DST_HEIGHT_WIDTH */
	default: return;
	}
	if (!d->pm4_2d_general)
		return;
	uint32_t pitch = 0u;
	int reason = ATI_RAGE128_2D_REJECT_STATE;
	if ((d->r2d_valid & 3u) == 3u)
		reason = r2d_execute_rect(d, d->r2d_gui, d->r2d_dst_y_x, d->r2d_src_y_x,
		                          (d->r2d_valid & (1u << 2)) != 0u, value, &pitch);
	if (reason < 0) {
		d->r2d_trigger_accepted++;
		return;
	}
	d->r2d_trigger_rejected++;
	/* op=00 in the ledger names this Type-0 trigger (no Type-3 opcode). */
	pm4_note_2d_reject(d, 0x00u, (uint8_t)reason, d->r2d_gui, pitch, packet_words);
}

static void pm4_record_paint_decision(
    AtiRage128ProbeDevice *d, AtiRage128PM4PaintDecision *event,
    bool accepted)
{
	event->seq = ++d->pm4_paint_decision_seq;
	event->decision = accepted ? 2u : 1u;
	if (accepted) {
		const uint64_t total = d->pm4_paint_accept_total++;
		d->pm4_paint_accepts[
		    total % ATI_RAGE128_PM4_PAINT_DECISION_SLOTS] = *event;
	} else {
		const uint64_t total = d->pm4_paint_reject_total++;
		d->pm4_paint_rejects[
		    total % ATI_RAGE128_PM4_PAINT_DECISION_SLOTS] = *event;
		if ((event->reasons & ATI_RAGE128_PAINT_REASON_READ) == 0u)
			pm4_note_2d_reject(d, 0x91u, pm4_paint_reject_code(event->reasons),
			                   event->gui, event->default_pitch * 8u,
			                   event->packet_words);
	}
	/* The callback observes the already-committed decision. It cannot accept a
	 * packet or touch VRAM; this keeps action correlation diagnostic-only and
	 * prevents a correlated reject from becoming guessed execution. */
	if (d->pm4_paint_decision_fn != NULL)
		d->pm4_paint_decision_fn(d->pm4_paint_decision_opaque, event);
}

/* #2660: the default scissor clip a GUI with flags 0 draws through (QEMU
 * ati.c: sc_left/top = 0, sc_right/bottom = DEFAULT_SC_BOTTOM_RIGHT,
 * inclusive). Without an authored default scissor the clip is the stride and
 * the engine's height bound. False for a scissor with sign/reserved bits set:
 * RRG fields are signed 14-bit and a negative value is not guessed into a
 * wide clip. */
static bool pm4_default_clip(const AtiRage128ProbeDevice *d, uint32_t pitch,
                             uint32_t *right, uint32_t *bottom)
{
	*right = pitch;
	*bottom = ATI_R128_2D_MAX_HEIGHT;
	if (!d->pm4_default_sc_valid)
		return true;
	if ((d->pm4_default_sc_bottom_right & 0xe000e000u) != 0u)
		return false;
	const uint32_t r = (d->pm4_default_sc_bottom_right & 0x1fffu) + 1u;
	const uint32_t b = ((d->pm4_default_sc_bottom_right >> 16) & 0x1fffu) + 1u;
	if (r < *right) *right = r;
	if (b < *bottom) *bottom = b;
	return true;
}

/* RRG 3-172: GUI bit 2 clear loads the default scissor into the SOURCE scissor;
 * only bit 3 governs the destination. The copy packets intersect it with an
 * explicit destination scissor anyway, and keep doing so here because they were
 * accepted that way. CNTL_SCALING passes false for default_sc_clips_explicit_dst
 * so that a destination with its own scissor is clipped by that alone. */
static bool pm4_decode_2d_opt_settings(
    AtiRage128ProbeDevice *d, uint32_t cursor, uint32_t gui,
    uint32_t *setting_words_out,
    uint32_t *src_offset_out, uint32_t *src_pitch_out,
    uint32_t *dst_offset_out, uint32_t *dst_pitch_out,
    uint32_t *clip_left_out, uint32_t *clip_top_out,
    uint32_t *clip_right_out, uint32_t *clip_bottom_out,
    int *reject_reason_out, bool default_sc_clips_explicit_dst = true)
{
	const uint32_t flags = ati_r128_gui_flags(gui);
	uint32_t idx = 2u;
	uint32_t src_offset = 0u, src_pitch = 0u;
	uint32_t dst_offset = 0u, dst_pitch = 0u;
	bool use_def_src = (flags & 1u) == 0u;
	bool use_def_dst = (flags & 2u) == 0u;
	uint32_t def_pitch = 0u;
	if (use_def_src || use_def_dst) {
		def_pitch = ati_r128_default_pitch_pixels(
		    d->pm4_default_offset_valid, d->pm4_default_offset,
		    d->pm4_default_pitch_valid, d->pm4_default_pitch);
		if (def_pitch == 0u) {
			*reject_reason_out = ATI_RAGE128_2D_REJECT_STATE;
			return true;
		}
		if (use_def_src) {
			src_offset = d->pm4_default_offset;
			src_pitch = def_pitch;
		}
		if (use_def_dst) {
			dst_offset = d->pm4_default_offset;
			dst_pitch = def_pitch;
		}
	}
	if ((flags & 1u) != 0u) {
		uint32_t packed = 0u;
		if (!pm4_read_word(d, d->pm4_indoff + (cursor + idx++) * 4u, &packed)) {
			d->pm4_gart_failures++;
			return false;
		}
		src_pitch = ((packed >> 21u) & 0x03ffu) * 8u;
		src_offset = (packed & 0x001fffffu) * 32u;
		if ((packed & 0x80000000u) != 0u || src_pitch == 0u ||
		    src_pitch > ATI_R128_2D_MAX_PITCH_PIXELS) {
			*reject_reason_out = ATI_RAGE128_2D_REJECT_SHAPE;
			return true;
		}
	}
	if ((flags & 2u) != 0u) {
		uint32_t packed = 0u;
		if (!pm4_read_word(d, d->pm4_indoff + (cursor + idx++) * 4u, &packed)) {
			d->pm4_gart_failures++;
			return false;
		}
		dst_pitch = ((packed >> 21u) & 0x03ffu) * 8u;
		dst_offset = (packed & 0x001fffffu) * 32u;
		if ((packed & 0x80000000u) != 0u || dst_pitch == 0u ||
		    dst_pitch > ATI_R128_2D_MAX_PITCH_PIXELS) {
			*reject_reason_out = ATI_RAGE128_2D_REJECT_SHAPE;
			return true;
		}
	}
	uint32_t clip_left = 0u, clip_top = 0u;
	uint32_t clip_right = dst_pitch, clip_bottom = ATI_R128_2D_MAX_HEIGHT;
	if ((flags & 4u) != 0u) {
		uint32_t def_sc = 0u;
		if (!pm4_read_word(d, d->pm4_indoff + (cursor + idx++) * 4u, &def_sc)) {
			d->pm4_gart_failures++;
			return false;
		}
		if ((def_sc & 0xe000e000u) != 0u) {
			*reject_reason_out = ATI_RAGE128_2D_REJECT_RECT;
			return true;
		}
		const uint32_t r = (def_sc & 0x1fffu) + 1u;
		const uint32_t b = ((def_sc >> 16u) & 0x1fffu) + 1u;
		if (r < clip_right) clip_right = r;
		if (b < clip_bottom) clip_bottom = b;
	} else if (((flags & 8u) == 0u || default_sc_clips_explicit_dst) &&
	           !pm4_default_clip(d, dst_pitch, &clip_right, &clip_bottom)) {
		*reject_reason_out = ATI_RAGE128_2D_REJECT_STATE;
		return true;
	}
	if ((flags & 8u) != 0u) {
		uint32_t sc_tl = 0u, sc_br = 0u;
		if (!pm4_read_word(d, d->pm4_indoff + (cursor + idx++) * 4u, &sc_tl) ||
		    !pm4_read_word(d, d->pm4_indoff + (cursor + idx++) * 4u, &sc_br)) {
			d->pm4_gart_failures++;
			return false;
		}
		if ((sc_tl & 0xe000e000u) != 0u || (sc_br & 0xe000e000u) != 0u) {
			*reject_reason_out = ATI_RAGE128_2D_REJECT_RECT;
			return true;
		}
		const uint32_t l = sc_tl & 0x1fffu;
		const uint32_t t = (sc_tl >> 16u) & 0x1fffu;
		const uint32_t r = (sc_br & 0x1fffu) + 1u;
		const uint32_t b = ((sc_br >> 16u) & 0x1fffu) + 1u;
		if (l >= r || t >= b) {
			*reject_reason_out = ATI_RAGE128_2D_REJECT_RECT;
			return true;
		}
		if (l > clip_left) clip_left = l;
		if (t > clip_top) clip_top = t;
		if (r < clip_right) clip_right = r;
		if (b < clip_bottom) clip_bottom = b;
	} else if (!pm4_apply_aux_clip(d, gui, &clip_left, &clip_top,
	                               &clip_right, &clip_bottom)) {
		*reject_reason_out = ATI_RAGE128_2D_REJECT_STATE;
		return true;
	}
	*setting_words_out = idx;
	*src_offset_out = src_offset;
	*src_pitch_out = src_pitch;
	*dst_offset_out = dst_offset;
	*dst_pitch_out = dst_pitch;
	*clip_left_out = clip_left;
	*clip_top_out = clip_top;
	*clip_right_out = clip_right;
	*clip_bottom_out = clip_bottom;
	*reject_reason_out = -1;
	return true;
}

static bool pm4_execute_2d_copy_general(AtiRage128ProbeDevice *d, uint32_t cursor,
                                        uint32_t packet_words, bool have_gui,
                                        uint32_t prefetched_gui)
{
	uint32_t gui = 0u;
	if (packet_words < 2u) {
		d->pm4_2d_copy_rejected++;
		pm4_note_2d_reject(d, 0x9bu, ATI_RAGE128_2D_REJECT_LAYOUT, 0u, 0u, packet_words);
		return true;
	}
	if (have_gui) {
		gui = prefetched_gui;
	} else if (!pm4_read_word(d, d->pm4_indoff + (cursor + 1u) * 4u, &gui)) {
		d->pm4_gart_failures++;
		return false;
	}
	const uint32_t bpp = ati_r128_gui_copy_bytes_per_pixel(gui);
	const uint32_t rop = ati_r128_gui_rop(gui);
	const uint32_t flags = ati_r128_gui_flags(gui);
	const uint32_t opt_words = ((flags & 1u) ? 1u : 0u) + ((flags & 2u) ? 1u : 0u) +
	    ((flags & 4u) ? 1u : 0u) + ((flags & 8u) ? 2u : 0u);
	const uint32_t rect_word = 2u + opt_words;
	if (bpp == 0u || rop != ATI_R128_ROP_SRCCOPY ||
	    ati_r128_gui_brush(gui) != ATI_R128_GUI_BRUSH_NONE ||
	    ati_r128_gui_source(gui) != ATI_R128_SOURCE_MEMORY ||
	    ati_r128_gui_src_type(gui) != ATI_R128_SRC_DATATYPE_COLOR ||
	    (gui & 0xd0000000u) != 0x50000000u) {
		d->pm4_2d_copy_rejected++;
		pm4_note_2d_reject(d, 0x9bu, ATI_RAGE128_2D_REJECT_GUI, gui, 0u, packet_words);
		return true;
	}
	if (packet_words < rect_word + 3u ||
	    (packet_words - rect_word) % 3u != 0u ||
	    (packet_words - rect_word) / 3u > ATI_RAGE128_PM4_PAINT_MAX_RECTS) {
		d->pm4_2d_copy_rejected++;
		pm4_note_2d_reject(d, 0x9bu, ATI_RAGE128_2D_REJECT_LAYOUT, gui, 0u, packet_words);
		return true;
	}
	uint32_t setting_end = 0u, src_offset = 0u, src_pitch = 0u;
	uint32_t dst_offset = 0u, dst_pitch = 0u;
	uint32_t clip_left = 0u, clip_top = 0u, clip_right = 0u, clip_bottom = 0u;
	int reason = -1;
	if (!pm4_decode_2d_opt_settings(d, cursor, gui, &setting_end,
	        &src_offset, &src_pitch, &dst_offset, &dst_pitch,
	        &clip_left, &clip_top, &clip_right, &clip_bottom, &reason))
		return false;
	if (reason >= 0) {
		d->pm4_2d_copy_rejected++;
		pm4_note_2d_reject(d, 0x9bu, (uint8_t)reason, gui, dst_pitch, packet_words);
		return true;
	}
	uint8_t *vram = NULL;
	size_t vram_size = 0u;
	const bool have_vram = pm4_get_raster_vram(d, &vram, &vram_size);
	if (!have_vram && d->copy32 == NULL) {
		d->pm4_2d_copy_rejected++;
		pm4_note_2d_reject(d, 0x9bu, ATI_RAGE128_2D_REJECT_SINK, gui, dst_pitch, packet_words);
		return true;
	}
	const uint32_t rects = (packet_words - rect_word) / 3u;
	struct ClippedBlitRect {
		uint32_t sx, sy, dx, dy, w, h;
	} clipped[ATI_RAGE128_PM4_PAINT_MAX_RECTS];
	uint32_t clipped_count = 0u;
	for (uint32_t i = 0u; i < rects; ++i) {
		uint32_t src_yx = 0u, dst_yx = 0u, wh = 0u;
		const uint32_t wbase = cursor + setting_end + i * 3u;
		if (!pm4_read_word(d, d->pm4_indoff + wbase * 4u, &src_yx) ||
		    !pm4_read_word(d, d->pm4_indoff + (wbase + 1u) * 4u, &dst_yx) ||
		    !pm4_read_word(d, d->pm4_indoff + (wbase + 2u) * 4u, &wh)) {
			d->pm4_gart_failures++;
			return false;
		}
		if ((src_yx & 0xe000e000u) != 0u || (dst_yx & 0xe000e000u) != 0u) {
			d->pm4_2d_copy_rejected++;
			pm4_note_2d_reject(d, 0x9bu, ATI_RAGE128_2D_REJECT_RECT, gui, dst_pitch, packet_words);
			return true;
		}
		const uint32_t sx = src_yx & 0xffffu, sy = src_yx >> 16u;
		const uint32_t dx = dst_yx & 0xffffu, dy = dst_yx >> 16u;
		const uint32_t w = wh >> 16u, h = wh & 0xffffu;
		if (w == 0u || h == 0u || h > ATI_R128_2D_MAX_HEIGHT ||
		    (uint64_t)sx + w > src_pitch || (uint64_t)dx + w > dst_pitch) {
			d->pm4_2d_copy_rejected++;
			pm4_note_2d_reject(d, 0x9bu, ATI_RAGE128_2D_REJECT_RECT, gui, dst_pitch, packet_words);
			return true;
		}
		const uint32_t cl = dx > clip_left ? dx : clip_left;
		const uint32_t ct = dy > clip_top ? dy : clip_top;
		const uint32_t cr = (dx + w) < clip_right ? (dx + w) : clip_right;
		const uint32_t cb = (dy + h) < clip_bottom ? (dy + h) : clip_bottom;
		if (cl >= cr || ct >= cb)
			continue;
		const uint32_t cw = cr - cl, ch = cb - ct;
		const uint32_t csx = sx + (cl - dx), csy = sy + (ct - dy);
		/* Two 4:2:2 pixels share one chroma pair. Test the edges left after
		 * clipping, since a scissor can split a pair too; what the chip does
		 * then is not known. */
		if (ati_r128_gui_dst_type(gui) == ATI_R128_TYPE_YUV422_YVYU &&
		    ((csx | cl | cw) & 1u) != 0u) {
			d->pm4_2d_copy_rejected++;
			pm4_note_2d_reject(d, 0x9bu, ATI_RAGE128_2D_REJECT_RECT, gui, dst_pitch, packet_words);
			return true;
		}
		if (have_vram &&
		    (!ati_r128_raster_extent_ok(vram_size, src_offset, src_pitch, bpp, csx, csy, cw, ch) ||
		     !ati_r128_raster_extent_ok(vram_size, dst_offset, dst_pitch, bpp, cl, ct, cw, ch))) {
			d->pm4_2d_copy_rejected++;
			pm4_note_2d_reject(d, 0x9bu, ATI_RAGE128_2D_REJECT_SINK, gui, dst_pitch, packet_words);
			return true;
		}
		clipped[clipped_count++] = {csx, csy, cl, ct, cw, ch};
	}
	for (uint32_t i = 0u; i < clipped_count; ++i) {
		const ClippedBlitRect &r = clipped[i];
		const bool ok = have_vram
		    ? ati_r128_raster_copy(vram, vram_size, src_offset, src_pitch,
		                           dst_offset, dst_pitch, bpp,
		                           r.sx, r.sy, r.dx, r.dy, r.w, r.h)
		    : d->copy32(d->copy32_opaque, src_offset, src_pitch,
		                dst_offset, dst_pitch, bpp,
		                r.sx, r.sy, r.dx, r.dy, r.w, r.h);
		if (!ok) {
			d->pm4_2d_copy_rejected++;
			pm4_note_2d_reject(d, 0x9bu, ATI_RAGE128_2D_REJECT_SINK, gui, dst_pitch, packet_words);
			return true;
		}
	}
	d->pm4_2d_copy_accepted++;
	return true;
}

/* CNTL_SCALING (0x96): stretch a packed YUV 4:2:2 surface onto the screen. This
 * is how iMovie 2.0.1 shows its preview on this adapter: 0x9b copies a field
 * between YUV surfaces, then this packet scales it into the window. The field
 * maps, and what is assumed about sampling and colour, are in ati_r128_2d.h and
 * ati_r128_raster.h.
 *
 * Only the measured 17-word form is drawn. Everything else is a named reject:
 * another length -> "layout"; another GUI word, including 8, 16 (RGB565) and
 * 24 bpp destinations -> "gui"; unexplained words that differ, a source named two ways,
 * tiled surfaces or overlapping surfaces -> "shape"; sizes, steps and
 * coordinates out of range -> "rect"; surfaces outside VRAM -> "sink".
 *
 * On the chip this also leaves 3D/scaler registers changed. Which ones is not
 * known, so the 3D state modelled here is left alone, as for the other 2D
 * packets. The default scissor these GUI bits load into the source scissor is
 * ignored: whether it limits a scaler's reads is not known, and iMovie's covers
 * the whole screen. Returns false only when the packet cannot be read. */
static bool pm4_execute_2d_scale(AtiRage128ProbeDevice *d, uint32_t cursor,
                                 uint32_t packet_words, uint32_t gui)
{
	const auto refuse = [&](uint8_t reason, uint32_t pitch) {
		d->pm4_2d_scale_rejected++;
		pm4_note_2d_reject(d, 0x96u, reason, gui, pitch, packet_words);
		return true;
	};
	/* Header, GUI, four SETTINGS words for flags 0xb, then the body. */
	const uint32_t body_word = 6u;
	if (packet_words != body_word + ATI_R128_SCALE_BODY_WORDS)
		return refuse(ATI_RAGE128_2D_REJECT_LAYOUT, 0u);
	if (!ati_r128_gui_yuv_scale_supported(gui))
		return refuse(ATI_RAGE128_2D_REJECT_GUI, 0u);
	AtiR128YuvScale s = {};
	uint32_t setting_end = 0u;
	int reason = -1;
	if (!pm4_decode_2d_opt_settings(d, cursor, gui, &setting_end,
	        &s.src_offset, &s.src_pitch, &s.dst_offset, &s.dst_pitch,
	        &s.clip_left, &s.clip_top, &s.clip_right, &s.clip_bottom, &reason,
	        false))
		return false;
	if (reason >= 0)
		return refuse((uint8_t)reason, s.dst_pitch);
	uint32_t body[ATI_R128_SCALE_BODY_WORDS];
	for (uint32_t i = 0u; i < ATI_R128_SCALE_BODY_WORDS; ++i) {
		if (!pm4_read_word(d, d->pm4_indoff +
		        (cursor + body_word + i) * 4u, &body[i])) {
			d->pm4_gart_failures++;
			return false;
		}
	}
	s.dst_type = ati_r128_gui_dst_type(gui);
	if (!ati_r128_decode_yuv_scale_body(body, &s))
		return refuse(ATI_RAGE128_2D_REJECT_SHAPE, s.dst_pitch);
	uint8_t *vram = NULL;
	size_t vram_size = 0u;
	if (!pm4_get_raster_vram(d, &vram, &vram_size))
		return refuse(ATI_RAGE128_2D_REJECT_SINK, s.dst_pitch);
	switch (ati_r128_raster_scale_yuv(vram, vram_size, &s)) {
	case ATI_R128_SCALE_DONE:
		d->pm4_2d_scale_accepted++;
		return true;
	case ATI_R128_SCALE_GEOMETRY:
		return refuse(ATI_RAGE128_2D_REJECT_RECT, s.dst_pitch);
	case ATI_R128_SCALE_OVERLAP:
		return refuse(ATI_RAGE128_2D_REJECT_SHAPE, s.dst_pitch);
	case ATI_R128_SCALE_BOUNDS:
	default:
		return refuse(ATI_RAGE128_2D_REJECT_SINK, s.dst_pitch);
	}
}

static bool pm4_execute_2d_trans_copy(AtiRage128ProbeDevice *d, uint32_t cursor,
                                      uint32_t packet_words, bool have_gui,
                                      uint32_t prefetched_gui)
{
	uint32_t gui = 0u;
	if (packet_words < 2u) {
		d->pm4_2d_blit_rejected++;
		pm4_note_2d_reject(d, 0x9cu, ATI_RAGE128_2D_REJECT_LAYOUT, 0u, 0u, packet_words);
		return true;
	}
	if (have_gui) {
		gui = prefetched_gui;
	} else if (!pm4_read_word(d, d->pm4_indoff + (cursor + 1u) * 4u, &gui)) {
		d->pm4_gart_failures++;
		return false;
	}
	const uint32_t bpp = ati_r128_gui_bytes_per_pixel(gui);
	const uint32_t rop = ati_r128_gui_rop(gui);
	const uint32_t flags = ati_r128_gui_flags(gui);
	const uint32_t opt_words = ((flags & 1u) ? 1u : 0u) + ((flags & 2u) ? 1u : 0u) +
	    ((flags & 4u) ? 1u : 0u) + ((flags & 8u) ? 2u : 0u);
	const bool has_inline_cmp = packet_words == 2u + opt_words + 6u;
	const bool has_type0_cmp = packet_words == 2u + opt_words + 3u;
	if (bpp == 0u || rop != ATI_R128_ROP_SRCCOPY ||
	    ati_r128_gui_brush(gui) != ATI_R128_GUI_BRUSH_NONE ||
	    ati_r128_gui_source(gui) != ATI_R128_SOURCE_MEMORY ||
	    ati_r128_gui_src_type(gui) != ATI_R128_SRC_DATATYPE_COLOR ||
	    (gui & 0x80000000u) != 0u) {
		d->pm4_2d_blit_rejected++;
		pm4_note_2d_reject(d, 0x9cu, ATI_RAGE128_2D_REJECT_GUI, gui, 0u, packet_words);
		return true;
	}
	if (!has_inline_cmp && !has_type0_cmp) {
		d->pm4_2d_blit_rejected++;
		pm4_note_2d_reject(d, 0x9cu, ATI_RAGE128_2D_REJECT_LAYOUT, gui, 0u, packet_words);
		return true;
	}
	uint32_t setting_end = 0u, src_offset = 0u, src_pitch = 0u;
	uint32_t dst_offset = 0u, dst_pitch = 0u;
	uint32_t clip_left = 0u, clip_top = 0u, clip_right = 0u, clip_bottom = 0u;
	int reason = -1;
	if (!pm4_decode_2d_opt_settings(d, cursor, gui, &setting_end,
	        &src_offset, &src_pitch, &dst_offset, &dst_pitch,
	        &clip_left, &clip_top, &clip_right, &clip_bottom, &reason))
		return false;
	if (reason >= 0) {
		d->pm4_2d_blit_rejected++;
		pm4_note_2d_reject(d, 0x9cu, (uint8_t)reason, gui, dst_pitch, packet_words);
		return true;
	}
	uint32_t cmp_cntl = 0u, cmp_src = 0u, cmp_dst = 0u, cmp_mask = 0u;
	uint32_t body_idx = setting_end;
	if (has_inline_cmp) {
		if (!pm4_read_word(d, d->pm4_indoff + (cursor + body_idx++) * 4u, &cmp_cntl) ||
		    !pm4_read_word(d, d->pm4_indoff + (cursor + body_idx++) * 4u, &cmp_src) ||
		    !pm4_read_word(d, d->pm4_indoff + (cursor + body_idx++) * 4u, &cmp_mask)) {
			d->pm4_gart_failures++;
			return false;
		}
		cmp_dst = cmp_src;
	} else {
		if ((d->r2d_cmp_valid & (1u << 0)) == 0u &&
		    (gui & (1u << 28)) == 0u) {
			d->pm4_2d_blit_rejected++;
			pm4_note_2d_reject(d, 0x9cu, ATI_RAGE128_2D_REJECT_STATE, gui, dst_pitch, packet_words);
			return true;
		}
		cmp_cntl = d->r2d_cmp_control;
		cmp_src = d->r2d_cmp_src;
		cmp_dst = d->r2d_cmp_dst;
		cmp_mask = (d->r2d_cmp_valid & (1u << 3)) != 0u ? d->r2d_cmp_mask : 0xffffffffu;
		const uint32_t src_sel = (cmp_cntl >> 24u) & 3u;
		const uint32_t fcn_src = cmp_cntl & 7u;
		const uint32_t fcn_dst = (cmp_cntl >> 8u) & 7u;
		if (((src_sel == 1u || src_sel == 2u) && (fcn_src == 4u || fcn_src == 5u) &&
		     ((d->r2d_cmp_valid & (1u << 1)) == 0u || (d->r2d_cmp_valid & (1u << 3)) == 0u)) ||
		    ((src_sel == 0u || src_sel == 2u) && (fcn_dst == 4u || fcn_dst == 5u) &&
		     ((d->r2d_cmp_valid & (1u << 2)) == 0u || (d->r2d_cmp_valid & (1u << 3)) == 0u))) {
			d->pm4_2d_blit_rejected++;
			pm4_note_2d_reject(d, 0x9cu, ATI_RAGE128_2D_REJECT_STATE, gui, dst_pitch, packet_words);
			return true;
		}
	}
	if (!ati_r128_cmp_cntl_supported(cmp_cntl)) {
		d->pm4_2d_blit_rejected++;
		pm4_note_2d_reject(d, 0x9cu, ATI_RAGE128_2D_REJECT_GUI, gui, dst_pitch, packet_words);
		return true;
	}
	uint32_t src_xy = 0u, dst_xy = 0u, wh = 0u;
	if (!pm4_read_word(d, d->pm4_indoff + (cursor + body_idx++) * 4u, &src_xy) ||
	    !pm4_read_word(d, d->pm4_indoff + (cursor + body_idx++) * 4u, &dst_xy) ||
	    !pm4_read_word(d, d->pm4_indoff + (cursor + body_idx++) * 4u, &wh)) {
		d->pm4_gart_failures++;
		return false;
	}
	if ((src_xy & 0xe000e000u) != 0u || (dst_xy & 0xe000e000u) != 0u) {
		d->pm4_2d_blit_rejected++;
		pm4_note_2d_reject(d, 0x9cu, ATI_RAGE128_2D_REJECT_RECT, gui, dst_pitch, packet_words);
		return true;
	}
	const uint32_t sx = src_xy >> 16u, sy = src_xy & 0xffffu;
	const uint32_t dx = dst_xy >> 16u, dy = dst_xy & 0xffffu;
	const uint32_t w = wh >> 16u, h = wh & 0xffffu;
	if (w == 0u || h == 0u || h > ATI_R128_2D_MAX_HEIGHT ||
	    (uint64_t)sx + w > src_pitch || (uint64_t)dx + w > dst_pitch) {
		d->pm4_2d_blit_rejected++;
		pm4_note_2d_reject(d, 0x9cu, ATI_RAGE128_2D_REJECT_RECT, gui, dst_pitch, packet_words);
		return true;
	}
	uint8_t *vram = NULL;
	size_t vram_size = 0u;
	if (!pm4_get_raster_vram(d, &vram, &vram_size)) {
		d->pm4_2d_blit_rejected++;
		pm4_note_2d_reject(d, 0x9cu, ATI_RAGE128_2D_REJECT_SINK, gui, dst_pitch, packet_words);
		return true;
	}
	const uint32_t cl = dx > clip_left ? dx : clip_left;
	const uint32_t ct = dy > clip_top ? dy : clip_top;
	const uint32_t cr = (dx + w) < clip_right ? (dx + w) : clip_right;
	const uint32_t cb = (dy + h) < clip_bottom ? (dy + h) : clip_bottom;
	if (cl < cr && ct < cb) {
		const uint32_t cw = cr - cl, ch = cb - ct;
		const uint32_t csx = sx + (cl - dx), csy = sy + (ct - dy);
		const uint32_t write_mask = (gui & (1u << 30)) != 0u
		    ? 0xffffffffu : d->r2d_write_mask;
		if (!ati_r128_raster_trans_copy(
		        vram, vram_size, src_offset, src_pitch, dst_offset, dst_pitch,
		        bpp, csx, csy, cl, ct, cw, ch,
		        cmp_cntl, cmp_src, cmp_dst, cmp_mask, write_mask)) {
			d->pm4_2d_blit_rejected++;
			pm4_note_2d_reject(d, 0x9cu, ATI_RAGE128_2D_REJECT_SINK, gui, dst_pitch, packet_words);
			return true;
		}
	}
	d->pm4_2d_blit_accepted++;
	return true;
}

/* #2660: field-decoded PAINT (0x91) for the GUI forms the exact measured
 * predicates in pm4_execute_2d_paint() do not name. Measured at 640x480x8:
 *   - f2f00210: 8x8 mono brush, foreground + leave-alone (type 1), PATCOPY,
 *     words [GUI, FRGD, DATA0, DATA1, BRUSH_Y_X, TL, BR] - a 50% (55aa)
 *     dither line, BRUSH_Y_X 0x0707;
 *   - 725532d0: solid brush with ROP Dn (invert) - the text-insertion caret.
 * The same field decode admits these ops at 15/16/32 bpp and every ROP3
 * that does not read a source (there is no source in PAINT).
 * Deliberately refused, each with its ledger reason:
 *   - GUI flags (explicit pitch/offset, scissor words) -> "gui": their words
 *     would shift every later field; not measured;
 *   - brush type 0 (mono fg/bg) and every other brush -> "gui": the payload
 *     layout of type 0 is not measured, and a guessed layout paints garbage;
 *   - GUI bits 30:28 not all set -> "gui". Every measured form (72/73/f2
 *     prefixes) sets all three. They gate how DP_WRITE_MASK, CLR_CMP_CNTL
 *     and the aux clip apply. This Type-3 path only admits their reset
 *     setting; the Type-0 path separately models later authored compare and
 *     write-mask state (#2679). A GUI write is a reset command, not a
 *     permanent bypass of Type-0 writes that follow it;
 *   - BRUSH_Y_X outside (0..7)<<8|(0..7) -> "gui".
 * Rectangles are clipped to the default scissor (flags 0 selects it), as
 * QEMU's qemu_rect_intersect() does; a malformed rectangle refuses the whole
 * batch before the first pixel write. */
static bool pm4_execute_2d_paint_general(AtiRage128ProbeDevice *d,
                                         uint32_t cursor, uint32_t packet_words,
                                         AtiRage128PM4PaintDecision *event,
                                         uint32_t general_pitch,
                                         uint16_t reasons)
{
	const uint32_t gui = event->gui;
	const uint32_t bpp = ati_r128_gui_bytes_per_pixel(gui);
	const uint32_t brush_kind = ati_r128_gui_brush(gui);
	const uint32_t rop = ati_r128_gui_rop(gui);
	if (general_pitch == 0u && (reasons & ATI_RAGE128_PAINT_REASON_STATE_MISSING) == 0u)
		reasons |= ATI_RAGE128_PAINT_REASON_STATE_VALUE;
	const bool gui_ok = ati_r128_gui_flags(gui) == 0u && bpp != 0u &&
	    (gui & 0x70000000u) == 0x70000000u && !ati_r128_rop_uses_source(rop) &&
	    (brush_kind == ATI_R128_BRUSH_KIND_SOLID ||
	     brush_kind == ATI_R128_BRUSH_MONO_FG_LA ||
	     brush_kind == ATI_R128_BRUSH_MONO_FG_BG);
	if (!gui_ok)
		reasons |= ATI_RAGE128_PAINT_REASON_GUI;
	const bool has_bg = brush_kind == ATI_R128_BRUSH_MONO_FG_BG;
	const bool mono = has_bg || brush_kind == ATI_R128_BRUSH_MONO_FG_LA;
	const uint32_t rect_word = has_bg ? 7u : (mono ? 6u : 3u);
	const bool layout_valid = gui_ok && packet_words >= rect_word + 2u &&
	    (packet_words - rect_word) % 2u == 0u &&
	    (packet_words - rect_word) / 2u <= ATI_RAGE128_PM4_PAINT_MAX_RECTS;
	if (gui_ok && !layout_valid)
		reasons |= ATI_RAGE128_PAINT_REASON_LAYOUT;
	AtiR128Brush brush = {};
	brush.kind = brush_kind;
	brush.lsb_first = (gui & (1u << 14)) != 0u;
	bool read_failed = (reasons & ATI_RAGE128_PAINT_REASON_READ) != 0u;
	if (layout_valid && !read_failed) {
		if ((event->raw_valid & 2u) == 0u ||
		    !ati_r128_brush_color(bpp, event->color, &brush.fg))
			reasons |= ATI_RAGE128_PAINT_REASON_COLOR;
		if (has_bg) {
			uint32_t bkgd = 0u;
			if (!pm4_read_word(d, d->pm4_indoff + (cursor + 3u) * 4u, &bkgd)) {
				read_failed = true;
				reasons |= ATI_RAGE128_PAINT_REASON_READ;
			} else if (!ati_r128_brush_color(bpp, bkgd, &brush.bg)) {
				reasons |= ATI_RAGE128_PAINT_REASON_COLOR;
			}
		}
		if (mono && !read_failed) {
			const uint32_t data_base = has_bg ? 4u : 3u;
			uint32_t yx = 0u;
			if (!pm4_read_word(d, d->pm4_indoff + (cursor + data_base) * 4u, &brush.bitmap0) ||
			    !pm4_read_word(d, d->pm4_indoff + (cursor + data_base + 1u) * 4u, &brush.bitmap1) ||
			    !pm4_read_word(d, d->pm4_indoff + (cursor + data_base + 2u) * 4u, &yx)) {
				read_failed = true;
				reasons |= ATI_RAGE128_PAINT_REASON_READ;
			} else if ((yx & ~0x0707u) != 0u) {
				reasons |= ATI_RAGE128_PAINT_REASON_GUI;
			} else {
				/* X.Org r128_accel.c: BRUSH_Y_X = (pat_y << 8) | pat_x. */
				brush.brush_x = yx & 7u;
				brush.brush_y = (yx >> 8) & 7u;
			}
		}
	}
	uint32_t clip_right = 0u, clip_bottom = 0u;
	if (general_pitch != 0u &&
	    !pm4_default_clip(d, general_pitch, &clip_right, &clip_bottom))
		reasons |= ATI_RAGE128_PAINT_REASON_STATE_VALUE;
	const uint32_t rects = layout_valid ? (packet_words - rect_word) / 2u : 0u;
	uint32_t rect_tl[ATI_RAGE128_PM4_PAINT_MAX_RECTS];
	uint32_t rect_br[ATI_RAGE128_PM4_PAINT_MAX_RECTS];
	event->rect_count = (uint16_t)rects;
	for (uint32_t i = 0; i < rects && !read_failed; ++i) {
		const uint32_t word = cursor + rect_word + i * 2u;
		if (!pm4_read_word(d, d->pm4_indoff + word * 4u, &rect_tl[i]) ||
		    !pm4_read_word(d, d->pm4_indoff + (word + 1u) * 4u, &rect_br[i])) {
			read_failed = true;
			reasons |= ATI_RAGE128_PAINT_REASON_READ;
			break;
		}
		const uint32_t left = rect_tl[i] & 0xffffu, top = rect_tl[i] >> 16;
		const uint32_t right = rect_br[i] & 0xffffu, bottom = rect_br[i] >> 16;
		if (i == 0u) {
			event->first_rect_tl = rect_tl[i];
			event->first_rect_br = rect_br[i];
		}
		if (left >= right || top >= bottom || right > 0x3fffu || bottom > 0x3fffu)
			reasons |= ATI_RAGE128_PAINT_REASON_RECT;
	}
	uint8_t *vram = NULL;
	size_t vram_size = 0u;
	if (reasons == 0u &&
	    !pm4_get_raster_vram(d, &vram, &vram_size))
		reasons |= ATI_RAGE128_PAINT_REASON_SINK;
	/* Validate every clipped rectangle against the buffer before drawing. */
	for (uint32_t i = 0; reasons == 0u && i < rects; ++i) {
		const uint32_t left = rect_tl[i] & 0xffffu, top = rect_tl[i] >> 16;
		const uint32_t right = (rect_br[i] & 0xffffu) < clip_right
		    ? (rect_br[i] & 0xffffu) : clip_right;
		const uint32_t bottom = (rect_br[i] >> 16) < clip_bottom
		    ? (rect_br[i] >> 16) : clip_bottom;
		if (left < right && top < bottom &&
		    !ati_r128_raster_extent_ok(vram_size, d->pm4_default_offset,
		                               general_pitch, bpp, left, top,
		                               right - left, bottom - top))
			reasons |= ATI_RAGE128_PAINT_REASON_SINK;
	}
	if (!read_failed && rects != 0u)
		event->raw_valid |= 4u;
	event->reasons = reasons;
	if (reasons != 0u) {
		if (read_failed && (reasons & (ATI_RAGE128_PAINT_REASON_LAYOUT |
		                               ATI_RAGE128_PAINT_REASON_STATE_MISSING |
		                               ATI_RAGE128_PAINT_REASON_STATE_VALUE)) == 0u) {
			d->pm4_gart_failures++;
			pm4_record_paint_decision(d, event, false);
			return false;
		}
		if (reasons & ATI_RAGE128_PAINT_REASON_LAYOUT) d->pm4_2d_reject_layout++;
		else if (reasons & (ATI_RAGE128_PAINT_REASON_STATE_MISSING |
		                    ATI_RAGE128_PAINT_REASON_STATE_VALUE)) d->pm4_2d_reject_state++;
		else if (reasons & ATI_RAGE128_PAINT_REASON_GUI) d->pm4_2d_reject_gui++;
		else if (reasons & ATI_RAGE128_PAINT_REASON_COLOR) d->pm4_2d_reject_color++;
		else if (reasons & ATI_RAGE128_PAINT_REASON_RECT) d->pm4_2d_reject_rect++;
		else d->pm4_2d_reject_sink++;
		d->pm4_2d_paint_rejected++;
		pm4_record_paint_decision(d, event, false);
		return true;
	}
	for (uint32_t i = 0; i < rects; ++i) {
		const uint32_t left = rect_tl[i] & 0xffffu, top = rect_tl[i] >> 16;
		const uint32_t right = (rect_br[i] & 0xffffu) < clip_right
		    ? (rect_br[i] & 0xffffu) : clip_right;
		const uint32_t bottom = (rect_br[i] >> 16) < clip_bottom
		    ? (rect_br[i] >> 16) : clip_bottom;
		if (left >= right || top >= bottom)
			continue;	/* wholly outside the scissor: nothing visible */
		(void)ati_r128_raster_paint(vram, vram_size, d->pm4_default_offset,
		                            general_pitch, bpp, left, top,
		                            right - left, bottom - top, &brush, rop);
	}
	d->pm4_2d_paint_accepted++;
	d->pm4_2d_raster_paint_accepted++;
	pm4_record_paint_decision(d, event, true);
	return true;
}

/* #2660: 2D CNTL_PAINT_MULTI (0x9a) on the default destination. SDK F.17
 * and the r128 DRM (r128_cce_dispatch_clear) define it as GUI, FRGD, then
 * one (X << 16 | Y, W << 16 | H) pair per rectangle. Before this, every 2D
 * PAINT_MULTI was dropped with no reject counted. The Ps driver issues them
 * routinely: about 150-300 per short Finder session at 8/16/32 bpp. It also
 * decomposes small masks into runs of them, so a Control Strip triangle
 * arrives as 3-, 2- and 1-pixel-wide rects. In plain terms, those pixels
 * were silently never drawn.
 * Executes only a solid brush, GUI flags 0 (DEFAULT pitch/offset, default
 * scissor) and a ROP that reads no source, through ati_r128_raster_paint.
 * The depth-clear tuple keeps its own path; this runs only when that path
 * refused the packet. Everything else is a named op=9a ledger reject, so a
 * future missing fill is attributable instead of silent. Returns false only
 * on a GART read failure. */
static bool pm4_execute_2d_paint_multi(
    AtiRage128ProbeDevice *d, uint32_t cursor, uint32_t packet_words,
    bool have_gui, uint32_t prefetched_gui,
    const AtiRage128PM4PaintMultiSample *predecoded)
{
	const bool predecoded_default = predecoded != NULL &&
	    predecoded->family == ATI_RAGE128_PAINT_MULTI_DEFAULT_DST &&
	    (predecoded->raw_valid & 0x0fu) == 0x0fu;
	uint32_t gui = 0u, color = 0u;
	if (predecoded_default) {
		gui = predecoded->gui;
		color = predecoded->color;
	} else if (packet_words < 3u ||
	    (!have_gui &&
	     !pm4_read_word(d, d->pm4_indoff + (cursor + 1u) * 4u, &gui)) ||
	    !pm4_read_word(d, d->pm4_indoff + (cursor + 2u) * 4u, &color)) {
		if (packet_words >= 3u) {
			d->pm4_gart_failures++;
			return false;
		}
		d->pm4_2d_paint_multi_rejected++;
		pm4_note_2d_reject(d, 0x9au, ATI_RAGE128_2D_REJECT_LAYOUT, 0u, 0u,
		                   packet_words);
		return true;
	} else if (have_gui) {
		gui = prefetched_gui;
	}
	const uint32_t flags = ati_r128_gui_flags(gui);
	const bool explicit_dst = d->pm4_2d_general && (flags == 0x2u || flags == 0xau);
	const bool explicit_clip = d->pm4_2d_general && flags == 0xau;
	const uint32_t header_words = explicit_clip ? 6u : explicit_dst ? 4u : 3u;
	uint32_t dst_pitch_offset = 0u, sc_tl = 0u, sc_br = 0u;
	if (!predecoded_default && explicit_dst) {
		if (packet_words < header_words) {
			d->pm4_2d_paint_multi_rejected++;
			pm4_note_2d_reject(d, 0x9au, ATI_RAGE128_2D_REJECT_LAYOUT, gui, 0u,
			                   packet_words);
			return true;
		}
		if (!pm4_read_word(d, d->pm4_indoff + (cursor + 2u) * 4u, &dst_pitch_offset) ||
		    (explicit_clip &&
		     (!pm4_read_word(d, d->pm4_indoff + (cursor + 3u) * 4u, &sc_tl) ||
		      !pm4_read_word(d, d->pm4_indoff + (cursor + 4u) * 4u, &sc_br))) ||
		    !pm4_read_word(d, d->pm4_indoff + (cursor + header_words - 1u) * 4u, &color)) {
			d->pm4_gart_failures++;
			return false;
		}
	}
	const uint32_t dst_offset = explicit_dst
	    ? (dst_pitch_offset & 0x001fffffu) * 32u : d->pm4_default_offset;
	const uint32_t pitch = explicit_dst
	    ? ((dst_pitch_offset >> 21u) & 0x03ffu) * 8u
	    : ati_r128_default_pitch_pixels(
	          d->pm4_default_offset_valid, d->pm4_default_offset,
	          d->pm4_default_pitch_valid, d->pm4_default_pitch);
	const bool dst_tiled = explicit_dst && (dst_pitch_offset & 0x80000000u) != 0u;
	const uint32_t bpp = ati_r128_gui_bytes_per_pixel(gui);
	const uint32_t rop = ati_r128_gui_rop(gui);
	const uint32_t rects = packet_words >= header_words + 2u &&
	    (packet_words - header_words) % 2u == 0u
	    ? (packet_words - header_words) / 2u : 0u;
	AtiR128Brush brush = {};
	brush.kind = ATI_R128_BRUSH_KIND_SOLID;
	uint32_t clip_left = 0u, clip_top = 0u, clip_right = 0u, clip_bottom = 0u;
	int reason = -1;
	const bool gui_flags_ok = flags == 0u
	    ? (gui & 0x70000000u) == 0x70000000u
	    : (explicit_dst && (gui & 0x10000000u) == 0x10000000u);
	if (!gui_flags_ok || bpp == 0u ||
	    ati_r128_gui_brush(gui) != ATI_R128_GUI_BRUSH_SOLID ||
	    ati_r128_rop_uses_source(rop))
		reason = ATI_RAGE128_2D_REJECT_GUI;
	else if (rects == 0u || rects > ATI_RAGE128_PM4_PAINT_MAX_RECTS)
		reason = ATI_RAGE128_2D_REJECT_LAYOUT;
	else if (explicit_dst) {
		const uint32_t eff_cmp = (gui & (1u << 28)) != 0u
		    ? (d->r2d_cmp_control & ~0x707u) : d->r2d_cmp_control;
		const uint32_t eff_wmask = (gui & (1u << 30)) != 0u
		    ? 0xffffffffu : d->r2d_write_mask;
		const bool cmp_disabled = (eff_cmp & ~0x01000000u) == 0u;
		const bool wmask_ok = eff_wmask == 0xffffffffu ||
		    rop == ATI_R128_ROP_PATCOPY;
		if (dst_tiled || pitch == 0u || pitch > ATI_R128_2D_MAX_PITCH_PIXELS ||
		    !cmp_disabled || !wmask_ok) {
			reason = ATI_RAGE128_2D_REJECT_STATE;
		} else if (explicit_clip) {
			const uint32_t sc_l = sc_tl & 0x3fffu;
			const uint32_t sc_t = (sc_tl >> 16u) & 0x3fffu;
			const uint32_t sc_r = sc_br & 0x3fffu;
			const uint32_t sc_b = (sc_br >> 16u) & 0x3fffu;
			if (((sc_tl | sc_br) & 0xe000e000u) != 0u ||
			    sc_l > sc_r || sc_t > sc_b || sc_r >= pitch) {
				reason = ATI_RAGE128_2D_REJECT_STATE;
			} else {
				clip_left = sc_l;
				clip_top = sc_t;
				clip_right = sc_r + 1u;
				clip_bottom = sc_b + 1u;
			}
		} else {
			clip_right = pitch;
			clip_bottom = ATI_R128_2D_MAX_HEIGHT;
		}
		if (reason < 0 && !explicit_clip &&
		    !pm4_apply_aux_clip(d, gui, &clip_left, &clip_top,
		                        &clip_right, &clip_bottom))
			reason = ATI_RAGE128_2D_REJECT_STATE;
	} else if (pitch == 0u || !pm4_default_clip(d, pitch, &clip_right, &clip_bottom))
		reason = ATI_RAGE128_2D_REJECT_STATE;
	if (reason < 0 && !ati_r128_brush_color(bpp, color, &brush.fg))
		reason = ATI_RAGE128_2D_REJECT_COLOR;
	uint32_t xy[ATI_RAGE128_PM4_PAINT_MAX_RECTS];
	uint32_t wh[ATI_RAGE128_PM4_PAINT_MAX_RECTS];
	uint8_t *vram = NULL;
	size_t vram_size = 0u;
	if (reason < 0 && !pm4_get_raster_vram(d, &vram, &vram_size))
		reason = ATI_RAGE128_2D_REJECT_SINK;
	/* Validate the whole batch before the first pixel write. */
	for (uint32_t i = 0; reason < 0 && i < rects; ++i) {
		if (predecoded_default && i == 0u) {
			xy[0] = predecoded->xy;
			wh[0] = predecoded->wh;
		} else if (!pm4_read_word(d, d->pm4_indoff + (cursor + header_words + 2u * i) * 4u, &xy[i]) ||
		           !pm4_read_word(d, d->pm4_indoff + (cursor + header_words + 1u + 2u * i) * 4u, &wh[i])) {
			d->pm4_gart_failures++;
			return false;
		}
		const uint32_t x = xy[i] >> 16, y = xy[i] & 0xffffu;
		const uint32_t w = wh[i] >> 16, h = wh[i] & 0xffffu;
		if (x > 0x3fffu || y > 0x3fffu || w > 0x3fffu || h > 0x3fffu) {
			reason = ATI_RAGE128_2D_REJECT_RECT;
			break;
		}
		const uint32_t l = x > clip_left ? x : clip_left;
		const uint32_t t = y > clip_top ? y : clip_top;
		const uint32_t r = x + w < clip_right ? x + w : clip_right;
		const uint32_t b = y + h < clip_bottom ? y + h : clip_bottom;
		if (l < r && t < b &&
		    !ati_r128_raster_extent_ok(vram_size, dst_offset, pitch,
		                               bpp, l, t, r - l, b - t))
			reason = ATI_RAGE128_2D_REJECT_SINK;
	}
	if (reason >= 0) {
		d->pm4_2d_paint_multi_rejected++;
		pm4_note_2d_reject(d, 0x9au, (uint8_t)reason, gui, pitch, packet_words);
		return true;
	}
	const uint32_t applied_wmask = (gui & (1u << 30)) != 0u
	    ? 0xffffffffu : d->r2d_write_mask;
	const uint32_t pix_mask = applied_wmask & ati_r128_pixel_mask(bpp);
	if (explicit_dst)
		r2d_gui_write(d, gui);
	for (uint32_t i = 0; i < rects; ++i) {
		const uint32_t x = xy[i] >> 16, y = xy[i] & 0xffffu;
		const uint32_t l = x > clip_left ? x : clip_left;
		const uint32_t t = y > clip_top ? y : clip_top;
		const uint32_t r = x + (wh[i] >> 16) < clip_right ? x + (wh[i] >> 16) : clip_right;
		const uint32_t b = y + (wh[i] & 0xffffu) < clip_bottom
		    ? y + (wh[i] & 0xffffu) : clip_bottom;
		if (l < r && t < b) {
			if (pix_mask == ati_r128_pixel_mask(bpp)) {
				(void)ati_r128_raster_paint(vram, vram_size, dst_offset,
				                            pitch, bpp, l, t, r - l, b - t,
				                            &brush, rop);
			} else if (pix_mask != 0u) {
				const uint32_t fg = brush.fg & pix_mask;
				for (uint32_t row = t; row < b; ++row) {
					uint8_t *p = vram + dst_offset +
					    ((uint64_t)row * pitch + l) * bpp;
					for (uint32_t col = l; col < r; ++col, p += bpp) {
						const uint32_t dst_px = ati_r128_load_pixel(p, bpp);
						ati_r128_store_pixel(p, bpp,
						    (dst_px & ~pix_mask) | fg);
					}
				}
			}
		}
	}
	d->pm4_2d_paint_multi_accepted++;
	return true;
}

static bool pm4_execute_2d_paint(AtiRage128ProbeDevice *d, uint32_t cursor,
                                 uint32_t packet_words, uint64_t packet_seq,
                                 uint32_t header, bool have_gui,
                                 uint32_t prefetched_gui)
{
	if (!d->pm4_2d_enabled)
		return true;
	AtiRage128PM4PaintDecision event = {};
	event.launch = d->pm4_launches;
	event.packet_seq = packet_seq;
	event.indirect_offset = d->pm4_indoff;
	event.cursor = cursor;
	event.header = header;
	event.default_offset = d->pm4_default_offset;
	event.default_pitch = d->pm4_default_pitch;
	event.packet_words = packet_words > 0xffffu ? 0xffffu
	    : (uint16_t)packet_words;
	event.state_valid = (d->pm4_default_offset_valid ? 1u : 0u) |
	    (d->pm4_default_pitch_valid ? 2u : 0u);
	uint16_t reasons = 0u;
	/* RRG-G04500-C defines DEFAULT_PITCH through DST_PITCH in units of eight
	 * pixels. Thus the measured 0x68 is an 832-pixel physical stride, exactly
	 * matching the live 800x600x32 PixMap's 3328-byte rowBytes; it is neither a
	 * byte pitch nor a packed offset. Retain the established 0x50/640x480 mode
	 * and admit only that exact 0x68/800x600 mode. Tiled, differently based, or
	 * otherwise configured draws remain untouched. */
	const bool state_640 = d->pm4_default_offset_valid &&
	    d->pm4_default_pitch_valid && d->pm4_default_offset == 0x00008000u &&
	    d->pm4_default_pitch == 0x00000050u;
	const bool pitch_800 = d->pm4_default_pitch_valid &&
	    d->pm4_default_pitch == 0x00000068u;
	const bool state_800 = d->pm4_default_offset_valid &&
	    d->pm4_default_offset == 0x00008000u && pitch_800;
	/* #2660: with the generalised engine any DEFAULT_PITCH stride inside
	 * ati_r128_default_pitch_pixels()'s bounds is admitted, so 1024x768 (0x80)
	 * and 1152x870 (0x90) paint instead of dropping every fill. */
	const uint32_t general_pitch = d->pm4_2d_general
	    ? ati_r128_default_pitch_pixels(d->pm4_default_offset_valid,
	          d->pm4_default_offset, d->pm4_default_pitch_valid,
	          d->pm4_default_pitch)
	    : 0u;
	if (!d->pm4_default_offset_valid || !d->pm4_default_pitch_valid)
		reasons |= ATI_RAGE128_PAINT_REASON_STATE_MISSING;
	else if (!state_640 && !state_800 && general_pitch == 0u)
		reasons |= ATI_RAGE128_PAINT_REASON_STATE_VALUE;

	uint32_t rect_tl[ATI_RAGE128_PM4_PAINT_MAX_RECTS];
	uint32_t rect_br[ATI_RAGE128_PM4_PAINT_MAX_RECTS];
	bool read_failed = false;
	if (packet_words >= 3u) {
		if (have_gui) {
			event.gui = prefetched_gui;
			event.raw_valid |= 1u;
		} else if (pm4_read_word(d, d->pm4_indoff + (cursor + 1u) * 4u,
		                         &event.gui))
			event.raw_valid |= 1u;
		else
			read_failed = true;
		if (pm4_read_word(d, d->pm4_indoff + (cursor + 2u) * 4u,
		                  &event.color))
			event.raw_valid |= 2u;
		else
			read_failed = true;
	}
	if (read_failed)
		reasons |= ATI_RAGE128_PAINT_REASON_READ;
	const bool gui15 = event.gui == 0x72f033d0u;
	const bool gui32 = event.gui == 0x72f036d0u;
	/* #2660: the same solid PATCOPY at 8 bpp (datatype 2, "256 colours"),
	 * admitted only with the generalised engine and its byte-wide sink. */
	const bool gui8 = d->pm4_2d_general && event.gui == 0x72f032d0u;
	// SDG F.7/F.9: exact transparent8x8 mono + Dn + full mask form.
	// The mono payload and alignment precede rectangles; admitting it through
	// the solid-fill layout loses geometry and would paint the wrong operation.
	const bool mono32 = event.gui == 0xf2550610u && d->mono_invert32 != NULL;
	/* #2660: the same transparent 8x8 Dn brush at 8 bpp (measured at
	 * 800x600x8: f2550210) and 15 bpp, through the depth-generic sink. */
	const uint32_t mono_any_bpp = !d->pm4_2d_general || d->mono_invert_any == NULL ? 0u
	    : event.gui == 0xf2550210u ? 1u : event.gui == 0xf2550310u ? 2u : 0u;
	const bool mono = mono32 || mono_any_bpp != 0u;
	/* #2660: a GUI form none of the exact predicates above names goes to the
	 * field decoder instead of being refused outright (it refuses, with a
	 * named reason, whatever it cannot model). The exact forms keep their
	 * measured sinks, so this widens nothing they already drew. */
	const bool raster_general = d->pm4_2d_general && d->raster_vram != NULL;
	if (raster_general && (event.raw_valid & 1u) != 0u &&
	    !gui15 && !gui32 && !gui8 && !mono)
		return pm4_execute_2d_paint_general(d, cursor, packet_words, &event,
		                                    general_pitch, reasons);
	const uint32_t rect_word = mono ? 6u : 3u;
	const bool layout_valid = packet_words >= rect_word + 2u &&
	    (packet_words - rect_word) % 2u == 0u &&
	    (packet_words - rect_word) / 2u <= ATI_RAGE128_PM4_PAINT_MAX_RECTS;
	if (!layout_valid) reasons |= ATI_RAGE128_PAINT_REASON_LAYOUT;
	uint32_t bitmap0 = 0u, bitmap1 = 0u, alignment = 0u;
	if (mono && layout_valid) {
		if (!pm4_read_word(d, d->pm4_indoff + (cursor + 3u) * 4u, &bitmap0) ||
		    !pm4_read_word(d, d->pm4_indoff + (cursor + 4u) * 4u, &bitmap1) ||
		    !pm4_read_word(d, d->pm4_indoff + (cursor + 5u) * 4u, &alignment)) {
			read_failed = true;
			reasons |= ATI_RAGE128_PAINT_REASON_READ;
		}
		// Nonzero brush alignment has not been independently attributed.
		// Refuse it rather than guessing the phase of a reversible XOR border.
		if (alignment != 0u && raster_general && !read_failed)
			/* #2660: BRUSH_Y_X now has an attributed meaning (see
			 * ati_r128_raster.h); the general decoder applies it. */
			return pm4_execute_2d_paint_general(d, cursor, packet_words, &event,
			                                    general_pitch, reasons);
		if (alignment != 0u) reasons |= ATI_RAGE128_PAINT_REASON_GUI;
		if (!d->pm4_default_sc_valid) reasons |= ATI_RAGE128_PAINT_REASON_STATE_MISSING;
	}
	if ((event.raw_valid & 1u) != 0u && !gui15 && !gui32 && !gui8 && !mono)
		reasons |= ATI_RAGE128_PAINT_REASON_GUI;
	if ((event.raw_valid & 2u) != 0u) {
		/* RRG F.17 datatype 3 carries one RGB555 color duplicated in both
		 * halfwords. Datatype 6 is the later xRGB8888 PixMap with an unused
		 * high byte. These are measured formats, not interchangeable aliases. */
		if (gui15 && ((event.color >> 16u) != (event.color & 0xffffu) ||
		              (event.color & 0x8000u) != 0u))
			reasons |= ATI_RAGE128_PAINT_REASON_COLOR;
		else if ((gui32 || mono32) && (event.color & 0xff000000u) != 0u)
			reasons |= ATI_RAGE128_PAINT_REASON_COLOR;
		else if (gui8) {
			uint32_t index = 0u;
			if (!ati_r128_brush_color(1u, event.color, &index))
				reasons |= ATI_RAGE128_PAINT_REASON_COLOR;
		}
	}
	/* Narrow strides keep their historical sinks; every other admitted stride,
	 * and all 8 bpp paints, use the generalised byte-order-aware fill. */
	const bool general_sink = gui8 ||
	    (gui15 && d->pm4_2d_general && !state_640);
	if ((gui15 && !general_sink && d->fill15 == NULL) ||
	    (general_sink && d->fill_any == NULL) ||
	    (gui32 && d->fill32 == NULL))
		reasons |= ATI_RAGE128_PAINT_REASON_SINK;
	const uint32_t rects = layout_valid ? (packet_words - rect_word) / 2u : 0u;
	/* DEFAULT_PITCH is a stride, not a visible mode identity (RRG DST_PITCH).
	 * Both padded 800x600 and unpadded 832x624 use 0x68: inferring 800x600
	 * drops the latter's bottom 24 rows and right 32 columns (#2837). Use the
	 * general engine's validated stride/height bounds even for legacy strides;
	 * authored default-scissor and sink VRAM limits still apply below. This
	 * does not establish scanout geometry or widen the packet/mono grammar.
	 * With the general engine disabled retain the historical exact bounds. */
	const bool general_bounds = general_pitch != 0u;
	const uint32_t visible_width = general_bounds ? general_pitch
	    : pitch_800 ? 800u : 640u;
	const uint32_t visible_height = general_bounds ? ATI_R128_2D_MAX_HEIGHT
	    : pitch_800 ? 600u : 480u;
	uint32_t clip_right = visible_width, clip_bottom = visible_height;
	if (!mono && !pm4_default_clip(d, event.default_pitch * 8u,
	                               &clip_right, &clip_bottom))
		reasons |= ATI_RAGE128_PAINT_REASON_STATE_VALUE;
	event.rect_count = (uint16_t)rects;
	/* Validate the complete batch before the first pixel write. A malformed
	 * later rectangle must not leave a plausible-looking partial result. */
	for (uint32_t i = 0; i < rects; ++i) {
		const uint32_t word = cursor + rect_word + i * 2u;
		if (!pm4_read_word(d, d->pm4_indoff + word * 4u, &rect_tl[i]) ||
		    !pm4_read_word(d, d->pm4_indoff + (word + 1u) * 4u,
		                   &rect_br[i])) {
			read_failed = true;
			reasons |= ATI_RAGE128_PAINT_REASON_READ;
			break;
		}
		const uint32_t left = rect_tl[i] & 0xffffu;
		const uint32_t top = rect_tl[i] >> 16;
		const uint32_t right = rect_br[i] & 0xffffu;
		const uint32_t bottom = rect_br[i] >> 16;
		if (i == 0u) {
			event.first_rect_tl = rect_tl[i];
			event.first_rect_br = rect_br[i];
			event.union_left = (uint16_t)left;
			event.union_top = (uint16_t)top;
			event.union_right = (uint16_t)right;
			event.union_bottom = (uint16_t)bottom;
		} else {
			if (left < event.union_left) event.union_left = (uint16_t)left;
			if (top < event.union_top) event.union_top = (uint16_t)top;
			if (right > event.union_right) event.union_right = (uint16_t)right;
			if (bottom > event.union_bottom) event.union_bottom = (uint16_t)bottom;
		}
		// This exact GUI uses the authored default scissor with implicit (0,0).
		// Initially accept only rectangles wholly inside it; clipped partial
		// rectangles require a separate implementation, never guessed pixels.
		const bool mono_clip_ok = !mono || (d->pm4_default_sc_valid &&
		    // RRG default scissor fields are signed14; narrow positive scope
		    // refuses sign/reserved bits instead of turning -1 into a wide clip.
		    (d->pm4_default_sc_bottom_right & 0xe000e000u) == 0u &&
		    right != 0u && bottom != 0u &&
		    right - 1u <= (d->pm4_default_sc_bottom_right & 0x1fffu) &&
		    bottom - 1u <= ((d->pm4_default_sc_bottom_right >> 16u) & 0x1fffu));
		if (left >= right || right > visible_width || top >= bottom ||
		    bottom > visible_height || !mono_clip_ok) {
			reasons |= ATI_RAGE128_PAINT_REASON_RECT;
		}
		else
			event.artifact_overlap |= pm4_paint_artifact_overlap(
			    event.default_pitch, left, top, right, bottom);
		/* F.7 / RRG 3-172: solid flags-zero PAINT uses the same default
		 * scissor as the general raster path. Keep raw decision geometry above,
		 * then normalize inclusive clip edges to exclusive sink corners. */
		if (!mono) {
			const uint32_t r = right < clip_right ? right : clip_right;
			const uint32_t b = bottom < clip_bottom ? bottom : clip_bottom;
			rect_br[i] = (b << 16) | r;
		}
	}
	if (!read_failed && rects != 0u)
		event.raw_valid |= 4u;
	event.reasons = reasons;
	if (reasons != 0u) {
		/* Preserve the historical first-failure counters even though the ledger
		 * records every observable reason. A read attempted only for diagnostics
		 * must not turn an earlier layout/state no-op into a launch failure. */
		if ((reasons & ATI_RAGE128_PAINT_REASON_LAYOUT) != 0u)
			d->pm4_2d_reject_layout++;
		else if ((reasons & (ATI_RAGE128_PAINT_REASON_STATE_MISSING |
		                      ATI_RAGE128_PAINT_REASON_STATE_VALUE)) != 0u)
			d->pm4_2d_reject_state++;
		else if ((reasons & ATI_RAGE128_PAINT_REASON_READ) == 0u) {
			if ((reasons & ATI_RAGE128_PAINT_REASON_GUI) != 0u)
				d->pm4_2d_reject_gui++;
			else if ((reasons & ATI_RAGE128_PAINT_REASON_COLOR) != 0u)
				d->pm4_2d_reject_color++;
			else if ((reasons & ATI_RAGE128_PAINT_REASON_RECT) != 0u)
				d->pm4_2d_reject_rect++;
			else
				d->pm4_2d_reject_sink++;
		}
		if ((reasons & ATI_RAGE128_PAINT_REASON_READ) == 0u ||
		    (reasons & (ATI_RAGE128_PAINT_REASON_LAYOUT |
		                ATI_RAGE128_PAINT_REASON_STATE_MISSING |
		                ATI_RAGE128_PAINT_REASON_STATE_VALUE)) != 0u)
			d->pm4_2d_paint_rejected++;
		else
			d->pm4_gart_failures++;
		pm4_record_paint_decision(d, &event, false);
		return (reasons & ATI_RAGE128_PAINT_REASON_READ) == 0u ||
		       (reasons & (ATI_RAGE128_PAINT_REASON_LAYOUT |
		                   ATI_RAGE128_PAINT_REASON_STATE_MISSING |
		                   ATI_RAGE128_PAINT_REASON_STATE_VALUE)) != 0u;
	}
	for (uint32_t i = 0; i < rects; ++i) {
		const uint32_t left = rect_tl[i] & 0xffffu;
		const uint32_t top = rect_tl[i] >> 16;
		const uint32_t right = rect_br[i] & 0xffffu;
		const uint32_t bottom = rect_br[i] >> 16;
		if (left >= right || top >= bottom) continue;
		const bool filled = mono_any_bpp != 0u
		    ? d->mono_invert_any(d->mono_invert_any_opaque, event.default_offset,
		                event.default_pitch * 8u, mono_any_bpp, left, top,
		                right - left, bottom - top, bitmap0, bitmap1)
		    : mono32
		    ? d->mono_invert32(d->mono_invert32_opaque, event.default_offset,
		                event.default_pitch * 8u, left, top,
		                right - left, bottom - top, bitmap0, bitmap1)
		    : general_sink
		    ? d->fill_any(d->fill_any_opaque, event.default_offset,
		                  event.default_pitch * 8u, gui8 ? 1u : 2u,
		                  left, top, right - left, bottom - top,
		                  gui8 ? (event.color & 0xffu) : (event.color & 0xffffu))
		    : gui15
		    ? d->fill15(d->fill15_opaque, event.default_offset,
		                event.default_pitch * 8u * 2u,
		                (uint16_t)left, (uint16_t)top,
		                (uint16_t)(right - left), (uint16_t)(bottom - top),
		                (uint16_t)event.color)
		    : d->fill32(d->fill32_opaque, event.default_offset,
		                event.default_pitch * 8u,
		                left, top, right - left, bottom - top, event.color);
		if (!filled) {
			d->pm4_2d_reject_sink++;
			d->pm4_2d_paint_rejected++;
			event.reasons |= ATI_RAGE128_PAINT_REASON_SINK;
			pm4_record_paint_decision(d, &event, false);
			return true;
		}
	}
	d->pm4_2d_paint_accepted++;
	pm4_record_paint_decision(d, &event, true);
	return true;
}

static uint32_t pm4_present_pixel_bytes(uint32_t gui)
{
	const uint32_t datatype = (gui >> 8u) & 0x0fu;
	return datatype == 6u ? 4u : datatype == 3u ? 2u : 0u;
}

static bool pm4_present_extent(uint32_t packed, uint32_t bytes_per_pixel,
	                           uint32_t height, uint64_t *begin,
	                           uint64_t *end)
{
	const uint32_t pitch = ((packed >> 21u) & 0x03ffu) * 8u;
	const uint32_t base = (packed & 0x001fffffu) * 32u;
	if (begin == NULL || end == NULL || pitch == 0u || bytes_per_pixel == 0u ||
	    height == 0u || height > UINT64_MAX / pitch / bytes_per_pixel)
		return false;
	*begin = base;
	*end = (uint64_t)base + (uint64_t)pitch * height * bytes_per_pixel;
	return *end > *begin;
}

static uint8_t pm4_present_source_relation(
	const AtiRage128ProbeDevice *d, uint32_t packed, uint32_t bytes_per_pixel,
	uint32_t height)
{
	uint64_t begin = 0u, end = 0u, target_begin = 0u, target_end = 0u;
	if (!d->pm4_present_target.valid ||
	    !pm4_present_extent(packed, bytes_per_pixel, height, &begin, &end) ||
	    !pm4_present_extent(d->pm4_present_target.packed,
	        d->pm4_present_target.bytes_per_pixel,
	        d->pm4_present_target.height, &target_begin, &target_end))
		return ATI_RAGE128_PRESENT_REL_INVALID;
	if (packed == d->pm4_present_target.packed &&
	    bytes_per_pixel == d->pm4_present_target.bytes_per_pixel)
		return ATI_RAGE128_PRESENT_REL_EXACT;
	return begin < target_end && target_begin < end
	    ? ATI_RAGE128_PRESENT_REL_PARTIAL
	    : ATI_RAGE128_PRESENT_REL_UNRELATED;
}

static uint8_t pm4_present_destination_relation(
	uint32_t packed, uint32_t bytes_per_pixel, uint32_t dst_x,
	uint32_t dst_y, uint32_t width, uint32_t height)
{
	const uint32_t pitch = ((packed >> 21u) & 0x03ffu) * 8u;
	const uint32_t base = (packed & 0x001fffffu) * 32u;
	if (bytes_per_pixel == 0u || pitch == 0u || width == 0u || height == 0u ||
	    dst_x > pitch || width > pitch - dst_x)
		return ATI_RAGE128_PRESENT_DST_INVALID;
	if (base != 0x00008000u || pitch != 640u)
		return ATI_RAGE128_PRESENT_DST_OFFSCREEN;
	return dst_x == 0u && dst_y == 0u && width == 640u && height == 480u
	    ? ATI_RAGE128_PRESENT_DST_EXACT
	    : ATI_RAGE128_PRESENT_DST_PARTIAL;
}

static __attribute__((noinline)) void pm4_present_tick_slow(
    AtiRage128ProbeDevice *d, uint64_t packet_seq)
{
	const uint64_t second = d->pm4_present_now(d->pm4_present_now_opaque);
	d->pm4_present_last_target_generation = d->pm4_present_target.generation;
	if (!d->pm4_present_clock_initialized) {
		d->pm4_present_clock_initialized = true;
		d->pm4_present_last_second = second;
		d->pm4_present_last_launches = d->pm4_launches;
		d->pm4_present_last_op25 = d->pm4_type3_opcodes[0x25u];
		d->pm4_present_last_accepted = d->pm4_3d_prim_accepted;
		d->pm4_present_poll_skip = 0u;
		d->pm4_present_poll_stride = 0u;
		d->pm4_present_same_second_streak = 0u;
		return;
	}
	if (second <= d->pm4_present_last_second) {
		/* Real clocks have 1-second resolution (~380K packets/sec in QD8).
		 * Keep per-packet polling for deterministic short mock clocks that
		 * advance within 16 packets, then back off exponentially up to 512
		 * packets (~1.3 ms) so steady-state 2D loops skip >99.8% of syscalls. */
		if (d->pm4_present_same_second_streak < 16u) {
			d->pm4_present_same_second_streak++;
		} else {
			uint32_t stride = d->pm4_present_poll_stride;
			stride = stride == 0u ? 1u : (stride < 512u ? stride * 2u : 512u);
			d->pm4_present_poll_stride = stride;
			d->pm4_present_poll_skip = stride;
		}
		return;
	}
	d->pm4_present_poll_skip = 0u;
	d->pm4_present_poll_stride = 0u;
	d->pm4_present_same_second_streak = 0u;
	AtiRage128PresentationInterval interval = {};
	interval.second = second;
	interval.packet_seq = packet_seq;
	interval.launches_delta = d->pm4_launches - d->pm4_present_last_launches;
	interval.op25_delta = d->pm4_type3_opcodes[0x25u] -
	    d->pm4_present_last_op25;
	interval.accepted_delta = d->pm4_3d_prim_accepted -
	    d->pm4_present_last_accepted;
	interval.target_generation = d->pm4_present_target.generation;
	if (d->pm4_present_target.valid && d->pm4_present_surface_census != NULL) {
		AtiRage128PresentationSurfaceCensus census = {};
		interval.target_hash_valid = d->pm4_present_surface_census(
		    d->pm4_present_surface_opaque, d->pm4_present_target.base,
		    d->pm4_present_target.pitch_pixels,
		    d->pm4_present_target.bytes_per_pixel,
		    d->pm4_present_target.tiled,
		    d->pm4_present_target.width, d->pm4_present_target.height,
		    &census);
		if (interval.target_hash_valid) {
			interval.target_hash = census.hash;
			interval.target_nonzero_bytes = census.nonzero_bytes;
			interval.target_bytes = census.bytes;
		}
	}
	const uint64_t ordinal = d->pm4_present_interval_total++;
	d->pm4_present_intervals[ordinal % ATI_RAGE128_PRESENT_INTERVAL_SLOTS] =
	    interval;
	/* A new interval supersedes an unconsumed arm. The arm names the target
	 * generation it hashed, so a later allocator move cannot inherit evidence. */
	d->pm4_present_capture_armed = d->pm4_present_target.valid &&
	    interval.target_hash_valid && d->pm4_present_capture_fn != NULL;
	if (d->pm4_present_capture_armed) {
		d->pm4_present_capture_armed_second = second;
		d->pm4_present_capture_armed_target_generation =
		    d->pm4_present_target.generation;
	}
	d->pm4_present_last_second = second;
	d->pm4_present_last_launches = d->pm4_launches;
	d->pm4_present_last_op25 = d->pm4_type3_opcodes[0x25u];
	d->pm4_present_last_accepted = d->pm4_3d_prim_accepted;
}

static inline void pm4_present_tick(AtiRage128ProbeDevice *d, uint64_t packet_seq)
{
	if (d->pm4_present_now == NULL)
		return;
	if (__builtin_expect(d->pm4_present_poll_skip != 0u &&
	                     d->pm4_present_target.generation ==
	                         d->pm4_present_last_target_generation, 1)) {
		d->pm4_present_poll_skip--;
		return;
	}
	pm4_present_tick_slow(d, packet_seq);
}

/* --- Bounded precursor window (issue #681) --------------------------------
 * Retains what the command stream actually decided immediately before an
 * accepted copy-present. Every field is read back from state the device already
 * maintains at execution time; nothing here reconstructs a packet, a vertex, a
 * texture, or an ordering after the fact. Retention is bound to the default-off
 * lifecycle observer, so an unbound observer costs nothing. */

static bool pm4_precursor_enabled(const AtiRage128ProbeDevice *d)
{
	return d->pm4_frame_lifecycle_fn != NULL;
}

/* A snapshot of the outcome counters a single packet can move. Classifying a
 * disposition from measured deltas keeps a reason from being asserted for a
 * packet that never incremented it. */
struct AtiRage128PrecursorCounters {
	uint64_t prim_accepted, prim_rejected;
	uint64_t prim_topology, prim_context, prim_sink, prim_overflow, prim_alloc;
	uint64_t copy_accepted, copy_rejected;
	uint64_t paint_accepted, paint_rejected;
	uint64_t hostdata_accepted, hostdata_rejected;
};

static void pm4_precursor_sample(const AtiRage128ProbeDevice *d,
                                 AtiRage128PrecursorCounters *c)
{
	c->prim_accepted = d->pm4_3d_prim_accepted;
	c->prim_rejected = d->pm4_3d_prim_rejected;
	c->prim_topology = d->pm4_3d_prim_reject_topology;
	c->prim_context = d->pm4_3d_prim_reject_context;
	c->prim_sink = d->pm4_3d_prim_reject_sink;
	c->prim_overflow = d->pm4_3d_vertex_packet_overflow;
	c->prim_alloc = d->pm4_3d_vertex_alloc_failures;
	c->copy_accepted = d->pm4_2d_copy_accepted;
	c->copy_rejected = d->pm4_2d_copy_rejected;
	c->paint_accepted = d->pm4_2d_paint_accepted;
	c->paint_rejected = d->pm4_2d_paint_rejected;
	c->hostdata_accepted = d->pm4_2d_hostdata_accepted;
	c->hostdata_rejected = d->pm4_2d_hostdata_rejected;
}

static void pm4_precursor_classify(const AtiRage128PrecursorCounters *before,
                                   const AtiRage128PrecursorCounters *after,
                                   uint8_t *disposition, uint8_t *reject)
{
	const bool accepted = after->prim_accepted != before->prim_accepted ||
	    after->copy_accepted != before->copy_accepted ||
	    after->paint_accepted != before->paint_accepted ||
	    after->hostdata_accepted != before->hostdata_accepted;
	const bool rejected = after->prim_rejected != before->prim_rejected ||
	    after->copy_rejected != before->copy_rejected ||
	    after->paint_rejected != before->paint_rejected ||
	    after->hostdata_rejected != before->hostdata_rejected;
	if (accepted && rejected)
		*disposition = ATI_RAGE128_PRECURSOR_DISP_MIXED;
	else if (accepted)
		*disposition = ATI_RAGE128_PRECURSOR_DISP_ACCEPTED;
	else if (rejected)
		*disposition = ATI_RAGE128_PRECURSOR_DISP_REJECTED;
	else
		*disposition = ATI_RAGE128_PRECURSOR_DISP_OBSERVED;
	if (!rejected) {
		*reject = ATI_RAGE128_PRECURSOR_REJECT_NONE;
		return;
	}
	/* Report the specific reason only when exactly one reason counter moved.
	 * A packet that moved several stays UNCLASSIFIED rather than picking one. */
	unsigned reasons = 0;
	uint8_t named = ATI_RAGE128_PRECURSOR_REJECT_UNCLASSIFIED;
	struct { uint64_t before, after; uint8_t reason; } candidates[] = {
	    {before->prim_topology, after->prim_topology,
	     ATI_RAGE128_PRECURSOR_REJECT_PRIM_TOPOLOGY},
	    {before->prim_context, after->prim_context,
	     ATI_RAGE128_PRECURSOR_REJECT_PRIM_CONTEXT},
	    {before->prim_sink, after->prim_sink,
	     ATI_RAGE128_PRECURSOR_REJECT_PRIM_SINK},
	    {before->prim_overflow, after->prim_overflow,
	     ATI_RAGE128_PRECURSOR_REJECT_PRIM_OVERFLOW},
	    {before->prim_alloc, after->prim_alloc,
	     ATI_RAGE128_PRECURSOR_REJECT_PRIM_ALLOC},
	    {before->copy_rejected, after->copy_rejected,
	     ATI_RAGE128_PRECURSOR_REJECT_COPY},
	    {before->paint_rejected, after->paint_rejected,
	     ATI_RAGE128_PRECURSOR_REJECT_PAINT},
	    {before->hostdata_rejected, after->hostdata_rejected,
	     ATI_RAGE128_PRECURSOR_REJECT_HOSTDATA},
	};
	for (unsigned i = 0; i < sizeof(candidates) / sizeof(candidates[0]); ++i) {
		if (candidates[i].after == candidates[i].before)
			continue;
		reasons++;
		named = candidates[i].reason;
	}
	*reject = reasons == 1u ? named : ATI_RAGE128_PRECURSOR_REJECT_UNCLASSIFIED;
}

static void pm4_precursor_record(AtiRage128ProbeDevice *d,
                                 const AtiRage128PrecursorDecision *decision)
{
	if (!pm4_precursor_enabled(d))
		return;
	d->pm4_precursor_ring[d->pm4_precursor_total %
	    ATI_RAGE128_PRECURSOR_DECISIONS] = *decision;
	d->pm4_precursor_total++;
}

static __attribute__((noinline)) void pm4_precursor_finish(
    AtiRage128ProbeDevice *d, const AtiRage128PrecursorCounters *before,
    AtiRage128PrecursorDecision *decision)
{
	if (!pm4_precursor_enabled(d))
		return;
	AtiRage128PrecursorCounters after = {};
	pm4_precursor_sample(d, &after);
	pm4_precursor_classify(before, &after, &decision->disposition,
	    &decision->reject);
	decision->target_generation_after = d->pm4_present_target.generation;
	pm4_precursor_record(d, decision);
}

/* Snapshot the window ending at the copy. Contiguity and the presence of the
 * named target primitive are measured here; a window failing either is handed
 * over as-is with its flags clear so the consumer marks that generation
 * UNMEASURED instead of interpolating across the hole. */
static void pm4_precursor_snapshot(const AtiRage128ProbeDevice *d,
                                   uint64_t target_packet_seq,
                                   uint64_t copy_packet_seq,
                                   AtiRage128FrameLifecyclePrecursor *window)
{
	*window = {};
	if (!pm4_precursor_enabled(d) || d->pm4_precursor_total == 0u)
		return;
	const uint64_t retained = d->pm4_precursor_total <
	    ATI_RAGE128_PRECURSOR_DECISIONS
	    ? d->pm4_precursor_total : ATI_RAGE128_PRECURSOR_DECISIONS;
	const uint64_t first_ordinal = d->pm4_precursor_total - retained;
	for (uint64_t i = 0; i < retained; ++i)
		window->decisions[i] = d->pm4_precursor_ring[
		    (first_ordinal + i) % ATI_RAGE128_PRECURSOR_DECISIONS];
	window->count = (uint32_t)retained;
	window->dropped_before = first_ordinal;
	window->first_seq = window->decisions[0].packet_seq;
	window->last_seq = window->decisions[retained - 1u].packet_seq;
	/* Gap-free means both internally contiguous and adjacent to the copy: the
	 * copy packet's own decision is classified only after this executor
	 * returns, so the window legitimately ends one packet earlier. */
	window->gap_free =
	    window->last_seq - window->first_seq == retained - 1u &&
	    window->last_seq + 1u == copy_packet_seq;
	for (uint64_t i = 0; i < retained; ++i)
		if (window->decisions[i].packet_seq == target_packet_seq)
			window->target_in_window = true;
	window->target = d->pm4_precursor_target;
	window->valid = true;
}

static bool pm4_execute_2d_copy(AtiRage128ProbeDevice *d, uint32_t cursor,
	                            uint32_t packet_words, uint64_t packet_seq,
	                            bool have_gui, uint32_t prefetched_gui)
{
	if (!d->pm4_2d_enabled)
		return true;
	/* ATI SDK F.18 defines BITBLT_MULTI settings followed by triples of source
	 * position, destination position, and dimensions. The live #681 packet is
	 * narrower: one unclipped 640x480 SRCCOPY between two linear pitch-640
	 * surfaces, ending at the visible 0x8000 screen. In plain terms, copy only
	 * the exact offscreen frame the game asked to present. */
	if (packet_words != 10u || d->copy32 == NULL) {
		if (d->pm4_2d_general)
			return pm4_execute_2d_copy_general(d, cursor, packet_words, have_gui, prefetched_gui);
		d->pm4_2d_copy_rejected++;
		uint32_t gui = 0u;
		if (have_gui)
			gui = prefetched_gui;
		else if (packet_words >= 2u)
			(void)pm4_read_word(d, d->pm4_indoff + (cursor + 1u) * 4u, &gui);
		pm4_note_2d_reject(d, 0x9bu, d->copy32 == NULL
		    ? ATI_RAGE128_2D_REJECT_SINK : ATI_RAGE128_2D_REJECT_LAYOUT,
		    gui, d->pm4_default_pitch_valid ? d->pm4_default_pitch * 8u : 0u,
		    packet_words);
		return true;
	}
	uint32_t words[9];
	uint32_t start_word = 0u;
	if (have_gui) {
		words[0] = prefetched_gui;
		start_word = 1u;
	}
	for (uint32_t i = start_word; i < 9u; ++i) {
		if (!pm4_read_word(d,
		        d->pm4_indoff + (cursor + i + 1u) * 4u, &words[i])) {
			d->pm4_gart_failures++;
			return false;
		}
	}
	const uint32_t pixel_bytes = pm4_present_pixel_bytes(words[0]);
	const uint32_t src_pitch = ((words[1] >> 21) & 0x03ffu) * 8u;
	const uint32_t dst_pitch = ((words[2] >> 21) & 0x03ffu) * 8u;
	const uint32_t src_offset = (words[1] & 0x001fffffu) * 32u;
	const uint32_t dst_offset = (words[2] & 0x001fffffu) * 32u;
	const uint32_t src_x = words[6] & 0xffffu;
	const uint32_t src_y = words[6] >> 16u;
	const uint32_t dst_x = words[7] & 0xffffu;
	const uint32_t dst_y = words[7] >> 16u;
	/* SDK BITBLT_MULTI packs height in the low half and width in the high half.
	 * Reversing these still looks bounded at 640x480 but misclassifies every
	 * authentic full-screen present as a partial destination. */
	const uint32_t width = words[8] >> 16u;
	const uint32_t height = words[8] & 0xffffu;
	const bool fast_present_shape =
	    (words[0] == 0x52cc33ffu || words[0] == 0x52cc36ffu) &&
	    ((words[1] | words[2]) & 0x80000000u) == 0u &&
	    pixel_bytes != 0u && src_pitch == 640u &&
	    dst_pitch == 640u && dst_offset == 0x00008000u &&
	    words[3] == 0x01e00280u &&
	    words[4] == 0u && words[5] == 0x01df027fu &&
	    words[6] == 0u && words[7] == 0u && words[8] == 0x028001e0u;
	if (d->pm4_2d_general && !fast_present_shape)
		return pm4_execute_2d_copy_general(d, cursor, packet_words, have_gui, prefetched_gui);
	const uint8_t source_relation = pm4_present_source_relation(
	    d, words[1], pixel_bytes, height);
	const uint8_t destination_relation = pm4_present_destination_relation(
	    words[2], pixel_bytes, dst_x, dst_y, width, height);
	d->pm4_present_copy_observed++;
	d->pm4_present_source_class[source_relation]++;
	d->pm4_present_destination_class[destination_relation]++;
	if (d->pm4_present_target.valid &&
	    d->pm4_present_target.base == 0x00008000u &&
	    d->pm4_present_target.pitch_pixels == 640u)
		d->pm4_present_direct_observed++;
	AtiRage128PresentationCopyEvent event = {};
	event.packet_seq = packet_seq;
	event.target_generation = d->pm4_present_target.generation;
	event.gui = words[0];
	event.src_packed = words[1];
	event.dst_packed = words[2];
	event.src_base = src_offset;
	event.src_pitch = src_pitch;
	event.dst_base = dst_offset;
	event.dst_pitch = dst_pitch;
	event.bytes_per_pixel = pixel_bytes;
	event.src_x = (uint16_t)src_x;
	event.src_y = (uint16_t)src_y;
	event.dst_x = (uint16_t)dst_x;
	event.dst_y = (uint16_t)dst_y;
	event.width = (uint16_t)width;
	event.height = (uint16_t)height;
	event.source_relation = source_relation;
	event.destination_relation = destination_relation;
	/* RRG-G04500-C defines packed pitch/offset fields, while Ps and the
	 * earlier QD stream choose different offscreen source offsets. Decode
	 * that documented field but keep every measured present invariant exact;
	 * this admits the Ps surface without turning arbitrary opcode 0x9b work
	 * into a framebuffer copy. */
	/* SDG F.7: packed descriptors carry TILE in bit 31. copy32 accepts
	 * linear byte rows, so neither source nor destination may request tiling.
	 * This does not change the separately implemented tiled upload lanes. */
	/* SDG F.7: GUI controls the ROP, source and optional SETTINGS layout.
	 * Only these captured SRCCOPY grammars are implemented by this linear
	 * sink; destination depth alone cannot authorize XOR or another layout. */
	if ((words[0] != 0x52cc33ffu && words[0] != 0x52cc36ffu) ||
	    ((words[1] | words[2]) & 0x80000000u) != 0u ||
	    pixel_bytes == 0u || src_pitch != 640u ||
	    dst_pitch != 640u || dst_offset != 0x00008000u ||
	    words[3] != 0x01e00280u ||
	    words[4] != 0u || words[5] != 0x01df027fu ||
	    words[6] != 0u || words[7] != 0u || words[8] != 0x028001e0u) {
		d->pm4_2d_copy_rejected++;
		pm4_note_2d_reject(d, 0x9bu, ATI_RAGE128_2D_REJECT_SHAPE, words[0],
		                   dst_pitch, packet_words);
		return true;
	}
	const bool capture = source_relation == ATI_RAGE128_PRESENT_REL_EXACT &&
	    destination_relation == ATI_RAGE128_PRESENT_DST_EXACT &&
	    d->pm4_present_capture_armed &&
	    d->pm4_present_capture_armed_target_generation ==
	        d->pm4_present_target.generation;
	if (capture) {
		d->pm4_present_capture_armed = false;
		d->pm4_present_capture = {};
		d->pm4_present_capture.armed_second =
		    d->pm4_present_capture_armed_second;
		d->pm4_present_capture.target_generation =
		    d->pm4_present_capture_armed_target_generation;
		d->pm4_present_capture.attempted = true;
		d->pm4_present_capture.copy_packet_seq = packet_seq;
		d->pm4_present_capture.result.valid = d->pm4_present_capture_fn(
		    d->pm4_present_capture_opaque, false, src_offset, src_pitch,
		    dst_offset, dst_pitch, pixel_bytes, 640u, 480u,
		    &d->pm4_present_capture.result);
	}
	if (!d->copy32(d->copy32_opaque,
	        src_offset, src_pitch, dst_offset, dst_pitch, pixel_bytes,
	        0u, 0u, 0u, 0u, 640u, 480u)) {
		d->pm4_2d_copy_rejected++;
		pm4_note_2d_reject(d, 0x9bu, ATI_RAGE128_2D_REJECT_SINK, words[0],
		                   dst_pitch, packet_words);
		return true;
	}
	/* Publish only after the authentic sink succeeds. Calling the observer before
	 * the sink would let a rejected copy masquerade as a visible frame. */
	if (source_relation == ATI_RAGE128_PRESENT_REL_EXACT &&
	    destination_relation == ATI_RAGE128_PRESENT_DST_EXACT &&
	    d->pm4_frame_lifecycle_fn != NULL) {
		AtiRage128FrameLifecycleIdentity identity = {};
		identity.copy_packet_seq = packet_seq;
		identity.target_packet_seq = d->pm4_present_target.packet_seq;
		identity.target_generation = d->pm4_present_target.generation;
		identity.src_offset = src_offset;
		identity.src_pitch_pixels = src_pitch;
		identity.dst_offset = dst_offset;
		identity.dst_pitch_pixels = dst_pitch;
		identity.bytes_per_pixel = pixel_bytes;
		identity.width = 640u;
		identity.height = 480u;
		/* The copy packet's own decision is recorded by the walker after this
		 * executor returns, so the window ends at the last completed packet. */
		pm4_precursor_snapshot(d, identity.target_packet_seq, packet_seq,
		    &identity.precursor);
		if (identity.precursor.valid && !identity.precursor.gap_free)
			d->pm4_precursor_windows_gapped++;
		if (identity.precursor.valid && !identity.precursor.target_in_window)
			d->pm4_precursor_windows_targetless++;
		d->pm4_frame_lifecycle_attempted++;
		if (d->pm4_frame_lifecycle_fn(d->pm4_frame_lifecycle_opaque,
		        &identity))
			d->pm4_frame_lifecycle_published++;
		else
			d->pm4_frame_lifecycle_rejected++;
	}
	if (capture && d->pm4_present_capture.result.valid) {
		d->pm4_present_capture.result.valid = d->pm4_present_capture_fn(
		    d->pm4_present_capture_opaque, true, src_offset, src_pitch,
		    dst_offset, dst_pitch, pixel_bytes, 640u, 480u,
		    &d->pm4_present_capture.result);
		d->pm4_present_capture.nonvacuous =
		    d->pm4_present_capture.result.valid &&
		    d->pm4_present_capture.result.source_nonzero_bytes != 0u;
	}
	d->pm4_2d_copy_accepted++;
	if (source_relation == ATI_RAGE128_PRESENT_REL_EXACT &&
	    destination_relation == ATI_RAGE128_PRESENT_DST_EXACT)
		d->pm4_present_pageflip_observed++;
	event.outcome = 1u;
	const uint64_t ordinal = d->pm4_present_copy_event_total++;
	d->pm4_present_copy_events[ordinal % ATI_RAGE128_PRESENT_COPY_SLOTS] = event;
	return true;
}

static void pm4_lower_hostdata_close(
    AtiRage128ProbeDevice *d, AtiRage128LowerHostdataDisposition disposition);

static void pm4_capture_rejected_tex_candidate(AtiRage128ProbeDevice *d,
    uint32_t cursor, uint32_t packet_words, uint64_t packet_seq,
    AtiRage128PM4HostdataRejectReason reason)
{
	d->pm4_reject_tex_considered++;
	if (packet_words < 10u)
		return;
	AtiRage128RejectedTexCandidate c = {};
	c.seq = packet_seq;
	c.packet_words = packet_words;
	c.reject_stage = (uint8_t)reason;
	if (!pm4_read_word(d, d->pm4_indoff + cursor * 4u, &c.header))
		return;
	for (unsigned i = 0u; i < 9u; ++i)
		if (!pm4_read_word(d, d->pm4_indoff + (cursor + i + 1u) * 4u,
		        &c.setup[i]))
			return;
	c.x = (uint16_t)c.setup[6]; c.y = (uint16_t)(c.setup[6] >> 16u);
	c.width = (uint16_t)c.setup[7]; c.height = (uint16_t)(c.setup[7] >> 16u);
	c.raster_word_count = c.setup[8];
	AtiRage128TextureUploadDescriptor descriptor = {};
	if (c.width == 0u || c.height == 0u ||
	    c.raster_word_count != ((uint64_t)c.width * c.height + 1u) / 2u ||
	    c.raster_word_count > packet_words - 10u ||
	    !AtiRage128DecodeHostdata16Descriptor(c.setup[1], c.width, c.height,
	        &descriptor))
		return;
	c.base = descriptor.base; c.pitch = descriptor.pitch_pixels;
	c.tiled = descriptor.tiled ? 1u : 0u;
	c.extent_begin = UINT64_MAX; c.extent_end = 0u;
	c.row_span_hash = UINT64_C(14695981039346656037);
	for (uint32_t row = 0u; row < c.height; ++row) {
		uint64_t first = UINT64_MAX, last = 0u;
		for (uint32_t col = 0u; col < c.width; ++col) {
			uint64_t address = 0u;
			if (!AtiRage128TextureByteAddress(c.setup[1], c.pitch, 2u,
			        c.x + col, c.y + row, &address))
				return;
			if (address < first) first = address;
			if (address + 2u > last) last = address + 2u;
		}
		if (first < c.extent_begin) c.extent_begin = first;
		if (last > c.extent_end) c.extent_end = last;
		c.row_span_hash ^= first; c.row_span_hash *= UINT64_C(1099511628211);
		c.row_span_hash ^= last; c.row_span_hash *= UINT64_C(1099511628211);
	}
	c.payload_hash = UINT64_C(14695981039346656037);
	for (uint32_t i = 0u; i < c.raster_word_count; ++i) {
		uint32_t word = 0u;
		if (!pm4_read_word(d, d->pm4_indoff + (cursor + 10u + i) * 4u,
		        &word)) { c.payload_read_failures++; break; }
		c.payload_words_read++;
		c.payload_nonzero += word != 0u ? 1u : 0u;
		c.payload_hash ^= word; c.payload_hash *= UINT64_C(1099511628211);
	}
	c.payload_complete = c.payload_words_read == c.raster_word_count ? 1u : 0u;
	c.decoded_valid = 1u;
	d->pm4_reject_tex_decoded++;
	const uint64_t ordinal = d->pm4_reject_tex_total++;
	const unsigned slot = (unsigned)(ordinal % ATI_RAGE128_REJECT_TEX_CANDIDATES);
	if (ordinal >= ATI_RAGE128_REJECT_TEX_CANDIDATES)
		d->pm4_reject_tex_overwritten++;
	d->pm4_reject_tex_candidates[slot] = c;
}

void AtiRage128ProbeObserveRejectedTexJoin(AtiRage128ProbeDevice *d,
    uint64_t trigger_seq, uint8_t trigger_kind)
{
	if ((d->pm4_3d_prim_tex_valid & 0x1fffu) != 0x1fffu)
		return;
	const uint32_t size = d->pm4_3d_prim_tex[2];
	uint16_t overlap_mask = 0u;
	const AtiRage128RejectedTexCandidate *newest = NULL;
	uint16_t matches = 0u;
	for (unsigned i = 0u; i < ATI_RAGE128_REJECT_TEX_CANDIDATES; ++i) {
		const AtiRage128RejectedTexCandidate &c = d->pm4_reject_tex_candidates[i];
		if (!c.decoded_valid || !c.payload_complete || c.seq >= trigger_seq)
			continue;
		uint16_t local = 0u;
		for (unsigned mip = 0u; mip < ATI_RAGE128_TEXTURE_PAIR_MIPS; ++mip) {
			const uint32_t raw = d->pm4_3d_prim_tex[mip + 3u];
			const uint64_t base = raw & 0x03ffffffu;
			const uint32_t w = 1u << (((size >> 4u) & 15u) > mip ?
			    ((size >> 4u) & 15u) - mip : 0u);
			const uint32_t h = 1u << (((size >> 8u) & 15u) > mip ?
			    ((size >> 8u) & 15u) - mip : 0u);
			const uint64_t end = base + (uint64_t)w * h * 2u;
			if (w <= 32u && h <= 32u && base < c.extent_end &&
			    end > c.extent_begin)
				local |= (uint16_t)(1u << mip);
		}
		if (local != 0u) {
			matches++; overlap_mask |= local;
			if (newest == NULL || c.seq > newest->seq) newest = &c;
		}
	}
	if (newest == NULL) { d->pm4_reject_tex_no_overlap++; return; }
	d->pm4_reject_tex_overlap++;
	AtiRage128RejectedTexJoin event = {};
	event.trigger_seq = trigger_seq; event.candidate_seq = newest->seq;
	event.candidate_extent_begin = newest->extent_begin;
	event.candidate_extent_end = newest->extent_end;
	event.candidate_base = newest->base; event.tex_size_pitch = size;
	event.mip_overlap = overlap_mask; event.matching_candidates = matches;
	event.trigger_kind = trigger_kind; event.ambiguous = matches > 1u ? 1u : 0u;
	for (unsigned i = 0u; i < ATI_RAGE128_REJECT_TEX_CANDIDATES; ++i) {
		const AtiRage128RejectedTexCandidate &c = d->pm4_reject_tex_candidates[i];
		if (c.seq > newest->seq && c.seq < trigger_seq &&
		    c.extent_begin < newest->extent_end && c.extent_end > newest->extent_begin)
			event.rejected_intervening = 1u;
	}
	for (unsigned i = 0u; i < ATI_RAGE128_REJECT_TEX_CANDIDATES; ++i) {
		const AtiRage128AcceptedTexWriter &w = d->pm4_accept_tex_writers[i];
		if (w.seq > newest->seq && w.seq < trigger_seq &&
		    w.extent_begin < newest->extent_end &&
		    w.extent_end > newest->extent_begin)
			event.accepted_intervening = 1u;
	}
	event.ambiguous |= event.accepted_intervening || event.rejected_intervening;
	d->pm4_reject_tex_accepted_intervening +=
	    event.accepted_intervening != 0u;
	d->pm4_reject_tex_rejected_intervening +=
	    event.rejected_intervening != 0u;
	d->pm4_reject_tex_ambiguous += event.ambiguous != 0u;
	d->pm4_reject_tex_fired++;
	if (d->pm4_reject_tex_join_count < 16u)
		d->pm4_reject_tex_joins[d->pm4_reject_tex_join_count++] = event;
}

static bool pm4_execute_2d_hostdata(AtiRage128ProbeDevice *d, uint32_t cursor,
                                   uint32_t packet_words, uint64_t packet_seq)
{
	const bool measured_large_body = packet_words == 16138u;
	const bool measured_large_tail = packet_words == 266u;
	const bool measured_large = measured_large_body || measured_large_tail;
	const int lower_family = packet_words == 42u ? 0 : packet_words == 138u ? 1 : -1;
	/* Any later HOSTDATA packet can replace texture storage, including a shape
	 * this lower-mip observer does not understand. Close the old window before
	 * classifying the newcomer so a later TEX write cannot forge a causal join. */
	if (d->pm4_lower_hostdata_pending) {
		const AtiRage128LowerHostdataPacket &pending =
		    d->pm4_lower_hostdata_ring[d->pm4_lower_hostdata_pending_family]
		        [d->pm4_lower_hostdata_pending_slot];
		if (pending.seq != packet_seq) {
			pm4_lower_hostdata_close(
			    d, ATI_RAGE128_LOWER_DISP_SUPERSEDED);
		}
	}
	if (lower_family >= 0) {
		const uint64_t ordinal = d->pm4_lower_hostdata_total[lower_family]++;
		const unsigned ring_slot =
		    (unsigned)(ordinal % ATI_RAGE128_LOWER_HOSTDATA_RING_SLOTS);
		if (ordinal >= ATI_RAGE128_LOWER_HOSTDATA_RING_SLOTS)
			d->pm4_lower_hostdata_overwritten[lower_family]++;
		AtiRage128LowerHostdataPacket &capture =
		    d->pm4_lower_hostdata_ring[lower_family][ring_slot];
		capture = {};
		capture.seq = packet_seq;
		capture.packet_words = packet_words;
		capture.hash = UINT64_C(14695981039346656037);
		capture.disposition = 0xffu;
		capture.join_outcome = 0xffu;
		for (uint32_t i = 0u; i < packet_words; ++i) {
			uint32_t word = 0u;
			if (!pm4_read_word(d, d->pm4_indoff + (cursor + i) * 4u, &word)) {
				capture.read_failures++;
				break;
			}
			capture.words[i] = word;
			capture.words_read++;
			capture.nonzero += word != 0u ? 1u : 0u;
			for (unsigned shift = 0u; shift < 32u; shift += 8u) {
				capture.hash ^= (uint8_t)(word >> shift);
				capture.hash *= UINT64_C(1099511628211);
			}
		}
		capture.complete = capture.words_read == packet_words;
		if (!capture.complete) {
			d->pm4_lower_hostdata_read_fail[lower_family]++;
			capture.disposition = ATI_RAGE128_LOWER_DISP_READ_FAILURE;
			d->pm4_lower_hostdata_disposition[lower_family]
			    [ATI_RAGE128_LOWER_DISP_READ_FAILURE]++;
		} else {
			d->pm4_lower_hostdata_complete[lower_family]++;
			AtiRage128DecodeLowerHostdata(&capture);
			d->pm4_lower_hostdata_pending = true;
			d->pm4_lower_hostdata_pending_family = (uint8_t)lower_family;
			d->pm4_lower_hostdata_pending_slot = (uint8_t)ring_slot;
		}
	}
	const bool measured64 = packet_words == 2058u;
	bool measured32 = packet_words == 522u;
	if (measured64)
		d->pm4_hostdata64_total++;
	if (measured32)
		d->pm4_hostdata32_total++;
	d->pm4_hostdata94_observed++;
	int length_slot = -1;
	for (unsigned i = 0u; i < d->pm4_hostdata94_length_count; ++i) {
		if (d->pm4_hostdata94_lengths[i].packet_words == packet_words) {
			length_slot = (int)i;
			break;
		}
	}
	if (length_slot < 0 && d->pm4_hostdata94_length_count <
	        ATI_RAGE128_PM4_HOSTDATA_LENGTH_SLOTS) {
		length_slot = d->pm4_hostdata94_length_count++;
		d->pm4_hostdata94_lengths[length_slot].packet_words = packet_words;
	}
	if (length_slot >= 0)
	{
		AtiRage128PM4HostdataLength &length =
		    d->pm4_hostdata94_lengths[length_slot];
		if (length.observed == 0u)
			length.first_seq = packet_seq;
		length.last_seq = packet_seq;
		length.observed++;
	}
	else
		d->pm4_hostdata94_hist_overflow[0]++;

	auto classify = [d, length_slot](unsigned outcome, int reason) {
		uint64_t *total = outcome == 1u ? &d->pm4_hostdata94_accepted :
		                  outcome == 2u ? &d->pm4_hostdata94_layout_rejected :
		                                  &d->pm4_hostdata94_other;
		++*total;
		if (length_slot < 0) {
			d->pm4_hostdata94_hist_overflow[outcome]++;
			return;
		}
		AtiRage128PM4HostdataLength &length =
		    d->pm4_hostdata94_lengths[length_slot];
		if (outcome == 1u)
			length.accepted++;
		else if (outcome == 2u)
			length.layout_rejected++;
		else
			length.other++;
		if (reason >= 0)
			length.reason_mask |= (uint16_t)(1u << reason);
	};

	auto capture_layout = [d, cursor, packet_words, packet_seq]() {
		AtiRage128PM4HostdataLayoutSample sample = {};
		sample.seq = packet_seq;
		sample.packet_words = packet_words;
		sample.reason_mask =
		    (uint16_t)(1u << ATI_RAGE128_HOSTDATA_REJECT_LAYOUT);
		sample.dp_datatype = d->pm4_dp_datatype;
		sample.body_hash = UINT64_C(14695981039346656037);
		sample.payload_hash = UINT64_C(14695981039346656037);
		uint32_t raster_start = 9u;
		const uint32_t body_words = packet_words > 0u ? packet_words - 1u : 0u;
		/* Classify from only the setup prefix (<=9 words) first. Once the bounded
		 * sample slots saturate or match an existing entry, every layout/default/
		 * general/candidate counter is updated without re-reading and FNV-1a
		 * hashing the entire raster body only to discard the sample. */
		const uint32_t classify_words = body_words < 9u ? body_words : 9u;
		uint32_t prefix_read = 0u;
		bool prefix_failed = false;
		for (uint32_t i = 0u; i < classify_words; ++i) {
			uint32_t word = 0u;
			if (!pm4_read_word(d,
			        d->pm4_indoff + (cursor + i + 1u) * 4u, &word)) {
				sample.body_read_failures++;
				d->pm4_hostdata94_read_failures++;
				prefix_failed = true;
				break;
			}
			sample.payload[i] = word;
			sample.raw_valid |= (uint16_t)(1u << i);
			prefix_read++;
		}
		const bool default_destination = prefix_read != 0u &&
		    (sample.payload[0] == 0x73cc33f8u ||
		     sample.payload[0] == 0x73cc36f8u);
		if (default_destination)
			raster_start = 8u;
		sample.raster_start = (uint8_t)raster_start;
		sample.conditional_layout = default_destination ? 1u : 0u;
		sample.setup_valid = default_destination
		    ? packet_words >= 9u && (sample.raw_valid & 0x00ffu) == 0x00ffu
		    : packet_words >= 10u && (sample.raw_valid & 0x01ffu) == 0x01ffu;
		uint32_t gui_datatype = 0u;
		uint64_t pixels = 0u;
		if (sample.setup_valid) {
			sample.gui = sample.payload[0];
			if (default_destination) {
				/* SDK-G04000 F.7/F.11: GUI, two destination scissors, then
				 * ineffective color-source FRGD/BKGD, BaseY|BaseX, H|W, NUMBER.
				 * Keep this observation-only; it does not widen execution below. */
				sample.clip_top_left = sample.payload[1];
				sample.clip_bottom_right = sample.payload[2];
				sample.xy = sample.payload[5];
				sample.wh = sample.payload[6];
				sample.raster_word_count = sample.payload[7];
			} else {
				sample.descriptor = sample.payload[1];
				sample.clip_top_left = sample.payload[2];
				sample.clip_bottom_right = sample.payload[3];
				sample.xy = sample.payload[6];
				sample.wh = sample.payload[7];
				sample.raster_word_count = sample.payload[8];
			}
			sample.predicted_x = (uint16_t)sample.xy;
			sample.predicted_y = (uint16_t)(sample.xy >> 16u);
			sample.predicted_width = (uint16_t)sample.wh;
			sample.predicted_height = (uint16_t)(sample.wh >> 16u);
			gui_datatype = (sample.gui >> 8u) & 0x0fu;
			pixels = (uint64_t)sample.predicted_width *
			    sample.predicted_height;
			sample.expected_raster_word_count = gui_datatype == 3u
			    ? (uint32_t)(pixels / 2u)
			    : gui_datatype == 6u ? (uint32_t)pixels : 0u;
			const uint32_t width = sample.predicted_width;
			/* These are observation-only structural predicates. In particular,
			 * descriptor form, tiling, and texture overlap cannot promote a packet
			 * into the reserved candidate class or license its execution. */
			sample.candidate = packet_words == 10u + sample.raster_word_count &&
			    gui_datatype == 3u && width == sample.predicted_height &&
			    width >= 8u && width <= 64u && (width & (width - 1u)) == 0u &&
			    sample.raster_word_count == sample.expected_raster_word_count;
			if (default_destination) {
				const bool exact_count = pixels != 0u && (pixels &
				    (gui_datatype == 3u ? 1u : 0u)) == 0u &&
				    sample.raster_word_count == sample.expected_raster_word_count &&
				    packet_words == 9u + sample.raster_word_count;
				const uint32_t clip_left = sample.clip_top_left & 0x3fffu;
				const uint32_t clip_top = (sample.clip_top_left >> 16u) & 0x3fffu;
				const uint32_t clip_right = sample.clip_bottom_right & 0x3fffu;
				const uint32_t clip_bottom =
				    (sample.clip_bottom_right >> 16u) & 0x3fffu;
				const bool state_valid = d->pm4_default_offset_valid &&
				    d->pm4_default_pitch_valid && d->pm4_default_pitch <= 0x1fffu;
				sample.predicted_valid = exact_count && state_valid &&
				    clip_left <= clip_right && clip_top <= clip_bottom;
			}
		}
		if (default_destination) {
			d->pm4_hostdata_default_observed++;
			if (!sample.predicted_valid)
				d->pm4_hostdata_default_invalid++;
		}

		const bool store_large = packet_words == 16138u || packet_words == 266u;
		bool store_tail522 = false;
		if (packet_words == 522u && sample.setup_valid && !default_destination &&
		    gui_datatype == 3u && sample.predicted_x == 0u &&
		    sample.predicted_y == 252u && sample.predicted_width == 256u &&
		    sample.predicted_height == 4u && sample.raster_word_count == 512u &&
		    sample.expected_raster_word_count == 512u) {
			AtiRage128TextureUploadDescriptor desc_check = {};
			if (AtiRage128DecodeHostdata16Descriptor(sample.descriptor,
			        sample.predicted_width, sample.predicted_height, &desc_check) &&
			    desc_check.tiled && desc_check.pitch_pixels == 256u)
				store_tail522 = true;
		}

		/* Generic traffic gets eight slots, while four slots are permanently
		 * reserved for the only possible candidate widths. Thus early unrelated
		 * packets cannot hide the first 8/16/32/64 candidate observation. */
		bool store_candidate = false;
		bool store_general = false;
		if (sample.candidate) {
			d->pm4_hostdata94_candidate_total++;
			bool duplicate = false;
			for (unsigned i = 0u; i < d->pm4_hostdata94_candidate_sample_count; ++i) {
				const unsigned slot = ATI_RAGE128_PM4_HOSTDATA_GENERAL_SAMPLES + i;
				if (d->pm4_hostdata94_layout_samples[slot].predicted_width ==
				    sample.predicted_width) {
					d->pm4_hostdata94_candidate_duplicate++;
					duplicate = true;
					break;
				}
			}
			if (!duplicate) {
				if (d->pm4_hostdata94_candidate_sample_count >=
				        ATI_RAGE128_PM4_HOSTDATA_CANDIDATE_SAMPLES) {
					d->pm4_hostdata94_candidate_overflow++;
					d->pm4_hostdata94_layout_sample_overflow++;
				} else {
					store_candidate = true;
				}
			}
		} else {
			d->pm4_hostdata94_general_total++;
			bool duplicate = false;
			for (unsigned i = 0u; i < d->pm4_hostdata94_general_sample_count; ++i) {
				if (d->pm4_hostdata94_layout_samples[i].packet_words == packet_words) {
					d->pm4_hostdata94_general_duplicate++;
					duplicate = true;
					break;
				}
			}
			if (!duplicate) {
				if (d->pm4_hostdata94_general_sample_count >=
				        ATI_RAGE128_PM4_HOSTDATA_GENERAL_SAMPLES) {
					d->pm4_hostdata94_general_overflow++;
					d->pm4_hostdata94_layout_sample_overflow++;
				} else {
					store_general = true;
				}
			}
		}

		if (!store_large && !store_tail522 && !store_candidate && !store_general)
			return;

		if (pm4_read_word(d, d->pm4_indoff + cursor * 4u, &sample.header))
			sample.header_valid = 1u;
		else {
			sample.body_read_failures++;
			d->pm4_hostdata94_read_failures++;
		}
		auto fold_word = [&sample, raster_start](uint32_t i, uint32_t word) {
			sample.body_words_read++;
			sample.body_nonzero += word != 0u ? 1u : 0u;
			for (unsigned shift = 0u; shift < 32u; shift += 8u) {
				sample.body_hash ^= (uint8_t)(word >> shift);
				sample.body_hash *= UINT64_C(1099511628211);
			}
			/* F.11's default-destination form omits DST_PITCH_OFFSET, so its raster
			 * starts one word earlier than the explicit texture-upload form. Derive
			 * that boundary from GUI_CONTROL; a fixed index hashes the first pixel as
			 * setup and made valid Finder packets look structurally impossible. */
			if (i >= raster_start) {
				sample.payload_words_read++;
				sample.payload_nonzero += word != 0u ? 1u : 0u;
				for (unsigned shift = 0u; shift < 32u; shift += 8u) {
					sample.payload_hash ^= (uint8_t)(word >> shift);
					sample.payload_hash *= UINT64_C(1099511628211);
				}
			}
			if (i < ATI_RAGE128_PM4_HOSTDATA_PREFIX_WORDS) {
				sample.payload[i] = word;
				sample.raw_valid |= (uint16_t)(1u << i);
			}
		};
		for (uint32_t i = 0u; i < prefix_read; ++i)
			fold_word(i, sample.payload[i]);
		if (!prefix_failed) {
			for (uint32_t i = prefix_read; i < body_words; ++i) {
				uint32_t word = 0u;
				if (!pm4_read_word(d,
				        d->pm4_indoff + (cursor + i + 1u) * 4u, &word)) {
					sample.body_read_failures++;
					if (i >= 9u)
						sample.payload_read_failures++;
					d->pm4_hostdata94_read_failures++;
					break;
				}
				fold_word(i, word);
			}
		}
		if (sample.setup_valid) {
			AtiRage128TextureUploadDescriptor descriptor = {};
			if (default_destination) {
				if (sample.predicted_valid) {
					const uint32_t clip_left = sample.clip_top_left & 0x3fffu;
					const uint32_t clip_top = (sample.clip_top_left >> 16u) & 0x3fffu;
					const uint32_t clip_right = sample.clip_bottom_right & 0x3fffu;
					const uint32_t clip_bottom =
					    (sample.clip_bottom_right >> 16u) & 0x3fffu;
					sample.predicted_base = d->pm4_default_offset;
					sample.predicted_pitch = d->pm4_default_pitch * 8u;
					const uint32_t pixel_bytes = gui_datatype == 3u ? 2u : 4u;
					const uint64_t rect_right = (uint64_t)sample.predicted_x +
					    sample.predicted_width;
					const uint64_t rect_bottom = (uint64_t)sample.predicted_y +
					    sample.predicted_height;
					const uint64_t left = sample.predicted_x > clip_left
					    ? sample.predicted_x : clip_left;
					const uint64_t top = sample.predicted_y > clip_top
					    ? sample.predicted_y : clip_top;
					const uint64_t right = rect_right < (uint64_t)clip_right + 1u
					    ? rect_right : (uint64_t)clip_right + 1u;
					const uint64_t bottom = rect_bottom < (uint64_t)clip_bottom + 1u
					    ? rect_bottom : (uint64_t)clip_bottom + 1u;
					if (left < right && top < bottom) {
						sample.predicted_extent_begin = sample.predicted_base +
						    top * sample.predicted_pitch * pixel_bytes +
						    left * pixel_bytes;
						sample.predicted_extent_end = sample.predicted_base +
						    (bottom - 1u) * sample.predicted_pitch * pixel_bytes +
						    right * pixel_bytes;
					}
				}
			} else if (AtiRage128DecodeHostdata16Descriptor(sample.descriptor,
			        sample.predicted_width, sample.predicted_height, &descriptor)) {
				/* The tail packet starts at y=126. The generic descriptor helper
				 * describes an origin rectangle, so offset only non-origin observations
				 * through the documented tiled address transform before reporting extent. */
				if ((sample.predicted_x != 0u || sample.predicted_y != 0u) &&
				    (uint32_t)sample.predicted_x + sample.predicted_width <=
				        descriptor.pitch_pixels) {
					uint64_t min_relative = UINT64_MAX, max_relative = 0u;
					const uint32_t pitch_bytes = descriptor.pitch_pixels * 2u;
					for (uint32_t y = 0u; y < sample.predicted_height; ++y) {
						for (uint32_t x = 0u; x < sample.predicted_width; ++x) {
							const uint32_t absolute_x = sample.predicted_x + x;
							const uint32_t absolute_y = sample.predicted_y + y;
							const uint64_t relative = descriptor.tiled
							    ? AtiRage128TiledByteOffset(
							          pitch_bytes, absolute_x * 2u, absolute_y)
							    : (uint64_t)absolute_y * pitch_bytes +
							          (uint64_t)absolute_x * 2u;
							if (relative < min_relative) min_relative = relative;
							if (relative > max_relative) max_relative = relative;
						}
					}
					descriptor.extent_begin = descriptor.base + min_relative;
					descriptor.extent_end = descriptor.base + max_relative + 2u;
				}
				sample.predicted_valid = 1u;
				sample.predicted_base = descriptor.base;
				sample.predicted_pitch = descriptor.pitch_pixels;
				sample.tiled = descriptor.tiled ? 1u : 0u;
				sample.predicted_extent_begin = descriptor.extent_begin;
				sample.predicted_extent_end = descriptor.extent_end;
				for (unsigned mip = 0u; mip < ATI_RAGE128_TEXTURE_PAIR_MIPS; ++mip) {
					const unsigned state_slot = mip + 3u;
					if ((d->pm4_3d_prim_tex_valid & (1u << state_slot)) == 0u)
						continue;
					const uint64_t base =
					    d->pm4_3d_prim_tex[state_slot] & 0x03ffffffu;
					if (base >= descriptor.extent_begin &&
					    base < descriptor.extent_end)
						sample.texture_offset_overlap++;
				}
			}
		}

		/* Generic slots are commonly saturated before Deus Ex creates its large
		 * zero textures. Reserve chronology for only the two measured split sizes;
		 * this is observation, not another packet grammar or execution license. */
		if (store_large) {
			const uint64_t ordinal = d->pm4_hostdata94_large_total++;
			const unsigned slot =
			    (unsigned)(ordinal % ATI_RAGE128_PM4_HOSTDATA_LARGE_SAMPLES);
			if (ordinal >= ATI_RAGE128_PM4_HOSTDATA_LARGE_SAMPLES)
				d->pm4_hostdata94_large_overwritten++;
			d->pm4_hostdata94_large_samples[slot] = sample;
		}
		/* The same c208 length also carries Apple's tiled final four rows. Keep
		 * this decoded shape before generic length deduplication, but continue into
		 * the unchanged geometry reject; observation is not an execution license. */
		if (store_tail522) {
			const uint64_t ordinal = d->pm4_hostdata94_tail522_total++;
			const unsigned slot = (unsigned)(ordinal %
			    ATI_RAGE128_PM4_HOSTDATA_TAIL522_SAMPLES);
			if (ordinal >= ATI_RAGE128_PM4_HOSTDATA_TAIL522_SAMPLES)
				d->pm4_hostdata94_tail522_overwritten++;
			d->pm4_hostdata94_tail522_samples[slot] = sample;
		}

		if (store_candidate) {
			const unsigned slot = ATI_RAGE128_PM4_HOSTDATA_GENERAL_SAMPLES +
			    d->pm4_hostdata94_candidate_sample_count++;
			d->pm4_hostdata94_layout_samples[slot] = sample;
		} else if (store_general) {
			d->pm4_hostdata94_layout_samples[
			    d->pm4_hostdata94_general_sample_count++] = sample;
		}
		d->pm4_hostdata94_layout_sample_count =
		    d->pm4_hostdata94_general_sample_count +
		        d->pm4_hostdata94_candidate_sample_count;
	};

	auto reject = [d, cursor, packet_words, packet_seq, &classify](
	        AtiRage128PM4HostdataRejectReason reason) {
		pm4_capture_rejected_tex_candidate(d, cursor, packet_words, packet_seq,
		    reason);
		if (reason != ATI_RAGE128_HOSTDATA_REJECT_READ) {
			/* #2660 ledger; pitch is DEFAULT_PITCH because explicit-destination
			 * forms carry theirs in the packet and are texture uploads. */
			uint32_t gui = 0u;
			if (packet_words >= 2u)
				(void)pm4_read_word(d, d->pm4_indoff + (cursor + 1u) * 4u, &gui);
			pm4_note_2d_reject(d, 0x94u,
			    reason == ATI_RAGE128_HOSTDATA_REJECT_LAYOUT ? ATI_RAGE128_2D_REJECT_LAYOUT :
			    reason == ATI_RAGE128_HOSTDATA_REJECT_STATE ? ATI_RAGE128_2D_REJECT_STATE :
			    reason == ATI_RAGE128_HOSTDATA_REJECT_GUI ? ATI_RAGE128_2D_REJECT_GUI :
			    reason == ATI_RAGE128_HOSTDATA_REJECT_GEOMETRY ? ATI_RAGE128_2D_REJECT_RECT :
			    reason == ATI_RAGE128_HOSTDATA_REJECT_SINK ? ATI_RAGE128_2D_REJECT_SINK :
			    ATI_RAGE128_2D_REJECT_SHAPE,
			    gui, d->pm4_default_pitch_valid ? d->pm4_default_pitch * 8u : 0u,
			    packet_words);
		}
		if (packet_words == 8202u) {
			const uint64_t ordinal = d->pm4_hostdata8202_reject_total++;
			const unsigned slot = (unsigned)(ordinal %
			    ATI_RAGE128_PM4_HOSTDATA8202_REJECT_SAMPLES);
			if (ordinal >= ATI_RAGE128_PM4_HOSTDATA8202_REJECT_SAMPLES)
				d->pm4_hostdata8202_reject_overwritten++;
			AtiRage128PM4Hostdata8202RejectSample &sample =
			    d->pm4_hostdata8202_reject_samples[slot];
			sample = {};
			sample.seq = packet_seq;
			sample.packet_words = packet_words;
			sample.reject_stage = (uint8_t)reason;
			sample.dp_datatype = d->pm4_dp_datatype;
			sample.dp_datatype_valid = d->pm4_dp_datatype_valid ? 1u : 0u;
			sample.dp_datatype_provenance = d->pm4_dp_datatype_provenance;
			if (pm4_read_word(d, d->pm4_indoff + cursor * 4u, &sample.header))
				sample.raw_valid |= 1u;
			for (unsigned i = 0u; i < 9u; ++i) {
				if (!pm4_read_word(d, d->pm4_indoff +
				        (cursor + i + 1u) * 4u, &sample.setup[i]))
					break;
				sample.raw_valid |= (uint16_t)(1u << (i + 1u));
			}
			if ((sample.raw_valid & 0x03ffu) == 0x03ffu) {
				sample.x = (uint16_t)sample.setup[6];
				sample.y = (uint16_t)(sample.setup[6] >> 16u);
				sample.width = (uint16_t)sample.setup[7];
				sample.height = (uint16_t)(sample.setup[7] >> 16u);
				sample.raster_word_count = sample.setup[8];
				AtiRage128TextureUploadDescriptor decoded = {};
				if (AtiRage128DecodeHostdata16Descriptor(sample.setup[1],
				        sample.width, sample.height, &decoded)) {
					sample.decoded_valid = 1u;
					sample.base = decoded.base;
					sample.pitch = decoded.pitch_pixels;
					sample.tiled = decoded.tiled ? 1u : 0u;
				}
			}
		}
		classify(reason == ATI_RAGE128_HOSTDATA_REJECT_LAYOUT ? 2u : 3u,
		         (int)reason);
		if (!d->pm4_2d_enabled)
			return;
		d->pm4_2d_hostdata_rejected++;
		d->pm4_2d_hostdata_reject_reason[reason]++;
		if (reason == ATI_RAGE128_HOSTDATA_REJECT_SINK)
			d->pm4_2d_hostdata_reject_sink++;
	};
	auto capture_reject2058 = [d, cursor, packet_words, packet_seq](
	        AtiRage128PM4Hostdata64RejectReason reason) {
		const uint64_t ordinal = d->pm4_hostdata2058_reject_total++;
		const unsigned slot = (unsigned)(ordinal %
		    ATI_RAGE128_PM4_HOSTDATA2058_REJECT_SAMPLES);
		if (ordinal >= ATI_RAGE128_PM4_HOSTDATA2058_REJECT_SAMPLES)
			d->pm4_hostdata2058_reject_overwritten++;
		AtiRage128PM4Hostdata2058RejectSample &sample =
		    d->pm4_hostdata2058_reject_samples[slot];
		sample = {};
		sample.seq = packet_seq;
		sample.packet_words = packet_words;
		sample.reject_stage = (uint8_t)reason;
		sample.dp_datatype = d->pm4_dp_datatype;
		sample.dp_datatype_valid = d->pm4_dp_datatype_valid ? 1u : 0u;
		sample.dp_datatype_provenance = d->pm4_dp_datatype_provenance;
		if (pm4_read_word(d, d->pm4_indoff + cursor * 4u, &sample.header))
			sample.raw_valid |= 1u;
		for (unsigned i = 0u; i < 9u; ++i) {
			if (!pm4_read_word(d,
			        d->pm4_indoff + (cursor + i + 1u) * 4u,
			        &sample.setup[i]))
				break;
			sample.raw_valid |= (uint16_t)(1u << (i + 1u));
		}
	};
	auto reject64 = [d, measured64, &capture_reject2058, &reject](
	                            AtiRage128PM4Hostdata64RejectReason reason,
	                            AtiRage128PM4HostdataRejectReason aggregate) {
		/* Capture at the terminal decision, not packet arrival, so the retained
		 * stage says why execution stopped while raw words remain unmodified. */
		if (measured64)
			capture_reject2058(reason);
		d->pm4_hostdata64_reject_reason[reason]++;
		reject(aggregate);
	};
	auto reject32 = [d, &reject](AtiRage128PM4Hostdata32RejectReason reason,
	                            AtiRage128PM4HostdataRejectReason aggregate) {
		d->pm4_hostdata32_reject_reason[reason]++;
		reject(aggregate);
	};
	/* Run 20260810-132418.20797 exposed a distinct c208/32-linear family. Record
	 * every exact shape before the generic layout rejection, including failed
	 * payload reads; observation must not write VRAM, arm execution history, or
	 * make a partial packet look like a valid older upload. */
	if (packet_words == 522u && d->pm4_dp_datatype_valid &&
	    d->pm4_dp_datatype == ATI_RAGE128_HOST_BIG_ENDIAN_EN &&
	    d->pm4_dp_datatype_provenance == ATI_RAGE128_DP_DATATYPE_TYPE0) {
		uint32_t setup[9] = {};
		bool setup_ok = true;
		for (uint32_t i = 0u; i < 9u; ++i)
			if (!pm4_read_word(d, d->pm4_indoff + (cursor + i + 1u) * 4u,
			        &setup[i])) {
				setup_ok = false;
				break;
			}
		AtiRage128TextureUploadDescriptor descriptor = {};
		const bool exact_shape = setup_ok && setup[0] == 0x53cc33fau &&
		    setup[2] == 0u && setup[3] == 0x08000800u &&
		    setup[4] == 0u && setup[5] == 0u && setup[6] == 0u &&
		    setup[7] == 0x00200020u && setup[8] == 512u &&
		    AtiRage128DecodeHostdata16Descriptor(setup[1], 32u, 32u,
		        &descriptor) && descriptor.pitch_pixels == 32u &&
		    !descriptor.tiled && descriptor.extent_begin == descriptor.base &&
		    descriptor.extent_end == (uint64_t)descriptor.base + 2048u;
		if (exact_shape) {
			AtiRage128C208Candidate candidate = {};
			candidate.seq = packet_seq;
			candidate.header = 0xc2089400u;
			candidate.descriptor = setup[1];
			candidate.base = descriptor.base;
			candidate.pitch_pixels = descriptor.pitch_pixels;
			candidate.extent_begin = descriptor.extent_begin;
			candidate.extent_end = descriptor.extent_end;
			candidate.gui = setup[0];
			candidate.clip_top_left = setup[2];
			candidate.clip_bottom_right = setup[3];
			candidate.foreground = setup[4];
			candidate.background = setup[5];
			candidate.xy = setup[6];
			candidate.wh = setup[7];
			candidate.raster_word_count = setup[8];
			candidate.dp_datatype = d->pm4_dp_datatype;
			candidate.dp_datatype_provenance = d->pm4_dp_datatype_provenance;
			candidate.payload_hash = UINT64_C(14695981039346656037);
			for (uint32_t i = 0u; i < 512u; ++i) {
				uint32_t word = 0u;
				if (!pm4_read_word(d,
				        d->pm4_indoff + (cursor + 10u + i) * 4u, &word)) {
					candidate.read_failures++;
					break;
				}
				candidate.payload_words_read++;
				candidate.payload_nonzero += word != 0u ? 1u : 0u;
				for (unsigned shift = 0u; shift < 32u; shift += 8u) {
					candidate.payload_hash ^= (uint8_t)(word >> shift);
					candidate.payload_hash *= UINT64_C(1099511628211);
				}
			}
			candidate.read_complete = candidate.payload_words_read == 512u;
			const uint64_t ordinal = d->pm4_c208_total++;
			const unsigned history_slot =
			    (unsigned)(ordinal % ATI_RAGE128_C208_HISTORY_SLOTS);
			if (d->pm4_c208_history[history_slot].seq != 0u)
				d->pm4_c208_overwritten++;
			d->pm4_c208_history[history_slot] = candidate;
			if (!candidate.read_complete)
				d->pm4_c208_read_fail++;
			else if (candidate.payload_nonzero == 0u)
				d->pm4_c208_zero++;
			else {
				d->pm4_c208_nonzero++;
				bool known = false;
				for (unsigned i = 0u; i < d->pm4_c208_distinct_base_count; ++i)
					known |= d->pm4_c208_distinct_base[i] == candidate.base;
				if (!known && d->pm4_c208_distinct_base_count <
				        ATI_RAGE128_C208_HISTORY_SLOTS)
					d->pm4_c208_distinct_base[
					    d->pm4_c208_distinct_base_count++] = candidate.base;
				else if (!known)
					d->pm4_c208_distinct_base_overflow++;
			}
		}
	}
	const bool execute_split_hostdata =
	    d->pm4_large_hostdata_execute_enabled ||
	    d->pm4_split_hostdata_execute_enabled;
	if (measured32 || (measured_large && execute_split_hostdata))
		capture_layout();
	/* SDK F.7/F.11 permits the destination descriptor to come from DEFAULT_*
	 * state, producing an eight-word setup rather than the explicit nine-word
	 * texture form below. Execute only the two Ps words observed at Finder, and
	 * keep this branch before the old length whitelist so disabling its separate
	 * gate preserves the former layout rejection byte-for-byte. */
	uint32_t default_setup[8] = {};
	bool default_setup_ok = packet_words >= 9u;
	for (uint32_t i = 0u; i < 8u; ++i) {
		if (!default_setup_ok)
			break;
		if (!pm4_read_word(d, d->pm4_indoff + (cursor + i + 1u) * 4u,
		                   &default_setup[i])) {
			default_setup_ok = false;
			break;
		}
	}
	const bool exact_default_gui = default_setup_ok &&
	    (default_setup[0] == 0x73cc33f8u ||
	     default_setup[0] == 0x73cc36f8u ||
	     (d->pm4_2d_general && default_setup[0] == 0x73cc32f8u));
	/* #2660: the same eight-word default-destination form decoded by fields
	 * (ati_r128_2d.h): GUI flags = DST_CLIPPING only (the two scissor words
	 * this layout carries), no brush, host-data source 3, a colour or mono
	 * source datatype, bits 30:28 set as in every measured form (their
	 * write-mask / colour-compare meaning is not modelled; see
	 * pm4_execute_2d_paint_general), and a ROP that does not read a pattern.
	 * Measured at 8 bpp:
	 * 73cc12f8, mono foreground + leave-alone SRCCOPY (Control Strip and
	 * popup triangles). Source 4 (byte-aligned host data) and source type 2
	 * stay refused: neither is measured and QEMU rejects both too. */
	const uint32_t hd_gui = default_setup[0];
	const uint32_t hd_src_type = ati_r128_gui_src_type(hd_gui);
	const bool general_default_gui = default_setup_ok && !exact_default_gui &&
	    d->pm4_2d_general && d->raster_vram != NULL &&
	    ati_r128_gui_flags(hd_gui) == 0x8u &&
	    ati_r128_gui_brush(hd_gui) == ATI_R128_GUI_BRUSH_NONE &&
	    ati_r128_gui_bytes_per_pixel(hd_gui) != 0u &&
	    ati_r128_gui_source(hd_gui) == 3u &&
	    (hd_src_type == ATI_R128_SRC_COLOR || hd_src_type == ATI_R128_SRC_MONO_FG_BG ||
	     hd_src_type == ATI_R128_SRC_MONO_FG_LA) &&
	    (hd_gui & 0x70000000u) == 0x70000000u &&
	    !ati_r128_rop_uses_pattern(ati_r128_gui_rop(hd_gui));
	const bool default_gui = exact_default_gui || general_default_gui;
	if (default_gui && d->pm4_default_hostdata_execute_enabled) {
		if (!measured32)
			capture_layout();
		d->pm4_default_hostdata_considered++;
		const uint32_t dst_x = default_setup[5] & 0xffffu;
		const uint32_t dst_y = default_setup[5] >> 16u;
		const uint32_t width = default_setup[6] & 0xffffu;
		const uint32_t height = default_setup[6] >> 16u;
		const uint32_t raster_word_count = default_setup[7];
		const uint32_t clip_left = default_setup[1] & 0x3fffu;
		const uint32_t clip_top = (default_setup[1] >> 16u) & 0x3fffu;
		const uint32_t clip_right = default_setup[2] & 0x3fffu;
		const uint32_t clip_bottom = (default_setup[2] >> 16u) & 0x3fffu;
		const uint8_t bytes_per_pixel =
		    (uint8_t)ati_r128_gui_bytes_per_pixel(hd_gui);
		const uint64_t pixels = (uint64_t)width * height;
		const bool mono_source = hd_src_type != ATI_R128_SRC_COLOR;
		/* The data is one continuous stream (ati_r128_raster.h); the measured
		 * driver may still author NUMBER as whole dwords per row. Those
		 * trailing dwords are never consumed, so admit exactly the two
		 * counts and pass the sink only the consumed prefix. */
		const uint64_t expected_words = ati_r128_hostdata_words(
		    hd_src_type, bytes_per_pixel, width, height);
		const uint64_t padded_words = ati_r128_hostdata_row_padded_words(
		    hd_src_type, bytes_per_pixel, width, height);
		/* #2660: the window/menu/control chrome of every mode wider than 640
		 * arrives here. With the generalised engine the destination stride is
		 * the authored DEFAULT_PITCH (bounded), not only the measured 0x50. */
		const uint32_t general_pitch = d->pm4_2d_general
		    ? ati_r128_default_pitch_pixels(d->pm4_default_offset_valid,
		          d->pm4_default_offset, d->pm4_default_pitch_valid,
		          d->pm4_default_pitch)
		    : 0u;
		const uint32_t dst_pitch_pixels = general_pitch != 0u ? general_pitch : 640u;
		const uint64_t rect_right = (uint64_t)dst_x + width;
		const uint64_t rect_bottom = (uint64_t)dst_y + height;
		const uint64_t visible_left = dst_x > clip_left ? dst_x : clip_left;
		const uint64_t visible_top = dst_y > clip_top ? dst_y : clip_top;
		const uint64_t visible_right = rect_right < (uint64_t)clip_right + 1u
		    ? rect_right : (uint64_t)clip_right + 1u;
		const uint64_t visible_bottom = rect_bottom < (uint64_t)clip_bottom + 1u
		    ? rect_bottom : (uint64_t)clip_bottom + 1u;
		const bool layout_valid = width != 0u && height != 0u &&
		    pixels <= UINT32_MAX && expected_words <= UINT32_MAX &&
		    expected_words != 0u &&
		    (raster_word_count == expected_words ||
		     (d->pm4_2d_general && raster_word_count == padded_words)) &&
		    packet_words == 9u + raster_word_count;
		/* 8 bpp host data has no byte order to swap: the measured Ps stream
		 * authors DP_DATATYPE 0 there (#2660). Mono data is consumed
		 * unswapped at every depth: the Ps driver sends byte-identical mono
		 * words for the same File-menu triangle at 8 bpp (DP_DATATYPE 0) and
		 * at 32 bpp (HOST_BIG_ENDIAN_EN), so the bit stream cannot depend on
		 * that bit. Any other DP_DATATYPE value stays a "state" refusal. */
		const uint32_t required_datatype = bytes_per_pixel == 1u
		    ? 0u : ATI_RAGE128_HOST_BIG_ENDIAN_EN;
		const bool datatype_ok = mono_source
		    ? (d->pm4_dp_datatype == 0u ||
		       d->pm4_dp_datatype == ATI_RAGE128_HOST_BIG_ENDIAN_EN)
		    : d->pm4_dp_datatype == required_datatype;
		const bool state_valid = d->pm4_default_offset_valid &&
		    d->pm4_default_offset == 0x00008000u &&
		    d->pm4_default_pitch_valid &&
		    (d->pm4_default_pitch == 0x50u || general_pitch != 0u) &&
		    d->pm4_dp_datatype_valid && datatype_ok &&
		    d->pm4_dp_datatype_provenance == ATI_RAGE128_DP_DATATYPE_TYPE0;
		/* RRG 3-153 and SDG F.7: SC_* fields are signed 14-bit. This
		 * positive-only lane refuses sign/reserved bits before masking can
		 * turn bottom -1 into 16383 and draw through an empty clip. Explicit
		 * texture-upload layouts retain their separate exact controls. */
		const bool clip_fields_valid =
		    ((default_setup[1] | default_setup[2]) & 0xe000e000u) == 0u;
		const bool geometry_valid = clip_fields_valid && clip_left <= clip_right &&
		    clip_top <= clip_bottom && visible_left < visible_right &&
		    visible_top < visible_bottom && visible_right <= dst_pitch_pixels;
		if (!layout_valid || !state_valid || !geometry_valid) {
			d->pm4_default_hostdata_rejected++;
			reject(!layout_valid ? ATI_RAGE128_HOSTDATA_REJECT_LAYOUT :
			       !state_valid ? ATI_RAGE128_HOSTDATA_REJECT_STATE :
			                      ATI_RAGE128_HOSTDATA_REJECT_GEOMETRY);
			return true;
		}
		uint32_t stack_raster[1024];
		std::unique_ptr<uint32_t[]> heap_raster;
		uint32_t *raster_buf = stack_raster;
		if (raster_word_count > 1024u) {
			heap_raster.reset(new (std::nothrow) uint32_t[raster_word_count]);
			if (!heap_raster) {
				d->pm4_default_hostdata_rejected++;
				reject(ATI_RAGE128_HOSTDATA_REJECT_SINK);
				return true;
			}
			raster_buf = heap_raster.get();
		}
		for (uint32_t i = 0u; i < raster_word_count; ++i) {
			if (!pm4_read_word(d,
			        d->pm4_indoff + (cursor + 9u + i) * 4u, &raster_buf[i])) {
				d->pm4_default_hostdata_rejected++;
				reject(ATI_RAGE128_HOSTDATA_REJECT_READ);
				d->pm4_gart_failures++;
				return false;
			}
		}
		/* #2660: a colour SRCCOPY keeps the measured, read-back-verified copy
		 * sink. Mono expansion and other ROPs run on the raster helper, which
		 * validates the whole clipped extent before its first write. */
		if (mono_source || ati_r128_gui_rop(hd_gui) != ATI_R128_ROP_SRCCOPY) {
			AtiR128HostSource source = {};
			source.type = hd_src_type;
			source.lsb_first = (hd_gui & (1u << 14)) != 0u;
			source.swap = mono_source ? 0u : bytes_per_pixel / 2u;
			/* F.11: FRGD and BKGD precede the destination origin. A
			 * leave-alone source never reads BKGD, so it is not judged. */
			const bool colors_ok = !mono_source ||
			    (ati_r128_brush_color(bytes_per_pixel, default_setup[3], &source.fg) &&
			     (hd_src_type == ATI_R128_SRC_MONO_FG_LA ||
			      ati_r128_brush_color(bytes_per_pixel, default_setup[4], &source.bg)));
			if (!colors_ok) {
				d->pm4_default_hostdata_rejected++;
				reject(ATI_RAGE128_HOSTDATA_REJECT_GUI);
				return true;
			}
			uint8_t *vram = NULL;
			size_t vram_size = 0u;
			if (d->raster_vram == NULL ||
			    !d->raster_vram(d->raster_vram_opaque, &vram, &vram_size) ||
			    !ati_r128_raster_hostdata(vram, vram_size, 0x00008000u,
			        dst_pitch_pixels, bytes_per_pixel, dst_x, dst_y, width, height,
			        clip_left, clip_top, clip_right + 1u, clip_bottom + 1u,
			        raster_buf, expected_words, &source,
			        ati_r128_gui_rop(hd_gui))) {
				d->pm4_default_hostdata_rejected++;
				d->pm4_default_hostdata_sink_rejected++;
				reject(ATI_RAGE128_HOSTDATA_REJECT_SINK);
				return true;
			}
			d->pm4_default_hostdata_accepted++;
			d->pm4_2d_hostdata_accepted++;
			d->pm4_2d_general_hostdata_accepted++;
			d->pm4_2d_raster_hostdata_accepted++;
			classify(1u, -1);
			return true;
		}
		AtiRage128DefaultHostdataResult result = {};
		const bool sink_ok = d->default_hostdata != NULL &&
		    d->default_hostdata(d->default_hostdata_opaque, 0x00008000u,
		        dst_pitch_pixels, dst_x, dst_y, width, height, clip_left, clip_top,
		        clip_right + 1u, clip_bottom + 1u, bytes_per_pixel,
		        raster_buf, (uint32_t)expected_words, bytes_per_pixel / 2u,
		        &result);
		if (!sink_ok || result.mismatched_bytes != 0u) {
			d->pm4_default_hostdata_rejected++;
			d->pm4_default_hostdata_sink_rejected++;
			if (sink_ok)
				d->pm4_default_hostdata_readback_mismatch++;
			reject(ATI_RAGE128_HOSTDATA_REJECT_SINK);
			return true;
		}
		d->pm4_default_hostdata_accepted++;
		if (result.bytes_compared != 0u) {
			/* Only record readback telemetry when the sink actually measured
			 * readback bytes (e.g. NS_M18_RAGE128PS_HOSTDATA_READBACK or
			 * pixel ledger armed); skipped readback stays 0, never fabricated. */
			d->pm4_default_hostdata_readback_packets++;
			d->pm4_default_hostdata_bytes_compared += result.bytes_compared;
			d->pm4_default_hostdata_bytes_changed += result.bytes_changed;
			d->pm4_default_hostdata_mismatched_bytes += result.mismatched_bytes;
			d->pm4_default_hostdata_expected_hash = result.expected_hash;
			d->pm4_default_hostdata_before_hash = result.before_hash;
			d->pm4_default_hostdata_after_hash = result.after_hash;
		}
		d->pm4_2d_hostdata_accepted++;
		if (dst_pitch_pixels != 640u || bytes_per_pixel == 1u ||
		    raster_word_count != expected_words)
			d->pm4_2d_general_hostdata_accepted++;
		classify(1u, -1);
		return true;
	}
	/* SDK F.7/F.11 makes SETTINGS variable-sized according to GUI_CONTROL.
	 * The measured Ps packet selects only explicit destination pitch/offset and
	 * destination clipping: GUI, DST_PITCH_OFFSET, SC_TOP_LEFT,
	 * SC_BOTTOM_RIGHT. Brush type 15 contributes no brush payload. Keeping those
	 * flags explicit prevents raster words from being mistaken for setup state. */
	/* #2852 G3D-E1: the length whitelist below rejects every explicit-form
	 * upload it has not individually measured. In Deus Ex gameplay that is
	 * most world-texture traffic (e.g. 32x44 mip chains, 256x62 bodies), so the
	 * RAVE engine samples VRAM that never received its texels. The general arm
	 * (default on in the Ps lane since #2862; NS_M18_RAGE128PS_GENERAL_UPLOAD=0
	 * opts out) sends exactly the packet form the measured families already
	 * use (same GUI, clip, colour, datatype and 10+NUMBER layout; only
	 * position and size vary) to the same sink. It does not admit other GUI
	 * forms, partial packets, other datatypes, or the 8202/2058/522/16138/266
	 * lengths, which keep their exact families and history byte-for-byte. */
	bool general16 = false;
	if (packet_words != 8202u && !measured64 && !measured32 &&
	    !(measured_large && execute_split_hostdata)) {
		capture_layout();
		if (!d->pm4_general_hostdata_execute_enabled || measured_large) {
			reject(ATI_RAGE128_HOSTDATA_REJECT_LAYOUT);
			return true;
		}
		d->pm4_general_hostdata_considered++;
		general16 = true;
	}
	uint32_t words[9] = {};
	for (uint32_t i = 0; i < 9u; ++i) {
		if (!pm4_read_word(d, d->pm4_indoff + (cursor + i + 1u) * 4u,
		                   &words[i])) {
			if (measured32)
				reject32(ATI_RAGE128_HOSTDATA32_REJECT_READ,
				    ATI_RAGE128_HOSTDATA_REJECT_READ);
			else if (measured64)
				reject64(ATI_RAGE128_HOSTDATA64_REJECT_READ,
				    ATI_RAGE128_HOSTDATA_REJECT_READ);
			else
				reject(ATI_RAGE128_HOSTDATA_REJECT_READ);
			d->pm4_gart_failures++;
			return false;
		}
	}
	const uint32_t gui = words[0];
	/* SDK F.7: HOSTDATA source 3, SRCCOPY ROP 0xcc, color source/destination
	 * type 3 (ARGB1555) or 6 (ARGB8888, explicit linear upload when
	 * general_hostdata is armed), no brush, and exactly the two optional
	 * destination groups above. Other legal SDK forms stay unimplemented. */
	const bool general32_upload = gui == 0x53cc36fau && packet_words >= 10u &&
	    d->pm4_general_hostdata_execute_enabled && d->pm4_2d_general &&
	    d->raster_vram != NULL;
	if (general32_upload && !general16)
		d->pm4_general_hostdata_considered++;
	if (gui != 0x53cc33fau && !general32_upload) {
		if (measured32)
			reject32(ATI_RAGE128_HOSTDATA32_REJECT_GUI,
			    ATI_RAGE128_HOSTDATA_REJECT_GUI);
		else if (measured64)
			reject64(ATI_RAGE128_HOSTDATA64_REJECT_GUI,
			    ATI_RAGE128_HOSTDATA_REJECT_GUI);
		else
			reject(ATI_RAGE128_HOSTDATA_REJECT_GUI);
		return true;
	}
	if (!d->pm4_dp_datatype_valid ||
	    ((measured64 || measured32 || measured_large || general16 || general32_upload) &&
	       (d->pm4_dp_datatype != ATI_RAGE128_HOST_BIG_ENDIAN_EN ||
	        d->pm4_dp_datatype_provenance != ATI_RAGE128_DP_DATATYPE_TYPE0))) {
		if (measured32)
			reject32(ATI_RAGE128_HOSTDATA32_REJECT_STATE,
			    ATI_RAGE128_HOSTDATA_REJECT_STATE);
		else if (measured64)
			reject64(ATI_RAGE128_HOSTDATA64_REJECT_STATE,
			    ATI_RAGE128_HOSTDATA_REJECT_STATE);
		else
			reject(ATI_RAGE128_HOSTDATA_REJECT_STATE);
		return true;
	}
	const uint32_t dst_pitch_offset = words[1];
	const uint32_t dst_pitch = ((dst_pitch_offset >> 21u) & 0x03ffu) * 8u;
	const uint32_t dst_offset = (dst_pitch_offset & 0x001fffffu) * 32u;
	const uint32_t dst_x = words[6] & 0xffffu;
	const uint32_t dst_y = words[6] >> 16u;
	const uint32_t width = words[7] & 0xffffu;
	const uint32_t height = words[7] >> 16u;
	const uint32_t raster_word_count = words[8];
	if (general32_upload) {
		const bool linear32_ok = words[2] == 0u &&
		    words[3] == 0x08000800u && words[4] == 0u && words[5] == 0u &&
		    (dst_pitch_offset & 0x80000000u) == 0u &&
		    dst_pitch != 0u && width != 0u && height != 0u &&
		    (uint64_t)dst_x + width <= dst_pitch &&
		    (uint64_t)width * height == raster_word_count &&
		    packet_words == 10u + raster_word_count &&
		    dst_offset <= 0x02000000u;
		uint8_t *vram = NULL;
		size_t vram_size = 0u;
		if (!linear32_ok) {
			d->pm4_general_hostdata_refused++;
			reject(ATI_RAGE128_HOSTDATA_REJECT_LAYOUT);
			return true;
		}
		if (!pm4_get_raster_vram(d, &vram, &vram_size) ||
		    !ati_r128_raster_extent_ok(vram_size, dst_offset, dst_pitch, 4u,
		                               dst_x, dst_y, width, height)) {
			reject(ATI_RAGE128_HOSTDATA_REJECT_SINK);
			return true;
		}
		std::unique_ptr<uint32_t[]> raster32(
		    new (std::nothrow) uint32_t[raster_word_count]);
		if (!raster32) {
			reject(ATI_RAGE128_HOSTDATA_REJECT_SINK);
			return true;
		}
		for (uint32_t i = 0u; i < raster_word_count; ++i) {
			if (!pm4_read_word(d, d->pm4_indoff + (cursor + 10u + i) * 4u,
			                   &raster32[i])) {
				reject(ATI_RAGE128_HOSTDATA_REJECT_READ);
				d->pm4_gart_failures++;
				return false;
			}
		}
		AtiR128HostSource src = {};
		src.type = ATI_R128_SRC_COLOR;
		src.swap = 0u;
		if (!ati_r128_raster_hostdata(vram, vram_size, dst_offset, dst_pitch,
		        4u, dst_x, dst_y, width, height, 0u, 0u, dst_pitch,
		        dst_y + height, raster32.get(), raster_word_count, &src,
		        ATI_R128_ROP_SRCCOPY)) {
			reject(ATI_RAGE128_HOSTDATA_REJECT_SINK);
			return true;
		}
		d->pm4_general_hostdata_admitted++;
		d->pm4_general_hostdata_executed++;
		d->pm4_2d_hostdata_accepted++;
		d->pm4_2d_general_hostdata_accepted++;
		classify(1u, -1);
		return true;
	}
	if (packet_words == 8202u)
		d->pm4_tiled256x64_considered++;
	const bool exact_large_tail256 = packet_words == 522u &&
	    words[0] == 0x53cc33fau && words[2] == 0u &&
	    words[3] == 0x08000800u && words[4] == 0u && words[5] == 0u &&
	    dst_x == 0u && dst_y == 252u && width == 256u && height == 4u &&
	    raster_word_count == 512u;
	const bool execute_large_tail256 = exact_large_tail256 &&
	    execute_split_hostdata;
	if (d->pm4_large_hostdata_body_pending && packet_words != 16138u &&
	    packet_words != 266u && !execute_large_tail256)
		d->pm4_large_hostdata_body_pending = false;
	/* Length 522 also carries the established linear 32x32 c208 upload. Only the
	 * fully decoded Apple tiled tail changes class; packet length alone cannot. */
	if (execute_large_tail256)
		measured32 = false;
	/* F.11 defines FRGD/BKGD before BaseY|BaseX, H|W, NUMBER and raster.
	 * They are ineffective for this color source, so do not manufacture color
	 * key semantics from the observed zeroes. The geometry/count relation is
	 * exact: two 16-bit pixels per dword in the live 128x128 upload. */
	uint8_t large_producer = ATI_RAGE128_HOSTDATA_PRODUCER_REGULAR;
	if (general16) {
		/* Same setup words every measured Apple family carries: full-surface
		 * scissor, zero FRGD/BKGD, and NUMBER equal to the packed 16-bit
		 * texels. The descriptor must place every texel inside the 32 MiB
		 * aperture; the host sink re-checks bounds before its first store. */
		AtiRage128TextureUploadDescriptor general_descriptor = {};
		const uint64_t general_pixels = (uint64_t)width * height;
		const bool general_ok = words[2] == 0u &&
		    words[3] == 0x08000800u && words[4] == 0u && words[5] == 0u &&
		    width != 0u && height != 0u && general_pixels <= UINT32_MAX &&
		    raster_word_count == (general_pixels + 1u) / 2u &&
		    packet_words == 10u + raster_word_count &&
		    (uint64_t)dst_x + width <= dst_pitch &&
		    AtiRage128DecodeHostdata16Descriptor(dst_pitch_offset,
		        dst_x + width, dst_y + height, &general_descriptor) &&
		    general_descriptor.extent_end <= 0x02000000u;
		if (!general_ok) {
			d->pm4_general_hostdata_refused++;
			reject(ATI_RAGE128_HOSTDATA_REJECT_LAYOUT);
			return true;
		}
		d->pm4_general_hostdata_admitted++;
		large_producer = ATI_RAGE128_HOSTDATA_PRODUCER_GENERAL16_EXPERIMENT;
	} else if (measured_large || execute_large_tail256) {
		AtiRage128TextureUploadDescriptor descriptor = {};
		const bool exact_body0 = measured_large_body && dst_x == 0u &&
		    dst_y == 0u && width == 256u && height == 126u &&
		    raster_word_count == 16128u;
		const bool exact_body126 = measured_large_body && dst_x == 0u &&
		    dst_y == 126u && width == 256u && height == 126u &&
		    raster_word_count == 16128u;
		const bool exact_tail128 = measured_large_tail && dst_x == 0u &&
		    dst_y == 126u && width == 256u && height == 2u &&
		    raster_word_count == 256u;
		const bool exact_tail256 = execute_large_tail256;
		const uint32_t full_height = exact_body126 || exact_tail256 ? 256u : 128u;
		const bool continuation = exact_body126 || exact_tail128 || exact_tail256;
		/* Apple relocates this surface between launches (observed bases 0x2a1200
		 * and 0x270a00). Admit the allocator's address, not one captured literal,
		 * while retaining the exact 126+2 or 126+126+4 split. This is not a
		 * general widening of opcode 0x94 packet shapes. */
		if (words[0] != 0x53cc33fau ||
		    words[2] != 0u || words[3] != 0x08000800u || words[4] != 0u ||
		    words[5] != 0u || (!exact_body0 && !exact_body126 &&
		        !exact_tail128 && !exact_tail256) ||
		    packet_words != 10u + raster_word_count ||
		    !AtiRage128DecodeHostdata16Descriptor(
		        dst_pitch_offset, 256u, full_height, &descriptor) ||
		    descriptor.pitch_pixels != 256u || !descriptor.tiled ||
		    (descriptor.base & 0xffu) != 0u ||
		    descriptor.extent_begin != descriptor.base ||
		    descriptor.extent_end != (uint64_t)descriptor.base +
		        (uint64_t)full_height * 512u ||
		    descriptor.extent_end > 0x02000000u ||
		    (continuation && (!d->pm4_large_hostdata_body_pending ||
		        d->pm4_large_hostdata_descriptor != dst_pitch_offset ||
		        packet_seq <= d->pm4_large_hostdata_body_seq ||
		        d->pm4_large_hostdata_next_y != dst_y))) {
			d->pm4_large_hostdata_body_pending = false;
			reject(ATI_RAGE128_HOSTDATA_REJECT_GEOMETRY);
			return true;
		}
		large_producer = exact_body0
		    ? ATI_RAGE128_HOSTDATA_PRODUCER_LARGE_BODY_EXPERIMENT
		    : exact_body126
		        ? ATI_RAGE128_HOSTDATA_PRODUCER_LARGE_256_BODY_EXPERIMENT
		        : exact_tail128
		            ? ATI_RAGE128_HOSTDATA_PRODUCER_LARGE_TAIL_EXPERIMENT
		            : ATI_RAGE128_HOSTDATA_PRODUCER_LARGE_256_TAIL_EXPERIMENT;
	} else if (measured32) {
		AtiRage128TextureUploadDescriptor descriptor = {};
		if (words[2] != 0u || words[3] != 0x08000800u) {
			reject32(ATI_RAGE128_HOSTDATA32_REJECT_CLIP,
			    ATI_RAGE128_HOSTDATA_REJECT_GEOMETRY);
			return true;
		}
		if (words[4] != 0u || words[5] != 0u) {
			reject32(ATI_RAGE128_HOSTDATA32_REJECT_COLOR,
			    ATI_RAGE128_HOSTDATA_REJECT_GEOMETRY);
			return true;
		}
		if (dst_x != 0u || dst_y != 0u || width != 32u || height != 32u ||
		    raster_word_count != 512u) {
			reject32(ATI_RAGE128_HOSTDATA32_REJECT_RECT,
			    ATI_RAGE128_HOSTDATA_REJECT_GEOMETRY);
			return true;
		}
		if (!AtiRage128DecodeHostdata16Descriptor(dst_pitch_offset, width, height,
		        &descriptor) || descriptor.pitch_pixels != 32u || descriptor.tiled ||
		    (descriptor.base & 0xffu) != 0u ||
		    descriptor.extent_end != (uint64_t)descriptor.base + 2048u ||
		    descriptor.extent_end > 0x02000000u) {
			reject32(ATI_RAGE128_HOSTDATA32_REJECT_DESCRIPTOR,
			    ATI_RAGE128_HOSTDATA_REJECT_LAYOUT);
			return true;
		}
	} else if (measured64) {
		const bool linear32x128_shape = dst_x == 0u && dst_y == 0u &&
		    width == 32u && height == 128u && raster_word_count == 2048u;
		if (linear32x128_shape)
			d->pm4_linear32x128_considered++;
		const bool exact_tiled64 = dst_x == 0u && dst_y == 0u &&
		    width == 64u && height == 64u && raster_word_count == 2048u;
		const bool exact_linear32x128 = d->pm4_large_hostdata_execute_enabled &&
		    linear32x128_shape;
		/* Ps uploads this atlas as linear 32x128/pitch32, then TEX reinterprets
		 * the same contiguous 4096 ARGB1555 texels as 128x32/pitch128. Keep the
		 * producer geometry packet-authentic; using the consumer shape here made
		 * every real packet fail while a synthetic layout passed the test. */
		if (words[2] != 0u || words[3] != 0x08000800u ||
		    words[4] != 0u || words[5] != 0u ||
		    (!exact_tiled64 && !exact_linear32x128) ||
		    packet_words != 10u + raster_word_count) {
			reject64(ATI_RAGE128_HOSTDATA64_REJECT_SHAPE,
			    ATI_RAGE128_HOSTDATA_REJECT_GEOMETRY);
			return true;
		}
		const uint32_t required_pitch = exact_linear32x128 ? 32u : 64u;
		if (dst_pitch != required_pitch) {
			reject64(ATI_RAGE128_HOSTDATA64_REJECT_PITCH,
			    ATI_RAGE128_HOSTDATA_REJECT_GEOMETRY);
			return true;
		}
		const bool tiled = (dst_pitch_offset & 0x80000000u) != 0u;
		if (tiled != exact_tiled64) {
			reject64(ATI_RAGE128_HOSTDATA64_REJECT_TILE,
			    ATI_RAGE128_HOSTDATA_REJECT_GEOMETRY);
			return true;
		}
		if (exact_linear32x128)
			large_producer =
			    ATI_RAGE128_HOSTDATA_PRODUCER_LINEAR_32X128_EXPERIMENT;
		AtiRage128TextureUploadDescriptor descriptor = {};
		/* Independent runs selected packet-authored bases 0x2b4e00 and 0x2b4f00
		 * through TEX6. Preserve every exact c808 field, but use the RRG descriptor
		 * contract rather than freezing one allocation address across launches. */
		if (!AtiRage128DecodeHostdata16Descriptor(dst_pitch_offset,
		        width, height, &descriptor) || (descriptor.base & 0xffu) != 0u ||
		    descriptor.extent_begin != descriptor.base ||
		    descriptor.extent_end != (uint64_t)descriptor.base + 8192u ||
		    descriptor.extent_end > 0x02000000u) {
			reject64(ATI_RAGE128_HOSTDATA64_REJECT_BOUNDS,
			    ATI_RAGE128_HOSTDATA_REJECT_GEOMETRY);
			return true;
		}
		if (exact_linear32x128)
			d->pm4_linear32x128_predicate_match++;
	} else {
		AtiRage128TextureUploadDescriptor prospective = {};
		const bool exact_tiled256x64 = packet_words == 8202u &&
		    words[0] == 0x53cc33fau && words[2] == 0u &&
		    words[3] == 0x08000800u && words[4] == 0u && words[5] == 0u &&
		    dst_x == 0u && dst_y == 0u && width == 256u && height == 64u &&
		    raster_word_count == 8192u &&
		    AtiRage128DecodeHostdata16Descriptor(dst_pitch_offset, width, height,
		        &prospective) && prospective.pitch_pixels == 256u &&
		    prospective.tiled && (prospective.base & 0xffu) == 0u &&
		    prospective.extent_begin == prospective.base &&
		    prospective.extent_end == (uint64_t)prospective.base + 32768u &&
		    prospective.extent_end <= 0x02000000u;
		if (exact_tiled256x64)
			d->pm4_tiled256x64_predicate_match++;
		const bool execute_tiled256x64 = exact_tiled256x64 &&
		    d->pm4_large_hostdata_execute_enabled;
		const bool exact_tiled128x128 =
		    (dst_pitch_offset & 0x80000000u) != 0u && dst_pitch == 128u &&
		    words[2] == 0u && words[3] == 0x08000800u && dst_x == 0u &&
		    dst_y == 0u && width == 128u && height == 128u &&
		    raster_word_count == 8192u &&
		    raster_word_count == (uint64_t)width * height / 2u &&
		    packet_words == 10u + raster_word_count && dst_offset < 0x02000000u;
		/* The 8,202-word count is shared with the established 128x128 path.
		 * Only the complete observed 256x64 descriptor may select the new arm;
		 * keeping the old predicate separate preserves its byte-for-byte sink. */
		if (!execute_tiled256x64 && !exact_tiled128x128) {
			reject(ATI_RAGE128_HOSTDATA_REJECT_GEOMETRY);
			return true;
		}
		if (execute_tiled256x64)
			large_producer =
			    ATI_RAGE128_HOSTDATA_PRODUCER_TILED_256X64_EXPERIMENT;
	}
	std::unique_ptr<uint32_t[]> raster(
	    new (std::nothrow) uint32_t[raster_word_count]);
	if (!raster) {
		if (measured32)
			reject32(ATI_RAGE128_HOSTDATA32_REJECT_SINK,
			    ATI_RAGE128_HOSTDATA_REJECT_SINK);
		else if (measured64)
			reject64(ATI_RAGE128_HOSTDATA64_REJECT_SINK,
			    ATI_RAGE128_HOSTDATA_REJECT_SINK);
		else
			reject(ATI_RAGE128_HOSTDATA_REJECT_SINK);
		return true;
	}
	for (uint32_t i = 0; i < raster_word_count; ++i) {
		if (!pm4_read_word(d,
		        d->pm4_indoff + (cursor + 10u + i) * 4u, &raster[i])) {
			if (measured32)
				reject32(ATI_RAGE128_HOSTDATA32_REJECT_READ,
				    ATI_RAGE128_HOSTDATA_REJECT_READ);
			else if (measured64)
				reject64(ATI_RAGE128_HOSTDATA64_REJECT_READ,
				    ATI_RAGE128_HOSTDATA_REJECT_READ);
			else
				reject(ATI_RAGE128_HOSTDATA_REJECT_READ);
			d->pm4_gart_failures++;
			return false;
		}
	}
	const bool near_tex_base =
		    pm4_hostdata_near_prim_tex_base(d, dst_offset);
	d->pm4_3d_tex_upload_near_base_pending = near_tex_base;
	if (near_tex_base)
		d->pm4_3d_hostdata_near_tex_base++;
	/* Run 20260810-132418.20797 later selects TEX6 at exactly 0x002b4e00.
	 * That future equality licenses this measured family, but current overlap is
	 * telemetry only: upload-time state precedes the consuming draw and cannot
	 * be an admission gate without rejecting the authentic chronology. */
	if (!d->pm4_2d_enabled) {
		if (measured32)
			d->pm4_hostdata32_reject_reason[ATI_RAGE128_HOSTDATA32_REJECT_SINK]++;
		classify(3u, -1);
		return true;
	}
	if (d->hostdata32 == NULL) {
		if (measured32)
			reject32(ATI_RAGE128_HOSTDATA32_REJECT_SINK,
			    ATI_RAGE128_HOSTDATA_REJECT_SINK);
		else if (measured64)
			reject64(ATI_RAGE128_HOSTDATA64_REJECT_SINK,
			    ATI_RAGE128_HOSTDATA_REJECT_SINK);
		else
			reject(ATI_RAGE128_HOSTDATA_REJECT_SINK);
		return true;
	}
	if (large_producer ==
	    ATI_RAGE128_HOSTDATA_PRODUCER_LINEAR_32X128_EXPERIMENT)
		d->pm4_linear32x128_executed++;
	if (large_producer ==
	    ATI_RAGE128_HOSTDATA_PRODUCER_TILED_256X64_EXPERIMENT)
		d->pm4_tiled256x64_executed++;
	if (!d->hostdata32(d->hostdata32_opaque, dst_pitch_offset,
	                   dst_x, dst_y, width, height, raster.get(),
	                   raster_word_count,
	                   (d->pm4_dp_datatype &
	                    ATI_RAGE128_HOST_BIG_ENDIAN_EN) != 0u,
	                   packet_seq,
	                   large_producer)) {
		if (measured_large || execute_large_tail256)
			d->pm4_large_hostdata_body_pending = false;
		if (measured32)
			reject32(ATI_RAGE128_HOSTDATA32_REJECT_SINK,
			    ATI_RAGE128_HOSTDATA_REJECT_SINK);
		else if (measured64)
			reject64(ATI_RAGE128_HOSTDATA64_REJECT_SINK,
			    ATI_RAGE128_HOSTDATA_REJECT_SINK);
		else
			reject(ATI_RAGE128_HOSTDATA_REJECT_SINK);
		return true;
	}
	if (large_producer ==
	    ATI_RAGE128_HOSTDATA_PRODUCER_LINEAR_32X128_EXPERIMENT)
		d->pm4_linear32x128_sink_write++;
	if (large_producer ==
	    ATI_RAGE128_HOSTDATA_PRODUCER_TILED_256X64_EXPERIMENT)
		d->pm4_tiled256x64_sink_write++;
	if (large_producer == ATI_RAGE128_HOSTDATA_PRODUCER_GENERAL16_EXPERIMENT)
		d->pm4_general_hostdata_executed++;
	/* Preserve accepted writers as chronology, not merely as the current pending
	 * upload. A TEX descriptor can be separated from its producer by another
	 * accepted upload; retaining exact touched extents prevents the diagnostic
	 * join from falsely calling that chronology unambiguous. This bounded ring
	 * is telemetry only and cannot alter packet execution or framebuffer data. */
	AtiRage128AcceptedTexWriter accepted_writer = {};
	accepted_writer.seq = packet_seq;
	accepted_writer.extent_begin = UINT64_MAX;
	bool accepted_extent_complete = true;
	for (uint32_t row = 0u; row < height; ++row) {
		for (uint32_t col = 0u; col < width; ++col) {
			uint64_t address = 0u;
			if (!AtiRage128TextureByteAddress(dst_pitch_offset, dst_pitch, 2u,
			        dst_x + col, dst_y + row, &address)) {
				accepted_extent_complete = false;
				continue;
			}
			if (address < accepted_writer.extent_begin)
				accepted_writer.extent_begin = address;
			if (address + 2u > accepted_writer.extent_end)
				accepted_writer.extent_end = address + 2u;
		}
	}
	if (accepted_extent_complete && accepted_writer.extent_begin != UINT64_MAX) {
		const uint64_t ordinal = d->pm4_accept_tex_total++;
		if (ordinal >= ATI_RAGE128_REJECT_TEX_CANDIDATES)
			d->pm4_accept_tex_overwritten++;
		d->pm4_accept_tex_writers[
		    ordinal % ATI_RAGE128_REJECT_TEX_CANDIDATES] = accepted_writer;
	}
	d->pm4_2d_hostdata_accepted++;
	if (large_producer == ATI_RAGE128_HOSTDATA_PRODUCER_LARGE_BODY_EXPERIMENT) {
		d->pm4_large_hostdata_body_pending = true;
		d->pm4_large_hostdata_descriptor = dst_pitch_offset;
		d->pm4_large_hostdata_body_seq = packet_seq;
		d->pm4_large_hostdata_next_y = 126u;
		d->pm4_large_hostdata_rows = 126u;
		d->pm4_large_hostdata_source_hash = UINT64_C(14695981039346656037);
		d->pm4_large_hostdata_source_nonzero16 = 0u;
		d->pm4_large_hostdata_source_words16 = 0u;
	} else if (large_producer ==
	        ATI_RAGE128_HOSTDATA_PRODUCER_LARGE_256_BODY_EXPERIMENT) {
		d->pm4_large_hostdata_body_seq = packet_seq;
		d->pm4_large_hostdata_next_y = 252u;
		d->pm4_large_hostdata_rows = 252u;
	} else if (large_producer == ATI_RAGE128_HOSTDATA_PRODUCER_LARGE_TAIL_EXPERIMENT ||
	           large_producer == ATI_RAGE128_HOSTDATA_PRODUCER_LARGE_256_TAIL_EXPERIMENT) {
		d->pm4_large_hostdata_rows = large_producer ==
		    ATI_RAGE128_HOSTDATA_PRODUCER_LARGE_TAIL_EXPERIMENT ? 128u : 256u;
		d->pm4_large_hostdata_body_pending = false;
	}
	if (large_producer != ATI_RAGE128_HOSTDATA_PRODUCER_REGULAR &&
	    large_producer != ATI_RAGE128_HOSTDATA_PRODUCER_GENERAL16_EXPERIMENT) {
		for (uint32_t pixel = 0u; pixel < width * height; ++pixel) {
			const uint32_t word = raster[pixel / 2u];
			uint16_t value = (pixel & 1u) != 0u
			    ? (uint16_t)(word >> 16u) : (uint16_t)word;
			value = AtiRage128Hostdata16(value, true);
			d->pm4_large_hostdata_source_hash = AtiRage128TextureHash16(
			    d->pm4_large_hostdata_source_hash, value);
			d->pm4_large_hostdata_source_nonzero16 += value != 0u ? 1u : 0u;
			d->pm4_large_hostdata_source_words16++;
		}
	}
	if (measured64)
		d->pm4_hostdata64_accepted++;
	if (measured32)
		d->pm4_hostdata32_accepted++;
	classify(1u, -1);
	/* Keep only the bounded facts needed to test causality at the next primitive.
	 * Ps legitimately inserts state and NOP packets first; a later accepted upload
	 * supersedes this arm rather than letting stale pixels claim the later draw. */
	AtiRage128TexturePairEvent upload = {};
	upload.upload_seq = packet_seq;
	upload.upload_base = dst_offset;
	upload.upload_pitch_bytes = dst_pitch * 2u;
	upload.upload_end = dst_offset + upload.upload_pitch_bytes * height;
	upload.upload_tile = (uint8_t)(dst_pitch_offset >> 31u);
	upload.dp_datatype = d->pm4_dp_datatype;
	upload.dp_datatype_provenance = d->pm4_dp_datatype_provenance;
	upload.payload_hash = 1469598103934665603ull;
	for (uint32_t i = 0; i < raster_word_count; ++i) {
		upload.payload_hash ^= raster[i];
		upload.payload_hash *= 1099511628211ull;
		if (raster[i] != 0u)
			upload.payload_nonzero++;
	}
	if (d->pm4_texture_pair_armed)
		d->pm4_texture_superseded++;
	d->pm4_texture_pending = upload;
	d->pm4_texture_pair_armed = true;
	d->pm4_texture_uploads++;
	if (large_producer ==
	    ATI_RAGE128_HOSTDATA_PRODUCER_LINEAR_32X128_EXPERIMENT)
		d->pm4_linear32x128_history_append++;
	if (large_producer ==
	    ATI_RAGE128_HOSTDATA_PRODUCER_TILED_256X64_EXPERIMENT)
		d->pm4_tiled256x64_history_append++;
	return true;
}

static uint32_t pm4_texture_bytes_per_pixel(uint32_t datatype)
{
	switch (datatype & 0x0fu) {
	case 2u: case 7u: case 8u: case 9u: return 1u;
	case 3u: case 4u: case 10u: case 11u: case 12u: case 15u: return 2u;
	case 5u: return 3u;
	case 6u: case 14u: return 4u;
	default: return 0u;
	}
}

static void pm4_pair_texture_upload(AtiRage128ProbeDevice *d,
                                    uint64_t primitive_seq)
{
	AtiRage128TexturePairEvent event = d->pm4_texture_pending;
	event.primitive_seq = primitive_seq;
	event.tex_size_pitch = d->pm4_3d_prim_tex[2];
	const uint32_t width_log2 = (event.tex_size_pitch >> 4u) & 0x0fu;
	const uint32_t height_log2 = (event.tex_size_pitch >> 8u) & 0x0fu;
	const uint32_t bytes_per_pixel = (d->pm4_3d_prim_tex_valid & 1u) != 0u
	    ? pm4_texture_bytes_per_pixel(d->pm4_3d_prim_tex[0] >> 16u) : 0u;
	for (unsigned mip = 0; mip < ATI_RAGE128_TEXTURE_PAIR_MIPS; ++mip) {
		const uint32_t raw = d->pm4_3d_prim_tex[mip + 3u];
		event.tex_offset[mip] = raw;
		if ((d->pm4_3d_prim_tex_valid & (1u << (mip + 3u))) == 0u ||
		    bytes_per_pixel == 0u)
			continue;
		const uint64_t base = raw & 0x3fffffffu;
		const uint32_t width = 1u << (width_log2 > mip
		    ? width_log2 - mip : 0u);
		const uint32_t height = 1u << (height_log2 > mip
		    ? height_log2 - mip : 0u);
		const uint64_t end = base + (uint64_t)width * height * bytes_per_pixel;
		if (base >= event.upload_end || end <= event.upload_base)
			continue;
		event.mip_overlap |= (uint16_t)(1u << mip);
		d->pm4_texture_mip_match[mip]++;
		/* HOSTDATA's DST_TILE bit describes host-created tiling; texture offset
		 * mode 1 is TILED_BY_HOST. Report disagreement but do not reinterpret it. */
		const uint32_t expected_mode = event.upload_tile ? 1u : 0u;
		if ((raw >> 30u) != expected_mode) {
			event.mode_mismatch |= (uint16_t)(1u << mip);
			d->pm4_texture_mode_mismatch++;
		}
	}
	d->pm4_texture_paired++;
	if (d->pm4_texture_pair_sample_count < ATI_RAGE128_TEXTURE_PAIR_SAMPLES)
		d->pm4_texture_pair_samples[d->pm4_texture_pair_sample_count++] = event;
	d->pm4_texture_pair_armed = false;
}

static void pm4_observe_c208_draw(AtiRage128ProbeDevice *d,
                                  uint64_t draw_seq)
{
	AtiRage128C208JoinEvent event = {};
	event.draw_seq = draw_seq;
	event.overwritten_at_draw = (uint32_t)(d->pm4_c208_overwritten > UINT32_MAX
	    ? UINT32_MAX : d->pm4_c208_overwritten);
	d->pm4_c208_draw_seen++;
	const unsigned tex5_slot = 5u + 3u;
	int state_reject = -1;
	if (!pm4_is_prim_tex_enabled(d))
		state_reject = ATI_RAGE128_C208_STATE_TEXTURE_DISABLED;
	else if ((d->pm4_3d_prim_tex_valid & (1u << tex5_slot)) == 0u)
		state_reject = ATI_RAGE128_C208_STATE_TEX5_MISSING;
	else if (d->pm4_3d_prim_tex_seq[tex5_slot] == 0u ||
	         d->pm4_3d_prim_tex_seq[tex5_slot] > draw_seq)
		state_reject = ATI_RAGE128_C208_STATE_SEQUENCE;
	if (state_reject >= 0) {
		event.outcome = ATI_RAGE128_C208_INVALID_STATE;
	} else {
		event.tex5_seq = d->pm4_3d_prim_tex_seq[tex5_slot];
		event.tex5_raw = d->pm4_3d_prim_tex[tex5_slot];
		event.base = event.tex5_raw & 0x03ffffffu;
		event.extent_begin = event.base;
		event.extent_end = (uint64_t)event.base + 2048u;
		const uint32_t width_log2 = (d->pm4_3d_prim_tex[2] >> 4u) & 0x0fu;
		const uint32_t height_log2 = (d->pm4_3d_prim_tex[2] >> 8u) & 0x0fu;
		const uint32_t bytes_per_pixel =
		    pm4_texture_bytes_per_pixel(d->pm4_3d_prim_tex[0] >> 16u);
		if ((event.tex5_raw >> 30u) != 0u)
			state_reject = ATI_RAGE128_C208_STATE_MODE;
		else if (bytes_per_pixel != 2u)
			state_reject = ATI_RAGE128_C208_STATE_FORMAT;
		else if (width_log2 != 5u || height_log2 != 5u)
			state_reject = ATI_RAGE128_C208_STATE_DIMENSIONS;
		if (state_reject >= 0) {
			event.outcome = ATI_RAGE128_C208_INVALID_STATE;
		} else {
			d->pm4_c208_draw_total++;
			const AtiRage128C208Candidate *newest = NULL;
			uint32_t preceding = 0u;
			for (unsigned i = 0u; i < ATI_RAGE128_C208_HISTORY_SLOTS; ++i) {
				const AtiRage128C208Candidate *candidate =
				    &d->pm4_c208_history[i];
				if (candidate->seq == 0u || candidate->base != event.base ||
				    candidate->extent_begin != event.extent_begin ||
				    candidate->extent_end != event.extent_end)
					continue;
				if (candidate->seq >= event.tex5_seq ||
				    candidate->seq >= draw_seq) {
					event.future_only = 1u;
					continue;
				}
				preceding++;
				if (newest == NULL || candidate->seq > newest->seq)
					newest = candidate;
				else if (candidate->seq == newest->seq)
					event.outcome = ATI_RAGE128_C208_AMBIGUOUS;
			}
			if (event.outcome == ATI_RAGE128_C208_AMBIGUOUS) {
				/* Duplicate sequence numbers can arise only from corrupted evidence;
				 * fail closed rather than choose an arbitrary equal-time upload. */
			} else if (newest == NULL) {
				event.outcome = ATI_RAGE128_C208_NO_PRECEDING;
			} else {
				event.candidate_seq = newest->seq;
				event.age = draw_seq - newest->seq;
				event.superseded = preceding > 0u ? preceding - 1u : 0u;
				d->pm4_c208_superseded += event.superseded;
				/* Select newest chronology first. An incomplete or zero newest row
				 * blocks fallback, otherwise old pixels could falsely license a draw. */
				if (!newest->read_complete || newest->read_failures != 0u ||
				    newest->payload_nonzero == 0u) {
					event.outcome = ATI_RAGE128_C208_INVALID_CANDIDATE;
				} else {
					event.outcome = ATI_RAGE128_C208_JOINED;
					d->pm4_c208_join_age_total += event.age;
					if (event.age > d->pm4_c208_join_age_max)
						d->pm4_c208_join_age_max = event.age;
					bool known = false;
					for (unsigned i = 0u; i < d->pm4_c208_joined_base_count; ++i)
						known |= d->pm4_c208_joined_base[i] == event.base;
					if (!known && d->pm4_c208_joined_base_count <
					        ATI_RAGE128_C208_HISTORY_SLOTS)
						d->pm4_c208_joined_base[
						    d->pm4_c208_joined_base_count++] = event.base;
					else if (!known)
						d->pm4_c208_joined_base_overflow++;
				}
			}
		}
	}
	if (state_reject >= 0) {
		d->pm4_c208_state_rejected[state_reject]++;
		const uint64_t ordinal = d->pm4_c208_join_event_total++;
		d->pm4_c208_join_events[ordinal % ATI_RAGE128_C208_JOIN_SAMPLES] = event;
		return;
	}
	if (event.future_only)
		d->pm4_c208_future_only++;
	d->pm4_c208_join_outcome[event.outcome]++;
	const uint64_t ordinal = d->pm4_c208_join_event_total++;
	d->pm4_c208_join_events[ordinal % ATI_RAGE128_C208_JOIN_SAMPLES] = event;
}

static bool pm4_execute_3d_prim(AtiRage128ProbeDevice *d, uint32_t cursor,
                               uint32_t packet_words, uint32_t available_words,
	                           uint64_t packet_seq)
{
	if (!d->pm4_3d_enabled)
		return true;
	if (packet_words < 4u) {
		d->pm4_3d_prim_rejected++;
		return true;
	}
	uint32_t format = 0, control = 0;
	if (!pm4_read_word(d, d->pm4_indoff + (cursor + 1u) * 4u, &format) ||
	    !pm4_read_word(d, d->pm4_indoff + (cursor + 2u) * 4u, &control)) {
		d->pm4_gart_failures++;
		return false;
	}
	/* #2852 G3D-E2: with the default-off expander armed, a ring-walk list,
	 * fan or strip whose shape is exact is rewritten below into the admitted
	 * independent-triangle form instead of being rejected here. */
	bool expand_topology = false;
	uint32_t expand_dwords_per_vertex = 0u;
	if (!AtiRage128IsTriangleListControl(control)) {
		if (d->pm4_3d_topology_expand_enabled) {
			d->pm4_3d_topology_considered++;
			d->pm4_3d_topology_by_type[control & 0x0fu]++;
			const uint32_t vc_format = format & 0xffu;
			expand_dwords_per_vertex = AtiRage128VCFormatDwords(vc_format);
			expand_topology = expand_dwords_per_vertex != 0u &&
			    (control & 0x0000fff0u) == 0x00000030u;
		}
		if (!expand_topology) {
			if (d->pm4_3d_topology_expand_enabled)
				d->pm4_3d_topology_refused++;
			/* SDK F.24 gives strips/fans different reuse semantics. Count and skip
			 * them before allocation; treating their words as independent triples
			 * produces plausible but false geometry. */
			d->pm4_3d_prim_rejected++;
			if (d->pm4_3d_prim_reject_topology != UINT64_MAX)
				d->pm4_3d_prim_reject_topology++;
			return true;
		}
	}
	uint32_t vertex_word_count = packet_words - 3u;
	/* The caller validates framing against the complete advertised IB. Retain
	 * this local guard so a future caller cannot pass a plausible vertex prefix
	 * while omitting the packet's real tail. */
	if (packet_words > available_words) {
		d->pm4_3d_vertex_packet_overflow++;
		d->pm4_3d_vertex_words_dropped += vertex_word_count;
		d->pm4_3d_prim_rejected++;
		return true;
	}
	std::unique_ptr<uint32_t[]> vertex_words(
	    new (std::nothrow) uint32_t[vertex_word_count]);
	if (!vertex_words) {
		d->pm4_3d_vertex_alloc_failures++;
		d->pm4_3d_vertex_words_dropped += vertex_word_count;
		d->pm4_3d_prim_rejected++;
		return true;
	}
	for (uint32_t i = 0; i < vertex_word_count; ++i) {
		if (!pm4_read_word(d, d->pm4_indoff + (cursor + 3u + i) * 4u,
		        &vertex_words[i])) {
			d->pm4_gart_failures++;
			return false;
		}
	}
	if (expand_topology) {
		/* A fan/strip of n vertices yields n-2 triangles, so 3(n-2) vertices
		 * bound the output; a list never grows. */
		const uint32_t n = vertex_word_count / expand_dwords_per_vertex;
		const uint64_t capacity = n >= 3u
		    ? (uint64_t)(n - 2u) * 3u * expand_dwords_per_vertex : 0u;
		std::unique_ptr<uint32_t[]> expanded(capacity != 0u && capacity <= 0x00ffffffu
		    ? new (std::nothrow) uint32_t[capacity] : nullptr);
		const uint32_t expanded_words = expanded
		    ? AtiRage128ExpandRingTopology(control, expand_dwords_per_vertex,
		          vertex_words.get(), vertex_word_count, expanded.get(),
		          (uint32_t)capacity)
		    : 0u;
		if (expanded_words == 0u) {
			d->pm4_3d_topology_refused++;
			d->pm4_3d_prim_rejected++;
			if (d->pm4_3d_prim_reject_topology != UINT64_MAX)
				d->pm4_3d_prim_reject_topology++;
			return true;
		}
		d->pm4_3d_topology_expanded++;
		d->pm4_3d_topology_triangles +=
		    expanded_words / (3u * expand_dwords_per_vertex);
		vertex_words = std::move(expanded);
		vertex_word_count = expanded_words;
		control = ATI_RAGE128_681_VC_CNTL_TRI_LIST3_RING;
	}
	if (d->prim32 == NULL) {
		d->pm4_3d_prim_rejected++;
		d->pm4_3d_prim_reject_sink++;
		return true;
	}
	if (!AtiRage128ContextReady(d->pm4_3d_context,
	                            d->pm4_3d_context_valid)) {
		d->pm4_3d_prim_rejected++;
		d->pm4_3d_prim_reject_context++;
		return true;
	}
	const uint32_t prim_tex_cntl = (d->pm4_3d_prim_tex_valid & (1u << 0)) ? d->pm4_3d_prim_tex[0] : 0u;
	const uint32_t prim_tex_combine = (d->pm4_3d_prim_tex_valid & (1u << 1)) ? d->pm4_3d_prim_tex[1] : 0u;
	const uint32_t tex_size_pitch = (d->pm4_3d_prim_tex_valid & (1u << 2)) ? d->pm4_3d_prim_tex[2] : 0u;
	uint32_t tex_offsets[ATI_RAGE128_TEXTURE_PAIR_MIPS] = {};
	uint16_t tex_offset_valid = 0u;
	for (unsigned mip = 0u; mip < ATI_RAGE128_TEXTURE_PAIR_MIPS; ++mip) {
		tex_offsets[mip] = d->pm4_3d_prim_tex[mip + 3u];
		if ((d->pm4_3d_prim_tex_valid & (1u << (mip + 3u))) != 0u)
			tex_offset_valid |= (uint16_t)(1u << mip);
	}

	/* Name this candidate before the sink runs so the host observer can bind its
	 * own per-primitive evidence to an exact packet sequence rather than to the
	 * order in which callbacks happened to arrive. */
	AtiRage128PrecursorTarget candidate = {};
	if (pm4_precursor_enabled(d)) {
		candidate.packet_seq = packet_seq;
		candidate.launch = d->pm4_launches;
		candidate.format = format;
		candidate.control = control;
		candidate.vertex_words = vertex_word_count;
		candidate.vertex_word_hash = UINT64_C(14695981039346656037);
		for (uint32_t i = 0; i < vertex_word_count; ++i) {
			candidate.vertex_word_hash ^= vertex_words[i];
			candidate.vertex_word_hash *= UINT64_C(1099511628211);
		}
		candidate.dst_packed =
		    d->pm4_3d_context[ATI_RAGE128_CTX_DST_PITCH_OFFSET];
		candidate.dst_base = (candidate.dst_packed & 0x001fffffu) * 32u;
		candidate.dst_pitch_pixels =
		    ((candidate.dst_packed >> 21u) & 0x03ffu) * 8u;
		candidate.bytes_per_pixel = pm4_present_pixel_bytes(
		    d->pm4_3d_context[ATI_RAGE128_CTX_GUI_MASTER_CNTL]);
		const uint32_t sc_tl = d->pm4_3d_context[ATI_RAGE128_CTX_SC_TOP_LEFT];
		const uint32_t sc_br =
		    d->pm4_3d_context[ATI_RAGE128_CTX_SC_BOTTOM_RIGHT];
		candidate.bounds_left = sc_tl & 0xffffu;
		candidate.bounds_top = sc_tl >> 16u;
		candidate.bounds_right = (sc_br & 0xffffu) + 1u;
		candidate.bounds_bottom = (sc_br >> 16u) + 1u;
		candidate.tex_cntl = prim_tex_cntl;
		candidate.tex_combine = prim_tex_combine;
		candidate.tex_size_pitch = tex_size_pitch;
		candidate.tex_format = (prim_tex_cntl >> 16u) & 0x0fu;
		candidate.tex_offset_valid = tex_offset_valid;
		/* No mip base is named here. These offsets are packed registers, and the
		 * mip is chosen per fragment by LOD, so any base picked at this point
		 * would be both the wrong encoding and the wrong level. Texture source
		 * and upload provenance are derived host-side from the addresses the
		 * sampler actually decoded. */
		if (d->pm4_precursor_prim_fn != NULL)
			d->pm4_precursor_prim_fn(d->pm4_precursor_prim_opaque,
			    ATI_RAGE128_PRECURSOR_PRIM_PRE, packet_seq, &candidate);
	}
	if (!d->prim32(d->prim32_opaque, format, control, vertex_words.get(),
	               vertex_word_count,
	               d->pm4_3d_context, d->pm4_3d_context_valid,
	               d->pm4_scale_3d_cntl,
	               d->pm4_vc_fpu_setup, d->pm4_vc_fpu_setup_valid,
	               d->pm4_constant_color, d->pm4_constant_color_valid,
	               d->pm4_mc_src1_cntl, d->pm4_mc_src1_cntl_valid,
	               prim_tex_cntl,
	               prim_tex_combine, tex_size_pitch,
	               tex_offsets, tex_offset_valid,
	               d->pm4_fog_table, d->pm4_fog_table_valid)) {
		d->pm4_3d_prim_rejected++;
		d->pm4_3d_prim_reject_sink++;
		if (pm4_precursor_enabled(d) && d->pm4_precursor_prim_fn != NULL)
			d->pm4_precursor_prim_fn(d->pm4_precursor_prim_opaque,
			    ATI_RAGE128_PRECURSOR_PRIM_REJECTED, packet_seq, &candidate);
		return true;
	}
	d->pm4_3d_prim_accepted++;
	if (pm4_precursor_enabled(d) && d->pm4_precursor_prim_fn != NULL)
		d->pm4_precursor_prim_fn(d->pm4_precursor_prim_opaque,
		    ATI_RAGE128_PRECURSOR_PRIM_ACCEPTED, packet_seq, &candidate);
	AtiRage128PresentationTargetCommit target = {};
	target.packet_seq = packet_seq;
	target.count = d->pm4_3d_prim_accepted;
	target.generation = d->pm4_present_target.generation + 1u;
	target.packed = d->pm4_3d_context[ATI_RAGE128_CTX_DST_PITCH_OFFSET];
	target.base = (target.packed & 0x001fffffu) * 32u;
	target.pitch_pixels = ((target.packed >> 21u) & 0x03ffu) * 8u;
	target.tiled = (target.packed & 0x80000000u) != 0u;
	target.bytes_per_pixel = pm4_present_pixel_bytes(
	    d->pm4_3d_context[ATI_RAGE128_CTX_GUI_MASTER_CNTL]);
	const uint32_t sc_tl = d->pm4_3d_context[ATI_RAGE128_CTX_SC_TOP_LEFT];
	const uint32_t sc_br = d->pm4_3d_context[ATI_RAGE128_CTX_SC_BOTTOM_RIGHT];
	target.dirty_left = (uint16_t)(sc_tl & 0xffffu);
	target.dirty_top = (uint16_t)(sc_tl >> 16u);
	target.dirty_right = (uint16_t)((sc_br & 0xffffu) + 1u);
	target.dirty_bottom = (uint16_t)((sc_br >> 16u) + 1u);
	target.width = target.pitch_pixels;
	target.height = target.dirty_bottom;
	target.pixels = (uint64_t)target.width * target.height;
	target.valid = target.pitch_pixels != 0u && target.bytes_per_pixel != 0u &&
	    target.dirty_left < target.dirty_right &&
	    target.dirty_top < target.dirty_bottom &&
	    target.dirty_right <= target.pitch_pixels;
	if (target.valid) {
		d->pm4_present_target = target;
		/* Only a primitive that actually became the present target is the
		 * "named" one. A rejected or invalid commit must not leave its identity
		 * behind for the next copy to adopt. */
		if (pm4_precursor_enabled(d)) {
			candidate.generation = target.generation;
			candidate.valid = true;
			d->pm4_precursor_target = candidate;
		}
	}
	return true;
}

static void pm4_lower_hostdata_close(
    AtiRage128ProbeDevice *d, AtiRage128LowerHostdataDisposition disposition)
{
	if (!d->pm4_lower_hostdata_pending)
		return;
	const unsigned family = d->pm4_lower_hostdata_pending_family;
	AtiRage128LowerHostdataPacket &pending =
	    d->pm4_lower_hostdata_ring[family]
	        [d->pm4_lower_hostdata_pending_slot];
	pending.disposition = (uint8_t)disposition;
	d->pm4_lower_hostdata_disposition[family][disposition]++;
	d->pm4_lower_hostdata_pending = false;
}

static void pm4_lower_hostdata_observe_primitive(
    AtiRage128ProbeDevice *d, uint64_t primitive_seq)
{
	/* A primitive consumes the texture state visible at this boundary. A later
	 * two-row tail may not revive a body that was already exposed incomplete. */
	d->pm4_large_hostdata_body_pending = false;
	if (!d->pm4_lower_hostdata_pending)
		return;
	const unsigned family = d->pm4_lower_hostdata_pending_family;
	AtiRage128LowerHostdataPacket &packet =
	    d->pm4_lower_hostdata_ring[family][d->pm4_lower_hostdata_pending_slot];
	AtiRage128LowerHostdataJoinOutcome outcome =
	    ATI_RAGE128_LOWER_JOIN_INVALID_SETUP;
	packet.primitive_seq = primitive_seq;
	if (!packet.setup_valid) {
		outcome = ATI_RAGE128_LOWER_JOIN_INVALID_SETUP;
	} else if (!pm4_is_prim_tex_enabled(d)) {
		outcome = ATI_RAGE128_LOWER_JOIN_TEXTURE_DISABLED;
	} else {
		const uint32_t cntl = d->pm4_3d_prim_tex[0];
		const uint32_t min_filter = (cntl >> 1u) & 0x07u;
		const uint32_t mag_filter = (cntl >> 4u) & 0x07u;
		packet.min_filter = (uint8_t)min_filter;
		packet.mag_filter = (uint8_t)mag_filter;
		if (min_filter != 0u || mag_filter != 0u) {
			outcome = ATI_RAGE128_LOWER_JOIN_FILTER_UNSUPPORTED;
		} else {
			const uint32_t offset_valid =
			    (d->pm4_3d_prim_tex_valid >> 3u) & 0x07ffu;
			packet.tex_size_pitch = d->pm4_3d_prim_tex[2];
			packet.tex_offset_valid = offset_valid;
			AtiRage128LargestMipSelection selected = {};
			if (!AtiRage128SelectLargestMip(
			        d->pm4_3d_prim_tex[2], offset_valid, &selected)) {
				outcome = ATI_RAGE128_LOWER_JOIN_MIP_UNRESOLVED;
			} else {
				const unsigned slot = selected.index + 3u;
				packet.selected_mip = (uint8_t)selected.index;
				packet.selected_width = (uint16_t)selected.width;
				packet.selected_height = (uint16_t)selected.height;
				packet.selected_pitch = (uint16_t)selected.pitch;
				packet.selected_tex_seq = d->pm4_3d_prim_tex_seq[slot];
				packet.selected_tex_raw = d->pm4_3d_prim_tex[slot];
				if (packet.selected_tex_seq <= packet.seq ||
				    packet.selected_tex_seq > primitive_seq) {
					outcome = ATI_RAGE128_LOWER_JOIN_TEX_NOT_AFTER_UPLOAD;
				} else {
					const uint32_t texture_bytes_per_pixel =
					    pm4_texture_bytes_per_pixel(cntl >> 16u);
					const uint64_t selected_begin =
					    packet.selected_tex_raw & 0x03ffffffu;
					const uint64_t selected_end = selected_begin +
					    (uint64_t)selected.pitch * selected.height *
					        texture_bytes_per_pixel;
					/* HOSTDATA rectangle shape is a transfer shape, not the
					 * texture's logical shape. Apple legitimately streams one
					 * contiguous 16x16 mip as a 32x8 rectangle; compare the byte
					 * extent so that reshaping neither rejects valid storage nor
					 * licenses a packet with row gaps. */
					packet.surface_mismatch_mask =
					    ((packet.selected_tex_raw & 0x03ffffffu) !=
					             packet.surface_base
					         ? ATI_RAGE128_LOWER_MISMATCH_BASE : 0u) |
					    ((packet.selected_tex_raw >> 30u) != 0u
					         ? ATI_RAGE128_LOWER_MISMATCH_MODE : 0u) |
					    (texture_bytes_per_pixel != packet.bytes_per_pixel ||
					             packet.x != 0u || packet.y != 0u ||
					             packet.width != packet.pitch_pixels ||
					             selected_end < selected_begin
					         ? ATI_RAGE128_LOWER_MISMATCH_STORAGE : 0u) |
					    (packet.surface_extent_begin != selected_begin
					         ? ATI_RAGE128_LOWER_MISMATCH_BEGIN : 0u) |
					    (packet.surface_extent_end != selected_end
					         ? ATI_RAGE128_LOWER_MISMATCH_END : 0u);
					if (packet.surface_mismatch_mask != 0u) {
					outcome = ATI_RAGE128_LOWER_JOIN_SURFACE_MISMATCH;
					} else {
					/* PM4 chronology covers modeled packet writers, but direct CPU
					 * BAR0 stores bypass it. Report the exact relation without
					 * licensing execution; otherwise an unseen overwrite could be
					 * mistaken for proof that these bytes reach the sampler. */
					outcome = ATI_RAGE128_LOWER_JOIN_MATCH_UNCOVERED;
					packet.writer_coverage_complete = 0u;
					packet.execution_licensed = 0u;
					/* This default-off arm is a causal experiment, not a license.
					 * It executes only the one authentic 138-word Ps relation and
					 * requires the sink's immediate readback contract. Direct CPU
					 * BAR0 coverage remains explicitly open even on success. */
					if (d->pm4_lower_hostdata_execute_enabled && family == 1u &&
					    d->pm4_dp_datatype_valid &&
					    d->pm4_dp_datatype == ATI_RAGE128_HOST_BIG_ENDIAN_EN &&
					    d->pm4_dp_datatype_provenance ==
					        ATI_RAGE128_DP_DATATYPE_TYPE0 &&
					    d->hostdata32 != NULL) {
						packet.execution_attempted = 1u;
						d->pm4_lower_hostdata_execute_attempted++;
						packet.execution_succeeded = d->hostdata32(
						    d->hostdata32_opaque, packet.words[2], packet.x,
						    packet.y, packet.width, packet.height,
						    packet.words + 10u, packet.packet_words - 10u,
						    true, packet.seq,
						    ATI_RAGE128_HOSTDATA_PRODUCER_LOWER_138_EXPERIMENT)
						        ? 1u : 0u;
						if (packet.execution_succeeded)
							d->pm4_lower_hostdata_execute_succeeded++;
					}
					}
				}
			}
		}
	}
	packet.join_outcome = (uint8_t)outcome;
	d->pm4_lower_hostdata_join[family][outcome]++;
}

struct AtiRage128LowerScanGuard {
	AtiRage128ProbeDevice *device;
	bool complete;
	~AtiRage128LowerScanGuard()
	{
		/* A parser abort leaves the contents and ordering of the intervening IB
		 * unknown. Close, rather than carrying a plausible lower upload across
		 * that evidence gap into a later launch. */
		if (!complete)
			pm4_lower_hostdata_close(
			    device, ATI_RAGE128_LOWER_DISP_SCAN_FAILURE);
	}
};

struct AtiRage128AdjacentPrimRunGuard {
	AtiRage128ProbeDevice *device;
	uint64_t primitives;

	void close(AtiRage128ProbePrimFlushReason reason)
	{
		if (primitives == 0u)
			return;
		device->pm4_3d_adjacent_runs++;
		device->pm4_3d_adjacent_primitives += primitives;
		if (primitives > 1u) {
			device->pm4_3d_adjacent_multi_runs++;
			device->pm4_3d_adjacent_multi_primitives += primitives;
		}
		if (primitives > device->pm4_3d_adjacent_run_max)
			device->pm4_3d_adjacent_run_max = primitives;
		if (reason == ATI_RAGE128_PRIM_FLUSH_PACKET)
			device->pm4_3d_adjacent_break_packet++;
		else if (reason == ATI_RAGE128_PRIM_FLUSH_REJECT)
			device->pm4_3d_adjacent_break_reject++;
		else
			device->pm4_3d_adjacent_break_launch_exit++;
		primitives = 0u;
	}

	~AtiRage128AdjacentPrimRunGuard()
	{
		/* An IB exit is a mandatory visibility boundary even when malformed.
		 * Plainly, a later guest submission cannot inherit an unfinished batch. */
		close(ATI_RAGE128_PRIM_FLUSH_LAUNCH_EXIT);
	}
};

struct AtiRage128BatchPrimRunGuard {
	AtiRage128ProbeDevice *device;
	uint64_t primitives;

	void accept()
	{
		primitives++;
		/* FormatStats can overlap the CPU thread at terminal sampling. Publish the
		 * current unclosed run so that snapshot does not look like lost draws. */
		device->pm4_3d_batch_inflight = primitives;
	}

	void close(AtiRage128ProbePrimFlushReason reason,
	           const AtiRage128ProbePrimFlushPacket *packet = NULL)
	{
		if (primitives == 0u)
			return;
		/* Notify before accounting/reset so a future deferred renderer completes
		 * guest-visible work at the exact barrier, while the run is still live. */
		if (device->prim32_flush != NULL)
			device->prim32_flush(device->prim32_flush_opaque, reason, packet);
		device->pm4_3d_batch_runs++;
		device->pm4_3d_batch_primitives += primitives;
		if (primitives > 1u) {
			device->pm4_3d_batch_multi_runs++;
			device->pm4_3d_batch_multi_primitives += primitives;
		}
		if (primitives > device->pm4_3d_batch_run_max)
			device->pm4_3d_batch_run_max = primitives;
		if (reason == ATI_RAGE128_PRIM_FLUSH_PACKET)
			device->pm4_3d_batch_break_packet++;
		else if (reason == ATI_RAGE128_PRIM_FLUSH_REJECT)
			device->pm4_3d_batch_break_reject++;
		else
			device->pm4_3d_batch_break_launch_exit++;
		primitives = 0u;
		device->pm4_3d_batch_inflight = 0u;
	}

	void close_packet(uint32_t type, uint32_t header, uint32_t payload,
	                  uint32_t first_value, uint32_t second_value,
	                  uint32_t last_value)
	{
		if (primitives == 0u)
			return;
		const AtiRage128ProbePrimFlushPacket packet = {
		    type, header, payload, first_value, second_value, last_value
		};
		close(ATI_RAGE128_PRIM_FLUSH_PACKET, &packet);
	}

	~AtiRage128BatchPrimRunGuard()
	{
		close(ATI_RAGE128_PRIM_FLUSH_LAUNCH_EXIT);
	}
};

static void pm4_record_indsize(AtiRage128ProbeDevice *d)
{
	if (d->pm4_indsize > d->pm4_indsize_high_water)
		d->pm4_indsize_high_water = d->pm4_indsize;
	for (uint32_t i = 0; i < ATI_RAGE128_PM4_INDSIZE_HIST_SLOTS; ++i) {
		if (d->pm4_indsize_hist_count[i] != 0u &&
		    d->pm4_indsize_hist_size[i] == d->pm4_indsize) {
			d->pm4_indsize_hist_count[i]++;
			return;
		}
	}
	for (uint32_t i = 0; i < ATI_RAGE128_PM4_INDSIZE_HIST_SLOTS; ++i) {
		if (d->pm4_indsize_hist_count[i] == 0u) {
			d->pm4_indsize_hist_size[i] = d->pm4_indsize;
			d->pm4_indsize_hist_count[i] = 1u;
			return;
		}
	}
	d->pm4_indsize_hist_dropped++;
}

static void pm4_write_fog_table_reg(AtiRage128ProbeDevice *d, uint32_t reg,
                                    uint32_t value)
{
	/* Clean-room Rage 128 FOG_TABLE_INDEX (0x1a14) / FOG_TABLE_DATA (0x1a18)
	 * 256-entry LUT; writing DATA stores low 8 bits and auto-increments index. */
	if (reg == ATI_RAGE128_FOG_TABLE_INDEX) {
		d->pm4_fog_table_index = value & 0xffu;
	} else if (reg == ATI_RAGE128_FOG_TABLE_DATA) {
		d->pm4_fog_table[d->pm4_fog_table_index & 0xffu] =
		    (uint8_t)(value & 0xffu);
		d->pm4_fog_table_index = (d->pm4_fog_table_index + 1u) & 0xffu;
		d->pm4_fog_table_valid = true;
	}
}

static bool pm4_type0_owned_3d_state(uint32_t header, uint32_t payload)
{
	if (payload == 0u)
		return false;
	const uint32_t base = (header & 0x7ffu) * 4u;
	const bool one_reg_wr = (header & 0x00008000u) != 0u;
	auto owned_reg = [](uint32_t reg) {
		return (reg >= ATI_RAGE128_DST_PITCH_OFFSET_C &&
			        reg < ATI_RAGE128_DST_PITCH_OFFSET_C +
			            ATI_RAGE128_3D_CONTEXT_DWORDS * 4u) ||
			       (reg >= ATI_RAGE128_PRIM_TEX_CNTL_C &&
			        reg < ATI_RAGE128_PRIM_TEX_CNTL_C +
			            ATI_RAGE128_PRIM_TEX_DWORDS * 4u);
	};
	if (one_reg_wr)
		return owned_reg(base);
	const uint64_t last = (uint64_t)base + (uint64_t)(payload - 1u) * 4u;
	/* A range cannot cross the gap between the two copied blocks. Checking both
	 * endpoints in one block proves every intervening register is also owned. */
	return last <= UINT32_MAX &&
	    ((base >= ATI_RAGE128_DST_PITCH_OFFSET_C &&
	      last < ATI_RAGE128_DST_PITCH_OFFSET_C +
	          ATI_RAGE128_3D_CONTEXT_DWORDS * 4u) ||
	     (base >= ATI_RAGE128_PRIM_TEX_CNTL_C &&
	      last < ATI_RAGE128_PRIM_TEX_CNTL_C +
	          ATI_RAGE128_PRIM_TEX_DWORDS * 4u));
}

/* --- #2509 overrun map (NS_ATI_PM4_OVERRUN_MAP, default off) ---------------
 * Why: every malformed PM4 count on 9.2.2 is a framing overrun on a word that
 * does not look like a header, and the leading suspect is the NK-window split's
 * second gap: guest CPU DR=1 stores to EA [0x01181000,0x01184000) land in a
 * private host buffer while this card model reads the PHYSICAL RAM copy. This
 * map asks the cheap, falsifiable question first: do the overrunning headers
 * (and their buffers) sit inside that window, and how often do clean buffers?
 *
 * Address spaces: indoff is a GART (GPU) offset; every *_phys value is the guest
 * PHYSICAL address the GART resolved and the card read. The split is keyed on
 * guest EFFECTIVE addresses. They coincide only where the guest maps that RAM
 * 1:1 (VM not activated); a physical address inside the window is therefore
 * CORRELATION with the split, not proof that the stale copy was read or that a
 * CPU store was diverted. It does not compare the two copies' bytes. GART
 * entries themselves are read physically too and are not classified here.
 * Off, the only cost is one branch per IB launch. */
static bool pm4_overrun_in_window(const AtiRage128ProbeDevice *d,
                                  uint32_t phys, uint32_t bytes)
{
	const uint64_t lo = phys, hi = (uint64_t)phys + bytes;
	return lo < d->pm4_overrun_window_hi && hi > d->pm4_overrun_window_lo;
}

/* Each 4 KiB GART page of an IB may map to any physical page, so a span is
 * classified page by page. Bounded at 64 pages (256 KiB; the largest measured
 * Apple IB is 8,202 dwords, about 9 pages): a longer or unresolvable span is
 * UNRESOLVED unless an earlier page already proved it INSIDE. */
static uint8_t pm4_overrun_classify_span(AtiRage128ProbeDevice *d,
                                         uint32_t indoff, uint32_t words)
{
	const uint64_t first = indoff;
	const uint64_t end = first + (uint64_t)words * 4u;
	if (words == 0u || end - 1u > UINT32_MAX)
		return ATI_RAGE128_OVERRUN_SPAN_UNRESOLVED;
	bool unresolved = false;
	unsigned pages = 0;
	for (uint64_t page = first & ~0xfffull; page < end; page += 0x1000u) {
		if (++pages > 64u) {
			unresolved = true;
			break;
		}
		const uint64_t lo = page > first ? page : first;
		const uint64_t hi = page + 0x1000u < end ? page + 0x1000u : end;
		uint32_t phys = 0;
		if (!pm4_gart_translate(d, (uint32_t)lo, &phys)) {
			unresolved = true;
			continue;
		}
		if (pm4_overrun_in_window(d, phys, (uint32_t)(hi - lo)))
			return ATI_RAGE128_OVERRUN_SPAN_INSIDE;
	}
	return unresolved ? ATI_RAGE128_OVERRUN_SPAN_UNRESOLVED
	                  : ATI_RAGE128_OVERRUN_SPAN_OUTSIDE;
}

static void pm4_overrun_map_record(AtiRage128ProbeDevice *d, uint8_t reason,
                                   uint32_t cursor, uint32_t header,
                                   bool header_valid)
{
	if (!d->pm4_overrun_map_enabled)
		return;
	d->pm4_overrun_malformed++;
	d->pm4_overrun_malformed_span[d->pm4_overrun_cur_span]++;
	uint32_t header_phys = 0;
	const bool header_phys_valid = header_valid &&
	    pm4_gart_translate(d, d->pm4_indoff + cursor * 4u, &header_phys);
	d->pm4_overrun_malformed_header[
	    !header_phys_valid ? ATI_RAGE128_OVERRUN_SPAN_UNRESOLVED
	    : pm4_overrun_in_window(d, header_phys, 4u)
	        ? ATI_RAGE128_OVERRUN_SPAN_INSIDE
	        : ATI_RAGE128_OVERRUN_SPAN_OUTSIDE]++;
	if (d->pm4_overrun_record_count >= ATI_RAGE128_PM4_OVERRUN_RECORDS)
		return;
	AtiRage128PM4OverrunRecord &r =
	    d->pm4_overrun_records[d->pm4_overrun_record_count++];
	r.launch = d->pm4_launches;
	r.indoff = d->pm4_indoff;
	r.ib_phys = d->pm4_overrun_cur_ib_phys;
	r.ib_phys_valid = d->pm4_overrun_cur_ib_phys_valid;
	r.indsize = d->pm4_indsize;
	r.cursor = cursor;
	r.header_phys = header_phys;
	r.header = header;
	r.header_valid = header_phys_valid;
	r.reason = reason;
	r.span = d->pm4_overrun_cur_span;
}

static void pm4_observe_indirect_scan(AtiRage128ProbeDevice *d);

static void pm4_observe_indirect(AtiRage128ProbeDevice *d)
{
	Pm4GartLaunchCacheScope gart_cache_scope(d);
	if (__builtin_expect(!d->pm4_overrun_map_enabled, 1)) {
		pm4_observe_indirect_scan(d);
		return;
	}
	/* Classify before the scan so a malformed record carries its IB's span. The
	 * extra GART reads are the card's own physical reads, made only when armed. */
	d->pm4_overrun_ibs++;
	d->pm4_overrun_cur_ib_phys = 0;
	d->pm4_overrun_cur_ib_phys_valid = d->pm4_indsize != 0u &&
	    pm4_gart_translate(d, d->pm4_indoff, &d->pm4_overrun_cur_ib_phys);
	d->pm4_overrun_cur_span =
	    pm4_overrun_classify_span(d, d->pm4_indoff, d->pm4_indsize);
	d->pm4_overrun_ib_span[d->pm4_overrun_cur_span]++;
	const uint64_t malformed_before = d->pm4_malformed;
	const uint64_t gart_before = d->pm4_gart_failures;
	pm4_observe_indirect_scan(d);
	if (d->pm4_malformed != malformed_before)
		return;
	if (d->pm4_gart_failures != gart_before) {
		/* Neither clean nor malformed: keep it out of the denominator. */
		d->pm4_overrun_other_exit_ibs++;
		return;
	}
	d->pm4_overrun_clean_ibs++;
	d->pm4_overrun_clean_span[d->pm4_overrun_cur_span]++;
}

/* Steady-state 2D fast path for 5-dword solid 0x9a (PAINT_MULTI) and 0x91
 * (PAINT) packets when no 3D run, precursor, or first-sample observer applies.
 * Validates all accept rules before mutating any state; any failure or reject
 * falls back cleanly to the general path so counters and VRAM remain identical. */
static inline bool pm4_try_fast_2d_packet(
    AtiRage128ProbeDevice *d, uint32_t cursor, uint32_t header,
    uint32_t packet_words, uint64_t packet_seq,
    const uint8_t *fast_payload4, uint8_t **cached_vram,
    size_t *cached_vram_size)
{
	if (__builtin_expect(!d->pm4_default_offset_valid ||
	                     !d->pm4_default_pitch_valid, 0))
		return false;

	if (header == 0xc0039a00u && packet_words == 5u) {
		const uint16_t z_mask = (uint16_t)(
		    (1u << ATI_RAGE128_CTX_Z_OFFSET) |
		    (1u << ATI_RAGE128_CTX_Z_PITCH));
		if (d->pm4_paint_multi_sample_count < ATI_RAGE128_PM4_PAINT_MULTI_SAMPLES ||
		    d->pm4_sample_len[3] == 0u ||
		    (d->pm4_3d_context_valid & z_mask) == z_mask)
			return false;
		uint32_t w[4];
		if (__builtin_expect(fast_payload4 != NULL, 1)) {
			w[0] = pm4_load_le32(fast_payload4);
			w[1] = pm4_load_le32(fast_payload4 + 4u);
			w[2] = pm4_load_le32(fast_payload4 + 8u);
			w[3] = pm4_load_le32(fast_payload4 + 12u);
		} else if (!pm4_read_words_same_page(
		        d, d->pm4_indoff + (cursor + 1u) * 4u, 4u, w)) {
			return false;
		}
		const uint32_t gui = w[0];
		const uint32_t color = w[1];
		const uint32_t xy = w[2];
		const uint32_t wh = w[3];
		const uint32_t pitch = ati_r128_default_pitch_pixels(
		    true, d->pm4_default_offset, true, d->pm4_default_pitch);
		const uint32_t bpp = ati_r128_gui_bytes_per_pixel(gui);
		const uint32_t rop = ati_r128_gui_rop(gui);
		if (ati_r128_gui_flags(gui) != 0u || bpp == 0u ||
		    ati_r128_gui_brush(gui) != ATI_R128_GUI_BRUSH_SOLID ||
		    (gui & 0x70000000u) != 0x70000000u ||
		    ati_r128_rop_uses_source(rop) || pitch == 0u)
			return false;
		uint32_t clip_right = 0u, clip_bottom = 0u;
		AtiR128Brush brush = {};
		brush.kind = ATI_R128_BRUSH_KIND_SOLID;
		uint8_t *vram = *cached_vram;
		size_t vram_size = *cached_vram_size;
		if (__builtin_expect(vram == NULL, 0)) {
			if (!pm4_get_raster_vram(d, &vram, &vram_size))
				return false;
			*cached_vram = vram;
			*cached_vram_size = vram_size;
		}
		if (!pm4_default_clip(d, pitch, &clip_right, &clip_bottom) ||
		    !ati_r128_brush_color(bpp, color, &brush.fg))
			return false;
		const uint32_t x = xy >> 16, y = xy & 0xffffu;
		const uint32_t rw = wh >> 16, rh = wh & 0xffffu;
		if (x > 0x3fffu || y > 0x3fffu || rw > 0x3fffu || rh > 0x3fffu)
			return false;
		const uint32_t r = x + rw < clip_right ? x + rw : clip_right;
		const uint32_t b = y + rh < clip_bottom ? y + rh : clip_bottom;
		if (x < r && y < b) {
			const uint32_t cw = r - x;
			const uint32_t ch = b - y;
			if (__builtin_expect(bpp == 1u && rop == 0xf0u, 1)) {
				if (r > pitch ||
				    (uint64_t)d->pm4_default_offset +
				        ((uint64_t)b - 1u) * pitch + r > vram_size)
					return false;
				uint8_t *dst = vram + d->pm4_default_offset +
				               (uint64_t)y * pitch + x;
				const uint64_t total_pixels = (uint64_t)cw * ch;
				if (x == 0u && cw == pitch && total_pixels <= UINT32_MAX) {
					ati_r128_fill_span(dst, (uint32_t)total_pixels, 1u, brush.fg);
				} else {
					for (uint32_t row = 0u; row < ch; ++row, dst += pitch)
						ati_r128_fill_span(dst, cw, 1u, brush.fg);
				}
			} else if (!ati_r128_raster_paint(vram, vram_size, d->pm4_default_offset,
			                                 pitch, bpp, x, y, cw, ch,
			                                 &brush, rop)) {
				return false;
			}
		}
		d->pm4_paint_multi_total++;
		pm4_record_paint_multi_length(d, 5u);
		d->pm4_paint_multi_family[ATI_RAGE128_PAINT_MULTI_DEFAULT_DST]++;
		d->pm4_paint_multi_dst_datatype[(gui >> 8u) & 0x0fu]++;
		if (d->pm4_depth_clear_enabled) {
			d->pm4_depth_clear_rejected++;
			d->pm4_depth_clear_reject_reason[ATI_RAGE128_DEPTH_CLEAR_REJECT_LAYOUT]++;
		}
		d->pm4_type3_opcodes[0x9au]++;
		d->pm4_type3_other++;
		d->pm4_2d_reject_cursor = cursor;
		r2d_gui_write(d, gui);
		d->pm4_2d_paint_multi_accepted++;
		d->pm4_words_scanned++;
		return true;
	}

	if ((header & 0x0000ff00u) == 0x00009100u && packet_words == 5u) {
		if (d->pm4_sample_len[1] == 0u || d->pm4_paint_decision_fn != NULL)
			return false;
		uint32_t w[4];
		if (__builtin_expect(fast_payload4 != NULL, 1)) {
			w[0] = pm4_load_le32(fast_payload4);
			w[1] = pm4_load_le32(fast_payload4 + 4u);
			w[2] = pm4_load_le32(fast_payload4 + 8u);
			w[3] = pm4_load_le32(fast_payload4 + 12u);
		} else if (!pm4_read_words_same_page(
		        d, d->pm4_indoff + (cursor + 1u) * 4u, 4u, w)) {
			return false;
		}
		const uint32_t gui = w[0];
		const uint32_t color = w[1];
		const uint32_t tl = w[2];
		const uint32_t br = w[3];
		const bool gui15 = gui == 0x72f033d0u;
		const bool gui32 = gui == 0x72f036d0u;
		const bool gui8 = gui == 0x72f032d0u;
		if (!gui15 && !gui32 && !gui8)
			return false;
		if (gui15) {
			if ((color >> 16u) != (color & 0xffffu) || (color & 0x8000u) != 0u)
				return false;
		} else if (gui32) {
			if ((color & 0xff000000u) != 0u)
				return false;
		} else {
			uint32_t index = 0u;
			if (!ati_r128_brush_color(1u, color, &index))
				return false;
		}
		const bool state_640 = d->pm4_default_offset == 0x00008000u &&
		    d->pm4_default_pitch == 0x00000050u;
		const uint32_t general_pitch = ati_r128_default_pitch_pixels(
		    true, d->pm4_default_offset, true, d->pm4_default_pitch);
		const bool state_800 = d->pm4_default_offset == 0x00008000u &&
		    d->pm4_default_pitch == 0x00000068u;
		if (!state_640 && !state_800 && general_pitch == 0u)
			return false;
		const bool general_sink = gui8 || (gui15 && !state_640);
		if ((gui15 && !general_sink && d->fill15 == NULL) ||
		    (general_sink && d->fill_any == NULL) ||
		    (gui32 && d->fill32 == NULL))
			return false;
		const uint32_t pitch_pixels = d->pm4_default_pitch * 8u;
		const bool general_bounds = general_pitch != 0u;
		const uint32_t visible_width = general_bounds ? general_pitch
		    : (d->pm4_default_pitch == 0x68u ? 800u : 640u);
		const uint32_t visible_height = general_bounds ? ATI_R128_2D_MAX_HEIGHT
		    : (d->pm4_default_pitch == 0x68u ? 600u : 480u);
		uint32_t clip_right = visible_width, clip_bottom = visible_height;
		if (!pm4_default_clip(d, pitch_pixels, &clip_right, &clip_bottom))
			return false;
		const uint32_t left = tl & 0xffffu;
		const uint32_t top = tl >> 16;
		const uint32_t right = br & 0xffffu;
		const uint32_t bottom = br >> 16;
		if (left >= right || right > visible_width ||
		    top >= bottom || bottom > visible_height)
			return false;
		const uint32_t r = right < clip_right ? right : clip_right;
		const uint32_t b = bottom < clip_bottom ? bottom : clip_bottom;
		if (left < r && top < b) {
			const bool filled = general_sink
			    ? d->fill_any(d->fill_any_opaque, d->pm4_default_offset,
			                  pitch_pixels, gui8 ? 1u : 2u,
			                  left, top, r - left, b - top,
			                  gui8 ? (color & 0xffu) : (color & 0xffffu))
			    : gui15
			    ? d->fill15(d->fill15_opaque, d->pm4_default_offset,
			                pitch_pixels * 2u, (uint16_t)left, (uint16_t)top,
			                (uint16_t)(r - left), (uint16_t)(b - top),
			                (uint16_t)color)
			    : d->fill32(d->fill32_opaque, d->pm4_default_offset,
			                pitch_pixels, left, top, r - left, b - top, color);
			if (!filled)
				return false;
		}
		d->pm4_type3_opcodes[0x91u]++;
		d->pm4_type3_other++;
		d->pm4_2d_reject_cursor = cursor;
		r2d_gui_write(d, gui);
		d->pm4_2d_paint_accepted++;
		const uint64_t total = d->pm4_paint_accept_total++;
		AtiRage128PM4PaintDecision &slot =
		    d->pm4_paint_accepts[total % ATI_RAGE128_PM4_PAINT_DECISION_SLOTS];
		slot = {};
		slot.seq = ++d->pm4_paint_decision_seq;
		slot.launch = d->pm4_launches;
		slot.packet_seq = packet_seq;
		slot.indirect_offset = d->pm4_indoff;
		slot.cursor = cursor;
		slot.header = header;
		slot.default_offset = d->pm4_default_offset;
		slot.default_pitch = d->pm4_default_pitch;
		slot.gui = gui;
		slot.color = color;
		slot.first_rect_tl = tl;
		slot.first_rect_br = br;
		slot.packet_words = 5u;
		slot.rect_count = 1u;
		slot.union_left = (uint16_t)left;
		slot.union_top = (uint16_t)top;
		slot.union_right = (uint16_t)right;
		slot.union_bottom = (uint16_t)bottom;
		slot.state_valid = 3u;
		slot.raw_valid = 7u;
		slot.decision = 2u;
		slot.reasons = 0u;
		slot.artifact_overlap = pm4_paint_artifact_overlap(
		    d->pm4_default_pitch, left, top, right, bottom);
		d->pm4_words_scanned++;
		return true;
	}
	return false;
}

static void pm4_observe_indirect_scan(AtiRage128ProbeDevice *d)
{
	d->pm4_launches++;
	pm4_record_indsize(d);
	AtiRage128LowerScanGuard lower_scan_guard = {d, false};
	AtiRage128AdjacentPrimRunGuard adjacent_run = {d, 0u};
	AtiRage128BatchPrimRunGuard batch_run = {d, 0u};
	/* Apple Ps submits a measured 8,202-dword packet, so an unrelated userspace
	 * buffer size is not a hardware limit. Reject only invalid framing and wrap
	 * before the first GART read; packet grammar bounds each later fetch. */
	if (d->pm4_indsize == 0u || (d->pm4_indsize & 1u) != 0u) {
		d->pm4_malformed++;
		d->pm4_malformed_invalid_size++;
		pm4_overrun_map_record(d, ATI_RAGE128_OVERRUN_REASON_INVALID_SIZE,
		                       0u, 0u, false);
		return;
	}
	const uint64_t last_indirect_byte = (uint64_t)d->pm4_indoff +
	    (uint64_t)d->pm4_indsize * 4u - 1u;
	if (last_indirect_byte > UINT32_MAX) {
		d->pm4_malformed++;
		d->pm4_malformed_wrap++;
		pm4_overrun_map_record(d, ATI_RAGE128_OVERRUN_REASON_WRAP,
		                       0u, 0u, false);
		return;
	}
	const uint32_t scan_words = d->pm4_indsize;
	uint32_t cur_gpu_page = UINT32_MAX;
	const uint8_t *cur_page_host = NULL;
	uint8_t *cached_vram = NULL;
	size_t cached_vram_size = 0u;
	uint32_t cursor = 0;
	while (cursor < scan_words) {
		const uint32_t word_off = d->pm4_indoff + cursor * 4u;
		const uint32_t gpu_page = word_off >> 12u;
		const uint32_t page_off = word_off & 0xfffu;
		if (__builtin_expect(gpu_page != cur_gpu_page, 0)) {
			cur_gpu_page = gpu_page;
			cur_page_host = NULL;
			if (d->guest_ram_host != NULL && d->guest_ram_size >= 0x1000u) {
				uint32_t phys_page = 0u;
				if (pm4_gart_translate(d, gpu_page << 12u, &phys_page) &&
				    phys_page >= d->guest_ram_base) {
					const uint32_t ram_off = phys_page - d->guest_ram_base;
					if (ram_off <= d->guest_ram_size - 0x1000u)
						cur_page_host = d->guest_ram_host + ram_off;
				}
			}
		}
		uint32_t header = 0;
		if (__builtin_expect(cur_page_host != NULL && page_off <= 0xffcu, 1)) {
			header = pm4_load_le32(cur_page_host + page_off);
		} else if (!pm4_read_word(d, word_off, &header)) {
			d->pm4_gart_failures++;
			return;
		}
		const uint32_t type = header >> 30;
		uint32_t payload = 0;
		if (type == 0u || type == 3u)
			payload = ((header >> 16) & 0x3fffu) + 1u;
		else if (type == 1u)
			payload = 2u;
		const uint32_t packet_words = payload + 1u;
		const uint64_t packet_seq = ++d->pm4_packet_seq;
		pm4_present_tick(d, packet_seq);
		AtiRage128PrecursorCounters precursor_before;
		AtiRage128PrecursorDecision precursor_decision;
		const bool precursor_active = __builtin_expect(pm4_precursor_enabled(d), 0);
		if (precursor_active) {
			precursor_before = {};
			precursor_decision = {};
			pm4_precursor_sample(d, &precursor_before);
			precursor_decision.packet_seq = packet_seq;
			precursor_decision.launch = d->pm4_launches;
			precursor_decision.header = header;
			precursor_decision.cursor = cursor;
			precursor_decision.packet_words = packet_words;
			precursor_decision.type = (uint8_t)type;
			precursor_decision.opcode =
			    type == 3u ? (uint8_t)((header >> 8) & 0xffu) : 0u;
			precursor_decision.target_generation_before =
			    d->pm4_present_target.generation;
		}
		/* Record the walked packet's outcome on every exit from this iteration,
		 * so an early return cannot silently shorten the window it reports. */
		struct AtiRage128PrecursorGuard {
			AtiRage128ProbeDevice *d;
			const AtiRage128PrecursorCounters *before;
			AtiRage128PrecursorDecision *decision;
			bool active;
			inline ~AtiRage128PrecursorGuard()
			{
				if (__builtin_expect(active, 0))
					pm4_precursor_finish(d, before, decision);
			}
		} precursor_guard = {d, &precursor_before, &precursor_decision,
		                     precursor_active};
		(void)precursor_guard;
		if (packet_words > d->pm4_indsize - cursor) {
			d->pm4_malformed++;
			d->pm4_malformed_packet++;
			if (!d->pm4_first_packet_overrun_valid) {
				d->pm4_first_packet_overrun_valid = true;
				d->pm4_first_packet_overrun_indsize = d->pm4_indsize;
				d->pm4_first_packet_overrun_cursor = cursor;
				d->pm4_first_packet_overrun_header = header;
				d->pm4_first_packet_overrun_words = packet_words;
				d->pm4_first_packet_overrun_remaining =
				    d->pm4_indsize - cursor;
			}
			pm4_overrun_map_record(d, ATI_RAGE128_OVERRUN_REASON_PACKET,
			                       cursor, header, true);
			return;
		}
		const uint32_t packet_opcode = type == 3u ? (header >> 8) & 0xffu : 0u;
		const uint8_t *fast_payload4 =
		    (cur_page_host != NULL && page_off + 20u <= 0x1000u)
		        ? (cur_page_host + page_off + 4u)
		        : NULL;
		if (__builtin_expect(type == 3u && !precursor_active &&
		                     adjacent_run.primitives == 0u &&
		                     batch_run.primitives == 0u &&
		                     !d->pm4_texture_pair_armed &&
		                     !d->pm4_lower_hostdata_pending &&
		                     d->pm4_2d_enabled && d->pm4_2d_general &&
		                     !d->access_ring_enabled, 1) &&
		    pm4_try_fast_2d_packet(d, cursor, header, packet_words, packet_seq,
		                           fast_payload4, &cached_vram,
		                           &cached_vram_size)) {
			cursor += packet_words;
			continue;
		}
		if (type != 3u || packet_opcode != 0x25u)
			adjacent_run.close(ATI_RAGE128_PRIM_FLUSH_PACKET);
		AtiRage128PM4PaintMultiSample paint_multi = {};
		AtiRage128ProbeDepthClearDisposition depth_clear_disposition =
		    ATI_RAGE128_DEPTH_CLEAR_REJECTED;
		if (type == 3u && packet_opcode == 0x9au) {
			if (!pm4_observe_paint_multi(
			        d, cursor, header, packet_words, &paint_multi)) {
				d->pm4_gart_failures++;
				return;
			}
			depth_clear_disposition = pm4_execute_depth_clear(d, &paint_multi);
		}
		/* Cross only Type-0 state wholly represented by the owned host request and
		 * the documented Type-2 NOP. Unknown registers and packet types stay hard
		 * barriers; an upper bound cannot license semantics it did not preserve. */
		bool purge_gui = false, flush7 = false, scale3d = false;
		bool dp_write_mask_all = false;
		bool setup_pm4 = false, fpu_setup = false, constant_color = false;
		bool sec_tex_inactive = false;
		if (type == 0u && payload == 1u &&
		    (header & 0x00008000u) == 0u) {
			uint32_t value = 0u;
			if (!pm4_read_word(
			        d, d->pm4_indoff + (cursor + 1u) * 4u, &value)) {
				d->pm4_gart_failures++;
				return;
			}
			const uint32_t reg = (header & 0x7ffu) * 4u;
			purge_gui = reg == ATI_RAGE128_PC_GUI_CTLSTAT &&
			    value == ATI_RAGE128_PC_PURGE_GUI;
			flush7 = reg == ATI_RAGE128_FLUSH_7 && value == 0u;
			scale3d = reg == ATI_RAGE128_SCALE_3D_CNTL &&
			    (value == ATI_RAGE128_SCALE_SRC_3D_SEL ||
			     value == (ATI_RAGE128_SCALE_SRC_3D_SEL |
			                  ATI_RAGE128_SCALE_TEX_MAP_AEN));
			setup_pm4 = reg == ATI_RAGE128_SETUP_CNTL_PM4 && value == 0u;
			dp_write_mask_all = reg == ATI_RAGE128_DP_WRITE_MSK &&
			    AtiRage128FullDestinationWriteMaskPacketCrossable(
			        payload, false, value);
			/* Only a repeated exact author preserves both adjacent draws. A first
			 * or changed setup must flush the older draw before state is updated. */
			fpu_setup = reg == ATI_RAGE128_PM4_VC_FPU_SETUP &&
			    AtiRage128FpuSetupStateSupported(value) &&
			    d->pm4_vc_fpu_setup_valid &&
			    value == d->pm4_vc_fpu_setup;
		}
		if (type == 0u && payload == 3u &&
		    (header & 0x00008000u) == 0u &&
		    (header & 0x7ffu) * 4u == ATI_RAGE128_CONSTANT_COLOR_C) {
			uint32_t color = 0u, reserved0 = 0u, reserved1 = 0u;
			if (!pm4_read_word(d, d->pm4_indoff + (cursor + 1u) * 4u,
			        &color) ||
			    !pm4_read_word(d, d->pm4_indoff + (cursor + 2u) * 4u,
			        &reserved0) ||
			    !pm4_read_word(d, d->pm4_indoff + (cursor + 3u) * 4u,
			        &reserved1)) {
				d->pm4_gart_failures++;
				return;
			}
			const bool tex_enabled =
			    (d->pm4_3d_context_valid & (1u << ATI_RAGE128_CTX_TEX_CNTL)) != 0u &&
			    (d->pm4_3d_context[ATI_RAGE128_CTX_TEX_CNTL] &
			     ATI_RAGE128_TEX_CNTL_TEXTURE_EN) != 0u;
			const uint32_t prim_tex_combine =
			    (d->pm4_3d_prim_tex_valid & (1u << 1)) != 0u
			        ? d->pm4_3d_prim_tex[1] : 0u;
			const bool constant_color_inert_or_same =
			    !tex_enabled ||
			    !AtiRage128CombineUsesConstantColor(prim_tex_combine) ||
			    (d->pm4_constant_color_valid && color == d->pm4_constant_color);
			constant_color = AtiRage128ConstantColorPacketCrossable(
			    payload, false, reserved0, reserved1) &&
			    constant_color_inert_or_same;
		}
		if (type == 0u && payload == 2u &&
		    (header & 0x00008000u) == 0u &&
		    (header & 0x7ffu) * 4u == ATI_RAGE128_SEC_TEX_CNTL_C) {
			uint32_t control = 0u, combine = 0u;
			if (!pm4_read_word(d, d->pm4_indoff + (cursor + 1u) * 4u,
			        &control) ||
			    !pm4_read_word(d, d->pm4_indoff + (cursor + 2u) * 4u,
			        &combine)) {
				d->pm4_gart_failures++;
				return;
			}
			sec_tex_inactive =
			    AtiRage128InactiveSecondaryTexturePacketCrossable(
			        payload, false, control, combine, d->pm4_mc_src1_cntl,
			        d->pm4_mc_src1_cntl_valid);
		}
		bool full_masks = false;
		if (type == 0u && payload == 2u &&
		    (header & 0x00008000u) == 0u &&
		    (header & 0x7ffu) * 4u == ATI_RAGE128_STEN_REF_MASK_C) {
			uint32_t stencil = 0u, plane = 0u;
			if (!pm4_read_word(d, d->pm4_indoff + (cursor + 1u) * 4u,
			        &stencil) ||
			    !pm4_read_word(d, d->pm4_indoff + (cursor + 2u) * 4u,
			        &plane)) {
				d->pm4_gart_failures++;
				return;
			}
			full_masks = stencil == ATI_RAGE128_STEN_DISABLED_MASK &&
			    plane == ATI_RAGE128_PLANE_3D_ALL;
		}
		/* PC_PURGE_GUI only drains/invalidates the card's pixel cache. The host
		 * renderer has no such guest-invisible cache: queued inputs are owned,
		 * draws encode in order, coherent VRAM commits after completion, and any
		 * retained texture is reauthenticated from guest bytes. Crossing this exact
		 * measured command therefore preserves its contract; no other CTLSTAT form
		 * inherits that permission. */
		/* FLUSH_7 blocks later FIFO writes until level-7 engines are idle. A
		 * compatible host batch fulfills that ordering inside one command: kernels
		 * execute sequentially, color/depth share ordered staging, resource aliases
		 * are rejected, and guest VRAM commits after completion. Admit only the exact
		 * measured zero write; other flush levels/forms remain unknown barriers. */
		/* SCALE_3D_CNTL is core render state, not merely an idle barrier. The
		 * exact measured values differ only in TEX_MAP_AEN; both are copied into
		 * every following CPU/host request, so crossing preserves chronology while
		 * still allowing each draw to apply its own texture-alpha rule. */
		/* The exact two-register mask tuple leaves every color bit writable and
		 * authors stencil parameters only. The admitted renderer lane separately
		 * requires stencil testing disabled in Z_STEN_CNTL_C, so these values cannot
		 * affect its draws. Keep all partial masks, stencil variants, ONE_REG_WR,
		 * and wider forms as barriers; otherwise ignored state could corrupt pixels. */
		/* DP_WRITE_MSK gates destination bits after the datapath. The exact
		 * all-ones value leaves every bit writable, so it is inert for both host
		 * renderers. Partial masks and alternate packet shapes remain barriers. */
		/* SETUP_CNTL_PM4 is vertex-controller output, not persistent application
		 * state: ATI documents PM4 sending it before TWICEAREA when setup changes.
		 * The following decoded primitive consequently regenerates the setup that
		 * its vertices consume. Cross only the measured ordinary zero write; a
		 * nonzero/wider/repeated-register form could carry guest-authored setup. */
		/* A repeated measured PM4_VC_FPU_SETUP value renders both windings as solid
		 * Gouraud-shaded 3D triangles. That is exactly the admitted CPU/Metal lane:
		 * neither rasterizer culls a winding and both interpolate all three vertex
		 * colors. Cross only when both old and new values are 0x415e; a first author
		 * and every other cull, shade, AA, subpixel, or FPU mode remain barriers. */
		/* CONSTANT_COLOR_C is live texture-combine state, so own every authored
		 * color rather than declaring zero special. SDK field decoding proves the
		 * two admitted combine words select only texture/interpolator factors; the
		 * color is consequently inert for this lane. Cross only the exact measured
		 * three-word form with both undocumented trailing words zero. */
		/* SEC_TEX_CNTL_C configures the second sampler but does not enable it.
		 * Cross only the exact measured tuple while MC_SRC1_CNTL proves that stage
		 * inactive; unknown or enabled state remains an ordered CPU fallback wall. */
		/* A paint packet is crossable only when its exact depth clear became an
		 * owned deferred record. EXECUTED has already forced the host callback to
		 * drain older work; REJECTED remains a barrier because broader PAINT_MULTI
		 * semantics are not implemented. */
		const bool deferred_depth_clear =
		    depth_clear_disposition == ATI_RAGE128_DEPTH_CLEAR_DEFERRED;
		const bool batch_crossable = type == 2u || purge_gui || flush7 || scale3d ||
		    dp_write_mask_all ||
		    full_masks || setup_pm4 || fpu_setup || constant_color ||
		    sec_tex_inactive || deferred_depth_clear ||
		    (type == 0u && pm4_type0_owned_3d_state(header, payload));
		if (purge_gui && batch_run.primitives != 0u)
			d->pm4_3d_batch_cross_purge_gui++;
		if (flush7 && batch_run.primitives != 0u)
			d->pm4_3d_batch_cross_flush7++;
		if (scale3d && batch_run.primitives != 0u)
			d->pm4_3d_batch_cross_scale3d++;
		if (dp_write_mask_all && batch_run.primitives != 0u)
			d->pm4_3d_batch_cross_dp_write_mask_all++;
		if (full_masks && batch_run.primitives != 0u)
			d->pm4_3d_batch_cross_full_masks++;
		if (setup_pm4 && batch_run.primitives != 0u)
			d->pm4_3d_batch_cross_setup_pm4++;
		if (fpu_setup && batch_run.primitives != 0u)
			d->pm4_3d_batch_cross_fpu_setup++;
		if (constant_color && batch_run.primitives != 0u)
			d->pm4_3d_batch_cross_constant_color++;
		if (sec_tex_inactive && batch_run.primitives != 0u)
			d->pm4_3d_batch_cross_sec_tex_inactive++;
		if (type != 3u || packet_opcode != 0x25u) {
			if (!batch_crossable && batch_run.primitives != 0u) {
				uint32_t first_value = 0u, second_value = 0u, last_value = 0u;
				if (payload != 0u &&
				    (!pm4_read_word(d, d->pm4_indoff + (cursor + 1u) * 4u,
				         &first_value) ||
				     (payload > 1u &&
				      !pm4_read_word(d, d->pm4_indoff + (cursor + 2u) * 4u,
				          &second_value)) ||
				     !pm4_read_word(d, d->pm4_indoff + (cursor + payload) * 4u,
				         &last_value))) {
					d->pm4_gart_failures++;
					return;
				}
				batch_run.close_packet(
				    type, header, payload, first_value, second_value, last_value);
			}
		}
		if (type == 0u) {
			const uint32_t base_reg = (header & 0x7ffu) * 4u;
			const bool one_reg_wr = (header & 0x00008000u) != 0u;
			const uint32_t end_reg =
			    one_reg_wr ? base_reg : base_reg + (payload - 1u) * 4u;
			/* PACKET0.ONE_REG_WR sends every payload dword to one register.
			 * State therefore keeps the last authored value, while chronology
			 * records every write. Treating it as an incrementing packet invents
			 * TEX4/TEX5 addresses that the guest never touched. */
			auto authors_reg = [base_reg, payload, one_reg_wr](uint32_t reg) {
				return one_reg_wr ? reg == base_reg
				                  : reg >= base_reg && reg - base_reg < payload * 4u;
			};
			auto final_word_index = [base_reg, payload, one_reg_wr](uint32_t reg) {
				return one_reg_wr ? payload : 1u + (reg - base_reg) / 4u;
			};
			if (end_reg >= ATI_RAGE128_PM4_VC_FPU_SETUP &&
			    base_reg <= ATI_RAGE128_CONSTANT_COLOR_C) {
				const uint32_t watched[8] = {
				    ATI_RAGE128_DEFAULT_OFFSET, ATI_RAGE128_DEFAULT_PITCH,
				    ATI_RAGE128_DP_DATATYPE, ATI_RAGE128_SCALE_3D_CNTL,
				    ATI_RAGE128_PM4_VC_FPU_SETUP, ATI_RAGE128_CONSTANT_COLOR_C,
				    ATI_RAGE128_MC_SRC1_CNTL, ATI_RAGE128_DEFAULT_SC_BOTTOM_RIGHT
				};
				for (unsigned i = 0; i < 8u; ++i) {
					/* With 2D execution armed, these defaults are applied by the
					 * sequential register writer below. A later scissor/pitch word
					 * must not affect an earlier draw trigger in this same packet. */
					if (d->pm4_2d_enabled &&
					    (watched[i] == ATI_RAGE128_DEFAULT_OFFSET ||
					     watched[i] == ATI_RAGE128_DEFAULT_PITCH ||
					     watched[i] == ATI_RAGE128_DEFAULT_SC_BOTTOM_RIGHT))
						continue;
					// Extra state reads belong only to the new execution lane. A
					// flag-off launch must not acquire a new fallible GART read.
					if (watched[i] == ATI_RAGE128_DEFAULT_SC_BOTTOM_RIGHT &&
					    d->mono_invert32 == NULL && !d->pm4_2d_enabled) continue;
					if (!authors_reg(watched[i]))
						continue;
					uint32_t authored = 0;
					const uint32_t word_index = final_word_index(watched[i]);
					if (!pm4_read_word(d,
					        d->pm4_indoff + (cursor + word_index) * 4u,
					        &authored)) {
						d->pm4_gart_failures++;
						return;
					}
					/* These defaults are state consumed by later packet SETTINGS.
					 * Remember only explicit Type-0 authors; in plain terms, a draw
					 * without its destination is not safe to interpret. */
					if (watched[i] == ATI_RAGE128_DEFAULT_OFFSET) {
						d->pm4_default_offset = authored;
						d->pm4_default_offset_valid = true;
					} else if (watched[i] == ATI_RAGE128_DEFAULT_PITCH) {
						d->pm4_default_pitch = authored;
						d->pm4_default_pitch_valid = true;
					} else if (watched[i] == ATI_RAGE128_DEFAULT_SC_BOTTOM_RIGHT) {
						d->pm4_default_sc_bottom_right = authored;
						d->pm4_default_sc_valid = true;
					} else if (watched[i] == ATI_RAGE128_DP_DATATYPE) {
						d->pm4_dp_datatype = authored;
						d->pm4_dp_datatype_valid = true;
						d->pm4_dp_datatype_provenance =
						    ATI_RAGE128_DP_DATATYPE_TYPE0;
					} else if (watched[i] == ATI_RAGE128_SCALE_3D_CNTL) {
						d->pm4_scale_3d_cntl = authored;
						d->pm4_scale_3d_cntl_valid = true;
					} else if (watched[i] == ATI_RAGE128_PM4_VC_FPU_SETUP) {
						d->pm4_vc_fpu_setup = authored;
						d->pm4_vc_fpu_setup_valid = true;
					} else if (watched[i] == ATI_RAGE128_CONSTANT_COLOR_C) {
						d->pm4_constant_color = authored;
						d->pm4_constant_color_valid = true;
					} else {
						d->pm4_mc_src1_cntl = authored;
						d->pm4_mc_src1_cntl_valid = true;
					}
				}
			}
			/* Sequential FOG_TABLE_INDEX / FOG_TABLE_DATA handling supports both
			 * paired writes and ONE_REG_WR bulk LUT uploads. */
			if (one_reg_wr
			        ? (base_reg == ATI_RAGE128_FOG_TABLE_INDEX ||
			           base_reg == ATI_RAGE128_FOG_TABLE_DATA)
			        : (end_reg >= ATI_RAGE128_FOG_TABLE_INDEX &&
			           base_reg <= ATI_RAGE128_FOG_TABLE_DATA)) {
				for (uint32_t k = 0u; k < payload; ++k) {
					const uint32_t reg = one_reg_wr ? base_reg
					                                : base_reg + k * 4u;
					if (reg != ATI_RAGE128_FOG_TABLE_INDEX &&
					    reg != ATI_RAGE128_FOG_TABLE_DATA)
						continue;
					uint32_t fog_val = 0u;
					if (!pm4_read_word(d,
					        d->pm4_indoff + (cursor + 1u + k) * 4u,
					        &fog_val)) {
						d->pm4_gart_failures++;
						return;
					}
					pm4_write_fog_table_reg(d, reg, fog_val);
				}
			}
			/* #2660 census of Type-0 authored 2D-block registers. */
			if (d->pm4_2d_enabled) {
				d->pm4_2d_reject_cursor = cursor;
				/* In packet order: a DST_HEIGHT_WIDTH trigger must see exactly the
				 * operands written before it in the same packet. */
				if (end_reg >= 0x1400u && base_reg < 0x1800u) {
					for (uint32_t k = 0; k < payload; ++k) {
						const uint32_t reg = one_reg_wr ? base_reg : base_reg + k * 4u;
						if (reg < 0x1400u || reg >= 0x1800u)
							continue;
						uint32_t value = 0u;
						if (!pm4_read_word(d, d->pm4_indoff + (cursor + 1u + k) * 4u, &value)) {
							d->pm4_gart_failures++;
							return;
						}
						r2d_type0_write(d, reg, value, payload + 1u);
						uint32_t slot = 0;
						while (slot < d->pm4_type0_2d_used && d->pm4_type0_2d_reg[slot] != reg)
							++slot;
						if (slot == d->pm4_type0_2d_used) {
							if (d->pm4_type0_2d_used >= 32u) {
								d->pm4_type0_2d_dropped++;
								continue;
							}
							d->pm4_type0_2d_reg[d->pm4_type0_2d_used++] = (uint16_t)reg;
						}
						d->pm4_type0_2d_last[slot] = value;
						d->pm4_type0_2d_count[slot]++;
					}
				}
			}
			/* All three 3D context/texture blocks lie in [0x1c80, 0x1d30]; skip all
			 * 39+ register probes in one range check for 2D Type-0 packets. */
			const uint32_t k3dCtxLast =
			    ATI_RAGE128_DST_PITCH_OFFSET_C +
			    (ATI_RAGE128_3D_CONTEXT_DWORDS - 1u) * 4u;
			const uint32_t k3dPrimLast =
			    ATI_RAGE128_PRIM_TEX_CNTL_C +
			    (ATI_RAGE128_PRIM_TEX_DWORDS - 1u) * 4u;
			const uint32_t k3dSecLast =
			    ATI_RAGE128_SEC_TEX_CNTL_C +
			    (ATI_RAGE128_SEC_TEX_DWORDS - 1u) * 4u;
			if (end_reg >= ATI_RAGE128_DST_PITCH_OFFSET_C &&
			    base_reg <= k3dSecLast) {
				/* The manual and Linux r128 ABI define 12 consecutive context
				 * registers beginning at DST_PITCH_OFFSET_C. Retain only authored
				 * members so later triangles can be interpreted without filling state
				 * gaps; plainly, remember the canvas and drawing rules the guest set. */
				if (end_reg >= ATI_RAGE128_DST_PITCH_OFFSET_C &&
				    base_reg <= k3dCtxLast) {
					for (unsigned i = 0; i < ATI_RAGE128_3D_CONTEXT_DWORDS; ++i) {
						const uint32_t reg =
						    ATI_RAGE128_DST_PITCH_OFFSET_C + i * 4u;
						if (!authors_reg(reg))
							continue;
						uint32_t authored = 0;
						const uint32_t word_index = final_word_index(reg);
						if (!pm4_read_word(d,
						        d->pm4_indoff + (cursor + word_index) * 4u,
						        &authored)) {
							d->pm4_gart_failures++;
							return;
						}
						d->pm4_3d_context[i] = authored;
						d->pm4_3d_context_valid |= (uint16_t)(1u << i);
					}
				}
				/* The Linux r128 state emitter corroborates the manual's consecutive
				 * primary/secondary texture blocks. Preserve partial Type-0 updates:
				 * plainly, games can change one texture rule without resending the rest. */
				if (end_reg >= ATI_RAGE128_PRIM_TEX_CNTL_C &&
				    base_reg <= k3dPrimLast) {
					for (unsigned i = 0; i < ATI_RAGE128_PRIM_TEX_DWORDS; ++i) {
						const uint32_t reg = ATI_RAGE128_PRIM_TEX_CNTL_C + i * 4u;
						if (!authors_reg(reg))
							continue;
						if (!pm4_read_word(d,
						        d->pm4_indoff +
						            (cursor + final_word_index(reg)) * 4u,
						        &d->pm4_3d_prim_tex[i])) {
							d->pm4_gart_failures++;
							return;
						}
						d->pm4_3d_prim_tex_valid |= (uint16_t)(1u << i);
						d->pm4_3d_prim_tex_seq[i] = packet_seq;
					}
					if (authors_reg(ATI_RAGE128_PRIM_TEX_CNTL_C + 2u * 4u) ||
					    authors_reg(ATI_RAGE128_PRIM_TEX_CNTL_C + 3u * 4u) ||
					    authors_reg(ATI_RAGE128_PRIM_TEX_CNTL_C + 13u * 4u)) {
						d->pm4_reject_tex_last_state_seq = packet_seq;
						AtiRage128ProbeObserveRejectedTexJoin(d, packet_seq, 0u);
					}
				}
				if (end_reg >= ATI_RAGE128_SEC_TEX_CNTL_C &&
				    base_reg <= k3dSecLast) {
					for (unsigned i = 0; i < ATI_RAGE128_SEC_TEX_DWORDS; ++i) {
						const uint32_t reg = ATI_RAGE128_SEC_TEX_CNTL_C + i * 4u;
						if (!authors_reg(reg))
							continue;
						if (!pm4_read_word(d,
						        d->pm4_indoff +
						            (cursor + final_word_index(reg)) * 4u,
						        &d->pm4_3d_sec_tex[i])) {
							d->pm4_gart_failures++;
							return;
						}
						d->pm4_3d_sec_tex_valid |= (uint16_t)(1u << i);
					}
				}
			}
			if (d->pm4_lower_hostdata_pending) {
				for (uint32_t payload_index = 0u; payload_index < payload;
				     ++payload_index) {
					const uint32_t reg = one_reg_wr ? base_reg
					    : base_reg + payload_index * 4u;
					const uint32_t tex0 = ATI_RAGE128_PRIM_TEX_CNTL_C + 3u * 4u;
					if (reg < tex0 || reg > tex0 + 10u * 4u ||
					    ((reg - tex0) & 3u) != 0u)
						continue;
					uint32_t value = 0u;
					if (!pm4_read_word(d,
					        d->pm4_indoff +
					            (cursor + 1u + payload_index) * 4u,
					        &value)) {
						d->pm4_gart_failures++;
						return;
					}
					const uint64_t ordinal = d->pm4_lower_tex_write_total++;
					const unsigned write_slot = (unsigned)(ordinal %
					    ATI_RAGE128_LOWER_TEX_WRITE_SLOTS);
					if (ordinal >= ATI_RAGE128_LOWER_TEX_WRITE_SLOTS)
						d->pm4_lower_tex_write_overwritten++;
					AtiRage128LowerTexWrite &write =
					    d->pm4_lower_tex_writes[write_slot];
					write.upload_seq = d->pm4_lower_hostdata_ring[
					    d->pm4_lower_hostdata_pending_family]
					    [d->pm4_lower_hostdata_pending_slot].seq;
					write.write_seq = packet_seq;
					write.type0_header = header;
					write.base_reg = base_reg;
					write.payload_count = payload;
					write.payload_index = payload_index;
					write.reg = reg;
					write.value = value;
					write.family = d->pm4_lower_hostdata_pending_family;
					write.tex_index = (uint8_t)((reg - tex0) / 4u);
					d->pm4_lower_hostdata_ring[
					    d->pm4_lower_hostdata_pending_family]
					    [d->pm4_lower_hostdata_pending_slot].tex_writes++;
				}
			}
		}
		if (type == 3u) {
			const uint32_t opcode = packet_opcode;
			/* Opcode 25 is a texture-state boundary even when no lower-mip
			 * candidate is armed. Keep this outside the lower observer's gate so
			 * an incomplete large body cannot survive the authentic first draw. */
			if (opcode == 0x25u)
				pm4_lower_hostdata_observe_primitive(d, packet_seq);
			if (opcode == 0x25u && d->pm4_lower_hostdata_pending) {
				AtiRage128LowerHostdataPacket &pending =
				    d->pm4_lower_hostdata_ring[d->pm4_lower_hostdata_pending_family]
				        [d->pm4_lower_hostdata_pending_slot];
				const unsigned disposition = pending.tex_writes != 0u
				    ? ATI_RAGE128_LOWER_DISP_PRIMITIVE_WITH_TEX
				    : ATI_RAGE128_LOWER_DISP_PRIMITIVE_NO_TEX;
				pm4_lower_hostdata_close(d,
				    (AtiRage128LowerHostdataDisposition)disposition);
			}
			if (opcode == 0x25u)
				pm4_observe_c208_draw(d, packet_seq);
			if (opcode == 0x25u &&
			    d->pm4_reject_tex_last_primitive_state !=
			        d->pm4_reject_tex_last_state_seq) {
				AtiRage128ProbeObserveRejectedTexJoin(d, packet_seq, 1u);
				d->pm4_reject_tex_last_primitive_state =
				    d->pm4_reject_tex_last_state_seq;
			}
			if (d->pm4_texture_pair_armed && opcode == 0x25u)
				pm4_pair_texture_upload(d, packet_seq);
			d->pm4_type3_opcodes[opcode]++;
			const int slot = pm4_sample_slot(opcode);
			if (slot >= 0 &&
			    (d->pm4_sample_len[slot] == 0u || d->access_ring_enabled)) {
				const uint32_t sample_words = packet_words <
				        ATI_RAGE128_PM4_SAMPLE_WORDS
				    ? packet_words : ATI_RAGE128_PM4_SAMPLE_WORDS;
				d->pm4_sample_opcode[slot] = (uint8_t)opcode;
				d->pm4_sample_len[slot] = (uint8_t)sample_words;
				d->pm4_sample_default_offset[slot] = d->pm4_default_offset;
				d->pm4_sample_default_pitch[slot] = d->pm4_default_pitch;
				/* Retain the first concrete prefix per reached opcode in steady
				 * state (avoiding up to 12 redundant GART reads on every Type-3
				 * packet); refresh with the newest prefix when diagnostic
				 * access-ring tracing is armed. */
				for (uint32_t i = 0; i < sample_words; ++i) {
					if (!pm4_read_word(d,
					        d->pm4_indoff + (cursor + i) * 4u,
					        &d->pm4_sample[slot][i])) {
						d->pm4_gart_failures++;
						return;
					}
				}
			}
			if (opcode == 0x25u) {
				d->pm4_type3_3d_prim++;
				const bool prim_tex_base_ready =
				    (d->pm4_3d_prim_tex_valid & 0x000fu) == 0x000fu;
				/* Keep the last-known upload context "sticky" until a real
				 * 3D primitive consumes it, then clear regardless of whether
				 * the draw has complete texture base state. */
				if (d->pm4_3d_tex_upload_near_base_pending && prim_tex_base_ready)
					d->pm4_3d_tex_upload_near_base_draws++;
				d->pm4_3d_tex_upload_near_base_pending = false;
				if ((d->pm4_3d_prim_tex_valid & 0x000fu) == 0x000fu)
					d->pm4_3d_prim_tex_base_draws++;
				if ((d->pm4_3d_prim_tex_valid & 0x000fu) == 0x000fu) {
					if (pm4_is_prim_tex_enabled(d))
						d->pm4_3d_prim_tex_base_draws_active++;
					else
						d->pm4_3d_prim_tex_base_draws_inactive++;
				}
				if ((d->pm4_3d_sec_tex_valid & 0x0007u) == 0x0007u) {
					d->pm4_3d_sec_tex_base_draws++;
					if (!d->pm4_mc_src1_cntl_valid)
						d->pm4_3d_sec_tex_base_draws_unknown++;
					else if (AtiRage128SecondaryTextureEnabled(
					             d->pm4_mc_src1_cntl))
						d->pm4_3d_sec_tex_base_draws_active++;
					else
						d->pm4_3d_sec_tex_base_draws_inactive++;
				}
				if ((d->pm4_3d_prim_tex_valid & 1u) != 0u) {
					const uint32_t cntl = d->pm4_3d_prim_tex[0];
					d->pm4_3d_tex_fmt[(cntl >> 16u) & 0x0fu]++;
				}
				if ((d->pm4_3d_prim_tex_valid & 4u) != 0u) {
					const uint32_t sz = d->pm4_3d_prim_tex[2];
					d->pm4_3d_tex_u[(sz >> 4u) & 0x0fu]++;
					d->pm4_3d_tex_v[(sz >> 8u) & 0x0fu]++;
				}
				const uint64_t accepted_before = d->pm4_3d_prim_accepted;
				if (!pm4_execute_3d_prim(d, cursor, packet_words,
				        scan_words - cursor, packet_seq))
					return;
				if (d->pm4_3d_prim_accepted == accepted_before + 1u) {
					adjacent_run.primitives++;
					batch_run.accept();
				} else {
					adjacent_run.close(ATI_RAGE128_PRIM_FLUSH_REJECT);
					batch_run.close(ATI_RAGE128_PRIM_FLUSH_REJECT);
				}
				uint32_t format = 0, control = 0;
				if (packet_words < 3u ||
				    !pm4_read_word(d,
				        d->pm4_indoff + (cursor + 1u) * 4u, &format) ||
				    !pm4_read_word(d,
				        d->pm4_indoff + (cursor + 2u) * 4u, &control)) {
					d->pm4_gart_failures++;
					return;
				}
				/* A fixed table classifies the small measured shape family without an
				 * unbounded log. Plainly, keep counts for real shapes and say when more
				 * existed instead of hiding them. */
				bool shape_recorded = false;
				for (unsigned i = 0; i < ATI_RAGE128_PM4_TRI_SHAPE_SLOTS; ++i) {
					if (d->pm4_3d_shape_count[i] != 0 &&
					    (d->pm4_3d_shape_words[i] != packet_words ||
					     d->pm4_3d_shape_format[i] != format ||
					     d->pm4_3d_shape_control[i] != control))
						continue;
					d->pm4_3d_shape_words[i] = packet_words;
					d->pm4_3d_shape_format[i] = format;
					d->pm4_3d_shape_control[i] = control;
					d->pm4_3d_shape_count[i]++;
					shape_recorded = true;
					break;
				}
				if (!shape_recorded)
					d->pm4_3d_shape_dropped++;
				/* SDK F.24 makes vertex size a function of VC_FORMAT. These two
				 * measured layouts are three ring-walk triangle-list vertices:
				 * x/y/z/RHW/alpha/S/T, optionally with float B/G/R. Plainly, count
				 * only packet shapes whose vertex boundaries we can actually name. */
				if (packet_words == 24u &&
				    format == ATI_RAGE128_681_VC_FORMAT_ALPHA_ST &&
				    control == ATI_RAGE128_681_VC_CNTL_TRI_LIST3_RING)
					d->pm4_3d_tri_alpha_st++;
				else if (packet_words == 33u &&
				         format == ATI_RAGE128_681_VC_FORMAT_BGR_ALPHA_ST &&
				         control == ATI_RAGE128_681_VC_CNTL_TRI_LIST3_RING)
					d->pm4_3d_tri_bgr_alpha_st++;
				else
					d->pm4_3d_tri_other++;
			} else if (opcode == 0x9au) {
				d->pm4_type3_other++;
			} else if (opcode == 0x94u)
				d->pm4_type3_hostdata_blt++;
			else
				d->pm4_type3_other++;
			d->pm4_2d_reject_cursor = cursor;
			/* These Type-3 packets start with SETTINGS.GUI_CONTROL, whose
			 * write-time resets must also clear a preceding Type-0 selection
			 * mask. Otherwise the next ordinary fill inherits that mask. */
			bool have_gui = false;
			uint32_t prefetched_gui = 0u;
			if (d->pm4_2d_general && packet_words >= 2u &&
			    (opcode == 0x91u || opcode == 0x92u || opcode == 0x94u ||
			     opcode == 0x96u || opcode == 0x9au || opcode == 0x9bu ||
			     opcode == 0x9cu)) {
				if (opcode == 0x9au && (paint_multi.raw_valid & 1u) != 0u) {
					prefetched_gui = paint_multi.gui;
					have_gui = true;
				} else {
					if (!pm4_read_word(d, d->pm4_indoff + (cursor + 1u) * 4u,
					                   &prefetched_gui)) {
						d->pm4_gart_failures++;
						return;
					}
					have_gui = true;
				}
				r2d_gui_write(d, prefetched_gui);
			}
			/* #2660: name the 2D opcodes this model never executes, so a
			 * missing draw is attributable without the trace ring. */
			if (opcode == 0x92u && d->pm4_2d_enabled && d->pm4_2d_general) {
				/* #2660 BITBLT. Only the measured settings form: GUI with
				 * flags 0 and no brush (so no pitch/offset, clip or brush
				 * words), then SRC_X_Y, DST_X_Y, DST_WIDTH_HEIGHT. Any other
				 * length is a named layout reject, never a guess at which
				 * optional words are present. DP_CNTL comes from Type-0. */
				uint32_t w[4] = {};
				bool read_ok = packet_words == 5u;
				uint32_t start_i = 0u;
				if (read_ok && have_gui) {
					w[0] = prefetched_gui;
					start_i = 1u;
				}
				for (uint32_t i = start_i; read_ok && i < 4u; ++i)
					read_ok = pm4_read_word(d, d->pm4_indoff + (cursor + 1u + i) * 4u, &w[i]);
				uint32_t pitch = 0u;
				int reason = ATI_RAGE128_2D_REJECT_LAYOUT;
				if (read_ok && ati_r128_gui_brush(w[0]) == ATI_R128_GUI_BRUSH_NONE) {
					/* The stock Ps driver's #2690 window-move packets use
					 * X-high/Y-low and width-high/height-low tuples, as in
					 * SDG 6.3/F.18 packet geometry. Type-0 instead uses the
					 * Y_X/HEIGHT_WIDTH register aliases. Convert at this boundary:
					 * otherwise a wide window becomes a tall copy into the
					 * Control Strip. This changes no Type-0 interpretation or
					 * compare/mask/optional-settings admission. */
					const uint32_t src_y_x = (w[1] << 16u) | (w[1] >> 16u);
					const uint32_t dst_y_x = (w[2] << 16u) | (w[2] >> 16u);
					const uint32_t height_width = (w[3] << 16u) | (w[3] >> 16u);
					reason = r2d_execute_rect(d, w[0], dst_y_x, src_y_x,
					                          true, height_width, &pitch);
				}
				else if (read_ok)
					reason = ATI_RAGE128_2D_REJECT_GUI;
				/* Keep accepted copies observable too: a valid packet with
				 * transposed geometry can damage pixels without a reject. The
				 * explicit diagnostic flag and per-generation 64-copy bound keep
				 * this off the ordinary drawing path's output. */
				static const bool trace_bitblt = []() {
					const char *e = getenv("NS_M18_ATI_PM4_TRACE");
					return e && e[0] && e[0] != '0';
				}();
				if (trace_bitblt && d->pm4_2d_blit_accepted +
				    d->pm4_2d_blit_rejected < 64u)
					fprintf(stderr, "[ATI-BITBLT] launch=%llu cursor=%u words=%u "
					        "raw=%08x/%08x/%08x/%08x cntl=%08x "
					        "base=%08x pitch=%u reason=%d\n",
					        (unsigned long long)d->pm4_launches, cursor,
					        packet_words, w[0], w[1], w[2], w[3],
					        d->r2d_dp_cntl, d->pm4_default_offset, pitch, reason);
				if (reason < 0) {
					d->pm4_2d_blit_accepted++;
				} else {
					d->pm4_2d_blit_rejected++;
					pm4_note_2d_reject(d, 0x92u, (uint8_t)reason, w[0], pitch,
					                   packet_words);
				}
			} else if (opcode == 0x9cu && d->pm4_2d_enabled && d->pm4_2d_general) {
				if (!pm4_execute_2d_trans_copy(d, cursor, packet_words,
				        have_gui, prefetched_gui))
					return;
			} else if (opcode == 0x96u && d->pm4_2d_enabled &&
			           d->pm4_2d_general && have_gui) {
				if (!pm4_execute_2d_scale(d, cursor, packet_words, prefetched_gui))
					return;
			} else if (d->pm4_2d_enabled &&
			    (opcode == 0x92u || opcode == 0x93u || opcode == 0x95u ||
			     opcode == 0x96u || opcode == 0x98u || opcode == 0x9cu)) {
				uint32_t gui = 0u;
				if (have_gui)
					gui = prefetched_gui;
				else if (packet_words >= 2u)
					(void)pm4_read_word(d, d->pm4_indoff + (cursor + 1u) * 4u, &gui);
				pm4_note_2d_reject(d, (uint8_t)opcode,
				    ATI_RAGE128_2D_REJECT_UNIMPLEMENTED, gui,
				    d->pm4_default_pitch_valid ? d->pm4_default_pitch * 8u : 0u,
				    packet_words);
			}
			if (opcode == 0x91u &&
			    !pm4_execute_2d_paint(
			        d, cursor, packet_words, packet_seq, header,
			        have_gui, prefetched_gui))
				return;
			/* #2660: a PAINT_MULTI the depth-clear path did not take is 2D. */
			if (opcode == 0x9au && d->pm4_2d_enabled && d->pm4_2d_general &&
			    depth_clear_disposition == ATI_RAGE128_DEPTH_CLEAR_REJECTED &&
			    !pm4_execute_2d_paint_multi(d, cursor, packet_words,
			        have_gui, prefetched_gui, &paint_multi))
				return;
			if (opcode == 0x9bu &&
			    !pm4_execute_2d_copy(d, cursor, packet_words, packet_seq,
			        have_gui, prefetched_gui))
				return;
			if (opcode == 0x94u &&
			    !pm4_execute_2d_hostdata(d, cursor, packet_words, packet_seq))
				return;
		}
		/* Count only complete intervening packets, saturating the sample fields so
		 * malformed or hostile streams cannot wrap diagnostic distance into a
		 * plausible small value. The upload packet itself and consuming primitive
		 * are endpoints, not elapsed work. */
		if (d->pm4_texture_pair_armed &&
		    d->pm4_texture_pending.upload_seq != packet_seq) {
			if (d->pm4_texture_pending.packets_elapsed != UINT32_MAX)
				d->pm4_texture_pending.packets_elapsed++;
			if (UINT32_MAX - d->pm4_texture_pending.words_elapsed < packet_words)
				d->pm4_texture_pending.words_elapsed = UINT32_MAX;
			else
				d->pm4_texture_pending.words_elapsed += packet_words;
		}
		if (d->pm4_lower_hostdata_pending) {
			AtiRage128LowerHostdataPacket &pending =
			    d->pm4_lower_hostdata_ring[
			        d->pm4_lower_hostdata_pending_family]
			        [d->pm4_lower_hostdata_pending_slot];
			if (pending.seq != packet_seq && pending.packets_elapsed != UINT32_MAX)
				pending.packets_elapsed++;
			if (pending.packets_elapsed >= ATI_RAGE128_LOWER_TEX_TIMEOUT_PACKETS) {
				pm4_lower_hostdata_close(d, ATI_RAGE128_LOWER_DISP_TIMEOUT);
			}
		}
		d->pm4_words_scanned++;
		cursor += packet_words;
	}
	lower_scan_guard.complete = true;
}

static void pm4_fifo_word(AtiRage128ProbeDevice *d, uint32_t word)
{
	if (!d->pm4_trace_enabled)
		return;
	if (d->pm4_fifo_words_left == 0) {
		const uint32_t type = word >> 30;
		d->pm4_fifo_type0 = type == 0u;
		d->pm4_fifo_one_reg_wr = (word & 0x00008000u) != 0u;
		d->pm4_fifo_reg = (word & 0x7ffu) * 4u;
		d->pm4_fifo_reg_index = 0;
		if (type == 0u || type == 3u)
			d->pm4_fifo_words_left = ((word >> 16) & 0x3fffu) + 1u;
		else if (type == 1u)
			d->pm4_fifo_words_left = 2u;
		return;
	}
	if (d->pm4_fifo_type0) {
		/* ATI SDG F.3, Table 4-4: ONE_REG_WR holds BASE_INDEX fixed for
		 * every payload dword. Otherwise a repeated INDOFF write spills
		 * into INDSIZE and launches work the guest never submitted. This
		 * only selects destinations for the existing modeled registers;
		 * it does not authorize arbitrary FIFO register execution. */
		const uint32_t reg = d->pm4_fifo_reg +
		    (d->pm4_fifo_one_reg_wr ? 0u : d->pm4_fifo_reg_index * 4u);
		if (reg == ATI_RAGE128_PM4_IW_INDOFF)
			d->pm4_indoff = word;
		if (reg == ATI_RAGE128_PM4_IW_INDSIZE) {
			d->pm4_indsize = word;
			pm4_observe_indirect(d);
		}
	}
	d->pm4_fifo_reg_index++;
	d->pm4_fifo_words_left--;
}

/* RRG-G04500-C pp. 3-110--3-112 leaves MEM_CNTL bit 2 reserved while the
 * other low-byte fields are writable. Preserve the established census-one
 * result for that bit instead of turning a guest write into invented reserved
 * readback semantics. */
static const uint8_t kMemCntlLowWritableMask = 0xfbu;
static const uint8_t kMemCntlLowReservedCensus = 0x04u;

static void xclk_write_bus_value(AtiRage128ProbeDevice *d,
                                 uint32_t data_lane, unsigned size,
                                 uint32_t bus_value)
{
	for (unsigned i = 0; i < size; ++i) {
		const unsigned lane = data_lane + i;
		/* The manual defines fields only in logical bits 15:0. A spanning
		 * transfer may still author lanes 0/1, but upper bytes must not gain
		 * validity merely because they were present on the bus. */
		if (lane >= 2u)
			continue;
		const unsigned bus_shift = (size - 1u - i) * 8u;
		const uint16_t byte = (uint16_t)((bus_value >> bus_shift) & 0xffu);
		const uint16_t mask = (uint16_t)(0xffu << (lane * 8u));
		d->xclk_cntl = (uint16_t)((d->xclk_cntl & ~mask) |
		                            (uint16_t)(byte << (lane * 8u)));
		d->xclk_cntl_valid_lanes |= (uint8_t)(1u << lane);
	}
}

uint64_t AtiRage128ProbeRead(void *opaque, uint32_t addr, unsigned size)
{
	AtiRage128ProbeDevice *d = (AtiRage128ProbeDevice *)opaque;
	uint32_t index;
	if (!valid_access(d, addr, size, &index))
		return 0xffffffffu;

	d->reads++;
	d->read_count[index]++;
	/* All-ones remains the explicit initial/unmodeled census value, not generic
	 * register-file readback. Only the separately sourced fields below gain
	 * semantics; echoing other guest writes could fabricate ready/status bits
	 * and make a diagnostic aperture look like working hardware. */
	const uint32_t offset = addr - d->base;
	/* Steady-state 32-bit status-poll fast path: PM4_STAT (0x07b8) and
	 * GUI_STAT (0x1740) are the dominant BAR2 MMIO reads and unconditionally
	 * return fixed little-endian idle snapshots (never affected by
	 * NS_M18_ATI_CENSUS_ZERO or R100 identity). Preserve counts and access
	 * recording identically while bypassing the cold register ladder. */
	if (__builtin_expect(size == 4 &&
	                     (offset == ATI_RAGE128_PM4_STAT ||
	                      offset == ATI_RAGE128_GUI_STAT), 1)) {
		const uint32_t value = (offset == ATI_RAGE128_PM4_STAT)
		    ? __builtin_bswap32(ATI_RAGE128_PM4_STAT_IDLE)
		    : __builtin_bswap32(ATI_RAGE128_GUI_STAT_IDLE);
		if (__builtin_expect(d->trace_count < ATI_RAGE128_TRACE_CAP ||
		                     d->access_ring_enabled, 0))
			record_access(d, addr, size, false, value);
		else
			d->trace_dropped++;
		return value;
	}
	/* #681 RESEARCH FLAG, default OFF: NS_M18_ATI_CENSUS_ZERO=1 makes unmodelled
	 * reads return 0 instead of all-ones.
	 *
	 * The all-ones default is deliberate and documented above -- it avoids
	 * fabricating ready/status bits. But the ATI ISR archives reads of 0x0908/
	 * 0x090c/0x0c4c/0x0c50 and tests them against 0x01FF01FF / 0xF0 / 0x3F, and
	 * all-ones makes every one of those tests PASS. So the census default may be
	 * manufacturing a match the real hardware would not produce. This flag tests
	 * exactly that, and it is a research A/B: all-ones stays the default because
	 * zero fabricates just as confidently in the other direction. */
	static int census_zero = -1;
	if (census_zero < 0) {
		const char *e = getenv("NS_M18_ATI_CENSUS_ZERO");
		census_zero = (e && *e && strcmp(e, "0") != 0) ? 1 : 0;
	}
	uint32_t value = census_zero
	    ? 0u
	    : (size == 1 ? 0xffu : (size == 2 ? 0xffffu : 0xffffffffu));
	/* DP_DATATYPE is documented 32-bit RW state with reset zero. Keep this exact
	 * access narrower than neighboring census space; it is the first-RMW fix,
	 * not permission to invent partial-lane behavior elsewhere. */
	if (offset == ATI_RAGE128_DP_DATATYPE && size == 4)
		value = little_endian_reg_read(d->pm4_dp_datatype, 0, size);
	if (offset == ATI_RAGE128_MC_SRC1_CNTL && size == 4)
		value = little_endian_reg_read(d->pm4_mc_src1_cntl, 0, size);
	/*
	 * #681 FIX: CAP0 / CAP1 / VIPH second-level interrupt status read ZERO.
	 *
	 * RRG-G04500-C places 0x0900-0x09FF in the video-capture block and
	 * 0x0C00-0x0C5F in the VIPH (VIP host port) block. The manual omits these
	 * four offsets specifically, but GEN_INT_STATUS (0x0044) names their
	 * first-level summaries -- bit 8 CAP0_INT_ACTIVE, bit 9 CAP1_INT_ACTIVE,
	 * bit 24 VIPH_INT -- and all three are READ-ONLY with NO acknowledge bit,
	 * unlike CRTC_VBLANK/VLINE/VSYNC/SNAPSHOT (bits 0-3), which have paired _AK
	 * write-1-to-clear bits at 16-19. Those sources clear only at their
	 * second-level register, which is what these four are.
	 *
	 * Under the all-ones census they read "everything pending". The Apple
	 * ATY,Rage128Pk ISR archives them, matches a dispatch-table entry for a
	 * capture/VIP source, and branches PAST its own acknowledge (measured: the
	 * ack path at handler+0x324 never ran across ~252,000 invocations, and ran
	 * immediately once these read zero). Since those sources cannot be cleared
	 * from GEN_INT_STATUS at all, the level line then never lowers: 252,300
	 * IACK/EOI cycles and a dead boot.
	 *
	 * We model no capture port and no VIP peripheral, so "nothing pending" is
	 * the TRUTHFUL value -- this is more faithful than the census default, not
	 * less. NS_M18_ATI_CAP_VIP_ONES=1 restores the old behaviour for A/B.
	 */
	/*
	 * #681 Round 81 EXPERIMENT, default OFF: NS_M18_ATI_CRTC_LATCH=1 makes
	 * CRTC_GEN_CNTL (0x0050) read back what the guest last wrote instead of the
	 * all-ones census.
	 *
	 * MEASURED: the guest writes `value=ffffffff` to 0x0050 -- the signature of a
	 * read-modify-write whose READ returned all-ones. CRTC_GEN_CNTL is a pure
	 * CONTROL register (CRTC_CUR_EN bit 16, CRTC_DISPLAY_DIS bit 10, ...), so a
	 * latch is the faithful model; all-ones tells the driver every control bit is
	 * already set, including the cursor enable it is trying to set.
	 *
	 * This register is documented RW state, unlike the surrounding census-only
	 * space. Waiting for a write before enabling readback merely preserves the
	 * poisoned first RMW that the reset value is meant to prevent.
	 */
	if (offset >= 0x0050u && offset + size <= 0x0054u) {
		value = little_endian_reg_read(d->crtc_gen_cntl_latch,
		                               offset - 0x0050u, size);
	}
	if (offset == 0x0908u || offset == 0x090cu ||
	    offset == 0x0c4cu || offset == 0x0c50u) {
		static int cap_vip_ones = -1;
		if (cap_vip_ones < 0) {
			const char *e = getenv("NS_M18_ATI_CAP_VIP_ONES");
			cap_vip_ones = (e && *e && strcmp(e, "0") != 0) ? 1 : 0;
		}
		if (!cap_vip_ones)
			value = 0u;
	}
	/* The manual licenses persistence only for MEM_CNTL's writable low-byte
	 * fields. Do not invent a reset value: before the first guest write this
	 * remains the ordinary all-ones census. Reserved bit 2 stays census-one;
	 * wider and status lanes stay unmodeled. */
	if (d->mem_cntl_low_byte_valid &&
	    offset == 0x0140u && size == 1)
		value = d->mem_cntl_low_byte_value;
	/* CONFIG_APER_0_BASE and CONFIG_APER_1_BASE name the two VRAM views that
	 * the coherent resource graph maps. Physical 0x00000082 becomes logical
	 * 0x82000000 through the measured Apple dword helper.
	 *
	 * APER_0 must not fall through to census all-ones (#275). ATI's QuickTime
	 * YUV codec adds a VRAM offset to it without checking, so 0xffffffff +
	 * 0x00338000 wrapped to guest address 0x00337fff and iMovie 2's opening
	 * clip overwrote the system heap. Dword access only, like APER_1; this does
	 * not model CONFIG_MEMSIZE or CONFIG_APER_SIZE on Rage 128. */
	if (d->coherent_apertures && offset == 0x0100u && size == 4)
		value = little_endian_reg_read(PCI_ATI_DISPLAY_BAR0_BASE, 0, size);
	if (d->coherent_apertures && offset == 0x0104u && size == 4)
		value = little_endian_reg_read(
		    d->r100_identity ? PCI_ATI_R100_APER1_BASE
		                     : PCI_ATI_DISPLAY_APER1_BASE, 0, size);
	/* X.Org's frozen R100 path consumes these registers and APER_0 as firmware/PCI
	 * resource inputs before it derives MC_FB_LOCATION. For the experimental
	 * R100 identity, report the measured QD aperture geometry and this Apple
	 * board's 32 MiB installed VRAM in
	 * physical PCI lane order. These are emulator-topology values, not claims
	 * about silicon reset defaults. Keeping the gate R100-specific prevents an
	 * exploratory Radeon contract from altering the established Rage128 path;
	 * narrow reads remain unknown so one dword cannot imply adjacent behavior. */
	if (d->r100_identity && d->coherent_apertures && size == 4) {
		if (offset == 0x00f8u)       /* CONFIG_MEMSIZE: logical 0x02000000 */
			value = little_endian_reg_read(PCI_ATI_R100_VRAM_SIZE, 0, size);
		else if (offset == 0x0108u)  /* CONFIG_APER_SIZE: logical 0x04000000 */
			value = little_endian_reg_read(PCI_ATI_R100_APER_SIZE, 0, size);
		/* The exact NDRV reads MC_AGP_LOCATION once before programming it,
		 * shifts the low halfword into its cached CP address base, and never
		 * refreshes that cache. Census all-ones therefore became 0xffff0000
		 * and displaced every ARMQS IB by 64 KiB. Its later write and its own
		 * aperture formula both produce 0xffff8800, so expose that same
		 * topology-derived firmware-entry value rather than a silicon-reset
		 * guess. Exact guest dword writes replace it below. */
		else if (offset == 0x014cu)
			value = little_endian_reg_read(
			    d->r100_mc_agp_location_written
			        ? d->r100_mc_agp_location
			        : PCI_ATI_R100_MC_AGP_LOCATION,
			    0, size);
	}
	/* Rage6ag reads DMA_VID_STATUS and waits while ACTIVE bit 21 is set. The
	 * model has no video-DMA descriptor engine, so it cannot truthfully report
	 * an active descriptor. ATI's period M6 guide gives every field in the
	 * paired DMA_GUI_STATUS register an idle/default value of zero; return that
	 * state-derived inactive snapshot rather than census all-ones. This is not
	 * an R100 silicon-reset claim: keep it exact-dword and identity-gated, and
	 * leave the neighboring, unmodeled video-DMA registers unknown. */
	if (d->r100_identity && offset == 0x07b0u && size == 4)
		value = 0;
	/* X.Org defines R100 RBBM_STATUS[6:0] as CMDFIFO_AVAIL and bit 31 as
	 * GUI_ACTIVE; QEMU's real-hardware-tested ATI model returns 64 when idle.
	 * This census device executes no commands, so that sourced snapshot keeps
	 * the Mac NDRV from treating an absent engine as permanently busy. Keep it
	 * R100-only: Rage128 exposes its analogous status at another offset. */
	if (d->r100_identity && offset == 0x0e40u && size == 4)
		value = little_endian_reg_read(64, 0, size);
	/* ATI's M6 manual gives RBBM_GUICNTL a zero reset and only a two-bit
	 * host-data endian mode. The NDRV read-modify-writes it before building an
	 * IB; census ones manufacture reserved bits and a bogus mode. */
	if (d->r100_identity && offset == 0x172cu && size == 4)
		value = little_endian_reg_read(d->r100_rbbm_guicntl, 0, size);
	/* CONFIG_REG_1_BASE describes the second of two identical 8 KiB register
	 * images inside the 16 KiB PCI BAR2 resource. RRG-G04500-C p. 3-202 makes
	 * field bit 0 (architectural address bit 13) hardwired one, so aperture 1
	 * is BAR2+0x2000, not an alias of aperture 0. Retaining census all-ones
	 * would instead make the driver apply cache policy to a nonexistent range.
	 * Return the authored second-image base in the chip's little-endian lanes;
	 * the Apple helper converts physical 0x00200088 to logical 0x88002000. */
	if (d->coherent_apertures &&
	    offset == ATI_RAGE128_CONFIG_REG_1_BASE && size == 4)
		value = little_endian_reg_read(
		    d->base + ATI_RAGE128_REGISTER_APERTURE_SIZE, 0, size);
	/*
	 * RRG-G04500-C p. 3-202 defines CONFIG_REG_APER_SIZE as the byte size
	 * of each of the two register apertures and fixes its implemented field
	 * to 0x2000.  This is part of the coherent resource description, not a
	 * guessed status value: the live driver passes it directly as the length
	 * to SetProcessorCacheMode.  Keep the measured dword access narrower than
	 * the manual's wider 8/16/32 access allowance.  Reserved bits read zero by
	 * model policy; their physical Rage128Pro behavior remains undetermined.
	 *
	 * Do not shrink the 16 KiB PCI BAR: REG_BASE is 16 KiB aligned, while this
	 * register explicitly describes one 8 KiB active aperture within it.
	 */
	if (d->coherent_apertures &&
	    offset == ATI_RAGE128_CONFIG_REG_APER_SIZE && size == 4)
		value = little_endian_reg_read(
		    ATI_RAGE128_REGISTER_APERTURE_SIZE, 0, size);
	/* PM4_STAT reports free command-processor FIFO slots plus busy flags. The
	 * unconfigured/192-entry Rage 128 modes have 192 free slots while idle, and
	 * this probe executes no packets, so no engine can truthfully be busy. In
	 * plain terms, an unused accelerator must say it is available; census ff
	 * instead says it is permanently working. This snapshot does not execute a
	 * command, complete a draw, or claim that 3D acceleration works. */
	if (offset == ATI_RAGE128_PM4_STAT && size == 4)
		value = little_endian_reg_read(ATI_RAGE128_PM4_STAT_IDLE, 0, size);
	/* The Rage 128 software guide defines a 64-dword GUI queue and says
	 * GUI_FIFOCNT reports its free entries; the register guide defines bit 31
	 * as GUI_ACTIVE. This census model submits no commands, so all 64 entries
	 * are free and the engine is inactive. In plain terms, unused hardware must
	 * say it is ready: census ff instead says it is both free and permanently
	 * busy. This fixed snapshot does not execute or complete drawing commands. */
	if (offset == ATI_RAGE128_GUI_STAT && size == 4)
		value = little_endian_reg_read(ATI_RAGE128_GUI_STAT_IDLE, 0, size);
	/* RRG-G04500-C pp. 3-253--3-254 gives every PC_GUI_CTLSTAT reset field,
	 * including all cache-busy flags, as zero. In plain terms, a fresh idle card
	 * has no cache operation to wait for; census ff falsely makes all five busy.
	 * Returning reset state does not perform a flush, purge, or pixel-cache
	 * operation, so guest-authored cache commands remain deliberately unmodeled. */
	if (offset == ATI_RAGE128_PC_GUI_CTLSTAT && size == 4)
		value = little_endian_reg_read(
		    ATI_RAGE128_PC_GUI_CTLSTAT_RESET, 0, size);
	/* The Rage 128 supplement defines BM_QUEUE_STATUS's reset value: each VIP
	 * queue has two empty entries, video capture has eight, and no queue is
	 * active. The real driver polls this read-only register after discovering
	 * chip 5052. In plain terms, an idle card must say its queues are empty;
	 * all-ones falsely says every engine is active forever. Keep this dword-only
	 * and source-defined: no transfer, DMA completion, or changing queue state is
	 * synthesized. */
	if (offset == ATI_RAGE128_BM_QUEUE_STATUS && size == 4)
		value = little_endian_reg_read(
		    ATI_RAGE128_BM_QUEUE_STATUS_RESET, 0, size);
	/* The manual permits only dword access to GEN_INT_CNTL and byte/half/dword
	 * access to GEN_INT_STATUS. Both registers are little-endian at the PCI
	 * boundary, just like the already measured clock-data aperture. */
	if (d->vblank_irq_registers &&
	    offset == ATI_RAGE128_GEN_INT_CNTL && size == 4)
		value = little_endian_reg_read(d->gen_int_cntl, 0, size);
	if (d->vblank_irq_registers &&
	    offset >= ATI_RAGE128_GEN_INT_STATUS &&
	    offset + size <= ATI_RAGE128_GEN_INT_STATUS + 4u)
		value = little_endian_reg_read(
		    d->gen_int_status, offset - ATI_RAGE128_GEN_INT_STATUS, size);
	/* #681 Round 74: the ATI ISR archives reads of 0x0908/0x090c/0x0c4c/0x0c50
	 * at init and BRANCHES on the archived values on every later invocation
	 * (disassembly at 0x102dc5a0). Our aperture models none of them, so log what
	 * we actually hand back. If these are zero, (archived & mask) is zero and the
	 * handler's first test fails - which is the whole bug. Bounded, read-only. */
	if (offset == 0x0908u || offset == 0x090cu ||
	    offset == 0x0c4cu || offset == 0x0c50u) {
		static unsigned n = 0;
		if (n < 12) {
			n++;
			fprintf(stderr, "[ATI-ISRREG] read offset=0x%04x size=%u -> %08x%s\n",
			        (unsigned)offset, size, (unsigned)value,
			        value ? "" : "   <-- ZERO, archived and branched on later");
			fflush(stderr);
		}
	}
	/* The helper argument 0x34 becomes PLL_ADDR 0x0d (XCLK_CNTL) after
	 * division by four. The measured read helper selects exact byte 0x0d;
	 * accesses may start at any documented CLOCK_CNTL_DATA lane. */
	if (d->pll_selector == ATI_RAGE128_PLL_XCLK_CNTL &&
	    offset >= 0x000cu && offset + size <= 0x0010u) {
		value = xclk_read_bus_value(d, offset - 0x000cu, size);
	}
	/* Selector 0x0a denotes X_MPLL_REF_FB_DIV; helper argument 0x28 names
	 * its low X_MPLL_REF_DIV byte. Return only the exact guest-authored byte.
	 * Round 99 observed all nine live reads and did not license other lanes or
	 * widths, a reset value, clocks, or a generic indexed register file. */
	if (d->x_mpll_ref_div_valid &&
	    d->pll_selector == 0x0au && offset == 0x000cu && size == 1)
		value = d->x_mpll_ref_div;
	/* The driver authors logical PPLL_REF_DIV=0x003b as physical dword
	 * 0x3b000000, then reads its low halfword. Return the exact physical lane
	 * pair once; the live post-helper probe measured logical 0x003b. */
	if (d->ppll_ref_div_writeback && d->ppll_ref_div_latched &&
	    !d->ppll_ref_div_served && d->pll_selector == 0x03u &&
	    offset == 0x000cu && size == 2) {
		value = d->ppll_ref_div_bus_value;
		d->ppll_ref_div_served = true;
	}
	if (d->ext_mem_cntl_valid && offset == 0x0144u && size == 4)
		value = d->ext_mem_cntl_bus_value;
	/* The live contract contains only aligned dwords. Clearing a partial
	 * overlap keeps this experiment from quietly growing into invented lane
	 * semantics when a new driver access appears. */
	const bool touches_sdram_mode = offset < 0x015cu &&
	    offset + size > 0x0158u;
	if (touches_sdram_mode &&
	    !(offset == 0x0158u && size == 4)) {
		d->sdram_mode_stage = 0;
		d->sdram_mode_bus_value = 0;
	}
	if (offset == 0x0158u && size == 4) {
		/* Stage 1 is the first read after the measured 0x32003200 author;
		 * stage 5 is the completed reset pulse. Reads in any other stage are
		 * deliberately census-only and invalidate a partial sequence. */
		if (d->sdram_mode_stage == 1u) {
			value = d->sdram_mode_bus_value;
			d->sdram_mode_stage = 2u;
		} else if (d->sdram_mode_stage == 5u) {
			value = d->sdram_mode_bus_value;
		} else if (d->sdram_mode_stage != 0u) {
			d->sdram_mode_stage = 0;
			d->sdram_mode_bus_value = 0;
		}
	}
	/* Only transfers covering physical lane +e0 can affect the modeled low
	 * byte. Unexpected widths clear a pending sequence so a byte-only finding
	 * cannot silently become whole-register CONFIG_CNTL semantics. */
	const bool touches_config_cntl_low = offset < 0x00e1u &&
	    offset + size > 0x00e0u;
	if (touches_config_cntl_low) {
		if (offset == 0x00e0u && size == 1) {
			if (d->config_cntl_low_stage == 1u) {
				value = d->config_cntl_low_bus_value;
				d->config_cntl_low_stage = 2u;
			} else if (d->config_cntl_low_stage == 3u) {
				value = d->config_cntl_low_bus_value;
				d->config_cntl_low_stage = 4u;
			} else if (d->config_cntl_low_stage == 5u) {
				value = d->config_cntl_low_bus_value;
			} else if (d->config_cntl_low_stage != 0u) {
				d->config_cntl_low_stage = 0;
				d->config_cntl_low_bus_value = 0;
			}
		} else {
			d->config_cntl_low_stage = 0;
			d->config_cntl_low_bus_value = 0;
		}
	}
	/* Physical +51 is the little-endian lane containing CRTC_PIX_WIDTH. A
	 * surprising overlapping transfer invalidates the measured byte sequence;
	 * this prevents a local RMW result from becoming generic CRTC register echo. */
	const bool touches_crtc_pix_width = offset < 0x0052u &&
	    offset + size > 0x0051u;
	if (touches_crtc_pix_width) {
		if (offset == 0x0051u && size == 1) {
			if (d->crtc_pix_width_stage == 1u) {
				value = d->crtc_pix_width_bus_value;
				d->crtc_pix_width_stage = 2u;
			} else if (d->crtc_pix_width_stage == 3u) {
				value = d->crtc_pix_width_bus_value;
				d->crtc_pix_width_stage = 4u;
			} else if (d->crtc_pix_width_stage == 5u) {
				value = d->crtc_pix_width_bus_value;
			} else if (d->crtc_pix_width_stage != 0u) {
				d->crtc_pix_width_stage = 0;
				d->crtc_pix_width_bus_value = 0;
			}
		} else if (d->crtc_pix_width_stage != 0u) {
			d->crtc_pix_width_stage = 0;
			d->crtc_pix_width_bus_value = 0;
		}
	}
	const bool touches_dac_cntl = offset < 0x005cu &&
	    offset + size > 0x0058u;
	if (touches_dac_cntl) {
		if (offset == 0x0058u && size == 4) {
			/* The three reads straddle exact enable/disable writes. Bit 7 is
			 * documented read-only comparator status, so it comes from the
			 * existing census-one observation rather than guest writeback. This
			 * preserves setup fields without inventing monitor detection. */
			if (d->dac_cntl_stage == 1u) {
				value = d->dac_cntl_bus_value;
				d->dac_cntl_stage = 2u;
			} else if (d->dac_cntl_stage == 3u) {
				value = d->dac_cntl_bus_value;
				d->dac_cntl_stage = 4u;
			} else if (d->dac_cntl_stage == 4u) {
				value = d->dac_cntl_bus_value;
				d->dac_cntl_stage = 5u;
			} else if (d->dac_cntl_stage != 0u) {
				d->dac_cntl_stage = 0;
				d->dac_cntl_bus_value = 0;
			}
		} else {
			d->dac_cntl_stage = 0;
			d->dac_cntl_bus_value = 0;
		}
	}
	/* RRG-G04500-C pp.3-81--3-83 gives every register in the cursor block a
	 * zero reset and RW fields. Return the coherent logical image from the first
	 * read onward. The NDRV writes CUR_CLR0/1 as bytes and CUR_HORZ_VERT_POSN as
	 * halfwords, so last_write[index] contains only the final raw bus fragment;
	 * reading it as a dword would expose a value no real register can hold. Keep
	 * this as a register-contract correction only: the visual A/B left the
	 * separate APER1 raster artifact unchanged, so it is not evidence that the
	 * fragmentary readback drove a cursor save/restore path. */
	if (offset >= 0x0260u && offset + size <= 0x0274u &&
	    (((offset - 0x0260u) & 3u) + size) <= 4u) {
		const uint32_t reg = (offset - 0x0260u) >> 2u;
		const uint32_t lane = (offset - 0x0260u) & 3u;
		value = little_endian_reg_read(d->cursor_regs_logical[reg], lane, size);
	}
	/* CRTC, PM4, and AGP registers measured in issue #681: when
	 * guest-authored via write, return the written value for exact readback
	 * instead of census all-ones. Returning all-ones (0xffffffff) for AGP_CNTL_B
	 * (0x0b44), CRTC_OFFSET_CNTL (0x0228), CRTC_V_TOTAL_DISP (0x0208),
	 * PM4_BUFFER_CNTL (0x0704), PM4_BUFFER_DL_RPTR (0x0710), or PM4_VC_CNTL (0x07a4)
	 * sets error/lock bit 31 and causes the guest ATI driver to trap (tw). */
	else if (d->write_count[index] > 0 &&
	    (offset == 0x0208u || offset == 0x0228u || offset == 0x0704u ||
	     offset == 0x0710u || offset == 0x07a4u || offset == 0x0b44u)) {
		value = little_endian_reg_read(d->last_write[index], 0, size);
	}
	record_access(d, addr, size, false, value);
	return value;
}

void AtiRage128ProbeWrite(void *opaque, uint32_t addr, unsigned size,
                          uint64_t value)
{
	AtiRage128ProbeDevice *d = (AtiRage128ProbeDevice *)opaque;
	uint32_t index;
	if (!valid_access(d, addr, size, &index))
		return;

	d->writes++;
	d->write_count[index]++;
	d->last_write[index] = (uint32_t)value;
	const uint32_t offset = addr - d->base;
	/* Steady-state 32-bit Rage 128 PM4 FIFO doorbell fast path: PM4_FIFO_LO
	 * (0x1000) and PM4_FIFO_HI (0x1004) are the dominant BAR2 MMIO writes and
	 * have no other register side effects on non-R100 Rage 128. Preserve
	 * counters, last_write, and access recording identically; R100 falls
	 * through so r100_cp_fifo_word still sees [0x1000, 0x1300). */
	if (__builtin_expect(size == 4 && !d->r100_identity &&
	                     (offset == ATI_RAGE128_PM4_FIFO_LO ||
	                      offset == ATI_RAGE128_PM4_FIFO_HI), 1)) {
		if (d->pm4_trace_enabled)
			pm4_fifo_word(d, __builtin_bswap32((uint32_t)value));
		if (__builtin_expect(d->trace_count < ATI_RAGE128_TRACE_CAP ||
		                     d->access_ring_enabled, 0))
			record_access(d, addr, size, true, (uint32_t)value);
		else
			d->trace_dropped++;
		return;
	}
	if (d->r100_identity && offset == 0x172cu && size == 4)
		d->r100_rbbm_guicntl = little_endian_reg_write(
		    0, 0, size, (uint32_t)value) & 3u;
	if (d->r100_identity &&
	    (offset == 0x0770u || offset == 0x0774u)) {
		/* r100d.h defines SCRATCH_UMSK[5:0], SCRATCH_SWAP[17:16], and
		 * a 32-byte-aligned SCRATCH_ADDR. Accept only the exact dword form
		 * measured from ATY,Rage6ag; a partial author invalidates the contract
		 * rather than assembling an unobserved register access pattern. */
		const bool exact = size == 4;
		const uint32_t logical = exact
		    ? little_endian_reg_write(0, 0, size, (uint32_t)value) : 0;
		if (offset == 0x0770u) {
			d->r100_scratch_umsk_valid = exact;
			d->r100_scratch_umsk = logical;
		} else {
			d->r100_scratch_addr_valid = exact && (logical & 0x1fu) == 0;
			d->r100_scratch_addr = logical & ~0x1fu;
		}
	}
	if (d->r100_identity && offset >= 0x15e0u && offset <= 0x15f4u &&
	    ((offset - 0x15e0u) & 3u) == 0 && size == 4 &&
	    d->r100_scratch_writeback_enabled) {
		/* Direct writes and CP-authored writes share the same hardware shadow.
		 * Keeping one helper prevents their endian and enable-mask contracts from
		 * drifting apart. */
		(void)r100_write_scratch_logical(d, offset,
		    little_endian_reg_write(0, 0, size, (uint32_t)value));
	}
	if (offset >= 0x0260u && offset + size <= 0x0274u &&
	    (((offset - 0x0260u) & 3u) + size) <= 4u) {
		const uint32_t reg = (offset - 0x0260u) >> 2u;
		const uint32_t lane = (offset - 0x0260u) & 3u;
		d->cursor_regs_logical[reg] = little_endian_reg_write(
		    d->cursor_regs_logical[reg], lane, size, (uint32_t)value);
	}
	if (offset == 0x0140u &&
	    (size == 1 || size == 2 || size == 4)) {
		/* The callback integer is in physical PCI bus order. Reuse the proven
		 * lane converter, retain only documented writable fields, and compose
		 * reserved bit 2 from census policy. Accepting a dword write therefore
		 * implies neither whole-dword nor reserved-bit readback. */
		const uint8_t logical_low = (uint8_t)little_endian_reg_write(
		    0, 0, size, (uint32_t)value);
		d->mem_cntl_low_byte_value =
		    (logical_low & kMemCntlLowWritableMask) |
		    kMemCntlLowReservedCensus;
		d->mem_cntl_low_byte_valid = true;
	}
	if (offset == 0x0144u) {
		/* Round 102 measured logical 0x0000d56a crossing the PCI callback as
		 * 0x6ad50000, followed by two dword reads which feed DDA_CONFIG and
		 * DDA_ON_OFF. The vendor marks EXT_MEM_CNTL RW, and this value sets only
		 * documented timing fields. Keep the implementation exact until another
		 * width/value is observed: a conflicting form invalidates old state rather
		 * than silently claiming partial-lane or reserved-bit semantics. */
		d->ext_mem_cntl_valid = false;
		d->ext_mem_cntl_bus_value = 0;
		if (size == 4 && (uint32_t)value == 0x6ad50000u) {
			d->ext_mem_cntl_bus_value = (uint32_t)value;
			d->ext_mem_cntl_valid = true;
		}
	}
	if (offset < 0x015cu && offset + size > 0x0158u) {
		/* Exact physical sequence from Round 103. 0x80 in the last PCI byte is
		 * logical MEM_SDRAM_RESET bit 31. No reset action is synthesized here;
		 * this diagnostic only returns the guest's own dword to its later reads. */
		const uint32_t v = (uint32_t)value;
		uint8_t next = 0;
		if (offset == 0x0158u && size == 4) {
			if (d->sdram_mode_stage == 0u && v == 0x32003200u)
				next = 1u;
			else if (d->sdram_mode_stage == 2u && v == 0x32003200u)
				next = 3u;
			else if (d->sdram_mode_stage == 3u && v == 0x32003280u)
				next = 4u;
			else if (d->sdram_mode_stage == 4u && v == 0x32003200u)
				next = 5u;
		}
		d->sdram_mode_stage = next;
		d->sdram_mode_bus_value = next != 0u ? v : 0u;
	}
	if (offset < 0x00e1u && offset + size > 0x00e0u) {
		/* The initial dword zero authors implemented bits 4:0. We return e0,
		 * not zero, because reserved bits 7:5 keep the census-one policy. The
		 * exact e4/e8 steps prove readback only; they do not make BAR memory swap. */
		const uint32_t v = (uint32_t)value;
		uint8_t next = 0;
		uint8_t saved = 0;
		if (offset == 0x00e0u && size == 4 &&
		    d->config_cntl_low_stage == 0u && v == 0u) {
			next = 1u;
			saved = 0xe0u;
		} else if (offset == 0x00e0u && size == 1 &&
		           d->config_cntl_low_stage == 2u && v == 0xe4u) {
			next = 3u;
			saved = 0xe4u;
		} else if (offset == 0x00e0u && size == 1 &&
		           d->config_cntl_low_stage == 4u && v == 0xe8u) {
			next = 5u;
			saved = 0xe8u;
		}
		d->config_cntl_low_stage = next;
		d->config_cntl_low_bus_value = saved;
	}
	if (offset < 0x0052u && offset + size > 0x0051u) {
		/* The exact dword mode author leaves the width lane at ff. The later
		 * byte RMWs select documented widths 3 then 6; retaining those choices
		 * proves readback only and does not make the CRTC generate either mode. */
		const uint32_t v = (uint32_t)value;
		uint8_t next = 0;
		uint8_t saved = 0;
		if (offset == 0x0050u && size == 4 &&
		    d->crtc_pix_width_stage == 0u && v == 0x00ffffffu) {
			next = 1u;
			saved = 0xffu;
		} else if (offset == 0x0051u && size == 1 &&
		           d->crtc_pix_width_stage == 2u && v == 0xfbu) {
			next = 3u;
			saved = 0xfbu;
		} else if (offset == 0x0051u && size == 1 &&
		           d->crtc_pix_width_stage == 4u && v == 0xfeu) {
			next = 5u;
			saved = 0xfeu;
		}
		d->crtc_pix_width_stage = next;
		d->crtc_pix_width_bus_value = saved;
	}
	if (offset < 0x005cu && offset + size > 0x0058u) {
		/* Recognize only the captured physical dword sequence. The initial
		 * author becomes 820100ff because physical byte 0 is logical bit 7,
		 * the read-only census-one comparator result. Exact staging prevents
		 * this narrow diagnostic from becoming a generic DAC register file. */
		const uint32_t v = (uint32_t)value;
		uint8_t next = 0;
		uint32_t saved = 0;
		if (offset == 0x0058u && size == 4 &&
		    d->dac_cntl_stage == 0u && v == 0x020100ffu) {
			next = 1u;
			saved = 0x820100ffu;
		} else if (offset == 0x0058u && size == 4 &&
		           d->dac_cntl_stage == 2u && v == 0x8a0100ffu) {
			next = 3u;
			saved = v;
		} else if (offset == 0x0058u && size == 4 &&
		           d->dac_cntl_stage == 5u && v == 0x820100ffu) {
			next = 6u;
			saved = v;
		}
		d->dac_cntl_stage = next;
		d->dac_cntl_bus_value = saved;
	}
	if (d->vblank_irq_registers &&
	    offset >= ATI_RAGE128_GEN_INT_CNTL &&
	    offset + size <= ATI_RAGE128_GEN_INT_CNTL + 4u) {
		/* Model only the one enabled source that has a producer. Retaining
		 * guest-written bits for unimplemented sources would falsely advertise
		 * interrupt behavior that this bounded device cannot generate.
		 * Technical reason: sub-dword (1/2 byte) MMIO writes targeting the LSB lane
		 * of GEN_INT_CNTL (offset 0x0040) must be accepted along with 4-byte writes;
		 * restricting to dwords dropped sub-dword driver writes. */
		d->gen_int_cntl_writes++;
		d->gen_int_cntl = little_endian_reg_write(
		    d->gen_int_cntl, offset - ATI_RAGE128_GEN_INT_CNTL, size, (uint32_t)value) &
		    ATI_RAGE128_CRTC_VBLANK_INT;
		update_vblank_irq(d);
	}
	/* #681 Round 75 BRANCH DISCRIMINATOR, no PC probe needed. The ISR's
	 * no-match path at 0x102dc7a0 writes 0x0044 AND 0x090c/0x0c4c/0x0c50; the
	 * match path branches to 0x102dc7f8 and skips all four. These offsets are
	 * stable register numbers, unlike the heap addresses a PC probe would need.
	 *   any writes here -> the no-match/ack path IS executed
	 *   none            -> the handler matched and dispatched, skipping the ack
	 * That converts Round 74's inference into a measurement. */
	if (offset >= 0x0050u && offset + size <= 0x0054u) {
		d->crtc_gen_cntl_latch = little_endian_reg_write(
		    d->crtc_gen_cntl_latch, offset - 0x0050u, size, (uint32_t)value) &
		    0x070f0713u;
		d->crtc_gen_cntl_seen = true;
	}
	/* Fable's decision-table input 2: was CRTC_CUR_EN (CRTC_GEN_CNTL 0x0050
	 * bit 16) ever set, and did a later read-modify-write silently lose it? */
	if (offset >= 0x0050u && offset + size <= 0x0054u) {
		static unsigned n = 0;
		if (n < 8) {
			n++;
			fprintf(stderr, "[ATI-CURSEN] CRTC_GEN_CNTL write #%u offset=0x%04x "
			        "size=%u value=%08x\n", n, (unsigned)offset, size,
			        (uint32_t)value);
		}
	}
	/* input 3: the cursor image/colour/offset registers (0x0260-0x0270). */
	if (offset >= 0x0260u && offset < 0x0274u && offset != 0x0264u &&
	    offset != 0x0266u) {
		static unsigned n = 0;
		if (n < 8) {
			n++;
			fprintf(stderr, "[ATI-CURSET] cursor-block write #%u offset=0x%04x "
			        "size=%u value=%08x\n", n, (unsigned)offset, size,
			        (uint32_t)value);
		}
	}
	if (offset == 0x090cu || offset == 0x0c4cu || offset == 0x0c50u) {
		static uint64_t nomatch_writes = 0;
		if (++nomatch_writes <= 4)
			fprintf(stderr, "[ATI-ISRPATH] no-match-path write offset=0x%04x "
			        "value=%08x (#%llu) -> the ack path IS running\n",
			        (unsigned)offset, (uint32_t)value,
			        (unsigned long long)nomatch_writes);
	}
	if (d->vblank_irq_registers &&
	    offset >= ATI_RAGE128_GEN_INT_STATUS &&
	    offset + size <= ATI_RAGE128_GEN_INT_STATUS + 4u) {
		/* GEN_INT_STATUS is W1C. Convert the addressed PCI lanes, then
		 * acknowledge only CRTC_VBLANK_INT; zero has no effect. */
		d->gen_int_status_writes++;
		const uint32_t ack = little_endian_reg_write(
		    0, offset - ATI_RAGE128_GEN_INT_STATUS, size, (uint32_t)value);
		/* #860: the guest writes this register and the VBLANK bit does not
		 * clear (measured: status_writes=2, gen_int_status still 1, line
		 * latched). Log the raw write and the converted ack so the defect is
		 * named from the actual lanes rather than guessed. Bounded to the first
		 * few so it cannot flood a 60Hz path. */
		if (d->gen_int_status_writes <= 6)
			fprintf(stderr, "[ATI-IRQ-ACK] write#%llu offset=+0x%02x size=%u "
			        "value=%08x -> ack=%08x (CRTC_VBLANK_INT=%08x) "
			        "status %08x -> %08x\n",
			        (unsigned long long)d->gen_int_status_writes,
			        (unsigned)(offset - ATI_RAGE128_GEN_INT_STATUS), size,
			        (uint32_t)value, ack, (uint32_t)ATI_RAGE128_CRTC_VBLANK_INT,
			        d->gen_int_status,
			        d->gen_int_status & ~(ack & ATI_RAGE128_CRTC_VBLANK_INT));
		d->gen_int_status &= ~(ack & ATI_RAGE128_CRTC_VBLANK_INT);
		update_vblank_irq(d);
	}
	/*
	 * RRG-G04500-C p. 3-214: CUR_HORZ_VERT_POSN, one dword at offset 0x0264.
	 * Layout of the LOGICAL (little-endian) register image:
	 *   bit 31     CUR_LOCK  -- hold the position across the update
	 *   bits 27:16 CUR_HORZ_POSN (X)
	 *   bits 11:0  CUR_VERT_POSN (Y)
	 *
	 * Technical reason: when the guest ATI driver (ATY,Rage128Pk) initializes it
	 * takes hardware cursor management away from QuickDraw's software cursor, so
	 * this register becomes the only statement of where the pointer is. MEASURED
	 * on the 9.2.2 games fixture (#681, 2026-08-05): the driver authors it as TWO
	 * 16-BIT HALF WRITES -- 334 to 0x0264 and 334 to 0x0266 -- and NEVER as a
	 * dword. A decode that is correct only for the dword form is therefore never
	 * the decode that runs.
	 *
	 * That is exactly what the first version did: it read X out of the low half
	 * (which carries Y) and Y out of the high half (which carries X under
	 * CUR_LOCK), and masked with 0x0fff, which does not remove CUR_LOCK once the
	 * halves are byte-swapped. The instrument recorded x[7..2047]/y[0..2047] on a
	 * 640x480 screen -- the pointer was not frozen, it was being handed nonsense
	 * and clamped, which looks identical from the outside.
	 *
	 * So keep a logical shadow of the whole dword and merge each write into it
	 * through the same lane converter every other register in this file uses.
	 * Offset gives the lane directly (0x0264 -> lane 0, 0x0266 -> lane 2), which
	 * makes byte, half, and dword writes all fall out of one expression instead of
	 * three hand-rolled cases. Deliberately NOT seeded from d->last_write: that
	 * array stores the raw BUS value of the most recent write to the dword index,
	 * so with half writes it holds half a register in the other byte order.
	 *
	 * Plain terms: reconstruct the guest's (x, y) correctly no matter how the
	 * driver chose to write it, so the pointer on screen follows the mouse.
	 */
	if (offset == 0x0264u || offset == 0x0266u) {
		/* The generic cursor-block shadow above already merged the physical
		 * lane. Publish from that same register image so guest readback and host
		 * rendering cannot disagree about a half-written position. */
		const uint32_t cursor_posn_logical = d->cursor_regs_logical[1];

		/* RRG-G04500-C p.3-214: CUR_VERT_POSN is bits 10:0 and CUR_HORZ_POSN bits
		 * 26:16 -- ELEVEN bits each, not twelve. The old 0x0fff masks let bit 11
		 * (reserved, 15:11) leak into Y and bit 27 into X. */
		const int32_t cur_x = (int32_t)((cursor_posn_logical >> 16u) & 0x07ffu);
		const int32_t cur_y = (int32_t)(cursor_posn_logical & 0x07ffu);
		/* Both fields all-ones is the ATI "move offscreen" idiom -- the driver's
		 * HIDE. Forwarding it as a VISIBLE cursor at (2047,2047) parks the host
		 * pointer off-screen, which is what made it vanish and stutter; and
		 * feeding it to ADBObserveGuestCursor poisons the absolute-pointer
		 * feedback loop with a position the guest never meant. */
		const bool cur_parked = (cur_x == 0x7ff && cur_y == 0x7ff);

		/* #681 instrument. The FORM counts are what prove which decode path the
		 * guest actually exercises; the range is what proves the decode is sane.
		 * A range inside the screen bounds is the pass condition -- an aggregate
		 * "cursor callbacks fired" counter reads identically either way. */
		if (size == 4 && offset == 0x0264u)       d->cursor_w4_264++;
		else if (size == 2 && offset == 0x0264u)  d->cursor_w2_264++;
		else if (size == 2 && offset == 0x0266u)  d->cursor_w2_266++;
		else                                      d->cursor_w_other++;
		if (cur_x < d->cursor_min_x) d->cursor_min_x = cur_x;
		if (cur_x > d->cursor_max_x) d->cursor_max_x = cur_x;
		if (cur_y < d->cursor_min_y) d->cursor_min_y = cur_y;
		if (cur_y > d->cursor_max_y) d->cursor_max_y = cur_y;

		/* Keep this trace bounded, and report the register array as the single
		 * source of truth so diagnostics cannot diverge from cursor delivery. */
		{
			static unsigned n = 0;
			if (n < 8) {
				n++;
				fprintf(stderr, "[ATI-CURPOS] #%u offset=0x%04x size=%u bus=%08x "
				        "-> logical=%08x x=%d y=%d\n", n, (unsigned)offset, size,
				        (uint32_t)value, d->cursor_regs_logical[1],
				        (int)cur_x, (int)cur_y);
				fflush(stderr);
			}
		}
		/* Fable's freebie: did ANY position write ever carry a NON-park value?
		 *   never -> the driver's visible path was never entered at all
		 *   once, then eternal parks -> setup ran and something later hides it
		 * 0x7FF is all-ones in the 11-bit field = the ATI "move offscreen" hide. */
		{
			static uint64_t park = 0, real = 0;
			if (cur_x == 0x7ff && cur_y == 0x7ff) park++;
			else {
				real++;
				if (real <= 4)
					fprintf(stderr, "[ATI-CURPOS] NON-PARK write #%llu -> (%d,%d) "
					        "(parks so far %llu)\n",
					        (unsigned long long)real, (int)cur_x, (int)cur_y,
					        (unsigned long long)park);
			}
		}
		/* CUR_HORZ_VERT_POSN is one hardware register, but the measured NDRV
		 * authors it as two 16-bit writes. Updating the logical shadow per write is
		 * correct register behavior; publishing after each write is not a coherent
		 * host position because it exposes X-new/Y-old quadrants. Collect either
		 * half order and publish when both have arrived. Dword and uncommon write
		 * forms retain immediate notification rather than silently acquiring this
		 * measured-driver assumption. The 0x7ff test remains a second guard for an
		 * incomplete park/unpark pair. */
		bool position_complete = true;
		if (size == 2 && (offset == 0x0264u || offset == 0x0266u)) {
			d->cursor_posn_half_mask |= offset == 0x0264u ? 0x1u : 0x2u;
			position_complete = d->cursor_posn_half_mask == 0x3u;
			if (position_complete)
				d->cursor_posn_half_mask = 0;
		} else {
			d->cursor_posn_half_mask = 0;
		}
		if (position_complete && d->cursor_fn != NULL)
			d->cursor_fn(d->cursor_opaque, (int16_t)cur_x, (int16_t)cur_y,
			             cur_x != 0x7ff && cur_y != 0x7ff);
	}
	/*
	 * Track only the byte-wide selector form used by the measured helper.
	 * Wrong widths and neighboring lanes deliberately cannot arm or select
	 * intrinsic register or the retained experiments. Intervening valid
	 * selector writes are expected before later reads, so diagnostic latches
	 * remain bounded independently.
	 */
	{
		const bool touches_selector = offset < 0x000cu &&
		    offset + size > 0x0008u;
		if (touches_selector) {
			if (offset == 0x0008u && size == 1) {
				d->pll_selector = (uint8_t)value;
			} else {
				/* A non-helper selector access cannot select an indexed register.
				 * Persistent guest-authored bytes survive unrelated selector traffic. */
				d->pll_selector = 0;
				d->ppll_ref_div_latched = false;
				d->ppll_ref_div_bus_value = 0;
			}
		}
		const bool touches_data = offset < 0x0010u &&
		    offset + size > 0x000cu;
		/* XCLK_CNTL is a real documented RW register. This bounded model accepts
		 * only the byte-wide CLOCK_CNTL_INDEX form measured in the Apple helper;
		 * wider index accesses invalidate selection rather than claiming full
		 * index-register conformance. Accept data writes only when
		 * CLOCK_CNTL_INDEX selects PLL_ADDR 0x0d with PLL_WR_EN, then update
		 * exactly the addressed little-endian data lanes. No other indexed
		 * register gains persistence from this gate. */
		if (touches_data && d->pll_selector ==
		        (0x80u | ATI_RAGE128_PLL_XCLK_CNTL)) {
			const uint32_t data_start = offset < 0x000cu ? 0x000cu : offset;
			const uint32_t data_end =
			    offset + size > 0x0010u ? 0x0010u : offset + size;
			if (data_start == offset && data_end - data_start == size)
				xclk_write_bus_value(d, offset - 0x000cu, size,
				                     (uint32_t)value);
		}
		if (touches_data && d->pll_selector == 0x8au) {
			/* Accept only the byte authoring form measured live. A wider transfer
			 * overlapping lane 0 invalidates that byte rather than silently
			 * widening the model. Writes confined to other lanes preserve it. */
			if (offset == 0x000cu && size == 1) {
				d->x_mpll_ref_div = (uint8_t)value;
				d->x_mpll_ref_div_valid = true;
			} else if (offset <= 0x000cu && offset + size > 0x000cu) {
				d->x_mpll_ref_div_valid = false;
				d->x_mpll_ref_div = 0;
			}
		}
		if (!d->ppll_ref_div_served && touches_data &&
		    d->pll_selector == 0x83u && d->ppll_ref_div_writeback) {
			/* Logical PPLL_REF_DIV=0x0000003b crosses the little-endian PCI
			 * data aperture as physical 0x3b000000. Any other width, lane,
			 * value, or later same-selector write invalidates the replay. */
			d->ppll_ref_div_latched = false;
			d->ppll_ref_div_bus_value = 0;
			if (offset == 0x000cu && size == 4 &&
			    (uint32_t)value == 0x3b000000u) {
				d->ppll_ref_div_bus_value = 0x3b00u;
				d->ppll_ref_div_latched = true;
			}
		}
	}
	if (d->pm4_trace_enabled && offset == ATI_RAGE128_PCI_GART_PAGE) {
		pm4_gart_cache_invalidate(d);
		/* PCI_GART_PAGE bit 0 disables translation when set; the remaining
		 * documented field is the 32 KiB table's physical page. Remember only
		 * an exact dword author, because guessing this pointer would make later
		 * packet evidence come from arbitrary guest RAM. */
		d->pci_gart_page_valid = false;
		d->pci_gart_page = 0;
		if (size == 4) {
			const uint32_t logical = little_endian_reg_write(
			    0, 0, size, (uint32_t)value);
			if ((logical & 1u) == 0 && (logical & 0xfffff000u) != 0) {
				d->pci_gart_page = logical & 0xfffff000u;
				d->pci_gart_page_valid = true;
			}
		}
	}
	/* Preserve only the exact R100 dword form consumed by the measured driver.
	 * Narrow accesses remain census-only; widening this into a generic memory-
	 * controller register file would turn one verified startup dependency into
	 * invented neighboring behavior. */
	if (d->r100_identity && d->coherent_apertures &&
	    offset == 0x014cu && size == 4) {
		d->r100_mc_agp_location = little_endian_reg_write(
		    0, 0, size, (uint32_t)value);
		d->r100_mc_agp_location_written = true;
	}
	if (d->pm4_trace_enabled && size == 4 &&
	    (offset == ATI_RAGE128_PM4_FIFO_LO ||
	     offset == ATI_RAGE128_PM4_FIFO_HI)) {
		/* Both MMIO addresses feed one PM4 FIFO. Convert the PCI byte lanes
		 * before parsing: the live bus word ce010100 is logical Type-0 header
		 * 000101ce. In plain terms, join the two doorbell slots into the one
		 * command stream the game intended. */
		pm4_fifo_word(d, little_endian_reg_write(
		    0, 0, size, (uint32_t)value));
	}
	if (d->r100_identity && d->r100_cp_enabled && size == 4 &&
	    offset >= 0x1000u && offset < 0x1300u) {
		/* radeon_reg.h defines R100's primary CSQ aperture at 0x1000 and its
		 * indirect aperture at 0x1300. The Mac NDRV streams consecutive packet
		 * dwords at +0x1000,+0x1004,+0x1008; limiting this to Rage128's two
		 * doorbells silently drops every third word. Feed only the documented
		 * primary window to the independently bounded R100 executor. */
		r100_cp_fifo_word(d, little_endian_reg_write(
		    0, 0, size, (uint32_t)value));
	}
	if (offset >= 0x1400u && offset < 0x1800u) {
		if (offset == 0x1438u) d->mmio_2d_writes[0]++;
		else if (offset == 0x143cu) d->mmio_2d_writes[1]++;
		else if (offset == 0x146cu) d->mmio_2d_writes[2]++;
		else d->mmio_2d_writes[3]++;
	}
	// A later narrow MMIO write supersedes the captured dword. Until lane
	// merging is implemented, refuse stale scissor provenance on mono draws.
	if ((size != 4u || offset != ATI_RAGE128_DEFAULT_SC_BOTTOM_RIGHT) &&
	    offset < ATI_RAGE128_DEFAULT_SC_BOTTOM_RIGHT + 4u &&
	    (uint64_t)offset + size > ATI_RAGE128_DEFAULT_SC_BOTTOM_RIGHT)
		d->pm4_default_sc_valid = false;
	if (size == 4 &&
	    (offset == ATI_RAGE128_DP_DATATYPE ||
	     offset == ATI_RAGE128_MC_SRC1_CNTL ||
	     offset == ATI_RAGE128_FOG_TABLE_INDEX ||
	     offset == ATI_RAGE128_FOG_TABLE_DATA ||
	     (d->pm4_trace_enabled &&
	      (offset == ATI_RAGE128_DEFAULT_OFFSET ||
	       offset == ATI_RAGE128_DEFAULT_PITCH ||
	       offset == ATI_RAGE128_DEFAULT_SC_BOTTOM_RIGHT)))) {
		const uint32_t logical = little_endian_reg_write(
		    0, 0, size, (uint32_t)value);
		if (offset == ATI_RAGE128_DEFAULT_OFFSET) {
			d->pm4_default_offset = logical;
			d->pm4_default_offset_valid = true;
		} else if (offset == ATI_RAGE128_DEFAULT_PITCH) {
			d->pm4_default_pitch = logical;
			d->pm4_default_pitch_valid = true;
		} else if (offset == ATI_RAGE128_DEFAULT_SC_BOTTOM_RIGHT) {
			d->pm4_default_sc_bottom_right = logical;
			d->pm4_default_sc_valid = true;
		} else if (offset == ATI_RAGE128_DP_DATATYPE) {
			d->pm4_dp_datatype = logical;
			d->pm4_dp_datatype_valid = true;
			d->pm4_dp_datatype_provenance = ATI_RAGE128_DP_DATATYPE_MMIO;
		} else if (offset == ATI_RAGE128_FOG_TABLE_INDEX ||
		           offset == ATI_RAGE128_FOG_TABLE_DATA) {
			pm4_write_fog_table_reg(d, offset, logical);
		} else {
			d->pm4_mc_src1_cntl = logical;
			d->pm4_mc_src1_cntl_valid = true;
		}
	}
	record_access(d, addr, size, true, (uint32_t)value);
}

static bool appendf(char *buf, size_t len, size_t *used, const char *fmt, ...)
{
	if (*used >= len)
		return false;
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(buf + *used, len - *used, fmt, ap);
	va_end(ap);
	if (n < 0 || (size_t)n >= len - *used) {
		buf[len - 1] = '\0';
		*used = len;
		return false;
	}
	*used += (size_t)n;
	return true;
}

bool AtiRage128ProbeFormatStats(const AtiRage128ProbeDevice *d,
                                char *buf, size_t len)
{
	if (d == NULL || buf == NULL || len == 0 || !d->initialized)
		return false;

	size_t used = 0;
	int n = snprintf(buf, len,
	                 "generation=%llu coherent_apertures=%u "
	                 "mem_cntl_low_byte=%u/%02x "
	                 "xclk_cntl=%02x/%04x ext_mem_cntl=%u/%08x "
	                 "sdram_mode=%u/%08x "
	                 "config_cntl_low=%u/%02x "
	                 "crtc_pix_width=%u/%02x "
	                 "dac_cntl=%u/%08x "
	                 "vblank_irq=%u/%08x/%08x/%llu/%llu/%llu "
	                 "x_mpll_lane0=%u/%02x "
	                 "ppll_ref_div_writeback=%u/%u/%u/%04x "
	                 "r100_scratch=%u/%u/%u/%08x/%08x/%llu/%llu "
	                 "r100_cp_exec=%u/%llu/%llu/%llu/%u/%08x/%04x/%08x "
	                 "r100_hidden={p:%llu/%llu/%llu/%x/%llu[%llu.%llu.%llu.%llu],c:%llu/%llu/%llu/%llu/%x;"
	                 "a:%llu/%llu/%llu/%x/%llu[%llu.%llu.%llu.%llu],c:%llu/%llu/%llu/%llu/%x;"
	                 "t:%llu/%llu/%llu/%x/%llu[%llu.%llu.%llu.%llu],c:%llu/%llu/%llu/%llu/%x;"
	                 "f:%llu/%llu/%llu/%x/%llu[%llu.%llu.%llu.%llu],c:%llu/%llu/%llu/%llu/%x;e:%llu/%llu/%llu} "
	                 "r100_cursor32=%u/%llu/%llu/%llu "
	                 "reads=%llu writes=%llu invalid=%llu "
	                 "pm4=%u pci=%u/%08x agp=%u/%08x "
	                 "launches=%llu gart_fail=%llu "
	                 "headers=%llu type3={25:%llu,94:%llu,other:%llu} "
	                 "target3d=%u/%08x/%llu tri3d=%llu/%llu/%llu "
	                 "ctx3d=%03x/{gmc:%08x,sc:%08x/%08x,z:%08x/%08x/%08x,"
	                 "tex:%08x,misc:%08x,cmp:%08x/%08x,fog:%08x} "
	                 "tex3d=%04x/{cntl:%08x,comb:%08x,size:%08x,"
	                 "off:%08x/%08x}/{draws:%llu,hostnear:%llu,"
	                 "paintmulti:%llu,upload_draws:%llu} "
	                 "sec3d=%04x/{cntl:%08x,comb:%08x,off:%08x/%08x,"
	                 "mc:%u/%08x}/%llu/%llu/%llu/%llu "
	                 "paint2d=%u/%llu/%llu "
	                 "paintrej={layout:%llu,state:%llu,gui:%llu,color:%llu,"
	                 "rect:%llu,sink:%llu} copy2d=%llu/%llu "
	                 "hostdata2d=%llu/%llu(%llu) malformed=%llu",
	                 (unsigned long long)d->generation,
	                 d->coherent_apertures ? 1u : 0u,
	                 d->mem_cntl_low_byte_valid ? 1u : 0u,
	                 d->mem_cntl_low_byte_value,
	                 d->xclk_cntl_valid_lanes,
	                 d->xclk_cntl,
	                 d->ext_mem_cntl_valid ? 1u : 0u,
	                 d->ext_mem_cntl_bus_value,
	                 d->sdram_mode_stage,
	                 d->sdram_mode_bus_value,
	                 d->config_cntl_low_stage,
	                 d->config_cntl_low_bus_value,
	                 d->crtc_pix_width_stage,
	                 d->crtc_pix_width_bus_value,
	                 d->dac_cntl_stage,
	                 d->dac_cntl_bus_value,
	                 d->vblank_irq_registers ? 1u : 0u,
	                 d->gen_int_cntl, d->gen_int_status,
	                 (unsigned long long)d->vblank_ticks,
	                 (unsigned long long)d->irq_assertions,
	                 (unsigned long long)d->irq_deassertions,
	                 d->x_mpll_ref_div_valid ? 1u : 0u,
	                 d->x_mpll_ref_div,
	                 d->ppll_ref_div_writeback ? 1u : 0u,
	                 d->ppll_ref_div_latched ? 1u : 0u,
	                 d->ppll_ref_div_served ? 1u : 0u,
	                 d->ppll_ref_div_bus_value,
	                 d->r100_scratch_writeback_enabled ? 1u : 0u,
	                 d->r100_scratch_umsk_valid ? 1u : 0u,
	                 d->r100_scratch_addr_valid ? 1u : 0u,
	                 d->r100_scratch_umsk,
	                 d->r100_scratch_addr,
	                 (unsigned long long)d->r100_scratch_writebacks,
	                 (unsigned long long)d->r100_scratch_writeback_failures,
	                 d->r100_cp_enabled ? 1u : 0u,
	                 (unsigned long long)d->r100_cp_launches,
	                 (unsigned long long)d->r100_cp_completed,
	                 (unsigned long long)d->r100_cp_failures,
	                 d->r100_cp_last_fail,
	                 d->r100_cp_last_header,
	                 d->r100_cp_last_reg,
	                 d->r100_cp_last_value,
	                 (unsigned long long)d->r100_hidden_producer_candidates[0],
	                 (unsigned long long)d->r100_hidden_producer_completed[0],
	                 (unsigned long long)d->r100_hidden_producer_rejected[0],
	                 (unsigned)d->r100_hidden_producer_band_coverage[0],
	                 (unsigned long long)d->r100_hidden_producer_last_seq[0],
	                 (unsigned long long)d->r100_hidden_producer_band_last_seq[0][0],
	                 (unsigned long long)d->r100_hidden_producer_band_last_seq[0][1],
	                 (unsigned long long)d->r100_hidden_producer_band_last_seq[0][2],
	                 (unsigned long long)d->r100_hidden_producer_band_last_seq[0][3],
	                 (unsigned long long)d->r100_hidden_consumer20_entries[0],
	                 (unsigned long long)d->r100_hidden_consumer20_shape_valid[0],
	                 (unsigned long long)d->r100_hidden_consumer20_completed[0],
	                 (unsigned long long)d->r100_hidden_consumer20_last_entry_seq[0],
	                 (unsigned)d->r100_hidden_consumer20_coverage_snapshot[0],
	                 (unsigned long long)d->r100_hidden_producer_candidates[1],
	                 (unsigned long long)d->r100_hidden_producer_completed[1],
	                 (unsigned long long)d->r100_hidden_producer_rejected[1],
	                 (unsigned)d->r100_hidden_producer_band_coverage[1],
	                 (unsigned long long)d->r100_hidden_producer_last_seq[1],
	                 (unsigned long long)d->r100_hidden_producer_band_last_seq[1][0],
	                 (unsigned long long)d->r100_hidden_producer_band_last_seq[1][1],
	                 (unsigned long long)d->r100_hidden_producer_band_last_seq[1][2],
	                 (unsigned long long)d->r100_hidden_producer_band_last_seq[1][3],
	                 (unsigned long long)d->r100_hidden_consumer20_entries[1],
	                 (unsigned long long)d->r100_hidden_consumer20_shape_valid[1],
	                 (unsigned long long)d->r100_hidden_consumer20_completed[1],
	                 (unsigned long long)d->r100_hidden_consumer20_last_entry_seq[1],
	                 (unsigned)d->r100_hidden_consumer20_coverage_snapshot[1],
	                 (unsigned long long)d->r100_hidden_producer_candidates[2],
	                 (unsigned long long)d->r100_hidden_producer_completed[2],
	                 (unsigned long long)d->r100_hidden_producer_rejected[2],
	                 (unsigned)d->r100_hidden_producer_band_coverage[2],
	                 (unsigned long long)d->r100_hidden_producer_last_seq[2],
	                 (unsigned long long)d->r100_hidden_producer_band_last_seq[2][0],
	                 (unsigned long long)d->r100_hidden_producer_band_last_seq[2][1],
	                 (unsigned long long)d->r100_hidden_producer_band_last_seq[2][2],
	                 (unsigned long long)d->r100_hidden_producer_band_last_seq[2][3],
	                 (unsigned long long)d->r100_hidden_consumer20_entries[2],
	                 (unsigned long long)d->r100_hidden_consumer20_shape_valid[2],
	                 (unsigned long long)d->r100_hidden_consumer20_completed[2],
	                 (unsigned long long)d->r100_hidden_consumer20_last_entry_seq[2],
	                 (unsigned)d->r100_hidden_consumer20_coverage_snapshot[2],
	                 (unsigned long long)d->r100_hidden_producer_candidates[3],
	                 (unsigned long long)d->r100_hidden_producer_completed[3],
	                 (unsigned long long)d->r100_hidden_producer_rejected[3],
	                 (unsigned)d->r100_hidden_producer_band_coverage[3],
	                 (unsigned long long)d->r100_hidden_producer_last_seq[3],
	                 (unsigned long long)d->r100_hidden_producer_band_last_seq[3][0],
	                 (unsigned long long)d->r100_hidden_producer_band_last_seq[3][1],
	                 (unsigned long long)d->r100_hidden_producer_band_last_seq[3][2],
	                 (unsigned long long)d->r100_hidden_producer_band_last_seq[3][3],
	                 (unsigned long long)d->r100_hidden_consumer20_entries[3],
	                 (unsigned long long)d->r100_hidden_consumer20_shape_valid[3],
	                 (unsigned long long)d->r100_hidden_consumer20_completed[3],
	                 (unsigned long long)d->r100_hidden_consumer20_last_entry_seq[3],
	                 (unsigned)d->r100_hidden_consumer20_coverage_snapshot[3],
	                 (unsigned long long)d->r100_hidden_event_total,
	                 (unsigned long long)(d->r100_hidden_event_total < 64u
	                     ? d->r100_hidden_event_total : 64u),
	                 (unsigned long long)(d->r100_hidden_event_total > 64u
	                     ? d->r100_hidden_event_total - 64u : 0u),
	                 d->r100_cursor32_stages,
	                 (unsigned long long)d->r100_cursor32_mask_accepted,
	                 (unsigned long long)d->r100_cursor32_upload_accepted,
	                 (unsigned long long)d->r100_cursor32_copy_accepted,
	                 (unsigned long long)d->reads,
	                 (unsigned long long)d->writes,
	                 (unsigned long long)d->invalid_accesses,
	                 d->pm4_trace_enabled ? 1u : 0u,
	                 d->pci_gart_page_valid ? 1u : 0u,
	                 d->pci_gart_page,
	                 d->agp_gart_page_valid ? 1u : 0u,
	                 d->agp_gart_page,
	                 (unsigned long long)d->pm4_launches,
	                 (unsigned long long)d->pm4_gart_failures,
	                 (unsigned long long)d->pm4_words_scanned,
	                 (unsigned long long)d->pm4_type3_3d_prim,
	                 (unsigned long long)d->pm4_type3_hostdata_blt,
	                 (unsigned long long)d->pm4_type3_other,
	                 (d->pm4_3d_context_valid & 1u) != 0u ? 1u : 0u,
	                 d->pm4_3d_context[0],
	                 (unsigned long long)d->pm4_type3_3d_prim,
	                 (unsigned long long)d->pm4_3d_tri_alpha_st,
	                 (unsigned long long)d->pm4_3d_tri_bgr_alpha_st,
	                 (unsigned long long)d->pm4_3d_tri_other,
	                 d->pm4_3d_context_valid,
	                 d->pm4_3d_context[1],
	                 d->pm4_3d_context[2], d->pm4_3d_context[3],
	                 d->pm4_3d_context[4], d->pm4_3d_context[5],
	                 d->pm4_3d_context[6], d->pm4_3d_context[7],
	                 d->pm4_3d_context[8], d->pm4_3d_context[9],
	                 d->pm4_3d_context[10], d->pm4_3d_context[11],
	                 d->pm4_3d_prim_tex_valid,
	                 d->pm4_3d_prim_tex[0], d->pm4_3d_prim_tex[1],
	                 d->pm4_3d_prim_tex[2], d->pm4_3d_prim_tex[3],
	                 d->pm4_3d_prim_tex[13],
	                 (unsigned long long)d->pm4_3d_prim_tex_base_draws,
	                 (unsigned long long)d->pm4_3d_hostdata_near_tex_base,
	                 (unsigned long long)d->pm4_paint_multi_total,
	                 (unsigned long long)d->pm4_3d_tex_upload_near_base_draws,
	                 d->pm4_3d_sec_tex_valid,
	                 d->pm4_3d_sec_tex[0], d->pm4_3d_sec_tex[1],
	                 d->pm4_3d_sec_tex[2], d->pm4_3d_sec_tex[12],
	                 d->pm4_mc_src1_cntl_valid ? 1u : 0u,
	                 d->pm4_mc_src1_cntl,
	                 (unsigned long long)d->pm4_3d_sec_tex_base_draws,
	                 (unsigned long long)d->pm4_3d_sec_tex_base_draws_active,
	                 (unsigned long long)d->pm4_3d_sec_tex_base_draws_inactive,
	                 (unsigned long long)d->pm4_3d_sec_tex_base_draws_unknown,
	                 d->pm4_2d_enabled ? 1u : 0u,
	                 (unsigned long long)d->pm4_2d_paint_accepted,
	                 (unsigned long long)d->pm4_2d_paint_rejected,
	                 (unsigned long long)d->pm4_2d_reject_layout,
	                 (unsigned long long)d->pm4_2d_reject_state,
	                 (unsigned long long)d->pm4_2d_reject_gui,
	                 (unsigned long long)d->pm4_2d_reject_color,
	                 (unsigned long long)d->pm4_2d_reject_rect,
	                 (unsigned long long)d->pm4_2d_reject_sink,
	                 (unsigned long long)d->pm4_2d_copy_accepted,
	                 (unsigned long long)d->pm4_2d_copy_rejected,
	                 (unsigned long long)d->pm4_2d_hostdata_accepted,
	                 (unsigned long long)d->pm4_2d_hostdata_rejected,
	                 (unsigned long long)d->pm4_2d_hostdata_reject_sink,
	                 (unsigned long long)d->pm4_malformed);
	if (n < 0 || (size_t)n >= len)
		return false;
	used = (size_t)n;
	if (!appendf(buf, len, &used,
	             " prim3d={accepted:%llu,rejected:%llu,sink:%llu}"
	             " prim3d_reasons={topology:%llu,context:%llu}"
	             " prim3d_storage={overflow:%llu,dropped:%llu,alloc:%llu}",
	             (unsigned long long)d->pm4_3d_prim_accepted,
	             (unsigned long long)d->pm4_3d_prim_rejected,
	             (unsigned long long)d->pm4_3d_prim_reject_sink,
	             (unsigned long long)d->pm4_3d_prim_reject_topology,
	             (unsigned long long)d->pm4_3d_prim_reject_context,
	             (unsigned long long)d->pm4_3d_vertex_packet_overflow,
	             (unsigned long long)d->pm4_3d_vertex_words_dropped,
	             (unsigned long long)d->pm4_3d_vertex_alloc_failures))
		return false;
	/* Preserve the compact stats ABI for observers that never reached a 3D
	 * primitive. Fixed-size callers must not lose unrelated retained evidence
	 * merely because this optional batch-opportunity census exists. */
	if (d->pm4_3d_adjacent_runs != 0u &&
	    !appendf(buf, len, &used,
	             " prim3d_adjacent={runs:%llu,primitives:%llu,multi:%llu/%llu,"
	             "max:%llu,breaks:%llu/%llu/%llu}",
	             (unsigned long long)d->pm4_3d_adjacent_runs,
	             (unsigned long long)d->pm4_3d_adjacent_primitives,
	             (unsigned long long)d->pm4_3d_adjacent_multi_runs,
	             (unsigned long long)d->pm4_3d_adjacent_multi_primitives,
	             (unsigned long long)d->pm4_3d_adjacent_run_max,
	             (unsigned long long)d->pm4_3d_adjacent_break_packet,
	             (unsigned long long)d->pm4_3d_adjacent_break_reject,
	             (unsigned long long)d->pm4_3d_adjacent_break_launch_exit))
		return false;
	if (d->pm4_3d_batch_runs != 0u &&
	    !appendf(buf, len, &used,
	             " prim3d_batch_upper={runs:%llu,primitives:%llu,multi:%llu/%llu,"
	             "max:%llu,breaks:%llu/%llu/%llu,inflight:%llu,conserve:%u}",
	             (unsigned long long)d->pm4_3d_batch_runs,
	             (unsigned long long)d->pm4_3d_batch_primitives,
	             (unsigned long long)d->pm4_3d_batch_multi_runs,
	             (unsigned long long)d->pm4_3d_batch_multi_primitives,
	             (unsigned long long)d->pm4_3d_batch_run_max,
	             (unsigned long long)d->pm4_3d_batch_break_packet,
	             (unsigned long long)d->pm4_3d_batch_break_reject,
	             (unsigned long long)d->pm4_3d_batch_break_launch_exit,
	             (unsigned long long)d->pm4_3d_batch_inflight,
	             d->pm4_3d_batch_primitives + d->pm4_3d_batch_inflight ==
	                     d->pm4_3d_prim_accepted
	                 ? 1u : 0u))
		return false;
	const uint64_t present_source_sum =
	    d->pm4_present_source_class[0] + d->pm4_present_source_class[1] +
	    d->pm4_present_source_class[2] + d->pm4_present_source_class[3];
	const uint64_t present_destination_sum =
	    d->pm4_present_destination_class[0] +
	    d->pm4_present_destination_class[1] +
	    d->pm4_present_destination_class[2] +
	    d->pm4_present_destination_class[3];
	if ((d->pm4_present_target.valid || d->pm4_present_copy_observed != 0u ||
	     d->pm4_present_interval_total != 0u ||
	     d->pm4_present_capture.attempted) &&
	    !appendf(buf, len, &used,
	             " present={target:%u/%llu/%llu/%08x/%08x/%u/%u/%ux%u/"
	             "%llu/dirty:%u,%u-%u,%u,copy:%llu,"
	             "src:%llu/%llu/%llu/%llu,dst:%llu/%llu/%llu/%llu,"
	             "conserve:%u/%u,direct:%llu,pageflip:%llu,intervals:%llu,"
	             "capture:%u/%u/%u/%u/%llu/%llu/%llu/%llu/%u}",
	             d->pm4_present_target.valid ? 1u : 0u,
	             (unsigned long long)d->pm4_present_target.count,
	             (unsigned long long)d->pm4_present_target.generation,
	             d->pm4_present_target.packed, d->pm4_present_target.base,
	             d->pm4_present_target.pitch_pixels,
	             d->pm4_present_target.bytes_per_pixel,
	             d->pm4_present_target.width, d->pm4_present_target.height,
	             (unsigned long long)d->pm4_present_target.pixels,
	             d->pm4_present_target.dirty_left,
	             d->pm4_present_target.dirty_top,
	             d->pm4_present_target.dirty_right,
	             d->pm4_present_target.dirty_bottom,
	             (unsigned long long)d->pm4_present_copy_observed,
	             (unsigned long long)d->pm4_present_source_class[0],
	             (unsigned long long)d->pm4_present_source_class[1],
	             (unsigned long long)d->pm4_present_source_class[2],
	             (unsigned long long)d->pm4_present_source_class[3],
	             (unsigned long long)d->pm4_present_destination_class[0],
	             (unsigned long long)d->pm4_present_destination_class[1],
	             (unsigned long long)d->pm4_present_destination_class[2],
	             (unsigned long long)d->pm4_present_destination_class[3],
	             present_source_sum == d->pm4_present_copy_observed ? 1u : 0u,
	             present_destination_sum == d->pm4_present_copy_observed ? 1u : 0u,
	             (unsigned long long)d->pm4_present_direct_observed,
	             (unsigned long long)d->pm4_present_pageflip_observed,
	             (unsigned long long)d->pm4_present_interval_total,
	             d->pm4_present_capture.attempted ? 1u : 0u,
	             d->pm4_present_capture.result.valid ? 1u : 0u,
	             d->pm4_present_capture.result.row_equal ? 1u : 0u,
	             d->pm4_present_capture.nonvacuous ? 1u : 0u,
	             (unsigned long long)d->pm4_present_capture.result.source_before_hash,
	             (unsigned long long)d->pm4_present_capture.result.destination_before_hash,
	             (unsigned long long)d->pm4_present_capture.result.destination_after_hash,
	             (unsigned long long)d->pm4_present_capture.result.source_nonzero_bytes,
	             d->pm4_present_capture.result.rows_compared))
		return false;
	const uint64_t interval_retained = d->pm4_present_interval_total <
	        ATI_RAGE128_PRESENT_INTERVAL_SLOTS
	    ? d->pm4_present_interval_total : ATI_RAGE128_PRESENT_INTERVAL_SLOTS;
	if (interval_retained != 0u) {
		if (!appendf(buf, len, &used, " present_intervals={"))
			return false;
		for (uint64_t i = d->pm4_present_interval_total - interval_retained;
		     i < d->pm4_present_interval_total; ++i) {
			const AtiRage128PresentationInterval &interval =
			    d->pm4_present_intervals[
			        i % ATI_RAGE128_PRESENT_INTERVAL_SLOTS];
			if (!appendf(buf, len, &used,
			        "%s%llu/%llu/d%llu,%llu,%llu/t%llu/h%u:%llx/%llu/%llu",
			        i == d->pm4_present_interval_total - interval_retained ? "" : ",",
			        (unsigned long long)interval.second,
			        (unsigned long long)interval.packet_seq,
			        (unsigned long long)interval.launches_delta,
			        (unsigned long long)interval.op25_delta,
			        (unsigned long long)interval.accepted_delta,
			        (unsigned long long)interval.target_generation,
			        interval.target_hash_valid ? 1u : 0u,
			        (unsigned long long)interval.target_hash,
			        (unsigned long long)interval.target_nonzero_bytes,
			        (unsigned long long)interval.target_bytes))
				return false;
		}
		if (!appendf(buf, len, &used, "}"))
			return false;
	}
	if (!appendf(buf, len, &used,
	             " paintmulti={total:%llu,family:%llu/%llu/%llu/%llu,"
	             "explicit:%llu,tiled:%llu,z:%llu/%llu/%llu,read:%llu,"
	             "lengths:[",
	             (unsigned long long)d->pm4_paint_multi_total,
	             (unsigned long long)d->pm4_paint_multi_family[
	                 ATI_RAGE128_PAINT_MULTI_OTHER],
	             (unsigned long long)d->pm4_paint_multi_family[
	                 ATI_RAGE128_PAINT_MULTI_DEFAULT_DST],
	             (unsigned long long)d->pm4_paint_multi_family[
	                 ATI_RAGE128_PAINT_MULTI_EXPLICIT_DST],
	             (unsigned long long)d->pm4_paint_multi_family[
	                 ATI_RAGE128_PAINT_MULTI_CLIPPED_DST],
	             (unsigned long long)d->pm4_paint_multi_explicit_pitch,
	             (unsigned long long)d->pm4_paint_multi_tiled,
	             (unsigned long long)d->pm4_paint_multi_z_valid,
	             (unsigned long long)d->pm4_paint_multi_z_overlap,
	             (unsigned long long)d->pm4_paint_multi_z_exact,
	             (unsigned long long)d->pm4_paint_multi_read_fail))
		return false;
	bool first_paint_length = true;
	for (unsigned i = 0; i < ATI_RAGE128_PM4_PAINT_MULTI_LENGTH_SLOTS; ++i) {
		if (d->pm4_paint_multi_length_count[i] == 0u)
			continue;
		if (!appendf(buf, len, &used, "%s%u:%llu",
		             first_paint_length ? "" : ",",
		             d->pm4_paint_multi_length_words[i],
		             (unsigned long long)d->pm4_paint_multi_length_count[i]))
			return false;
		first_paint_length = false;
	}
	if (!appendf(buf, len, &used, "],drop:%llu,dt:[",
	             (unsigned long long)d->pm4_paint_multi_length_dropped))
		return false;
	bool first_paint_dt = true;
	for (unsigned i = 0; i < 16u; ++i) {
		if (d->pm4_paint_multi_dst_datatype[i] == 0u)
			continue;
		if (!appendf(buf, len, &used, "%s%u:%llu",
		             first_paint_dt ? "" : ",", i,
		             (unsigned long long)d->pm4_paint_multi_dst_datatype[i]))
			return false;
		first_paint_dt = false;
	}
	if (!appendf(buf, len, &used, "],samples:["))
		return false;
	for (unsigned i = 0; i < d->pm4_paint_multi_sample_count; ++i) {
		const AtiRage128PM4PaintMultiSample &s = d->pm4_paint_multi_samples[i];
		if (!appendf(buf, len, &used,
		             "%s%llu/%u/%08x/g%08x/p%08x/cl%08x-%08x/c%08x/"
		             "%u,%u+%ux%u/d%u@%08x:%u:t%u:v%u/"
		             "z%u@%08x:%u:t%u:o%u:e%u/v%02x",
		             i ? "," : "", (unsigned long long)s.seq, s.family,
		             s.header, s.gui, s.pitch_offset, s.clip_tl, s.clip_br,
		             s.color,
		             s.x, s.y, s.width, s.height, s.dst_datatype,
		             s.dst_base, s.dst_pitch, s.dst_tiled, s.dst_valid,
		             s.z_valid, s.z_base, s.z_pitch, s.z_tiled,
		             s.z_overlap, s.z_exact, s.raw_valid))
			return false;
	}
	if (!appendf(buf, len, &used,
	             "]} depthclear={enabled:%u,accepted:%llu,excluded:%llu,"
	             "reasons:{layout:%llu,state:%llu,gui:%llu,descriptor:%llu,"
	             "clip:%llu,color:%llu,rect:%llu,sink:%llu}}",
	             d->pm4_depth_clear_enabled ? 1u : 0u,
	             (unsigned long long)d->pm4_depth_clear_accepted,
	             (unsigned long long)d->pm4_depth_clear_rejected,
	             (unsigned long long)d->pm4_depth_clear_reject_reason[
	                 ATI_RAGE128_DEPTH_CLEAR_REJECT_LAYOUT],
	             (unsigned long long)d->pm4_depth_clear_reject_reason[
	                 ATI_RAGE128_DEPTH_CLEAR_REJECT_STATE],
	             (unsigned long long)d->pm4_depth_clear_reject_reason[
	                 ATI_RAGE128_DEPTH_CLEAR_REJECT_GUI],
	             (unsigned long long)d->pm4_depth_clear_reject_reason[
	                 ATI_RAGE128_DEPTH_CLEAR_REJECT_DESCRIPTOR],
	             (unsigned long long)d->pm4_depth_clear_reject_reason[
	                 ATI_RAGE128_DEPTH_CLEAR_REJECT_CLIP],
	             (unsigned long long)d->pm4_depth_clear_reject_reason[
	                 ATI_RAGE128_DEPTH_CLEAR_REJECT_COLOR],
	             (unsigned long long)d->pm4_depth_clear_reject_reason[
	                 ATI_RAGE128_DEPTH_CLEAR_REJECT_RECT],
	             (unsigned long long)d->pm4_depth_clear_reject_reason[
	                 ATI_RAGE128_DEPTH_CLEAR_REJECT_SINK]))
		return false;
	if (!appendf(buf, len, &used,
	             " pm4_ib={high:%u,hist:[",
	             d->pm4_indsize_high_water))
		return false;
	bool first_indsize = true;
	for (uint32_t i = 0; i < ATI_RAGE128_PM4_INDSIZE_HIST_SLOTS; ++i) {
		if (d->pm4_indsize_hist_count[i] == 0u)
			continue;
		if (!appendf(buf, len, &used, "%s%u:%llu",
		             first_indsize ? "" : ",",
		             d->pm4_indsize_hist_size[i],
		             (unsigned long long)d->pm4_indsize_hist_count[i]))
			return false;
		first_indsize = false;
	}
	if (!appendf(buf, len, &used,
	             "],dropped:%llu} malformed_reasons={invalid_size:%llu,"
	             "wrap:%llu,packet:%llu} first_packet_overrun="
	             "%u/%u/%u/%08x/%u/%u",
	             (unsigned long long)d->pm4_indsize_hist_dropped,
	             (unsigned long long)d->pm4_malformed_invalid_size,
	             (unsigned long long)d->pm4_malformed_wrap,
	             (unsigned long long)d->pm4_malformed_packet,
	             d->pm4_first_packet_overrun_valid ? 1u : 0u,
	             d->pm4_first_packet_overrun_indsize,
	             d->pm4_first_packet_overrun_cursor,
	             d->pm4_first_packet_overrun_header,
	             d->pm4_first_packet_overrun_words,
	             d->pm4_first_packet_overrun_remaining))
		return false;
	uint64_t hostdata64_rejected = 0u;
	for (unsigned reason = 0u; reason < ATI_RAGE128_HOSTDATA64_REJECT_REASONS;
	     ++reason)
		hostdata64_rejected += d->pm4_hostdata64_reject_reason[reason];
	if (!appendf(buf, len, &used,
	             " hostdata_state=%u/%08x/p%u"
	             " hostdata_reasons={layout:%llu,state:%llu,gui:%llu,"
	             "geometry:%llu,read:%llu,sink:%llu}"
	             " hostdata64={total:%llu,accepted:%llu,rejected:%llu,"
	             "conserve:%u,reasons:%llu/%llu/%llu/%llu/%llu/%llu/%llu/%llu}",
	             d->pm4_dp_datatype_valid ? 1u : 0u,
	             d->pm4_dp_datatype,
	             d->pm4_dp_datatype_provenance,
	             (unsigned long long)d->pm4_2d_hostdata_reject_reason[
	                 ATI_RAGE128_HOSTDATA_REJECT_LAYOUT],
	             (unsigned long long)d->pm4_2d_hostdata_reject_reason[
	                 ATI_RAGE128_HOSTDATA_REJECT_STATE],
	             (unsigned long long)d->pm4_2d_hostdata_reject_reason[
	                 ATI_RAGE128_HOSTDATA_REJECT_GUI],
	             (unsigned long long)d->pm4_2d_hostdata_reject_reason[
	                 ATI_RAGE128_HOSTDATA_REJECT_GEOMETRY],
	             (unsigned long long)d->pm4_2d_hostdata_reject_reason[
	                 ATI_RAGE128_HOSTDATA_REJECT_READ],
	             (unsigned long long)d->pm4_2d_hostdata_reject_reason[
	                 ATI_RAGE128_HOSTDATA_REJECT_SINK],
	             (unsigned long long)d->pm4_hostdata64_total,
	             (unsigned long long)d->pm4_hostdata64_accepted,
	             (unsigned long long)hostdata64_rejected,
	             d->pm4_hostdata64_total ==
	                     d->pm4_hostdata64_accepted + hostdata64_rejected
	                 ? 1u : 0u,
	             (unsigned long long)d->pm4_hostdata64_reject_reason[
	                 ATI_RAGE128_HOSTDATA64_REJECT_STATE],
	             (unsigned long long)d->pm4_hostdata64_reject_reason[
	                 ATI_RAGE128_HOSTDATA64_REJECT_GUI],
	             (unsigned long long)d->pm4_hostdata64_reject_reason[
	                 ATI_RAGE128_HOSTDATA64_REJECT_SHAPE],
	             (unsigned long long)d->pm4_hostdata64_reject_reason[
	                 ATI_RAGE128_HOSTDATA64_REJECT_PITCH],
	             (unsigned long long)d->pm4_hostdata64_reject_reason[
	                 ATI_RAGE128_HOSTDATA64_REJECT_TILE],
	             (unsigned long long)d->pm4_hostdata64_reject_reason[
	                 ATI_RAGE128_HOSTDATA64_REJECT_BOUNDS],
	             (unsigned long long)d->pm4_hostdata64_reject_reason[
	                 ATI_RAGE128_HOSTDATA64_REJECT_READ],
	             (unsigned long long)d->pm4_hostdata64_reject_reason[
	                 ATI_RAGE128_HOSTDATA64_REJECT_SINK]))
		return false;
	const uint64_t hostdata2058_kept = d->pm4_hostdata2058_reject_total <
	        ATI_RAGE128_PM4_HOSTDATA2058_REJECT_SAMPLES
	    ? d->pm4_hostdata2058_reject_total
	    : ATI_RAGE128_PM4_HOSTDATA2058_REJECT_SAMPLES;
	/* Small callers rely on the historical 8-KiB suffix. Detailed packet
	 * evidence follows the existing large-buffer telemetry convention instead
	 * of silently truncating unrelated counters. */
	if (len >= 16384u && !appendf(buf, len, &used,
	        " hostdata2058reject={total:%llu,keep:%llu,over:%llu,"
	        "linear:%llu/%llu/%llu/%llu/%llu,samples:[",
	        (unsigned long long)d->pm4_hostdata2058_reject_total,
	        (unsigned long long)hostdata2058_kept,
	        (unsigned long long)d->pm4_hostdata2058_reject_overwritten,
	        (unsigned long long)d->pm4_linear32x128_considered,
	        (unsigned long long)d->pm4_linear32x128_predicate_match,
	        (unsigned long long)d->pm4_linear32x128_executed,
	        (unsigned long long)d->pm4_linear32x128_sink_write,
	        (unsigned long long)d->pm4_linear32x128_history_append))
		return false;
	const uint64_t hostdata2058_first = d->pm4_hostdata2058_reject_total >
	        ATI_RAGE128_PM4_HOSTDATA2058_REJECT_SAMPLES
	    ? d->pm4_hostdata2058_reject_total -
	          ATI_RAGE128_PM4_HOSTDATA2058_REJECT_SAMPLES
	    : 0u;
	for (uint64_t ordinal = hostdata2058_first; len >= 16384u &&
	     ordinal < d->pm4_hostdata2058_reject_total; ++ordinal) {
		const AtiRage128PM4Hostdata2058RejectSample &s =
		    d->pm4_hostdata2058_reject_samples[ordinal %
		        ATI_RAGE128_PM4_HOSTDATA2058_REJECT_SAMPLES];
		if (!appendf(buf, len, &used,
		        "%s%llu/st%u/h%08x/w%u/v%03x/dt%u.%08x.p%u/"
		        "raw[%08x.%08x.%08x.%08x.%08x.%08x.%08x.%08x.%08x]",
		        ordinal == hostdata2058_first ? "" : ",",
		        (unsigned long long)s.seq, (unsigned)s.reject_stage,
		        s.header, s.packet_words, (unsigned)s.raw_valid,
		        (unsigned)s.dp_datatype_valid, s.dp_datatype,
		        (unsigned)s.dp_datatype_provenance,
		        s.setup[0], s.setup[1], s.setup[2], s.setup[3], s.setup[4],
		        s.setup[5], s.setup[6], s.setup[7], s.setup[8]))
			return false;
	}
	if (len >= 16384u && !appendf(buf, len, &used, "]}"))
		return false;
	const uint64_t hostdata8202_kept = d->pm4_hostdata8202_reject_total <
	        ATI_RAGE128_PM4_HOSTDATA8202_REJECT_SAMPLES
	    ? d->pm4_hostdata8202_reject_total
	    : ATI_RAGE128_PM4_HOSTDATA8202_REJECT_SAMPLES;
	if (len >= 16384u && !appendf(buf, len, &used,
	        " hostdata8202reject={total:%llu,keep:%llu,over:%llu,"
	        "tiled256x64:%llu/%llu/%llu/%llu/%llu,samples:[",
	        (unsigned long long)d->pm4_hostdata8202_reject_total,
	        (unsigned long long)hostdata8202_kept,
	        (unsigned long long)d->pm4_hostdata8202_reject_overwritten,
	        (unsigned long long)d->pm4_tiled256x64_considered,
	        (unsigned long long)d->pm4_tiled256x64_predicate_match,
	        (unsigned long long)d->pm4_tiled256x64_executed,
	        (unsigned long long)d->pm4_tiled256x64_sink_write,
	        (unsigned long long)d->pm4_tiled256x64_history_append))
		return false;
	const uint64_t hostdata8202_first = d->pm4_hostdata8202_reject_total >
	        ATI_RAGE128_PM4_HOSTDATA8202_REJECT_SAMPLES
	    ? d->pm4_hostdata8202_reject_total - ATI_RAGE128_PM4_HOSTDATA8202_REJECT_SAMPLES
	    : 0u;
	for (uint64_t ordinal = hostdata8202_first; len >= 16384u &&
	     ordinal < d->pm4_hostdata8202_reject_total; ++ordinal) {
		const AtiRage128PM4Hostdata8202RejectSample &s =
		    d->pm4_hostdata8202_reject_samples[ordinal %
		        ATI_RAGE128_PM4_HOSTDATA8202_REJECT_SAMPLES];
		if (!appendf(buf, len, &used,
		        "%s%llu/st%u/h%08x/w%u/v%03x/dt%u.%08x.p%u/"
		        "dec%u/b%08x/p%u/t%u/r%u,%u+%ux%u/n%u/"
		        "raw[%08x.%08x.%08x.%08x.%08x.%08x.%08x.%08x.%08x]",
		        ordinal == hostdata8202_first ? "" : ",",
		        (unsigned long long)s.seq, (unsigned)s.reject_stage, s.header,
		        s.packet_words, (unsigned)s.raw_valid,
		        (unsigned)s.dp_datatype_valid, s.dp_datatype,
		        (unsigned)s.dp_datatype_provenance, (unsigned)s.decoded_valid,
		        s.base, s.pitch, (unsigned)s.tiled, (unsigned)s.x, (unsigned)s.y,
		        (unsigned)s.width, (unsigned)s.height, s.raster_word_count,
		        s.setup[0], s.setup[1], s.setup[2], s.setup[3], s.setup[4],
		        s.setup[5], s.setup[6], s.setup[7], s.setup[8]))
			return false;
	}
	if (len >= 16384u && !appendf(buf, len, &used, "]}"))
		return false;
	uint64_t hostdata32_rejected = 0u;
	for (unsigned reason = 0u; reason < ATI_RAGE128_HOSTDATA32_REJECT_REASONS;
	     ++reason)
		hostdata32_rejected += d->pm4_hostdata32_reject_reason[reason];
	if (d->pm4_hostdata32_total != 0u && len >= 16384u && !appendf(buf, len, &used,
	        " hostdata32={total:%llu,accepted:%llu,rejected:%llu,conserve:%u,"
	        "reasons:%llu/%llu/%llu/%llu/%llu/%llu/%llu/%llu/%llu}",
	        (unsigned long long)d->pm4_hostdata32_total,
	        (unsigned long long)d->pm4_hostdata32_accepted,
	        (unsigned long long)hostdata32_rejected,
	        d->pm4_hostdata32_total ==
	                d->pm4_hostdata32_accepted + hostdata32_rejected ? 1u : 0u,
	        (unsigned long long)d->pm4_hostdata32_reject_reason[0],
	        (unsigned long long)d->pm4_hostdata32_reject_reason[1],
	        (unsigned long long)d->pm4_hostdata32_reject_reason[2],
	        (unsigned long long)d->pm4_hostdata32_reject_reason[3],
	        (unsigned long long)d->pm4_hostdata32_reject_reason[4],
	        (unsigned long long)d->pm4_hostdata32_reject_reason[5],
	        (unsigned long long)d->pm4_hostdata32_reject_reason[6],
	        (unsigned long long)d->pm4_hostdata32_reject_reason[7],
	        (unsigned long long)d->pm4_hostdata32_reject_reason[8]))
		return false;
	uint64_t hostdata_hist_sum[4] = {};
	for (unsigned i = 0u; i < d->pm4_hostdata94_length_count; ++i) {
		hostdata_hist_sum[0] += d->pm4_hostdata94_lengths[i].observed;
		hostdata_hist_sum[1] += d->pm4_hostdata94_lengths[i].accepted;
		hostdata_hist_sum[2] += d->pm4_hostdata94_lengths[i].layout_rejected;
		hostdata_hist_sum[3] += d->pm4_hostdata94_lengths[i].other;
	}
	const bool hostdata_outcomes_conserve = d->pm4_hostdata94_observed ==
	    d->pm4_hostdata94_accepted + d->pm4_hostdata94_layout_rejected +
	        d->pm4_hostdata94_other;
	const bool hostdata_hist_conserves =
	    hostdata_hist_sum[0] + d->pm4_hostdata94_hist_overflow[0] ==
	        d->pm4_hostdata94_observed &&
	    hostdata_hist_sum[1] + d->pm4_hostdata94_hist_overflow[1] ==
	        d->pm4_hostdata94_accepted &&
	    hostdata_hist_sum[2] + d->pm4_hostdata94_hist_overflow[2] ==
	        d->pm4_hostdata94_layout_rejected &&
	    hostdata_hist_sum[3] + d->pm4_hostdata94_hist_overflow[3] ==
	        d->pm4_hostdata94_other;
	const bool hostdata_general_conserves = d->pm4_hostdata94_general_total ==
	    (uint64_t)d->pm4_hostdata94_general_sample_count +
	        d->pm4_hostdata94_general_duplicate +
	        d->pm4_hostdata94_general_overflow;
	const bool hostdata_candidate_conserves = d->pm4_hostdata94_candidate_total ==
	    (uint64_t)d->pm4_hostdata94_candidate_sample_count +
	        d->pm4_hostdata94_candidate_duplicate +
	        d->pm4_hostdata94_candidate_overflow;
	if (!appendf(buf, len, &used,
	             " hostdata94={total:%llu/%llu/%llu/%llu,conserve:%u,"
	             "hist_sum:%llu/%llu/%llu/%llu,hist_conserve:%u,"
	             "hist_overflow:%llu/%llu/%llu/%llu,read_fail:%llu,"
	             "sample:%u/%llu,general:%llu/%u/%llu/%llu/c%u,"
	             "candidate:%llu/%u/%llu/%llu/c%u,hist:[",
	             (unsigned long long)d->pm4_hostdata94_observed,
	             (unsigned long long)d->pm4_hostdata94_accepted,
	             (unsigned long long)d->pm4_hostdata94_layout_rejected,
	             (unsigned long long)d->pm4_hostdata94_other,
	             hostdata_outcomes_conserve ? 1u : 0u,
	             (unsigned long long)hostdata_hist_sum[0],
	             (unsigned long long)hostdata_hist_sum[1],
	             (unsigned long long)hostdata_hist_sum[2],
	             (unsigned long long)hostdata_hist_sum[3],
	             hostdata_hist_conserves ? 1u : 0u,
	             (unsigned long long)d->pm4_hostdata94_hist_overflow[0],
	             (unsigned long long)d->pm4_hostdata94_hist_overflow[1],
	             (unsigned long long)d->pm4_hostdata94_hist_overflow[2],
	             (unsigned long long)d->pm4_hostdata94_hist_overflow[3],
	             (unsigned long long)d->pm4_hostdata94_read_failures,
	             (unsigned)d->pm4_hostdata94_layout_sample_count,
	             (unsigned long long)d->pm4_hostdata94_layout_sample_overflow,
	             (unsigned long long)d->pm4_hostdata94_general_total,
	             (unsigned)d->pm4_hostdata94_general_sample_count,
	             (unsigned long long)d->pm4_hostdata94_general_duplicate,
	             (unsigned long long)d->pm4_hostdata94_general_overflow,
	             hostdata_general_conserves ? 1u : 0u,
	             (unsigned long long)d->pm4_hostdata94_candidate_total,
	             (unsigned)d->pm4_hostdata94_candidate_sample_count,
	             (unsigned long long)d->pm4_hostdata94_candidate_duplicate,
	             (unsigned long long)d->pm4_hostdata94_candidate_overflow,
	             hostdata_candidate_conserves ? 1u : 0u))
		return false;
	for (unsigned i = 0u; i < d->pm4_hostdata94_length_count; ++i) {
		const AtiRage128PM4HostdataLength &h = d->pm4_hostdata94_lengths[i];
		if (!appendf(buf, len, &used,
		        "%s%u:%llu/%llu/%llu/%llu/s%llu-%llu/r%04x",
		        i ? "," : "", h.packet_words,
		        (unsigned long long)h.observed,
		        (unsigned long long)h.accepted,
		        (unsigned long long)h.layout_rejected,
		        (unsigned long long)h.other,
		        (unsigned long long)h.first_seq,
		        (unsigned long long)h.last_seq, (unsigned)h.reason_mask))
			return false;
	}
	if (!appendf(buf, len, &used, "],samples:["))
		return false;
	for (unsigned i = 0u; i < d->pm4_hostdata94_layout_sample_count; ++i) {
		const unsigned slot = i < d->pm4_hostdata94_general_sample_count ? i :
		    ATI_RAGE128_PM4_HOSTDATA_GENERAL_SAMPLES +
		        i - d->pm4_hostdata94_general_sample_count;
		const AtiRage128PM4HostdataLayoutSample &s =
		    d->pm4_hostdata94_layout_samples[slot];
			if (!appendf(buf, len, &used,
			        "%s%llu/h%u.%08x/w%u/v%03x/body%016llx.n%u.%u/%u.f%u/"
			        "payload%016llx.n%u.%u/%u.f%u/"
		        "setup%u.layout%u.rs%u.cand%u.pred%u/g%08x/d%08x/cl%08x-%08x/xy%08x/wh%08x/"
		        "count%u.%u/dt%08x/base%08x/p%u/t%u/"
		        "rect%u,%u+%ux%u/ext%08llx-%08llx/overlap%u/r%04x/raw[",
		        i ? "," : "", (unsigned long long)s.seq,
		        (unsigned)s.header_valid, s.header, s.packet_words,
		        (unsigned)s.raw_valid,
			        (unsigned long long)s.body_hash, s.body_nonzero,
			        s.body_words_read, s.packet_words > 0u ? s.packet_words - 1u : 0u,
			        s.body_read_failures, (unsigned long long)s.payload_hash,
			        s.payload_nonzero, s.payload_words_read,
			        s.raster_word_count, s.payload_read_failures,
		        (unsigned)s.setup_valid, (unsigned)s.conditional_layout,
		        (unsigned)s.raster_start,
		        (unsigned)s.candidate, (unsigned)s.predicted_valid,
		        s.gui, s.descriptor,
		        s.clip_top_left, s.clip_bottom_right, s.xy, s.wh,
		        s.raster_word_count, s.expected_raster_word_count,
		        s.dp_datatype, s.predicted_base, s.predicted_pitch,
		        (unsigned)s.tiled, (unsigned)s.predicted_x,
		        (unsigned)s.predicted_y, (unsigned)s.predicted_width,
		        (unsigned)s.predicted_height,
		        (unsigned long long)s.predicted_extent_begin,
		        (unsigned long long)s.predicted_extent_end,
		        (unsigned)s.texture_offset_overlap, (unsigned)s.reason_mask))
			return false;
		for (unsigned word = 0u; word < ATI_RAGE128_PM4_HOSTDATA_PREFIX_WORDS;
		     ++word)
			if (!appendf(buf, len, &used, "%s%08x", word ? "." : "",
			        s.payload[word]))
				return false;
		if (!appendf(buf, len, &used, "]"))
			return false;
	}
	/* These raw ledgers are intentionally verbose. Emit them only after either
	 * instrument fires so an unrelated 8-KiB access-ring report does not lose
	 * its newest entries to empty ATI texture sections. */
	if (d->pm4_hostdata94_large_total != 0u ||
	    d->pm4_hostdata94_tail522_total != 0u) {
	const uint64_t large_retained = d->pm4_hostdata94_large_total <
	        ATI_RAGE128_PM4_HOSTDATA_LARGE_SAMPLES
	    ? d->pm4_hostdata94_large_total
	    : ATI_RAGE128_PM4_HOSTDATA_LARGE_SAMPLES;
	const unsigned large_first = d->pm4_hostdata94_large_total >
	        ATI_RAGE128_PM4_HOSTDATA_LARGE_SAMPLES
	    ? (unsigned)(d->pm4_hostdata94_large_total %
	          ATI_RAGE128_PM4_HOSTDATA_LARGE_SAMPLES)
	    : 0u;
	const uint64_t large_displayed = large_retained <
	        ATI_RAGE128_PM4_HOSTDATA_LARGE_FORMAT_SAMPLES
	    ? large_retained : ATI_RAGE128_PM4_HOSTDATA_LARGE_FORMAT_SAMPLES;
	if (!appendf(buf, len, &used,
	        "],large:{t%llu/keep%llu/show%llu/over%llu/c%u/samples:[",
	        (unsigned long long)d->pm4_hostdata94_large_total,
	        (unsigned long long)large_retained,
	        (unsigned long long)large_displayed,
	        (unsigned long long)d->pm4_hostdata94_large_overwritten,
	        d->pm4_hostdata94_large_total ==
	                large_retained + d->pm4_hostdata94_large_overwritten
	            ? 1u : 0u))
		return false;
	/* Print the oldest retained prefix. This keeps early positive controls visible
	 * until the ring itself overwrites them; keep/show makes omitted suffixes explicit. */
	for (uint64_t item = 0u; item < large_displayed; ++item) {
		const AtiRage128PM4HostdataLayoutSample &s =
		    d->pm4_hostdata94_large_samples[
		        (large_first + (unsigned)item) %
		            ATI_RAGE128_PM4_HOSTDATA_LARGE_SAMPLES];
		if (!appendf(buf, len, &used,
		        "%s%llu/h%08x/w%u/v%03x/setup%u/g%08x/d%08x/xy%08x/"
		        "wh%08x/count%u/base%08x/p%u/t%u/rect%u,%u+%ux%u/"
		        "ext%08llx-%08llx/payload%016llx.n%u.%u/%u.f%u/raw[",
		        item ? "," : "", (unsigned long long)s.seq, s.header,
		        s.packet_words, (unsigned)s.raw_valid, (unsigned)s.setup_valid,
		        s.gui, s.descriptor, s.xy, s.wh, s.raster_word_count,
		        s.predicted_base, s.predicted_pitch, (unsigned)s.tiled,
		        (unsigned)s.predicted_x, (unsigned)s.predicted_y,
		        (unsigned)s.predicted_width, (unsigned)s.predicted_height,
		        (unsigned long long)s.predicted_extent_begin,
		        (unsigned long long)s.predicted_extent_end,
		        (unsigned long long)s.payload_hash, s.payload_nonzero,
		        s.payload_words_read, s.raster_word_count,
		        s.payload_read_failures))
			return false;
		for (unsigned word = 0u; word < ATI_RAGE128_PM4_HOSTDATA_PREFIX_WORDS;
		     ++word)
			if (!appendf(buf, len, &used, "%s%08x", word ? "." : "",
			        s.payload[word]))
				return false;
		if (!appendf(buf, len, &used, "]"))
			return false;
	}
	const uint64_t tail522_retained = d->pm4_hostdata94_tail522_total <
	        ATI_RAGE128_PM4_HOSTDATA_TAIL522_SAMPLES
	    ? d->pm4_hostdata94_tail522_total
	    : ATI_RAGE128_PM4_HOSTDATA_TAIL522_SAMPLES;
	const unsigned tail522_first = d->pm4_hostdata94_tail522_total >
	        ATI_RAGE128_PM4_HOSTDATA_TAIL522_SAMPLES
	    ? (unsigned)(d->pm4_hostdata94_tail522_total %
	          ATI_RAGE128_PM4_HOSTDATA_TAIL522_SAMPLES)
	    : 0u;
	const uint64_t tail522_displayed = tail522_retained <
	        ATI_RAGE128_PM4_HOSTDATA_TAIL522_FORMAT_SAMPLES
	    ? tail522_retained : ATI_RAGE128_PM4_HOSTDATA_TAIL522_FORMAT_SAMPLES;
	if (!appendf(buf, len, &used,
	        "]},tail522:{t%llu/keep%llu/show%llu/over%llu/c%u/samples:[",
	        (unsigned long long)d->pm4_hostdata94_tail522_total,
	        (unsigned long long)tail522_retained,
	        (unsigned long long)tail522_displayed,
	        (unsigned long long)d->pm4_hostdata94_tail522_overwritten,
	        d->pm4_hostdata94_tail522_total ==
	                tail522_retained + d->pm4_hostdata94_tail522_overwritten
	            ? 1u : 0u))
		return false;
	for (uint64_t item = 0u; item < tail522_displayed; ++item) {
		const AtiRage128PM4HostdataLayoutSample &s =
		    d->pm4_hostdata94_tail522_samples[
		        (tail522_first + (unsigned)item) %
		            ATI_RAGE128_PM4_HOSTDATA_TAIL522_SAMPLES];
		if (!appendf(buf, len, &used,
		        "%s%llu/h%08x/w%u/v%03x/setup%u/g%08x/d%08x/xy%08x/"
		        "wh%08x/count%u/base%08x/p%u/t%u/rect%u,%u+%ux%u/"
		        "ext%08llx-%08llx/payload%016llx.n%u.%u/%u.f%u/raw[",
		        item ? "," : "", (unsigned long long)s.seq, s.header,
		        s.packet_words, (unsigned)s.raw_valid, (unsigned)s.setup_valid,
		        s.gui, s.descriptor, s.xy, s.wh, s.raster_word_count,
		        s.predicted_base, s.predicted_pitch, (unsigned)s.tiled,
		        (unsigned)s.predicted_x, (unsigned)s.predicted_y,
		        (unsigned)s.predicted_width, (unsigned)s.predicted_height,
		        (unsigned long long)s.predicted_extent_begin,
		        (unsigned long long)s.predicted_extent_end,
		        (unsigned long long)s.payload_hash, s.payload_nonzero,
		        s.payload_words_read, s.raster_word_count,
		        s.payload_read_failures))
			return false;
		for (unsigned word = 0u; word < ATI_RAGE128_PM4_HOSTDATA_PREFIX_WORDS;
		     ++word)
			if (!appendf(buf, len, &used, "%s%08x", word ? "." : "",
			        s.payload[word]))
				return false;
		if (!appendf(buf, len, &used, "]"))
			return false;
	}
	if (!appendf(buf, len, &used, "]}}"))
		return false;
	} else if (!appendf(buf, len, &used, "]}")) {
		return false;
	}
	/* Keep unrelated small FormatStats callers byte-for-byte stable. The raw
	 * packet ledger is intentionally verbose and exists only after it fires. */
	if (d->pm4_lower_hostdata_total[0] != 0u ||
	    d->pm4_lower_hostdata_total[1] != 0u) {
	if (!appendf(buf, len, &used, " lower94={"))
		return false;
	for (unsigned family = 0u; family < ATI_RAGE128_LOWER_HOSTDATA_FAMILIES;
	     ++family) {
		const uint64_t retained = d->pm4_lower_hostdata_total[family] <
		        ATI_RAGE128_LOWER_HOSTDATA_RING_SLOTS
		    ? d->pm4_lower_hostdata_total[family]
		    : ATI_RAGE128_LOWER_HOSTDATA_RING_SLOTS;
		uint64_t disposition_sum = 0u;
		for (unsigned disposition = 0u;
		     disposition < ATI_RAGE128_LOWER_DISPOSITIONS; ++disposition)
			disposition_sum +=
			    d->pm4_lower_hostdata_disposition[family][disposition];
		const bool pending = d->pm4_lower_hostdata_pending &&
		    d->pm4_lower_hostdata_pending_family == family;
		if (!appendf(buf, len, &used,
		        "%sf%u:t%llu/c%llu/r%llu/keep%llu/over%llu/"
		        "disp%llu.%llu.%llu.%llu.%llu.%llu/p%u/rc%u/sc%u/dc%u",
		        family ? "," : "", family,
		        (unsigned long long)d->pm4_lower_hostdata_total[family],
		        (unsigned long long)d->pm4_lower_hostdata_complete[family],
		        (unsigned long long)d->pm4_lower_hostdata_read_fail[family],
		        (unsigned long long)retained,
		        (unsigned long long)d->pm4_lower_hostdata_overwritten[family],
		        (unsigned long long)d->pm4_lower_hostdata_disposition[family][0],
		        (unsigned long long)d->pm4_lower_hostdata_disposition[family][1],
		        (unsigned long long)d->pm4_lower_hostdata_disposition[family][2],
		        (unsigned long long)d->pm4_lower_hostdata_disposition[family][3],
		        (unsigned long long)d->pm4_lower_hostdata_disposition[family][4],
		        (unsigned long long)d->pm4_lower_hostdata_disposition[family][5],
		        pending ? 1u : 0u,
		        d->pm4_lower_hostdata_total[family] ==
		                d->pm4_lower_hostdata_complete[family] +
		                    d->pm4_lower_hostdata_read_fail[family]
		            ? 1u : 0u,
		        d->pm4_lower_hostdata_total[family] ==
		                retained + d->pm4_lower_hostdata_overwritten[family]
		            ? 1u : 0u,
		        d->pm4_lower_hostdata_total[family] ==
		                disposition_sum + (pending ? 1u : 0u)
		            ? 1u : 0u))
			return false;
	}
	const uint64_t tex_retained = d->pm4_lower_tex_write_total <
	        ATI_RAGE128_LOWER_TEX_WRITE_SLOTS
	    ? d->pm4_lower_tex_write_total : ATI_RAGE128_LOWER_TEX_WRITE_SLOTS;
	const unsigned tex_first = d->pm4_lower_tex_write_total >
	        ATI_RAGE128_LOWER_TEX_WRITE_SLOTS
	    ? (unsigned)(d->pm4_lower_tex_write_total % ATI_RAGE128_LOWER_TEX_WRITE_SLOTS)
	    : 0u;
	if (!appendf(buf, len, &used, ",tex:%llu/%llu/%llu/c%u}",
	        (unsigned long long)d->pm4_lower_tex_write_total,
	        (unsigned long long)tex_retained,
	        (unsigned long long)d->pm4_lower_tex_write_overwritten,
	        d->pm4_lower_tex_write_total ==
	                tex_retained + d->pm4_lower_tex_write_overwritten
	            ? 1u : 0u))
		return false;
	(void)tex_first;
	}
	const uint64_t c208_join_sum =
	    d->pm4_c208_join_outcome[ATI_RAGE128_C208_JOINED] +
	    d->pm4_c208_join_outcome[ATI_RAGE128_C208_NO_PRECEDING] +
	    d->pm4_c208_join_outcome[ATI_RAGE128_C208_INVALID_CANDIDATE] +
	    d->pm4_c208_join_outcome[ATI_RAGE128_C208_AMBIGUOUS];
	uint64_t c208_state_sum = 0u;
	for (unsigned i = 0u; i < ATI_RAGE128_C208_STATE_REJECT_REASONS; ++i)
		c208_state_sum += d->pm4_c208_state_rejected[i];
	if (!appendf(buf, len, &used,
	             " c208={candidates:%llu,retained:%llu,overwrite:%llu,drop:%llu,"
	             "payload:%llu/%llu/%llu,bases:%u/%llu,draws:%llu/%llu/%llu,"
	             "seen_conserve:%u,state:%llu/%llu/%llu/%llu/%llu/%llu,"
	             "outcomes:%llu/%llu/%llu/%llu/%llu,conserve:%u,"
	             "future:%llu,superseded:%llu,age:%llu/%llu,joined_bases:%u/%llu,ring:[",
	             (unsigned long long)d->pm4_c208_total,
	             (unsigned long long)(d->pm4_c208_total < ATI_RAGE128_C208_HISTORY_SLOTS
	                 ? d->pm4_c208_total : ATI_RAGE128_C208_HISTORY_SLOTS),
	             (unsigned long long)d->pm4_c208_overwritten,
	             (unsigned long long)d->pm4_c208_dropped,
	             (unsigned long long)d->pm4_c208_nonzero,
	             (unsigned long long)d->pm4_c208_zero,
	             (unsigned long long)d->pm4_c208_read_fail,
	             (unsigned)d->pm4_c208_distinct_base_count,
	             (unsigned long long)d->pm4_c208_distinct_base_overflow,
	             (unsigned long long)d->pm4_c208_draw_seen,
	             (unsigned long long)d->pm4_c208_draw_total,
	             (unsigned long long)c208_state_sum,
	             d->pm4_c208_draw_seen == d->pm4_c208_draw_total + c208_state_sum
	                 ? 1u : 0u,
	             (unsigned long long)d->pm4_c208_state_rejected[0],
	             (unsigned long long)d->pm4_c208_state_rejected[1],
	             (unsigned long long)d->pm4_c208_state_rejected[2],
	             (unsigned long long)d->pm4_c208_state_rejected[3],
	             (unsigned long long)d->pm4_c208_state_rejected[4],
	             (unsigned long long)d->pm4_c208_state_rejected[5],
	             (unsigned long long)d->pm4_c208_join_outcome[ATI_RAGE128_C208_JOINED],
	             (unsigned long long)d->pm4_c208_join_outcome[ATI_RAGE128_C208_NO_PRECEDING],
	             (unsigned long long)d->pm4_c208_join_outcome[ATI_RAGE128_C208_INVALID_STATE],
	             (unsigned long long)d->pm4_c208_join_outcome[ATI_RAGE128_C208_INVALID_CANDIDATE],
	             (unsigned long long)d->pm4_c208_join_outcome[ATI_RAGE128_C208_AMBIGUOUS],
	             c208_join_sum == d->pm4_c208_draw_total ? 1u : 0u,
	             (unsigned long long)d->pm4_c208_future_only,
	             (unsigned long long)d->pm4_c208_superseded,
	             (unsigned long long)d->pm4_c208_join_age_total,
	             (unsigned long long)d->pm4_c208_join_age_max,
	             (unsigned)d->pm4_c208_joined_base_count,
	             (unsigned long long)d->pm4_c208_joined_base_overflow))
		return false;
	const uint64_t c208_retained = d->pm4_c208_total < ATI_RAGE128_C208_HISTORY_SLOTS
	    ? d->pm4_c208_total : ATI_RAGE128_C208_HISTORY_SLOTS;
	const unsigned c208_first = d->pm4_c208_total > ATI_RAGE128_C208_HISTORY_SLOTS
	    ? (unsigned)(d->pm4_c208_total % ATI_RAGE128_C208_HISTORY_SLOTS) : 0u;
	for (uint64_t i = 0u; i < c208_retained; ++i) {
		const AtiRage128C208Candidate &c = d->pm4_c208_history[
		    (c208_first + (unsigned)i) % ATI_RAGE128_C208_HISTORY_SLOTS];
		if (!appendf(buf, len, &used,
		        "%s%llu/d%08x/b%08x/p%u/t%u/e%08llx-%08llx/"
		        "h%016llx/n%u/r%u.%u.f%u",
		        i ? "," : "", (unsigned long long)c.seq, c.descriptor, c.base,
		        c.pitch_pixels, (unsigned)c.tiled,
		        (unsigned long long)c.extent_begin,
		        (unsigned long long)c.extent_end,
		        (unsigned long long)c.payload_hash, c.payload_nonzero,
		        c.payload_words_read, (unsigned)c.read_complete, c.read_failures))
			return false;
	}
	if (!appendf(buf, len, &used, "],joins:["))
		return false;
	const uint64_t join_retained = d->pm4_c208_join_event_total <
	        ATI_RAGE128_C208_JOIN_SAMPLES
	    ? d->pm4_c208_join_event_total : ATI_RAGE128_C208_JOIN_SAMPLES;
	const unsigned join_first = d->pm4_c208_join_event_total >
	        ATI_RAGE128_C208_JOIN_SAMPLES
	    ? (unsigned)(d->pm4_c208_join_event_total % ATI_RAGE128_C208_JOIN_SAMPLES)
	    : 0u;
	for (uint64_t i = 0u; i < join_retained; ++i) {
		const AtiRage128C208JoinEvent &e = d->pm4_c208_join_events[
		    (join_first + (unsigned)i) % ATI_RAGE128_C208_JOIN_SAMPLES];
		if (!appendf(buf, len, &used,
		        "%s%llu/t%llu/c%llu/b%08x/e%08llx-%08llx/o%u/a%llu/s%u/f%u/w%u",
		        i ? "," : "", (unsigned long long)e.draw_seq,
		        (unsigned long long)e.tex5_seq,
		        (unsigned long long)e.candidate_seq, e.base,
		        (unsigned long long)e.extent_begin,
		        (unsigned long long)e.extent_end, (unsigned)e.outcome,
		        (unsigned long long)e.age, e.superseded,
		        (unsigned)e.future_only, e.overwritten_at_draw))
			return false;
	}
	if (!appendf(buf, len, &used, "]}"))
		return false;
	/* The production atexit path supplies 16 KiB. Keep this summary compact and
	 * self-contained so a zero can be distinguished from an instrument that did
	 * not report. The 8 KiB legacy contract remains byte-for-byte unchanged. */
	if (len >= 16384u && d->pm4_reject_tex_considered != 0u) {
		const uint64_t rejected_retained = d->pm4_reject_tex_total <
		        ATI_RAGE128_REJECT_TEX_CANDIDATES
		    ? d->pm4_reject_tex_total : ATI_RAGE128_REJECT_TEX_CANDIDATES;
		const uint64_t rejected_expected_overwrite = d->pm4_reject_tex_total >
		        ATI_RAGE128_REJECT_TEX_CANDIDATES
		    ? d->pm4_reject_tex_total - ATI_RAGE128_REJECT_TEX_CANDIDATES : 0u;
		const uint64_t accepted_retained = d->pm4_accept_tex_total <
		        ATI_RAGE128_REJECT_TEX_CANDIDATES
		    ? d->pm4_accept_tex_total : ATI_RAGE128_REJECT_TEX_CANDIDATES;
		const uint64_t accepted_expected_overwrite = d->pm4_accept_tex_total >
		        ATI_RAGE128_REJECT_TEX_CANDIDATES
		    ? d->pm4_accept_tex_total - ATI_RAGE128_REJECT_TEX_CANDIDATES : 0u;
		const bool rejected_conserves =
		    d->pm4_reject_tex_decoded <= d->pm4_reject_tex_considered &&
		    d->pm4_reject_tex_total == d->pm4_reject_tex_decoded &&
		    d->pm4_reject_tex_overwritten == rejected_expected_overwrite;
		const bool accepted_conserves =
		    d->pm4_accept_tex_overwritten == accepted_expected_overwrite;
		const bool join_conserves =
		    d->pm4_reject_tex_fired == d->pm4_reject_tex_overlap &&
		    d->pm4_reject_tex_ambiguous <= d->pm4_reject_tex_fired;
		if (!appendf(buf, len, &used,
		        " reject_tex={r:%llu/%llu/u%llu/t%llu/k%llu/o%llu/c%u,"
		        "a:%llu/k%llu/o%llu/c%u,join:%llu/%llu/f%llu/amb%llu/"
		        "ia%llu/ir%llu/c%u,s:[",
		        (unsigned long long)d->pm4_reject_tex_considered,
		        (unsigned long long)d->pm4_reject_tex_decoded,
		        (unsigned long long)(d->pm4_reject_tex_considered -
		            d->pm4_reject_tex_decoded),
		        (unsigned long long)d->pm4_reject_tex_total,
		        (unsigned long long)rejected_retained,
		        (unsigned long long)d->pm4_reject_tex_overwritten,
		        rejected_conserves ? 1u : 0u,
		        (unsigned long long)d->pm4_accept_tex_total,
		        (unsigned long long)accepted_retained,
		        (unsigned long long)d->pm4_accept_tex_overwritten,
		        accepted_conserves ? 1u : 0u,
		        (unsigned long long)d->pm4_reject_tex_overlap,
		        (unsigned long long)d->pm4_reject_tex_no_overlap,
		        (unsigned long long)d->pm4_reject_tex_fired,
		        (unsigned long long)d->pm4_reject_tex_ambiguous,
		        (unsigned long long)d->pm4_reject_tex_accepted_intervening,
		        (unsigned long long)d->pm4_reject_tex_rejected_intervening,
		        join_conserves ? 1u : 0u))
			return false;
		const unsigned samples = d->pm4_reject_tex_join_count < 2u
		    ? d->pm4_reject_tex_join_count : 2u;
		for (unsigned i = 0u; i < samples; ++i) {
			const AtiRage128RejectedTexJoin &j = d->pm4_reject_tex_joins[i];
			if (!appendf(buf, len, &used,
			        "%s%llu>%llu/k%u/b%08x/x%08llx-%08llx/slots%03x/"
			        "n%u/i%u.%u/a%u",
			        i ? "," : "", (unsigned long long)j.candidate_seq,
			        (unsigned long long)j.trigger_seq, (unsigned)j.trigger_kind,
			        j.candidate_base,
			        (unsigned long long)j.candidate_extent_begin,
			        (unsigned long long)j.candidate_extent_end,
			        (unsigned)j.mip_overlap, (unsigned)j.matching_candidates,
			        (unsigned)j.accepted_intervening,
			        (unsigned)j.rejected_intervening, (unsigned)j.ambiguous))
				return false;
		}
		if (!appendf(buf, len, &used, "]}"))
			return false;
	}
	if (len >= 32768u && d->pm4_reject_tex_considered != 0u &&
	    !appendf(buf, len, &used,
	        " reject_tex_detail={considered:%llu,decoded:%llu,overlap:%llu,"
	        "no_overlap:%llu,ambiguous:%llu,fired:%llu,ring:%llu/%llu,joins:%u",
	        (unsigned long long)d->pm4_reject_tex_considered,
	        (unsigned long long)d->pm4_reject_tex_decoded,
	        (unsigned long long)d->pm4_reject_tex_overlap,
	        (unsigned long long)d->pm4_reject_tex_no_overlap,
	        (unsigned long long)d->pm4_reject_tex_ambiguous,
	        (unsigned long long)d->pm4_reject_tex_fired,
	        (unsigned long long)d->pm4_reject_tex_total,
	        (unsigned long long)d->pm4_reject_tex_overwritten,
	        (unsigned)d->pm4_reject_tex_join_count))
		return false;
	if (len >= 32768u && d->pm4_reject_tex_considered != 0u &&
	    d->pm4_reject_tex_join_count != 0u) {
		const AtiRage128RejectedTexJoin &j = d->pm4_reject_tex_joins[0];
		if (!appendf(buf, len, &used,
		        ",first:%llu>%llu/k%u/b%08x/m%03x/n%u/i%u.%u/a%u",
		        (unsigned long long)j.candidate_seq,
		        (unsigned long long)j.trigger_seq, (unsigned)j.trigger_kind,
		        j.candidate_base, (unsigned)j.mip_overlap,
		        (unsigned)j.matching_candidates,
		        (unsigned)j.accepted_intervening,
		        (unsigned)j.rejected_intervening, (unsigned)j.ambiguous))
			return false;
	}
	if (len >= 32768u && d->pm4_reject_tex_considered != 0u &&
	    !appendf(buf, len, &used, "}"))
		return false;
	if (!appendf(buf, len, &used,
	             " tex_pair={armed:%u,uploads:%llu,paired:%llu,unpaired:%llu,"
	             "superseded:%llu,elapsed:%u/%u,"
	             "mip:[",
	             d->pm4_texture_pair_armed ? 1u : 0u,
	             (unsigned long long)d->pm4_texture_uploads,
	             (unsigned long long)d->pm4_texture_paired,
	             (unsigned long long)d->pm4_texture_unpaired,
	             (unsigned long long)d->pm4_texture_superseded,
	             d->pm4_texture_pending.packets_elapsed,
	             d->pm4_texture_pending.words_elapsed))
		return false;
	for (unsigned i = 0; i < ATI_RAGE128_TEXTURE_PAIR_MIPS; ++i)
		if (!appendf(buf, len, &used, "%s%llu", i ? "," : "",
		             (unsigned long long)d->pm4_texture_mip_match[i]))
			return false;
	if (!appendf(buf, len, &used, "],mode_mismatch:%llu,samples:[",
	             (unsigned long long)d->pm4_texture_mode_mismatch))
		return false;
	for (unsigned i = 0; i < d->pm4_texture_pair_sample_count; ++i) {
		const AtiRage128TexturePairEvent *event =
		    &d->pm4_texture_pair_samples[i];
		if (!appendf(buf, len, &used,
		             "%s%llu>%llu/%08x-%08x/p%u/t%u/d%08x.%u/"
		             "h%016llx.n%u/s%08x/r[",
		             i ? "," : "",
		             (unsigned long long)event->upload_seq,
		             (unsigned long long)event->primitive_seq,
		             event->upload_base, event->upload_end,
		             event->upload_pitch_bytes, event->upload_tile,
		             event->dp_datatype, event->dp_datatype_provenance,
		             (unsigned long long)event->payload_hash,
		             event->payload_nonzero, event->tex_size_pitch))
			return false;
		for (unsigned mip = 0; mip < ATI_RAGE128_TEXTURE_PAIR_MIPS; ++mip)
			if (!appendf(buf, len, &used, "%s%08x", mip ? "." : "",
			             event->tex_offset[mip]))
				return false;
		if (!appendf(buf, len, &used, "]/o%03x/m%03x",
		             event->mip_overlap, event->mode_mismatch))
			return false;
	}
	if (!appendf(buf, len, &used, "]}"))
		return false;
	/* This small decision ledger precedes packet bodies so a production-sized
	 * stats buffer cannot hide whether the c0059b00 observer actually fired. */
	const uint64_t copy8_retained = d->r100_copy8_event_total < 64u
	    ? d->r100_copy8_event_total : 64u;
	const uint64_t copy8_overwritten = d->r100_copy8_event_total > 64u
	    ? d->r100_copy8_event_total - 64u : 0u;
	const unsigned copy8_first = d->r100_copy8_event_total > 64u
	    ? (unsigned)(d->r100_copy8_event_total % 64u) : 0u;
	if (!appendf(buf, len, &used, " r100_copy8=%llu/%llu/%llu "
	             "r100_copy8_events={",
	             (unsigned long long)d->r100_copy8_event_total,
	             (unsigned long long)copy8_retained,
	             (unsigned long long)copy8_overwritten))
		return false;
	for (uint64_t i = 0; i < copy8_retained; ++i) {
		const unsigned slot = (copy8_first + (unsigned)i) % 64u;
		const AtiR100Copy8Event *event = &d->r100_copy8_events[slot];
		if (!appendf(buf, len, &used,
		             "%s%llu/%u/%08x/g%u/e%u%u/f%u/%u,%u>%u,%u+%ux%u",
		             i != 0u ? "," : "",
		             (unsigned long long)event->seq,
		             (unsigned)event->decision, event->surface,
		             (unsigned)event->guicntl,
		             (unsigned)event->src_endian,
		             (unsigned)event->dst_endian,
		             (unsigned)event->fail,
		             (unsigned)event->src_x, (unsigned)event->src_y,
		             (unsigned)event->dst_x, (unsigned)event->dst_y,
		             (unsigned)event->width, (unsigned)event->height))
			return false;
	}
	if (!appendf(buf, len, &used, "}"))
		return false;
	/* Emit the filtered ring before generic packet bodies. Once it wraps, the
	 * explicit overwritten count in r100_hidden explains why older chronology
	 * is absent rather than inviting a false claim that those events never ran. */
	const uint64_t hidden_retained = d->r100_hidden_event_total < 64u
	    ? d->r100_hidden_event_total : 64u;
	const unsigned hidden_first = d->r100_hidden_event_total > 64u
	    ? (unsigned)(d->r100_hidden_event_total % 64u) : 0u;
	if (!appendf(buf, len, &used, " r100_hidden_events={"))
		return false;
	for (uint64_t i = 0; i < hidden_retained; ++i) {
		const unsigned slot = (hidden_first + (unsigned)i) % 64u;
		if (!appendf(buf, len, &used, "%s%llu/%u/%u/%x",
		             i != 0u ? "," : "",
		             (unsigned long long)d->r100_hidden_event_seq[slot],
		             (unsigned)d->r100_hidden_event_kind[slot],
		             (unsigned)d->r100_hidden_event_surface[slot],
		             (unsigned)d->r100_hidden_event_value[slot]))
			return false;
	}
	if (!appendf(buf, len, &used, "}"))
		return false;
	/* Put late, high-value packet evidence before the large generic register and
	 * IB dumps. Round 117 proved the old tail placement could exhaust `buf` and
	 * make a firing observer indistinguishable from one that never ran. */
	unsigned ib3910_control_populated = 0;
	unsigned ib3910_control_first = ATI_R100_CP_IB3910_CONTROL_SLOTS;
	unsigned ib3910_control_last = ATI_R100_CP_IB3910_CONTROL_SLOTS;
	uint64_t ib3910_control_total = 0;
	for (unsigned i = 0; i < ATI_R100_CP_IB3910_CONTROL_SLOTS; ++i) {
		const AtiR100CP3910ControlFamily *family =
		    &d->r100_cp_ib3910_controls[i];
		if (family->count == 0u)
			continue;
		if (ib3910_control_first == ATI_R100_CP_IB3910_CONTROL_SLOTS)
			ib3910_control_first = i;
		ib3910_control_last = i;
		ib3910_control_populated++;
		ib3910_control_total += family->count;
	}
	/* Overflowed signatures are still observations even though their controls
	 * cannot be retained. Include them in the total without weakening the bound. */
	ib3910_control_total += d->r100_cp_ib3910_controls_overflow;
	if (ib3910_control_populated != 0u) {
		const AtiR100CP3910ControlFamily *first =
		    &d->r100_cp_ib3910_controls[ib3910_control_first];
		const AtiR100CP3910ControlFamily *last =
		    &d->r100_cp_ib3910_controls[ib3910_control_last];
		/* Preserve every signature in memory, but print bounded endpoints so this
		 * evidence cannot crowd later rejection families out of the stats buffer. */
		appendf(buf, len, &used, " r100_3910ctl=%u/%llu/%llu:first%llu[",
		        ib3910_control_populated,
		        (unsigned long long)ib3910_control_total,
		        (unsigned long long)d->r100_cp_ib3910_controls_overflow,
		        (unsigned long long)first->count);
		for (unsigned j = 0; j < ATI_R100_CP_IB3910_CONTROL_WORDS; ++j)
			appendf(buf, len, &used, "%s%08x", j ? "," : "",
			        first->words[j]);
		appendf(buf, len, &used, "]/last%llu[",
		        (unsigned long long)last->count);
		for (unsigned j = 0; j < ATI_R100_CP_IB3910_CONTROL_WORDS; ++j)
			appendf(buf, len, &used, "%s%08x", j ? "," : "",
			        last->words[j]);
		appendf(buf, len, &used, "]");
	}
	appendf(buf, len, &used,
	        " r100_ib3910=%u/%llu/%llu/%016llx/%08x/%08x/%08x",
	        d->r100_cp_ib3910_valid ? 1u : 0u,
	        (unsigned long long)d->r100_cp_ib3910_seen,
	        (unsigned long long)d->r100_cp_ib3910_different,
	        (unsigned long long)d->r100_cp_ib3910_hash,
	        d->r100_cp_ib3910_guicntl, d->r100_cp_ib3910_src_endian,
	        d->r100_cp_ib3910_dst_endian);
	if (d->r100_cp_ib3910_valid) {
		for (unsigned i = 0; i < ATI_R100_CP_OVERSIZE_EDGE_WORDS; ++i)
			appendf(buf, len, &used, "%c%08x", i ? ',' : ':',
			        d->r100_cp_ib3910_prefix[i]);
		for (unsigned i = 0; i < ATI_R100_CP_OVERSIZE_EDGE_WORDS; ++i)
			appendf(buf, len, &used, "%c%08x", i ? ',' : '/',
			        d->r100_cp_ib3910_suffix[i]);
	}
	appendf(buf, len, &used, " r100_s2paint18=%u/%llu/%llu/%08x/%08x/%08x",
	        d->r100_cp_s2_paint18_valid ? 1u : 0u,
	        (unsigned long long)d->r100_cp_s2_paint18_seen,
	        (unsigned long long)d->r100_cp_s2_paint18_different,
	        d->r100_cp_s2_paint18_guicntl, d->r100_cp_s2_paint18_src_endian,
	        d->r100_cp_s2_paint18_dst_endian);
	if (d->r100_cp_s2_paint18_valid)
		for (unsigned i = 0; i < ATI_R100_CP_IB18_WORDS; ++i)
			appendf(buf, len, &used, "%c%08x", i ? ',' : ':',
			        d->r100_cp_s2_paint18[i]);
	appendf(buf, len, &used, " r100_s2paint102=%u/%llu/%llu/%08x/%08x/%08x",
	        d->r100_cp_s2_paint102_valid ? 1u : 0u,
	        (unsigned long long)d->r100_cp_s2_paint102_seen,
	        (unsigned long long)d->r100_cp_s2_paint102_different,
	        d->r100_cp_s2_paint102_guicntl, d->r100_cp_s2_paint102_src_endian,
	        d->r100_cp_s2_paint102_dst_endian);
	if (d->r100_cp_s2_paint102_valid)
		for (unsigned i = 0; i < ATI_R100_CP_IB102_WORDS; ++i)
			appendf(buf, len, &used, "%c%08x", i ? ',' : ':',
			        d->r100_cp_s2_paint102[i]);

	/* #681 cursor decode. Forms first, because they are what decides whether the
	 * decode fed to the display is the one being exercised. Ranges print only when
	 * their own sample count is non-zero: an unexercised decode has no range, and
	 * saying so is not the same as reporting one that spans nothing. */
	{
		const uint64_t forms = d->cursor_w4_264 + d->cursor_w2_264 +
		                       d->cursor_w2_266 + d->cursor_w_other;
		appendf(buf, len, &used,
		        " cursor={w4@264:%llu,w2@264:%llu,w2@266:%llu,other:%llu}",
		        (unsigned long long)d->cursor_w4_264,
		        (unsigned long long)d->cursor_w2_264,
		        (unsigned long long)d->cursor_w2_266,
		        (unsigned long long)d->cursor_w_other);
		if (forms)
			appendf(buf, len, &used, " cursorpos=x[%d..%d]/y[%d..%d]",
			        d->cursor_min_x, d->cursor_max_x,
			        d->cursor_min_y, d->cursor_max_y);
		else
			appendf(buf, len, &used, " cursorpos=NO-WRITES");
	}

	unsigned opcode_emitted = 0, distinct_opcodes = 0;
	unsigned shape_emitted = 0;
	for (unsigned i = 0; i < ATI_RAGE128_PM4_TRI_SHAPE_SLOTS; ++i) {
		if (d->pm4_3d_shape_count[i] == 0)
			continue;
		appendf(buf, len, &used, "%s%u/%08x/%08x:%llu",
		        shape_emitted ? "," : " trishapes={",
		        d->pm4_3d_shape_words[i], d->pm4_3d_shape_format[i],
		        d->pm4_3d_shape_control[i],
		        (unsigned long long)d->pm4_3d_shape_count[i]);
		shape_emitted++;
	}
	if (shape_emitted)
		appendf(buf, len, &used, "} dropped=%llu",
		        (unsigned long long)d->pm4_3d_shape_dropped);
	for (unsigned i = 0; i < 256u; ++i) {
		if (d->pm4_type3_opcodes[i] == 0)
			continue;
		distinct_opcodes++;
		if (opcode_emitted < 16u &&
		    appendf(buf, len, &used, "%s%02x:%llu",
		            opcode_emitted ? "," : " opcodes={", i,
		            (unsigned long long)d->pm4_type3_opcodes[i]))
			opcode_emitted++;
	}
	if (opcode_emitted) {
		if (distinct_opcodes > opcode_emitted)
			appendf(buf, len, &used, "} +%u",
			        distinct_opcodes - opcode_emitted);
		else
			appendf(buf, len, &used, "}");
	}
	unsigned sample_emitted = 0;
	for (unsigned i = 0; i < ATI_RAGE128_PM4_SAMPLE_SLOTS; ++i) {
		if (d->pm4_sample_len[i] == 0)
			continue;
		appendf(buf, len, &used, "%s%02x@%08x/%08x:[",
		        sample_emitted ? "," : " samples={",
		        d->pm4_sample_opcode[i],
		        d->pm4_sample_default_offset[i],
		        d->pm4_sample_default_pitch[i]);
		for (unsigned j = 0; j < d->pm4_sample_len[i]; ++j)
			appendf(buf, len, &used, "%s%08x", j ? "/" : "",
			        d->pm4_sample[i][j]);
		appendf(buf, len, &used, "]");
		sample_emitted++;
	}
	if (sample_emitted)
		appendf(buf, len, &used, "}");

	unsigned emitted = 0, distinct_reads = 0;
	for (unsigned i = 0; i < ATI_RAGE128_BAR2_DWORDS; ++i) {
		if (d->read_count[i] == 0)
			continue;
		distinct_reads++;
		if (emitted < 32 &&
		    appendf(buf, len, &used, "%s+%04x:%u", emitted ? "," : " read={",
		            i * 4u, d->read_count[i]))
			emitted++;
	}
	if (emitted) {
		if (distinct_reads > emitted)
			appendf(buf, len, &used, "} +%u", distinct_reads - emitted);
		else
			appendf(buf, len, &used, "}");
	}

	emitted = 0;
	unsigned distinct_writes = 0;
	for (unsigned i = 0; i < ATI_RAGE128_BAR2_DWORDS; ++i) {
		if (d->write_count[i] == 0)
			continue;
		distinct_writes++;
		if (emitted < 32 &&
		    appendf(buf, len, &used, "%s+%04x:%u=%08x",
		            emitted ? "," : " write={", i * 4u,
		            d->write_count[i], d->last_write[i]))
			emitted++;
	}
	if (emitted) {
		if (distinct_writes > emitted)
			appendf(buf, len, &used, "} +%u", distinct_writes - emitted);
		else
			appendf(buf, len, &used, "}");
	}
	if (d->r100_identity) {
		/* The generic summary caps distinct registers and the rolling tail is
		 * normally overwritten by VBLANK traffic before shutdown. Preserve the
		 * R100 command submission contract explicitly so a missing ring or
		 * scratch write cannot be mistaken for a modeled-but-idle engine. This is
		 * observation only: counts and raw PCI-bus values already captured above
		 * gain no readback or execution semantics here. */
		static const uint16_t kR100CpOffsets[] = {
			0x0700u, 0x0704u, 0x070cu, 0x0710u, 0x0714u, 0x0718u,
			0x071cu, 0x0738u, 0x073cu, 0x0740u, 0x0744u, 0x0770u,
			0x0774u, 0x07c0u, 0x15e0u, 0x15e4u, 0x15e8u, 0x15ecu,
			0x15f0u, 0x15f4u, 0x1714u, 0x1720u
		};
		emitted = 0;
		for (unsigned i = 0;
		     i < sizeof(kR100CpOffsets) / sizeof(kR100CpOffsets[0]); ++i) {
			const uint32_t index = kR100CpOffsets[i] / 4u;
			if (d->read_count[index] == 0 && d->write_count[index] == 0)
				continue;
			appendf(buf, len, &used, "%s+%04x:r%u/w%u=%08x",
			        emitted++ ? "," : " r100_cp={", kR100CpOffsets[i],
			        d->read_count[index], d->write_count[index],
			        d->last_write[index]);
		}
		if (emitted)
			appendf(buf, len, &used, "}");
		for (unsigned i = 0; i < d->r100_cp_trace_count; ++i)
			appendf(buf, len, &used, "%s%08x",
			        i ? "," : " r100_cp_words={", d->r100_cp_trace[i]);
		if (d->r100_cp_trace_count)
			appendf(buf, len, &used, "} dropped=%llu",
			        (unsigned long long)d->r100_cp_trace_dropped);
		/* Emit the close-time BITBLT_MULTI evidence before the generic largest-IB
		 * body. That dump can consume the remaining stats buffer; placing this after
		 * it made a firing capture indistinguishable from a silent probe. */
		appendf(buf, len, &used, " r100_ib20={%llu/%llu",
		        (unsigned long long)d->r100_cp_ib20_total,
		        (unsigned long long)d->r100_cp_ib20_overflow);
		for (unsigned slot = 0; slot < d->r100_cp_ib20_families; ++slot) {
			appendf(buf, len, &used, ";%llu:[",
			        (unsigned long long)d->r100_cp_ib20_count[slot]);
			for (unsigned i = 0; i < ATI_R100_CP_IB20_WORDS; ++i)
				appendf(buf, len, &used, "%s%08x", i ? "," : "",
				        d->r100_cp_ib20[slot][i]);
			appendf(buf, len, &used, "]");
		}
		appendf(buf, len, &used, "}");
		if (d->r100_cp_last_ib_count) {
			appendf(buf, len, &used, " r100_largest_ib=%08x/%u/%llu:{",
			        d->r100_cp_last_ib_base, d->r100_cp_last_ib_count,
			        (unsigned long long)d->r100_cp_last_ib_launch);
			for (unsigned i = 0; i < d->r100_cp_last_ib_count; ++i)
				appendf(buf, len, &used, "%s%08x", i ? "," : "",
				        d->r100_cp_last_ib[i]);
			appendf(buf, len, &used, "}");
		}
		static const char *const paint_reject_name[ATI_R100_PAINT_REJECT_REASONS] = {
			"gui", "dst", "color", "rect", "state", "no-sink", "sink-false"
		};
		unsigned paint_reject_emitted = 0;
		for (unsigned i = 0; i < ATI_R100_PAINT_REJECT_REASONS; ++i) {
			if (d->r100_paint_reject_count[i] == 0)
				continue;
			appendf(buf, len, &used,
			        "%s%s:%llu/%08x/%08x/%08x:[",
			        paint_reject_emitted++ ? "," : " r100_paint_reject={",
			        paint_reject_name[i],
			        (unsigned long long)d->r100_paint_reject_count[i],
			        d->r100_paint_reject_guicntl[i],
			        d->r100_paint_reject_dst_endian[i],
			        d->r100_paint_reject_src_endian[i]);
			for (unsigned j = 0; j < 6u; ++j)
				appendf(buf, len, &used, "%s%08x", j ? "," : "",
				        d->r100_paint_reject_packet[i][j]);
			appendf(buf, len, &used, "]");
		}
		if (paint_reject_emitted)
			appendf(buf, len, &used, "}");
		unsigned reject_emitted = 0;
		for (unsigned i = 0; i < ATI_R100_CP_REJECT_SLOTS; ++i) {
			const AtiR100CPRejectFamily *family = &d->r100_cp_reject[i];
			if (family->count == 0)
				continue;
			appendf(buf, len, &used,
			        "%s%u/%u/%08x@%u:%llu@%llu-%llu/%08x/%08x/%08x/p%u[",
			        reject_emitted++ ? "," : " r100_ib_rejects={",
			        family->last_fail, family->ib_size, family->header,
			        family->cursor, (unsigned long long)family->count,
			        (unsigned long long)family->first_seq,
			        (unsigned long long)family->last_seq,
			        family->rbbm_guicntl, family->dp_src_endian,
			        family->dp_dst_endian, family->prefix_count);
			for (unsigned j = 0; j < family->prefix_count; ++j)
				appendf(buf, len, &used, "%s%08x", j ? "," : "",
				        family->prefix[j]);
			appendf(buf, len, &used, "]");
		}
		if (reject_emitted)
			appendf(buf, len, &used, "} total=%llu overflow=%llu",
			        (unsigned long long)d->r100_cp_reject_total,
			        (unsigned long long)d->r100_cp_reject_overflow);
		appendf(buf, len, &used, " r100_ib46=%u/%u",
		        d->r100_cp_ib46_valid ? 1u : 0u, d->r100_cp_ib46_count);
		if (d->r100_cp_ib46_valid) {
			for (unsigned i = 0; i < d->r100_cp_ib46_count; ++i)
				appendf(buf, len, &used, "%c%08x", i ? ',' : ':',
				        d->r100_cp_ib46[i]);
		}
		appendf(buf, len, &used, " r100_ib42=%u/%llu/%llu",
		        d->r100_cp_ib42_valid ? 1u : 0u,
		        (unsigned long long)d->r100_cp_ib42_seen,
		        (unsigned long long)d->r100_cp_ib42_different);
		if (d->r100_cp_ib42_valid)
			for (unsigned i = 0; i < d->r100_cp_ib42_count; ++i)
				appendf(buf, len, &used, "%c%08x", i ? ',' : ':',
				        d->r100_cp_ib42[i]);
		appendf(buf, len, &used, " r100_ib18=%u/%llu/%llu",
		        d->r100_cp_ib18_valid ? 1u : 0u,
		        (unsigned long long)d->r100_cp_ib18_seen,
		        (unsigned long long)d->r100_cp_ib18_different);
		if (d->r100_cp_ib18_valid)
			for (unsigned i = 0; i < d->r100_cp_ib18_count; ++i)
				appendf(buf, len, &used, "%c%08x", i ? ',' : ':',
				        d->r100_cp_ib18[i]);
		appendf(buf, len, &used, " r100_ib102=%u/%llu/%llu",
		        d->r100_cp_ib102_valid ? 1u : 0u,
		        (unsigned long long)d->r100_cp_ib102_seen,
		        (unsigned long long)d->r100_cp_ib102_different);
		if (d->r100_cp_ib102_valid)
			for (unsigned i = 0; i < d->r100_cp_ib102_count; ++i)
				appendf(buf, len, &used, "%c%08x", i ? ',' : ':',
				        d->r100_cp_ib102[i]);
		appendf(buf, len, &used,
		        " r100_ib8=%u/%llu/%llu/%08x/%08x/%08x",
		        d->r100_cp_ib8_valid ? 1u : 0u,
		        (unsigned long long)d->r100_cp_ib8_seen,
		        (unsigned long long)d->r100_cp_ib8_different,
		        d->r100_cp_ib8_guicntl, d->r100_cp_ib8_src_endian,
		        d->r100_cp_ib8_dst_endian);
		if (d->r100_cp_ib8_valid)
			for (unsigned i = 0; i < d->r100_cp_ib8_count; ++i)
				appendf(buf, len, &used, "%c%08x", i ? ',' : ':',
				        d->r100_cp_ib8[i]);
		appendf(buf, len, &used, " r100_ib522=%u/%llu/%llu",
		        d->r100_cp_ib522_valid ? 1u : 0u,
		        (unsigned long long)d->r100_cp_ib522_seen,
		        (unsigned long long)d->r100_cp_ib522_different);
		if (d->r100_cp_ib522_valid)
			for (unsigned i = 0; i < d->r100_cp_ib522_count; ++i)
				appendf(buf, len, &used, "%c%08x", i ? ',' : ':',
				        d->r100_cp_ib522[i]);
		unsigned oversize_emitted = 0;
		for (unsigned i = 0; i < ATI_R100_CP_OVERSIZE_SLOTS; ++i) {
			const AtiR100CPOversizeFamily *family = &d->r100_cp_oversize[i];
			if (family->count == 0)
				continue;
			appendf(buf, len, &used,
			        "%s%u@%08x:%llu/%llu/%llu/%llu/%016llx:p[",
			        oversize_emitted++ ? ";" : " r100_oversize={",
			        family->ib_size, family->base,
			        (unsigned long long)family->count,
			        (unsigned long long)family->fetch_ok,
			        (unsigned long long)family->fetch_fail,
			        (unsigned long long)family->different,
			        (unsigned long long)family->hash);
			for (unsigned j = 0; j < family->prefix_count; ++j)
				appendf(buf, len, &used, "%s%08x", j ? "," : "",
				        family->prefix[j]);
			appendf(buf, len, &used, "]s[");
			for (unsigned j = 0; j < family->suffix_count; ++j)
				appendf(buf, len, &used, "%s%08x", j ? "," : "",
				        family->suffix[j]);
			appendf(buf, len, &used, "]");
		}
		if (oversize_emitted)
			appendf(buf, len, &used, "} overflow=%llu",
			        (unsigned long long)d->r100_cp_oversize_overflow);
		for (unsigned i = 0; i < d->r100_cp_launch_trace_count; ++i) {
			const uint8_t fetch = d->r100_cp_launch_trace_fetch[i];
			appendf(buf, len, &used, "%s%llu@%08x/%u=%s",
			        i ? ";" : " r100_ib_launches={",
			        (unsigned long long)d->r100_cp_launch_trace_seq[i],
			        d->r100_cp_launch_trace_base[i],
			        d->r100_cp_launch_trace_size[i],
			        fetch == 1u ? "ok" : (fetch == 2u ? "fail" : "skip"));
			for (unsigned j = 0;
			     j < d->r100_cp_launch_trace_prefix_count[i]; ++j)
				appendf(buf, len, &used, "%c%08x", j ? ',' : ':',
				        d->r100_cp_launch_trace_prefix[i][j]);
		}
		if (d->r100_cp_launch_trace_count)
			appendf(buf, len, &used, "} dropped=%llu",
			        (unsigned long long)d->r100_cp_launch_trace_dropped);
		for (unsigned i = 0; i < d->r100_cp_launch_trace_count; ++i) {
			const char source = d->r100_cp_launch_trace_gart_source[i] == 1u
			    ? 'p' : (d->r100_cp_launch_trace_gart_source[i] == 2u ? 'a' : '-');
			appendf(buf, len, &used,
			        "%s%llu@%08x/%u>%08x/%u g=%c:%08x runs=[",
			        i ? ";" : " r100_ib_gart={",
			        (unsigned long long)d->r100_cp_launch_trace_seq[i],
			        d->r100_cp_launch_trace_base[i],
			        d->r100_cp_launch_trace_size[i],
			        d->r100_cp_launch_trace_masked_base[i],
			        d->r100_cp_launch_trace_masked_size[i], source,
			        d->r100_cp_launch_trace_gart_base[i]);
			for (unsigned j = 0;
			     j < d->r100_cp_launch_trace_gart_runs[i]; ++j) {
				const uint8_t state = d->r100_cp_launch_trace_run_state[i][j];
				appendf(buf, len, &used, "%s%08x:%08x>", j ? "," : "",
				        d->r100_cp_launch_trace_run_gpu[i][j],
				        d->r100_cp_launch_trace_run_pte[i][j]);
				if (state == 2u)
					appendf(buf, len, &used, "%08x",
					        d->r100_cp_launch_trace_run_pte[i][j] & 0xfffff000u);
				else
					appendf(buf, len, &used, "%s", state == 1u ? "invalid" : "unread");
				appendf(buf, len, &used, "/%u",
				        d->r100_cp_launch_trace_run_pages[i][j]);
			}
			appendf(buf, len, &used, "] +%u edge=",
			        d->r100_cp_launch_trace_gart_dropped[i]);
			if ((d->r100_cp_launch_trace_edges[i] & 1u) != 0)
				appendf(buf, len, &used, "%08x", d->r100_cp_launch_trace_first[i]);
			else
				appendf(buf, len, &used, "-");
			appendf(buf, len, &used, "/");
			if ((d->r100_cp_launch_trace_edges[i] & 2u) != 0)
				appendf(buf, len, &used, "%08x", d->r100_cp_launch_trace_last[i]);
			else
				appendf(buf, len, &used, "-");
		}
		if (d->r100_cp_launch_trace_count)
			appendf(buf, len, &used, "}");
	}
	for (unsigned i = 0; i < d->trace_count; ++i) {
		const AtiRage128ProbeAccess *a = &d->trace[i];
		if (!appendf(buf, len, &used, "%s%c%04x/%u=%08x",
		             i ? "," : " trace={", a->write ? 'W' : 'R',
		             a->offset, a->size, a->value))
			break;
	}
	if (d->trace_count)
		appendf(buf, len, &used, "} dropped=%llu",
		        (unsigned long long)d->trace_dropped);
	if (d->access_ring_enabled && d->access_ring_total != 0) {
		const uint64_t count = d->access_ring_total < ATI_RAGE128_ACCESS_RING_CAP
		    ? d->access_ring_total : ATI_RAGE128_ACCESS_RING_CAP;
		const uint64_t start = d->access_ring_total < ATI_RAGE128_ACCESS_RING_CAP
		    ? 0 : d->access_ring_total % ATI_RAGE128_ACCESS_RING_CAP;
		for (uint64_t i = 0; i < count; ++i) {
			const AtiRage128ProbeAccess *a =
			    &d->access_ring[(start + i) % ATI_RAGE128_ACCESS_RING_CAP];
			if (!appendf(buf, len, &used, "%s%c%04x/%u=%08x",
			             i ? "," : " tail={", a->write ? 'W' : 'R',
			             a->offset, a->size, a->value))
				break;
		}
		appendf(buf, len, &used, "} total=%llu",
		        (unsigned long long)d->access_ring_total);
	}
	return true;
}

bool AtiRage128ProbeFormatPM4OverrunMap(const AtiRage128ProbeDevice *d,
                                        char *buf, size_t len)
{
	if (d == NULL || buf == NULL || len == 0 || !d->initialized ||
	    !d->pm4_overrun_map_enabled)
		return false;
	static const char *const kSpan[] = {"in", "out", "unresolved"};
	static const char *const kReason[] = {"invalid_size", "wrap", "packet"};
	size_t used = 0;
	/* conserved=1 iff every census malformed event was mapped; a mismatch means
	 * the map missed a path and its in/out split must not be read as complete. */
	if (!appendf(buf, len, &used,
	             "generation=%llu window=[%08x,%08x) space=guest-physical "
	             "ibs=%llu ib_span={in:%llu,out:%llu,unresolved:%llu} "
	             "clean={total:%llu,in:%llu,out:%llu,unresolved:%llu} "
	             "other_exit=%llu malformed=%llu census_malformed=%llu "
	             "conserved=%u header={in:%llu,out:%llu,unresolved:%llu} "
	             "span={in:%llu,out:%llu,unresolved:%llu} records=%u/%u [",
	             (unsigned long long)d->generation,
	             d->pm4_overrun_window_lo, d->pm4_overrun_window_hi,
	             (unsigned long long)d->pm4_overrun_ibs,
	             (unsigned long long)d->pm4_overrun_ib_span[0],
	             (unsigned long long)d->pm4_overrun_ib_span[1],
	             (unsigned long long)d->pm4_overrun_ib_span[2],
	             (unsigned long long)d->pm4_overrun_clean_ibs,
	             (unsigned long long)d->pm4_overrun_clean_span[0],
	             (unsigned long long)d->pm4_overrun_clean_span[1],
	             (unsigned long long)d->pm4_overrun_clean_span[2],
	             (unsigned long long)d->pm4_overrun_other_exit_ibs,
	             (unsigned long long)d->pm4_overrun_malformed,
	             (unsigned long long)d->pm4_malformed,
	             d->pm4_overrun_malformed == d->pm4_malformed ? 1u : 0u,
	             (unsigned long long)d->pm4_overrun_malformed_header[0],
	             (unsigned long long)d->pm4_overrun_malformed_header[1],
	             (unsigned long long)d->pm4_overrun_malformed_header[2],
	             (unsigned long long)d->pm4_overrun_malformed_span[0],
	             (unsigned long long)d->pm4_overrun_malformed_span[1],
	             (unsigned long long)d->pm4_overrun_malformed_span[2],
	             d->pm4_overrun_record_count,
	             ATI_RAGE128_PM4_OVERRUN_RECORDS))
		return false;
	/* reason/launch/o<GART offset>/i<IB phys>/<dwords>/c<cursor>/
	 * h<header phys>=<header>/<IB span>; '-' marks an unresolved address. */
	for (uint32_t i = 0; i < d->pm4_overrun_record_count &&
	     i < ATI_RAGE128_PM4_OVERRUN_RECORDS; ++i) {
		const AtiRage128PM4OverrunRecord &r = d->pm4_overrun_records[i];
		char ib[16], hp[24];
		if (r.ib_phys_valid)
			snprintf(ib, sizeof(ib), "%08x", r.ib_phys);
		else
			snprintf(ib, sizeof(ib), "-");
		if (r.header_valid)
			snprintf(hp, sizeof(hp), "%08x=%08x", r.header_phys, r.header);
		else
			snprintf(hp, sizeof(hp), "-");
		if (!appendf(buf, len, &used,
		             "%s%s/%llu/o%08x/i%s/%u/c%u/h%s/%s", i ? "," : "",
		             kReason[r.reason < 3u ? r.reason : 2u],
		             (unsigned long long)r.launch, r.indoff, ib, r.indsize,
		             r.cursor, hp, kSpan[r.span < 3u ? r.span : 2u]))
			return false;
	}
	return appendf(buf, len, &used, "]");
}

bool AtiRage128ProbeFormat2DRejects(const AtiRage128ProbeDevice *d,
                                    char *buf, size_t len)
{
	if (d == NULL || buf == NULL || len == 0 || !d->initialized)
		return false;
	size_t used = 0;
	uint64_t total = 0;
	for (uint32_t i = 0; i < d->pm4_2d_reject_ledger_used; ++i)
		total += d->pm4_2d_reject_ledger[i].count;
	if (!appendf(buf, len, &used,
	             "generation=%llu total=%llu buckets=%u dropped=%llu "
	             "general=%d paint={acc:%llu,rej:%llu} copy={acc:%llu,rej:%llu} "
	             "blit92={acc:%llu,rej:%llu} type0_trigger={acc:%llu,rej:%llu} "
	             "hostdata_general_acc=%llu raster={paint:%llu,hostdata:%llu} "
	             "paint_multi={acc:%llu,rej:%llu} "
	             "mmio2d={dst_y_x:%llu,dst_height_width:%llu,gui_master:%llu,other:%llu} [",
	             (unsigned long long)d->generation, (unsigned long long)total,
	             d->pm4_2d_reject_ledger_used,
	             (unsigned long long)d->pm4_2d_reject_ledger_dropped,
	             d->pm4_2d_general ? 1 : 0,
	             (unsigned long long)d->pm4_2d_paint_accepted,
	             (unsigned long long)d->pm4_2d_paint_rejected,
	             (unsigned long long)d->pm4_2d_copy_accepted,
	             (unsigned long long)d->pm4_2d_copy_rejected,
	             (unsigned long long)d->pm4_2d_blit_accepted,
	             (unsigned long long)d->pm4_2d_blit_rejected,
	             (unsigned long long)d->r2d_trigger_accepted,
	             (unsigned long long)d->r2d_trigger_rejected,
	             (unsigned long long)d->pm4_2d_general_hostdata_accepted,
	             (unsigned long long)d->pm4_2d_raster_paint_accepted,
	             (unsigned long long)d->pm4_2d_raster_hostdata_accepted,
	             (unsigned long long)d->pm4_2d_paint_multi_accepted,
	             (unsigned long long)d->pm4_2d_paint_multi_rejected,
	             (unsigned long long)d->mmio_2d_writes[0],
	             (unsigned long long)d->mmio_2d_writes[1],
	             (unsigned long long)d->mmio_2d_writes[2],
	             (unsigned long long)d->mmio_2d_writes[3]))
		return false;
	for (uint32_t i = 0; i < d->pm4_2d_reject_ledger_used; ++i) {
		const AtiRage128TwoDReject &r = d->pm4_2d_reject_ledger[i];
		if (!appendf(buf, len, &used, "%sop=%02x/%s/bpp%u/p%u/g%08x/w%u:%llu",
		             i ? "," : "", r.opcode,
		             k2DRejectReason[r.reason < ATI_RAGE128_2D_REJECT_REASON_COUNT
		                             ? r.reason : ATI_RAGE128_2D_REJECT_UNIMPLEMENTED],
		             AtiRage128GuiDstBpp(r.gui), r.pitch, r.gui, r.words,
		             (unsigned long long)r.count))
			return false;
	}
	if (!appendf(buf, len, &used, "] type0_2d={dropped:%llu",
	             (unsigned long long)d->pm4_type0_2d_dropped))
		return false;
	for (uint32_t i = 0; i < d->pm4_type0_2d_used; ++i)
		if (!appendf(buf, len, &used, ",%04x:%llu/%08x", d->pm4_type0_2d_reg[i],
		             (unsigned long long)d->pm4_type0_2d_count[i],
		             d->pm4_type0_2d_last[i]))
			return false;
	return appendf(buf, len, &used, "} scale96={acc:%llu,rej:%llu}",
	               (unsigned long long)d->pm4_2d_scale_accepted,
	               (unsigned long long)d->pm4_2d_scale_rejected);
}

bool AtiRage128ProbeFormatPM4Census(const AtiRage128ProbeDevice *d,
                                    char *buf, size_t len)
{
	if (d == NULL || buf == NULL || len == 0 || !d->initialized)
		return false;
	const int n = snprintf(
	    buf, len,
	    "generation=%llu launches=%llu gart_fail=%llu "
	    "type3={25:%llu,94:%llu,other:%llu} target3d=%u/%08x/%llu "
	    "tri3d=%llu/%llu/%llu prim3d={accepted:%llu,rejected:%llu,sink:%llu} "
	    "prim3d_storage={overflow:%llu,dropped:%llu,alloc:%llu} "
	    "sec3d={state:%04x,mc:%u/%08x,draws:%llu/%llu/%llu/%llu} "
	    "ops={9a:%llu/%llu/%llu/%llu/%llu,depth:%llu/%llu;"
	    "9b:%llu,copy:%llu/%llu} malformed=%llu",
	    (unsigned long long)d->generation,
	    (unsigned long long)d->pm4_launches,
	    (unsigned long long)d->pm4_gart_failures,
	    (unsigned long long)d->pm4_type3_3d_prim,
	    (unsigned long long)d->pm4_type3_hostdata_blt,
	    (unsigned long long)d->pm4_type3_other,
	    (d->pm4_3d_context_valid & 1u) != 0u ? 1u : 0u,
	    d->pm4_3d_context[0],
	    (unsigned long long)d->pm4_type3_3d_prim,
	    (unsigned long long)d->pm4_3d_tri_alpha_st,
	    (unsigned long long)d->pm4_3d_tri_bgr_alpha_st,
	    (unsigned long long)d->pm4_3d_tri_other,
	    (unsigned long long)d->pm4_3d_prim_accepted,
	    (unsigned long long)d->pm4_3d_prim_rejected,
	    (unsigned long long)d->pm4_3d_prim_reject_sink,
	    (unsigned long long)d->pm4_3d_vertex_packet_overflow,
	    (unsigned long long)d->pm4_3d_vertex_words_dropped,
	    (unsigned long long)d->pm4_3d_vertex_alloc_failures,
	    d->pm4_3d_sec_tex_valid,
	    d->pm4_mc_src1_cntl_valid ? 1u : 0u,
	    d->pm4_mc_src1_cntl,
	    (unsigned long long)d->pm4_3d_sec_tex_base_draws,
	    (unsigned long long)d->pm4_3d_sec_tex_base_draws_active,
	    (unsigned long long)d->pm4_3d_sec_tex_base_draws_inactive,
	    (unsigned long long)d->pm4_3d_sec_tex_base_draws_unknown,
	    (unsigned long long)d->pm4_type3_opcodes[0x9au],
	    (unsigned long long)d->pm4_paint_multi_family[
	        ATI_RAGE128_PAINT_MULTI_CLIPPED_DST],
	    (unsigned long long)d->pm4_paint_multi_family[
	        ATI_RAGE128_PAINT_MULTI_EXPLICIT_DST],
	    (unsigned long long)d->pm4_paint_multi_family[
	        ATI_RAGE128_PAINT_MULTI_DEFAULT_DST],
	    (unsigned long long)d->pm4_paint_multi_family[
	        ATI_RAGE128_PAINT_MULTI_OTHER],
	    (unsigned long long)d->pm4_depth_clear_accepted,
	    (unsigned long long)d->pm4_depth_clear_rejected,
	    (unsigned long long)d->pm4_type3_opcodes[0x9bu],
	    (unsigned long long)d->pm4_2d_copy_accepted,
	    (unsigned long long)d->pm4_2d_copy_rejected,
	    (unsigned long long)d->pm4_malformed);
	return n >= 0 && (size_t)n < len;
}

bool AtiRage128ProbeFormatLowerHostdata(const AtiRage128ProbeDevice *d,
                                        char *buf, size_t len)
{
	if (d == NULL || buf == NULL || !d->initialized ||
	    len < ATI_RAGE128_LOWER_HOSTDATA_FORMAT_CAP ||
	    (d->pm4_lower_hostdata_total[0] == 0u &&
	     d->pm4_lower_hostdata_total[1] == 0u))
		return false;
	/* The cap covers both complete fixed-size rings plus every TEX provenance
	 * record. Refuse smaller buffers so a partial raw ledger cannot masquerade
	 * as complete evidence while the compact aggregate remains available. */
	size_t used = 0u;
	if (!appendf(buf, len, &used, "packets={"))
		return false;
	for (unsigned family = 0u; family < ATI_RAGE128_LOWER_HOSTDATA_FAMILIES;
	     ++family) {
		const uint64_t retained = d->pm4_lower_hostdata_total[family] <
		        ATI_RAGE128_LOWER_HOSTDATA_RING_SLOTS
		    ? d->pm4_lower_hostdata_total[family]
		    : ATI_RAGE128_LOWER_HOSTDATA_RING_SLOTS;
		const unsigned first = d->pm4_lower_hostdata_total[family] >
		        ATI_RAGE128_LOWER_HOSTDATA_RING_SLOTS
		    ? (unsigned)(d->pm4_lower_hostdata_total[family] %
		                 ATI_RAGE128_LOWER_HOSTDATA_RING_SLOTS)
		    : 0u;
		uint64_t disposition_sum = 0u;
		for (unsigned disposition = 0u;
		     disposition < ATI_RAGE128_LOWER_DISPOSITIONS; ++disposition)
			disposition_sum +=
			    d->pm4_lower_hostdata_disposition[family][disposition];
		const bool pending = d->pm4_lower_hostdata_pending &&
		    d->pm4_lower_hostdata_pending_family == family;
		const uint64_t oldest = retained != 0u
		    ? d->pm4_lower_hostdata_ring[family][first].seq : 0u;
		if (!appendf(buf, len, &used,
		        "%sf%u:{t%llu/c%llu/r%llu/keep%llu/over%llu/oldest%llu/"
		        "rc%u/sc%u/disp%llu.%llu.%llu.%llu.%llu.%llu/sum%llu/p%u/dc%u/raw[",
		        family ? "," : "", family,
		        (unsigned long long)d->pm4_lower_hostdata_total[family],
		        (unsigned long long)d->pm4_lower_hostdata_complete[family],
		        (unsigned long long)d->pm4_lower_hostdata_read_fail[family],
		        (unsigned long long)retained,
		        (unsigned long long)d->pm4_lower_hostdata_overwritten[family],
		        (unsigned long long)oldest,
		        d->pm4_lower_hostdata_total[family] ==
		                d->pm4_lower_hostdata_complete[family] +
		                    d->pm4_lower_hostdata_read_fail[family],
		        d->pm4_lower_hostdata_total[family] ==
		                retained + d->pm4_lower_hostdata_overwritten[family],
		        (unsigned long long)d->pm4_lower_hostdata_disposition[family][0],
		        (unsigned long long)d->pm4_lower_hostdata_disposition[family][1],
		        (unsigned long long)d->pm4_lower_hostdata_disposition[family][2],
		        (unsigned long long)d->pm4_lower_hostdata_disposition[family][3],
		        (unsigned long long)d->pm4_lower_hostdata_disposition[family][4],
		        (unsigned long long)d->pm4_lower_hostdata_disposition[family][5],
		        (unsigned long long)disposition_sum, pending ? 1u : 0u,
		        d->pm4_lower_hostdata_total[family] ==
		                disposition_sum + (pending ? 1u : 0u)))
			return false;
		for (uint64_t item = 0u; item < retained; ++item) {
			const AtiRage128LowerHostdataPacket &packet =
			    d->pm4_lower_hostdata_ring[family]
			        [(first + (unsigned)item) % ATI_RAGE128_LOWER_HOSTDATA_RING_SLOTS];
			if (!appendf(buf, len, &used,
			        "%s%llu/w%u/r%u/f%u/n%u/h%016llx/e%u/t%u/d%u/"
			        "sv%u/b%08x/p%u/%u/xy%u.%u/wh%u.%u/x%016llx-%016llx/"
			        "j%u/f%u.%u/sz%08x/ov%03x/m%u/%u.%u.%u/ts%llu/tv%08x/"
			        "mm%02x/wc%u/lic%u/ex%u.%u/raw[",
			        item ? "," : "", (unsigned long long)packet.seq,
			        packet.packet_words, packet.words_read, packet.read_failures,
			        packet.nonzero, (unsigned long long)packet.hash,
			        packet.packets_elapsed, packet.tex_writes,
			        (unsigned)packet.disposition, (unsigned)packet.setup_valid,
			        packet.surface_base, packet.pitch_pixels, packet.pitch_bytes,
			        packet.x, packet.y, packet.width, packet.height,
			        (unsigned long long)packet.surface_extent_begin,
			        (unsigned long long)packet.surface_extent_end,
			        (unsigned)packet.join_outcome, (unsigned)packet.min_filter,
			        (unsigned)packet.mag_filter, packet.tex_size_pitch,
			        packet.tex_offset_valid, (unsigned)packet.selected_mip,
			        packet.selected_width, packet.selected_height,
			        packet.selected_pitch,
			        (unsigned long long)packet.selected_tex_seq,
			        packet.selected_tex_raw,
			        (unsigned)packet.surface_mismatch_mask,
			        (unsigned)packet.writer_coverage_complete,
			        (unsigned)packet.execution_licensed,
			        (unsigned)packet.execution_attempted,
			        (unsigned)packet.execution_succeeded))
				return false;
			for (uint32_t word = 0u; word < packet.words_read; ++word)
				if (!appendf(buf, len, &used, "%s%08x", word ? "." : "",
				        packet.words[word]))
					return false;
			if (!appendf(buf, len, &used, "]"))
				return false;
		}
		if (!appendf(buf, len, &used, "]}"))
			return false;
	}
	const uint64_t retained = d->pm4_lower_tex_write_total <
	        ATI_RAGE128_LOWER_TEX_WRITE_SLOTS
	    ? d->pm4_lower_tex_write_total : ATI_RAGE128_LOWER_TEX_WRITE_SLOTS;
	const unsigned first = d->pm4_lower_tex_write_total >
	        ATI_RAGE128_LOWER_TEX_WRITE_SLOTS
	    ? (unsigned)(d->pm4_lower_tex_write_total % ATI_RAGE128_LOWER_TEX_WRITE_SLOTS)
	    : 0u;
	const uint64_t tex_oldest = retained != 0u
	    ? d->pm4_lower_tex_writes[first].write_seq : 0u;
	if (!appendf(buf, len, &used,
	        "},tex={t%llu/keep%llu/over%llu/oldest%llu/sc%u/events[",
	        (unsigned long long)d->pm4_lower_tex_write_total,
	        (unsigned long long)retained,
	        (unsigned long long)d->pm4_lower_tex_write_overwritten,
	        (unsigned long long)tex_oldest,
	        d->pm4_lower_tex_write_total ==
	            retained + d->pm4_lower_tex_write_overwritten))
		return false;
	for (uint64_t item = 0u; item < retained; ++item) {
		const AtiRage128LowerTexWrite &write = d->pm4_lower_tex_writes[
		    (first + (unsigned)item) % ATI_RAGE128_LOWER_TEX_WRITE_SLOTS];
		if (!appendf(buf, len, &used,
		        "%s%llu>%llu/f%u/h%08x/b%04x/c%u/i%u/TEX%u@%04x=%08x",
		        item ? "," : "", (unsigned long long)write.upload_seq,
		        (unsigned long long)write.write_seq, (unsigned)write.family,
		        write.type0_header, write.base_reg, write.payload_count,
		        write.payload_index, (unsigned)write.tex_index, write.reg,
		        write.value))
			return false;
	}
	return appendf(buf, len, &used, "]}");
}

bool AtiRage128ProbeFormatR100FenceTimeline(
    const AtiRage128ProbeDevice *d, char *buf, size_t len)
{
	if (d == NULL || buf == NULL || len == 0 || !d->initialized ||
	    !d->r100_cp_fence_timeline_enabled)
		return false;
	size_t used = 0;
	const uint64_t total = d->r100_cp_fence_timeline_total;
	const uint64_t retained = total < ATI_R100_CP_FENCE_TIMELINE_SLOTS
	        ? total : ATI_R100_CP_FENCE_TIMELINE_SLOTS;
	if (!appendf(buf, len, &used, "total=%llu retained=%llu events={",
	             (unsigned long long)total, (unsigned long long)retained))
		return false;
	const uint64_t first = total - retained;
	for (uint64_t i = first; i < total; i++) {
		const AtiR100CPFenceEvent *event =
		    &d->r100_cp_fence_timeline[i % ATI_R100_CP_FENCE_TIMELINE_SLOTS];
		if (!appendf(buf, len, &used,
		             "%s%llu/%llu/%c/f%u/s%u/%08x@%u/%04x=%08x",
		             i == first ? "" : ",",
		             (unsigned long long)event->tick,
		             (unsigned long long)event->seq, event->kind,
		             event->fail, event->ib_size, event->header,
		             event->cursor, event->reg, event->value))
			return false;
		/* Accepted large packets need the same controls as rejects to correlate
		 * a repaint rectangle with its framebuffer result. The full-word hash
		 * catches middle-payload changes that a bounded prefix/tail cannot show. */
		if (event->kind == 'X' ||
		    (event->kind == 'A' && event->ib_size >= 10u)) {
			if (!appendf(buf, len, &used, "/tail=%08x/h=%016llx/p%u[",
			             event->tail, (unsigned long long)event->hash,
			             event->prefix_count))
				return false;
			for (unsigned j = 0; j < event->prefix_count; j++)
				if (!appendf(buf, len, &used, "%s%08x", j ? "." : "",
				             event->prefix[j]))
					return false;
			if (!appendf(buf, len, &used, "]"))
				return false;
		}
	}
	return appendf(buf, len, &used, "}");
}

bool AtiRage128ProbeFormatR100DecisionTimeline(
    const AtiRage128ProbeDevice *d, char *buf, size_t len)
{
	if (d == NULL || buf == NULL || len == 0 || !d->initialized ||
	    !d->r100_cp_fence_timeline_enabled ||
	    len < ATI_R100_DECISION_TIMELINE_FORMAT_CAP)
		return false;
	/* Three independent 256-entry rings must fit together. Requiring the public
	 * bound up front prevents a smaller caller from mistaking a partial ledger
	 * for complete evidence; appendf still fails closed if the format grows. */
	size_t used = 0;
	const uint64_t copy_total = d->r100_copy8_decision_total;
	const uint64_t copy_retained = copy_total < ATI_R100_DECISION_TIMELINE_SLOTS
	        ? copy_total : ATI_R100_DECISION_TIMELINE_SLOTS;
	if (!appendf(buf, len, &used,
	             "copy8_total=%llu retained=%llu overwritten=%llu copy8={",
	             (unsigned long long)copy_total,
	             (unsigned long long)copy_retained,
	             (unsigned long long)(copy_total - copy_retained)))
		return false;
	for (uint64_t i = copy_total - copy_retained; i < copy_total; ++i) {
		const AtiR100Copy8Event *event = &d->r100_copy8_decisions[
		    i % ATI_R100_DECISION_TIMELINE_SLOTS];
		if (!appendf(buf, len, &used,
		             "%s%llu/%llu/%c/d%08x/g%u/e%u%u/r%04x/"
		             "%u,%u>%u,%u+%ux%u",
		             i == copy_total - copy_retained ? "" : ",",
		             (unsigned long long)event->tick,
		             (unsigned long long)event->seq,
		             event->decision == 2u ? 'A' : 'R', event->surface,
		             event->guicntl, event->src_endian, event->dst_endian,
		             event->reasons, event->src_x, event->src_y,
		             event->dst_x, event->dst_y, event->width, event->height))
			return false;
	}
	const uint64_t reject_total = d->r100_copy8_reject_total;
	const uint64_t reject_retained = reject_total < ATI_R100_DECISION_TIMELINE_SLOTS
	        ? reject_total : ATI_R100_DECISION_TIMELINE_SLOTS;
	if (!appendf(buf, len, &used,
	             "} copy8_reject_total=%llu retained=%llu overwritten=%llu "
	             "copy8_rejects={",
	             (unsigned long long)reject_total,
	             (unsigned long long)reject_retained,
	             (unsigned long long)(reject_total - reject_retained)))
		return false;
	for (uint64_t i = reject_total - reject_retained; i < reject_total; ++i) {
		const AtiR100Copy8Event *event = &d->r100_copy8_rejects[
		    i % ATI_R100_DECISION_TIMELINE_SLOTS];
		if (!appendf(buf, len, &used,
		             "%s%llu/%llu/d%08x/g%u/e%u%u/r%04x/"
		             "%u,%u>%u,%u+%ux%u",
		             i == reject_total - reject_retained ? "" : ",",
		             (unsigned long long)event->tick,
		             (unsigned long long)event->seq, event->surface,
		             event->guicntl, event->src_endian, event->dst_endian,
		             event->reasons, event->src_x, event->src_y,
		             event->dst_x, event->dst_y, event->width, event->height))
			return false;
	}
	const uint64_t triplet_total = d->r100_triplet_event_total;
	const uint64_t triplet_retained =
	    triplet_total < ATI_R100_DECISION_TIMELINE_SLOTS
	        ? triplet_total : ATI_R100_DECISION_TIMELINE_SLOTS;
	if (!appendf(buf, len, &used,
	             "} triplet_total=%llu retained=%llu overwritten=%llu "
	             "family_overflow=%llu triplets={",
	             (unsigned long long)triplet_total,
	             (unsigned long long)triplet_retained,
	             (unsigned long long)(triplet_total - triplet_retained),
	             (unsigned long long)d->r100_triplet_family_overflow))
		return false;
	for (uint64_t i = triplet_total - triplet_retained;
	     i < triplet_total; ++i) {
		const AtiR100TripletEvent *event = &d->r100_triplet_events[
		    i % ATI_R100_DECISION_TIMELINE_SLOTS];
		if (!appendf(buf, len, &used,
		             "%s%llu/%llu/%c%c/d%08x/f%u/o%x/a%x/dst%u,%u+%ux%u",
		             i == triplet_total - triplet_retained ? "" : ",",
		             (unsigned long long)event->tick,
		             (unsigned long long)event->seq,
		             event->kind == 1u ? 'M' : event->kind == 2u ? 'U' : 'C',
		             event->decision == 2u ? 'A' : 'R', event->descriptor,
		             event->fail, event->observed_stages,
		             event->accepted_stages, event->dst_x, event->dst_y,
		             event->width, event->height))
			return false;
	}
	return appendf(buf, len, &used, "}");
}

bool AtiRage128ProbeFormatPM4PaintDecisionTimeline(
    const AtiRage128ProbeDevice *d, char *buf, size_t len)
{
	if (d == NULL || buf == NULL || !d->initialized ||
	    len < ATI_RAGE128_PM4_PAINT_DECISION_FORMAT_CAP ||
	    (d->pm4_paint_accept_total == 0u && d->pm4_paint_reject_total == 0u))
		return false;
	size_t used = 0;
	const uint64_t totals[2] = {
		d->pm4_paint_accept_total, d->pm4_paint_reject_total
	};
	const AtiRage128PM4PaintDecision *rings[2] = {
		d->pm4_paint_accepts, d->pm4_paint_rejects
	};
	const char *names[2] = {"accepted", "rejected"};
	for (unsigned ring = 0; ring < 2u; ++ring) {
		const uint64_t retained = totals[ring] < ATI_RAGE128_PM4_PAINT_DECISION_SLOTS
		    ? totals[ring] : ATI_RAGE128_PM4_PAINT_DECISION_SLOTS;
		if (!appendf(buf, len, &used,
		             "%s%s_total=%llu retained=%llu overwritten=%llu %s={",
		             ring ? " " : "", names[ring],
		             (unsigned long long)totals[ring],
		             (unsigned long long)retained,
		             (unsigned long long)(totals[ring] - retained), names[ring]))
			return false;
		for (uint64_t i = totals[ring] - retained; i < totals[ring]; ++i) {
			const AtiRage128PM4PaintDecision *event =
			    &rings[ring][i % ATI_RAGE128_PM4_PAINT_DECISION_SLOTS];
			if (!appendf(buf, len, &used,
			             "%s%llu/%llu/%c/r%02x/s%u/v%u/raw%u/"
			             "o%08x/p%08x/g%08x/c%08x/n%u/"
			             "u%u,%u-%u,%u/b%x",
			             i == totals[ring] - retained ? "" : ",",
			             (unsigned long long)event->launch,
			             (unsigned long long)event->seq,
			             event->decision == 2u ? 'A' : 'R', event->reasons,
			             event->packet_words, event->state_valid, event->raw_valid,
			             event->default_offset, event->default_pitch,
			             event->gui, event->color, event->rect_count,
			             event->union_left, event->union_top,
			             event->union_right, event->union_bottom,
			             event->artifact_overlap))
				return false;
		}
		if (!appendf(buf, len, &used, "}"))
			return false;
	}
	return true;
}

bool AtiRage128ProbeFormatR100Size20Timeline(
    const AtiRage128ProbeDevice *d, char *buf, size_t len)
{
	if (d == NULL || buf == NULL || !d->initialized ||
	    !d->r100_cp_fence_timeline_enabled ||
	    len < ATI_R100_SIZE20_TIMELINE_FORMAT_CAP)
		return false;
	size_t used = 0;
	const uint64_t total = d->r100_size20_event_total;
	const uint64_t retained = total < ATI_R100_SIZE20_TIMELINE_SLOTS
	    ? total : ATI_R100_SIZE20_TIMELINE_SLOTS;
	if (!appendf(buf, len, &used,
	             "total=%llu retained=%llu overwritten=%llu rejects=%llu events={",
	             (unsigned long long)total, (unsigned long long)retained,
	             (unsigned long long)(total - retained),
	             (unsigned long long)d->r100_size20_reject_total))
		return false;
	for (uint64_t i = total - retained; i < total; ++i) {
		const AtiR100Size20Event *event = &d->r100_size20_events[
		    i % ATI_R100_SIZE20_TIMELINE_SLOTS];
		if (!appendf(buf, len, &used,
		             "%s%llu/%llu/%c/f%u/r%04x/h%08x/c%08x/d%08x/"
		             "s%08x/t%08x/g%u/e%u%u/v%u/k%u/src%u+%u/"
		             "dst%u,%u+%ux%u/b%x",
		             i == total - retained ? "" : ",",
		             (unsigned long long)event->tick,
		             (unsigned long long)event->seq,
		             event->decision == 2u ? 'A' : 'R', event->fail,
		             event->reasons, event->header, event->control,
		             event->descriptor, event->state, event->trailer,
		             event->guicntl, event->src_endian, event->dst_endian,
		             event->structural_valid, event->catalog_match,
		             event->src_y, event->src_height, event->dst_x,
		             event->dst_y, event->dst_width, event->dst_height,
		             event->box_overlap))
			return false;
	}
	const uint64_t reject_total = d->r100_size20_reject_total;
	const uint64_t reject_retained = reject_total < ATI_R100_SIZE20_TIMELINE_SLOTS
	    ? reject_total : ATI_R100_SIZE20_TIMELINE_SLOTS;
	if (!appendf(buf, len, &used,
	             "} reject_retained=%llu reject_overwritten=%llu rejects={",
	             (unsigned long long)reject_retained,
	             (unsigned long long)(reject_total - reject_retained)))
		return false;
	for (uint64_t i = reject_total - reject_retained; i < reject_total; ++i) {
		const AtiR100Size20Event *event = &d->r100_size20_rejects[
		    i % ATI_R100_SIZE20_TIMELINE_SLOTS];
		if (!appendf(buf, len, &used,
		             "%s%llu/%llu/r%04x/d%08x/v%u/k%u/"
		             "dst%u,%u+%ux%u/b%x",
		             i == reject_total - reject_retained ? "" : ",",
		             (unsigned long long)event->tick,
		             (unsigned long long)event->seq, event->reasons,
		             event->descriptor, event->structural_valid,
		             event->catalog_match, event->dst_x, event->dst_y,
		             event->dst_width, event->dst_height,
		             event->box_overlap))
			return false;
	}
	return appendf(buf, len, &used, "}");
}

static const uint32_t kAtiRage128StateTag = 0x38323152u; /* "R128" */
/* v1: pre-L7 state layout; v2: appends PM4 FOG_TABLE index/valid/256-entry LUT at block tail. */
static const uint16_t kAtiRage128StateVersion = 2u;

/* Exact BAR2 dword offsets whose guest-authored last_write is read back in
 * AtiRage128ProbeRead (issue #681). */
static const uint32_t kAtiReadbackOffsets[6] = {
	0x0208u, 0x0228u, 0x0704u, 0x0710u, 0x07a4u, 0x0b44u
};

bool AtiRage128ProbeDevice::SaveState(DeviceStateWriter &w) const
{
	const bool has_v3_r2d = this->r2d_cmp_valid != 0u || this->r2d_sc_valid != 0u;
	const uint16_t save_version = has_v3_r2d ? 3u : kAtiRage128StateVersion;
	if (!w.BeginBlock(kAtiRage128StateTag, save_version))
		return false;

	if (!w.WriteU32(this->base) ||
	    !w.WriteBool(this->initialized) ||
	    !w.WriteU64(this->generation) ||
	    !w.WriteBool(this->coherent_apertures) ||
	    !w.WriteBool(this->r100_identity) ||
	    !w.WriteBool(this->mem_cntl_low_byte_valid) ||
	    !w.WriteU8(this->mem_cntl_low_byte_value) ||
	    !w.WriteBool(this->r100_mc_agp_location_written) ||
	    !w.WriteU32(this->r100_mc_agp_location) ||
	    !w.WriteBool(this->r100_scratch_writeback_enabled) ||
	    !w.WriteBool(this->r100_scratch_umsk_valid) ||
	    !w.WriteBool(this->r100_scratch_addr_valid) ||
	    !w.WriteU32(this->r100_scratch_umsk) ||
	    !w.WriteU32(this->r100_scratch_addr) ||
	    !w.WriteU32(this->r100_rbbm_guicntl) ||
	    !w.WriteU32(this->r100_dp_dst_endian) ||
	    !w.WriteU32(this->r100_dp_src_endian) ||
	    !w.WriteBool(this->r100_cp_enabled) ||
	    !w.WriteBool(this->r100_cp_prior_ok) ||
	    !w.WriteBool(this->r100_cp_fifo_type0) ||
	    !w.WriteU32(this->r100_cp_fifo_words_left) ||
	    !w.WriteU32(this->r100_cp_fifo_reg) ||
	    !w.WriteU32(this->r100_cp_fifo_reg_index) ||
	    !w.WriteU32(this->r100_cp_ib_base) ||
	    !w.WriteU32(this->r100_cp_ib_size) ||
	    !w.WriteU8(this->r100_cursor32_stages) ||
	    !w.WriteBool(this->vblank_irq_registers) ||
	    !w.WriteU32(this->gen_int_cntl) ||
	    !w.WriteU32(this->gen_int_status) ||
	    !w.WriteBool(this->irq_asserted))
		return false;

	for (int i = 0; i < 5; ++i) {
		if (!w.WriteU32(this->cursor_regs_logical[i]))
			return false;
	}
	if (!w.WriteU8(this->cursor_posn_half_mask) ||
	    !w.WriteU32(this->crtc_gen_cntl_latch) ||
	    !w.WriteBool(this->crtc_gen_cntl_seen) ||
	    !w.WriteU8(this->xclk_cntl_valid_lanes) ||
	    !w.WriteU16(this->xclk_cntl) ||
	    !w.WriteU8(this->pll_selector) ||
	    !w.WriteBool(this->x_mpll_ref_div_valid) ||
	    !w.WriteU8(this->x_mpll_ref_div) ||
	    !w.WriteBool(this->ext_mem_cntl_valid) ||
	    !w.WriteU32(this->ext_mem_cntl_bus_value) ||
	    !w.WriteU8(this->sdram_mode_stage) ||
	    !w.WriteU32(this->sdram_mode_bus_value) ||
	    !w.WriteU8(this->config_cntl_low_stage) ||
	    !w.WriteU8(this->config_cntl_low_bus_value) ||
	    !w.WriteU8(this->crtc_pix_width_stage) ||
	    !w.WriteU8(this->crtc_pix_width_bus_value) ||
	    !w.WriteU8(this->dac_cntl_stage) ||
	    !w.WriteU32(this->dac_cntl_bus_value) ||
	    !w.WriteBool(this->ppll_ref_div_writeback) ||
	    !w.WriteBool(this->ppll_ref_div_latched) ||
	    !w.WriteBool(this->ppll_ref_div_served) ||
	    !w.WriteU16(this->ppll_ref_div_bus_value) ||
	    !w.WriteBool(this->pci_gart_page_valid) ||
	    !w.WriteU32(this->pci_gart_page) ||
	    !w.WriteBool(this->agp_gart_page_valid) ||
	    !w.WriteU32(this->agp_gart_page) ||
	    !w.WriteU32(this->pm4_fifo_words_left) ||
	    !w.WriteU32(this->pm4_fifo_reg) ||
	    !w.WriteU32(this->pm4_fifo_reg_index) ||
	    !w.WriteBool(this->pm4_fifo_type0) ||
	    !w.WriteBool(this->pm4_fifo_one_reg_wr) ||
	    !w.WriteU32(this->pm4_indoff) ||
	    !w.WriteU32(this->pm4_indsize) ||
	    !w.WriteBool(this->pm4_default_offset_valid) ||
	    !w.WriteBool(this->pm4_default_pitch_valid) ||
	    !w.WriteU32(this->pm4_default_offset) ||
	    !w.WriteU32(this->pm4_default_pitch) ||
	    !w.WriteU32(this->pm4_default_sc_bottom_right) ||
	    !w.WriteBool(this->pm4_default_sc_valid) ||
	    !w.WriteBool(this->pm4_dp_datatype_valid) ||
	    !w.WriteU32(this->pm4_dp_datatype) ||
	    !w.WriteU8(this->pm4_dp_datatype_provenance) ||
	    !w.WriteU16(this->pm4_3d_context_valid))
		return false;

	for (size_t i = 0; i < ATI_RAGE128_3D_CONTEXT_DWORDS; ++i) {
		if (!w.WriteU32(this->pm4_3d_context[i])) return false;
	}
	if (!w.WriteU16(this->pm4_3d_prim_tex_valid))
		return false;
	for (size_t i = 0; i < ATI_RAGE128_PRIM_TEX_DWORDS; ++i) {
		if (!w.WriteU32(this->pm4_3d_prim_tex[i])) return false;
	}
	if (!w.WriteU16(this->pm4_3d_sec_tex_valid))
		return false;
	for (size_t i = 0; i < ATI_RAGE128_SEC_TEX_DWORDS; ++i) {
		if (!w.WriteU32(this->pm4_3d_sec_tex[i])) return false;
	}

	if (!w.WriteU32(this->pm4_mc_src1_cntl) ||
	    !w.WriteBool(this->pm4_mc_src1_cntl_valid) ||
	    !w.WriteU32(this->pm4_scale_3d_cntl) ||
	    !w.WriteBool(this->pm4_scale_3d_cntl_valid) ||
	    !w.WriteU32(this->pm4_vc_fpu_setup) ||
	    !w.WriteBool(this->pm4_vc_fpu_setup_valid) ||
	    !w.WriteU32(this->pm4_constant_color) ||
	    !w.WriteBool(this->pm4_constant_color_valid) ||
	    !w.WriteU32(this->r2d_gui) ||
	    !w.WriteU32(this->r2d_dst_y_x) ||
	    !w.WriteU32(this->r2d_src_y_x) ||
	    !w.WriteU32(this->r2d_brush_frgd) ||
	    !w.WriteU32(this->r2d_dp_cntl) ||
	    !w.WriteU32(this->r2d_valid) ||
	    !w.WriteU32(this->r2d_cmp_control) ||
	    !w.WriteU32(this->r2d_cmp_src) ||
	    !w.WriteU32(this->r2d_cmp_dst) ||
	    !w.WriteU32(this->r2d_cmp_mask) ||
	    !w.WriteU32(this->r2d_write_mask) ||
	    !w.WriteBool(this->pm4_2d_enabled) ||
	    !w.WriteBool(this->pm4_2d_general) ||
	    !w.WriteBool(this->pm4_default_hostdata_execute_enabled) ||
	    !w.WriteBool(this->pm4_3d_enabled) ||
	    !w.WriteBool(this->pm4_lower_hostdata_execute_enabled) ||
	    !w.WriteBool(this->pm4_large_hostdata_execute_enabled) ||
	    !w.WriteBool(this->pm4_split_hostdata_execute_enabled) ||
	    !w.WriteBool(this->pm4_general_hostdata_execute_enabled) ||
	    !w.WriteBool(this->pm4_3d_topology_expand_enabled) ||
	    !w.WriteBool(this->pm4_depth_clear_enabled) ||
	    !w.WriteBool(this->pm4_large_hostdata_body_pending) ||
	    !w.WriteU16(this->pm4_large_hostdata_next_y) ||
	    !w.WriteU16(this->pm4_large_hostdata_rows) ||
	    !w.WriteU32(this->pm4_large_hostdata_descriptor) ||
	    !w.WriteU64(this->pm4_large_hostdata_body_seq) ||
	    !w.WriteU64(this->reads) ||
	    !w.WriteU64(this->writes) ||
	    !w.WriteU64(this->invalid_accesses) ||
	    !w.WriteU64(this->vblank_ticks) ||
	    !w.WriteU64(this->irq_assertions) ||
	    !w.WriteU64(this->irq_deassertions) ||
	    !w.WriteU64(this->pm4_launches) ||
	    !w.WriteU64(this->r100_cp_launches) ||
	    !w.WriteU64(this->r100_cp_completed))
		return false;

	for (size_t i = 0; i < 6; ++i) {
		const uint32_t idx = kAtiReadbackOffsets[i] >> 2u;
		if (!w.WriteU32(this->write_count[idx]) ||
		    !w.WriteU32(this->last_write[idx]))
			return false;
	}
	if (!w.WriteU32(this->pm4_fog_table_index) ||
	    !w.WriteBool(this->pm4_fog_table_valid))
		return false;
	for (size_t i = 0; i < ATI_RAGE128_FOG_TABLE_ENTRIES; ++i) {
		if (!w.WriteU8(this->pm4_fog_table[i]))
			return false;
	}
	if (has_v3_r2d &&
	    (!w.WriteU32(this->r2d_cmp_valid) ||
	     !w.WriteU32(this->r2d_sc_left) ||
	     !w.WriteU32(this->r2d_sc_right) ||
	     !w.WriteU32(this->r2d_sc_top) ||
	     !w.WriteU32(this->r2d_sc_bottom) ||
	     !w.WriteU32(this->r2d_sc_valid)))
		return false;
	return w.EndBlock();
}

bool AtiRage128ProbeDevice::LoadState(DeviceStateReader &r)
{
	DeviceStateReader sub;
	uint32_t block_tag = 0;
	uint16_t block_version = 0;
	if (!r.ReadAnyBlock(&block_tag, &block_version, NULL, &sub))
		return false;
	if (block_tag != kAtiRage128StateTag ||
	    (block_version != 1u && block_version != 2u && block_version != 3u))
		return false;

	uint32_t base_v = 0;
	bool init_v = false;
	uint64_t gen_v = 0;
	bool coh_v = false, r100_v = false, mem_cntl_valid_v = false;
	uint8_t mem_cntl_val_v = 0;
	bool mc_agp_w_v = false;
	uint32_t mc_agp_v = 0;
	bool scratch_en_v = false, scratch_umsk_ok_v = false, scratch_addr_ok_v = false;
	uint32_t scratch_umsk_v = 0, scratch_addr_v = 0;
	uint32_t guicntl_v = 0, dst_end_v = 0, src_end_v = 0;
	bool cp_en_v = false, cp_prior_v = false, cp_type0_v = false;
	uint32_t cp_left_v = 0, cp_reg_v = 0, cp_ridx_v = 0, cp_base_v = 0, cp_size_v = 0;
	uint8_t cur32_st_v = 0;
	bool vblank_en_v = false, irq_asserted_v = false;
	uint32_t gen_cntl_v = 0, gen_stat_v = 0;
	uint32_t cur_regs_v[5];
	uint8_t cur_half_v = 0;
	uint32_t crtc_latch_v = 0;
	bool crtc_seen_v = false;
	uint8_t xclk_lanes_v = 0, pll_sel_v = 0;
	uint16_t xclk_v = 0;
	bool xmpll_ok_v = false;
	uint8_t xmpll_v = 0;
	bool ext_mem_ok_v = false;
	uint32_t ext_mem_v = 0;
	uint8_t sdram_st_v = 0;
	uint32_t sdram_v = 0;
	uint8_t cfg_st_v = 0, cfg_v = 0;
	uint8_t pix_st_v = 0, pix_v = 0;
	uint8_t dac_st_v = 0;
	uint32_t dac_v = 0;
	bool ppll_wb_v = false, ppll_lat_v = false, ppll_srv_v = false;
	uint16_t ppll_bus_v = 0;
	bool pci_gart_ok_v = false, agp_gart_ok_v = false;
	uint32_t pci_gart_v = 0, agp_gart_v = 0;
	uint32_t fifo_left_v = 0, fifo_reg_v = 0, fifo_ridx_v = 0;
	bool fifo_type0_v = false, fifo_one_v = false;
	uint32_t indoff_v = 0, indsize_v = 0;
	bool def_off_ok_v = false, def_pitch_ok_v = false, def_sc_ok_v = false;
	uint32_t def_off_v = 0, def_pitch_v = 0, def_sc_v = 0;
	bool dp_dt_ok_v = false;
	uint32_t dp_dt_v = 0;
	uint8_t dp_dt_prov_v = 0;
	uint16_t ctx_valid_v = 0, ptex_valid_v = 0, stex_valid_v = 0;
	uint32_t ctx_v[ATI_RAGE128_3D_CONTEXT_DWORDS];
	uint32_t ptex_v[ATI_RAGE128_PRIM_TEX_DWORDS];
	uint32_t stex_v[ATI_RAGE128_SEC_TEX_DWORDS];
	uint32_t mc_src1_v = 0, scale3d_v = 0, vcfpu_v = 0, ccolor_v = 0;
	bool mc_src1_ok_v = false, scale3d_ok_v = false, vcfpu_ok_v = false, ccolor_ok_v = false;
	uint32_t fog_idx_v = 0;
	bool fog_valid_v = false;
	uint8_t fog_tbl_v[ATI_RAGE128_FOG_TABLE_ENTRIES] = {};
	uint32_t r2d_gui_v = 0, r2d_dyx_v = 0, r2d_syx_v = 0, r2d_bfg_v = 0, r2d_dpc_v = 0, r2d_val_v = 0;
	uint32_t r2d_cc_v = 0, r2d_cs_v = 0, r2d_cd_v = 0, r2d_cm_v = 0, r2d_wm_v = 0;
	uint32_t r2d_cmp_val_v = 0, r2d_scl_v = 0, r2d_scr_v = 0, r2d_sct_v = 0, r2d_scb_v = 0, r2d_scv_v = 0;
	bool en_2d_v = false, en_2dg_v = false, en_defhd_v = false, en_3d_v = false;
	bool en_low_v = false, en_lrg_v = false, en_spl_v = false, en_gen_v = false;
	bool en_topo_v = false, en_dclr_v = false, lrg_pend_v = false;
	uint16_t lrg_ny_v = 0, lrg_rows_v = 0;
	uint32_t lrg_desc_v = 0;
	uint64_t lrg_seq_v = 0;
	uint64_t c_reads = 0, c_writes = 0, c_inv = 0, c_vbl = 0, c_irqa = 0, c_irqd = 0;
	uint64_t c_pm4l = 0, c_cpl = 0, c_cpc = 0;
	uint32_t rb_wc[6], rb_lw[6];

	if (!sub.ReadU32(&base_v) ||
	    !sub.ReadBool(&init_v) ||
	    !sub.ReadU64(&gen_v) ||
	    !sub.ReadBool(&coh_v) ||
	    !sub.ReadBool(&r100_v) ||
	    !sub.ReadBool(&mem_cntl_valid_v) ||
	    !sub.ReadU8(&mem_cntl_val_v) ||
	    !sub.ReadBool(&mc_agp_w_v) ||
	    !sub.ReadU32(&mc_agp_v) ||
	    !sub.ReadBool(&scratch_en_v) ||
	    !sub.ReadBool(&scratch_umsk_ok_v) ||
	    !sub.ReadBool(&scratch_addr_ok_v) ||
	    !sub.ReadU32(&scratch_umsk_v) ||
	    !sub.ReadU32(&scratch_addr_v) ||
	    !sub.ReadU32(&guicntl_v) ||
	    !sub.ReadU32(&dst_end_v) ||
	    !sub.ReadU32(&src_end_v) ||
	    !sub.ReadBool(&cp_en_v) ||
	    !sub.ReadBool(&cp_prior_v) ||
	    !sub.ReadBool(&cp_type0_v) ||
	    !sub.ReadU32(&cp_left_v) ||
	    !sub.ReadU32(&cp_reg_v) ||
	    !sub.ReadU32(&cp_ridx_v) ||
	    !sub.ReadU32(&cp_base_v) ||
	    !sub.ReadU32(&cp_size_v) ||
	    !sub.ReadU8(&cur32_st_v) ||
	    !sub.ReadBool(&vblank_en_v) ||
	    !sub.ReadU32(&gen_cntl_v) ||
	    !sub.ReadU32(&gen_stat_v) ||
	    !sub.ReadBool(&irq_asserted_v))
		return false;

	for (int i = 0; i < 5; ++i) {
		if (!sub.ReadU32(&cur_regs_v[i])) return false;
	}
	if (!sub.ReadU8(&cur_half_v) ||
	    !sub.ReadU32(&crtc_latch_v) ||
	    !sub.ReadBool(&crtc_seen_v) ||
	    !sub.ReadU8(&xclk_lanes_v) ||
	    !sub.ReadU16(&xclk_v) ||
	    !sub.ReadU8(&pll_sel_v) ||
	    !sub.ReadBool(&xmpll_ok_v) ||
	    !sub.ReadU8(&xmpll_v) ||
	    !sub.ReadBool(&ext_mem_ok_v) ||
	    !sub.ReadU32(&ext_mem_v) ||
	    !sub.ReadU8(&sdram_st_v) ||
	    !sub.ReadU32(&sdram_v) ||
	    !sub.ReadU8(&cfg_st_v) ||
	    !sub.ReadU8(&cfg_v) ||
	    !sub.ReadU8(&pix_st_v) ||
	    !sub.ReadU8(&pix_v) ||
	    !sub.ReadU8(&dac_st_v) ||
	    !sub.ReadU32(&dac_v) ||
	    !sub.ReadBool(&ppll_wb_v) ||
	    !sub.ReadBool(&ppll_lat_v) ||
	    !sub.ReadBool(&ppll_srv_v) ||
	    !sub.ReadU16(&ppll_bus_v) ||
	    !sub.ReadBool(&pci_gart_ok_v) ||
	    !sub.ReadU32(&pci_gart_v) ||
	    !sub.ReadBool(&agp_gart_ok_v) ||
	    !sub.ReadU32(&agp_gart_v) ||
	    !sub.ReadU32(&fifo_left_v) ||
	    !sub.ReadU32(&fifo_reg_v) ||
	    !sub.ReadU32(&fifo_ridx_v) ||
	    !sub.ReadBool(&fifo_type0_v) ||
	    !sub.ReadBool(&fifo_one_v) ||
	    !sub.ReadU32(&indoff_v) ||
	    !sub.ReadU32(&indsize_v) ||
	    !sub.ReadBool(&def_off_ok_v) ||
	    !sub.ReadBool(&def_pitch_ok_v) ||
	    !sub.ReadU32(&def_off_v) ||
	    !sub.ReadU32(&def_pitch_v) ||
	    !sub.ReadU32(&def_sc_v) ||
	    !sub.ReadBool(&def_sc_ok_v) ||
	    !sub.ReadBool(&dp_dt_ok_v) ||
	    !sub.ReadU32(&dp_dt_v) ||
	    !sub.ReadU8(&dp_dt_prov_v) ||
	    !sub.ReadU16(&ctx_valid_v))
		return false;

	for (size_t i = 0; i < ATI_RAGE128_3D_CONTEXT_DWORDS; ++i) {
		if (!sub.ReadU32(&ctx_v[i])) return false;
	}
	if (!sub.ReadU16(&ptex_valid_v)) return false;
	for (size_t i = 0; i < ATI_RAGE128_PRIM_TEX_DWORDS; ++i) {
		if (!sub.ReadU32(&ptex_v[i])) return false;
	}
	if (!sub.ReadU16(&stex_valid_v)) return false;
	for (size_t i = 0; i < ATI_RAGE128_SEC_TEX_DWORDS; ++i) {
		if (!sub.ReadU32(&stex_v[i])) return false;
	}

	if (!sub.ReadU32(&mc_src1_v) ||
	    !sub.ReadBool(&mc_src1_ok_v) ||
	    !sub.ReadU32(&scale3d_v) ||
	    !sub.ReadBool(&scale3d_ok_v) ||
	    !sub.ReadU32(&vcfpu_v) ||
	    !sub.ReadBool(&vcfpu_ok_v) ||
	    !sub.ReadU32(&ccolor_v) ||
	    !sub.ReadBool(&ccolor_ok_v) ||
	    !sub.ReadU32(&r2d_gui_v) ||
	    !sub.ReadU32(&r2d_dyx_v) ||
	    !sub.ReadU32(&r2d_syx_v) ||
	    !sub.ReadU32(&r2d_bfg_v) ||
	    !sub.ReadU32(&r2d_dpc_v) ||
	    !sub.ReadU32(&r2d_val_v) ||
	    !sub.ReadU32(&r2d_cc_v) ||
	    !sub.ReadU32(&r2d_cs_v) ||
	    !sub.ReadU32(&r2d_cd_v) ||
	    !sub.ReadU32(&r2d_cm_v) ||
	    !sub.ReadU32(&r2d_wm_v) ||
	    !sub.ReadBool(&en_2d_v) ||
	    !sub.ReadBool(&en_2dg_v) ||
	    !sub.ReadBool(&en_defhd_v) ||
	    !sub.ReadBool(&en_3d_v) ||
	    !sub.ReadBool(&en_low_v) ||
	    !sub.ReadBool(&en_lrg_v) ||
	    !sub.ReadBool(&en_spl_v) ||
	    !sub.ReadBool(&en_gen_v) ||
	    !sub.ReadBool(&en_topo_v) ||
	    !sub.ReadBool(&en_dclr_v) ||
	    !sub.ReadBool(&lrg_pend_v) ||
	    !sub.ReadU16(&lrg_ny_v) ||
	    !sub.ReadU16(&lrg_rows_v) ||
	    !sub.ReadU32(&lrg_desc_v) ||
	    !sub.ReadU64(&lrg_seq_v) ||
	    !sub.ReadU64(&c_reads) ||
	    !sub.ReadU64(&c_writes) ||
	    !sub.ReadU64(&c_inv) ||
	    !sub.ReadU64(&c_vbl) ||
	    !sub.ReadU64(&c_irqa) ||
	    !sub.ReadU64(&c_irqd) ||
	    !sub.ReadU64(&c_pm4l) ||
	    !sub.ReadU64(&c_cpl) ||
	    !sub.ReadU64(&c_cpc))
		return false;

	for (size_t i = 0; i < 6; ++i) {
		if (!sub.ReadU32(&rb_wc[i]) || !sub.ReadU32(&rb_lw[i]))
			return false;
	}
	if (block_version >= 2u) {
		if (!sub.ReadU32(&fog_idx_v) ||
		    !sub.ReadBool(&fog_valid_v))
			return false;
		for (size_t i = 0; i < ATI_RAGE128_FOG_TABLE_ENTRIES; ++i) {
			if (!sub.ReadU8(&fog_tbl_v[i]))
				return false;
		}
	}
	if (block_version >= 3u) {
		if (!sub.ReadU32(&r2d_cmp_val_v) ||
		    !sub.ReadU32(&r2d_scl_v) ||
		    !sub.ReadU32(&r2d_scr_v) ||
		    !sub.ReadU32(&r2d_sct_v) ||
		    !sub.ReadU32(&r2d_scb_v) ||
		    !sub.ReadU32(&r2d_scv_v))
			return false;
	}
	if (!sub.ExpectEOF())
		return false;

	/* Reset via AtiRage128ProbeReset to invalidate GART cache, clear diagnostic
	 * trace rings, and preserve every wired host callback & opaque pointer
	 * without triggering a spurious IRQ deassert edge during restore. */
	this->irq_asserted = false;
	AtiRage128ProbeReset(this);

	this->base = base_v;
	this->initialized = init_v;
	this->generation = gen_v;
	this->coherent_apertures = coh_v;
	this->r100_identity = r100_v;
	this->mem_cntl_low_byte_valid = mem_cntl_valid_v;
	this->mem_cntl_low_byte_value = mem_cntl_val_v;
	this->r100_mc_agp_location_written = mc_agp_w_v;
	this->r100_mc_agp_location = mc_agp_v;
	this->r100_scratch_writeback_enabled = scratch_en_v;
	this->r100_scratch_umsk_valid = scratch_umsk_ok_v;
	this->r100_scratch_addr_valid = scratch_addr_ok_v;
	this->r100_scratch_umsk = scratch_umsk_v;
	this->r100_scratch_addr = scratch_addr_v;
	this->r100_rbbm_guicntl = guicntl_v;
	this->r100_dp_dst_endian = dst_end_v;
	this->r100_dp_src_endian = src_end_v;
	this->r100_cp_enabled = cp_en_v;
	this->r100_cp_prior_ok = cp_prior_v;
	this->r100_cp_fifo_type0 = cp_type0_v;
	this->r100_cp_fifo_words_left = cp_left_v;
	this->r100_cp_fifo_reg = cp_reg_v;
	this->r100_cp_fifo_reg_index = cp_ridx_v;
	this->r100_cp_ib_base = cp_base_v;
	this->r100_cp_ib_size = cp_size_v;
	this->r100_cursor32_stages = cur32_st_v;
	this->vblank_irq_registers = vblank_en_v;
	this->gen_int_cntl = gen_cntl_v;
	this->gen_int_status = gen_stat_v;
	this->irq_asserted = irq_asserted_v;
	for (int i = 0; i < 5; ++i)
		this->cursor_regs_logical[i] = cur_regs_v[i];
	this->cursor_posn_half_mask = cur_half_v;
	this->crtc_gen_cntl_latch = crtc_latch_v;
	this->crtc_gen_cntl_seen = crtc_seen_v;
	this->xclk_cntl_valid_lanes = xclk_lanes_v;
	this->xclk_cntl = xclk_v;
	this->pll_selector = pll_sel_v;
	this->x_mpll_ref_div_valid = xmpll_ok_v;
	this->x_mpll_ref_div = xmpll_v;
	this->ext_mem_cntl_valid = ext_mem_ok_v;
	this->ext_mem_cntl_bus_value = ext_mem_v;
	this->sdram_mode_stage = sdram_st_v;
	this->sdram_mode_bus_value = sdram_v;
	this->config_cntl_low_stage = cfg_st_v;
	this->config_cntl_low_bus_value = cfg_v;
	this->crtc_pix_width_stage = pix_st_v;
	this->crtc_pix_width_bus_value = pix_v;
	this->dac_cntl_stage = dac_st_v;
	this->dac_cntl_bus_value = dac_v;
	this->ppll_ref_div_writeback = ppll_wb_v;
	this->ppll_ref_div_latched = ppll_lat_v;
	this->ppll_ref_div_served = ppll_srv_v;
	this->ppll_ref_div_bus_value = ppll_bus_v;
	this->pci_gart_page_valid = pci_gart_ok_v;
	this->pci_gart_page = pci_gart_v;
	this->agp_gart_page_valid = agp_gart_ok_v;
	this->agp_gart_page = agp_gart_v;
	this->pm4_fifo_words_left = fifo_left_v;
	this->pm4_fifo_reg = fifo_reg_v;
	this->pm4_fifo_reg_index = fifo_ridx_v;
	this->pm4_fifo_type0 = fifo_type0_v;
	this->pm4_fifo_one_reg_wr = fifo_one_v;
	this->pm4_indoff = indoff_v;
	this->pm4_indsize = indsize_v;
	this->pm4_default_offset_valid = def_off_ok_v;
	this->pm4_default_pitch_valid = def_pitch_ok_v;
	this->pm4_default_offset = def_off_v;
	this->pm4_default_pitch = def_pitch_v;
	this->pm4_default_sc_bottom_right = def_sc_v;
	this->pm4_default_sc_valid = def_sc_ok_v;
	this->pm4_dp_datatype_valid = dp_dt_ok_v;
	this->pm4_dp_datatype = dp_dt_v;
	this->pm4_dp_datatype_provenance = dp_dt_prov_v;
	this->pm4_3d_context_valid = ctx_valid_v;
	memcpy(this->pm4_3d_context, ctx_v, sizeof(this->pm4_3d_context));
	this->pm4_3d_prim_tex_valid = ptex_valid_v;
	memcpy(this->pm4_3d_prim_tex, ptex_v, sizeof(this->pm4_3d_prim_tex));
	this->pm4_3d_sec_tex_valid = stex_valid_v;
	memcpy(this->pm4_3d_sec_tex, stex_v, sizeof(this->pm4_3d_sec_tex));
	this->pm4_mc_src1_cntl = mc_src1_v;
	this->pm4_mc_src1_cntl_valid = mc_src1_ok_v;
	this->pm4_scale_3d_cntl = scale3d_v;
	this->pm4_scale_3d_cntl_valid = scale3d_ok_v;
	this->pm4_vc_fpu_setup = vcfpu_v;
	this->pm4_vc_fpu_setup_valid = vcfpu_ok_v;
	this->pm4_constant_color = ccolor_v;
	this->pm4_constant_color_valid = ccolor_ok_v;
	this->pm4_fog_table_index = fog_idx_v;
	this->pm4_fog_table_valid = fog_valid_v;
	memcpy(this->pm4_fog_table, fog_tbl_v, sizeof(this->pm4_fog_table));
	this->r2d_gui = r2d_gui_v;
	this->r2d_dst_y_x = r2d_dyx_v;
	this->r2d_src_y_x = r2d_syx_v;
	this->r2d_brush_frgd = r2d_bfg_v;
	this->r2d_dp_cntl = r2d_dpc_v;
	this->r2d_valid = r2d_val_v;
	this->r2d_cmp_control = r2d_cc_v;
	this->r2d_cmp_src = r2d_cs_v;
	this->r2d_cmp_dst = r2d_cd_v;
	this->r2d_cmp_mask = r2d_cm_v;
	this->r2d_write_mask = r2d_wm_v;
	this->r2d_cmp_valid = r2d_cmp_val_v;
	this->r2d_sc_left = r2d_scl_v;
	this->r2d_sc_right = r2d_scr_v;
	this->r2d_sc_top = r2d_sct_v;
	this->r2d_sc_bottom = r2d_scb_v;
	this->r2d_sc_valid = r2d_scv_v;
	this->pm4_2d_enabled = en_2d_v;
	this->pm4_2d_general = en_2dg_v;
	this->pm4_default_hostdata_execute_enabled = en_defhd_v;
	this->pm4_3d_enabled = en_3d_v;
	this->pm4_lower_hostdata_execute_enabled = en_low_v;
	this->pm4_large_hostdata_execute_enabled = en_lrg_v;
	this->pm4_split_hostdata_execute_enabled = en_spl_v;
	this->pm4_general_hostdata_execute_enabled = en_gen_v;
	this->pm4_3d_topology_expand_enabled = en_topo_v;
	this->pm4_depth_clear_enabled = en_dclr_v;
	this->pm4_large_hostdata_body_pending = lrg_pend_v;
	this->pm4_large_hostdata_next_y = lrg_ny_v;
	this->pm4_large_hostdata_rows = lrg_rows_v;
	this->pm4_large_hostdata_descriptor = lrg_desc_v;
	this->pm4_large_hostdata_body_seq = lrg_seq_v;
	this->reads = c_reads;
	this->writes = c_writes;
	this->invalid_accesses = c_inv;
	this->vblank_ticks = c_vbl;
	this->irq_assertions = c_irqa;
	this->irq_deassertions = c_irqd;
	this->pm4_launches = c_pm4l;
	this->r100_cp_launches = c_cpl;
	this->r100_cp_completed = c_cpc;
	for (size_t i = 0; i < 6; ++i) {
		const uint32_t idx = kAtiReadbackOffsets[i] >> 2u;
		this->write_count[idx] = rb_wc[i];
		this->last_write[idx] = rb_lw[i];
	}
	return true;
}
