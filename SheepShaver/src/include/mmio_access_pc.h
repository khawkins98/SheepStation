/*
 *  mmio_access_pc.h - Access-time guest PC resolution for MMIO device diagnostics (#3161)
 *
 *  Replaces block-PC tracking (NS_DOBS_TRACK_PC / ns_jit_last_block_pc), which forced
 *  every JIT block through the C dispatcher and disabled the inline jump cache.
 *
 *  Two portable C++11 components live here:
 *   1. MMIOGuestPCSiteMap: compile-time map from JIT host memory-access site address
 *      to exact issuing PowerPC instruction PC.  Strictly monotonic append on normal
 *      compilation, O(log N) read-only binary search on Mach faults (no malloc/locks;
 *      Mach-safe under the single-CPU-thread / stopped-writer model, since the Mach
 *      exception thread reads only while the mutating CPU thread is suspended at the
 *      faulting instruction), automatic ambiguity detection if two different guest PCs
 *      ever map to one host site in the same cache generation, and clean O(1) clear on
 *      cache flush.
 *   2. MMIOAccessPCScope / ns_device_access_guest_pc: thread-local scoped guest PC
 *      pushed by each MMIO dispatch route (Mach fault, patched thunk, guarded direct
 *      site, interpreter, live data MMU) on the thread invoking the device callback.
 */

#ifndef MMIO_ACCESS_PC_H
#define MMIO_ACCESS_PC_H

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum MMIOSitePCStatus {
	MMIO_SITE_PC_UNMAPPED  = 0,
	MMIO_SITE_PC_EXACT     = 1,
	MMIO_SITE_PC_AMBIGUOUS = 2
};

struct MMIOSitePCEntry {
	uintptr_t host_site;
	uint32_t  guest_pc;
	uint32_t  ambiguous;
};

class MMIOGuestPCSiteMap {
public:
	static const size_t kInitialCapacity = 16384u;
	static const size_t kMaxEntries = 4u * 1024u * 1024u;

	MMIOGuestPCSiteMap()
		: entries_(NULL), count_(0), staged_count_(0), capacity_(0), overflowed_(false) {}

	~MMIOGuestPCSiteMap() { destroy(); }

	void clear() {
		staged_count_ = 0;
		__atomic_store_n(&count_, (size_t)0, __ATOMIC_RELEASE);
		overflowed_ = false;
	}

	void destroy() {
		staged_count_ = 0;
		__atomic_store_n(&count_, (size_t)0, __ATOMIC_RELEASE);
		free(entries_);
		entries_ = NULL;
		capacity_ = 0;
		overflowed_ = false;
	}

	/* Roll back an aborted compile transaction to saved mark n.  Relies on
	 * monotonic bump allocation (every site emitted after mark n was appended
	 * at index >= n, with no out-of-order memmove inserts below n).  When
	 * entries were only recorded via record_staged() and never published,
	 * staged_count_ drops back to n without issuing a release barrier. */
	void truncate(size_t n) {
		if (n < staged_count_)
			staged_count_ = n;
		const size_t cur = __atomic_load_n(&count_, __ATOMIC_RELAXED);
		if (n < cur)
			__atomic_store_n(&count_, n, __ATOMIC_RELEASE);
	}

	size_t count() const {
		return __atomic_load_n(&count_, __ATOMIC_ACQUIRE);
	}

	size_t staged_count() const { return staged_count_; }

	size_t capacity() const { return capacity_; }

	bool overflowed() const { return overflowed_; }

	/* Compile-time staged append (CPU thread inside jit_mmio_site_pc_tx).
	 * Defers the __ATOMIC_RELEASE count_ publication until publish() at block
	 * commit so hot compilation avoids a release-store barrier per emitted
	 * load/store instruction while keeping Mach-exception visibility atomic
	 * per committed block.  Does not change standalone record() semantics. */
	bool record_staged(uintptr_t host_site, uint32_t guest_pc) {
		if (!host_site)
			return false;
		const size_t n = staged_count_;
		/* Hot fast path: strictly monotonic append with available capacity. */
		if (__builtin_expect(n > 0 && host_site > entries_[n - 1].host_site && n < capacity_, 1)) {
			MMIOSitePCEntry &e = entries_[n];
			e.host_site = host_site;
			e.guest_pc = guest_pc;
			e.ambiguous = 0;
			staged_count_ = n + 1;
			return true;
		}
		if (n > 0) {
			MMIOSitePCEntry &tail = entries_[n - 1];
			if (host_site == tail.host_site) {
				if (tail.guest_pc != guest_pc)
					__atomic_store_n(&tail.ambiguous, 1u, __ATOMIC_RELEASE);
				return true;
			}
			if (host_site > tail.host_site)
				return append_staged(host_site, guest_pc);
			/* Out-of-order insert or duplicate at an earlier host address. */
			size_t lo = 0, hi = n;
			while (lo < hi) {
				const size_t mid = lo + (hi - lo) / 2;
				if (entries_[mid].host_site < host_site)
					lo = mid + 1;
				else
					hi = mid;
			}
			if (lo < n && entries_[lo].host_site == host_site) {
				if (entries_[lo].guest_pc != guest_pc)
					__atomic_store_n(&entries_[lo].ambiguous, 1u, __ATOMIC_RELEASE);
				return true;
			}
			if (!ensure_capacity(n + 1))
				return false;
			memmove(&entries_[lo + 1], &entries_[lo], (n - lo) * sizeof(MMIOSitePCEntry));
			entries_[lo].host_site = host_site;
			entries_[lo].guest_pc = guest_pc;
			entries_[lo].ambiguous = 0;
			staged_count_ = n + 1;
			/* If an out-of-order insert shifted already-published entries, publish
			 * immediately so count_ never exposes a truncated tail. */
			if (lo < __atomic_load_n(&count_, __ATOMIC_RELAXED))
				__atomic_store_n(&count_, staged_count_, __ATOMIC_RELEASE);
			return true;
		}
		return append_staged(host_site, guest_pc);
	}

	/* Publish staged entries with a single release store (block commit). */
	void publish() {
		const size_t cur = __atomic_load_n(&count_, __ATOMIC_RELAXED);
		if (staged_count_ != cur)
			__atomic_store_n(&count_, staged_count_, __ATOMIC_RELEASE);
	}

	/* Compile-time only (CPU thread).  Never called from Mach exception thread. */
	bool record(uintptr_t host_site, uint32_t guest_pc) {
		if (!record_staged(host_site, guest_pc))
			return false;
		publish();
		return true;
	}

	/* Read-only O(log N) lookup.  Mach §2g safe under the single-CPU-thread /
	 * stopped-writer model: no malloc, no locks, no stdio. */
	MMIOSitePCStatus lookup(uintptr_t host_site, uint32_t *guest_pc_out) const {
		if (guest_pc_out)
			*guest_pc_out = 0;
		const size_t n = __atomic_load_n(&count_, __ATOMIC_ACQUIRE);
		if (!host_site || n == 0 || !entries_)
			return MMIO_SITE_PC_UNMAPPED;
		size_t lo = 0, hi = n;
		while (lo < hi) {
			const size_t mid = lo + (hi - lo) / 2;
			if (entries_[mid].host_site < host_site)
				lo = mid + 1;
			else
				hi = mid;
		}
		if (lo >= n || entries_[lo].host_site != host_site)
			return MMIO_SITE_PC_UNMAPPED;
		if (__atomic_load_n(&entries_[lo].ambiguous, __ATOMIC_ACQUIRE) != 0)
			return MMIO_SITE_PC_AMBIGUOUS;
		if (guest_pc_out)
			*guest_pc_out = entries_[lo].guest_pc;
		return MMIO_SITE_PC_EXACT;
	}

private:
	bool ensure_capacity(size_t need) {
		if (need <= capacity_)
			return true;
		if (need > kMaxEntries) {
			overflowed_ = true;
			return false;
		}
		size_t next_cap = capacity_ ? capacity_ * 2 : kInitialCapacity;
		if (next_cap < need)
			next_cap = need;
		if (next_cap > kMaxEntries)
			next_cap = kMaxEntries;
		MMIOSitePCEntry *grown = (MMIOSitePCEntry *)realloc(
			entries_, next_cap * sizeof(MMIOSitePCEntry));
		if (!grown) {
			overflowed_ = true;
			return false;
		}
		entries_ = grown;
		capacity_ = next_cap;
		return true;
	}

	bool append_staged(uintptr_t host_site, uint32_t guest_pc) {
		const size_t n = staged_count_;
		if (!ensure_capacity(n + 1))
			return false;
		entries_[n].host_site = host_site;
		entries_[n].guest_pc = guest_pc;
		entries_[n].ambiguous = 0;
		staged_count_ = n + 1;
		return true;
	}

	MMIOSitePCEntry *entries_;
	size_t           count_;
	size_t           staged_count_;
	size_t           capacity_;
	bool             overflowed_;
};

struct MMIOAccessPCState {
	uint32_t    pc;
	const char *kind;
	bool        active;
};

#ifdef __cplusplus
extern "C" {
#endif

/* Resolve the guest PPC instruction PC for the currently executing device
 * access.  Returns the active route's PC when a dispatch scope is active
 * ("fault", "thunk", "direct", "interp", "mmu", or 0 for "ambiguous"/"unmapped"),
 * otherwise falls back to the architectural PC ("arch") or 0 ("none"). */
uint32_t ns_device_access_guest_pc(const char **kind_out);
void     ns_device_access_pc_push(uint32_t pc, const char *kind,
                                  MMIOAccessPCState *saved);
void     ns_device_access_pc_pop(const MMIOAccessPCState *saved);

/* Refcount of armed diagnostics/selftests that read ns_device_access_guest_pc()
 * during 16-bit steady-state direct-guarded MMIO (ATA PIO Data port). When zero,
 * the 16-bit direct fast path skips thread-local push/pop while 8-bit/32-bit
 * and non-direct routes continue pushing unconditionally. */
extern volatile uint32_t ns_device_access_pc_16b_consumers;
void     ns_device_access_pc_16b_consumer_acquire(void);
void     ns_device_access_pc_16b_consumer_release(void);

#ifdef __cplusplus
}

struct MMIOAccessPCScope {
	MMIOAccessPCState saved;
	MMIOAccessPCScope(uint32_t pc, const char *kind) {
		ns_device_access_pc_push(pc, kind, &saved);
	}
	~MMIOAccessPCScope() {
		ns_device_access_pc_pop(&saved);
	}
};
#endif

#endif /* MMIO_ACCESS_PC_H */
