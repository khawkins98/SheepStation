/*
 *  main.h - Emulation core
 *
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

#ifndef MAIN_H
#define MAIN_H

#ifndef __STDC_CONSTANT_MACROS
# define __STDC_CONSTANT_MACROS 1
#endif
#ifdef __cplusplus
# include <cstdint>
#else
# include <stdint.h>
#endif

// Global variables
extern void *TOC;				// TOC pointer
extern void *R13;				// r13 register
extern uint32 KernelDataAddr;	// Address of Kernel Data
extern uint32 BootGlobsAddr;	// Address of BootGlobs structure at top of Mac RAM
extern uint32 PVR;				// Theoretical PVR
extern int64 CPUClockSpeed;		// Processor clock speed (Hz)
extern int64 BusClockSpeed;		// Bus clock speed (Hz)
extern int64 TimebaseSpeed;		// Timebase clock speed (Hz)
extern char* vde_sock;					// vde switch variable

#ifdef __BEOS__
extern system_info SysInfo;		// System information
#endif

// 68k register structure (for Execute68k())
struct M68kRegisters {
	uint32 d[8];
	uint32 a[8];
	uint32 pc;	// settable in EMUL_OP handlers to redirect 68k PC on return (kpx_cpu only)
};


// Shutdown/restart flags (set by emul_op handlers, read by main loop)
extern bool power_off_requested;
extern bool restart_requested;

// E2E harness: host-requested clean guest shutdown. Set by the SIGUSR1
// handler (async-signal-safe), read by the guest idle hook (OP_IDLE_TIME), which injects the
// ADB Power key (with dwell) so the guest shuts down from its own top-level event loop.
extern volatile int host_shutdown_requested;
extern volatile int host_restart_requested;

// Functions
extern void InitializeBootGlobs();
extern void InitializeLowMemory();
extern bool InitAll(const char *vmdir);
extern void ExitAll(void);
extern void Dump68kRegs(M68kRegisters *r);					// Dump 68k registers
extern void MakeExecutable(int dummy, uint32 start, uint32 length);	// Make code executable
extern void PatchAfterStartup(void);						// Patches after system startup
extern void QuitEmulator(void);								// Quit emulator (must only be called from main thread)
extern void QuitEmulatorFatalFault(void);					// Fatal guest-fault teardown (crash thread; skips CPU delete)
extern void RequestHostForceQuit(void);					// Unwind CPU; main thread performs teardown
extern void ErrorAlert(const char *text);					// Display error alert
extern void WarningAlert(const char *text);					// Display warning alert
extern bool ChoiceAlert(const char *text, const char *pos, const char *neg);	// Display choice alert

// Mutexes (non-recursive)
struct B2_mutex;
extern B2_mutex *B2_create_mutex(void);
extern void B2_lock_mutex(B2_mutex *mutex);
extern void B2_unlock_mutex(B2_mutex *mutex);
extern void B2_delete_mutex(B2_mutex *mutex);

// Interrupt flags
enum {
	INTFLAG_VIA = 1,	// 60.15Hz VBL
	INTFLAG_SERIAL = 2,	// Serial driver
	INTFLAG_ETHER = 4,	// Ethernet driver
	INTFLAG_AUDIO = 16,	// Audio block read
	INTFLAG_TIMER = 32,	// Time Manager
	INTFLAG_ADB = 64,	// ADB
	INTFLAG_SOUNDIN = 256	// Sound input data arrived
};

extern volatile uint32 InterruptFlags;						// Currently pending interrupts
extern void SetInterruptFlag(uint32);
extern void ClearInterruptFlag(uint32);
extern void TriggerInterrupt(void);							// Trigger SIGUSR1 interrupt in emulator thread
enum class NsWp3Backstop;
extern void TriggerInterruptBackstop(NsWp3Backstop kind);

extern void DisableInterrupt(void);							// Disable SIGUSR1 interrupt (can be nested)
extern void EnableInterrupt(void);							// Enable SIGUSR1 interrupt (can be nested)

// Restore immutable SheepShaver native-driver bridge words after the
// NewWorld NanoKernel has copied its physical low-memory working set.
extern void RepublishNativeDriverBridge(void);

// Diagnostic-only action boundary for the ATI repaint ledger. SDL calls this
// only for synthetic VNC input; the implementation is a no-op unless the
// explicit ledger gate is armed.
extern void NSATIRepaintLedgerMarkAction(const char *edge, uint32 detail);

// Read-only join for diagnostics that must prove a sample belongs to a bounded
// VNC action window rather than merely sharing its guest PC.
struct NSATIRepaintLedgerState {
	uint64 action_id, jit_store_next, jit_store_capacity, jit_store_overflow;
	uint64 jit_store_generation, close_action_id, refresh_generation, mode_generation;
	uint32 watch_offsets[4];
	bool enabled, boot_store_control, direct_window_started, direct_covered;
};
extern "C" bool NSATIRepaintLedgerGetState(NSATIRepaintLedgerState *state);
extern "C" bool NSATIRepaintLedgerGenerationState(uint64 generation,
	uint32 decoded_xrgb[4]);
extern "C" void NSATIRepaintLedgerMarkAppState(const char *app, const char *title,
	uint32 window, uint32 ticks);

// Diagnostic-only ATI watch manifest. It is a fixed POD ABI so SDL and VNC can
// snapshot one immutable, adapter-authenticated selection without sharing
// parser state or deriving guest words from host screenshot RGB.
enum NSATIWatchAdapter {
	NS_ATI_WATCH_ADAPTER_NONE = 0,
	NS_ATI_WATCH_ADAPTER_RAGE128 = 1,
	NS_ATI_WATCH_ADAPTER_R100_QD = 2
};
enum NSATIWatchPixelFormat {
	NS_ATI_WATCH_PIXEL_NONE = 0,
	NS_ATI_WATCH_PIXEL_RGB555_BE = 1,
	NS_ATI_WATCH_PIXEL_XRGB8888_BE = 2
};
struct NSATIWatchEntry {
	uint32 host_x, host_y, source_x, source_y;
	uint32 pixel_addr, pixel_bytes, aligned_cell_addr, cell_lane;
	uint32 raw_guest_cell, normalized_xrgb;
};
struct NSATIWatchManifest {
	uint32 abi_version, struct_size, adapter, pixel_format;
	uint32 vendor_id, device_id;
	char of_name[32];
	uint32 aperture_base, aperture_bytes, scanout_base, scanout_extent_bytes;
	uint32 pixmap_base, row_bytes;
	uint32 guest_width, guest_height, host_width, host_height;
	uint64 mode_generation, refresh_generation, close_action, run_nonce;
	uint64 screenshot_hash_fnv1a64;
	char screenshot_path[512];
	uint32 valid_mask;
	NSATIWatchEntry entries[4];
};
// Private diagnostic causality side table. This is published atomically with
// the manifest but intentionally is not part of its stable external-file ABI.
struct NSATIWatchEvidence {
	uint64 refresh_generation, mode_generation, close_action;
	uint64 close_chord_start_action, close_chord_end_action;
	uint64 jit_trace_generation, jit_trace_head;
};
extern "C" bool NSATIWatchManifestSnapshot(NSATIWatchManifest *manifest);
extern "C" bool NSATIWatchEvidenceSnapshot(NSATIWatchEvidence *evidence);
extern "C" bool NSATIWatchCausalSnapshot(NSATIWatchManifest *manifest,
	NSATIWatchEvidence *evidence);
extern "C" void NSATIWatchManifestScanPre(
	uint64 generation, uint64 mode_generation, uint32 base, uint32 row_bytes,
	uint32 width, uint32 height, uint32 host_width, uint32 host_height,
	uint32 pixel_type, uint32 pixel_size, uint32 cmp_count,
	uint32 cmp_size, uint32 clut_seed, bool indexed, bool unchanged,
	const uint8 *pixels, uint64 source_bytes);
extern "C" bool NSATIWatchManifestPoint(unsigned index, int *x, int *y);
extern "C" void NSATIWatchManifestStage(uint64 generation,
	const char *stage, uint32 valid_mask, const uint32 raw[4],
	const uint32 decoded_xrgb[4]);

/* Default-off Rage128Ps diagnostic ABI. A successful lookup identifies one
 * exact refresh generation; callers must not substitute a neighboring row when
 * this generation has been evicted or was never measured. */
enum NSATIFrameLifecycleStatus {
	NS_ATI_FRAME_LIFECYCLE_MISSING = 0,
	NS_ATI_FRAME_LIFECYCLE_UNIQUE_EXACT = 1,
	NS_ATI_FRAME_LIFECYCLE_NOJOIN = 2,
	NS_ATI_FRAME_LIFECYCLE_AMBIGUOUS = 3
};
enum NSATIFrameLifecycleStageFlags {
	NS_ATI_FRAME_LIFECYCLE_STAGE_COMPLETE = 1u << 0,
	NS_ATI_FRAME_LIFECYCLE_STAGE_MISMATCH = 1u << 1,
	NS_ATI_FRAME_LIFECYCLE_STAGE_CONFLICT = 1u << 2,
	NS_ATI_FRAME_LIFECYCLE_STAGE_VNC_GAP = 1u << 3
};
/* Ordered full-frame stages for one exact refresh generation. Four diagnostic
 * points cannot prove equality across the rest of a frame. */
enum NSATIFrameLifecycleFullStage {
	NS_ATI_FRAME_FULL_SCAN_PRE = 0,
	NS_ATI_FRAME_FULL_SCAN_POST,
	NS_ATI_FRAME_FULL_PRESENT_INPUT,
	NS_ATI_FRAME_FULL_VNC_SNAPSHOT,
	NS_ATI_FRAME_FULL_VNC_FRAMEBUFFER,
	NS_ATI_FRAME_FULL_COUNT
};
struct NSATIFrameLifecycleRecord {
	uint32 abi_version, struct_size, status, stage_mask;
	uint32 stage_point_masks[4], stage_flags;
	uint64 refresh_generation, copy_serial, copy_packet_seq;
	uint64 target_packet_seq, target_generation;
	uint32 src_offset, src_pitch_pixels, dst_offset, dst_pitch_pixels;
	uint32 bytes_per_pixel, width, height;
	uint64 post_copy_hash, scanout_hash;
	uint32 full_stage_seen_mask, full_stage_valid_mask, full_stage_flags;
	uint32 full_stage_width[NS_ATI_FRAME_FULL_COUNT];
	uint32 full_stage_height[NS_ATI_FRAME_FULL_COUNT];
	uint64 full_stage_hash[NS_ATI_FRAME_FULL_COUNT];
	/* Bounded precursor window for this exact generation. `precursor_reason` is
	 * NS_ATI_PRECURSOR_MEASURED only when the target-through-copy sequence was
	 * gap-free, the named target primitive was retained with matching identity,
	 * its sink evidence survived, its texture source was licensed, and its own
	 * destination span was unchanged at copy time. Any other value means this
	 * generation is UNMEASURED — never substitute a neighbouring window. */
	uint32 precursor_reason, precursor_decisions, precursor_gap_free;
	uint32 precursor_target_in_window;
	/* Upload coverage joined on an address the sampler decoded, never on a
	 * packed register value. */
	uint32 precursor_texture_upload_joined;
	uint64 precursor_texture_upload_seq;
	uint64 precursor_first_seq, precursor_last_seq, precursor_dropped_before;
	uint64 precursor_vertex_hash, precursor_texture_hash;
	/* The live source hash covers `precursor_texture_span` bytes at
	 * `precursor_texture_base`. The upload hash is provenance only: it is set
	 * when a measured upload still pending its consuming primitive covered that
	 * base, and it must never be read as a description of the live bytes. */
	uint64 precursor_texture_upload_hash;
	/* Exact sampled subrange as it existed immediately after the joined upload.
	 * Equality is a byte comparison, not an inference from these census fields. */
	uint64 precursor_texture_upload_range_hash;
	uint32 precursor_texture_upload_range_nonzero;
	uint32 precursor_texture_upload_range_equal;
	uint32 precursor_texture_upload_source_nonzero;
	uint32 precursor_texture_upload_source_words;
	uint32 precursor_texture_upload_producer_kind;
	uint32 precursor_texture_source_nonzero;
	uint32 precursor_vertex_words, precursor_format, precursor_control;
	/* The authored scissor rectangle, reported as context only. It is not the
	 * span any hash covers; see precursor_raster_*. */
	uint32 precursor_bounds_left, precursor_bounds_top;
	uint32 precursor_bounds_right, precursor_bounds_bottom;
	uint64 precursor_depth_covered, precursor_depth_written;
	uint64 precursor_triangles_clipped, precursor_triangles_degenerate;
	uint64 precursor_triangles_rastered, precursor_color_fragments;
	/* Fragments that really sampled a texture, and the mips the sampler chose
	 * by LOD. `precursor_texture_none` records "sampled nothing" as its own
	 * measured state rather than as a missing hash. */
	uint64 precursor_texture_fragments, precursor_texture_taps;
	uint64 precursor_texture_taps_nonzero;
	/* The decoded storage range the sampler actually read. */
	uint64 precursor_texture_addr_min, precursor_texture_addr_max;
	uint64 precursor_texture_source_bytes;
	uint32 precursor_texture_mip_mask, precursor_texture_none;
	/* The span the primitive actually wrote, not its scissor rectangle. */
	uint32 precursor_raster_left, precursor_raster_top;
	uint32 precursor_raster_right, precursor_raster_bottom;
	uint64 precursor_raster_bytes, precursor_raster_hash_after;
	uint64 precursor_copy_source_bounds_hash;
	/* Separate Deus Ex panel-region contributor. This never substitutes for the
	 * last-before-copy precursor above; it is selected by actual written pixels
	 * and exact survival to this copy. */
	uint32 region_measured, region_candidates, region_mutated;
	uint64 region_packet_seq;
	uint32 region_raster_left, region_raster_top;
	uint32 region_raster_right, region_raster_bottom;
	uint64 region_raster_bytes, region_raster_hash_after;
	uint64 region_copy_source_bounds_hash;
	uint64 region_texture_taps, region_texture_taps_nonzero;
	uint64 region_texture_raw_hash;
	uint32 region_texture_raw_min, region_texture_raw_max;
	uint64 region_texture_addr_min, region_texture_addr_max;
	uint64 region_texture_source_bytes, region_texture_source_hash;
	uint32 region_texture_source_nonzero, region_texture_upload_joined;
	uint64 region_texture_upload_seq, region_texture_upload_hash;
	uint64 region_output_rgb_hash;
	uint32 region_output_rgb_min, region_output_rgb_max;
	uint64 region_paired_texture_rgb_hash;
	uint32 region_paired_texture_rgb_min, region_paired_texture_rgb_max;
	uint32 region_paired_color_fragments;
	uint32 region_target_pixel_written, region_target_pixel_texture_rgb;
	uint32 region_target_pixel_output_rgb, region_target_pixel_stored;
	uint32 region_target_pixel_copy_stored, region_target_pixel_equal;
	/* Full selected-point pipeline. RGB-only summaries cannot distinguish a
	 * transparent source from a bad blend when both leave a white panel. */
	uint32 region_target_x, region_target_y;
	uint32 region_target_pixel_texture_rgba;
	uint32 region_target_pixel_fragment_rgba;
	uint32 region_target_pixel_combined_rgba;
	uint32 region_target_pixel_destination_rgba;
	uint32 region_target_pixel_output_rgba;
	uint32 region_target_pixel_misc_3d_state;
	uint32 region_span_mutated;
	uint32 region_window_complete;
	uint32 region_texture_mip_mask;
	uint32 region_format, region_control;
	uint32 region_tex_cntl, region_tex_combine, region_tex_size_pitch;
	uint32 region_tex_format, region_global_tex_cntl, region_texture_status;
	uint32 region_upload_source_nonzero, region_upload_source_words;
	uint32 region_upload_range_equal;
};
enum NSATIPrecursorReason {
	NS_ATI_PRECURSOR_MEASURED = 0,
	NS_ATI_PRECURSOR_NO_WINDOW = 1,
	NS_ATI_PRECURSOR_GAP = 2,
	NS_ATI_PRECURSOR_TARGET_ABSENT = 3,
	NS_ATI_PRECURSOR_TARGET_IDENTITY = 4,
	NS_ATI_PRECURSOR_SINK_EVIDENCE = 5,
	NS_ATI_PRECURSOR_TEXTURE_UNMEASURED = 6,
	NS_ATI_PRECURSOR_TARGET_MUTATED = 7
};
extern "C" bool NSATIFrameLifecycleLookup(
	uint64 refresh_generation, NSATIFrameLifecycleRecord *record);
extern "C" void NSATIFrameLifecycleFullStage(uint64 refresh_generation,
	uint32 stage, uint32 width, uint32 height, uint64 hash, bool valid);

/* Live counter ABI sampled at an RFB publication cut. These values are not
 * properties of a refresh generation: a frozen frame may outlive advancing or
 * stopped command counters, which is exactly the distinction this proves. */
enum { NS_ATI_RAGE128PS_SINK_REASONS = 14 };
struct NSATIRage128PsCounterSnapshot {
	uint32 abi_version, struct_size, valid, sink_conserve;
	uint64 sink_entered, sink_calls, sink_accepted, sink_rejected;
	uint64 sink_reason_sum;
	uint64 sink_reason[NS_ATI_RAGE128PS_SINK_REASONS];
	uint64 copy_callbacks, copy_invalid, copy_published;
};
extern "C" bool NSATIRage128PsCountersSnapshot(
	NSATIRage128PsCounterSnapshot *snapshot);

/* Live 68k-dispatch tail sampled at the same RFB publication cut as the
 * counters above. Addresses/opcodes are scheduling evidence only: without a
 * separate disassembly join they do not name a routine or prove a wait owner. */
enum { NS_M18_EXIT_SHELL_DEUS_TRAIL = 32 };
struct NSM18ExitToShellTraceSnapshot {
	uint32 abi_version, struct_size, valid, count;
	uint64 deus_dispatch_seq;
	uint32 pc[NS_M18_EXIT_SHELL_DEUS_TRAIL];
	uint16 opcode[NS_M18_EXIT_SHELL_DEUS_TRAIL];
};
extern "C" bool NSM18ExitToShellTraceSnapshotRead(
	void *snapshot);

/* Exact MixedMode return-to-68k joins sampled at the frozen RFB cut. The PPC
 * values are resume continuations saved by the guest context switch; they are
 * not the original call site and must not be presented as a caller/owner. */
enum { NS_M18_MIXEDMODE_RESUME_TRAIL = 32 };
struct NSM18MixedModeResumeSnapshot {
	uint32 abi_version, struct_size, valid, count;
	uint64 joined_seq;
	uint64 pair_seq[NS_M18_MIXEDMODE_RESUME_TRAIL];
	uint32 resume_lr[NS_M18_MIXEDMODE_RESUME_TRAIL];
	uint32 resume_mmcbfc[NS_M18_MIXEDMODE_RESUME_TRAIL];
	uint32 r24[NS_M18_MIXEDMODE_RESUME_TRAIL];
	uint16 opcode[NS_M18_MIXEDMODE_RESUME_TRAIL];
};
extern "C" bool NSM18MixedModeResumeSnapshotRead(void *snapshot);

/* Canonical hashes feed big-endian width/height, then row-major RGB bytes.
 * Centralizing the prefix prevents SDL and VNC from certifying unlike layouts. */
static inline uint64 NSATIFrameLifecycleHashDimensions(uint32 width, uint32 height)
{
	uint64 hash = UINT64_C(14695981039346656037);
	for (int shift = 24; shift >= 0; shift -= 8) {
		hash ^= (uint8)(width >> shift);
		hash *= UINT64_C(1099511628211);
	}
	for (int shift = 24; shift >= 0; shift -= 8) {
		hash ^= (uint8)(height >> shift);
		hash *= UINT64_C(1099511628211);
	}
	return hash;
}

static inline bool NSATIFrameLifecycleFullStagesEqual(
	const NSATIFrameLifecycleRecord *record)
{
	const uint32 all = (1u << NS_ATI_FRAME_FULL_COUNT) - 1u;
	if (!record || record->status != NS_ATI_FRAME_LIFECYCLE_UNIQUE_EXACT ||
	    record->full_stage_seen_mask != all ||
	    record->full_stage_valid_mask != all ||
	    record->full_stage_flags != NS_ATI_FRAME_LIFECYCLE_STAGE_COMPLETE)
		return false;
	for (uint32 stage = 1; stage < NS_ATI_FRAME_FULL_COUNT; ++stage)
		if (record->full_stage_width[stage] != record->full_stage_width[0] ||
		    record->full_stage_height[stage] != record->full_stage_height[0] ||
		    record->full_stage_hash[stage] != record->full_stage_hash[0])
			return false;
	return true;
}

/* Finalize the four-point chain once. This is secondary integrity telemetry;
 * only the five complete full-frame hashes can support a causal frame claim. */
static inline bool NSATIFrameLifecycleFinalizePoints(bool *counted,
	uint32 *flags, const uint32 masks[4], const uint32 decoded[4][4])
{
	if (!counted || !flags || !masks || !decoded || *counted)
		return false;
	for (unsigned stage = 0; stage < 4; ++stage)
		if ((masks[stage] & 0x0fu) != 0x0fu)
			return false;
	bool same = true;
	for (unsigned stage = 1; stage < 4; ++stage)
		for (unsigned point = 0; point < 4; ++point)
			same = same && decoded[stage][point] == decoded[0][point];
	*counted = true;
	if (same && (*flags & (NS_ATI_FRAME_LIFECYCLE_STAGE_CONFLICT |
	    NS_ATI_FRAME_LIFECYCLE_STAGE_VNC_GAP)) == 0u)
		*flags |= NS_ATI_FRAME_LIFECYCLE_STAGE_COMPLETE;
	else
		*flags |= NS_ATI_FRAME_LIFECYCLE_STAGE_MISMATCH;
	return true;
}

// Compatibility ABI for existing Rage128 probes. These wrappers forward to
// the adapter-neutral manifest and retain production behavior.
extern "C" void NSRage128PixelLedgerScanPre(
	uint64 generation, uint32 base, uint32 row_bytes, uint32 width,
	uint32 height, uint32 host_width, uint32 host_height,
	uint32 pixel_type, uint32 pixel_size, uint32 cmp_count,
	uint32 cmp_size, uint32 clut_seed, bool indexed, bool unchanged,
	const uint8 *pixels, uint64 source_bytes);
extern "C" bool NSRage128PixelLedgerPoint(unsigned index, int *x, int *y);
extern "C" void NSRage128PixelLedgerStage(uint64 generation,
	const char *stage, uint32 valid_mask, const uint32 raw[4],
	const uint32 decoded_xrgb[4]);

struct of_ata_bus_topology;
extern void NSQueryNewWorldAtaBusTopology(struct of_ata_bus_topology *out);

// Array length
#if __cplusplus >= 201103L || (_MSC_VER >= 1900 && defined __cplusplus)
template <typename T, size_t size>
constexpr size_t lengthof(T (& a)[size])
{
	return size;
}
#else
#define lengthof(a) (sizeof(a) / sizeof(a[0]))
#endif

#endif
