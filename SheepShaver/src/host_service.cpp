/*
 * host_service.cpp - Shared BootEpoch and HostServiceRegistry implementation.
 */
#include "host_service.h"

#include <atomic>
#include <string.h>

static std::atomic<uint32_t> g_host_boot_epoch(1u);

extern "C" uint32_t ns_host_boot_epoch(void)
{
	return g_host_boot_epoch.load(std::memory_order_acquire);
}

extern "C" uint32_t ns_host_advance_boot_epoch(void)
{
	uint32_t cur = g_host_boot_epoch.load(std::memory_order_relaxed);
	for (;;) {
		uint32_t next = cur + 1u;
		if (next == 0u)
			next = 1u;
		if (g_host_boot_epoch.compare_exchange_weak(
		        cur, next, std::memory_order_acq_rel, std::memory_order_relaxed)) {
			return next;
		}
	}
}

void HostServiceRegistry::recompute_first_bytes_locked()
{
	uint64_t lo = 0u;
	uint64_t hi = 0u;
	bool hi_bit = false;
	for (size_t i = 0; i < entries_.size(); ++i) {
		const uint8_t b0 = static_cast<uint8_t>(entries_[i].prefix[0]);
		if (b0 < 64u)
			lo |= (uint64_t(1) << b0);
		else if (b0 < 128u)
			hi |= (uint64_t(1) << (b0 - 64u));
		else
			hi_bit = true;
	}
	first_byte_lo_.store(lo, std::memory_order_release);
	first_byte_hi_.store(hi, std::memory_order_release);
	first_byte_hi_bit_.store(hi_bit, std::memory_order_release);
	has_entries_.store(!entries_.empty(), std::memory_order_release);
}

bool HostServiceRegistry::register_service(IHostService *svc)
{
	if (!svc)
		return false;
	const char *prefix = svc->wire_prefix();
	const size_t prefix_len = svc->wire_prefix_len();
	if (!prefix || prefix_len == 0u)
		return false;

	std::lock_guard<std::mutex> lock(mu_);
	size_t insert_at = entries_.size();
	for (size_t i = 0; i < entries_.size(); ++i) {
		if (entries_[i].svc == svc)
			return true;
		if (entries_[i].prefix_len == prefix_len &&
		    memcmp(entries_[i].prefix, prefix, prefix_len) == 0)
			return false;
		if (insert_at == entries_.size() && prefix_len > entries_[i].prefix_len)
			insert_at = i;
	}
	Entry entry;
	entry.svc = svc;
	entry.prefix = prefix;
	entry.prefix_len = prefix_len;
	entries_.insert(entries_.begin() + (ptrdiff_t)insert_at, entry);
	recompute_first_bytes_locked();
	return true;
}

bool HostServiceRegistry::unregister_service(IHostService *svc)
{
	if (!svc)
		return false;
	std::lock_guard<std::mutex> lock(mu_);
	for (size_t i = 0; i < entries_.size(); ++i) {
		if (entries_[i].svc == svc) {
			entries_.erase(entries_.begin() + (ptrdiff_t)i);
			recompute_first_bytes_locked();
			return true;
		}
	}
	return false;
}

bool HostServiceRegistry::dispatch_0xfe67(
	const char *buf,
	size_t len,
	const std::function<HostServiceDispatchCtx()> &make_ctx,
	uint32_t out_d[4])
{
	if (!buf || len == 0u)
		return false;
	if (!has_entries_.load(std::memory_order_acquire))
		return false;
	const uint8_t b0 = static_cast<uint8_t>(buf[0]);
	if (b0 < 64u) {
		if ((first_byte_lo_.load(std::memory_order_acquire) & (uint64_t(1) << b0)) == 0u)
			return false;
	} else if (b0 < 128u) {
		if ((first_byte_hi_.load(std::memory_order_acquire) & (uint64_t(1) << (b0 - 64u))) == 0u)
			return false;
	} else {
		if (!first_byte_hi_bit_.load(std::memory_order_acquire))
			return false;
	}

	struct DispatchGuard {
		std::mutex &mu;
		std::condition_variable &cv;
		size_t &active;
		bool &resetting;

		DispatchGuard(std::mutex &m, std::condition_variable &c, size_t &a, bool &r)
		    : mu(m), cv(c), active(a), resetting(r) {
			std::unique_lock<std::mutex> lock(mu);
			cv.wait(lock, [this]() { return !resetting; });
			++active;
		}
		~DispatchGuard() {
			bool notify = false;
			{
				std::lock_guard<std::mutex> lock(mu);
				--active;
				if (active == 0u)
					notify = true;
			}
			if (notify)
				cv.notify_all();
		}
	} guard(lifecycle_mu_, lifecycle_cv_, active_dispatches_, resetting_);

	IHostService *matched = nullptr;
	{
		std::lock_guard<std::mutex> lock(mu_);
		for (size_t i = 0; i < entries_.size(); ++i) {
			const Entry &e = entries_[i];
			if (len >= e.prefix_len && memcmp(buf, e.prefix, e.prefix_len) == 0) {
				matched = e.svc;
				break;
			}
		}
	}
	if (!matched)
		return false;

	uint32_t local_d[4] = {0u, 0u, 0u, 0u};
	uint32_t *dst_d = out_d ? out_d : local_d;
	dst_d[0] = 0u;
	dst_d[1] = 0u;
	dst_d[2] = 0u;
	dst_d[3] = 0u;

	const bool enabled = matched->sync_enabled();
	HostServiceDispatchCtx ctx;
	if (enabled && make_ctx)
		ctx = make_ctx();
	matched->dispatch(buf, len, ctx, dst_d);
	return true;
}

uint32_t HostServiceRegistry::reset_on_guest_restart()
{
	return reset_on_guest_restart_or_fallback(nullptr, std::function<void(uint32_t)>());
}

uint32_t HostServiceRegistry::reset_on_guest_restart_or_fallback(
	const char *prefix,
	const std::function<void(uint32_t)> &fallback_reset)
{
	struct ResetGuard {
		std::mutex &mu;
		std::condition_variable &cv;
		size_t &active;
		bool &resetting;

		ResetGuard(std::mutex &m, std::condition_variable &c, size_t &a, bool &r)
		    : mu(m), cv(c), active(a), resetting(r) {
			std::unique_lock<std::mutex> lock(mu);
			cv.wait(lock, [this]() { return !resetting; });
			/* Claim resetting_ before draining so new dispatches wait behind this reset. */
			resetting = true;
			cv.wait(lock, [this]() { return active == 0u; });
		}
		~ResetGuard() {
			{
				std::lock_guard<std::mutex> lock(mu);
				resetting = false;
			}
			cv.notify_all();
		}
	} guard(lifecycle_mu_, lifecycle_cv_, active_dispatches_, resetting_);

	const uint32_t next_epoch = ns_host_advance_boot_epoch();
	const size_t prefix_len = (prefix && prefix[0] != '\0') ? strlen(prefix) : 0u;
	bool prefix_registered = false;
	std::vector<IHostService *> snapshot;
	{
		std::lock_guard<std::mutex> lock(mu_);
		snapshot.reserve(entries_.size());
		for (size_t i = 0; i < entries_.size(); ++i) {
			snapshot.push_back(entries_[i].svc);
			if (prefix_len > 0u && entries_[i].prefix_len == prefix_len &&
			    memcmp(entries_[i].prefix, prefix, prefix_len) == 0) {
				prefix_registered = true;
			}
		}
	}
	for (size_t i = 0; i < snapshot.size(); ++i)
		snapshot[i]->on_guest_restart(next_epoch);
	if (!prefix_registered && fallback_reset)
		fallback_reset(next_epoch);
	return next_epoch;
}

const char *HostServiceRegistry::snapshot_block_reason(bool is_restore) const
{
	if (!has_entries_.load(std::memory_order_acquire))
		return nullptr;
	std::vector<IHostService *> snapshot;
	{
		std::lock_guard<std::mutex> lock(mu_);
		snapshot.reserve(entries_.size());
		for (size_t i = 0; i < entries_.size(); ++i)
			snapshot.push_back(entries_[i].svc);
	}
	for (size_t i = 0; i < snapshot.size(); ++i) {
		const char *reason = snapshot[i]->snapshot_block_reason(is_restore);
		if (reason)
			return reason;
	}
	return nullptr;
}

HostServiceRegistry &ns_host_services()
{
	static HostServiceRegistry registry;
	return registry;
}
