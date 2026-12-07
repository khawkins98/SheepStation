#include "sysdeps.h"
#include <atomic>
#include <mutex>
#include <string>
#include "cpu_emulation.h"
#include "ui_introspect.h"        // guest_ptr_ok, guest_range_ok
#include "ui_introspect_text.h"   // macroman_to_utf8
#include "disk_repair_text.h"     // repair_alert_is_confirmable
#include "disk_repair.h"
#include <cstdlib>       // getenv
#include <cstring>       // strcmp
#include <cstdio>        // fprintf
#include <ctime>         // clock_gettime, diagnostic host-time boundary
#include "prefs.h"       // PrefsFindBool
#include "adb.h"         // ADBKeyDown / ADBKeyUp

extern "C" int ns_request_jit_profile_phase(int action, uint64 *epoch);

enum { REPAIR_PHASE_START = 1, REPAIR_PHASE_STOP = 2 };
static std::atomic<int> s_repair_phase_state{0};
static std::mutex s_repair_phase_mutex;
static uint32 s_observed_repair_window = 0; // tick-thread owned; reset at boot generation

static bool repair_phase_ledger_enabled(void)
{
	static const bool on = []{
		const char *e = getenv("NS_REPAIR_PHASE_LEDGER");
		return e && *e && strcmp(e, "0") != 0;
	}();
	return on;
}

// WindowRecord / DialogRecord offsets, same as emul_op.cpp's shutdown gate and ui_introspect.cpp.
enum {
	kWindowList  = 0x09D6,
	kWindowKind  = 0x6C,   // WindowRecord.windowKind (int16); 2 == dialog
	kWindowVis   = 0x6E,   // WindowRecord.visible (byte)
	kWindowNext  = 0x90,   // WindowRecord.nextWindow (WindowPeek)
	kDlgItems    = 0x9C,   // DialogRecord.items (Handle to DITL)
	kDlgDefItem  = 0xA8,   // DialogRecord.aDefItem (int16)
	kTicks       = 0x016A  // low-mem Ticks: uint32, 60 Hz since boot. Same fixed low-mem global
	                       // read unguarded elsewhere (emul_op.cpp, ether.cpp, sheepshaver_glue.cpp);
	                       // used here ONLY as a #848 debug positive control.
};

// #843: the WindowList head can be a hidden-but-linked window, so the alert we want may sit
// BEHIND it. ui_introspect.cpp learned this already ("front_index = first VISIBLE window").
// Walk to the first visible window instead of judging the head alone.
//
// The walk is BOUNDED. This runs on the tick thread on every boot, so a corrupt or circular
// window list must not be able to spin it. Every link is bounds-checked before dereference and
// we give up after a small number of hops -- a real front-of-list run of hidden windows is
// short, and failing closed here costs only a missed confirmation, never a hang.
#define REPAIR_MAX_WINDOW_HOPS 8

/* #2847 B-prime E1d: every guest read below goes through these.  With NS_M18_XLATE armed the
 * Mac's heap is not at its flat address, so a flat ReadMacInt walk of WindowList reads the
 * wrong frames and the detector never sees the completed Disk First Aid alert (every E1-E1c
 * T run sat on [Done]; ppc-execute.cpp ns_xlate_host_thread_pa says why and its limits).
 * Unarmed (Routed Memory) the helper answers 0 and each read is the same logical
 * ReadMacInt8 as before.  A byte the map cannot resolve reads as 0, which every caller
 * already treats as "not a dialog".  Weak so the host-only unit test links without it. */
extern "C" int ns_xlate_host_thread_pa(uint32_t ea, uint32_t *pa) __attribute__((weak));
static uint8 rp_u8(uint32 a)
{
// Native PPC has no XLATE/physical VM accessor; keep its ordinary memory path.
#if EMULATED_PPC
	if (ns_xlate_host_thread_pa) {
		uint32_t pa = 0;
		const int r = ns_xlate_host_thread_pa(a, &pa);
		if (r < 0) return 0;
		/* The resolver already returned a physical frame. ReadMacInt8 would
		 * interpret it as logical again (including S1's +0x4000 low alias), so
		 * the detector would inspect a different window than the Mac displays.
		 * Only the resolved branch bypasses translation; low globals and the
		 * unarmed path must retain their ordinary logical-memory reader. */
		if (r > 0) return vm_phys_read_memory_1(pa);
	}
#endif
	return ReadMacInt8(a);
}
static uint16 rp_u16(uint32 a) { return (uint16)((rp_u8(a) << 8) | rp_u8(a + 1)); }
static uint32 rp_u32(uint32 a) { return ((uint32)rp_u16(a) << 16) | rp_u16(a + 2); }

static std::string lowercase(const std::string &in)
{
	std::string out(in);
	for (char &c : out)
		if (c >= 'A' && c <= 'Z') c += 32;
	return out;
}

// Join every text item in the dialog's DITL into one lowercased string. Mirrors the walk in
// ui_introspect.cpp::serialize_dialog_items, minus the rects/controls we do not need here.
static std::string joined_ditl_text(uint32 win)
{
	std::string joined;
	uint32 ditlH = rp_u32(win + kDlgItems);
	if (!ditlH || !guest_ptr_ok(ditlH)) return joined;
	uint32 ditl = rp_u32(ditlH);
	if (!ditl || !guest_ptr_ok(ditl)) return joined;
	int count = (int16)rp_u16(ditl) + 1;        // stored as N-1
	if (count < 0 || count > 255) return joined;
	uint32 p = ditl + 2;
	for (int i = 0; i < count; i++) {
		if (p > 0xffffffffu - 14u || !guest_ptr_ok(p) || !guest_ptr_ok(p + 14)) break;
		uint8 typeByte = rp_u8((p) + (12));
		int type = typeByte & 0x7F;
		uint8 dlen = rp_u8((p) + (13));
		bool isTextItem = (type == 4 || type == 5 || type == 6 || type == 8 || type == 16);
		if (isTextItem && p <= 0xffffffffu - 14u - dlen && guest_range_ok(p + 14 + dlen)) {
			const uint32 d = p + 14;
			std::string raw;
			for (int k = 0; k < dlen; k++) {
				uint8 c = rp_u8(d + k);
				if (c < 32) { raw.clear(); break; }
				raw.push_back((char)c);
			}
			joined += macroman_to_utf8(raw);
			joined += "  ";
		}
		const uint32 adv = 14u + dlen + (dlen & 1);      // items are word-aligned
		if (p > 0xffffffffu - adv) break;
		p += adv;
	}
	return lowercase(joined);
}

// #848: the DITL item's inline text is the AUTHORED resource string and never changes at
// runtime (SetDialogItemText/ParamText write live text into the item's Handle, not the
// inline DITL bytes; SetCTitle writes a button's live title into its ControlRecord). So a
// completion signal cannot be read from joined_ditl_text() -- it must come from the default
// button's LIVE title. This mirrors ui_introspect.cpp::serialize_dialog_items' control-title
// read exactly: item's leading 4 bytes = ControlHandle -> deref -> ControlRecord;
// contrlTitle is a Str255 at cr+0x28 (length byte) / cr+0x29 (chars). Every deref is
// bounds-guarded the same way, and a control byte inside the title is rejected as a junk read
// (same guard ui_introspect.cpp uses).
static std::string default_button_title(uint32 win, int defItem)
{
	if (defItem <= 0) return std::string();
	uint32 ditlH = rp_u32(win + kDlgItems);
	if (!ditlH || !guest_ptr_ok(ditlH)) return std::string();
	uint32 ditl = rp_u32(ditlH);
	if (!ditl || !guest_ptr_ok(ditl)) return std::string();
	int count = (int16)rp_u16(ditl) + 1;        // stored as N-1
	if (count < 0 || count > 255) return std::string();
	uint32 p = ditl + 2;
	for (int i = 1; i <= count; i++) {
		if (p > 0xffffffffu - 14u || !guest_ptr_ok(p) || !guest_ptr_ok(p + 14)) break;
		uint8 typeByte = rp_u8((p) + (12));
		int type = typeByte & 0x7F;
		uint8 dlen = rp_u8((p) + (13));
		if (i == defItem) {
			bool isCtrl = (type == 4 || type == 5 || type == 6 || type == 7);
			if (!isCtrl) return std::string();
			uint32 ch = rp_u32(p);              // item's leading 4 bytes: ControlHandle
			if (!ch || !guest_ptr_ok(ch)) return std::string();
			uint32 cr = rp_u32(ch);              // -> ControlRecord
			if (!cr || cr > 0xffffffffu - 0x2Au || !guest_ptr_ok(cr) || !guest_ptr_ok(cr + 0x2A)) return std::string();
			uint8 len = rp_u8((cr) + (0x28));         // contrlTitle length byte
			if (len == 0 || len > 255 || cr > 0xffffffffu - 0x29u - len || !guest_range_ok(cr + 0x29 + len)) return std::string();
			const uint32 tp = cr + 0x29;
			std::string raw;
			for (int k = 0; k < (int)len; k++) {
				uint8 c = rp_u8(tp + k);
				if (c < 32) return std::string();       // control byte = junk read
				raw.push_back((char)c);
			}
			return macroman_to_utf8(raw);
		}
		const uint32 adv = 14u + dlen + (dlen & 1);      // items are word-aligned
		if (p > 0xffffffffu - adv) break;
		p += adv;
	}
	return std::string();
}

// env NS_REPAIR_DEBUG: when the detector never matches, the log was silent on WHY. This
// answers that directly: what disk_repair_find_confirmable_dialog() actually saw and where
// it bailed out. Default off, resolved once (mirrors disk_repair_enabled() below).
static bool repair_debug_enabled(void)
{
	static const bool on = []{
		const char *e = getenv("NS_REPAIR_DEBUG");
		return e && *e && strcmp(e, "0") != 0;
	}();
	return on;
}

enum {
	DBG_NO_FRONT_WINDOW = 1,
	DBG_RANGE_GUARD,
	DBG_NOT_DIALOG,
	DBG_NOT_VISIBLE,
	DBG_NO_DITL,
	DBG_NO_DEFAULT_ITEM,
	DBG_PREDICATE_DECLINED
};

static uint64 repair_host_now_ns(void)
{
	struct timespec now = {};
	if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
		return 0;
	return (uint64)now.tv_sec * 1000000000ULL + (uint64)now.tv_nsec;
}

static void repair_phase_start_if_identity(const std::string &text)
{
	if (!repair_phase_ledger_enabled() || !repair_alert_has_identity(text))
		return;
	std::lock_guard<std::mutex> phase_guard(s_repair_phase_mutex);
	int expected = 0;
	if (!s_repair_phase_state.compare_exchange_strong(expected, 1,
			std::memory_order_acq_rel))
		return;
	uint64 epoch = 0;
	if (!ns_request_jit_profile_phase(REPAIR_PHASE_START, &epoch)) {
		s_repair_phase_state.store(-1, std::memory_order_release);
		fprintf(stderr, "[REPAIR-PHASE] FAIL start request rejected\n");
	} else {
		fprintf(stderr, "[REPAIR-PHASE] start host_ns=%llu epoch=%llu boundary=identity\n",
		        (unsigned long long)repair_host_now_ns(), (unsigned long long)epoch);
	}
	fflush(stderr);
}

void disk_repair_phase_finish_at_finder(uint32 ticks)
{
	std::lock_guard<std::mutex> phase_guard(s_repair_phase_mutex);
	int expected = 1;
	if (!s_repair_phase_state.compare_exchange_strong(expected, 2,
			std::memory_order_acq_rel))
		return;
	uint64 epoch = 0;
	if (!ns_request_jit_profile_phase(REPAIR_PHASE_STOP, &epoch)) {
		s_repair_phase_state.store(-1, std::memory_order_release);
		fprintf(stderr, "[REPAIR-PHASE] FAIL stop request rejected ticks=%u\n", ticks);
	} else {
		fprintf(stderr,
		        "[REPAIR-PHASE] stop host_ns=%llu epoch=%llu boundary=settled-finder ticks=%u\n",
		        (unsigned long long)repair_host_now_ns(), (unsigned long long)epoch, ticks);
	}
	fflush(stderr);
}

// #848: field VALUES read at the point the caller already proved safe to read them (everything
// up to and including fw+0xAA once guest_range_ok(fw+0xAA) passed), so a reader can see what the
// window actually looked like instead of only which check failed. `valid` is false when the guard
// that would make these reads safe has not (yet) passed for this fw -- print placeholders, never
// fabricate a number.
struct RepairDbgFields {
	bool   valid;
	int16  kind;
	uint8  vis;
	uint32 items;
	int16  def;
};

// Rate-limited: logs on a CHANGE in outcome (different reason, different front-window pointer, or
// for the predicate-declined case, different observed text) -- same dedup key as before this
// change, so an unrelated field flickering does not spam the log. On top of that, a heartbeat
// re-emits the CURRENT (unchanged) observation at most once per ~10s of wall polls, so a reader
// can tell a state PERSISTED (and for how long) instead of the old behaviour where it silently
// vanished after one line.
static void repair_debug_log(int reason, uint32 raw_head, uint32 fw, int hops,
                              const RepairDbgFields &f, bool ticks_valid, uint32 ticks,
                              const std::string &text, const std::string &btn)
{
	static bool        s_have_last     = false;
	static int         s_last_reason   = 0;
	static uint32       s_last_fw       = 0;
	static std::string s_last_text;
	static std::string s_last_btn;
	static long         s_polls_since_log = 0;

	// ~10s of wall polls at disk_repair_service()'s ~4 Hz poll rate.
	const long kHeartbeatPolls = 40;

	const bool text_changed = (reason == DBG_PREDICATE_DECLINED) && (text != s_last_text);
	const bool btn_changed = (reason == DBG_PREDICATE_DECLINED) && (btn != s_last_btn);
	const bool changed = !s_have_last || reason != s_last_reason || fw != s_last_fw
	                      || text_changed || btn_changed;

	s_polls_since_log++;
	const bool heartbeat = !changed && s_have_last && s_polls_since_log >= kHeartbeatPolls;

	if (!changed && !heartbeat)
		return;

	s_have_last   = true;
	s_last_reason = reason;
	s_last_fw     = fw;
	s_last_text   = (reason == DBG_PREDICATE_DECLINED) ? text : std::string();
	s_last_btn    = (reason == DBG_PREDICATE_DECLINED) ? btn  : std::string();
	s_polls_since_log = 0;

	const char *why = "?";
	switch (reason) {
	case DBG_NO_FRONT_WINDOW:    why = "no front window / guest_ptr_ok(fw) failed"; break;
	case DBG_RANGE_GUARD:        why = "extent guard guest_range_ok(fw+0xAA) failed"; break;
	case DBG_NOT_DIALOG:         why = "windowKind != 2 (not a dialog record)"; break;
	case DBG_NOT_VISIBLE:        why = "not visible"; break;
	case DBG_NO_DITL:            why = "no DITL items handle"; break;
	case DBG_NO_DEFAULT_ITEM:    why = "default item <= 0"; break;
	case DBG_PREDICATE_DECLINED: why = "text walked but predicate declined"; break;
	}

	char fields[96];
	if (f.valid)
		snprintf(fields, sizeof(fields), "kind=%d vis=%u items=%08x def=%d",
		         (int)f.kind, (unsigned)f.vis, (unsigned)f.items, (int)f.def);
	else
		snprintf(fields, sizeof(fields), "kind=? vis=? items=? def=?");

	char ticks_buf[24];
	if (ticks_valid)
		snprintf(ticks_buf, sizeof(ticks_buf), "%u", (unsigned)ticks);
	else
		snprintf(ticks_buf, sizeof(ticks_buf), "?");

	const char *hb = heartbeat ? " heartbeat" : "";
	const uint64 host_ns = repair_host_now_ns();

	if (reason == DBG_PREDICATE_DECLINED) {
		std::string snippet = text.substr(0, 1200);
		fprintf(stderr,
		        "[REPAIR-DBG]%s host_ns=%llu head=%08x fw=%08x hops=%d %s ticks=%s %s btn=\"%s\" text=\"%s\"\n",
		        hb, (unsigned long long)host_ns, (unsigned)raw_head, (unsigned)fw, hops, fields, ticks_buf, why,
		        btn.c_str(), snippet.c_str());
	} else {
		fprintf(stderr, "[REPAIR-DBG]%s host_ns=%llu head=%08x fw=%08x hops=%d %s ticks=%s %s\n",
		        hb, (unsigned long long)host_ns, (unsigned)raw_head, (unsigned)fw, hops, fields, ticks_buf, why);
	}
	fflush(stderr);
}

static uint32 disk_repair_find_confirmable_dialog_impl(bool allow_phase_start)
{
	const bool dbg = repair_debug_enabled();
	const uint32 raw_head = rp_u32(kWindowList);
	uint32 fw = raw_head;

	// #848: same low-mem global read the rest of the file already trusts unguarded (kWindowList
	// itself, above); read here only for the debug positive control, never used by detection.
	const bool ticks_valid = !dbg ? false : guest_ptr_ok(kTicks);
	const uint32 ticks = ticks_valid ? rp_u32(kTicks) : 0;

	// #843: skip hidden-but-linked windows to reach the first VISIBLE one. Bounded and
	// bounds-guarded at every hop; a corrupt or circular list exits via the hop cap.
	int hops = 0;
	while (fw && fw <= 0xffffffffu - 0xAAu && guest_ptr_ok(fw) && guest_range_ok(fw + 0xAA)
	       && rp_u8(fw + kWindowVis) == 0
	       && ++hops <= REPAIR_MAX_WINDOW_HOPS)
		fw = rp_u32(fw + kWindowNext);

	if (!fw || !guest_ptr_ok(fw)) {
		if (dbg) repair_debug_log(DBG_NO_FRONT_WINDOW, raw_head, fw, hops,
		                           RepairDbgFields{false, 0, 0, 0, 0}, ticks_valid, ticks,
		                           std::string(), std::string());
		return 0;
	}
	// The reads below reach fw+0xA8. guest_ptr_ok validates only the byte AT fw, so a wild
	// WindowList landing near the top of RAM would still dereference past the mapping.
	// ui_introspect.cpp guards the same case before touching any WindowRecord field.
	if (fw > 0xffffffffu - 0xAAu || !guest_range_ok(fw + 0xAA)) {
		if (dbg) repair_debug_log(DBG_RANGE_GUARD, raw_head, fw, hops,
		                           RepairDbgFields{false, 0, 0, 0, 0}, ticks_valid, ticks,
		                           std::string(), std::string());
		return 0;
	}
	// From here on, guest_range_ok(fw + 0xAA) has proven every field below (up to and including
	// fw+0xAA) safe to read; this is the same extent every subsequent branch already dereferences
	// via ReadMacInt*, so reading them again purely for the log adds no new unguarded access.
	// Only done when dbg is on -- these reads exist for the log, not detection.
	const RepairDbgFields fields = !dbg ? RepairDbgFields{false, 0, 0, 0, 0} : RepairDbgFields{
		true,
		(int16)rp_u16(fw + kWindowKind),
		(uint8)rp_u8(fw + kWindowVis),
		rp_u32(fw + kDlgItems),
		(int16)rp_u16(fw + kDlgDefItem),
	};
	// Still hidden means we ran out of hops rather than finding a visible window.
	if (rp_u8(fw + kWindowVis) == 0) {
		if (dbg) repair_debug_log(DBG_NOT_VISIBLE, raw_head, fw, hops, fields, ticks_valid,
		                           ticks, std::string(), std::string());
		return 0;
	}
	// Same actionable-modal gate the shutdown machine uses: kind is set BEFORE the Window
	// Manager makes the window visible and before the DITL/control list is built, so requiring
	// the visible bit plus a real DITL plus a default item keeps us off half-constructed state.
	if ((int16)rp_u16(fw + kWindowKind) != 2) {
		if (dbg) repair_debug_log(DBG_NOT_DIALOG, raw_head, fw, hops, fields, ticks_valid,
		                           ticks, std::string(), std::string());
		return 0;
	}
	if (rp_u32(fw + kDlgItems) == 0) {
		if (dbg) repair_debug_log(DBG_NO_DITL, raw_head, fw, hops, fields, ticks_valid, ticks,
		                           std::string(), std::string());
		return 0;
	}
	if ((int16)rp_u16(fw + kDlgDefItem) <= 0) {
		if (dbg) repair_debug_log(DBG_NO_DEFAULT_ITEM, raw_head, fw, hops, fields, ticks_valid,
		                           ticks, std::string(), std::string());
		return 0;
	}
	std::string text = joined_ditl_text(fw);
	std::string btn = default_button_title(fw, (int16)rp_u16(fw + kDlgDefItem));
	/* A completion-only receipt cannot distinguish a dormant detector from a
	 * repair still running. Log identity once per dialog lifetime, including
	 * its live button, without logging every tick or authoring any input. */
	if (repair_alert_has_identity(text) && s_observed_repair_window != fw) {
		s_observed_repair_window = fw;
		fprintf(stderr, "[REPAIR] observed fw=%08x button=\"%s\" confirmable=%d\n",
		        fw, btn.c_str(), repair_alert_is_confirmable(text, btn) ? 1 : 0);
	}
	/* Attribution starts on identity, not completion. Routine Mac OS 8.6 checks
	 * close themselves and never expose a Done button, so a confirmable-only
	 * boundary would systematically omit the canonical repair workload. */
	if (allow_phase_start)
		repair_phase_start_if_identity(text);
	// Accept the disk-repair completion alert (default-on path) OR, when separately gated,
	// the #1151 "extensions disabled" VM alert. Either one is dismissed with the same Return.
	bool confirmable = repair_alert_is_confirmable(text, btn);
	if (!confirmable && disk_repair_ext_ok_enabled() && ext_disabled_alert_is_confirmable(text, btn)) {
		confirmable = true;
		fprintf(stderr, "[REPAIR] ext-disabled VM alert matched fw=%08x (auto-OK)\n", (unsigned)fw);
		fflush(stderr);
	}
	if (!confirmable) {
		if (dbg) repair_debug_log(DBG_PREDICATE_DECLINED, raw_head, fw, hops, fields,
		                           ticks_valid, ticks, text, btn);
		return 0;
	}
	return fw;
}

uint32 disk_repair_find_confirmable_dialog(void)
{
	// Preserve phase attribution for the public detector's existing callers.
	return disk_repair_find_confirmable_dialog_impl(true);
}

extern bool e2e_shutdown_idle(void);

// env NS_AUTO_CONFIRM_REPAIR overrides the `autorepair` pref. Default on: the feature only ever
// confirms an alert that already says the repair succeeded, so it discards nothing a user
// would want to read. Resolved once — the gate cannot change mid-boot.
bool disk_repair_enabled(void)
{
	static const bool on = []{
		const char *e = getenv("NS_AUTO_CONFIRM_REPAIR");
		if (e && *e) return strcmp(e, "0") != 0;
		return PrefsFindBool("autorepair");
	}();
	return on;
}

// #1151 diagnostic reuse: auto-confirm the "not enough Virtual Memory -> extensions disabled"
// startup alert with Return, so a headless boot proceeds past the modal to the real
// post-dialog wall instead of polling ModalDialog forever. Env-gated, DEFAULT-OFF (unlike
// disk_repair_enabled, which is default-on): silently dismissing a real user's VM warning is
// not something we ever want to do by default. Resolved once -- the gate cannot change mid-boot.
bool disk_repair_ext_ok_enabled(void)
{
	static const bool on = []{
		const char *e = getenv("NS_M18_AUTO_OK_EXT_DIALOG");
		return e && *e && strcmp(e, "0") != 0;
	}();
	return on;
}

enum { RS_ARMED, RS_SETTLING, RS_CONFIRMING, RS_DONE };

static int    s_state    = RS_ARMED;
static uint32 s_window   = 0;
static int    s_settle   = 0;
static int    s_attempts = 0;

// #842: disk_repair_reset() is called from the EMULATION thread (ns_reset_boot_observers) while
// disk_repair_service() runs on the TICK thread. Writing the state variables from both would let
// an in-flight poll complete AFTER the reset and store RS_DONE over the freshly re-armed state --
// silently disabling the feature for the whole next boot generation, with no log line saying so.
//
// So the reset does not touch them. It raises a flag; the tick thread consumes it at the top of
// its next poll and does the clearing itself. All mutation of the state variables stays on one
// thread, which is a stronger property than making each one individually atomic.
static std::atomic<bool> s_reset_pending{false};

void disk_repair_reset(void)
{
	s_reset_pending.store(true, std::memory_order_release);
}

#define REPAIR_SETTLE_POLLS 3    // ~0.75 s at 4 Hz
#define REPAIR_MAX_ATTEMPTS 4

void disk_repair_service(void)
{
	static bool policy_reported = false;
	// Consume a pending reset FIRST, and before the RS_DONE early-out -- a boot generation that
	// ended in RS_DONE is exactly the one a restart must re-arm.
	if (s_reset_pending.exchange(false, std::memory_order_acq_rel)) {
		policy_reported = false;
		s_observed_repair_window = 0;
		s_state = RS_ARMED; s_window = 0; s_settle = 0; s_attempts = 0;
		/* Phase ownership follows the same single-writer rule as the repair
		 * machine above. An emulation-thread reset must not reopen state between
		 * the tick thread's CAS and profiler request. If reset crosses an active
		 * interval, freeze it explicitly but poison this boot's attribution: its
		 * semantic end was reset, not Finder, so a later consumer must reject it. */
		std::lock_guard<std::mutex> phase_guard(s_repair_phase_mutex);
		const int phase = s_repair_phase_state.exchange(-1, std::memory_order_acq_rel);
		if (phase == 1) {
			uint64 epoch = 0;
			const int queued = ns_request_jit_profile_phase(REPAIR_PHASE_STOP, &epoch);
			fprintf(stderr,
			        "[REPAIR-PHASE] FAIL reset crossed active interval stop_queued=%d epoch=%llu\n",
			        queued, (unsigned long long)epoch);
			fflush(stderr);
		} else if (phase == 0 || phase == 2 || phase == -1) {
			/* Initial reset has no interval; a previously frozen interval is safe
			 * to replace because the JIT profiler accepts START from frozen state.
			 * A phase poisoned by an earlier generation is also rearmed only here,
			 * on the tick thread at the next explicit boot-generation boundary. */
			s_repair_phase_state.store(0, std::memory_order_release);
		}
	}

	if (s_state == RS_DONE || !e2e_shutdown_idle())
		return;

	const RepairServicePolicy policy = repair_service_policy(
		disk_repair_enabled(), disk_repair_ext_ok_enabled(), repair_debug_enabled());
	if (!policy_reported) {
		policy_reported = true;
		fprintf(stderr, "[REPAIR] policy confirm=%d extension_confirm=%d debug=%d poll=tick-thread\n",
		        disk_repair_enabled(), disk_repair_ext_ok_enabled(), repair_debug_enabled());
		fflush(stderr);
	}
	if (policy == REPAIR_SERVICE_DISABLED)
		return;
	if (policy == REPAIR_SERVICE_DEBUG_ONLY) {
		/* Debug-only must remain a read-only tick-thread escape from the idle-hook
		 * blind spot. Observe once, then stop before the settle/confirm state machine;
		 * otherwise asking why a modal is stuck could itself press Return. */
		(void)disk_repair_find_confirmable_dialog_impl(false);
		return;
	}

	const uint32 fw = disk_repair_find_confirmable_dialog();

	switch (s_state) {
	case RS_ARMED:
		if (fw) {
			s_window = fw; s_settle = 0; s_state = RS_SETTLING;
			fprintf(stderr, "[REPAIR] identified fw=%08x\n", (unsigned)fw);
			fflush(stderr);
		}
		break;

	case RS_SETTLING:
		// Require the SAME dialog to persist. windowKind flips to modal before the DITL and
		// control list are live; confirming on the first edge dismisses a half-built dialog.
		if (fw != s_window) { s_state = RS_ARMED; s_window = 0; break; }
		if (++s_settle >= REPAIR_SETTLE_POLLS) { s_state = RS_CONFIRMING; s_settle = 0; }
		break;

	case RS_CONFIRMING:
		if (!fw) {
			// We cannot have confirmed anything before sending anything. On entry to
			// RS_CONFIRMING s_settle is reset to 0, so the first REPAIR_SETTLE_POLLS polls
			// deliberately send no keystroke yet -- a zero here before s_attempts > 0 is a
			// transient false negative (a torn read, or the WindowList head transiently being
			// another window), not a dismissal. Re-arm so the machine can re-detect instead of
			// declaring victory on nothing.
			if (s_attempts == 0) {
				s_state = RS_ARMED; s_window = 0;
				break;
			}
			/* This is the explicit end of the confirmed repair-dialog lifetime.
			 * Carry the same monotonic clock as REPAIR-DBG so the harness never
			 * infers completion merely from an unrelated debug row. */
			fprintf(stderr, "[REPAIR] confirmed attempt=%d host_ns=%llu\n", s_attempts,
			        (unsigned long long)repair_host_now_ns());
			fflush(stderr);
			/* #1151's VM-off fallback presents two different alerts in sequence. The
			 * first dialog is already gone at this boundary, so rearming cannot resend
			 * Return into it; it only permits the separately gated diagnostic to own the
			 * next structurally authenticated alert. Stopping at RS_DONE here left the
			 * second alert visible and manufactured the reported "bare desktop" wall. */
			if (disk_repair_ext_ok_enabled()) {
				s_state = RS_ARMED; s_window = 0; s_settle = 0; s_attempts = 0;
			} else {
				s_state = RS_DONE;
			}
			break;
		}
		if (s_attempts >= REPAIR_MAX_ATTEMPTS) {
			fprintf(stderr, "[REPAIR] giving up after %d attempts; alert left for a human\n",
			        s_attempts);
			fflush(stderr);
			s_state = RS_DONE;
			break;
		}
		if (++s_settle >= REPAIR_SETTLE_POLLS) {   // pace the resends
			s_settle = 0;
			s_attempts++;
			ADBKeyDown(0x24);            // Return; same path as a physical key press
			ADBKeyUp(0x24);
			fprintf(stderr, "[REPAIR] Return sent %d/%d\n", s_attempts, REPAIR_MAX_ATTEMPTS);
			fflush(stderr);
		}
		break;
	}
}
