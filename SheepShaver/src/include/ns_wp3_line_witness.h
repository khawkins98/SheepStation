/* #3116: opt-in observations of the existing asynchronous interrupt seams. */
#ifndef NS_WP3_LINE_WITNESS_H
#define NS_WP3_LINE_WITNESS_H

#include <atomic>
#include <cinttypes>
#include <cstdio>
#include <map>
#include <string_view>
#include <utility>
#include <unistd.h>

enum class NsWp3Backstop { deferred_ee, wall_dec, icount_dec };

namespace ns_wp3_line_witness {

inline bool enabled = false; // Set once before either producer starts.

struct Counts { uint64_t seen = 0, pending = 0; };
struct CpuCounts {
	std::map<std::pair<std::string_view, int>, Counts> ee_rises;
	std::map<std::pair<std::string_view, int>, uint64_t> old_kicks, line_posts;
	bool next_return_has_legacy_hook = false;
	Counts depth_returns[2]; // Without / with a legacy post-restore hook.
};
inline thread_local CpuCounts cpu;

struct BackstopCounts {
	std::atomic<uint64_t> no_cpu{0}, clear{0}, overlap{0};
};
inline BackstopCounts backstops[3];

inline void ee_rise(const char *caller, int depth, bool pending)
{
	auto &counts = cpu.ee_rises[{caller, depth}];
	++counts.seen;
	counts.pending += pending;
}

inline void old_kick(const char *site, int depth)
{
	if (__builtin_expect(enabled, false))
		++cpu.old_kicks[{site, depth}];
}

inline void line_post(const char *kind, int depth)
{
	if (__builtin_expect(enabled, false))
		++cpu.line_posts[{kind, depth}];
}

// Called immediately before a nested execute with a legacy return hook. Capture at
// entry into a stack local so another nested execute cannot inherit the mark.
inline void mark_legacy_return()
{
	if (__builtin_expect(enabled, false))
		cpu.next_return_has_legacy_hook = true;
}

inline bool take_legacy_return()
{
	return __builtin_expect(enabled, false) &&
	       std::exchange(cpu.next_return_has_legacy_hook, false);
}

inline void depth_return(bool legacy_hook, bool pending)
{
	auto &counts = cpu.depth_returns[legacy_hook];
	++counts.seen;
	counts.pending += pending;
}

inline void backstop(NsWp3Backstop kind, bool live_cpu, bool overlap)
{
	auto &counts = backstops[static_cast<unsigned>(kind)];
	if (live_cpu) {
		auto &bucket = overlap ? counts.overlap : counts.clear;
		bucket.fetch_add(1, std::memory_order_relaxed);
	} else {
		counts.no_cpu.fetch_add(1, std::memory_order_relaxed);
	}
}

struct BackstopSample { uint64_t posted, overlap, no_cpu; };

inline BackstopSample sample(const BackstopCounts &counts)
{
	// Each publication adds to one bucket. Deriving the total from the two
	// sampled buckets keeps overlap <= posted even across a concurrent post.
	const uint64_t overlap = counts.overlap.load(std::memory_order_relaxed);
	const uint64_t clear = counts.clear.load(std::memory_order_relaxed);
	return {clear + overlap, overlap, counts.no_cpu.load(std::memory_order_relaxed)};
}

inline void emit(const char *phase)
{
	if (!enabled) return;
	fprintf(stderr, "[WP3-LINE] phase=%s pid=%ld cumulative=1\n", phase, (long)getpid());
	for (const auto &entry : cpu.ee_rises)
		fprintf(stderr, "[WP3-LINE] ee-rise caller=%.*s depth=%d seen=%" PRIu64 " pending=%" PRIu64 "\n",
		        (int)entry.first.first.size(), entry.first.first.data(), entry.first.second,
		        entry.second.seen, entry.second.pending);
	for (const auto &entry : cpu.old_kicks)
		fprintf(stderr, "[WP3-LINE] old-kick site=%.*s depth=%d posted=%" PRIu64 "\n",
		        (int)entry.first.first.size(), entry.first.first.data(), entry.first.second,
		        entry.second);
	for (const auto &entry : cpu.line_posts)
		fprintf(stderr, "[WP3-LINE] line-post kind=%.*s depth=%d posted=%" PRIu64 "\n",
		        (int)entry.first.first.size(), entry.first.first.data(), entry.first.second,
		        entry.second);
	for (unsigned i = 0; i < 2; ++i)
		fprintf(stderr, "[WP3-LINE] depth-return from=2 to=1 legacy-hook=%u seen=%" PRIu64
		                " pending=%" PRIu64 "\n",
		        i, cpu.depth_returns[i].seen, cpu.depth_returns[i].pending);
	const char *names[] = {"deferred-ee", "wall-dec", "icount-dec"};
	for (unsigned i = 0; i < 3; ++i) {
		const BackstopSample counts = sample(backstops[i]);
		// The shared wake bits can merge with other kicks after publication too.
		// Even a clear word at fetch_or cannot attribute a subsequent delivery.
		fprintf(stderr, "[WP3-LINE] backstop kind=%s posted=%" PRIu64 " overlap=%" PRIu64
		                " no-cpu=%" PRIu64 " delivery-attribution=ambiguous\n", names[i], counts.posted,
		        counts.overlap, counts.no_cpu);
	}
	fflush(stderr);
}

} // namespace ns_wp3_line_witness
#endif
