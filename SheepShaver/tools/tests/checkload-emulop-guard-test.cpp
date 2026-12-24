/*
 * #1954 fixture: executes the ACTUAL 68k OP_CHECKLOAD case (spliced from
 * src/emul_op.cpp) and the ACTUAL CheckLoad span funnel (spliced from
 * src/rsrc_patches.cpp) against a fake guest memory, so a revert of the guard
 * is observed as behaviour, not as a missing string.
 *
 * The flat accessors below model the real failure: a flat read past the end of
 * the fake RAM aborts with "FLAT ACCESS OFF RAM", which is what a SIGSEGV off
 * the NATMEM mapping is in the emulator (#1758).  test_checkload_emulop_guard.py
 * compiles this once per case/mutation and runs one scenario per process, so the
 * witness budgets (function-local statics) start fresh each time.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

typedef uint8_t uint8;
typedef uint16_t uint16;
typedef uint32_t uint32;
typedef uint64_t uint64;
typedef int16_t int16;
typedef int32_t int32;

#include "rsrc_patches.h"
#include "hle_guest_span.h"

/* Unrelated default-off observer dependency only. Preserve the original span
 * funnel, CheckLoad arguments, serving reads and every guard mutation below. */
void ns_lodr_candidate_view(uint32_t, int, uint32_t, uint32_t, uint32_t,
                            const void *, uint32_t, bool) {}


struct M68kRegisters { uint32 d[8]; uint32 a[8]; uint16 sr; };
enum { OP_CHECKLOAD = 1 };

/* ---- fake guest memory ------------------------------------------------- */
static const uint32 kRamSize = 0x10000;          /* guest RAM is [0, kRamSize) */
static const uint32 kXlateBase = 0x10000000;     /* a logical window ABOVE RAM ... */
static const uint32 kXlateLen = 0x1000;          /* ... that translates to ... */
static const uint32 kXlatePhys = 0x8000;         /* ... this physical span in RAM */
static uint8 ram[kRamSize];

static void put32(uint32 a, uint32 v)
{
	ram[a] = v >> 24; ram[a + 1] = v >> 16; ram[a + 2] = v >> 8; ram[a + 3] = v;
}

static void flat_check(uint32 a, uint32 len, const char *what)
{
	if ((uint64_t)a + len > kRamSize) {
		fprintf(stderr, "[FIXTURE] FLAT ACCESS OFF RAM %s addr=%08x len=%u\n", what, a, len);
		abort();
	}
}
static uint32 ReadMacInt32(uint32 a)
{
	flat_check(a, 4, "ReadMacInt32");
	return ((uint32)ram[a] << 24) | ((uint32)ram[a + 1] << 16) | ((uint32)ram[a + 2] << 8) | ram[a + 3];
}
static uint32 ReadMacInt16(uint32 a)
{
	flat_check(a, 2, "ReadMacInt16");
	return ((uint32)ram[a] << 8) | ram[a + 1];
}
static uint8 *Mac2HostAddr(uint32 a)
{
	flat_check(a, 1, "Mac2HostAddr");
	return ram + a;
}

/* ---- stand-ins for the helper and the gate ----------------------------- */
static int g_gate = 1;
static int g_helper_calls = 0;

extern "C" int ns_m18_hle_guest_buffer_xlate_on(void) { return g_gate; }

extern "C" const char *vm_guest_buffer_reason_name(int reason)
{
	switch (reason) {
	case VMGB_SERVED_HOST_REGION: return "host-region";
	case VMGB_SERVED_TRANSLATED: return "translated";
	case VMGB_REFUSED_ZERO_LEN: return "zero-len";
	case VMGB_REFUSED_WRAP: return "wrap";
	case VMGB_REFUSED_MMIO: return "mmio";
	default: return "no-translation";
	}
}

/* Models vm_guest_buffer_host_ex(): whole span in RAM -> served; whole span in
 * the translated window -> served at the physical alias; otherwise refused. */
extern "C" uint8_t *vm_guest_buffer_host_ex(uint32_t addr, uint32_t len, int *out_reason,
                                            uint32_t *out_pa, int *out_arch)
{
	g_helper_calls++;
	int reason;
	uint32 pa = 0;
	uint8 *host = NULL;
	if (len == 0) {
		reason = VMGB_REFUSED_ZERO_LEN;
	} else if ((uint64_t)addr + len > 0x100000000ull) {
		reason = VMGB_REFUSED_WRAP;
	} else if ((uint64_t)addr + len <= kRamSize) {
		reason = VMGB_SERVED_HOST_REGION;
		host = ram + addr;
	} else if (addr >= kXlateBase && (uint64_t)addr + len <= (uint64_t)kXlateBase + kXlateLen) {
		reason = VMGB_SERVED_TRANSLATED;
		pa = kXlatePhys + (addr - kXlateBase);
		host = ram + pa;
	} else {
		reason = VMGB_REFUSED_NO_TRANSLATION;
	}
	if (out_reason) *out_reason = reason;
	if (out_pa) *out_pa = pa;
	if (out_arch) *out_arch = host ? -1 : 0;
	return host;
}

/* #2017: the funnel counts every answer into the per-site REPORT. */
static int g_count[NS_HLE_SITE_COUNT], g_count_refused[NS_HLE_SITE_COUNT];
extern "C" void ns_hle_guest_span_count(int site, uint32_t, int ok, int)
{
	if (site < 0 || site >= NS_HLE_SITE_COUNT) {
		fprintf(stderr, "[FIXTURE] count for bad site %d\n", site);
		abort();
	}
	g_count[site]++;
	if (!ok)
		g_count_refused[site]++;
}

/* ---- CheckLoad recorder -------------------------------------------------- */
struct Call { int n; uint32 type; int16 id; uint16 *p; uint32 size, declared, res_ea, handle_ea; };
static Call g_call;

void CheckLoad(uint32 type, int16 id, uint16 *p, uint32 size, uint32 declared_size, uint32 resource_ea, uint32 handle_ea, uint64_t)
{
	if (p == NULL) {
		fprintf(stderr, "[FIXTURE] CheckLoad called with a NULL payload\n");
		abort();
	}
	g_call.n++;
	g_call.type = type; g_call.id = id; g_call.p = p; g_call.size = size; g_call.declared = declared_size;
	g_call.res_ea = resource_ea; g_call.handle_ea = handle_ea;
}

static void VideoServiceDynamicModeFromCheckLoad(uint32) {}
static void ns_m18_nr_create_smoke(void) {}
static inline void ns_publish_guest_host_signatures(void) {}

/* ---- the production code under test ----------------------------------- */
/* #2847 B-prime: the funnel stages a discontiguous payload only with NS_M18_XLATE armed;
 * this fixture never arms it, so staging never happens and the commit is a no-op. */
static inline unsigned char *ns_check_load_stage(uint32, uint32, uint32) { return NULL; }
void ns_check_load_stage_commit(void) {}
/* EXTRACTED_RSRC_FUNNEL */

// This fixture measures span serving; lifecycle authority has its own actual
// header state-machine fixture in test_video_call_context.py.
uint64_t NsVMHybridLoadBegin(uint32,int16) { return 0; }
void NsVMHybridLoadAbandon(uint64_t) {}
void NsVMHybridLoadUnknown(uint32,const char *,int16) {}
void check_load_invoc_with_vm_attempt(uint32 type,int16 id,uint32 h,uint64 vm_attempt)
/* EXTRACTED_CHECK_LOAD_INVOC_BODY */
extern "C" void check_load_invoc(uint32 type,int16 id,uint32 h)
{ check_load_invoc_with_vm_attempt(type,id,h,0); }

static void run_op_checkload(M68kRegisters *r)
{
	switch (OP_CHECKLOAD) {
	/* EXTRACTED_OP_CHECKLOAD_CASE */
	}
}

/* ---- scenarios ----------------------------------------------------------- */
#define EXPECT(c) do { if (!(c)) { fprintf(stderr, "[FIXTURE] EXPECT FAILED line %d: %s\n", __LINE__, #c); abort(); } } while (0)

static const uint32 kType = 0x49434e23; /* 'ICN#' */
static const uint32 kSP = 0x0f00;       /* 68k stack frame: type at A7 */
static const uint32 kIdSlot = 0x0f10;   /* id at A2 */

/* Build a resource with a 32-bit-zone header: flags at mp-12 (low byte = size
 * correction), block size INCLUDING the header at mp-8.  `size` is the logical
 * length CheckLoad must receive; the block size is size + 12 + kCorr. */
static const uint32 kCorr = 6;
static void make_resource(uint32 h, uint32 mp, uint32 size)
{
	put32(h, mp);
	if (mp >= 12 && (uint64_t)mp + 0 <= kRamSize) {
		put32(mp - 12, 0xAB200000u | kCorr);
		put32(mp - 8, size + 12 + kCorr);
	}
}

static uint32 call68k(uint32 handle)
{
	M68kRegisters r;
	memset(&r, 0, sizeof(r));
	put32(kSP, kType);
	ram[kIdSlot] = 0x00; ram[kIdSlot + 1] = 0x80;
	r.a[7] = kSP;
	r.a[2] = kIdSlot;
	r.a[0] = handle;
	run_op_checkload(&r);
	EXPECT(r.a[7] == kSP + 4);  /* the stub's frame is popped on every path */
	return r.a[7];
}

int main(int argc, char **argv)
{
	if (argc != 2) { fprintf(stderr, "usage: %s scenario\n", argv[0]); return 2; }
	const char *s = argv[1];
	memset(&g_call, 0, sizeof(g_call));

	if (!strcmp(s, "served")) {
		make_resource(0x1000, 0x2008, 0x40);
		call68k(0x1000);
		EXPECT(g_call.n == 1);
		EXPECT(g_call.type == kType && g_call.id == 0x80);
		EXPECT(g_call.p == (uint16 *)(ram + 0x2008));
		EXPECT(g_call.size == 0x40);
		EXPECT(g_call.res_ea == 0x2008 && g_call.handle_ea == 0x1000);
		EXPECT(g_helper_calls == 3);
		/* #2017: every span counted, against the 68k site's REPORT row. */
		EXPECT(g_count[NS_HLE_SITE_CHECKLOAD_EMULOP] == 3);
		EXPECT(g_count[NS_HLE_SITE_CHECKLOAD_NATIVE] == 0);
		EXPECT(g_count_refused[NS_HLE_SITE_CHECKLOAD_EMULOP] == 0);
	} else if (!strcmp(s, "skip-wrap")) {
		/* #2017: a refusal no MMU state can cause (the handle span wraps the guest
		 * space) prints SKIPPED-PATCH on EVERY occurrence, long after the 8+8
		 * witness reserve is spent, and each one is counted as refused. */
		for (int i = 0; i < 20; i++) call68k(0xfffffffeu);
		EXPECT(g_call.n == 0);
		EXPECT(g_count[NS_HLE_SITE_CHECKLOAD_EMULOP] == 20);
		EXPECT(g_count_refused[NS_HLE_SITE_CHECKLOAD_EMULOP] == 20);
	} else if (!strcmp(s, "refuse-handle")) {
		/* The #1883 review 4.1 shape: a handle above RAMSize with no translation. */
		call68k(0x10000250 + 0x2000);
		EXPECT(g_call.n == 0);
		EXPECT(g_helper_calls == 1);
		EXPECT(g_count_refused[NS_HLE_SITE_CHECKLOAD_EMULOP] == 1);
	} else if (!strcmp(s, "refuse-sizeword")) {
		put32(0x1000, 0x00200000);  /* master pointer above RAM, untranslated */
		call68k(0x1000);
		EXPECT(g_call.n == 0);
		EXPECT(g_helper_calls == 2);
	} else if (!strcmp(s, "refuse-payload")) {
		/* Header in RAM, payload runs off the end of RAM. */
		make_resource(0x1000, kRamSize - 0x10, 0x100);
		call68k(0x1000);
		EXPECT(g_call.n == 0);
		EXPECT(g_helper_calls == 3);
	} else if (!strcmp(s, "translated")) {
		/* Handle above RAM but inside a translated window: served, not refused. */
		put32(kXlatePhys + 0x40, 0x3008);
		put32(0x2ffc, 0xAB200000u | kCorr);
		put32(0x3000, 0x20 + 12 + kCorr);
		call68k(kXlateBase + 0x40);
		EXPECT(g_call.n == 1);
		EXPECT(g_call.res_ea == 0x3008 && g_call.handle_ea == kXlateBase + 0x40);
		EXPECT(g_call.size == 0x20);
	} else if (!strcmp(s, "small-p")) {
		put32(0x1000, 4);           /* p < 12: p - 12 would wrap */
		call68k(0x1000);
		EXPECT(g_call.n == 0);
		EXPECT(g_helper_calls == 1);
	} else if (!strcmp(s, "null-p")) {
		put32(0x1000, 0);
		call68k(0x1000);
		EXPECT(g_call.n == 0);
		EXPECT(g_helper_calls == 1);
	} else if (!strcmp(s, "null-handle")) {
		call68k(0);
		EXPECT(g_call.n == 0);
		EXPECT(g_helper_calls == 0);
	} else if (!strcmp(s, "gate-off")) {
		/* Opt-out keeps the pre-#1954 flat lines and never consults the helper. */
		g_gate = 0;
		make_resource(0x1000, 0x2008, 0x40);
		call68k(0x1000);
		EXPECT(g_call.n == 1);
		EXPECT(g_call.p == (uint16 *)(ram + 0x2008) && g_call.size == 0x40);
		EXPECT(g_helper_calls == 0);
	} else if (!strcmp(s, "gate-off-above-ram")) {
		/* Documents WHY the guard exists: unguarded, this is a crash. */
		g_gate = 0;
		call68k(0x10000250 + 0x2000);
	} else if (!strcmp(s, "preserved-header")) {
		/* The PID63134 block at 00e07570, rebased to 0x2000: back-link, flags
		 * ab200006 (correction 6), block size 7e30, then the PACK payload at
		 * +0x10; the next block's header follows at +0x7e30.  CheckLoad must
		 * receive the logical 7e1e, never the block size, whose extent would
		 * cover that next header. */
		put32(0x2000, 0x00dffea0); put32(0x2004, 0xab200006);
		put32(0x2008, 0x00007e30); put32(0x200c, 0x00003044);
		put32(0x9e30, 0x00e07570); put32(0x9e34, 0x00000000);
		put32(0x9e38, 0x00fefdf0); put32(0x9e3c, 0x00eff860);
		put32(0x1000, 0x2010);
		call68k(0x1000);
		EXPECT(g_call.n == 1);
		EXPECT(g_call.size == 0x7e30 - 12 - 6);
		EXPECT(g_call.declared == 0x7e30);
		EXPECT(0x2010 + g_call.size <= 0x9e30);
	} else if (!strcmp(s, "bad-correction")) {
		/* A correction larger than the block owns nothing: CheckLoad still runs
		 * (the guest loaded the resource) but with an empty extent. */
		put32(0x1000, 0x2010);
		put32(0x2004, 0xab2000ff); put32(0x2008, 0x00000040);
		call68k(0x1000);
		EXPECT(g_call.n == 1 && g_call.size == 0 && g_call.declared == 0x40);
	} else if (!strcmp(s, "budget")) {
		/* 20 served + 12 refused on the 68k site, then 5 native calls.  Each site
		 * owns its budget, so the native site still prints its opening lines. */
		make_resource(0x1000, 0x2008, 0x40);
		for (int i = 0; i < 20; i++) call68k(0x1000);
		for (int i = 0; i < 12; i++) call68k(0x10002250);
		for (int i = 0; i < 5; i++) check_load_invoc(kType, 0x80, 0x1000);
		EXPECT(g_call.n == 25);
		/* #2017: the REPORT counts are NOT budgeted: all 20*3 + 12 68k spans and
		 * all 5*3 native spans, although only 16 + 8 lines printed. */
		EXPECT(g_count[NS_HLE_SITE_CHECKLOAD_EMULOP] == 72);
		EXPECT(g_count_refused[NS_HLE_SITE_CHECKLOAD_EMULOP] == 12);
		EXPECT(g_count[NS_HLE_SITE_CHECKLOAD_NATIVE] == 15);
	} else {
		fprintf(stderr, "unknown scenario %s\n", s);
		return 2;
	}
	fprintf(stderr, "[FIXTURE] OK %s\n", s);
	return 0;
}
