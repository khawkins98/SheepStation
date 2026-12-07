// ns_illegal_opcode_census_test.cpp -- #2927: the generic illegal-opcode table counts every
// hit, keys identities the way the 1151 census did, and cannot hide a hit when full.
#include "ns_illegal_opcode_census.h"

#include <cstdio>
#include <cstdlib>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

static NsIllegalCensus census;   // static: zero-initialised, like the emulator's instance

int main()
{
	// Identity: XO-bearing primary keeps the xo; others keep only the primary.
	CHECK(ns_illegal_identity(0x7C000264u) == ((31u << 10) | 306u));   // tlbie
	CHECK(ns_illegal_identity(0x00000000u) == 0u);                     // zero word
	CHECK(ns_illegal_identity(0x04001234u) == ((1u << 10) | 0u));      // primary 1, no xo
	CHECK(ns_illegal_identity(0x7C0006ACu) != ns_illegal_identity(0x7C0002ACu));

	// Repeats of one identity: one row, first/last PC kept, ordinal counts every hit.
	CHECK(ns_illegal_census_note(&census, 0x1000u, 0x00000000u) == 1);
	CHECK(ns_illegal_census_note(&census, 0x1004u, 0x00000000u) == 2);
	CHECK(census.nrows == 1 && census.rows[0].hits == 2);
	CHECK(census.rows[0].first_pc == 0x1000u && census.rows[0].last_pc == 0x1004u);
	CHECK(census.rows[0].first_opcode == 0x00000000u);

	// Fill the table, then one more identity: counted in overflow and total, not dropped.
	for (uint32_t p = 1; p < NS_ILLEGAL_CENSUS_ROWS; p++)
		ns_illegal_census_note(&census, 0x2000u + 4u * p, p << 26);
	CHECK(census.nrows == NS_ILLEGAL_CENSUS_ROWS);
	CHECK(census.overflow_hits == 0);
	const uint64_t before = census.total_hits;
	ns_illegal_census_note(&census, 0x3000u, 0x7C0007FEu);   // primary 31, xo 1023: new identity
	CHECK(census.nrows == NS_ILLEGAL_CENSUS_ROWS);
	CHECK(census.overflow_hits == 1);
	CHECK(census.total_hits == before + 1);
	// A known identity still counts in its row once the table is full.
	ns_illegal_census_note(&census, 0x3004u, 0x00000000u);
	CHECK(census.rows[0].hits == 3 && census.overflow_hits == 1);

	// Conservation: row hits + overflow == total.
	uint64_t sum = census.overflow_hits;
	for (uint32_t i = 0; i < census.nrows; i++) sum += census.rows[i].hits;
	CHECK(sum == census.total_hits);

	std::printf("ns_illegal_opcode_census_test: %s (total=%llu rows=%u overflow=%llu)\n",
	            failures ? "FAIL" : "PASS", (unsigned long long)census.total_hits, census.nrows,
	            (unsigned long long)census.overflow_hits);
	return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
