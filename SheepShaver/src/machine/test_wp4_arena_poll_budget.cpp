/* Unit tests for #3256 WP4 per-site per-phase arena-poll sample budget. */
#undef NDEBUG
#include <cassert>
#include <cstdint>
#include <cstdio>

#include "wp4_ext_trial.h"
#include "wp4_arena_poll_budget.h"

static void test_initial_and_bounds(void)
{
	using Budget = Wp4ArenaPollBudget<wp4_arena_poll::site_count>;
	static_assert(Budget::site_count() == 13u, "expected 13 listed v02.28 arena-poll sites");
	static_assert(Budget::per_site_cap() == 16u, "expected 16 samples per site per phase");
	static_assert(Budget::max_total() == 208u, "expected 13 * 16 = 208 max samples per phase");

	Budget b{};
	assert(b.total() == 0u);
	assert(b.distinct_sites() == 0u);
	for (int i = 0; i < static_cast<int>(Budget::site_count()); ++i) {
		assert(b.site_sampled(i) == 0u);
		assert(!b.site_saturated(i));
	}

	/* Negative and out-of-range site indices fail closed without mutating state. */
	assert(!b.try_take(-1, false));
	assert(!b.try_take(-42, false));
	assert(!b.try_take(static_cast<int>(Budget::site_count()), false));
	assert(!b.try_take(1000, false));
	assert(b.site_sampled(-1) == 0u);
	assert(b.site_sampled(static_cast<int>(Budget::site_count())) == 0u);
	assert(!b.site_saturated(-1));
	assert(!b.site_saturated(static_cast<int>(Budget::site_count())));
	assert(b.total() == 0u);
	assert(b.distinct_sites() == 0u);
}

static void test_starvation_resistance(void)
{
	using Budget = Wp4ArenaPollBudget<wp4_arena_poll::site_count>;
	Budget b{};

	/* Flood the dominant hot site (0x6806e1a0, site_index == 1) far beyond cap. */
	const int hot = wp4_arena_poll::site_index(0x6806e1a0u);
	assert(hot == 1);
	unsigned hot_admitted = 0u;
	for (unsigned i = 0u; i < 10000u; ++i) {
		if (b.try_take(hot, false))
			++hot_admitted;
	}
	assert(hot_admitted == Budget::per_site_cap());
	assert(b.site_sampled(hot) == Budget::per_site_cap());
	assert(b.site_saturated(hot));
	assert(b.total() == Budget::per_site_cap());
	assert(b.distinct_sites() == 1u);

	/* Every other listed site must still receive its full independent per-site cap. */
	for (int s = 0; s < static_cast<int>(Budget::site_count()); ++s) {
		if (s == hot)
			continue;
		assert(!b.site_saturated(s));
		unsigned admitted = 0u;
		for (unsigned k = 0u; k < Budget::per_site_cap() + 10u; ++k) {
			if (b.try_take(s, false))
				++admitted;
		}
		assert(admitted == Budget::per_site_cap());
		assert(b.site_sampled(s) == Budget::per_site_cap());
		assert(b.site_saturated(s));
	}
	assert(b.distinct_sites() == Budget::site_count());
	assert(b.total() == Budget::max_total());
}

static void test_active_sample_does_not_burn_budget(void)
{
	using Budget = Wp4ArenaPollBudget<wp4_arena_poll::site_count>;
	Budget b{};
	const int site = wp4_arena_poll::site_index(0x6806c4f4u);
	assert(site == 0);

	/* Active deliveries refuse without consuming any of the site's 16 slots. */
	for (unsigned i = 0u; i < 50u; ++i)
		assert(!b.try_take(site, true));
	assert(b.site_sampled(site) == 0u);
	assert(b.total() == 0u);
	assert(b.distinct_sites() == 0u);

	/* Subsequent inactive deliveries still receive the full 16-sample budget. */
	for (unsigned i = 0u; i < Budget::per_site_cap(); ++i)
		assert(b.try_take(site, false));
	assert(!b.try_take(site, false));
	assert(!b.try_take(site, true));
	assert(b.site_sampled(site) == Budget::per_site_cap());
	assert(b.total() == Budget::per_site_cap());
}

static void test_phase_and_lifecycle_reset(void)
{
	using Budget = Wp4ArenaPollBudget<wp4_arena_poll::site_count>;
	Budget b{};

	for (int round = 0; round < 3; ++round) {
		for (int s = 0; s < static_cast<int>(Budget::site_count()); ++s) {
			for (unsigned k = 0u; k < Budget::per_site_cap(); ++k)
				assert(b.try_take(s, false));
			assert(!b.try_take(s, false));
		}
		assert(b.total() == Budget::max_total());
		assert(b.distinct_sites() == Budget::site_count());

		b.reset();
		assert(b.total() == 0u);
		assert(b.distinct_sites() == 0u);
		for (int s = 0; s < static_cast<int>(Budget::site_count()); ++s) {
			assert(b.site_sampled(s) == 0u);
			assert(!b.site_saturated(s));
		}
	}
}

int main(void)
{
	test_initial_and_bounds();
	test_starvation_resistance();
	test_active_sample_does_not_burn_budget();
	test_phase_and_lifecycle_reset();
	puts("test_wp4_arena_poll_budget: PASS");
	return 0;
}
