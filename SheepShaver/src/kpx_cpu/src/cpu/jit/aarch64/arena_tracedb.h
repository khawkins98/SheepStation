/*
 *  arena_tracedb.h - JIT-INLINE (arena) capture half of the L3 guest-store TRACE DATABASE.
 *
 *  Operation NewSheep diagnostic tooling ("boot once, ask forever", see
 *  docs/DEBUG-TOOLING-LEVELS.md L3; the offline HEAVY fold/query tools were
 *  retired in #3646, the log format below is unchanged).
 *
 *  WHY THIS FILE EXISTS  (the OTHER half of store_tracedb.h)
 *  --------------------------------------------------------
 *  store_tracedb.h captures stores that flow through the INTERPRETER decode-cache seam.
 *  But the HEAVY 68k arena [0x68000000,0x68100000) runs as INLINE JIT: its guest stores
 *  (including #201's System-zone writes -- the mp-block tag at 0x10003204) are emitted as
 *  inline host `str` instructions with NO C callout, so the interp seam sees ZERO of them.
 *  Forcing pure interpreter crashes HEAVY (NATMEM_EMU low-mem coherence), and a per-store
 *  BL/helper-call is infeasible (#138: a mid-block host BL clobbers the JIT RA window).
 *
 *  This file is the observe-only fix: the JIT store codegen (ppc-jit.cpp) emits, INLINE,
 *  an append of (pc, ea, value, r24, sz) to the host ring below -- modelled on the P0
 *  profiler / NS_JIT_CR0W_LOG inline-store-to-host-memory pattern (no BL; scratch limited
 *  to X0/X1/X2/X3/X16/X17, none of which is an RA-window register x21-x28). The ring is
 *  drained at exit to the EXACT same "# HEAVY store-tracedb; ..." + "ST #.." text format
 *  store_tracedb.h emits, so one fold handles both seams unchanged.
 *
 *  SEAM / SCOPE (truth protocol applies to the TOOL too -- report honestly)
 *  ----------------------------------------------------------------------
 *  Observation point: the JIT integer-store codegen. Covered opcodes: the plain integer
 *  stores stw/stwu/stwx/stwux/stwbrx, sth/sthu/sthx/sthux, stb/stbu/stbx/stbux, plus
 *  the four word stores emitted for stvx/stvxl. NOT covered
 *  (a KNOWN, NON-SILENT boundary, same spirit as the interp seam's FP skip): the
 *  byte-reversed halfword store sthbrx, the string store stmw, stwcx., and FP stores. A
 *  store executed by the PURE interpreter is seen by store_tracedb.h, not here. The DB
 *  records its region_set + covered-opcode note so a query answers "not in capture"
 *  rather than a false "nobody wrote it".
 *
 *  RING BOUNDING: to preserve the EARLY records (creation events -- exactly what the #201
 *  dogfood needs) the ring FILLS-then-STOPS rather than wrapping. A full ring is reported
 *  as SATURATED: the generated full-ring branch does not count rejected appends, so
 *  the dropped count is unknown (possibly zero); raise NS_M18_TRACEDB_JIT_CAP.
 *
 *  GATE (default-OFF -> byte-identical JIT output, ZERO emitted code)
 *  -----------------------------------------------------------------
 *    NS_M18_TRACEDB_JIT=<out-log-path>       arm capture; drain [ST] lines here at exit.
 *    NS_M18_TRACEDB_REGIONS=lo:size[,lo:size...] hex regions (shared with the interp seam).
 *                                            The JIT inline path bakes at most FOUR regions
 *                                            into codegen (default = the System zone). Four
 *                                            keep a control and multiple disjoint targets
 *                                            without tracing their noisy address gaps.
 *                                            Further regions are rejected fail-loud.
 *    NS_M18_TRACEDB_JIT_CAP=<hex entries>    ring capacity (default 0x800000 = 8M entries,
 *                                            256 MB, allocated only when armed).
 *    NS_M18_TRACEDB_JIT_PCS=lo:size[,lo:size] optional one/two guest-PC ranges. Stores compiled
 *                                            outside both ranges emit no logging code.
 *    NS_M18_TRACEDB_JIT_PREHISTORY=<sidecar> optional frozen pre-reset namespace.
 *    NS_M18_TRACEDB_JIT_PREHISTORY_REGIONS=lo:size[,...] filters up to eight store spans copied
 *                                            immediately before the first reset. Its capacity
 *                                            equals the primary ring; it never replaces or
 *                                            changes the post-reset generation/API.
 *  When DISARMED emit_arena_stlog() emits nothing -> the JIT byte stream is identical and
 *  there is no per-execution cost whatsoever.
 *
 *  Included ONCE by ppc-jit.cpp (all symbols static). Read-only w.r.t. the guest. Not
 *  stock SheepShaver.
 */

#ifndef ARENA_TRACEDB_H
#define ARENA_TRACEDB_H

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <csignal>
#include <new>
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#include "cpu/ppc/tracedb_sigsafe.h"   /* async-signal-safe write()/itoa for the crash drain (#205) */

/* #1163: the default trace region below is RAM-relative, not the historical literal
 * 0x10000000 -- that base is stale on the NewWorld phys-zero profile (RAMBase==0,
 * commit db4be3e0d "newworld: base physical RAM at page zero"). The standalone
 * rom-harness build links only ppc-jit.cpp (not sheepshaver_glue.cpp/main_unix.cpp,
 * where RAMBase is defined), so it gets a local stand-in -- NS_M18_TRACEDB_JIT is
 * never exercised there anyway. */
extern uint32_t RAMBase;
#if defined(PPC_JIT_STANDALONE_HARNESS) && defined(ARENA_TRACEDB_IMPLEMENTATION)
uint32_t RAMBase = 0;   // harness has no main_unix.cpp/sheepshaver_glue.cpp definition to link
#endif

/* One ring entry = 8 x uint32 = 32 bytes (LSL #5 stride keeps the inline index cheap).
 * Fields at byte offsets: 0=pc 4=addr 8=val 12=r24 16=sz ; 20/24/28 reserved. */
#define ARENA_STLOG_STRIDE_WORDS 8

enum { NS_M18_TRACEDB_JIT_MAX_REGIONS = 4 };
enum { NS_M18_TRACEDB_JIT_PREHISTORY_MAX_REGIONS = 8 };

#ifdef ARENA_TRACEDB_IMPLEMENTATION
uint32_t *g_arena_ring     = NULL;    /* baked as an immediate into codegen */
uint64_t  g_arena_head     = 0;       /* &g_arena_head baked into codegen; = record count */
uint32_t  g_arena_cap      = 0;       /* baked as an immediate into codegen */
uint64_t  s_arena_generation = 1;     /* distinguishes reused sequence numbers after reset */
uint32_t  s_arena_region_lo[NS_M18_TRACEDB_JIT_MAX_REGIONS];
uint32_t  s_arena_region_hi[NS_M18_TRACEDB_JIT_MAX_REGIONS];
int       s_arena_region_count = 1;
uint32_t  s_arena_pc_lo    = 0;       /* optional writer-PC filter, codegen-time only */
/* Keep the exclusive endpoint one bit wider than a guest PC.  The valid range
 * fffffffc:4 ends at 0x100000000; truncating that sentinel to zero would make
 * the filter silently reject the final guest word. */
uint64_t  s_arena_pc_hi    = 0;
uint32_t  s_arena_pc_lo2   = 0;
uint64_t  s_arena_pc_hi2   = 0;
int       s_arena_pc_count = 1;
uint32_t  s_arena_compile_pc = 0;     /* compile_one() PC consumed by emit_arena_stlog() */
uint32_t  s_arena_compile_opcode = 0;
int       s_arena_pc_filter = 0;
int       s_arena_state    = -1;      /* -1 unparsed, 0 off, 1 armed */
unsigned long long s_arena_overflow = 0;  /* legacy status field; generated appends do not increment it */

#if !defined(PPC_JIT_STANDALONE_HARNESS)
#include "../../../../ns_m18_same_store_observer.h"
static ns_same_store::Record *s_routing_records;
static ns_same_store::Record s_routing_pending;
static ns_same_store::Input s_routing_pending_identity;
static volatile sig_atomic_t s_routing_pending_live;
static uint64_t s_routing_orphans;
int s_routing_gate = -1;
static uint64_t s_routing_count;
static volatile sig_atomic_t s_routing_output_failed;
bool arena_routing_enabled()
{
    if (s_routing_gate < 0) {
        const char *e=getenv("NS_M18_TRACEDB_ROUTING");
        s_routing_gate=(e && strcmp(e,"1")==0) ? 1 : 0;
    }
    if (!s_routing_gate || s_arena_state!=1) return false;
    if (!s_routing_records) {
        if (g_arena_cap!=4096 || s_arena_region_count!=2 ||
            s_arena_region_lo[0]!=0xf20 || s_arena_region_hi[0]!=0xf30 ||
            s_arena_region_lo[1]!=0x68fecf20 || s_arena_region_hi[1]!=0x68fecf30) {
            fprintf(stderr,"[TRACEDB-ROUTING] unavailable: requires exact windows and cap4096\n");
            s_routing_gate=0; return false;
        }
        s_routing_records=new (std::nothrow) ns_same_store::Record[g_arena_cap]();
        if (!s_routing_records) {
            fprintf(stderr,"[TRACEDB-ROUTING] unavailable: allocation\n");
            s_routing_gate=0; return false;
        }
    }
    return true;
}
static bool arena_routing_match(uint32_t ea)
{
    return (ea>=0xf20 && uint64_t(ea)+4<=0xf30) ||
           (ea>=0x68fecf20 && uint64_t(ea)+4<=0x68fecf30);
}
static ns_same_store::Input arena_routing_input(const void *regs,uint64_t destination,
    uint32_t ea,uint32_t raw,uint64_t pc_op,uint64_t site,uint32_t lane)
{
    return {regs,site,destination,s_arena_generation,g_arena_head,
            uint32_t(pc_op>>32),uint32_t(pc_op),ea,__builtin_bswap32(raw),lane};
}
void arena_routing_before(const void *regs,uint64_t destination,uint32_t ea,
    uint32_t raw,uint64_t pc_op,uint64_t site,uint32_t lane)
{
    if (!s_routing_records || g_arena_head>=g_arena_cap || !arena_routing_match(ea)) return;
    // Never overwrite an interrupted bracket. Its pending identity remains
    // available to fatal/normal drain; later events cannot manufacture a pair.
    if (__atomic_load_n(&s_routing_pending_live,__ATOMIC_ACQUIRE)) return;
    s_routing_pending_identity=arena_routing_input(regs,destination,ea,raw,pc_op,site,lane);
    // Fatal drain reads only this immutable identity while begin/finish may
    // be changing payload. It never formats the live mutable pending payload.
    __atomic_store_n(&s_routing_pending_live,1,__ATOMIC_RELEASE);
    ns_same_store::begin(s_routing_pending,
        arena_routing_input(regs,destination,ea,raw,pc_op,site,lane));
}
void arena_routing_after(const void *regs,uint64_t destination,uint32_t ea,
    uint32_t raw,uint64_t pc_op,uint64_t site,uint32_t lane)
{
    if (!__atomic_load_n(&s_routing_pending_live,__ATOMIC_ACQUIRE) || !arena_routing_match(ea)) return;
    const auto input=arena_routing_input(regs,destination,ea,raw,pc_op,site,lane);
    const auto &old=s_routing_pending_identity;
    if (old.registers!=input.registers || old.site!=input.site ||
        old.generation!=input.generation || old.sequence!=input.sequence ||
        old.pc!=input.pc || old.opcode!=input.opcode || old.ea!=input.ea ||
        old.value!=input.value || old.destination!=input.destination || old.lane!=input.lane) {
        ++s_routing_orphans; return;
    }
    ns_same_store::finish(s_routing_pending,input);
    if (s_routing_count<g_arena_cap) {
        s_routing_records[s_routing_count]=s_routing_pending;
        __atomic_add_fetch(&s_routing_count,1u,__ATOMIC_RELEASE);
    }
    if (input.sequence<g_arena_cap) {
        uint32_t *entry=g_arena_ring+input.sequence*8;
        entry[5]=input.opcode;
        memcpy(entry+6,&input.destination,8);
    }
    __atomic_store_n(&s_routing_pending_live,0,__ATOMIC_RELEASE);
}
static bool arena_routing_write(int fd,const char *p,size_t n)
{
    unsigned interrupted=0;
    while(n) {
        const ssize_t w=write(fd,p,n);
        if (w<0 && errno==EINTR && ++interrupted<=8) continue;
        if (w<=0) { s_routing_output_failed=1; return false; }
        p+=w; n-=size_t(w);
    }
    return true;
}
static void arena_routing_drain(int fd)
{
    if (!s_routing_records) return;
    static const char header[]=
        "# ROUTINGv1 per-natural-word/lane,not-whole-opcode-admission; "
        "ST metadata unavailable unless joined by generation/sequence/bracket-site; "
        "policy=interpreter-construction(IRP=false),not-guest-authority; walk=comparative-PPC-WRITE; "
        "stage:0empty,1pending,2complete-bracket,3incomplete; no direct-RAM/fault inference\n";
    if (!arena_routing_write(fd,header,sizeof(header)-1)) return;
    char generation_line[80];
    static const char prefix[]="# ROUTINGv1 primary-generation=0x";
    memcpy(generation_line,prefix,sizeof(prefix)-1);
    tdb_hex8(generation_line+sizeof(prefix)-1,uint32_t(s_arena_generation>>32));
    tdb_hex8(generation_line+sizeof(prefix)-1+8,uint32_t(s_arena_generation));
    generation_line[sizeof(prefix)-1+16]='\n';
    if(!arena_routing_write(fd,generation_line,sizeof(prefix)-1+17)) return;
    char line[4096];
    const uint64_t count=__atomic_load_n(&s_routing_count,__ATOMIC_ACQUIRE);
    for(uint64_t i=0;i<count && i<g_arena_cap;++i) {
        const size_t n=ns_same_store::format_record(line,sizeof(line),s_routing_records[i]);
        if(!n || !arena_routing_write(fd,line,n)) { s_routing_output_failed=1; break; }
    }
    // One execution-thread producer. Fatal drain must run on that interrupted
    // thread or with it stopped; this is not a concurrent live-snapshot API.
    const bool pending_live=__atomic_load_n(&s_routing_pending_live,__ATOMIC_ACQUIRE)!=0;
    const bool pending_published=count && count<=g_arena_cap &&
        s_routing_records[count-1].input.generation==s_routing_pending_identity.generation &&
        s_routing_records[count-1].input.sequence==s_routing_pending_identity.sequence &&
        s_routing_records[count-1].input.site==s_routing_pending_identity.site;
    if(pending_live && !pending_published) {
        // A pending record has no completion claim, even if interrupted after
        // the natural store. Never infer a fault solely from missing after.
        ns_same_store::Record pending={};
        pending.input=s_routing_pending_identity;
        pending.stage=ns_same_store::Stage::Pending;
        pending.policy.status=ns_same_store::PolicyStatus::Incomplete;
        pending.walk.status=newsheep::admission::EvaluationStatus::InvalidInput;
        pending.htab_cached=-1;
        const size_t n=ns_same_store::format_record(line,sizeof(line),pending);
        if(!n || !arena_routing_write(fd,line,n)) s_routing_output_failed=1;
    }
    if(count>=g_arena_cap) {
        static const char cap[]="# ROUTINGv1 SATURATED; later observations unavailable\n";
        arena_routing_write(fd,cap,sizeof(cap)-1);
    }
    if(s_routing_orphans) {
        static const char orphan[]="# ROUTINGv1 orphan-after detected; pending identity retained\n";
        arena_routing_write(fd,orphan,sizeof(orphan)-1);
    }
    if(s_routing_output_failed) {
        static const char error[]="[TRACEDB-ROUTING] output incomplete\n";
        (void)write(2,error,sizeof(error)-1);
    }
}
#else
bool arena_routing_enabled() { return false; }
static void arena_routing_drain(int) {}
#endif

/* Reaching capacity proves saturation, not that a later append was rejected.
 * Keep this warning in both the capture and stderr; zero in the legacy overflow
 * field must not silently certify that a full capture is complete. */
static const char s_arena_saturation_note[] =
    "SATURATED; dropped count unknown (possibly zero); earliest records preserved "
    "(raise NS_M18_TRACEDB_JIT_CAP)\n";

/* Optional frozen namespace for stores that predate the repaint action reset.
 * This is an independent direct ring, not a copy of the primary ring: its own
 * regions and capacity prevent primary saturation or filtering from silently
 * erasing pre-reset provenance. It is default-off, so ordinary generated code
 * remains byte-identical when neither TraceDB namespace is armed. */
uint32_t *s_arena_prehistory_ring = NULL;
uint32_t s_arena_prehistory_region_lo[
	NS_M18_TRACEDB_JIT_PREHISTORY_MAX_REGIONS];
uint64_t s_arena_prehistory_region_hi[
	NS_M18_TRACEDB_JIT_PREHISTORY_MAX_REGIONS];
int s_arena_prehistory_region_count = 0;
uint64_t s_arena_prehistory_generation_before = 0;
uint64_t s_arena_prehistory_generation_after = 0;
uint64_t s_arena_prehistory_head = 0;
uint64_t s_arena_prehistory_cap = 0;
uint64_t s_arena_prehistory_overflow = 0;
uint64_t s_arena_prehistory_later_resets = 0;
int s_arena_prehistory_state = 0;
bool s_arena_prehistory_frozen = false;
bool s_arena_prehistory_settled = false;
uint32_t s_arena_prehistory_accepting = 0;
uint64_t s_arena_prehistory_inflight = 0;
static const char *s_arena_prehistory_reason = "unfrozen";
static int s_arena_prehistory_crash_fd = -1;
static volatile sig_atomic_t s_arena_prehistory_drained = 0;

/* #205 crash-drain: a raw fd pre-opened at ARM time (so the SIGSEGV/SIGBUS handler
 * never has to fopen), and a one-shot latch shared by the atexit AND crash drains so
 * whichever fires first wins and the loser skips (both emit byte-identical content). */
static int                s_arena_crash_fd = -1;
static volatile sig_atomic_t s_arena_drained = 0;

static void arena_prehistory_freeze(bool reset_event, bool loud)
{
	if (s_arena_prehistory_state != 1 || !s_arena_prehistory_ring)
		return;
	if (s_arena_prehistory_frozen) {
		if (reset_event) s_arena_prehistory_later_resets++;
		return;
	}
	/* Stop admission with release semantics, then wait only for stores which
	 * passed the generated acquire/recheck handshake. Published fields precede
	 * the local head's release store, so an acquired zero in-flight count makes
	 * the frozen prefix immutable and complete. */
	__atomic_store_n(&s_arena_prehistory_accepting, 0u, __ATOMIC_RELEASE);
	s_arena_prehistory_settled = false;
	for (uint32_t spin = 0; spin < 1000000u; spin++)
		if (__atomic_load_n(&s_arena_prehistory_inflight, __ATOMIC_ACQUIRE) == 0u) {
			s_arena_prehistory_settled = true;
			break;
		}
	s_arena_prehistory_generation_before =
	    __atomic_load_n(&s_arena_generation, __ATOMIC_ACQUIRE);
	s_arena_prehistory_generation_after = reset_event
	    ? s_arena_prehistory_generation_before + 1u
	    : s_arena_prehistory_generation_before;
	s_arena_prehistory_reason = reset_event ? "first-window-reset" : "exit-before-reset";
	s_arena_prehistory_frozen = true;
	if (loud) {
		const uint64_t head = __atomic_load_n(&s_arena_prehistory_head,
		    __ATOMIC_ACQUIRE);
		fprintf(stderr, "[TRACEDB-JIT-PREHISTORY] frozen reason=%s generation=%llu->%llu head=%llu/%llu overflow=%llu inflight=%llu settled=%u result=%s\n",
		    s_arena_prehistory_reason,
		    (unsigned long long)s_arena_prehistory_generation_before,
		    (unsigned long long)s_arena_prehistory_generation_after,
		    (unsigned long long)head,
		    (unsigned long long)s_arena_prehistory_cap,
		    (unsigned long long)s_arena_prehistory_overflow,
		    (unsigned long long)__atomic_load_n(&s_arena_prehistory_inflight,
		        __ATOMIC_ACQUIRE), s_arena_prehistory_settled,
		    s_arena_prehistory_settled && head < s_arena_prehistory_cap &&
		        s_arena_prehistory_overflow == 0u ? "COMPLETE" : "INCOMPLETE");
	}
}

extern "C" bool ppc_jit_tracedb_status(uint64_t *head, uint64_t *capacity,
                                        uint64_t *overflow, uint64_t *generation)
{
	/* The generated store logger updates these aligned counters directly. A
	 * relaxed snapshot is sufficient: action boundaries partition the stream;
	 * they do not synchronize guest execution or alter the captured stores. */
	if (head)
		*head = __atomic_load_n(&g_arena_head, __ATOMIC_RELAXED);
	if (capacity)
		*capacity = __atomic_load_n(&g_arena_cap, __ATOMIC_RELAXED);
	if (overflow)
		*overflow = __atomic_load_n(&s_arena_overflow, __ATOMIC_RELAXED);
	if (generation)
		*generation = __atomic_load_n(&s_arena_generation, __ATOMIC_RELAXED);
	return s_arena_state == 1 && g_arena_ring != NULL;
}

extern "C" bool ppc_jit_tracedb_reset_window(void)
{
	if (s_arena_state != 1 || g_arena_ring == NULL)
		return false;
	/* Freeze the optional namespace before the first reuse. This call never
	 * changes primary head/generation; later resets only count that they occurred
	 * and cannot overwrite the already-frozen sidecar. */
	arena_prehistory_freeze(true, true);
	/* The first VNC edge is outside guest execution. Reuse the bounded ring for
	 * the action window after its boot contents have positively proved that the
	 * exact APER1 store seam fires; otherwise HALGrayPage consumes the ring before
	 * the repaint question begins. Old cells need not be cleared because drain
	 * stops at the new head. */
	__atomic_store_n(&g_arena_head, 0u, __ATOMIC_RELAXED);
	__atomic_store_n(&s_arena_overflow, 0u, __ATOMIC_RELAXED);
	/* Sequence zero is reused after every reset. Advance an independent epoch so
	 * a later diagnostic cannot mistake records from the new window for stores
	 * retained by an earlier call/candidate. Resets occur outside guest execution,
	 * matching the existing relaxed head snapshot contract. */
	__atomic_add_fetch(&s_arena_generation, 1u, __ATOMIC_RELAXED);
	return true;
}

extern "C" bool ppc_jit_tracedb_match(uint64_t begin, uint64_t end,
	uint32_t pc, uint32_t address, uint32_t value, uint32_t size,
	uint64_t *first_sequence, uint32_t *matches)
{
	if (first_sequence) *first_sequence = 0;
	if (matches) *matches = 0;
	if (s_arena_state != 1 || g_arena_ring == NULL)
		return false;
	const uint64_t head = __atomic_load_n(&g_arena_head, __ATOMIC_ACQUIRE);
	const uint64_t capacity = __atomic_load_n(&g_arena_cap, __ATOMIC_RELAXED);
	if (begin > end || end > head || end > capacity)
		return false;
	uint32_t found = 0;
	uint64_t first = 0;
	for (uint64_t sequence = begin; sequence < end; sequence++) {
		const uint32_t *record = g_arena_ring + sequence * ARENA_STLOG_STRIDE_WORDS;
		if (record[0] != pc || record[1] != address ||
		    record[2] != value || record[4] != size)
			continue;
		if (!found) first = sequence;
		found++;
	}
	if (first_sequence) *first_sequence = first;
	if (matches) *matches = found;
	return true;
}

extern "C" bool ppc_jit_tracedb_range_count(uint64_t begin, uint64_t end,
	uint32_t address, uint32_t bytes, uint64_t *last_sequence,
	uint32_t *last_pc, uint32_t *last_value, uint32_t *matches)
{
	if (last_sequence) *last_sequence = 0;
	if (last_pc) *last_pc = 0;
	if (last_value) *last_value = 0;
	if (matches) *matches = 0;
	if (s_arena_state != 1 || g_arena_ring == NULL || !bytes ||
	    (uint64_t)address + bytes > 0x100000000ULL)
		return false;
	const uint64_t head = __atomic_load_n(&g_arena_head, __ATOMIC_ACQUIRE);
	const uint64_t capacity = __atomic_load_n(&g_arena_cap, __ATOMIC_RELAXED);
	if (begin > end || end > head || end > capacity)
		return false;
	uint32_t found = 0, pc = 0, value = 0;
	uint64_t last = 0;
	const uint64_t range_end = (uint64_t)address + bytes;
	for (uint64_t sequence = begin; sequence < end; sequence++) {
		const uint32_t *record = g_arena_ring + sequence * ARENA_STLOG_STRIDE_WORDS;
		const uint64_t store_end = (uint64_t)record[1] + record[4];
		if (!record[4] || store_end <= address || record[1] >= range_end)
			continue;
		found++; last = sequence; pc = record[0]; value = record[2];
	}
	if (last_sequence) *last_sequence = last;
	if (last_pc) *last_pc = pc;
	if (last_value) *last_value = value;
	if (matches) *matches = found;
	return true;
}

static void arena_stlog_drain(void)
{
	/* Crash-first-wins: if the SIGSEGV path already drained (async-signal-safe), the
	 * atexit stdio drain must not re-open/re-write the same file. */
	if (s_arena_drained)
		return;
	s_arena_drained = 1;
	const char *path = getenv("NS_M18_TRACEDB_JIT");
	if (!path || !*path || !g_arena_ring)
		return;
	FILE *fp = fopen(path, "w");
	if (!fp) {
		fprintf(stderr, "[TRACEDB-JIT] FAILED to open %s for drain\n", path);
		return;
	}
	/* Same header the interp seam writes: absolute lo:hi so the fold tool region_set matches. */
	fprintf(fp, "# HEAVY store-tracedb; regions=0x%08x:0x%08x",
	        s_arena_region_lo[0], s_arena_region_hi[0]);
	for (int region = 1; region < s_arena_region_count; region++)
		fprintf(fp, ",0x%08x:0x%08x",
		        s_arena_region_lo[region], s_arena_region_hi[region]);
	fputc('\n', fp);
	fprintf(fp, "# source=JIT-inline arena capture (NS_M18_TRACEDB_JIT); covered opcodes="
	            "stw/stwu/stwx/stwux/stwbrx,sth/sthu/sthx/sthux,stb/stbu/stbx/stbux,stvx/stvxl; "
	            "NOT covered: sthbrx/stmw/stwcx./FP (known boundary)\n");
	if (s_arena_pc_filter)
	{
		fprintf(fp, "# writer-pcs=0x%08x:0x%08llx", s_arena_pc_lo,
		        (unsigned long long)s_arena_pc_hi);
		if (s_arena_pc_count == 2)
			fprintf(fp, ",0x%08x:0x%08llx", s_arena_pc_lo2,
			        (unsigned long long)s_arena_pc_hi2);
		fprintf(fp, " (NS_M18_TRACEDB_JIT_PCS)\n");
	}
	unsigned long long n = g_arena_head;
	if (n > g_arena_cap) n = g_arena_cap;
	for (unsigned long long i = 0; i < n; i++) {
		uint32_t *e = &g_arena_ring[i * ARENA_STLOG_STRIDE_WORDS];
		fprintf(fp, "ST #%llu pc=0x%08x addr=0x%08x val=0x%08x sz=%u r24=0x%08x\n",
		        i, e[0], e[1], e[2], e[4], e[3]);
	}
	if (g_arena_cap && n >= g_arena_cap)
		fprintf(fp, "# %s", s_arena_saturation_note);
	fflush(fp);
	arena_routing_drain(fileno(fp));
	fclose(fp);
	fprintf(stderr, "[TRACEDB-JIT] drained %llu record(s) -> %s\n", n, path);
	if (g_arena_cap && n >= g_arena_cap)
		fprintf(stderr, "[TRACEDB-JIT] %s", s_arena_saturation_note);
}

static void arena_prehistory_write_clean_header(FILE *fp)
{
	fprintf(fp, "# HEAVY store-tracedb; regions=0x%08x:0x%llx",
	    s_arena_prehistory_region_lo[0],
	    (unsigned long long)s_arena_prehistory_region_hi[0]);
	for (int region = 1; region < s_arena_prehistory_region_count; region++)
		fprintf(fp, ",0x%08x:0x%llx",
		    s_arena_prehistory_region_lo[region],
		    (unsigned long long)s_arena_prehistory_region_hi[region]);
	fputc('\n', fp);
	fprintf(fp, "# namespace=JIT-inline-prehistory reason=%s generation=%llu->%llu head=%llu capacity=%llu overflow=%llu inflight=%llu settled=%u later-resets=%llu\n",
	    s_arena_prehistory_reason,
	    (unsigned long long)s_arena_prehistory_generation_before,
	    (unsigned long long)s_arena_prehistory_generation_after,
	    (unsigned long long)__atomic_load_n(&s_arena_prehistory_head,
	        __ATOMIC_ACQUIRE),
	    (unsigned long long)s_arena_prehistory_cap,
	    (unsigned long long)s_arena_prehistory_overflow,
	    (unsigned long long)__atomic_load_n(&s_arena_prehistory_inflight,
	        __ATOMIC_ACQUIRE), s_arena_prehistory_settled,
	    (unsigned long long)s_arena_prehistory_later_resets);
	fprintf(fp, "# source=JIT-inline frozen prehistory (NS_M18_TRACEDB_JIT_PREHISTORY); covered opcodes=stw/stwu/stwx/stwux/stwbrx,sth/sthu/sthx/sthux,stb/stbu/stbx/stbux,stvx/stvxl; NOT covered: sthbrx/stmw/stwcx./FP (known boundary)\n");
}

static void arena_prehistory_drain(void)
{
	if (s_arena_prehistory_drained || s_arena_prehistory_state != 1)
		return;
	s_arena_prehistory_drained = 1;
	if (!s_arena_prehistory_frozen)
		arena_prehistory_freeze(false, true);
	const char *path = getenv("NS_M18_TRACEDB_JIT_PREHISTORY");
	if (!path || !*path || !s_arena_prehistory_ring) return;
	FILE *fp = fopen(path, "w");
	if (!fp) {
		fprintf(stderr, "[TRACEDB-JIT-PREHISTORY] FAILED to open %s for drain\n",
		    path);
		return;
	}
	arena_prehistory_write_clean_header(fp);
	const uint64_t head = __atomic_load_n(&s_arena_prehistory_head,
	    __ATOMIC_ACQUIRE);
	const uint64_t count = head < s_arena_prehistory_cap
	    ? head : s_arena_prehistory_cap;
	for (uint64_t i = 0; i < count; i++) {
		uint32_t *e = s_arena_prehistory_ring + i * ARENA_STLOG_STRIDE_WORDS;
		fprintf(fp, "ST #%llu pc=0x%08x addr=0x%08x val=0x%08x sz=%u r24=0x%08x\n",
		    (unsigned long long)i, e[0], e[1], e[2], e[4], e[3]);
	}
	fflush(fp); fclose(fp);
	fprintf(stderr, "[TRACEDB-JIT-PREHISTORY] drained %llu record(s) generation=%llu -> %s%s\n",
	    (unsigned long long)count,
	    (unsigned long long)s_arena_prehistory_generation_before, path,
	    !s_arena_prehistory_settled || head >= s_arena_prehistory_cap ||
	        s_arena_prehistory_overflow
	        ? " (INCOMPLETE)" : "");
}

/*
 * #205 CRASH DRAIN -- async-signal-safe twin of arena_stlog_drain().
 *
 * Called from the emulator's SIGSEGV/SIGBUS crash path (sheepshaver_glue.cpp
 * sigsegv_handler, alongside ppc_jit_r24ring_crash_flush / ns_m18_t68k_crash_flush),
 * where atexit will NOT run (EXIT 133). MUST use ONLY async-signal-safe operations
 * (signal-safety(7)): the fd was pre-opened at arm time, records are formatted by the
 * hand-rolled itoa/hex helpers in tracedb_sigsafe.h, and everything is emitted with
 * write(2) -- NO fopen/fprintf/malloc, so a heap-corruption crash (the typical
 * #201-class wall, where the fault can land while the malloc lock is held) cannot
 * deadlock this drain. Emits the EXACT text arena_stlog_drain() writes, so a fold
 * of a crash-drained log is unchanged.
 */
static void arena_stlog_crash_drain(void)
{
	if (s_arena_drained || !g_arena_ring || s_arena_crash_fd < 0)
		return;
	s_arena_drained = 1;
	int fd = s_arena_crash_fd;

	/* Header line 1: "# HEAVY store-tracedb; regions=0x<lo>:0x<hi>\n" (matches the
	 * stdio drain so the fold tool's region_set parse is byte-identical). */
	char hb[8];
	TDB_PUTS(fd, "# HEAVY store-tracedb; regions=0x");
	tdb_hex8(hb, s_arena_region_lo[0]); tdb_safe_write(fd, hb, 8);
	TDB_PUTS(fd, ":0x");
	tdb_hex8(hb, s_arena_region_hi[0]); tdb_safe_write(fd, hb, 8);
	for (int region = 1; region < s_arena_region_count; region++) {
		TDB_PUTS(fd, ",0x");
		tdb_hex8(hb, s_arena_region_lo[region]); tdb_safe_write(fd, hb, 8);
		TDB_PUTS(fd, ":0x");
		tdb_hex8(hb, s_arena_region_hi[region]); tdb_safe_write(fd, hb, 8);
	}
	/* Header line 2: provenance + covered-opcode note (marks this as a crash drain). */
	TDB_PUTS(fd, "\n# source=JIT-inline arena capture (NS_M18_TRACEDB_JIT); CRASH-DRAINED "
	             "(async-signal-safe write on SIGSEGV/SIGBUS); covered opcodes="
	             "stw/stwu/stwx/stwux/stwbrx,sth/sthu/sthx/sthux,stb/stbu/stbx/stbux,stvx/stvxl; "
	             "NOT covered: sthbrx/stmw/stwcx./FP (known boundary)\n");
	if (s_arena_pc_filter) {
		TDB_PUTS(fd, "# writer-pcs=0x");
		tdb_hex8(hb, s_arena_pc_lo); tdb_safe_write(fd, hb, 8);
		TDB_PUTS(fd, ":0x");
		if (s_arena_pc_hi == 0x100000000ULL)
			TDB_PUTS(fd, "100000000");
		else {
			tdb_hex8(hb, (uint32_t)s_arena_pc_hi); tdb_safe_write(fd, hb, 8);
		}
		if (s_arena_pc_count == 2) {
			TDB_PUTS(fd, ",0x");
			tdb_hex8(hb, s_arena_pc_lo2); tdb_safe_write(fd, hb, 8);
			TDB_PUTS(fd, ":0x");
			if (s_arena_pc_hi2 == 0x100000000ULL)
				TDB_PUTS(fd, "100000000");
			else {
				tdb_hex8(hb, (uint32_t)s_arena_pc_hi2); tdb_safe_write(fd, hb, 8);
			}
		}
		TDB_PUTS(fd, " (NS_M18_TRACEDB_JIT_PCS)\n");
	}

	unsigned long long n = g_arena_head;
	if (n > g_arena_cap) n = g_arena_cap;
	char batch[8192];
	int off = 0;
	for (unsigned long long i = 0; i < n; i++) {
		if (off + 128 > (int)sizeof(batch)) { tdb_safe_write(fd, batch, (size_t)off); off = 0; }
		uint32_t *e = &g_arena_ring[i * ARENA_STLOG_STRIDE_WORDS];
		off += tdb_fmt_st(batch + off, i, e[0], e[1], e[2], e[4], e[3]);
	}
	if (off) tdb_safe_write(fd, batch, (size_t)off);
	arena_routing_drain(fd);
	if (g_arena_cap && n >= g_arena_cap) {
		TDB_PUTS(fd, "# ");
		TDB_PUTS(fd, s_arena_saturation_note);
	}

	/* A short breadcrumb to stderr (fd 2) -- still write()-only, still signal-safe. */
	TDB_PUTS(2, "[TRACEDB-JIT] crash-drained arena store ring via async-signal-safe write()\n");
	if (g_arena_cap && n >= g_arena_cap) {
		TDB_PUTS(2, "[TRACEDB-JIT] ");
		TDB_PUTS(2, s_arena_saturation_note);
	}
}

static void arena_prehistory_put_udec(int fd, uint64_t value)
{
	char buf[32]; const int n = tdb_udec(buf, value);
	tdb_safe_write(fd, buf, (size_t)n);
}

static void arena_prehistory_crash_drain(void)
{
	if (s_arena_prehistory_drained || s_arena_prehistory_state != 1 ||
	    !s_arena_prehistory_ring || s_arena_prehistory_crash_fd < 0)
		return;
	if (!s_arena_prehistory_frozen)
		arena_prehistory_freeze(false, false);
	s_arena_prehistory_drained = 1;
	const int fd = s_arena_prehistory_crash_fd;
	char hb[8];
	TDB_PUTS(fd, "# HEAVY store-tracedb; regions=0x");
	tdb_hex8(hb, s_arena_prehistory_region_lo[0]); tdb_safe_write(fd, hb, 8);
	TDB_PUTS(fd, ":0x");
	if (s_arena_prehistory_region_hi[0] == 0x100000000ULL)
		TDB_PUTS(fd, "100000000");
	else {
		tdb_hex8(hb, (uint32_t)s_arena_prehistory_region_hi[0]);
		tdb_safe_write(fd, hb, 8);
	}
	for (int region = 1; region < s_arena_prehistory_region_count; region++) {
		TDB_PUTS(fd, ",0x");
		tdb_hex8(hb, s_arena_prehistory_region_lo[region]);
		tdb_safe_write(fd, hb, 8); TDB_PUTS(fd, ":0x");
		if (s_arena_prehistory_region_hi[region] == 0x100000000ULL)
			TDB_PUTS(fd, "100000000");
		else {
			tdb_hex8(hb, (uint32_t)s_arena_prehistory_region_hi[region]);
			tdb_safe_write(fd, hb, 8);
		}
	}
	TDB_PUTS(fd, "\n# namespace=JIT-inline-prehistory CRASH-DRAINED generation-before=");
	arena_prehistory_put_udec(fd, s_arena_prehistory_generation_before);
	TDB_PUTS(fd, " generation-after=");
	arena_prehistory_put_udec(fd, s_arena_prehistory_generation_after);
	TDB_PUTS(fd, " head=");
	arena_prehistory_put_udec(fd, s_arena_prehistory_head);
	TDB_PUTS(fd, " capacity=");
	arena_prehistory_put_udec(fd, s_arena_prehistory_cap);
	TDB_PUTS(fd, " overflow=");
	arena_prehistory_put_udec(fd, s_arena_prehistory_overflow);
	TDB_PUTS(fd, " inflight=");
	arena_prehistory_put_udec(fd, s_arena_prehistory_inflight);
	TDB_PUTS(fd, " settled=");
	arena_prehistory_put_udec(fd, s_arena_prehistory_settled ? 1u : 0u);
	TDB_PUTS(fd, " later-resets=");
	arena_prehistory_put_udec(fd, s_arena_prehistory_later_resets);
	TDB_PUTS(fd, "\n# source=JIT-inline frozen prehistory (NS_M18_TRACEDB_JIT_PREHISTORY); CRASH-DRAINED\n");
	char batch[8192]; int off = 0;
	uint64_t count = s_arena_prehistory_head;
	if (count > s_arena_prehistory_cap) count = s_arena_prehistory_cap;
	for (uint64_t i = 0; i < count; i++) {
		if (off + 128 > (int)sizeof(batch)) {
			tdb_safe_write(fd, batch, (size_t)off); off = 0;
		}
		uint32_t *e = s_arena_prehistory_ring + i * ARENA_STLOG_STRIDE_WORDS;
		off += tdb_fmt_st(batch + off, i, e[0], e[1], e[2], e[4], e[3]);
	}
	if (off) tdb_safe_write(fd, batch, (size_t)off);
	TDB_PUTS(2, "[TRACEDB-JIT-PREHISTORY] crash-drained frozen sidecar\n");
}

/* Exported (single-TU header -> one definition, safe). Called by sigsegv_handler. */
extern "C" void ppc_jit_tracedb_crash_flush(void)
{
	arena_stlog_crash_drain();
	arena_prehistory_crash_drain();
}

static bool arena_stlog_parse_region(char *spec, uint32_t *lo, uint32_t *hi)
{
	char *colon = strchr(spec, ':');
	char *end_lo = NULL, *end_size = NULL;
	if (!colon || strchr(colon + 1, ':'))
		return false;
	*colon = 0;
	unsigned long long parsed_lo = strtoull(spec, &end_lo, 16);
	unsigned long long size = strtoull(colon + 1, &end_size, 16);
	unsigned long long parsed_hi = parsed_lo + size;
	if (!*spec || !*(colon + 1) || (end_lo && *end_lo) || (end_size && *end_size) ||
	    !size || parsed_lo > 0xffffffffULL || parsed_hi > 0x100000000ULL ||
	    parsed_hi <= parsed_lo)
		return false;
	*lo = (uint32_t)parsed_lo;
	*hi = (uint32_t)parsed_hi;
	return true;
}

static bool arena_stlog_parse_pc_range(char *spec, uint32_t *lo, uint64_t *hi)
{
	char *colon = strchr(spec, ':');
	char *end_lo = NULL, *end_size = NULL;
	if (!colon || strchr(colon + 1, ':'))
		return false;
	*colon = 0;
	unsigned long long parsed_lo = strtoull(spec, &end_lo, 16);
	unsigned long long size = strtoull(colon + 1, &end_size, 16);
	unsigned long long parsed_hi = parsed_lo + size;
	if (!*spec || !*(colon + 1) || (end_lo && *end_lo) || (end_size && *end_size) ||
	    !size || parsed_lo > 0xffffffffULL || parsed_hi > 0x100000000ULL ||
	    parsed_hi <= parsed_lo)
		return false;
	*lo = (uint32_t)parsed_lo;
	*hi = parsed_hi;
	return true;
}

int arena_prehistory_armed(void)
{
	if (s_arena_prehistory_state != 0)
		return s_arena_prehistory_state == 1;
	s_arena_prehistory_state = -1;
	const char *path = getenv("NS_M18_TRACEDB_JIT_PREHISTORY");
	if (!path || !*path || !strcmp(path, "0"))
		return 0;
	const char *regions = getenv("NS_M18_TRACEDB_JIT_PREHISTORY_REGIONS");
	if (!regions || !*regions) {
		fprintf(stderr, "[TRACEDB-JIT-PREHISTORY] INVALID: regions are required -- disabled\n");
		return 0;
	}
	const char *primary_path = getenv("NS_M18_TRACEDB_JIT");
	if (primary_path && *primary_path && !strcmp(path, primary_path)) {
		fprintf(stderr, "[TRACEDB-JIT-PREHISTORY] INVALID: sidecar path must differ from primary -- disabled\n");
		return 0;
	}
	char region_buf[512];
	strncpy(region_buf, regions, sizeof(region_buf) - 1);
	region_buf[sizeof(region_buf) - 1] = 0;
	char *save = NULL;
	for (char *spec = strtok_r(region_buf, ",", &save); spec;
	     spec = strtok_r(NULL, ",", &save)) {
		if (s_arena_prehistory_region_count >=
		        NS_M18_TRACEDB_JIT_PREHISTORY_MAX_REGIONS ||
		    !arena_stlog_parse_pc_range(spec,
		        &s_arena_prehistory_region_lo[s_arena_prehistory_region_count],
		        &s_arena_prehistory_region_hi[s_arena_prehistory_region_count])) {
			fprintf(stderr, "[TRACEDB-JIT-PREHISTORY] INVALID regions=%s (expected at most eight hex start:size ranges) -- disabled\n",
			    regions);
			s_arena_prehistory_region_count = 0;
			return 0;
		}
		s_arena_prehistory_region_count++;
	}
	uint64_t cap = 0x1000000u;
	const char *capenv = getenv("NS_M18_TRACEDB_JIT_PREHISTORY_CAP");
	if (capenv && *capenv) cap = strtoull(capenv, NULL, 16);
	if (!cap || cap > 0xffffffffu) {
		fprintf(stderr, "[TRACEDB-JIT-PREHISTORY] INVALID CAP=%s -- disabled\n",
		    capenv ? capenv : "(unset)");
		return 0;
	}
	s_arena_prehistory_ring = (uint32_t *)calloc(
	    (size_t)cap * ARENA_STLOG_STRIDE_WORDS, sizeof(uint32_t));
	if (!s_arena_prehistory_ring) {
		fprintf(stderr, "[TRACEDB-JIT-PREHISTORY] FAILED to allocate independent ring (%llu entries) -- disabled\n",
		    (unsigned long long)cap);
		return 0;
	}
	s_arena_prehistory_cap = cap;
	s_arena_prehistory_accepting = 1u;
	s_arena_prehistory_crash_fd = open(path,
	    O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (s_arena_prehistory_crash_fd < 0)
		fprintf(stderr, "[TRACEDB-JIT-PREHISTORY] WARNING: could not pre-open %s for crash drain (errno=%d)\n",
		    path, errno);
	s_arena_prehistory_state = 1;
	fprintf(stderr, "[TRACEDB-JIT-PREHISTORY] armed independent -> %s ; %d region(s); cap=%llu entries\n",
	    path, s_arena_prehistory_region_count, (unsigned long long)cap);
	atexit(arena_prehistory_drain);
	return 1;
}

/* Parse-once arm check. Returns 1 when NS_M18_TRACEDB_JIT names a log AND the ring is ready.
 * Called at the top of compile_one(), so the ring/region are finalized BEFORE the first
 * store is compiled (codegen bakes g_arena_ring / g_arena_cap / region as immediates). */
int arena_stlog_armed(void)
{
	if (__builtin_expect(s_arena_state >= 0, true))
		return s_arena_state;
	s_arena_state = 0;
	const char *path = getenv("NS_M18_TRACEDB_JIT");
	if (!path || !*path || !strcmp(path, "0"))
		return 0;

	/* Region: reuse NS_M18_TRACEDB_REGIONS (shared with the interp seam); inline the FIRST.
	 * #205: the default was the System zone alone (0x10000000:0x15890), which MISSED the
	 * adjacent heaps the crash walls live in (e.g. the #201 accl list nodes at ~0x1004xxxx).
	 * Widened the default to 0x10000000:0x50000 so it also covers 0x1004xxxx out of the box;
	 * override with NS_M18_TRACEDB_REGIONS for a tighter/other window. */
	s_arena_region_lo[0] = RAMBase;                    /* #1163: RAM-relative, was hardcoded 0x10000000 */
	s_arena_region_hi[0] = RAMBase + 0x50000;          /* System zone + adjacent heaps (accl nodes) */
	const char *rgns = getenv("NS_M18_TRACEDB_REGIONS");
	if (rgns && *rgns) {
		char buf[256];
		strncpy(buf, rgns, sizeof(buf) - 1);
		buf[sizeof(buf) - 1] = 0;
		char *save = NULL;
		char *spec = strtok_r(buf, ",", &save);
		int count = 0;
		while (spec) {
			/* Silently dropping a fifth region would manufacture false negatives.
			 * Four is the deliberate inline bound; reject the whole capture beyond it. */
			if (count >= NS_M18_TRACEDB_JIT_MAX_REGIONS ||
			    !arena_stlog_parse_region(spec, &s_arena_region_lo[count],
			        &s_arena_region_hi[count])) {
				fprintf(stderr, "[TRACEDB-JIT] INVALID NS_M18_TRACEDB_REGIONS=%s "
				        "(expected at most four hex lo:size ranges) -- capture disabled\n", rgns);
				return 0;
			}
			count++;
			spec = strtok_r(NULL, ",", &save);
		}
		if (!count) return 0;
		s_arena_region_count = count;
	}

	/* The EA range may be reused by unrelated allocators before the driver owns it.
	 * Bake one writer-PC range into codegen so those earlier stores cannot fill the
	 * earliest-record ring and manufacture a false producer history. No selector means
	 * no check in emitted guest code and preserves the existing generated byte stream. */
	const char *pcs = getenv("NS_M18_TRACEDB_JIT_PCS");
	if (pcs && *pcs) {
		char buf[192];
		strncpy(buf, pcs, sizeof(buf) - 1);
		buf[sizeof(buf) - 1] = 0;
		char *second = strchr(buf, ',');
		if (second) {
			*second++ = 0;
			/* As with address regions, ignored writer ranges would turn a scoped miss
			 * into a false negative. Keep the inline filter bounded and fail-loud. */
			if (strchr(second, ',')) {
				fprintf(stderr, "[TRACEDB-JIT] INVALID NS_M18_TRACEDB_JIT_PCS=%s "
				        "(expected at most two hex lo:size ranges) -- capture disabled\n", pcs);
				return 0;
			}
		}
		if (!arena_stlog_parse_pc_range(buf, &s_arena_pc_lo, &s_arena_pc_hi) ||
		    (second && !arena_stlog_parse_pc_range(second, &s_arena_pc_lo2, &s_arena_pc_hi2))) {
			fprintf(stderr, "[TRACEDB-JIT] INVALID NS_M18_TRACEDB_JIT_PCS=%s "
			        "(expected hex lo:size[,lo:size]) -- capture disabled\n", pcs);
			return 0;
		}
		if (second)
			s_arena_pc_count = 2;
		s_arena_pc_filter = 1;
	}

	uint32_t cap = 0x800000;   /* 8M entries default */
	const char *capenv = getenv("NS_M18_TRACEDB_JIT_CAP");
	if (capenv && *capenv) {
		uint32_t c = (uint32_t)strtoul(capenv, NULL, 16);
		if (c) cap = c;
	}
	g_arena_ring = (uint32_t *)calloc((size_t)cap * ARENA_STLOG_STRIDE_WORDS, sizeof(uint32_t));
	if (!g_arena_ring) {
		fprintf(stderr, "[TRACEDB-JIT] FAILED to allocate ring (%u entries) -- capture disabled\n", cap);
		return 0;
	}
	g_arena_cap  = cap;
	g_arena_head = 0;


	/* #205: pre-open the crash-drain fd NOW (normal context) so the SIGSEGV/SIGBUS
	 * handler can drain with write(2) only. O_TRUNC because the clean-exit stdio drain
	 * opens the same path with "w"; whichever fires (guarded by s_arena_drained) owns it. */
	s_arena_crash_fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (s_arena_crash_fd < 0)
		fprintf(stderr, "[TRACEDB-JIT] WARNING: could not pre-open %s for crash-drain "
		        "(errno=%d) -- only the atexit drain will fire\n", path, errno);

	fprintf(stderr, "[TRACEDB-JIT] armed -> %s ; inline region [0x%08x,0x%08x)",
	        path, s_arena_region_lo[0], s_arena_region_hi[0]);
	for (int region = 1; region < s_arena_region_count; region++)
		fprintf(stderr, " + [0x%08x,0x%08x)",
		        s_arena_region_lo[region], s_arena_region_hi[region]);
	fprintf(stderr, " ; cap=%u entries\n", cap);
	if (s_arena_pc_filter)
	{
		fprintf(stderr, "[TRACEDB-JIT] writer-PC filter [0x%08x,0x%08llx)",
		        s_arena_pc_lo, (unsigned long long)s_arena_pc_hi);
		if (s_arena_pc_count == 2)
			fprintf(stderr, " + [0x%08x,0x%08llx)", s_arena_pc_lo2,
			        (unsigned long long)s_arena_pc_hi2);
		fprintf(stderr, " baked into codegen\n");
	}
	atexit(arena_stlog_drain);
	s_arena_state = 1;
	return 1;
}

#else /* !ARENA_TRACEDB_IMPLEMENTATION */

extern uint32_t *g_arena_ring;
extern uint64_t  g_arena_head;
extern uint32_t  g_arena_cap;
extern uint64_t  s_arena_generation;
extern uint32_t  s_arena_region_lo[NS_M18_TRACEDB_JIT_MAX_REGIONS];
extern uint32_t  s_arena_region_hi[NS_M18_TRACEDB_JIT_MAX_REGIONS];
extern int       s_arena_region_count;
extern uint32_t  s_arena_pc_lo;
extern uint64_t  s_arena_pc_hi;
extern uint32_t  s_arena_pc_lo2;
extern uint64_t  s_arena_pc_hi2;
extern int       s_arena_pc_count;
extern uint32_t  s_arena_compile_pc;
extern uint32_t  s_arena_compile_opcode;
extern int       s_arena_pc_filter;
extern int       s_arena_state;
extern unsigned long long s_arena_overflow;

extern uint32_t *s_arena_prehistory_ring;
extern uint32_t  s_arena_prehistory_region_lo[NS_M18_TRACEDB_JIT_PREHISTORY_MAX_REGIONS];
extern uint64_t  s_arena_prehistory_region_hi[NS_M18_TRACEDB_JIT_PREHISTORY_MAX_REGIONS];
extern int       s_arena_prehistory_region_count;
extern uint64_t  s_arena_prehistory_generation_before;
extern uint64_t  s_arena_prehistory_generation_after;
extern uint64_t  s_arena_prehistory_head;
extern uint64_t  s_arena_prehistory_cap;
extern uint64_t  s_arena_prehistory_overflow;
extern uint64_t  s_arena_prehistory_later_resets;
extern int       s_arena_prehistory_state;
extern bool      s_arena_prehistory_frozen;
extern bool      s_arena_prehistory_settled;
extern uint32_t  s_arena_prehistory_accepting;
extern uint64_t  s_arena_prehistory_inflight;

extern bool arena_routing_enabled(void);
#if !defined(PPC_JIT_STANDALONE_HARNESS)
extern int s_routing_gate;
extern void arena_routing_before(const void *regs, uint64_t destination, uint32_t ea,
    uint32_t raw, uint64_t pc_op, uint64_t site, uint32_t lane);
extern void arena_routing_after(const void *regs, uint64_t destination, uint32_t ea,
    uint32_t raw, uint64_t pc_op, uint64_t site, uint32_t lane);
#endif
extern int arena_prehistory_armed(void);
extern int arena_stlog_armed(void);
extern "C" bool ppc_jit_tracedb_status(uint64_t *head, uint64_t *capacity,
                                        uint64_t *overflow, uint64_t *generation);
extern "C" bool ppc_jit_tracedb_reset_window(void);
extern "C" bool ppc_jit_tracedb_match(uint64_t begin, uint64_t end,
    uint32_t pc, uint32_t address, uint32_t value, uint32_t size,
    uint64_t *first_sequence, uint32_t *matches);
extern "C" bool ppc_jit_tracedb_range_count(uint64_t begin, uint64_t end,
    uint32_t address, uint32_t bytes, uint64_t *last_sequence,
    uint32_t *last_pc, uint32_t *last_value, uint32_t *matches);
extern "C" void ppc_jit_tracedb_crash_flush(void);

#endif /* ARENA_TRACEDB_IMPLEMENTATION */

static inline int arena_stlog_pc_allowed(uint32_t pc)
{
	return !s_arena_pc_filter ||
	       ((uint64_t)pc >= s_arena_pc_lo && (uint64_t)pc < s_arena_pc_hi) ||
	       (s_arena_pc_count == 2 &&
	        (uint64_t)pc >= s_arena_pc_lo2 && (uint64_t)pc < s_arena_pc_hi2);
}

#endif /* ARENA_TRACEDB_H */
