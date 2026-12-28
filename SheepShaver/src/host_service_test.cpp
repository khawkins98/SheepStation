/*
 * host_service_test.cpp - Unit tests for host_policy.h, host_guest_mem.h,
 * and HostServiceRegistry / shared BootEpoch.
 */
#include "host_guest_mem.h"
#include "host_policy.h"
#include "host_service.h"

#include <assert.h>
#include <atomic>
#include <chrono>
#include <stdio.h>
#include <string.h>
#include <thread>
#include <vector>

#ifdef __APPLE__
static const uint32_t kTestRamSize = 0x10000u; /* 64 KiB */
static uint8_t g_test_ram[kTestRamSize];
static bool g_alias_lowmem_enabled = false;
static uint32_t g_alias_va = 0x5000u;
static uint32_t g_alias_pa = 0x2000u;

static uint32_t test_ram_base(void) { return 0u; }
static uint32_t test_ram_size(void) { return kTestRamSize; }
static uintptr_t test_ram_host_base(void) { return (uintptr_t)g_test_ram; }
static bool test_is_mmio(uint32_t) { return false; }
static bool test_mmio_intersects(uint32_t, uint32_t) { return false; }

static uint8_t *test_access_ex(uint32_t addr, uint32_t len, int /*access*/,
                               int *out_reason, uint32_t *out_pa, int *out_arch)
{
	if (out_arch) *out_arch = 0;
	if (g_alias_lowmem_enabled && addr >= g_alias_va && addr < g_alias_va + 0x1000u) {
		const uint32_t off = addr - g_alias_va;
		const uint32_t pa = g_alias_pa + off;
		if (pa + len > kTestRamSize)
			return nullptr;
		if (out_reason) *out_reason = 1; /* translated */
		if (out_pa) *out_pa = pa;
		return g_test_ram + pa;
	}
	if (uint64_t(addr) + uint64_t(len) > kTestRamSize)
		return nullptr;
	if (out_reason) *out_reason = 0; /* host region */
	if (out_pa) *out_pa = addr;
	return g_test_ram + addr;
}

static Uc3GuestMemOps make_test_mem_ops(void)
{
	Uc3GuestMemOps ops;
	ops.access_ex = test_access_ex;
	ops.is_mmio = test_is_mmio;
	ops.mmio_intersects = test_mmio_intersects;
	ops.ram_base = test_ram_base;
	ops.ram_size = test_ram_size;
	ops.ram_host_base = test_ram_host_base;
	ops.rom_base = nullptr;
	ops.rom_size = 0u;
	ops.sheepmem_base = nullptr;
	ops.sheepmem_size = 0u;
	ops.kernel_data_addr = nullptr;
	ops.kernel_data_base = 0u;
	ops.kernel_data2_base = 0u;
	ops.kernel_area_size = 0u;
	ops.access_read = 1;
	ops.access_write = 2;
	ops.reason_served_host_region = 0;
	ops.reason_served_translated = 1;
	ops.reason_served_flat_no_mmu = 10;
	return ops;
}
#endif

class FakeHostService : public IHostService {
public:
	const char *svc_name;
	const char *prefix;
	size_t prefix_len;
	bool enabled = true;
	int dispatch_calls = 0;
	int restart_calls = 0;
	const char *save_block = nullptr;
	const char *restore_block = nullptr;
	uint32_t last_epoch_seen = 0u;
	bool last_ctx_had_ops = false;
	uint32_t reply_d0 = 0x1234u;

	FakeHostService(const char *n, const char *p)
	    : svc_name(n), prefix(p), prefix_len(p ? strlen(p) : 0u) {}

	const char *name() const override { return svc_name; }
	const char *wire_prefix() const override { return prefix; }
	size_t wire_prefix_len() const override { return prefix_len; }
	bool sync_enabled() override { return enabled; }
	void dispatch(const char *, size_t, const HostServiceDispatchCtx &ctx, uint32_t out_d[4]) override {
		++dispatch_calls;
		last_ctx_had_ops = (ctx.mem_ops != nullptr);
		out_d[0] = reply_d0;
		out_d[1] = ns_host_boot_epoch();
		out_d[2] = ctx.mem_ops ? 1u : 0u;
		out_d[3] = 0u;
	}
	void on_guest_restart(uint32_t new_epoch) override {
		++restart_calls;
		last_epoch_seen = new_epoch;
	}
	const char *snapshot_block_reason(bool is_restore) const override {
		return is_restore ? restore_block : save_block;
	}
};

class BarrierStressService : public IHostService {
public:
	const char *prefix;
	size_t prefix_len;
	std::atomic<uint32_t> service_epoch;
	std::atomic<bool> saw_epoch_mismatch;
	std::atomic<int> dispatches;
	std::atomic<int> resets;

	BarrierStressService(const char *p, uint32_t initial_epoch)
	    : prefix(p),
	      prefix_len(strlen(p)),
	      service_epoch(initial_epoch),
	      saw_epoch_mismatch(false),
	      dispatches(0),
	      resets(0) {}

	const char *name() const override { return "barrier-stress"; }
	const char *wire_prefix() const override { return prefix; }
	size_t wire_prefix_len() const override { return prefix_len; }
	bool sync_enabled() override { return true; }
	void dispatch(const char *, size_t, const HostServiceDispatchCtx &, uint32_t out_d[4]) override {
		const uint32_t global_ep = ns_host_boot_epoch();
		const uint32_t svc_ep = service_epoch.load(std::memory_order_acquire);
		if (global_ep != svc_ep)
			saw_epoch_mismatch.store(true, std::memory_order_release);
		out_d[0] = global_ep;
		out_d[1] = svc_ep;
		dispatches.fetch_add(1, std::memory_order_relaxed);
	}
	void on_guest_restart(uint32_t new_epoch) override {
		/* Widen the window between ns_host_advance_boot_epoch() and callback completion
		 * so any broken lifecycle barrier immediately trips saw_epoch_mismatch. */
		std::this_thread::sleep_for(std::chrono::microseconds(50));
		service_epoch.store(new_epoch, std::memory_order_release);
		resets.fetch_add(1, std::memory_order_relaxed);
	}
	const char *snapshot_block_reason(bool) const override { return nullptr; }
};

static void test_host_policy(void)
{
	assert(ns_host_str_eq_ascii_ci("True", "true") == 1);
	assert(ns_host_str_eq_ascii_ci("YES", "yes") == 1);
	assert(ns_host_str_eq_ascii_ci("abc", "abd") == 0);
	assert(ns_host_str_eq_ascii_ci("ab", "abc") == 0);
	assert(ns_host_str_eq_ascii_ci(nullptr, "a") == 0);
	/* High-bit non-ASCII bytes must never fold as ASCII letters. */
	assert(ns_host_str_eq_ascii_ci("\xC1", "\xE1") == 0);
	assert(ns_host_str_eq_ascii_ci("\xFF", "\xFF") == 1);

	assert(ns_host_parse_bool_env(nullptr, 0) == 0);
	assert(ns_host_parse_bool_env(nullptr, 1) == 1);
	assert(ns_host_parse_bool_env("", 1) == 1);
	assert(ns_host_parse_bool_env("", 0) == 0);
	assert(ns_host_parse_bool_env("1", 0) == 1);
	assert(ns_host_parse_bool_env("tRuE", 0) == 1);
	assert(ns_host_parse_bool_env("Yes", 0) == 1);
	assert(ns_host_parse_bool_env("0", 1) == 0);
	assert(ns_host_parse_bool_env("false", 1) == 0);
	assert(ns_host_parse_bool_env("maybe", 1) == 0);
	/* Leading/trailing whitespace fails closed. */
	assert(ns_host_parse_bool_env(" 1", 1) == 0);
	assert(ns_host_parse_bool_env("true ", 1) == 0);
	assert(ns_host_parse_bool_env(" yes", 1) == 0);
	assert(ns_host_parse_bool_env("1\n", 1) == 0);

	uint8_t b2[2] = {};
	ns_host_write_be16(b2, 0xCAFEu);
	assert(b2[0] == 0xCAu && b2[1] == 0xFEu);
	assert(ns_host_read_be16(b2) == 0xCAFEu);

	uint8_t b4[4] = {};
	ns_host_write_be32(b4, 0xDEADBEEFu);
	assert(b4[0] == 0xDEu && b4[1] == 0xADu && b4[2] == 0xBEu && b4[3] == 0xEFu);
	assert(ns_host_read_be32(b4) == 0xDEADBEEFu);
}

static void test_host_guest_mem(void)
{
#ifdef __APPLE__
	memset(g_test_ram, 0, sizeof(g_test_ram));
	g_alias_lowmem_enabled = false;
	const Uc3GuestMemOps ops = make_test_mem_ops();
	const HostGuestMemPolicy range_pol(0u, 0u, true);
	const HostGuestMemPolicy guarded_pol(0x3000u, 0x3000u, false);

	/* Valid read/write in both modes. */
	const uint8_t payload[] = {0x11, 0x22, 0x33, 0x44, 0x55};
	assert(ns_host_guest_write(&ops, nullptr, 0x4000u, payload, sizeof(payload), range_pol));
	std::vector<uint8_t> readback;
	assert(ns_host_guest_read(&ops, nullptr, 0x4000u, sizeof(payload), range_pol, &readback));
	assert(readback.size() == sizeof(payload));
	assert(memcmp(readback.data(), payload, sizeof(payload)) == 0);

	assert(ns_host_guest_write(&ops, nullptr, 0x4100u, payload, sizeof(payload), guarded_pol));
	assert(ns_host_guest_read(&ops, nullptr, 0x4100u, sizeof(payload), guarded_pol, &readback));
	assert(memcmp(readback.data(), payload, sizeof(payload)) == 0);

	/* LowMem guard: 0x2000..0x2fff allowed by UC3_LOWMEM_GUARD (0x2000)
	 * but rejected by stricter 0x3000 floor. */
	assert(ns_host_guest_write(&ops, nullptr, 0x2400u, payload, sizeof(payload), range_pol));
	assert(!ns_host_guest_write(&ops, nullptr, 0x2400u, payload, sizeof(payload), guarded_pol));
	assert(!ns_host_guest_read(&ops, nullptr, 0x2400u, sizeof(payload), guarded_pol, &readback));

	/* Exact 0x2FFF rejected vs 0x3000 accepted. */
	const uint8_t one_byte = 0x7Au;
	std::vector<HostGuestChunk> chunks;
	assert(!ns_host_guest_read(&ops, nullptr, 0x2FFFu, 1u, guarded_pol, &readback));
	assert(!ns_host_guest_write(&ops, nullptr, 0x2FFFu, &one_byte, 1u, guarded_pol));
	assert(!ns_host_guest_collect_write_chunks(&ops, nullptr, 0x2FFFu, 1u, guarded_pol, &chunks));
	assert(ns_host_guest_write(&ops, nullptr, 0x3000u, &one_byte, 1u, guarded_pol));
	assert(ns_host_guest_read(&ops, nullptr, 0x3000u, 1u, guarded_pol, &readback));
	assert(readback.size() == 1u && readback[0] == one_byte);
	assert(ns_host_guest_collect_write_chunks(&ops, nullptr, 0x3000u, 1u, guarded_pol, &chunks));

	/* Cross-page LowMem boundary: 0x2FF8 len 16 rejected. */
	uint8_t sixteen[16] = {};
	assert(!ns_host_guest_read(&ops, nullptr, 0x2FF8u, 16u, guarded_pol, &readback));
	assert(!ns_host_guest_write(&ops, nullptr, 0x2FF8u, sixteen, 16u, guarded_pol));
	assert(!ns_host_guest_collect_write_chunks(&ops, nullptr, 0x2FF8u, 16u, guarded_pol, &chunks));

	/* Backing PA LowMem alias rejected (single page and cross-page second page). */
	g_alias_lowmem_enabled = true;
	g_alias_va = 0x5000u;
	g_alias_pa = 0x2000u;
	assert(!ns_host_guest_read(&ops, nullptr, 0x5000u, 16u, guarded_pol, &readback));
	assert(!ns_host_guest_write(&ops, nullptr, 0x5000u, payload, sizeof(payload), guarded_pol));
	assert(!ns_host_guest_collect_write_chunks(&ops, nullptr, 0x5000u, 16u, guarded_pol, &chunks));
	/* 0x4FF8 len 16 crosses from valid page 0x4000 into aliased lowmem page 0x5000 -> PA 0x2000. */
	g_test_ram[0x4FF8u] = 0xAAu;
	memset(sixteen, 0x55u, sizeof(sixteen));
	assert(!ns_host_guest_read(&ops, nullptr, 0x4FF8u, 16u, guarded_pol, &readback));
	assert(!ns_host_guest_write(&ops, nullptr, 0x4FF8u, sixteen, 16u, guarded_pol));
	assert(g_test_ram[0x4FF8u] == 0xAAu); /* First page untouched when second page fails. */
	assert(!ns_host_guest_collect_write_chunks(&ops, nullptr, 0x4FF8u, 16u, guarded_pol, &chunks));
	g_alias_lowmem_enabled = false;

	/* 32-bit wraparound overflow and zero length rejected. */
	assert(!ns_host_guest_read(&ops, nullptr, 0xFFFFFFFCu, 16u, range_pol, &readback));
	assert(!ns_host_guest_write(&ops, nullptr, 0xFFFFFFFCu, payload, sizeof(payload), guarded_pol));
	assert(!ns_host_guest_read(&ops, nullptr, 0x4000u, 0u, range_pol, &readback));
	assert(!ns_host_guest_collect_write_chunks(&ops, nullptr, 0x4000u, 0u, guarded_pol, &chunks));

	/* Huge unmapped read must fail validation without allocating 2 GiB upfront. */
	assert(!ns_host_guest_read(&ops, nullptr, 0x4000u, 0x80000000u, guarded_pol, &readback));
	assert(readback.empty());
	assert(!ns_host_guest_read(&ops, nullptr, 0x4000u, 0x80000000u, range_pol, &readback));
	assert(readback.empty());

	/* UnClassic peer page rejection. */
	Uc3PeerPageFilter peer;
	peer.ranges.push_back({0x6u, 0x6u}); /* 0x6000..0x6fff */
	assert(!ns_host_guest_read(&ops, &peer, 0x6000u, 16u, range_pol, &readback));
	assert(!ns_host_guest_write(&ops, &peer, 0x6000u, payload, sizeof(payload), guarded_pol));
	assert(!ns_host_guest_collect_write_chunks(&ops, &peer, 0x5FF8u, 16u, guarded_pol, &chunks));

	/* Coalesced write chunks spanning multiple contiguous pages. */
	std::vector<uint8_t> big(0x2800u, 0x5Au);
	for (size_t i = 0; i < big.size(); ++i)
		big[i] = (uint8_t)(i & 0xFFu);
	assert(ns_host_guest_collect_write_chunks(&ops, nullptr, 0x7000u, (uint32_t)big.size(), guarded_pol, &chunks));
	assert(chunks.size() == 1u);
	assert(chunks[0].offset == 0u && chunks[0].len == big.size());
	ns_host_guest_copy_to_chunks(chunks, big.data(), (uint32_t)big.size());
	assert(memcmp(g_test_ram + 0x7000u, big.data(), big.size()) == 0);

	/* Non-contiguous translated page yields three chunks. */
	g_alias_lowmem_enabled = true;
	g_alias_va = 0x8000u;
	g_alias_pa = 0xA000u; /* jumps from 0x7ff0 -> 0xa000 -> 0x9000 */
	assert(ns_host_guest_collect_write_chunks(&ops, nullptr, 0x7F00u, 0x1200u, guarded_pol, &chunks));
	assert(chunks.size() == 3u);
	std::vector<uint8_t> span(0x1200u, 0x3Cu);
	ns_host_guest_copy_to_chunks(chunks, span.data(), (uint32_t)span.size());
	assert(g_test_ram[0x7F00u] == 0x3Cu);
	assert(g_test_ram[0xA000u] == 0x3Cu);
	assert(g_test_ram[0x9000u] == 0x3Cu);
	g_alias_lowmem_enabled = false;
#endif
}

static void test_host_service_registry(void)
{
	HostServiceRegistry &reg = ns_host_services();
	uint32_t empty_d[4] = {0xAAu, 0xBBu, 0xCCu, 0xDDu};
	int empty_ctx_calls = 0;
	auto empty_make_ctx = [&]() -> HostServiceDispatchCtx {
		++empty_ctx_calls;
		return HostServiceDispatchCtx();
	};
	/* Empty registry fast path returns false without invoking make_ctx or mutating out_d. */
	assert(!reg.dispatch_0xfe67("[TEST-ALPHA]hello", 17u, empty_make_ctx, empty_d));
	assert(empty_ctx_calls == 0);
	assert(empty_d[0] == 0xAAu && empty_d[1] == 0xBBu && empty_d[2] == 0xCCu && empty_d[3] == 0xDDu);
	assert(reg.snapshot_block_reason(false) == nullptr);
	assert(reg.snapshot_block_reason(true) == nullptr);

	FakeHostService empty_pfx("empty", "");
	FakeHostService null_pfx("null", nullptr);
	FakeHostService alpha("alpha", "[TEST-ALPHA]");
	FakeHostService alpha_dup("alpha-dup", "[TEST-ALPHA]");
	FakeHostService beta("beta", "[TEST-BETA]");
	FakeHostService short_p("short-p", "[TEST-P]");
	FakeHostService long_p("long-p", "[TEST-P-LONG]");

	assert(!reg.register_service(nullptr));
	assert(!reg.register_service(&empty_pfx));
	assert(!reg.register_service(&null_pfx));
	assert(reg.register_service(&alpha));
	/* Idempotent by pointer. */
	assert(reg.register_service(&alpha));
	/* Duplicate prefix from a different service pointer is rejected. */
	assert(!reg.register_service(&alpha_dup));
	assert(reg.register_service(&beta));

	/* Longest-prefix-first ordering: register shorter prefix BEFORE longer prefix. */
	assert(reg.register_service(&short_p));
	assert(reg.register_service(&long_p));
	short_p.reply_d0 = 0x101u;
	long_p.reply_d0 = 0x202u;

	uint32_t d[4] = {0xAAu, 0xBBu, 0xCCu, 0xDDu};
	int make_ctx_calls = 0;
	auto make_ctx = [&]() -> HostServiceDispatchCtx {
		++make_ctx_calls;
		static Uc3GuestMemOps dummy_ops;
		return HostServiceDispatchCtx(&dummy_ops, nullptr);
	};

	/* Null buffer with nonzero len returns false safely. */
	assert(!reg.dispatch_0xfe67(nullptr, 10u, make_ctx, d));
	assert(make_ctx_calls == 0);

	/* Unknown prefix returns false and leaves out_d untouched. */
	assert(!reg.dispatch_0xfe67("[UNKNOWN]payload", 16u, make_ctx, d));
	assert(d[0] == 0xAAu && d[1] == 0xBBu && d[2] == 0xCCu && d[3] == 0xDDu);
	assert(make_ctx_calls == 0);

	/* Longer prefix must win over shorter prefix registered earlier. */
	assert(reg.dispatch_0xfe67("[TEST-P-LONG]payload", 20u, make_ctx, d));
	assert(long_p.dispatch_calls == 1 && short_p.dispatch_calls == 0);
	assert(d[0] == 0x202u);

	/* out_d == nullptr must be handled cleanly without crashing. */
	assert(reg.dispatch_0xfe67("[TEST-P]x", 9u, make_ctx, nullptr));
	assert(short_p.dispatch_calls == 1);

	/* Enabled service calls make_ctx and dispatches. */
	const int before_alpha = make_ctx_calls;
	alpha.reply_d0 = 0x55u;
	assert(reg.dispatch_0xfe67("[TEST-ALPHA]hello", 17u, make_ctx, d));
	assert(alpha.dispatch_calls == 1);
	assert(alpha.last_ctx_had_ops);
	assert(make_ctx_calls == before_alpha + 1);
	assert(d[0] == 0x55u && d[1] == ns_host_boot_epoch() && d[2] == 1u);

	/* Disabled service STILL consumes prefix (returns true) and does NOT call make_ctx. */
	beta.enabled = false;
	beta.reply_d0 = 0x99u;
	assert(reg.dispatch_0xfe67("[TEST-BETA]hello", 16u, make_ctx, d));
	assert(beta.dispatch_calls == 1);
	assert(!beta.last_ctx_had_ops);
	assert(make_ctx_calls == before_alpha + 1);
	assert(d[0] == 0x99u && d[2] == 0u);

	/* Shared boot epoch monotonic bump + broadcast once per restart. */
	const uint32_t ep0 = ns_host_boot_epoch();
	assert(ep0 >= 1u);
	const uint32_t ep1 = reg.reset_on_guest_restart();
	assert(ep1 == ep0 + 1u || (ep0 == 0xFFFFFFFFu && ep1 == 1u));
	assert(ns_host_boot_epoch() == ep1);
	assert(alpha.restart_calls == 1 && alpha.last_epoch_seen == ep1);
	assert(beta.restart_calls == 1 && beta.last_epoch_seen == ep1);

	/* reset_on_guest_restart_or_fallback: skips fallback when registered, calls when absent. */
	int fallback_calls = 0;
	uint32_t fallback_epoch = 0u;
	const uint32_t ep2 = reg.reset_on_guest_restart_or_fallback(
	    "[TEST-ALPHA]", [&](uint32_t e) { ++fallback_calls; fallback_epoch = e; });
	assert(fallback_calls == 0);
	assert(alpha.restart_calls == 2 && alpha.last_epoch_seen == ep2);
	const uint32_t ep3 = reg.reset_on_guest_restart_or_fallback(
	    "[TEST-UNREGISTERED]", [&](uint32_t e) { ++fallback_calls; fallback_epoch = e; });
	assert(fallback_calls == 1 && fallback_epoch == ep3);

	/* Snapshot block aggregation for save vs restore. */
	assert(reg.snapshot_block_reason(false) == nullptr);
	assert(reg.snapshot_block_reason(true) == nullptr);
	beta.save_block = "beta save blocked";
	beta.restore_block = "beta restore blocked";
	assert(strcmp(reg.snapshot_block_reason(false), "beta save blocked") == 0);
	assert(strcmp(reg.snapshot_block_reason(true), "beta restore blocked") == 0);
	alpha.save_block = "alpha save blocked";
	assert(strcmp(reg.snapshot_block_reason(false), "alpha save blocked") == 0);

	/* Unregister cleans up cleanly. */
	assert(reg.unregister_service(&alpha));
	assert(!reg.unregister_service(&alpha));
	assert(reg.unregister_service(&beta));
	assert(reg.unregister_service(&short_p));
	assert(reg.unregister_service(&long_p));
	assert(reg.snapshot_block_reason(false) == nullptr);
	assert(!reg.dispatch_0xfe67("[TEST-ALPHA]hello", 17u, make_ctx, d));
}

static void test_host_service_lifecycle_barrier(void)
{
	HostServiceRegistry &reg = ns_host_services();
	BarrierStressService stress("[TEST-STRESS]", ns_host_boot_epoch());
	assert(reg.register_service(&stress));

	std::atomic<bool> stop(false);
	auto dispatch_worker = [&]() {
		uint32_t out_d[4] = {};
		while (!stop.load(std::memory_order_acquire)) {
			const bool handled = reg.dispatch_0xfe67(
			    "[TEST-STRESS]!", 14u, std::function<HostServiceDispatchCtx()>(), out_d);
			assert(handled);
		}
	};

	std::thread d1(dispatch_worker);
	std::thread d2(dispatch_worker);
	std::thread d3(dispatch_worker);

	for (int i = 0; i < 150; ++i) {
		const uint32_t ep = reg.reset_on_guest_restart();
		assert(stress.service_epoch.load(std::memory_order_acquire) == ep);
	}
	stop.store(true, std::memory_order_release);
	d1.join();
	d2.join();
	d3.join();

	assert(!stress.saw_epoch_mismatch.load(std::memory_order_acquire));
	assert(stress.resets.load(std::memory_order_acquire) == 150);
	assert(stress.dispatches.load(std::memory_order_acquire) > 0);
	assert(reg.unregister_service(&stress));
}

static void test_host_service_first_byte_fast_path(void)
{
	HostServiceRegistry &reg = ns_host_services();
	FakeHostService lo_svc("lo", "!LO:");
	FakeHostService lo_svc_alt("lo-alt", "!ALT:");
	FakeHostService hi_svc("hi", "H:");
	FakeHostService high_bit_svc("highbit", "\xC3\xA9:");

	int make_ctx_calls = 0;
	auto make_ctx = [&]() -> HostServiceDispatchCtx {
		++make_ctx_calls;
		return HostServiceDispatchCtx();
	};
	uint32_t d[4] = {0x11u, 0x22u, 0x33u, 0x44u};

	assert(reg.register_service(&lo_svc));
	/* Non-matching bytes in all three buckets (<64, 64..127, >=128) return false without calling service or make_ctx. */
	assert(!reg.dispatch_0xfe67("?nope", 5u, make_ctx, d));
	assert(!reg.dispatch_0xfe67("H:nope", 6u, make_ctx, d));
	assert(!reg.dispatch_0xfe67("\xC3\xA9:nope", 7u, make_ctx, d));
	assert(!reg.dispatch_0xfe67("", 0u, make_ctx, d));
	assert(lo_svc.dispatch_calls == 0);
	assert(make_ctx_calls == 0);
	assert(d[0] == 0x11u && d[1] == 0x22u && d[2] == 0x33u && d[3] == 0x44u);

	/* Matching first byte dispatches normally. */
	assert(reg.dispatch_0xfe67("!LO:ok", 6u, make_ctx, d));
	assert(lo_svc.dispatch_calls == 1);
	assert(make_ctx_calls == 1);

	/* Shared first byte remains active after removing one of the two services. */
	assert(reg.register_service(&lo_svc_alt));
	assert(reg.unregister_service(&lo_svc));
	assert(!reg.dispatch_0xfe67("!LO:ok", 6u, make_ctx, d));
	assert(reg.dispatch_0xfe67("!ALT:ok", 7u, make_ctx, d));
	assert(lo_svc_alt.dispatch_calls == 1);

	/* Removing the last service with '!' clears the bit cleanly. */
	assert(reg.unregister_service(&lo_svc_alt));
	assert(!reg.dispatch_0xfe67("!ALT:ok", 7u, make_ctx, d));
	assert(lo_svc_alt.dispatch_calls == 1);

	/* Verify 64..127 and >=128 buckets independently. */
	assert(reg.register_service(&hi_svc));
	assert(reg.dispatch_0xfe67("H:ok", 4u, make_ctx, d));
	assert(hi_svc.dispatch_calls == 1);
	assert(!reg.dispatch_0xfe67("I:no", 4u, make_ctx, d));
	assert(!reg.dispatch_0xfe67("\xFE:no", 4u, make_ctx, d));
	assert(reg.unregister_service(&hi_svc));
	assert(!reg.dispatch_0xfe67("H:ok", 4u, make_ctx, d));

	assert(reg.register_service(&high_bit_svc));
	assert(reg.dispatch_0xfe67("\xC3\xA9:ok", 5u, make_ctx, d));
	assert(high_bit_svc.dispatch_calls == 1);
	assert(reg.unregister_service(&high_bit_svc));
	assert(!reg.dispatch_0xfe67("\xC3\xA9:ok", 5u, make_ctx, d));
}

int main(void)
{
	test_host_policy();
	test_host_guest_mem();
	test_host_service_registry();
	test_host_service_lifecycle_barrier();
	test_host_service_first_byte_fast_path();
	printf("host_service_test: PASS\n");
	return 0;
}
