/*
 * host_service.h - Shared BootEpoch and OP_DEBUG_STR (0xfe67) service registry.
 *
 * Unifies prefix dispatch, guest-restart epoch advancement, and VM snapshot
 * gating across opt-in host services. C++11 and C++17 safe.
 */
#ifndef HOST_SERVICE_H
#define HOST_SERVICE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <vector>

struct Uc3GuestMemOps;
struct Uc3PeerPageFilter;

extern "C" {
#endif

/* Shared monotonic nonzero machine boot epoch (starts at 1, wraps 0 -> 1). */
uint32_t ns_host_boot_epoch(void);
uint32_t ns_host_advance_boot_epoch(void);

#ifdef __cplusplus
}

struct HostServiceDispatchCtx {
	const Uc3GuestMemOps *mem_ops;
	const Uc3PeerPageFilter *unclassic_pages;

	HostServiceDispatchCtx(const Uc3GuestMemOps *ops = nullptr,
	                       const Uc3PeerPageFilter *pages = nullptr)
	    : mem_ops(ops), unclassic_pages(pages) {}
};

class IHostService {
public:
	virtual ~IHostService() = default;
	virtual const char *name() const = 0;
	virtual const char *wire_prefix() const = 0;
	virtual size_t wire_prefix_len() const = 0;
	/* Sync env/pref enable state and lazily register backend when enabled. */
	virtual bool sync_enabled() = 0;
	virtual void dispatch(const char *buf, size_t len,
	                      const HostServiceDispatchCtx &ctx,
	                      uint32_t out_d[4]) = 0;
	virtual void on_guest_restart(uint32_t new_epoch) = 0;
	/* Returns nullptr if safe, or a user-facing refusal reason string. */
	virtual const char *snapshot_block_reason(bool is_restore) const = 0;
};

class HostServiceRegistry {
public:
	HostServiceRegistry()
	    : active_dispatches_(0u),
	      resetting_(false),
	      has_entries_(false),
	      first_byte_lo_(0u),
	      first_byte_hi_(0u),
	      first_byte_hi_bit_(false) {}

	/* Thread-safe, idempotent by pointer; rejects duplicate prefix from a
	 * different service pointer, null service, or empty prefix. Entries are
	 * maintained in descending prefix_len order so longer prefixes win. */
	bool register_service(IHostService *svc);
	/* Removes svc if registered (primarily for unit tests / teardown).
	 * Callers must ensure no concurrent call is actively invoking svc. */
	bool unregister_service(IHostService *svc);

	/* Fast-paths false without locking when no services are registered or when
	 * the first byte of buf does not match any registered prefix.
	 * Otherwise matches longest wire prefix under mu_, releases mu_ before
	 * invoking callbacks, and participates in the C++11 reader-writer lifecycle
	 * barrier so concurrent dispatches run in parallel while waiting behind any
	 * active reset_on_guest_restart(). Calls make_ctx() only when
	 * sync_enabled() is true, and returns true whenever a registered prefix
	 * matched. */
	bool dispatch_0xfe67(const char *buf, size_t len,
	                     const std::function<HostServiceDispatchCtx()> &make_ctx,
	                     uint32_t out_d[4]);

	/* Waits for in-flight dispatches to drain, blocks new dispatches until
	 * ns_host_advance_boot_epoch() and every service's on_guest_restart(epoch)
	 * complete, and returns the new epoch. */
	uint32_t reset_on_guest_restart();

	/* Same lifecycle barrier as reset_on_guest_restart(), additionally calling
	 * fallback_reset(new_epoch) if no registered service owns `prefix`. Used
	 * by single-service reset C APIs so registered siblings never desync while
	 * standalone unit tests still serialize epoch bump with backend teardown. */
	uint32_t reset_on_guest_restart_or_fallback(
	    const char *prefix,
	    const std::function<void(uint32_t)> &fallback_reset);

	/* Returns the first non-null block reason across registered services. */
	const char *snapshot_block_reason(bool is_restore) const;

private:
	struct Entry {
		IHostService *svc;
		const char *prefix;
		size_t prefix_len;
	};

	void recompute_first_bytes_locked();

	/* Lock ordering: lifecycle_mu_ and mu_ are never nested. */
	mutable std::mutex lifecycle_mu_;
	mutable std::condition_variable lifecycle_cv_;
	size_t active_dispatches_;
	bool resetting_;

	mutable std::mutex mu_;
	std::vector<Entry> entries_;
	std::atomic<bool> has_entries_;
	/* Lock-free first-byte prefix filter updated under mu_ with release ordering. */
	std::atomic<uint64_t> first_byte_lo_;
	std::atomic<uint64_t> first_byte_hi_;
	std::atomic<bool> first_byte_hi_bit_;
};

HostServiceRegistry &ns_host_services();
#endif

#endif /* HOST_SERVICE_H */
