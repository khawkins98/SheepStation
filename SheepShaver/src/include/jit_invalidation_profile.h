/* Runtime state for the default-off JIT invalidation range observer (#374/#859).
 *
 * Keep collection independent of environment parsing and emulator globals. That
 * makes the range/intersection contract callable in a native test, and it keeps
 * getenv/formatting out of invalidate_cache_range(), a hot correctness funnel.
 * The owner supplies the guest-RAM bounds on each record because RAMBase/RAMSize
 * are process state and do not belong in this otherwise deterministic seam. */
#ifndef JIT_INVALIDATION_PROFILE_H
#define JIT_INVALIDATION_PROFILE_H

#include <stdint.h>
#include <stddef.h>
#include <stdio.h>

struct JitInvalidationProfileSnapshot {
	uint64_t ranges;
	uint64_t bytes;
	uint64_t arena_hits;
	uint64_t arena_bytes;
	unsigned arena_pages;
	uint64_t ram_hits;
	uint64_t ram_bytes;
	uint64_t first_ram_start;
	uint64_t first_ram_end;
};

class JitInvalidationProfile {
public:
	/* The relocated ROM window that hosts the 68k emulation code.  It is an
	 * address bucket for invalidation accounting — NOT "the 68k emulator".
	 * The ROM carries two 68k engines; when the dynamic recompiler is armed
	 * (a measurement, not a given) its translated 68k executes from a RAM
	 * code cache outside this range and lands in the ram_* buckets instead.
	 * See docs/planning/newsheep/2026-08-22-1086-two-68k-engines.md. */
	static const uint64_t kArenaLo = 0x68000000ull;
	static const uint64_t kArenaHi = 0x68100000ull;

	JitInvalidationProfile() { reset(); }

	void reset()
	{
		ranges_ = bytes_ = arena_hits_ = arena_bytes_ = 0;
		ram_hits_ = ram_bytes_ = first_ram_start_ = first_ram_end_ = 0;
		for (unsigned i = 0; i < 4; i++) arena_pages_[i] = 0;
	}

	void record(uint64_t start, uint64_t end, uint64_t ram_lo, uint64_t ram_hi)
	{
		if (end <= start) return;
		ranges_++;
		bytes_ += end - start;

		const uint64_t arena_bytes = overlap(start, end, kArenaLo, kArenaHi);
		if (arena_bytes) {
			arena_hits_++;
			arena_bytes_ += arena_bytes;
			const uint64_t overlap_start = start > kArenaLo ? start : kArenaLo;
			const uint64_t overlap_end = end < kArenaHi ? end : kArenaHi;
			const unsigned first_page = (unsigned)((overlap_start - kArenaLo) >> 12);
			const unsigned last_page = (unsigned)(((overlap_end - 1) - kArenaLo) >> 12);
			for (unsigned page = first_page; page <= last_page; page++)
				arena_pages_[page >> 6] |= 1ull << (page & 63);
		}

		const uint64_t ram_bytes = overlap(start, end, ram_lo, ram_hi);
		if (ram_bytes) {
			if (ram_hits_ == 0) {
				/* Preserve the requested range, not its clipped intersection: this
				 * tells a later investigation what the authoritative caller asked. */
				first_ram_start_ = start;
				first_ram_end_ = end;
			}
			ram_hits_++;
			ram_bytes_ += ram_bytes;
		}
	}

	JitInvalidationProfileSnapshot snapshot() const
	{
		unsigned pages = 0;
		for (unsigned i = 0; i < 4; i++)
			pages += popcount64(arena_pages_[i]);
		JitInvalidationProfileSnapshot out = {
			ranges_, bytes_, arena_hits_, arena_bytes_, pages,
			ram_hits_, ram_bytes_, first_ram_start_, first_ram_end_
		};
		return out;
	}

	void format_report(char *buffer, size_t size, uint64_t ram_lo, uint64_t ram_hi) const
	{
		const JitInvalidationProfileSnapshot s = snapshot();
		if (s.ram_hits) {
			snprintf(buffer, size,
			         "[JIT-INVALIDATION-PROFILE] ranges=%llu bytes=%llu "
			         "arena=[68000000..68100000) hits=%llu pages=%u bytes=%llu "
			         "ram=[%08llx..%08llx) hits=%llu bytes=%llu "
			         "first_ram=[%08llx..%08llx)\n",
			         (unsigned long long)s.ranges, (unsigned long long)s.bytes,
			         (unsigned long long)s.arena_hits, s.arena_pages,
			         (unsigned long long)s.arena_bytes,
			         (unsigned long long)ram_lo, (unsigned long long)ram_hi,
			         (unsigned long long)s.ram_hits, (unsigned long long)s.ram_bytes,
			         (unsigned long long)s.first_ram_start,
			         (unsigned long long)s.first_ram_end);
		} else {
			snprintf(buffer, size,
			         "[JIT-INVALIDATION-PROFILE] ranges=%llu bytes=%llu "
			         "arena=[68000000..68100000) hits=%llu pages=%u bytes=%llu "
			         "ram=[%08llx..%08llx) hits=0 bytes=0 first_ram=none\n",
			         (unsigned long long)s.ranges, (unsigned long long)s.bytes,
			         (unsigned long long)s.arena_hits, s.arena_pages,
			         (unsigned long long)s.arena_bytes,
			         (unsigned long long)ram_lo, (unsigned long long)ram_hi);
		}
	}

private:
	static uint64_t overlap(uint64_t start, uint64_t end, uint64_t lo, uint64_t hi)
	{
		const uint64_t overlap_start = start > lo ? start : lo;
		const uint64_t overlap_end = end < hi ? end : hi;
		return overlap_end > overlap_start ? overlap_end - overlap_start : 0;
	}

	static unsigned popcount64(uint64_t value)
	{
		unsigned count = 0;
		while (value) {
			value &= value - 1;
			count++;
		}
		return count;
	}

	uint64_t ranges_, bytes_;
	uint64_t arena_hits_, arena_bytes_, arena_pages_[4];
	uint64_t ram_hits_, ram_bytes_, first_ram_start_, first_ram_end_;
};

#endif
