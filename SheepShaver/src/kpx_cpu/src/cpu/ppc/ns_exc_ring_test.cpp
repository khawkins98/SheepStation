// ns_exc_ring_test.cpp - unit contract for the NS_EXC_RING core (ns_exc_ring.h).
// Pins the env parse (and its refusals), the filter, the first-N + last-N bound with its
// seq ordering and dropped count, the exact row format, and that a dumped ring stays
// closed. The live delivery path is covered by jit-test/run-exc-ring.sh.
#include "ns_exc_ring.h"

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
	e.word_state = WordRead; e.word = 0x90860000;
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
	fclose(f);
	const std::string s(buf, len);
	free(buf);
	CHECK(s ==
	      "[EXC-RING] #7 part=first vec=0300 site=HOST_DSI_SCALAR/loadstore_fault srr0=10012120 "
	      "srr1=00000030 msr_before=00000030 msr_after=00000000 handler=00f132c0 tgt=ram "
	      "dar=1f915120 dsisr=0a000000 walk=pte pa=00200120 pte1=00200102 word=90860000\n"
	      "[EXC-RING] #1 part=last vec=0400 site=HOST_ISI/guest_isi_apply_plan srr0=10012120 "
	      "srr1=10000020 msr_before=00000020 msr_after=00000000 handler=50314880 tgt=rom "
	      "dar=- dsisr=- walk=guarded pa=- pte1=- word=noroute\n"
	      "[EXC-RING] #2 part=last vec=0900 site=-/- srr0=1000400c srr1=00000000 "
	      "msr_before=00000000 msr_after=00000000 handler=ffffffff tgt=unresolved "
	      "dar=- dsisr=- walk=real pa=1000400c pte1=- word=unreadable\n");
	if (failures) fprintf(stderr, "got:\n%s", s.c_str());
}

int main()
{
	test_parse();
	test_filter();
	test_bound_and_order();
	test_row_format();
	if (failures) {
		fprintf(stderr, "ns_exc_ring_test: %d failure(s)\n", failures);
		return 1;
	}
	printf("ns_exc_ring_test: PASS (parse, filter, first+last bound, row format, closed-after-dump)\n");
	return 0;
}
