/*
 *  test_ns_fault_handoff.cpp -- #1603 fault hand-off ring, frame and console scanners.
 *
 *  ZERO RULE: every "nothing found" assertion is paired with a positive case on
 *  the same buffer shape, so a scanner that finds nothing by construction fails.
 *
 *  Optional in-band control on a real image: NS_TEST_HANDOFF_DUMP=<md1-r2 ram-at-exit.bin>
 *  must find the format-$E frame the md1 entry read by hand at 0x0f71dee8.
 *  The retained dumps named here (i1451-idle-ramdump-20260914/md1-r2, i1603-handoff-20260916
 *  H3b/H5) are gzipped since 2026-09-23; pass either name, see read_dump().
 */
#include <stdio.h>
#include <stdlib.h>
#include <assert.h>
#include <unistd.h>
#include <sys/stat.h>
#include <string>
#include <vector>
#include "ns_fault_handoff.h"

static int checks = 0;
#define CHECK(x) do { assert(x); ++checks; } while (0)

/* Read up to img.size() bytes of a RAM dump; returns the byte count (0 = could not open).
 * WHY: the 2026-09-23 disk cleanup gzipped retained dumps in place (X.bin -> X.bin.gz,
 * /Users/Shared/macemu/dumps/CLEANUP-20260923.md), so a path copied from an older record no
 * longer exists and the old fopen()+assert aborted with no hint.  A ".gz" path, or a missing
 * path whose ".gz" sibling exists, is streamed through `gzip -dc`; the external tool keeps the
 * portable suite free of a zlib link dependency.  It does NOT validate the image: callers
 * still CHECK the size and content, so a truncated or wrong image fails rather than reads
 * as zeros. */
static size_t read_dump(const char *path, std::vector<uint8_t> &img)
{
	std::string p(path);
	struct stat st;
	bool gz = p.size() > 3 && p.compare(p.size() - 3, 3, ".gz") == 0;
	if (!gz && stat(p.c_str(), &st) != 0 && stat((p + ".gz").c_str(), &st) == 0) {
		p += ".gz";
		gz = true;
	}
	FILE *f;
	if (gz) {
		std::string cmd = "gzip -dc -- '";
		for (size_t i = 0; i < p.size(); ++i) {
			if (p[i] == '\'') cmd += "'\\''"; else cmd += p[i];
		}
		cmd += "'";
		f = popen(cmd.c_str(), "r");
	} else {
		f = fopen(p.c_str(), "rb");
	}
	if (!f) { fprintf(stderr, "read_dump: cannot open %s\n", p.c_str()); return 0; }
	size_t got = 0, n;
	while (got < img.size() && (n = fread(&img[got], 1, img.size() - got, f)) > 0) got += n;
	if (gz) pclose(f); else fclose(f);
	printf("read_dump: %s -> %zu bytes%s\n", p.c_str(), got, gz ? " (gunzipped)" : "");
	return got;
}

/* Self-test for read_dump on a small synthetic file: the plain name, the explicit .gz name,
 * and the missing-plain-name fallback must all return the same bytes, and a name with
 * neither form must return 0 (the ZERO RULE's paired negative). */
static void test_read_dump(void)
{
	char tmpl[] = "/tmp/ns_read_dump_XXXXXX";
	const int fd = mkstemp(tmpl);
	CHECK(fd >= 0);
	std::vector<uint8_t> want(4096);
	for (size_t i = 0; i < want.size(); ++i) want[i] = (uint8_t)(i * 7 + 3);
	CHECK(write(fd, &want[0], want.size()) == (ssize_t)want.size());
	close(fd);
	const std::string plain(tmpl), gzname = plain + ".gz";
	CHECK(system(("gzip -k -- " + plain).c_str()) == 0);
	std::vector<uint8_t> img(8192);
	CHECK(read_dump(plain.c_str(), img) == want.size() && memcmp(&img[0], &want[0], want.size()) == 0);
	img.assign(img.size(), 0);
	CHECK(read_dump(gzname.c_str(), img) == want.size() && memcmp(&img[0], &want[0], want.size()) == 0);
	unlink(plain.c_str());
	img.assign(img.size(), 0);
	CHECK(read_dump(plain.c_str(), img) == want.size() && memcmp(&img[0], &want[0], want.size()) == 0);
	unlink(gzname.c_str());
	CHECK(read_dump(plain.c_str(), img) == 0);
}

static void put32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static void put16(uint8_t *p, uint16_t v) { p[0] = v >> 8; p[1] = v; }

static NsHandoffRec rec(uint32_t lane, uint32_t pc, uint32_t r24 = 0)
{
	NsHandoffRec r; memset(&r, 0, sizeof r); r.lane = lane; r.pc = pc; r.r24 = r24; return r;
}

int main(void)
{
	test_read_dump();

	static NsHandoffRing ring;
	ns_handoff_reset(&ring);

	/* Distinct PPC blocks: repeats counted in notes, stored once. */
	for (int i = 0; i < 3; ++i) {
		ns_handoff_note(&ring, rec(NS_HO_LANE_IJIT, 0x00f132c0u));
		ns_handoff_note(&ring, rec(NS_HO_LANE_IJIT, 0x00f15800u));
	}
	CHECK(ring.notes == 6);
	CHECK(ring.ppc_n == 2);
	CHECK(ring.ppc[0].pc == 0x00f132c0u && ring.ppc[1].pc == 0x00f15800u);
	/* Same PC on a different lane is a different key. */
	ns_handoff_note(&ring, rec(NS_HO_LANE_INTERP, 0x00f132c0u));
	CHECK(ring.ppc_n == 3);

	/* Landmarks keep every hit up to the per-landmark budget, and count beyond it. */
	CHECK(ring.lm_hits[ns_handoff_landmark_index(0x00f132c0u)] == 4);
	CHECK(ns_handoff_landmark_index(0x00f12dd4u) >= 0);
	CHECK(ns_handoff_landmark_index(0x12345678u) < 0);
	for (int i = 0; i < 20; ++i) ns_handoff_note(&ring, rec(NS_HO_LANE_IJIT, 0x00f12dd4u));
	CHECK(ring.lm_hits[ns_handoff_landmark_index(0x00f12dd4u)] == 20);
	CHECK(ring.lm[ns_handoff_landmark_index(0x00f12dd4u)][NS_HO_PER_LANDMARK - 1].pc == 0x00f12dd4u);

	/* 68k lane: consecutive equal r24 is one step; revisits are not new. */
	const unsigned before68 = ring.m68k_n;
	ns_handoff_note(&ring, rec(NS_HO_LANE_ARENA68K, 0x6806a000u, 0x00047b92u));
	ns_handoff_note(&ring, rec(NS_HO_LANE_ARENA68K, 0x6806a004u, 0x00047b92u));
	ns_handoff_note(&ring, rec(NS_HO_LANE_ARENA68K, 0x6806a000u, 0x00047b96u));
	ns_handoff_note(&ring, rec(NS_HO_LANE_ARENA68K, 0x6806a000u, 0x00047b92u));
	CHECK(ring.m68k_n == before68 + 2);
	CHECK(ring.notes_by_lane[NS_HO_LANE_ARENA68K] == 4);

	/* DSI records are kept in arrival order and never deduplicated. */
	ns_handoff_note(&ring, rec(NS_HO_LANE_DSI, 0x00f15c90u));
	ns_handoff_note(&ring, rec(NS_HO_LANE_DSI, 0x00f15c90u));
	CHECK(ring.dsi_n == 2);

	/* Tail before wrap: chronological from the first note. */
	CHECK(ring.tail_n == ring.notes && ring.notes < NS_HO_TAIL);
	CHECK(ns_handoff_tail_at(&ring, 0)->seq == 0);
	CHECK(ns_handoff_tail_at(&ring, ring.tail_n - 1)->seq == ring.notes - 1);

	/* Budget overflow is counted, not dropped silently. */
	for (uint32_t i = 0; i < NS_HO_DISTINCT + 10; ++i) ns_handoff_note(&ring, rec(NS_HO_LANE_IJIT, 0x01000000u + 4 * i));
	CHECK(ring.ppc_n == NS_HO_DISTINCT);
	CHECK(ring.ppc_overflow > 0);
	/* Tail is chronological and ends at the last note (after wrap). */
	CHECK(ring.tail_n == NS_HO_TAIL);
	CHECK(ns_handoff_tail_at(&ring, NS_HO_TAIL - 1)->seq == ring.notes - 1);
	CHECK(ns_handoff_tail_at(&ring, 0)->seq == ring.notes - NS_HO_TAIL);
	CHECK(ns_handoff_tail_at(&ring, NS_HO_TAIL) == NULL);


	/* Frame scanner: positive $B, $7 and $E cases on one buffer, then a negative. */
	std::vector<uint8_t> ram(0x400, 0);
	put16(&ram[0x100 + 6], 0xb008); put32(&ram[0x100 + 0x10], 0x10000080u);          /* $B */
	put16(&ram[0x180 + 6], 0x7008); put32(&ram[0x180 + 0x14], 0x10000080u);          /* $7 */
	put16(&ram[0x200 + 6], 0xe05c); put16(&ram[0x200 + 0x14], 0x1300);
	put32(&ram[0x200 + 0x4c], 0x10000080u);                                          /* $E */
	put32(&ram[0x300], 0x10000080u);                                                 /* bare word */
	NsHandoffFrameHit hits[8]; uint64_t raw = 0;
	unsigned n = ns_handoff_scan_frames(&ram[0], ram.size(), 0x10000080u, hits, 8, &raw);
	CHECK(raw == 4);
	CHECK(n == 3);
	bool b = false, s7 = false, e = false;
	for (unsigned i = 0; i < n; ++i) {
		if (hits[i].kind == NS_HO_FRAME_B && hits[i].frame == 0x100) b = true;
		if (hits[i].kind == NS_HO_FRAME_7 && hits[i].frame == 0x180) s7 = true;
		if (hits[i].kind == NS_HO_FRAME_E && hits[i].frame == 0x200) e = true;
	}
	CHECK(b && s7 && e);
	/* $E without the 0x1300 marker is not a frame. */
	put16(&ram[0x200 + 0x14], 0x0000);
	n = ns_handoff_scan_frames(&ram[0], ram.size(), 0x10000080u, hits, 8, &raw);
	CHECK(n == 2 && raw == 4);
	/* A different fault address finds nothing on the same buffer. */
	n = ns_handoff_scan_frames(&ram[0], ram.size(), 0x20000080u, hits, 8, &raw);
	CHECK(n == 0 && raw == 0);

	/* Console scanner: the NK code literal (NUL after "srr1/0 ") must not match;
	 * a logged line (hex digit after it) must. */
	std::vector<uint8_t> con(0x200, 0);
	static const char lit[] = "Blue task terminated - no exception handler registered - srr1/0 ";
	static const char line[] = "Blue task terminated - no exception handler registered - srr1/0 0000d032";
	memcpy(&con[0x10], lit, sizeof lit - 1);
	uint32_t offs[4];
	CHECK(ns_handoff_scan_console(&con[0], con.size(), offs, 4) == 0);
	memcpy(&con[0x100], line, sizeof line - 1);
	CHECK(ns_handoff_scan_console(&con[0], con.size(), offs, 4) == 1 && offs[0] == 0x100);

	/* ptch 420 regions: positive and negative on one base; unknown base finds nothing. */
	{
		const uint32_t base = 0x002cd0f0u;
		/* r24 = 2 past the last fetched word (H5 ring).  Index map: 0 +4448, 1 +0008,
		 * 2 +04bc, 3 +0dc2, 4 +0054, 5 +007a, 6 +008e, 7 +0122, 8 +00ca, 9 +011e,
		 * 10 +4462, 11 +4468. */
		CHECK(NS_P420_REGIONS == 12);
		CHECK(ns_handoff_p420_region(base, 0x002d153au) == 0);          /* ori.w at 2d1538, r24 = A+2 */
		CHECK(ns_handoff_p420_region(base, 0x002d1538u) < 0);           /* dispatch transient = A: not counted */
		CHECK(ns_handoff_p420_region(base, 0x002cd0fau) == 1);          /* +0008 body */
		CHECK(ns_handoff_p420_region(base, 0x002cd146u) == 4);          /* moveq at 2cd144 */
		CHECK(ns_handoff_p420_region(base, 0x002cd144u) < 0);           /* beq.w ext word: not +0054 */
		CHECK(ns_handoff_p420_region(base, 0x002cd180u) == 6);          /* movea.l 4(a2),a0 at 2cd17e */
		CHECK(ns_handoff_p420_region(base, 0x002cd182u) < 0);           /* its end = jsr's A: excluded */
		CHECK(ns_handoff_p420_region(base, 0x002cd184u) < 0);           /* jsr (a0) / its return address */
		CHECK(ns_handoff_p420_region(base, 0x002cd16au) < 0);           /* beq.b at 2cd168: not the guard decline */
		CHECK(ns_handoff_p420_region(base, 0x002cd16cu) == 5);          /* move.w d6,d0 at 2cd16a */
		CHECK(ns_handoff_p420_region(base, 0x002cd214u) == 7);          /* move.w d6,d0 at 2cd212 */
		CHECK(ns_handoff_p420_region(base, 0x002cd212u) < 0);           /* bra.b at 2cd210 after moveq #1 */
		CHECK(ns_handoff_p420_region(base, 0x002cd210u) == 9);          /* moveq #1 at 2cd20e */
		CHECK(ns_handoff_p420_region(base, 0x002d1552u) < 0);           /* bne.b at 2d1550: the H5 "+4462" mislabel */
		CHECK(ns_handoff_p420_region(base, 0x002d1554u) == 10);         /* jmp ([$8]) ext */
		CHECK(ns_handoff_p420_region(base, 0x002d1558u) < 0);           /* jmp end / bne target transient */
		CHECK(ns_handoff_p420_region(base, 0x002d155au) == 11);         /* rte */
		CHECK(ns_handoff_p420_region(0, 0x002d153au) < 0);
		static NsP420Counter c; memset(&c, 0, sizeof c); c.base = base;
		/* Fault 1, declined (H3b/H4 shape): dispatch -> +0008 -> lookup null -> +0122 -> bne.b not
		 * taken -> jmp ([$8]).  Fault 2, handled (H5 TAIL shape): dispatch -> +0008 -> node ->
		 * guard ok -> sel 3 -> resident -> +011e -> bne.b taken -> rte. */
		const uint32_t seq[] = {
			0x002d1538u, 0x002d153au, 0x002cd0fau, 0x002cd0fcu, 0x002cd0feu, 0x002cd142u, 0x002cd212u, 0x002cd214u,
			0x002cd216u, 0x002d1552u, 0x002d1554u, 0x002d1556u, 0x002d1558u, 0x500049b0u, 0x500049b2u,
			0x002d1538u, 0x002d153au, 0x002cd0fau, 0x002cd142u, 0x002cd146u, 0x002cd148u, 0x002cd168u, 0x002cd16au,
			0x002cd178u, 0x002cd17au, 0x002cd180u, 0x002cd182u, 0x002cd184u, 0x002d0c3cu, 0x002cd184u, 0x002cd186u,
			0x002cd20cu, 0x002cd20eu, 0x002d0c3cu, 0x002cd20eu, 0x002cd210u, 0x002cd212u, 0x002cd218u, 0x002d154au,
			0x002d1552u, 0x002d1558u, 0x002d155au };
		for (unsigned i = 0; i < sizeof seq / sizeof seq[0]; ++i) ns_handoff_p420_step(&c, seq[i]);
		CHECK(c.entries[0] == 2 && c.entries[1] == 2);
		CHECK(c.entries[7] == 1 && c.entries[10] == 1 && c.entries[11] == 1);   /* one decline, one rte */
		CHECK(c.entries[4] == 1 && c.entries[6] == 1 && c.entries[9] == 1);    /* node, sel 3, handled */
		CHECK(c.entries[5] == 0 && c.entries[8] == 0);
		CHECK(NS_HO_CB_TRAPTABLE_CELL == 0x5cu);
		uint8_t sig[12] = { 0x00,0x7c,0x07,0x00, 0x48,0xe7,0xe0,0xc0, 0x48,0x6f,0x00,0x14 };
		CHECK(ns_handoff_p420_sig_ok(sig));
		sig[11] = 0x18;
		CHECK(!ns_handoff_p420_sig_ok(sig));
		/* Frame decode: $B carries SSW and FA; $E does not report them. */
		uint8_t fb[0x14] = {0};
		put16(fb, 0x2700); put32(fb + 2, 0x00047b90u); put16(fb + 6, 0xb008); put16(fb + 0xa, 0x0145); put32(fb + 0x10, 0x6806e964u);
		NsFrameDecode d = ns_handoff_decode_frame(fb);
		CHECK(d.format == 0xb && d.vecoff == 8 && d.ssw == 0x0145 && d.fa == 0x6806e964u && d.pc == 0x00047b90u);
		put16(fb + 6, 0xe05c);
		d = ns_handoff_decode_frame(fb);
		CHECK(d.format == 0xe && d.vecoff == 0x5c && d.ssw == 0 && d.fa == 0);
	}

	/* Optional H5 facts behind layer 4: NS_TEST_HANDOFF_H5_DUMP=<H5-ram-at-exit.bin>.  The live
	 * ECB (0fdff100) holds LA_EmulatorKernelTrapTable 6806e8c0 at +0x5c and the code-2 SavedFlags
	 * 02a80007 (bit 0x10 clear, as the NK's non-MemRetry path at 00f12ab4 writes it); low memory
	 * 0x10c holds BufPtr 0f716000, which decodes as twi (primary opcode 3) -- the trap the loop
	 * takes after walking up from PC 0. */
	if (const char *path = getenv("NS_TEST_HANDOFF_H5_DUMP")) {
		std::vector<uint8_t> img(0x10000000);
		size_t got = read_dump(path, img);
		CHECK(got > 0);
		CHECK(got == img.size());
		const uint32_t tt = ns_handoff_be32(&img[0x0fdff100u + NS_HO_CB_TRAPTABLE_CELL]);
		const uint32_t sf = ns_handoff_be32(&img[0x0fdff140u]);
		const uint32_t w10c = ns_handoff_be32(&img[0x10cu]);
		printf("H5 live CB+5c=%08x SavedFlags=%08x [0x10c]=%08x\n", tt, sf, w10c);
		CHECK(tt == 0x6806e8c0u && sf == 0x02a80007u && (sf & 0x10u) == 0);
		CHECK(w10c == 0x0f716000u && (w10c >> 26) == 3u);
	}

	/* Optional H3b control: NS_TEST_HANDOFF_H3B_DUMP=<H3b-ram-at-exit.bin> must hold the
	 * $B bus-error frame read by hand at 0f71de8c (fa 6806e964, ssw 0145) and the
	 * ptch 420 +0x4448 signature at 002d1538. */
	if (const char *path = getenv("NS_TEST_HANDOFF_H3B_DUMP")) {
		std::vector<uint8_t> img(0x10000000);
		size_t got = read_dump(path, img);
		CHECK(got > 0);
		CHECK(got > 0x0f71de8cu + 0x5c);
		const NsFrameDecode d = ns_handoff_decode_frame(&img[0x0f71de8cu]);
		printf("H3b frame at 0f71de8c fmt=%x vec=%03x ssw=%04x fa=%08x; p420 sig at 002d1538=%d\n",
		       d.format, d.vecoff, d.ssw, d.fa, ns_handoff_p420_sig_ok(&img[0x002d1538u]) ? 1 : 0);
		CHECK(d.format == 0xb && d.vecoff == 8 && d.ssw == 0x0145 && d.fa == 0x6806e964u);
		CHECK(ns_handoff_p420_sig_ok(&img[0x002d1538u]));
	}

	if (const char *path = getenv("NS_TEST_HANDOFF_DUMP")) {
		std::vector<uint8_t> img(0x10000000);
		size_t got = read_dump(path, img);
		CHECK(got > 0);
		NsHandoffFrameHit h[64];
		unsigned k = ns_handoff_scan_frames(&img[0], got, 0x10000080u, h, 64, &raw);
		bool found = false;
		for (unsigned i = 0; i < k && i < 64; ++i) {
			printf("image frame kind=%x at %08x fmtvec=%04x\n", h[i].kind, h[i].frame, h[i].fmtvec);
			if (h[i].kind == NS_HO_FRAME_E && h[i].frame == 0x0f71dee8u) found = true;
		}
		printf("image raw_hits=%llu frames=%u known_E_frame_0f71dee8=%d\n", (unsigned long long)raw, k, found);
		CHECK(found);
	}

	printf("test_ns_fault_handoff: PASS (%d checks)\n", checks);
	return 0;
}
