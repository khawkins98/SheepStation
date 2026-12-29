/*
 *  gfxaccel.cpp - Bounded Native QuickDraw 2D acceleration for SheepStation Display
 *
 *  SheepShaver (C) 1997-2008 Marc Hellwig and Christian Bauer
 *  SheepStation Display Phase 3 bounded 2D acceleration (C) 2026 Ken Hawkins
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

#include "sysdeps.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#if NS_ENABLE_DIAGNOSTICS
#include <mutex>
#endif
#include <strings.h>

#include "cpu_emulation.h"
#include "main.h"
#include "prefs.h"
#include "macos_util.h"
#include "thunks.h"
#include "emul_op.h"
#include "video.h"
#include "video_defs.h"
#include "video_ndrv_abi.h"
#include "machine_profile.h"
#include "dev_display.h"
#include "guest_xlate.h"
#include "ns_exit_dumps.h"
#include "ns_diagnostics_gate.h"
#include "nqd_geometry.h"
#include "gfxaccel.h"

#define DEBUG 0
#include "debug.h"

extern "C" volatile uint32_t g_ns_boot_generation;
#if NS_ENABLE_DIAGNOSTICS
// Weak no-op fallback so standalone gfxaccel.cpp harnesses (e.g.
// test_video_mode_policy.py) link cleanly without rpc_server.cpp; the full
// emulator links rpc_server.cpp's strong definition.
extern "C" __attribute__((weak)) void ns_rpc_register_qd_profile_phase_hook(
    void (*fn)(int, uint64_t))
{
	(void)fn;
}
#endif

namespace {

// Minimum pixel area for host 2D admission (64 px = 256 bytes at 32 bpp).
// Tiny 1-pixel borders and 2x16 Platinum bevels stay in guest QuickDraw so
// Finder avoids per-small-rect NativeOp transitions while medium/large fills,
// window backgrounds, scrolls, and equivalence cases (>= 8x8) accelerate.
constexpr uint64_t kMinAccelPixels = kNQDMinAccelPixels;

// Size of the accl_params prefix needed by both BitBlt and FillRect hooks
// (covers up through solid-pattern word 0x284 -> 0x288 bytes).
constexpr uint32_t kAcclParamsReadBytes = 0x288u;

// Maximum single-row scratch width for RAM-to-RAM page-straddling overlap blits
// (4096 px * 4 bytes/px = 16 KiB, matching Classic QuickDraw's 14-bit rowBytes limit).
constexpr uint32_t kMaxOffscreenRowBytes = 16384u;

enum NqdForceFallbackMode {
	NQD_FORCE_FALLBACK_OFF  = 0,
	NQD_FORCE_FALLBACK_HOOK = 1,
	NQD_FORCE_FALLBACK_DRAW = 2
};

struct NqdActiveFramebuffer {
	uint32_t bar0_base;
	uint32_t bar0_size;
	uint32_t scanout_base;
	uint32_t scanout_size;
	uint32_t width;
	uint32_t height;
	uint32_t stride;
	uint32_t bytes_per_pixel;
	uint64_t mode_generation;
};

// Resident SheepMem trampoline block (allocated once via SheepMem::ReserveProc).
// QuickDraw's global NQDMisc(6) table holds ONLY TVectors inside this resident
// SheepMem block, never inside the NDRV's CFM PEF container. Across kCloseCommand,
// kFinalizeCommand, kSupersededCommand, or same-PID Restart, clearing `active=0`
// and `pef_data_ptr=0` disarms callbacks immediately even if CFM unloads the PEF.
struct NqdResidentBridgeAddrs {
	bool initialized;
	uint32_t state_addr; // +0: active, +4: pef_data_ptr, +8: inactive_calls, +12: sync_calls
	uint32_t probe_draw_tvectors[NS_VIDEO_NDRV_NQD_DRAW_OP_COUNT];
	uint32_t sync_tvector;
	uint32_t accel_bitblt_hook_tvector;
	uint32_t accel_fillrect_hook_tvector;
	uint32_t accel_bitblt_draw_tvector;
	uint32_t accel_fillrect_draw_tvector;
};

struct NqdAccelStats {
	uint64_t arm_events;
	uint64_t disarm_events;
	uint64_t restart_resets;

	uint64_t attempts_total;
	uint64_t attempts_fillrect;
	uint64_t attempts_bitblt;
	uint64_t attempts_other;

	uint64_t admitted_total;
	uint64_t admitted_fillrect;
	uint64_t admitted_bitblt;

	uint64_t completed_total;
	uint64_t completed_fillrect;
	uint64_t completed_bitblt;

	uint64_t pixels_total;
	uint64_t pixels_fillrect;
	uint64_t pixels_bitblt;

	uint64_t completed16_fillrect;
	uint64_t completed16_bitblt;
	uint64_t pixels16;

	uint64_t draw_fallbacks;
	uint64_t invalid_requests;

	uint64_t fb_inactive;
	uint64_t fb_mode;
	uint64_t fb_depth;
	uint64_t fb_transfer_mode;
	uint64_t fb_complex_shape;
	uint64_t fb_small_area;
	uint64_t fb_geometry;
	uint64_t fb_xlate;
	uint64_t fb_forced;
	NQDShapeDeclineProfile shape_declines;
#if NS_ENABLE_DIAGNOSTICS
	NQDPatternFillProfile pattern_profile;
#endif

	uint64_t sync_calls_host;
	uint32_t resident_inactive_snapshot;
	uint32_t resident_sync_snapshot;
	uint32_t guest_disarm_snapshot;
};

static NqdResidentBridgeAddrs s_bridge = {};
static bool s_driver_armed = false;
static uint32_t s_armed_import_table = 0;
static uint32_t s_armed_generation = 0;
static uint64_t s_armed_mode_gen = 0;
static NqdActiveFramebuffer s_cached_fb = {};
static bool s_cached_fb_valid = false;
static uint64_t s_cached_fb_mode_gen = 0;
static uint32_t s_cached_fb_boot_gen = 0;
static uint64_t s_pending_fill_mode_gen = 0;
static uint64_t s_pending_bitblt_mode_gen = 0;
static NqdAccelStats s_stats = {};
#if NS_ENABLE_DIAGNOSTICS
// Mutex protecting cross-thread snapshots in NQDOnProfilePhase() (RPC server
// thread) against concurrent CPU-thread counter updates. Every field read by
// NQDOnProfilePhase() is mutated under this lock so snapshots are consistent
// and free of C++ data races. Compiled out completely when NS_ENABLE_DIAGNOSTICS=0.
static std::mutex s_profile_mutex;
#define NQD_PROFILE_LOCK() std::lock_guard<std::mutex> nqd_profile_lock_(s_profile_mutex)
#else
#define NQD_PROFILE_LOCK() ((void)0)
#endif
static bool s_exit_dump_registered = false;
static unsigned char s_exit_reported = 0;

static void nqd_invalidate_cached_accel_state(void)
{
	s_cached_fb_valid = false;
	s_cached_fb = {};
	s_cached_fb_mode_gen = 0;
	s_cached_fb_boot_gen = 0;
	s_pending_fill_mode_gen = 0;
	s_pending_bitblt_mode_gen = 0;
}

static NqdForceFallbackMode nqd_force_fallback_mode(void)
{
	static int cached = -1;
	if (__builtin_expect(cached < 0, 0)) {
		const char *v = getenv("NS_SHEEPSTATION_DISPLAY_ACCEL_FALLBACK");
		if (v == nullptr || *v == '\0' || MachineEnvValueIsOff(v)) {
			cached = NQD_FORCE_FALLBACK_OFF;
		} else if (strcasecmp(v, "hook") == 0) {
			cached = NQD_FORCE_FALLBACK_HOOK;
		} else if (strcasecmp(v, "draw") == 0 || strcmp(v, "1") == 0) {
			cached = NQD_FORCE_FALLBACK_DRAW;
		} else {
			fprintf(stderr,
			        "[SHEEPSTATION-QD2D] WARNING: unknown "
			        "NS_SHEEPSTATION_DISPLAY_ACCEL_FALLBACK=%s "
			        "(expected off|hook|draw) - using off\n", v);
			cached = NQD_FORCE_FALLBACK_OFF;
		}
	}
	return static_cast<NqdForceFallbackMode>(cached);
}

// Host fills and copies while the screen is in Thousands. Default on; an off value
// ("0", "off", "false", "no") hands them back to guest QuickDraw.
static bool nqd_accel_16bit_enabled(void)
{
	static int cached = -1;
	if (__builtin_expect(cached < 0, 0))
		cached = MachineEnvValueIsOff(getenv("NS_SHEEPSTATION_DISPLAY_ACCEL_16BIT")) ? 0 : 1;
	return cached != 0;
}

static const char *nqd_force_fallback_name(NqdForceFallbackMode mode)
{
	switch (mode) {
	case NQD_FORCE_FALLBACK_HOOK:
		return "hook";
	case NQD_FORCE_FALLBACK_DRAW:
		return "draw";
	default:
		return "off";
	}
}

static uint32_t current_boot_generation(void)
{
	return __atomic_load_n(&g_ns_boot_generation, __ATOMIC_ACQUIRE);
}

static uint32_t ndrv_data_addr(uint32_t import_table, uint32_t offset)
{
	return import_table + offset - NS_VIDEO_NDRV_IMPORT_HEADER_OFFSET;
}

static void snapshot_resident_counters(void)
{
	if (!s_bridge.initialized || s_bridge.state_addr == 0)
		return;
	s_stats.resident_inactive_snapshot = ReadMacInt32(s_bridge.state_addr + 8u);
	s_stats.resident_sync_snapshot = ReadMacInt32(s_bridge.state_addr + 12u);
	if (s_armed_import_table != 0) {
		s_stats.guest_disarm_snapshot = ReadMacInt32(
		    ndrv_data_addr(s_armed_import_table, NS_VIDEO_NDRV_NQD_DISARM_COUNT_OFFSET));
	}
}

static void nqd_2d_exit_report(void)
{
	// Safe at every exit point (Quit, atexit after SheepMem::Exit, NS_TERM_DUMP):
	// reads strictly host-owned static scalars, never unmapped guest/SheepMem pages.
	if (__atomic_test_and_set(&s_exit_reported, __ATOMIC_SEQ_CST))
		return;
	if (!MachineSheepStationDisplayEnabled() &&
	    s_stats.attempts_total == 0 &&
	    s_stats.arm_events == 0)
		return;
	fprintf(stderr,
	        "[SHEEPSTATION-QD2D] summary accel=%s fallback_test=%s "
	        "generation=%u arms=%llu disarms=%llu(guest=%u) restarts=%llu "
	        "attempts={total:%llu,fillrect:%llu,bitblt:%llu,other:%llu} "
	        "admitted={total:%llu,fillrect:%llu,bitblt:%llu} "
	        "completed={total:%llu,fillrect:%llu,bitblt:%llu} "
	        "pixels={total:%llu,fillrect:%llu,bitblt:%llu} "
	        "draw_fallbacks=%llu invalid_requests=%llu "
	        "fallbacks={inactive:%llu,mode:%llu,depth:%llu,transfer:%llu,"
	        "shape:%llu,small:%llu,geometry:%llu,xlate:%llu,forced:%llu} "
	        "sync={host:%llu,resident:%u} resident_inactive=%u\n",
	        MachineSheepStationDisplayAccelName(MachineSheepStationDisplayAccelMode()),
	        nqd_force_fallback_name(nqd_force_fallback_mode()),
	        (unsigned)current_boot_generation(),
	        (unsigned long long)s_stats.arm_events,
	        (unsigned long long)s_stats.disarm_events,
	        (unsigned)s_stats.guest_disarm_snapshot,
	        (unsigned long long)s_stats.restart_resets,
	        (unsigned long long)s_stats.attempts_total,
	        (unsigned long long)s_stats.attempts_fillrect,
	        (unsigned long long)s_stats.attempts_bitblt,
	        (unsigned long long)s_stats.attempts_other,
	        (unsigned long long)s_stats.admitted_total,
	        (unsigned long long)s_stats.admitted_fillrect,
	        (unsigned long long)s_stats.admitted_bitblt,
	        (unsigned long long)s_stats.completed_total,
	        (unsigned long long)s_stats.completed_fillrect,
	        (unsigned long long)s_stats.completed_bitblt,
	        (unsigned long long)s_stats.pixels_total,
	        (unsigned long long)s_stats.pixels_fillrect,
	        (unsigned long long)s_stats.pixels_bitblt,
	        (unsigned long long)s_stats.draw_fallbacks,
	        (unsigned long long)s_stats.invalid_requests,
	        (unsigned long long)s_stats.fb_inactive,
	        (unsigned long long)s_stats.fb_mode,
	        (unsigned long long)s_stats.fb_depth,
	        (unsigned long long)s_stats.fb_transfer_mode,
	        (unsigned long long)s_stats.fb_complex_shape,
	        (unsigned long long)s_stats.fb_small_area,
	        (unsigned long long)s_stats.fb_geometry,
	        (unsigned long long)s_stats.fb_xlate,
	        (unsigned long long)s_stats.fb_forced,
	        (unsigned long long)s_stats.sync_calls_host,
	        (unsigned)s_stats.resident_sync_snapshot,
	        (unsigned)s_stats.resident_inactive_snapshot);
	fprintf(stderr,
	        "[SHEEPSTATION-QD2D] shape_declines "
	        "fillrect={count:%llu,pixels:%llu,ns:%llu} "
	        "bitblt={count:%llu,pixels:%llu,ns:%llu} "
	        "other={count:%llu,pixels:%llu,ns:%llu}\n",
	        (unsigned long long)s_stats.shape_declines.fillrect.count,
	        (unsigned long long)s_stats.shape_declines.fillrect.pixels,
	        (unsigned long long)s_stats.shape_declines.fillrect.time_ns,
	        (unsigned long long)s_stats.shape_declines.bitblt.count,
	        (unsigned long long)s_stats.shape_declines.bitblt.pixels,
	        (unsigned long long)s_stats.shape_declines.bitblt.time_ns,
	        (unsigned long long)s_stats.shape_declines.other.count,
	        (unsigned long long)s_stats.shape_declines.other.pixels,
	        (unsigned long long)s_stats.shape_declines.other.time_ns);
	fprintf(stderr,
	        "[SHEEPSTATION-QD2D] depth16 enabled=%d completed={fillrect:%llu,bitblt:%llu} "
	        "pixels=%llu\n",
	        nqd_accel_16bit_enabled() ? 1 : 0,
	        (unsigned long long)s_stats.completed16_fillrect,
	        (unsigned long long)s_stats.completed16_bitblt,
	        (unsigned long long)s_stats.pixels16);
#if NS_ENABLE_DIAGNOSTICS
	{
		NQDPatternFillProfile pp = {};
		NQDShapeDeclineProfile sd = {};
		uint64_t att_fill = 0, adm_fill = 0, cmp_fill = 0, px_fill = 0;
		uint64_t att_blit = 0, cmp_blit = 0, px_blit = 0;
		bool have_snapshot = false;
		{
			// Non-blocking try_lock: exit dumps may run from NS_TERM_DUMP
			// teardown paths where waiting on a paused CPU thread could stall.
			// Never read the fields if try_to_lock fails (avoids a data race
			// and torn exit snapshots).
			std::unique_lock<std::mutex> lock(s_profile_mutex, std::try_to_lock);
			if (lock.owns_lock()) {
				pp = s_stats.pattern_profile;
				sd = s_stats.shape_declines;
				att_fill = s_stats.attempts_fillrect;
				adm_fill = s_stats.admitted_fillrect;
				cmp_fill = s_stats.completed_fillrect;
				px_fill = s_stats.pixels_fillrect;
				att_blit = s_stats.attempts_bitblt;
				cmp_blit = s_stats.completed_bitblt;
				px_blit = s_stats.pixels_bitblt;
				have_snapshot = true;
			}
		}
		if (!have_snapshot) {
			fprintf(stderr,
			        "[SHEEPSTATION-QD2D] pattern_snapshot_skipped phase=exit epoch=0 reason=locked\n");
		} else if (att_fill > 0 || sd.fillrect.count > 0) {
			fprintf(stderr,
			        "[SHEEPSTATION-QD2D] pattern_snapshot phase=exit epoch=0 "
			        "attempts_fillrect=%llu admitted_fillrect=%llu completed_fillrect=%llu "
			        "pixels_fillrect=%llu attempts_bitblt=%llu completed_bitblt=%llu "
			        "pixels_bitblt=%llu shape_fill_count=%llu shape_fill_pixels=%llu "
			        "shape_fill_ns=%llu "
			        "solid_admitted={%llu,%llu,%llu,%llu} "
			        "solid_admitted_px={%llu,%llu,%llu,%llu} "
			        "solid_declined={%llu,%llu,%llu,%llu} "
			        "solid_declined_px={%llu,%llu,%llu,%llu}\n",
			        (unsigned long long)att_fill,
			        (unsigned long long)adm_fill,
			        (unsigned long long)cmp_fill,
			        (unsigned long long)px_fill,
			        (unsigned long long)att_blit,
			        (unsigned long long)cmp_blit,
			        (unsigned long long)px_blit,
			        (unsigned long long)sd.fillrect.count,
			        (unsigned long long)sd.fillrect.pixels,
			        (unsigned long long)sd.fillrect.time_ns,
			        (unsigned long long)pp.solid_admitted[0],
			        (unsigned long long)pp.solid_admitted[1],
			        (unsigned long long)pp.solid_admitted[2],
			        (unsigned long long)pp.solid_admitted[3],
			        (unsigned long long)pp.solid_admitted_pixels[0],
			        (unsigned long long)pp.solid_admitted_pixels[1],
			        (unsigned long long)pp.solid_admitted_pixels[2],
			        (unsigned long long)pp.solid_admitted_pixels[3],
			        (unsigned long long)pp.solid_declined[0],
			        (unsigned long long)pp.solid_declined[1],
			        (unsigned long long)pp.solid_declined[2],
			        (unsigned long long)pp.solid_declined[3],
			        (unsigned long long)pp.solid_declined_pixels[0],
			        (unsigned long long)pp.solid_declined_pixels[1],
			        (unsigned long long)pp.solid_declined_pixels[2],
			        (unsigned long long)pp.solid_declined_pixels[3]);
			for (unsigned pk = 0; pk < NQD_PAT_KIND_COUNT; ++pk) {
				for (unsigned tm = 0; tm < NQD_TMODE_BUCKET_COUNT; ++tm) {
					for (unsigned sb = 0; sb < NQD_SIZE_BUCKET_COUNT; ++sb) {
						const NQDPatternFillCell &c = pp.cells[pk][tm][sb];
						if (c.count == 0)
							continue;
						fprintf(stderr,
						        "[SHEEPSTATION-QD2D] pattern_bucket phase=exit epoch=0 "
						        "pat=%s mode=%s size=%s count=%llu pixels=%llu reject_ns=%llu\n",
						        NQDPatternKindName(static_cast<NQDPatternKind>(pk)),
						        NQDTransferModeBucketName(static_cast<NQDTransferModeBucket>(tm)),
						        NQDSizeBucketName(static_cast<NQDSizeBucket>(sb)),
						        (unsigned long long)c.count,
						        (unsigned long long)c.pixels,
						        (unsigned long long)c.reject_ns);
					}
				}
			}
		}
	}
#endif
	fflush(stderr);
}

static void ensure_exit_dump_registered(void)
{
	if (!s_exit_dump_registered) {
		s_exit_dump_registered = true;
		NSExitDumpRegisterNamed("nqd_2d_summary", nqd_2d_exit_report);
		atexit(nqd_2d_exit_report);
	}
}

static uint32_t ppc_branch_rel(unsigned from_idx, unsigned to_idx)
{
	const int32_t disp = ((int32_t)to_idx - (int32_t)from_idx) * 4;
	return 0x48000000u | ((uint32_t)disp & 0x03fffffcu);
}

static uint32_t ppc_beq_rel(unsigned from_idx, unsigned to_idx)
{
	const int32_t disp = ((int32_t)to_idx - (int32_t)from_idx) * 4;
	return 0x41820000u | ((uint32_t)disp & 0xfffcu);
}

static uint32_t ppc_bne_rel(unsigned from_idx, unsigned to_idx)
{
	const int32_t disp = ((int32_t)to_idx - (int32_t)from_idx) * 4;
	return 0x40820000u | ((uint32_t)disp & 0xfffcu);
}

static uint32_t ppc_bgt_rel(unsigned from_idx, unsigned to_idx)
{
	const int32_t disp = ((int32_t)to_idx - (int32_t)from_idx) * 4;
	return 0x41810000u | ((uint32_t)disp & 0xfffcu);
}

static uint32_t ppc_bdnz_rel(unsigned from_idx, unsigned to_idx)
{
	const int32_t disp = ((int32_t)to_idx - (int32_t)from_idx) * 4;
	return 0x42000000u | ((uint32_t)disp & 0xfffcu);
}

static bool ensure_resident_bridge_built(void)
{
	if (s_bridge.initialized)
		return true;
#if !EMULATED_PPC
	return false;
#else
	// Layout in SheepMem::ReserveProc:
	//   [0x00..0x0f]  state: active, pef_data_ptr, inactive_calls, sync_calls
	//   [0x10..0x4f]  8 probe draw TVectors (64 B)
	//   [0x50..0x57]  sync TVector (8 B)
	//   [0x58..0x5f]  accel bitblt hook TVector (8 B)
	//   [0x60..0x67]  accel fillrect hook TVector (8 B)
	//   [0x68..0x6f]  accel bitblt draw TVector (8 B)
	//   [0x70..0x77]  accel fillrect draw TVector (8 B)
	//   [0x78..    ]  PowerPC instructions
	uint32_t code[160];
	unsigned n = 0;

	// 0..15: 8 per-opcode probe entry trampolines (r0 = op, branch to probe_common).
	unsigned probe_entry_idx[NS_VIDEO_NDRV_NQD_DRAW_OP_COUNT];
	for (unsigned op = 0; op < NS_VIDEO_NDRV_NQD_DRAW_OP_COUNT; ++op) {
		probe_entry_idx[op] = n;
		code[n++] = 0x38000000u | op; // li r0, op
		code[n++] = 0;                // patched to b probe_common
	}

	const unsigned probe_common_idx = n;
	for (unsigned op = 0; op < NS_VIDEO_NDRV_NQD_DRAW_OP_COUNT; ++op)
		code[probe_entry_idx[op] + 1u] = ppc_branch_rel(probe_entry_idx[op] + 1u, probe_common_idx);

	code[n++] = 0x81220000u; // lwz r9, 0x00(r2)   ; state.active
	code[n++] = 0x2C090000u; // cmpwi cr0, r9, 0
	const unsigned beq_probe_inactive_1 = n++;
	code[n++] = 0x81620004u; // lwz r11, 0x04(r2)  ; state.pef_data_ptr
	code[n++] = 0x2C0B0000u; // cmpwi cr0, r11, 0
	const unsigned beq_probe_inactive_2 = n++;
	code[n++] = 0x812B0000u | (NS_VIDEO_NDRV_NQD_PROBE_DRAW_CALLS_OFFSET & 0xffffu);
	code[n++] = 0x39290001u; // addi r9, r9, 1
	code[n++] = 0x912B0000u | (NS_VIDEO_NDRV_NQD_PROBE_DRAW_CALLS_OFFSET & 0xffffu);
	code[n++] = 0x540A103Au; // rlwinm r10, r0, 2, 0, 29
	code[n++] = 0x394A0000u | (NS_VIDEO_NDRV_NQD_PROBE_OP_CALLS_OFFSET & 0xffffu);
	code[n++] = 0x7D2B502Eu; // lwzx r9, r11, r10
	code[n++] = 0x39290001u; // addi r9, r9, 1
	code[n++] = 0x7D2B512Eu; // stwx r9, r11, r10
	code[n++] = 0x812B0000u | (NS_VIDEO_NDRV_NQD_PROBE_FIRST_PARAMS_OFFSET & 0xffffu);
	code[n++] = 0x2C090000u; // cmpwi cr0, r9, 0
	code[n++] = 0x40820008u; // bne +8
	code[n++] = 0x906B0000u | (NS_VIDEO_NDRV_NQD_PROBE_FIRST_PARAMS_OFFSET & 0xffffu);
	code[n++] = 0x906B0000u | (NS_VIDEO_NDRV_NQD_PROBE_LAST_PARAMS_OFFSET & 0xffffu);
	code[n++] = 0x38600000u; // li r3, 0
	code[n++] = 0x4E800020u; // blr

	// Disarmed fast-decline leaf: touches ONLY resident SheepMem, never PEF.
	const unsigned inactive_idx = n;
	code[beq_probe_inactive_1] = ppc_beq_rel(beq_probe_inactive_1, inactive_idx);
	code[beq_probe_inactive_2] = ppc_beq_rel(beq_probe_inactive_2, inactive_idx);
	code[n++] = 0x81220008u; // lwz r9, 0x08(r2)   ; state.inactive_calls
	code[n++] = 0x39290001u; // addi r9, r9, 1
	code[n++] = 0x91220008u; // stw r9, 0x08(r2)
	code[n++] = 0x38600000u; // li r3, 0
	code[n++] = 0x4E800020u; // blr

	// Pure-PPC resident sync callback: updates resident counter (+ live PEF if active) and returns 1.
	const unsigned sync_idx = n;
	code[n++] = 0x8122000Cu; // lwz r9, 0x0c(r2)   ; state.sync_calls
	code[n++] = 0x39290001u; // addi r9, r9, 1
	code[n++] = 0x9122000Cu; // stw r9, 0x0c(r2)
	code[n++] = 0x81220000u; // lwz r9, 0x00(r2)   ; state.active
	code[n++] = 0x2C090000u; // cmpwi cr0, r9, 0
	const unsigned beq_sync_done_1 = n++;
	code[n++] = 0x81620004u; // lwz r11, 0x04(r2)  ; state.pef_data_ptr
	code[n++] = 0x2C0B0000u; // cmpwi cr0, r11, 0
	const unsigned beq_sync_done_2 = n++;
	code[n++] = 0x812B0000u | (NS_VIDEO_NDRV_NQD_PROBE_SYNC_CALLS_OFFSET & 0xffffu);
	code[n++] = 0x39290001u; // addi r9, r9, 1
	code[n++] = 0x912B0000u | (NS_VIDEO_NDRV_NQD_PROBE_SYNC_CALLS_OFFSET & 0xffffu);
	const unsigned sync_done_idx = n;
	code[beq_sync_done_1] = ppc_beq_rel(beq_sync_done_1, sync_done_idx);
	code[beq_sync_done_2] = ppc_beq_rel(beq_sync_done_2, sync_done_idx);
	code[n++] = 0x38600001u; // li r3, 1
	code[n++] = 0x4E800020u; // blr

	// Resident 2D hook entries: fast-decline in pure PPC when disarmed (active == 0),
	// otherwise invoke MSR-aware host hook via NativeOpcode.
	const unsigned bitblt_hook_idx = n;
	code[n++] = 0x81220000u; // lwz r9, 0x00(r2)
	code[n++] = 0x2C090000u; // cmpwi cr0, r9, 0
	code[n] = ppc_beq_rel(n, inactive_idx);
	++n;
	code[n++] = NativeOpcode(NATIVE_NQD_BITBLT_HOOK);
	code[n++] = 0x4E800020u; // blr

	const unsigned fillrect_hook_idx = n;
	code[n++] = 0x81220000u; // lwz r9, 0x00(r2)
	code[n++] = 0x2C090000u; // cmpwi cr0, r9, 0
	code[n] = ppc_beq_rel(n, inactive_idx);
	++n;
	code[n++] = NativeOpcode(NATIVE_NQD_FILLRECT_HOOK);
	code[n++] = 0x4E800020u; // blr

	// Resident replacement acclDrawProc wrappers:
	// Note: QuickDraw's accl_params.draw_proc is an OUTPUT field on the guest
	// stack (uninitialized on hook entry). When the host completes the draw,
	// r12 == 0 and the wrapper executes `blr`. When Stage-2 fallback triggers
	// (NS_SHEEPSTATION_DISPLAY_ACCEL_FALLBACK=draw or a mid-op paged-out RAM
	// row), r12 == 1 and volatile r4..r9 carry the validated row plan so pure
	// guest PowerPC (MSR[DR]=1) completes every byte with zero host CallMacOS
	// re-entry, zero alignment/page-straddle faults, and zero dropped pixels.
	const unsigned bitblt_draw_idx = n;
	code[n++] = NativeOpcode(NATIVE_NQD_BITBLT);
	code[n++] = 0x2C0C0000u; // cmpwi cr0, r12, 0
	code[n++] = 0x40820008u; // bne cr0, +8
	code[n++] = 0x4E800020u; // blr
	const unsigned blit_row_loop = n;
	code[n++] = 0x7D0903A6u; // mtctr r8             ; width_bytes
	code[n++] = 0x7C052040u; // cmplw cr0, r5, r4    ; dst_row vs src_row
	const unsigned bgt_blit_bwd = n++;
	code[n++] = 0x39400000u; // li r10, 0
	const unsigned blit_fwd_loop = n;
	code[n++] = 0x7D6450AEu; // lbzx r11, r4, r10
	code[n++] = 0x7D6551AEu; // stbx r11, r5, r10
	code[n++] = 0x394A0001u; // addi r10, r10, 1
	code[n] = ppc_bdnz_rel(n, blit_fwd_loop);
	++n;
	const unsigned b_blit_next_row = n++;
	const unsigned blit_bwd_init = n;
	code[bgt_blit_bwd] = ppc_bgt_rel(bgt_blit_bwd, blit_bwd_init);
	code[n++] = 0x3948FFFFu; // addi r10, r8, -1
	const unsigned blit_bwd_loop = n;
	code[n++] = 0x7D6450AEu; // lbzx r11, r4, r10
	code[n++] = 0x7D6551AEu; // stbx r11, r5, r10
	code[n++] = 0x394AFFFFu; // addi r10, r10, -1
	code[n] = ppc_bdnz_rel(n, blit_bwd_loop);
	++n;
	const unsigned blit_next_row = n;
	code[b_blit_next_row] = ppc_branch_rel(b_blit_next_row, blit_next_row);
	code[n++] = 0x7C843214u; // add r4, r4, r6       ; src_row += src_step
	code[n++] = 0x7CA53A14u; // add r5, r5, r7       ; dst_row += dst_step
	code[n++] = 0x3529FFFFu; // addic. r9, r9, -1    ; --row_count
	code[n] = ppc_bne_rel(n, blit_row_loop);
	++n;
	code[n++] = 0x4E800020u; // blr

	const unsigned fillrect_draw_idx = n;
	code[n++] = NativeOpcode(NATIVE_NQD_FILLRECT);
	code[n++] = 0x2C0C0000u; // cmpwi cr0, r12, 0
	code[n++] = 0x40820008u; // bne cr0, +8
	code[n++] = 0x4E800020u; // blr
	code[n++] = 0x5500463Eu; // srwi r0,  r8, 24     ; color byte 0
	code[n++] = 0x5509843Eu; // srwi r9,  r8, 16     ; color byte 1
	code[n++] = 0x550BC23Eu; // srwi r11, r8, 8      ; color byte 2
	const unsigned fill_row_loop = n;
	code[n++] = 0x7C8A2378u; // mr r10, r4
	code[n++] = 0x54CCF0BFu; // srwi. r12, r6, 2     ; whole pen words
	const unsigned beq_fill_tail = n++;              // a 1-pixel 16-bit column has none
	code[n++] = 0x7D8903A6u; // mtctr r12
	const unsigned fill_px_loop = n;
	code[n++] = 0x980A0000u; // stb r0,  0(r10)
	code[n++] = 0x992A0001u; // stb r9,  1(r10)
	code[n++] = 0x996A0002u; // stb r11, 2(r10)
	code[n++] = 0x990A0003u; // stb r8,  3(r10)
	code[n++] = 0x394A0004u; // addi r10, r10, 4
	code[n] = ppc_bdnz_rel(n, fill_px_loop);
	++n;
	const unsigned fill_tail = n;
	code[beq_fill_tail] = ppc_beq_rel(beq_fill_tail, fill_tail);
	code[n++] = 0x70CC0002u; // andi. r12, r6, 2     ; odd last 16-bit pixel?
	code[n++] = 0x4182000Cu; // beq cr0, +12
	code[n++] = 0x980A0000u; // stb r0, 0(r10)
	code[n++] = 0x992A0001u; // stb r9, 1(r10)
	code[n++] = 0x7C842A14u; // add r4, r4, r5       ; dst_row += row_step
	code[n++] = 0x34E7FFFFu; // addic. r7, r7, -1    ; --row_count
	code[n] = ppc_bne_rel(n, fill_row_loop);
	++n;
	code[n++] = 0x4E800020u; // blr

	const uint32_t header_bytes = 0x78u;
	const uint32_t total_bytes = header_bytes + n * 4u;
	const uint32_t base = SheepMem::ReserveProc(total_bytes);
	Mac_memset(base, 0, total_bytes);

	const uint32_t code_base = base + header_bytes;
	for (unsigned i = 0; i < n; ++i)
		WriteMacInt32(code_base + i * 4u, code[i]);

	s_bridge.state_addr = base;
	for (unsigned op = 0; op < NS_VIDEO_NDRV_NQD_DRAW_OP_COUNT; ++op) {
		const uint32_t tv = base + 0x10u + op * 8u;
		WriteMacInt32(tv + 0u, code_base + probe_entry_idx[op] * 4u);
		WriteMacInt32(tv + 4u, s_bridge.state_addr);
		s_bridge.probe_draw_tvectors[op] = tv;
	}
	s_bridge.sync_tvector = base + 0x50u;
	WriteMacInt32(s_bridge.sync_tvector + 0u, code_base + sync_idx * 4u);
	WriteMacInt32(s_bridge.sync_tvector + 4u, s_bridge.state_addr);

	s_bridge.accel_bitblt_hook_tvector = base + 0x58u;
	WriteMacInt32(s_bridge.accel_bitblt_hook_tvector + 0u, code_base + bitblt_hook_idx * 4u);
	WriteMacInt32(s_bridge.accel_bitblt_hook_tvector + 4u, s_bridge.state_addr);

	s_bridge.accel_fillrect_hook_tvector = base + 0x60u;
	WriteMacInt32(s_bridge.accel_fillrect_hook_tvector + 0u, code_base + fillrect_hook_idx * 4u);
	WriteMacInt32(s_bridge.accel_fillrect_hook_tvector + 4u, s_bridge.state_addr);

	s_bridge.accel_bitblt_draw_tvector = base + 0x68u;
	WriteMacInt32(s_bridge.accel_bitblt_draw_tvector + 0u, code_base + bitblt_draw_idx * 4u);
	WriteMacInt32(s_bridge.accel_bitblt_draw_tvector + 4u, s_bridge.state_addr);

	s_bridge.accel_fillrect_draw_tvector = base + 0x70u;
	WriteMacInt32(s_bridge.accel_fillrect_draw_tvector + 0u, code_base + fillrect_draw_idx * 4u);
	WriteMacInt32(s_bridge.accel_fillrect_draw_tvector + 4u, s_bridge.state_addr);

	FlushCodeCache(base, base + total_bytes);
	s_bridge.initialized = true;
	return true;
#endif
}

static void disarm_resident_bridge(const char *reason, uint32_t command_code)
{
	snapshot_resident_counters();
	nqd_invalidate_cached_accel_state();
	s_armed_mode_gen = 0;
	if (s_bridge.initialized && s_bridge.state_addr != 0) {
		WriteMacInt32(s_bridge.state_addr + 0u, 0u); // active = 0
		WriteMacInt32(s_bridge.state_addr + 4u, 0u); // pef_data_ptr = 0
	}
	const bool was_armed = s_driver_armed;
	s_driver_armed = false;
	s_armed_import_table = 0;
	if (was_armed) {
		++s_stats.disarm_events;
		fprintf(stderr,
		        "[SHEEPSTATION-QD2D] ndrv_disarmed reason=%s cmd=%u "
		        "generation=%u disarms=%llu\n",
		        reason, (unsigned)command_code,
		        (unsigned)current_boot_generation(),
		        (unsigned long long)s_stats.disarm_events);
		fflush(stderr);
	}
}

static uint32_t read_be32(const uint8_t *buf)
{
	return ((uint32_t)buf[0] << 24) |
	       ((uint32_t)buf[1] << 16) |
	       ((uint32_t)buf[2] << 8) |
	       (uint32_t)buf[3];
}

static int16_t read_be16s(const uint8_t *buf)
{
	return (int16_t)(((uint16_t)buf[0] << 8) | (uint16_t)buf[1]);
}

static void write_be32(uint8_t *buf, uint32_t v)
{
	buf[0] = (uint8_t)(v >> 24);
	buf[1] = (uint8_t)(v >> 16);
	buf[2] = (uint8_t)(v >> 8);
	buf[3] = (uint8_t)v;
}

// Page-by-page guest RAM reader via guest_xlate.h. Splits across 4 KiB page
// boundaries so discontiguous physical frames under VM on resolve safely and
// unmapped/paged-out pages decline cleanly without side effects.
static bool nqd_read_guest_ram(uint32_t msr, uint32_t ea, uint8_t *out, uint32_t size)
{
	if (size == 0)
		return true;
	if (!ns_xlate_armed || (msr & 0x10u) == 0 || ea < 0x3000u ||
	    (uint64_t)ea + size > (UINT64_C(1) << 32))
		return false;
	while (size > 0) {
		const uint32_t chunk = std::min(size, 4096u - (ea & 4095u));
		uint8_t *host = nullptr;
		if (guest_xlate_data(ea, chunk, false, msr, &host, nullptr, nullptr) != GUEST_XLATE_OK ||
		    host == nullptr)
			return false;
		memcpy(out, host, chunk);
		ea += chunk;
		out += chunk;
		size -= chunk;
	}
	return true;
}

static bool nqd_write_guest_ram_u32(uint32_t msr, uint32_t ea, uint32_t value)
{
	if (!ns_xlate_armed || (msr & 0x10u) == 0 || ea < 0x3000u ||
	    (uint64_t)ea + 4u > (UINT64_C(1) << 32))
		return false;
	uint8_t bytes[4];
	write_be32(bytes, value);
	const uint8_t *in = bytes;
	uint32_t rem = 4u;
	while (rem > 0) {
		const uint32_t chunk = std::min(rem, 4096u - (ea & 4095u));
		uint8_t *host = nullptr;
		if (guest_xlate_data(ea, chunk, true, msr, &host, nullptr, nullptr) != GUEST_XLATE_OK ||
		    host == nullptr)
			return false;
		memcpy(host, in, chunk);
		ea += chunk;
		in += chunk;
		rem -= chunk;
	}
	return true;
}

static bool nqd_validate_active_framebuffer(NqdActiveFramebuffer *out)
{
	// Note: `video_activated` is an X11-only FocusIn flag (video_x.cpp) that
	// stays false on macOS SDL2/SDL3; on NewWorld native display, active BAR0
	// scanout ownership is attested by MachineNativeDisplayEnabled(), non-ATI
	// mode, ns_m11_fb, fb_aperture_mapped, screen_base == fb_scanout_base,
	// and a live non-zero VideoDisplayModeGeneration() matching cached state.
	const uint64_t live_mode_gen = VideoDisplayModeGeneration();
	const uint32_t live_boot_gen = current_boot_generation();
	if (live_mode_gen == 0) {
		nqd_invalidate_cached_accel_state();
		return false;
	}
	if (s_cached_fb_valid &&
	    (s_cached_fb_mode_gen != live_mode_gen ||
	     s_cached_fb_boot_gen != live_boot_gen)) {
		nqd_invalidate_cached_accel_state();
	}

	if (!MachineNativeDisplayEnabled() || MachineAtiDisplayProbeEnabled() ||
	    !ns_m11_fb || !fb_aperture_mapped ||
	    fb_aperture_base == 0 || fb_aperture_size == 0) {
		nqd_invalidate_cached_accel_state();
		return false;
	}
	if (cur_mode < 0 || cur_mode >= NS_VMODES_CAPACITY) {
		nqd_invalidate_cached_accel_state();
		return false;
	}
	const VideoInfo &vm = VModes[cur_mode];
	const uint32_t bytes_per_pixel = vm.viAppleMode == APPLE_32_BIT ? 4u :
		(vm.viAppleMode == APPLE_16_BIT && nqd_accel_16bit_enabled()) ? 2u : 0u;
	if (vm.viType == DIS_INVALID || bytes_per_pixel == 0 ||
	    vm.viXsize == 0 || vm.viYsize == 0) {
		nqd_invalidate_cached_accel_state();
		return false;
	}
	if (s_cached_fb_valid &&
	    s_cached_fb.bar0_base == fb_aperture_base &&
	    s_cached_fb.bar0_size == fb_aperture_size &&
	    s_cached_fb.scanout_base == fb_scanout_base &&
	    screen_base == fb_scanout_base &&
	    s_cached_fb.width == vm.viXsize &&
	    s_cached_fb.height == vm.viYsize &&
	    s_cached_fb.stride == vm.viRowBytes &&
	    s_cached_fb.bytes_per_pixel == bytes_per_pixel) {
		if (out)
			*out = s_cached_fb;
		return true;
	}
	const uint64_t min_row_bytes = (uint64_t)vm.viXsize * bytes_per_pixel;
	if (vm.viRowBytes < min_row_bytes || (vm.viRowBytes & 3u) != 0) {
		nqd_invalidate_cached_accel_state();
		return false;
	}
	const uint64_t fb_bytes = (uint64_t)vm.viRowBytes * (uint64_t)vm.viYsize;
	if (fb_bytes == 0 || fb_bytes > UINT32_MAX) {
		nqd_invalidate_cached_accel_state();
		return false;
	}
	if (screen_base == 0 || screen_base != fb_scanout_base ||
	    fb_scanout_base < fb_aperture_base) {
		nqd_invalidate_cached_accel_state();
		return false;
	}
	const uint64_t scanout_off = (uint64_t)(fb_scanout_base - fb_aperture_base);
	if (scanout_off + fb_bytes > (uint64_t)fb_aperture_size) {
		nqd_invalidate_cached_accel_state();
		return false;
	}

	s_cached_fb.bar0_base = fb_aperture_base;
	s_cached_fb.bar0_size = fb_aperture_size;
	s_cached_fb.scanout_base = fb_scanout_base;
	s_cached_fb.scanout_size = (uint32_t)fb_bytes;
	s_cached_fb.width = vm.viXsize;
	s_cached_fb.height = vm.viYsize;
	s_cached_fb.stride = vm.viRowBytes;
	s_cached_fb.bytes_per_pixel = bytes_per_pixel;
	s_cached_fb.mode_generation = live_mode_gen;
	s_cached_fb_mode_gen = live_mode_gen;
	s_cached_fb_boot_gen = live_boot_gen;
	s_cached_fb_valid = true;

	if (out)
		*out = s_cached_fb;
	return true;
}

static bool spans_overlap(uint64_t a_start, uint64_t a_end,
                          uint64_t b_start, uint64_t b_end)
{
	return a_start < b_end && b_start < a_end;
}

static void plan_byte_bounds(const NQDRowPlan &plan, uint64_t *out_low, uint64_t *out_high_end)
{
	const int64_t last = (int64_t)plan.first_addr +
	                     (int64_t)(plan.row_count - 1) * plan.row_step;
	const uint64_t low = plan.first_addr < last ? plan.first_addr : (uint32_t)last;
	const uint64_t high = plan.first_addr > last ? plan.first_addr : (uint32_t)last;
	*out_low = low;
	*out_high_end = high + plan.width_bytes;
}

enum NqdSurfaceClass {
	NQD_SURFACE_INVALID = 0,
	NQD_SURFACE_BAR0_FB = 1,
	NQD_SURFACE_RAM     = 2
};

// Classify a planned row span against the active BAR0 framebuffer and guest RAM:
//   - A span inside [scanout_base, scanout_base + scanout_size) MUST match the
//     active mode's exact stride and visible [0..width) x [0..height) bounds.
//   - Any partial overlap with BAR0 (outside the active scanout) or BAR1 MMIO
//     is rejected as an invalid request.
//   - Any other span >= 0x3000 is classified as guest RAM and must pass full
//     4 KiB page-by-page guest_xlate_data() verification.
static NqdSurfaceClass nqd_classify_surface(const NQDRowPlan &plan,
                                            int32_t raw_row_bytes,
                                            const NqdActiveFramebuffer &fb,
                                            bool *out_invalid_request)
{
	if (out_invalid_request)
		*out_invalid_request = false;
	uint64_t low = 0, high_end = 0;
	plan_byte_bounds(plan, &low, &high_end);

	const uint64_t bar0_start = fb.bar0_base;
	const uint64_t bar0_end = (uint64_t)fb.bar0_base + fb.bar0_size;
	const uint64_t bar1_start = NS_DISPLAY_BAR1_BASE;
	const uint64_t bar1_end = (uint64_t)NS_DISPLAY_BAR1_BASE + NS_DISPLAY_BAR1_SIZE;

	if (spans_overlap(low, high_end, bar1_start, bar1_end)) {
		if (out_invalid_request)
			*out_invalid_request = true;
		return NQD_SURFACE_INVALID;
	}

	if (spans_overlap(low, high_end, bar0_start, bar0_end)) {
		const uint64_t scan_start = fb.scanout_base;
		const uint64_t scan_end = (uint64_t)fb.scanout_base + fb.scanout_size;
		const uint32_t abs_stride = raw_row_bytes < 0
			? (uint32_t)(-(int64_t)raw_row_bytes) : (uint32_t)raw_row_bytes;
		if (low < scan_start || high_end > scan_end || abs_stride != fb.stride) {
			if (out_invalid_request)
				*out_invalid_request = true;
			return NQD_SURFACE_INVALID;
		}
		// Check both first and last row against visible [0, fb.width * bpp) and [0, fb.height)
		// so padded pitches cannot write past viXsize or wrap across scanlines.
		const uint32_t first_off = (uint32_t)(low - scan_start);
		const uint64_t last_row_start = high_end - plan.width_bytes;
		const uint32_t last_off = (uint32_t)(last_row_start - scan_start);
		const uint32_t visible_row_bytes = fb.width * fb.bytes_per_pixel;
		if ((first_off % fb.stride) + plan.width_bytes > visible_row_bytes ||
		    (last_off % fb.stride) + plan.width_bytes > visible_row_bytes ||
		    (first_off / fb.stride) >= fb.height ||
		    (last_off / fb.stride) >= fb.height ||
		    ((first_off | plan.width_bytes) & (fb.bytes_per_pixel - 1u)) != 0) {
			if (out_invalid_request)
				*out_invalid_request = true;
			return NQD_SURFACE_INVALID;
		}
		return NQD_SURFACE_BAR0_FB;
	}

	if (low < 0x3000u || plan.width_bytes > kMaxOffscreenRowBytes)
		return NQD_SURFACE_INVALID;
	return NQD_SURFACE_RAM;
}

// Pre-validate every 4 KiB page touched by a guest-RAM NQDRowPlan via guest_xlate.h.
// Under VM on, pages may be discontiguous or unmapped; any non-OK page causes
// clean hook decline (or Stage-2 guest fallback) before a single byte is written.
static bool nqd_prevalidate_ram_plan(uint32_t msr, const NQDRowPlan &plan, bool write)
{
	if (!ns_xlate_armed || (msr & 0x10u) == 0)
		return false;
	uint32_t last_checked_page = 0xffffffffu;
	int64_t row_ea_signed = (int64_t)plan.first_addr;
	for (int32_t r = 0; r < plan.row_count; ++r) {
		uint32_t ea = (uint32_t)row_ea_signed;
		uint32_t rem = plan.width_bytes;
		while (rem > 0) {
			const uint32_t chunk = std::min(rem, 4096u - (ea & 4095u));
			const uint32_t page = ea & 0xfffff000u;
			if (page != last_checked_page) {
				uint8_t *host = nullptr;
				if (guest_xlate_data(ea, chunk, write, msr, &host, nullptr, nullptr) != GUEST_XLATE_OK ||
				    host == nullptr)
					return false;
				last_checked_page = page;
			}
			ea += chunk;
			rem -= chunk;
		}
		row_ea_signed += plan.row_step;
	}
	return true;
}

static bool nqd_driver_ready_for_2d(void)
{
	if (!MachineSheepStationDisplayEnabled() ||
	    !MachineSheepStationDisplayAccelEnabled() ||
	    !s_driver_armed ||
	    s_armed_generation != current_boot_generation() ||
	    !s_bridge.initialized ||
	    s_bridge.state_addr == 0)
		return false;
	return ReadMacInt32(s_bridge.state_addr + 0u) != 0;
}

static void fill_solid_ram_plan(uint32_t msr, const NQDRowPlan &plan, uint32_t color_be,
                                uint32_t bytes_per_pixel)
{
	const uint32_t color_host = htonl(color_be);
	const uint8_t c4[4] = {
		(uint8_t)(color_be >> 24),
		(uint8_t)(color_be >> 16),
		(uint8_t)(color_be >> 8),
		(uint8_t)color_be
	};
	int64_t row_ea_signed = (int64_t)plan.first_addr;
	for (int32_t r = 0; r < plan.row_count; ++r) {
		uint32_t ea = (uint32_t)row_ea_signed;
		uint32_t rem = plan.width_bytes;
		uint32_t row_off = 0;
		while (rem > 0) {
			const uint32_t chunk = std::min(rem, 4096u - (ea & 4095u));
			uint8_t *host = nullptr;
			const guest_xlate_status_t st =
				guest_xlate_data(ea, chunk, true, msr, &host, nullptr, nullptr);
			if (st == GUEST_XLATE_OK && host != nullptr) {
				if (((reinterpret_cast<uintptr_t>(host) | row_off | chunk) &
				     (bytes_per_pixel - 1u)) == 0) {
					NQDFillSolidSpan(host, color_host, chunk);
				} else {
					for (uint32_t i = 0; i < chunk; ++i)
						host[i] = c4[(row_off + i) & 3u];
				}
			}
			ea += chunk;
			row_off += chunk;
			rem -= chunk;
		}
		row_ea_signed += plan.row_step;
	}
}

static void copy_mixed_plans(uint32_t msr,
                             const NQDRowPlan &src_plan, NqdSurfaceClass src_cls,
                             const NQDRowPlan &dst_plan, NqdSurfaceClass dst_cls)
{
	if (src_cls == NQD_SURFACE_BAR0_FB && dst_cls == NQD_SURFACE_BAR0_FB) {
		uint8_t *src = Mac2HostAddr(src_plan.first_addr);
		uint8_t *dst = Mac2HostAddr(dst_plan.first_addr);
		(void)NQDCopyPlannedRows(src, dst, src_plan, dst_plan);
		return;
	}

	uint8_t row_buf[kMaxOffscreenRowBytes];
	int64_t src_row_signed = (int64_t)src_plan.first_addr;
	int64_t dst_row_signed = (int64_t)dst_plan.first_addr;
	for (int32_t r = 0; r < src_plan.row_count; ++r) {
		const uint32_t src_ea = (uint32_t)src_row_signed;
		const uint32_t dst_ea = (uint32_t)dst_row_signed;
		const uint32_t w = src_plan.width_bytes;
		const uint8_t *src_ptr = nullptr;
		if (src_cls == NQD_SURFACE_BAR0_FB) {
			src_ptr = Mac2HostAddr(src_ea);
		} else {
			(void)nqd_read_guest_ram(msr, src_ea, row_buf, w);
			src_ptr = row_buf;
		}

		if (dst_cls == NQD_SURFACE_BAR0_FB) {
			memcpy(Mac2HostAddr(dst_ea), src_ptr, w);
		} else {
			uint32_t ea = dst_ea;
			uint32_t rem = w;
			const uint8_t *in = src_ptr;
			while (rem > 0) {
				const uint32_t chunk = std::min(rem, 4096u - (ea & 4095u));
				uint8_t *host = nullptr;
				if (guest_xlate_data(ea, chunk, true, msr, &host, nullptr, nullptr) == GUEST_XLATE_OK &&
				    host != nullptr) {
					memcpy(host, in, chunk);
				}
				ea += chunk;
				in += chunk;
				rem -= chunk;
			}
		}
		src_row_signed += src_plan.row_step;
		dst_row_signed += dst_plan.row_step;
	}
}

static void mark_screen_dirty(const NqdActiveFramebuffer &fb, const NQDRowPlan &dst_plan)
{
	uint64_t low = 0, high_end = 0;
	plan_byte_bounds(dst_plan, &low, &high_end);
	const uint32_t first_off = (uint32_t)(low - fb.scanout_base);
	const int x = (int)((first_off % fb.stride) / fb.bytes_per_pixel);
	const int y = (int)(first_off / fb.stride);
	const int w = (int)(dst_plan.width_bytes / fb.bytes_per_pixel);
	const int h = (int)dst_plan.row_count;
	video_set_dirty_area(x, y, w, h);
}

struct ParsedFillOperation {
	NqdActiveFramebuffer fb;
	NQDRowPlan dst_plan;
	NqdSurfaceClass dst_cls;
	int32_t dst_row_bytes;
	uint32_t bytes_per_pixel;
	uint32_t color_be;
	uint64_t pixels;
#if NS_ENABLE_DIAGNOSTICS
	uint32_t pat_type_raw;
	uint32_t solid_pat;
	uint32_t transfer_mode;
	uint32_t pen_mode;
#endif
};

enum NqdRejectReason {
	NQD_REJECT_NONE = 0,
	NQD_REJECT_INACTIVE,
	NQD_REJECT_INVALID_REQ,
	NQD_REJECT_MODE,
	NQD_REJECT_DEPTH,
	NQD_REJECT_TRANSFER,
	NQD_REJECT_SHAPE,
	NQD_REJECT_SMALL,
	NQD_REJECT_GEOMETRY,
	NQD_REJECT_XLATE,
	NQD_REJECT_FORCED
};

static void record_reject(NqdRejectReason why)
{
	switch (why) {
	case NQD_REJECT_INACTIVE:    ++s_stats.fb_inactive; break;
	case NQD_REJECT_INVALID_REQ: ++s_stats.invalid_requests; break;
	case NQD_REJECT_MODE:        ++s_stats.fb_mode; break;
	case NQD_REJECT_DEPTH:       ++s_stats.fb_depth; break;
	case NQD_REJECT_TRANSFER:    ++s_stats.fb_transfer_mode; break;
	case NQD_REJECT_SHAPE:       ++s_stats.fb_complex_shape; break;
	case NQD_REJECT_SMALL:       ++s_stats.fb_small_area; break;
	case NQD_REJECT_GEOMETRY:    ++s_stats.fb_geometry; break;
	case NQD_REJECT_XLATE:       ++s_stats.fb_xlate; break;
	case NQD_REJECT_FORCED:      ++s_stats.fb_forced; break;
	default: break;
	}
}

static void nqd_guest_ram_window(uint32_t *out_base, uint32_t *out_size)
{
	// Under Coherent Memory (ns_xlate_armed), guest logical EAs for offscreen
	// GWorlds/PixMaps can sit anywhere in the logical RAM/VM window below ROMBase
	// (including >= RAMSize when Mac OS 9 Virtual Memory expands logical RAM above
	// physical RAMSize). Every 4 KiB page of a RAM plan is then proven mapped to
	// physical DRAM via guest_xlate_data() in nqd_prevalidate_ram_plan().
	if (ns_xlate_armed && ROMBase > 0x00003000u) {
		*out_base = 0x00003000u;
		*out_size = ROMBase - 0x00003000u;
	} else {
		*out_base = RAMBase;
		*out_size = RAMSize;
	}
}

static NqdRejectReason reject_from_policy(NQDDeclineClass cls)
{
	switch (cls) {
	case NQD_DECLINE_DEPTH:    return NQD_REJECT_DEPTH;
	case NQD_DECLINE_SHAPE:    return NQD_REJECT_SHAPE;
	case NQD_DECLINE_TRANSFER: return NQD_REJECT_TRANSFER;
	case NQD_DECLINE_GEOMETRY: return NQD_REJECT_GEOMETRY;
	case NQD_DECLINE_SMALL:    return NQD_REJECT_SMALL;
	default:                   return NQD_REJECT_NONE;
	}
}

static NqdRejectReason parse_fill_operation(uint32_t p, uint32_t msr,
                                            ParsedFillOperation *out)
{
	if (p == 0 || (p & 1u) != 0)
		return NQD_REJECT_INVALID_REQ;

	uint8_t pb[kAcclParamsReadBytes];
	if (!nqd_read_guest_ram(msr, p, pb, sizeof(pb)))
		return NQD_REJECT_XLATE;

	const uint32_t dst_pixel_type = read_be32(pb + acclDestPixelType);
	const uint32_t dst_pixel_size = read_be32(pb + acclDestPixelSize);
	const uint32_t dst_cmp_count = read_be32(pb + acclDestCmpCount);
	const uint32_t dst_cmp_size = read_be32(pb + acclDestCmpSize);
	const uint32_t solid_pat = read_be32(pb + 0x284u);
	const uint32_t transfer_mode = read_be32(pb + acclTransferMode);
	const uint32_t pen_mode = read_be32(pb + acclPenMode);
#if NS_ENABLE_DIAGNOSTICS
	out->pat_type_raw = read_be32(pb + 0x280u);
	out->solid_pat = solid_pat;
	out->transfer_mode = transfer_mode;
	out->pen_mode = pen_mode;
#endif

	const int32_t dst_top = read_be16s(pb + acclDestRect + 0u);
	const int32_t dst_left = read_be16s(pb + acclDestRect + 2u);
	const int32_t dst_bottom = read_be16s(pb + acclDestRect + 4u);
	const int32_t dst_right = read_be16s(pb + acclDestRect + 6u);
	const int32_t bnd_top = read_be16s(pb + acclDestBoundsRect + 0u);
	const int32_t bnd_left = read_be16s(pb + acclDestBoundsRect + 2u);

	const int32_t width = dst_right - dst_left;
	const int32_t height = dst_bottom - dst_top;
	const NQDDeclineClass policy = NQDClassifyFillRectPolicy(
		dst_pixel_type, dst_pixel_size, dst_cmp_count, dst_cmp_size,
		solid_pat, transfer_mode, pen_mode, width, height,
		&out->pixels, kMinAccelPixels, nqd_accel_16bit_enabled());
	if (policy != NQD_DECLINE_NONE)
		return reject_from_policy(policy);

	const uint32_t dst_base = read_be32(pb + acclDestBaseAddr);
	const int32_t dst_row_bytes = (int32_t)read_be32(pb + acclDestRowBytes);
	const int32_t dst_x = dst_left - bnd_left;
	const int32_t dst_y = dst_top - bnd_top;

	const int32_t bytes_per_pixel = dst_pixel_size == 16u ? 2 : 4;
	if (!NQDMakeRowPlan(dst_base, dst_x, dst_y, width, height, bytes_per_pixel,
	                    dst_row_bytes, &out->dst_plan))
		return NQD_REJECT_GEOMETRY;

	out->dst_row_bytes = dst_row_bytes;
	out->color_be = pen_mode == 8u
		? read_be32(pb + acclForePen) : read_be32(pb + acclBackPen);
	out->bytes_per_pixel = (uint32_t)bytes_per_pixel;
	if (!NQDSolidPenUsable(out->color_be, bytes_per_pixel))
		return NQD_REJECT_SHAPE;
	return NQD_REJECT_NONE;
}

static NqdRejectReason check_fill_host_eligibility(uint32_t msr,
                                                   bool check_ram_xlate,
                                                   ParsedFillOperation *op)
{
	if (!nqd_driver_ready_for_2d())
		return NQD_REJECT_INACTIVE;
	// Only the screen's own depth: offscreen work at another depth stays in the guest.
	if (!nqd_validate_active_framebuffer(&op->fb) ||
	    op->fb.bytes_per_pixel != op->bytes_per_pixel)
		return NQD_REJECT_MODE;

	uint32_t ram_base = 0, ram_size = 0;
	nqd_guest_ram_window(&ram_base, &ram_size);
	if (!NQDPlanWithinGuestStorage(op->dst_plan, ram_base, ram_size,
	                               op->fb.scanout_base, op->fb.scanout_size))
		return NQD_REJECT_GEOMETRY;

	bool invalid_req = false;
	op->dst_cls = nqd_classify_surface(op->dst_plan, op->dst_row_bytes, op->fb, &invalid_req);
	if (op->dst_cls == NQD_SURFACE_INVALID)
		return invalid_req ? NQD_REJECT_INVALID_REQ : NQD_REJECT_GEOMETRY;

	if (check_ram_xlate && op->dst_cls == NQD_SURFACE_RAM &&
	    !nqd_prevalidate_ram_plan(msr, op->dst_plan, true))
		return NQD_REJECT_XLATE;

	return NQD_REJECT_NONE;
}

struct ParsedBitBltOperation {
	NqdActiveFramebuffer fb;
	NQDRowPlan src_plan;
	NQDRowPlan dst_plan;
	NqdSurfaceClass src_cls;
	NqdSurfaceClass dst_cls;
	int32_t src_row_bytes;
	int32_t dst_row_bytes;
	uint32_t bytes_per_pixel;
	uint64_t pixels;
};

static NqdRejectReason parse_bitblt_operation(uint32_t p, uint32_t msr,
                                              ParsedBitBltOperation *out)
{
	if (p == 0 || (p & 1u) != 0)
		return NQD_REJECT_INVALID_REQ;

	uint8_t pb[kAcclParamsReadBytes];
	if (!nqd_read_guest_ram(msr, p, pb, sizeof(pb)))
		return NQD_REJECT_XLATE;

	const uint32_t src_pixel_type = read_be32(pb + acclSrcPixelType);
	const uint32_t src_pixel_size = read_be32(pb + acclSrcPixelSize);
	const uint32_t src_cmp_count = read_be32(pb + acclSrcCmpCount);
	const uint32_t src_cmp_size = read_be32(pb + acclSrcCmpSize);
	const uint32_t dst_pixel_type = read_be32(pb + acclDestPixelType);
	const uint32_t dst_pixel_size = read_be32(pb + acclDestPixelSize);
	const uint32_t dst_cmp_count = read_be32(pb + acclDestCmpCount);
	const uint32_t dst_cmp_size = read_be32(pb + acclDestCmpSize);
	const bool simple_shape =
		read_be32(pb + 0x018u) == 0u &&
		read_be32(pb + 0x128u) == 0u &&
		read_be32(pb + 0x130u) == 0u;
	const int32_t route_count = (int32_t)read_be32(pb + 0x15cu);
	const int32_t transfer_mode = (int32_t)read_be32(pb + acclTransferMode);

	const int32_t src_top = read_be16s(pb + acclSrcRect + 0u);
	const int32_t src_left = read_be16s(pb + acclSrcRect + 2u);
	const int32_t src_bottom = read_be16s(pb + acclSrcRect + 4u);
	const int32_t src_right = read_be16s(pb + acclSrcRect + 6u);
	const int32_t dst_top = read_be16s(pb + acclDestRect + 0u);
	const int32_t dst_left = read_be16s(pb + acclDestRect + 2u);
	const int32_t dst_bottom = read_be16s(pb + acclDestRect + 4u);
	const int32_t dst_right = read_be16s(pb + acclDestRect + 6u);

	const int32_t src_w = src_right - src_left;
	const int32_t src_h = src_bottom - src_top;
	const int32_t dst_w = dst_right - dst_left;
	const int32_t dst_h = dst_bottom - dst_top;
	const NQDDeclineClass policy = NQDClassifyBitBltPolicy(
		src_pixel_type, src_pixel_size, src_cmp_count, src_cmp_size,
		dst_pixel_type, dst_pixel_size, dst_cmp_count, dst_cmp_size,
		simple_shape, route_count, transfer_mode,
		src_w, src_h, dst_w, dst_h, &out->pixels, kMinAccelPixels,
		nqd_accel_16bit_enabled());
	if (policy != NQD_DECLINE_NONE)
		return reject_from_policy(policy);

	const int32_t src_bnd_top = read_be16s(pb + acclSrcBoundsRect + 0u);
	const int32_t src_bnd_left = read_be16s(pb + acclSrcBoundsRect + 2u);
	const int32_t dst_bnd_top = read_be16s(pb + acclDestBoundsRect + 0u);
	const int32_t dst_bnd_left = read_be16s(pb + acclDestBoundsRect + 2u);

	const uint32_t src_base = read_be32(pb + acclSrcBaseAddr);
	const int32_t src_row_bytes = (int32_t)read_be32(pb + acclSrcRowBytes);
	const uint32_t dst_base = read_be32(pb + acclDestBaseAddr);
	const int32_t dst_row_bytes = (int32_t)read_be32(pb + acclDestRowBytes);

	const int32_t bytes_per_pixel = dst_pixel_size == 16u ? 2 : 4;
	if (!NQDMakeBitBltPlans(src_base, src_left - src_bnd_left, src_top - src_bnd_top,
	                        src_row_bytes, dst_base, dst_left - dst_bnd_left,
	                        dst_top - dst_bnd_top, dst_row_bytes,
	                        dst_w, dst_h, bytes_per_pixel, &out->src_plan, &out->dst_plan) ||
	    !NQDPlanOverlapTraversalSafe(out->src_plan, out->dst_plan))
		return NQD_REJECT_GEOMETRY;

	out->bytes_per_pixel = (uint32_t)bytes_per_pixel;
	out->src_row_bytes = src_row_bytes;
	out->dst_row_bytes = dst_row_bytes;
	return NQD_REJECT_NONE;
}

static NqdRejectReason check_bitblt_host_eligibility(uint32_t msr,
                                                     bool check_ram_xlate,
                                                     ParsedBitBltOperation *op)
{
	if (!nqd_driver_ready_for_2d())
		return NQD_REJECT_INACTIVE;
	// Only the screen's own depth: offscreen work at another depth stays in the guest.
	if (!nqd_validate_active_framebuffer(&op->fb) ||
	    op->fb.bytes_per_pixel != op->bytes_per_pixel)
		return NQD_REJECT_MODE;

	uint32_t ram_base = 0, ram_size = 0;
	nqd_guest_ram_window(&ram_base, &ram_size);
	if (!NQDBitBltPlansWithinGuestStorage(op->src_plan, op->dst_plan,
	                                      ram_base, ram_size,
	                                      op->fb.scanout_base, op->fb.scanout_size))
		return NQD_REJECT_GEOMETRY;

	bool src_invalid = false, dst_invalid = false;
	op->src_cls = nqd_classify_surface(op->src_plan, op->src_row_bytes, op->fb, &src_invalid);
	op->dst_cls = nqd_classify_surface(op->dst_plan, op->dst_row_bytes, op->fb, &dst_invalid);
	if (op->src_cls == NQD_SURFACE_INVALID || op->dst_cls == NQD_SURFACE_INVALID)
		return (src_invalid || dst_invalid) ? NQD_REJECT_INVALID_REQ : NQD_REJECT_GEOMETRY;

	if (check_ram_xlate) {
		if (op->src_cls == NQD_SURFACE_RAM &&
		    !nqd_prevalidate_ram_plan(msr, op->src_plan, false))
			return NQD_REJECT_XLATE;
		if (op->dst_cls == NQD_SURFACE_RAM &&
		    !nqd_prevalidate_ram_plan(msr, op->dst_plan, true))
			return NQD_REJECT_XLATE;
	}
	return NQD_REJECT_NONE;
}

} // namespace


/*
 *  Driver lifecycle & NB2 resident-trampoline wiring
 */

bool NQDInitResidentBridge(void)
{
	ensure_exit_dump_registered();
#if NS_ENABLE_DIAGNOSTICS
	ns_rpc_register_qd_profile_phase_hook(NQDOnProfilePhase);
#endif
	return ensure_resident_bridge_built();
}

void NQDResetForRestart(void)
{
	ensure_exit_dump_registered();
	disarm_resident_bridge("same_pid_restart", 0u);
	s_armed_generation = 0;
	++s_stats.restart_resets;
}

#if NS_ENABLE_DIAGNOSTICS
extern "C" void NQDOnProfilePhase(int action, uint64_t epoch)
{
	const char *phase_name = action == 1 ? "start" : (action == 2 ? "stop" : "other");
	NQDPatternFillProfile pp = {};
	NQDShapeDeclineProfile sd = {};
	uint64_t att_fill = 0, adm_fill = 0, cmp_fill = 0, px_fill = 0;
	uint64_t att_blit = 0, cmp_blit = 0, px_blit = 0;
	{
		std::lock_guard<std::mutex> lock(s_profile_mutex);
		if (!MachineSheepStationDisplayEnabled() &&
		    s_stats.attempts_total == 0 &&
		    s_stats.arm_events == 0)
			return;
		pp = s_stats.pattern_profile;
		sd = s_stats.shape_declines;
		att_fill = s_stats.attempts_fillrect;
		adm_fill = s_stats.admitted_fillrect;
		cmp_fill = s_stats.completed_fillrect;
		px_fill = s_stats.pixels_fillrect;
		att_blit = s_stats.attempts_bitblt;
		cmp_blit = s_stats.completed_bitblt;
		px_blit = s_stats.pixels_bitblt;
	}
	fprintf(stderr,
	        "[SHEEPSTATION-QD2D] pattern_snapshot phase=%s epoch=%llu "
	        "attempts_fillrect=%llu admitted_fillrect=%llu completed_fillrect=%llu "
	        "pixels_fillrect=%llu attempts_bitblt=%llu completed_bitblt=%llu "
	        "pixels_bitblt=%llu shape_fill_count=%llu shape_fill_pixels=%llu "
	        "shape_fill_ns=%llu "
	        "solid_admitted={%llu,%llu,%llu,%llu} "
	        "solid_admitted_px={%llu,%llu,%llu,%llu} "
	        "solid_declined={%llu,%llu,%llu,%llu} "
	        "solid_declined_px={%llu,%llu,%llu,%llu}\n",
	        phase_name, (unsigned long long)epoch,
	        (unsigned long long)att_fill,
	        (unsigned long long)adm_fill,
	        (unsigned long long)cmp_fill,
	        (unsigned long long)px_fill,
	        (unsigned long long)att_blit,
	        (unsigned long long)cmp_blit,
	        (unsigned long long)px_blit,
	        (unsigned long long)sd.fillrect.count,
	        (unsigned long long)sd.fillrect.pixels,
	        (unsigned long long)sd.fillrect.time_ns,
	        (unsigned long long)pp.solid_admitted[0],
	        (unsigned long long)pp.solid_admitted[1],
	        (unsigned long long)pp.solid_admitted[2],
	        (unsigned long long)pp.solid_admitted[3],
	        (unsigned long long)pp.solid_admitted_pixels[0],
	        (unsigned long long)pp.solid_admitted_pixels[1],
	        (unsigned long long)pp.solid_admitted_pixels[2],
	        (unsigned long long)pp.solid_admitted_pixels[3],
	        (unsigned long long)pp.solid_declined[0],
	        (unsigned long long)pp.solid_declined[1],
	        (unsigned long long)pp.solid_declined[2],
	        (unsigned long long)pp.solid_declined[3],
	        (unsigned long long)pp.solid_declined_pixels[0],
	        (unsigned long long)pp.solid_declined_pixels[1],
	        (unsigned long long)pp.solid_declined_pixels[2],
	        (unsigned long long)pp.solid_declined_pixels[3]);
	for (unsigned pk = 0; pk < NQD_PAT_KIND_COUNT; ++pk) {
		for (unsigned tm = 0; tm < NQD_TMODE_BUCKET_COUNT; ++tm) {
			for (unsigned sb = 0; sb < NQD_SIZE_BUCKET_COUNT; ++sb) {
				const NQDPatternFillCell &c = pp.cells[pk][tm][sb];
				if (c.count == 0)
					continue;
				fprintf(stderr,
				        "[SHEEPSTATION-QD2D] pattern_bucket phase=%s epoch=%llu "
				        "pat=%s mode=%s size=%s count=%llu pixels=%llu reject_ns=%llu\n",
				        phase_name, (unsigned long long)epoch,
				        NQDPatternKindName(static_cast<NQDPatternKind>(pk)),
				        NQDTransferModeBucketName(static_cast<NQDTransferModeBucket>(tm)),
				        NQDSizeBucketName(static_cast<NQDSizeBucket>(sb)),
				        (unsigned long long)c.count,
				        (unsigned long long)c.pixels,
				        (unsigned long long)c.reject_ns);
			}
		}
	}
	fflush(stderr);
}
#endif

void NQDOnSnapshotRestore(uint32 import_table)
{
	ensure_exit_dump_registered();
	nqd_invalidate_cached_accel_state();
	s_armed_mode_gen = VideoDisplayModeGeneration();
	s_driver_armed = false;
	s_armed_import_table = 0;
	s_armed_generation = 0;

	if (s_bridge.initialized && s_bridge.state_addr != 0) {
		WriteMacInt32(s_bridge.state_addr + 0u, 0u); // active = 0
		WriteMacInt32(s_bridge.state_addr + 4u, 0u); // pef_data_ptr = 0
	}

	const bool want_probe = MachineSheepStationDisplayAccelProbeEnabled();
	const bool want_accel = MachineSheepStationDisplayAccelEnabled();
	if (!MachineProfileIsNewWorld() || !MachineNativeDisplayEnabled() ||
	    !MachineSheepStationDisplayEnabled() || (!want_probe && !want_accel) ||
	    import_table == 0 || !ensure_resident_bridge_built()) {
		return;
	}

	const uint32_t probe_active = ReadMacInt32(
		ndrv_data_addr(import_table, NS_VIDEO_NDRV_NQD_PROBE_ACTIVE_OFFSET));
	const uint32_t restored_bridge_ptr = ReadMacInt32(
		ndrv_data_addr(import_table, NS_VIDEO_NDRV_NQD_RESIDENT_BRIDGE_PTR_OFFSET));
	if (probe_active != 1u || restored_bridge_ptr != s_bridge.state_addr)
		return;

	const uint32_t sync_ptr_addr =
		ndrv_data_addr(import_table, NS_VIDEO_NDRV_NQD_REG_SYNC_TVECTOR_PTR_OFFSET);
	const uint32_t draw_ptrs_addr =
		ndrv_data_addr(import_table, NS_VIDEO_NDRV_NQD_REG_DRAW_TVECTOR_PTRS_OFFSET);
	const uint32_t armed_addr =
		ndrv_data_addr(import_table, NS_VIDEO_NDRV_NQD_PROBE_ARMED_OFFSET);

	WriteMacInt32(sync_ptr_addr, s_bridge.sync_tvector);
	for (unsigned op = 0; op < NS_VIDEO_NDRV_NQD_DRAW_OP_COUNT; ++op) {
		uint32_t tvec = 0;
		if (want_probe) {
			tvec = s_bridge.probe_draw_tvectors[op];
		} else if (want_accel) {
			if (op == ACCL_BITBLT)
				tvec = s_bridge.accel_bitblt_hook_tvector;
			else if (op == ACCL_FILLRECT)
				tvec = s_bridge.accel_fillrect_hook_tvector;
		}
		WriteMacInt32(draw_ptrs_addr + op * 4u, tvec);
	}
	if (ReadMacInt32(armed_addr) == 0u)
		WriteMacInt32(armed_addr, 1u);

	WriteMacInt32(s_bridge.state_addr + 4u, import_table); // pef_data_ptr
	WriteMacInt32(s_bridge.state_addr + 0u, 1u);           // active = 1
	s_driver_armed = true;
	s_armed_import_table = import_table;
	s_armed_generation = current_boot_generation();
	{
		NQD_PROFILE_LOCK();
		++s_stats.arm_events;
	}
}

void NQDOnNativeDriverIO(uint32 import_table, uint32 command_code,
                         uint32 command_kind, int16 driver_err)
{
	if (!MachineProfileIsNewWorld() || !MachineNativeDisplayEnabled())
		return;
	ensure_exit_dump_registered();
	snapshot_resident_counters();

	const uint64_t live_mode_gen = VideoDisplayModeGeneration();
	if (live_mode_gen != s_armed_mode_gen) {
		nqd_invalidate_cached_accel_state();
		s_armed_mode_gen = live_mode_gen;
	}

	if (command_code == kCloseCommand ||
	    command_code == kFinalizeCommand ||
	    command_code == kSupersededCommand ||
	    command_code == kInitializeCommand ||
	    command_code == kReplaceCommand) {
		disarm_resident_bridge("driver_io_lifecycle", command_code);
		return;
	}

	if (!MachineSheepStationDisplayEnabled())
		return;

	const bool want_probe = MachineSheepStationDisplayAccelProbeEnabled();
	const bool want_accel = MachineSheepStationDisplayAccelEnabled();
	if (!want_probe && !want_accel)
		return;

	if (driver_err != noErr || import_table == 0 ||
	    (command_code != kControlCommand && command_code != kStatusCommand) ||
	    !EmulOpGuestDesktopReady())
		return;

	if (!ensure_resident_bridge_built())
		return;

	const uint32_t bridge_ptr_addr =
		ndrv_data_addr(import_table, NS_VIDEO_NDRV_NQD_RESIDENT_BRIDGE_PTR_OFFSET);
	const uint32_t sync_ptr_addr =
		ndrv_data_addr(import_table, NS_VIDEO_NDRV_NQD_REG_SYNC_TVECTOR_PTR_OFFSET);
	const uint32_t draw_ptrs_addr =
		ndrv_data_addr(import_table, NS_VIDEO_NDRV_NQD_REG_DRAW_TVECTOR_PTRS_OFFSET);
	const uint32_t armed_addr =
		ndrv_data_addr(import_table, NS_VIDEO_NDRV_NQD_PROBE_ARMED_OFFSET);

	// Populate the NB2 resident SheepMem bridge table whenever the driver has not
	// yet registered (including ACCEL=probe, where video.cpp already set ARMED=1
	// right before returning to sheepshaver_glue.cpp).
	if (ReadMacInt32(bridge_ptr_addr) != s_bridge.state_addr) {
		WriteMacInt32(bridge_ptr_addr, s_bridge.state_addr);
		WriteMacInt32(sync_ptr_addr, s_bridge.sync_tvector);
		for (unsigned op = 0; op < NS_VIDEO_NDRV_NQD_DRAW_OP_COUNT; ++op) {
			uint32_t tvec = 0;
			if (want_probe) {
				tvec = s_bridge.probe_draw_tvectors[op];
			} else if (want_accel) {
				if (op == ACCL_BITBLT)
					tvec = s_bridge.accel_bitblt_hook_tvector;
				else if (op == ACCL_FILLRECT)
					tvec = s_bridge.accel_fillrect_hook_tvector;
			}
			WriteMacInt32(draw_ptrs_addr + op * 4u, tvec);
		}
	}

	if (want_accel && (!s_driver_armed || s_armed_import_table != import_table ||
	                   ReadMacInt32(armed_addr) == 0)) {
		s_driver_armed = true;
		s_armed_import_table = import_table;
		s_armed_generation = current_boot_generation();
		{
			NQD_PROFILE_LOCK();
			++s_stats.arm_events;
		}
		if (ReadMacInt32(armed_addr) == 0)
			WriteMacInt32(armed_addr, 1u);
		fprintf(stderr,
		        "[SHEEPSTATION-QD2D] ndrv_armed table=0x%08x bridge=0x%08x "
		        "trigger_cmd=%u trigger_kind=%u generation=%u "
		        "ops=[bitblt32,fillrect32%s] min_pixels=%llu fallback_test=%s\n",
		        (unsigned)import_table, (unsigned)s_bridge.state_addr,
		        (unsigned)command_code, (unsigned)command_kind,
		        (unsigned)s_armed_generation,
		        nqd_accel_16bit_enabled() ? ",bitblt16,fillrect16" : "",
		        (unsigned long long)kMinAccelPixels,
		        nqd_force_fallback_name(nqd_force_fallback_mode()));
		fflush(stderr);
	} else if (want_probe && !s_driver_armed) {
		s_driver_armed = true;
		s_armed_import_table = import_table;
		s_armed_generation = current_boot_generation();
	}
}


/*
 *  MSR-aware SheepStation Display Phase 3 Native QuickDraw callbacks
 */

bool NQD_sync_hook_ctx(uint32, uint32)
{
	++s_stats.sync_calls_host;
	snapshot_resident_counters();
	return true;
}

bool NQD_unknown_hook_ctx(uint32, uint32)
{
	const auto t0 = std::chrono::steady_clock::now();
	const uint64_t elapsed_ns = (uint64_t)std::chrono::duration_cast<
		std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count();
	{
		NQD_PROFILE_LOCK();
		++s_stats.attempts_total;
		++s_stats.attempts_other;
		++s_stats.fb_complex_shape;
		NQDRecordShapeDecline(&s_stats.shape_declines, NQD_SHAPE_OP_OTHER, 0u, elapsed_ns);
	}
	return false;
}

bool NQD_fillrect_hook_ctx(uint32 p, uint32 msr)
{
	const auto t0 = std::chrono::steady_clock::now();
	{
		NQD_PROFILE_LOCK();
		++s_stats.attempts_total;
		++s_stats.attempts_fillrect;
	}
	snapshot_resident_counters();

	if (!nqd_driver_ready_for_2d()) {
		record_reject(NQD_REJECT_INACTIVE);
		return false;
	}
	ParsedFillOperation op = {};
	NqdRejectReason why = parse_fill_operation(p, msr, &op);
	if (why == NQD_REJECT_NONE)
		why = check_fill_host_eligibility(msr, true, &op);
	if (why != NQD_REJECT_NONE) {
		record_reject(why);
		if (why == NQD_REJECT_SHAPE) {
			const uint64_t elapsed_ns = (uint64_t)std::chrono::duration_cast<
				std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count();
			{
				NQD_PROFILE_LOCK();
				NQDRecordShapeDecline(&s_stats.shape_declines, NQD_SHAPE_OP_FILLRECT,
				                      op.pixels, elapsed_ns);
#if NS_ENABLE_DIAGNOSTICS
				NQDRecordPatternFillDecline(&s_stats.pattern_profile,
				                            op.pat_type_raw, op.transfer_mode, op.pen_mode,
				                            op.pixels, elapsed_ns);
#endif
			}
		}
#if NS_ENABLE_DIAGNOSTICS
		else if (op.solid_pat != 0u) {
			NQD_PROFILE_LOCK();
			NQDRecordSolidFillSample(&s_stats.pattern_profile, false, op.pixels);
		}
#endif
		return false;
	}
	if (nqd_force_fallback_mode() == NQD_FORCE_FALLBACK_HOOK) {
		record_reject(NQD_REJECT_FORCED);
#if NS_ENABLE_DIAGNOSTICS
		if (op.solid_pat != 0u) {
			NQD_PROFILE_LOCK();
			NQDRecordSolidFillSample(&s_stats.pattern_profile, false, op.pixels);
		}
#endif
		return false;
	}

	if (!nqd_write_guest_ram_u32(msr, p + acclDrawProc, s_bridge.accel_fillrect_draw_tvector)) {
		record_reject(NQD_REJECT_XLATE);
		return false;
	}
	s_pending_fill_mode_gen = op.fb.mode_generation;
	{
		NQD_PROFILE_LOCK();
		++s_stats.admitted_total;
		++s_stats.admitted_fillrect;
#if NS_ENABLE_DIAGNOSTICS
		NQDRecordSolidFillSample(&s_stats.pattern_profile, true, op.pixels);
#endif
	}
	return true;
}

bool NQD_fillrect_ctx(uint32 p, uint32 msr, NqdGuestFallbackRegs *fb_out)
{
	const auto t0 = std::chrono::steady_clock::now();
	const uint64_t expected_mode_gen = s_pending_fill_mode_gen;
	s_pending_fill_mode_gen = 0;

	ParsedFillOperation op = {};
	const NqdRejectReason parse_why = parse_fill_operation(p, msr, &op);
	if (parse_why != NQD_REJECT_NONE) {
		record_reject(parse_why);
		if (parse_why == NQD_REJECT_SHAPE) {
			const uint64_t elapsed_ns = (uint64_t)std::chrono::duration_cast<
				std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count();
			{
				NQD_PROFILE_LOCK();
				NQDRecordShapeDecline(&s_stats.shape_declines, NQD_SHAPE_OP_FILLRECT,
				                      op.pixels, elapsed_ns);
#if NS_ENABLE_DIAGNOSTICS
				NQDRecordPatternFillDecline(&s_stats.pattern_profile,
				                            op.pat_type_raw, op.transfer_mode, op.pen_mode,
				                            op.pixels, elapsed_ns);
#endif
			}
		}
		++s_stats.draw_fallbacks;
		return false;
	}

	auto trigger_guest_fallback = [&](NqdRejectReason why, bool fb_valid) -> bool {
		record_reject(why);
		++s_stats.draw_fallbacks;
		if (fb_valid && op.dst_cls == NQD_SURFACE_BAR0_FB)
			mark_screen_dirty(op.fb, op.dst_plan);
		if (fb_out != nullptr) {
			fb_out->r4 = op.dst_plan.first_addr;
			fb_out->r5 = (uint32)op.dst_plan.row_step;
			fb_out->r6 = op.dst_plan.width_bytes;
			fb_out->r7 = (uint32)op.dst_plan.row_count;
			fb_out->r8 = op.color_be;
			fb_out->r9 = 0u;
		}
		return true;
	};

	const NqdRejectReason host_why = check_fill_host_eligibility(msr, false, &op);
	if (host_why != NQD_REJECT_NONE)
		return trigger_guest_fallback(host_why, false);
	if (expected_mode_gen == 0 ||
	    op.fb.mode_generation != expected_mode_gen ||
	    VideoDisplayModeGeneration() != expected_mode_gen)
		return trigger_guest_fallback(NQD_REJECT_MODE, false);
	if (nqd_force_fallback_mode() == NQD_FORCE_FALLBACK_DRAW)
		return trigger_guest_fallback(NQD_REJECT_FORCED, true);
	if (op.dst_cls == NQD_SURFACE_RAM &&
	    !nqd_prevalidate_ram_plan(msr, op.dst_plan, true))
		return trigger_guest_fallback(NQD_REJECT_XLATE, true);
	if (VideoDisplayModeGeneration() != expected_mode_gen)
		return trigger_guest_fallback(NQD_REJECT_MODE, false);

	if (op.dst_cls == NQD_SURFACE_BAR0_FB) {
		const uint32_t color_host = htonl(op.color_be);
		uint8_t *dest = Mac2HostAddr(op.dst_plan.first_addr);
		for (int32_t r = 0; r < op.dst_plan.row_count; ++r) {
			NQDFillSolidSpan(dest, color_host, op.dst_plan.width_bytes);
			dest += op.dst_plan.row_step;
		}
		mark_screen_dirty(op.fb, op.dst_plan);
	} else {
		fill_solid_ram_plan(msr, op.dst_plan, op.color_be, op.fb.bytes_per_pixel);
	}

	{
		NQD_PROFILE_LOCK();
		++s_stats.completed_total;
		++s_stats.completed_fillrect;
		if (op.bytes_per_pixel == 2u) {
			++s_stats.completed16_fillrect;
			s_stats.pixels16 += op.pixels;
		}
		s_stats.pixels_total += op.pixels;
		s_stats.pixels_fillrect += op.pixels;
	}
	return false;
}

bool NQD_invrect_ctx(uint32, uint32)
{
	record_reject(NQD_REJECT_TRANSFER);
	++s_stats.draw_fallbacks;
	return false;
}

bool NQD_bitblt_hook_ctx(uint32 p, uint32 msr)
{
	const auto t0 = std::chrono::steady_clock::now();
	{
		NQD_PROFILE_LOCK();
		++s_stats.attempts_total;
		++s_stats.attempts_bitblt;
	}
	snapshot_resident_counters();

	if (!nqd_driver_ready_for_2d()) {
		record_reject(NQD_REJECT_INACTIVE);
		return false;
	}
	ParsedBitBltOperation op = {};
	NqdRejectReason why = parse_bitblt_operation(p, msr, &op);
	if (why == NQD_REJECT_NONE)
		why = check_bitblt_host_eligibility(msr, true, &op);
	if (why != NQD_REJECT_NONE) {
		record_reject(why);
		if (why == NQD_REJECT_SHAPE) {
			const uint64_t elapsed_ns = (uint64_t)std::chrono::duration_cast<
				std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count();
			{
				NQD_PROFILE_LOCK();
				NQDRecordShapeDecline(&s_stats.shape_declines, NQD_SHAPE_OP_BITBLT,
				                      op.pixels, elapsed_ns);
			}
		}
		return false;
	}
	if (nqd_force_fallback_mode() == NQD_FORCE_FALLBACK_HOOK) {
		record_reject(NQD_REJECT_FORCED);
		return false;
	}

	if (!nqd_write_guest_ram_u32(msr, p + acclDrawProc, s_bridge.accel_bitblt_draw_tvector)) {
		record_reject(NQD_REJECT_XLATE);
		return false;
	}
	s_pending_bitblt_mode_gen = op.fb.mode_generation;
	++s_stats.admitted_total;
	++s_stats.admitted_bitblt;
	return true;
}

bool NQD_bitblt_ctx(uint32 p, uint32 msr, NqdGuestFallbackRegs *fb_out)
{
	const auto t0 = std::chrono::steady_clock::now();
	const uint64_t expected_mode_gen = s_pending_bitblt_mode_gen;
	s_pending_bitblt_mode_gen = 0;

	ParsedBitBltOperation op = {};
	const NqdRejectReason parse_why = parse_bitblt_operation(p, msr, &op);
	if (parse_why != NQD_REJECT_NONE) {
		record_reject(parse_why);
		if (parse_why == NQD_REJECT_SHAPE) {
			const uint64_t elapsed_ns = (uint64_t)std::chrono::duration_cast<
				std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count();
			{
				NQD_PROFILE_LOCK();
				NQDRecordShapeDecline(&s_stats.shape_declines, NQD_SHAPE_OP_BITBLT,
				                      op.pixels, elapsed_ns);
			}
		}
		++s_stats.draw_fallbacks;
		return false;
	}

	auto trigger_guest_fallback = [&](NqdRejectReason why, bool fb_valid) -> bool {
		record_reject(why);
		++s_stats.draw_fallbacks;
		if (fb_valid && op.dst_cls == NQD_SURFACE_BAR0_FB)
			mark_screen_dirty(op.fb, op.dst_plan);
		if (fb_out != nullptr) {
			fb_out->r4 = op.src_plan.first_addr;
			fb_out->r5 = op.dst_plan.first_addr;
			fb_out->r6 = (uint32)op.src_plan.row_step;
			fb_out->r7 = (uint32)op.dst_plan.row_step;
			fb_out->r8 = op.src_plan.width_bytes;
			fb_out->r9 = (uint32)op.src_plan.row_count;
		}
		return true;
	};

	const NqdRejectReason host_why = check_bitblt_host_eligibility(msr, false, &op);
	if (host_why != NQD_REJECT_NONE)
		return trigger_guest_fallback(host_why, false);
	if (expected_mode_gen == 0 ||
	    op.fb.mode_generation != expected_mode_gen ||
	    VideoDisplayModeGeneration() != expected_mode_gen)
		return trigger_guest_fallback(NQD_REJECT_MODE, false);
	if (nqd_force_fallback_mode() == NQD_FORCE_FALLBACK_DRAW)
		return trigger_guest_fallback(NQD_REJECT_FORCED, true);
	if ((op.src_cls == NQD_SURFACE_RAM &&
	     !nqd_prevalidate_ram_plan(msr, op.src_plan, false)) ||
	    (op.dst_cls == NQD_SURFACE_RAM &&
	     !nqd_prevalidate_ram_plan(msr, op.dst_plan, true)))
		return trigger_guest_fallback(NQD_REJECT_XLATE, true);
	if (VideoDisplayModeGeneration() != expected_mode_gen)
		return trigger_guest_fallback(NQD_REJECT_MODE, false);

	copy_mixed_plans(msr, op.src_plan, op.src_cls, op.dst_plan, op.dst_cls);
	if (op.dst_cls == NQD_SURFACE_BAR0_FB)
		mark_screen_dirty(op.fb, op.dst_plan);

	{
		NQD_PROFILE_LOCK();
		++s_stats.completed_total;
		++s_stats.completed_bitblt;
		if (op.bytes_per_pixel == 2u) {
			++s_stats.completed16_bitblt;
			s_stats.pixels16 += op.pixels;
		}
		s_stats.pixels_total += op.pixels;
		s_stats.pixels_bitblt += op.pixels;
	}
	return false;
}


/*
 *  Legacy video.h entry points (retained for link compatibility; NewWorld
 *  routes exclusively through the MSR-aware *_ctx entry points above, and
 *  legacy gfxaccel pref is inactive).
 */

bool NQD_sync_hook(uint32 p)
{
	return NQD_sync_hook_ctx(p, 0u);
}

bool NQD_unknown_hook(uint32 p)
{
	return NQD_unknown_hook_ctx(p, 0u);
}

bool NQD_fillrect_hook(uint32 p)
{
	return NQD_fillrect_hook_ctx(p, 0u);
}

void NQD_fillrect(uint32 p)
{
	(void)NQD_fillrect_ctx(p, 0u, nullptr);
}

void NQD_invrect(uint32 p)
{
	(void)NQD_invrect_ctx(p, 0u);
}

bool NQD_bitblt_hook(uint32 p)
{
	return NQD_bitblt_hook_ctx(p, 0u);
}

void NQD_bitblt(uint32 p)
{
	(void)NQD_bitblt_ctx(p, 0u, nullptr);
}

void VideoInstallAccel(void)
{
	// Legacy OldWorld startup installer remains inert on NewWorld; SheepStation
	// Display registers its resident NQDMisc(6) hooks at post-READY guest
	// kTaskLevel inside the native display NDRV.
	if (MachineProfileIsNewWorld())
		return;
}
