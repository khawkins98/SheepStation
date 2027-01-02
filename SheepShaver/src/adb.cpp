/*
 *  adb.cpp - ADB emulation (mouse/keyboard)
 *
 *  Basilisk II (C) Christian Bauer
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

/*
 *  SEE ALSO
 *    Inside Macintosh: Devices, chapter 5 "ADB Manager"
 *    Technote HW 01: "ADB - The Untold Story: Space Aliens Ate My Mouse"
 */

#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "sysdeps.h"
#include "cpu_emulation.h"
#include "emul_op.h"
#include "main.h"
#include "prefs.h"
#include "video.h"
#include "adb.h"
#include "adb_hle_key_ring.h"
#include "ns_input_phase.h"
#include <atomic>
#include <mutex>
#include "overcap_policy.h"
#include "include/adb_button_queue.h"

#ifdef POWERPC_ROM
#include "thunks.h"
#endif

#define DEBUG 0
#include "debug.h"

// I2 (2026-07-23, #328 input milestone): the two-bases trap. On the HEAVY path the DR/
// QuickDraw reads 68k low memory through a private EMU-base page (main_unix.cpp's
// ns_m18_build_natmem_emu), NOT the plain NATMEM view WriteMacInt16/8 target -- so this
// file's absolute-mouse cursor writes (MTemp/RawMouse/CrsrNew) were invisible to the
// guest (verified via REACH: frozen at (15,15) regardless of injected motion, I1 report).
// These match main_unix.cpp's own extern-declaration style for ns_m18_natmem_emu_base
// (no shared header; declared per-consumer, e.g. sheepshaver_glue.cpp:83). No-op when
// ns_m18_natmem_emu_base==0 (EMU view not built, i.e. HEAVY off) -- zero effect elsewhere.
extern "C" uint64 ns_m18_natmem_emu_base;
extern "C" void ns_m18_emu_write16(uint32 off, uint16 v);
extern "C" void ns_m18_emu_write8(uint32 off, uint8 v);

static int ns_m18_adb_emu_lowmem_on(void)
{
	static int cached = -1;
	if (cached < 0) {
		const char *e = getenv("NS_M18_ADB_EMU_LOWMEM");
		cached = (e && *e && strcmp(e, "0") != 0) ? 1 : 0;
	}
	return cached;
}

// Global variables
static int mouse_x = 0, mouse_y = 0;							// Mouse position
static int old_mouse_x = 0, old_mouse_y = 0;
static bool mouse_button[3] = {false, false, false};			// Mouse button states
static bool old_mouse_button[3] = {false, false, false};
static bool relative_mouse = false;

static uint8 key_states[16];				// Key states (Mac keycodes)
#define MATRIX(code) (key_states[code >> 3] & (1 << (~code & 7)))

// Keyboard event buffer (Mac keycodes with up/down flag)
// #2502: 64 (was 16) for both key rings; the golden harness's 28-edge VNC burst overflowed
// the 16-slot hardware ring (`overflow=2 peak=15`) and stranded two key-ups.
const int KEY_BUFFER_SIZE = ADB_HLE_KEY_RING_SIZE;
/* #2502: the legacy HLE keyboard ring. Written by the host input thread and the CPU
 * thread, drained by ADBInterrupt() on the CPU thread; every access holds mouse_lock
 * (the same lock the #334 hardware ring below uses). It used to be written after the
 * lock was released and drained with no lock and no full check -- see
 * adb_hle_key_ring.h for the two loss mechanisms that closes. */
static ADBHleKeyRing hle_keys;
static ADBOwedKeyUps hle_owed;	// #2502: key-ups waiting for a free slot, never dropped
static bool hle_key_summary_dumped = false;
static bool hle_key_summary_registered = false;
static void hle_key_summary(void);

// O2S: Button event buffer (Mac button with up/down flag) -> avoid to loose tap on a trackpad
const int BUTTON_BUFFER_SIZE = 32;
static uint8 button_buffer[BUTTON_BUFFER_SIZE];
static unsigned int button_read_ptr = 0, button_write_ptr = 0;

static uint8 mouse_reg_3[2] = {0x63, 0x01};	// Mouse ADB register 3

static uint8 key_reg_2[2] = {0xff, 0xff};	// Keyboard ADB register 2
static uint8 key_reg_3[2] = {0x62, 0x05};	// Keyboard ADB register 3

static uint8 m_keyboard_type = 0x05;

// ADB mouse motion lock (for platforms that use separate input thread).
// Atomic because the RPC thread runs before ADBInit() makes the lock: until then the input
// functions below find none and drop what comes. ADBInit() stores it last, so whoever sees
// the lock also sees everything that bring-up and ADBInit() set before it.
static std::atomic<B2_mutex *> mouse_lock{nullptr};

// #334: machine-layer ADB input queue. This stays separate from the historical
// HLE buffers above so hardware mode has exactly one consumer. The input producer
// may be an SDL/VNC thread while Cuda Talk-R0 runs on the emulation thread, hence
// the existing mouse_lock protects every field. Packet semantics are validated
// against QEMU hw/input/adb-{mouse,kbd}.c at
// de5d8bfd6105d3dd3ae668df9762df244a6d1506 (behavioral reference; no code imported).
static bool hw_input_mode = false;
/* True on a NewWorld Mac with the ADB bridge: Mac OS takes keys and buttons there by polling
 * (Talk R0), once it has set up ADB. Until then they wait in the hardware queues, and nothing
 * may raise INTFLAG_ADB. WHY: no code in such a Mac reads that flag (the level-1 handler that
 * calls ADBInterrupt() is not installed, see NS_M18_NW_NO_CLASSIC_VIAINT in rom_patches.cpp),
 * but the external interrupt it makes does reach the ROM, and one that comes while the ROM sets
 * up ADB stops the start for good: a key or click about 3 s after the start left the screen
 * black. Not proved: which answer the ROM then waits for. OldWorld, New Classic and
 * NS_M18_ADB_HLE_BRIDGE=0 keep the interrupt: they read the flag, or have no polling to wait
 * for. Set at bring-up, which comes before ADBInit(); earlier input is dropped (mouse_lock). */
static bool adb_input_polled = false;
static int hw_mouse_dx = 0, hw_mouse_dy = 0;
static int hw_guest_x = 0, hw_guest_y = 0;
static bool hw_guest_valid = false;
/* #430: the guest cursor as OBSERVED, recorded in every mode -- kept apart from the
 * hw_guest_* above, whose validity/equality semantics belong to the absolute closed
 * loop and must not change. `obs_seq` increments only when the observation actually
 * moves, so a consumer can tell a FRESH sample from the same value re-read at the
 * ~91Hz poll rate. */
static int hw_guest_obs_x = 0, hw_guest_obs_y = 0;
static uint32 hw_guest_obs_seq = 0;

/* Ungated saturation accounting for the end-of-session [SATURATION] report.
 * Separate from the NS_ADB_LAT instrument's counters, which only exist when
 * that gate is on -- the saturation report must work on an ordinary run. */
static uint64 adb_sat_clamped_talks = 0;
static int    adb_sat_peak_backlog = 0;    /* before the drain: arrival + any carry */
static int    adb_sat_peak_retained = 0;   /* after the drain: the DRIFT metric */

void ADBGetSaturation(uint64 *out_clamped_talks, int *out_peak_backlog_units,
                      int *out_peak_retained_units)
{
	if (out_clamped_talks)       *out_clamped_talks       = adb_sat_clamped_talks;
	if (out_peak_backlog_units)  *out_peak_backlog_units  = adb_sat_peak_backlog;
	if (out_peak_retained_units) *out_peak_retained_units = adb_sat_peak_retained;
}

/* ---- NS_ADB_LAT: input drain-age instrumentation (default-OFF) -----------
 * Measures HOW LONG host input waits before the guest takes it, and how much
 * motion is queued, clamped, or discarded on the way. Diagnostic only: no
 * queue is resized, no service rate altered, no behaviour changed.
 *
 * There are TWO drain mechanisms and they must not be conflated:
 *   HLE   -- ADBInterrupt(), the historical INTFLAG_ADB shortcut (OldWorld)
 *   TALK  -- ADBHardwareInputTalk(), real Talk-R0 polling (NewWorld bridge)
 * Instrumenting only one would read clean on one path and blind on the other.
 *
 * Motion delivery is capped at +/-63 units per Talk with the remainder CARRIED,
 * so a fast host movement is deferred rather than lost. `clamped` and
 * `peak_backlog` quantify that deferral -- the suspected cause of guest cursor
 * lag/drift and of apparent under-scaling. `units_discarded` counts motion that
 * really is thrown away at the backlog-zeroing sites. */
enum { ADB_LAT_HLE = 0, ADB_LAT_TALK = 1 };
static const char *adb_lat_mech_name[2] = { "HLE-ADBInterrupt", "TALK-R0" };
/* Upper edges in microseconds; 16667us = one 60Hz tick. */
static const uint64 adb_lat_bucket_us[] = { 2000, 5000, 10000, 16667, 33333, 66667, 133333 };
enum { ADB_LAT_NBUCKET = 8 };

static int    adb_lat_state = -1;          /* -1 unparsed, 0 off, 1 on */
static uint64 adb_lat_pending_us = 0;      /* 0 = nothing pending */
static uint64 adb_lat_events = 0;          /* host motion/button events in */
static uint64 adb_lat_drains[2] = { 0, 0 };
static uint64 adb_lat_hist[2][ADB_LAT_NBUCKET];
static uint64 adb_lat_age_sum_us[2] = { 0, 0 };
static uint64 adb_lat_age_max_us[2] = { 0, 0 };
static uint64 adb_lat_clamped = 0;         /* Talks that hit the +/-63 cap */
static uint64 adb_lat_units_in = 0;
static uint64 adb_lat_units_out = 0;
static uint64 adb_lat_units_discarded = 0;
static uint64 adb_lat_discard_events = 0;
/* Over-cap motion dropped by the RELATIVE-mode clamp (see the carry_excess comment
 * at the drain site). This is a SEPARATE counter from units_discarded on purpose:
 * units_discarded is only incremented by adb_lat_discard(), which runs at mode
 * flips and resets -- never at the clamp -- so it never saw this path at all.
 *
 * That gap was load-bearing and mis-read (#416, 2026-07-29): a run reporting
 * `units_discarded=0` was taken as "no motion was lost", while a 300%-gain session
 * was in fact dropping the surplus of every clamped report. Dropping is the
 * deliberate, faithful choice (the hardware cannot bank motion, and banking is what
 * caused post-gesture drift), but it must be VISIBLE -- a faithful loss is still a
 * loss, and it is what a fast flick under-travels on. */
static uint64 adb_lat_units_dropped_overcap = 0;
static uint64 adb_lat_dropped_overcap_events = 0;
static uint64 adb_lat_mode_flips = 0;      /* ADBSetHardwareInputMode calls */
static int    adb_lat_peak_backlog = 0;
static uint64 adb_lat_first_us = 0, adb_lat_last_us = 0;

static uint64 adb_lat_now_us(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64)ts.tv_sec * 1000000ULL + (uint64)(ts.tv_nsec / 1000);
}

/* Motion-event INTER-ARRIVAL histogram (#416).
 *
 * `events / window` is an average over the whole session, so it CANNOT distinguish
 * the two hypotheses it appears to answer. A measured 15.2 events/s is equally
 * consistent with:
 *   (a) motion genuinely arriving in ~15 lumps/s -- a host-side coalescing bug,
 *       which would make every poll find either a large lump or nothing (exactly
 *       the bimodal cursor step histogram observed: a huge 0 bucket, a cluster at
 *       11-50px, and almost nothing at 1-2px), or
 *   (b) ordinary 60-125Hz delivery at a ~25% motion duty cycle, because the user
 *       was not moving the mouse for most of the window.
 * Gaps BETWEEN consecutive events are immune to duty cycle -- idle time shows up as
 * a few huge gaps, not as a shifted distribution -- so the histogram discriminates
 * what the mean cannot. Report the median-ish shape, and count the long tail
 * separately so idle gaps cannot masquerade as slow delivery. */
static uint64 adb_arr_prev_us = 0;
static uint64 adb_arr_n = 0, adb_arr_sum_us = 0, adb_arr_max_us = 0;
static const uint32 adb_arr_bucket_us[] = { 1000, 2000, 4000, 8000, 17000, 34000, 70000, 200000 };
#define ADB_ARR_NBUCKET ((int)(sizeof(adb_arr_bucket_us)/sizeof(adb_arr_bucket_us[0])) + 1)
static uint64 adb_arr_hist[ADB_ARR_NBUCKET];

static void adb_lat_dump(void)
{
	if (adb_lat_state != 1)
		return;
	double secs = (adb_lat_last_us > adb_lat_first_us)
	            ? (double)(adb_lat_last_us - adb_lat_first_us) / 1e6 : 0.0;
	fprintf(stderr, "[ADB-LAT] window=%.1fs events=%llu units_in=%llu units_out=%llu "
	        "units_discarded=%llu (discard_events=%llu mode_flips=%llu) "
	        "clamped_talks=%llu peak_backlog=%d\n",
	        secs, (unsigned long long)adb_lat_events,
	        (unsigned long long)adb_lat_units_in, (unsigned long long)adb_lat_units_out,
	        (unsigned long long)adb_lat_units_discarded,
	        (unsigned long long)adb_lat_discard_events,
	        (unsigned long long)adb_lat_mode_flips,
	        (unsigned long long)adb_lat_clamped, adb_lat_peak_backlog);
	/* Reported on its own line, and unconditionally, so a zero is a MEASURED zero
	 * rather than an absent marker -- the distinction that made the earlier
	 * `units_discarded=0` reading wrong. */
	fprintf(stderr, "[ADB-LAT] over-cap dropped: units=%llu polls=%llu"
	        " (relative-mode clamp; faithful but still under-travel on fast flicks)\n",
	        (unsigned long long)adb_lat_units_dropped_overcap,
	        (unsigned long long)adb_lat_dropped_overcap_events);
	if (adb_arr_n) {
		fprintf(stderr, "[ADB-ARRIVAL] motion-event gaps: n=%llu mean=%.2fms max=%.1fms\n",
		        (unsigned long long)adb_arr_n,
		        (double)adb_arr_sum_us / (double)adb_arr_n / 1000.0,
		        (double)adb_arr_max_us / 1000.0);
		fprintf(stderr, "[ADB-ARRIVAL] gap_hist <1ms:%llu <2:%llu <4:%llu <8:%llu "
		        "<17:%llu <34:%llu <70:%llu <200:%llu >=200:%llu\n",
		        (unsigned long long)adb_arr_hist[0], (unsigned long long)adb_arr_hist[1],
		        (unsigned long long)adb_arr_hist[2], (unsigned long long)adb_arr_hist[3],
		        (unsigned long long)adb_arr_hist[4], (unsigned long long)adb_arr_hist[5],
		        (unsigned long long)adb_arr_hist[6], (unsigned long long)adb_arr_hist[7],
		        (unsigned long long)adb_arr_hist[8]);
		/* State the discriminator inline, so the result cannot be read to suit a
		 * prior. The <17ms buckets are ordinary 60Hz+ delivery; a mass sitting in
		 * <70/<200 is the lumping signature. Idle time appears as a FEW huge gaps
		 * (the >=200 bucket), which is why the tail is separated rather than folded
		 * into a mean -- the mean alone cannot tell lumping from duty cycle. */
		uint64 fast = adb_arr_hist[0] + adb_arr_hist[1] + adb_arr_hist[2] + adb_arr_hist[3]
		            + adb_arr_hist[4];
		uint64 lumpy = adb_arr_hist[5] + adb_arr_hist[6];
		fprintf(stderr, "[ADB-ARRIVAL] verdict: %llu%% of gaps <17ms (60Hz+ delivery), "
		        "%llu%% in 17-70ms (lumping) -- %s\n",
		        (unsigned long long)(100 * fast / adb_arr_n),
		        (unsigned long long)(100 * lumpy / adb_arr_n),
		        (fast * 4 > adb_arr_n * 3)
		          ? "delivery is NOT lumped; the low events/s average is duty cycle"
		          : "delivery IS lumped upstream of ADB -- host-side, and ours to fix");
	}
	for (int m = 0; m < 2; m++) {
		if (!adb_lat_drains[m])
			continue;
		double rate = secs > 0.0 ? (double)adb_lat_drains[m] / secs : 0.0;
		fprintf(stderr, "[ADB-LAT] %s drains=%llu (%.1f/s) mean_age=%.2fms max_age=%.2fms\n",
		        adb_lat_mech_name[m], (unsigned long long)adb_lat_drains[m], rate,
		        (double)adb_lat_age_sum_us[m] / (double)adb_lat_drains[m] / 1000.0,
		        (double)adb_lat_age_max_us[m] / 1000.0);
		fprintf(stderr, "[ADB-LAT] %s age_hist(ms) <2:%llu <5:%llu <10:%llu "
		        "<16.7:%llu <33:%llu <67:%llu <133:%llu >=133:%llu\n",
		        adb_lat_mech_name[m],
		        (unsigned long long)adb_lat_hist[m][0], (unsigned long long)adb_lat_hist[m][1],
		        (unsigned long long)adb_lat_hist[m][2], (unsigned long long)adb_lat_hist[m][3],
		        (unsigned long long)adb_lat_hist[m][4], (unsigned long long)adb_lat_hist[m][5],
		        (unsigned long long)adb_lat_hist[m][6], (unsigned long long)adb_lat_hist[m][7]);
	}
}

static inline bool adb_lat_on(void)
{
	if (__builtin_expect(adb_lat_state < 0, false)) {
		const char *e = getenv("NS_ADB_LAT");
		adb_lat_state = (e && e[0] && e[0] != '0') ? 1 : 0;
		if (adb_lat_state) {
			memset(adb_lat_hist, 0, sizeof(adb_lat_hist));
			atexit(adb_lat_dump);
			fprintf(stderr, "[ADB-LAT] input drain-age instrumentation ENABLED "
			        "(diagnostic only; no behaviour change)\n");
		}
	}
	return adb_lat_state == 1;
}


/* Called with an event's motion magnitude (0 for button-only events). */
static void adb_lat_enqueue(int dx, int dy)
{
	if (!adb_lat_on())
		return;
	uint64 now = adb_lat_now_us();
	if (!adb_lat_first_us)
		adb_lat_first_us = now;
	adb_lat_last_us = now;
	adb_lat_events++;
	adb_lat_units_in += (uint64)(abs(dx) + abs(dy));
	if (!adb_lat_pending_us)
		adb_lat_pending_us = now;      /* age measured from OLDEST unserved */

	/* Only MOVING events carry an inter-arrival signal; a button-only event would
	 * inject a spurious gap into a distribution that is about motion delivery. */
	if (dx || dy) {
		if (adb_arr_prev_us) {
			const uint64 gap = now - adb_arr_prev_us;
			adb_arr_n++;
			adb_arr_sum_us += gap;
			if (gap > adb_arr_max_us)
				adb_arr_max_us = gap;
			int b = ADB_ARR_NBUCKET - 1;
			for (int i = 0; i < ADB_ARR_NBUCKET - 1; i++)
				if (gap < adb_arr_bucket_us[i]) { b = i; break; }
			adb_arr_hist[b]++;
		}
		adb_arr_prev_us = now;
	}
}

extern "C" unsigned long long ns_m18_cursor_sample_index(void);
extern "C" double ns_m18_uptime_s(void);

static void adb_lat_drain(int mech, int units_out, int backlog_before, bool fully_drained)
{
	if (!adb_lat_on())
		return;
	uint64 now = adb_lat_now_us();
	adb_lat_last_us = now;
	if (backlog_before > adb_lat_peak_backlog)
		adb_lat_peak_backlog = backlog_before;
	adb_lat_units_out += (uint64)units_out;
	uint64 age = adb_lat_pending_us ? (now - adb_lat_pending_us) : 0;
	adb_lat_drains[mech]++;
	adb_lat_age_sum_us[mech] += age;
	if (age > adb_lat_age_max_us[mech])
		adb_lat_age_max_us[mech] = age;
	int b = ADB_LAT_NBUCKET - 1;
	for (int i = 0; i < ADB_LAT_NBUCKET - 1; i++)
		if (age < adb_lat_bucket_us[i]) { b = i; break; }
	adb_lat_hist[mech][b]++;
	/* Only clear the pending clock when the queue is actually empty: a clamped
	 * Talk leaves motion behind, and that remainder is still waiting. */
	if (fully_drained)
		adb_lat_pending_us = 0;
	else
		adb_lat_pending_us = now;
}

/* ---------------------------------------------------------------------------
 * NS_CURSOR_TRACE=1 -- where the guest cursor ACTUALLY ends up (default-OFF).
 *
 * Every other input instrument here stops at the wire: they measure what we hand
 * to the emulated ADB device. None of them measures the thing the user actually
 * looks at. That gap produced a contradiction that could not be resolved from the
 * host side (#416, 2026-07-29): one session delivered 33545 units to a guest whose
 * screen is 640 pixels wide -- 52 screen widths -- while the user reported the
 * pointer as too slow. Something between "units delivered" and "pixels moved" is
 * scaling motion by a large factor, and nothing we had could see it.
 *
 * Samples the classic low-memory cursor globals at the autopoll:
 *     0x828/0x82a  MTemp     (v,h)  - low-level interrupt scratch
 *     0x82c/0x82e  RawMouse  (v,h)  - what the mouse driver produced
 *     0x830/0x832  Mouse     (v,h)  - PROCESSED, after the guest's own tracking
 * RawMouse vs Mouse is the load-bearing pair: their ratio IS the guest-side
 * scaling (the Mouse control panel tracking curve), which is the unmeasured
 * amplifier in this chain.
 *
 * ⚠ TWO VIEWS. On the HEAVY path the guest reads low memory through the separate
 * EMU base page, not the plain NATMEM view (see the I2 mirror below). Reading the
 * wrong one yields a confidently wrong trace, so this samples BOTH and reports
 * whether they agree -- an instrument that cannot tell which view it read is not
 * worth trusting. When they disagree, the EMU figure is the guest's truth.
 *
 * Reports step-size distribution, not just totals: "hopping" is a claim about step
 * SIZE, and no existing instrument measures it (`maxerr` certifies sub-pixel
 * LOSS, which is a different property entirely).
 * ------------------------------------------------------------------------- */
static int      curs_trace_state = -1;
static uint64   curs_samples = 0, curs_moved_samples = 0;
static int      curs_prev_v = -1, curs_prev_h = -1;
static int      curs_raw_prev_v = -1, curs_raw_prev_h = -1;
static uint64   curs_travel = 0, curs_raw_travel = 0;
static int      curs_step_max = 0;
static uint64   curs_view_disagree = 0;
static bool     curs_emu_view_seen = false;
/* Edge-dwell accounting (#416). `px per delivered unit` came out at 0.2295 then
 * 0.2262 in two very different sessions -- a stable ratio means a fixed mechanism,
 * and it separates two OPPOSITE conclusions:
 *   - cursor PINNED at a screen boundary for much of a sweep => motion delivered
 *     while pinned moves it 0px, the denominator is inflated, the wire is healthier
 *     than the ratio suggests, and the fix is to stop over-driving it (cheap);
 *   - ratio is real => the wire moves the cursor ~712px/s, crossing the screen takes
 *     ~0.9s, and the fix is negotiating handler 4 (architectural).
 * The clue this exists to test: 1120 polls delivered motion but the cursor moved only
 * 707 times, so ~413 deliveries produced no movement at all.
 * Bounds are LEARNED from observed extremes, not assumed from a screen mode, so a
 * prefs/mode mismatch cannot fool this into reporting phantom pinning. */
static int      curs_min_v = 0x7fffffff, curs_max_v = -0x7fffffff;
static int      curs_min_h = 0x7fffffff, curs_max_h = -0x7fffffff;
static uint64   curs_pinned_samples = 0;
static uint64   curs_delivered_no_move = 0;
static bool     curs_pending_delivery = false;
static int      curs_pending_units = 0;
/* PER-DELIVERY CORRELATION -- the direct measurement of guest-side scaling, and the
 * one that does not need the Mouse control panel (the installer System does not ship
 * it). For each report that delivered N units, pair it with the cursor movement it
 * produced. Restricted to samples AWAY FROM ANY WALL, because motion delivered into a
 * screen boundary moves the cursor 0px and would drag the ratio down for a reason
 * that has nothing to do with scaling.
 *
 * Interpretation is unambiguous and stated before seeing the result:
 *   ~1.0  -> the guest consumes what we send; the session-wide 0.23 is pinning and
 *            cancellation, the wire is the only bottleneck, and the fix is capacity.
 *   ~0.25 -> the guest itself scales motion down ~4x, and that factor is worth as
 *            much as the +/-63 cap; find and fix it before any capacity work. */
static uint64   curs_corr_n = 0, curs_corr_units = 0, curs_corr_px = 0;
static uint64   curs_corr_edge_skipped = 0;
/* step-size buckets, in guest pixels per autopoll sample */
static const int curs_bucket[] = { 1, 2, 3, 6, 11, 21, 51, 101 };
#define CURS_NBUCKET ((int)(sizeof(curs_bucket)/sizeof(curs_bucket[0])) + 1)
static uint64   curs_hist[CURS_NBUCKET];

static bool curs_trace_on(void)
{
	if (curs_trace_state < 0) {
		const char *e = getenv("NS_CURSOR_TRACE");
		curs_trace_state = (e && e[0] && e[0] != '0') ? 1 : 0;
	}
	return curs_trace_state == 1;
}

/* Read a guest low-mem 16-bit value through the view the GUEST uses. */
static inline int curs_read16(uint32 off, bool *disagreed)
{
	const int plain = (int)(int16)ReadMacInt16(off);
	if (!ns_m18_natmem_emu_base) {
		if (disagreed) *disagreed = false;
		return plain;
	}
	curs_emu_view_seen = true;
	const int emu = (int)(int16)__builtin_bswap16(
	        *(volatile uint16 *)(ns_m18_natmem_emu_base + off));
	if (disagreed) *disagreed = (emu != plain);
	return emu;
}

static void curs_trace_dump(void)
{
	if (!curs_trace_on() || curs_samples == 0)
		return;
	fprintf(stderr, "[CURSOR-TRACE] samples=%llu moved=%llu view=%s disagreements=%llu\n",
	        (unsigned long long)curs_samples, (unsigned long long)curs_moved_samples,
	        curs_emu_view_seen ? "EMU (HEAVY; guest truth)" : "plain NATMEM",
	        (unsigned long long)curs_view_disagree);
	fprintf(stderr, "[CURSOR-TRACE] guest cursor travel: Mouse=%llu px  RawMouse=%llu px"
	        "  (delivered to wire=%llu units)\n",
	        (unsigned long long)curs_travel, (unsigned long long)curs_raw_travel,
	        (unsigned long long)adb_lat_units_out);
	/* THE number this instrument exists to produce: guest pixels moved per unit we
	 * delivered. ~1.0 means the guest consumes what we send; far below 1.0 means the
	 * guest (or a pin/clamp) is discarding most of it, and the bottleneck is NOT
	 * ours. Reported unconditionally so a surprising value cannot be missed. */
	if (adb_lat_units_out)
		fprintf(stderr, "[CURSOR-TRACE] px per delivered unit: Mouse=%.4f RawMouse=%.4f\n",
		        (double)curs_travel / (double)adb_lat_units_out,
		        (double)curs_raw_travel / (double)adb_lat_units_out);
	/* The pinning discriminator, stated inline so the result cannot be read to suit a
	 * prior. If deliveries-that-moved-nothing are mostly while pinned, the 0.226 ratio
	 * is an artifact of driving the cursor into a wall and the wire is fine. */
	fprintf(stderr, "[CURSOR-TRACE] bounds v=[%d..%d] h=[%d..%d]  pinned_samples=%llu (%llu%%)"
	        "  deliveries_that_moved_nothing=%llu\n",
	        curs_min_v, curs_max_v, curs_min_h, curs_max_h,
	        (unsigned long long)curs_pinned_samples,
	        (unsigned long long)(curs_samples ? 100 * curs_pinned_samples / curs_samples : 0),
	        (unsigned long long)curs_delivered_no_move);
	if (curs_corr_n) {
		const double ratio = (double)curs_corr_px / (double)curs_corr_units;
		fprintf(stderr, "[CURSOR-TRACE] AWAY FROM WALLS: n=%llu units=%llu px=%llu"
		        "  => %.4f px per unit  (edge samples skipped=%llu)\n",
		        (unsigned long long)curs_corr_n, (unsigned long long)curs_corr_units,
		        (unsigned long long)curs_corr_px, ratio,
		        (unsigned long long)curs_corr_edge_skipped);
		/* ⚠ ATTRIBUTION LAG -- read this before quoting the number above. Each delivery
		 * is paired with the NEXT sample, so when the sample rate is high the pair is
		 * taken microseconds after the report, before the guest can possibly have moved
		 * the cursor, and the ratio is biased LOW. Observed live: the sample rate varies
		 * enormously between runs (200/s to 4182/s), and at 4182/s this read 0.1715
		 * against a lag-immune session-wide 0.2335. The session-wide figure accumulates
		 * both sums over the same period, so lag cancels -- PREFER IT. This per-pair
		 * figure is only trustworthy when samples are slow relative to guest response,
		 * so its own sample rate is printed alongside to make that judgeable. */
		fprintf(stderr, "[CURSOR-TRACE] ^ CAUTION: biased low by attribution lag when "
		        "sampling is fast (this run: %.0f samples/s). Prefer the session-wide "
		        "px-per-unit above, which is lag-immune.\n",
		        adb_lat_last_us > adb_lat_first_us
		          ? (double)curs_samples /
		            ((double)(adb_lat_last_us - adb_lat_first_us) / 1e6)
		          : 0.0);
		fprintf(stderr, "[CURSOR-TRACE] verdict: %s\n",
		        ratio > 0.75
		          ? "guest consumes ~everything we send -- the low session-wide ratio is "
		            "PINNING + cancellation, and the +/-63 wire capacity is the only wall"
		          : (ratio > 0.4
		             ? "partial guest-side loss -- neither pinning nor scaling alone "
		               "explains it; needs the per-report breakdown"
		             : "the GUEST scales motion down ~4x independently of the wire -- "
		               "consistent with feeding it ~48-unit reports when a real 200cpi "
		               "ADB mouse sent 1-5, i.e. off the end of its tracking table"));
	}
	fprintf(stderr, "[CURSOR-TRACE] step_hist(px) 0:%llu 1:%llu 2:%llu 3-5:%llu 6-10:%llu "
	        "11-20:%llu 21-50:%llu 51-100:%llu >100:%llu  max=%d\n",
	        (unsigned long long)curs_hist[0], (unsigned long long)curs_hist[1],
	        (unsigned long long)curs_hist[2], (unsigned long long)curs_hist[3],
	        (unsigned long long)curs_hist[4], (unsigned long long)curs_hist[5],
	        (unsigned long long)curs_hist[6], (unsigned long long)curs_hist[7],
	        (unsigned long long)curs_hist[8], curs_step_max);
}

static void curs_trace_sample(void)
{
	if (!curs_trace_on())
		return;
	if (curs_samples == 0) {
		atexit(curs_trace_dump);
		fprintf(stderr, "[CURSOR-TRACE] guest cursor step-trace ENABLED "
		                "(read-only; no behaviour change)\n");
	}
	bool d1 = false, d2 = false;
	const int v  = curs_read16(0x830, &d1);      /* Mouse.v    (processed) */
	const int h  = curs_read16(0x832, NULL);     /* Mouse.h               */
	const int rv = curs_read16(0x82c, &d2);      /* RawMouse.v (driver)   */
	const int rh = curs_read16(0x82e, NULL);     /* RawMouse.h            */
	if (d1 || d2)
		curs_view_disagree++;

	curs_samples++;
	/* Learn the travel bounds from what the cursor actually reaches. */
	if (v < curs_min_v) curs_min_v = v;
	if (v > curs_max_v) curs_max_v = v;
	if (h < curs_min_h) curs_min_h = h;
	if (h > curs_max_h) curs_max_h = h;
	/* "Pinned" = sitting on an observed extreme in either axis. Using observed
	 * extremes rather than a nominal screen size means the first samples cannot be
	 * counted as pinned spuriously; it slightly UNDER-counts early pinning, which is
	 * the safe direction for a hypothesis that pinning explains the loss. */
	/* Require the bounds to have actually SPREAD before believing an extreme means a
	 * wall. Without this the first sample sets min==max==itself and every early sample
	 * counts as pinned, and any stationary period parked on an extreme inflates it
	 * further -- an earlier version of this line reported 74% for exactly that reason
	 * and the comment claimed it under-counted. It over-counted. */
	const bool bounds_meaningful = (curs_max_v - curs_min_v > 50) &&
	                               (curs_max_h - curs_min_h > 50);
	const bool at_edge = bounds_meaningful &&
	                     (v == curs_min_v || v == curs_max_v ||
	                      h == curs_min_h || h == curs_max_h);
	if (at_edge)
		curs_pinned_samples++;

	if (curs_prev_v >= 0) {
		const int dv = v - curs_prev_v, dh = h - curs_prev_h;
		const int step = (dv < 0 ? -dv : dv) + (dh < 0 ? -dh : dh);
		curs_travel += (uint64)step;
		if (step > curs_step_max)
			curs_step_max = step;
		if (step > 0)
			curs_moved_samples++;
		/* A delivery since the last sample that produced NO cursor movement. This is
		 * the direct count of the "413 deliveries moved nothing" clue -- if these are
		 * overwhelmingly at an edge, pinning is convicted. */
		if (curs_pending_delivery && step == 0)
			curs_delivered_no_move++;
		/* Correlate only away from a wall, where the guest is free to move. */
		if (curs_pending_delivery && curs_pending_units > 0) {
			if (at_edge) {
				curs_corr_edge_skipped++;
			} else {
				curs_corr_n++;
				curs_corr_units += (uint64)curs_pending_units;
				curs_corr_px += (uint64)step;
			}
		}
		curs_pending_delivery = false;
		curs_pending_units = 0;
		int b = CURS_NBUCKET - 1;
		for (int i = 0; i < CURS_NBUCKET - 1; i++)
			if (step < curs_bucket[i]) { b = i; break; }
		curs_hist[b]++;
	}
	if (curs_raw_prev_v >= 0) {
		const int dv = rv - curs_raw_prev_v, dh = rh - curs_raw_prev_h;
		curs_raw_travel += (uint64)((dv < 0 ? -dv : dv) + (dh < 0 ? -dh : dh));
	}
	curs_prev_v = v; curs_prev_h = h;
	curs_raw_prev_v = rv; curs_raw_prev_h = rh;
}

static void adb_lat_discard(int dx, int dy, bool mode_flip)
{
	if (!adb_lat_on())
		return;
	int lost = abs(dx) + abs(dy);
	if (mode_flip)
		adb_lat_mode_flips++;
	if (lost > 0) {
		adb_lat_units_discarded += (uint64)lost;
		adb_lat_discard_events++;
	}
	adb_lat_pending_us = 0;
}
/* ---- end NS_ADB_LAT ---------------------------------------------------- */


static int hw_abs_x = 0, hw_abs_y = 0;
static bool hw_abs_valid = false;
static ADBMouseButtonQueue hw_mouse_button_queue;
static uint8 hw_key_buffer[KEY_BUFFER_SIZE];
static unsigned int hw_key_read_ptr = 0, hw_key_write_ptr = 0;

/* NewWorld keyboard input crosses two independently scheduled owners: SDL
 * enqueues an edge here, then the guest's authentic ADB Talk-R0 cadence removes
 * it. Logging only SDL made a delivered host edge look guest-consumed even when
 * this bounded ring overflowed or was reset. Keep conservation always available
 * at exit; the per-edge trace is default-off and bounded to avoid perturbing the
 * timing-sensitive consumer it measures. */
static uint64 hw_key_attempted = 0;
static uint64 hw_key_enqueued = 0;
static uint64 hw_key_delivered = 0;
static uint64 hw_key_overflow = 0;
static uint64 hw_key_reset_discarded = 0;
static unsigned hw_key_peak_pending = 0;
/* #2502: key-UP edges among the losses above. A lost key-down is a missed keystroke; a lost
 * key-up leaves the guest KeyMap showing the key held until the next edge for that key, and
 * a held Command turns the harness Power key into the ROM MicroBug NMI (#2502). Overflow and
 * reset discards are already counted; these name the subset that can strand a key. */
static uint64 hw_key_owed_reset = 0;	// owed key-ups cleared by a bridge mode reset
static uint64 hw_key_reset_discarded_up = 0;
static ADBOwedKeyUps hw_owed;		// #2502: see adb_hle_key_ring.h ADBOwedKeyUps
static bool hw_key_summary_registered = false;
/* #2565: the last Talk-R0 keyboard delivery, read by the bridge's tail witness
 * (ADBHardwareKeyLastDelivery). Written and read under mouse_lock. */
static uint64 hw_key_last_deliver_ordinal = 0;
static uint8 hw_key_last_deliver_code = 0;
static unsigned hw_key_last_deliver_seq = 0;
// The lifecycle mutex is observer-only; take it before mouse_lock, never from
// the ordinary input path. Exit cannot destroy a snapshot's queue mutex.
static unsigned hw_key_pending(void);
static std::mutex ns_phase_lifetime;
static bool ns_phase_enabled = false, ns_phase_live = false;
static uint64_t ns_phase_talk = 0, ns_phase_epoch = 0, ns_phase_ordinal = 0;
bool NSInputPhaseEnabled() { return ns_phase_enabled; }
bool NSInputPhaseSnapshotRead(NSInputPhaseSnapshot *out) {
    if (!out) return false;
    *out = {};
    if (!ns_phase_enabled) return false;
    std::lock_guard<std::mutex> lifetime(ns_phase_lifetime);
    if (!ns_phase_live || !mouse_lock) return false;
    B2_lock_mutex(mouse_lock);
    unsigned held = 0;
    // The classic HLE lane is refused here. Its ring and matrix writes moved under
    // this mutex in #2502, but this snapshot was never validated against that lane.
    if (hw_input_mode) for (unsigned i=0;i<16;i++) held |= key_states[i];
    // Saturating the ordinal makes all later samples refuse instead of reusing
    // an identity after wrap. Counters wrapping are caught by the phase checker.
    if (ns_phase_ordinal != UINT64_MAX) ++ns_phase_ordinal;
    *out = {hw_key_attempted, hw_key_enqueued, hw_key_delivered,
            hw_key_overflow, hw_key_reset_discarded, ns_phase_talk,
            ns_phase_epoch, ns_phase_ordinal, hw_key_pending(), held,
            hw_input_mode, ns_phase_ordinal != UINT64_MAX && ns_phase_epoch != UINT64_MAX && ns_phase_talk != UINT64_MAX};
    B2_unlock_mutex(mouse_lock);
    return out->valid;
}

static unsigned hw_key_trace_general_lines = 0;
static unsigned hw_key_trace_quit_lines = 0;
/* #1126/#1128: the POWER key (0x7f) gets its own budget. It shares the question "was this key
 * ever delivered to the guest?" with nothing else -- an unanswered shutdown request is exactly
 * the case being investigated -- and under the shared `general` cap a busy interactive session
 * can exhaust 64 lines before it arrives, reporting a delivered key as absent. A cap that can
 * silently swallow the one event under test is not an instrument. */
static unsigned hw_key_trace_power_lines = 0;
static bool hw_key_summary_dumped = false;

static void hw_key_summary(void);

static bool hw_key_trace_enabled(void)
{
	static int enabled = -1;
	if (enabled < 0) {
		const char *e = getenv("NS_ADB_KEY_TRACE");
		enabled = (e && *e && strcmp(e, "0") != 0) ? 1 : 0;
		if (enabled)
		{
			atexit(hw_key_summary);
			fprintf(stderr,
			        "[ADB-KEY] armed max-lines=64 general + 64 quit + 64 power "
			        "priority-codes=3e,24,31 power-code=7f\n");
		}
	}
	return enabled != 0;
}

static unsigned hw_key_pending(void)
{
	return (hw_key_write_ptr + KEY_BUFFER_SIZE - hw_key_read_ptr) %
	       KEY_BUFFER_SIZE;
}

static void hw_key_reset_queue(void)
{
	if (ns_phase_enabled && ns_phase_epoch != UINT64_MAX) ++ns_phase_epoch;
	hw_key_reset_discarded += hw_key_pending();
	for (unsigned i = hw_key_read_ptr; i != hw_key_write_ptr; i = (i + 1) % KEY_BUFFER_SIZE)
		if (hw_key_buffer[i] & 0x80)
			hw_key_reset_discarded_up++;
	hw_key_read_ptr = hw_key_write_ptr = 0;
}

/* Returns the seq it printed, or 0 when nothing was printed (trace off or the
 * class's line cap spent) -- #2565 joins bridge events to this number. */
static unsigned hw_key_trace(const char *phase, uint8 code, unsigned pending)
{
	if (!hw_key_trace_enabled())
		return 0;
	const uint8 key = code & 0x7f;
	const bool quit_key = key == 0x3e || key == 0x24 || key == 0x31;
	const bool power_key = key == 0x7f;
	const char *cls = power_key ? "power" : (quit_key ? "quit" : "general");
	unsigned *lines = power_key ? &hw_key_trace_power_lines :
	                  (quit_key ? &hw_key_trace_quit_lines :
	                              &hw_key_trace_general_lines);
	if (*lines >= 64)
		return 0;
	(*lines)++;
	fprintf(stderr,
	        "[ADB-KEY] phase=%s class=%s seq=%u code=%02x edge=%s pending=%u\n",
	        phase, cls, *lines, key,
	        (code & 0x80) ? "up" : "down", pending);
	return *lines;
}

static void hw_key_summary(void)
{
	/* SIGTERM diagnostics drain while the CPU thread can still service Talk-R0.
	 * Snapshot under the queue's normal lock so conservation cannot report a
	 * mixture of pre- and post-delivery counters. */
	if (mouse_lock)
		B2_lock_mutex(mouse_lock);
	if (hw_key_summary_dumped) {
		if (mouse_lock)
			B2_unlock_mutex(mouse_lock);
		return;
	}
	hw_key_summary_dumped = true;
	const uint64 attempted = hw_key_attempted;
	const uint64 enqueued = hw_key_enqueued;
	const uint64 delivered = hw_key_delivered;
	const uint64 overflow = hw_key_overflow;
	const uint64 reset_discarded = hw_key_reset_discarded;
	const uint64 reset_discarded_up = hw_key_reset_discarded_up;
	const ADBOwedKeyUps owed = hw_owed;
	const uint64 owed_reset = hw_key_owed_reset;
	const unsigned key_pending = hw_key_pending();
	const unsigned peak_pending = hw_key_peak_pending;
	const unsigned general_lines = hw_key_trace_general_lines;
	const unsigned quit_lines = hw_key_trace_quit_lines;
	if (mouse_lock)
		B2_unlock_mutex(mouse_lock);
	const bool accepted_conserve =
		enqueued == delivered + reset_discarded + key_pending;
	/* #2502: an owed key-up is a producer attempt that is enqueued later (at its flush),
	 * so attempted = direct enqueues + refused downs + deferred ups, and every deferred up
	 * is flushed, coalesced, still owed, or cleared by a mode reset. */
	const bool attempted_conserve =
		attempted == (enqueued - owed.flushed) + overflow + owed.deferred &&
		owed.deferred == owed.flushed + owed.coalesced + owed.count + owed_reset;
	fprintf(stderr,
	        "[ADB-KEY] summary attempted=%llu enqueued=%llu delivered=%llu "
	        "overflow=%llu reset_discarded=%llu pending=%u peak=%u "
	        "conserve=%u/%u trace_lines=%u+%u reset_lost_up=%llu deferred_up=%llu "
	        "flushed_up=%llu coalesced_up=%llu owed_up=%u owed_reset=%llu\n",
	        (unsigned long long)attempted,
	        (unsigned long long)enqueued,
	        (unsigned long long)delivered,
	        (unsigned long long)overflow,
	        (unsigned long long)reset_discarded, key_pending,
	        peak_pending, accepted_conserve ? 1u : 0u,
	        attempted_conserve ? 1u : 0u, general_lines, quit_lines,
	        (unsigned long long)reset_discarded_up, (unsigned long long)owed.deferred,
	        (unsigned long long)owed.flushed, (unsigned long long)owed.coalesced, owed.count,
	        (unsigned long long)owed_reset);
}

// #334 HLE -> machine-device boundary. The historical ADBOp replacement owns
// enumeration, so the ROM code which follows enumeration by sending Cuda
// SET_DEVICE_LIST and AUTOPOLL never runs. Readiness is therefore semantic:
// both emulated devices answered Talk-R3 after the latest bus reset, and the
// manager then issued a normal (non-R3) command to either device. The machine
// layer reads the live addresses through ADBGetHardwareInputBridge; no packet,
// interrupt, guest-memory value, or command byte is invented here.
static bool hle_mouse_r3_seen = false;
static bool hle_key_r3_seen = false;
static bool hle_input_bridge_ready = false;


/*
 *  Initialize ADB emulation
 */

void ADBInit(void)
{
    std::lock_guard<std::mutex> lifetime(ns_phase_lifetime);
    const char *phase = getenv("NS_INPUT_PHASE_RUN");
    ns_phase_enabled = phase && strlen(phase)==32 &&
        strspn(phase, "0123456789abcdef")==32;
	(void)hw_key_trace_enabled();
	adb_mouse_button_queue_reset(&hw_mouse_button_queue);
	m_keyboard_type = (uint8)PrefsFindInt32("keyboardtype");
	key_reg_3[1] = m_keyboard_type;
	hle_mouse_r3_seen = false;
	hle_key_r3_seen = false;
	hle_input_bridge_ready = false;
	B2_mutex *const lock = B2_create_mutex();
	ns_phase_live = lock != NULL;
	mouse_lock = lock;	// last: from here on other threads may bring input
}


/*
 *  Exit ADB emulation
 */

void ADBExit(void)
{
    std::lock_guard<std::mutex> lifetime(ns_phase_lifetime);
    ns_phase_live = false;
	if (hw_key_attempted != 0 || hw_key_trace_enabled())
		hw_key_summary();
	hle_key_summary();	// #2502; prints only if the HLE ring was used
	if (hw_mouse_button_queue.pending.transitions_in != 0 ||
	    hw_mouse_button_queue.pending.overflow_dropped != 0) {
		fprintf(stderr, "[ADB-BUTTON] transitions={in=%llu out=%llu coalesced=%llu} "
		        "overflow-dropped=%llu pending=%u convergence=%u\n",
		        (unsigned long long)hw_mouse_button_queue.pending.transitions_in,
		        (unsigned long long)hw_mouse_button_queue.pending.transitions_out,
		        (unsigned long long)hw_mouse_button_queue.pending.duplicates_coalesced,
		        (unsigned long long)hw_mouse_button_queue.pending.overflow_dropped,
		        (unsigned)hw_mouse_button_queue.pending.count,
		        hw_mouse_button_queue.pending.needs_convergence ? 1u : 0u);
	}
	if (mouse_lock) {
		B2_delete_mutex(mouse_lock);
		mouse_lock = NULL;
	}
}


static void hw_key_drop_owed_on_reset(void);

/*
 *  Reset per-boot ADB guest/bridge state across a same-PID NewWorld Restart (#3360).
 *  Preserves host-owned mouse_lock, m_keyboard_type, and cumulative process-exit
 *  conservation/saturation counters (including hw_mouse_button_queue cumulative
 *  counters) while discarding Gen-1 queues, owed key-ups, cursor latches, and
 *  HLE readiness via the conservation-preserving reset helpers so Gen-2 starts
 *  from power-on state with intact accepted_conserve/attempted_conserve and
 *  ns_phase_epoch accounting.
 */

void ADBResetForRestart(void)
{
	const bool locked = mouse_lock != NULL;
	if (locked)
		B2_lock_mutex(mouse_lock);

	hle_mouse_r3_seen = false;
	hle_key_r3_seen = false;
	hle_input_bridge_ready = false;

	// Clear pending mouse-button slots without zeroing cumulative process-exit counters.
	memset(hw_mouse_button_queue.pending.states, 0,
	       sizeof(hw_mouse_button_queue.pending.states));
	hw_mouse_button_queue.pending.read_index = 0;
	hw_mouse_button_queue.pending.count = 0;
	hw_mouse_button_queue.pending.current = 0;
	hw_mouse_button_queue.pending.needs_convergence = false;
	hw_mouse_button_queue.last_reported = 0;

	// Use conservation-preserving helpers (also bumps ns_phase_epoch when armed).
	hw_key_reset_queue();
	hw_key_drop_owed_on_reset();

	hw_abs_valid = false;
	hw_mouse_dx = hw_mouse_dy = 0;
	hw_guest_valid = false;
	hw_guest_x = hw_guest_y = 0;
	hw_guest_obs_x = hw_guest_obs_y = 0;
	hw_guest_obs_seq = 0;

	mouse_x = mouse_y = 0;
	old_mouse_x = old_mouse_y = 0;
	memset(mouse_button, 0, sizeof(mouse_button));
	memset(old_mouse_button, 0, sizeof(old_mouse_button));
	memset(&hle_keys, 0, sizeof(hle_keys));
	memset(&hle_owed, 0, sizeof(hle_owed));
	memset(key_states, 0, sizeof(key_states));
	button_read_ptr = button_write_ptr = 0;
	mouse_reg_3[0] = 0x63;
	mouse_reg_3[1] = 0x01;
	key_reg_2[0] = 0xff;
	key_reg_2[1] = 0xff;
	key_reg_3[0] = 0x62;
	key_reg_3[1] = m_keyboard_type;

	if (locked)
		B2_unlock_mutex(mouse_lock);
}


/*
 *  ADBOp() replacement
 */

void ADBOp(uint8 op, uint8 *data)
{
	D(bug("ADBOp op %02x, data %02x %02x %02x\n", op, data[0], data[1], data[2]));
	const bool locked = mouse_lock != NULL;
	if (locked)
		B2_lock_mutex(mouse_lock);

	// ADB reset?
	if ((op & 0x0f) == 0) {
		mouse_reg_3[0] = 0x63;
		mouse_reg_3[1] = 0x01;
		key_reg_2[0] = 0xff;
		key_reg_2[1] = 0xff;
		key_reg_3[0] = 0x62;
		key_reg_3[1] = m_keyboard_type;
		hle_mouse_r3_seen = false;
		hle_key_r3_seen = false;
		hle_input_bridge_ready = false;
		if (locked)
			B2_unlock_mutex(mouse_lock);
		return;
	}

	// Cut op into fields
	uint8 adr = op >> 4;
	uint8 cmd = (op >> 2) & 3;
	uint8 reg = op & 3;

	// Check which device was addressed and act accordingly
	if (adr == (mouse_reg_3[0] & 0x0f)) {
		if (reg != 3 && hle_mouse_r3_seen && hle_key_r3_seen)
			hle_input_bridge_ready = true;

		// Mouse
		if (cmd == 2) {

			// Listen
			switch (reg) {
				case 3:		// Address/HandlerID
					if (data[2] == 0xfe)			// Change address
						mouse_reg_3[0] = (mouse_reg_3[0] & 0xf0) | (data[1] & 0x0f);
					else if (data[2] == 1 || data[2] == 2 || data[2] == 4)	// Change device handler ID
						mouse_reg_3[1] = data[2];
					else if (data[2] == 0x00)		// Change address and enable bit
						mouse_reg_3[0] = (mouse_reg_3[0] & 0xd0) | (data[1] & 0x2f);
					break;
			}

		} else if (cmd == 3) {

			// Talk
			switch (reg) {
				case 1:		// Extended mouse protocol
					data[0] = 8;
					data[1] = 'a';				// Identifier
					data[2] = 'p';
					data[3] = 'p';
					data[4] = 'l';
					data[5] = 300 >> 8;			// Resolution (dpi)
					data[6] = 300 & 0xff;
					data[7] = 1;				// Class (mouse)
					data[8] = 3;				// Number of buttons
					break;
				case 3:		// Address/HandlerID
					data[0] = 2;
					data[1] = (mouse_reg_3[0] & 0xf0) | (rand() & 0x0f);
					data[2] = mouse_reg_3[1];
					hle_mouse_r3_seen = true;
					break;
				default:
					data[0] = 0;
					break;
			}
		}
		D(bug(" mouse reg 3 %02x%02x\n", mouse_reg_3[0], mouse_reg_3[1]));

	} else if (adr == (key_reg_3[0] & 0x0f)) {
		if (reg != 3 && hle_mouse_r3_seen && hle_key_r3_seen)
			hle_input_bridge_ready = true;

		// Keyboard
		if (cmd == 2) {

			// Listen
			switch (reg) {
				case 2:		// LEDs/Modifiers
					key_reg_2[0] = data[1];
					key_reg_2[1] = data[2];
					break;
				case 3:		// Address/HandlerID
					if (data[2] == 0xfe)			// Change address
							key_reg_3[0] = (key_reg_3[0] & 0xf0) | (data[1] & 0x0f);
					else if (data[2] == 0x00)		// Change address and enable bit
						key_reg_3[0] = (key_reg_3[0] & 0xd0) | (data[1] & 0x2f);
					break;
			}

		} else if (cmd == 3) {

			// Talk
			switch (reg) {
				case 2: {	// LEDs/Modifiers
					uint8 reg2hi = 0xff;
					uint8 reg2lo = key_reg_2[1] | 0xf8;
					if (MATRIX(0x6b))	// Scroll Lock
						reg2lo &= ~0x40;
					if (MATRIX(0x47))	// Num Lock
						reg2lo &= ~0x80;
					if (MATRIX(0x37))	// Command
						reg2hi &= ~0x01;
					if (MATRIX(0x3a))	// Option
						reg2hi &= ~0x02;
					if (MATRIX(0x38))	// Shift
						reg2hi &= ~0x04;
					if (MATRIX(0x36))	// Control
						reg2hi &= ~0x08;
					if (MATRIX(0x39))	// Caps Lock
						reg2hi &= ~0x20;
					if (MATRIX(0x75))	// Delete
						reg2hi &= ~0x40;
					data[0] = 2;
					data[1] = reg2hi;
					data[2] = reg2lo;
					break;
				}
				case 3:		// Address/HandlerID
					data[0] = 2;
					data[1] = (key_reg_3[0] & 0xf0) | (rand() & 0x0f);
					data[2] = key_reg_3[1];
					hle_key_r3_seen = true;
					break;
				default:
					data[0] = 0;
					break;
			}
		}
		D(bug(" keyboard reg 3 %02x%02x\n", key_reg_3[0], key_reg_3[1]));

	} else												// Unknown address
		if (cmd == 3)
			data[0] = 0;								// Talk: 0 bytes of data

	if (locked)
		B2_unlock_mutex(mouse_lock);
}


/*
 *  Mouse was moved (x/y are absolute or relative, depending on ADBSetRelMouseMode())
 */

/* #1128: name the branch that consumed this motion.
 *
 * The frozen-pointer investigations keep stalling on one ambiguity: the host reports it
 * delivered motion, the guest cursor does not move, and nothing says WHICH of the three
 * doors below the deltas took. A grabbed delta of a few pixels consumed as an absolute
 * TARGET drives the cursor toward the corner and then converges to zero -- on every
 * downstream instrument that is indistinguishable from motion never arriving at all.
 * That ambiguity has cost more than one session.
 *
 * Rate-limited to the first event, then powers of ten, plus every branch CHANGE: enough to
 * name the branch and catch a mid-run flip, without flooding a 90 Hz path. Gated by
 * NS_INPUT_MOTION_TRACE=1, the same switch as the SDL-side motion trace, so one gate
 * instruments both ends of the same question. Costs nothing when off. */
static void ns_adb_mm_trace(const char *branch, int x, int y)
{
	static int on = -1;
	if (on < 0) {
		const char *e = getenv("NS_INPUT_MOTION_TRACE");
		on = (e && e[0] && e[0] != '0') ? 1 : 0;
	}
	if (!on)
		return;
	static unsigned long long n = 0, next = 1;
	static const char *last_branch = NULL;
	const bool changed = (last_branch != branch);
	n++;
	if (n != next && !changed)
		return;
	if (n == next)
		next *= 10;
	last_branch = branch;
	fprintf(stderr, "[ADB-MM] #%llu branch=%s hw=%d rel=%d guest_valid=%d d=(%d,%d) "
	        "accum=(%d,%d)%s\n", (unsigned long long)n, branch, hw_input_mode ? 1 : 0,
	        relative_mouse ? 1 : 0, hw_guest_valid ? 1 : 0, x, y,
	        hw_mouse_dx, hw_mouse_dy, changed ? "  <-- branch changed" : "");
	fflush(stderr);
}

void ADBMouseMoved(int x, int y)
{
	if (!mouse_lock)
		return;
	B2_lock_mutex(mouse_lock);
	if (hw_input_mode) {
		if (relative_mouse) {
			ns_adb_mm_trace("rel-accum", x, y);
			hw_mouse_dx += x;
			hw_mouse_dy += y;
		} else if (hw_guest_valid) {
			ns_adb_mm_trace("abs-target", x, y);
			/* Absolute input is a TARGET, while ADB transports accelerated
			 * relative deltas. Measure from the guest's observed cursor rather
			 * than integrating host-coordinate changes as if Mac OS applied no
			 * acceleration. Guest-position feedback refreshes this error after
			 * each report. */
			hw_mouse_dx = x - hw_guest_x;
			hw_mouse_dy = y - hw_guest_y;
		} else {
			ns_adb_mm_trace("abs-origin", x, y);
			hw_abs_valid = true;	// establish an origin; do not synthesize a jump
		}
		hw_abs_x = x;
		hw_abs_y = y;
		adb_lat_enqueue(hw_mouse_dx, hw_mouse_dy);
		B2_unlock_mutex(mouse_lock);
		return;
	}
	if (adb_input_polled) {
		// Mac OS has no pointer yet. As on a real Mac, a move has no effect then.
		ns_adb_mm_trace("before-adb", x, y);
		B2_unlock_mutex(mouse_lock);
		return;
	}
	if (relative_mouse) {
		ns_adb_mm_trace("classic-rel", x, y);
		mouse_x += x; mouse_y += y;
	} else {
		ns_adb_mm_trace("classic-abs", x, y);
		mouse_x = x; mouse_y = y;
	}
	adb_lat_enqueue(x, y);
	B2_unlock_mutex(mouse_lock);
	SetInterruptFlag(INTFLAG_ADB);
	TriggerInterrupt();
}


/*
 *  Mouse button pressed
 */

void ADBMouseDown(int button)
{
	if (!mouse_lock)
		return;
	B2_lock_mutex(mouse_lock);
	if (hw_input_mode || adb_input_polled) {
		if (button >= 0 && button < 2)
			adb_mouse_button_queue_set(&hw_mouse_button_queue, button, true);
		B2_unlock_mutex(mouse_lock);
		return;
	}
	B2_unlock_mutex(mouse_lock);
    // O2S: Add button to buffer
    button_buffer[button_write_ptr] = button;
    button_write_ptr = (button_write_ptr + 1) % BUTTON_BUFFER_SIZE;

    // O2S: mouse_button[button] = true;
	SetInterruptFlag(INTFLAG_ADB);
	TriggerInterrupt();
}


/*
 *  Mouse button released
 */

void ADBMouseUp(int button)
{
	if (!mouse_lock)
		return;
	B2_lock_mutex(mouse_lock);
	if (hw_input_mode || adb_input_polled) {
		if (button >= 0 && button < 2)
			adb_mouse_button_queue_set(&hw_mouse_button_queue, button, false);
		B2_unlock_mutex(mouse_lock);
		return;
	}
	B2_unlock_mutex(mouse_lock);
    // O2S: Add button to buffer
    button_buffer[button_write_ptr] = button | 0x80;
    button_write_ptr = (button_write_ptr + 1) % BUTTON_BUFFER_SIZE;

    // O2S: mouse_button[button] = false;
	SetInterruptFlag(INTFLAG_ADB);
	TriggerInterrupt();
}


/*
 *  Set mouse mode (absolute or relative)
 */

void ADBSetRelMouseMode(bool relative)
{
	B2_mutex *const lock = mouse_lock;	// once: ADBInit() may store it meanwhile
	if (lock)
		B2_lock_mutex(lock);
	if (relative_mouse != relative) {
		/* #1128: this bit has more than one writer with DIFFERENT delivery semantics --
		 * the SDL grab path applies it on a main-thread queue and only on a grab
		 * TRANSITION, while the RPC path applies it synchronously and unconditionally.
		 * If they desync, a grabbed window keeps feeding small relative deltas into the
		 * ABSOLUTE branch of ADBMouseMoved, which reads as a frozen pointer. Log every
		 * transition so the last writer before a freeze is named rather than inferred. */
		fprintf(stderr, "[ADB-RELMODE] %s -> %s (accum was (%d,%d), discarded)\n",
		        relative_mouse ? "relative" : "absolute",
		        relative ? "relative" : "absolute", hw_mouse_dx, hw_mouse_dy);
		fflush(stderr);
		relative_mouse = relative;
		mouse_x = mouse_y = 0;
		if (lock) {
			adb_lat_discard(hw_mouse_dx, hw_mouse_dy, false);
			hw_mouse_dx = hw_mouse_dy = 0;
			hw_abs_valid = false;
			hw_guest_valid = false;
		}
    }
	if (lock)
		B2_unlock_mutex(lock);
}


/*
 *  Host-facing mouse transport
 *
 *  Binding is a startup operation performed before VideoInit starts any input
 *  producer. The selected callback owns its own synchronization; the USB backend,
 *  for example, enters the OHCI MMIO-region lock before touching HID state.
 */

static HostMouseMotionProc host_mouse_motion = NULL;
static HostMouseButtonProc host_mouse_button = NULL;
static HostMouseModeProc host_mouse_mode = NULL;
static void *host_mouse_opaque = NULL;
static std::atomic<bool> host_mouse_relative{false};

void HostMouseBind(HostMouseMotionProc motion, HostMouseButtonProc button,
                   HostMouseModeProc mode, void *opaque)
{
	host_mouse_motion = motion;
	host_mouse_button = button;
	host_mouse_mode = mode;
	host_mouse_opaque = opaque;
	if (host_mouse_mode)
		host_mouse_mode(host_mouse_opaque, host_mouse_relative.load(std::memory_order_acquire));
}

void HostMouseMoved(int x, int y)
{
	if (host_mouse_motion)
		host_mouse_motion(host_mouse_opaque, x, y, host_mouse_relative.load(std::memory_order_acquire));
	else
		ADBMouseMoved(x, y);
}

void HostMouseDown(int button)
{
	if (host_mouse_button)
		host_mouse_button(host_mouse_opaque, button, true);
	else
		ADBMouseDown(button);
}

void HostMouseUp(int button)
{
	if (host_mouse_button)
		host_mouse_button(host_mouse_opaque, button, false);
	else
		ADBMouseUp(button);
}

void HostMouseSetRelMode(bool relative)
{
	host_mouse_relative.store(relative, std::memory_order_release);
	if (host_mouse_mode)
		host_mouse_mode(host_mouse_opaque, relative);
	else
		ADBSetRelMouseMode(relative);
}

static HostGamepadConnectProc host_gamepad_connect = NULL;
static HostGamepadStateProc host_gamepad_state = NULL;
static void *host_gamepad_opaque = NULL;

void HostGamepadBind(HostGamepadConnectProc connect, HostGamepadStateProc state,
                     void *opaque)
{
	host_gamepad_connect = connect;
	host_gamepad_state = state;
	host_gamepad_opaque = opaque;
}

void HostGamepadConnect(bool connected, const char *name)
{
	if (host_gamepad_connect)
		host_gamepad_connect(host_gamepad_opaque, connected, name);
}

void HostGamepadState(const int8_t axes[4], const uint8_t triggers[2],
                      uint8_t hat, uint16_t buttons)
{
	if (host_gamepad_state)
		host_gamepad_state(host_gamepad_opaque, axes, triggers, hat, buttons);
}


/* #2502: caller holds mouse_lock. A refused push is counted (and printed once with its
 * code, since a lost key-up leaves the guest's KeyMap showing the key held); the summary
 * is registered with atexit on first use so a SIGTERM-drained run still reports it. */
static void hle_key_enqueue_locked(uint8 code)
{
	if (!hle_key_summary_registered) {
		hle_key_summary_registered = true;
		atexit(hle_key_summary);
	}
	if (!adb_hle_key_ring_offer(&hle_keys, &hle_owed, code) && hle_keys.overflow <= 8)
		fprintf(stderr, "[ADB-HLE-KEY] overflow key-down code=%02x refused pending=%u "
		        "overflow=%llu owed_up=%u\n", (unsigned)code,
		        adb_hle_key_ring_pending(&hle_keys), (unsigned long long)hle_keys.overflow,
		        hle_owed.count);
}

static void hle_key_summary(void)
{
	if (mouse_lock)
		B2_lock_mutex(mouse_lock);
	if (hle_key_summary_dumped || hle_keys.attempted == 0) {
		if (mouse_lock)
			B2_unlock_mutex(mouse_lock);
		return;
	}
	hle_key_summary_dumped = true;
	const ADBHleKeyRing snap = hle_keys;
	const ADBOwedKeyUps owed = hle_owed;
	if (mouse_lock)
		B2_unlock_mutex(mouse_lock);
	fprintf(stderr, "[ADB-HLE-KEY] summary attempted=%llu enqueued=%llu delivered=%llu "
	        "overflow=%llu lost_up=%llu pending=%u peak=%u conserve=%u "
	        "deferred_up=%llu flushed_up=%llu coalesced_up=%llu owed_up=%u\n",
	        (unsigned long long)snap.attempted, (unsigned long long)snap.enqueued,
	        (unsigned long long)snap.delivered, (unsigned long long)snap.overflow,
	        (unsigned long long)snap.lost_up, adb_hle_key_ring_pending(&snap), snap.peak,
	        adb_hle_key_ring_conserved(&snap) ? 1u : 0u,
	        (unsigned long long)owed.deferred, (unsigned long long)owed.flushed,
	        (unsigned long long)owed.coalesced, owed.count);
}


/* #2502: the hardware-ring summary used to reach the log only via ADBExit() or, with
 * NS_ADB_KEY_TRACE, atexit. A SIGTERM-drained run (every harness timeout) skips ADBExit, so
 * an untraced stall never reported its overflow/reset losses. Register it on first use. */
static void hw_key_note_attempt_locked(void)
{
	if (!hw_key_summary_registered) {
		hw_key_summary_registered = true;
		if (!hw_key_trace_enabled())	// the traced path registers its own atexit
			atexit(hw_key_summary);
	}
}

/* #2502: hardware-ring producer, caller holds mouse_lock. Same policy as
 * adb_hle_key_ring_offer(): owed key-ups go first, a key-up is never dropped (it is owed
 * until Talk-R0 frees a slot), and a key-down that finds the ring full or key-ups owed is
 * refused and counted as overflow. hw_key_attempted counts producer calls; an owed key-up
 * is enqueued (and counted as enqueued) when it is flushed. */
static void hw_key_store_locked(uint8 code)
{
	hw_key_buffer[hw_key_write_ptr] = code;
	hw_key_write_ptr = (hw_key_write_ptr + 1) % KEY_BUFFER_SIZE;
	hw_key_enqueued++;
	const unsigned pending = hw_key_pending();
	if (pending > hw_key_peak_pending)
		hw_key_peak_pending = pending;
	hw_key_trace("enqueue", code, pending);
}

static bool hw_key_full_locked(void)
{
	return (hw_key_write_ptr + 1) % KEY_BUFFER_SIZE == hw_key_read_ptr;
}

static void hw_key_flush_owed_locked(void)
{
	uint8 code;
	while (hw_owed.count && !hw_key_full_locked() && adb_owed_up_take(&hw_owed, &code))
		hw_key_store_locked(code);
}

static void hw_key_push_locked(uint8 code)
{
	hw_key_note_attempt_locked();
	hw_key_attempted++;
	hw_key_flush_owed_locked();
	if (!hw_owed.count && !hw_key_full_locked()) {
		hw_key_store_locked(code);
		return;
	}
	if (code & 0x80) {
		adb_owed_up_add(&hw_owed, code);
		hw_key_trace("owed", code, hw_key_pending());
		return;
	}
	hw_key_overflow++;
	hw_key_trace("overflow", code, hw_key_pending());
}

/*
 *  Key pressed ("code" is the Mac key code)
 */

void ADBKeyDown(int code)
{
	if (!mouse_lock)
		return;
	B2_lock_mutex(mouse_lock);
	if (hw_input_mode || adb_input_polled) {
		hw_key_push_locked((uint8)code);
		key_states[code >> 3] |= (1 << (~code & 7));
		B2_unlock_mutex(mouse_lock);
		return;
	}
	// Add keycode to buffer (under mouse_lock; #2502)
	hle_key_enqueue_locked((uint8)code);

	// Set key in matrix
	key_states[code >> 3] |= (1 << (~code & 7));
	B2_unlock_mutex(mouse_lock);

	// Trigger interrupt
	SetInterruptFlag(INTFLAG_ADB);
	TriggerInterrupt();
}


/*
 *  Key released ("code" is the Mac key code)
 */

void ADBKeyUp(int code)
{
	if (!mouse_lock)
		return;
	B2_lock_mutex(mouse_lock);
	if (hw_input_mode || adb_input_polled) {
		hw_key_push_locked((uint8)(code | 0x80));
		key_states[code >> 3] &= ~(1 << (~code & 7));
		B2_unlock_mutex(mouse_lock);
		return;
	}
	// Add keycode to buffer (under mouse_lock; #2502)
	hle_key_enqueue_locked((uint8)(code | 0x80));	// Key-up flag

	// Clear key in matrix
	key_states[code >> 3] &= ~(1 << (~code & 7));
	B2_unlock_mutex(mouse_lock);

	// Trigger interrupt
	SetInterruptFlag(INTFLAG_ADB);
	TriggerInterrupt();
}

/* #2502: a Restart, or a restored session that had set up ADB, discards the ring
 * (hw_key_reset_queue); owed key-ups go with it, counted as reset_lost_up/owed_reset. */
static void hw_key_drop_owed_on_reset(void)
{
	hw_key_reset_discarded_up += hw_owed.count;
	hw_key_owed_reset += hw_owed.count;
	memset(hw_owed.bits, 0, sizeof hw_owed.bits);
	hw_owed.count = 0;
}

void ADBSetInputPolled(bool polled)
{
	adb_input_polled = polled;
}

/* Keys and buttons that wait stay in their queues here, on and off: this runs when Mac OS has
 * set up ADB (and, if the 60 Hz tick looks in the middle of that, once before, as "off"), so
 * emptying them would lose a Shift that is held for a start without extensions. */
void ADBSetHardwareInputMode(bool enabled)
{
	// NewWorld machine construction runs before InitAll()/ADBInit(). Preserve the
	// requested mode across that ordering; no input producer exists yet, so the
	// pre-init write needs no lock.
	if (!mouse_lock) {
		adb_lat_discard(hw_mouse_dx, hw_mouse_dy, true);
		hw_input_mode = enabled;
		hw_mouse_dx = hw_mouse_dy = 0;
		hw_abs_valid = false;
		hw_guest_valid = false;
		return;
	}
	B2_lock_mutex(mouse_lock);
	adb_lat_discard(hw_mouse_dx, hw_mouse_dy, true);
	hw_input_mode = enabled;
	hw_mouse_dx = hw_mouse_dy = 0;
	hw_abs_valid = false;
	hw_guest_valid = false;
	B2_unlock_mutex(mouse_lock);
}

void ADBSetHardwareInputModeAtPosition(bool enabled, int cursor_x, int cursor_y)
{
	ADBSetHardwareInputMode(enabled);
	if (!enabled)
		return;

	/* Absolute host input encodes a target position as ADB deltas.  The first
	 * event must therefore be measured from the guest's current cursor, not
	 * silently adopted as an arbitrary host-side origin.  Adopting it made the
	 * offset permanent: a first VNC click at (x,y) emitted a button transition
	 * with zero motion and landed wherever Mac OS left the cursor at boot.
	 *
	 * NewWorld supplies RawMouse from its dual-page-aware low-memory reader at
	 * the point the Cuda bridge becomes ready.  Relative mode has no absolute
	 * origin and deliberately retains ADBSetHardwareInputMode's reset state. */
	if (relative_mouse)
		return;

	B2_lock_mutex(mouse_lock);
	hw_abs_x = cursor_x;
	hw_abs_y = cursor_y;
	hw_abs_valid = true;
	hw_guest_x = cursor_x;
	hw_guest_y = cursor_y;
	hw_guest_valid = true;
	B2_unlock_mutex(mouse_lock);
}

/* #430. Record the guest cursor as OBSERVED, and do nothing else.
 *
 * This is deliberately separate from ADBSetHardwareInputGuestPosition below.
 * That function's absolute block is gated on adb.cpp's own `relative_mouse`,
 * which is only ever updated when NO host-mouse backend is bound
 * (HostMouseSetRelMode takes the else branch). With native USB bound it stays
 * false forever, so calling that function from the USB route -- even in
 * captured/relative mode -- runs the absolute closed loop and fabricates
 * hw_mouse_dx = hw_abs_x - cursor_x from a boot-time origin the USB route never
 * updates. That is a manufactured ADB delta, i.e. a forge, and it also poisons
 * the [SATURATION] arrival/backlog counters. Caught in adversarial review
 * 2026-08-01, after the first version of this feature did exactly that.
 *
 * Observation has no such coupling and needs none: nothing here feeds the guest.
 */
static ADBPointerSettleProc adb_pointer_settle_hook = NULL;
void ADBSetPointerSettleHook(ADBPointerSettleProc proc)
{
	adb_pointer_settle_hook = proc;
}

void ADBObserveGuestCursor(int cursor_x, int cursor_y)
{
	if (!mouse_lock)
		return;
	B2_lock_mutex(mouse_lock);
	hw_guest_obs_x = cursor_x;
	hw_guest_obs_y = cursor_y;
	hw_guest_obs_seq++;
	B2_unlock_mutex(mouse_lock);
}

void ADBSetHardwareInputGuestPosition(int cursor_x, int cursor_y)
{
	if (!mouse_lock)
		return;
	B2_lock_mutex(mouse_lock);
	/* Also record the observation (#430). Incremented on EVERY call, not only
	 * when the value changed: keying freshness on movement was a bug (caught in
	 * use 2026-08-01), because a cursor pinned against an edge stops moving --
	 * the one state the consumer most needs to see as live. */
	hw_guest_obs_x = cursor_x;
	hw_guest_obs_y = cursor_y;
	hw_guest_obs_seq++;
	if (hw_input_mode && !relative_mouse && hw_abs_valid &&
	    (!hw_guest_valid || cursor_x != hw_guest_x || cursor_y != hw_guest_y)) {
		hw_guest_x = cursor_x;
		hw_guest_y = cursor_y;
		hw_guest_valid = true;
		hw_mouse_dx = hw_abs_x - cursor_x;
		hw_mouse_dy = hw_abs_y - cursor_y;
		adb_lat_enqueue(hw_mouse_dx, hw_mouse_dy);
	}
	B2_unlock_mutex(mouse_lock);
}

/* #430. Returns false until the guest has been observed at least once (seq 0),
 * so a consumer can tell "no observation yet" from "observed at (0,0)" -- absence
 * of a reading is not a reading of the origin. `seq` lets the caller act only on a
 * FRESH sample; it is transport-independent, since RawMouse is a Mac OS low-memory
 * global read on the ADB mouse Talk regardless of which bus carries host input. */
bool ADBGetGuestCursor(int *cursor_x, int *cursor_y, uint32 *seq)
{
	// Before ADBInit the lock does not exist, and a caller on the video thread
	// can reach this during early startup. Reporting "no observation" is the
	// honest answer then -- the alternative, an unlocked read of state no
	// publisher has written, would hand back a plausible-looking origin.
	if (!mouse_lock)
		return false;
	B2_lock_mutex(mouse_lock);
	const bool ok = hw_guest_obs_seq != 0;
	if (ok) {
		if (cursor_x) *cursor_x = hw_guest_obs_x;
		if (cursor_y) *cursor_y = hw_guest_obs_y;
		if (seq)      *seq      = hw_guest_obs_seq;
	}
	B2_unlock_mutex(mouse_lock);
	return ok;
}

// Called before the restored tick thread starts. A saved hardware bridge
// has already completed both Talk-R3 exchanges. Cold/reset buses still wait
// for real enumeration. No key edges or guest commands are replayed.
void ADBRestoreHardwareInputBridge(uint8 keyboard_addr, uint8 mouse_addr)
{
	if (mouse_lock)
		B2_lock_mutex(mouse_lock);
	key_reg_3[0] = (key_reg_3[0] & 0xf0) | keyboard_addr;
	mouse_reg_3[0] = (mouse_reg_3[0] & 0xf0) | mouse_addr;
	hle_key_r3_seen = hle_mouse_r3_seen = hle_input_bridge_ready = true;
	// Keys that waited are not for the Mac that now goes on. A session saved before Mac OS
	// had set up ADB does not come here: its queue is kept, as in any start.
	adb_mouse_button_queue_reset(&hw_mouse_button_queue);
	hw_key_reset_queue();
	hw_key_drop_owed_on_reset();
	if (mouse_lock)
		B2_unlock_mutex(mouse_lock);
}

bool ADBGetHardwareInputBridge(uint8 *keyboard_addr, uint8 *mouse_addr)
{
	if (!keyboard_addr || !mouse_addr)
		return false;

	if (mouse_lock)
		B2_lock_mutex(mouse_lock);
	*keyboard_addr = key_reg_3[0] & 0x0f;
	*mouse_addr = mouse_reg_3[0] & 0x0f;
	const bool ready = hle_input_bridge_ready;
	if (mouse_lock)
		B2_unlock_mutex(mouse_lock);
	return ready;
}

/* #1151 extensions-off discriminator. NewWorld consumes hardware Talk-R0 while
 * OldWorld uses ADBInterrupt(), so the assertion must sit at their shared semantic
 * boundary instead of only in either transport. */
static void ns_m18_boot_shift_assert(const char *mechanism, uint32 adb_base)
{
	static const int enabled = [] {
		const char *e = getenv("NS_M18_BOOT_SHIFT");
		return e && *e && strcmp(e, "0") != 0;
	}();
	if (!enabled)
		return;

	static bool landed_logged = false;
	const int shift_code = 0x38;			// left Shift (Mac keycode)
	const uint32 km = 0x174 + (shift_code >> 3);
	const uint8 mask = (uint8)(1 << (~shift_code & 7));
	const uint8 before = ReadMacInt8(km);
	WriteMacInt8(km, before | mask);
	const uint8 after = ReadMacInt8(km);
	/* The marker is deliberately after a same-realm read-back. It proves the
	 * low-memory KeyMap bit actually landed after a guest ADB transport was live,
	 * rather than merely proving that an environment variable was parsed. It does
	 * not claim that an as-yet unnamed System instruction sampled the bit. */
	if (!landed_logged) {
		fprintf(stderr,
		        "[BOOT_SHIFT] landed mechanism=%s adb_base=%08x keymap=%03x before=%02x after=%02x mask=%02x readback=%s\n",
		        mechanism, (unsigned)adb_base, (unsigned)km, (unsigned)before,
		        (unsigned)after, (unsigned)mask, (after & mask) ? "PASS" : "FAIL");
		fflush(stderr);
		landed_logged = true;
	}
}

bool ADBHardwareKeyLastDelivery(uint64 *ordinal, uint8 *code, unsigned *trace_seq)
{
	if (!mouse_lock)
		return false;
	B2_lock_mutex(mouse_lock);
	const bool ok = hw_key_last_deliver_ordinal != 0;
	if (ordinal)   *ordinal = hw_key_last_deliver_ordinal;
	if (code)      *code = hw_key_last_deliver_code;
	if (trace_seq) *trace_seq = hw_key_last_deliver_seq;
	B2_unlock_mutex(mouse_lock);
	return ok;
}

/* #2565: edges waiting in the hardware key ring. Read by the bridge's retire gate
 * only to say whether a withheld poll was holding back a real key edge
 * (deferred_pending=); no decision depends on it. */
unsigned ADBHardwareKeyPending(void)
{
	if (!mouse_lock)
		return 0;
	B2_lock_mutex(mouse_lock);
	const unsigned n = hw_key_pending();
	B2_unlock_mutex(mouse_lock);
	return n;
}

int ADBHardwareInputTalk(bool is_mouse, uint8 *reply, int reply_max, int mouse_handler)
{
	if (!mouse_lock || !reply || reply_max < 2)
		return 0;
	ns_m18_boot_shift_assert("TALK-R0", 0);
	/* Handler 4 = Apple EXTENDED mouse: 10-bit signed deltas (+/-511) in 3 data
	 * bytes. Anything else is the classic 7-bit (+/-63) 2-byte report. The handler
	 * is negotiated by the guest via Listen R3 and owned by the machine-layer ADB
	 * stub, so it is passed in rather than read from the HLE's own mouse_reg_3. */
	const bool extended = (mouse_handler == 4);
	const int  limit    = extended ? 511 : 63;
	/* Report the NEGOTIATED handler once, and again whenever it changes. Everything
	 * about over-cap behaviour keys off this: handler 4 carries +/-511 units per axis,
	 * anything else carries +/-63 -- an 8x difference in what one report can deliver.
	 * The stub DEFAULTS to handler 2, and 4 only takes effect if the guest actually
	 * Listen-R3'd for it, so assuming "extended" because the code supports it is a
	 * premise, not a fact. It was assumed for a whole session of analysis here (#416)
	 * with nothing in the log to confirm or deny it, while the guest cursor's largest
	 * observed single update was 48px -- consistent with a 63 ceiling, not a 511 one.
	 * Cheap line; it removes a load-bearing unknown. */
	/* is_mouse ONLY. The keyboard call site passes no handler and takes the default
	 * (1), so logging unconditionally makes the line alternate 1/2 and invent a
	 * "handler keeps flipping" finding that is purely this instrument's own artifact.
	 * Observed and corrected within minutes of adding it -- exactly the class of
	 * mistake this session kept making. */
	if (is_mouse) {
		static int reported_handler = -1;
		if (mouse_handler != reported_handler) {
			reported_handler = mouse_handler;
			fprintf(stderr, "[ADB] mouse handler=%d -> %s report, cap +/-%d units/axis"
			        "%s\n", mouse_handler,
			        extended ? "EXTENDED 3-byte" : "classic 2-byte", limit,
			        extended ? "" : "  (NOT extended: the guest never negotiated "
			                        "handler 4, so capacity is 8x lower than the "
			                        "+/-511 figure #432 assumed)");
		}
	}
	if (extended && reply_max < 3)
		return 0;

	B2_lock_mutex(mouse_lock);
	if (!hw_input_mode) {
		B2_unlock_mutex(mouse_lock);
		return 0;
	}

	if (!is_mouse) {
        if (ns_phase_enabled && ns_phase_talk != UINT64_MAX) ++ns_phase_talk;
		if (hw_key_read_ptr == hw_key_write_ptr) {
			B2_unlock_mutex(mouse_lock);
			return 0;
		}
		uint8 code = hw_key_buffer[hw_key_read_ptr];
		hw_key_read_ptr = (hw_key_read_ptr + 1) % KEY_BUFFER_SIZE;
		hw_key_delivered++;
		hw_key_last_deliver_seq = hw_key_trace("deliver", code, hw_key_pending());
		hw_key_last_deliver_code = code;
		hw_key_last_deliver_ordinal = hw_key_delivered;
		hw_key_flush_owed_locked();	// #2502: the freed slot goes to an owed key-up first
		reply[0] = code;
		reply[1] = (code == 0x7f) ? 0x7f : 0xff;
		B2_unlock_mutex(mouse_lock);
		return 2;
	}

	/* Sample the guest's own cursor BEFORE the no-motion early return, so the trace
	 * has a steady cadence (the autopoll) rather than only firing on polls that
	 * happen to deliver. A step-size distribution sampled only when we deliver would
	 * be blind to exactly the stalls it is meant to detect. */
	curs_trace_sample();

	uint8 previous_buttons = hw_mouse_button_queue.last_reported;
	uint8 report_buttons = previous_buttons;
	const bool button_changed = adb_mouse_button_queue_next(&hw_mouse_button_queue,
		&previous_buttons, &report_buttons);
	if (hw_mouse_dx == 0 && hw_mouse_dy == 0 && !button_changed) {
		B2_unlock_mutex(mouse_lock);
		return 0;
	}

	int dx = hw_mouse_dx;
	int dy = hw_mouse_dy;
	const int backlog_before = abs(hw_mouse_dx) + abs(hw_mouse_dy);
	const bool did_clamp = (dx < -limit || dx > limit || dy < -limit || dy > limit);
	if (dx < -limit) dx = -limit;
	if (dx >  limit) dx =  limit;
	if (dy < -limit) dy = -limit;
	if (dy >  limit) dy =  limit;
	/* #428: one Talk R0 report carries at most +/-63 units per axis (7-bit signed
	 * wire format). What happens to the EXCESS is a fidelity choice:
	 *
	 *   DROP (default, faithful) -- a real ADB mouse reports its accumulated count
	 *     clamped to +/-63 and the surplus is simply gone; the hardware cannot bank
	 *     motion. Fast flicks under-travel, which is what real ADB mice actually did.
	 *
	 *   CARRY (NS_ADB_CARRY_EXCESS=1, pre-#428) -- keep the remainder for the next
	 *     poll. This was our invention, and it MANUFACTURES post-gesture drift: the
	 *     cursor keeps moving after the hand stops, draining a backlog measured at
	 *     2682 units peak (~42 polls, ~470ms at the 90Hz autopoll rate) with 814
	 *     clamped Talks in a single interactive session ([SATURATION] adb-input-report).
	 *
	 * Note this cap is per POLL, so the faster autopoll of MACHINE-LAYER-PLAN 2h
	 * (~91Hz vs 60Hz) already raised the deliverable ceiling by half and made clamping
	 * correspondingly rarer. */
	static int carry_excess = -1;
	if (carry_excess < 0) {
		const char *e = getenv("NS_ADB_CARRY_EXCESS");
		carry_excess = (e && e[0] && e[0] != '0') ? 1 : 0;
		if (carry_excess)
			fprintf(stderr, "[ADB] over-cap motion CARRIED to the next poll "
			                "(pre-#428; expect post-gesture drift)\n");
	}
	/* BOUNDED CARRY (#416, NS_ADB_CARRY_POLLS=N; 0 = off = the DROP above).
	 *
	 * Drop and unbounded carry are the two ends of one axis, and both were measured
	 * to fail in opposite ways:
	 *
	 *   drop   -- fast motion under-travels. MEASURED, live captured session: a hand
	 *             moving a fixed physical distance produced peak arrival 5163 units in
	 *             a single ~11ms poll against the 511 cap (10x), and 120532 units were
	 *             discarded across 240 clamped polls. The user's own report was that
	 *             moving FASTER covered LESS on-screen distance -- the drop, felt.
	 *   carry  -- recovers that distance, but an unbounded backlog drains for as long
	 *             as it takes and the cursor keeps moving after the hand stops (#432
	 *             measured a 2682-unit tail, ~470ms).
	 *
	 * The insight is that drift is a function of TAIL LENGTH, not of carrying itself.
	 * Bounding the retained backlog to N polls' worth bounds the tail to N*~11ms by
	 * construction: at N=3 the surplus is delivered within ~33ms, below the threshold
	 * where a tail reads as the cursor "sailing on", while still recovering several
	 * times the travel that dropping throws away.
	 *
	 * This is a HOST-SIDE input-conditioning choice and touches no emulated device: the
	 * +/-511 report cap, the wire format and the ~90.9Hz autopoll rate are all
	 * untouched (R4/#124). It is bounded compensation for feeding a modern high-cpi
	 * mouse into a bus designed for a 100-200cpi one -- a real ADB mouse could not
	 * physically emit 5163 counts in 11ms, so the surplus is an artifact of OUR input
	 * device, not motion the guest was ever meant to miss. */
	static int carry_polls = -1;
	if (carry_polls < 0) {
		const char *e = getenv("NS_ADB_CARRY_POLLS");
		carry_polls = (e && e[0]) ? atoi(e) : 0;
		if (carry_polls < 0) carry_polls = 0;
		if (carry_polls > 64) carry_polls = 64;   /* ~700ms; past any sane tail */
		if (carry_polls > 0)
			fprintf(stderr, "[ADB] over-cap motion carried, BOUNDED to %d poll%s "
			                "(~%dms tail max, %d units/axis) -- #416\n",
			        carry_polls, carry_polls == 1 ? "" : "s",
			        carry_polls * 11, carry_polls * 511);
	}
	/* MODE MATTERS, and getting this wrong parks the pointer in a corner.
	 *
	 * RELATIVE (grabbed): the accumulated delta IS the motion. A real ADB mouse
	 *   reports its count clamped to the field width and the surplus is gone -- the
	 *   hardware cannot bank motion -- so dropping is faithful, and it is what
	 *   removes post-gesture drift.
	 *
	 * ABSOLUTE (ungrabbed / VNC): ADBMouseMoved() supplies a TARGET POSITION, but
	 *   Mac OS consumes relative ADB deltas and applies its own transform, so the
	 *   guest cursor is NOT a linear integral of the bytes sent (#473). Absolute mode
	 *   is therefore CLOSED-LOOP: zero the accumulator and let RawMouse feedback
	 *   recalculate the remaining error. Do not "carry the remainder" here -- that was
	 *   correct only while the path was assumed open-loop.
	 *
	 *   Independently corroborated from the relative side (#416): the guest consumes a
	 *   stable ~4.24 units per pixel of cursor movement, measured across a 24x range of
	 *   host gain. Both paths are seeing the same guest-side transform. */
	if (!relative_mouse) {
		hw_mouse_dx = 0;
		hw_mouse_dy = 0;
	} else {
		/* RELATIVE: the over-cap decision lives in overcap_policy.h so it can be
		 * unit-tested off target (test_overcap_policy.cpp) -- in particular the drift
		 * contract, that a bounded carry really does drain within its bound. Counting
		 * dropped units is not optional: an uncounted drop is what let a 120532-unit
		 * loss read as `units_discarded=0`. full_carry is now ONLY the
		 * NS_ADB_CARRY_EXCESS escape hatch, because absolute mode no longer routes
		 * through here. */
		const int over = overcap_settle(hw_mouse_dx, hw_mouse_dy, dx, dy, limit,
		                                carry_polls, carry_excess != 0);
		if (over > 0) {
			adb_lat_units_dropped_overcap += (uint64)over;
			adb_lat_dropped_overcap_events++;
		}
	}
	if (did_clamp)
		adb_lat_clamped++;
	/* Ungated [SATURATION] accounting: a clamp means the requested motion could
	 * not fit in this report. Relative mode drops it; absolute mode observes the
	 * guest and recomputes position error on a later poll. */
	adb_sat_clamped_talks += did_clamp ? 1 : 0;
	if (backlog_before > adb_sat_peak_backlog)
		adb_sat_peak_backlog = backlog_before;
	/* RETAINED backlog: what is still queued AFTER this report. This is the drift
	 * metric -- peak_backlog above is measured BEFORE the drain and therefore
	 * conflates "arrived since the last poll" (normal, even for a fast flick) with
	 * "banked from earlier polls" (the drift). Only the retained figure isolates the
	 * second. With NS_ADB_CARRY_EXCESS off it is 0 by construction; a nonzero value
	 * means motion is being deferred and WILL keep the cursor moving after the hand
	 * stops. Reported by [SATURATION]. */
	{
		const int retained = abs(hw_mouse_dx) + abs(hw_mouse_dy);
		if (retained > adb_sat_peak_retained)
			adb_sat_peak_retained = retained;
	}
	/* Mark that motion reached the guest since the last cursor sample, so the trace
	 * can count deliveries that moved the cursor by nothing (see curs_delivered_no_move). */
	if (dx || dy) {
		curs_pending_delivery = true;
		curs_pending_units += abs(dx) + abs(dy);
	}
	adb_lat_drain(ADB_LAT_TALK, abs(dx) + abs(dy), backlog_before,
	              hw_mouse_dx == 0 && hw_mouse_dy == 0);
	/* #681 SAME-PACKET ACCOUNTING. "Buttons work, so the same report's motion half
	 * is discarded" has been asserted since Round 35 and never measured. It is only
	 * a real claim if a SINGLE report carries both -- a button transition in one
	 * report and motion in a different one would be two independent deliveries and
	 * would prove nothing about the motion path. Count the both-in-one case
	 * explicitly, and print inline so an absent line can never be read as a
	 * measured zero (the failure class that cost this investigation five readings). */
	if (button_changed) {
		static uint64 btn_reports = 0, btn_reports_with_motion = 0;
		btn_reports++;
		if (dx || dy)
			btn_reports_with_motion++;
		fprintf(stderr, "[ADB-BTN] report=%llu t=+%.1fs @sample=%llu "
		        "buttons=%02x->%02x dx=%d dy=%d %s (both-in-one=%llu of %llu)\n",
		        (unsigned long long)btn_reports, ns_m18_uptime_s(),
		        ns_m18_cursor_sample_index(),
		        (unsigned)previous_buttons, (unsigned)report_buttons, dx, dy,
		        (dx || dy) ? "CARRIES MOTION TOO" : "button only",
		        (unsigned long long)btn_reports_with_motion,
		        (unsigned long long)btn_reports);
		fflush(stderr);
	}
	/* Encoding matches the HLE ADBInterrupt() path above, so both input routes put
	 * identical bytes on the wire. Buttons are ACTIVE-LOW (bit set = released). */
	reply[0] = (uint8)(dy & 0x7f);
	reply[1] = (uint8)(dx & 0x7f);
	if (extended) {
		/* Third byte carries the high bits: y[9:7] in 0x70, x[9:7] in 0x07,
		 * plus button 3 (active-low) -- 0x88 when released, 0x08 when pressed. */
		reply[2] = (uint8)(((dy >> 3) & 0x70) | ((dx >> 7) & 0x07));
		adb_mouse_button_queue_encode(report_buttons, true, reply);
		B2_unlock_mutex(mouse_lock);
		return 3;
	}
	adb_mouse_button_queue_encode(report_buttons, false, reply);
	B2_unlock_mutex(mouse_lock);
	return 2;
}


/*
 *  ADB interrupt function (executed as part of 60Hz interrupt)
 */

void ADBInterrupt(void)
{
	M68kRegisters r = {};

	// Return if ADB is not initialized
	uint32 adb_base = ReadMacInt32(0xcf8);
	if (!adb_base || adb_base == 0xffffffff)
		return;
	uint32 tmp_data = adb_base + 0x163;	// Temporary storage for faked ADB data

	/* #1151 discriminator (NS_M18_BOOT_SHIFT, default-off, reversible): hold LEFT
	 * SHIFT in the guest low-memory KeyMap ($174) so the loaded System's
	 * extensions-disable check (GetKeys/KeyMap) sees it. This lets us ask the one
	 * open fork behind the VM-on park -- "does an extensions-OFF boot cross while
	 * VM stays ON?" (hwm ~32k => an extension is the lever; ~19k => the VM engine
	 * itself parks) -- WITHOUT the timing-fragile ADB key-transition that the
	 * retired #995 Caps Lock seam was documented not to propagate. We re-assert
	 * the bit every autopoll because the ADB keyboard driver owns/clears the byte;
	 * a Shift that is never physically pressed otherwise stays 0, so forcing it
	 * simply makes Shift read as held for the whole diagnostic boot. $174 uses the
	 * same code>>3 / ~code&7 layout emul_op.cpp already reads back ([KEYPATH]). */
	ns_m18_boot_shift_assert("HLE-ADBInterrupt", adb_base);

	/* Sample the guest cursor on the OldWorld HLE path too (#416). The NewWorld
	 * autopoll is not the only route to the guest, and the interesting question --
	 * why the guest consumes ~4.24 units per pixel, stable across a 24x range of
	 * gain -- needs a SECOND system to compare against. None of our NewWorld media
	 * carries a Mouse control panel (the 9.2.1 CD ships two control panels: AppleTalk
	 * and Startup Disk), but a full Mac OS 8.6 install does, which makes the setting
	 * hypothesis directly testable: change tracking speed, watch px-per-unit move.
	 * Without this call the instrument would silently report zero on that path and
	 * look like a broken trace rather than an unsampled one. */
	curs_trace_sample();

	// Get mouse state
	B2_lock_mutex(mouse_lock);
	int mx = mouse_x;
	int my = mouse_y;
	if (relative_mouse)
		mouse_x = mouse_y = 0;
	B2_unlock_mutex(mouse_lock);

	uint32 key_base = adb_base + 4;
	uint32 mouse_base = adb_base + 16;

	if (relative_mouse) {
        while (mx != 0 || my != 0 || button_read_ptr != button_write_ptr) {
            if (button_read_ptr != button_write_ptr) {
                // Read button event
                uint8 button = button_buffer[button_read_ptr];
                button_read_ptr = (button_read_ptr + 1) % BUTTON_BUFFER_SIZE;
                mouse_button[button & 0x3] = (button & 0x80) ? false : true;
            }
            // I1 fix (2026-07-23): a real ADB mouse only ever reports a SMALL delta per
            // packet (this loop's own re-check condition was clearly meant to drain a
            // large accumulated delta across MULTIPLE bounded packets), but the packing
            // below used the FULL unclamped mx/my and then unconditionally zeroed them --
            // silently wrapping/dropping anything the packed field can't hold instead of
            // looping. A real ADB mouse never produces a delta this large between
            // interrupt services; VNC-synthetic input can (a programmatic teleport-style
            // move, or many small motions this HLE's infrequent interrupt-servicing
            // batches together before ever draining mouse_x/mouse_y -- confirmed live:
            // "[I1-DIAG2] rel-loop mx=600 my=400" from a single mouseMove(600,400), which
            // silently wrapped to garbage in the 7-bit fields, so clicks never landed
            // where the guest was told to look, even though the C++ side (mouse_x/
            // mouse_y, this loop's mx/my) held the value correctly the whole time).
            // Clamp to what THIS packet's field width can carry, decrement (not zero) by
            // what was actually sent, and let the while-loop's own condition iterate
            // again for the remainder -- draining any size of delta in bounded steps
            // within this one ADBInterrupt() call.
            const int limit = (mouse_reg_3[1] == 4) ? 511 : 63;   // extended: 10-bit signed; simple: 7-bit signed
            int send_mx = mx > limit ? limit : (mx < -limit - 1 ? -limit - 1 : mx);
            int send_my = my > limit ? limit : (my < -limit - 1 ? -limit - 1 : my);
            // Call mouse ADB handler
            if (mouse_reg_3[1] == 4) {
                // Extended mouse protocol
                WriteMacInt8(tmp_data, 3);
                WriteMacInt8(tmp_data + 1, (send_my & 0x7f) | (mouse_button[0] ? 0 : 0x80));
                WriteMacInt8(tmp_data + 2, (send_mx & 0x7f) | (mouse_button[1] ? 0 : 0x80));
                WriteMacInt8(tmp_data + 3, ((send_my >> 3) & 0x70) | ((send_mx >> 7) & 0x07) | (mouse_button[2] ? 0x08 : 0x88));
            } else {
                // 100/200 dpi mode
                WriteMacInt8(tmp_data, 2);
                WriteMacInt8(tmp_data + 1, (send_my & 0x7f) | (mouse_button[0] ? 0 : 0x80));
                WriteMacInt8(tmp_data + 2, (send_mx & 0x7f) | (mouse_button[1] ? 0 : 0x80));
            }
            r.a[0] = tmp_data;
            r.a[1] = ReadMacInt32(mouse_base);
            r.a[2] = ReadMacInt32(mouse_base + 4);
            r.a[3] = adb_base;
            r.d[0] = (mouse_reg_3[0] << 4) | 0x0c;    // Talk 0
            Execute68k(r.a[1], &r);

            old_mouse_button[0] = mouse_button[0];
            old_mouse_button[1] = mouse_button[1];
            old_mouse_button[2] = mouse_button[2];
            mx -= send_mx;
            my -= send_my;
            /* Mark the delivery on this path too, so px-per-unit is comparable
             * between the two ROM worlds rather than silently zero on OldWorld. */
            if (send_mx || send_my) {
                curs_pending_delivery = true;
                curs_pending_units += abs(send_mx) + abs(send_my);
            }
            adb_lat_drain(ADB_LAT_HLE, abs(send_mx) + abs(send_my),
                          abs(mx) + abs(send_mx) + abs(my) + abs(send_my),
                          mx == 0 && my == 0);
        }

	} else {

		// Update mouse position (absolute)
		/* #681 COVERAGE FIX. adb_lat_drain(ADB_LAT_HLE) is called ONLY in the
		 * relative branch above, so this branch -- the one that injects motion
		 * by calling the guest's OWN CursorDeviceDispatch MoveTo through
		 * Execute68k -- was entirely uncounted. "HLE drains=0" was therefore
		 * marker-absent, NOT a measured zero, and it was used to conclude that
		 * the ATI-off positive control is not circular. That conclusion needed
		 * this counter to be sound: if OUR injection is what stages MTemp on the
		 * control, then the control is our own writer travelling through guest
		 * CDM code, and "the guest consumes Talk motion" was never shown.
		 *
		 * Counts entries and actual dispatches separately so "the branch ran but
		 * the position was unchanged" cannot masquerade as "we injected nothing". */
		/* ⚠ Registered on FIRST ENTRY and reported only at exit would repeat the
		 * very mistake this counter exists to fix: no [ADB-ABS] line would then
		 * mean EITHER "the branch never ran" OR "the handler never fired", and
		 * the [DUMP-DONE] hook _exit(0)s past atexit handlers on this path. So
		 * print INLINE on a slow cadence too -- an absent line must not be
		 * readable as a measured zero. */
		static uint64 abs_entries = 0, abs_dispatch = 0;
		bool moved_this_call = false;
		abs_entries++;
		if ((abs_entries % 500u) == 1u)
			fprintf(stderr, "[ADB-ABS] absolute-branch entries=%llu dispatches=%llu\n",
			        (unsigned long long)abs_entries, (unsigned long long)abs_dispatch);
		if (mx != old_mouse_x || my != old_mouse_y) {
			abs_dispatch++;
			moved_this_call = true;
#ifdef POWERPC_ROM
			static const uint8 proc_template[] = {
				0x2f, 0x08,		// move.l a0,-(sp)
				0x2f, 0x00,		// move.l d0,-(sp)
				0x2f, 0x01,		// move.l d1,-(sp)
				0x70, 0x01,		// moveq #1,d0 (MoveTo)
				0xaa, 0xdb,		// CursorDeviceDispatch
				M68K_RTS >> 8, M68K_RTS & 0xff
			};
			BUILD_SHEEPSHAVER_PROCEDURE(proc);
			r.a[0] = ReadMacInt32(mouse_base + 4);
			r.d[0] = mx;
			r.d[1] = my;
			Execute68k(proc, &r);
#else
			WriteMacInt16(0x82a, mx);
			WriteMacInt16(0x828, my);
			WriteMacInt16(0x82e, mx);
			WriteMacInt16(0x82c, my);
			WriteMacInt8(0x8ce, ReadMacInt8(0x8cf));	// CrsrCouple -> CrsrNew
#endif
			// I2 fix: mirror the SAME five low-mem cursor fields into the EMU view.
			// On the HEAVY path (ns_m18_natmem_emu_base != 0) the write above -- whether
			// via CursorDeviceDispatch's 68k code or the plain WriteMacInt16 fallback --
			// only ever reaches the PLAIN NATMEM view; the DR/QuickDraw on this path reads
			// low memory through the separate EMU-base page, so the guest never saw it.
			// Gated by NS_M18_ADB_EMU_LOWMEM for the A/B (also naturally a no-op off-HEAVY
			// since ns_m18_emu_write16/8 check ns_m18_natmem_emu_base themselves).
			if (ns_m18_adb_emu_lowmem_on()) {
				const uint8 crsr_couple = ReadMacInt8(0x8cf);
				ns_m18_emu_write16(0x82a, (uint16)mx);
				ns_m18_emu_write16(0x828, (uint16)my);
				ns_m18_emu_write16(0x82e, (uint16)mx);
				ns_m18_emu_write16(0x82c, (uint16)my);
				ns_m18_emu_write8(0x8ce, crsr_couple);		// CrsrCouple -> CrsrNew

				// I2 falsifier (rate-limited): confirm the split before/after the mirror.
				// Expect PLAIN=updated (matches mx/my) / EMU=was-frozen-until-this-write.
				static int falsifier_hits = 0;
				if (falsifier_hits < 5) {
					falsifier_hits++;
					uint16 plain828 = ReadMacInt16(0x828);
					uint16 emu828 = ns_m18_natmem_emu_base
					    ? __builtin_bswap16(*(volatile uint16 *)(ns_m18_natmem_emu_base + 0x828))
					    : 0xffff;
					fprintf(stderr, "[I2-FALSIFIER] mx=%d my=%d plain[0x828]=0x%04x emu[0x828]=0x%04x emu_base=%s\n",
					        mx, my, plain828, emu828, ns_m18_natmem_emu_base ? "set" : "ZERO");
				}
			}
			old_mouse_x = mx;
			old_mouse_y = my;
		}

        /* #2851: a move and a press drained in this same call would otherwise
         * stamp the press with the PREVIOUS point -- MoveTo only updates the
         * Cursor Device Manager's record, and Mouse ($0830), which mouseDown's
         * `where` comes from, moves when the cursor task next runs. Measured on
         * New Classic 2026-11-08: 6 of 9 VNC menu clicks opened nothing because
         * the press was reported at the earlier (560,440) point. The registered
         * hook runs the cursor task now. No hook (every lane except New Classic):
         * unchanged behaviour. */
        if (moved_this_call && adb_pointer_settle_hook && button_read_ptr != button_write_ptr)
            adb_pointer_settle_hook();

        // O2S: Process accumulated button events
        while (button_read_ptr != button_write_ptr) {
            // Read button event
            uint8 button = button_buffer[button_read_ptr];
            button_read_ptr = (button_read_ptr + 1) % BUTTON_BUFFER_SIZE;
            mouse_button[button & 0x3] = (button & 0x80) ? false : true;

            if (mouse_button[0] != old_mouse_button[0] || mouse_button[1] != old_mouse_button[1] || mouse_button[2] != old_mouse_button[2]) {
                uint32 mouse_base = adb_base + 16;

                // Call mouse ADB handler
                if (mouse_reg_3[1] == 4) {
                    // Extended mouse protocol
                    WriteMacInt8(tmp_data, 3);
                    WriteMacInt8(tmp_data + 1, mouse_button[0] ? 0 : 0x80);
                    WriteMacInt8(tmp_data + 2, mouse_button[1] ? 0 : 0x80);
                    WriteMacInt8(tmp_data + 3, mouse_button[2] ? 0x08 : 0x88);
                } else {
                    // 100/200 dpi mode
                    WriteMacInt8(tmp_data, 2);
                    WriteMacInt8(tmp_data + 1, mouse_button[0] ? 0 : 0x80);
                    WriteMacInt8(tmp_data + 2, mouse_button[1] ? 0 : 0x80);
                }
                r.a[0] = tmp_data;
                r.a[1] = ReadMacInt32(mouse_base);
                r.a[2] = ReadMacInt32(mouse_base + 4);
                r.a[3] = adb_base;
                r.d[0] = (mouse_reg_3[0] << 4) | 0x0c;    // Talk 0
                Execute68k(r.a[1], &r);

                old_mouse_button[0] = mouse_button[0];
                old_mouse_button[1] = mouse_button[1];
                old_mouse_button[2] = mouse_button[2];
            }
        }

	}

	// Process accumulated keyboard events. Pop under mouse_lock (#2502) so the slot byte
	// and the index are read as one consistent pair; release it before Execute68k, which
	// runs guest code and must not hold a lock the input thread needs.
	for (;;) {

		// Read keyboard event
		uint8 mac_code;
		B2_lock_mutex(mouse_lock);
		const bool have_key = adb_hle_key_ring_pop(&hle_keys, &mac_code);
		adb_hle_key_ring_refill(&hle_keys, &hle_owed);	// #2502: owed key-ups next
		B2_unlock_mutex(mouse_lock);
		if (!have_key)
			break;

		// Call keyboard ADB handler
		WriteMacInt8(tmp_data, 2);
		WriteMacInt8(tmp_data + 1, mac_code);
		WriteMacInt8(tmp_data + 2, mac_code == 0x7f ? 0x7f : 0xff);	// Power key is special
		r.a[0] = tmp_data;
		r.a[1] = ReadMacInt32(key_base);
		r.a[2] = ReadMacInt32(key_base + 4);
		r.a[3] = adb_base;
		r.d[0] = (key_reg_3[0] << 4) | 0x0c;	// Talk 0
		Execute68k(r.a[1], &r);
	}

	// Clear temporary data
	WriteMacInt32(tmp_data, 0);
	WriteMacInt32(tmp_data + 4, 0);
}
