/*
 * Private, uncached canonical instruction-fetch compile session.
 *
 * Entry fetch is the existing sealed precise-ISI operation.  Candidate probes
 * deliberately use only the read-only walker and sealed RAM/ROM receipts: a
 * future instruction may not set PTE R or prepare an exception before the
 * already-authenticated prefix has executed.
 */
#include "guest_instruction_jit_live.h"

#include "guest_data_mmu_live_platform.h"
#include "machine_profile.h"
#include "paged_mmu_live.h"
#include "vm_instruction_realm.h"
#include "vm_shadow_map.h"
#include "ns_exit_dumps.h"
#include "ns_instrument_guard.h"
#include "opcode_test_authority.h"
#include "../include/ns_chrp_execution_authority.h"
#include "../include/ns_chrp_access_ledger.h"
#include "../include/trampoline_loader.h"

#include <limits.h>
#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef NS_IJIT_COST_BENCH
#if defined(__APPLE__) && defined(__MACH__)
#include <mach/mach_time.h>
static inline uint64_t ijit_cost_bench_now(void) { return mach_absolute_time(); }
#else
#include <time.h>
static inline uint64_t ijit_cost_bench_now(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
#endif
static uint64_t s_ijit_bench_ticks[4];
static uint64_t s_ijit_bench_count;
extern "C" void ns_ijit_cost_bench_read(uint64_t *ticks, uint64_t *count)
{
	for (unsigned i = 0; i < 4; ++i) ticks[i] = s_ijit_bench_ticks[i];
	*count = s_ijit_bench_count;
}
#endif

extern uint8_t *ROMBaseHost;
extern uint32_t ROMBase;
extern uint32_t RAMBase;
extern uint32_t RAMSize;
/* #1366 -- the rest of the emulator's own relocated R+X window, published by
 * the platform (main_unix.cpp) once it has PROVED that ROMBaseHost-relative
 * addressing reaches it.  Zero means "not declared", which reproduces the
 * pre-#1366 seal exactly; nothing here is inferred from layout arithmetic. */
extern "C" uint32_t ns_host_rom_area_size;
extern "C" uint32_t ns_host_thunk_base;
extern "C" uint32_t ns_host_thunk_size;
extern bool RomCompatIsV0227(void);
extern bool RomCompatIsV0228(void);
/* #1546 access-ledger gate. Both literals install the same generated
 * observer: 1 retains detail and 0 retains structural joins only.  An absent
 * or malformed value emits no callback and leaves the adapter inert.  This is
 * intentionally independent of the #1523 transition receipt. */
static NsChrpAccessMode ns_chrp_access_ledger_mode_parse(void)
{
	const char *value=getenv("NS_CHRP_ACCESS_LEDGER");
	if (!value)
		return NS_CHRP_ACCESS_DISABLED;
	if (strcmp(value, "1") == 0)
		return NS_CHRP_ACCESS_ON;
	if (strcmp(value, "0") == 0)
		return NS_CHRP_ACCESS_OFF;
	return NS_CHRP_ACCESS_DISABLED;
}

/* #1634 -- the mode is CACHED, and re-read only by an explicit reload.
 *
 * Why (technical): execution_observer_enabled() wraps this and is consulted
 * at ~16 sites on the per-block canonical ijit path.  An uncached getenv()
 * is a linear scan of the whole environ (the slot wrapper exports ~45 NS_*
 * variables) and, when the variable is unset -- every normal boot -- it
 * scans all of it and finds nothing.  The #1634 `sample` profile put
 * __findenv_locked at ~66% of the emulator CPU thread (14,793 of 22,932
 * samples), with the ATA device path under 0.1%.
 * Why (plain): looking the setting up again on every translated block made
 * every boot roughly 2-3x slower than it needed to be.
 *
 * Reload contract: the process environment is NOT watched.  Any code that
 * changes NS_CHRP_ACCESS_LEDGER after the first read (setenv/unsetenv) MUST
 * call ns_chrp_access_ledger_mode_reload() immediately afterwards, or the
 * old mode stays in force.  Current writers: the canonical authority fixture
 * in sheepshaver_glue.cpp and test_guest_instruction_jit_live.cpp.  Launch-
 * time env (run-authority-dispatch.py, slot wrappers) needs no reload.  The
 * cache is a plain int like this file's other `requested = -1` gates: the
 * writers above flip it on the CPU thread itself, so no cross-thread
 * publication is claimed or needed.  This does NOT change which modes exist
 * or what each one does -- only when the variable is read. */
static int s_chrp_access_ledger_mode = -1;

static NsChrpAccessMode ns_chrp_access_ledger_mode(void)
{
	if (s_chrp_access_ledger_mode < 0)
		s_chrp_access_ledger_mode = (int)ns_chrp_access_ledger_mode_parse();
	return (NsChrpAccessMode)s_chrp_access_ledger_mode;
}

namespace newsheep {
namespace nkdr {
namespace internal {

void ns_chrp_access_ledger_mode_reload(void)
{
	s_chrp_access_ledger_mode = (int)ns_chrp_access_ledger_mode_parse();
}

uint8_t ns_chrp_access_ledger_mode_current(void)
{
	return (uint8_t)ns_chrp_access_ledger_mode();
}

void guest_instruction_jit_live_report_entry_fault(
	FILE *stream, uint32_t fetch_pc, uint32_t pre_msr,
	const GuestIsiLiveOutcome &outcome)
{
	const InstructionFaultCause cause = outcome.transaction_result().fault;
	const char *name = "Unknown";
	switch (cause) {
	case InstructionFaultCause::None: name = "None"; break;
	case InstructionFaultCause::TranslationMiss: name = "TranslationMiss"; break;
	case InstructionFaultCause::Protection: name = "Protection"; break;
	case InstructionFaultCause::NoExecute: name = "NoExecute"; break;
	case InstructionFaultCause::DirectStore: name = "DirectStore"; break;
	case InstructionFaultCause::Guarded: name = "Guarded"; break;
	}
	const GuestIsiLiveDeliveryPlan &plan = outcome.delivery_plan();
	fprintf(stream, "[GUEST-IJIT-FAULT] pc=%08x fault=%s fault_id=%u "
	        "srr1=%08x pre_msr=%08x handler_msr=%08x handler_pc=%08x\n",
	        fetch_pc, name, (unsigned)cause, plan.srr1(), pre_msr,
	        plan.msr(), plan.handler_pc());
}


bool guest_instruction_jit_live_route_requested(void)
{
	static int requested = -1;
	if (requested < 0) {
		const char *value = getenv("NS_GUEST_INSTRUCTION_A64");
		requested = value && strcmp(value, "1") == 0 ? 1 : 0;
	}
	return requested != 0;
}

/* #1366 -- see i1366_receipts_register() below for what this is and why it is
 * called from the hottest predicate in the lane. */
static void i1366_receipts_register(void);

extern "C" uint8_t g_guest_instruction_jit_live_route_ready = 0;

bool guest_instruction_jit_live_route_enabled_slow(void)
{
	/* #1366: resolve and publish this file's instrument receipts ONCE, from a
	 * predicate that runs on EVERY arm including VM-off.  Without it the two
	 * instruments below emit their ARMED / NOT-REQUESTED line only from inside
	 * a lane that a VM-off run never installs -- so a VM-off log would carry
	 * no receipt at all, and a reader could not tell "0 disagreements" from
	 * "the instrument never ran".  That is the precise failure ns_instrument's
	 * Arming contract exists to prevent, and it was reproduced on a real
	 * control boot before this line was added. */
	static bool receipts_done;
	if (!receipts_done) {
		receipts_done = true;
		i1366_receipts_register();
	}
	/* Once the VM publishes a shadow mapping, raw PC-keyed JIT lookup is no
	 * longer authoritative: the same EA may name a different instruction after
	 * a live PTE change.  The canonical lane revalidates every immediate-use
	 * compile and never publishes or chains its code.  Keep the environment
	 * switch as a pre-activation diagnostic, but activation itself is mandatory. */
	const bool req = guest_instruction_jit_live_route_requested();
	if (!req)
		g_guest_instruction_jit_live_route_ready = 1;
	return (req || ns_m18_vm_shadow_active_flag != 0) &&
	       guest_isi_live_route_enabled();
}

namespace {

static const uint32_t kPteReferenced = 0x00000100u;
static const unsigned kMaxWords = 512;
static const unsigned kMaxRecords = kMaxWords + 1; /* boundary lookahead */

enum class RecordKind : uint8_t {
	Word = 0,
	RomWord,
	RamMissWord,
	RomBoundary,
	BoundaryResolved,
	BoundaryNeedsReferenced,
	BoundaryFault
};

struct ProbeRecord {
	ProbeRecord()
		: present(false), kind(RecordKind::Word), ea(0), walk(),
		  endpoint_present(false), endpoint(), rom_receipt(), opcode(0) {}

	bool present;
	RecordKind kind;
	uint32_t ea;
	paged_mmu_instruction_walk_t walk;
	bool endpoint_present;
	GuestDataMmuReadableMemorySpanReceipt endpoint;
	VmInstructionRealmReceipt rom_receipt;
	uint32_t opcode;
};

struct ActiveSession {
	ActiveSession()
		: active(false), token(0),
		  entry_status(GuestInstructionJitLiveEntryStatus::Invalid),
		  cpu(), pml(), entry_pc(0), next_ea(0), delivered(0),
		  record_count(0), observer_stop_pc(0), stopped(false),
		  stop_cause(GuestInstructionJitLiveStopCause::None),
		  terminal_probe(GuestInstructionJitLiveProbeStatus::Invalid) {}

	bool active;
	uint64_t token;
	GuestInstructionJitLiveEntryStatus entry_status;
	GuestDataMmuCpuSnapshot cpu;
	paged_mmu_arch_state_t pml;
	uint32_t entry_pc;
	uint32_t next_ea;
	unsigned delivered;
	unsigned record_count;
	uint32_t observer_stop_pc;
	bool stopped;
	GuestInstructionJitLiveStopCause stop_cause;
	GuestInstructionJitLiveProbeStatus terminal_probe;
	ProbeRecord records[kMaxRecords];
};

static thread_local ActiveSession s_active;
static thread_local uint64_t s_next_token = 1;

/* Observational composition of the last finalized session.  Written only by
 * finalize(); never read by any authority predicate. */
static thread_local unsigned s_last_record_count = 0;
static thread_local unsigned s_last_all_rom = 0;

/* ---- #1151 canonical translation cache (NS_IJIT_CACHE=1, default off) ----
 * See the contract in guest_instruction_jit_live.h.  A cached entry is nothing
 * more than a retained certified record set; using it still requires the exact
 * finalize()-grade revalidation, so the lane's authority model is unchanged. */
/*
 * Maximum certified records retained per cached block.
 * Why (technical): When scalar continuation joining (NS_IJIT_JOIN_SCALAR) is
 * active, basic blocks continue through fast scalar memory accesses rather
 * than terminating after ~1.4 instructions. An eight-record limit can refuse
 * every such block with nine or more certified words.
 * Why (plain): An 8-record ceiling refused retention for any joined block
 * with 9+ instructions, triggering repeated recompilation and cache thrashing.
 * Expanding to 32 retains those blocks through 32 records, including any
 * nonexecuted cross-page boundary candidate. Longer blocks remain uncached.
 */
static const unsigned kCacheMaxRecords = 32;
static const unsigned kCacheSlotBits = 13;       /* 8192 direct-mapped slots */
static const unsigned kCacheSlots = 1u << kCacheSlotBits;

struct CacheEntry {
	CacheEntry() : valid(false), pc(0), cpu(), pml(),
	               shape_data_real_mode(0), shape_shadow_flag(0),
	               shape_shadow_mode(0), shape_access_ledger_requested(0),
	               record_count(0), real_contiguous_span(false),
	               real_span_receipt(), block()
	{
		for (unsigned i = 0; i < kCacheMaxRecords; ++i)
			real_expected_opcodes[i] = 0;
	}
	bool valid;
	uint32_t pc;
	GuestDataMmuCpuSnapshot cpu;
	paged_mmu_arch_state_t pml;
	/* Compile-SHAPE inputs, distinct from translation inputs.  MSR[DR] selects
	 * the canonical scalar-terminator/deopt arms and the shadow flag+mode selects
	 * the subpage arm, so a block emitted under different values is a different
	 * block even when every source word is byte-identical. */
	uint32_t shape_data_real_mode;
	uint32_t shape_shadow_flag;
	uint32_t shape_shadow_mode;
	/* A callback-bearing block and a disabled block have different code shape.
	 * Literal ON/OFF share requested=1; only retention differs. */
	uint8_t shape_access_ledger_requested;
	unsigned record_count;
	bool real_contiguous_span;
	GuestDataMmuReadableMemorySpanReceipt real_span_receipt;
	uint32_t real_expected_opcodes[kCacheMaxRecords];
	ProbeRecord records[kCacheMaxRecords];
	GuestInstructionJitLiveCachedBlock block;
};

static thread_local CacheEntry *s_cache = NULL;
/* Plain statics: the atexit reporter runs on the main thread, and a
 * thread_local counter would read back as an unconditional zero there. */
static uint64_t s_cache_hits = 0;
static uint64_t s_cache_misses = 0;
static uint64_t s_cache_stale = 0;
static int s_route_census_armed = -1;

/* #2287 certification-outcome census (counted only when NS_IJIT_ROUTE_CENSUS=1).
 * record_current() latches WHY a retained record stopped being current, so the
 * report can say whether stale IR=1 hits come from translation changes (a #2153
 * authority would need HTAB/PTE write epochs) or byte changes (opcode write
 * epochs).  The latch is written only on failure paths, so a passing hit pays
 * nothing; it is read only by the census, never by any decision. */
enum class CertFail : uint8_t {
	None = 0, Rom, RamMiss, WalkPair, WalkChanged, Fault, Endpoint, Bracket, Count
};
static thread_local CertFail s_cert_fail = CertFail::None;
static uint64_t s_cert_non_real_lookups = 0;
static uint64_t s_cert_non_real_pass = 0;
static uint64_t s_cert_non_real_fail[(unsigned)CertFail::Count] = {};
/* Where the failures land (#2287 follow-up): the first kCertFailLog failures in
 * detail, plus failures per 4 KiB EA page for up to kCertFailPages distinct pages
 * (later pages only bump the overflow count).  Lets a #2153 authority design see
 * whether the rare real changes cluster in a few page classes (HTAB, NK window,
 * specific code) that one physical domain could cover first. */
static const unsigned kCertFailLog = 32, kCertFailPages = 64;
struct CertFailSite { uint8_t reason; uint8_t kind; uint32_t ea, pa; };
static CertFailSite s_cert_fail_log[kCertFailLog];
static unsigned s_cert_fail_logged = 0;
static uint32_t s_cert_fail_page[kCertFailPages];
static uint64_t s_cert_fail_page_n[kCertFailPages];
static unsigned s_cert_fail_pages = 0;
static uint64_t s_cert_fail_page_overflow = 0;
static void cert_fail_note(CertFail reason, uint8_t kind, uint32_t ea, uint32_t pa)
{
	if (s_cert_fail_logged < kCertFailLog)
		s_cert_fail_log[s_cert_fail_logged++] =
			CertFailSite{ (uint8_t)reason, kind, ea, pa };
	const uint32_t page = ea & ~0xfffu;
	for (unsigned i = 0; i < s_cert_fail_pages; ++i)
		if (s_cert_fail_page[i] == page) { ++s_cert_fail_page_n[i]; return; }
	if (s_cert_fail_pages < kCertFailPages) {
		s_cert_fail_page[s_cert_fail_pages] = page;
		s_cert_fail_page_n[s_cert_fail_pages++] = 1;
	} else {
		++s_cert_fail_page_overflow;
	}
}

static GuestInstructionJitLiveRouteCensus s_route_census = {};

static void route_census_report(void)
{
	const GuestInstructionJitLiveRouteCensus &s = s_route_census;
	const char *status = s.attempts == 0 ? "NO-POSTPUBLISH-LOOKUPS" :
		s.hits == 0 ? "NO-CACHE-HITS" : "MEASURED";
	fprintf(stderr,
	        "[IJIT-ROUTE] postpublish-cache-hit status=%s attempts=%llu "
	        "hits=%llu misses=%llu first_ram_miss=%llu first_bat=%llu "
	        "first_pte=%llu first_real=%llu first_rom=%llu first_other=%llu "
	        "records=%llu record_word=%llu record_ram_miss=%llu "
	        "record_rom_word=%llu record_rom_boundary=%llu "
	        "record_boundary_resolved=%llu record_boundary_needs_referenced=%llu "
	        "record_boundary_fault=%llu\n",
	        status, (unsigned long long)s.attempts,
	        (unsigned long long)s.hits,
	        (unsigned long long)(s.attempts - s.hits),
	        (unsigned long long)s.first_ram_miss,
	        (unsigned long long)s.first_bat,
	        (unsigned long long)s.first_pte,
	        (unsigned long long)s.first_real,
	        (unsigned long long)s.first_rom,
	        (unsigned long long)s.first_other,
	        (unsigned long long)s.records,
	        (unsigned long long)s.record_word,
	        (unsigned long long)s.record_ram_miss,
	        (unsigned long long)s.record_rom_word,
	        (unsigned long long)s.record_rom_boundary,
	        (unsigned long long)s.record_boundary_resolved,
	        (unsigned long long)s.record_boundary_needs_referenced,
	        (unsigned long long)s.record_boundary_fault);
	/* #2287: every phase, not only post-publish; non_real_lookups is the in-band
	 * witness (0 means the non-REAL certification path never ran, not "no fails"). */
	fprintf(stderr,
	        "[IJIT-ROUTE-CERT] non_real_lookups=%llu pass=%llu fail_walk_changed=%llu "
	        "fail_walk_pair=%llu fail_endpoint=%llu fail_fault=%llu fail_rom=%llu "
	        "fail_ram_miss=%llu fail_bracket=%llu scope=all-phases (#2287)\n",
	        (unsigned long long)s_cert_non_real_lookups,
	        (unsigned long long)s_cert_non_real_pass,
	        (unsigned long long)s_cert_non_real_fail[(unsigned)CertFail::WalkChanged],
	        (unsigned long long)s_cert_non_real_fail[(unsigned)CertFail::WalkPair],
	        (unsigned long long)s_cert_non_real_fail[(unsigned)CertFail::Endpoint],
	        (unsigned long long)s_cert_non_real_fail[(unsigned)CertFail::Fault],
	        (unsigned long long)s_cert_non_real_fail[(unsigned)CertFail::Rom],
	        (unsigned long long)s_cert_non_real_fail[(unsigned)CertFail::RamMiss],
	        (unsigned long long)s_cert_non_real_fail[(unsigned)CertFail::Bracket]);
	static const char *const kReason[] = { "none", "rom", "ram_miss", "walk_pair",
		"walk_changed", "fault", "endpoint", "bracket" };
	for (unsigned i = 0; i < s_cert_fail_logged; ++i) {
		const CertFailSite &f = s_cert_fail_log[i];
		fprintf(stderr, "[IJIT-ROUTE-CERT-FAIL] #%u reason=%s kind=%u ea=%08x retained_pa=%08x\n",
		        i, f.reason < 8 ? kReason[f.reason] : "?", (unsigned)f.kind, f.ea, f.pa);
	}
	for (unsigned i = 0; i < s_cert_fail_pages; ++i)
		fprintf(stderr, "[IJIT-ROUTE-CERT-PAGE] ea_page=%08x fails=%llu\n",
		        s_cert_fail_page[i], (unsigned long long)s_cert_fail_page_n[i]);
	fprintf(stderr, "[IJIT-ROUTE-CERT-PAGE] distinct=%u overflow_fails=%llu (cap %u pages)\n",
	        s_cert_fail_pages, (unsigned long long)s_cert_fail_page_overflow, kCertFailPages);
	fflush(stderr);
}

static void route_census_hit(const CacheEntry &entry)
{
	GuestInstructionJitLiveRouteCensus &s = s_route_census;
	++s.hits;
	/* The first record is the dispatched instruction. Its kind/status names the
	 * route whose cache-hit work #1164 asks about. Boundary lookahead and later
	 * words can differ, so the separate record totals expose that composition. */
	const ProbeRecord &first = entry.records[0];
	if (first.kind == RecordKind::RamMissWord) ++s.first_ram_miss;
	else if (first.kind == RecordKind::RomWord) ++s.first_rom;
	else if (first.kind == RecordKind::Word) {
		switch (first.walk.status) {
		case PAGED_MMU_INSTRUCTION_RESOLVED_BAT: ++s.first_bat; break;
		case PAGED_MMU_INSTRUCTION_RESOLVED_PTE: ++s.first_pte; break;
		case PAGED_MMU_INSTRUCTION_RESOLVED_REAL: ++s.first_real; break;
		default: ++s.first_other; break;
		}
	} else ++s.first_other;
	for (unsigned i = 0; i < entry.record_count; ++i) {
		++s.records;
		switch (entry.records[i].kind) {
		case RecordKind::Word: ++s.record_word; break;
		case RecordKind::RamMissWord: ++s.record_ram_miss; break;
		case RecordKind::RomWord: ++s.record_rom_word; break;
		case RecordKind::RomBoundary: ++s.record_rom_boundary; break;
		case RecordKind::BoundaryResolved: ++s.record_boundary_resolved; break;
		case RecordKind::BoundaryNeedsReferenced:
			++s.record_boundary_needs_referenced; break;
		case RecordKind::BoundaryFault: ++s.record_boundary_fault; break;
		}
	}
}

/* #1164 default-off upper-bound census. The caller marks only a same-loop
 * block exit followed by the next canonical entry; an interrupt or lane exit
 * clears that edge. This is observational: it never admits a cached block. */
static GuestInstructionJitRealChainCensus s_real_chain_census = {};
static thread_local bool s_real_chain_pending = false;
static thread_local bool s_real_chain_edge = false;
static thread_local uint32_t s_real_chain_target = 0;

/* Track 3 stage (a) edge classification. A source is known only when the
 * previous block was a cache hit, because only the retained records give its
 * last executed opcode. The class is decided at exit from that opcode and the
 * next PC. A PC that is not one of the opcode's static successors (interrupt
 * delivery, an inline-interpreter word, a fault) is Other. That is also what
 * an unarmed edge guard would have to refuse. */
enum class RealChainEdgeClass : uint8_t {
	Unknown = 0, Branch, Bc, Fallthrough, Indirect, Other,
};
enum class RealChainSrcKind : uint8_t {
	Branch, Bc, Fallthrough, Indirect, Other,
};
static thread_local bool s_rc_src_valid = false;
static thread_local uint32_t s_rc_src_pc = 0;
static thread_local uint32_t s_rc_src_end = 0;
static thread_local uint32_t s_rc_src_target = 0;
static thread_local RealChainSrcKind s_rc_src_kind = RealChainSrcKind::Other;
static thread_local RealChainEdgeClass s_rc_pending_class =
	RealChainEdgeClass::Unknown;
static thread_local bool s_rc_pending_same_page = false;
static thread_local uint32_t s_rc_pending_spc = 0;
static thread_local RealChainEdgeClass s_rc_edge_class =
	RealChainEdgeClass::Unknown;
static thread_local bool s_rc_edge_same_page = false;
static thread_local uint32_t s_rc_edge_spc = 0;

/* spcflags bits check_spcflags() acts on: 0-3 and 5-9. Bit 4
 * (SPCFLAG_JIT_EXEC_RETURN) is never cleared in the canonical loop, so a
 * guard testing "non-empty" would refuse every edge once it is set. */
static const uint32_t kRealChainSpcActionMask = 0x3EFu;

static void real_chain_classify_source(uint32_t ea, uint32_t opcode,
	                                   uint32_t end)
{
	const uint32_t op = opcode >> 26;
	s_rc_src_end = end;
	s_rc_src_target = 0;
	if (op == 18u) {
		int32_t li = (int32_t)(opcode & 0x03FFFFFCu);
		if (li & 0x02000000) li -= 0x04000000;
		s_rc_src_target = (opcode & 2u) ? (uint32_t)li : ea + (uint32_t)li;
		s_rc_src_kind = RealChainSrcKind::Branch;
	} else if (op == 16u) {
		int32_t bd = (int32_t)(opcode & 0xFFFCu);
		if (bd & 0x8000) bd -= 0x10000;
		s_rc_src_target = (opcode & 2u) ? (uint32_t)bd : ea + (uint32_t)bd;
		s_rc_src_kind = RealChainSrcKind::Bc;
	} else if (op == 19u) {
		const uint32_t xo = (opcode >> 1) & 0x3FFu;
		if (xo == 16u || xo == 528u)
			s_rc_src_kind = RealChainSrcKind::Indirect;
		else if (xo == 0u || xo == 33u || xo == 129u || xo == 193u ||
		         xo == 225u || xo == 257u || xo == 289u || xo == 417u ||
		         xo == 449u)
			s_rc_src_kind = RealChainSrcKind::Fallthrough; /* mcrf / CR logic */
		else
			s_rc_src_kind = RealChainSrcKind::Other; /* rfi, isync, ... */
	} else if (op == 17u || op == 3u ||
	           (op == 31u && ((opcode >> 1) & 0x3FFu) == 4u)) {
		s_rc_src_kind = RealChainSrcKind::Other; /* sc, twi, tw */
	} else {
		s_rc_src_kind = RealChainSrcKind::Fallthrough;
	}
}

static void real_chain_census_report(void)
{
	const GuestInstructionJitRealChainCensus &c = s_real_chain_census;
	fprintf(stderr,
	        "[IJIT-REAL-CHAIN-CENSUS] hits=%llu consecutive=%llu ir0=%llu "
	        "all_real=%llu candidate=%llu candidate_edges=%llu "
	        "candidate_records=%llu candidate_insns=%llu "
	        "scope=entry-shape-only no-native-chain=1\n",
	        (unsigned long long)c.cache_hits,
	        (unsigned long long)c.consecutive_edges,
	        (unsigned long long)c.ir_off_hits,
	        (unsigned long long)c.all_real_hits,
	        (unsigned long long)c.candidate_hits,
	        (unsigned long long)c.candidate_edges,
	        (unsigned long long)c.candidate_records,
	        (unsigned long long)c.candidate_instructions);
	fprintf(stderr,
	        "[IJIT-REAL-CHAIN-EDGES] consecutive_hit_edges=%llu "
	        "src_unknown=%llu src_b=%llu src_bc=%llu src_fallthrough=%llu "
	        "src_indirect=%llu src_other=%llu static_same_page=%llu "
	        "static_same_page_spc_clear=%llu bit4_only=%llu admitted=%llu "
	        "admitted_strict_b_bc=%llu admitted_insns=%llu "
	        "scope=upper-bound source-body-unaudited no-native-chain=1\n",
	        (unsigned long long)c.consecutive_edges,
	        (unsigned long long)c.src_unknown_edges,
	        (unsigned long long)c.src_branch_edges,
	        (unsigned long long)c.src_bc_edges,
	        (unsigned long long)c.src_fallthrough_edges,
	        (unsigned long long)c.src_indirect_edges,
	        (unsigned long long)c.src_other_edges,
	        (unsigned long long)c.static_same_page_edges,
	        (unsigned long long)c.static_same_page_spc_clear_edges,
	        (unsigned long long)c.static_same_page_bit4_only_edges,
	        (unsigned long long)c.admitted_edges,
	        (unsigned long long)c.admitted_strict_edges,
	        (unsigned long long)c.admitted_instructions);
}

static bool real_chain_census_enabled_impl(void)
{
	static int enabled = -1;
	if (enabled < 0) {
		const char *value = getenv("NS_IJIT_REAL_CHAIN_CENSUS");
		enabled = value && strcmp(value, "1") == 0 ? 1 : 0;
		if (enabled) {
			fprintf(stderr, "[IJIT-REAL-CHAIN-CENSUS] ARMED mode=observe-only\n");
			atexit(real_chain_census_report);
		}
	}
	return enabled != 0;
}

static void real_chain_entry_impl(uint32_t pc)
{
	if (!real_chain_census_enabled_impl()) return;
	s_real_chain_edge = s_real_chain_pending && s_real_chain_target == pc;
	s_real_chain_pending = false;
	s_rc_edge_class = s_real_chain_edge ? s_rc_pending_class
	                                    : RealChainEdgeClass::Unknown;
	s_rc_edge_same_page = s_real_chain_edge && s_rc_pending_same_page;
	s_rc_edge_spc = s_real_chain_edge ? s_rc_pending_spc : 0;
	/* The block about to be looked up becomes the next source only if it
	 * hits; real_chain_census_hit() records it. */
	s_rc_src_valid = false;
}

static void real_chain_exit_impl(uint32_t next_pc, uint32_t spc)
{
	if (!real_chain_census_enabled_impl()) return;
	s_real_chain_target = next_pc;
	s_real_chain_pending = true;
	RealChainEdgeClass cls = RealChainEdgeClass::Unknown;
	if (s_rc_src_valid) {
		switch (s_rc_src_kind) {
		case RealChainSrcKind::Branch:
			cls = next_pc == s_rc_src_target ? RealChainEdgeClass::Branch
			                                 : RealChainEdgeClass::Other;
			break;
		case RealChainSrcKind::Bc:
			cls = (next_pc == s_rc_src_target || next_pc == s_rc_src_end)
			      ? RealChainEdgeClass::Bc : RealChainEdgeClass::Other;
			break;
		case RealChainSrcKind::Fallthrough:
			cls = next_pc == s_rc_src_end ? RealChainEdgeClass::Fallthrough
			                              : RealChainEdgeClass::Other;
			break;
		case RealChainSrcKind::Indirect:
			cls = RealChainEdgeClass::Indirect;
			break;
		case RealChainSrcKind::Other:
			cls = RealChainEdgeClass::Other;
			break;
		}
	}
	s_rc_pending_class = cls;
	s_rc_pending_same_page = s_rc_src_valid &&
		(next_pc >> 12) == (s_rc_src_pc >> 12);
	s_rc_pending_spc = spc;
	s_rc_src_valid = false;
}

static void real_chain_leave_impl(void)
{
	s_real_chain_pending = false;
	s_real_chain_edge = false;
	s_rc_src_valid = false;
	s_rc_edge_class = RealChainEdgeClass::Unknown;
}

static void real_chain_census_impl(
	GuestInstructionJitRealChainCensus *out)
{
	if (out) *out = s_real_chain_census;
}

static bool real_chain_shadow_overlap(uint32_t ea)
{
	/* A candidate is useful only for the post-publication arm. An invalid
	 * geometry cannot certify that a physical endpoint avoids the alias. */
	if (!ns_m18_vm_shadow_active_flag) return true;
	const NsVmShadowActiveGeometry &g = ns_m18_vm_shadow_geometry;
	if (!g.size || g.pa < g.ea || g.pa - g.ea >= g.size ||
	    (uint64_t)g.pa + g.size > UINT32_MAX ||
	    g.union_end != g.pa + g.size || g.union_end <= g.ea)
		return true;
	return (uint64_t)ea < (uint64_t)g.union_end &&
	       (uint64_t)ea + 4u > (uint64_t)g.ea;
}

static void real_chain_census_hit(const CacheEntry &e,
	                              const GuestDataMmuCpuSnapshot &cpu)
{
	GuestInstructionJitRealChainCensus &c = s_real_chain_census;
	++c.cache_hits;
	if (s_real_chain_edge) ++c.consecutive_edges;

	/* This hit is the source of the next edge. Its last executed word is
	 * records[n_insns - 1]; a boundary lookahead record (never executed) can
	 * follow it and is ignored. */
	{
		const int n = e.block.n_insns;
		if (n > 0 && (unsigned)n <= e.record_count &&
		    e.records[n - 1].present &&
		    e.records[n - 1].ea == e.pc + 4u * (uint32_t)(n - 1)) {
			s_rc_src_valid = true;
			s_rc_src_pc = e.pc;
			real_chain_classify_source(e.records[n - 1].ea,
			                           e.records[n - 1].opcode,
			                           e.pc + 4u * (uint32_t)n);
		}
	}

	if (s_real_chain_edge) {
		switch (s_rc_edge_class) {
		case RealChainEdgeClass::Unknown: ++c.src_unknown_edges; break;
		case RealChainEdgeClass::Branch: ++c.src_branch_edges; break;
		case RealChainEdgeClass::Bc: ++c.src_bc_edges; break;
		case RealChainEdgeClass::Fallthrough: ++c.src_fallthrough_edges; break;
		case RealChainEdgeClass::Indirect: ++c.src_indirect_edges; break;
		case RealChainEdgeClass::Other: ++c.src_other_edges; break;
		}
		const bool is_static = s_rc_edge_class == RealChainEdgeClass::Branch ||
		                       s_rc_edge_class == RealChainEdgeClass::Bc ||
		                       s_rc_edge_class == RealChainEdgeClass::Fallthrough;
		if (is_static && s_rc_edge_same_page) {
			++c.static_same_page_edges;
			if ((s_rc_edge_spc & kRealChainSpcActionMask) == 0) {
				++c.static_same_page_spc_clear_edges;
				if (s_rc_edge_spc & 0x10u)
					++c.static_same_page_bit4_only_edges;
				/* Target admission matches the Track 3 contract: IR=0,
				 * a Word-only contiguous REAL RAM span (the #2183 receipt),
				 * no record inside the VM-shadow window. */
				bool admitted = (cpu.state.msr & 0x20u) == 0 &&
				                e.real_contiguous_span;
				for (unsigned i = 0; admitted && i < e.record_count; ++i)
					if (real_chain_shadow_overlap(e.records[i].ea))
						admitted = false;
				if (admitted) {
					++c.admitted_edges;
					if (s_rc_edge_class != RealChainEdgeClass::Fallthrough)
						++c.admitted_strict_edges;
					c.admitted_instructions += (uint64_t)e.block.n_insns;
				}
			}
		}
	}

	if (cpu.state.msr & 0x20u) return;
	++c.ir_off_hits;
	bool all_real = true, candidate = true;
	for (unsigned i = 0; i < e.record_count; ++i) {
		const ProbeRecord &r = e.records[i];
		if (!r.present || r.walk.status != PAGED_MMU_INSTRUCTION_RESOLVED_REAL ||
		    r.walk.pa != r.ea) {
			all_real = false;
			candidate = false;
			break;
		}
		if ((r.kind != RecordKind::Word &&
		     r.kind != RecordKind::BoundaryResolved) ||
		    !r.endpoint_present ||
		    r.endpoint.kind() != GuestDataMmuMemoryKind::Ram ||
		    r.endpoint.pa() != r.ea || real_chain_shadow_overlap(r.ea))
			candidate = false;
	}
	if (all_real) ++c.all_real_hits;
	if (!candidate) return;
	++c.candidate_hits;
	if (s_real_chain_edge) ++c.candidate_edges;
	c.candidate_records += e.record_count;
	c.candidate_instructions += (uint64_t)e.block.n_insns;
}

/* A session finalized Ready and retainable, awaiting its emitted code. */
static thread_local bool s_pending_valid = false;
static thread_local uint32_t s_pending_pc = 0;
static thread_local GuestDataMmuCpuSnapshot s_pending_cpu;
static thread_local paged_mmu_arch_state_t s_pending_pml;
static thread_local unsigned s_pending_record_count = 0;
static thread_local ProbeRecord s_pending_records[kCacheMaxRecords];
static thread_local uint32_t s_pending_shape_data_real_mode = 0;
static thread_local uint32_t s_pending_shape_shadow_flag = 0;
static thread_local uint32_t s_pending_shape_shadow_mode = 0;
static thread_local uint8_t s_pending_shape_access_ledger_requested = 0;

static NsChrpExecutionAuthority<kMaxRecords> &execution_authority()
{
	static thread_local NsChrpExecutionAuthority<kMaxRecords> authority;
	return authority;
}
static thread_local uint64_t s_fresh_execution_token = 0;

struct ExecutionObservationState {
	uint64_t fresh_stage_count, cache_stage_count, cache_revalidated_count;
	uint64_t bind_count, enter_count, emitted_instruction_enter_count, leave_count;
	uint64_t postblock_checks, active_failures;
	uint64_t first_token, last_token;
	uint32_t first_record_index, last_record_index, first_pc, last_pc;
};
static thread_local ExecutionObservationState s_execution_observation = {};

static void observe_execution_selection(uint64_t token, unsigned record_index,
	uint32_t pc)
{
	ExecutionObservationState &o = s_execution_observation;
	if (o.emitted_instruction_enter_count == 1) {
		o.first_token=token; o.first_record_index=record_index; o.first_pc=pc;
	}
	o.last_token=token; o.last_record_index=record_index; o.last_pc=pc;
}

static bool execution_observer_enabled()
{
	return ns_chrp_access_ledger_mode() != NS_CHRP_ACCESS_DISABLED;
}

/* The ledger is a diagnostic session, not an execution authority. It begins
 * when the canonical CHRP entry is observed and outlives each per-block
 * execution token until the existing RFI freeze seam is wired. Capacity is
 * deliberately bounded: overflow preserves the first failure as INCOMPLETE. */
static const unsigned kChrpLedgerCapacity = 2048;
static thread_local NsChrpAccessLedger<kChrpLedgerCapacity> s_access_ledger;
static thread_local bool s_access_ledger_session = false;

static void ledger_begin_session(const GuestDataMmuCpuSnapshot &cpu)
{
	/* This is the same ROM admission predicate that owns the transition receipt;
	 * the ledger has its own gate and never depends on that receipt being on. */
	const bool admitted = TrampolineLoaderRan() &&
		TrampolineLoaderActiveRomIsExactV0227();
	if (!execution_observer_enabled() || s_access_ledger_session ||
	    cpu.pc != 0x0020f078u || cpu.owner_cookie == 0 || cpu.scope_serial == 0 ||
	    !admitted)
		return;
	s_access_ledger.reset(ns_chrp_access_ledger_mode());
	s_access_ledger_session = s_access_ledger.arm(cpu.pc, admitted, true);
}

static NsChrpAccessEvent ledger_fetch_event(const ProbeRecord &record,
	const GuestDataMmuCpuSnapshot &cpu)
{
	NsChrpAccessEvent event = {};
	event.instruction_pc = record.ea;
	event.ea = record.ea;
	event.msr = cpu.state.msr;
	event.sdr1 = cpu.state.sdr1;
	event.relevant_sr = cpu.state.sr[(record.ea >> 28) & 15u];
	event.mapping_generation = cpu.state.mapping_generation;
	event.walk_available = (record.kind == RecordKind::Word ||
		record.kind == RecordKind::RamMissWord ||
		record.kind == RecordKind::BoundaryResolved ||
		record.kind == RecordKind::BoundaryNeedsReferenced ||
		record.kind == RecordKind::BoundaryFault) ? 1u : 0u;
	event.source_domain = event.walk_available ? NS_CHRP_ACCESS_SOURCE_WALK :
		NS_CHRP_ACCESS_SOURCE_NONE;
	event.pa = record.walk.pa;
	event.pte0_address = record.walk.pte0_address;
	event.pte1_address = record.walk.pte1_address;
	event.pte0 = record.walk.pte0;
	event.pte1 = record.walk.pte1;
	event.pa_known = event.walk_available &&
		(record.walk.status == PAGED_MMU_INSTRUCTION_RESOLVED_REAL ||
		 record.walk.status == PAGED_MMU_INSTRUCTION_RESOLVED_BAT ||
		 record.walk.status == PAGED_MMU_INSTRUCTION_RESOLVED_PTE) ? 1u : 0u;
	event.walk_status = (uint8_t)record.walk.status;
	if (event.walk_available) {
		if (record.walk.status == PAGED_MMU_INSTRUCTION_RESOLVED_REAL)
			event.route = NS_CHRP_ROUTE_REAL;
		else if (record.walk.status == PAGED_MMU_INSTRUCTION_RESOLVED_BAT)
			event.route = NS_CHRP_ROUTE_BAT;
		else if (record.walk.status == PAGED_MMU_INSTRUCTION_RESOLVED_PTE)
			event.route = NS_CHRP_ROUTE_PTE;
	}
	if (record.kind == RecordKind::RomWord || record.kind == RecordKind::RomBoundary)
		event.route = NS_CHRP_ROUTE_ROM_SEAL;
	if (record.kind == RecordKind::RamMissWord)
		event.route = NS_CHRP_ROUTE_RAM_MISS;
	if (record.endpoint_present) {
		event.endpoint_known = 1;
		event.endpoint_kind = (uint8_t)record.endpoint.kind();
		/* This is the selected read endpoint, not a host accessor assertion. */
		event.pa = record.endpoint.pa(); event.pa_known = 1;
	}
	const bool emitted = record.kind == RecordKind::Word ||
		record.kind == RecordKind::RomWord ||
		record.kind == RecordKind::RamMissWord;
	event.authenticated = record.present && emitted ? 1u : 0u;
	event.fault = record.kind == RecordKind::BoundaryFault ? 1u : 0u;
	/* A retained lookahead is not an entry rejection and cannot be executable. */
	event.reject = 0u;
	return event;
}

static void ledger_feed_failure(const GuestDataMmuCpuSnapshot &cpu,
	uint32_t pc, const GuestIsiLiveOutcome *outcome,
	NsChrpAccessLocalCause local_cause = NS_CHRP_ACCESS_LOCAL_NONE)
{
	if (!s_access_ledger_session)
		return;
	ProbeRecord record;
	record.present = false;
	record.ea = pc;
	record.kind = RecordKind::BoundaryFault;
	NsChrpAccessEvent event = ledger_fetch_event(record, cpu);
	/* No ProbeRecord walk exists for an entry/finalizer outcome. Explicitly
	 * suppress the default-constructed walk fields rather than treating zero as
	 * an architectural miss or physical address. */
	event.walk_available = 0; event.pa_known = 0; event.backing_known = 0;
	event.source_domain = NS_CHRP_ACCESS_SOURCE_NONE;
	/* Preserve the producer's status and declared fault, rather than translating
	 * a rejected/fatal entry into a fabricated boundary classification. */
	if (outcome) {
		event.source_domain = NS_CHRP_ACCESS_SOURCE_ISI;
		event.source_status = (uint8_t)outcome->status();
		event.source_reject = (uint8_t)outcome->reject_cause();
		if (outcome->has_transaction_result()) {
			const InstructionTransactionResult &result = outcome->transaction_result();
			event.transaction_present = 1;
			event.transaction_status = (uint8_t)result.status;
			event.transaction_fault = (uint8_t)result.fault;
			event.transaction_reject = (uint8_t)result.reject;
			event.source_fault = event.transaction_fault;
			event.candidate_known = 1;
			event.candidate_present = result.candidate_present ? 1u : 0u;
		}
		event.fault = outcome->status() == GuestIsiLiveOutcomeStatus::FaultPrepared ? 1u : 0u;
		event.reject = (outcome->status() == GuestIsiLiveOutcomeStatus::PreflightRejected ||
			outcome->status() == GuestIsiLiveOutcomeStatus::TransactionRejected) ? 1u : 0u;
	} else {
		/* A finalizer failure has no ISI result. Do not fabricate a rejected walk. */
		event.source_domain = NS_CHRP_ACCESS_SOURCE_FINALIZE;
		event.source_status = (uint8_t)local_cause;
		event.fault = 0;
		event.reject = 0;
	}
	/* A well-formed architectural failure has no executable authority token.
	 * Keep it as a raw result; later terminal classification decides whether
	 * custody completed, rather than recasting guest fault as observer fraud. */
	s_access_ledger.ifetch_attempt(event);
	s_access_ledger.ifetch_result(event);
	if (!outcome)
		s_access_ledger.fail(NS_CHRP_ACCESS_FAILURE_SOURCE_FINALIZE);
}

static void ledger_feed_authority(uint64_t token,
	const GuestDataMmuCpuSnapshot &cpu, const ProbeRecord *records, unsigned count)
{
	if (!s_access_ledger_session || token == 0 || !records)
		return;
	for (unsigned i = 0; i < count; ++i) {
		const NsChrpAccessEvent event = ledger_fetch_event(records[i], cpu);
		NsChrpAccessAuthorityRef authority = {
			token, cpu.owner_cookie, cpu.scope_serial,
			cpu.state.mapping_generation, i
		};
		if (!s_access_ledger.ifetch_attempt(event) ||
		    !s_access_ledger.ifetch_result_authorized(event, authority))
			return;
	}
}

/* This detailed snapshot is test-only. Literal OFF deliberately retains only
 * structural counts in production, never the token/PC/index tuple. */
static bool execution_fixture_scope_active()
{
	return ns_opcode_test_v0227_authority_dispatch_scope_active();
}

static uint64_t stage_execution_authority(
	const GuestDataMmuCpuSnapshot &cpu, const ProbeRecord *records,
	unsigned count, uint32_t pc, bool cache_revalidated)
{
	NsChrpAuthorityRecord converted[kMaxRecords];
	/* The collector slice supplies the strong gate.  With no collector linked,
	 * the adapter is inert and cannot retain private fetch records. */
	if (!execution_observer_enabled() || !records || count == 0 ||
	    count > kMaxRecords)
		return 0;
	for (unsigned i = 0; i < count; ++i) {
		converted[i].ea = records[i].ea;
		converted[i].owner = cpu.owner_cookie;
		converted[i].scope = cpu.scope_serial;
		converted[i].generation = cpu.state.mapping_generation;
		/* Only opcode-bearing records can name a generated instruction entry.
		 * Boundary records seal lookahead/stop evidence but were never emitted. */
		const bool emitted = records[i].kind == RecordKind::Word ||
			records[i].kind == RecordKind::RomWord ||
			records[i].kind == RecordKind::RamMissWord;
		converted[i].authenticated = records[i].present && emitted ? 1u : 0u;
		converted[i].fault = records[i].kind == RecordKind::BoundaryFault ? 1u : 0u;
		converted[i].reject = emitted ? 0u : 1u;
		converted[i].entered = 0;
	}
	const uint64_t token=execution_authority().stage(converted, count, pc,
		cpu.state.mapping_generation, cache_revalidated);
	if (token != 0) {
		ledger_feed_authority(token, cpu, records, count);
		if (cache_revalidated) {
			++s_execution_observation.cache_stage_count;
			++s_execution_observation.cache_revalidated_count;
		} else {
			++s_execution_observation.fresh_stage_count;
		}
	}
	return token;
}

static uint64_t next_token()
{
	uint64_t token = s_next_token++;
	if (token == 0)
		token = s_next_token++;
	return token;
}

static void clear_active()
{
	/* Records can contain sealed receipts and are intentionally not exposed.
	 * Marking their owner inactive is sufficient; the next begin overwrites every
	 * record it admits before increasing record_count. */
	s_active.active = false;
	s_active.token = 0;
	s_active.entry_status = GuestInstructionJitLiveEntryStatus::Invalid;
	s_active.entry_pc = 0;
	s_active.next_ea = 0;
	s_active.delivered = 0;
	s_active.record_count = 0;
	s_active.observer_stop_pc = 0;
	s_active.stopped = false;
	s_active.stop_cause = GuestInstructionJitLiveStopCause::None;
	s_active.terminal_probe = GuestInstructionJitLiveProbeStatus::Invalid;
}

static bool arch_state_equal(const paged_mmu_arch_state_t &a,
	                         const paged_mmu_arch_state_t &b)
{
	if (a.sdr1 != b.sdr1 || a.msr != b.msr ||
	    a.mapping_generation != b.mapping_generation)
		return false;
	for (unsigned i = 0; i < 16; ++i)
		if (a.sr[i] != b.sr[i] || a.bat[i] != b.bat[i])
			return false;
	return true;
}

static bool cpu_snapshot_equal(const GuestDataMmuCpuSnapshot &a,
	                           const GuestDataMmuCpuSnapshot &b)
{
	return a.same_exception_delivery_state(b) &&
	       arch_state_equal(a.state, b.state);
}

static bool cpu_pml_register_parity(const paged_mmu_arch_state_t &cpu,
	                                const paged_mmu_arch_state_t &pml)
{
	if (cpu.sdr1 != pml.sdr1 || cpu.msr != pml.msr)
		return false;
	for (unsigned i = 0; i < 16; ++i)
		if (cpu.sr[i] != pml.sr[i] || cpu.bat[i] != pml.bat[i])
			return false;
	return true;
}

static bool capture_live_pair(GuestDataMmuCpuSnapshot *out_cpu,
	                          paged_mmu_arch_state_t *out_pml)
{
	if (!out_cpu || !out_pml ||
	    !guest_data_mmu_live_capture_cpu_snapshot(out_cpu) ||
	    !pml_live_try_arch_state(out_pml) ||
	    !cpu_pml_register_parity(out_cpu->state, *out_pml))
		return false;
	/* CPU registers are authority.  PML contributes only its corroborating
	 * diagnostic generation after full architectural register parity. */
	out_cpu->state.mapping_generation = out_pml->mapping_generation;
	return true;
}

static bool live_pair_current(const GuestDataMmuCpuSnapshot &want_cpu,
	                          const paged_mmu_arch_state_t &want_pml)
{
	GuestDataMmuCpuSnapshot cpu;
	paged_mmu_arch_state_t pml;
	return capture_live_pair(&cpu, &pml) &&
	       cpu_snapshot_equal(cpu, want_cpu) &&
	       arch_state_equal(pml, want_pml);
}

static bool live_pair_current(const ActiveSession &active)
{
	return live_pair_current(active.cpu, active.pml);
}

static bool live_read_phys_be32(void *, uint32_t pa, uint32_t *out_value)
{
	/* #1164: only the immediate HTAB walker may use the fused reader. Every
	 * PTE word is still read fresh from guest RAM on every call, which is the
	 * per-record contract #2159's review requires. What the fused form drops is
	 * the second ownership query of the legacy capture/current receipt pair: one
	 * RAM-owner query covers both byte loads, because registry and geometry
	 * updates are CPU-thread-only. Its change detection is narrower than the
	 * receipt's wider window. Neither form is an atomic snapshot against
	 * concurrent DMA. Default ON since 2026-09-29: stack samples showed PTE-word
	 * reads falling from 7-13% to 1-4% of the VM-on CPU thread (#1164). The
	 * literal 0 restores the legacy receipt pair. All later endpoint checks
	 * still make their own fresh reads. */
	static int fused = -1;
	if (fused < 0) {
		const char *env = getenv("NS_IJIT_PTE_FUSED_READ");
		fused = env && strcmp(env, "0") == 0 ? 0 : 1;
		fprintf(stderr, "[IJIT-PTE-READ] fused=%d\n", fused);
	}
	if (fused)
		return guest_data_mmu_live_read_be32_ram_word_now(pa, out_value);
	GuestDataMmuBe32RamWordReceipt receipt;
	if (!out_value ||
	    !guest_data_mmu_live_capture_be32_ram_word(pa, &receipt) ||
	    !guest_data_mmu_live_be32_ram_word_current(&receipt))
		return false;
	*out_value = receipt.value();
	return true;
}

static bool resolved_status(paged_mmu_instruction_walk_status_t status)
{
	return status == PAGED_MMU_INSTRUCTION_RESOLVED_REAL ||
	       status == PAGED_MMU_INSTRUCTION_RESOLVED_BAT ||
	       status == PAGED_MMU_INSTRUCTION_RESOLVED_PTE;
}

static bool architectural_fault_status(
	paged_mmu_instruction_walk_status_t status)
{
	return status == PAGED_MMU_INSTRUCTION_DIRECT_STORE ||
	       status == PAGED_MMU_INSTRUCTION_NO_EXECUTE ||
	       status == PAGED_MMU_INSTRUCTION_TRANSLATION_MISS ||
	       status == PAGED_MMU_INSTRUCTION_PROTECTION ||
	       status == PAGED_MMU_INSTRUCTION_GUARDED;
}

static bool same_walk(const paged_mmu_instruction_walk_t &a,
	                  const paged_mmu_instruction_walk_t &b)
{
	return a.status == b.status && a.ea == b.ea && a.pa == b.pa &&
	       a.relevant_sr == b.relevant_sr &&
	       a.selected_key == b.selected_key && a.pp == b.pp &&
	       a.bat_pair == b.bat_pair && a.pte_slot == b.pte_slot &&
	       a.bat_upper == b.bat_upper && a.bat_lower == b.bat_lower &&
	       a.pte0_address == b.pte0_address &&
	       a.pte1_address == b.pte1_address && a.pte0 == b.pte0 &&
	       a.pte1 == b.pte1 && a.pte_secondary == b.pte_secondary &&
	       a.protection_denied == b.protection_denied &&
	       a.guarded == b.guarded;
}

static bool common_equal(const TranslationCommonEvidence &a,
	                     const TranslationCommonEvidence &b)
{
	return a.source == b.source && a.logical_ea == b.logical_ea &&
	       a.resolved_pa == b.resolved_pa && a.kind == b.kind &&
	       a.width == b.width && a.byte_order == b.byte_order &&
	       a.storage == b.storage &&
	       a.permission_claim == b.permission_claim &&
	       a.page_crossing == b.page_crossing &&
	       a.snapshot_present == b.snapshot_present && a.msr == b.msr &&
	       a.relevant_sr == b.relevant_sr && a.sdr1 == b.sdr1 &&
	       a.mapping_generation == b.mapping_generation;
}

static bool inverse_equal(const MachinePointerInverseEvidence &a,
	                      const MachinePointerInverseEvidence &b)
{
	return a.present == b.present && a.current == b.current &&
	       a.scan_complete == b.scan_complete &&
	       a.evidence_complete == b.evidence_complete &&
	       a.owner_matches == b.owner_matches &&
	       a.page_array_address == b.page_array_address &&
	       a.page_array_count == b.page_array_count &&
	       a.descriptor_address == b.descriptor_address &&
	       a.descriptor_value == b.descriptor_value &&
	       a.descriptor_in_htab == b.descriptor_in_htab &&
	       a.descriptor_pte0_address == b.descriptor_pte0_address &&
	       a.logical_page == b.logical_page &&
	       a.mapping_generation == b.mapping_generation &&
	       a.first_pa == b.first_pa && a.last_pa == b.last_pa;
}

static bool candidate_equal(const TranslationEvidenceCandidate &a,
	                        const TranslationEvidenceCandidate &b)
{
	return common_equal(a.common, b.common) && a.route == b.route &&
	       a.bat.present == b.bat.present &&
	       a.bat.instruction_bank == b.bat.instruction_bank &&
	       a.bat.pair == b.bat.pair && a.bat.upper == b.bat.upper &&
	       a.bat.lower == b.bat.lower && a.pte.present == b.pte.present &&
	       a.pte.pte0_address == b.pte.pte0_address &&
	       a.pte.pte1_address == b.pte.pte1_address &&
	       a.pte.pte0 == b.pte.pte0 && a.pte.pte1 == b.pte.pte1 &&
	       a.pte.requested_rc_delta == b.pte.requested_rc_delta &&
	       inverse_equal(a.inverse, b.inverse);
}

static bool candidate_matches_walk(
	const TranslationEvidenceCandidate &candidate,
	const paged_mmu_arch_state_t &state,
	const paged_mmu_instruction_walk_t &walk)
{
	if (candidate.common.logical_ea != walk.ea ||
	    candidate.common.resolved_pa != walk.pa ||
	    candidate.common.relevant_sr != walk.relevant_sr ||
	    candidate.common.msr != state.msr ||
	    candidate.common.sdr1 != state.sdr1 ||
	    candidate.common.mapping_generation != state.mapping_generation ||
	    walk.protection_denied || walk.guarded)
		return false;
	switch (candidate.route) {
	case TranslationRoute::RealModeIdentity:
		return walk.status == PAGED_MMU_INSTRUCTION_RESOLVED_REAL &&
		       walk.ea == walk.pa;
	case TranslationRoute::Bat:
		return walk.status == PAGED_MMU_INSTRUCTION_RESOLVED_BAT &&
		       candidate.bat.present && candidate.bat.instruction_bank &&
		       candidate.bat.pair == walk.bat_pair &&
		       candidate.bat.upper == walk.bat_upper &&
		       candidate.bat.lower == walk.bat_lower;
	case TranslationRoute::Pte:
		return walk.status == PAGED_MMU_INSTRUCTION_RESOLVED_PTE &&
		       candidate.pte.present &&
		       candidate.pte.pte0_address == walk.pte0_address &&
		       candidate.pte.pte1_address == walk.pte1_address &&
		       candidate.pte.pte0 == walk.pte0 &&
		       (candidate.pte.pte1 |
		        candidate.pte.requested_rc_delta) == walk.pte1;
	case TranslationRoute::Unresolved:
		return false;
	}
	return false;
}

static bool capture_endpoint(uint32_t pa,
	                         GuestDataMmuReadableMemorySpanReceipt *out_receipt)
{
	if (!out_receipt)
		return false;
	const GuestDataMmuMemorySpanStatus status =
		guest_data_mmu_live_capture_readable_memory_span(pa, 4u, out_receipt);
	return status == GuestDataMmuMemorySpanStatus::Resolved &&
	       (out_receipt->kind() == GuestDataMmuMemoryKind::Ram ||
	        out_receipt->kind() == GuestDataMmuMemoryKind::Rom) &&
	       out_receipt->pa() == pa && out_receipt->length() == 4u &&
	       guest_data_mmu_live_readable_memory_span_current(out_receipt);
}

static bool read_endpoint_current(
	const GuestDataMmuReadableMemorySpanReceipt &receipt,
	uint32_t *out_opcode)
{
	if (!out_opcode)
		return false;
	/* #1151 BC: the leading revalidation is immediately followed by
	 * read_be32_memory_span, whose FIRST act is the identical call on the
	 * identical receipt, with nothing between them that can change the answer.
	 * The bracket that carries the freshness guarantee is the pair AROUND the
	 * byte load (read_be32_memory_span's internal check, then the trailing
	 * check here); that pair is preserved exactly. */
	if (!guest_data_mmu_live_span_once_enabled() &&
	    !guest_data_mmu_live_readable_memory_span_current(&receipt))
		return false;
	return guest_data_mmu_live_read_be32_memory_span(&receipt, out_opcode) &&
	       guest_data_mmu_live_readable_memory_span_current(&receipt);
}

static VmInstructionRealmReceipt classify_instruction_realm(
	uint32_t ea, bool stable_miss = false)
{
	const bool sealed_v27 = RomCompatIsV0227();
	const bool sealed_v28 = RomCompatIsV0228();
	VmInstructionRealmRequest request = {
		ea, 4u, ROMBase, 0x00400000u,
		sealed_v27, sealed_v28, ns_m18_vm_shadow_active_flag != 0,
		stable_miss, RAMBase, RAMSize,
		ns_host_rom_area_size, ns_host_thunk_base, ns_host_thunk_size
	};
	return VmInstructionRealmClassify(request);
}

static bool rom_receipt_equal(const VmInstructionRealmReceipt &a,
	                          const VmInstructionRealmReceipt &b)
{
	return a.kind == b.kind && a.ea == b.ea && a.endpoint == b.endpoint &&
	       a.rom_base == b.rom_base && a.rom_size == b.rom_size &&
	       a.ram_base == b.ram_base && a.ram_size == b.ram_size &&
	       a.shadow_active == b.shadow_active &&
	       a.family == b.family && a.endpoint_limit == b.endpoint_limit;
}

static bool read_rom_word_current(const VmInstructionRealmReceipt &receipt,
	                              uint32_t *out_opcode)
{
	if (!out_opcode || !ROMBaseHost ||
	    receipt.kind != VM_INSTRUCTION_SEALED_ROM_DIRECT ||
	    !rom_receipt_equal(receipt, classify_instruction_realm(receipt.ea)) ||
	    receipt.endpoint_limit < 4u ||
	    receipt.endpoint > receipt.endpoint_limit - 4u)
		return false;
	const uint8_t *p = ROMBaseHost + receipt.endpoint;
	*out_opcode = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	              ((uint32_t)p[2] << 8) | (uint32_t)p[3];
	return rom_receipt_equal(receipt, classify_instruction_realm(receipt.ea));
}

static bool close_rom_probe(uint32_t ea, ProbeRecord *out_record)
{
	if (!out_record || !s_active.active || !live_pair_current(s_active))
		return false;
	const VmInstructionRealmReceipt first = classify_instruction_realm(ea);
	if (first.kind != VM_INSTRUCTION_SEALED_ROM_DIRECT)
		return false;
	uint32_t opcode = 0;
	if (!read_rom_word_current(first, &opcode) || !live_pair_current(s_active))
		return false;
	uint32_t final_opcode = 0;
	const VmInstructionRealmReceipt final_receipt =
		classify_instruction_realm(ea);
	if (!rom_receipt_equal(first, final_receipt) ||
	    !read_rom_word_current(final_receipt, &final_opcode) ||
	    final_opcode != opcode)
		return false;
	ProbeRecord record;
	record.present = true;
	record.kind = RecordKind::RomWord;
	record.ea = ea;
	record.rom_receipt = final_receipt;
	record.opcode = opcode;
	*out_record = record;
	return true;
}

static bool walk_once(const GuestDataMmuCpuSnapshot &,
	                  const paged_mmu_arch_state_t &, uint32_t,
	                  paged_mmu_instruction_walk_t *, bool check_pair = true);
static bool walk_once(const ActiveSession &, uint32_t,
	                  paged_mmu_instruction_walk_t *, bool check_pair = true);
static bool session_bracketed(void);

static bool close_ram_miss_probe(uint32_t ea, ProbeRecord *out_record)
{
	if (!out_record || !s_active.active || !live_pair_current(s_active))
		return false;
	paged_mmu_instruction_walk_t first, second;
	/* Opening check above, closing live_pair_current below: bracketed. */
	const bool per_walk_pair = !session_bracketed();
	if (!walk_once(s_active, ea, &first, per_walk_pair) ||
	    first.status != PAGED_MMU_INSTRUCTION_TRANSLATION_MISS ||
	    !walk_once(s_active, ea, &second, per_walk_pair) ||
	    !same_walk(first, second))
		return false;
	const VmInstructionRealmReceipt realm = classify_instruction_realm(ea, true);
	GuestDataMmuReadableMemorySpanReceipt endpoint;
	uint32_t opcode = 0;
	if (realm.kind != VM_INSTRUCTION_MAIN_RAM_MISS_DIRECT ||
	    !capture_endpoint(ea, &endpoint) ||
	    endpoint.kind() != GuestDataMmuMemoryKind::Ram ||
	    endpoint.pa() != ea || endpoint.length() != 4u ||
	    !read_endpoint_current(endpoint, &opcode) || !live_pair_current(s_active))
		return false;
	ProbeRecord record;
	record.present = true;
	record.kind = RecordKind::RamMissWord;
	record.ea = ea;
	record.walk = second;
	record.endpoint_present = true;
	record.endpoint = endpoint;
	record.rom_receipt = realm;
	record.opcode = opcode;
	*out_record = record;
	return true;
}

static bool walk_once(const GuestDataMmuCpuSnapshot &cpu,
	                  const paged_mmu_arch_state_t &pml, uint32_t ea,
	                  paged_mmu_instruction_walk_t *out_walk, bool check_pair)
{
	/* The walk itself uses the SNAPSHOT (cpu.state), never live registers;
	 * the pair check only proves live == snapshot at this instant. A caller
	 * passing check_pair=false must bracket the whole certification with a
	 * full live_pair_current() afterwards (see NS_IJIT_BRACKET_CERT). */
	if (!out_walk || (check_pair && !live_pair_current(cpu, pml)))
		return false;
	const paged_mmu_instruction_walk_status_t status =
		paged_mmu_walk_instruction(&cpu.state, ea,
		                           live_read_phys_be32, 0, out_walk);
	return status != PAGED_MMU_INSTRUCTION_INVALID_ARGUMENT &&
	       status != PAGED_MMU_INSTRUCTION_BACKEND_FAILURE;
}

static bool walk_once(const ActiveSession &active, uint32_t ea,
	                  paged_mmu_instruction_walk_t *out_walk, bool check_pair)
{
	return walk_once(active.cpu, active.pml, ea, out_walk, check_pair);
}

/* #1164 fresh-session bracket: the same NS_IJIT_BRACKET_CERT flag. Inside one
 * probe (or one finalize) nothing can change CPU/PML state: walks run on the
 * session snapshot and PTE/opcode reads have no register side effects. So
 * the per-walk live-pair checks between the probe's opening and closing checks
 * refuse nothing that the closing check does not also refuse. Every walk and
 * every endpoint read still happens, in the same order, so the triple-walk
 * TOCTOU sandwich around the endpoint capture is unchanged. */
static bool session_bracketed(void)
{
	return guest_instruction_jit_live_bracket_cert_enabled();
}

/* #1366 -- the extended seals must not hijack a live guest mapping.
 *
 * [rom_base, +ROM file) is the long-standing seal and is left exactly as it
 * was.  The two ranges #1366 adds -- the ROM patch/mirror band and SheepMem --
 * cover addresses the guest is not supposed to have any opinion about, so
 * honour them only while its own walk AGREES: a translation miss (it has no
 * mapping, which is the whole reason our callback faulted) or an identity
 * resolution (it maps the same bytes we would read).  Any other answer means
 * the guest really does map that EA, and reading host bytes there would
 * silently give its code OUR thunk -- undetectable from a fault counter.  In
 * that case decline the seal and let the architectural route answer, exactly
 * as before this change.
 *
 * The census is the in-band measurement I1358 §5 / I1366 §8 asked for: it
 * names WHICH of the five walk statuses the fetch gets, which is what decides
 * whether sealing was the right treatment at all. */
static uint64_t s_extended_seal_agree[6];
static uint64_t s_extended_seal_decline;

static const char *walk_status_name(paged_mmu_instruction_walk_status_t s)
{
	switch (s) {
	case PAGED_MMU_INSTRUCTION_RESOLVED_REAL: return "RESOLVED_REAL";
	case PAGED_MMU_INSTRUCTION_RESOLVED_BAT:  return "RESOLVED_BAT";
	case PAGED_MMU_INSTRUCTION_RESOLVED_PTE:  return "RESOLVED_PTE";
	case PAGED_MMU_INSTRUCTION_TRANSLATION_MISS: return "TRANSLATION_MISS";
	case PAGED_MMU_INSTRUCTION_PROTECTION:    return "PROTECTION";
	case PAGED_MMU_INSTRUCTION_NO_EXECUTE:    return "NO_EXECUTE";
	case PAGED_MMU_INSTRUCTION_DIRECT_STORE:  return "DIRECT_STORE";
	case PAGED_MMU_INSTRUCTION_GUARDED:       return "GUARDED";
	default: return "OTHER";
	}
}

static bool realm_is_extended_seal(const VmInstructionRealmReceipt &realm)
{
	return realm.kind == VM_INSTRUCTION_SEALED_ROM_DIRECT &&
	       realm.endpoint >= realm.rom_size;
}

/* ------------------------------------------------------------------------
 * #1366 E3-A -- the guest's own opinion about 0x50000000, dumped ONCE.
 *
 * WHY: every claim in this area ("the guest never maps our fabricated
 * region", "the ROM seal's V=P assumption holds") is an inference from a
 * per-EA walk STATUS.  The BAT/SR/SDR1 triple is the guest's actual
 * translation policy for the whole band, and it has never been printed.  In
 * plain terms: a per-address miss cannot distinguish "the guest deliberately
 * covers 0x5xxxxxxx with a BAT that happens not to include this page" from
 * "the guest has no opinion about this address space at all", and those two
 * imply opposite treatments for the region.
 *
 * Default-OFF and one-shot: it fires on the first walk the extended seal
 * performs, which is the first VM-on fetch into SheepMem or the patch band.
 * ------------------------------------------------------------------------ */
static ns_instrument::Arming s_bat_census_arm(
	"NS_VM_BAT_CENSUS",
	"a VM-on instruction fetch reaches the extended seal with a live "
	"CPU/PML pair (i.e. the shadow is published and the seal is declared)");

static bool bat_census_requested(void)
{
	static int requested = -1;
	if (requested < 0) {
		const char *value = getenv("NS_VM_BAT_CENSUS");
		requested = value && strcmp(value, "1") == 0 ? 1 : 0;
		s_bat_census_arm.request(requested != 0);
		if (!requested)
			s_bat_census_arm.emit(stderr);
	}
	return requested != 0;
}

/* Decode one BAT pair the way the 32-bit PowerPC MMU does, so the reader does
 * not have to.  BEPI = upper[0:14], BL = upper[19:29], Vs/Vp = upper[30:31],
 * BRPN = lower[0:14].  The block length is (BL+1) * 128 KB. */
static void bat_census_line(const char *kind, unsigned pair, uint32_t upper,
	                        uint32_t lower, uint32_t probe_ea)
{
	const uint32_t bl = (upper >> 2) & 0x7ffu;
	const uint64_t len = (uint64_t)(bl + 1u) << 17;
	const uint32_t bepi = upper & 0xfffe0000u;
	const uint32_t brpn = lower & 0xfffe0000u;
	const unsigned vs = (upper >> 1) & 1u, vp = upper & 1u;
	const bool covers = (vs || vp) &&
		((uint64_t)probe_ea >= bepi && (uint64_t)probe_ea < (uint64_t)bepi + len);
	fprintf(stderr, "[VM-BAT-CENSUS] %s%u upper=%08x lower=%08x "
	        "ea=%08x..%08x pa=%08x Vs=%u Vp=%u wimg=%x pp=%u covers_%08x=%s\n",
	        kind, pair, upper, lower, bepi,
	        (uint32_t)(bepi + len - 1u), brpn, vs, vp,
	        (unsigned)((lower >> 3) & 0xfu), (unsigned)(lower & 3u),
	        probe_ea, covers ? "YES" : "no");
}

static void bat_census_dump_once(uint32_t probe_ea)
{
	static bool done;
	if (done || !bat_census_requested())
		return;
	done = true;
	s_bat_census_arm.arm();
	const paged_mmu_arch_state_t &s = s_active.pml;
	fprintf(stderr, "[VM-BAT-CENSUS] probe_ea=%08x msr=%08x (IR=%u DR=%u PR=%u) "
	        "sdr1=%08x\n", probe_ea, s.msr, (unsigned)((s.msr >> 5) & 1u),
	        (unsigned)((s.msr >> 4) & 1u), (unsigned)((s.msr >> 14) & 1u), s.sdr1);
	/* paged_mmu_arch_state_t::bat[] is IBAT0U,IBAT0L..IBAT3L then DBAT0U.. */
	for (unsigned i = 0; i < 4; ++i)
		bat_census_line("IBAT", i, s.bat[i * 2], s.bat[i * 2 + 1], probe_ea);
	for (unsigned i = 0; i < 4; ++i)
		bat_census_line("DBAT", i, s.bat[8 + i * 2], s.bat[8 + i * 2 + 1],
		                probe_ea);
	fprintf(stderr, "[VM-BAT-CENSUS] sr[%u]=%08x (the segment holding %08x)\n",
	        (unsigned)(probe_ea >> 28), s.sr[probe_ea >> 28], probe_ea);
	fflush(stderr);
}

/* ------------------------------------------------------------------------
 * #1371 / #1366 E3-B -- OBSERVE-ONLY agreement census for the base ROM seal.
 *
 * WHY: SEALED_ROM_DIRECT reads ROMBaseHost + (ea - ROMBase) with no walk at
 * all -- an unchecked V=P assumption on the most-travelled path in the
 * emulator, while the newest seals above are the carefully guarded ones.  In
 * plain terms: if the guest ever maps a ROM-band EA somewhere else, we are
 * feeding its code OUR bytes and no counter would show it.
 *
 * Strictly observational: the return value is discarded and the seal's
 * behaviour is byte-identical whether or not this is armed.  #1371 requires
 * exactly this before anyone enforces the check.
 *
 * SAMPLED, and it says so.  The base ROM seal runs on every instruction fetch
 * in the ROM band; a full HTAB walk on each one makes the boot too slow to
 * reach the window the question is about.  The first kUnsampled decisions are
 * walked unsampled, then one in kStride.  A PA!=EA that only ever occurs in a
 * skipped decision would be missed -- that limit is reported with the count.
 * ------------------------------------------------------------------------ */
enum { kRomSealUnsampled = 200000u, kRomSealStride = 4096u };

static ns_instrument::Arming s_rom_seal_arm(
	"NS_ROM_SEAL_OBSERVE",
	"a base-ROM-band instruction fetch takes SEALED_ROM_DIRECT with a live "
	"CPU/PML pair");
/* The hits are DISAGREEMENTS (PA != EA); the witness is base-ROM seal
 * decisions actually walked.  A zero disagreement count means nothing at all
 * unless the witness is non-zero, which is the whole point of Measure. */
static ns_instrument::Measure s_rom_seal_measure(
	"NS_ROM_SEAL_OBSERVE", "base-ROM seal decisions where the guest's own walk "
	"resolved to a DIFFERENT physical address",
	"base-ROM seal decisions walked");
static uint64_t s_rom_seal_bucket[10];  /* indexed by walk status (0..9) */
static uint64_t s_rom_seal_decisions;   /* every decision, walked or skipped */
static uint64_t s_rom_seal_walk_failed;
static uint32_t s_rom_seal_first_mismatch_ea;
static uint32_t s_rom_seal_first_mismatch_pa;

static bool rom_seal_observe_requested(void)
{
	static int requested = -1;
	if (requested < 0) {
		const char *value = getenv("NS_ROM_SEAL_OBSERVE");
		requested = value && strcmp(value, "1") == 0 ? 1 : 0;
		s_rom_seal_arm.request(requested != 0);
		if (!requested)
			s_rom_seal_arm.emit(stderr);
	}
	return requested != 0;
}

static void rom_seal_observe_report(void)
{
	if (!rom_seal_observe_requested())
		return;
	char line[512];
	s_rom_seal_measure.render(line, sizeof line, "[ROM-SEAL-OBSERVE] PA!=EA");
	fprintf(stderr, "%s\n", line);
	fprintf(stderr, "[ROM-SEAL-OBSERVE] decisions=%llu walked=%llu "
	        "skipped_by_sampling=%llu walk_failed=%llu "
	        "MISS=%llu BAT=%llu PTE=%llu REAL=%llu PROT=%llu NOEXEC=%llu "
	        "DIRECT=%llu GUARDED=%llu first_mismatch ea=%08x pa=%08x\n",
	        (unsigned long long)s_rom_seal_decisions,
	        (unsigned long long)s_rom_seal_measure.witness_count(),
	        (unsigned long long)(s_rom_seal_decisions -
	                             s_rom_seal_measure.witness_count()),
	        (unsigned long long)s_rom_seal_walk_failed,
	        (unsigned long long)s_rom_seal_bucket[
	            PAGED_MMU_INSTRUCTION_TRANSLATION_MISS],
	        (unsigned long long)s_rom_seal_bucket[
	            PAGED_MMU_INSTRUCTION_RESOLVED_BAT],
	        (unsigned long long)s_rom_seal_bucket[
	            PAGED_MMU_INSTRUCTION_RESOLVED_PTE],
	        (unsigned long long)s_rom_seal_bucket[
	            PAGED_MMU_INSTRUCTION_RESOLVED_REAL],
	        (unsigned long long)s_rom_seal_bucket[PAGED_MMU_INSTRUCTION_PROTECTION],
	        (unsigned long long)s_rom_seal_bucket[PAGED_MMU_INSTRUCTION_NO_EXECUTE],
	        (unsigned long long)s_rom_seal_bucket[PAGED_MMU_INSTRUCTION_DIRECT_STORE],
	        (unsigned long long)s_rom_seal_bucket[PAGED_MMU_INSTRUCTION_GUARDED],
	        s_rom_seal_first_mismatch_ea, s_rom_seal_first_mismatch_pa);
	fprintf(stderr, "[HOST-EXEC-SEAL] extended: agree_miss=%llu "
	        "agree_identity=%llu declined=%llu\n",
	        (unsigned long long)s_extended_seal_agree[0],
	        (unsigned long long)s_extended_seal_agree[1],
	        (unsigned long long)s_extended_seal_decline);
	fflush(stderr);
}

/* Requires an already-captured live pair (s_active.cpu / s_active.pml). */
static void rom_seal_observe(const VmInstructionRealmReceipt &realm, uint32_t ea)
{
	if (realm.kind != VM_INSTRUCTION_SEALED_ROM_DIRECT ||
	    realm_is_extended_seal(realm) || !rom_seal_observe_requested())
		return;
	/* Registration and the ARMED receipt happen in i1366_receipts_register();
	 * this only records that the lane was actually reached. */
	s_rom_seal_arm.arm();
	const uint64_t n = ++s_rom_seal_decisions;
	if (n > kRomSealUnsampled && (n % kRomSealStride) != 0)
		return;
	paged_mmu_instruction_walk_t walk;
	if (!walk_once(s_active, ea, &walk)) {
		++s_rom_seal_walk_failed;
		return;
	}
	s_rom_seal_measure.witnessed();
	if ((unsigned)walk.status < 10u)
		++s_rom_seal_bucket[(unsigned)walk.status];
	if (resolved_status(walk.status) && walk.pa != ea) {
		s_rom_seal_measure.hit();
		if (!s_rom_seal_first_mismatch_ea) {
			s_rom_seal_first_mismatch_ea = ea;
			s_rom_seal_first_mismatch_pa = walk.pa;
			fprintf(stderr, "[ROM-SEAL-OBSERVE] PA!=EA ea=%08x pa=%08x walk=%s "
			        "-- the long-standing ROM seal would read HOST bytes for an "
			        "EA the guest maps elsewhere (#1371)\n",
			        ea, walk.pa, walk_status_name(walk.status));
			fflush(stderr);
		}
	}
}

/* Requires an already-captured live pair (s_active.cpu / s_active.pml). */
static bool extended_seal_agrees(const VmInstructionRealmReceipt &realm,
	                             uint32_t ea)
{
	if (!realm_is_extended_seal(realm))
		return true;
	bat_census_dump_once(ea);
	paged_mmu_instruction_walk_t walk;
	if (!walk_once(s_active, ea, &walk))
		return false;
	const bool agrees =
		walk.status == PAGED_MMU_INSTRUCTION_TRANSLATION_MISS ||
		(resolved_status(walk.status) && walk.pa == ea);
	static uint32_t reported_pc;
	if (agrees) {
		const unsigned slot =
			walk.status == PAGED_MMU_INSTRUCTION_TRANSLATION_MISS ? 0u : 1u;
		if (++s_extended_seal_agree[slot] == 1u) {
			fprintf(stderr, "[HOST-EXEC-SEAL] honoured ea=%08x walk=%s pa=%08x\n",
			        ea, walk_status_name(walk.status), walk.pa);
			fflush(stderr);
		}
		return true;
	}
	++s_extended_seal_decline;
	if (reported_pc != ea) {
		reported_pc = ea;
		fprintf(stderr, "[HOST-EXEC-SEAL] DECLINED ea=%08x walk=%s pa=%08x "
		        "-- the guest maps this EA; the architectural route answers\n",
		        ea, walk_status_name(walk.status), walk.pa);
		fflush(stderr);
	}
	return false;
}

static bool record_current(const GuestDataMmuCpuSnapshot &cpu,
	                       const paged_mmu_arch_state_t &pml,
	                       const ProbeRecord &record, bool check_pair = true)
{
	/* check_pair=false is legal ONLY inside a certification that ends with a
	 * full live_pair_current(cpu, pml) (NS_IJIT_BRACKET_CERT). */
	if (record.kind == RecordKind::RomBoundary &&
	    record.rom_receipt.kind == VM_INSTRUCTION_CANONICAL) {
		const bool ok = record.present &&
		       (!check_pair || live_pair_current(cpu, pml)) &&
		       rom_receipt_equal(record.rom_receipt,
		                         classify_instruction_realm(record.ea));
		if (!ok) s_cert_fail = CertFail::Rom;
		return ok;
	}
	if (record.kind == RecordKind::RomWord ||
	    record.kind == RecordKind::RomBoundary) {
		uint32_t opcode = 0;
		const bool ok = record.present &&
		       (!check_pair || live_pair_current(cpu, pml)) &&
		       read_rom_word_current(record.rom_receipt, &opcode) &&
		       opcode == record.opcode;
		if (!ok) s_cert_fail = CertFail::Rom;
		return ok;
	}
	if (record.kind == RecordKind::RamMissWord) {
		paged_mmu_instruction_walk_t walk;
		uint32_t opcode = 0;
		/* walk_once begins with the identical live-pair check. Nothing between
		 * these expressions can change CPU/PML state, so checking twice only
		 * repeats a full snapshot before the same walk. Keep walk_once's check:
		 * stale registers must still refuse the hit before any guest PTE read. */
		const bool ok = record.present &&
		       walk_once(cpu, pml, record.ea, &walk, check_pair) &&
		       walk.status == PAGED_MMU_INSTRUCTION_TRANSLATION_MISS &&
		       same_walk(record.walk, walk) &&
		       rom_receipt_equal(record.rom_receipt,
		                         classify_instruction_realm(record.ea, true)) &&
		       read_endpoint_current(record.endpoint, &opcode) &&
		       opcode == record.opcode;
		if (!ok) s_cert_fail = CertFail::RamMiss;
		return ok;
	}
	paged_mmu_instruction_walk_t walk;
	if (!record.present ||
	    !walk_once(cpu, pml, record.ea, &walk, check_pair)) {
		s_cert_fail = CertFail::WalkPair;
		return false;
	}
	if (!same_walk(record.walk, walk)) {
		s_cert_fail = CertFail::WalkChanged; /* translation (incl. PTE words) moved */
		return false;
	}
	if (!record.endpoint_present) {
		const bool ok = architectural_fault_status(walk.status);
		if (!ok) s_cert_fail = CertFail::Fault;
		return ok;
	}
	uint32_t opcode = 0;
	const bool ok = resolved_status(walk.status) &&
	       read_endpoint_current(record.endpoint, &opcode) &&
	       opcode == record.opcode;
	if (!ok) s_cert_fail = CertFail::Endpoint; /* bytes changed or endpoint not current */
	return ok;
}

static bool record_current(const ActiveSession &active, const ProbeRecord &record,
	                       bool check_pair = true)
{
	return record_current(active.cpu, active.pml, record, check_pair);
}

static bool close_probe(uint32_t ea, ProbeRecord *out_record)
{
	if (!out_record || !s_active.active || !live_pair_current(s_active))
		return false;

	const bool per_walk_pair = !session_bracketed();
	paged_mmu_instruction_walk_t first;
	if (!walk_once(s_active, ea, &first, per_walk_pair))
		return false;

	GuestDataMmuReadableMemorySpanReceipt endpoint;
	const bool resolved = resolved_status(first.status);
	uint32_t opcode = 0;
	if (resolved) {
		if (!capture_endpoint(first.pa, &endpoint))
			return false;
	} else if (!architectural_fault_status(first.status)) {
		return false;
	}

	paged_mmu_instruction_walk_t second;
	if (!walk_once(s_active, ea, &second, per_walk_pair) ||
	    !same_walk(first, second))
		return false;
	if (resolved && !read_endpoint_current(endpoint, &opcode))
		return false;

	paged_mmu_instruction_walk_t final_walk;
	if (!walk_once(s_active, ea, &final_walk, per_walk_pair) ||
	    !same_walk(second, final_walk))
		return false;
	if (resolved) {
		uint32_t final_opcode = 0;
		if (!read_endpoint_current(endpoint, &final_opcode) ||
		    final_opcode != opcode)
			return false;
	}

	/* Bracketed: the closing capture that stands in for the skipped
	 * per-walk checks. Any CPU/PML change during this probe refuses it. */
	if (!per_walk_pair && !live_pair_current(s_active))
		return false;

	ProbeRecord record;
	record.present = true;
	record.ea = ea;
	record.walk = final_walk;
	record.endpoint_present = resolved;
	if (resolved) {
		record.endpoint = endpoint;
		record.opcode = opcode;
	}
	*out_record = record;
	return true;
}

static bool valid_completed_entry(const GuestIsiLiveOutcome &outcome,
	                              uint32_t pc)
{
	if (outcome.status() != GuestIsiLiveOutcomeStatus::Completed ||
	    outcome.reject_cause() != GuestIsiLiveRejectCause::None ||
	    !outcome.has_transaction_result() || outcome.has_delivery_plan())
		return false;
	const InstructionTransactionResult &result = outcome.transaction_result();
	if (result.status != InstructionTransactionStatus::Completed ||
	    result.fault != InstructionFaultCause::None ||
	    result.reject != InstructionRejectCause::None ||
	    result.fault_ea != pc || !result.candidate_present ||
	    result.candidate.common.logical_ea != pc ||
	    result.candidate.common.source.bits() != pc ||
	    validate_translation_evidence_candidate(result.candidate) !=
	        WitnessValidation::StructurallyComplete ||
	    !result.witness.authenticated() ||
	    result.witness.source() != result.candidate.common.source ||
	    !result.witness.untrusted_candidate_present() ||
	    result.witness.structural_validation() !=
	        WitnessValidation::StructurallyComplete)
		return false;
	return candidate_equal(
		result.candidate, result.witness.untrusted_candidate());
}

static bool valid_fault_entry(const GuestIsiLiveOutcome &outcome,
	                          uint32_t pc)
{
	if (outcome.status() != GuestIsiLiveOutcomeStatus::FaultPrepared ||
	    outcome.reject_cause() != GuestIsiLiveRejectCause::None ||
	    !outcome.has_transaction_result() || !outcome.has_delivery_plan() ||
	    !outcome.delivery_plan().staged() ||
	    outcome.delivery_plan().srr0() != pc)
		return false;
	const InstructionTransactionResult &result = outcome.transaction_result();
	return result.status == InstructionTransactionStatus::ArchitecturalFault &&
	       result.fault != InstructionFaultCause::None &&
	       result.reject == InstructionRejectCause::None &&
	       result.fault_ea == pc && result.opcode == 0 &&
	       !result.candidate_present && !result.witness.authenticated();
}

static GuestInstructionJitLiveProbeStatus terminal_probe(
	GuestInstructionJitLiveProbeStatus status)
{
	s_active.stopped = true;
	s_active.terminal_probe = status;
	return status;
}

static bool begin_trace_enabled()
{
	static int enabled = -1;
	if (enabled < 0) {
		const char *value = getenv("NS_GUEST_IJIT_BEGIN_TRACE");
		enabled = value && strcmp(value, "1") == 0 ? 1 : 0;
	}
	return enabled != 0;
}

static void trace_fatal_begin(uint32_t pc, const char *predicate)
{
	if (!begin_trace_enabled())
		return;
	/* This receipt names the authority predicate that refused entry.  It does
	 * not recover through another reader: the caller still terminates fail-closed. */
	fprintf(stderr, "[GUEST-IJIT-BEGIN] fatal pc=%08x predicate=%s\n", pc,
		predicate);
	fflush(stderr);
}

static void trace_fatal_fetch_outcome(uint32_t pc,
	GuestIsiLiveOutcomeStatus status, GuestIsiLiveRejectCause reject)
{
	if (!begin_trace_enabled())
		return;
	/* Status and reject are sealed outcome enums, not a synthesized fault or
	 * a writable translation result.  They distinguish a route refusal from a
	 * transaction/post-transaction failure before the mandatory fail-close. */
	fprintf(stderr,
		"[GUEST-IJIT-BEGIN] fatal pc=%08x predicate=fetch-outcome status=%u reject=%u\n",
		pc, (unsigned)status, (unsigned)reject);
	fflush(stderr);
}

} // anonymous namespace

bool guest_instruction_jit_live_real_chain_census_enabled(void)
{
	return real_chain_census_enabled_impl();
}

void guest_instruction_jit_live_real_chain_entry(uint32_t pc)
{
	real_chain_entry_impl(pc);
}

void guest_instruction_jit_live_real_chain_exit(uint32_t next_pc,
	uint32_t spcflags_before_service)
{
	real_chain_exit_impl(next_pc, spcflags_before_service);
}

void guest_instruction_jit_live_real_chain_leave(void)
{
	real_chain_leave_impl();
}

void guest_instruction_jit_live_real_chain_census(
	GuestInstructionJitRealChainCensus *out)
{
	real_chain_census_impl(out);
}

/* Emit both #1366 instruments' arming receipts, and register the ROM-seal
 * report, from a site that runs on every arm.  Calling the *_requested()
 * gates is what resolves them: each emits its own NOT-REQUESTED line when the
 * answer is no. */
static void i1366_arm_receipts(void)
{
	/* Emitted at END of run, so the state is the FINAL one: ARMED if the lane
	 * really ran, NO RECEIPT if the gate was asked for and the lane never
	 * executed.  Emitting eagerly at registration would print NO RECEIPT on
	 * every run including the good ones. */
	s_bat_census_arm.emit(stderr);
	s_rom_seal_arm.emit(stderr);
	fflush(stderr);
}

static void i1366_receipts_register(void)
{
	const bool bat = bat_census_requested();
	const bool seal = rom_seal_observe_requested();
	if (bat || seal)
		NSExitDumpRegisterNamed("i1366_arm_receipts", i1366_arm_receipts);
	if (seal)
		NSExitDumpRegisterNamed("rom_seal_observe_report",
		                        rom_seal_observe_report);
	fflush(stderr);
}


bool guest_instruction_jit_live_set_observer_stop(
	GuestInstructionJitLiveSession *session, uint32_t stop_before_pc)
{
	if (!session || stop_before_pc == 0 || (stop_before_pc & 3u) != 0 ||
	    !s_active.active || session->token_ == 0 ||
	    session->token_ != s_active.token ||
	    session->entry_status_ != GuestInstructionJitLiveEntryStatus::EntryCompleted ||
	    s_active.entry_status != GuestInstructionJitLiveEntryStatus::EntryCompleted ||
	    stop_before_pc == session->entry_pc_ || s_active.delivered != 0)
		return false;
	s_active.observer_stop_pc = stop_before_pc;
	return true;
}

GuestInstructionJitLiveSession guest_instruction_jit_live_begin(void)
{
	clear_active();
	const uint64_t token = next_token();
	s_active.active = true;
	s_active.token = token;

	const GuestIsiLiveOutcome no_outcome;
	if (!guest_instruction_jit_live_route_enabled()) {
		s_active.entry_status = GuestInstructionJitLiveEntryStatus::Rejected;
		return GuestInstructionJitLiveSession(
			token, s_active.entry_status, 0, false, no_outcome);
	}

	GuestDataMmuCpuSnapshot before;
	if (!guest_data_mmu_live_capture_cpu_snapshot(&before) ||
	    before.owner_cookie == 0 || before.scope_serial == 0 ||
	    (before.pc & 3u) != 0) {
		s_active.entry_status = GuestInstructionJitLiveEntryStatus::Rejected;
		return GuestInstructionJitLiveSession(
			token, s_active.entry_status, 0, false, no_outcome);
	}
	s_active.entry_pc = before.pc;
	/* Arm before the Ready-only path so a well-formed entry fault/reject can be
	 * retained as raw evidence without minting execution authority. */
	ledger_begin_session(before);

	/* A committed exact-ROM family owns a stable host endpoint independently of
	 * the live MMU.  This route deliberately performs no walker transaction: it
	 * cannot set PTE R or stage ISI, and every word is revalidated at finalize. */
	const VmInstructionRealmReceipt entry_realm =
		classify_instruction_realm(before.pc);
	if (entry_realm.kind == VM_INSTRUCTION_FATAL) {
		ledger_feed_failure(before, before.pc, NULL, NS_CHRP_ACCESS_LOCAL_REALM);
			trace_fatal_begin(before.pc, "realm");
		s_active.entry_status = GuestInstructionJitLiveEntryStatus::Fatal;
		return GuestInstructionJitLiveSession(
			token, s_active.entry_status, before.pc, false, no_outcome);
	}
	/* #1366: an extended seal (ROM patch band, SheepMem) must first AGREE with
	 * the guest's own walk. Declining is deliberately NOT fatal -- it means the
	 * canonical architectural route below answers, exactly as it did before
	 * #1366 -- so this is a condition on taking the branch, not a failure
	 * inside it. The walk needs the live pair, which the branch re-captures
	 * under its own cookie/serial identity checks. */
	const bool take_entry_seal =
		entry_realm.kind == VM_INSTRUCTION_SEALED_ROM_DIRECT &&
		(!realm_is_extended_seal(entry_realm) ||
		 (capture_live_pair(&s_active.cpu, &s_active.pml) &&
		  extended_seal_agrees(entry_realm, before.pc)));
	if (take_entry_seal) {
		if (!capture_live_pair(&s_active.cpu, &s_active.pml) ||
		    s_active.cpu.owner_cookie != before.owner_cookie ||
		    s_active.cpu.scope_serial != before.scope_serial ||
		    s_active.cpu.pc != before.pc) {
			ledger_feed_failure(before, before.pc, NULL, NS_CHRP_ACCESS_LOCAL_SEALED_PAIR);
			trace_fatal_begin(before.pc, "sealed-rom-live-pair");
			s_active.entry_status = GuestInstructionJitLiveEntryStatus::Fatal;
			return GuestInstructionJitLiveSession(
				token, s_active.entry_status, before.pc, false, no_outcome);
		}
		/* #1371 / E3-B: strictly observational, and deliberately placed AFTER
		 * the live-pair capture and identity checks above so its walk runs
		 * under the same authority the seal itself needs.  It cannot change
		 * take_entry_seal -- that decision is already made -- so the boot is
		 * byte-identical in behaviour whether or not the gate is armed. */
		rom_seal_observe(entry_realm, before.pc);
		ProbeRecord entry;
		if (!close_rom_probe(before.pc, &entry) ||
		    !rom_receipt_equal(entry_realm, entry.rom_receipt)) {
			ledger_feed_failure(before, before.pc, NULL, NS_CHRP_ACCESS_LOCAL_SEALED_RECEIPT);
			trace_fatal_begin(before.pc, "sealed-rom-receipt");
			s_active.entry_status = GuestInstructionJitLiveEntryStatus::Fatal;
			return GuestInstructionJitLiveSession(
				token, s_active.entry_status, before.pc, false, no_outcome);
		}
		s_active.records[0] = entry;
		s_active.record_count = 1;
		s_active.entry_status = GuestInstructionJitLiveEntryStatus::EntryCompleted;
		s_active.next_ea = before.pc;
		return GuestInstructionJitLiveSession(
			token, s_active.entry_status, before.pc, false, no_outcome,
			(s_active.cpu.state.msr & 0x10u) == 0);
	}
	const bool sealed_family = RomCompatIsV0227() != RomCompatIsV0228();
	const bool main_ram_word = before.pc >= RAMBase &&
		(uint64_t)before.pc + 4u <= (uint64_t)RAMBase + RAMSize;
	if (sealed_family && ns_m18_vm_shadow_active_flag != 0 && main_ram_word) {
		paged_mmu_instruction_walk_t walk;
		if (!capture_live_pair(&s_active.cpu, &s_active.pml) ||
		    s_active.cpu.owner_cookie != before.owner_cookie ||
		    s_active.cpu.scope_serial != before.scope_serial ||
		    s_active.cpu.pc != before.pc || !walk_once(s_active, before.pc, &walk)) {
			ledger_feed_failure(before, before.pc, NULL, NS_CHRP_ACCESS_LOCAL_SHADOW_PAIR_WALK);
			trace_fatal_begin(before.pc, "shadow-ram-live-pair-or-walk");
			s_active.entry_status = GuestInstructionJitLiveEntryStatus::Fatal;
			return GuestInstructionJitLiveSession(
				token, s_active.entry_status, before.pc, false, no_outcome);
		}
		if (walk.status == PAGED_MMU_INSTRUCTION_TRANSLATION_MISS) {
			ProbeRecord entry;
			if (!close_ram_miss_probe(before.pc, &entry)) {
				ledger_feed_failure(before, before.pc, NULL, NS_CHRP_ACCESS_LOCAL_SHADOW_MISS_RECEIPT);
			trace_fatal_begin(before.pc, "shadow-ram-miss-receipt");
				s_active.entry_status = GuestInstructionJitLiveEntryStatus::Fatal;
				return GuestInstructionJitLiveSession(
					token, s_active.entry_status, before.pc, false, no_outcome);
			}
			s_active.records[0] = entry;
			s_active.record_count = 1;
			s_active.entry_status = GuestInstructionJitLiveEntryStatus::EntryCompleted;
			s_active.next_ea = before.pc;
			return GuestInstructionJitLiveSession(
				token, s_active.entry_status, before.pc, false, no_outcome,
				(s_active.cpu.state.msr & 0x10u) == 0);
		}
	}

	InstructionFetchRequest request;
	request.source = GuestAddress::claim_effective(
		before.pc, AccessIntent::PpcFetch);
	request.kind = AccessKind::PpcInstructionFetch;
	request.width = 4;
	request.byte_order = GuestByteOrder::BigEndian;
	const GuestIsiLiveOutcome outcome = guest_isi_live_execute(request);

	if (outcome.status() == GuestIsiLiveOutcomeStatus::FaultPrepared) {
		s_active.entry_status = valid_fault_entry(outcome, before.pc)
			? GuestInstructionJitLiveEntryStatus::FaultAtEntry
			: GuestInstructionJitLiveEntryStatus::Fatal;
		ledger_feed_failure(before, before.pc, &outcome);
		if (s_active.entry_status == GuestInstructionJitLiveEntryStatus::Fatal)
			trace_fatal_begin(before.pc, "fault-plan");
		return GuestInstructionJitLiveSession(
			token, s_active.entry_status, before.pc, true, outcome);
	}
	if (outcome.status() != GuestIsiLiveOutcomeStatus::Completed) {
		s_active.entry_status =
			outcome.status() == GuestIsiLiveOutcomeStatus::PreflightRejected ||
			outcome.status() == GuestIsiLiveOutcomeStatus::TransactionRejected
				? GuestInstructionJitLiveEntryStatus::Rejected
				: GuestInstructionJitLiveEntryStatus::Fatal;
		ledger_feed_failure(before, before.pc, &outcome);
		if (s_active.entry_status == GuestInstructionJitLiveEntryStatus::Fatal) {
			trace_fatal_fetch_outcome(before.pc, outcome.status(),
				outcome.reject_cause());
		}
		return GuestInstructionJitLiveSession(
			token, s_active.entry_status, before.pc, true, outcome);
	}

	if (!valid_completed_entry(outcome, before.pc) ||
	    !capture_live_pair(&s_active.cpu, &s_active.pml) ||
	    s_active.cpu.owner_cookie != before.owner_cookie ||
	    s_active.cpu.scope_serial != before.scope_serial ||
	    s_active.cpu.pc != before.pc) {
		/* The sealed transaction may already have set PTE R.  Any uncertainty after
		 * it returned Completed is fatal, never a retry through another source. */
		ledger_feed_failure(before, before.pc, NULL, NS_CHRP_ACCESS_LOCAL_COMPLETED_CLOSURE);
		trace_fatal_begin(before.pc, "completed-entry-or-live-pair");
		s_active.entry_status = GuestInstructionJitLiveEntryStatus::Fatal;
		return GuestInstructionJitLiveSession(
			token, s_active.entry_status, before.pc, true, outcome);
	}

	ProbeRecord entry;
	if (!close_probe(before.pc, &entry) || !entry.endpoint_present ||
	    !candidate_matches_walk(
		outcome.transaction_result().candidate, s_active.cpu.state,
		entry.walk) || entry.opcode != outcome.transaction_result().opcode) {
		ledger_feed_failure(before, before.pc, NULL, NS_CHRP_ACCESS_LOCAL_COMPLETED_RECEIPT);
			trace_fatal_begin(before.pc, "completed-entry-receipt");
		s_active.entry_status = GuestInstructionJitLiveEntryStatus::Fatal;
		return GuestInstructionJitLiveSession(
			token, s_active.entry_status, before.pc, true, outcome);
	}
	entry.kind = RecordKind::Word;
	s_active.records[0] = entry;
	s_active.record_count = 1;
	s_active.entry_status = GuestInstructionJitLiveEntryStatus::EntryCompleted;
	s_active.next_ea = before.pc;
	return GuestInstructionJitLiveSession(
		token, s_active.entry_status, before.pc, true, outcome,
		(s_active.cpu.state.msr & 0x10u) == 0);
}

GuestInstructionJitLiveProbeStatus guest_instruction_jit_live_probe(
	void *opaque, uint32_t ea, uint32_t *out_opcode)
{
	GuestInstructionJitLiveSession *session =
		static_cast<GuestInstructionJitLiveSession *>(opaque);
	if (!session || !s_active.active || session->token_ == 0 ||
	    session->token_ != s_active.token ||
	    session->entry_status_ != s_active.entry_status ||
	    session->entry_pc_ != s_active.entry_pc)
		return GuestInstructionJitLiveProbeStatus::Invalid;

	switch (s_active.entry_status) {
	case GuestInstructionJitLiveEntryStatus::FaultAtEntry:
		return ea == s_active.entry_pc
			? GuestInstructionJitLiveProbeStatus::ArchitecturalFaultAtEntry
			: GuestInstructionJitLiveProbeStatus::Rejected;
	case GuestInstructionJitLiveEntryStatus::Rejected:
		return GuestInstructionJitLiveProbeStatus::Rejected;
	case GuestInstructionJitLiveEntryStatus::Fatal:
		return GuestInstructionJitLiveProbeStatus::Fatal;
	case GuestInstructionJitLiveEntryStatus::Invalid:
		return GuestInstructionJitLiveProbeStatus::Invalid;
	case GuestInstructionJitLiveEntryStatus::EntryCompleted:
		break;
	}
	if (session->data_real_mode_ != ((s_active.cpu.state.msr & 0x10u) == 0))
		return terminal_probe(GuestInstructionJitLiveProbeStatus::Fatal);

	if (!guest_instruction_jit_live_route_enabled())
		return terminal_probe(GuestInstructionJitLiveProbeStatus::Fatal);
	if (s_active.stopped)
		return s_active.terminal_probe;
	if (!out_opcode || (ea & 3u) != 0 || ea != s_active.next_ea)
		return terminal_probe(GuestInstructionJitLiveProbeStatus::Rejected);

	if (s_active.delivered == 0) {
		if (!record_current(s_active, s_active.records[0]))
			return terminal_probe(GuestInstructionJitLiveProbeStatus::Fatal);
		*out_opcode = s_active.records[0].opcode;
		s_active.delivered = 1;
		if (ea > UINT32_MAX - 4u)
			return terminal_probe(GuestInstructionJitLiveProbeStatus::Rejected);
		s_active.next_ea = ea + 4u;
		return GuestInstructionJitLiveProbeStatus::Word;
	}
	/* This check precedes every realm/walk/read operation for the candidate.
	 * The compiler's existing StopAtCandidate path seals the authenticated
	 * prefix; a new session must authenticate the deferred PC normally. */
	if (s_active.observer_stop_pc != 0 && ea == s_active.observer_stop_pc) {
		s_active.stop_cause = GuestInstructionJitLiveStopCause::ObserverTarget;
		session->stop_cause_ = s_active.stop_cause;
		return terminal_probe(GuestInstructionJitLiveProbeStatus::StopAtCandidate);
	}
	if (s_active.records[0].kind == RecordKind::RamMissWord) {
		s_active.stop_cause = GuestInstructionJitLiveStopCause::BoundaryResolved;
		session->stop_cause_ = s_active.stop_cause;
		return terminal_probe(GuestInstructionJitLiveProbeStatus::StopAtCandidate);
	}

	const bool rom_prefix = s_active.records[0].kind == RecordKind::RomWord;

	const bool same_page = (ea >> 12) == (s_active.entry_pc >> 12);
	const bool boundary = !same_page && (ea & 0xfffu) == 0 &&
		(s_active.entry_pc >> 12) != 0xfffffu &&
		(ea >> 12) == (s_active.entry_pc >> 12) + 1u;
	if (!same_page && !boundary)
		return terminal_probe(GuestInstructionJitLiveProbeStatus::Rejected);
	/* A block whose 512-word compile cap ends exactly at the page boundary may
	 * still inspect the one non-executing boundary candidate.  The separate
	 * record slot exists for that stop proof; only another Word exceeds the cap. */
	if (s_active.record_count >= kMaxRecords ||
	    (!boundary && s_active.delivered >= kMaxWords))
		return terminal_probe(GuestInstructionJitLiveProbeStatus::Rejected);

	if (rom_prefix) {
		if (boundary) {
			const VmInstructionRealmReceipt realm = classify_instruction_realm(ea);
			ProbeRecord record;
			record.present = true;
			record.kind = RecordKind::RomBoundary;
			record.ea = ea;
			if (realm.kind == VM_INSTRUCTION_SEALED_ROM_DIRECT) {
				/* #1366: the boundary word is on the NEXT page, so the entry's
				 * agreement check does not cover it. Stop the block rather than
				 * seal an unchecked page. */
				if (!extended_seal_agrees(realm, ea))
					return terminal_probe(
						GuestInstructionJitLiveProbeStatus::Rejected);
				if (!close_rom_probe(ea, &record))
					return terminal_probe(GuestInstructionJitLiveProbeStatus::Fatal);
				record.kind = RecordKind::RomBoundary;
			} else if (realm.kind == VM_INSTRUCTION_FATAL) {
				return terminal_probe(GuestInstructionJitLiveProbeStatus::Fatal);
			} else {
				/* The boundary is not executed by this block. Retain the realm
				 * decision and CPU/PML snapshot, but do not start a canonical walk. */
				record.rom_receipt = realm;
				record.opcode = 0;
			}
			s_active.records[s_active.record_count++] = record;
			s_active.stop_cause = GuestInstructionJitLiveStopCause::BoundaryResolved;
			session->stop_cause_ = s_active.stop_cause;
			return terminal_probe(GuestInstructionJitLiveProbeStatus::StopAtCandidate);
		}
		ProbeRecord record;
		if (!close_rom_probe(ea, &record) ||
		    record.rom_receipt.family != s_active.records[0].rom_receipt.family ||
		    record.rom_receipt.rom_base != s_active.records[0].rom_receipt.rom_base ||
		    record.rom_receipt.rom_size != s_active.records[0].rom_receipt.rom_size)
			return terminal_probe(GuestInstructionJitLiveProbeStatus::Fatal);
		s_active.records[s_active.record_count++] = record;
		*out_opcode = record.opcode;
		++s_active.delivered;
		s_active.next_ea = ea + 4u;
		return GuestInstructionJitLiveProbeStatus::Word;
	}

	ProbeRecord record;
	if (!close_probe(ea, &record))
		return terminal_probe(GuestInstructionJitLiveProbeStatus::Fatal);

	if (boundary) {
		if (resolved_status(record.walk.status)) {
			if (record.walk.status == PAGED_MMU_INSTRUCTION_RESOLVED_PTE &&
		    (record.walk.pte1 & kPteReferenced) == 0) {
			record.kind = RecordKind::BoundaryNeedsReferenced;
			s_active.stop_cause =
				GuestInstructionJitLiveStopCause::BoundaryNeedsReferenced;
			} else {
			record.kind = RecordKind::BoundaryResolved;
			s_active.stop_cause =
				GuestInstructionJitLiveStopCause::BoundaryResolved;
			}
		} else if (architectural_fault_status(record.walk.status)) {
			record.kind = RecordKind::BoundaryFault;
			s_active.stop_cause =
				GuestInstructionJitLiveStopCause::BoundaryFault;
		} else {
			return terminal_probe(GuestInstructionJitLiveProbeStatus::Fatal);
		}
		s_active.records[s_active.record_count++] = record;
		session->stop_cause_ = s_active.stop_cause;
		return terminal_probe(
			GuestInstructionJitLiveProbeStatus::StopAtCandidate);
	}

	/* The entry transaction has already set R for this PTE-backed page.  Seeing
	 * R clear or a same-page architectural fault means the supposedly stable
	 * compile snapshot changed; never repair it from a future probe. */
	if (!resolved_status(record.walk.status) ||
	    (record.walk.status == PAGED_MMU_INSTRUCTION_RESOLVED_PTE &&
	     (record.walk.pte1 & kPteReferenced) == 0))
		return terminal_probe(GuestInstructionJitLiveProbeStatus::Fatal);
	record.kind = RecordKind::Word;
	s_active.records[s_active.record_count++] = record;
	*out_opcode = record.opcode;
	++s_active.delivered;
	if (ea > UINT32_MAX - 4u)
		return terminal_probe(GuestInstructionJitLiveProbeStatus::Rejected);
	s_active.next_ea = ea + 4u;
	return GuestInstructionJitLiveProbeStatus::Word;
}

GuestInstructionJitLiveFinalizeStatus guest_instruction_jit_live_finalize(
	GuestInstructionJitLiveSession *session)
{
	if (!session || !s_active.active || session->token_ == 0 ||
	    session->token_ != s_active.token ||
	    session->entry_status_ != s_active.entry_status ||
	    session->entry_pc_ != s_active.entry_pc)
		return GuestInstructionJitLiveFinalizeStatus::Invalid;

	GuestInstructionJitLiveFinalizeStatus result =
		GuestInstructionJitLiveFinalizeStatus::Invalid;
	switch (s_active.entry_status) {
	case GuestInstructionJitLiveEntryStatus::FaultAtEntry:
		result = GuestInstructionJitLiveFinalizeStatus::Discarded;
		break;
	case GuestInstructionJitLiveEntryStatus::Rejected:
		result = GuestInstructionJitLiveFinalizeStatus::Rejected;
		break;
	case GuestInstructionJitLiveEntryStatus::Fatal:
		result = GuestInstructionJitLiveFinalizeStatus::Fatal;
		break;
	case GuestInstructionJitLiveEntryStatus::Invalid:
		result = GuestInstructionJitLiveFinalizeStatus::Invalid;
		break;
	case GuestInstructionJitLiveEntryStatus::EntryCompleted:
		if (s_active.terminal_probe ==
		        GuestInstructionJitLiveProbeStatus::Rejected) {
			result = GuestInstructionJitLiveFinalizeStatus::Rejected;
			break;
		}
		if (s_active.terminal_probe ==
		        GuestInstructionJitLiveProbeStatus::Fatal ||
		    !guest_instruction_jit_live_route_enabled() ||
		    session->data_real_mode_ !=
		        ((s_active.cpu.state.msr & 0x10u) == 0) ||
		    s_active.delivered == 0 || !live_pair_current(s_active)) {
			result = GuestInstructionJitLiveFinalizeStatus::Fatal;
			break;
		}
		result = GuestInstructionJitLiveFinalizeStatus::Ready;
		{
			/* Opening check in the condition above; closing capture below. */
			const bool bracketed = session_bracketed();
			for (unsigned i = 0; i < s_active.record_count; ++i) {
				if (!record_current(s_active, s_active.records[i], !bracketed)) {
					result = GuestInstructionJitLiveFinalizeStatus::Fatal;
					break;
				}
			}
			if (bracketed &&
			    result == GuestInstructionJitLiveFinalizeStatus::Ready &&
			    !live_pair_current(s_active))
				result = GuestInstructionJitLiveFinalizeStatus::Fatal;
		}
		{
			unsigned all_rom = s_active.record_count != 0 ? 1u : 0u;
			for (unsigned i = 0; i < s_active.record_count; ++i) {
				const RecordKind k = s_active.records[i].kind;
				if ((k != RecordKind::RomWord && k != RecordKind::RomBoundary) ||
				    s_active.records[i].rom_receipt.kind !=
				        VM_INSTRUCTION_SEALED_ROM_DIRECT) {
					all_rom = 0u;
					break;
				}
			}
			s_last_record_count = s_active.record_count;
			s_last_all_rom = all_rom;
		}
		/* Retain this certified record set for the translation cache.  Only a
		 * Ready finalize with no observer stop (an observer stop changes the
		 * block's shape) and a bounded record count is retainable. */
		s_pending_valid = false;
		s_fresh_execution_token = 0;
		if (result == GuestInstructionJitLiveFinalizeStatus::Ready) {
			/* Clone directly from the certified active session before clear_active.
			 * Cache ownership is deliberately separate: cache-off observation must
			 * have the same custody semantics as cache-on observation. */
			s_fresh_execution_token = stage_execution_authority(
				s_active.cpu, s_active.records, s_active.record_count,
				s_active.entry_pc, false);
		}
		if (result == GuestInstructionJitLiveFinalizeStatus::Ready &&
		    guest_instruction_jit_live_cache_enabled() &&
		    s_active.observer_stop_pc == 0 &&
		    s_active.record_count != 0 &&
		    s_active.record_count <= kCacheMaxRecords) {
			s_pending_pc = s_active.entry_pc;
			s_pending_cpu = s_active.cpu;
			s_pending_pml = s_active.pml;
			s_pending_record_count = s_active.record_count;
			for (unsigned i = 0; i < s_active.record_count; ++i)
				s_pending_records[i] = s_active.records[i];
			s_pending_shape_data_real_mode =
				(s_active.cpu.state.msr & 0x10u) == 0 ? 1u : 0u;
			s_pending_shape_shadow_flag =
				ns_m18_vm_shadow_active_flag != 0 ? 1u : 0u;
			s_pending_shape_shadow_mode =
				(uint32_t)ns_m18_vm_shadow_geometry.mode;
			s_pending_shape_access_ledger_requested =
				execution_observer_enabled() ? 1u : 0u;
			s_pending_valid = true;
		}
		break;
	}
	if (s_active.entry_status == GuestInstructionJitLiveEntryStatus::EntryCompleted &&
	    result != GuestInstructionJitLiveFinalizeStatus::Ready) {
		/* Preserve a terminal non-Ready closure after the producer row. This
		 * diagnostic row grants no execution authority. */
		ledger_feed_failure(s_active.cpu, s_active.entry_pc, NULL,
			NS_CHRP_ACCESS_LOCAL_FINALIZE);
	}
	clear_active();
	return result;
}

unsigned guest_instruction_jit_live_last_composition(unsigned *out_all_rom)
{
	if (out_all_rom)
		*out_all_rom = s_last_all_rom;
	return s_last_record_count;
}

/* Gate: GRADUATED to NewWorld-default-ON (#1151).  WHY: the canonical
 * translation cache is the DOWNSTREAM end of the four-gate dependency chain --
 * its soundness argument rests on the span predicates (NS_GDM_SPAN_ONCE,
 * NS_MMIO_SPAN_FAST, NS_MMIO_SPAN_HULL) being the ones it was measured with.
 * docs/newworld-boot/I1151-GATES-COMBINED.md validated all four AS ONE
 * CONFIGURATION: 3.03x guest instructions retired in the same 170 s,
 * classifications per dispatch 41.46 -> 5.02, cache hit rate 94.96%, 0 MIXED
 * verdicts, 0 byte-mismatches, insns_per_disp block shape unchanged at 1.41.
 * ALTERNATIVE REJECTED: shipping the cache alone -- unmeasured combination.
 * THIS IS CPU, NOT PROGRESS: it retires the same work faster; it does not move
 * the #1151 park, whose signature is unchanged on the verification boot.
 * Explicit env still wins and NS_IJIT_CACHE=0 still opts out.  The receipt is
 * printed unconditionally at first evaluation so "off" is distinguishable from
 * "never evaluated"; [CONFIG-FP] carries the same resolution at boot. */
bool guest_instruction_jit_live_cache_enabled(void)
{
	static int enabled = -1;
	if (enabled < 0) {
		enabled = MachineFrontierGate("NS_IJIT_CACHE") ? 1 : 0;
		/* Resolve the diagnostic once alongside the cache gate. Reading getenv
		 * on each hot lookup previously made IJIT itself a major CPU cost (#1634).
		 * A named exit handler retains zero and no-hit receipts on TERM_DUMP. */
		const char *route_census = getenv("NS_IJIT_ROUTE_CENSUS");
		s_route_census_armed = route_census &&
			strcmp(route_census, "1") == 0 ? 1 : 0;
		fprintf(stderr, "[IJIT-ROUTE] armed=%d gate=NS_IJIT_ROUTE_CENSUS "
		        "scope=postpublish-cache-hit\n", s_route_census_armed);
		if (s_route_census_armed)
			NS_EXIT_DUMP(route_census_report);
		fprintf(stderr,
		        "[IJIT] canonical translation cache armed=%d"
		        " (NS_IJIT_CACHE)\n", enabled);
	}
	return enabled != 0;
}

static int s_fast_hit_cert_enabled = -1;

static int fast_hit_cert_parse(void)
{
	const char *v = getenv("NS_IJIT_FAST_HIT_CERT");
	const int enabled = (v && strcmp(v, "0") == 0) ? 0 : 1;
	fprintf(stderr,
	        "[IJIT] fast hit-certification armed=%d"
	        " (NS_IJIT_FAST_HIT_CERT)\n", enabled);
	return enabled;
}

bool guest_instruction_jit_live_fast_hit_cert_enabled(void)
{
	if (__builtin_expect(s_fast_hit_cert_enabled < 0, 0)) {
		s_fast_hit_cert_enabled = fast_hit_cert_parse();
	}
	return s_fast_hit_cert_enabled != 0;
}

void guest_instruction_jit_live_fast_hit_cert_reload(void)
{
	s_fast_hit_cert_enabled = fast_hit_cert_parse();
}

/* #1164 bracketed certification (default on; literal 0 disarms). The per-record
 * live_pair_current() inside record_current()/walk_once() proves live == entry
 * snapshot N times per hit, although nothing a lookup does can change CPU/PML
 * state: the walk runs on the snapshot and PTE/opcode reads have no register
 * side effects. With the bracket, records skip that check and ONE full
 * live_pair_current() runs after every record. It still refuses any CPU/PML
 * change after the initial capture, and it is a real second capture, not a
 * generation compare: the 2026-09-27 triage rejected a generation-based
 * deletion because the PML generation does not version all CPU registers or
 * nested scope. PTE words and opcodes are still read fresh for every record
 * (#2159). */
static int s_bracket_cert_enabled = -1;

static int bracket_cert_parse(void)
{
	/* Default ON since 2026-09-29 (maintainer: flip on, investigate after).
	 * Evidence: live-pair leaf 14-21% -> 4-14% of the VM-on CPU thread; READY
	 * pairs faster 3/3 by 7.7-9.8 s, below the pre-registered 20 s rule, so
	 * this is NOT a certified speedup (#2214). The literal 0 restores
	 * per-record live-pair checks. */
	const char *v = getenv("NS_IJIT_BRACKET_CERT");
	const int enabled = (v && strcmp(v, "0") == 0) ? 0 : 1;
	fprintf(stderr, "[IJIT] bracketed certification armed=%d"
	        " (NS_IJIT_BRACKET_CERT)\n", enabled);
	return enabled;
}

bool guest_instruction_jit_live_bracket_cert_enabled(void)
{
	if (__builtin_expect(s_bracket_cert_enabled < 0, 0))
		s_bracket_cert_enabled = bracket_cert_parse();
	return s_bracket_cert_enabled != 0;
}

void guest_instruction_jit_live_bracket_cert_reload(void)
{
	s_bracket_cert_enabled = bracket_cert_parse();
}

bool guest_instruction_jit_live_cache_lookup(
	uint32_t pc, uint64_t code_generation,
	GuestInstructionJitLiveCachedBlock *out)
{
	if (!out || !guest_instruction_jit_live_cache_enabled() || (pc & 3u) != 0)
		return false;
	/* The cache may only ever answer where the uncached lane itself is the
	 * mandated route; it is not an alternative authority. */
	if (!guest_instruction_jit_live_route_enabled())
		return false;
	/* An attempted post-shadow lookup is the in-band denominator. A cache
	 * allocation miss and every rejected certification still count as misses. */
	const bool census_postpublish = s_route_census_armed == 1 &&
		ns_m18_vm_shadow_active_flag != 0;
	if (__builtin_expect(census_postpublish, 0))
		++s_route_census.attempts;
	if (!s_cache)
		return false;
	CacheEntry &e = s_cache[(pc >> 2) & (kCacheSlots - 1u)];
	if (!e.valid || e.pc != pc || e.record_count == 0 ||
	    e.block.code == NULL || e.block.n_insns <= 0) {
		++s_cache_misses;
		return false;
	}
	if (e.block.code_generation != code_generation) {
		/* The host code cache rolled over; the retained pointer is gone. */
		e.valid = false;
		++s_cache_stale;
		++s_cache_misses;
		return false;
	}
	/* Certification, anchored to a FRESH live capture rather than to the
	 * commit-time snapshot.
	 *
	 * This is deliberately not the weaker test.  finalize() proves "the live
	 * pair still equals the one this session was built under"; here we prove the
	 * stronger and more directly relevant thing: walking every recorded EA under
	 * the CURRENT architectural state reproduces the recorded translation
	 * bit-for-bit (same_walk covers SR, BAT pair, PTE addresses, both PTE words
	 * including the R bit, protection and G), and re-reading every endpoint
	 * reproduces the recorded opcode.  If that holds, the retained block is
	 * exactly what a fresh session would compile.  Anchoring to the commit-time
	 * snapshot instead would additionally demand equality of MSR bits that do
	 * not participate in instruction translation at all (EE, FP, ...), which
	 * refuses ~93% of otherwise-identical translations for no correctness gain.
	 *
	 * TOCTOU strength is unchanged: every walk and every endpoint read inside
	 * record_current re-verifies the live pair against `cpu`/`pml`, so the whole
	 * certification is bracketed exactly as it is on the uncached path. */
	GuestDataMmuCpuSnapshot cpu;
	paged_mmu_arch_state_t pml;
#ifdef NS_IJIT_COST_BENCH
	const uint64_t bench_t0 = ijit_cost_bench_now();
#endif
	if (!capture_live_pair(&cpu, &pml) || cpu.pc != pc ||
	    cpu.owner_cookie == 0 || cpu.scope_serial == 0) {
		++s_cache_misses;
		return false;
	}
#ifdef NS_IJIT_COST_BENCH
	const uint64_t bench_t1 = ijit_cost_bench_now();
#endif
	/* Compile-shape inputs must match; translation equality does not imply them. */
	if (e.shape_data_real_mode != ((cpu.state.msr & 0x10u) == 0 ? 1u : 0u) ||
	    e.shape_shadow_flag != (ns_m18_vm_shadow_active_flag != 0 ? 1u : 0u) ||
	    e.shape_shadow_mode != (uint32_t)ns_m18_vm_shadow_geometry.mode ||
	    e.shape_access_ledger_requested !=
	        (execution_observer_enabled() ? 1u : 0u)) {
		++s_cache_misses;
		return false;
	}
#ifdef NS_IJIT_COST_BENCH
	const uint64_t bench_t2 = ijit_cost_bench_now();
#endif
	const bool use_fast_cert = guest_instruction_jit_live_fast_hit_cert_enabled();
	const bool is_real_mode = (cpu.state.msr & 0x20u) == 0;

	if (use_fast_cert && is_real_mode) {
		/* All-REAL mode fast certification:
		 * When MSR[IR]=0, instruction address translation is architectural identity (pa = ea).
		 * BATs, segment registers, and HTAB page tables are bypassed.
		 * For contiguous REAL RAM blocks, verify the entire readable memory span and opcodes
		 * in a single batch check via guest_data_mmu_live_verify_readable_span_words.
		 * If any opcode mismatches, trapped MMIO is encountered, or geometry generation changes,
		 * fail closed.
		 *
		 * If not all records form a contiguous REAL RAM span (e.g. sealed-ROM words and
		 * boundaries, RAM-miss words, or non-contiguous records), fall back to the per-record
		 * loop. All fast certification routes remain bracketed by capture_live_pair at entry
		 * and live_pair_current at exit. */
		if (e.real_contiguous_span) {
			if (!guest_data_mmu_live_verify_readable_span_words(
			        &e.real_span_receipt, e.real_expected_opcodes, e.record_count)) {
				++s_cache_misses;
				return false;
			}
		} else {
			for (unsigned i = 0; i < e.record_count; ++i) {
				const ProbeRecord &r = e.records[i];
				const bool fast_record =
					r.present && r.endpoint_present &&
					r.kind != RecordKind::RomWord &&
					r.kind != RecordKind::RomBoundary &&
					r.kind != RecordKind::RamMissWord &&
					r.walk.status == PAGED_MMU_INSTRUCTION_RESOLVED_REAL &&
					r.walk.pa == r.ea;
				if (!fast_record) {
					/* The closing live_pair_current below brackets these. */
					if (!record_current(cpu, pml, r,
					        !guest_instruction_jit_live_bracket_cert_enabled())) {
						++s_cache_misses;
						return false;
					}
					continue;
				}
				uint32_t opcode = 0;
				if (!read_endpoint_current(r.endpoint, &opcode) || opcode != r.opcode) {
					++s_cache_misses;
					return false;
				}
			}
		}
		if (!live_pair_current(cpu, pml)) {
			++s_cache_misses;
			return false;
		}
	} else {
		const bool bracket = guest_instruction_jit_live_bracket_cert_enabled();
		const bool cert_census = s_route_census_armed == 1;
		if (__builtin_expect(cert_census, 0))
			++s_cert_non_real_lookups;
		for (unsigned i = 0; i < e.record_count; ++i) {
			if (!record_current(cpu, pml, e.records[i], !bracket)) {
				if (__builtin_expect(cert_census, 0)) {
					++s_cert_non_real_fail[(unsigned)s_cert_fail];
					cert_fail_note(s_cert_fail, (uint8_t)e.records[i].kind,
					               e.records[i].ea, e.records[i].walk.pa);
				}
				++s_cache_misses;
				return false;
			}
		}
		/* The single closing capture that makes skipping the per-record
		 * checks sound: any CPU/PML change since the entry capture refuses. */
		if (bracket && !live_pair_current(cpu, pml)) {
			if (__builtin_expect(cert_census, 0))
				++s_cert_non_real_fail[(unsigned)CertFail::Bracket];
			++s_cache_misses;
			return false;
		}
		if (__builtin_expect(cert_census, 0))
			++s_cert_non_real_pass;
	}
#ifdef NS_IJIT_COST_BENCH
	const uint64_t bench_t3 = ijit_cost_bench_now();
#endif
	*out = e.block;
	out->execution_token = stage_execution_authority(
		cpu, e.records, e.record_count, pc, true);
	if (out->execution_token != 0 &&
	    !execution_authority().bind(out->execution_token, pc, out->code,
	        out->code_generation, cpu.state.mapping_generation))
		out->execution_token = 0;
	if (out->execution_token != 0)
		++s_execution_observation.bind_count;
#ifdef NS_IJIT_COST_BENCH
	const uint64_t bench_t4 = ijit_cost_bench_now();
	s_ijit_bench_ticks[0] += bench_t1 - bench_t0;
	s_ijit_bench_ticks[1] += bench_t2 - bench_t1;
	s_ijit_bench_ticks[2] += bench_t3 - bench_t2;
	s_ijit_bench_ticks[3] += bench_t4 - bench_t3;
	++s_ijit_bench_count;
#endif
	++s_cache_hits;
	if (__builtin_expect(census_postpublish, 0))
		route_census_hit(e);
	if (__builtin_expect(
	        guest_instruction_jit_live_real_chain_census_enabled(), 0))
		real_chain_census_hit(e, cpu);
	return true;
}

uint64_t guest_instruction_jit_live_execution_bind_fresh(
	uint32_t pc, const void *code, uint64_t code_generation)
{
	const uint64_t token = s_fresh_execution_token;
	s_fresh_execution_token = 0;
	/* A disabled collector must not consume or mutate authority state. An
	 * enabled collector still sends token zero to the controller so that a
	 * missing certified stage remains an immutable capture failure. */
	if (!execution_observer_enabled())
		return 0;
	GuestDataMmuCpuSnapshot cpu;
	paged_mmu_arch_state_t pml;
	/* Bind against the same paired CPU/PML authority used by staging. The raw
	 * CPU snapshot deliberately has no mapping generation, so using it here
	 * would reject every valid fresh initial-generation session. */
	if (!capture_live_pair(&cpu, &pml)) {
		execution_authority().refuse_identity();
		return 0;
	}
	if (!execution_authority().bind(token, pc, code, code_generation,
	        cpu.state.mapping_generation))
		return 0;
	++s_execution_observation.bind_count;
	return token;
}

bool guest_instruction_jit_live_execution_enter(
	uint64_t token, uint32_t pc, const void *code,
	uint64_t code_generation, const void *registers)
{
	if (!execution_observer_enabled())
		return false;
	GuestDataMmuCpuSnapshot cpu;
	paged_mmu_arch_state_t pml;
	if (!capture_live_pair(&cpu, &pml) ||
	    !guest_data_mmu_live_matches_registers(
	        registers, cpu.owner_cookie, cpu.scope_serial)) {
		execution_authority().refuse_identity();
		return false;
	}
	const bool entered=execution_authority().enter(token, pc, code, code_generation,
		cpu.state.mapping_generation, cpu.owner_cookie, cpu.scope_serial);
	if (entered)
		++s_execution_observation.enter_count;
	return entered;
}

bool guest_instruction_jit_live_execution_instruction_enter(
	uint64_t token, uint32_t pc, unsigned *record_index)
{
	if (!execution_observer_enabled())
		return false;
	unsigned selected=0;
	const bool entered=execution_authority().instruction_enter(token, pc, &selected);
	if (entered) {
		++s_execution_observation.emitted_instruction_enter_count;
		if (execution_fixture_scope_active() &&
		    ns_chrp_access_ledger_mode() == NS_CHRP_ACCESS_ON)
			observe_execution_selection(token, selected, pc);
		if (record_index)
			*record_index=selected;
	}
	return entered;
}

bool guest_instruction_jit_live_execution_emitted_instruction_enter(uint32_t pc)
{
	if (!execution_observer_enabled())
		return false;
	const uint64_t token = execution_authority().token();
	unsigned record_index = 0;
	const bool entered = guest_instruction_jit_live_execution_instruction_enter(
		token, pc, &record_index);
	if (!entered && s_access_ledger_session) {
		/* The compiled call still proceeds. Record the controller refusal rather
		 * than silently turning a missing IEXEC join into an empty observation. */
		s_access_ledger.fail(NS_CHRP_ACCESS_FAILURE_EXEC_IDENTITY);
	}
	if (entered && s_access_ledger_session) {
		GuestDataMmuCpuSnapshot cpu;
		paged_mmu_arch_state_t pml;
		if (!capture_live_pair(&cpu, &pml)) {
			s_access_ledger.fail(NS_CHRP_ACCESS_FAILURE_EXEC_IDENTITY);
		} else {
			const NsChrpAccessAuthorityRef authority = {
				token, cpu.owner_cookie, cpu.scope_serial,
				cpu.state.mapping_generation, record_index
			};
			/* This join is diagnostic only. A ledger mismatch never changes the
			 * already-selected canonical instruction call. */
			s_access_ledger.instruction_enter_authorized(pc, authority);
		}
	}
	return entered;
}

bool guest_instruction_jit_live_execution_codegen_enabled(void)
{
	return execution_observer_enabled();
}

bool guest_instruction_jit_live_execution_leave(uint64_t token)
{
	if (!execution_observer_enabled())
		return false;
	const bool left=execution_authority().leave(token);
	if (left)
		++s_execution_observation.leave_count;
	return left;
}

bool guest_instruction_jit_live_access_ledger_observe(
	GuestInstructionJitLiveLedgerObservation *out)
{
	if (!out || !execution_fixture_scope_active())
		return false;
	memset(out, 0, sizeof(*out));
	out->ifetch_attempts = s_access_ledger.ifetch_attempts;
	out->ifetch_results = s_access_ledger.ifetch_results;
	out->iexec_enters = s_access_ledger.iexec_enters;
	out->armed = s_access_ledger.armed ? 1u : 0u;
	out->frozen = s_access_ledger.frozen ? 1u : 0u;
	out->outcome = (uint8_t)s_access_ledger.outcome;
	out->first_failure = (uint8_t)s_access_ledger.first_failure;
	out->first_source_domain=s_access_ledger.first_source_domain;
	out->first_source_status=s_access_ledger.first_source_status;
	out->first_source_fault=s_access_ledger.first_source_fault;
	out->first_source_reject=s_access_ledger.first_source_reject;
	out->first_walk_available=s_access_ledger.first_walk_available;
	out->first_pa_known=s_access_ledger.first_pa_known;
	out->first_backing_known=s_access_ledger.first_backing_known;
	if (s_access_ledger.mode == NS_CHRP_ACCESS_ON && s_access_ledger.detailed_count != 0) {
		const NsChrpAccessEvent &event=s_access_ledger.events[0];
		out->first_transaction_present=event.transaction_present;
		out->first_transaction_status=event.transaction_status;
		out->first_transaction_fault=event.transaction_fault;
		out->first_transaction_reject=event.transaction_reject;
		out->first_candidate_present=event.candidate_present;
		out->first_candidate_known=event.candidate_known;
		out->first_endpoint_known=event.endpoint_known;
		out->first_endpoint_kind=event.endpoint_kind;
		out->first_route=event.route;
	}
	return true;
}

bool guest_instruction_jit_live_execution_observe(
	GuestInstructionJitLiveExecutionObservation *out)
{
	if (!out || !execution_fixture_scope_active())
		return false;
	memset(out, 0, sizeof(*out));
	const ExecutionObservationState &o=s_execution_observation;
	out->fresh_stage_count=o.fresh_stage_count;
	out->cache_stage_count=o.cache_stage_count;
	out->cache_revalidated_count=o.cache_revalidated_count;
	out->bind_count=o.bind_count; out->enter_count=o.enter_count;
	out->emitted_instruction_enter_count=o.emitted_instruction_enter_count;
	out->leave_count=o.leave_count; out->postblock_checks=o.postblock_checks;
	out->active_failures=o.active_failures;
	/* OFF keeps only structural lifecycle evidence. The private fixture may
	 * compare ON/OFF work counts, but must not receive a token/PC/index payload
	 * from the no-detail arm. */
	if (ns_chrp_access_ledger_mode() == NS_CHRP_ACCESS_ON) {
		out->first_token=o.first_token; out->last_token=o.last_token;
		out->first_record_index=o.first_record_index;
		out->last_record_index=o.last_record_index;
		out->first_pc=o.first_pc; out->last_pc=o.last_pc;
	}
	out->first_failure=(uint8_t)execution_authority().first_failure();
	return true;
}

bool guest_instruction_jit_live_execution_postblock_check(void)
{
	if (!execution_observer_enabled())
		return true;
	++s_execution_observation.postblock_checks;
	if (!execution_authority().active())
		return true;
	++s_execution_observation.active_failures;
	execution_authority().refuse_identity();
	return false;
}

bool guest_instruction_jit_live_execution_active(void)
{
	return execution_observer_enabled() && execution_authority().active();
}

bool guest_instruction_jit_live_execution_incomplete(void)
{
	return execution_observer_enabled() && execution_authority().incomplete();
}

uint8_t guest_instruction_jit_live_execution_failure(void)
{
	return execution_observer_enabled()
		? (uint8_t)execution_authority().first_failure() : (uint8_t)NS_CHRP_AUTH_OK;
}

void guest_instruction_jit_live_execute_block(
	uint64_t token, uint32_t pc, const void *code,
	uint64_t code_generation, GuestInstructionJitLiveEntryFn entry,
	void *registers)
{
	guest_instruction_jit_live_execution_enter(
		token, pc, code, code_generation, registers);
	/* Custody is diagnostic. Even a refused/missing token cannot alter the
	 * selected canonical guest call or its register argument.
	 * Preserve AAPCS64 callee-saved D8..D15 at the C->JIT boundary (matches
	 * ppc_jit_invoke() in ppc-jit.h without pulling in ppc-jit.h). */
#if defined(__aarch64__)
	{
		register void *x0_regs __asm__("x0") = registers;
		register GuestInstructionJitLiveEntryFn x16_fn __asm__("x16") = entry;
		__asm__ __volatile__(
			"blr %[fn]\n"
			: [regs] "+r"(x0_regs), [fn] "+r"(x16_fn)
			:
			: "x1", "x2", "x3", "x4", "x5", "x6", "x7",
			  "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15",
			  "x17",
#if !defined(__APPLE__)
			  "x18",
#endif
			  "x30",
			  "v0", "v1", "v2", "v3", "v4", "v5", "v6", "v7",
			  "v8", "v9", "v10", "v11", "v12", "v13", "v14", "v15",
			  "v16", "v17", "v18", "v19", "v20", "v21", "v22", "v23",
			  "v24", "v25", "v26", "v27", "v28", "v29", "v30", "v31",
			  "cc", "memory"
		);
	}
#else
	entry(registers);
#endif
	guest_instruction_jit_live_execution_leave(token);
}

void guest_instruction_jit_live_cache_commit(
	uint32_t pc, const GuestInstructionJitLiveCachedBlock *block)
{
	if (!block || !s_pending_valid || s_pending_pc != pc ||
	    !guest_instruction_jit_live_cache_enabled() ||
	    block->code == NULL || block->n_insns <= 0) {
		s_pending_valid = false;
		return;
	}
	s_pending_valid = false;
	if (!s_cache) {
		s_cache = new (std::nothrow) CacheEntry[kCacheSlots];
		if (!s_cache)
			return;
		/* A larger per-entry record bound multiplies across all cache slots.
		 * Print the actual allocated footprint once so a retention experiment
		 * cannot report only its hit rate while hiding its RAM cost. */
		fprintf(stderr, "[IJIT-CACHE] slots=%u max_records=%u record_bytes=%zu entry_bytes=%zu total_bytes=%zu\n",
		        kCacheSlots, kCacheMaxRecords, sizeof(ProbeRecord), sizeof(CacheEntry),
		        sizeof(CacheEntry) * size_t(kCacheSlots));
	}
	CacheEntry &e = s_cache[(pc >> 2) & (kCacheSlots - 1u)];
	e.valid = false;
	e.pc = pc;
	e.cpu = s_pending_cpu;
	e.pml = s_pending_pml;
	e.shape_data_real_mode = s_pending_shape_data_real_mode;
	e.shape_shadow_flag = s_pending_shape_shadow_flag;
	e.shape_shadow_mode = s_pending_shape_shadow_mode;
	e.shape_access_ledger_requested =
		s_pending_shape_access_ledger_requested;
	e.record_count = s_pending_record_count;
	for (unsigned i = 0; i < s_pending_record_count; ++i)
		e.records[i] = s_pending_records[i];
	e.block = *block;
	e.real_contiguous_span = false;
	if (s_pending_record_count > 0 && s_pending_record_count <= kCacheMaxRecords) {
		bool contiguous = true;
		const uint32_t base_pa = s_pending_records[0].walk.pa;
		const uint8_t base_extent = s_pending_records[0].endpoint.extent_identity();
		const uint64_t base_gen = s_pending_records[0].endpoint.geometry_generation();
		for (unsigned i = 0; i < s_pending_record_count; ++i) {
			const ProbeRecord &r = s_pending_records[i];
			if (!r.present || !r.endpoint_present ||
			    r.kind != RecordKind::Word ||
			    r.walk.status != PAGED_MMU_INSTRUCTION_RESOLVED_REAL ||
			    r.walk.pa != r.ea ||
			    r.endpoint.kind() != GuestDataMmuMemoryKind::Ram ||
			    r.endpoint.extent_identity() != base_extent ||
			    r.endpoint.geometry_generation() != base_gen ||
			    r.walk.pa != base_pa + 4u * i) {
				contiguous = false;
				break;
			}
		}
		if (contiguous) {
			GuestDataMmuReadableMemorySpanReceipt span;
			const uint32_t total_length = s_pending_record_count * 4u;
			if (guest_data_mmu_live_capture_readable_memory_span(
			        base_pa, total_length, &span) ==
			            GuestDataMmuMemorySpanStatus::Resolved &&
			    span.kind() == GuestDataMmuMemoryKind::Ram &&
			    span.extent_identity() == base_extent &&
			    span.geometry_generation() == base_gen &&
			    span.length() == total_length &&
			    span.pa() == base_pa) {
				e.real_contiguous_span = true;
				e.real_span_receipt = span;
				for (unsigned i = 0; i < s_pending_record_count; ++i)
					e.real_expected_opcodes[i] = s_pending_records[i].opcode;
			}
		}
	}
	e.valid = true;
}

void guest_instruction_jit_live_cache_counters(
	uint64_t *out_hits, uint64_t *out_misses, uint64_t *out_stale)
{
	if (out_hits) *out_hits = s_cache_hits;
	if (out_misses) *out_misses = s_cache_misses;
	if (out_stale) *out_stale = s_cache_stale;
}

bool guest_instruction_jit_live_route_census_snapshot(
	GuestInstructionJitLiveRouteCensus *out)
{
	if (!out || s_route_census_armed != 1)
		return false;
	*out = s_route_census;
	return true;
}

void guest_instruction_jit_live_discard(
	GuestInstructionJitLiveSession *session)
{
	if (session && s_active.active && session->token_ != 0 &&
	    session->token_ == s_active.token &&
	    session->entry_status_ == s_active.entry_status &&
	    session->entry_pc_ == s_active.entry_pc)
		clear_active();
}

} // namespace internal
} // namespace nkdr
} // namespace newsheep
