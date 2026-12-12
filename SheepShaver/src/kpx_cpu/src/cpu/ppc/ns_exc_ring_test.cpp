// ns_exc_ring_test.cpp - unit contract for the NS_EXC_RING core (ns_exc_ring.h).
// Pins the env parse (and its refusals), the filter, the first-N + last-N bound with its
// seq ordering and dropped count, the exact row format (with the appended t_ns/icount and
// sc-argument fields), the freeze triggers, and that a dumped ring stays closed. The live delivery path is covered by jit-test/run-exc-ring.sh.
#include "ns_exc_ring.h"
#include "ppc_encode.h"
#include "sc_sprg3_route.h"

#include <stdio.h>
#include <string.h>
#include <string>

using namespace ns_exc_ring;

static int failures = 0;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

static std::string dump_text(Ring &r)
{
	char *buf = nullptr;
	size_t len = 0;
	FILE *f = open_memstream(&buf, &len);
	r.dump(f);
	fclose(f);
	std::string s(buf, len);
	free(buf);
	return s;
}

static Event ev(uint32_t vector, uint32_t srr0)
{
	Event e;
	e.vector = vector;
	e.srr0 = srr0;
	e.kind = "HOST_ISI";
	e.site = "guest_isi_apply_plan";
	return e;
}

static void test_parse()
{
	Config c;
	char err[192];
	CHECK(!parse(nullptr, nullptr, nullptr, &c, err, sizeof err) && !err[0]);
	CHECK(!parse("", nullptr, nullptr, &c, err, sizeof err) && !err[0]);
	CHECK(!parse("0", nullptr, nullptr, &c, err, sizeof err) && !err[0]);
	CHECK(!parse("4097", nullptr, nullptr, &c, err, sizeof err) && err[0]);
	CHECK(!parse("12x", nullptr, nullptr, &c, err, sizeof err) && err[0]);
	CHECK(!parse("-1", nullptr, nullptr, &c, err, sizeof err) && err[0]);
	CHECK(parse("4096", nullptr, nullptr, &c, err, sizeof err) && c.n == 4096 && !c.pc_filter && !c.nvec);
	CHECK(parse("8", "10000000-1000ffff", "0x400,300", &c, err, sizeof err));
	CHECK(c.n == 8 && c.pc_filter && c.pc_lo == 0x10000000u && c.pc_hi == 0x1000ffffu);
	CHECK(c.nvec == 2 && c.vectors[0] == 0x400 && c.vectors[1] == 0x300);
	// A malformed filter refuses the instrument rather than widening to "all".
	CHECK(!parse("8", "20-10", nullptr, &c, err, sizeof err) && err[0]);
	CHECK(!parse("8", "10", nullptr, &c, err, sizeof err) && err[0]);
	CHECK(!parse("8", "10-20z", nullptr, &c, err, sizeof err) && err[0]);
	CHECK(!parse("8", nullptr, "400,,300", &c, err, sizeof err) && err[0]);
	CHECK(!parse("8", nullptr, "0", &c, err, sizeof err) && err[0]);
	CHECK(!parse("8", nullptr, "1,2,3,4,5,6,7,8,9,a,b,c,d,e,f,10,11", &c, err, sizeof err) && err[0]);
	CHECK(parse("8", nullptr, "1,2,3,4,5,6,7,8,9,a,b,c,d,e,f,10", &c, err, sizeof err) && c.nvec == 16);
}

static void test_filter()
{
	Config c;
	char err[192];
	Ring r;
	CHECK(parse("2", "1000-1fff", "400", &c, err, sizeof err));
	r.configure(c);
	CHECK(r.admits(0x400, 0x1000) && r.admits(0x400, 0x1fff));
	CHECK(!r.admits(0x400, 0x0fff) && !r.admits(0x400, 0x2000));
	CHECK(!r.admits(0x300, 0x1800));
	Ring off;
	CHECK(!off.admits(0x400, 0));   // unconfigured ring admits nothing
}

static void test_bound_and_order()
{
	Config c;
	char err[192];
	CHECK(parse("3", nullptr, nullptr, &c, err, sizeof err));
	Ring r;
	r.configure(c);
	for (uint32_t i = 1; i <= 10; i++) {
		r.note_seen();
		r.record(ev(i == 10 ? 0xf20 : 0x400, 0x1000 + i));
	}
	r.note_seen();   // seen but filtered out by the caller: counted, not stored
	const std::string s = dump_text(r);
	CHECK(s.find("[EXC-RING] summary seen=11 admitted=10 first=3 last=3 dropped=4 n=3 "
	             "by_vec: 0400=9 0f20=1\n") == 0);
	// first = 1,2,3; last = 8,9,10 (oldest first, despite the ring having wrapped).
	const char *order[] = {"#1 part=first", "#2 part=first", "#3 part=first",
	                       "#8 part=last", "#9 part=last", "#10 part=last"};
	size_t at = 0;
	for (const char *o : order) {
		const size_t p = s.find(o, at);
		CHECK(p != std::string::npos);
		if (p != std::string::npos) at = p;
	}
	CHECK(s.find("#4 ") == std::string::npos && s.find("#7 ") == std::string::npos);
	// Closed after the dump: a late CPU-thread record must not change a printed report.
	r.record(ev(0x400, 0));
	CHECK(r.admitted() == 10);

	Ring partial;
	partial.configure(c);
	for (uint32_t i = 1; i <= 4; i++) partial.record(ev(0x300, i));
	const std::string p = dump_text(partial);
	CHECK(p.find("admitted=4 first=3 last=1 dropped=0 ") != std::string::npos);
	CHECK(p.find("#4 part=last") != std::string::npos);
}

static void test_row_format()
{
	char *buf = nullptr;
	size_t len = 0;
	FILE *f = open_memstream(&buf, &len);
	Event e = ev(0x300, 0x10012120);
	e.seq = 7;
	e.kind = "HOST_DSI_SCALAR";
	e.site = "loadstore_fault";
	e.srr1 = 0x30; e.msr_before = 0x30; e.msr_after = 0; e.handler = 0x00f132c0;
	e.target = TargetRam;
	e.has_dar = true; e.dar = 0x1f915120; e.dsisr = 0x0a000000;
	e.walk = "pte"; e.pa = 0x00200120; e.has_pte1 = true; e.pte1 = 0x00200102;
	e.word_state = WordRead; e.word = ppc_encode::stw(4, 0, 6);
	Ring::print_event(f, "first", e);
	Event g = ev(0x400, 0x10012120);
	g.seq = 1; g.srr1 = 0x10000020; g.msr_before = 0x20; g.handler = 0x50314880;
	g.target = TargetRom; g.walk = "guarded"; g.word_state = WordNoRoute;
	Ring::print_event(f, "last", g);
	Event u = ev(0x900, 0x1000400c);
	u.seq = 2; u.kind = nullptr; u.site = nullptr; u.walk = "real"; u.pa = 0x1000400c;
	u.word_state = WordUnreadable; u.handler = 0xffffffffu;
	u.target = TargetUnresolved;
	Ring::print_event(f, "last", u);
	Event sc = ev(0xc00, 0x10004004);
	sc.seq = 3; sc.kind = "HOST_SC"; sc.site = "sc_t"; sc.srr1 = 0xf072; sc.msr_before = 0xf072;
	sc.msr_after = 0x1040; sc.handler = 0x1000c000; sc.target = TargetRam;
	sc.walk = "pteg-unreadable"; sc.word_state = WordNoRoute;
	sc.t_ns = 123456789; sc.has_icount = true; sc.icount = 42;
	sc.has_sc_args = true; sc.r0 = 0x3f; sc.r3 = 1; sc.r4 = 2; sc.r5 = 0x416c7452; sc.r6 = 0xffffffffu;
	Ring::print_event(f, "last", sc);
	Event sq = ev(0xc00, 0x10004004);   /* a quote byte is not printable as an OSType */
	sq.seq = 4; sq.kind = "HOST_SC"; sq.site = "sc_t"; sq.target = TargetRam; sq.walk = "-";
	sq.t_ns = 7; sq.has_sc_args = true; sq.r5 = 0x41270000;
	Ring::print_event(f, "last", sq);
	fclose(f);
	const std::string s(buf, len);
	free(buf);
	char word[9];
	snprintf(word, sizeof word, "%08x", e.word);
	CHECK(s ==
	      "[EXC-RING] #7 part=first vec=0300 site=HOST_DSI_SCALAR/loadstore_fault srr0=10012120 "
	      "srr1=00000030 msr_before=00000030 msr_after=00000000 handler=00f132c0 tgt=ram "
	      "dar=1f915120 dsisr=0a000000 walk=pte pa=00200120 pte1=00200102 word=" + std::string(word) + " "
	      "t_ns=0 icount=-\n"
	      "[EXC-RING] #1 part=last vec=0400 site=HOST_ISI/guest_isi_apply_plan srr0=10012120 "
	      "srr1=10000020 msr_before=00000020 msr_after=00000000 handler=50314880 tgt=rom "
	      "dar=- dsisr=- walk=guarded pa=- pte1=- word=noroute t_ns=0 icount=-\n"
	      "[EXC-RING] #2 part=last vec=0900 site=-/- srr0=1000400c srr1=00000000 "
	      "msr_before=00000000 msr_after=00000000 handler=ffffffff tgt=unresolved "
	      "dar=- dsisr=- walk=real pa=1000400c pte1=- word=unreadable t_ns=0 icount=-\n"
	      "[EXC-RING] #3 part=last vec=0c00 site=HOST_SC/sc_t srr0=10004004 srr1=0000f072 "
	      "msr_before=0000f072 msr_after=00001040 handler=1000c000 tgt=ram dar=- dsisr=- "
	      "walk=pteg-unreadable pa=- pte1=- word=noroute t_ns=123456789 icount=42 "
	      "r0=0000003f r3=00000001 r4=00000002 r5=416c7452 r6=ffffffff r5s='AltR'\n"
	      "[EXC-RING] #4 part=last vec=0c00 site=HOST_SC/sc_t srr0=10004004 srr1=00000000 "
	      "msr_before=00000000 msr_after=00000000 handler=00000000 tgt=ram dar=- dsisr=- "
	      "walk=- pa=- pte1=- word=unread t_ns=7 icount=- "
	      "r0=00000000 r3=00000000 r4=00000000 r5=41270000 r6=00000000 r5s=-\n");
	if (failures) fprintf(stderr, "got:\n%s", s.c_str());
}

static void test_sc_route_row()
{
	char *buf = nullptr;
	size_t len = 0;
	FILE *f = open_memstream(&buf, &len);
	Event e = ev(0xc00, 0x10004004);
	e.seq = 1; e.kind = "HOST_SC"; e.site = "sc_tnk"; e.target = TargetRam; e.walk = "-";
	e.has_sc_args = true; e.r5 = 0x416c7452;
	e.has_sc_route = true; e.sprg3 = 0x10020000; e.kdp = 0x1000e000;
	e.slot30_ok = true; e.slot30 = 0x1000c004; e.kdp390_ok = true; e.kdp390 = 0x1000c000;
	Ring::print_event(f, "first", e);
	e.slot30_ok = false;
	Ring::print_event(f, "first", e);
	e.slot30_ok = true; e.slot30 = 0x1000c000;
	Ring::print_event(f, "first", e);
	fclose(f);
	const std::string s(buf, len);
	free(buf);
	const char *common = " r0=00000000 r3=00000000 r4=00000000 r5=416c7452 r6=00000000 sprg3=10020000 ";
	CHECK(s.find(std::string(common) + "slot30=1000c004 kdp=1000e000 kdp390=1000c000 slot_differs=1 r5s='AltR'\n") != std::string::npos);
	CHECK(s.find(std::string(common) + "slot30=unread kdp=1000e000 kdp390=1000c000 slot_differs=- r5s='AltR'\n") != std::string::npos);
	CHECK(s.find(std::string(common) + "slot30=1000c000 kdp=1000e000 kdp390=1000c000 slot_differs=0 r5s='AltR'\n") != std::string::npos);
	if (failures) fprintf(stderr, "got:\n%s", s.c_str());
}

/* sc_sprg3_route.h: MSR/table/slot rules, slot 0x30, stub LR and template check. */
struct FakeMem { uint32_t base, words[64]; };
static bool fake_read(uint32_t a, uint32_t *out, void *ctx)
{
	const FakeMem *m = static_cast<const FakeMem *>(ctx);
	if ((a & 3u) || a < m->base || a - m->base >= sizeof m->words) return false;
	*out = m->words[(a - m->base) / 4];
	return true;
}
static void test_sc_sprg3_resolve()
{
	using namespace ns_sc_sprg3;
	CHECK(kSlotOffset == 0x30u);
	CHECK(kStubReturn == 0x00000c24u);   /* the word after the 0xC00 stub blrl at 0xc20 */
	FakeMem m = {};
	m.base = 0x2000;
	m.words[0x30 / 4] = 0x1000c004u;
	Result r = resolve(0x1032, 0x2000, fake_read, &m);
	CHECK(r.outcome == Outcome::Resolved && r.handler == 0x1000c004u && r.read_ok);
	CHECK(resolve(0x1033, 0x2000, fake_read, &m).outcome == Outcome::Resolved);   /* LE: stub runs BE */
	r = resolve(0x1072, 0x2000, fake_read, &m);                                   /* IP */
	CHECK(r.outcome == Outcome::UnsupportedMsr && r.handler == 0 && !r.read_ok);
	CHECK(resolve(0x11032, 0x2000, fake_read, &m).outcome == Outcome::UnsupportedMsr);   /* ILE */
	CHECK(resolve(0x1032, 0, fake_read, &m).outcome == Outcome::NoTable);
	CHECK(resolve(0x1032, 0xdeadbeefu, fake_read, &m).outcome == Outcome::NoTable);
	CHECK(resolve(0x1032, 0xffffffffu, fake_read, &m).outcome == Outcome::NoTable);
	CHECK(resolve(0x1032, 0xffffffd4u, fake_read, &m).outcome == Outcome::NoTable);   /* +0x30 wraps */
	CHECK(resolve(0x1032, 0xffffffcfu, fake_read, &m).outcome == Outcome::NoHandler); /* no wrap; unreadable */
	CHECK(resolve(0x1032, 0x2000, nullptr, &m).outcome == Outcome::NoTable);
	r = resolve(0x1032, 0x9000, fake_read, &m);                                   /* unreadable */
	CHECK(r.outcome == Outcome::NoHandler && !r.read_ok);
	m.words[0x30 / 4] = 0xdeadbeefu;
	r = resolve(0x1032, 0x2000, fake_read, &m);
	CHECK(r.outcome == Outcome::NoHandler && r.read_ok && r.slot == 0xdeadbeefu);
	m.words[0x30 / 4] = 0x1000c002u;
	CHECK(resolve(0x1032, 0x2000, fake_read, &m).outcome == Outcome::NoHandler);   /* misaligned */
	CHECK(!strcmp(outcome_name(Outcome::NoTable), "no-table"));
	CHECK(!strcmp(outcome_name(Outcome::StubMismatch), "stub-mismatch"));

	/* verify_stub: the 0xC00 page as b .+8; b <anything>; the seven-word stub. */
	FakeMem rom = {};
	rom.base = 0x50300c00u;
	rom.words[0] = kStubBranchPlus8;
	rom.words[1] = ppc_encode::b(0x28);
	for (unsigned i = 0; i < 7; i++) rom.words[2 + i] = kStubBody[i];
	CHECK(verify_stub(0x50300c00u, fake_read, &rom) == StubCheck::Verified);
	CHECK(verify_stub(0x50300c00u, nullptr, &rom) == StubCheck::Unreadable);
	CHECK(verify_stub(0x60000000u, fake_read, &rom) == StubCheck::Unreadable);
	unsigned bad = 99;
	uint32_t got = 0;
	rom.words[6] = ppc_encode::lwz(1, 0x20, 1);   /* the 0x800 stub's slot, not sc's */
	CHECK(verify_stub(0x50300c00u, fake_read, &rom, &bad, &got) == StubCheck::Mismatch);
	CHECK(bad == 6 && got == ppc_encode::lwz(1, 0x20, 1));
	rom.words[6] = kStubBody[4];
	rom.words[1] = ppc_encode::b(0x28) | 1u;     /* bl: not a plain branch */
	CHECK(verify_stub(0x50300c00u, fake_read, &rom, &bad) == StubCheck::Mismatch && bad == 1);
	rom.words[1] = ppc_encode::b(0x28);
	rom.words[0] = ppc_encode::b(0x10);
	CHECK(verify_stub(0x50300c00u, fake_read, &rom, &bad) == StubCheck::Mismatch && bad == 0);
}

static void test_ostype()
{
	char b[8];
	CHECK(!strcmp(ostype(0x416c7452, b), "'AltR'"));
	CHECK(!strcmp(ostype(0x73632020, b), "'sc  '"));     /* spaces are printable */
	CHECK(!strcmp(ostype(0x416c7400, b), "-"));
	CHECK(!strcmp(ostype(0x7f414141, b), "-"));
	CHECK(!strcmp(ostype(0x415c4141, b), "-"));          /* backslash */
}

static void test_parse_freeze()
{
	Config c;
	char err[192];
	CHECK(parse("8", nullptr, nullptr, &c, err, sizeof err));
	CHECK(parse_freeze(nullptr, nullptr, &c, err, sizeof err) && !c.freeze_pc_set && !c.freeze_ns_set);
	CHECK(parse_freeze("", "", &c, err, sizeof err) && !c.freeze_pc_set && !c.freeze_ns_set);
	CHECK(parse_freeze("0x10004018", nullptr, &c, err, sizeof err) && c.freeze_pc_set &&
	      c.freeze_pc == 0x10004018u && c.freeze_after == 64);
	Config d;
	CHECK(parse("8", nullptr, nullptr, &d, err, sizeof err));
	CHECK(parse_freeze("e0001234,0", "5000000000", &d, err, sizeof err) && d.freeze_after == 0 &&
	      d.freeze_ns_set && d.freeze_ns == 5000000000ull);
	const char *bad_pc[] = {"zz", "10004018,", "10004018,x", "10004018,-1", "10004018;4",
	                        "10004018,4,5", "100000000", "10004018,1000000001"};
	for (const char *b : bad_pc) {
		Config e;
		CHECK(!parse_freeze(b, nullptr, &e, err, sizeof err) && err[0]);
	}
	const char *bad_ns[] = {"0", "abc", "12x", "-5", " 5", "18446744073709551615"};
	for (const char *b : bad_ns) {
		Config e;
		CHECK(!parse_freeze(nullptr, b, &e, err, sizeof err) && err[0]);
	}
}

static Event at(uint32_t srr0, uint64_t t)
{
	Event e = ev(0xc00, srr0);
	e.t_ns = t;
	return e;
}

/* Drive the production call order: note_seen, pre_admit, then admits -> record or
 * not_admitted. Returns whether it was stored. */
static bool deliver(Ring &r, uint32_t vector, uint32_t srr0, uint64_t t)
{
	r.note_seen();
	if (!r.pre_admit(srr0, t)) return false;
	if (!r.admits(vector, srr0)) { r.not_admitted(t); return false; }
	const uint64_t before = r.admitted();
	Event e = at(srr0, t);
	e.vector = vector;
	r.record(e);
	return r.admitted() != before;
}

static void test_freeze()
{
	char err[192];
	{   /* PC trigger, N=2: the trigger plus two more are stored, then admission stops. */
		Config c;
		CHECK(parse("4", nullptr, nullptr, &c, err, sizeof err));
		CHECK(parse_freeze("2000,2", nullptr, &c, err, sizeof err));
		Ring r;
		r.configure(c);
		CHECK(deliver(r, 0xc00, 0x1000, 10));
		CHECK(deliver(r, 0xc00, 0x2000, 20));   /* trigger */
		CHECK(deliver(r, 0xc00, 0x3000, 30));
		CHECK(deliver(r, 0xc00, 0x2000, 40));   /* a second match does not re-fire */
		CHECK(r.frozen());
		CHECK(!deliver(r, 0xc00, 0x4000, 50));
		CHECK(!deliver(r, 0xc00, 0x4000, 60));
		const std::string s = dump_text(r);
		CHECK(s.find("summary seen=6 admitted=4 ") != std::string::npos);
		CHECK(s.find("[EXC-RING] freeze trigger=pc:00002000+2 state=frozen by=pc trigger_seen=2 "
		             "trigger_seq=2 trigger_t_ns=20 frozen_after_seq=4 frozen_t_ns=40 "
		             "seen_after_freeze=2\n") != std::string::npos);
	}
	{   /* N=0 with the trigger filtered out: freezes at the trigger, nothing stored after. */
		Config c;
		CHECK(parse("4", nullptr, "300", &c, err, sizeof err));
		CHECK(parse_freeze("2000,0", nullptr, &c, err, sizeof err));
		Ring r;
		r.configure(c);
		CHECK(deliver(r, 0x300, 0x1000, 10));
		CHECK(!deliver(r, 0xc00, 0x2000, 20));  /* trigger, filtered by vector */
		CHECK(r.frozen());
		CHECK(!deliver(r, 0x300, 0x1000, 30));
		const std::string s = dump_text(r);
		CHECK(s.find("by=pc trigger_seen=2 trigger_seq=- trigger_t_ns=20 frozen_after_seq=1 "
		             "frozen_t_ns=20 seen_after_freeze=1\n") != std::string::npos);
	}
	{   /* ns trigger: the first delivery at or after the threshold is not stored. */
		Config c;
		CHECK(parse("4", nullptr, nullptr, &c, err, sizeof err));
		CHECK(parse_freeze(nullptr, "100", &c, err, sizeof err));
		Ring r;
		r.configure(c);
		CHECK(deliver(r, 0x900, 0x1000, 99));
		CHECK(!deliver(r, 0x900, 0x1000, 100));
		CHECK(!deliver(r, 0x900, 0x1000, 101));
		const std::string s = dump_text(r);
		CHECK(s.find("[EXC-RING] freeze trigger=ns:100 state=frozen by=ns trigger_seen=- "
		             "trigger_seq=- trigger_t_ns=- frozen_after_seq=1 frozen_t_ns=100 "
		             "seen_after_freeze=2\n") != std::string::npos);
	}
	{   /* Never fired: state=armed is printed so an end-of-run ring is not misread. */
		Config c;
		CHECK(parse("4", nullptr, nullptr, &c, err, sizeof err));
		CHECK(parse_freeze("dead0000", nullptr, &c, err, sizeof err));
		Ring r;
		r.configure(c);
		CHECK(deliver(r, 0x900, 0x1000, 1));
		const std::string s = dump_text(r);
		CHECK(s.find("freeze trigger=pc:dead0000+64 state=armed by=- ") != std::string::npos);
	}
	{   /* No trigger configured: no freeze line, rows unchanged. */
		Config c;
		CHECK(parse("4", nullptr, nullptr, &c, err, sizeof err));
		Ring r;
		r.configure(c);
		CHECK(deliver(r, 0x900, 0x1000, 1));
		CHECK(dump_text(r).find("freeze") == std::string::npos);
	}
}

int main()
{
	test_parse();
	test_filter();
	test_bound_and_order();
	test_row_format();
	test_ostype();
	test_sc_route_row();
	test_sc_sprg3_resolve();
	test_parse_freeze();
	test_freeze();
	if (failures) {
		fprintf(stderr, "ns_exc_ring_test: %d failure(s)\n", failures);
		return 1;
	}
	printf("ns_exc_ring_test: PASS (parse, filter, first+last bound, row format, sc/OSType, sc route row, SPRG3 slot resolver, freeze, closed-after-dump)\n");
	return 0;
}
