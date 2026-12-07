/* Unit tests for NS_FP_TBSTORE_WATCH (ns_fp_tbstore_watch.h / .cpp, #1959 step 2).
 *
 * WHY THESE EXIST.  The #1959 step-2 decision rule reads three things from this watch: whether
 * a stored double has the timebase shape the step-1 victims carry, whether the store's target
 * is in `low`, and whether it happened BEFORE the guest's first bomb-shaped DSErrCode.  A wrong
 * answer to any of them becomes a wrong SUPPORTED/REFUTED verdict that no boot can expose.  So
 * each predicate is checked case by case against the real step-1 victim bits, and a MUTATION
 * CHECK re-runs the same case table against deliberately broken predicates and requires every
 * mutant to be caught.  A table that a mutant survives is too weak to certify the predicate.
 *
 * WHAT THEY DO NOT SHOW.  That the interpreter hook fires for every double FP store, or that the
 * JIT decline routes every such store to it.  The boot-log `[FP-TBSTORE] ROUTE ... witness=LIVE`
 * and `jit_declined=` fields own that.  For the step-3 extension (native mode, lanes, rings,
 * T1/T2), that each emulator lane's hook fires is owned by `make test-jit-fptb-native` and the
 * boot-log `[FP-TBSTORE] LANE ... witness=` lines; this file owns the predicates, the rings,
 * the trigger budget and the once-per-kind image.
 */
#include "ns_fp_tbstore_watch.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <strings.h>
#include <unistd.h>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

/* ---- the TB-double shape table (bits from #1959 step 1, issuecomment-5809433107) ---- */
struct DCase { uint64_t bits; int tb; const char *why; };
static const DCase k_dcases[] = {
	{ 0x41ffb0ab75a00000ull, 1, "Q1c CFM victim, 340.270 s" },
	{ 0x42053a6466680000ull, 1, "i1650 S victim, 455.870 s" },
	{ 0x41ef64eeb1c00000ull, 1, "O1 victim, 168.547 s" },
	{ 0x41f44d89cda00000ull, 1, "B2 victim, 218.001 s" },
	{ 0x4206d08828400000ull, 1, "VC MM header, 489.939 s" },
	{ 0x41ffbfe40086993cull, 0, "c2 bytes at exit: high word + a pointer, not integer-valued" },
	{ 0x3ff0000000000000ull, 0, "1.0" },
	{ 0x0000000000000000ull, 0, "0.0" },
	{ 0xc1ffb0ab75a00000ull, 0, "negative of a victim" },
	{ 0x4167d78400000000ull, 1, "12,500,000 = 0.5 s, the lower bound" },
	{ 0x4167d783e0000000ull, 0, "12,499,999 = one tick under the bound" },
	{ 0x421bf08eb0000000ull, 1, "30,000,000,000 = 1200 s, the upper bound" },
	{ 0x421bf08eb0040000ull, 0, "30,000,000,001 = one tick over the bound" },
	{ 0x4160000000000000ull, 0, "2^23 = 8,388,608, in the exponent band but under 0.5 s" },
	{ 0x4220000000000000ull, 0, "2^35, above the band" },
	{ 0x41ffb0ab75a00001ull, 0, "a victim with the lowest mantissa bit set (fractional)" },
	{ 0x41ffb0ab75a80000ull, 0, "a victim + 0.5 (the first fractional bit at 2^33)" },
	{ 0x41f0000000000000ull, 1, "2^32: a conversion constant that is TB-shaped (a known false positive)" },
	{ 0x7ff0000000000000ull, 0, "+inf" },
	{ 0x7ff8000000000000ull, 0, "NaN" },
};

typedef int (*dpred_fn)(uint64_t);
static int real_d(uint64_t b) { return ns_fptb_is_tb_double(b); }

/* Mutants: one plausible slip each. */
static int mut_no_sign(uint64_t b)          /* forgot the sign test */
{ return ns_fptb_is_tb_double(b & ~(1ull << 63)); }
static int mut_no_integer(uint64_t b)       /* forgot the integer test */
{
	const uint32_t be = (uint32_t)(b >> 52) & 0x7ffu;
	if ((b >> 63) || be < 1046u || be > 1057u) return 0;
	const uint32_t e = be - 1023u;
	const uint64_t iv = ((1ull << 52) | (b & ((1ull << 52) - 1ull))) >> (52u - e);
	return iv >= NS_FPTB_MIN_TICKS && iv <= NS_FPTB_MAX_TICKS;
}
static int mut_integer_off_by_one(uint64_t b) /* integer mask one bit short */
{
	const uint32_t be = (uint32_t)(b >> 52) & 0x7ffu;
	if ((b >> 63) || be < 1046u || be > 1057u) return 0;
	const uint32_t e = be - 1023u;
	const uint64_t fr = b & ((1ull << 52) - 1ull);
	if (fr & ((1ull << (51u - e)) - 1ull)) return 0;
	const uint64_t iv = ((1ull << 52) | fr) >> (52u - e);
	return iv >= NS_FPTB_MIN_TICKS && iv <= NS_FPTB_MAX_TICKS;
}
static int mut_no_min(uint64_t b)           /* dropped the 0.5 s floor */
{
	const uint32_t be = (uint32_t)(b >> 52) & 0x7ffu;
	if ((b >> 63) || be < 1046u || be > 1057u) return 0;
	const uint32_t e = be - 1023u;
	const uint64_t fr = b & ((1ull << 52) - 1ull);
	if (fr & ((1ull << (52u - e)) - 1ull)) return 0;
	return (((1ull << 52) | fr) >> (52u - e)) <= NS_FPTB_MAX_TICKS;
}
static int mut_no_max(uint64_t b)           /* dropped the 1200 s ceiling */
{
	const uint32_t be = (uint32_t)(b >> 52) & 0x7ffu;
	if ((b >> 63) || be < 1046u || be > 1058u) return 0;
	const uint32_t e = be - 1023u;
	const uint64_t fr = b & ((1ull << 52) - 1ull);
	if (fr & ((1ull << (52u - e)) - 1ull)) return 0;
	return (((1ull << 52) | fr) >> (52u - e)) >= NS_FPTB_MIN_TICKS;
}
static int mut_highword_only(uint64_t b)    /* matched on the high word band alone */
{
	const uint32_t hi = (uint32_t)(b >> 32);
	return hi >= 0x4167d784u && hi <= 0x421bf08eu;
}
static int mut_strict_min(uint64_t b)       /* > instead of >= at the floor */
{ return ns_fptb_is_tb_double(b) && ns_fptb_ticks(b) > NS_FPTB_MIN_TICKS; }
static int mut_strict_max(uint64_t b)       /* < instead of <= at the ceiling */
{ return ns_fptb_is_tb_double(b) && ns_fptb_ticks(b) < NS_FPTB_MAX_TICKS; }

static int run_dtable(dpred_fn f, int verbose)
{
	int bad = 0;
	for (const DCase &c : k_dcases) {
		const int got = f(c.bits) ? 1 : 0;
		if (got != c.tb) {
			++bad;
			if (verbose) fprintf(stderr, "  shape case %016llx (%s): got %d want %d\n",
			                     (unsigned long long)c.bits, c.why, got, c.tb);
		}
	}
	return bad;
}

/* ---- the op predicate ---- */
struct OCase { uint32_t op; int st; const char *why; };
static const OCase k_ocases[] = {
	{ 0xd8210008u, 1, "stfd f1,8(r1)" },
	{ 0xd8040000u, 1, "stfd f0,0(r4) (the ROM BlockMove word)" },
	{ 0xdc3ffff8u, 1, "stfdu f1,-8(r31)" },
	{ 0x7c2415aeu, 1, "stfdx f1,r4,r2 (31/727)" },
	{ 0x7c2415eeu, 1, "stfdux f1,r4,r2 (31/759)" },
	{ 0xd0210008u, 0, "stfs f1,8(r1)" },
	{ 0xd4210008u, 0, "stfsu" },
	{ 0xc8210008u, 0, "lfd f1,8(r1)" },
	{ 0x7c24152eu, 0, "stfsx (31/663)" },
	{ 0x7c2417aeu, 0, "stfiwx (31/983)" },
	{ 0x7c2414aeu, 0, "lfdx (31/599)" },
	{ 0x7c0021ceu, 0, "stvx (31/231)" },
	{ 0x90210008u, 0, "stw" },
};

typedef int (*opred_fn)(uint32_t);
static int real_o(uint32_t op) { return ns_fptb_is_double_store_op(op); }
static int mut_o_no_x(uint32_t op) { const uint32_t p = op >> 26; return p == 54u || p == 55u; }
static int mut_o_with_single(uint32_t op) { const uint32_t p = op >> 26; return ns_fptb_is_double_store_op(op) || p == 52u || p == 53u; }
static int mut_o_xo_no_shift(uint32_t op)   /* read XO without the >>1 */
{
	const uint32_t p = op >> 26;
	if (p == 54u || p == 55u) return 1;
	return p == 31u && ((op & 0x3ffu) == 727u || (op & 0x3ffu) == 759u);
}
static int mut_o_loads_too(uint32_t op) { const uint32_t p = op >> 26; return ns_fptb_is_double_store_op(op) || p == 50u; }

static int run_otable(opred_fn f, int verbose)
{
	int bad = 0;
	for (const OCase &c : k_ocases) {
		const int got = f(c.op) ? 1 : 0;
		if (got != c.st) {
			++bad;
			if (verbose) fprintf(stderr, "  op case %08x (%s): got %d want %d\n", c.op, c.why, got, c.st);
		}
	}
	return bad;
}

/* ---- the low predicate ---- */
struct LCase { uint32_t ea; int pa_ok; uint32_t pa; int low; const char *why; };
static const LCase k_lcases[] = {
	{ 0x00805748u, 0, 0u, 1, "flat EA in low (Q1c victim), no PA" },
	{ 0x00805748u, 1, 0x00809748u, 1, "EA in low, PA relocated +0x4000" },
	{ 0x3f94af74u, 1, 0x0824df74u, 0, "file-mapped EA, PA in ram" },
	{ 0x3f94af74u, 1, 0x008c90f8u, 1, "translated EA whose PA lands in low" },
	{ 0x3f94af74u, 0, 0x008c90f8u, 0, "a PA that the query did not return is ignored" },
	{ 0x0bff2580u, 1, 0x0bff2580u, 0, "native stack (above low)" },
	{ 0x00eff000u, 0, 0u, 0, "EA == low_end" },
	{ 0x00efeff8u, 0, 0u, 1, "EA at the last low double" },
};
typedef int (*lpred_fn)(uint32_t, int, uint32_t);
static int real_l(uint32_t ea, int ok, uint32_t pa) { return ns_fptb_in_low(ea, ok, pa); }
static int mut_l_ea_only(uint32_t ea, int, uint32_t) { return ea < NS_FPTB_LOW_END; }
static int mut_l_ignore_ok(uint32_t ea, int, uint32_t pa) { return ea < NS_FPTB_LOW_END || pa < NS_FPTB_LOW_END; }
static int mut_l_le(uint32_t ea, int ok, uint32_t pa) { return ea <= NS_FPTB_LOW_END || (ok && pa <= NS_FPTB_LOW_END); }
static int mut_l_and(uint32_t ea, int ok, uint32_t pa) { return ea < NS_FPTB_LOW_END && (!ok || pa < NS_FPTB_LOW_END); }

static int run_ltable(lpred_fn f, int verbose)
{
	int bad = 0;
	for (const LCase &c : k_lcases) {
		const int got = f(c.ea, c.pa_ok, c.pa) ? 1 : 0;
		if (got != c.low) {
			++bad;
			if (verbose) fprintf(stderr, "  low case %08x/%d/%08x (%s): got %d want %d\n",
			                     c.ea, c.pa_ok, c.pa, c.why, got, c.low);
		}
	}
	return bad;
}

/* ---- recorder fakes ---- */
static uint16_t g_fake_af0 = 0xffffu;
static uint16_t fake_af0(void) { return g_fake_af0; }
static uint64_t g_fake_ms = 1000;
static uint64_t fake_clock(void) { return g_fake_ms; }
static uint64_t fake_tb(void) { return 8506750810ull + 2500000ull; }

static ns_fptb_store_t mk(uint32_t pc, uint32_t ea, uint64_t bits, int route, int pa_ok = 0, uint32_t pa = 0)
{
	ns_fptb_store_t s;
	memset(&s, 0, sizeof s);
	s.pc = pc; s.op = 0xd8210008u; s.ea = ea; s.bits = bits; s.route = route;
	s.pa_ok = pa_ok; s.pa = pa; s.base = ea - 8; s.r1 = 0x0bff2400u; s.lr = 0x500e1930u; s.msr = 0x3030u;
	return s;
}

static std::string slurp(const char *p)
{
	std::string out;
	FILE *f = fopen(p, "r");
	if (!f) return out;
	char buf[4096];
	size_t n;
	while ((n = fread(buf, 1, sizeof buf, f)) > 0) out.append(buf, n);
	fclose(f);
	return out;
}

/* ==== #1937/#1959 step-3 extension: mode, T1, T2 and 8-byte-op predicates, with mutants ====
 *
 * WHY.  A capture run is read through three new predicates -- which mode the knob selected,
 * "is this DSI the #1937 shape (T1)" and "is this the #1959 wild transfer (T2)" -- and through
 * the extension's rings, lane counters and once-per-kind RAM image.  A wrong predicate silently
 * spends the one RAM image on the wrong event (the #2027 VM-off smoke did exactly that before
 * the ROM exclusion), and no boot can show it afterwards.  Each table is the retained-dump
 * values that motivated it, and every mutant must fail its table. */

struct MCase { const char *v; int mode; const char *why; };
static const MCase k_mcases[] = {
	{ NULL, 0, "unset = decline (the step-2 behaviour)" },
	{ "", 0, "empty = decline" },
	{ "decline", 0, "decline" },
	{ "native", 1, "native" },
	{ "Native", -1, "case matters: refused, not guessed" },
	{ "nat", -1, "a prefix is refused" },
	{ "native ", -1, "trailing space is refused" },
	{ "declined", -1, "a longer word is refused" },
	{ "1", -1, "1 is a WATCH value, not a mode" },
};
typedef int (*mpred_fn)(const char *);
static int real_m(const char *v) { return ns_fptb_mode_parse(v); }
static int mut_m_prefix(const char *v)       /* matched on a prefix */
{
	if (!v || !*v) return 0;
	if (!strncmp(v, "native", strlen(v)) ) return 1;
	if (!strncmp(v, "decline", strlen(v))) return 0;
	return -1;
}
static int mut_m_nocase(const char *v)       /* case-insensitive */
{
	if (!v || !*v) return 0;
	if (!strcasecmp(v, "native")) return 1;
	if (!strcasecmp(v, "decline")) return 0;
	return -1;
}
static int mut_m_unknown_decline(const char *v) { const int m = ns_fptb_mode_parse(v); return m < 0 ? 0 : m; }
static int mut_m_unknown_native(const char *v) { const int m = ns_fptb_mode_parse(v); return m < 0 ? 1 : m; }
static int run_mtable(mpred_fn f, int verbose)
{
	int bad = 0;
	for (const MCase &c : k_mcases) {
		const int got = f(c.v);
		if (got != c.mode) {
			++bad;
			if (verbose) fprintf(stderr, "  mode case '%s' (%s): got %d want %d\n",
			                     c.v ? c.v : "(null)", c.why, got, c.mode);
		}
	}
	return bad;
}

struct T1Case { uint32_t pc, dar; unsigned m; const char *why; };
static const T1Case k_t1[] = {
	{ 0x500e4d08u, 0x75a0000cu, NS_FPTB_T1_BY_PC | NS_FPTB_T1_BY_DAR, "Q1c: CFM pc, DAR above end" },
	{ 0x500e02f8u, 0xb1c00034u, NS_FPTB_T1_BY_PC | NS_FPTB_T1_BY_DAR, "O1: CFM pc, DAR above end" },
	{ 0x3f8bac4cu, 0x426ab07eu, 0, "R4: fragment pc is outside the CFM capture window" },
	{ 0x3f9473b8u, 0x429cd372u, 0, "Q1b: pool-heap walker is outside CFM" },
	{ 0x3f7f3738u, 0x81008c38u, 0, "live VM-on startup: high DAR in non-CFM code" },
	{ 0x00f15d34u, 0x81008c38u, 0, "live VM-on NK retry: high DAR is not a CFM bomb" },
	{ 0x3f9fbc50u, 0x12121212u, 0, "0x09-fill class (not a TB victim): neither" },
	{ 0x500f50f4u, 0x10000080u, 0, "the ordinary post-publish DSI storm (#1451)" },
	{ 0x500db240u, 0x75a0000cu, 0, "broad CFM low boundary does not capture" },
	{ 0x500ebb34u, 0x75a0000cu, 0, "broad CFM high boundary does not capture" },
	{ 0x500e4d04u, 0x75a0000cu, 0, "one word before Q1c fault PC" },
	{ 0x500e4d0cu, 0x75a0000cu, 0, "one word after Q1c fault PC" },
	{ 0x500e02f4u, 0xb1c00034u, 0, "one word before O1 fault PC" },
	{ 0x500e02fcu, 0xb1c00034u, 0, "one word after O1 fault PC" },
	{ 0x10000000u, 0x3fef9000u, 0, "high DAR alone does not capture" },
	{ 0x10000000u, 0x3fef8fffu, 0, "DAR just below the logical end" },
	{ 0x500f50f4u, 0x501f9520u, 0, "#2027 VM-off smoke: vector BlockMove lvx reading ROM" },
	{ 0x500f50f4u, 0x50ffffffu, 0, "last ROM-window byte" },
	{ 0x10000000u, 0x51000000u, 0, "first byte past ROM with non-CFM PC" },
	{ 0x10000000u, 0x4fffffffu, 0, "just below ROM with non-CFM PC" },
	{ 0x500e4d08u, 0x50100000u, 0, "known PC reading ROM is not the bomb shape" },
	{ 0x500e4d08u, 0x10000000u, 0, "known PC with in-range DAR is not the bomb shape" },
	{ 0x500e4d08u, 0x51000000u, NS_FPTB_T1_BY_PC | NS_FPTB_T1_BY_DAR,
	  "CFM pc records a DAR just beyond the ROM window" },
	{ 0x500e4d08u, 0x3fef9000u, NS_FPTB_T1_BY_PC | NS_FPTB_T1_BY_DAR,
	  "CFM pc records a DAR exactly at the logical end" },
};
typedef unsigned (*t1_fn)(uint32_t, uint32_t);
static unsigned real_t1(uint32_t pc, uint32_t dar) { return ns_fptb_t1_match(pc, dar); }
static unsigned t1_with(uint32_t pc, uint32_t dar, int broad_cfm, int only_a, int dar_gt,
                        uint32_t end, int rom, int rom_hi_incl)
{
	const int in_cfm = broad_cfm ? (pc >= 0x500db240u && pc < 0x500ebb38u)
	                             : (pc == NS_FPTB_CFM_FAULT_A || (!only_a && pc == NS_FPTB_CFM_FAULT_B));
	if (!in_cfm) return 0;
	const int above = dar_gt ? dar > end : dar >= end;
	const int in_rom = dar >= NS_FPTB_ROM_LO && (rom_hi_incl ? dar <= NS_FPTB_ROM_HI : dar < NS_FPTB_ROM_HI);
	return above && !(rom && in_rom) ? NS_FPTB_T1_BY_PC | NS_FPTB_T1_BY_DAR : 0;
}
static unsigned mut_t1_gt(uint32_t p, uint32_t d) { return t1_with(p, d, 0, 0, 1, NS_FPTB_LOGICAL_END, 1, 0); }
static unsigned mut_t1_broad(uint32_t p, uint32_t d) { return t1_with(p, d, 1, 0, 0, NS_FPTB_LOGICAL_END, 1, 0); }
static unsigned mut_t1_only_a(uint32_t p, uint32_t d) { return t1_with(p, d, 0, 1, 0, NS_FPTB_LOGICAL_END, 1, 0); }
static unsigned mut_t1_ram_end(uint32_t p, uint32_t d) { return t1_with(p, d, 0, 0, 0, 0x10000000u, 1, 0); }
static unsigned mut_t1_no_rom(uint32_t p, uint32_t d) { return t1_with(p, d, 0, 0, 0, NS_FPTB_LOGICAL_END, 0, 0); }
static unsigned mut_t1_rom_hi(uint32_t p, uint32_t d) { return t1_with(p, d, 0, 0, 0, NS_FPTB_LOGICAL_END, 1, 1); }
static unsigned mut_t1_pc_only(uint32_t p, uint32_t)
{ return (p == NS_FPTB_CFM_FAULT_A || p == NS_FPTB_CFM_FAULT_B) ? NS_FPTB_T1_BY_PC : 0u; }
static int run_t1table(t1_fn f, int verbose)
{
	int bad = 0;
	for (const T1Case &c : k_t1) {
		const unsigned got = f(c.pc, c.dar);
		if (got != c.m) {
			++bad;
			if (verbose) fprintf(stderr, "  T1 case %08x/%08x (%s): got %u want %u\n", c.pc, c.dar,
			                     c.why, got, c.m);
		}
	}
	return bad;
}

struct T2Case { uint32_t entry, prev, r24; int m; uint32_t next_entry; const char *why; };
static const T2Case k_t2[] = {
	{ NS_FPTB_R24_LOW, 0x00085ee2u, 0, 0, 0, "live startup high-to-zero edge is only a candidate" },
	{ 0, 0, 0x00000002u, 0, 2, "early vector progress does not yet reach chk.w" },
	{ 2, 2, 0x00000006u, 0, 6, "monotonic vector progress stays armed" },
	{ 6, 6, 0x00000010u, 1, NS_FPTB_R24_LOW, "vector-table walk reaches chk.w at pc 0x0e" },
	{ 0, 0, 0x00000010u, 1, NS_FPTB_R24_LOW, "direct advance to chk PC is still in the vector window" },
	{ 0, 0, 0x00085ee2u, 0, NS_FPTB_R24_LOW, "startup bounce back to high code cancels candidate" },
	{ 0, 0, 0x00000022u, 0, NS_FPTB_R24_LOW, "a jump beyond chk cannot confirm" },
	{ 2, 2, 0, 0, NS_FPTB_R24_LOW, "backward low transition is not sequential execution" },
	{ NS_FPTB_R24_LOW, 0, 2, 0, NS_FPTB_R24_LOW, "no candidate from a first low observation" },
	{ NS_FPTB_R24_LOW, 0x0005a7c8u, 0x00001001u, 0, NS_FPTB_R24_LOW,
	  "low threshold alone is wider than the vector table" },
	{ NS_FPTB_R24_LOW, 0x0005a7c8u, 0x00000002u, 0, 2,
	  "first edge into vector code records a candidate" },
	{ NS_FPTB_R24_LOW, 0x0005a7c8u, 0x00000006u, 0, NS_FPTB_R24_LOW,
	  "entry after PC 2 cannot arm the known vector path" },
};
typedef int (*t2_fn)(uint32_t, uint32_t, uint32_t *);
static int real_t2(uint32_t p, uint32_t r, uint32_t *e) { return ns_fptb_t2_match(p, r, e); }
static int mut_t2_level(uint32_t, uint32_t r, uint32_t *) { return r < NS_FPTB_R24_LOW; }
static int mut_t2_edge(uint32_t p, uint32_t r, uint32_t *)
{ return p >= NS_FPTB_R24_LOW && r < NS_FPTB_R24_LOW; }
static int mut_t2_any_second_low(uint32_t p, uint32_t r, uint32_t *e)
{ const int m = *e < NS_FPTB_R24_LOW && p < NS_FPTB_R24_LOW && r < NS_FPTB_R24_LOW;
  *e = NS_FPTB_R24_LOW; return m; }
static int mut_t2_no_vector_bound(uint32_t p, uint32_t r, uint32_t *e)
{ const int m = *e < NS_FPTB_R24_LOW && p < NS_FPTB_R24_LOW && r > *e;
  *e = NS_FPTB_R24_LOW; return m; }
static int run_t2table(t2_fn f, int verbose)
{
	int bad = 0;
	for (const T2Case &c : k_t2) {
		uint32_t entry = c.entry;
		const int got = f(c.prev, c.r24, &entry) ? 1 : 0;
		if (got != c.m || entry != c.next_entry) {
			++bad;
			if (verbose) fprintf(stderr, "  T2 case %08x->%08x (%s): got %d/%08x want %d/%08x\n",
			                     c.prev, c.r24, c.why, got, entry, c.m, c.next_entry);
		}
	}
	return bad;
}

/* The 8-byte op decoder (native emit sites and the bridge tag both key on it). */
struct FCase { uint32_t op; int ok, st, up, x; const char *why; };
static const FCase k_fcases[] = {
	{ 0xc8250008u, 1, 0, 0, 0, "lfd f1,8(r5)" },
	{ 0xcc250008u, 1, 0, 1, 0, "lfdu" },
	{ 0xd8250008u, 1, 1, 0, 0, "stfd f1,8(r5)" },
	{ 0xdc250008u, 1, 1, 1, 0, "stfdu" },
	{ 0x7c2534aeu, 1, 0, 0, 1, "lfdx (599)" },
	{ 0x7c2534eeu, 1, 0, 1, 1, "lfdux (631)" },
	{ 0x7c2535aeu, 1, 1, 0, 1, "stfdx (727)" },
	{ 0x7c2535eeu, 1, 1, 1, 1, "stfdux (759)" },
	{ 0xd0250008u, 0, 0, 0, 0, "stfs" },
	{ 0xc0250008u, 0, 0, 0, 0, "lfs" },
	{ 0x7c25352eu, 0, 0, 0, 0, "stfsx (663)" },
	{ 0x7c25342eu, 0, 0, 0, 0, "lfsx (535)" },
	{ 0x90250008u, 0, 0, 0, 0, "stw" },
	{ 0x7c2537aeu, 0, 0, 0, 0, "stfiwx (983)" },
};
typedef int (*fpred_fn)(uint32_t, int *, int *, int *);
static int real_f(uint32_t op, int *s, int *u, int *x) { return ns_fptb_op_is_fp8(op, s, u, x); }
static int mut_f_singles(uint32_t op, int *s, int *u, int *x)   /* accepted lfs/stfs too */
{
	const uint32_t p = op >> 26;
	if (p >= 48u && p <= 55u) { *s = p >= 52u; *u = p & 1u; *x = 0; return 1; }
	return ns_fptb_op_is_fp8(op, s, u, x);
}
static int mut_f_no_x(uint32_t op, int *s, int *u, int *x)      /* forgot the X forms */
{ return (op >> 26) == 31u ? 0 : ns_fptb_op_is_fp8(op, s, u, x); }
static int mut_f_update_swapped(uint32_t op, int *s, int *u, int *x)
{ const int ok = ns_fptb_op_is_fp8(op, s, u, x); if (ok) *u = !*u; return ok; }
static int mut_f_xo_noshift(uint32_t op, int *s, int *u, int *x)
{
	if ((op >> 26) != 31u) return ns_fptb_op_is_fp8(op, s, u, x);
	const uint32_t xo = op & 0x3ffu;
	if (xo == 599u || xo == 631u || xo == 727u || xo == 759u) { *s = xo >= 727u; *u = xo == 631u || xo == 759u; *x = 1; return 1; }
	return 0;
}
static int run_ftable(fpred_fn f, int verbose)
{
	int bad = 0;
	for (const FCase &c : k_fcases) {
		int s = -1, u = -1, x = -1;
		const int ok = f(c.op, &s, &u, &x) ? 1 : 0;
		const int good = ok == c.ok && (!ok || (s == c.st && u == c.up && x == c.x));
		if (!good) {
			++bad;
			if (verbose) fprintf(stderr, "  fp8 case %08x (%s) wrong\n", c.op, c.why);
		}
	}
	return bad;
}

/* ---- extension recorder fakes ---- */
static int g_img_calls;
static std::string g_img_last;
static void fake_image(const char *path, const char *tag) { ++g_img_calls; g_img_last = path; (void)tag; }
static int fake_read_guest(uint32_t pa, void *dst, uint32_t n)
{
	if (pa >= 0x10000000u) return -1;          /* "outside RAM" */
	memset(dst, 0xab, n);
	return 0;
}

static ns_fptb_store_t mkx(uint32_t pc, uint32_t op, uint32_t ea, uint64_t bits, int lane, int kind,
                           int route)
{
	ns_fptb_store_t s;
	memset(&s, 0, sizeof s);
	s.pc = pc; s.op = op; s.ea = ea; s.bits = bits; s.lane = lane; s.kind = kind; s.route = route;
	s.base = ea - (uint32_t)(int32_t)(int16_t)(op & 0xffffu); s.base_ok = 1; s.r1 = s.base; s.r1_ok = 1;
	s.lr = 0x500e1930u; s.msr = 0x3030u;
	return s;
}

/* Run fn with stderr captured; returns what it printed. */
static std::string capture_stderr(void (*fn)(void))
{
	char path[] = "/tmp/test_ns_fptb_err_XXXXXX";
	const int fd = mkstemp(path);
	if (fd < 0) return std::string();
	fflush(stderr);
	const int saved = dup(2);
	dup2(fd, 2);
	fn();
	fflush(stderr);
	dup2(saved, 2);
	close(saved);
	close(fd);
	const std::string out = slurp(path);
	unlink(path);
	return out;
}

static void do_report(void) { ns_fptb_report(); ns_fptb_report(); ns_fptb_fatal_report("test"); }
static void do_t1_run(void)
{
	ns_fptb_cpu_snap snap;
	memset(&snap, 0, sizeof snap);
	snap.gpr[1] = 0x0bff2400u;
	for (int i = 0; i < 20; ++i)
		ns_fptb_dsi(0x75a0000cu, 0x40000000u, 0x500e4d08u, &snap);
	ns_fptb_dsi(0x10000080u, 0x40000000u, 0x500f50f4u, &snap);   /* not T1: ignored */
	ns_fptb_dsi(0x81008c38u, 0x40000000u, 0x3f7f3738u, &snap);   /* live VM-on high DAR: no capture */
}

static void do_t2_run(void)
{
	ns_fptb_cpu_snap snap;
	memset(&snap, 0, sizeof snap);
	snap.gpr[1] = 0x0ffffff0u;   /* a7: the second 32-byte line crosses the fake RAM end */
	const uint32_t hist[2] = { 0x0005a7c0u, 0x0005a7c8u };
	ns_fptb_t2(0x00000002u, 0x0005a7c8u, hist, 2, &snap);
	ns_fptb_t2(0x00000002u, 0x0005a7c8u, hist, 2, &snap);
}

static int test_extension(void)
{
	int fails_before = failures;
	/* predicate tables and their mutants */
	CHECK(run_mtable(real_m, 1) == 0);
	CHECK(run_t1table(real_t1, 1) == 0);
	CHECK(run_t2table(real_t2, 1) == 0);
	/* Replay the first VM-on capture's harmless high->0->high publications, then the
	 * confirmed vector-table walk we actually want to freeze.  The one-shot image must
	 * survive every startup bounce and fire only at the decoded CHK instruction. */
	uint32_t low_entry = NS_FPTB_R24_LOW;
	for (int i = 0; i < 16; ++i) {
		CHECK(ns_fptb_t2_match(0x00085ee2u, 0, &low_entry) == 0);
		CHECK(ns_fptb_t2_match(0, 0x00085ee2u, &low_entry) == 0);
		CHECK(low_entry == NS_FPTB_R24_LOW);
	}
	CHECK(ns_fptb_t2_match(0x00085ee2u, 0, &low_entry) == 0);
	CHECK(ns_fptb_t2_match(0, 2, &low_entry) == 0);
	CHECK(ns_fptb_t2_match(2, 4, &low_entry) == 0);
	CHECK(ns_fptb_t2_match(4, 0x10u, &low_entry) == 1);
	CHECK(low_entry == NS_FPTB_R24_LOW);
	CHECK(run_ftable(real_f, 1) == 0);
	int killed = 0, total = 0;
	const mpred_fn mm[] = { mut_m_prefix, mut_m_nocase, mut_m_unknown_decline, mut_m_unknown_native };
	for (mpred_fn f : mm) { ++total; if (run_mtable(f, 0) > 0) ++killed; else fprintf(stderr, "  mode mutant #%d SURVIVED\n", total); }
	const t1_fn tm[] = { mut_t1_gt, mut_t1_broad, mut_t1_only_a, mut_t1_ram_end, mut_t1_no_rom,
	                     mut_t1_rom_hi, mut_t1_pc_only };
	for (t1_fn f : tm) { ++total; if (run_t1table(f, 0) > 0) ++killed; else fprintf(stderr, "  T1 mutant #%d SURVIVED\n", total); }
	const t2_fn t2m[] = { mut_t2_level, mut_t2_edge, mut_t2_any_second_low,
	                       mut_t2_no_vector_bound };
	for (t2_fn f : t2m) { ++total; if (run_t2table(f, 0) > 0) ++killed; else fprintf(stderr, "  T2 mutant #%d SURVIVED\n", total); }
	const fpred_fn fm[] = { mut_f_singles, mut_f_no_x, mut_f_update_swapped, mut_f_xo_noshift };
	for (fpred_fn f : fm) { ++total; if (run_ftable(f, 0) > 0) ++killed; else fprintf(stderr, "  fp8 mutant #%d SURVIVED\n", total); }
	fprintf(stderr, "[mutation] extension %d/%d mutants killed\n", killed, total);
	CHECK(killed == total);

	/* native mode arming: the decline is off, the JIT note and every extension hook are on */
	const ns_fptb_host_ops ops = { fake_read_guest, fake_image };
	ns_fptb_reset_for_test();
	g_fake_af0 = 0xffffu; g_fake_ms = 1000; g_img_calls = 0;
	CHECK(ns_fptb_arm_explicit(NULL, fake_af0, fake_tb, fake_clock) == 1);
	CHECK(ns_fptb_force_interp == 1);            /* step-2 arming alone still declines */
	ns_fptb_arm_ext_explicit(1, "/tmp/fptb-img", &ops);
	CHECK(ns_fptb_force_interp == 0);
	CHECK(ns_fptb_hook_jit == ns_fptb_note && ns_fptb_hook_load == ns_fptb_note);
	CHECK(ns_fptb_hook_dsi == ns_fptb_dsi && ns_fptb_hook_t2 == ns_fptb_t2);
	CHECK(ns_fptb_hook_fatal == ns_fptb_fatal_report && ns_fptb_tag_bridge == 1);

	const uint64_t Q1C = 0x41ffb0ab75a00000ull;
	ns_fptb_store_t s;
	/* a native store of Q1c's stamp to r1+0x1a0 (the #1937 stack pattern) */
	s = mkx(0x3f8ba000u, 0xd82101a0u, 0x0bff25a0u, Q1C, NS_FPTB_LANE_JIT, NS_FPTB_STORE, NS_FPTB_ROUTE_NATIVE);
	ns_fptb_note(&s);
	/* a native non-TB store, a TB load and a non-TB load on ijit */
	s = mkx(0x3f8ba004u, 0xd82101a8u, 0x0bff25a8u, 0x3ff0000000000000ull, NS_FPTB_LANE_JIT, NS_FPTB_STORE, NS_FPTB_ROUTE_NATIVE);
	ns_fptb_note(&s);
	s = mkx(0x3f8ba008u, 0xc821ff00u, 0x0bff2300u, Q1C, NS_FPTB_LANE_IJIT, NS_FPTB_LOAD, NS_FPTB_ROUTE_NATIVE);
	ns_fptb_note(&s);
	s = mkx(0x3f8ba00cu, 0xc821ff08u, 0x0bff2308u, 0x3ff0000000000000ull, NS_FPTB_LANE_IJIT, NS_FPTB_LOAD, NS_FPTB_ROUTE_NATIVE);
	ns_fptb_note(&s);
	/* an interpreted store into low on the interp lane */
	s = mkx(0x500f4e78u, 0xd8240008u, 0x00805748u, Q1C, NS_FPTB_LANE_INTERP, NS_FPTB_STORE, NS_FPTB_ROUTE_FLAT);
	ns_fptb_note(&s);
	CHECK(ns_fptb_lane_seen(NS_FPTB_LANE_JIT, NS_FPTB_STORE) == 2);
	CHECK(ns_fptb_lane_matched(NS_FPTB_LANE_JIT, NS_FPTB_STORE) == 1);
	CHECK(ns_fptb_lane_seen(NS_FPTB_LANE_IJIT, NS_FPTB_LOAD) == 2);
	CHECK(ns_fptb_lane_matched(NS_FPTB_LANE_IJIT, NS_FPTB_LOAD) == 1);
	CHECK(ns_fptb_lane_seen(NS_FPTB_LANE_INTERP, NS_FPTB_STORE) == 1);
	CHECK(ns_fptb_lane_seen(NS_FPTB_LANE_CACHED, NS_FPTB_STORE) == 0);
	/* loads never touch the step-2 route counters, the PC table or `low` */
	CHECK(ns_fptb_count(0, NS_FPTB_ROUTE_NATIVE, 0) == 2);
	CHECK(ns_fptb_count(1, NS_FPTB_ROUTE_NATIVE, 0) == 1);
	CHECK(ns_fptb_count(2, NS_FPTB_ROUTE_NATIVE, 0) == 0);   /* the stack is not low */
	CHECK(ns_fptb_count(2, NS_FPTB_ROUTE_FLAT, 0) == 1);
	CHECK(ns_fptb_pc_count(0x3f8ba008u, NULL) == 0);
	CHECK(ns_fptb_pc_count(0x3f8ba000u, NULL) == 1);
	/* rings: one TB store per matched store, any target; base register number kept */
	CHECK(ns_fptb_xring_count(NS_FPTB_STORE) == 2 && ns_fptb_xring_count(NS_FPTB_LOAD) == 1);
	uint32_t rpc = 0, rea = 0, rbase = 0; uint64_t rbits = 0; int rlane = -1, rra = -1;
	CHECK(ns_fptb_xring_get(NS_FPTB_STORE, 0, &rpc, &rea, &rbits, &rlane, &rbase, &rra) == 1);
	CHECK(rpc == 0x3f8ba000u && rea == 0x0bff25a0u && rbits == Q1C && rlane == NS_FPTB_LANE_JIT &&
	      rbase == 0x0bff2400u && rra == 1);
	CHECK(ns_fptb_xring_get(NS_FPTB_STORE, 1, &rpc, NULL, NULL, &rlane, NULL, &rra) == 1);
	CHECK(rpc == 0x500f4e78u && rlane == NS_FPTB_LANE_INTERP && rra == 4);
	CHECK(ns_fptb_xring_get(NS_FPTB_STORE, 2, NULL, NULL, NULL, NULL, NULL, NULL) == 0);
	/* the ring keeps the LAST NS_FPTB_XRING, oldest first */
	for (uint32_t i = 0; i < 70; ++i) {
		s = mkx(0x3f800000u + 4 * i, 0xd82101a0u, 0x0bff25a0u, Q1C, NS_FPTB_LANE_JIT, NS_FPTB_STORE,
		        NS_FPTB_ROUTE_NATIVE);
		ns_fptb_note(&s);
	}
	CHECK(ns_fptb_xring_count(NS_FPTB_STORE) == NS_FPTB_XRING);
	CHECK(ns_fptb_xring_get(NS_FPTB_STORE, 0, &rpc, NULL, NULL, NULL, NULL, NULL) == 1 &&
	      rpc == 0x3f800000u + 4 * (72 - NS_FPTB_XRING - 2));
	CHECK(ns_fptb_xring_get(NS_FPTB_STORE, NS_FPTB_XRING - 1, &rpc, NULL, NULL, NULL, NULL, NULL) == 1 &&
	      rpc == 0x3f800000u + 4 * 69);

	/* T1: counted every time, printed NS_FPTB_TRIGGER_LOG times, ONE image; a non-match ignored */
	const std::string t1out = capture_stderr(do_t1_run);
	CHECK(ns_fptb_trigger_count(NS_FPTB_T1) == 20);
	CHECK(ns_fptb_image_written(NS_FPTB_T1) == 1 && g_img_calls == 1);
	CHECK(g_img_last == "/tmp/fptb-img.t1.bin");
	CHECK(t1out.find("[FP-TBSTORE] T1 #1 ") != std::string::npos);
	CHECK(t1out.find("[FP-TBSTORE] T1 #16 ") != std::string::npos);
	CHECK(t1out.find("[FP-TBSTORE] T1 #17 ") == std::string::npos);
	CHECK(t1out.find("T1 further triggers counted only") != std::string::npos);
	CHECK(t1out.find("by=cfm-pc+dar>=logical_end") != std::string::npos);
	CHECK(t1out.find("T1 MEM faulting-r1 base=0bff2400") != std::string::npos);
	CHECK(t1out.find("T1 MEM +000 0bff2400 abababab") != std::string::npos);
	CHECK(t1out.find("[FP-TBSTORE] W #") != std::string::npos);

	/* T2: its own once-guarded image; unreadable memory prints UNREADABLE, never zeros */
	const std::string t2out = capture_stderr(do_t2_run);
	CHECK(t2out.find("[FP-TBSTORE] T2 #1 t_ms=0 r24=00000002 prev_r24=0005a7c8") != std::string::npos);
	CHECK(t2out.find("T2 R24-HIST n=2 (distinct r24 values before the transfer, oldest first): "
	                 "0005a7c0 0005a7c8") != std::string::npos);
	CHECK(t2out.find("T2 MEM +020 10000010 UNREADABLE") != std::string::npos);
	CHECK(t2out.find("T2 MEM +000 0ffffff0 abababab") != std::string::npos);
	CHECK(ns_fptb_trigger_count(NS_FPTB_T2) == 2);
	CHECK(ns_fptb_image_written(NS_FPTB_T2) == 1 && g_img_calls == 2);
	CHECK(g_img_last == "/tmp/fptb-img.t2.bin");

	/* report: once (the fatal path after exit does not reprint), lanes and native route */
	const std::string rep = capture_stderr(do_report);
	size_t ends = 0;
	for (size_t p = rep.find("[FP-TBSTORE] END"); p != std::string::npos; p = rep.find("[FP-TBSTORE] END", p + 1)) ++ends;
	CHECK(ends == 1);
	CHECK(rep.find("[FP-TBSTORE] CAPTURE why=exit") != std::string::npos);
	CHECK(rep.find("mode=native") != std::string::npos);
	CHECK(rep.find("T1=20(by_pc=20 by_dar=20) T2=2") != std::string::npos);
	CHECK(rep.find("[FP-TBSTORE] ROUTE native consulted=72") != std::string::npos);
	CHECK(rep.find("[FP-TBSTORE] LANE jit stores_seen=72 stores_matched=71") != std::string::npos);
	CHECK(rep.find("[FP-TBSTORE] LANE cached stores_seen=0 stores_matched=0 loads_seen=0 "
	               "loads_matched=0 first_seen_t_ms=0 witness=NOT-LIVE") != std::string::npos);
	CHECK(rep.find("t2_witness=NOT-LIVE") != std::string::npos);   /* no arena insn counted */
	CHECK(rep.find("[FP-TBSTORE] RING kind=load why=exit held=1") != std::string::npos);
	CHECK(rep.find("base=r1(stack) base_val=0bff2400 form=D ea=0bff25a0 bits=41ffb0ab75a00000 "
	               "tb_s=340.270032") != std::string::npos);

	/* no prefix: no image, and decline mode keeps the step-2 decline */
	ns_fptb_reset_for_test();
	g_img_calls = 0;
	CHECK(ns_fptb_arm_explicit(NULL, fake_af0, fake_tb, fake_clock) == 1);
	ns_fptb_arm_ext_explicit(0, NULL, &ops);
	CHECK(ns_fptb_force_interp == 1 && ns_fptb_hook_jit == 0 && ns_fptb_tag_bridge == 1);
	capture_stderr(do_t1_run);
	CHECK(ns_fptb_trigger_count(NS_FPTB_T1) == 20 && ns_fptb_image_written(NS_FPTB_T1) == 0 &&
	      g_img_calls == 0);
	/* disarmed extension: triggers and loads are no-ops */
	ns_fptb_reset_for_test();
	ns_fptb_dsi(0x75a0000cu, 0, 0x500e4d08u, NULL);
	s = mkx(0x3f8ba008u, 0xc821ff00u, 0x0bff2300u, Q1C, NS_FPTB_LANE_IJIT, NS_FPTB_LOAD, NS_FPTB_ROUTE_NATIVE);
	ns_fptb_note(&s);
	CHECK(ns_fptb_trigger_count(NS_FPTB_T1) == 0 && ns_fptb_lane_seen(NS_FPTB_LANE_IJIT, NS_FPTB_LOAD) == 0);
	return failures - fails_before;
}

int main()
{
	/* shape */
	CHECK(run_dtable(real_d, 1) == 0);
	CHECK(ns_fptb_ticks(0x41ffb0ab75a00000ull) == 8506750810ull);
	CHECK(ns_fptb_ticks(0x4206d08828400000ull) == 12248483080ull);
	CHECK(run_otable(real_o, 1) == 0);
	CHECK(run_ltable(real_l, 1) == 0);
	CHECK(ns_fptb_af0_is_bomb(0x0005) && ns_fptb_af0_is_bomb(0x0002) &&
	      !ns_fptb_af0_is_bomb(0x0000) && !ns_fptb_af0_is_bomb(0xffff));

	/* mutation check: every mutant must fail its table */
	int killed = 0, total = 0;
	const dpred_fn dm[] = { mut_no_sign, mut_no_integer, mut_integer_off_by_one, mut_no_min,
	                        mut_no_max, mut_highword_only, mut_strict_min, mut_strict_max };
	for (dpred_fn f : dm) { ++total; if (run_dtable(f, 0) > 0) ++killed; else fprintf(stderr, "  shape mutant #%d SURVIVED\n", total); }
	const opred_fn om[] = { mut_o_no_x, mut_o_with_single, mut_o_xo_no_shift, mut_o_loads_too };
	for (opred_fn f : om) { ++total; if (run_otable(f, 0) > 0) ++killed; else fprintf(stderr, "  op mutant #%d SURVIVED\n", total); }
	const lpred_fn lm[] = { mut_l_ea_only, mut_l_ignore_ok, mut_l_le, mut_l_and };
	for (lpred_fn f : lm) { ++total; if (run_ltable(f, 0) > 0) ++killed; else fprintf(stderr, "  low mutant #%d SURVIVED\n", total); }
	fprintf(stderr, "[mutation] %d/%d mutants killed\n", killed, total);
	CHECK(killed == total);

	/* recorder: arm, witness, split, file */
	char path[] = "/tmp/test_ns_fptb_XXXXXX";
	const int fd = mkstemp(path);
	CHECK(fd >= 0);
	if (fd >= 0) close(fd);
	ns_fptb_reset_for_test();
	CHECK(ns_fptb_hook_ppc == 0 && ns_fptb_force_interp == 0);
	CHECK(ns_fptb_arm_explicit(path, fake_af0, fake_tb, fake_clock) == 1);
	CHECK(ns_fptb_hook_ppc == ns_fptb_note);
	CHECK(ns_fptb_force_interp == 1);

	ns_fptb_store_t s;
	/* 1: non-TB value to the stack, canonical -> consulted only */
	s = mk(0x3f900000u, 0x0bff2580u, 0x3ff0000000000000ull, NS_FPTB_ROUTE_CANONICAL); ns_fptb_note(&s);
	/* 2: TB value to the stack -> matched, not low */
	s = mk(0x3f900010u, 0x0bff2580u, 0x41ffb30c41800000ull, NS_FPTB_ROUTE_CANONICAL); ns_fptb_note(&s);
	/* 3: TB value to the Q1c victim, flat -> low, pre-bomb */
	g_fake_ms = 1500;
	s = mk(0x3f900020u, 0x00805748u, 0x41ffb0ab75a00000ull, NS_FPTB_ROUTE_FLAT); ns_fptb_note(&s);
	/* 4: TB value through a translated EA whose PA is in low -> low */
	s = mk(0x3f900020u, 0x3f94af74u, 0x41ffb0ab75a00000ull, NS_FPTB_ROUTE_CANONICAL, 1, 0x008c90f8u); ns_fptb_note(&s);
	/* bomb latches on the next store; that store counts post-bomb */
	g_fake_af0 = 0x0002; g_fake_ms = 2000;
	s = mk(0x3f900020u, 0x00805748u, 0x41ffb0ab75a00000ull, NS_FPTB_ROUTE_FLAT); ns_fptb_note(&s);

	CHECK(ns_fptb_count(0, NS_FPTB_ROUTE_CANONICAL, 0) == 3);
	CHECK(ns_fptb_count(0, NS_FPTB_ROUTE_FLAT, 0) == 2);
	CHECK(ns_fptb_count(0, NS_FPTB_ROUTE_FLAT, 1) == 1);          /* the post-bomb one excluded */
	CHECK(ns_fptb_count(1, NS_FPTB_ROUTE_CANONICAL, 0) == 2);
	CHECK(ns_fptb_count(2, NS_FPTB_ROUTE_CANONICAL, 0) == 1);
	CHECK(ns_fptb_count(2, NS_FPTB_ROUTE_FLAT, 0) == 2);
	CHECK(ns_fptb_count(2, NS_FPTB_ROUTE_FLAT, 1) == 1);
	uint16_t bv = 0; uint64_t bms = 0;
	CHECK(ns_fptb_bomb_latched(&bv, &bms) == 1 && bv == 0x0002 && bms == 1000);
	uint32_t lowc = 99;
	CHECK(ns_fptb_pc_count(0x3f900020u, &lowc) == 3 && lowc == 3);
	CHECK(ns_fptb_pc_count(0x3f900010u, &lowc) == 1 && lowc == 0);
	CHECK(ns_fptb_pc_count(0x3f900000u, &lowc) == 0);             /* non-TB never tabled */
	CHECK(ns_fptb_file_lines() == 3 && ns_fptb_file_dropped() == 0);

	ns_fptb_jit_declined = 7;
	ns_fptb_report();
	const std::string f = slurp(path);
	CHECK(f.find("S seq=1 t_ms=500 route=flat pc=3f900020 op=d8210008 ea=00805748 pa=NONE:00000000 bits=41ffb0ab75a00000") != std::string::npos);
	CHECK(f.find("route=canonical pc=3f900020 op=d8210008 ea=3f94af74 pa=008c90f8") != std::string::npos);
	CHECK(f.find("tb_s=340.270032") != std::string::npos);
	CHECK(f.find("tb_now_s=340.370032") != std::string::npos);
	const size_t bomb = f.find("BOMB af0=0002 t_ms=1000 after_seq=2");
	const size_t third = f.find("S seq=3 ");
	CHECK(bomb != std::string::npos && third != std::string::npos && bomb < third);
	CHECK(f.find("af0=ffff") != std::string::npos && f.find("af0=0002") != std::string::npos);
	CHECK(f.find("END lines=3 dropped=0") != std::string::npos);
	unlink(path);

	/* disarmed: note is a no-op */
	ns_fptb_reset_for_test();
	s = mk(0x3f900020u, 0x00805748u, 0x41ffb0ab75a00000ull, NS_FPTB_ROUTE_FLAT); ns_fptb_note(&s);
	CHECK(ns_fptb_count(0, NS_FPTB_ROUTE_FLAT, 0) == 0);

	/* #1937/#1959 step-3 extension */
	test_extension();

	if (failures) {
		fprintf(stderr, "test_ns_fp_tbstore_watch: %d FAILED\n", failures);
		return 1;
	}
	fprintf(stderr, "test_ns_fp_tbstore_watch: all passed\n");
	return 0;
}
