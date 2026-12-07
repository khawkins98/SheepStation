/*
 *  wp4_arena_poll_budget.h -- #3256 WP4 per-site per-phase arena-poll sample budget.
 *
 *  WHY (technical): Under NS_WP4_EXT_TRIAL=sustained + NS_WP4_ARENA_POLL=1,
 *  the 13 listed v02.28 arena poll sites have heavily skewed EXT delivery
 *  frequency: 0x6806e1a0 accounts for >99.8% of arena EXT deliveries.  A single
 *  shared per-phase sample counter (cap=128) was exhausted almost immediately
 *  by 0x6806e1a0, starving the other 6-7 active arena sites from receiving
 *  scored [WP4-EXT] dispositions (only 1-2/13 sites scored despite 6-7/13
 *  receiving physical EXT).
 *
 *  WHY (plain): Giving each of the 13 sites its own per-phase cap (16 samples
 *  per site, 208 total max across all 13 sites) guarantees that one busy site
 *  can never crowd out quieter sites in the same phase while keeping receipt
 *  volume bounded.
 *
 *  DELIBERATE LIMITS:
 *  - Pure C++11 header with zero standard-library includes so it can be
 *    included both at global scope (unit tests) and inside ppc-execute.cpp's
 *    wp4_ext_trial lifecycle block (extracted verbatim by check_sustained_ext.py).
 *  - Controls sampling admission only; does not change interrupt eligibility,
 *    delivery route, or the non-site ordinary cadence.
 *  - Fails closed on active==true or out-of-range site indices without
 *    consuming any site's budget.
 */
#ifndef WP4_ARENA_POLL_BUDGET_H
#define WP4_ARENA_POLL_BUDGET_H

static constexpr unsigned kWp4ArenaPollDefaultSiteCap = 16u;

template <unsigned SiteCount, unsigned PerSiteCap = kWp4ArenaPollDefaultSiteCap>
struct Wp4ArenaPollBudget {
	static_assert(SiteCount > 0u, "Wp4ArenaPollBudget requires at least one site");
	static_assert(PerSiteCap > 0u, "Wp4ArenaPollBudget requires a positive per-site cap");

	unsigned sampled[SiteCount];
	unsigned total_sampled;

	void reset()
	{
		for (unsigned i = 0u; i < SiteCount; ++i)
			sampled[i] = 0u;
		total_sampled = 0u;
	}

	/* Admit one sample for listed `site` when no sample is already `active`
	 * and that site has remaining per-phase budget.  Never consumes budget on
	 * refusal. */
	bool try_take(int site, bool active)
	{
		if (active || site < 0 || static_cast<unsigned>(site) >= SiteCount)
			return false;
		const unsigned idx = static_cast<unsigned>(site);
		if (sampled[idx] >= PerSiteCap)
			return false;
		++sampled[idx];
		++total_sampled;
		return true;
	}

	unsigned site_sampled(int site) const
	{
		if (site < 0 || static_cast<unsigned>(site) >= SiteCount)
			return 0u;
		return sampled[static_cast<unsigned>(site)];
	}

	bool site_saturated(int site) const
	{
		if (site < 0 || static_cast<unsigned>(site) >= SiteCount)
			return false;
		return sampled[static_cast<unsigned>(site)] >= PerSiteCap;
	}

	unsigned distinct_sites() const
	{
		unsigned n = 0u;
		for (unsigned i = 0u; i < SiteCount; ++i)
			if (sampled[i] > 0u)
				++n;
		return n;
	}

	unsigned total() const { return total_sampled; }

	static constexpr unsigned site_count() { return SiteCount; }
	static constexpr unsigned per_site_cap() { return PerSiteCap; }
	static constexpr unsigned max_total() { return SiteCount * PerSiteCap; }
};

#endif /* WP4_ARENA_POLL_BUDGET_H */
